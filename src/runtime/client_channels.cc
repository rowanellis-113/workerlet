#include "runtime/client_internal.h"
#include "runtime/client_channel_state.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace workerlet {
namespace detail {

void sync_channel_clock_arm(workerlet_worker* worker) {
    if (!worker->channel_registry_live) {
        worker->channel_clock_active = false;
        return;
    }
    if (worker->channel_registry.has_active_deadlines()) {
        if (!worker->channel_clock_active) {
            worker->channel_clock = std::chrono::steady_clock::now();
            worker->channel_clock_active = true;
        }
    } else {
        worker->channel_clock_active = false;
    }
}

workerlet_result advance_channel_clock(workerlet_worker* worker) {
    if (!worker->channel_registry_live || worker->closed || worker->inspector_paused)
        return WORKERLET_OK;
    if (!worker->channel_registry.has_active_deadlines()) {
        worker->channel_clock_active = false;
        return WORKERLET_OK;
    }
    const auto now = std::chrono::steady_clock::now();
    if (!worker->channel_clock_active) {
        worker->channel_clock = now;
        worker->channel_clock_active = true;
        return WORKERLET_OK;
    }
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(now - worker->channel_clock);
    if (elapsed.count() <= 0)
        return WORKERLET_OK;
    worker->channel_clock += elapsed;
    if (worker->channel_registry.advance_time(static_cast<uint64_t>(elapsed.count()))) {
        if (!worker->channel_registry.has_active_deadlines()) {
            worker->channel_clock_active = false;
        }
        return WORKERLET_OK;
    }
    // A missing barrier invalidates this IPC stream; dropping only the
    // channel record would make a queued acknowledgement unsafe to read.
    close_worker_transport(worker, false);
    return WORKERLET_PROTOCOL_ERROR;
}

} // namespace detail
} // namespace workerlet

namespace {

using workerlet::protocol::append_string16;
using workerlet::protocol::append_string32;

// Shared precondition: a live v4 channel registry (spawn_ex with the
// negotiated DUPLEX|A2 bits). Inputs are validated and COPIED before
// any frame is queued; nothing borrows caller memory past the return.
workerlet_result channel_abi_readiness(workerlet_worker* worker) {
    if (!worker)
        return WORKERLET_INVALID_ARGUMENT;
    if (worker->closed)
        return WORKERLET_CLOSED;
    if (!worker->channel_registry_live)
        return WORKERLET_PROTOCOL_ERROR;
    const auto clock_result = workerlet::detail::advance_channel_clock(worker);
    if (clock_result != WORKERLET_OK)
        return clock_result;
    return worker->protocol_ready ? WORKERLET_OK : WORKERLET_WOULD_BLOCK;
}

workerlet_result apply_and_queue_host(workerlet_worker* worker, workerlet::protocol::Frame* frame) {
    // Validate against the registry FIRST without copying or mutating state,
    // preserving WORKERLET_PROTOCOL_ERROR precedence over WORKERLET_WOULD_BLOCK.
    frame->version = workerlet::protocol::kVersion;
    if (!worker->channel_registry.validate(workerlet::ChannelSide::Host, *frame).accepted) {
        return WORKERLET_PROTOCOL_ERROR;
    }
    if (!worker || worker->closed) {
        return WORKERLET_CLOSED;
    }
    std::vector<uint8_t> wire(0);
    if (!workerlet::protocol::encode(*frame, &wire)) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    const size_t wire_size = wire.size();
    if (worker->inspector_enabled) {
        if (!workerlet::detail::inspector_runtime_window_allows(worker, frame->type, wire_size,
                                                                1)) {
            return WORKERLET_WOULD_BLOCK;
        }
        if (frame->type != workerlet::protocol::kShutdown) {
            const size_t queued = workerlet::detail::inspector_runtime_queued_bytes(worker);
            if (wire_size > worker->max_queued_bytes ||
                queued > worker->max_queued_bytes - wire_size) {
                return WORKERLET_WOULD_BLOCK;
            }
        }
        worker->runtime_lane.emplace_back();
        try {
            if (!worker->channel_registry.apply(workerlet::ChannelSide::Host, *frame).accepted) {
                worker->runtime_lane.pop_back();
                return WORKERLET_PROTOCOL_ERROR;
            }
        } catch (...) {
            worker->runtime_lane.pop_back();
            throw;
        }
        workerlet_worker::OutboundFrame& outbound = worker->runtime_lane.back();
        outbound.type = frame->type;
        outbound.request_id = frame->request_id;
        outbound.accounts_runtime_window =
            worker->protocol_ready && frame->type != workerlet::protocol::kShutdown;
        outbound.wire.swap(wire);
        worker->runtime_lane_bytes += wire_size;
        if (outbound.accounts_runtime_window) {
            worker->runtime_tx_bytes_total += wire_size;
            worker->runtime_tx_frames_total += 1;
        }
    } else {
        const size_t queued = worker->write_buffer.size() - worker->write_offset;
        if (wire_size > worker->max_queued_bytes || queued > worker->max_queued_bytes - wire_size) {
            return WORKERLET_WOULD_BLOCK;
        }
        if (worker->write_offset &&
            (worker->write_offset >= worker->write_buffer.size() / 2 ||
             worker->write_buffer.size() > worker->max_queued_bytes - wire_size)) {
            worker->write_buffer.erase(worker->write_buffer.begin(),
                                       worker->write_buffer.begin() + worker->write_offset);
            worker->write_offset = 0;
        }
        worker->write_buffer.reserve(worker->write_buffer.size() + wire_size);
        if (!worker->channel_registry.apply(workerlet::ChannelSide::Host, *frame).accepted) {
            return WORKERLET_PROTOCOL_ERROR;
        }
        const size_t prev_size = worker->write_buffer.size();
        worker->write_buffer.resize(prev_size + wire_size);
        std::memcpy(worker->write_buffer.data() + prev_size, wire.data(), wire_size);
    }
    workerlet::detail::sync_channel_clock_arm(worker);
    if (frame->type == workerlet::protocol::kChannelAccept) {
        worker->announced_channel_id = workerlet::protocol::load_u32_at(frame->payload.data() + 8);
    }
    return WORKERLET_OK;
}

} // namespace

