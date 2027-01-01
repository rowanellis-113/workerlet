#include "runtime/client_internal.h"
#include "runtime/client_channel_state.h"

#include "build_identity.h"
#include "common/ipc_validation.h"
#include "common/response_headers.h"
#include "common/worker_exit_status.h"
#include "runtime/cpu_topology.h"

#include <errno.h>

#if !defined(_WIN32)
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#if defined(__linux__)
#include <sched.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <set>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace workerlet {
namespace abi {

// Thread-local, fixed-size error detail storage (WP-06, spec §10.1). The
// pointer returned by workerlet_last_error() is valid until the next workerlet
// API call on the same thread; the storage never allocates and OOM paths
// store static text only.
const size_t kErrorDetailCapacity = 384;
thread_local char error_detail[kErrorDetailCapacity];
thread_local bool error_detail_set = false;

void clear_error() { error_detail_set = false; }

void set_error(const char* detail) {
    if (!detail || detail[0] == '\0') {
        error_detail_set = false;
        return;
    }
    size_t i = 0;
    while (detail[i] != '\0' && i + 1 < kErrorDetailCapacity) {
        error_detail[i] = detail[i];
        ++i;
    }
    error_detail[i] = '\0';
    error_detail_set = true;
}

} // namespace abi
} // namespace workerlet

