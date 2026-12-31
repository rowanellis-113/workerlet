#ifndef WORKERLET_WORKER_INSPECTOR_H
#define WORKERLET_WORKER_INSPECTOR_H

#include "common/protocol.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

extern "C" {
#include "quickjs.h"
}

namespace workerlet {
namespace worker {

class WorkerRuntime;

// Out-of-line RAII guard that temporarily suppresses debugger pauses while
// native Binding RPC plumbing inspects or clones JS values.
struct InspectorSkipPausesGuard {
    JSRuntime* rt;
    int prev_skip;
    bool active;

    explicit InspectorSkipPausesGuard(JSContext* ctx);
    ~InspectorSkipPausesGuard();
    InspectorSkipPausesGuard(const InspectorSkipPausesGuard&) = delete;
    InspectorSkipPausesGuard& operator=(const InspectorSkipPausesGuard&) = delete;
};

class WorkerInspector {
  public:
    explicit WorkerInspector(WorkerRuntime* owner);
    ~WorkerInspector();
    WorkerInspector(const WorkerInspector&) = delete;
    WorkerInspector& operator=(const WorkerInspector&) = delete;

    // Hot-path inline scalar checks (zero pointer chase and zero allocation
    // on non-inspector workers).
    bool is_enabled() const { return enabled_; }
    size_t paused_count() const { return paused_count_; }
    bool is_paused() const { return paused_count_ > 0; }
    bool is_shutdown_prepared() const { return shutdown_prepared_; }
    bool in_interrupt_ipc_poll() const { return in_interrupt_ipc_poll_; }
    bool consume_user_terminate_requested() {
        if (!user_terminate_requested_) {
            return false;
        }
        user_terminate_requested_ = false;
        return true;
    }

    // Startup and lifecycle (impl_ is allocated only when kCapInspector is
    // negotiated and the worker build enables the debugger).
    bool configure_startup(uint32_t host_capabilities,
                           const workerlet::protocol::InspectorConfigPayload& config,
                           bool bundle_is_trusted_bytecode, std::string* error);
    bool setup_before_eval(std::string* error);
    bool run_startup_barrier(std::string* error);
    void stop_timers_and_abort();
    void teardown_sessions();

    // Interrupt and Binding hooks (no-ops when !impl_).
    void on_user_interrupt_tick(uint64_t now_ns);
    void on_binding_interrupt_tick(JSContext* binding_ctx, uint64_t now_ns);
    bool check_and_consume_binding_terminate(JSContext* binding_ctx);
    bool is_active_synth_eval_scope(uint64_t call_id) const;
    size_t active_synth_eval_scope_count() const;
    bool consume_app_step_into(uint64_t request_id);
    void maybe_pause_binding_for_step_into(size_t table_index);

    // IPC frame routing, deferral, and consumption acknowledgments.
    bool handle_control(const workerlet::protocol::Frame& frame);
    bool handle_message(const workerlet::protocol::Frame& frame);
    bool defer_runtime_frame(const workerlet::protocol::Frame& frame);
    void drain_deferred_runtime_frames();
    void drain_pending_cdp_inboxes();
    void account_runtime_frame_consumed(const workerlet::protocol::Frame& frame);
    void maybe_flush_runtime_consumption_ack(bool end_of_batch);

  private:
    struct Impl;

    WorkerRuntime* owner_;
    std::unique_ptr<Impl> impl_;
    bool enabled_;
    bool shutdown_prepared_;
    bool in_interrupt_ipc_poll_;
    bool user_terminate_requested_;
    size_t paused_count_;
};

} // namespace worker
} // namespace workerlet

#endif // WORKERLET_WORKER_INSPECTOR_H
