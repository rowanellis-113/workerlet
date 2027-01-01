#include "runtime/client_internal.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <new>
#include <utility>
#include <vector>

namespace {

constexpr size_t kInspectorControlQuotaBytes = 64u * 1024u;
constexpr size_t kInspectorPayloadQuotaBytes = 16u * 1024u * 1024u;
constexpr uint64_t kRuntimeWindowMaxBytes = 8u * 1024u * 1024u;
constexpr uint64_t kRuntimeWindowMaxFrames = 1024u;

bool is_runtime_lane_frame_type(uint16_t type) {
    return type != workerlet::protocol::kInspectorControl &&
           type != workerlet::protocol::kInspectorMessage;
}

void refund_runtime_window_frame(workerlet_worker* worker,
                                 const workerlet_worker::OutboundFrame& frame) {
    if (!frame.accounts_runtime_window) {
        return;
    }
    const uint64_t sz = static_cast<uint64_t>(frame.wire.size());
    if (worker->runtime_tx_bytes_total >= sz) {
        worker->runtime_tx_bytes_total -= sz;
    }
    if (worker->runtime_tx_frames_total > 0) {
        worker->runtime_tx_frames_total -= 1;
    }
}

} // namespace

namespace workerlet {
namespace detail {

void clear_inspector_lanes(workerlet_worker* worker) {
    worker->has_current_wire_frame = false;
    worker->current_wire_frame = workerlet_worker::OutboundFrame{};
    worker->current_wire_offset = 0;
    worker->inspector_control_lane.clear();
    worker->inspector_control_bytes = 0;
    worker->runtime_lane.clear();
    worker->runtime_lane_bytes = 0;
    worker->inspector_payload_lane.clear();
    worker->inspector_payload_bytes = 0;
}

size_t inspector_runtime_queued_bytes(const workerlet_worker* worker) {
    size_t queued = worker->runtime_lane_bytes;
    if (worker->has_current_wire_frame &&
        is_runtime_lane_frame_type(worker->current_wire_frame.type) &&
        worker->current_wire_offset < worker->current_wire_frame.wire.size()) {
        queued += worker->current_wire_frame.wire.size() - worker->current_wire_offset;
    }
    return queued;
}

bool inspector_runtime_window_allows(const workerlet_worker* worker, uint16_t type,
                                     size_t wire_bytes, size_t frame_count) {
    if (!worker->protocol_ready || type == workerlet::protocol::kShutdown) {
        return true;
    }
    // Pause gate pauses all post-READY Lane 1 frames until lifted by op = 5 (client_shutting_down)
    // or worker resume (op = 11 Running).
    if (worker->inspector_paused && !worker->client_shutting_down) {
        return false;
    }
    // Post-READY 8 MiB / 1,024-frame inflight window (preserved even after client_shutting_down so
    // accepted terminals wait for worker op = 14 consumption acks and never overflow the worker).
    const uint64_t inflight_bytes = worker->runtime_tx_bytes_total - worker->runtime_acked_bytes;
    const uint64_t inflight_frames = worker->runtime_tx_frames_total - worker->runtime_acked_frames;
    if (inflight_bytes >= kRuntimeWindowMaxBytes || inflight_frames >= kRuntimeWindowMaxFrames) {
        return false;
    }
    if (wire_bytes > kRuntimeWindowMaxBytes - inflight_bytes ||
        frame_count > kRuntimeWindowMaxFrames - inflight_frames) {
        return false;
    }
    return true;
}

workerlet_result queue_runtime_frame_inspector(workerlet_worker* worker, uint16_t type,
                                               uint64_t request_id, std::vector<uint8_t>&& wire) {
    if (!worker || worker->closed) {
        return WORKERLET_CLOSED;
    }
    if (!inspector_runtime_window_allows(worker, type, wire.size(), 1)) {
        return WORKERLET_WOULD_BLOCK;
    }
    if (type != workerlet::protocol::kShutdown) {
        const size_t queued = inspector_runtime_queued_bytes(worker);
        if (wire.size() > worker->max_queued_bytes ||
            queued > worker->max_queued_bytes - wire.size()) {
            return WORKERLET_WOULD_BLOCK;
        }
    }
    workerlet_worker::OutboundFrame outbound;
    outbound.type = type;
    outbound.request_id = request_id;
    outbound.accounts_runtime_window =
        worker->protocol_ready && type != workerlet::protocol::kShutdown;
    const size_t wire_size = wire.size();
    outbound.wire = std::move(wire);
    worker->runtime_lane.push_back(std::move(outbound));
    worker->runtime_lane_bytes += wire_size;
    if (worker->protocol_ready && type != workerlet::protocol::kShutdown) {
        worker->runtime_tx_bytes_total += wire_size;
        worker->runtime_tx_frames_total += 1;
    }
    return WORKERLET_OK;
}

// Withdraws an unwritten request at offset == 0 (returning true with 0 request frames and 0
// kCancel ever touching the wire), or drops unwritten follow-up frames when >= 1 byte of
// kRequestHead has already been written to the socket (returning false so caller sends kCancel).
bool withdraw_unwritten_request_inspector(workerlet_worker* worker, uint64_t request_id) {
    if (!worker || !worker->inspector_enabled || request_id == 0) {
        return false;
    }
    const bool head_at_current_zero =
        worker->has_current_wire_frame && worker->current_wire_offset == 0 &&
        worker->current_wire_frame.type == workerlet::protocol::kRequestHead &&
        worker->current_wire_frame.request_id == request_id;
    bool head_in_queue = false;
    if (!head_at_current_zero) {
        for (const auto& f : worker->runtime_lane) {
            if (f.type == workerlet::protocol::kRequestHead && f.request_id == request_id) {
                head_in_queue = true;
                break;
            }
        }
    }
    if (head_at_current_zero || head_in_queue) {
        if (head_at_current_zero) {
            refund_runtime_window_frame(worker, worker->current_wire_frame);
            worker->has_current_wire_frame = false;
            worker->current_wire_frame = workerlet_worker::OutboundFrame{};
            worker->current_wire_offset = 0;
        }
        std::deque<workerlet_worker::OutboundFrame> kept;
        for (auto& f : worker->runtime_lane) {
            if (f.request_id == request_id) {
                worker->runtime_lane_bytes -= f.wire.size();
                refund_runtime_window_frame(worker, f);
            } else {
                kept.push_back(std::move(f));
            }
        }
        worker->runtime_lane.swap(kept);
        return true;
    }
    // kRequestHead already wrote >= 1 byte to the socket. Preserve any partial frame at
    // current_wire_offset >= 1, drop unwritten follow-ups (offset == 0 or still queued).
    if (worker->has_current_wire_frame && worker->current_wire_offset == 0 &&
        worker->current_wire_frame.request_id == request_id &&
        worker->current_wire_frame.type != workerlet::protocol::kCancel) {
        refund_runtime_window_frame(worker, worker->current_wire_frame);
        worker->has_current_wire_frame = false;
        worker->current_wire_frame = workerlet_worker::OutboundFrame{};
        worker->current_wire_offset = 0;
    }
    std::deque<workerlet_worker::OutboundFrame> kept;
    for (auto& f : worker->runtime_lane) {
        if (f.request_id == request_id && f.type != workerlet::protocol::kCancel) {
            worker->runtime_lane_bytes -= f.wire.size();
            refund_runtime_window_frame(worker, f);
        } else {
            kept.push_back(std::move(f));
        }
    }
    worker->runtime_lane.swap(kept);
    return false;
}

} // namespace detail

namespace inspector {

workerlet_result spawn_worker_with_inspector(const workerlet_worker_config* config,
                                             const workerlet_protocol_options* options,
                                             const LaunchConfig& launch_config,
                                             uint64_t memory_bytes, workerlet_worker** out_worker) {
    if (out_worker) {
        *out_worker = nullptr;
    }
    detail::ResolvedProtocol resolved;
    const workerlet_result validation = detail::resolve_protocol_options(options, &resolved);
    if (validation != WORKERLET_OK) {
        return validation;
    }
    resolved.memory_budget = memory_bytes;
    if (!launch_config.enabled) {
        return detail::spawn_worker_internal(config, resolved, out_worker);
    }
    std::vector<uint8_t> config_payload;
    if (!workerlet::protocol::encode_inspector_config(launch_config.wire_config, &config_payload)) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    resolved.capabilities |= workerlet::protocol::kCapInspector;
    workerlet_worker* worker = nullptr;
    const workerlet_result spawned = detail::spawn_worker_internal(config, resolved, &worker);
    if (spawned != WORKERLET_OK) {
        return spawned;
    }
    workerlet::protocol::Frame cfg_frame;
    cfg_frame.type = workerlet::protocol::kInspectorConfig;
    cfg_frame.flags = 0;
    cfg_frame.request_id = 0;
    cfg_frame.payload = std::move(config_payload);
    const workerlet_result cfg_res = detail::queue_frame(worker, cfg_frame);
    if (cfg_res != WORKERLET_OK) {
        workerlet_worker_destroy(worker);
        return cfg_res;
    }
    *out_worker = worker;
    return WORKERLET_OK;
}

workerlet_result adopt_socket_for_test(int fd, uint32_t capabilities, uint32_t max_queued_bytes,
                                       bool protocol_ready, workerlet_worker** out_worker,
                                       uint32_t request_timeout_ms) {
    if (!out_worker || fd < 0) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    *out_worker = nullptr;
    if ((capabilities & ~workerlet::protocol::kCapabilitiesKnownMask) != 0 ||
        !workerlet::protocol::capabilities_satisfy_closure(capabilities)) {
        return WORKERLET_INVALID_ARGUMENT;
    }
    workerlet_worker* worker = new (std::nothrow) workerlet_worker();
    if (!worker) {
        return WORKERLET_OUT_OF_MEMORY;
    }
    worker->fd = fd;
#if defined(_WIN32)
    worker->process = NULL;
#else
    worker->pid = 0;
#endif
    worker->closed = false;
    worker->bundle_loaded = protocol_ready;
    worker->request_timeout_ms = request_timeout_ms ? request_timeout_ms : 30000;
    worker->max_inflight_requests = 4096;
    worker->max_header_bytes = 64u * 1024u;
    worker->max_queued_bytes = max_queued_bytes ? max_queued_bytes : (16u * 1024u * 1024u);
    worker->write_offset = 0;
    worker->protocol_capabilities = capabilities | workerlet::protocol::kCapInspector;
    worker->worker_capabilities = worker->protocol_capabilities;
    worker->inspector_enabled = true;
    worker->module_worker_enabled =
        (worker->protocol_capabilities & workerlet::protocol::kCapModuleWorker) != 0;
    if ((worker->protocol_capabilities & workerlet::protocol::kCapDuplexChannel) != 0) {
        workerlet::ChannelRegistry::Options opts;
        opts.allow_tail_task_owner = worker->module_worker_enabled;
        worker->channel_registry = workerlet::ChannelRegistry(opts);
        worker->channel_registry_live = true;
        if (protocol_ready) {
            workerlet::protocol::Frame hello_f;
            hello_f.version = workerlet::protocol::kVersion;
            hello_f.type = workerlet::protocol::kHello;
            workerlet::protocol::append_u32(&hello_f.payload, worker->protocol_capabilities);
            workerlet::protocol::append_u32(&hello_f.payload, 0u);
            (void)worker->channel_registry.apply(workerlet::ChannelSide::Host, hello_f);

            workerlet::protocol::Frame ready_f;
            ready_f.version = workerlet::protocol::kVersion;
            ready_f.type = workerlet::protocol::kReady;
            workerlet::protocol::append_u32(&ready_f.payload, worker->worker_capabilities);
            workerlet::protocol::append_u32(&ready_f.payload, 0u);
            (void)worker->channel_registry.apply(workerlet::ChannelSide::Worker, ready_f);
        }
    }
    worker->inspector_ready = protocol_ready;
    worker->inspector_confirmed_capabilities = worker->protocol_capabilities;
    worker->protocol_ready = protocol_ready;
    *out_worker = worker;
    return WORKERLET_OK;
}

bool is_inspector_enabled(const workerlet_worker* worker) {
    return worker && worker->inspector_enabled;
}

bool is_inspector_ready(const workerlet_worker* worker) {
    return worker && worker->inspector_ready;
}

bool has_outbound_pending(const workerlet_worker* worker) {
    if (!worker || worker->closed) {
        return false;
    }
    if (!worker->startup_artifacts.empty()) {
        return true;
    }
    if (worker->inspector_enabled) {
        return worker->has_current_wire_frame || !worker->inspector_control_lane.empty() ||
               !worker->runtime_lane.empty() ||
               (!worker->client_shutting_down && !worker->inspector_payload_lane.empty());
    }
    return worker->write_offset < worker->write_buffer.size();
}

uint64_t inspector_rx_sequence(const workerlet_worker* worker) {
    return worker ? worker->inspector_rx_frames : 0;
}

bool get_runtime_window_stats(const workerlet_worker* worker, RuntimeWindowStats* out) {
    if (!worker || !out) {
        return false;
    }
    out->tx_bytes_total = worker->runtime_tx_bytes_total;
    out->tx_frames_total = worker->runtime_tx_frames_total;
    out->acked_bytes = worker->runtime_acked_bytes;
    out->acked_frames = worker->runtime_acked_frames;
    out->inspector_paused = worker->inspector_paused;
    out->shutting_down = worker->client_shutting_down;
    out->inspector_ready = worker->inspector_ready;
    out->protocol_ready = worker->protocol_ready;
    return true;
}

void set_event_callback(workerlet_worker* worker, EventCallback cb) {
    if (worker) {
        worker->inspector_event_callback = std::move(cb);
    }
}

workerlet_result send_control(workerlet_worker* worker, uint64_t target_id,
                              const protocol::InspectorControlPayload& payload) {
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            if (!worker || !worker->inspector_enabled) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            if (worker->closed) {
                return WORKERLET_CLOSED;
            }
            if (payload.op == protocol::kInspectorOpShutdownPrepare) {
                return prepare_worker_shutdown(worker);
            }
            if (payload.op != protocol::kInspectorOpClientConnected &&
                payload.op != protocol::kInspectorOpClientDisconnected &&
                payload.op != protocol::kInspectorOpPauseInterrupt &&
                payload.op != protocol::kInspectorOpTerminateInterrupt) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            if (worker->client_shutting_down &&
                payload.op != protocol::kInspectorOpClientDisconnected) {
                return WORKERLET_CLOSED;
            }
            workerlet::protocol::Frame frame;
            frame.type = workerlet::protocol::kInspectorControl;
            frame.flags = 0;
            frame.request_id = target_id;
            if (!workerlet::protocol::encode_inspector_control(payload, &frame.payload)) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            std::vector<uint8_t> wire;
            if (!workerlet::protocol::encode(frame, &wire)) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            if (wire.size() > kInspectorControlQuotaBytes ||
                worker->inspector_control_bytes > kInspectorControlQuotaBytes - wire.size()) {
                return WORKERLET_WOULD_BLOCK;
            }
            workerlet_worker::OutboundFrame outbound;
            outbound.type = workerlet::protocol::kInspectorControl;
            outbound.request_id = target_id;
            const size_t wire_size = wire.size();
            outbound.wire = std::move(wire);
            worker->inspector_control_lane.push_back(std::move(outbound));
            worker->inspector_control_bytes += wire_size;
            return WORKERLET_OK;
        },
        "inspector::send_control: out of memory", "inspector::send_control: internal error");
}