namespace {

using workerlet::protocol::append_string16;
using workerlet::protocol::append_string32;

const uint64_t kWorkerTimeoutGraceMs = 250;

void forget_canceled_request(workerlet_worker* worker, uint64_t request_id) {
    if (worker->canceled_requests.empty()) {
        return;
    }
    if (worker->canceled_requests.erase(request_id) == 0) {
        return;
    }
    worker->canceled_request_order.erase(std::remove(worker->canceled_request_order.begin(),
                                                     worker->canceled_request_order.end(),
                                                     request_id),
                                         worker->canceled_request_order.end());
}

void remember_canceled_request(workerlet_worker* worker, uint64_t request_id) {
    if (!worker->canceled_requests.insert(request_id).second) {
        return;
    }
    worker->canceled_request_order.push_back(request_id);
    const size_t configured_limit = static_cast<size_t>(worker->max_inflight_requests);
    const size_t doubled_limit = configured_limit > std::numeric_limits<size_t>::max() / 2
                                     ? std::numeric_limits<size_t>::max()
                                     : configured_limit * 2;
    const size_t limit = std::max<size_t>(64, doubled_limit);
    while (worker->canceled_requests.size() > limit && !worker->canceled_request_order.empty()) {
        const uint64_t oldest = worker->canceled_request_order.front();
        worker->canceled_request_order.pop_front();
        worker->canceled_requests.erase(oldest);
    }
}

bool is_canceled_request_frame(const workerlet::protocol::Frame& frame) {
    switch (frame.type) {
    case workerlet::protocol::kWindowUpdate:
    case workerlet::protocol::kResponseHead:
    case workerlet::protocol::kResponseBody:
    case workerlet::protocol::kResponseEnd:
    case workerlet::protocol::kError:
        return frame.request_id != 0;
    default:
        return false;
    }
}

ssize_t write_socket(int fd, const uint8_t* data, size_t size) {
#if defined(_WIN32)
    // Winsock send() takes the raw SOCKET handle, not the CRT fd.
    return workerlet::win32::send_fd(fd, data, size, 0);
#elif defined(MSG_NOSIGNAL)
    return send(fd, data, size, MSG_NOSIGNAL);
#else
    return send(fd, data, size, 0);
#endif
}

workerlet_result queue_wire(workerlet_worker* worker, const std::vector<uint8_t>& wire) {
    if (!worker || worker->closed) {
        return WORKERLET_CLOSED;
    }
    const size_t queued = worker->write_buffer.size() - worker->write_offset;
    if (wire.size() > worker->max_queued_bytes || queued > worker->max_queued_bytes - wire.size()) {
        return WORKERLET_WOULD_BLOCK;
    }
    if (worker->write_offset &&
        (worker->write_offset >= worker->write_buffer.size() / 2 ||
         worker->write_buffer.size() > worker->max_queued_bytes - wire.size())) {
        worker->write_buffer.erase(worker->write_buffer.begin(),
                                   worker->write_buffer.begin() + worker->write_offset);
        worker->write_offset = 0;
    }
    worker->write_buffer.insert(worker->write_buffer.end(), wire.begin(), wire.end());
    return WORKERLET_OK;
}

workerlet_result queue_chunked(workerlet_worker* worker, uint16_t type, uint64_t request_id,
                               const uint8_t* data, size_t size, bool mark_start, bool mark_end,
                               uint32_t first_flags = 0) {
    if (size && !data) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    if (!worker || worker->closed) {
        return WORKERLET_CLOSED;
    }
    const size_t frame_count = size == 0
                                   ? 1
                                   : size / workerlet::protocol::kMaxPayloadSize +
                                         (size % workerlet::protocol::kMaxPayloadSize != 0 ? 1 : 0);
    if (frame_count >
        (std::numeric_limits<size_t>::max() - size) / workerlet::protocol::kHeaderSize) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    const size_t wire_size = size + frame_count * workerlet::protocol::kHeaderSize;
    const bool startup =
        type == workerlet::protocol::kLoadBundle || type == workerlet::protocol::kLoadBinding;
    if (startup && !worker->protocol_ready) {
        const size_t queued = worker->inspector_enabled
                                  ? workerlet::detail::inspector_runtime_queued_bytes(worker)
                                  : worker->write_buffer.size() - worker->write_offset;
        if (!worker->startup_artifacts.empty() || wire_size > worker->max_queued_bytes ||
            queued > worker->max_queued_bytes - wire_size) {
            // Require room for one complete frame. A rejected load consumes no state.
            constexpr size_t max_staged = 64u * 1024u * 1024u;
            if (worker->max_queued_bytes <
                    workerlet::protocol::kMaxPayloadSize + workerlet::protocol::kHeaderSize ||
                wire_size > max_staged - worker->startup_bytes) {
                return WORKERLET_WOULD_BLOCK;
            }
            workerlet_worker::StartupArtifact artifact{type, first_flags, {}};
            if (size) {
                artifact.bytes.assign(data, data + size);
            }
            worker->startup_artifacts.push_back(std::move(artifact));
            worker->startup_bytes += wire_size;
            return WORKERLET_OK;
        }
    }
    if (worker->inspector_enabled) {
        if (!workerlet::detail::inspector_runtime_window_allows(worker, type, wire_size,
                                                                frame_count)) {
            return WORKERLET_WOULD_BLOCK;
        }
        const size_t queued = workerlet::detail::inspector_runtime_queued_bytes(worker);
        if (wire_size > worker->max_queued_bytes || queued > worker->max_queued_bytes - wire_size) {
            return WORKERLET_WOULD_BLOCK;
        }
        std::vector<workerlet_worker::OutboundFrame> frames;
        frames.reserve(frame_count);
        size_t offset = 0;
        bool first = true;
        do {
            const size_t chunk_size =
                std::min(size - offset, static_cast<size_t>(workerlet::protocol::kMaxPayloadSize));
            workerlet::protocol::Frame frame;
            frame.type = type;
            frame.request_id = request_id;
            frame.flags = first ? first_flags : 0;
            if (first && mark_start) {
                frame.flags |= workerlet::protocol::kFlagStart;
            }
            if (offset + chunk_size == size && mark_end) {
                frame.flags |= workerlet::protocol::kFlagEnd;
            }
            if (chunk_size) {
                frame.payload.assign(data + offset, data + offset + chunk_size);
            }
            std::vector<uint8_t> wire(0);
            if (!workerlet::protocol::encode(frame, &wire)) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            workerlet_worker::OutboundFrame outbound;
            outbound.type = type;
            outbound.request_id = request_id;
            outbound.accounts_runtime_window =
                worker->protocol_ready && type != workerlet::protocol::kShutdown;
            outbound.wire = std::move(wire);
            frames.push_back(std::move(outbound));
            offset += chunk_size;
            first = false;
        } while (offset < size || first);
        for (auto& outbound : frames) {
            const size_t sz = outbound.wire.size();
            const bool accounts = outbound.accounts_runtime_window;
            worker->runtime_lane.push_back(std::move(outbound));
            worker->runtime_lane_bytes += sz;
            if (accounts) {
                worker->runtime_tx_bytes_total += sz;
                worker->runtime_tx_frames_total += 1;
            }
        }
        return WORKERLET_OK;
    }
    const size_t queued = worker->write_buffer.size() - worker->write_offset;
    if (wire_size > worker->max_queued_bytes || queued > worker->max_queued_bytes - wire_size) {
        return WORKERLET_WOULD_BLOCK;
    }

    std::vector<uint8_t> batch(0);
    batch.reserve(wire_size);
    size_t offset = 0;
    bool first = true;
    do {
        const size_t chunk_size =
            std::min(size - offset, static_cast<size_t>(workerlet::protocol::kMaxPayloadSize));
        workerlet::protocol::Frame frame;
        frame.type = type;
        frame.request_id = request_id;
        frame.flags = first ? first_flags : 0;
        if (first && mark_start) {
            frame.flags |= workerlet::protocol::kFlagStart;
        }
        if (offset + chunk_size == size && mark_end) {
            frame.flags |= workerlet::protocol::kFlagEnd;
        }
        if (chunk_size) {
            frame.payload.assign(data + offset, data + offset + chunk_size);
        }
        std::vector<uint8_t> wire(0);
        if (!workerlet::protocol::encode(frame, &wire)) {
            return WORKERLET_INVALID_ARGUMENT;
        }
        batch.insert(batch.end(), wire.begin(), wire.end());
        offset += chunk_size;
        first = false;
    } while (offset < size || first);
    return queue_wire(worker, batch);
}

// Field reader honoring the caller's descriptor size: only fields fully
// covered by caller_size are read.
bool options_covers(const workerlet_protocol_options* options, size_t field_offset,
                    size_t field_size, uint32_t caller_size) {
    return options != nullptr && field_offset + field_size <= caller_size &&
           field_offset + field_size <= options->struct_size;
}

bool decode_header_at(const workerlet_event* event, size_t wanted_index, size_t* out_count,
                      workerlet_header* out_header);

workerlet_result map_frame_to_event(workerlet_worker* worker,
                                    const workerlet::protocol::Frame& frame,
                                    const uint8_t* payload_data, size_t payload_size,
                                    workerlet_event* event) {
    event->type = WORKERLET_EVENT_NONE;
    event->request_id = frame.request_id;
    event->flags = frame.flags;
    event->status = 0;
    event->credit = 0;

    event->payload.data = payload_size == 0 ? NULL : payload_data;
    event->payload.size = payload_size;

    // FetchRPC v4 A2 channel frames (T07): validate through the
    // shared registry (worker side), then surface as typed channel
    // events whose payload is the raw A2 frame payload for
    // workerlet_channel_event_decode.
    if (frame.type >= workerlet::protocol::kChannelOpen &&
        frame.type <= workerlet::protocol::kConnectionLifetime) {
        if (!worker->channel_registry_live || !event->payload.data) {
            return WORKERLET_PROTOCOL_ERROR;
        }
        workerlet::protocol::Frame registry_frame = frame;
        registry_frame.payload.assign(event->payload.data,
                                      event->payload.data + event->payload.size);
        const workerlet::ChannelRegistry::ApplyResult applied =
            worker->channel_registry.apply(workerlet::ChannelSide::Worker, registry_frame);
        if (!applied.accepted) {
            return WORKERLET_PROTOCOL_ERROR;
        }
        workerlet::detail::sync_channel_clock_arm(worker);
        if (applied.discard)
            return WORKERLET_OK; // caller loops past EVENT_NONE
        switch (frame.type) {
        case workerlet::protocol::kChannelOpen:
            event->type = WORKERLET_EVENT_CHANNEL_DIAL;
            break;
        case workerlet::protocol::kChannelData:
            event->type = WORKERLET_EVENT_CHANNEL_DATA;
            break;
        case workerlet::protocol::kChannelCredit:
            event->type = WORKERLET_EVENT_CHANNEL_CREDIT;
            break;
        case workerlet::protocol::kChannelHalfClose:
            event->type = WORKERLET_EVENT_CHANNEL_HALF_CLOSE;
            break;
        case workerlet::protocol::kChannelClose:
            event->type = WORKERLET_EVENT_CHANNEL_CLOSE;
            break;
        case workerlet::protocol::kChannelCancel:
            event->type = WORKERLET_EVENT_CHANNEL_CANCEL;
            break;
        case workerlet::protocol::kChannelAck:
            event->type = WORKERLET_EVENT_CHANNEL_ACK;
            if (worker->module_worker_enabled) {
                workerlet::protocol::ChannelAckPayload ack;
                std::string ack_err;
                if (workerlet::protocol::decode_channel_ack(event->payload.data,
                                                            event->payload.size, &ack, &ack_err) &&
                    ack.kind == workerlet::protocol::kAckCancel) {
                    uint64_t matched_request_id = 0;
                    for (const auto& slot : worker->pending_cancel_requests.raw_slots()) {
                        if (slot.occupied && slot.second.upgrade_channel_id == ack.channel_id) {
                            matched_request_id = slot.first;
                            break;
                        }
                    }
                    if (matched_request_id != 0) {
                        worker->pending_cancel_requests.erase(matched_request_id);
                        forget_canceled_request(worker, matched_request_id);
                    }
                }
            }
            break;
        case workerlet::protocol::kConnectionLifetime: {
            event->type = WORKERLET_EVENT_CONNECTION_LIFETIME;
            const size_t retained = worker->channel_registry.retained_owner_count();
            if (retained > std::numeric_limits<uint32_t>::max())
                return WORKERLET_PROTOCOL_ERROR;
            event->credit = static_cast<uint32_t>(retained);
            break;
        }
        default:
            return WORKERLET_PROTOCOL_ERROR;
        }
        event->request_id = 0; // channel frames never carry one
        return WORKERLET_OK;
    }

    // Inspector frames (Wire v4 types 29..31, single-worker-cdp.md §7.3).
    if (frame.type >= workerlet::protocol::kInspectorConfig &&
        frame.type <= workerlet::protocol::kInspectorMessage) {
        if (!worker->inspector_enabled) {
            return WORKERLET_PROTOCOL_ERROR;
        }
        if (frame.type == workerlet::protocol::kInspectorConfig) {
            // H -> W only.
            return WORKERLET_PROTOCOL_ERROR;
        }
        if (frame.type == workerlet::protocol::kInspectorControl) {
            if (frame.flags != 0) {
                return WORKERLET_PROTOCOL_ERROR;
            }
            workerlet::protocol::InspectorControlPayload ctrl;
            std::string decode_error;
            if (!workerlet::protocol::decode_inspector_control(payload_data, payload_size, &ctrl,
                                                               &decode_error)) {
                return WORKERLET_PROTOCOL_ERROR;
            }
            worker->inspector_rx_frames++;
            switch (ctrl.op) {
            case workerlet::protocol::kInspectorOpTargetRegistered: {
                if (worker->inspector_ready || worker->protocol_ready) {
                    return WORKERLET_PROTOCOL_ERROR;
                }
                if (worker->inspector_event_callback) {
                    workerlet::inspector::Event ev;
                    ev.kind = workerlet::inspector::EventKind::kTargetRegistered;
                    ev.target_id = frame.request_id;
                    ev.target_kind = ctrl.target_kind;
                    ev.target_name = std::move(ctrl.target_name);
                    ev.target_uuid = std::move(ctrl.target_uuid);
                    worker->inspector_event_callback(ev);
                }
                return WORKERLET_OK;
            }
            case workerlet::protocol::kInspectorOpPauseStateChanged: {
                if (!worker->inspector_ready) {
                    return WORKERLET_PROTOCOL_ERROR;
                }
                const bool now_paused =
                    ctrl.pause_state != workerlet::protocol::kInspectorStateRunning;
                if (now_paused && !worker->inspector_paused) {
                    worker->inspector_pause_started = std::chrono::steady_clock::now();
                    worker->inspector_paused = true;
                } else if (!now_paused && worker->inspector_paused) {
                    const auto now = std::chrono::steady_clock::now();
                    const auto delta = now > worker->inspector_pause_started
                                           ? (now - worker->inspector_pause_started)
                                           : std::chrono::steady_clock::duration::zero();
                    for (workerlet_worker::FlatRequestMap::Entry& slot :
                         worker->requests.raw_slots()) {
                        if (!slot.occupied) {
                            continue;
                        }
                        slot.second.deadline += delta;
                        if (slot.second.observed_watchdog_deadline !=
                            std::chrono::steady_clock::time_point{}) {
                            slot.second.observed_watchdog_deadline += delta;
                        }
                    }
                    for (workerlet_worker::FlatPendingCancelMap::Entry& slot :
                         worker->pending_cancel_requests.raw_slots()) {
                        if (!slot.occupied) {
                            continue;
                        }
                        slot.second.deadline += delta;
                        if (slot.second.observed_watchdog_deadline !=
                            std::chrono::steady_clock::time_point{}) {
                            slot.second.observed_watchdog_deadline += delta;
                        }
                    }
                    if (worker->channel_clock_active) {
                        worker->channel_clock += delta;
                    }
                    worker->inspector_paused = false;
                }
                if (worker->inspector_event_callback) {
                    workerlet::inspector::Event ev;
                    ev.kind = workerlet::inspector::EventKind::kPauseStateChanged;
                    ev.target_id = frame.request_id;
                    ev.pause_state = ctrl.pause_state;
                    worker->inspector_event_callback(ev);
                }
                return WORKERLET_OK;
            }
            case workerlet::protocol::kInspectorOpInspectorReady: {
                if (frame.request_id != 0 || worker->inspector_ready || worker->protocol_ready) {
                    return WORKERLET_PROTOCOL_ERROR;
                }
                const uint32_t caps = ctrl.confirmed_capabilities;
                if ((caps & ~workerlet::protocol::kCapabilitiesKnownMask) != 0 ||
                    !workerlet::protocol::capabilities_satisfy_closure(caps) ||
                    (caps & workerlet::protocol::kCapInspector) == 0) {
                    return WORKERLET_PROTOCOL_ERROR;
                }
                worker->inspector_ready = true;
                worker->inspector_confirmed_capabilities = caps;
                if (worker->inspector_event_callback) {
                    workerlet::inspector::Event ev;
                    ev.kind = workerlet::inspector::EventKind::kInspectorReady;
                    ev.confirmed_capabilities = caps;
                    worker->inspector_event_callback(ev);
                }
                return WORKERLET_OK;
            }
            case workerlet::protocol::kInspectorOpRequestTargetDisconnect: {
                if (!worker->inspector_ready) {
                    return WORKERLET_PROTOCOL_ERROR;
                }
                if (worker->inspector_event_callback) {
                    workerlet::inspector::Event ev;
                    ev.kind = workerlet::inspector::EventKind::kRequestTargetDisconnect;
                    ev.target_id = frame.request_id;
                    ev.conn_seq = ctrl.conn_seq;
                    ev.ws_close_code = ctrl.ws_close_code;
                    ev.reason = std::move(ctrl.disconnect_reason);
                    worker->inspector_event_callback(ev);
                }
                return WORKERLET_OK;
            }
            case workerlet::protocol::kInspectorOpRuntimeConsumptionAck: {
                if (!worker->protocol_ready || frame.request_id != 0) {
                    return WORKERLET_PROTOCOL_ERROR;
                }
                if (ctrl.cumulative_consumed_bytes < worker->runtime_acked_bytes ||
                    ctrl.cumulative_consumed_frames < worker->runtime_acked_frames ||
                    ctrl.cumulative_consumed_bytes > worker->runtime_tx_bytes_total ||
                    ctrl.cumulative_consumed_frames > worker->runtime_tx_frames_total) {
                    return WORKERLET_PROTOCOL_ERROR;
                }
                worker->runtime_acked_bytes = ctrl.cumulative_consumed_bytes;
                worker->runtime_acked_frames = ctrl.cumulative_consumed_frames;
                return WORKERLET_OK;
            }
            case workerlet::protocol::kInspectorOpRequestTerminated: {
                if (!worker->protocol_ready || frame.request_id != 0 ||
                    ctrl.terminated_request_id == 0) {
                    return WORKERLET_PROTOCOL_ERROR;
                }
                if (worker->inspector_event_callback) {
                    workerlet::inspector::Event ev;
                    ev.kind = workerlet::inspector::EventKind::kRequestTerminated;
                    ev.target_id = frame.request_id;
                    ev.terminated_request_id = ctrl.terminated_request_id;
                    worker->inspector_event_callback(ev);
                }
                return WORKERLET_OK;
            }
            default:
                // H -> W control opcodes (1..5) are invalid in W -> H direction.
                return WORKERLET_PROTOCOL_ERROR;
            }
        }
        // kInspectorMessage = 31.
        if (!worker->inspector_ready) {
            return WORKERLET_PROTOCOL_ERROR;
        }
        uint32_t conn_seq = 0;
        const uint8_t* slice_data = nullptr;
        size_t slice_size = 0;
        std::string decode_error;
        if (!workerlet::protocol::decode_inspector_message_view(
                payload_data, payload_size, &conn_seq, &slice_data, &slice_size, &decode_error)) {
            return WORKERLET_PROTOCOL_ERROR;
        }
        worker->inspector_rx_frames++;
        if (worker->inspector_event_callback) {
            workerlet::inspector::Event ev;
            ev.kind = workerlet::inspector::EventKind::kMessage;
            ev.target_id = frame.request_id;
            ev.conn_seq = conn_seq;
            ev.message_flags = frame.flags;
            ev.message_slice.assign(slice_data, slice_data + slice_size);
            worker->inspector_event_callback(ev);
        }
        return WORKERLET_OK;
    }

    if (frame.type == workerlet::protocol::kTailLifecycle) {
        if (!worker->module_worker_enabled || !worker->protocol_ready || frame.flags != 0 ||
            frame.request_id == 0 || !payload_data) {
            return WORKERLET_PROTOCOL_ERROR;
        }
        workerlet::protocol::TailLifecyclePayload tl;
        std::string decode_error;
        if (!workerlet::protocol::decode_tail_lifecycle(payload_data, payload_size, &tl,
                                                        &decode_error)) {
            return WORKERLET_PROTOCOL_ERROR;
        }
        if (tl.event_kind == workerlet::protocol::kTailEntered) {
            if (!worker->active_tail_ids.emplace(frame.request_id, static_cast<uint8_t>(1))
                     .second) {
                return WORKERLET_PROTOCOL_ERROR;
            }
        } else {
            if (worker->active_tail_ids.erase(frame.request_id) != 1) {
                return WORKERLET_PROTOCOL_ERROR;
            }
        }
        event->type = WORKERLET_EVENT_TAIL_LIFECYCLE;
        event->request_id = frame.request_id;
        event->status = tl.event_kind;
        event->flags = 0;
        event->credit = tl.active_tails_total;
        event->payload.data = payload_data;
        event->payload.size = payload_size;
        return WORKERLET_OK;
    }

    switch (frame.type) {
    case workerlet::protocol::kReady:
        event->type = WORKERLET_EVENT_READY;
        {
            // Amended §1.2 (v4.1): READY appends the worker's
            // capability bitset; unknown bits, nonzero reserved,
            // or a closure violation are protocol errors. The tail
            // is split FIRST and stripped, so the sandbox proof
            // verifier downstream reads exactly the standard
            // compatibility/proof payload and never has to guess
            // the trailing format (GLM plan T07).
            if (event->payload.size < workerlet::protocol::kHelloV4TailSize) {
                return WORKERLET_PROTOCOL_ERROR;
            }
            const uint8_t* tail =
                event->payload.data + event->payload.size - workerlet::protocol::kHelloV4TailSize;
            uint32_t caps = workerlet::protocol::load_u32_at(tail);
            uint32_t reserved = workerlet::protocol::load_u32_at(tail + 4);
            if (reserved != 0 || (caps & ~workerlet::protocol::kCapabilitiesKnownMask) != 0 ||
                !workerlet::protocol::capabilities_satisfy_closure(caps)) {
                return WORKERLET_PROTOCOL_ERROR;
            }
            if (worker->inspector_enabled) {
                if (!worker->inspector_ready || caps != worker->inspector_confirmed_capabilities) {
                    return WORKERLET_PROTOCOL_ERROR;
                }
            }
            if ((caps & workerlet::protocol::kCapWorkerMemory) !=
                (worker->protocol_capabilities & workerlet::protocol::kCapWorkerMemory)) {
                return WORKERLET_PROTOCOL_ERROR;
            }
            if (worker->module_worker_enabled &&
                (caps & workerlet::protocol::kCapModuleWorker) == 0) {
                return WORKERLET_PROTOCOL_ERROR;
            }
            if ((worker->protocol_capabilities & workerlet::protocol::kCapNodejsCompat) != 0 &&
                (caps & workerlet::protocol::kCapNodejsCompat) == 0) {
                return WORKERLET_PROTOCOL_ERROR;
            }
            if ((worker->protocol_capabilities & workerlet::protocol::kCapServiceWorker) != 0 &&
                (caps & workerlet::protocol::kCapServiceWorker) == 0) {
                return WORKERLET_PROTOCOL_ERROR;
            }
            if (worker->channel_registry_live) {
                // the zero-copy parse borrows payload bytes from parser_;
                // attach them for the one-shot READY handshake validation.
                workerlet::protocol::Frame registry_frame = frame;
                registry_frame.payload.assign(event->payload.data,
                                              event->payload.data + event->payload.size);
                const workerlet::ChannelRegistry::ApplyResult applied =
                    worker->channel_registry.apply(workerlet::ChannelSide::Worker, registry_frame);
                if (!applied.accepted) {
                    return WORKERLET_PROTOCOL_ERROR;
                }
            }
            worker->worker_capabilities = caps;
            worker->protocol_ready = true;
            // Reclaim any startup kLoadBundle / kLoadBindings peak capacity
            // once the worker reaches READY while keeping steady-state <=16 KiB
            // allocations hot.
            if (worker->write_offset == worker->write_buffer.size() &&
                worker->write_buffer.capacity() > 16u * 1024u) {
                std::vector<uint8_t> empty(0);
                worker->write_buffer.swap(empty);
                worker->write_offset = 0;
            }
            // Strip the tail in place: the event payload is the original
            // READY identity bytes (compatibility id + proof).
            event->payload.size -= workerlet::protocol::kHelloV4TailSize;
            const std::vector<uint8_t> ready_identity(event->payload.data,
                                                      event->payload.data + event->payload.size);
            if (worker->loaded_binding_count == 0) {
                if ((frame.flags & worker->sandbox_required_features) !=
                    worker->sandbox_required_features) {
                    return WORKERLET_PROTOCOL_ERROR;
                }
                workerlet::WorkerReadyProof proof;
                std::string reported_compat;
                std::string proof_error;
                if (!workerlet::parse_ready_proof(ready_identity, &reported_compat, &proof,
                                                  &proof_error) ||
                    proof.extended || reported_compat != WORKERLET_BUILD_COMPATIBILITY_ID) {
                    return WORKERLET_PROTOCOL_ERROR;
                }
            } else {
                const workerlet::WorkerReadyProof expected_proof =
                    workerlet::compute_expected_ready_proof(
                        worker->binding_sandbox_profiles, true, worker->strict_sandbox,
                        worker->sandbox_required_features, worker->process_memory_limit,
                        worker->has_cgroup_path, worker->inspector_enabled,
                        worker->sandbox_netns_identity);
                if (frame.flags != expected_proof.applied_feature_bits) {
                    return WORKERLET_PROTOCOL_ERROR;
                }
                std::string proof_error;
                if (!workerlet::verify_worker_ready_proof(ready_identity,
                                                          WORKERLET_BUILD_COMPATIBILITY_ID,
                                                          expected_proof, &proof_error)) {
                    return WORKERLET_PROTOCOL_ERROR;
                }
            }
            if (event->payload.size == 0) {
                event->payload.data = NULL;
            }
        }
        break;
    case workerlet::protocol::kWindowUpdate: {
        if (event->payload.size != sizeof(uint32_t)) {
            return WORKERLET_PROTOCOL_ERROR;
        }
        const uint8_t* cursor = event->payload.data;
        const uint8_t* end = cursor + event->payload.size;
        if (!workerlet::protocol::read_u32(&cursor, end, &event->credit) || cursor != end) {
            return WORKERLET_PROTOCOL_ERROR;
        }
        workerlet_worker::RequestState* state = worker->requests.find_ptr(frame.request_id);
        if (!state || state->credit > std::numeric_limits<uint64_t>::max() - event->credit) {
            return WORKERLET_PROTOCOL_ERROR;
        }
        state->credit += event->credit;
        event->type = WORKERLET_EVENT_REQUEST_CREDIT;
        break;
    }
    case workerlet::protocol::kResponseHead: {
        const bool upgraded = (frame.flags & workerlet::protocol::kFlagResponseUpgrade) != 0;
        if (upgraded) {
            if (!worker->channel_registry_live) {
                return WORKERLET_PROTOCOL_ERROR;
            }
            workerlet::protocol::Frame registry_frame = frame;
            if (event->payload.size != 0) {
                registry_frame.payload.assign(event->payload.data,
                                              event->payload.data + event->payload.size);
            }
            if (!worker->channel_registry.apply(workerlet::ChannelSide::Worker, registry_frame)
                     .accepted) {
                return WORKERLET_PROTOCOL_ERROR;
            }
            workerlet::detail::sync_channel_clock_arm(worker);
            if (!worker->canceled_requests.empty() &&
                worker->canceled_requests.count(frame.request_id)) {
                event->type = WORKERLET_EVENT_NONE;
                return WORKERLET_OK;
            }
        }
        if (event->payload.size < sizeof(uint16_t)) {
            return WORKERLET_PROTOCOL_ERROR;
        }
        const uint8_t* cursor = event->payload.data;
        const uint8_t* end = cursor + event->payload.size;
        if (upgraded) {
            workerlet::protocol::UpgradeTail tail;
            std::string error("");
            if (!workerlet::protocol::decode_upgrade_tail(end - 12, 12, &tail, &error))
                return WORKERLET_PROTOCOL_ERROR;
            event->credit = tail.channel_id;
            end -= 12; // expose only the legacy header block
        }
        uint16_t status = 0;
        if (!workerlet::protocol::read_u16(&cursor, end, &status)) {
            return WORKERLET_PROTOCOL_ERROR;
        }
        if (!upgraded && worker->channel_registry_live) {
            if (!worker->channel_registry.apply_non_upgrade_response_head(
                    frame.version, frame.request_id, status, event->payload.size)) {
                return WORKERLET_PROTOCOL_ERROR;
            }
        }
        event->status = status;
        if ((frame.flags & workerlet::protocol::kFlagResponseFixedBody) != 0) {
            if (!workerlet::protocol::read_u32(&cursor, end, &event->credit) ||
                event->credit > workerlet::protocol::kMaxFixedBodySize) {
                return WORKERLET_PROTOCOL_ERROR;
            }
        }
        event->payload.data = cursor;
        event->payload.size = static_cast<size_t>(end - cursor);
        event->type = WORKERLET_EVENT_RESPONSE_HEAD;
        if (!decode_header_at(event, 0, NULL, NULL)) {
            return WORKERLET_PROTOCOL_ERROR;
        }
        if (upgraded)
            worker->requests.erase(frame.request_id);
        break;
    }
    case workerlet::protocol::kResponseBody:
        event->type = WORKERLET_EVENT_RESPONSE_BODY;
        break;
    case workerlet::protocol::kResponseEnd:
        event->type = WORKERLET_EVENT_RESPONSE_END;
        worker->requests.erase(frame.request_id);
        break;
    case workerlet::protocol::kLog:
        event->type = WORKERLET_EVENT_LOG;
        break;
    case workerlet::protocol::kAudit:
        event->type = WORKERLET_EVENT_AUDIT;
        break;
    case workerlet::protocol::kMemoryMetricsResponse:
        if (frame.request_id != 0) {
            return WORKERLET_PROTOCOL_ERROR;
        }
        event->type = WORKERLET_EVENT_MEMORY_METRICS;
        break;
    case workerlet::protocol::kError:
        event->type = (frame.flags & workerlet::protocol::kErrorFlagTimeout) != 0
                          ? WORKERLET_EVENT_REQUEST_TIMEOUT
                          : WORKERLET_EVENT_ERROR;
        if (frame.request_id != 0) {
            worker->requests.erase(frame.request_id);
            if (worker->channel_registry_live)
                worker->channel_registry.teardown_handshake(frame.request_id);
        }
        break;
    default:
        return WORKERLET_PROTOCOL_ERROR;
    }
    return WORKERLET_OK;
}

#if defined(_WIN32)
bool wait_for_child(HANDLE process, uint32_t timeout_ms, workerlet::WorkerExitStatus* status,
                    bool block = false) {
    const std::chrono::steady_clock::time_point deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
        const DWORD result = WaitForSingleObject(process, block ? INFINITE : 0);
        if (result == WAIT_OBJECT_0) {
            DWORD code = 0;
            if (GetExitCodeProcess(process, &code)) {
                status->observed = true;
                status->exit_code = code;
                status->wait_error = 0;
            } else {
                status->wait_error = GetLastError();
            }
            return true;
        }
        if (result == WAIT_FAILED) {
            status->wait_error = GetLastError();
            return false;
        }
        if (!block && std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

bool terminate_process(HANDLE process) {
    return process != NULL && TerminateProcess(process, 1) != 0;
}
#else
bool wait_for_child(pid_t pid, uint32_t timeout_ms, workerlet::WorkerExitStatus* observed,
                    bool block = false) {
    const std::chrono::steady_clock::time_point deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
        int status = 0;
        const pid_t result = waitpid(pid, &status, block ? 0 : WNOHANG);
        if (result == pid) {
            observed->observed = WIFEXITED(status) || WIFSIGNALED(status);
            observed->exit_code =
                WIFEXITED(status) ? static_cast<std::uint32_t>(WEXITSTATUS(status)) : 0;
            observed->signal = WIFSIGNALED(status) ? WTERMSIG(status) : 0;
            observed->wait_error = 0;
            return true;
        }
        if (result < 0 && errno == ECHILD) {
            // Another owner already reaped it. Never signal a recycled PID
            // or fabricate exit zero from the absence of a child.
            observed->wait_error = static_cast<std::uint32_t>(ECHILD);
            return true;
        }
        if (result < 0 && errno != EINTR) {
            observed->wait_error = static_cast<std::uint32_t>(errno);
            return false;
        }
        if (!block && std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

bool terminate_process(pid_t pid) { return pid > 0 && kill(pid, SIGKILL) == 0; }
#endif

bool decode_header_at(const workerlet_event* event, size_t wanted_index, size_t* out_count,
                      workerlet_header* out_header) {
    if (!event || event->type != WORKERLET_EVENT_RESPONSE_HEAD || !event->payload.data ||
        event->payload.size < sizeof(uint16_t) * 2) {
        return false;
    }
    const uint8_t* headers = event->payload.data;
    const uint8_t* end = headers + event->payload.size;
    uint16_t status_text_size = 0;
    if (!workerlet::protocol::read_u16(&headers, end, &status_text_size) ||
        static_cast<size_t>(end - headers) < status_text_size) {
        return false;
    }
    headers += status_text_size;
    workerlet::ResponseHeaderView decoded;
    if (!workerlet::decode_response_headers(headers, static_cast<size_t>(end - headers),
                                            wanted_index, out_count,
                                            out_header ? &decoded : NULL)) {
        return false;
    }
    if (out_header) {
        out_header->name.data = decoded.name;
        out_header->name.size = decoded.name_size;
        out_header->value.data = decoded.value;
        out_header->value.size = decoded.value_size;
    }
    return true;
}

uint32_t workerlet_available_cpu_count_impl(void) {
    const size_t count = workerlet::topology::available_cpus().size();
    return count > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(count);
}

uint32_t workerlet_recommended_worker_count_impl(void) {
    const std::vector<uint32_t> cpus = workerlet::topology::available_cpus();
    return workerlet::topology::recommended_worker_count(
        cpus.size(), workerlet::topology::cgroup_v2_cpu_quota());
}

bool valid_api_list(const char* const* items, uint32_t count, size_t max_count,
                    size_t max_item_bytes, bool (*check)(const std::string&)) {
    if (count > max_count) {
        return false;
    }
    if (count != 0 && !items) {
        return false;
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (!items[i]) {
            return false;
        }
        const std::string item(items[i]);
        if (item.empty() || item.size() > max_item_bytes || (check != NULL && !check(item))) {
            return false;
        }
    }
    return true;
}

bool append_api_string16(std::vector<uint8_t>* output, const std::string& value) {
    return append_string16(output, reinterpret_cast<const uint8_t*>(value.data()), value.size());
}

workerlet_result load_named_bundle_impl(workerlet_worker* worker, const uint8_t* bytes, size_t size,
                                        const char* source_name, bool require_non_empty,
                                        uint32_t extra_flags) {
    if (!source_name || !source_name[0] ||
        (require_non_empty ? (size == 0 || !bytes) : (size != 0 && !bytes))) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    const size_t name_size = std::strlen(source_name);
    if (name_size > 4096 || size > workerlet::kMaxStartupBundleBytes ||
        size > std::numeric_limits<size_t>::max() - name_size - sizeof(uint16_t)) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    const size_t named_size = sizeof(uint16_t) + name_size + size;
    std::vector<uint8_t> named(named_size);
    named[0] = static_cast<uint8_t>(name_size);
    named[1] = static_cast<uint8_t>(name_size >> 8);
    std::memcpy(&named[sizeof(uint16_t)], source_name, name_size);
    if (size != 0) {
        std::memcpy(&named[sizeof(uint16_t) + name_size], bytes, size);
    }
    const workerlet_result result =
        queue_chunked(worker, workerlet::protocol::kLoadBundle, 0, &named[0], named.size(), true,
                      true, workerlet::protocol::kFlagBundleName | extra_flags);
    if (result == WORKERLET_OK) {
        worker->bundle_loaded = true;
    }
    return result;
}

void write_request_head_bytes(uint8_t* dst, uint64_t request_id, uint32_t frame_flags,
                              size_t payload_size, const char* method, size_t method_size,
                              const char* url, size_t url_size, const workerlet_header* headers,
                              size_t header_count) {
    workerlet::protocol::store_frame_header(dst, workerlet::protocol::kVersion,
                                            workerlet::protocol::kRequestHead, frame_flags,
                                            request_id, static_cast<uint32_t>(payload_size));
    dst += workerlet::protocol::kHeaderSize;
    workerlet::protocol::store_u16(dst, static_cast<uint16_t>(method_size));
    dst += sizeof(uint16_t);
    std::memcpy(dst, method, method_size);
    dst += method_size;
    workerlet::protocol::store_u32(dst, static_cast<uint32_t>(url_size));
    dst += sizeof(uint32_t);
    std::memcpy(dst, url, url_size);
    dst += url_size;
    workerlet::protocol::store_u16(dst, static_cast<uint16_t>(header_count));
    dst += sizeof(uint16_t);
    for (size_t i = 0; i < header_count; ++i) {
        const size_t nlen = headers[i].name.size;
        workerlet::protocol::store_u16(dst, static_cast<uint16_t>(nlen));
        dst += sizeof(uint16_t);
        std::memcpy(dst, headers[i].name.data, nlen);
        dst += nlen;
        const size_t vlen = headers[i].value.size;
        workerlet::protocol::store_u32(dst, static_cast<uint32_t>(vlen));
        dst += sizeof(uint32_t);
        if (vlen != 0) {
            std::memcpy(dst, headers[i].value.data, vlen);
            dst += vlen;
        }
    }
}

workerlet_result begin_request_impl(workerlet_worker* worker, uint64_t request_id,
                                    const char* method, const char* url,
                                    const workerlet_header* headers, size_t header_count,
                                    uint32_t flags) {
    if (!worker || request_id == 0 || !method || !url || (header_count && !headers) ||
        header_count > std::numeric_limits<uint16_t>::max()) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    const size_t method_size = std::strlen(method);
    const size_t url_size = std::strlen(url);
    if (method_size == 0 || url_size == 0 || method_size > std::numeric_limits<uint16_t>::max() ||
        url_size > std::numeric_limits<uint32_t>::max()) {
        return WORKERLET_INVALID_ARGUMENT;
    }

    size_t payload_size =
        sizeof(uint16_t) + method_size + sizeof(uint32_t) + url_size + sizeof(uint16_t);
    const auto upgrade = worker->staged_upgrades.find(request_id);
    if (upgrade != worker->staged_upgrades.end() &&
        upgrade->second.channel_id <= worker->announced_channel_id) {
        return WORKERLET_PROTOCOL_ERROR;
    }
    if (upgrade != worker->staged_upgrades.end())
        payload_size += 12;
    if (payload_size > worker->max_header_bytes) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    for (size_t i = 0; i < header_count; ++i) {
        if (!headers[i].name.data || headers[i].name.size == 0 ||
            (!headers[i].value.data && headers[i].value.size) ||
            headers[i].name.size > std::numeric_limits<uint16_t>::max() ||
            headers[i].value.size > std::numeric_limits<uint32_t>::max()) {
            return WORKERLET_INVALID_ARGUMENT;
        }
        const size_t overhead = sizeof(uint16_t) + sizeof(uint32_t);
        if (headers[i].name.size > worker->max_header_bytes - payload_size ||
            overhead > worker->max_header_bytes - payload_size - headers[i].name.size ||
            headers[i].value.size >
                worker->max_header_bytes - payload_size - headers[i].name.size - overhead) {
            return WORKERLET_INVALID_ARGUMENT;
        }
        payload_size += overhead + headers[i].name.size + headers[i].value.size;
    }

    if (payload_size > workerlet::protocol::kMaxPayloadSize) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    if (worker->closed) {
        return WORKERLET_CLOSED;
    }
    if (worker->requests.contains(request_id) ||
        worker->pending_cancel_requests.contains(request_id) ||
        worker->active_tail_ids.count(request_id) != 0) {
        if (worker->pending_cancel_requests.contains(request_id) ||
            worker->active_tail_ids.count(request_id) != 0) {
            workerlet::abi::set_error("request_id is retiring or has an active tail");
        }
        return WORKERLET_INVALID_ARGUMENT;
    }
    if (worker->requests.size() >= worker->max_inflight_requests) {
        return WORKERLET_WOULD_BLOCK;
    }
    const size_t wire_size = workerlet::protocol::kHeaderSize + payload_size;
    if (worker->inspector_enabled) {
        if (!workerlet::detail::inspector_runtime_window_allows(
                worker, workerlet::protocol::kRequestHead, wire_size, 1)) {
            return WORKERLET_WOULD_BLOCK;
        }
        const size_t queued = workerlet::detail::inspector_runtime_queued_bytes(worker);
        if (wire_size > worker->max_queued_bytes || queued > worker->max_queued_bytes - wire_size) {
            return WORKERLET_WOULD_BLOCK;
        }
    } else {
        const size_t queued = worker->write_buffer.size() - worker->write_offset;
        if (wire_size > worker->max_queued_bytes || queued > worker->max_queued_bytes - wire_size) {
            return WORKERLET_WOULD_BLOCK;
        }
    }

    uint32_t frame_flags = flags;
    if (upgrade != worker->staged_upgrades.end()) {
        frame_flags |=
            workerlet::protocol::kFlagRequestUpgrade | workerlet::protocol::kFlagRequestEnd;
    }
    {
        workerlet_worker::RequestState state;
        if (upgrade != worker->staged_upgrades.end())
            state.upgrade_channel_id = upgrade->second.channel_id;
        state.ended = (frame_flags & workerlet::protocol::kFlagRequestEnd) != 0;
        const uint64_t hard_timeout_ms =
            worker->request_timeout_ms >
                    std::numeric_limits<uint64_t>::max() - kWorkerTimeoutGraceMs
                ? std::numeric_limits<uint64_t>::max()
                : worker->request_timeout_ms + kWorkerTimeoutGraceMs;
        state.deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(hard_timeout_ms);
        worker->requests.emplace(request_id, state); // allocate before queuing any bytes
    }

    if (worker->inspector_enabled) {
        std::vector<uint8_t> wire;
        try {
            const bool has_upgrade = upgrade != worker->staged_upgrades.end();
            const size_t head_bytes = has_upgrade ? (wire_size - 12) : wire_size;
            wire.reserve(wire_size);
            wire.resize(head_bytes);
            write_request_head_bytes(wire.data(), request_id, frame_flags, payload_size, method,
                                     method_size, url, url_size, headers, header_count);
            if (has_upgrade) {
                workerlet::protocol::encode_upgrade_tail(upgrade->second, &wire);
            }
            const workerlet_result qr = workerlet::detail::queue_runtime_frame_inspector(
                worker, workerlet::protocol::kRequestHead, request_id, std::move(wire));
            if (qr != WORKERLET_OK) {
                worker->requests.erase(request_id);
                return qr;
            }
        } catch (...) {
            worker->requests.erase(request_id);
            throw;
        }
        forget_canceled_request(worker, request_id);
        if (upgrade != worker->staged_upgrades.end()) {
            worker->announced_channel_id = upgrade->second.channel_id;
            worker->staged_upgrades.erase(upgrade);
        }
        return WORKERLET_OK;
    }

    if (worker->write_offset &&
        (worker->write_offset >= worker->write_buffer.size() / 2 ||
         worker->write_buffer.size() > worker->max_queued_bytes - wire_size)) {
        worker->write_buffer.erase(worker->write_buffer.begin(),
                                   worker->write_buffer.begin() + worker->write_offset);
        worker->write_offset = 0;
    }
    const size_t saved_write_size = worker->write_buffer.size();
    try {
        const bool has_upgrade = upgrade != worker->staged_upgrades.end();
        const size_t head_bytes = has_upgrade ? (wire_size - 12) : wire_size;
        worker->write_buffer.reserve(saved_write_size + wire_size);
        worker->write_buffer.resize(saved_write_size + head_bytes);
        write_request_head_bytes(worker->write_buffer.data() + saved_write_size, request_id,
                                 frame_flags, payload_size, method, method_size, url, url_size,
                                 headers, header_count);
        if (has_upgrade) {
            workerlet::protocol::encode_upgrade_tail(upgrade->second, &worker->write_buffer);
        }
    } catch (...) {
        worker->write_buffer.resize(saved_write_size);
        worker->requests.erase(request_id);
        throw;
    }
    forget_canceled_request(worker, request_id);
    if (upgrade != worker->staged_upgrades.end()) {
        worker->announced_channel_id = upgrade->second.channel_id;
        worker->staged_upgrades.erase(upgrade);
    }
    return WORKERLET_OK;
}

workerlet_result cancel_request_impl(workerlet_worker* worker, uint64_t request_id,
                                     bool* withdrawn_locally) {
    if (withdrawn_locally) {
        *withdrawn_locally = false;
    }
    if (!worker || request_id == 0) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    workerlet_worker::RequestState* state = worker->requests.find_ptr(request_id);
    if (!state) {
        return WORKERLET_OK;
    }
    if (worker->inspector_enabled &&
        workerlet::detail::withdraw_unwritten_request_inspector(worker, request_id)) {
        if (state->upgrade_channel_id != 0 && worker->channel_registry_live) {
            worker->channel_registry.teardown_channel(state->upgrade_channel_id,
                                                      workerlet::protocol::kCancelLocal);
            workerlet::detail::sync_channel_clock_arm(worker);
        }
        worker->requests.erase(request_id);
        if (withdrawn_locally) {
            *withdrawn_locally = true;
        }
        return WORKERLET_OK;
    }
    workerlet::protocol::Frame frame;
    frame.type = workerlet::protocol::kCancel;
    frame.flags = 0;
    frame.request_id = request_id;
    const uint32_t upgrade_channel_id = state->upgrade_channel_id;
    const auto deadline = state->deadline;
    const auto observed_watchdog = state->observed_watchdog_deadline;
    const workerlet_result result =
        upgrade_channel_id ? workerlet_worker_channel_cancel(worker, upgrade_channel_id,
                                                             WORKERLET_CANCEL_REASON_LOCAL)
                           : workerlet::detail::queue_frame(worker, frame);
    if (result == WORKERLET_OK) {
        if (worker->module_worker_enabled) {
            workerlet_worker::PendingCancelState pending;
            pending.deadline = deadline;
            pending.observed_watchdog_deadline = observed_watchdog;
            pending.upgrade_channel_id = upgrade_channel_id;
            worker->pending_cancel_requests.emplace(request_id, pending);
            if (upgrade_channel_id != 0) {
                remember_canceled_request(worker, request_id);
            }
        } else {
            remember_canceled_request(worker, request_id);
        }
        worker->requests.erase(request_id);
    }
    return result;
}

workerlet_result write_slice_with_poll(workerlet_worker* worker, const uint8_t* base,
                                       size_t total_size, size_t* offset, bool allow_poll_wait,
                                       bool honor_test_budget,
                                       std::chrono::steady_clock::time_point* eagain_poll_deadline,
                                       size_t* flushed_bytes) {
    while (*offset < total_size) {
        if (honor_test_budget && worker->inspector_test_write_budget_enabled &&
            worker->inspector_test_write_budget == 0) {
            return WORKERLET_WOULD_BLOCK;
        }
        const uint8_t* data = base + *offset;
        size_t size = total_size - *offset;
        if (honor_test_budget && worker->inspector_test_write_budget_enabled &&
            size > worker->inspector_test_write_budget) {
            size = worker->inspector_test_write_budget;
        }
        const ssize_t written = write_socket(worker->fd, data, size);
        if (written > 0) {
            if (honor_test_budget && worker->inspector_test_write_budget_enabled) {
                worker->inspector_test_write_budget -= static_cast<size_t>(written);
            }
            if (flushed_bytes) {
                *flushed_bytes += static_cast<size_t>(written);
            }
            *offset += static_cast<size_t>(written);
            continue;
        }
        if (written < 0 && errno == EINTR) {
            continue;
        }
        if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (!allow_poll_wait) {
                return WORKERLET_WOULD_BLOCK;
            }
            // A bundle larger than the socket send buffer blocks the first
            // flush: the peer drains asynchronously, so retry on writability
            // for a bounded total window on both POSIX and Windows instead of
            // failing spawn outright.
            static constexpr int kFlushPollTotalTimeoutMs = 5000;
            if (*eagain_poll_deadline == std::chrono::steady_clock::time_point{}) {
                *eagain_poll_deadline = std::chrono::steady_clock::now() +
                                        std::chrono::milliseconds(kFlushPollTotalTimeoutMs);
            }
            bool writable_ready = false;
            for (;;) {
                const auto remaining_ms =
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        *eagain_poll_deadline - std::chrono::steady_clock::now())
                        .count();
                if (remaining_ms <= 0) {
                    break;
                }
                workerlet_pollfd writable = {};
                writable.fd = worker->fd;
                writable.events = POLLOUT;
                int poll_result;
                do {
                    poll_result = workerlet::win32::workerlet_poll(&writable, 1,
                                                                   static_cast<int>(remaining_ms));
                } while (poll_result < 0 && errno == EINTR);
                if (poll_result <= 0) {
                    break;
                }
                // POLLOUT lets the write loop retry; POLLERR/POLLHUP also fall
                // through to write_socket() so it observes EPIPE/ECONNRESET
                // and transitions to WORKERLET_CLOSED.
                if (writable.revents & (POLLOUT | POLLERR | POLLHUP)) {
                    writable_ready = true;
                    break;
                }
            }
            if (!writable_ready) {
                return WORKERLET_WOULD_BLOCK;
            }
            continue;
        }
        workerlet::detail::close_worker_transport(worker, false);
        return WORKERLET_CLOSED;
    }
    return WORKERLET_OK;
}

// Called only after all earlier runtime frames have drained.
workerlet_result refill_startup_queue(workerlet_worker* worker) {
    while (!worker->startup_artifacts.empty()) {
        const auto& artifact = worker->startup_artifacts.front();
        const size_t offset = worker->startup_offset;
        const size_t count =
            std::min<size_t>(workerlet::protocol::kMaxPayloadSize, artifact.bytes.size() - offset);
        const size_t queued = worker->inspector_enabled
                                  ? workerlet::detail::inspector_runtime_queued_bytes(worker)
                                  : worker->write_buffer.size() - worker->write_offset;
        if (queued + count + workerlet::protocol::kHeaderSize > worker->max_queued_bytes) {
            break;
        }
        workerlet::protocol::Frame frame;
        frame.type = artifact.type;
        frame.request_id = 0;
        frame.flags = offset == 0 ? artifact.flags | workerlet::protocol::kFlagStart : 0;
        const bool last = offset + count == artifact.bytes.size();
        if (last) {
            frame.flags |= workerlet::protocol::kFlagEnd;
        }
        frame.payload.assign(artifact.bytes.begin() + offset,
                             artifact.bytes.begin() + offset + count);
        const workerlet_result result = workerlet::detail::queue_frame(worker, frame);
        if (result != WORKERLET_OK) {
            return result;
        }
        worker->startup_offset += count;
        if (last) {
            worker->startup_artifacts.pop_front();
            worker->startup_offset = 0;
        }
    }
    if (worker->startup_artifacts.empty()) {
        worker->startup_bytes = 0;
    }
    return WORKERLET_OK;
}

workerlet_result flush_worker_outbound(workerlet_worker* worker, bool allow_poll_wait,
                                       size_t* flushed_bytes = nullptr) {
    if (flushed_bytes) {
        *flushed_bytes = 0;
    }
    if (!worker || worker->closed) {
        return WORKERLET_CLOSED;
    }
    const auto clock_result = workerlet::detail::advance_channel_clock(worker);
    if (clock_result != WORKERLET_OK)
        return clock_result;
    // Total EAGAIN retry window for this flush call: once the first
    // WOULD_BLOCK appears, all subsequent EAGAIN waits share one deadline
    // instead of resetting a fresh per-poll timeout each time.
    std::chrono::steady_clock::time_point eagain_poll_deadline{};
    if (worker->inspector_enabled) {
        for (;;) {
            if (!worker->has_current_wire_frame) {
                if (!worker->inspector_control_lane.empty()) {
                    worker->current_wire_frame = std::move(worker->inspector_control_lane.front());
                    worker->inspector_control_lane.pop_front();
                    if (!worker->current_wire_frame.reserved_shutdown_prepare) {
                        worker->inspector_control_bytes -= worker->current_wire_frame.wire.size();
                    }
                    worker->has_current_wire_frame = true;
                    worker->current_wire_offset = 0;
                } else {
                    if (worker->runtime_lane.empty() && !worker->startup_artifacts.empty()) {
                        const workerlet_result result = refill_startup_queue(worker);
                        if (result != WORKERLET_OK) {
                            return result;
                        }
                    }
                    const bool has_l1 = !worker->runtime_lane.empty();
                    const bool has_l2 =
                        !worker->client_shutting_down && !worker->inspector_payload_lane.empty();
                    if (!has_l1 && !has_l2) {
                        return WORKERLET_OK;
                    }
                    const bool pick_l2 = has_l2 && (!has_l1 || !worker->last_picked_lane2);
                    if (pick_l2) {
                        worker->current_wire_frame =
                            std::move(worker->inspector_payload_lane.front());
                        worker->inspector_payload_lane.pop_front();
                        worker->inspector_payload_bytes -= worker->current_wire_frame.wire.size();
                        worker->last_picked_lane2 = true;
                    } else {
                        worker->current_wire_frame = std::move(worker->runtime_lane.front());
                        worker->runtime_lane.pop_front();
                        worker->runtime_lane_bytes -= worker->current_wire_frame.wire.size();
                        worker->last_picked_lane2 = false;
                    }
                    worker->has_current_wire_frame = true;
                    worker->current_wire_offset = 0;
                }
            }
            const workerlet_result wr = write_slice_with_poll(
                worker, worker->current_wire_frame.wire.data(),
                worker->current_wire_frame.wire.size(), &worker->current_wire_offset,
                allow_poll_wait, true, &eagain_poll_deadline, flushed_bytes);
            if (wr != WORKERLET_OK) {
                return wr;
            }
            worker->has_current_wire_frame = false;
            worker->current_wire_frame = workerlet_worker::OutboundFrame{};
            worker->current_wire_offset = 0;
        }
    }
    for (;;) {
        const workerlet_result wr = write_slice_with_poll(
            worker, worker->write_buffer.data(), worker->write_buffer.size(), &worker->write_offset,
            allow_poll_wait, false, &eagain_poll_deadline, flushed_bytes);
        if (wr != WORKERLET_OK) {
            return wr;
        }
        worker->write_buffer.clear();
        worker->write_offset = 0;
        if (worker->startup_artifacts.empty()) {
            break;
        }
        const workerlet_result result = refill_startup_queue(worker);
        if (result != WORKERLET_OK) {
            return result;
        }
    }
    const size_t shrink_threshold = worker->protocol_ready ? (128u * 1024u) : (16u * 1024u);
    if (worker->write_buffer.capacity() > shrink_threshold) {
        std::vector<uint8_t> compact(0);
        if (worker->protocol_ready) {
            compact.reserve(16u * 1024u);
        }
        worker->write_buffer.swap(compact);
    }
    return WORKERLET_OK;
}

} // namespace

namespace workerlet {
namespace detail {

void close_worker_transport(workerlet_worker* worker, bool teardown_channels) {
    if (!worker) {
        return;
    }
    worker->closed = true;
    if (teardown_channels) {
        worker->channel_registry.teardown_all(workerlet::protocol::kCancelDisconnect);
    }
    if (worker->fd >= 0) {
        close(worker->fd);
        worker->fd = -1;
    }
    worker->requests.clear();
    worker->pending_cancel_requests.clear();
    worker->active_tail_ids.clear();
    worker->canceled_requests.clear();
    worker->canceled_request_order.clear();
    worker->write_buffer.clear();
    worker->write_offset = 0;
    worker->startup_artifacts.clear();
    worker->startup_bytes = 0;
    worker->startup_offset = 0;
    clear_inspector_lanes(worker);
}

workerlet_result queue_frame(workerlet_worker* worker, const protocol::Frame& frame) {
    std::vector<uint8_t> wire(0);
    if (!workerlet::protocol::encode(frame, &wire)) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    if (worker && worker->inspector_enabled) {
        return queue_runtime_frame_inspector(worker, frame.type, frame.request_id, std::move(wire));
    }
    return queue_wire(worker, wire);
}

workerlet_result resolve_protocol_options(const workerlet_protocol_options* options,
                                          ResolvedProtocol* out) {
    if (!options) {
        *out = ResolvedProtocol();
        return WORKERLET_OK;
    }
    const uint32_t caller_size = options->struct_size;
    // Fixed prefix every caller must provide.
    if (caller_size < offsetof(workerlet_protocol_options, capabilities) + sizeof(uint32_t)) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    uint32_t descriptor_version = 0;
    std::memcpy(&descriptor_version, &options->descriptor_version, sizeof(descriptor_version));
    if (descriptor_version != WORKERLET_PROTOCOL_DESCRIPTOR_VERSION &&
        descriptor_version != WORKERLET_PROTOCOL_DESCRIPTOR_VERSION_2 &&
        descriptor_version != WORKERLET_PROTOCOL_DESCRIPTOR_VERSION_3) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    ResolvedProtocol resolved;
    uint16_t spawn_flags = 0;
    std::memcpy(&spawn_flags, &options->spawn_flags, sizeof(spawn_flags));
    std::memcpy(&resolved.capabilities, &options->capabilities, sizeof(resolved.capabilities));
    if ((spawn_flags & ~static_cast<uint16_t>(WORKERLET_SPAWN_FLAGS_KNOWN_MASK)) != 0) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    resolved.spawn_flags = spawn_flags;
    if (options->wire_version != workerlet::protocol::kVersion) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    if ((resolved.capabilities & ~workerlet::protocol::kPublicCapabilitiesKnownMask) != 0 ||
        !workerlet::protocol::capabilities_satisfy_closure(resolved.capabilities)) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    const bool wants_module_worker =
        (resolved.capabilities & workerlet::protocol::kCapModuleWorker) != 0;
    const bool wants_compat_v2 =
        (resolved.capabilities &
         (workerlet::protocol::kCapNodejsCompat | workerlet::protocol::kCapServiceWorker)) != 0;
    if (descriptor_version == WORKERLET_PROTOCOL_DESCRIPTOR_VERSION) {
        if (wants_module_worker || wants_compat_v2) {
            return WORKERLET_INVALID_ARGUMENT;
        }
    } else {
        if (!options_covers(options, offsetof(workerlet_protocol_options, module_worker),
                            sizeof(options->module_worker), caller_size)) {
            return WORKERLET_INVALID_ARGUMENT;
        }
        const workerlet_module_worker_options* mw = nullptr;
        std::memcpy(&mw, &options->module_worker, sizeof(mw));
        if (!wants_module_worker) {
            if (mw != nullptr) {
                return WORKERLET_INVALID_ARGUMENT;
            }
        } else {
            resolved.module_worker = true;
            resolved.module_worker_ext = workerlet::protocol::ModuleWorkerHelloExtension{};
            resolved.module_worker_ext.max_active_tails = 0; // derive from max_inflight if 0
            if (mw != nullptr) {
                if (mw->struct_size != sizeof(workerlet_module_worker_options) ||
                    mw->version != WORKERLET_MODULE_WORKER_OPTIONS_VERSION || mw->reserved != 0 ||
                    mw->tail_timeout_ms > workerlet::protocol::kMaxModuleWorkerTailTimeoutMs ||
                    mw->max_active_tails > workerlet::protocol::kMaxModuleWorkerActiveTails ||
                    mw->binding_env_count >
                        workerlet::protocol::kMaxModuleWorkerBindingEnvEntries ||
                    (mw->binding_env_count != 0 && mw->binding_env_entries == nullptr)) {
                    return WORKERLET_INVALID_ARGUMENT;
                }
                resolved.module_worker_ext.tail_timeout_ms = mw->tail_timeout_ms;
                resolved.module_worker_ext.max_active_tails = mw->max_active_tails;
                resolved.module_worker_ext.binding_env_entries.reserve(mw->binding_env_count);
                for (uint32_t i = 0; i < mw->binding_env_count; ++i) {
                    const workerlet_binding_env_entry& entry = mw->binding_env_entries[i];
                    if (!entry.binding_id || !entry.env_name) {
                        return WORKERLET_INVALID_ARGUMENT;
                    }
                    std::string binding_id(entry.binding_id);
                    std::string env_name(entry.env_name);
                    if (!workerlet::protocol::valid_module_worker_binding_id(binding_id) ||
                        !workerlet::protocol::valid_module_worker_env_name(env_name)) {
                        return WORKERLET_INVALID_ARGUMENT;
                    }
                    resolved.module_worker_ext.binding_env_entries.emplace_back(
                        std::move(binding_id), std::move(env_name));
                }
                std::sort(
                    resolved.module_worker_ext.binding_env_entries.begin(),
                    resolved.module_worker_ext.binding_env_entries.end(),
                    [](const std::pair<std::string, std::string>& a,
                       const std::pair<std::string, std::string>& b) { return a.first < b.first; });
                std::set<std::string> seen_env_names;
                for (size_t i = 0; i < resolved.module_worker_ext.binding_env_entries.size(); ++i) {
                    if (i > 0 && resolved.module_worker_ext.binding_env_entries[i - 1].first ==
                                     resolved.module_worker_ext.binding_env_entries[i].first) {
                        return WORKERLET_INVALID_ARGUMENT;
                    }
                    if (!seen_env_names
                             .insert(resolved.module_worker_ext.binding_env_entries[i].second)
                             .second) {
                        return WORKERLET_INVALID_ARGUMENT;
                    }
                }
                if (workerlet::protocol::hello_module_worker_extension_body_size(
                        resolved.module_worker_ext) >
                    workerlet::protocol::kMaxModuleWorkerHelloExtBytes) {
                    return WORKERLET_INVALID_ARGUMENT;
                }
            }
        }
    }
    if (descriptor_version >= WORKERLET_PROTOCOL_DESCRIPTOR_VERSION_3) {
        static constexpr uint64_t kMaxBorrowedSourceBytes = 16ULL * 1024ULL * 1024ULL;
        if (!options_covers(options, offsetof(workerlet_protocol_options, borrowed_source_handle),
                            sizeof(options->borrowed_source_handle), caller_size) ||
            !options_covers(options, offsetof(workerlet_protocol_options, borrowed_source_size),
                            sizeof(options->borrowed_source_size), caller_size)) {
            return WORKERLET_INVALID_ARGUMENT;
        }
        int64_t handle = -1;
        uint64_t size = 0;
        std::memcpy(&handle, &options->borrowed_source_handle, sizeof(handle));
        std::memcpy(&size, &options->borrowed_source_size, sizeof(size));
        if (handle == -1) {
            if (size != 0) {
                return WORKERLET_INVALID_ARGUMENT;
            }
        } else {
            if (size == 0 || size > kMaxBorrowedSourceBytes) {
                return WORKERLET_INVALID_ARGUMENT;
            }
#if defined(_WIN32)
            if (handle <= 0 ||
                reinterpret_cast<HANDLE>(static_cast<uintptr_t>(handle)) == INVALID_HANDLE_VALUE) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            const HANDLE src_h = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(handle));
            void* rw_view = MapViewOfFile(src_h, FILE_MAP_WRITE, 0, 0, 0);
            if (rw_view != nullptr) {
                UnmapViewOfFile(rw_view);
                workerlet::abi::set_error("borrowed_source_handle must not grant write access");
                return WORKERLET_INVALID_ARGUMENT;
            }
            void* ro_view = MapViewOfFile(src_h, FILE_MAP_READ, 0, 0, static_cast<SIZE_T>(size));
            if (ro_view == nullptr) {
                workerlet::abi::set_error(
                    "borrowed_source_handle must grant read access for borrowed_source_size");
                return WORKERLET_INVALID_ARGUMENT;
            }
            UnmapViewOfFile(ro_view);
#else
            if (handle < 0 || handle > static_cast<int64_t>(std::numeric_limits<int>::max())) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            const int source_fd = static_cast<int>(handle);
            const int fd_flags = fcntl(source_fd, F_GETFL);
            if (fd_flags < 0 || (fd_flags & O_ACCMODE) != O_RDONLY) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            struct stat st;
            if (fstat(source_fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
                static_cast<uint64_t>(st.st_size) != size) {
                return WORKERLET_INVALID_ARGUMENT;
            }
#endif
            resolved.borrowed_source_handle = handle;
            resolved.borrowed_source_size = size;
        }
    }
    // Channel features ride on the A2 layout (frozen v4.1): every
    // channel capability requires WORKERLET_PROTOCOL_CAP_CHANNEL_LAYOUT_A2
    // and DUPLEX; the closure check above enforces exactly that.
    if (options_covers(options, offsetof(workerlet_protocol_options, reserved32), sizeof(uint32_t),
                       caller_size)) {
        uint32_t reserved32 = 0;
        std::memcpy(&reserved32, &options->reserved32, sizeof(reserved32));
        if (reserved32 != 0) {
            return WORKERLET_INVALID_ARGUMENT;
        }
    }
    // Channel limits (A2): zero selects the deployment default;
    // nonzero values must satisfy the frozen Hello extension bounds
    // (validate_channel_limits mirrors the wire-side contract).
    workerlet::protocol::ChannelLimits limits;
    limits.max_channels = 128;
    limits.max_message_bytes = 1024u * 1024u;
    limits.reassembly_budget_bytes = 16u * 1024u * 1024u;
    limits.send_budget_bytes = 16u * 1024u * 1024u;
    limits.close_timeout_ms = 5000;
    limits.dial_timeout_ms = 10000;
    limits.idle_timeout_ms = 0;
    limits.per_channel_queue_bytes = 4u * 1024u * 1024u;
#define WORKERLET_READ_OPTION_U32(field)                                                           \
    do {                                                                                           \
        if (options_covers(options, offsetof(workerlet_protocol_options, field), sizeof(uint32_t), \
                           caller_size)) {                                                         \
            uint32_t value = 0;                                                                    \
            std::memcpy(&value, &options->field, sizeof(value));                                   \
            if (value != 0) {                                                                      \
                limits.field = value;                                                              \
            }                                                                                      \
        }                                                                                          \
    } while (0)
#define WORKERLET_READ_OPTION_U64(field)                                                           \
    do {                                                                                           \
        if (options_covers(options, offsetof(workerlet_protocol_options, field), sizeof(uint64_t), \
                           caller_size)) {                                                         \
            uint64_t value = 0;                                                                    \
            std::memcpy(&value, &options->field, sizeof(value));                                   \
            if (value != 0) {                                                                      \
                limits.field = value;                                                              \
            }                                                                                      \
        }                                                                                          \
    } while (0)
    WORKERLET_READ_OPTION_U32(max_channels);
    WORKERLET_READ_OPTION_U64(max_message_bytes);
    WORKERLET_READ_OPTION_U64(reassembly_budget_bytes);
    WORKERLET_READ_OPTION_U64(send_budget_bytes);
    WORKERLET_READ_OPTION_U32(close_timeout_ms);
    WORKERLET_READ_OPTION_U32(dial_timeout_ms);
    WORKERLET_READ_OPTION_U32(idle_timeout_ms);
    WORKERLET_READ_OPTION_U32(per_channel_queue_bytes);
#undef WORKERLET_READ_OPTION_U32
#undef WORKERLET_READ_OPTION_U64
    if (!workerlet::protocol::validate_channel_limits(limits)) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    resolved.limits = limits;
    *out = resolved;
    return WORKERLET_OK;
}

workerlet_result send_hello(workerlet_worker* worker, const workerlet_worker_config& config,
                            const CapabilityPolicy& validated_capability,
                            uint32_t file_descriptor_limit,
                            uint32_t preinstalled_sandbox_features) {
    workerlet::protocol::Frame frame;
    frame.type = workerlet::protocol::kHello;
    frame.flags = 0;
    frame.request_id = 0;
    // The registry validates the host's own HELLO (bootstrap rule);
    // it needs the wire version on the in-memory frame.
    workerlet::protocol::append_u32(&frame.payload, WORKERLET_ABI_VERSION);
    workerlet::protocol::append_u64(&frame.payload, config.js_heap_limit);
    workerlet::protocol::append_u64(&frame.payload, config.process_memory_limit);
    workerlet::protocol::append_u32(&frame.payload, file_descriptor_limit);
    workerlet::protocol::append_u64(&frame.payload, config.request_timeout_ms);
    workerlet::protocol::append_u32(&frame.payload, config.js_stack_size);
    workerlet::protocol::append_u32(&frame.payload, config.max_inflight_requests);
    workerlet::protocol::append_u32(&frame.payload, config.initial_stream_window);
    workerlet::protocol::append_u32(&frame.payload, config.max_header_bytes);
    workerlet::protocol::append_u32(&frame.payload, config.max_queued_bytes);
    frame.payload.push_back(config.strict_sandbox);
    workerlet::protocol::append_u32(&frame.payload, config.sandbox_required_features);
    workerlet::protocol::append_u32(&frame.payload, preinstalled_sandbox_features);
    const char* ca_bundle = config.tls_ca_bundle_path ? config.tls_ca_bundle_path : "";
    if (!append_string16(&frame.payload, reinterpret_cast<const uint8_t*>(ca_bundle),
                         std::strlen(ca_bundle))) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    workerlet::protocol::append_u64(&frame.payload, config.max_fetch_request_body_bytes);
    workerlet::protocol::append_u64(&frame.payload, config.max_fetch_response_body_bytes);
    const workerlet_egress_policy* policy = config.egress_policy;
    workerlet::protocol::append_u32(
        &frame.payload,
        static_cast<uint32_t>(policy ? policy->default_action : WORKERLET_EGRESS_DENY));
    workerlet::protocol::append_u32(&frame.payload, policy ? policy->rule_count : 0);
    if (policy) {
        for (uint32_t index = 0; index < policy->rule_count; ++index) {
            const workerlet_egress_rule& rule = policy->rules[index];
            workerlet::protocol::append_u32(&frame.payload, static_cast<uint32_t>(rule.action));
            workerlet::protocol::append_u16(&frame.payload, rule.port_start);
            workerlet::protocol::append_u16(&frame.payload, rule.port_end);
            workerlet::protocol::append_u32(&frame.payload, rule.rule_id);
            if (!append_string16(&frame.payload, reinterpret_cast<const uint8_t*>(rule.target),
                                 std::strlen(rule.target))) {
                return WORKERLET_INVALID_ARGUMENT;
            }
        }
    }
    frame.payload.push_back(policy ? 1 : 0);
    const workerlet_capability_policy* capability = config.capability_policy;
    workerlet::protocol::append_u32(&frame.payload, capability ? capability->version : 0);
    const char* application_identity =
        capability && capability->application_identity ? capability->application_identity : "";
    if (!append_string16(&frame.payload, reinterpret_cast<const uint8_t*>(application_identity),
                         std::strlen(application_identity))) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    workerlet::protocol::append_u16(
        &frame.payload, static_cast<uint16_t>(capability ? capability->allowed_module_count : 0));
    if (capability) {
        for (uint32_t index = 0; index < capability->allowed_module_count; ++index) {
            const char* module = capability->allowed_modules[index];
            if (!append_string16(&frame.payload, reinterpret_cast<const uint8_t*>(module),
                                 std::strlen(module))) {
                return WORKERLET_INVALID_ARGUMENT;
            }
        }
    }
    workerlet::protocol::append_u16(&frame.payload,
                                    static_cast<uint16_t>(capability ? capability->rule_count : 0));
    if (capability) {
        for (uint32_t index = 0; index < capability->rule_count; ++index) {
            const workerlet_permission_rule& rule = capability->rules[index];
            workerlet::protocol::append_u32(&frame.payload, static_cast<uint32_t>(rule.action));
            workerlet::protocol::append_u32(&frame.payload, static_cast<uint32_t>(rule.permission));
            workerlet::protocol::append_u32(&frame.payload, rule.rule_id);
            const char* resource = rule.resource ? rule.resource : "";
            if (!append_string16(&frame.payload, reinterpret_cast<const uint8_t*>(resource),
                                 std::strlen(resource))) {
                return WORKERLET_INVALID_ARGUMENT;
            }
        }
    }
    const workerlet_egress_policy* capability_net = capability ? capability->net_policy : NULL;
    workerlet::protocol::append_u32(
        &frame.payload, static_cast<uint32_t>(capability_net ? capability_net->default_action
                                                             : WORKERLET_EGRESS_DENY));
    workerlet::protocol::append_u32(&frame.payload,
                                    capability_net ? capability_net->rule_count : 0);
    if (capability_net) {
        for (uint32_t index = 0; index < capability_net->rule_count; ++index) {
            const workerlet_egress_rule& rule = capability_net->rules[index];
            workerlet::protocol::append_u32(&frame.payload, static_cast<uint32_t>(rule.action));
            workerlet::protocol::append_u16(&frame.payload, rule.port_start);
            workerlet::protocol::append_u16(&frame.payload, rule.port_end);
            workerlet::protocol::append_u32(&frame.payload, rule.rule_id);
            if (!append_string16(&frame.payload, reinterpret_cast<const uint8_t*>(rule.target),
                                 std::strlen(rule.target))) {
                return WORKERLET_INVALID_ARGUMENT;
            }
        }
    }
    const std::vector<std::pair<std::string, std::string>>& environment =
        validated_capability.env_entries();
    workerlet::protocol::append_u16(&frame.payload, static_cast<uint16_t>(environment.size()));
    for (std::vector<std::pair<std::string, std::string>>::const_iterator it = environment.begin();
         it != environment.end(); ++it) {
        if (!append_string16(&frame.payload, reinterpret_cast<const uint8_t*>(it->first.data()),
                             it->first.size())) {
            return WORKERLET_INVALID_ARGUMENT;
        }
        if (!append_string16(&frame.payload, reinterpret_cast<const uint8_t*>(it->second.data()),
                             it->second.size())) {
            return WORKERLET_INVALID_ARGUMENT;
        }
    }
    // Amended §1.2 (v4.1) & module-worker-runtime.md §5.2:
    // [startup payload][optional A2 limits extension][optional Module Worker extension]
    // [8-byte capability tail].
    if ((worker->protocol_capabilities & workerlet::protocol::kCapChannelLayoutA2) != 0 &&
        !workerlet::protocol::append_hello_a2_extension(&frame.payload, worker->protocol_limits)) {
        return WORKERLET_INTERNAL_ERROR;
    }
    if (worker->module_worker_enabled && !workerlet::protocol::append_hello_module_worker_extension(
                                             &frame.payload, worker->module_worker_ext)) {
        return WORKERLET_INTERNAL_ERROR;
    }
    if (worker->memory_budget != UINT64_MAX) {
        workerlet::protocol::append_u64(&frame.payload, worker->memory_budget);
    }
    workerlet::protocol::append_u32(&frame.payload, worker->protocol_capabilities);
    workerlet::protocol::append_u32(&frame.payload, 0);
    // The registry validates the host's own HELLO first (bootstrap
    // rule: HELLO is frame one, from the host).
    if (worker->channel_registry_live) {
        const workerlet::ChannelRegistry::ApplyResult applied =
            worker->channel_registry.apply(workerlet::ChannelSide::Host, frame);
        if (!applied.accepted) {
            return WORKERLET_INTERNAL_ERROR;
        }
    }
    return queue_frame(worker, frame);
}

} // namespace detail

WorkerExitStatus destroy_worker_with_status(workerlet_worker* worker) noexcept {
    WorkerExitStatus status;
    if (!worker) {
        return status;
    }
    // §13.3: abortive cleanup. destroy never attempts graceful shutdown —
    // a caller who wants a graceful stop must run the documented sequence
    // shutdown → flush → drain EXIT → destroy explicitly (the Host's
    // normal-stop path does). In-flight requests are terminated without
    // warning; the worker is SIGKILLed (cooperative SIGTERM is not part of
    // the abortive contract). Teardown allocates nothing and never throws
    // (spec §10.2): close, signal and reap below are unconditional, and
    // the child is always reaped before destroy returns.
    if (worker->fd >= 0) {
        close(worker->fd);
        worker->fd = -1;
    }
    worker->closed = true;
#if defined(_WIN32)
    if (worker->process != NULL) {
        // A short natural-exit window keeps the reap cheap for workers that
        // are already gone; anything still alive is terminated and reaped.
        if (!wait_for_child(worker->process, 50, &status)) {
            status.destroy_forced = true;
            terminate_process(worker->process);
            wait_for_child(worker->process, 250, &status, true);
        }
        CloseHandle(worker->process);
        worker->process = NULL;
    }
    if (worker->job_handle != NULL) {
        CloseHandle(worker->job_handle);
        worker->job_handle = NULL;
    }
#else
    if (worker->pid > 0) {
        // A short natural-exit window keeps the reap cheap for workers that
        // are already gone; anything still alive is SIGKILLed and reaped.
        if (!wait_for_child(worker->pid, 50, &status)) {
            status.destroy_forced = true;
            kill(worker->pid, SIGKILL);
            wait_for_child(worker->pid, 250, &status, true);
        }
    }
#endif
    delete worker;
    return status;
}

workerlet_result cancel_request_with_disposition(workerlet_worker* worker, uint64_t request_id,
                                                 bool* withdrawn_locally) {
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            return cancel_request_impl(worker, request_id, withdrawn_locally);
        },
        "cancel_request_with_disposition: out of memory",
        "cancel_request_with_disposition: internal error");
}

workerlet_result client_flush_nonblocking(workerlet_worker* worker, size_t* flushed_bytes) {
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result { return flush_worker_outbound(worker, false, flushed_bytes); },
        "client_flush_nonblocking: out of memory", "client_flush_nonblocking: internal error");
}

} // namespace workerlet

