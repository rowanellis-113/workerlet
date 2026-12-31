#ifndef WORKERLET_WORKER_NODE_COMPAT_H
#define WORKERLET_WORKER_NODE_COMPAT_H

#if defined(_WIN32) && !defined(NOMINMAX)
#define NOMINMAX
#endif

#include "worker/node_crypto.h"

#include <quickjs.h>
#include <uv.h>

#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace workerlet {
struct RequestToken;
namespace worker {

class WorkerRuntime;

// Holds per-WorkerRuntime state for v0.7.0 nodejs_compat and
// service_worker_syntax (User Runtime ONLY; never instantiated for pure-Web
// workers or Trusted Binding Runtimes).
class WorkerNodeCompatState {
  public:
    struct HolderAnchor {
        WorkerNodeCompatState* state = nullptr;
    };

    explicit WorkerNodeCompatState(WorkerRuntime* worker);
    ~WorkerNodeCompatState();

    WorkerNodeCompatState(const WorkerNodeCompatState&) = delete;
    WorkerNodeCompatState& operator=(const WorkerNodeCompatState&) = delete;

    // Initializes nodejs_compat startup globals (Buffer, process, global,
    // setImmediate/clearImmediate) and private primordial/native bridge.
    bool init_nodejs_compat(JSContext* ctx, uv_loop_t* loop, std::string* error);

    // Initializes service_worker_syntax (FetchEvent, addEventListener('fetch'),
    // removeEventListener('fetch'), non-enumerable read-only global Binding facades).
    bool init_service_worker_syntax(JSContext* ctx, std::string* error);

    // Loads or retrieves a canonical "node:<name>" ES module via lazy .rodata
    // bytecode slices.
    JSModuleDef* load_esm_module(JSContext* ctx, const char* canonical_name);

    // Returns the cached JS module exports object for a supported built-in
    // (canonical or bare name), or JS_UNDEFINED if unsupported/unknown.
    JSValue get_builtin_module_object(JSContext* ctx, const char* specifier);

    // True when at least one 'fetch' listener was registered via addEventListener.
    bool has_fetch_listeners() const;

    // Returns a callable function adapting incoming (request) -> Promise<Response>
    // through the strict FetchEvent state machine (V070-DELTA-P2-2).
    JSValue get_service_worker_fetch_adapter(JSContext* ctx);

    // Releases per-request COW process.env overlay when a RequestToken dies.
    void clear_request_env(uint64_t token_generation);

    // Marks async KDF quota state as shutting down and frees all retained JSValues.
    void shutdown(JSContext* ctx);

    WorkerRuntime* worker() const { return worker_; }
    const std::shared_ptr<NodeCryptoQuotaState>& crypto_quota() const { return crypto_quota_; }
    JSValue get_dom_exception_ctor(JSContext* ctx) const;

    // Internal helpers invoked by C callbacks.
    JSValue env_get(JSContext* ctx, const std::string& key);
    bool env_set(JSContext* ctx, const std::string& key, const std::string& value);
    bool env_has(const std::string& key);
    bool env_delete(JSContext* ctx, const std::string& key);
    JSValue env_keys(JSContext* ctx);
    double get_compat_override(int slot, double fallback) const;
    void set_compat_override(int slot, double value);
    JSValue get_request_bag(JSContext* ctx, bool create);

    // Pure-POD job metadata (PR32-R2-P0-3: zero JSValue refcounts so GC cycles
    // and JS_FreeRuntime teardown never leak or SIGABRT).
    struct QueuedJobMeta {
        bool is_promise = false;
        bool emit_callbacks = false;
        uint32_t async_id = 0;
    };
    struct PromiseJobEnvelope {
        RequestToken* token = nullptr;
        QueuedJobMeta meta;
    };

    // HOOK-ISO-01: per-RequestToken JS_SetPromiseHook bridge.
    bool has_active_promise_hooks() const { return total_active_promise_hooks_ > 0; }
    bool set_promise_hook_handler(JSContext* ctx, JSValueConst fn);
    bool acquire_promise_hook(JSContext* ctx);
    void release_promise_hook(JSContext* ctx);
    void set_non_promise_job_enqueue(bool v) { in_non_promise_job_enqueue_ = v; }
    void set_suppress_promise_hooks(bool v) { suppress_promise_hooks_ = v; }
    PromiseJobEnvelope* capture_promise_job_envelope(JSContext* ctx, RequestToken* tok);
    void release_promise_job_envelope(PromiseJobEnvelope* env);
    bool has_pending_tagged_job(JSRuntime* rt, const RequestToken* token) const;
    void on_job_enter(JSContext* ctx, PromiseJobEnvelope* env);
    void on_job_leave(JSContext* ctx);
    static void on_promise_hook(JSContext* ctx, JSPromiseHookType type, JSValueConst promise,
                                JSValueConst parent_promise, void* opaque);