// ---------------------------------------------------------------------
// FetchRPC v4 A2 channel ABI (T07); see runtime.h for the frozen
// contract of each entry point.
// ---------------------------------------------------------------------

extern "C" {

workerlet_result workerlet_channel_event_init_sized(workerlet_channel_event* event,
                                                    uint32_t caller_size) {
    workerlet::abi::clear_error();
    if (!event || caller_size < offsetof(workerlet_channel_event, kind) + sizeof(uint32_t)) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    workerlet_channel_event initialized = {};
    initialized.struct_size = caller_size;
    initialized.version = WORKERLET_CHANNEL_EVENT_VERSION;
    std::memcpy(event, &initialized, std::min<size_t>(caller_size, sizeof(initialized)));
    return WORKERLET_OK;
}

workerlet_result workerlet_channel_event_decode(const workerlet_event* event,
                                                workerlet_channel_event* out,
                                                uint32_t caller_size) {
    workerlet::abi::clear_error();
    if (!event || !out || event->struct_size != sizeof(*event) ||
        (event->payload.size != 0 && event->payload.data == nullptr)) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    if (event->type < WORKERLET_EVENT_CHANNEL_DIAL || event->type > WORKERLET_EVENT_CHANNEL_ACK) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    if (caller_size < offsetof(workerlet_channel_event, kind) + sizeof(uint32_t)) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    const size_t write_size = caller_size < sizeof(*out) ? caller_size : sizeof(*out);
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            workerlet_channel_event decoded = {};
            workerlet_channel_event* view = &decoded;
            view->struct_size = caller_size;
            view->version = WORKERLET_CHANNEL_EVENT_VERSION;
            view->kind = static_cast<uint32_t>(event->type);

            namespace p = workerlet::protocol;
            const uint8_t* data = event->payload.data;
            const size_t size = event->payload.size;
            std::string error("");
            switch (event->type) {
            case WORKERLET_EVENT_CHANNEL_DIAL: {
                p::ChannelOpenPayload open;
                if (!p::decode_channel_open(data, size, &open, &error)) {
                    return WORKERLET_PROTOCOL_ERROR;
                }
                view->dial_id = open.dial_id;
                view->owner_kind = open.owner_kind;
                // borrow INTO the event payload: the fixed A2 open prefix is
                // 32 bytes, then u32 url_size, then the url bytes (the local
                // decode struct dies with this frame)
                if (size < 36 + open.url.size()) {
                    return WORKERLET_PROTOCOL_ERROR;
                }
                view->url.data = data + 36;
                view->url.size = open.url.size();
                break;
            }
            case WORKERLET_EVENT_CHANNEL_DATA: {
                uint32_t id = 0;
                if (!p::decode_channel_data_id(data, size, &id, &error)) {
                    return WORKERLET_PROTOCOL_ERROR;
                }
                view->channel_id = id;
                view->message.data = data + sizeof(uint32_t);
                view->message.size = size - sizeof(uint32_t);
                break;
            }
            case WORKERLET_EVENT_CHANNEL_CREDIT: {
                p::ChannelCreditPayload grant;
                if (!p::decode_channel_credit(data, size, &grant, &error)) {
                    return WORKERLET_PROTOCOL_ERROR;
                }
                view->channel_id = grant.channel_id;
                view->credit = grant.credit;
                break;
            }
            case WORKERLET_EVENT_CHANNEL_HALF_CLOSE: {
                uint32_t id = 0;
                if (!p::decode_channel_data_id(data, size, &id, &error) ||
                    size != sizeof(uint32_t)) {
                    return WORKERLET_PROTOCOL_ERROR;
                }
                view->channel_id = id;
                break;
            }
            case WORKERLET_EVENT_CHANNEL_CLOSE: {
                p::ChannelClosePayload close;
                if (!p::decode_channel_close(data, size, &close, &error)) {
                    return WORKERLET_PROTOCOL_ERROR;
                }
                view->channel_id = close.channel_id;
                view->close_kind = close.close_kind;
                view->code = (close.flags & p::kCloseFlagCodePresent) != 0 ? close.code : 0;
                view->diagnostic.data = data + 10;
                view->diagnostic.size = close.reason.size();
                break;
            }
            case WORKERLET_EVENT_CHANNEL_CANCEL: {
                p::ChannelCancelPayload cancel;
                if (!p::decode_channel_cancel(data, size, &cancel, &error)) {
                    return WORKERLET_PROTOCOL_ERROR;
                }
                view->channel_id = cancel.channel_id;
                view->dial_id = cancel.dial_id;
                break;
            }
            case WORKERLET_EVENT_CHANNEL_ACK: {
                p::ChannelAckPayload ack;
                if (!p::decode_channel_ack(data, size, &ack, &error))
                    return WORKERLET_PROTOCOL_ERROR;
                view->channel_id = ack.channel_id;
                view->dial_id = ack.dial_id;
                break;
            }
            default:
                return WORKERLET_INVALID_ARGUMENT;
            }
            std::memcpy(out, &decoded, write_size);
            return WORKERLET_OK;
        },
        "workerlet_channel_event_decode: out of memory",
        "workerlet_channel_event_decode: internal error");
}