extern "C" {

void workerlet_resource_limits_init(workerlet_resource_limits* limits) {
    if (!limits) {
        return;
    }
    std::memset(limits, 0, sizeof(*limits));
    limits->struct_size = sizeof(*limits);
}

workerlet_result workerlet_worker_config_init_sized(workerlet_worker_config* config, uint32_t size,
                                                    uint32_t abi_version) {
    workerlet::abi::clear_error();
    if (!config || size != sizeof(*config) || abi_version != WORKERLET_ABI_VERSION) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    std::memset(config, 0, sizeof(*config));
    config->struct_size = sizeof(*config);
    config->abi_version = WORKERLET_ABI_VERSION;
    config->js_heap_limit = 64u * 1024u * 1024u;
#if defined(WORKERLET_ASAN_BUILD) || defined(WORKERLET_TSAN_BUILD)
    // ASan/TSan reserve large shadow ranges that are incompatible with the
    // production default; instrumented builds still enforce js_heap_limit
    // inside QuickJS.
    config->process_memory_limit = 0;
#else
    config->process_memory_limit = 256u * 1024u * 1024u;
#endif
    config->request_timeout_ms = 30000;
    config->js_stack_size = 1024u * 1024u;
    config->max_inflight_requests = 128;
    config->max_header_bytes = 64u * 1024u;
    config->max_queued_bytes = 4u * 1024u * 1024u;
    config->initial_stream_window = 256u * 1024u;
    config->strict_sandbox = 0;
    config->tls_ca_bundle_path = NULL;
    config->max_fetch_request_body_bytes = 0;
    config->max_fetch_response_body_bytes = 0;
    config->sandbox_required_features = 0;
    config->sandbox_reserved = 0;
    config->sandbox_cgroup_path = NULL;
    config->resource_limits = NULL;
    config->egress_policy = NULL;
    config->capability_policy = NULL;
    config->sandbox_network_namespace_fd = -1;
    config->egress_reserved = 0;
    return WORKERLET_OK;
}

const char* workerlet_result_string(workerlet_result result) {
    // The C ABI accepts unknown numeric codes. Read their representation as
    // the underlying integer without loading an out-of-range C++ enum value.
    std::underlying_type<workerlet_result>::type code;
    std::memcpy(&code, &result, sizeof(code));
    switch (code) {
    case WORKERLET_OK:
        return "ok";
    case WORKERLET_WOULD_BLOCK:
        return "operation would block";
    case WORKERLET_CLOSED:
        return "worker is closed";
    case WORKERLET_INVALID_ARGUMENT:
        return "invalid argument";
    case WORKERLET_PROTOCOL_ERROR:
        return "protocol error";
    case WORKERLET_SYSTEM_ERROR:
        return "system error";
    case WORKERLET_CHILD_ERROR:
        return "worker process error";
    case WORKERLET_OUT_OF_MEMORY:
        return "out of memory";
    case WORKERLET_INTERNAL_ERROR:
        return "internal error";
    }
    return "unknown result";
}

const char* workerlet_last_error(void) {
    return workerlet::abi::error_detail_set ? workerlet::abi::error_detail : NULL;
}

workerlet_result workerlet_protocol_options_init(workerlet_protocol_options* options,
                                                 uint32_t caller_size) {
    workerlet::abi::clear_error();
    if (!options) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    // Fixed prefix every caller must provide (through capabilities).
    if (caller_size < offsetof(workerlet_protocol_options, capabilities) + sizeof(uint32_t)) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    // Two-way size negotiation: write only what the caller's buffer
    // covers; struct_size records the caller's allocation so spawn_ex
    // reads exactly the fields init could have set.
    const size_t write_size = caller_size < sizeof(*options) ? caller_size : sizeof(*options);
    std::memset(options, 0, write_size);
    options->struct_size = caller_size;
    options->descriptor_version = WORKERLET_PROTOCOL_DESCRIPTOR_VERSION;
    options->wire_version = workerlet::protocol::kVersion;
    if (caller_size >= offsetof(workerlet_protocol_options, borrowed_source_handle) +
                           sizeof(options->borrowed_source_handle)) {
        options->borrowed_source_handle = -1;
    }
    return WORKERLET_OK;
}

workerlet_result workerlet_worker_get_protocol_info(const workerlet_worker* worker,
                                                    workerlet_protocol_info* out_info,
                                                    uint32_t caller_size) {
    workerlet::abi::clear_error();
    if (!worker || !out_info) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    if (caller_size < offsetof(workerlet_protocol_info, host_capabilities) + sizeof(uint32_t)) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    if (!worker->protocol_ready) {
        return WORKERLET_WOULD_BLOCK;
    }
    workerlet_protocol_info info = {};
    info.struct_size = caller_size;
    info.descriptor_version = WORKERLET_PROTOCOL_DESCRIPTOR_VERSION;
    info.wire_version = workerlet::protocol::kVersion;
    info.host_capabilities = worker->protocol_capabilities;
    info.worker_capabilities = worker->worker_capabilities;
    info.effective_capabilities = worker->protocol_capabilities & worker->worker_capabilities;
    std::memcpy(out_info, &info, std::min<size_t>(caller_size, sizeof(info)));
    return WORKERLET_OK;
}

void workerlet_worker_destroy(workerlet_worker* worker) {
    (void)workerlet::destroy_worker_with_status(worker);
}

int workerlet_worker_fd(const workerlet_worker* worker) {
    return worker && !worker->closed ? worker->fd : -1;
}

int64_t workerlet_worker_pid(const workerlet_worker* worker) {
#if defined(_WIN32)
    return worker && worker->process != NULL ? static_cast<int64_t>(GetProcessId(worker->process))
                                             : -1;
#else
    return worker ? static_cast<int64_t>(worker->pid) : -1;
#endif
}

uint32_t workerlet_available_cpu_count(void) {
    // Frozen conservative fallback (spec §10.2): 1 CPU on internal error,
    // with workerlet_last_error() set. Documented in runtime.h.
    return workerlet::abi::guard_value(&workerlet_available_cpu_count_impl,
                                       /*conservative=*/1,
                                       "workerlet_available_cpu_count: topology query failed");
}

workerlet_result workerlet_available_cpu_at(uint32_t index, uint32_t* out_cpu) {
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            if (!out_cpu) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            const std::vector<uint32_t> cpus = workerlet::topology::available_cpus();
            if (index >= cpus.size()) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            *out_cpu = cpus[index];
            return WORKERLET_OK;
        },
        "workerlet_available_cpu_at: out of memory",
        "workerlet_available_cpu_at: topology query failed");
}