workerlet_result send_message(workerlet_worker* worker, uint64_t target_id, uint32_t conn_seq,
                              const uint8_t* utf8_data, size_t utf8_len) {
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            if (!worker || !worker->inspector_enabled || conn_seq == 0 || !utf8_data ||
                utf8_len == 0) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            if (worker->closed || worker->client_shutting_down) {
                return WORKERLET_CLOSED;
            }
            const size_t max_slice = workerlet::protocol::kInspectorMaxMessageSliceBytes;
            const size_t frag_count = (utf8_len + max_slice - 1u) / max_slice;
            const size_t total_wire_bytes =
                utf8_len + frag_count * (workerlet::protocol::kHeaderSize + sizeof(uint32_t));
            if (total_wire_bytes > kInspectorPayloadQuotaBytes ||
                worker->inspector_payload_bytes > kInspectorPayloadQuotaBytes - total_wire_bytes) {
                return WORKERLET_WOULD_BLOCK;
            }
            std::vector<workerlet_worker::OutboundFrame> frags;
            frags.reserve(frag_count);
            size_t offset = 0;
            while (offset < utf8_len) {
                const size_t slice_len = std::min(utf8_len - offset, max_slice);
                workerlet::protocol::Frame frame;
                frame.type = workerlet::protocol::kInspectorMessage;
                frame.request_id = target_id;
                frame.flags = 0;
                if (offset == 0) {
                    frame.flags |= workerlet::protocol::kFlagStart;
                }
                if (offset + slice_len == utf8_len) {
                    frame.flags |= workerlet::protocol::kFlagEnd;
                }
                if (!workerlet::protocol::encode_inspector_message(conn_seq, utf8_data + offset,
                                                                   slice_len, &frame.payload)) {
                    return WORKERLET_INVALID_ARGUMENT;
                }
                std::vector<uint8_t> wire;
                if (!workerlet::protocol::encode(frame, &wire)) {
                    return WORKERLET_INVALID_ARGUMENT;
                }
                workerlet_worker::OutboundFrame outbound;
                outbound.type = workerlet::protocol::kInspectorMessage;
                outbound.request_id = target_id;
                outbound.conn_seq = conn_seq;
                outbound.wire = std::move(wire);
                frags.push_back(std::move(outbound));
                offset += slice_len;
            }
            for (auto& frag : frags) {
                const size_t sz = frag.wire.size();
                worker->inspector_payload_lane.push_back(std::move(frag));
                worker->inspector_payload_bytes += sz;
            }
            return WORKERLET_OK;
        },
        "inspector::send_message: out of memory", "inspector::send_message: internal error");
}

