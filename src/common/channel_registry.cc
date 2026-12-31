#include "common/channel_registry.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace workerlet {

namespace {

bool checked_add_u64(uint64_t a, uint64_t b, uint64_t* out) {
    if (b > std::numeric_limits<uint64_t>::max() - a) {
        return false;
    }
    *out = a + b;
    return true;
}

uint64_t deadline_after(uint64_t now, uint32_t delay) {
    uint64_t deadline = 0;
    return checked_add_u64(now, delay, &deadline) ? deadline : std::numeric_limits<uint64_t>::max();
}

// Zero-allocation wire payload grammar validators mirroring protocol.cc
// byte-for-byte so ChannelRegistry::validate() never allocates heap memory.
bool reject_view_payload(std::string* error, const char* message) {
    if (error) {
        *error = message;
    }
    return false;
}

bool read_view_byte(const uint8_t** cursor, const uint8_t* end, uint8_t* value) {
    if (!cursor || !*cursor || !value || end < *cursor || end - *cursor < 1) {
        return false;
    }
    *value = **cursor;
    ++(*cursor);
    return true;
}

bool read_view_span_u16(const uint8_t** cursor, const uint8_t* end, size_t max_bytes,
                        const uint8_t** out_data, size_t* out_size) {
    uint16_t size = 0;
    if (!protocol::read_u16(cursor, end, &size) || static_cast<size_t>(size) > max_bytes ||
        static_cast<size_t>(end - *cursor) < size) {
        return false;
    }
    if (out_data) {
        *out_data = *cursor;
    }
    if (out_size) {
        *out_size = size;
    }
    *cursor += size;
    return true;
}

bool fetch_upgrade_metadata_allowed(uint32_t capabilities) {
    return (capabilities & protocol::kCapFetchUpgrade) != 0 &&
           protocol::capabilities_satisfy_closure(capabilities);
}

bool http_token_span(const uint8_t* data, size_t size) {
    if (size == 0) {
        return false;
    }
    for (size_t i = 0; i < size; ++i) {
        const unsigned char c = data[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
            continue;
        }
        if (c != 0 && std::strchr("!#$%&'*+-.^_`|~", static_cast<int>(c)) != nullptr) {
            continue;
        }
        return false;
    }
    return true;
}

bool http_field_value_span(const uint8_t* data, size_t size) {
    for (size_t i = 0; i < size; ++i) {
        const unsigned char c = data[i];
        if ((c < 0x20 && c != '\t') || c == 0x7f) {
            return false;
        }
    }
    return true;
}

bool validate_http_headers_span(const uint8_t** cursor, const uint8_t* end) {
    const uint8_t* begin = *cursor;
    uint16_t count = 0;
    if (!protocol::read_u16(cursor, end, &count) || count > protocol::kMaxChannelHttpHeaders) {
        return false;
    }
    size_t bytes = 2;
    for (uint16_t i = 0; i < count; ++i) {
        const uint8_t* name_ptr = nullptr;
        size_t name_len = 0;
        const uint8_t* value_ptr = nullptr;
        size_t value_len = 0;
        if (!read_view_span_u16(cursor, end, protocol::kMaxChannelHttpHeaderBytes, &name_ptr,
                                &name_len) ||
            !read_view_span_u16(cursor, end, protocol::kMaxChannelHttpHeaderBytes, &value_ptr,
                                &value_len) ||
            static_cast<size_t>(*cursor - begin) > protocol::kMaxChannelHttpHeaderBytes ||
            !http_token_span(name_ptr, name_len) || !http_field_value_span(value_ptr, value_len)) {
            return false;
        }
        const size_t charge = 4 + name_len + value_len;
        if (charge > protocol::kMaxChannelHttpHeaderBytes - bytes) {
            return false;
        }
        bytes += charge;
    }
    return true;
}

struct OpenView {
    uint32_t channel_id = 0;
    uint64_t dial_id = 0;
    uint8_t owner_kind = 0;
    uint8_t channel_kind = 0;
    uint64_t owner_request_id = 0;
    uint64_t max_message_bytes = 0;
};

bool parse_open_view(const uint8_t* data, size_t size, OpenView* out, std::string* error,
                     uint32_t capabilities) {
    namespace p = protocol;
    if (!data || !out || size > p::kMaxPayloadSize) {
        return reject_view_payload(error, "invalid channel payload");
    }
    const uint8_t* cursor = data;
    const uint8_t* end = data + size;
    uint16_t reserved = 0;
    uint32_t url_size = 0;
    uint16_t protocol_count = 0;
    if (!p::read_u32(&cursor, end, &out->channel_id) || !p::read_u64(&cursor, end, &out->dial_id) ||
        !read_view_byte(&cursor, end, &out->owner_kind) ||
        !read_view_byte(&cursor, end, &out->channel_kind) ||
        !p::read_u16(&cursor, end, &reserved) ||
        !p::read_u64(&cursor, end, &out->owner_request_id) ||
        !p::read_u64(&cursor, end, &out->max_message_bytes) ||
        !p::read_u32(&cursor, end, &url_size) || url_size > p::kMaxUrlBytes ||
        static_cast<size_t>(end - cursor) < url_size) {
        return reject_view_payload(error, "invalid channel payload");
    }
    cursor += url_size;
    if (!p::read_u16(&cursor, end, &protocol_count) || protocol_count > p::kMaxProtocolCount) {
        return reject_view_payload(error, "invalid channel payload");
    }
    for (uint16_t i = 0; i < protocol_count; ++i) {
        if (!read_view_span_u16(&cursor, end, p::kMaxProtocolBytes, nullptr, nullptr)) {
            return reject_view_payload(error, "invalid channel payload");
        }
    }
    if (out->channel_kind == p::kChannelKindFetchUpgrade) {
        uint16_t version = 0;
        uint8_t redirect = 0;
        uint8_t reserved_http = 0;
        if (!fetch_upgrade_metadata_allowed(capabilities) || protocol_count != 0 ||
            !p::read_u16(&cursor, end, &version) || version != 1 ||
            !read_view_byte(&cursor, end, &redirect) || redirect > p::kFetchRedirectError ||
            !read_view_byte(&cursor, end, &reserved_http) || reserved_http != 0 ||
            !validate_http_headers_span(&cursor, end)) {
            return reject_view_payload(error, "invalid channel payload");
        }
    }
    if (cursor != end || reserved != 0 || out->owner_kind > p::kOwnerTailTask ||
        (out->channel_kind != p::kChannelKindWebSocket &&
         out->channel_kind != p::kChannelKindFetchUpgrade) ||
        out->max_message_bytes < p::kMinMessageBytes ||
        out->max_message_bytes > p::kMaxMessageBytes) {
        return reject_view_payload(error, "invalid channel payload");
    }
    return true;
}

struct AcceptView {
    uint64_t dial_id = 0;
    uint32_t channel_id = 0;
    uint64_t accepted_max_message_bytes = 0;
    bool has_http_response = false;
    uint16_t http_status = 0;
};

bool parse_accept_view(const uint8_t* data, size_t size, AcceptView* out, std::string* error,
                       uint32_t capabilities) {
    namespace p = protocol;
    if (!data || !out || size > p::kMaxPayloadSize) {
        return reject_view_payload(error, "invalid channel payload");
    }
    const uint8_t* cursor = data;
    const uint8_t* end = data + size;
    size_t selected_protocol_len = 0;
    if (!p::read_u64(&cursor, end, &out->dial_id) || !p::read_u32(&cursor, end, &out->channel_id) ||
        !p::read_u64(&cursor, end, &out->accepted_max_message_bytes) ||
        !read_view_span_u16(&cursor, end, p::kMaxProtocolBytes, nullptr, &selected_protocol_len)) {
        return reject_view_payload(error, "invalid channel payload");
    }
    out->has_http_response = false;
    out->http_status = 0;
    if (cursor != end) {
        uint16_t version = 0;
        uint16_t status = 0;
        uint8_t redirected = 0;
        uint8_t reserved = 0;
        const uint8_t* status_text_ptr = nullptr;
        size_t status_text_len = 0;
        const uint8_t* url_ptr = nullptr;
        size_t url_len = 0;
        if (!fetch_upgrade_metadata_allowed(capabilities) || selected_protocol_len != 0 ||
            !p::read_u16(&cursor, end, &version) || version != 1 ||
            !p::read_u16(&cursor, end, &status) || !read_view_byte(&cursor, end, &redirected) ||
            redirected > 1 || !read_view_byte(&cursor, end, &reserved) || reserved != 0 ||
            !read_view_span_u16(&cursor, end, p::kMaxChannelHttpStatusTextBytes, &status_text_ptr,
                                &status_text_len) ||
            !read_view_span_u16(&cursor, end, p::kMaxUrlBytes, &url_ptr, &url_len) ||
            !validate_http_headers_span(&cursor, end)) {
            return reject_view_payload(error, "invalid channel payload");
        }
        if (!(status == 101 || (status >= 200 && status <= 599)) ||
            !http_field_value_span(status_text_ptr, status_text_len) || url_len == 0 ||
            !http_field_value_span(url_ptr, url_len)) {
            return reject_view_payload(error, "invalid channel payload");
        }
        out->has_http_response = true;
        out->http_status = status;
    }
    if (cursor != end || out->channel_id == 0 ||
        out->accepted_max_message_bytes < p::kMinMessageBytes ||
        out->accepted_max_message_bytes > p::kMaxMessageBytes) {
        return reject_view_payload(error, "invalid channel payload");
    }
    return true;
}

struct RejectView {
    uint64_t dial_id = 0;
    uint32_t channel_id = 0;
    uint32_t reason_code = 0;
};

bool parse_reject_view(const uint8_t* data, size_t size, RejectView* out, std::string* error) {
    namespace p = protocol;
    if (!data || !out) {
        return reject_view_payload(error, "invalid channel payload");
    }
    const uint8_t* cursor = data;
    const uint8_t* end = data + size;
    if (!p::read_u64(&cursor, end, &out->dial_id) || !p::read_u32(&cursor, end, &out->channel_id) ||
        !p::read_u32(&cursor, end, &out->reason_code) ||
        !read_view_span_u16(&cursor, end, p::kMaxDiagnosticBytes, nullptr, nullptr) ||
        cursor != end || out->reason_code > 9) {
        return reject_view_payload(error, "invalid channel payload");
    }
    return true;
}

struct CloseView {
    uint32_t channel_id = 0;
    uint8_t close_kind = 0;
    uint8_t flags = 0;
    uint16_t code = 0;
    bool reason_empty = true;
};

bool parse_close_view(const uint8_t* data, size_t size, CloseView* out, std::string* error) {
    namespace p = protocol;
    if (!data || !out) {
        return reject_view_payload(error, "invalid channel payload");
    }
    const uint8_t* cursor = data;
    const uint8_t* end = data + size;
    uint16_t reason_size = 0;
    if (!p::read_u32(&cursor, end, &out->channel_id) ||
        !read_view_byte(&cursor, end, &out->close_kind) ||
        !read_view_byte(&cursor, end, &out->flags) || !p::read_u16(&cursor, end, &out->code) ||
        !p::read_u16(&cursor, end, &reason_size) || reason_size > p::kMaxCloseReasonBytes ||
        static_cast<size_t>(end - cursor) < reason_size) {
        return reject_view_payload(error, "invalid channel payload");
    }
    cursor += reason_size;
    if (cursor != end) {
        return reject_view_payload(error, "invalid channel payload");
    }
    if ((out->flags & ~p::kCloseFlagCodePresent) != 0 || out->close_kind > p::kCloseFinal) {
        return reject_view_payload(error, "invalid close code");
    }
    const bool code_present = (out->flags & p::kCloseFlagCodePresent) != 0;
    if ((code_present && out->code == 0) || (!code_present && out->code != 0)) {
        return reject_view_payload(error, "invalid close code");
    }
    if (!code_present && out->close_kind != p::kCloseTransport && reason_size != 0) {
        return reject_view_payload(error, "invalid channel payload");
    }
    if (code_present) {
        if (out->close_kind == p::kCloseTransport) {
            if (out->code != 1006 && out->code != 1015) {
                return reject_view_payload(error, "invalid close code");
            }
        } else if (!p::is_sendable_close_code(out->code)) {
            return reject_view_payload(error, "invalid close code");
        }
    }
    out->reason_empty = (reason_size == 0);
    return true;
}

} // namespace