uint32_t workerlet_recommended_worker_count(void) {
    // Frozen conservative fallback (spec §10.2): 1 worker on internal
    // error, with workerlet_last_error() set. Documented in runtime.h.
    return workerlet::abi::guard_value(&workerlet_recommended_worker_count_impl,
                                       /*conservative=*/1,
                                       "workerlet_recommended_worker_count: topology query failed");
}

workerlet_result workerlet_worker_set_cpu_affinity(workerlet_worker* worker, uint32_t cpu) {
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
#if defined(_WIN32)
            if (!worker || worker->process == NULL) {
                return WORKERLET_INVALID_ARGUMENT;
            }
#else
            if (!worker || worker->pid <= 0) {
                return WORKERLET_INVALID_ARGUMENT;
            }
#endif
#if defined(__linux__)
            if (cpu >= CPU_SETSIZE) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            const std::vector<uint32_t> cpus = workerlet::topology::available_cpus();
            if (std::find(cpus.begin(), cpus.end(), cpu) == cpus.end()) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            cpu_set_t affinity;
            CPU_ZERO(&affinity);
            CPU_SET(cpu, &affinity);
            return sched_setaffinity(worker->pid, sizeof(affinity), &affinity) == 0
                       ? WORKERLET_OK
                       : WORKERLET_SYSTEM_ERROR;
#elif defined(_WIN32)
            // SetProcessAffinityMask restricts the whole worker process to the
            // given CPU, mirroring sched_setaffinity(pid) on Linux: the child's
            // threads all inherit the process mask. The cpu must fall inside the
            // caller's own mask (the worker inherits it at spawn), validated
            // through the same topology surface as the Linux branch. The mask is
            // one DWORD_PTR (current processor group only), so CPUs outside that
            // width are not representable and reject here; available_cpus()
            // never returns them.
            const uint32_t width = sizeof(DWORD_PTR) * 8;
            if (cpu >= width) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            const std::vector<uint32_t> cpus = workerlet::topology::available_cpus();
            if (std::find(cpus.begin(), cpus.end(), cpu) == cpus.end()) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            if (!SetProcessAffinityMask(worker->process, static_cast<DWORD_PTR>(1) << cpu)) {
                errno = GetLastError() == ERROR_INVALID_PARAMETER ? EINVAL : EIO;
                return WORKERLET_SYSTEM_ERROR;
            }
            return WORKERLET_OK;
#else
            (void)cpu;
            errno = ENOTSUP;
            return WORKERLET_SYSTEM_ERROR;
#endif
        },
        "workerlet_worker_set_cpu_affinity: out of memory",
        "workerlet_worker_set_cpu_affinity: internal error");
}