    JSValue populate_c_module_exports(JSContext* ctx, JSModuleDef* m);

    JSValue dispatch_service_worker_fetch(JSContext* ctx, JSValueConst request,
                                          JSValueConst existing_exec_ctx);

  private:
    bool ensure_slice_loaded(JSContext* ctx, const std::string& canonical_name);
    JSValue eval_bytecode_slice_export(JSContext* ctx, const uint8_t* bytes, uint32_t size,
                                       const char* export_name);

    WorkerRuntime* worker_;
    JSContext* ctx_ = nullptr;
    std::shared_ptr<NodeCryptoQuotaState> crypto_quota_;
    std::shared_ptr<HolderAnchor> holder_anchor_;

    // Private JS state (never exposed on globalThis — PROTO-ISO-01).
    JSValue native_bridge_ = JS_UNDEFINED;
    JSValue globals_state_ = JS_UNDEFINED;
    JSValue primordials_ = JS_UNDEFINED;
    JSValue dom_exception_ctor_ = JS_UNDEFINED;

    enum SliceId : size_t {
        kSlicePath = 0,
        kSliceUtil,
        kSliceObservables,
        kSliceEvents,
        kSliceUrl,
        kSliceAssertDecoder,
        kSlicePerfHooks,
        kSliceMisc,
        kSliceCrypto,
        kSliceZlib,
        kSliceStream,
        kSliceCount,
    };
    bool slice_loaded_[kSliceCount] = {};
    bool slice_loading_[kSliceCount] = {};

    // Canonical "node:<name>" -> module exports JSValue (owned).
    std::unordered_map<std::string, JSValue> module_cache_;

    struct EnvCowEntry {
        bool present = false;
        std::string value;
    };

    struct EnvCowOverlay {
        std::map<std::string, EnvCowEntry> entries;
        size_t bytes = 0;
    };

    // ENV-ISO-01: per-RequestToken generation COW overlay (present=false = deleted).
    std::unordered_map<uint64_t, EnvCowOverlay> env_cow_by_generation_;

    // Per-RequestToken mutable compat defaults:
    // 0: buffer.INSPECT_MAX_BYTES
    // 1: stream defaultHighWaterMark (non-objectMode)
    // 2: stream defaultHighWaterMark (objectMode)
    // 3: EventEmitter.defaultMaxListeners
    // 4: EventEmitter.captureRejections (0 or 1)
    static constexpr int kCompatOverrideSlots = 5;
    struct CompatOverrides {
        bool has[kCompatOverrideSlots] = {false, false, false, false, false};
        double values[kCompatOverrideSlots] = {0.0, 0.0, 0.0, 0.0, 0.0};
    };
    CompatOverrides compat_defaults_;
    std::unordered_map<uint64_t, CompatOverrides> compat_overrides_by_generation_;
    bool reading_canonical_defaults_ = false;

    // Per-RequestToken null-prototype JS bag (used by process event listeners so
    // retired request generations are reclaimed O(1) in clear_request_env).
    JSValue top_level_js_bag_ = JS_UNDEFINED;
    std::unordered_map<uint64_t, JSValue> request_js_bag_by_generation_;

    // HOOK-ISO-01: per-RequestToken JS_SetPromiseHook state.
    JSValue promise_hook_js_cb_ = JS_UNDEFINED;
    std::unordered_map<uint64_t, uint32_t> active_promise_hooks_by_generation_;
    uint32_t total_active_promise_hooks_ = 0;
    bool in_promise_hook_dispatch_ = false;
    bool in_non_promise_job_enqueue_ = false;
    bool suppress_promise_hooks_ = false;
    struct PerGenHookTracker {
        uint32_t last_init_async_id = 0;
        uintptr_t last_init_promise_ptr = 0;
        bool last_init_had_parent = false;
        uint32_t last_resolve_async_id = 0;
        uintptr_t last_resolve_promise_ptr = 0;
        bool last_hook_was_init = false;
    };
    std::unordered_map<uint64_t, PerGenHookTracker> hook_tracker_by_gen_;
    std::unordered_map<const RequestToken*, std::vector<PromiseJobEnvelope*>>
        live_envelopes_by_token_;
    struct ActiveJobFrame {
        bool is_promise = false;
        bool emit_callbacks = false;
        bool before_emitted = false;
        bool native_saw_before = false;
        uint32_t async_id = 0;
    };
    std::vector<ActiveJobFrame> active_job_stack_;

    // Service Worker syntax state (V070-DELTA-P2-2, backed by real Event/EventTarget).
    JSValue sw_fetch_adapter_ = JS_UNDEFINED;
    JSValue sw_has_listeners_fn_ = JS_UNDEFINED;
    JSValue sw_dispatch_fn_ = JS_UNDEFINED;
};

} // namespace worker
} // namespace workerlet

#endif // WORKERLET_WORKER_NODE_COMPAT_H
