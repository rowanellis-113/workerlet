#include "worker/worker_runtime_internal.h"
#include "worker/worker_inspector.h"

#if defined(WORKERLET_DEBUGGER_ENABLED) && WORKERLET_DEBUGGER_ENABLED && defined(QJS_DEBUGGER)
#include "worker/inspector_snapshot_queue.h"
extern "C" {
#include "quickjs-turbo-debug.h"
}
#endif

namespace workerlet {
namespace worker {

InspectorSkipPausesGuard::InspectorSkipPausesGuard(JSContext* ctx)
    : rt(NULL), prev_skip(0), active(false) {
#if defined(WORKERLET_DEBUGGER_ENABLED) && WORKERLET_DEBUGGER_ENABLED && defined(QJS_DEBUGGER)
    if (ctx != NULL) {
        rt = JS_GetRuntime(ctx);
        if (rt != NULL && QJS_DebugIsAttached(rt)) {
            prev_skip = QJS_DebugGetSkipAllPauses(rt);
            if (!prev_skip) {
                QJS_DebugSetSkipAllPauses(rt, 1);
                active = true;
            }
        }
    }
#else
    (void)ctx;
#endif
}

InspectorSkipPausesGuard::~InspectorSkipPausesGuard() {
#if defined(WORKERLET_DEBUGGER_ENABLED) && WORKERLET_DEBUGGER_ENABLED && defined(QJS_DEBUGGER)
    if (active && rt != NULL && QJS_DebugIsAttached(rt)) {
        QJS_DebugSetSkipAllPauses(rt, prev_skip);
    }
#endif
}

#if defined(WORKERLET_DEBUGGER_ENABLED) && WORKERLET_DEBUGGER_ENABLED && defined(QJS_DEBUGGER)

namespace {

const size_t kInspectorActiveInboxCapBytes = 16u * 1024u * 1024u;
const size_t kInspectorPendingInboxCapBytes = 16u * 1024u * 1024u;
const size_t kInspectorPendingInboxCapMsgs = 2048u;
const size_t kInspectorDeferredFramesCapBytes = 16u * 1024u * 1024u;
const size_t kInspectorDeferredFramesCapCount = 2048u;
const size_t kInspectorCrossTargetReassemblyCapBytes = 32u * 1024u * 1024u;
const size_t kInspectorAppSnapshotCapBytes = 128u * 1024u * 1024u;
const size_t kInspectorBindingSnapshotCapBytes = 64u * 1024u * 1024u;
const uint64_t kInspectorAckCoalesceBytes = 256u * 1024u;
const uint64_t kInspectorAckCoalesceFrames = 64u;

bool generate_csprng_uuid_v4(std::string* out) {
    if (!out) {
        return false;
    }
    uint8_t bytes[16];
    if (uv_random(NULL, NULL, bytes, sizeof(bytes), 0, NULL) != 0) {
        return false;
    }
    bytes[6] = static_cast<uint8_t>((bytes[6] & 0x0Fu) | 0x40u);
    bytes[8] = static_cast<uint8_t>((bytes[8] & 0x3Fu) | 0x80u);
    char buf[37];
    std::snprintf(buf, sizeof(buf),
                  "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", bytes[0],
                  bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], bytes[7], bytes[8],
                  bytes[9], bytes[10], bytes[11], bytes[12], bytes[13], bytes[14], bytes[15]);
    out->assign(buf, 36);
    return workerlet::protocol::is_valid_uuid_v4(*out);
}

std::string extract_cdp_method_fast(const std::string& json) {
    const size_t key_pos = json.find("\"method\"");
    if (key_pos == std::string::npos) {
        return std::string();
    }
    size_t pos = key_pos + 8;
    while (pos < json.size() &&
           (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n')) {
        ++pos;
    }
    if (pos >= json.size() || json[pos] != ':') {
        return std::string();
    }
    ++pos;
    while (pos < json.size() &&
           (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n')) {
        ++pos;
    }
    if (pos >= json.size() || json[pos] != '"') {
        return std::string();
    }
    ++pos;
    const size_t end = json.find('"', pos);
    if (end == std::string::npos || end <= pos || end - pos > 128) {
        return std::string();
    }
    return json.substr(pos, end - pos);
}

} // namespace

struct WorkerInspector::Impl {
    struct PendingCdpMessage {
        uint32_t conn_seq = 0;
        std::string json;
    };

    struct InspectorTarget {
        BindingCallScope* eval_scope = NULL;
        WorkerInspector::Impl* inspector = NULL;
        WorkerRuntime* owner = NULL;
        uint64_t target_id = 0;
        uint8_t kind = workerlet::protocol::kInspectorTargetApp;
        std::string name;
        std::string uuid;
        size_t binding_table_index = 0;
        TJSRuntime* tjs_rt = NULL;
        JSContext* ctx = NULL;
        QJSCdpSession* session = NULL;
        QJSDebugSignal* signal = NULL;
        uint32_t active_conn_seq = 0;
        uint32_t max_seen_conn_seq = 0;
        bool client_connected = false;
        bool paused = false;
        bool waiting_for_debugger = false;
        bool break_on_start = false;
        bool wait_on_start = false;
        bool saw_debugger_enable = false;
        bool saw_run_if_waiting = false;
        bool terminate_requested = false;
        bool abort_snapshot_flag = false;
        uint64_t pause_started_ns = 0;
        uv_timer_t profiler_timer;
        bool profiler_timer_init = false;
        bool profiler_active = false;
        uint64_t profiler_interval_ns = 1000000ULL;
        uint64_t profiler_next_sample_ns = 0;
        bool reassembling = false;
        uint32_t reassembly_conn_seq = 0;
        std::string reassembly_buf;
        std::deque<PendingCdpMessage> active_inbox;
        size_t active_inbox_bytes = 0;
        std::deque<PendingCdpMessage> pending_inbox;
        size_t pending_inbox_bytes = 0;
    };

    WorkerInspector* parent;
    WorkerRuntime* owner;
    bool snapshot_saw_shutdown_prepare;
    bool pending_deferred_eof;
    bool in_cdp_dispatch;
    bool draining_post_dispatch;
    uint64_t last_interrupt_poll_ns;
    uint64_t last_snapshot_poll_ns;
    workerlet::protocol::InspectorConfigPayload config;
    std::vector<InspectorTarget*> targets;
    uint64_t app_step_into_request_id;
    size_t reassembly_total_bytes;
    std::deque<workerlet::protocol::Frame> deferred_runtime_frames;
    workerlet::InspectorSnapshotDeferredQueue snapshot_deferred_queue;
    size_t deferred_runtime_bytes;
    uint64_t runtime_consumed_bytes;
    uint64_t runtime_consumed_frames;
    uint64_t last_acked_runtime_bytes;
    uint64_t last_acked_runtime_frames;
    std::set<uint64_t> active_synth_eval_scopes;

    Impl(WorkerInspector* p, WorkerRuntime* o)
        : parent(p), owner(o), snapshot_saw_shutdown_prepare(false), pending_deferred_eof(false),
          in_cdp_dispatch(false), draining_post_dispatch(false), last_interrupt_poll_ns(0),
          last_snapshot_poll_ns(0), app_step_into_request_id(0), reassembly_total_bytes(0),
          deferred_runtime_bytes(0), runtime_consumed_bytes(0), runtime_consumed_frames(0),
          last_acked_runtime_bytes(0), last_acked_runtime_frames(0) {}

    InspectorTarget* find_target(uint64_t target_id) {
        for (size_t i = 0; i < targets.size(); ++i) {
            if (targets[i] && targets[i]->target_id == target_id) {
                return targets[i];
            }
        }
        return NULL;
    }

    bool binding_selected(const std::string& binding_id) const {
        if (config.all_bindings != 0) {
            return true;
        }
        if (!config.brk_binding_id.empty() && config.brk_binding_id == binding_id) {
            return true;
        }
        for (size_t i = 0; i < config.binding_filter.size(); ++i) {
            if (config.binding_filter[i] == binding_id) {
                return true;
            }
        }
        return false;
    }

    bool send_control_frame(uint64_t target_id,
                            const workerlet::protocol::InspectorControlPayload& ctrl) {
        workerlet::protocol::Frame frame;
        frame.type = workerlet::protocol::kInspectorControl;
        frame.flags = 0;
        frame.request_id = target_id;
        if (!workerlet::protocol::encode_inspector_control(ctrl, &frame.payload)) {
            return false;
        }
        return owner->queue_output(frame);
    }

    void send_disconnect_request(uint64_t target_id, uint32_t conn_seq, uint16_t ws_close_code,
                                 const std::string& reason) {
        workerlet::protocol::InspectorControlPayload ctrl;
        ctrl.op = workerlet::protocol::kInspectorOpRequestTargetDisconnect;
        ctrl.conn_seq = conn_seq;
        ctrl.ws_close_code = ws_close_code;
        ctrl.disconnect_reason = reason;
        (void)send_control_frame(target_id, ctrl);
        owner->flush_output();
    }

    void send_pause_state(uint64_t target_id, uint8_t state) {
        workerlet::protocol::InspectorControlPayload ctrl;
        ctrl.op = workerlet::protocol::kInspectorOpPauseStateChanged;
        ctrl.pause_state = state;
        (void)send_control_frame(target_id, ctrl);
        owner->flush_output();
    }

    void emit_runtime_consumption_ack() {
        if (!parent->enabled_ || !owner->ready_sent_ || owner->shutting_down_) {
            return;
        }
        if (runtime_consumed_bytes == last_acked_runtime_bytes &&
            runtime_consumed_frames == last_acked_runtime_frames) {
            return;
        }
        workerlet::protocol::InspectorControlPayload ctrl;
        ctrl.op = workerlet::protocol::kInspectorOpRuntimeConsumptionAck;
        ctrl.cumulative_consumed_bytes = runtime_consumed_bytes;
        ctrl.cumulative_consumed_frames = runtime_consumed_frames;
        if (send_control_frame(0, ctrl)) {
            last_acked_runtime_bytes = runtime_consumed_bytes;
            last_acked_runtime_frames = runtime_consumed_frames;
            owner->flush_output();
        }
    }

    void maybe_flush_runtime_consumption_ack(bool end_of_batch) {
        if (!parent->enabled_ || !owner->ready_sent_) {
            return;
        }
        const uint64_t delta_bytes = runtime_consumed_bytes - last_acked_runtime_bytes;
        const uint64_t delta_frames = runtime_consumed_frames - last_acked_runtime_frames;
        if (delta_frames == 0 && delta_bytes == 0) {
            return;
        }
        if (end_of_batch || delta_bytes >= kInspectorAckCoalesceBytes ||
            delta_frames >= kInspectorAckCoalesceFrames) {
            emit_runtime_consumption_ack();
        }
    }

    void account_runtime_frame_consumed(const workerlet::protocol::Frame& frame) {
        runtime_consumed_bytes +=
            static_cast<uint64_t>(workerlet::protocol::kHeaderSize) + frame.payload.size();
        runtime_consumed_frames += 1;
        maybe_flush_runtime_consumption_ack(false);
    }

    bool defer_runtime_frame(const workerlet::protocol::Frame& frame) {
        const size_t wire_bytes = workerlet::protocol::kHeaderSize + frame.payload.size();
        if (deferred_runtime_frames.size() >= kInspectorDeferredFramesCapCount ||
            wire_bytes > kInspectorDeferredFramesCapBytes ||
            deferred_runtime_bytes > kInspectorDeferredFramesCapBytes - wire_bytes) {
            return false;
        }
        deferred_runtime_frames.push_back(frame);
        deferred_runtime_bytes += wire_bytes;
        return true;
    }

    void drain_deferred_runtime_frames() {
        while (!deferred_runtime_frames.empty() &&
               (parent->paused_count_ == 0 || parent->shutdown_prepared_) &&
               !owner->shutting_down_) {
            workerlet::protocol::Frame frame = std::move(deferred_runtime_frames.front());
            deferred_runtime_frames.pop_front();
            const size_t wire_bytes = workerlet::protocol::kHeaderSize + frame.payload.size();
            deferred_runtime_bytes =
                deferred_runtime_bytes >= wire_bytes ? deferred_runtime_bytes - wire_bytes : 0;
            if (!owner->dispatch_runtime_frame(frame)) {
                owner->send_error(frame.request_id, "invalid deferred IPC frame");
                owner->flush_output();
                owner->shutdown();
                return;
            }
            if (parent->enabled_ && owner->ready_sent_ &&
                frame.type != workerlet::protocol::kShutdown) {
                account_runtime_frame_consumed(frame);
            }
        }
        maybe_flush_runtime_consumption_ack(true);
    }

    void shift_worker_clocks_for_pause(uint64_t delta_ns) {
        if (delta_ns == 0) {
            return;
        }
        for (WorkerRuntime::ResponseMap::iterator it = owner->responses_.begin();
             it != owner->responses_.end(); ++it) {
            if (it->second.deadline_ns != 0) {
                it->second.deadline_ns = saturating_add_u64(it->second.deadline_ns, delta_ns);
            }
        }
        for (auto it = owner->token_registry_.begin(); it != owner->token_registry_.end(); ++it) {
            RequestToken* token = it->second;
            if (token && token->deadline_ns != 0) {
                token->deadline_ns = saturating_add_u64(token->deadline_ns, delta_ns);
            }
            if (token && token->reclaim_deadline_ns != 0) {
                token->reclaim_deadline_ns =
                    saturating_add_u64(token->reclaim_deadline_ns, delta_ns);
            }
        }
        for (std::map<uint64_t, PendingBindingCall>::iterator it =
                 owner->pending_binding_calls_.begin();
             it != owner->pending_binding_calls_.end(); ++it) {
            if (it->second.deadline_ns != 0) {
                it->second.deadline_ns = saturating_add_u64(it->second.deadline_ns, delta_ns);
            }
        }
        owner->binding_handles_.shift_active_leases(delta_ns);
        for (auto& slot : owner->published_tail_groups_.raw_slots()) {
            if (slot.occupied && slot.second.tail_deadline_ns != 0) {
                slot.second.tail_deadline_ns =
                    saturating_add_u64(slot.second.tail_deadline_ns, delta_ns);
            }
        }
        owner->channel_clock_ms_ =
            saturating_add_u64(owner->channel_clock_ms_, delta_ns / 1000000ULL);
    }

    void refresh_loop_clocks(const InspectorTarget* target) {
        uv_loop_t* target_loop = (target && target->tjs_rt) ? TJS_GetLoop(target->tjs_rt) : NULL;
        if (target_loop) {
            uv_update_time(target_loop);
        }
        uv_loop_t* app_loop = owner->runtime_ ? TJS_GetLoop(owner->runtime_) : NULL;
        if (app_loop && app_loop != target_loop) {
            uv_update_time(app_loop);
        }
    }

    void clear_target_reassembly(InspectorTarget* target) {
        if (!target) {
            return;
        }
        if (reassembly_total_bytes >= target->reassembly_buf.size()) {
            reassembly_total_bytes -= target->reassembly_buf.size();
        } else {
            reassembly_total_bytes = 0;
        }
        target->reassembly_buf.clear();
        target->reassembling = false;
        target->reassembly_conn_seq = 0;
    }

    void clear_connection(InspectorTarget* target) {
        if (!target) {
            return;
        }
        if (BindingCallScope* scope = target->eval_scope) {
            target->eval_scope = NULL;
            scope->retired = true;
            active_synth_eval_scopes.erase(scope->call_id);
            tjs_cancel_context_timers(target->ctx, WorkerRuntime::match_binding_scope_context,
                                      scope);
            release_binding_call_scope(scope);
        }
        target->active_inbox.clear();
        target->active_inbox_bytes = 0;
        target->pending_inbox.clear();
        target->pending_inbox_bytes = 0;
    }

    void maybe_signal_profiler_sample(InspectorTarget* target, uint64_t now_ns) {
        if (!target || !target->profiler_active || !target->signal) {
            return;
        }
        if (now_ns >= target->profiler_next_sample_ns) {
            target->profiler_next_sample_ns = now_ns + target->profiler_interval_ns;
            (void)QJS_DebugSignalSample(target->signal);
        }
    }

    static void profiler_timer_cb(uv_timer_t* handle) {
        InspectorTarget* target = static_cast<InspectorTarget*>(handle->data);
        if (target && target->signal && target->profiler_active) {
            target->profiler_next_sample_ns = uv_hrtime() + target->profiler_interval_ns;
            (void)QJS_DebugSignalSample(target->signal);
        }
    }

    static void cdp_send_cb(const char* json, size_t len, void* opaque) {
        InspectorTarget* target = static_cast<InspectorTarget*>(opaque);
        if (!target || !target->inspector || !target->owner || !target->client_connected ||
            target->active_conn_seq == 0 || !json || len == 0 || target->abort_snapshot_flag ||
            target->inspector->parent->shutdown_prepared_ ||
            target->inspector->snapshot_saw_shutdown_prepare ||
            target->inspector->pending_deferred_eof) {
            return;
        }
        const size_t max_slice = workerlet::protocol::kInspectorMaxMessageSliceBytes;
        size_t offset = 0;
        while (offset < len) {
            const size_t slice_len = std::min(len - offset, max_slice);
            workerlet::protocol::Frame frame;
            frame.type = workerlet::protocol::kInspectorMessage;
            frame.request_id = target->target_id;
            frame.flags = 0;
            if (offset == 0) {
                frame.flags |= workerlet::protocol::kFlagStart;
            }
            if (offset + slice_len == len) {
                frame.flags |= workerlet::protocol::kFlagEnd;
            }
            if (!workerlet::protocol::encode_inspector_message(
                    target->active_conn_seq, reinterpret_cast<const uint8_t*>(json + offset),
                    slice_len, &frame.payload)) {
                return;
            }
            if (!target->owner->queue_output(frame)) {
                return;
            }
            offset += slice_len;
        }
        target->owner->flush_output();
    }

    static void on_signal_update_cb(QJSDebugSignal* sig, void* opaque) {
        InspectorTarget* target = static_cast<InspectorTarget*>(opaque);
        if (!target) {
            return;
        }
        if (target->signal) {
            QJS_DebugReleaseSignal(target->signal);
            target->signal = NULL;
        }
        if (sig && target->session) {
            target->signal = QJS_CdpAcquireSignal(target->session);
        }
    }

    static void on_sampling_change_cb(int active, uint32_t interval_us, void* opaque) {
        InspectorTarget* target = static_cast<InspectorTarget*>(opaque);
        if (!target || !target->owner || !target->owner->runtime_) {
            return;
        }
        target->profiler_active = active != 0;
        const uint64_t effective_us =
            std::max<uint64_t>(interval_us > 0 ? static_cast<uint64_t>(interval_us) : 1000u, 100u);
        target->profiler_interval_ns = effective_us * UINT64_C(1000);
        target->profiler_next_sample_ns = target->profiler_active ? uv_hrtime() : 0;
        if (!target->profiler_timer_init) {
            if (uv_timer_init(TJS_GetLoop(target->owner->runtime_), &target->profiler_timer) != 0) {
                return;
            }
            target->profiler_timer.data = target;
            target->profiler_timer_init = true;
        }
        if (target->profiler_active) {
            const uint64_t ms = std::max<uint64_t>(1u, effective_us / 1000u);
            uv_timer_start(&target->profiler_timer, profiler_timer_cb, ms, ms);
        } else {
            uv_timer_stop(&target->profiler_timer);
        }
    }

    static void on_pause_state_change_cb(QJSCdpSession*, int is_paused, void* opaque) {
        InspectorTarget* target = static_cast<InspectorTarget*>(opaque);
        if (!target || !target->inspector) {
            return;
        }
        Impl* self = target->inspector;
        if (is_paused != 0) {
            if (!target->paused) {
                target->paused = true;
                target->pause_started_ns = uv_hrtime();
                if (target->target_id == 0) {
                    self->app_step_into_request_id = 0;
                }
                self->parent->paused_count_++;
                self->send_pause_state(target->target_id,
                                       workerlet::protocol::kInspectorStatePaused);
            }
        } else {
            if (target->paused) {
                const uint64_t now_ns = uv_hrtime();
                const uint64_t delta_ns =
                    now_ns > target->pause_started_ns ? (now_ns - target->pause_started_ns) : 0;
                target->paused = false;
                if (self->parent->paused_count_ > 0) {
                    self->parent->paused_count_--;
                }
                self->shift_worker_clocks_for_pause(delta_ns);
                self->refresh_loop_clocks(target);
                self->send_pause_state(target->target_id,
                                       workerlet::protocol::kInspectorStateRunning);
            }
        }
    }

    static int should_abort_snapshot_cb(void* opaque) {
        InspectorTarget* target = static_cast<InspectorTarget*>(opaque);
        if (!target || !target->inspector || !target->owner) {
            return 1;
        }
        Impl* self = target->inspector;
        if (!target->abort_snapshot_flag && target->client_connected &&
            !self->parent->shutdown_prepared_ && !self->snapshot_saw_shutdown_prepare &&
            !self->owner->shutting_down_ && !self->pending_deferred_eof) {
            self->poll_ipc_nonblocking_for_snapshot_abort(target);
        }
        return (target->abort_snapshot_flag || !target->client_connected ||
                self->parent->shutdown_prepared_ || self->snapshot_saw_shutdown_prepare ||
                self->owner->shutting_down_ || self->pending_deferred_eof)
                   ? 1
                   : 0;
    }

    void poll_ipc_nonblocking_from_interrupt() {
        if (owner->fd_ < 0 || parent->in_interrupt_ipc_poll_ || owner->shutting_down_) {
            return;
        }
        parent->in_interrupt_ipc_poll_ = true;
        (void)owner->read_and_parse_ipc_nonblocking(16 * 1024,
                                                    WorkerRuntime::IpcReadMode::kInterruptPoll);
        parent->in_interrupt_ipc_poll_ = false;
    }

    void mark_all_targets_abort_snapshot() {
        for (size_t i = 0; i < targets.size(); ++i) {
            if (targets[i]) {
                targets[i]->abort_snapshot_flag = true;
            }
        }
    }

    // Parses complete frames already buffered inside parser_ up to max_frames
    // without touching the underlying socket. Preserves exact wire arrival
    // order between kInspectorControl (e.g., kClientDisconnected ->
    // kClientConnected) and subsequent kInspectorMessage frames by queueing
    // both into snapshot_deferred_queue for FIFO replay after QJS_CdpDispatch()
    // returns. Overflow produces a definite 1013 disconnect for the affected
    // (target_id, conn_seq) while leaving unaffected targets intact and
    // guaranteeing op = 5 shutdown delivery.
    bool drain_buffered_parser_frames_for_snapshot_abort(InspectorTarget* active_target,
                                                         size_t* frames_processed,
                                                         size_t max_frames) {
        workerlet::protocol::Frame frame;
        while (*frames_processed < max_frames) {
            const workerlet::protocol::ParseResult pr = owner->parser_.next(&frame);
            if (pr == workerlet::protocol::kParseNeedMore) {
                return true;
            }
            if (pr == workerlet::protocol::kParseError) {
                pending_deferred_eof = true;
                mark_all_targets_abort_snapshot();
                return false;
            }
            ++(*frames_processed);
            if (frame.type == workerlet::protocol::kInspectorControl) {
                workerlet::protocol::InspectorControlPayload ctrl;
                std::string err;
                const bool decoded =
                    frame.flags == 0 && workerlet::protocol::decode_inspector_control(
                                            frame.payload.empty() ? NULL : frame.payload.data(),
                                            frame.payload.size(), &ctrl, &err);
                if (decoded) {
                    if (ctrl.op == workerlet::protocol::kInspectorOpShutdownPrepare &&
                        frame.request_id == 0) {
                        snapshot_saw_shutdown_prepare = true;
                        mark_all_targets_abort_snapshot();
                    } else if (ctrl.op == workerlet::protocol::kInspectorOpClientDisconnected) {
                        InspectorTarget* t = find_target(frame.request_id);
                        if (t && t->client_connected && ctrl.conn_seq == t->active_conn_seq) {
                            t->abort_snapshot_flag = true;
                        }
                    }
                }
                if (frame.request_id == 0 || find_target(frame.request_id) != NULL) {
                    const auto res = snapshot_deferred_queue.push_control(
                        std::move(frame), decoded ? &ctrl : nullptr);
                    if (res == workerlet::InspectorSnapshotDeferredQueue::AdmitResult::
                                   kOverflowedTarget &&
                        active_target &&
                        snapshot_deferred_queue.is_target_overflowed(
                            active_target->target_id, active_target->active_conn_seq)) {
                        active_target->abort_snapshot_flag = true;
                    }
                }
            } else if (frame.type == workerlet::protocol::kInspectorMessage) {
                if (find_target(frame.request_id) != NULL) {
                    const auto res = snapshot_deferred_queue.push_message(std::move(frame));
                    if (res == workerlet::InspectorSnapshotDeferredQueue::AdmitResult::
                                   kOverflowedTarget &&
                        active_target &&
                        snapshot_deferred_queue.is_target_overflowed(
                            active_target->target_id, active_target->active_conn_seq)) {
                        active_target->abort_snapshot_flag = true;
                    }
                }
            } else if (frame.type == workerlet::protocol::kShutdown) {
                mark_all_targets_abort_snapshot();
                if (!defer_runtime_frame(frame)) {
                    pending_deferred_eof = true;
                    return false;
                }
            } else {
                (void)defer_runtime_frame(frame);
            }
            if ((active_target && active_target->abort_snapshot_flag) ||
                snapshot_saw_shutdown_prepare || pending_deferred_eof) {
                return !pending_deferred_eof;
            }
        }
        return !pending_deferred_eof;
    }

    // Bounded, non-reentrant non-blocking IPC poll invoked from inside
    // should_abort_snapshot_cb() during native heap snapshot traversal and
    // streaming. First drains complete frames already buffered in parser_, then
    // performs at most 4 throttled non-blocking socket reads.
    void poll_ipc_nonblocking_for_snapshot_abort(InspectorTarget* active_target) {
        if (parent->in_interrupt_ipc_poll_ || owner->shutting_down_ || pending_deferred_eof) {
            return;
        }
        static const size_t kMaxFramesPerPoll = 64;
        const bool has_buffered = owner->parser_.buffered_bytes() > 0;
        const uint64_t now = uv_hrtime();
        const bool socket_due = owner->fd_ >= 0 && (last_snapshot_poll_ns == 0 ||
                                                    now >= last_snapshot_poll_ns + 1000000ULL);
        if (!has_buffered && !socket_due) {
            return;
        }
        parent->in_interrupt_ipc_poll_ = true;
        size_t frames_processed = 0;
        if (has_buffered) {
            (void)drain_buffered_parser_frames_for_snapshot_abort(active_target, &frames_processed,
                                                                  kMaxFramesPerPoll);
            if ((active_target && active_target->abort_snapshot_flag) ||
                snapshot_saw_shutdown_prepare || pending_deferred_eof) {
                parent->in_interrupt_ipc_poll_ = false;
                return;
            }
        }
        if (socket_due && frames_processed < kMaxFramesPerPoll) {
            last_snapshot_poll_ns = now;
            uint8_t buffer[16 * 1024];
            int eintr_retries = 0;
            for (int reads = 0; reads < 4 && frames_processed < kMaxFramesPerPoll; ++reads) {
                const ssize_t count =
#if defined(_WIN32)
                    workerlet::win32::read_fd(owner->fd_, buffer, sizeof(buffer));
#else
                    read(owner->fd_, buffer, sizeof(buffer));
#endif
                if (count > 0) {
                    if (!owner->parser_.append(buffer, static_cast<size_t>(count))) {
                        pending_deferred_eof = true;
                        mark_all_targets_abort_snapshot();
                        break;
                    }
                    if (!drain_buffered_parser_frames_for_snapshot_abort(
                            active_target, &frames_processed, kMaxFramesPerPoll) ||
                        (active_target && active_target->abort_snapshot_flag) ||
                        snapshot_saw_shutdown_prepare || pending_deferred_eof) {
                        break;
                    }
                    continue;
                }
                if (count == 0) {
                    pending_deferred_eof = true;
                    mark_all_targets_abort_snapshot();
                    break;
                }
                if (errno == EINTR && eintr_retries < 4) {
                    ++eintr_retries;
                    --reads;
                    continue;
                }
                break;
            }
        }
        parent->in_interrupt_ipc_poll_ = false;
    }

    void drain_post_dispatch_deferred_events() {
        if (draining_post_dispatch) {
            return;
        }
        draining_post_dispatch = true;
        workerlet::protocol::Frame shutdown_prep;
        if (snapshot_deferred_queue.take_shutdown_prepare(&shutdown_prep)) {
            snapshot_deferred_queue.clear();
            (void)handle_control(shutdown_prep);
        } else {
            workerlet::InspectorSnapshotDeferredQueue::Entry entry;
            while (snapshot_deferred_queue.pop_front(&entry)) {
                if (entry.kind == workerlet::InspectorSnapshotDeferredQueue::EntryKind::kControl) {
                    (void)handle_control(entry.frame);
                } else if (entry.kind ==
                           workerlet::InspectorSnapshotDeferredQueue::EntryKind::kMessage) {
                    if (!owner->shutting_down_ && !parent->shutdown_prepared_) {
                        (void)handle_message(entry.frame);
                    }
                }
            }
            const std::vector<workerlet::InspectorSnapshotDeferredQueue::OverflowDisconnect>
                overflows = snapshot_deferred_queue.take_overflow_disconnects();
            for (size_t i = 0; i < overflows.size(); ++i) {
                InspectorTarget* t = find_target(overflows[i].target_id);
                if (!t) {
                    continue;
                }
                (void)workerlet::apply_snapshot_overflow_disconnect(
                    t->client_connected, t->active_conn_seq, &t->max_seen_conn_seq, t->target_id,
                    overflows[i].conn_seq,
                    [&]() {
                        clear_target_reassembly(t);
                        clear_connection(t);
                    },
                    [&](uint64_t tid, uint32_t seq, uint16_t code, const char* reason) {
                        send_disconnect_request(tid, seq, code, reason);
                    });
            }
        }
        snapshot_saw_shutdown_prepare = false;
        draining_post_dispatch = false;
        if (pending_deferred_eof) {
            pending_deferred_eof = false;
            owner->shutdown();
            return;
        }
        if (parent->paused_count_ == 0 || parent->shutdown_prepared_) {
            drain_deferred_runtime_frames();
        }
        if (parent->paused_count_ == 0 && !parent->shutdown_prepared_ && !owner->shutting_down_) {
            drain_pending_cdp_inboxes();
        }
    }

    void dispatch_cdp_json_to_target(InspectorTarget* target, const std::string& json) {
        if (!target || !target->session || !target->client_connected) {
            return;
        }
        const std::string method = extract_cdp_method_fast(json);
        if (method == "Debugger.enable") {
            target->saw_debugger_enable = true;
        } else if (method == "Debugger.disable") {
            target->saw_debugger_enable = false;
            if (target->target_id == 0) {
                app_step_into_request_id = 0;
            }
        } else if (method == "Runtime.runIfWaitingForDebugger") {
            target->saw_run_if_waiting = true;
        } else if (target->target_id == 0) {
            if (method == "Debugger.stepInto" && target->paused && owner->current_token_ != NULL) {
                app_step_into_request_id = owner->current_token_->request_id;
            } else if (method == "Debugger.resume" || method == "Debugger.stepOver" ||
                       method == "Debugger.stepOut") {
                app_step_into_request_id = 0;
            }
        }
        const bool prev_in_dispatch = in_cdp_dispatch;
        if (!prev_in_dispatch) {
            last_snapshot_poll_ns = 0;
        }
        in_cdp_dispatch = true;
        if (target->kind == workerlet::protocol::kInspectorTargetBinding &&
            target->binding_table_index < owner->binding_tables_.size()) {
            if (!target->eval_scope) {
                const uint64_t id = owner->allocate_synth_cdp_call_id();
                if (!id || !(target->eval_scope = new (std::nothrow) BindingCallScope(
                                 target->name, 0, id, WorkerRuntime::on_binding_scope_final_release,
                                 owner))) {
                    in_cdp_dispatch = prev_in_dispatch;
                    return;
                }
                active_synth_eval_scopes.insert(id);
            }
            BindingWindowGuard guard(owner->current_binding_id_, owner->current_binding_request_id_,
                                     owner->current_binding_call_scope_, target->name, 0,
                                     target->eval_scope);
            (void)QJS_CdpDispatch(target->session, json.data(), json.size());
        } else {
            (void)QJS_CdpDispatch(target->session, json.data(), json.size());
        }
        in_cdp_dispatch = prev_in_dispatch;
        if (!in_cdp_dispatch) {
            drain_post_dispatch_deferred_events();
        }
        owner->flush_output();
    }

    // Blocking poll pump called synchronously on the JS engine thread while
    // paused inside a breakpoint, debugger statement, or startup barrier.
    // Reads IPC frames directly without spawning any background thread, handles
    // inspector controls/messages immediately, and defers runtime frames into
    // deferred_runtime_frames.
    bool pump_ipc_once(int wait_ms) {
        owner->flush_output();
        workerlet_pollfd descriptor = {};
        descriptor.fd = owner->fd_;
        descriptor.events = POLLIN | (!owner->outbound_.drained() ? POLLOUT : 0);
        const int polled = workerlet::win32::workerlet_poll(&descriptor, 1, wait_ms);
        if (polled < 0) {
            return errno == EINTR;
        }
        if (polled == 0) {
            return true;
        }
        if ((descriptor.revents & POLLOUT) != 0) {
            owner->flush_output();
        }
        if ((descriptor.revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            if (!owner->read_and_parse_ipc_nonblocking(
                    64 * 1024, WorkerRuntime::IpcReadMode::kInspectorPausePump)) {
                return false;
            }
        }
        owner->flush_output();
        return !owner->shutting_down_;
    }

    static int cdp_pump_cb(QJSCdpSession*, int wait_ms, void* opaque) {
        InspectorTarget* target = static_cast<InspectorTarget*>(opaque);
        if (!target || !target->inspector || !target->owner) {
            return -1;
        }
        Impl* self = target->inspector;
        if (self->owner->shutting_down_ || self->parent->shutdown_prepared_) {
            return -1;
        }
        // Drain any already-queued messages for this active paused target first.
        while (!target->active_inbox.empty()) {
            PendingCdpMessage msg = std::move(target->active_inbox.front());
            target->active_inbox.pop_front();
            target->active_inbox_bytes = target->active_inbox_bytes >= msg.json.size()
                                             ? target->active_inbox_bytes - msg.json.size()
                                             : 0;
            if (target->client_connected && msg.conn_seq == target->active_conn_seq) {
                self->dispatch_cdp_json_to_target(target, msg.json);
            }
            if (self->owner->shutting_down_ || self->parent->shutdown_prepared_ ||
                !target->paused) {
                return self->owner->shutting_down_ ? -1 : 0;
            }
        }
        if (!self->pump_ipc_once(wait_ms)) {
            return -1;
        }
        while (!target->active_inbox.empty()) {
            PendingCdpMessage msg = std::move(target->active_inbox.front());
            target->active_inbox.pop_front();
            target->active_inbox_bytes = target->active_inbox_bytes >= msg.json.size()
                                             ? target->active_inbox_bytes - msg.json.size()
                                             : 0;
            if (target->client_connected && msg.conn_seq == target->active_conn_seq) {
                self->dispatch_cdp_json_to_target(target, msg.json);
            }
            if (self->owner->shutting_down_ || self->parent->shutdown_prepared_ ||
                !target->paused) {
                break;
            }
        }
        return self->owner->shutting_down_ ? -1 : 0;
    }

    void drain_pending_cdp_inboxes() {
        if (parent->paused_count_ > 0 || parent->shutdown_prepared_ || owner->shutting_down_) {
            return;
        }
        for (size_t i = 0; i < targets.size(); ++i) {
            InspectorTarget* target = targets[i];
            if (!target) {
                continue;
            }
            while (!target->pending_inbox.empty() && parent->paused_count_ == 0 &&
                   !parent->shutdown_prepared_ && !owner->shutting_down_) {
                PendingCdpMessage msg = std::move(target->pending_inbox.front());
                target->pending_inbox.pop_front();
                target->pending_inbox_bytes = target->pending_inbox_bytes >= msg.json.size()
                                                  ? target->pending_inbox_bytes - msg.json.size()
                                                  : 0;
                if (target->client_connected && msg.conn_seq == target->active_conn_seq) {
                    dispatch_cdp_json_to_target(target, msg.json);
                }
            }
        }
    }

    bool setup_before_eval(std::string* error) {
        owner->set_nonblocking();
        // Create app target (target_id = 0) and selected JS Binding targets (1..M).
        auto register_target = [&](uint64_t tid, uint8_t kind, const std::string& name,
                                   size_t table_idx, TJSRuntime* tjs_rt, JSContext* ctx,
                                   size_t snapshot_cap, bool brk, bool wait) -> bool {
            InspectorTarget* t = new (std::nothrow) InspectorTarget();
            if (!t) {
                *error = "out of memory allocating inspector target";
                return false;
            }
            t->inspector = this;
            t->owner = owner;
            t->target_id = tid;
            t->kind = kind;
            t->name = name;
            t->binding_table_index = table_idx;
            t->tjs_rt = tjs_rt;
            t->ctx = ctx;
            t->break_on_start = brk;
            t->wait_on_start = wait;
            if (!generate_csprng_uuid_v4(&t->uuid)) {
                delete t;
                *error = "CSPRNG UUIDv4 generation failed for inspector target";
                return false;
            }
            t->session = QJS_CdpCreate(ctx, cdp_send_cb, cdp_pump_cb, t);
            if (!t->session) {
                delete t;
                *error = "QJS_CdpCreate failed for target " + name;
                return false;
            }
            QJSCdpEmbedderHooks hooks;
            std::memset(&hooks, 0, sizeof(hooks));
            hooks.struct_size = static_cast<uint32_t>(sizeof(hooks));
            hooks.on_signal_update = on_signal_update_cb;
            hooks.on_sampling_change = on_sampling_change_cb;
            hooks.on_pause_state_change = on_pause_state_change_cb;
            hooks.should_abort_snapshot = should_abort_snapshot_cb;
            hooks.max_snapshot_native_bytes = snapshot_cap;
            QJS_CdpSetEmbedderHooks(t->session, &hooks, t);
            if (brk) {
                QJS_CdpSetBreakOnStart(t->session, 1);
            }
            targets.push_back(t);
            snapshot_deferred_queue.reserve_target(tid);

            workerlet::protocol::InspectorControlPayload reg;
            reg.op = workerlet::protocol::kInspectorOpTargetRegistered;
            reg.target_kind = kind;
            reg.target_name = name;
            reg.target_uuid = t->uuid;
            if (!send_control_frame(tid, reg)) {
                *error = "failed to emit kTargetRegistered for " + name;
                return false;
            }
            return true;
        };

        const bool app_brk = config.app_mode == workerlet::protocol::kInspectorAppBrk;
        const bool app_wait = config.app_mode == workerlet::protocol::kInspectorAppWait;
        const std::string app_name =
            owner->bundle_name_.empty() ? std::string("workerlet:app/main") : owner->bundle_name_;
        if (!register_target(0, workerlet::protocol::kInspectorTargetApp, app_name, 0,
                             owner->runtime_, owner->ctx_, kInspectorAppSnapshotCapBytes, app_brk,
                             app_wait)) {
            return false;
        }
        uint64_t next_tid = 1;
        for (size_t i = 0; i < owner->binding_tables_.size(); ++i) {
            const BindingRuntimeMethodTable& tbl = owner->binding_tables_[i];
            if (!binding_selected(tbl.id)) {
                continue;
            }
            const bool brk_binding =
                !config.brk_binding_id.empty() && config.brk_binding_id == tbl.id;
            if (!register_target(next_tid++, workerlet::protocol::kInspectorTargetBinding, tbl.id,
                                 i, tbl.runtime, tbl.ctx, kInspectorBindingSnapshotCapBytes,
                                 brk_binding, false)) {
                return false;
            }
        }

        workerlet::protocol::InspectorControlPayload ready_ctrl;
        ready_ctrl.op = workerlet::protocol::kInspectorOpInspectorReady;
        ready_ctrl.confirmed_capabilities = owner->compute_confirmed_capabilities();
        if (!send_control_frame(0, ready_ctrl)) {
            *error = "failed to emit kInspectorReady";
            return false;
        }
        owner->flush_output();
        return true;
    }

    bool run_startup_barrier(std::string* error) {
        (void)error;
        bool any_barrier = false;
        for (size_t i = 0; i < targets.size(); ++i) {
            InspectorTarget* t = targets[i];
            if (t && (t->break_on_start || t->wait_on_start)) {
                any_barrier = true;
                t->waiting_for_debugger = true;
                send_pause_state(t->target_id, workerlet::protocol::kInspectorStateWaiting);
            }
        }
        if (!any_barrier) {
            return true;
        }
        while (!owner->shutting_down_ && !parent->shutdown_prepared_) {
            bool still_waiting = false;
            for (size_t i = 0; i < targets.size(); ++i) {
                InspectorTarget* t = targets[i];
                if (!t || !t->waiting_for_debugger) {
                    continue;
                }
                bool done = false;
                if (t->break_on_start) {
                    done = t->client_connected && t->session && t->saw_debugger_enable &&
                           t->saw_run_if_waiting;
                } else if (t->wait_on_start) {
                    done = t->client_connected;
                }
                if (done) {
                    t->waiting_for_debugger = false;
                    if (t->break_on_start && t->session) {
                        (void)QJS_CdpRequestFastPause(t->session);
                    }
                    send_pause_state(t->target_id, workerlet::protocol::kInspectorStateRunning);
                } else {
                    still_waiting = true;
                }
            }
            if (!still_waiting) {
                refresh_loop_clocks(NULL);
                return true;
            }
            if (!pump_ipc_once(20)) {
                return false;
            }
        }
        return !owner->shutting_down_ && !parent->shutdown_prepared_;
    }

    bool handle_control(const workerlet::protocol::Frame& frame) {
        if (frame.flags != 0) {
            return false;
        }
        workerlet::protocol::InspectorControlPayload ctrl;
        std::string err;
        if (!workerlet::protocol::decode_inspector_control(
                frame.payload.empty() ? NULL : frame.payload.data(), frame.payload.size(), &ctrl,
                &err)) {
            return false;
        }
        switch (ctrl.op) {
        case workerlet::protocol::kInspectorOpClientConnected: {
            if (parent->shutdown_prepared_) {
                return false;
            }
            InspectorTarget* target = find_target(frame.request_id);
            if (!target || ctrl.conn_seq <= target->max_seen_conn_seq) {
                return false;
            }
            target->max_seen_conn_seq = ctrl.conn_seq;
            target->active_conn_seq = ctrl.conn_seq;
            target->abort_snapshot_flag = false;
            target->saw_debugger_enable = false;
            target->saw_run_if_waiting = false;
            clear_target_reassembly(target);
            clear_connection(target);
            if (QJS_CdpOnClientConnected(target->session) < 0) {
                target->client_connected = false;
                send_disconnect_request(target->target_id, ctrl.conn_seq, 1011, "attach failed");
                return true;
            }
            target->client_connected = true;
            return true;
        }
        case workerlet::protocol::kInspectorOpClientDisconnected: {
            InspectorTarget* target = find_target(frame.request_id);
            if (!target) {
                return false;
            }
            if (target->client_connected && ctrl.conn_seq == target->active_conn_seq) {
                target->client_connected = false;
                target->abort_snapshot_flag = true;
                target->saw_debugger_enable = false;
                target->saw_run_if_waiting = false;
                if (target->target_id == 0) {
                    app_step_into_request_id = 0;
                }
                clear_target_reassembly(target);
                clear_connection(target);
                QJS_CdpOnClientDisconnected(target->session);
                if (parent->paused_count_ == 0 && !parent->in_interrupt_ipc_poll_) {
                    drain_deferred_runtime_frames();
                    drain_pending_cdp_inboxes();
                }
            }
            return true;
        }
        case workerlet::protocol::kInspectorOpPauseInterrupt: {
            if (parent->shutdown_prepared_) {
                return false;
            }
            InspectorTarget* target = find_target(frame.request_id);
            if (!target) {
                return false;
            }
            if (target->client_connected && ctrl.conn_seq == target->active_conn_seq) {
                (void)QJS_CdpRequestFastPause(target->session);
            }
            return true;
        }
        case workerlet::protocol::kInspectorOpTerminateInterrupt: {
            if (parent->shutdown_prepared_) {
                return false;
            }
            InspectorTarget* target = find_target(frame.request_id);
            if (!target) {
                return false;
            }
            if (target->client_connected && ctrl.conn_seq == target->active_conn_seq) {
                if (QJS_CdpIsPaused(target->session)) {
                    QJS_CdpTerminateFromPause(target->session);
                } else {
                    if (target->target_id == 0) {
                        parent->user_terminate_requested_ = true;
                    } else {
                        target->terminate_requested = true;
                    }
                    QJS_DebugRequestTerminate(JS_GetRuntime(target->ctx));
                }
            }
            return true;
        }
        case workerlet::protocol::kInspectorOpShutdownPrepare: {
            if (frame.request_id != 0 || parent->shutdown_prepared_) {
                return false;
            }
            parent->shutdown_prepared_ = true;
            for (size_t i = 0; i < targets.size(); ++i) {
                InspectorTarget* target = targets[i];
                if (!target) {
                    continue;
                }
                target->abort_snapshot_flag = true;
                target->break_on_start = false;
                target->wait_on_start = false;
                clear_target_reassembly(target);
                clear_connection(target);
                if (target->ctx) {
                    QJS_DebugSetSkipAllPauses(JS_GetRuntime(target->ctx), 1);
                }
                if (target->session) {
                    QJS_CdpAbortOutput(target->session);
                    if (QJS_CdpIsPaused(target->session)) {
                        QJS_CdpTerminateFromPause(target->session);
                    }
                }
                if (target->paused || target->waiting_for_debugger) {
                    target->paused = false;
                    target->waiting_for_debugger = false;
                    send_pause_state(target->target_id,
                                     workerlet::protocol::kInspectorStateRunning);
                }
            }
            parent->paused_count_ = 0;
            if (!parent->in_interrupt_ipc_poll_) {
                drain_deferred_runtime_frames();
                emit_runtime_consumption_ack();
                owner->flush_output();
            } else {
                parent->user_terminate_requested_ = true;
                for (size_t i = 0; i < targets.size(); ++i) {
                    if (targets[i] &&
                        targets[i]->kind == workerlet::protocol::kInspectorTargetBinding) {
                        targets[i]->terminate_requested = true;
                    }
                }
            }
            return true;
        }
        default:
            // Worker -> Host opcodes (10..15) are invalid in Host -> Worker direction.
            return false;
        }
    }

    bool handle_message(const workerlet::protocol::Frame& frame) {
        InspectorTarget* target = find_target(frame.request_id);
        if (!target) {
            return false;
        }
        uint32_t conn_seq = 0;
        const uint8_t* slice_data = NULL;
        size_t slice_size = 0;
        std::string err;
        if (!workerlet::protocol::decode_inspector_message_view(
                frame.payload.empty() ? NULL : frame.payload.data(), frame.payload.size(),
                &conn_seq, &slice_data, &slice_size, &err)) {
            return false;
        }
        if (parent->shutdown_prepared_ || !target->client_connected ||
            conn_seq != target->active_conn_seq) {
            // Silently drop stale generation or post-shutdown-prepare messages.
            return true;
        }
        const bool is_start = (frame.flags & workerlet::protocol::kFlagStart) != 0;
        const bool is_end = (frame.flags & workerlet::protocol::kFlagEnd) != 0;
        if (is_start) {
            clear_target_reassembly(target);
            target->reassembling = true;
            target->reassembly_conn_seq = conn_seq;
        } else if (!target->reassembling || target->reassembly_conn_seq != conn_seq) {
            return true;
        }
        if (slice_size > kInspectorCrossTargetReassemblyCapBytes ||
            reassembly_total_bytes > kInspectorCrossTargetReassemblyCapBytes - slice_size) {
            clear_target_reassembly(target);
            send_disconnect_request(target->target_id, conn_seq, 1009, "message too big");
            return true;
        }
        target->reassembly_buf.append(reinterpret_cast<const char*>(slice_data), slice_size);
        reassembly_total_bytes += slice_size;
        if (!is_end) {
            return true;
        }
        std::string complete_msg;
        complete_msg.swap(target->reassembly_buf);
        if (reassembly_total_bytes >= complete_msg.size()) {
            reassembly_total_bytes -= complete_msg.size();
        } else {
            reassembly_total_bytes = 0;
        }
        target->reassembling = false;
        target->reassembly_conn_seq = 0;
        if (!workerlet::protocol::is_valid_utf8(
                reinterpret_cast<const uint8_t*>(complete_msg.data()), complete_msg.size())) {
            send_disconnect_request(target->target_id, conn_seq, 1007, "invalid utf-8");
            return true;
        }
        if (target->paused) {
            if (complete_msg.size() > kInspectorActiveInboxCapBytes ||
                target->active_inbox_bytes > kInspectorActiveInboxCapBytes - complete_msg.size()) {
                send_disconnect_request(target->target_id, conn_seq, 1013, "inbox full");
                return true;
            }
            target->active_inbox_bytes += complete_msg.size();
            PendingCdpMessage pm;
            pm.conn_seq = conn_seq;
            pm.json = std::move(complete_msg);
            target->active_inbox.push_back(std::move(pm));
            return true;
        }
        if (parent->paused_count_ > 0 || parent->in_interrupt_ipc_poll_) {
            if (target->pending_inbox.size() >= kInspectorPendingInboxCapMsgs ||
                complete_msg.size() > kInspectorPendingInboxCapBytes ||
                target->pending_inbox_bytes >
                    kInspectorPendingInboxCapBytes - complete_msg.size()) {
                send_disconnect_request(target->target_id, conn_seq, 1013, "inbox full");
                return true;
            }
            target->pending_inbox_bytes += complete_msg.size();
            PendingCdpMessage pm;
            pm.conn_seq = conn_seq;
            pm.json = std::move(complete_msg);
            target->pending_inbox.push_back(std::move(pm));
            return true;
        }
        dispatch_cdp_json_to_target(target, complete_msg);
        if (parent->paused_count_ == 0) {
            drain_deferred_runtime_frames();
            drain_pending_cdp_inboxes();
        }
        return true;
    }

    void stop_timers_and_abort() {
        for (size_t i = 0; i < targets.size(); ++i) {
            InspectorTarget* t = targets[i];
            if (!t) {
                continue;
            }
            t->abort_snapshot_flag = true;
            t->profiler_active = false;
            if (t->profiler_timer_init) {
                uv_timer_stop(&t->profiler_timer);
                if (!uv_is_closing(reinterpret_cast<uv_handle_t*>(&t->profiler_timer))) {
                    uv_close(reinterpret_cast<uv_handle_t*>(&t->profiler_timer), NULL);
                }
                t->profiler_timer_init = false;
            }
        }
    }

    void teardown_sessions() {
        stop_timers_and_abort();
        for (size_t i = targets.size(); i > 0; --i) {
            InspectorTarget* t = targets[i - 1];
            if (!t) {
                continue;
            }
            clear_connection(t);
            if (t->signal) {
                QJS_DebugReleaseSignal(t->signal);
                t->signal = NULL;
            }
            if (t->session) {
                QJS_CdpDestroy(t->session);
                t->session = NULL;
            }
            delete t;
        }
        targets.clear();
        deferred_runtime_frames.clear();
        deferred_runtime_bytes = 0;
        snapshot_deferred_queue.reset_targets();
        reassembly_total_bytes = 0;
    }
};

WorkerInspector::WorkerInspector(WorkerRuntime* owner)
    : owner_(owner), impl_(), enabled_(false), shutdown_prepared_(false),
      in_interrupt_ipc_poll_(false), user_terminate_requested_(false), paused_count_(0) {
    (void)owner_;
}

WorkerInspector::~WorkerInspector() { teardown_sessions(); }

bool WorkerInspector::configure_startup(uint32_t host_capabilities,
                                        const workerlet::protocol::InspectorConfigPayload& config,
                                        bool bundle_is_trusted_bytecode, std::string* error) {
    enabled_ = (host_capabilities & workerlet::protocol::kCapInspector) != 0;
    if (!enabled_) {
        return true;
    }
    if (bundle_is_trusted_bytecode && config.app_mode == workerlet::protocol::kInspectorAppBrk) {
        if (error) {
            *error = "cannot use --inspect-brk with stripped bytecode (.qjsb)";
        }
        return false;
    }
    impl_.reset(new (std::nothrow) Impl(this, owner_));
    if (!impl_) {
        if (error) {
            *error = "out of memory allocating inspector state";
        }
        return false;
    }
    impl_->config = config;
    return true;
}

bool WorkerInspector::setup_before_eval(std::string* error) {
    if (!impl_) {
        if (error) {
            *error = "inspector state is not initialized";
        }
        return false;
    }
    return impl_->setup_before_eval(error);
}

bool WorkerInspector::run_startup_barrier(std::string* error) {
    if (!impl_) {
        if (error) {
            *error = "inspector state is not initialized";
        }
        return false;
    }
    return impl_->run_startup_barrier(error);
}

void WorkerInspector::stop_timers_and_abort() {
    if (impl_) {
        impl_->stop_timers_and_abort();
    }
}

void WorkerInspector::teardown_sessions() {
    if (impl_) {
        impl_->teardown_sessions();
    }
}

void WorkerInspector::on_user_interrupt_tick(uint64_t now_ns) {
    if (!impl_) {
        return;
    }
    if (!impl_->targets.empty()) {
        impl_->maybe_signal_profiler_sample(impl_->targets[0], now_ns);
    }
    if (!in_interrupt_ipc_poll_ && now_ns >= impl_->last_interrupt_poll_ns + 2000000ULL) {
        impl_->last_interrupt_poll_ns = now_ns;
        impl_->poll_ipc_nonblocking_from_interrupt();
    }
}

void WorkerInspector::on_binding_interrupt_tick(JSContext* binding_ctx, uint64_t now_ns) {
    if (!impl_) {
        return;
    }
    for (size_t i = 0; i < impl_->targets.size(); ++i) {
        Impl::InspectorTarget* t = impl_->targets[i];
        if (t && t->kind == workerlet::protocol::kInspectorTargetBinding && t->ctx == binding_ctx) {
            impl_->maybe_signal_profiler_sample(t, now_ns);
            break;
        }
    }
    if (!in_interrupt_ipc_poll_ && now_ns >= impl_->last_interrupt_poll_ns + 2000000ULL) {
        impl_->last_interrupt_poll_ns = now_ns;
        impl_->poll_ipc_nonblocking_from_interrupt();
    }
}

bool WorkerInspector::check_and_consume_binding_terminate(JSContext* binding_ctx) {
    if (!impl_) {
        return false;
    }
    for (size_t i = 0; i < impl_->targets.size(); ++i) {
        Impl::InspectorTarget* t = impl_->targets[i];
        if (t && t->kind == workerlet::protocol::kInspectorTargetBinding && t->ctx == binding_ctx &&
            t->terminate_requested) {
            t->terminate_requested = false;
            return true;
        }
    }
    return false;
}

bool WorkerInspector::is_active_synth_eval_scope(uint64_t call_id) const {
    return impl_ && impl_->active_synth_eval_scopes.count(call_id) != 0;
}

size_t WorkerInspector::active_synth_eval_scope_count() const {
    return impl_ ? impl_->active_synth_eval_scopes.size() : 0;
}

bool WorkerInspector::consume_app_step_into(uint64_t request_id) {
    if (!impl_ || impl_->app_step_into_request_id == 0 ||
        impl_->app_step_into_request_id != request_id) {
        return false;
    }
    impl_->app_step_into_request_id = 0;
    return true;
}

void WorkerInspector::maybe_pause_binding_for_step_into(size_t table_index) {
    if (!impl_) {
        return;
    }
    for (size_t ti = 0; ti < impl_->targets.size(); ++ti) {
        Impl::InspectorTarget* btarget = impl_->targets[ti];
        if (btarget && btarget->kind == workerlet::protocol::kInspectorTargetBinding &&
            btarget->binding_table_index == table_index && btarget->session &&
            btarget->client_connected && btarget->saw_debugger_enable && !btarget->paused) {
            (void)QJS_CdpRequestFastPause(btarget->session);
            break;
        }
    }
}

bool WorkerInspector::handle_control(const workerlet::protocol::Frame& frame) {
    return impl_ ? impl_->handle_control(frame) : false;
}

bool WorkerInspector::handle_message(const workerlet::protocol::Frame& frame) {
    return impl_ ? impl_->handle_message(frame) : false;
}

bool WorkerInspector::defer_runtime_frame(const workerlet::protocol::Frame& frame) {
    return impl_ ? impl_->defer_runtime_frame(frame) : false;
}

void WorkerInspector::drain_deferred_runtime_frames() {
    if (impl_) {
        impl_->drain_deferred_runtime_frames();
    }
}

void WorkerInspector::drain_pending_cdp_inboxes() {
    if (impl_) {
        impl_->drain_pending_cdp_inboxes();
    }
}

void WorkerInspector::account_runtime_frame_consumed(const workerlet::protocol::Frame& frame) {
    if (impl_) {
        impl_->account_runtime_frame_consumed(frame);
    }
}

void WorkerInspector::maybe_flush_runtime_consumption_ack(bool end_of_batch) {
    if (impl_) {
        impl_->maybe_flush_runtime_consumption_ack(end_of_batch);
    }
}

#else // !(WORKERLET_DEBUGGER_ENABLED && QJS_DEBUGGER)

struct WorkerInspector::Impl {};

WorkerInspector::WorkerInspector(WorkerRuntime* owner)
    : owner_(owner), impl_(), enabled_(false), shutdown_prepared_(false),
      in_interrupt_ipc_poll_(false), user_terminate_requested_(false), paused_count_(0) {
    (void)owner_;
}

WorkerInspector::~WorkerInspector() = default;

bool WorkerInspector::configure_startup(uint32_t host_capabilities,
                                        const workerlet::protocol::InspectorConfigPayload&, bool,
                                        std::string* error) {
    enabled_ = (host_capabilities & workerlet::protocol::kCapInspector) != 0;
    if (!enabled_) {
        return true;
    }
    if (error) {
        *error = "debugger is disabled in this worker build";
    }
    return false;
}

bool WorkerInspector::setup_before_eval(std::string* error) {
    if (error) {
        *error = "debugger is disabled in this worker build";
    }
    return false;
}

bool WorkerInspector::run_startup_barrier(std::string* error) {
    if (error) {
        *error = "debugger is disabled in this worker build";
    }
    return false;
}

void WorkerInspector::stop_timers_and_abort() {}
void WorkerInspector::teardown_sessions() {}
void WorkerInspector::on_user_interrupt_tick(uint64_t) {}
void WorkerInspector::on_binding_interrupt_tick(JSContext*, uint64_t) {}
bool WorkerInspector::check_and_consume_binding_terminate(JSContext*) { return false; }
bool WorkerInspector::is_active_synth_eval_scope(uint64_t) const { return false; }
size_t WorkerInspector::active_synth_eval_scope_count() const { return 0; }
bool WorkerInspector::consume_app_step_into(uint64_t) { return false; }
void WorkerInspector::maybe_pause_binding_for_step_into(size_t) {}
bool WorkerInspector::handle_control(const workerlet::protocol::Frame&) { return false; }
bool WorkerInspector::handle_message(const workerlet::protocol::Frame&) { return false; }
bool WorkerInspector::defer_runtime_frame(const workerlet::protocol::Frame&) { return false; }
void WorkerInspector::drain_deferred_runtime_frames() {}
void WorkerInspector::drain_pending_cdp_inboxes() {}
void WorkerInspector::account_runtime_frame_consumed(const workerlet::protocol::Frame&) {}
void WorkerInspector::maybe_flush_runtime_consumption_ack(bool) {}

#endif

} // namespace worker
} // namespace workerlet