workerlet_result workerlet_worker_load_bundle(workerlet_worker* worker, const uint8_t* bundle,
                                              size_t bundle_size) {
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            if (bundle_size > workerlet::kMaxStartupBundleBytes) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            const workerlet_result result = queue_chunked(worker, workerlet::protocol::kLoadBundle,
                                                          0, bundle, bundle_size, true, true);
            if (result == WORKERLET_OK) {
                // The bundle seals the binding sequence (§6): further
                // workerlet_worker_load_binding calls fail with INVALID_ARGUMENT.
                worker->bundle_loaded = true;
            }
            return result;
        },
        "workerlet_worker_load_bundle: out of memory",
        "workerlet_worker_load_bundle: internal error");
}

workerlet_result workerlet_worker_load_binding(workerlet_worker* worker,
                                               const workerlet_binding_descriptor* binding) {
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            if (!worker || !binding) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            if (worker->bundle_loaded) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            if (binding->version != WORKERLET_BINDING_DESCRIPTOR_VERSION ||
                binding->struct_size < sizeof(workerlet_binding_descriptor) ||
                !binding->binding_name) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            const std::string name(binding->binding_name);
            if (!workerlet::valid_binding_name(name)) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            if (binding->source.size > workerlet::kMaxBindingSourceBytes ||
                (binding->source.size != 0 && !binding->source.data)) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            if (binding->config_json.size > workerlet::kMaxBindingConfigBytes ||
                (binding->config_json.size != 0 && !binding->config_json.data)) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            if (binding->secret_count > workerlet::kMaxBindingSecrets ||
                (binding->secret_count != 0 && !binding->secrets)) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            for (uint32_t i = 0; i < binding->secret_count; ++i) {
                if (!binding->secrets[i].key) {
                    return WORKERLET_INVALID_ARGUMENT;
                }
                const std::string key(binding->secrets[i].key);
                if (!workerlet::valid_binding_secret_key(key) ||
                    binding->secrets[i].value.size > workerlet::kMaxBindingSecretValueBytes ||
                    (binding->secrets[i].value.size != 0 && !binding->secrets[i].value.data)) {
                    return WORKERLET_INVALID_ARGUMENT;
                }
            }
            const workerlet_binding_policy* policy = binding->policy;
            const workerlet_sandbox_requirements* sandbox = binding->sandbox;
            if (!policy || !sandbox) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            if (!valid_api_list(policy->modules, policy->module_count,
                                workerlet::kMaxBindingModules, 64, NULL) ||
                !valid_api_list(policy->net_rules, policy->net_rule_count,
                                workerlet::kMaxBindingRules, 1024, NULL) ||
                !valid_api_list(policy->fs_read, policy->fs_read_count, workerlet::kMaxBindingRules,
                                workerlet::kMaxBindingPathBytes, NULL) ||
                !valid_api_list(policy->fs_write, policy->fs_write_count,
                                workerlet::kMaxBindingRules, workerlet::kMaxBindingPathBytes,
                                NULL) ||
                !valid_api_list(policy->env, policy->env_count, workerlet::kMaxBindingEnvEntries,
                                256, NULL) ||
                !valid_api_list(policy->stdio, policy->stdio_count,
                                workerlet::kMaxBindingStdioEntries, 16, NULL) ||
                !valid_api_list(sandbox->profiles, sandbox->profile_count, 6, 64, NULL)) {
                return WORKERLET_INVALID_ARGUMENT;
            }

            // Blob: u32 descriptor length, the descriptor sections, then the raw
            // source bytes (mirrors the worker's LOAD_BINDING decoder).
            std::vector<uint8_t> descriptor(0);
            if (!append_api_string16(&descriptor, name) ||
                !append_string32(&descriptor, binding->config_json.data,
                                 binding->config_json.size)) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            workerlet::protocol::append_u32(&descriptor, binding->secret_count);
            for (uint32_t i = 0; i < binding->secret_count; ++i) {
                if (!append_api_string16(&descriptor, std::string(binding->secrets[i].key)) ||
                    !append_string32(&descriptor, binding->secrets[i].value.data,
                                     binding->secrets[i].value.size)) {
                    return WORKERLET_INVALID_ARGUMENT;
                }
            }
            const struct {
                const char* const* items;
                uint32_t count;
            } lists[] = {
                {sandbox->profiles, sandbox->profile_count},
                {policy->modules, policy->module_count},
                {policy->net_rules, policy->net_rule_count},
                {policy->fs_read, policy->fs_read_count},
                {policy->fs_write, policy->fs_write_count},
                {policy->env, policy->env_count},
                {policy->stdio, policy->stdio_count},
            };
            for (size_t list = 0; list < sizeof(lists) / sizeof(lists[0]); ++list) {
                workerlet::protocol::append_u32(&descriptor, lists[list].count);
                for (uint32_t i = 0; i < lists[list].count; ++i) {
                    if (!append_api_string16(&descriptor, std::string(lists[list].items[i]))) {
                        return WORKERLET_INVALID_ARGUMENT;
                    }
                }
            }

            std::vector<uint8_t> blob(0);
            workerlet::protocol::append_u32(&blob, static_cast<uint32_t>(descriptor.size()));
            blob.insert(blob.end(), descriptor.begin(), descriptor.end());
            if (binding->source.size != 0) {
                blob.insert(blob.end(), binding->source.data,
                            binding->source.data + binding->source.size);
            }
            const workerlet_result queued =
                queue_chunked(worker, workerlet::protocol::kLoadBinding, 0,
                              blob.empty() ? NULL : &blob[0], blob.size(), true, true);
            if (queued == WORKERLET_OK) {
                worker->loaded_binding_count += 1;
                for (uint32_t i = 0; i < sandbox->profile_count; ++i) {
                    worker->binding_sandbox_profiles.push_back(std::string(sandbox->profiles[i]));
                }
            }
            return queued;
        },
        "workerlet_worker_load_binding: out of memory",
        "workerlet_worker_load_binding: internal error");
}