ChannelRegistry::ChannelRegistry() : options_() {}

ChannelRegistry::ChannelRegistry(const Options& options) : options_(options) {}

// ---- wire stream ----------------------------------------------------

ChannelRegistry::ApplyResult ChannelRegistry::validate(ChannelSide from,
                                                       const protocol::Frame& frame) const {
    namespace p = protocol;
    ApplyResult result;
    if (expired_) {
        result.error = "channel confirmation timeout";
        return result;
    }
    if (!hello_seen_) {
        if (frame.version != p::kVersion) {
            result.error = "unsupported protocol version";
            return result;
        }
        if (frame.type != p::kHello || from != ChannelSide::Host) {
            result.error = "first frame must be HELLO";
            return result;
        }
        uint32_t caps = 0;
        return validate_hello(frame, &caps);
    }
    if (frame.version != wire_version_) {
        result.error = "unsupported protocol version";
        return result;
    }
    if (frame.type == p::kHello) {
        result.error = "duplicate HELLO";
        return result;
    }
    if (frame.type >= p::kChannelOpen && frame.type <= p::kConnectionLifetime &&
        frame.request_id != 0) {
        result.error = "invalid channel payload";
        return result;
    }
    if (!ready_seen_) {
        if (frame.type != p::kReady || from != ChannelSide::Worker) {
            result.error = "expected READY";
            return result;
        }
        uint32_t caps = 0;
        return validate_ready(frame, &caps);
    }
    switch (frame.type) {
    case p::kReady:
        result.error = "duplicate READY";
        return result;
    case p::kChannelOpen: {
        ChannelEntry entry;
        return validate_open(from, frame, &entry);
    }
    case p::kChannelAccept: {
        uint64_t dial_id = 0;
        ChannelEntry entry;
        return validate_accept(from, frame, &dial_id, &entry);
    }
    case p::kChannelReject: {
        uint64_t dial_id = 0;
        return validate_reject(from, frame, &dial_id);
    }
    case p::kChannelData: {
        uint32_t id = 0;
        uint64_t msg_bytes = 0, accum = 0, res_after = 0;
        return validate_data(from, frame, &id, &msg_bytes, &accum, &res_after);
    }
    case p::kChannelCredit: {
        uint32_t id = 0;
        ChannelSide beneficiary = ChannelSide::Host;
        uint64_t credit_after = 0;
        return validate_credit(from, frame, &id, &beneficiary, &credit_after);
    }
    case p::kChannelHalfClose: {
        uint32_t id = 0;
        return validate_half_close(from, frame, &id);
    }
    case p::kChannelClose: {
        uint32_t id = 0;
        uint8_t close_kind = 0;
        bool confirm_transport = false;
        return validate_close(from, frame, &id, &close_kind, &confirm_transport);
    }
    case p::kChannelCancel: {
        p::ChannelCancelPayload cancel;
        return validate_cancel(from, frame, &cancel);
    }
    case p::kChannelAck: {
        p::ChannelAckPayload ack;
        return validate_ack(from, frame, &ack);
    }
    case p::kConnectionLifetime: {
        p::ConnectionLifetimePayload lifetime;
        return validate_connection_lifetime(from, frame, &lifetime);
    }
    case p::kRequestHead: {
        bool is_upgrade = false;
        ChannelEntry entry;
        return validate_request_head(from, frame, &is_upgrade, &entry);
    }
    case p::kResponseHead: {
        bool is_upgrade = false;
        uint32_t channel_id = 0;
        uint64_t max_msg_bytes = 0;
        return validate_response_head(from, frame, &is_upgrade, &channel_id, &max_msg_bytes);
    }
    default:
        result.accepted = true; // carriage frames pass through
        return result;
    }
}