workerlet_result prepare_worker_shutdown(workerlet_worker* worker) {
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            if (!worker || !worker->inspector_enabled || worker->closed) {
                return WORKERLET_OK;
            }
            if (worker->client_shutting_down) {
                return WORKERLET_OK;
            }
            auto withdraw_and_erase_request = [&](uint64_t rid) {
                uint32_t upgrade_channel_id = 0;
                if (const workerlet_worker::RequestState* state = worker->requests.find_ptr(rid)) {
                    upgrade_channel_id = state->upgrade_channel_id;
                }
                detail::withdraw_unwritten_request_inspector(worker, rid);
                if (upgrade_channel_id != 0 && worker->channel_registry_live) {
                    worker->channel_registry.teardown_channel(upgrade_channel_id,
                                                              workerlet::protocol::kCancelLocal);
                    detail::sync_channel_clock_arm(worker);
                }
                worker->requests.erase(rid);
            };
            // 1. Preserve any physical frame with current_wire_offset >= 1. If offset == 0 and
            //    current_wire_frame is an unwritten kRequestHead, withdraw the entire request.
            //    If offset == 0 and current_wire_frame is a Lane 2 kInspectorMessage, drop it.
            if (worker->has_current_wire_frame && worker->current_wire_offset == 0) {
                if (worker->current_wire_frame.type == workerlet::protocol::kRequestHead &&
                    worker->current_wire_frame.request_id != 0) {
                    const uint64_t rid = worker->current_wire_frame.request_id;
                    withdraw_and_erase_request(rid);
                } else if (worker->current_wire_frame.type ==
                           workerlet::protocol::kInspectorMessage) {
                    worker->has_current_wire_frame = false;
                    worker->current_wire_frame = workerlet_worker::OutboundFrame{};
                    worker->current_wire_offset = 0;
                }
            }
            // 2. Withdraw every queued kRequestHead still sitting at 0 written bytes in Lane 1.
            std::vector<uint64_t> unwritten_requests;
            for (const auto& f : worker->runtime_lane) {
                if (f.type == workerlet::protocol::kRequestHead && f.request_id != 0) {
                    unwritten_requests.push_back(f.request_id);
                }
            }
            for (const uint64_t rid : unwritten_requests) {
                withdraw_and_erase_request(rid);
            }
            // 3. Freeze and clear Lane 2 (inspector payload lane).
            worker->inspector_payload_lane.clear();
            worker->inspector_payload_bytes = 0;
            // 4. Lift the inspector_paused gate for accepted terminal frames while preserving
            //    the 8 MiB / 1,024-frame inflight window.
            worker->client_shutting_down = true;
            // 5. Queue the single 25-byte op = 5 (kShutdownPrepare) frame into Lane 0's dedicated
            //    64-byte slot (guaranteed never blocked by the regular 64 KiB Lane 0 quota).
            if (!worker->shutdown_prepare_sent) {
                workerlet::protocol::InspectorControlPayload prep;
                prep.op = workerlet::protocol::kInspectorOpShutdownPrepare;
                workerlet::protocol::Frame frame;
                frame.type = workerlet::protocol::kInspectorControl;
                frame.flags = 0;
                frame.request_id = 0;
                if (!workerlet::protocol::encode_inspector_control(prep, &frame.payload)) {
                    return WORKERLET_INTERNAL_ERROR;
                }
                std::vector<uint8_t> wire;
                if (!workerlet::protocol::encode(frame, &wire)) {
                    return WORKERLET_INTERNAL_ERROR;
                }
                workerlet_worker::OutboundFrame outbound;
                outbound.type = workerlet::protocol::kInspectorControl;
                outbound.request_id = 0;
                outbound.reserved_shutdown_prepare = true;
                outbound.wire = std::move(wire);
                worker->inspector_control_lane.push_back(std::move(outbound));
                worker->shutdown_prepare_sent = true;
            }
            return WORKERLET_OK;
        },
        "inspector::prepare_worker_shutdown: out of memory",
        "inspector::prepare_worker_shutdown: internal error");
}

void set_write_budget_for_test(workerlet_worker* worker, bool enabled, size_t byte_budget) {
    if (!worker) {
        return;
    }
    worker->inspector_test_write_budget_enabled = enabled;
    worker->inspector_test_write_budget = byte_budget;
}

} // namespace inspector
} // namespace workerlet