workerlet_result workerlet_channel_cancel_reason(const workerlet_event* event,
                                                 uint32_t* out_reason) {
    workerlet::abi::clear_error();
    if (!event || !out_reason || event->struct_size != sizeof(*event) ||
        event->type != WORKERLET_EVENT_CHANNEL_CANCEL ||
        (!event->payload.data && event->payload.size)) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            workerlet::protocol::ChannelCancelPayload cancel;
            std::string error("");
            if (!workerlet::protocol::decode_channel_cancel(event->payload.data,
                                                            event->payload.size, &cancel, &error))
                return WORKERLET_PROTOCOL_ERROR;
            *out_reason = cancel.terminal_reason;
            return WORKERLET_OK;
        },
        "workerlet_channel_cancel_reason: out of memory",
        "workerlet_channel_cancel_reason: internal error");
}

workerlet_result workerlet_channel_ack_kind(const workerlet_event* event, uint32_t* out_kind) {
    workerlet::abi::clear_error();
    if (!event || !out_kind || event->struct_size != sizeof(*event) ||
        event->type != WORKERLET_EVENT_CHANNEL_ACK || (!event->payload.data && event->payload.size))
        return WORKERLET_INVALID_ARGUMENT;
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            workerlet::protocol::ChannelAckPayload ack;
            std::string error("");
            if (!workerlet::protocol::decode_channel_ack(event->payload.data, event->payload.size,
                                                         &ack, &error))
                return WORKERLET_PROTOCOL_ERROR;
            *out_kind = ack.kind;
            return WORKERLET_OK;
        },
        "workerlet_channel_ack_kind: out of memory", "workerlet_channel_ack_kind: internal error");
}