ChannelRegistry::ApplyResult ChannelRegistry::apply(ChannelSide from,
                                                    const protocol::Frame& frame) {
    namespace p = protocol;
    ApplyResult result;
    if (expired_) {
        result.error = "channel confirmation timeout";
        return result;
    }
    if (!hello_seen_) {
        if (frame.version != p::kVersion) {
            result.error = "unsupported protocol version";
            return result;
        }
        if (frame.type != p::kHello || from != ChannelSide::Host) {
            result.error = "first frame must be HELLO";
            return result;
        }
        return apply_hello(frame);
    }
    if (frame.version != wire_version_) {
        result.error = "unsupported protocol version";
        return result;
    }
    if (frame.type == p::kHello) {
        result.error = "duplicate HELLO";
        return result;
    }
    if (frame.type >= p::kChannelOpen && frame.type <= p::kConnectionLifetime &&
        frame.request_id != 0) {
        result.error = "invalid channel payload";
        return result;
    }
    if (!ready_seen_) {
        if (frame.type != p::kReady || from != ChannelSide::Worker) {
            result.error = "expected READY";
            return result;
        }
        return apply_ready(frame);
    }
    switch (frame.type) {
    case p::kReady:
        result.error = "duplicate READY";
        return result;
    case p::kChannelOpen:
        return apply_open(from, frame);
    case p::kChannelAccept:
        return apply_accept(from, frame);
    case p::kChannelReject:
        return apply_reject(from, frame);
    case p::kChannelData:
        return apply_data(from, frame);
    case p::kChannelCredit:
        return apply_credit(from, frame);
    case p::kChannelHalfClose:
        return apply_half_close(from, frame);
    case p::kChannelClose:
        return apply_close(from, frame);
    case p::kChannelCancel:
        return apply_cancel(from, frame);
    case p::kChannelAck:
        return apply_ack(from, frame);
    case p::kConnectionLifetime:
        return apply_connection_lifetime(from, frame);
    case p::kRequestHead:
        return apply_request_head(from, frame);
    case p::kResponseHead:
        return apply_response_head(from, frame);
    default:
        result.accepted = true; // carriage frames pass through
        return result;
    }
}

ChannelRegistry::ApplyResult ChannelRegistry::validate_hello(const protocol::Frame& frame,
                                                             uint32_t* out_caps) const {
    namespace p = protocol;
    ApplyResult result;
    if (frame.payload.size() < p::kHelloV4TailSize) {
        result.error = "invalid hello capabilities";
        return result;
    }
    const uint8_t* tail = frame.payload.data() + frame.payload.size() - p::kHelloV4TailSize;
    const uint32_t caps = p::load_u32_at(tail);
    const uint32_t reserved = p::load_u32_at(tail + 4);
    if (reserved != 0 || !p::capabilities_satisfy_closure(caps)) {
        result.error = "invalid hello capabilities";
        return result;
    }
    *out_caps = caps;
    result.accepted = true;
    return result;
}

ChannelRegistry::ApplyResult ChannelRegistry::apply_hello(const protocol::Frame& frame) {
    uint32_t caps = 0;
    const ApplyResult result = validate_hello(frame, &caps);
    if (!result.accepted) {
        return result;
    }
    announced_[static_cast<int>(ChannelSide::Host)] = caps;
    hello_seen_ = true;
    wire_version_ = frame.version;
    return result;
}

ChannelRegistry::ApplyResult ChannelRegistry::validate_ready(const protocol::Frame& frame,
                                                             uint32_t* out_caps) const {
    namespace p = protocol;
    ApplyResult result;
    if (frame.payload.size() < p::kHelloV4TailSize) {
        result.error = "invalid hello capabilities";
        return result;
    }
    const uint8_t* tail = frame.payload.data() + frame.payload.size() - p::kHelloV4TailSize;
    const uint32_t caps = p::load_u32_at(tail);
    const uint32_t reserved = p::load_u32_at(tail + 4);
    if (reserved != 0 || !p::capabilities_satisfy_closure(caps)) {
        result.error = "invalid hello capabilities";
        return result;
    }
    *out_caps = caps;
    result.accepted = true;
    return result;
}

ChannelRegistry::ApplyResult ChannelRegistry::apply_ready(const protocol::Frame& frame) {
    uint32_t caps = 0;
    const ApplyResult result = validate_ready(frame, &caps);
    if (!result.accepted) {
        return result;
    }
    announced_[static_cast<int>(ChannelSide::Worker)] = caps;
    effective_caps_ = announced_[0] & announced_[1];
    ready_seen_ = true;
    return result;
}

const ChannelEntry* ChannelRegistry::live_entry(uint32_t channel_id, std::string* error) const {
    std::map<uint32_t, ChannelEntry>::const_iterator it = channels_.find(channel_id);
    if (it == channels_.end() || phase_terminal(it->second.phase)) {
        if (error) {
            *error = "unknown channel";
        }
        return nullptr;
    }
    return &it->second;
}

ChannelEntry* ChannelRegistry::live_entry(uint32_t channel_id, std::string* error) {
    std::map<uint32_t, ChannelEntry>::iterator it = channels_.find(channel_id);
    if (it == channels_.end() || phase_terminal(it->second.phase)) {
        if (error) {
            *error = "unknown channel";
        }
        return nullptr;
    }
    return &it->second;
}

void ChannelRegistry::release_entry_reservations(const ChannelEntry& entry) {
    for (int side = 0; side < 2; ++side) {
        if (entry.direction[side].message_open) {
            // reserved bytes return to the aggregate budget
            reassembly_reserved_ -= entry.direction[side].message_bytes;
        }
    }
}

void ChannelRegistry::mark_terminal(ChannelEntry* entry, ChannelPhase phase) {
    if (phase_terminal(entry->phase)) {
        return;
    }
    release_entry_reservations(*entry);
    const uint32_t id = entry->channel_id;
    (void)phase;
    channels_.erase(id);
    terminal_deadlines_.erase(id);
}

void ChannelRegistry::release_direction(ChannelEntry* entry, int side) {
    ChannelDirection& direction = entry->direction[side];
    if (direction.message_open)
        reassembly_reserved_ -= direction.message_bytes;
    direction.message_open = false;
    direction.message_bytes = 0;
}

bool ChannelRegistry::terminal_complete(const ChannelEntry& entry) const {
    bool requested = false;
    for (int side = 0; side < 2; ++side) {
        if (entry.direction[side].terminal_sent) {
            requested = true;
            if (!entry.direction[side].terminal_acked)
                return false;
        }
    }
    return requested;
}