workerlet_result workerlet_worker_load_bundle_named(workerlet_worker* worker, const uint8_t* bundle,
                                                    size_t bundle_size, const char* source_name) {
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            return load_named_bundle_impl(worker, bundle, bundle_size, source_name, false, 0);
        },
        "workerlet_worker_load_bundle_named: out of memory",
        "workerlet_worker_load_bundle_named: internal error");
}

workerlet_result workerlet_worker_load_trusted_bytecode_named(workerlet_worker* worker,
                                                              const uint8_t* bytecode,
                                                              size_t bytecode_size,
                                                              const char* source_name) {
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            return load_named_bundle_impl(worker, bytecode, bytecode_size, source_name, true,
                                          workerlet::protocol::kFlagTrustedBytecode);
        },
        "workerlet_worker_load_trusted_bytecode_named: out of memory",
        "workerlet_worker_load_trusted_bytecode_named: internal error");
}

// begin_request with kFlagRequestEnd: worker marks request_ended
// immediately and skips initial request-direction credit.
workerlet_result workerlet_worker_begin_bodyless_request(workerlet_worker* worker,
                                                         uint64_t request_id, const char* method,
                                                         const char* url,
                                                         const workerlet_header* headers,
                                                         size_t header_count) {
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            // Reuse the validation and frame assembly of begin_request by setting
            // the flag; the shared impl handles it.
            return begin_request_impl(worker, request_id, method, url, headers, header_count,
                                      workerlet::protocol::kFlagRequestEnd);
        },
        "workerlet_worker_begin_bodyless_request: out of memory",
        "workerlet_worker_begin_bodyless_request: internal error");
}