workerlet_result workerlet_worker_channel_confirm(workerlet_worker* worker, uint32_t channel_id,
                                                  uint64_t dial_id, uint32_t kind) {
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            const auto readiness = channel_abi_readiness(worker);
            if (readiness != WORKERLET_OK)
                return readiness;
            workerlet::protocol::ChannelAckPayload ack;
            ack.channel_id = channel_id;
            ack.dial_id = dial_id;
            ack.kind = kind;
            workerlet::protocol::Frame frame;
            frame.type = workerlet::protocol::kChannelAck;
            if (!workerlet::protocol::encode_channel_ack(ack, &frame.payload))
                return WORKERLET_INVALID_ARGUMENT;
            return apply_and_queue_host(worker, &frame);
        },
        "workerlet_worker_channel_confirm: out of memory",
        "workerlet_worker_channel_confirm: internal error");
}

workerlet_result workerlet_worker_channel_send(workerlet_worker* worker, uint32_t channel_id,
                                               const uint8_t* data, size_t size, uint32_t flags) {
    workerlet::abi::clear_error();
    const workerlet_result readiness = channel_abi_readiness(worker);
    if (readiness != WORKERLET_OK)
        return readiness;
    if (channel_id == 0 || (size && !data) ||
        size > workerlet::protocol::kMaxPayloadSize - sizeof(uint32_t) ||
        (flags & ~(WORKERLET_CHANNEL_FLAG_START | WORKERLET_CHANNEL_FLAG_END |
                   WORKERLET_CHANNEL_FLAG_TEXT)) != 0) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            workerlet::protocol::Frame frame;
            frame.type = workerlet::protocol::kChannelData;
            frame.flags = flags;
            workerlet::protocol::append_u32(&frame.payload, channel_id);
            if (size)
                frame.payload.insert(frame.payload.end(), data, data + size);
            return apply_and_queue_host(worker, &frame);
        },
        "workerlet_worker_channel_send: out of memory",
        "workerlet_worker_channel_send: internal error");
}

workerlet_result workerlet_worker_channel_grant(workerlet_worker* worker, uint32_t channel_id,
                                                uint64_t credit) {
    workerlet::abi::clear_error();
    const workerlet_result readiness = channel_abi_readiness(worker);
    if (readiness != WORKERLET_OK)
        return readiness;
    if (channel_id == 0 || credit == 0) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            workerlet::protocol::Frame frame;
            frame.type = workerlet::protocol::kChannelCredit;
            workerlet::protocol::ChannelCreditPayload grant;
            grant.channel_id = channel_id;
            grant.credit = credit;
            if (!workerlet::protocol::encode_channel_credit(grant, &frame.payload)) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            return apply_and_queue_host(worker, &frame);
        },
        "workerlet_worker_channel_grant: out of memory",
        "workerlet_worker_channel_grant: internal error");
}

workerlet_result workerlet_worker_channel_half_close(workerlet_worker* worker,
                                                     uint32_t channel_id) {
    workerlet::abi::clear_error();
    const workerlet_result readiness = channel_abi_readiness(worker);
    if (readiness != WORKERLET_OK)
        return readiness;
    if (channel_id == 0) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    if ((worker->protocol_capabilities & worker->worker_capabilities &
         workerlet::protocol::kCapHalfClose) == 0) {
        return WORKERLET_PROTOCOL_ERROR;
    }
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            workerlet::protocol::Frame frame;
            frame.type = workerlet::protocol::kChannelHalfClose;
            workerlet::protocol::append_u32(&frame.payload, channel_id);
            return apply_and_queue_host(worker, &frame);
        },
        "workerlet_worker_channel_half_close: out of memory",
        "workerlet_worker_channel_half_close: internal error");
}

workerlet_result workerlet_worker_channel_close(workerlet_worker* worker, uint32_t channel_id,
                                                uint16_t code, const char* reason) {
    return workerlet_worker_channel_close_ex(worker, channel_id, 0, code, reason);
}