ChannelRegistry::ApplyResult ChannelRegistry::validate_open(ChannelSide from,
                                                            const protocol::Frame& f,
                                                            ChannelEntry* out_entry) const {
    namespace p = protocol;
    ApplyResult result;
    if (!has_capability(p::kCapDuplexChannel)) {
        result.error = "channel frame without capability";
        return result;
    }
    if (from != ChannelSide::Worker) {
        result.error = "channel open direction";
        return result;
    }
    OpenView open;
    if (!parse_open_view(f.payload.data(), f.payload.size(), &open, &result.error,
                         effective_caps_)) {
        return result;
    }
    if (open.channel_id != 0 || open.dial_id == 0) {
        result.error = "channel open direction";
        return result;
    }
    if (open.dial_id <= last_dial_id_) {
        result.error = "channel sequence";
        return result;
    }
    for (const auto& channel : channels_) {
        if (channel.second.dial_id == open.dial_id) {
            result.error = "channel sequence";
            return result;
        }
    }
    // Bound pending correlation state as well as admitted channels.
    if (pending_dials_.size() >= options_.max_channels) {
        result.error = "channel sequence";
        return result;
    }
    // Refused dials hold only bounded correlation state until REJECT;
    // they reserve no live channel or message buffer. This lets the
    // host send a legal rejection without admitting an over-budget dial.
    const bool tail_owner_denied =
        open.owner_kind == p::kOwnerTailTask && !options_.allow_tail_task_owner;
    if (tail_owner_denied || live_count() >= options_.max_channels ||
        std::min(open.max_message_bytes, options_.max_message_bytes) >
            options_.reassembly_budget_bytes) {
        result.dial_should_reject = true;
        result.dial_reject_reason =
            tail_owner_denied ? 0  // unspecified: unsupported owner without kCapModuleWorker
                              : 8; // resource-limits
    }
    ChannelEntry entry;
    entry.channel_id = 0;
    entry.dial_id = open.dial_id;
    entry.owner_kind = open.owner_kind;
    entry.channel_kind = open.channel_kind;
    entry.fetch_upgrade = open.channel_kind == p::kChannelKindFetchUpgrade;
    entry.owner_request_id = open.owner_request_id;
    entry.max_message_bytes = std::min(open.max_message_bytes, options_.max_message_bytes);
    entry.phase = ChannelPhase::Dialing;
    *out_entry = entry;
    result.accepted = true;
    return result;
}

ChannelRegistry::ApplyResult ChannelRegistry::apply_open(ChannelSide from,
                                                         const protocol::Frame& f) {
    ChannelEntry entry;
    const ApplyResult result = validate_open(from, f, &entry);
    if (!result.accepted) {
        return result;
    }
    PendingDial pending;
    pending.entry = entry;
    pending.must_reject = result.dial_should_reject;
    pending.deadline = deadline_after(clock_ms_, options_.dial_timeout_ms);
    pending_dials_.emplace(entry.dial_id, pending);
    last_dial_id_ = entry.dial_id;
    return result;
}

bool ChannelRegistry::pending_dial(uint64_t id, ChannelEntry* entry, bool* cancelled,
                                   bool* unresolved) const {
    auto found = pending_dials_.find(id);
    if (found == pending_dials_.end())
        return false;
    if (entry)
        *entry = found->second.entry;
    if (cancelled)
        *cancelled = found->second.cancelled;
    if (unresolved)
        *unresolved = found->second.result == PendingDial::Unresolved;
    return true;
}

bool ChannelRegistry::dial_must_reject(uint64_t id, uint32_t* reason) const {
    auto found = pending_dials_.find(id);
    if (found == pending_dials_.end() || !found->second.must_reject)
        return false;
    if (reason)
        *reason = (found->second.entry.owner_kind == protocol::kOwnerTailTask &&
                   !options_.allow_tail_task_owner)
                      ? 0
                      : 8;
    return true;
}

ChannelRegistry::ApplyResult ChannelRegistry::validate_accept(ChannelSide from,
                                                              const protocol::Frame& f,
                                                              uint64_t* out_dial_id,
                                                              ChannelEntry* out_entry) const {
    namespace p = protocol;
    ApplyResult result;
    if (!has_capability(p::kCapDuplexChannel)) {
        result.error = "channel frame without capability";
        return result;
    }
    if (from != ChannelSide::Host) {
        result.error = "channel open direction";
        return result;
    }
    AcceptView accept;
    if (!parse_accept_view(f.payload.data(), f.payload.size(), &accept, &result.error,
                           effective_caps_)) {
        return result;
    }
    auto it = pending_dials_.find(accept.dial_id);
    if (it == pending_dials_.end()) {
        result.error = "unknown channel";
        return result;
    }
    ChannelEntry entry = it->second.entry;
    // Optional metadata belongs to a particular negotiated fetch OPEN.
    // It must neither disappear from that result nor attach to an ordinary
    // WebSocket dial, even when both endpoints support the capability.
    if (entry.fetch_upgrade != accept.has_http_response) {
        result.error = "invalid channel payload";
        return result;
    }
    if (it->second.must_reject || it->second.result != PendingDial::Unresolved ||
        (it->second.cancelled && options_.local_side == ChannelSide::Host)) {
        result.error = "channel sequence";
        return result;
    }
    if (accept.channel_id <= last_channel_id_) {
        result.error = "channel sequence";
        return result;
    }
    entry.channel_id = accept.channel_id;
    if (entry.fetch_upgrade) {
        entry.http_status = accept.http_status;
        entry.channel_kind = static_cast<uint8_t>(
            accept.http_status == 101 ? p::kChannelKindWebSocket : p::kChannelKindHttpBody);
    }
    entry.max_message_bytes = std::min(entry.max_message_bytes, accept.accepted_max_message_bytes);
    const bool confirm = has_capability(p::kCapChannelConfirm);
    entry.phase = confirm ? ChannelPhase::AwaitingAck : ChannelPhase::Open;
    if (it->second.cancelled) {
        entry.phase = ChannelPhase::Cancelling;
        entry.direction[1].terminal_sent = true;
    }
    *out_dial_id = accept.dial_id;
    *out_entry = entry;
    result.discard = it->second.cancelled;
    result.accepted = true;
    return result;
}

ChannelRegistry::ApplyResult ChannelRegistry::apply_accept(ChannelSide from,
                                                           const protocol::Frame& f) {
    uint64_t dial_id = 0;
    ChannelEntry entry;
    const ApplyResult result = validate_accept(from, f, &dial_id, &entry);
    if (!result.accepted) {
        return result;
    }
    auto it = pending_dials_.find(dial_id);
    const bool confirm = has_capability(protocol::kCapChannelConfirm);
    channels_.emplace(entry.channel_id, entry);
    last_channel_id_ = entry.channel_id;
    if (confirm) {
        it->second.entry = entry;
        it->second.result = PendingDial::Accepted;
        if (!it->second.cancelled)
            it->second.deadline = deadline_after(clock_ms_, options_.close_timeout_ms);
    } else {
        pending_dials_.erase(it);
    }
    return result;
}

ChannelRegistry::ApplyResult ChannelRegistry::validate_reject(ChannelSide from,
                                                              const protocol::Frame& f,
                                                              uint64_t* out_dial_id) const {
    namespace p = protocol;
    ApplyResult result;
    if (!has_capability(p::kCapDuplexChannel)) {
        result.error = "channel frame without capability";
        return result;
    }
    if (from != ChannelSide::Host) {
        result.error = "channel open direction";
        return result;
    }
    RejectView reject;
    if (!parse_reject_view(f.payload.data(), f.payload.size(), &reject, &result.error)) {
        return result;
    }
    auto it = pending_dials_.find(reject.dial_id);
    if (it == pending_dials_.end()) {
        result.error = "unknown channel";
        return result;
    }
    if (reject.channel_id != 0) {
        result.error = "invalid channel payload";
        return result;
    }
    if (it->second.result != PendingDial::Unresolved ||
        (it->second.cancelled && options_.local_side == ChannelSide::Host)) {
        result.error = "channel sequence";
        return result;
    }
    *out_dial_id = reject.dial_id;
    result.discard = it->second.cancelled;
    result.accepted = true;
    return result;
}

ChannelRegistry::ApplyResult ChannelRegistry::apply_reject(ChannelSide from,
                                                           const protocol::Frame& f) {
    uint64_t dial_id = 0;
    const ApplyResult result = validate_reject(from, f, &dial_id);
    if (!result.accepted) {
        return result;
    }
    auto it = pending_dials_.find(dial_id);
    if (has_capability(protocol::kCapChannelConfirm)) {
        it->second.result = PendingDial::Rejected;
        if (!it->second.cancelled)
            it->second.deadline = deadline_after(clock_ms_, options_.close_timeout_ms);
    } else {
        pending_dials_.erase(it);
    }
    return result;
}

