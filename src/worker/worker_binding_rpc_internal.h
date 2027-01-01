#ifndef WORKERLET_WORKER_BINDING_RPC_INTERNAL_H
#define WORKERLET_WORKER_BINDING_RPC_INTERNAL_H

#include "worker/binding_call_id_allocator.h"
#include "worker/binding_handle_table.h"
#include "worker/binding_rpc.h"
#include "worker/binding_rpc_ledger.h"
#include "worker/binding_scheduler.h"
#include "worker/binding_stream_table.h"
#include "worker/qjs_raii.h"
#include "worker/worker_request_token.h"

extern "C" {
#include "quickjs-turbo.h"
#include "tjs.h"
}

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace workerlet {
namespace worker {

class WorkerRuntime;

// Bounded worker-side ceiling for Binding onShutdown callbacks (Layer 1
// QuickJS interrupt + Layer 2 libuv timer), nested inside Host kShutdownGrace
// (2s SIGKILL Layer 3) so a hung or spinning cleanup hook can never stall
// scale-to-zero or drain.
static const uint64_t kBindingShutdownTimeoutMs = 1000;
static const uint64_t kBindingShutdownTimeoutNs = kBindingShutdownTimeoutMs * 1000000ull;

static const uint64_t kSynthCdpCallIdMin = workerlet::BindingCallIdAllocator::kSynthMin;

struct BindingCallScope {
    std::string binding_id;
    uint64_t request_id;
    uint64_t call_id;
    uint32_t refs;
    bool retired;
    bool cancelled;
    bool has_user_timing;
    void (*on_final_release)(const std::string& binding_id, uint64_t call_id, void* opaque);
    void* release_opaque;

    BindingCallScope(const std::string& bid, uint64_t rid, uint64_t cid,
                     void (*final_cb)(const std::string&, uint64_t, void*) = NULL,
                     void* opaque = NULL)
        : binding_id(bid), request_id(rid), call_id(cid), refs(1), retired(false), cancelled(false),
          has_user_timing(false), on_final_release(final_cb), release_opaque(opaque) {}
};

inline BindingCallScope* retain_binding_call_scope(BindingCallScope* scope) {
    if (scope) {
        ++scope->refs;
    }
    return scope;
}

inline void release_binding_call_scope(BindingCallScope* scope) {
    if (scope && --scope->refs == 0) {
        if (scope->has_user_timing && scope->on_final_release != NULL) {
            scope->has_user_timing = false;
            scope->on_final_release(scope->binding_id, scope->call_id, scope->release_opaque);
        }
        delete scope;
    }
}

// §7.7 + single-worker-cdp.md §7.4.6: restores the binding dispatch window and
// per-call isolation scope on scope exit so native gates and async hooks always
// observe a well-defined binding and call identity.
struct BindingWindowGuard {
    std::string& id_slot;
    uint64_t& request_slot;
    BindingCallScope** scope_slot;
    const std::string previous_id;
    const uint64_t previous_request;
    BindingCallScope* previous_scope;

    BindingWindowGuard(std::string& id_slot, uint64_t& request_slot, const std::string& id,
                       uint64_t request_id)
        : id_slot(id_slot), request_slot(request_slot), scope_slot(NULL), previous_id(id_slot),
          previous_request(request_slot), previous_scope(NULL) {
        id_slot = id;
        request_slot = request_id;
    }

    BindingWindowGuard(std::string& id_slot, uint64_t& request_slot, BindingCallScope*& call_slot,
                       const std::string& id, uint64_t request_id, BindingCallScope* next_scope)
        : id_slot(id_slot), request_slot(request_slot), scope_slot(&call_slot),
          previous_id(id_slot), previous_request(request_slot), previous_scope(call_slot) {
        id_slot = id;
        request_slot = request_id;
        call_slot = retain_binding_call_scope(next_scope);
    }

    ~BindingWindowGuard() {
        id_slot = previous_id;
        request_slot = previous_request;
        if (scope_slot != NULL) {
            release_binding_call_scope(*scope_slot);
            *scope_slot = previous_scope;
        }
    }
};

struct BindingAsyncContext {
    std::string binding_id;
    uint64_t request_id = 0;
    uint64_t disposal_deadline_ns = 0;
    bool disposal_interrupted = false;
    BindingCallScope* call_scope = NULL;

    ~BindingAsyncContext() { release_binding_call_scope(call_scope); }
};

// Binding RPC v2 (M4B/M4C): tamper-proof JS helpers captured once during
// bootstrap via one-shot core.workerletInstallBindingBridge and deleted from
// core before untrusted code runs.
struct BindingJsBridge {
    JSValue is_readable_stream = JS_UNDEFINED;
    JSValue is_writable_stream = JS_UNDEFINED;
    JSValue check_readable_transferable = JS_UNDEFINED;
    JSValue check_writable_transferable = JS_UNDEFINED;
    JSValue extract_bytes = JS_UNDEFINED;
    JSValue attach_readable_source = JS_UNDEFINED;
    JSValue create_readable_proxy = JS_UNDEFINED;
    JSValue attach_writable_source = JS_UNDEFINED;
    JSValue create_writable_proxy = JS_UNDEFINED;
    JSValue is_request = JS_UNDEFINED;
    JSValue is_response = JS_UNDEFINED;
    JSValue inspect_request = JS_UNDEFINED;
    JSValue create_proxy_request = JS_UNDEFINED;
    JSValue inspect_response = JS_UNDEFINED;
    JSValue create_proxy_response = JS_UNDEFINED;
    JSValue prepare_http_body_consume_plan = JS_UNDEFINED;
    JSValue apply_http_body_consume_plan = JS_UNDEFINED;
    JSValue create_proxy_abort_controller = JS_UNDEFINED;
    JSValue rpc_target_ctor = JS_UNDEFINED;
    JSValue is_rpc_target = JS_UNDEFINED;
    JSValue get_rpc_target_lease_ms = JS_UNDEFINED;
    JSValue dispose_rpc_target = JS_UNDEFINED;
    JSValue dispose_late_value = JS_UNDEFINED;
};

// §5.1: one QuickJS runtime/context per Binding, created only when bindings
// exist. Each attaches to the User runtime's loop (shared_loop) and is pumped
// by it; heaps, globals, module loaders and job queues stay separate between
// Bindings and from the User runtime.
struct BindingRuntimeMethodTable {
    BindingRuntimeMethodTable()
        : policy(NULL), runtime(NULL), ctx(NULL), factory_object(JS_UNDEFINED),
          promise_ctor(JS_UNDEFINED), promise_resolve(JS_UNDEFINED), promise_then(JS_UNDEFINED),
          abort_controller_ctor(JS_UNDEFINED), abort(JS_UNDEFINED),
          abort_signal_getter(JS_UNDEFINED), rpc_target_proto(JS_UNDEFINED),
          clear_user_timing_scope(JS_UNDEFINED), unscoped_has_user_timing(false) {}

    std::string id;
    const workerlet::BindingPolicy* policy;
    TJSRuntime* runtime;    // owned; freed before the User runtime
    JSContext* ctx;         // owned by runtime
    JSValue factory_object; // referenced in ctx
    // Captured before any Binding package evaluates so RPC control flow stays
    // independent of mutations to this Binding's global object.
    JSValue promise_ctor;
    JSValue promise_resolve;
    JSValue promise_then;
    JSValue abort_controller_ctor;
    JSValue abort;
    JSValue abort_signal_getter;
    JSValue rpc_target_proto;
    JSValue clear_user_timing_scope;
    bool unscoped_has_user_timing;
    workerlet::BindingRpcIntrinsics intrinsics;
    BindingJsBridge js_bridge;
    std::vector<std::string> method_names;   // Runtime-neutral bytes
    std::vector<JSValue> shutdown_callbacks; // owned in ctx; LIFO on graceful shutdown
};

// Binding RPC v2 (M4A): pending call record owned by pending_binding_calls_
// while BindingScheduler owns fair round-robin dispatch/result/control queues
// and BindingRpcLedger owns 3-tier quota accounting.
enum class BindingCallState {
    kQueued,
    kDispatched,
    kSettled,
    kCanceling,
};

struct PendingBindingCall {
    PendingBindingCall()
        : table_index(0), handle_id(0), input_accounted_bytes(0), input_frame_reserved(false),
          request_id(0), owner_generation(0), deadline_ns(0), has_custom_timeout(false),
          user_resolve(JS_UNDEFINED), user_reject(JS_UNDEFINED), user_signal(JS_UNDEFINED),
          user_abort_listener(JS_UNDEFINED), abort_controller(JS_UNDEFINED),
          binding_result(JS_UNDEFINED), has_binding_error(false), state(BindingCallState::kQueued),
          owner_scope(NULL), call_scope(NULL), step_into_binding(false) {}

    std::string binding_id;
    size_t table_index;
    uint64_t handle_id; // 0 = Binding facade call; >0 = RpcTarget handle method call
    std::string method;
    workerlet::NeutralValue input;
    size_t input_accounted_bytes;
    bool input_frame_reserved;
    uint64_t request_id;
    uint64_t owner_generation;
    uint64_t deadline_ns;
    bool has_custom_timeout;
    JSValue user_resolve;        // user ctx
    JSValue user_reject;         // user ctx
    JSValue user_signal;         // user ctx (optional caller AbortSignal)
    JSValue user_abort_listener; // user ctx (detachable once-listener)
    JSValue abort_controller;    // binding ctx
    JSValue binding_result;      // binding ctx (fulfillment value)
    workerlet::RemoteErrorInfo binding_error;
    bool has_binding_error;
    workerlet::BindingAbortReason cancel_reason;
    BindingCallState state;
    workerlet::PromiseCreationScope* owner_scope;
    BindingCallScope* call_scope;
    bool step_into_binding;
};

struct StagedByteBlock {
    std::shared_ptr<const std::vector<std::uint8_t>> data;
    std::size_t offset = 0;
};

struct StagedStreamChunk {
    bool is_bytes = false;
    std::deque<StagedByteBlock> blocks;
    workerlet::NeutralValue value;
    std::size_t accounted_bytes = 0;
    std::size_t staged_frames_remaining = 0;
};

struct PendingStreamWrite {
    JSValue resolve = JS_UNDEFINED;
    JSValue reject = JS_UNDEFINED;
    StagedStreamChunk staged;
};

struct PendingStreamRead {
    bool active = false;
    StagedStreamChunk staged;
};

struct ActiveBindingStream {
    // Producer-side JS handles (live in producer_ctx)
    JSValue readable_source = JS_UNDEFINED;     // { pull, cancel }
    JSValue writable_proxy_ctrl = JS_UNDEFINED; // { stream, error }
    JSValue on_chunk_cb = JS_UNDEFINED;
    JSValue on_end_cb = JS_UNDEFINED;
    JSValue on_error_cb = JS_UNDEFINED;
    PendingStreamRead staged_read;
    std::deque<PendingStreamWrite> pending_writes;
    bool close_waiting = false;
    JSValue close_resolve = JS_UNDEFINED;
    JSValue close_reject = JS_UNDEFINED;

    // Consumer-side JS handles (live in consumer_ctx)
    JSValue readable_proxy_ctrl = JS_UNDEFINED; // { enqueue, close, error }
    JSValue pull_resolve = JS_UNDEFINED;
    JSValue pull_reject = JS_UNDEFINED;
    JSValue writable_sink = JS_UNDEFINED; // { write, close, abort }
    bool sink_write_inflight = false;
    bool sink_close_inflight = false;
    std::size_t last_sink_write_bytes = 0;
    JSValue on_write_done_cb = JS_UNDEFINED;
    JSValue on_write_err_cb = JS_UNDEFINED;
    JSValue on_close_done_cb = JS_UNDEFINED;
    JSValue on_close_err_cb = JS_UNDEFINED;
};

enum class StagedAdmitStatus {
    kBlocked,
    kCompleted,
    kError,
};

struct ActiveBindingSignalBridge {
    uint64_t bridge_id = 0;
    uint64_t owner_request_id = 0;
    uint64_t owner_generation = 0;
    std::string owner_binding_id;
    size_t table_index = 0;
    workerlet::BindingStreamSide source_side = workerlet::BindingStreamSide::kUser;
    JSValue source_signal = JS_UNDEFINED;
    JSValue source_listener = JS_UNDEFINED;
    JSValue target_controller = JS_UNDEFINED; // { signal, abort }
    bool aborted = false;
    bool abort_pending = false;
    workerlet::BindingAbortReason reason;
};

struct BindingHandleStubOpaque {
    WorkerRuntime* worker = NULL;
    uint64_t handle_id = 0;
    uint64_t owner_request_id = 0;
    size_t table_index = 0;
};

struct ActiveBindingHandle {
    uint64_t handle_id = 0;
    uint64_t owner_request_id = 0;
    std::string owner_binding_id;
    size_t table_index = 0;
    JSValue target_obj = JS_UNDEFINED;         // owned in binding_ctx
    std::map<std::string, JSValue> method_fns; // F7: snapshotted validated methods (binding_ctx)
};

struct BindingCloneContext {
    BindingCloneContext() = default;
    BindingCloneContext(const BindingCloneContext&) = delete;
    BindingCloneContext& operator=(const BindingCloneContext&) = delete;

    WorkerRuntime* self = NULL;
    uint64_t request_id = 0;
    uint64_t owner_generation = 0;
    std::string binding_id;
    size_t table_index = 0;
    workerlet::BindingStreamSide side = workerlet::BindingStreamSide::kUser;
    bool reserve_ledger_bytes = false;
    size_t reserved_bytes = 0;
    workerlet::BindingHttpConsumeBatch consume_batch;
    std::vector<uint64_t> opened_streams;
    std::vector<uint64_t> opened_signals;
    std::vector<uint64_t> opened_handles;
};

inline JSValue make_binding_resolved_undefined_promise(JSContext* ctx) {
    JSValue resolving[2];
    JSValue promise = JS_NewPromiseCapability(ctx, resolving);
    if (JS_IsException(promise)) {
        return promise;
    }
    JSValue undef = JS_UNDEFINED;
    JSValue ignored = JS_Call(ctx, resolving[0], JS_UNDEFINED, 1, &undef);
    JS_FreeValue(ctx, ignored);
    JS_FreeValue(ctx, resolving[0]);
    JS_FreeValue(ctx, resolving[1]);
    return promise;
}

inline JSValue make_binding_rejected_promise(JSContext* ctx, JSValue error) {
    return workerlet::qjs::js_make_rejected_promise(ctx, error);
}

struct TopLevelEvalFlagGuard {
    bool* flag_slot;
    explicit TopLevelEvalFlagGuard(bool* slot) : flag_slot(slot) {
        if (flag_slot != NULL) {
            *flag_slot = true;
        }
    }
    ~TopLevelEvalFlagGuard() {
        if (flag_slot != NULL) {
            *flag_slot = false;
        }
    }
    TopLevelEvalFlagGuard(const TopLevelEvalFlagGuard&) = delete;
    TopLevelEvalFlagGuard& operator=(const TopLevelEvalFlagGuard&) = delete;
};

} // namespace worker
} // namespace workerlet

#endif // WORKERLET_WORKER_BINDING_RPC_INTERNAL_H