workerlet_result workerlet_worker_begin_request(workerlet_worker* worker, uint64_t request_id,
                                                const char* method, const char* url,
                                                const workerlet_header* headers,
                                                size_t header_count) {
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            return begin_request_impl(worker, request_id, method, url, headers, header_count, 0);
        },
        "workerlet_worker_begin_request: out of memory",
        "workerlet_worker_begin_request: internal error");
}

workerlet_result workerlet_worker_write_request(workerlet_worker* worker, uint64_t request_id,
                                                const uint8_t* data, size_t size) {
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            if (!worker || request_id == 0 || (size && !data)) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            workerlet_worker::RequestState* state = worker->requests.find_ptr(request_id);
            if (!state || state->ended) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            if (size > state->credit) {
                return WORKERLET_WOULD_BLOCK;
            }
            const workerlet_result result = queue_chunked(worker, workerlet::protocol::kRequestBody,
                                                          request_id, data, size, false, false);
            if (result == WORKERLET_OK) {
                state->credit -= size;
            }
            return result;
        },
        "workerlet_worker_write_request: out of memory",
        "workerlet_worker_write_request: internal error");
}

workerlet_result workerlet_worker_end_request(workerlet_worker* worker, uint64_t request_id) {
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            if (!worker || request_id == 0) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            workerlet_worker::RequestState* state = worker->requests.find_ptr(request_id);
            if (!state || state->ended) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            workerlet::protocol::Frame frame;
            frame.type = workerlet::protocol::kRequestEnd;
            frame.flags = 0;
            frame.request_id = request_id;
            const workerlet_result result = workerlet::detail::queue_frame(worker, frame);
            if (result == WORKERLET_OK) {
                state->ended = true;
            }
            return result;
        },
        "workerlet_worker_end_request: out of memory",
        "workerlet_worker_end_request: internal error");
}

workerlet_result workerlet_worker_grant_response_credit(workerlet_worker* worker,
                                                        uint64_t request_id, uint32_t credit) {
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            if (!worker || request_id == 0 || credit == 0) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            if (!worker->requests.contains(request_id)) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            workerlet::protocol::Frame frame;
            frame.type = workerlet::protocol::kWindowUpdate;
            frame.flags = 0;
            frame.request_id = request_id;
            workerlet::protocol::append_u32(&frame.payload, credit);
            return workerlet::detail::queue_frame(worker, frame);
        },
        "workerlet_worker_grant_response_credit: out of memory",
        "workerlet_worker_grant_response_credit: internal error");
}

workerlet_result workerlet_worker_cancel(workerlet_worker* worker, uint64_t request_id) {
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result { return cancel_request_impl(worker, request_id, nullptr); },
        "workerlet_worker_cancel: out of memory", "workerlet_worker_cancel: internal error");
}