ChannelRegistry::ApplyResult
ChannelRegistry::validate_data(ChannelSide from, const protocol::Frame& f, uint32_t* out_id,
                               uint64_t* out_message_bytes, uint64_t* out_accumulated,
                               uint64_t* out_reserved_after) const {
    namespace p = protocol;
    ApplyResult result;
    if (!has_capability(p::kCapDuplexChannel)) {
        result.error = "channel frame without capability";
        return result;
    }
    uint32_t id = 0;
    if (!p::decode_channel_data_id(f.payload.data(), f.payload.size(), &id, &result.error)) {
        return result;
    }
    const ChannelEntry* entry = live_entry(id, &result.error);
    if (entry == nullptr) {
        return result;
    }
    if (entry->phase != ChannelPhase::Open && entry->phase != ChannelPhase::Closing &&
        entry->phase != ChannelPhase::Cancelling) {
        result.error = "channel sequence";
        return result;
    }
    const int side = static_cast<int>(from);
    if (entry->direction[side].close_sent || entry->direction[side].half_closed ||
        entry->direction[side].terminal_sent || entry->direction[side].terminal_ack_sent ||
        (from == options_.local_side && entry->phase == ChannelPhase::Cancelling)) {
        result.error = "channel sequence";
        return result;
    }
    result.discard = entry->phase == ChannelPhase::Cancelling;
    const uint64_t message_bytes = f.payload.size() - sizeof(uint32_t);
    const bool start = (f.flags & p::kFlagStart) != 0;
    const bool text = (f.flags & p::kFlagChanText) != 0;
    if (entry->channel_kind == p::kChannelKindHttpBody &&
        (from != ChannelSide::Host || text || entry->http_status == 204 ||
         entry->http_status == 205 || entry->http_status == 304)) {
        result.error = "channel sequence";
        return result;
    }
    const ChannelDirection& sender = entry->direction[side];
    // fragmentation first, then cap, then credit (the reference
    // sequence order from T05)
    if (!start && !sender.message_open) {
        result.error = "fragmentation";
        return result;
    }
    if (start && sender.message_open) {
        result.error = "fragmentation";
        return result;
    }
    uint64_t accumulated = 0;
    if (!checked_add_u64(start ? 0 : sender.message_bytes, message_bytes, &accumulated)) {
        result.error = "message size exceeded";
        return result;
    }
    if (accumulated > entry->max_message_bytes) {
        result.error = "message size exceeded";
        return result;
    }
    if (!start && text != sender.message_text) {
        result.error = "fragmentation";
        return result;
    }
    if (sender.credit < message_bytes) {
        result.error = "channel credit underflow";
        return result;
    }
    // reserve BEFORE mutating: the aggregate reassembly budget must
    // cover every held fragment; a completed message releases its
    // accumulated bytes on the spot
    uint64_t after = 0;
    if (!checked_add_u64(reassembly_reserved_, message_bytes, &after) ||
        after > options_.reassembly_budget_bytes) {
        result.error = "message size exceeded";
        return result;
    }
    *out_id = id;
    *out_message_bytes = message_bytes;
    *out_accumulated = accumulated;
    *out_reserved_after = after;
    result.accepted = true;
    return result;
}

ChannelRegistry::ApplyResult ChannelRegistry::apply_data(ChannelSide from,
                                                         const protocol::Frame& f) {
    namespace p = protocol;
    uint32_t id = 0;
    uint64_t message_bytes = 0;
    uint64_t accumulated = 0;
    uint64_t after = 0;
    const ApplyResult result = validate_data(from, f, &id, &message_bytes, &accumulated, &after);
    if (!result.accepted) {
        return result;
    }
    ChannelEntry* entry = live_entry(id, nullptr);
    const int side = static_cast<int>(from);
    const bool start = (f.flags & p::kFlagStart) != 0;
    const bool end = (f.flags & p::kFlagEnd) != 0;
    const bool text = (f.flags & p::kFlagChanText) != 0;
    ChannelDirection& sender = entry->direction[side];
    reassembly_reserved_ = after;
    sender.credit -= message_bytes;
    if (start) {
        sender.message_open = true;
        sender.message_text = text;
        sender.message_bytes = message_bytes;
    } else {
        sender.message_bytes = accumulated;
    }
    if (end) {
        sender.message_open = false;
        reassembly_reserved_ -= sender.message_bytes;
        bytes_reassembled_ += sender.message_bytes;
        sender.message_bytes = 0;
        ++messages_completed_;
    }
    return result;
}

ChannelRegistry::ApplyResult
ChannelRegistry::validate_credit(ChannelSide from, const protocol::Frame& f, uint32_t* out_id,
                                 ChannelSide* out_beneficiary, uint64_t* out_credit_after) const {
    namespace p = protocol;
    ApplyResult result;
    if (!has_capability(p::kCapDuplexChannel)) {
        result.error = "channel frame without capability";
        return result;
    }
    p::ChannelCreditPayload grant;
    if (!p::decode_channel_credit(f.payload.data(), f.payload.size(), &grant, &result.error)) {
        return result;
    }
    const ChannelEntry* entry = live_entry(grant.channel_id, &result.error);
    if (entry == nullptr) {
        return result;
    }
    if (entry->channel_kind == p::kChannelKindHttpBody && from != ChannelSide::Worker) {
        result.error = "channel sequence";
        return result;
    }
    const ChannelDirection& emitter = entry->direction[static_cast<int>(from)];
    if (entry->phase == ChannelPhase::AwaitingAck || entry->phase == ChannelPhase::Pending ||
        emitter.close_sent || emitter.terminal_sent || emitter.terminal_ack_sent ||
        (from == options_.local_side && entry->phase == ChannelPhase::Cancelling)) {
        result.error = "channel sequence";
        return result;
    }
    result.discard = entry->phase == ChannelPhase::Cancelling;
    const ChannelSide beneficiary =
        from == ChannelSide::Host ? ChannelSide::Worker : ChannelSide::Host;
    uint64_t after = 0;
    if (!checked_add_u64(entry->direction[static_cast<int>(beneficiary)].credit, grant.credit,
                         &after)) {
        result.error = "channel credit overflow";
        return result;
    }
    *out_id = grant.channel_id;
    *out_beneficiary = beneficiary;
    *out_credit_after = after;
    result.accepted = true;
    return result;
}

ChannelRegistry::ApplyResult ChannelRegistry::apply_credit(ChannelSide from,
                                                           const protocol::Frame& f) {
    uint32_t id = 0;
    ChannelSide beneficiary = ChannelSide::Host;
    uint64_t after = 0;
    const ApplyResult result = validate_credit(from, f, &id, &beneficiary, &after);
    if (!result.accepted) {
        return result;
    }
    ChannelEntry* entry = live_entry(id, nullptr);
    entry->direction[static_cast<int>(beneficiary)].credit = after;
    return result;
}

ChannelRegistry::ApplyResult ChannelRegistry::validate_half_close(ChannelSide from,
                                                                  const protocol::Frame& f,
                                                                  uint32_t* out_id) const {
    namespace p = protocol;
    ApplyResult result;
    if (!has_capability(p::kCapHalfClose)) {
        result.error = "channel frame without capability";
        return result;
    }
    uint32_t id = 0;
    if (!p::decode_channel_data_id(f.payload.data(), f.payload.size(), &id, &result.error) ||
        f.payload.size() != sizeof(uint32_t)) {
        result.error = "invalid channel payload";
        return result;
    }
    const ChannelEntry* entry = live_entry(id, &result.error);
    if (entry == nullptr) {
        return result;
    }
    const int side = static_cast<int>(from);
    if (entry->channel_kind == p::kChannelKindHttpBody ||
        (entry->phase != ChannelPhase::Open && entry->phase != ChannelPhase::Closing &&
         entry->phase != ChannelPhase::Cancelling) ||
        entry->direction[side].half_closed || entry->direction[side].close_sent ||
        entry->direction[side].terminal_sent || entry->direction[side].terminal_ack_sent ||
        (from == options_.local_side && entry->phase == ChannelPhase::Cancelling) ||
        entry->direction[side].message_open) {
        result.error = "channel sequence";
        return result;
    }
    *out_id = id;
    result.accepted = true;
    return result;
}