workerlet_result workerlet_worker_channel_close_ex(workerlet_worker* worker, uint32_t channel_id,
                                                   uint32_t kind, uint16_t code,
                                                   const char* reason) {
    return workerlet_worker_channel_close_bytes(worker, channel_id, kind, code,
                                                reinterpret_cast<const uint8_t*>(reason),
                                                reason ? std::strlen(reason) : 0);
}

workerlet_result workerlet_worker_channel_close_bytes(workerlet_worker* worker, uint32_t channel_id,
                                                      uint32_t kind, uint16_t code,
                                                      const uint8_t* reason, size_t reason_size) {
    workerlet::abi::clear_error();
    const workerlet_result readiness = channel_abi_readiness(worker);
    if (readiness != WORKERLET_OK)
        return readiness;
    if (channel_id == 0 || (reason_size && !reason) ||
        (kind != 2 && code == 0 && reason_size != 0) ||
        reason_size > workerlet::protocol::kMaxCloseReasonBytes) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            workerlet::protocol::ChannelClosePayload close;
            if (kind > workerlet::protocol::kCloseFinal)
                return WORKERLET_INVALID_ARGUMENT;
            close.close_kind = static_cast<uint8_t>(kind);
            close.channel_id = channel_id;
            close.flags = code == 0 ? 0 : workerlet::protocol::kCloseFlagCodePresent;
            close.code = code;
            if (reason_size)
                close.reason.assign(reinterpret_cast<const char*>(reason), reason_size);
            workerlet::protocol::Frame frame;
            frame.type = workerlet::protocol::kChannelClose;
            if (!workerlet::protocol::encode_channel_close(close, &frame.payload)) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            return apply_and_queue_host(worker, &frame);
        },
        "workerlet_worker_channel_close: out of memory",
        "workerlet_worker_channel_close: internal error");
}

workerlet_result workerlet_worker_channel_cancel(workerlet_worker* worker, uint32_t channel_id,
                                                 uint32_t reason) {
    workerlet::abi::clear_error();
    const workerlet_result readiness = channel_abi_readiness(worker);
    if (readiness != WORKERLET_OK)
        return readiness;
    if (channel_id == 0 || reason > WORKERLET_CANCEL_REASON_PROTOCOL_VIOLATION) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    for (auto it = worker->staged_upgrades.begin(); it != worker->staged_upgrades.end(); ++it) {
        if (it->second.channel_id == channel_id) {
            worker->channel_registry.teardown_channel(channel_id, reason);
            worker->staged_upgrades.erase(it);
            return WORKERLET_OK; // the reservation was never announced to the peer
        }
    }
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            workerlet::protocol::ChannelCancelPayload cancel;
            cancel.channel_id = channel_id;
            cancel.terminal_reason = reason;
            workerlet::protocol::Frame frame;
            frame.type = workerlet::protocol::kChannelCancel;
            if (!workerlet::protocol::encode_channel_cancel(cancel, &frame.payload)) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            return apply_and_queue_host(worker, &frame);
        },
        "workerlet_worker_channel_cancel: out of memory",
        "workerlet_worker_channel_cancel: internal error");
}