workerlet_result workerlet_worker_request_memory_metrics(workerlet_worker* worker) {
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            if (!worker) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            workerlet::protocol::Frame frame;
            frame.type = workerlet::protocol::kMemoryMetricsRequest;
            frame.flags = 0;
            frame.request_id = 0;
            return workerlet::detail::queue_frame(worker, frame);
        },
        "workerlet_worker_request_memory_metrics: out of memory",
        "workerlet_worker_request_memory_metrics: internal error");
}

workerlet_result workerlet_worker_flush(workerlet_worker* worker) {
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result { return flush_worker_outbound(worker, true); },
        "workerlet_worker_flush: out of memory", "workerlet_worker_flush: internal error");
}

workerlet_result workerlet_worker_next_event(workerlet_worker* worker, workerlet_event* event) {
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            if (!worker || !event || event->struct_size < sizeof(workerlet_event)) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            const auto clock_result = workerlet::detail::advance_channel_clock(worker);
            if (clock_result != WORKERLET_OK)
                return clock_result;
            // §13.2: the hard timeout killed the worker with requests inflight;
            // deliver the remaining terminal reasons before reporting the closed
            // channel. The construction mirrors the timeout branch (all fields
            // deterministic).
            if (worker->closed && !worker->pending_timeouts.empty()) {
                event->type = WORKERLET_EVENT_REQUEST_TIMEOUT;
                event->request_id = worker->pending_timeouts.front();
                worker->pending_timeouts.erase(worker->pending_timeouts.begin());
                event->flags = workerlet::protocol::kErrorFlagTimeout;
                event->status = 0;
                event->credit = 0;
                event->payload.data = NULL;
                event->payload.size = 0;
                return WORKERLET_OK;
            }
            for (;;) {
                // The hard-timeout path closes the descriptor and marks the
                // worker closed; once the terminal reasons have drained there is
                // nothing left to read. Reading a closed descriptor is UB on
                // Windows (_get_osfhandle indexes the CRT table), so report the
                // closed channel instead.
                if (worker->closed) {
                    return WORKERLET_CLOSED;
                }
                workerlet::protocol::Frame frame;
                const uint8_t* payload_data = NULL;
                size_t payload_size = 0;
                workerlet::protocol::ParseResult parse_result =
                    worker->parser.next_view(&frame, &payload_data, &payload_size);
                if (parse_result == workerlet::protocol::kParseError) {
                    return WORKERLET_PROTOCOL_ERROR;
                }
                if (parse_result == workerlet::protocol::kParseNeedMore) {
                    for (;;) {
                        size_t avail = 0;
                        uint8_t* dst = worker->parser.prepare_write(
                            worker->parser.recommended_read_size(), &avail);
                        if (!dst || avail == 0) {
                            return WORKERLET_PROTOCOL_ERROR;
                        }
                        const ssize_t read_size =
#if defined(_WIN32)
                            workerlet::win32::read_fd(worker->fd, dst, avail);
#else
                            read(worker->fd, dst, avail);
#endif
                        if (read_size > 0) {
                            worker->parser.commit_write(static_cast<size_t>(read_size));
                            break;
                        }
                        if (read_size == 0) {
                            workerlet::detail::close_worker_transport(worker, true);
                            // §13.1: every event construction must leave the unused
                            // fields at a deterministic value. next_event writes
                            // only what an event needs, so a reuser of one
                            // workerlet_event would otherwise see a previous event's
                            // flags/status/credit on EXIT (REQUEST_TIMEOUT zeroes
                            // all three; EXIT must match).
                            event->type = WORKERLET_EVENT_EXIT;
                            event->request_id = 0;
                            event->flags = 0;
                            event->status = 0;
                            event->credit = 0;
                            event->payload.data = NULL;
                            event->payload.size = 0;
                            return WORKERLET_OK;
                        }
                        if (errno == EINTR) {
                            continue;
                        }
                        if (errno == EAGAIN || errno == EWOULDBLOCK) {
                            if ((!worker->requests.empty() ||
                                 !worker->pending_cancel_requests.empty()) &&
                                !worker->inspector_paused) {
                                const std::chrono::steady_clock::time_point now =
                                    std::chrono::steady_clock::now();
                                uint64_t timed_out_id = 0;
                                bool has_timeout = false;
                                const auto check_watchdog =
                                    [&](uint64_t req_id,
                                        std::chrono::steady_clock::time_point deadline,
                                        std::chrono::steady_clock::time_point* observed) {
                                        const auto soft_deadline =
                                            deadline -
                                            std::chrono::milliseconds(kWorkerTimeoutGraceMs);
                                        if (now >= soft_deadline &&
                                            *observed == std::chrono::steady_clock::time_point{}) {
                                            *observed = now < deadline
                                                            ? deadline
                                                            : now + std::chrono::milliseconds(
                                                                        kWorkerTimeoutGraceMs);
                                        }
                                        if (*observed != std::chrono::steady_clock::time_point{} &&
                                            now >= *observed) {
                                            if (!has_timeout || req_id < timed_out_id) {
                                                timed_out_id = req_id;
                                                has_timeout = true;
                                            }
                                        }
                                    };
                                for (workerlet_worker::FlatRequestMap::Entry& slot :
                                     worker->requests.raw_slots()) {
                                    if (!slot.occupied) {
                                        continue;
                                    }
                                    check_watchdog(slot.first, slot.second.deadline,
                                                   &slot.second.observed_watchdog_deadline);
                                }
                                for (workerlet_worker::FlatPendingCancelMap::Entry& slot :
                                     worker->pending_cancel_requests.raw_slots()) {
                                    if (!slot.occupied) {
                                        continue;
                                    }
                                    check_watchdog(slot.first, slot.second.deadline,
                                                   &slot.second.observed_watchdog_deadline);
                                }
                                if (has_timeout) {
                                    terminate_process(
#if defined(_WIN32)
                                        worker->process);
#else
                                        worker->pid);
#endif
                                    // §13.2: every request still inflight is gone
                                    // with the killed worker and must receive a
                                    // terminal reason. The lowest timed-out id is
                                    // reported first; the rest drain in ascending id order.
                                    worker->pending_timeouts.clear();
                                    for (const workerlet_worker::FlatRequestMap::Entry& slot :
                                         worker->requests.raw_slots()) {
                                        if (slot.occupied && slot.first != timed_out_id) {
                                            worker->pending_timeouts.push_back(slot.first);
                                        }
                                    }
                                    for (const workerlet_worker::FlatPendingCancelMap::Entry& slot :
                                         worker->pending_cancel_requests.raw_slots()) {
                                        if (slot.occupied && slot.first != timed_out_id) {
                                            worker->pending_timeouts.push_back(slot.first);
                                        }
                                    }
                                    std::sort(worker->pending_timeouts.begin(),
                                              worker->pending_timeouts.end());
                                    workerlet::detail::close_worker_transport(worker, false);
                                    event->type = WORKERLET_EVENT_REQUEST_TIMEOUT;
                                    event->request_id = timed_out_id;
                                    event->flags = workerlet::protocol::kErrorFlagTimeout;
                                    event->status = 0;
                                    event->credit = 0;
                                    event->payload.data = NULL;
                                    event->payload.size = 0;
                                    return WORKERLET_OK;
                                }
                            }
                            return WORKERLET_WOULD_BLOCK;
                        }
                        workerlet::detail::close_worker_transport(worker, false);
                        return WORKERLET_CLOSED;
                    }
                    parse_result = worker->parser.next_view(&frame, &payload_data, &payload_size);
                }
                if (parse_result == workerlet::protocol::kParseNeedMore) {
                    return WORKERLET_WOULD_BLOCK;
                }
                if (parse_result == workerlet::protocol::kParseError) {
                    return WORKERLET_PROTOCOL_ERROR;
                }
                if (frame.request_id != 0) {
                    if (workerlet_worker::PendingCancelState* pending =
                            worker->pending_cancel_requests.find_ptr(frame.request_id)) {
                        if (pending->upgrade_channel_id == 0) {
                            if (frame.type == workerlet::protocol::kWindowUpdate ||
                                frame.type == workerlet::protocol::kResponseHead ||
                                frame.type == workerlet::protocol::kResponseBody) {
                                continue;
                            }
                            if (frame.type == workerlet::protocol::kResponseEnd ||
                                frame.type == workerlet::protocol::kError) {
                                worker->pending_cancel_requests.erase(frame.request_id);
                                forget_canceled_request(worker, frame.request_id);
                                // Fall through to map_frame_to_event to surface deterministic HTTP
                                // terminal.
                            }
                        } else {
                            // Path B2 canceled upgrade handshake: let crossing 101 ResponseHead
                            // reach map_frame_to_event so ChannelRegistry validates and suppresses
                            // it; surface deterministic non-101 terminal (e.g. Worker timeout
                            // kError) and retire pending_cancel_requests.
                            if (frame.type == workerlet::protocol::kResponseEnd ||
                                frame.type == workerlet::protocol::kError) {
                                worker->pending_cancel_requests.erase(frame.request_id);
                                forget_canceled_request(worker, frame.request_id);
                            } else if (frame.type == workerlet::protocol::kWindowUpdate ||
                                       frame.type == workerlet::protocol::kResponseBody ||
                                       (frame.type == workerlet::protocol::kResponseHead &&
                                        (frame.flags & workerlet::protocol::kFlagResponseUpgrade) ==
                                            0)) {
                                continue;
                            }
                        }
                    } else if (!worker->canceled_requests.empty() &&
                               is_canceled_request_frame(frame) &&
                               worker->canceled_requests.find(frame.request_id) !=
                                   worker->canceled_requests.end()) {
                        const bool is_upgrade_101 =
                            frame.type == workerlet::protocol::kResponseHead &&
                            (frame.flags & workerlet::protocol::kFlagResponseUpgrade) != 0;
                        if (!is_upgrade_101) {
                            if (frame.type == workerlet::protocol::kResponseEnd ||
                                frame.type == workerlet::protocol::kError) {
                                forget_canceled_request(worker, frame.request_id);
                            }
                            continue;
                        }
                    }
                }
                const auto mapped =
                    map_frame_to_event(worker, frame, payload_data, payload_size, event);
                if (mapped == WORKERLET_OK && event->type == WORKERLET_EVENT_NONE)
                    continue;
                return mapped;
            }
        },
        "workerlet_worker_next_event: out of memory",
        "workerlet_worker_next_event: internal error");
}

workerlet_result workerlet_worker_shutdown(workerlet_worker* worker) {
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            workerlet::protocol::Frame frame;
            frame.type = workerlet::protocol::kShutdown;
            frame.flags = 0;
            frame.request_id = 0;
            return workerlet::detail::queue_frame(worker, frame);
        },
        "workerlet_worker_shutdown: out of memory", "workerlet_worker_shutdown: internal error");
}

workerlet_result workerlet_worker_terminate(workerlet_worker* worker) {
    workerlet::abi::clear_error();
#if defined(_WIN32)
    if (!worker || worker->process == NULL) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    return terminate_process(worker->process) ? WORKERLET_OK : WORKERLET_SYSTEM_ERROR;
#else
    if (!worker || worker->pid <= 0) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    return kill(worker->pid, SIGKILL) == 0 ? WORKERLET_OK : WORKERLET_SYSTEM_ERROR;
#endif
}

workerlet_result workerlet_response_header_count(const workerlet_event* event, size_t* out_count) {
    workerlet::abi::clear_error();
    if (!out_count) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    size_t count = 0;
    if (!decode_header_at(event, 0, &count, NULL)) {
        return WORKERLET_PROTOCOL_ERROR;
    }
    *out_count = count;
    return WORKERLET_OK;
}

workerlet_result workerlet_response_header_at(const workerlet_event* event, size_t index,
                                              workerlet_header* out_header) {
    workerlet::abi::clear_error();
    if (!out_header) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    std::memset(out_header, 0, sizeof(*out_header));
    return decode_header_at(event, index, NULL, out_header) ? WORKERLET_OK
                                                            : WORKERLET_PROTOCOL_ERROR;
}

workerlet_result workerlet_response_status_text(const workerlet_event* event,
                                                workerlet_bytes* out_status_text) {
    workerlet::abi::clear_error();
    if (!out_status_text) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    out_status_text->data = NULL;
    out_status_text->size = 0;
    if (!event || event->type != WORKERLET_EVENT_RESPONSE_HEAD || !event->payload.data ||
        event->payload.size < sizeof(uint16_t) * 2) {
        return WORKERLET_PROTOCOL_ERROR;
    }
    const uint8_t* cursor = event->payload.data;
    const uint8_t* end = cursor + event->payload.size;
    uint16_t size = 0;
    if (!workerlet::protocol::read_u16(&cursor, end, &size) ||
        static_cast<size_t>(end - cursor) < size) {
        return WORKERLET_PROTOCOL_ERROR;
    }
    out_status_text->data = size == 0 ? NULL : cursor;
    out_status_text->size = size;
    return WORKERLET_OK;
}

workerlet_result workerlet_tail_lifecycle_decode(const workerlet_event* event,
                                                 workerlet_tail_lifecycle* out,
                                                 uint32_t caller_size) {
    workerlet::abi::clear_error();
    if (!event || !out || event->struct_size != sizeof(*event) ||
        event->type != WORKERLET_EVENT_TAIL_LIFECYCLE ||
        (event->payload.size != 0 && event->payload.data == nullptr)) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    if (caller_size < offsetof(workerlet_tail_lifecycle, event_kind) + sizeof(uint32_t)) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    workerlet::protocol::TailLifecyclePayload decoded_wire;
    std::string error;
    if (!workerlet::protocol::decode_tail_lifecycle(event->payload.data, event->payload.size,
                                                    &decoded_wire, &error)) {
        return WORKERLET_PROTOCOL_ERROR;
    }
    workerlet_tail_lifecycle view = {};
    view.struct_size = caller_size;
    view.version = WORKERLET_TAIL_LIFECYCLE_VERSION;
    view.event_kind = decoded_wire.event_kind;
    view.active_tails_total = decoded_wire.active_tails_total;
    view.settled_count = decoded_wire.settled_count;
    view.rejected_count = decoded_wire.rejected_count;
    const size_t copy_size = caller_size < sizeof(view) ? caller_size : sizeof(view);
    std::memcpy(out, &view, copy_size);
    return WORKERLET_OK;
}

} // extern "C"