ChannelRegistry::ApplyResult ChannelRegistry::apply_half_close(ChannelSide from,
                                                               const protocol::Frame& f) {
    uint32_t id = 0;
    const ApplyResult result = validate_half_close(from, f, &id);
    if (!result.accepted) {
        return result;
    }
    ChannelEntry* entry = live_entry(id, nullptr);
    const int side = static_cast<int>(from);
    entry->direction[side].half_closed = true;
    if (!has_capability(protocol::kCapChannelConfirm) && entry->phase != ChannelPhase::Cancelling &&
        (entry->direction[0].half_closed || entry->direction[0].close_sent) &&
        (entry->direction[1].half_closed || entry->direction[1].close_sent)) {
        mark_terminal(entry, ChannelPhase::Closed);
    }
    return result;
}

ChannelRegistry::ApplyResult
ChannelRegistry::validate_close(ChannelSide from, const protocol::Frame& f, uint32_t* out_id,
                                uint8_t* out_close_kind, bool* out_confirm_transport) const {
    namespace p = protocol;
    ApplyResult result;
    if (!has_capability(p::kCapDuplexChannel)) {
        result.error = "channel frame without capability";
        return result;
    }
    CloseView close;
    if (!parse_close_view(f.payload.data(), f.payload.size(), &close, &result.error)) {
        return result;
    }
    if (close.close_kind == p::kCloseFinal && !has_capability(p::kCapChannelCloseFinal)) {
        result.error = "channel frame without capability";
        return result;
    }
    const ChannelEntry* entry = live_entry(close.channel_id, &result.error);
    if (entry == nullptr) {
        return result;
    }
    const int side = static_cast<int>(from);
    if (entry->channel_kind == p::kChannelKindHttpBody &&
        (from != ChannelSide::Host ||
         (close.close_kind != p::kCloseFinal && close.close_kind != p::kCloseTransport) ||
         (close.close_kind == p::kCloseFinal &&
          (entry->direction[side].message_open || close.flags || close.code ||
           !close.reason_empty)))) {
        result.error = "channel sequence";
        return result;
    }
    const bool confirm_transport =
        (close.close_kind == p::kCloseTransport || close.close_kind == p::kCloseFinal) &&
        has_capability(p::kCapChannelConfirm);
    if (entry->direction[side].close_sent || entry->direction[side].terminal_sent ||
        entry->direction[side].terminal_ack_sent || entry->phase == ChannelPhase::AwaitingAck ||
        (from == options_.local_side && entry->phase == ChannelPhase::Cancelling)) {
        result.error = "channel sequence";
        return result;
    }
    *out_id = close.channel_id;
    *out_close_kind = close.close_kind;
    *out_confirm_transport = confirm_transport;
    result.accepted = true;
    return result;
}

ChannelRegistry::ApplyResult ChannelRegistry::apply_close(ChannelSide from,
                                                          const protocol::Frame& f) {
    namespace p = protocol;
    uint32_t id = 0;
    uint8_t close_kind = 0;
    bool confirm_transport = false;
    const ApplyResult result = validate_close(from, f, &id, &close_kind, &confirm_transport);
    if (!result.accepted) {
        return result;
    }
    ChannelEntry* entry = live_entry(id, nullptr);
    const int side = static_cast<int>(from);
    const bool other_closed =
        has_capability(p::kCapChannelConfirm)
            ? entry->direction[1 - side].close_sent
            : (entry->direction[1 - side].close_sent || entry->direction[1 - side].half_closed);
    if (confirm_transport) {
        // Allocate deadline node BEFORE mutating *entry or releasing direction.
        terminal_deadlines_.emplace(entry->channel_id,
                                    deadline_after(clock_ms_, options_.close_timeout_ms));
        entry->direction[side].close_sent = true;
        release_direction(entry, side);
        entry->direction[side].terminal_sent = true;
        entry->direction[side].terminal_kind = p::kAckTransportClose;
        entry->phase = ChannelPhase::Cancelling;
    } else if (close_kind == p::kCloseTransport ||
               (entry->phase != ChannelPhase::Cancelling && other_closed)) {
        entry->direction[side].close_sent = true;
        release_direction(entry, side);
        mark_terminal(entry, ChannelPhase::Closed);
    } else {
        // Close ends only its SENDER's stream. The opposite direction
        // may still contain a fragmented message queued before it knew
        // about this Close (RFC 6455 sections 5.1 and 5.5.1).
        terminal_deadlines_.emplace(entry->channel_id,
                                    deadline_after(clock_ms_, options_.close_timeout_ms));
        entry->direction[side].close_sent = true;
        release_direction(entry, side);
        if (entry->phase != ChannelPhase::Cancelling)
            entry->phase = ChannelPhase::Closing;
    }
    return result;
}

ChannelRegistry::ApplyResult
ChannelRegistry::validate_cancel(ChannelSide from, const protocol::Frame& f,
                                 protocol::ChannelCancelPayload* out_cancel) const {
    namespace p = protocol;
    ApplyResult result;
    if (!has_capability(p::kCapDuplexChannel)) {
        result.error = "channel frame without capability";
        return result;
    }
    p::ChannelCancelPayload cancel;
    if (!p::decode_channel_cancel(f.payload.data(), f.payload.size(), &cancel, &result.error)) {
        return result;
    }
    if (cancel.channel_id == 0) {
        if (!has_capability(p::kCapChannelConfirm)) {
            result.error = "channel frame without capability";
            return result;
        }
        if (from != ChannelSide::Worker) {
            result.error = "channel open direction";
            return result;
        }
        auto dial = pending_dials_.find(cancel.dial_id);
        if (dial == pending_dials_.end()) {
            result.error = "unknown channel";
            return result;
        }
        if (dial->second.cancelled || (options_.local_side == ChannelSide::Worker &&
                                       dial->second.result != PendingDial::Unresolved)) {
            result.error = "channel sequence";
            return result;
        }
        if (dial->second.result == PendingDial::Accepted &&
            channels_.find(dial->second.entry.channel_id) == channels_.end()) {
            result.error = "unknown channel";
            return result;
        }
        *out_cancel = cancel;
        result.accepted = true;
        return result;
    }
    const ChannelEntry* entry = live_entry(cancel.channel_id, &result.error);
    if (entry == nullptr) {
        return result;
    }
    if (has_capability(p::kCapChannelConfirm)) {
        const int side = static_cast<int>(from);
        if (entry->phase == ChannelPhase::AwaitingAck || entry->direction[side].terminal_sent ||
            entry->direction[side].terminal_ack_sent || entry->direction[side].close_sent) {
            result.error = "channel sequence";
            return result;
        }
    }
    *out_cancel = cancel;
    result.accepted = true;
    return result;
}

ChannelRegistry::ApplyResult ChannelRegistry::apply_cancel(ChannelSide from,
                                                           const protocol::Frame& f) {
    namespace p = protocol;
    p::ChannelCancelPayload cancel;
    const ApplyResult result = validate_cancel(from, f, &cancel);
    if (!result.accepted) {
        return result;
    }
    if (cancel.channel_id == 0) {
        auto dial = pending_dials_.find(cancel.dial_id);
        dial->second.cancelled = true;
        dial->second.deadline = deadline_after(clock_ms_, options_.close_timeout_ms);
        if (dial->second.result == PendingDial::Accepted) {
            ChannelEntry& entry = channels_.at(dial->second.entry.channel_id);
            entry.phase = ChannelPhase::Cancelling;
            entry.direction[1].terminal_sent = true;
        }
        return result;
    }
    ChannelEntry* entry = live_entry(cancel.channel_id, nullptr);
    if (!has_capability(p::kCapChannelConfirm)) {
        mark_terminal(entry, ChannelPhase::Cancelled);
    } else {
        const int side = static_cast<int>(from);
        // Allocate deadline node BEFORE mutating *entry or releasing direction.
        terminal_deadlines_.emplace(entry->channel_id,
                                    deadline_after(clock_ms_, options_.close_timeout_ms));
        entry->direction[side].terminal_sent = true;
        entry->direction[side].terminal_kind = p::kAckCancel;
        entry->direction[side].terminal_reason = cancel.terminal_reason;
        release_direction(entry, side);
        entry->phase = ChannelPhase::Cancelling;
    }
    return result;
}