workerlet_result workerlet_worker_upgrade_begin(workerlet_worker* worker, uint64_t request_id,
                                                uint32_t channel_id, uint64_t max_message_bytes) {
    workerlet::abi::clear_error();
    const workerlet_result readiness = channel_abi_readiness(worker);
    if (readiness != WORKERLET_OK)
        return readiness;
    if (request_id == 0 || channel_id == 0 ||
        max_message_bytes < workerlet::protocol::kMinMessageBytes ||
        max_message_bytes > workerlet::protocol::kMaxMessageBytes) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    if (!worker->protocol_ready)
        return WORKERLET_WOULD_BLOCK;
    if (worker->requests.contains(request_id) || worker->staged_upgrades.count(request_id)) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            workerlet::protocol::Frame probe;
            probe.version = workerlet::protocol::kVersion;
            probe.type = workerlet::protocol::kRequestHead;
            probe.flags = workerlet::protocol::kFlagRequestUpgrade;
            probe.request_id = request_id;
            // Reserve off-wire using a complete head; the caller supplies the
            // actual method, URL and headers through begin_request afterwards.
            const char method[] = "GET";
            const char url[] = "https://reservation.invalid/";
            append_string16(&probe.payload, reinterpret_cast<const uint8_t*>(method), 3);
            append_string32(&probe.payload, reinterpret_cast<const uint8_t*>(url), sizeof(url) - 1);
            workerlet::protocol::append_u16(&probe.payload, 0);
            workerlet::protocol::UpgradeTail tail;
            tail.channel_id = channel_id;
            tail.max_message_bytes = max_message_bytes;
            workerlet::protocol::encode_upgrade_tail(tail, &probe.payload);
            if (!worker->channel_registry.validate(workerlet::ChannelSide::Host, probe).accepted) {
                return WORKERLET_PROTOCOL_ERROR;
            }
            const auto staged = worker->staged_upgrades.emplace(request_id, tail);
            try {
                if (!worker->channel_registry.apply(workerlet::ChannelSide::Host, probe).accepted) {
                    if (staged.second) {
                        worker->staged_upgrades.erase(staged.first);
                    }
                    return WORKERLET_PROTOCOL_ERROR;
                }
            } catch (...) {
                if (staged.second) {
                    worker->staged_upgrades.erase(staged.first);
                }
                throw;
            }
            workerlet::detail::sync_channel_clock_arm(worker);
            return WORKERLET_OK;
        },
        "workerlet_worker_upgrade_begin: out of memory",
        "workerlet_worker_upgrade_begin: internal error");
}

workerlet_result workerlet_worker_dial_accept(workerlet_worker* worker, uint64_t dial_id,
                                              uint32_t channel_id, uint64_t max_message_bytes,
                                              const char* selected_protocol) {
    workerlet::abi::clear_error();
    const workerlet_result readiness = channel_abi_readiness(worker);
    if (readiness != WORKERLET_OK)
        return readiness;
    if (dial_id == 0 || channel_id == 0 ||
        max_message_bytes < workerlet::protocol::kMinMessageBytes ||
        max_message_bytes > workerlet::protocol::kMaxMessageBytes) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    const size_t protocol_size = selected_protocol != nullptr ? std::strlen(selected_protocol) : 0;
    if (protocol_size > workerlet::protocol::kMaxProtocolBytes) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            workerlet::protocol::ChannelAcceptPayload accept;
            accept.dial_id = dial_id;
            accept.channel_id = channel_id;
            accept.accepted_max_message_bytes = max_message_bytes;
            accept.selected_protocol.assign(selected_protocol != nullptr ? selected_protocol : "",
                                            protocol_size);
            workerlet::protocol::Frame frame;
            frame.type = workerlet::protocol::kChannelAccept;
            if (!workerlet::protocol::encode_channel_accept(accept, &frame.payload)) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            return apply_and_queue_host(worker, &frame);
        },
        "workerlet_worker_dial_accept: out of memory",
        "workerlet_worker_dial_accept: internal error");
}