ChannelRegistry::ApplyResult
ChannelRegistry::validate_ack(ChannelSide from, const protocol::Frame& f,
                              protocol::ChannelAckPayload* out_ack) const {
    namespace p = protocol;
    ApplyResult result;
    if (!has_capability(p::kCapChannelConfirm)) {
        result.error = "channel frame without capability";
        return result;
    }
    p::ChannelAckPayload ack;
    if (!p::decode_channel_ack(f.payload.data(), f.payload.size(), &ack, &result.error))
        return result;
    if (ack.kind == p::kAckDialResult || (ack.kind == p::kAckCancel && ack.dial_id != 0)) {
        if ((ack.kind == p::kAckDialResult && from != ChannelSide::Worker) ||
            (ack.kind == p::kAckCancel && from != ChannelSide::Host)) {
            result.error = "channel open direction";
            return result;
        }
        auto dial = pending_dials_.find(ack.dial_id);
        if (dial == pending_dials_.end()) {
            result.error = "unknown channel";
            return result;
        }
        const PendingDial& pending = dial->second;
        if (ack.kind == p::kAckDialResult) {
            const uint32_t expected =
                pending.result == PendingDial::Accepted ? pending.entry.channel_id : 0;
            if (pending.cancelled || pending.result == PendingDial::Unresolved ||
                ack.channel_id != expected) {
                result.error = "channel sequence";
                return result;
            }
            if (expected != 0 && !live_entry(expected, &result.error)) {
                return result;
            }
        } else {
            if (!pending.cancelled) {
                result.error = "channel sequence";
                return result;
            }
            if (pending.result == PendingDial::Accepted &&
                !live_entry(pending.entry.channel_id, &result.error)) {
                return result;
            }
        }
    } else {
        const ChannelEntry* entry = live_entry(ack.channel_id, &result.error);
        if (!entry)
            return result;
        const int side = static_cast<int>(from);
        const ChannelDirection& requester = entry->direction[1 - side];
        if (!requester.terminal_sent || requester.terminal_acked ||
            requester.terminal_kind != ack.kind) {
            result.error = "channel sequence";
            return result;
        }
    }
    *out_ack = ack;
    result.accepted = true;
    return result;
}

ChannelRegistry::ApplyResult ChannelRegistry::apply_ack(ChannelSide from,
                                                        const protocol::Frame& f) {
    namespace p = protocol;
    p::ChannelAckPayload ack;
    const ApplyResult result = validate_ack(from, f, &ack);
    if (!result.accepted) {
        return result;
    }
    if (ack.kind == p::kAckDialResult || (ack.kind == p::kAckCancel && ack.dial_id != 0)) {
        auto dial = pending_dials_.find(ack.dial_id);
        const PendingDial& pending = dial->second;
        if (ack.kind == p::kAckDialResult) {
            const uint32_t expected =
                pending.result == PendingDial::Accepted ? pending.entry.channel_id : 0;
            if (expected != 0)
                channels_.at(expected).phase = ChannelPhase::Open;
        } else if (pending.result == PendingDial::Accepted) {
            ChannelEntry* entry = live_entry(pending.entry.channel_id, nullptr);
            mark_terminal(entry, ChannelPhase::Cancelled);
        }
        pending_dials_.erase(dial);
    } else {
        ChannelEntry* entry = live_entry(ack.channel_id, nullptr);
        const int side = static_cast<int>(from);
        ChannelDirection& requester = entry->direction[1 - side];
        requester.terminal_acked = true;
        entry->direction[side].terminal_ack_sent = true;
        release_direction(entry, side);
        if (terminal_complete(*entry))
            mark_terminal(entry, ChannelPhase::Cancelled);
    }
    return result;
}

ChannelRegistry::ApplyResult ChannelRegistry::validate_connection_lifetime(
    ChannelSide from, const protocol::Frame& f,
    protocol::ConnectionLifetimePayload* out_lifetime) const {
    namespace p = protocol;
    ApplyResult result;
    if (!has_capability(p::kCapConnectionLifetime)) {
        result.error = "channel frame without capability";
        return result;
    }
    if (from != ChannelSide::Worker || f.flags || f.request_id) {
        result.error = "invalid connection lifetime";
        return result;
    }
    p::ConnectionLifetimePayload lifetime;
    if (!p::decode_connection_lifetime(f.payload.data(), f.payload.size(), &lifetime,
                                       &result.error))
        return result;
    if (lifetime.retained) {
        const auto found = channels_.find(lifetime.channel_id);
        if (found == channels_.end() || found->second.dial_id ||
            found->second.owner_kind != p::kOwnerDuplexConnection ||
            !found->second.direction[0].terminal_sent ||
            found->second.direction[0].terminal_acked ||
            found->second.direction[0].terminal_kind != p::kAckCancel ||
            found->second.direction[0].terminal_reason != p::kCancelDisconnect ||
            retained_owners_.count(lifetime.channel_id) ||
            uint64_t(retained_owners_.size()) >= uint64_t(options_.max_channels) * 2) {
            result.error = "invalid connection lifetime";
            return result;
        }
    } else {
        if (retained_owners_.find(lifetime.channel_id) == retained_owners_.end()) {
            result.error = "invalid connection lifetime";
            return result;
        }
    }
    *out_lifetime = lifetime;
    result.accepted = true;
    return result;
}

ChannelRegistry::ApplyResult ChannelRegistry::apply_connection_lifetime(ChannelSide from,
                                                                        const protocol::Frame& f) {
    protocol::ConnectionLifetimePayload lifetime;
    const ApplyResult result = validate_connection_lifetime(from, f, &lifetime);
    if (!result.accepted) {
        return result;
    }
    if (lifetime.retained) {
        retained_owners_.insert(lifetime.channel_id);
    } else {
        retained_owners_.erase(lifetime.channel_id);
    }
    return result;
}

ChannelRegistry::ApplyResult ChannelRegistry::validate_request_head(ChannelSide from,
                                                                    const protocol::Frame& f,
                                                                    bool* out_is_upgrade,
                                                                    ChannelEntry* out_entry) const {
    namespace p = protocol;
    ApplyResult result;
    if ((f.flags & p::kFlagRequestUpgrade) == 0) {
        *out_is_upgrade = false;
        result.accepted = true; // ordinary request, not upgrade
        return result;
    }
    if (!has_capability(p::kCapUpgrade)) {
        result.error = "channel frame without capability";
        return result;
    }
    if (from != ChannelSide::Host) {
        result.error = "invalid upgrade response";
        return result;
    }
    p::UpgradeTail tail;
    if (!p::decode_upgrade_head(f, &tail, &result.error)) {
        return result;
    }
    if (tail.channel_id <= last_channel_id_) {
        result.error = "channel sequence";
        return result;
    }
    if (live_count() >= options_.max_channels ||
        std::min(tail.max_message_bytes, options_.max_message_bytes) >
            options_.reassembly_budget_bytes) {
        // reservation impossible under the budgets: the host must not
        // have offered the upgrade; treat as a wire violation
        result.error = "channel sequence";
        return result;
    }
    ChannelEntry entry;
    entry.channel_id = tail.channel_id;
    entry.owner_kind = p::kOwnerHandshake;
    entry.owner_request_id = f.request_id;
    entry.max_message_bytes = std::min(tail.max_message_bytes, options_.max_message_bytes);
    entry.phase = ChannelPhase::Pending;
    *out_is_upgrade = true;
    *out_entry = entry;
    result.accepted = true;
    return result;
}

ChannelRegistry::ApplyResult ChannelRegistry::apply_request_head(ChannelSide from,
                                                                 const protocol::Frame& f) {
    bool is_upgrade = false;
    ChannelEntry entry;
    const ApplyResult result = validate_request_head(from, f, &is_upgrade, &entry);
    if (!result.accepted || !is_upgrade) {
        return result;
    }
    channels_.emplace(entry.channel_id, entry);
    last_channel_id_ = entry.channel_id;
    return result;
}

ChannelRegistry::ApplyResult
ChannelRegistry::validate_response_head(ChannelSide from, const protocol::Frame& f,
                                        bool* out_is_upgrade, uint32_t* out_channel_id,
                                        uint64_t* out_max_message_bytes) const {
    namespace p = protocol;
    ApplyResult result;
    const bool upgrade_flag = (f.flags & p::kFlagResponseUpgrade) != 0;
    const bool fixed_body = (f.flags & p::kFlagResponseFixedBody) != 0;
    if (!upgrade_flag) {
        *out_is_upgrade = false;
        if (f.payload.size() < sizeof(uint32_t)) {
            result.accepted = true; // carriage response, pass through
            return result;
        }
        const uint16_t status = p::load_u16_at(f.payload.data());
        if (status == 101) {
            result.error = "invalid upgrade response";
            return result;
        }
        result.accepted = true;
        return result;
    }
    if (!has_capability(p::kCapUpgrade)) {
        result.error = "channel frame without capability";
        return result;
    }
    if (from != ChannelSide::Worker || fixed_body) {
        result.error = "invalid upgrade response";
        return result;
    }
    if (f.payload.size() < sizeof(uint32_t) + sizeof(uint32_t) + sizeof(uint64_t)) {
        result.error = "invalid channel payload";
        return result;
    }
    const uint16_t status = p::load_u16_at(f.payload.data());
    if (status != 101) {
        result.error = "invalid upgrade response";
        return result;
    }
    p::UpgradeTail tail;
    if (!p::decode_upgrade_head(f, &tail, &result.error)) {
        return result;
    }
    const ChannelEntry* entry = live_entry(tail.channel_id, &result.error);
    if (entry == nullptr) {
        return result;
    }
    *out_is_upgrade = true;
    *out_channel_id = tail.channel_id;
    *out_max_message_bytes = tail.max_message_bytes;
    if (entry->phase == ChannelPhase::Cancelling && entry->owner_kind == p::kOwnerHandshake &&
        entry->owner_request_id == f.request_id && from == ChannelSide::Worker &&
        entry->direction[0].terminal_sent) {
        result.accepted = true;
        result.discard = true;
        return result;
    }
    if (entry->phase != ChannelPhase::Pending || entry->owner_request_id != f.request_id) {
        result.error = "unknown channel";
        return result;
    }
    result.accepted = true;
    return result;
}

ChannelRegistry::ApplyResult ChannelRegistry::apply_response_head(ChannelSide from,
                                                                  const protocol::Frame& f) {
    namespace p = protocol;
    bool is_upgrade = false;
    uint32_t channel_id = 0;
    uint64_t max_message_bytes = 0;
    const ApplyResult result =
        validate_response_head(from, f, &is_upgrade, &channel_id, &max_message_bytes);
    if (!result.accepted) {
        return result;
    }
    if (!is_upgrade) {
        if (f.payload.size() >= sizeof(uint32_t) && !channels_.empty()) {
            // A non-101 answer to an upgrade-flagged request releases the
            // pending reservation for the same request id (contract §2).
            teardown_handshake(f.request_id);
        }
        return result;
    }
    ChannelEntry* entry = live_entry(channel_id, nullptr);
    if (result.discard) {
        entry->max_message_bytes = std::min(entry->max_message_bytes, max_message_bytes);
        return result;
    }
    // the single handshake -> duplex ownership handover (§3.4)
    entry->owner_kind = p::kOwnerDuplexConnection;
    entry->max_message_bytes = std::min(entry->max_message_bytes, max_message_bytes);
    entry->phase = ChannelPhase::Open;
    return result;
}

bool ChannelRegistry::apply_non_upgrade_response_head(uint16_t version, uint64_t request_id,
                                                      uint16_t status, size_t payload_size) {
    if (expired_ || !hello_seen_ || !ready_seen_ || version != wire_version_) {
        return false;
    }
    if (payload_size >= sizeof(uint32_t) && status == 101) {
        return false;
    }
    if (!channels_.empty()) {
        teardown_handshake(request_id);
    }
    return true;
}

// ---- lifecycle --------------------------------------------------------

void ChannelRegistry::teardown_handshake(uint64_t request_id) {
    for (auto it = channels_.begin(); it != channels_.end();) {
        if (it->second.phase == ChannelPhase::Pending && it->second.owner_request_id == request_id)
            it = channels_.erase(it);
        else
            ++it;
    }
}

void ChannelRegistry::teardown_all(uint32_t terminal_reason) {
    (void)terminal_reason;
    std::map<uint32_t, ChannelEntry> live;
    live.swap(channels_);
    for (std::map<uint32_t, ChannelEntry>::iterator it = live.begin(); it != live.end(); ++it) {
        if (!phase_terminal(it->second.phase)) {
            release_entry_reservations(it->second);
        }
    }
    pending_dials_.clear();
    terminal_deadlines_.clear();
    retained_owners_.clear();
}

void ChannelRegistry::teardown_channel(uint32_t channel_id, uint32_t terminal_reason) {
    (void)terminal_reason;
    std::map<uint32_t, ChannelEntry>::iterator it = channels_.find(channel_id);
    if (it == channels_.end()) {
        return; // idempotent for unknown/terminal ids
    }
    if (!phase_terminal(it->second.phase)) {
        release_entry_reservations(it->second);
    }
    channels_.erase(it);
    terminal_deadlines_.erase(channel_id);
    for (auto dial = pending_dials_.begin(); dial != pending_dials_.end();) {
        if (dial->second.result == PendingDial::Accepted &&
            dial->second.entry.channel_id == channel_id) {
            dial = pending_dials_.erase(dial);
        } else {
            ++dial;
        }
    }
}

bool ChannelRegistry::advance_time(uint64_t elapsed_ms) {
    if (expired_)
        return false;
    uint64_t after = 0;
    clock_ms_ = checked_add_u64(clock_ms_, elapsed_ms, &after)
                    ? after
                    : std::numeric_limits<uint64_t>::max();
    for (const auto& dial : pending_dials_) {
        if (clock_ms_ >= dial.second.deadline)
            expired_ = true;
    }
    for (const auto& terminal : terminal_deadlines_) {
        if (clock_ms_ >= terminal.second)
            expired_ = true;
    }
    if (expired_)
        teardown_all(protocol::kCancelTimeout);
    return !expired_;
}

// ---- queries -----------------------------------------------------------

bool ChannelRegistry::find(uint32_t channel_id, ChannelEntry* out) const {
    std::map<uint32_t, ChannelEntry>::const_iterator it = channels_.find(channel_id);
    if (it == channels_.end() || phase_terminal(it->second.phase)) {
        return false;
    }
    if (out) {
        *out = it->second;
    }
    return true;
}

bool ChannelRegistry::register_authority(uint32_t id, const ChannelAuthority& authority) {
    auto found = channels_.find(id);
    if (found == channels_.end() || found->second.authority_registered ||
        phase_terminal(found->second.phase))
        return false;
    found->second.authority = authority;
    found->second.authority_registered = true;
    return true;
}

size_t ChannelRegistry::live_count() const {
    size_t count = channels_.size();
    for (const auto& dial : pending_dials_) {
        if (dial.second.result == PendingDial::Unresolved && !dial.second.must_reject)
            ++count;
    }
    return count;
}

} // namespace workerlet