workerlet_result
workerlet_worker_dial_accept_http(workerlet_worker* worker, uint64_t dial_id, uint32_t channel_id,
                                  uint64_t max_message_bytes,
                                  const workerlet_fetch_upgrade_response* response) {
    workerlet::abi::clear_error();
    namespace p = workerlet::protocol;
    const workerlet_result readiness = channel_abi_readiness(worker);
    if (readiness != WORKERLET_OK)
        return readiness;
    const uint32_t capabilities = worker->channel_registry.effective_capabilities();
    if (!(capabilities & p::kCapFetchUpgrade))
        return WORKERLET_PROTOCOL_ERROR;
    if (!response || response->struct_size < sizeof(*response) ||
        response->version != WORKERLET_FETCH_UPGRADE_RESPONSE_VERSION || dial_id == 0 ||
        channel_id == 0 || max_message_bytes < p::kMinMessageBytes ||
        max_message_bytes > p::kMaxMessageBytes ||
        (response->status != 101 && (response->status < 200 || response->status > 599)) ||
        response->redirected > 1 ||
        response->status_text.size > p::kMaxChannelHttpStatusTextBytes || response->url.size == 0 ||
        response->url.size > p::kMaxUrlBytes ||
        (!response->status_text.data && response->status_text.size) || !response->url.data ||
        response->header_count > p::kMaxChannelHttpHeaders ||
        (!response->headers && response->header_count)) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    size_t header_bytes = 2;
    for (size_t index = 0; index < response->header_count; ++index) {
        const workerlet_header& header = response->headers[index];
        if (header.name.size == 0 || header.name.size > UINT16_MAX ||
            header.value.size > UINT16_MAX || !header.name.data ||
            (!header.value.data && header.value.size))
            return WORKERLET_INVALID_ARGUMENT;
        const size_t encoded = 4 + header.name.size + header.value.size;
        if (encoded > p::kMaxChannelHttpHeaderBytes - header_bytes)
            return WORKERLET_INVALID_ARGUMENT;
        header_bytes += encoded;
    }
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            p::ChannelAcceptPayload accept;
            accept.dial_id = dial_id;
            accept.channel_id = channel_id;
            accept.accepted_max_message_bytes = max_message_bytes;
            accept.has_http_response = true;
            auto& http = accept.http_response;
            http.status = static_cast<uint16_t>(response->status);
            http.redirected = response->redirected != 0;
            http.status_text.assign(response->status_text.data
                                        ? reinterpret_cast<const char*>(response->status_text.data)
                                        : "",
                                    response->status_text.size);
            http.url.assign(reinterpret_cast<const char*>(response->url.data), response->url.size);
            http.headers.reserve(response->header_count);
            for (size_t index = 0; index < response->header_count; ++index) {
                const workerlet_header& header = response->headers[index];
                http.headers.emplace_back(
                    std::string(reinterpret_cast<const char*>(header.name.data), header.name.size),
                    std::string(header.value.data ? reinterpret_cast<const char*>(header.value.data)
                                                  : "",
                                header.value.size));
            }
            p::Frame frame;
            frame.type = p::kChannelAccept;
            if (!p::encode_channel_accept(accept, &frame.payload, capabilities))
                return WORKERLET_INVALID_ARGUMENT;
            return apply_and_queue_host(worker, &frame);
        },
        "workerlet_worker_dial_accept_http: out of memory",
        "workerlet_worker_dial_accept_http: internal error");
}

workerlet_result workerlet_worker_dial_reject(workerlet_worker* worker, uint64_t dial_id,
                                              uint32_t reason_code, const char* diagnostic) {
    workerlet::abi::clear_error();
    const workerlet_result readiness = channel_abi_readiness(worker);
    if (readiness != WORKERLET_OK)
        return readiness;
    if (dial_id == 0 || reason_code > 9) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    const size_t diagnostic_size = diagnostic != nullptr ? std::strlen(diagnostic) : 0;
    if (diagnostic_size > workerlet::protocol::kMaxDiagnosticBytes) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            workerlet::protocol::ChannelRejectPayload reject;
            reject.dial_id = dial_id;
            reject.channel_id = 0;
            reject.reason_code = reason_code;
            reject.diagnostic.assign(diagnostic != nullptr ? diagnostic : "", diagnostic_size);
            workerlet::protocol::Frame frame;
            frame.type = workerlet::protocol::kChannelReject;
            if (!workerlet::protocol::encode_channel_reject(reject, &frame.payload)) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            return apply_and_queue_host(worker, &frame);
        },
        "workerlet_worker_dial_reject: out of memory",
        "workerlet_worker_dial_reject: internal error");
}

} // extern "C"

namespace workerlet {

bool client_channel_snapshot(const workerlet_worker* worker, uint32_t id, ChannelEntry* out) {
    return worker && worker->channel_registry_live && worker->channel_registry.find(id, out);
}

bool client_channel_limits(const workerlet_worker* worker, protocol::ChannelLimits* out) {
    if (!worker || !out)
        return false;
    *out = worker->protocol_limits;
    return true;
}

bool client_pending_dial(const workerlet_worker* worker, uint64_t id, ChannelEntry* entry,
                         bool* cancelled, bool* unresolved) {
    return worker && worker->channel_registry_live &&
           worker->channel_registry.pending_dial(id, entry, cancelled, unresolved);
}

bool client_egress_snapshot(const workerlet_worker* worker, EgressPolicy* out) {
    if (!worker || !out)
        return false;
    *out = worker->user_egress_snapshot;
    return true;
}

bool client_dial_must_reject(const workerlet_worker* worker, uint64_t id, uint32_t* reason) {
    return worker && worker->channel_registry_live &&
           worker->channel_registry.dial_must_reject(id, reason);
}

} // namespace workerlet
