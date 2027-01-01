#include "worker/worker_runtime_internal.h"
#include "build_identity.h"
#include "worker/lazy_global.h"
#include "worker/node_crypto.h"

namespace workerlet {
namespace worker {

WorkerRuntime* WorkerRuntime::g_worker = NULL;

WorkerRuntime::WorkerRuntime(int fd, int network_namespace_fd, int64_t borrowed_source_handle,
                             uint64_t borrowed_source_size, int64_t tls_ca_handle,
                             const WorkerCoreIo* io)
    : binding_streams_(&binding_ledger_), binding_handles_(&binding_ledger_), fd_(fd),
      network_namespace_fd_(network_namespace_fd), io_(io), runtime_(NULL), ctx_(NULL),
      poll_started_(false), deadline_timer_initialized_(false), deadline_timer_started_(false),
      poll_events_(0), pump_in_progress_(false), diag_samples_(0), flush_syscall_samples_(0),
      flush_syscall_total_(0), bridge_calls_(0), bridge_us_(0), diag_enabled_(false),
      current_phase_(WorkerPhase::kIdle), phase_counts_(), phase_samples_(0), shutting_down_(false),
      bundle_is_trusted_bytecode_(false), bundle_name_("workerlet:app/main"),
      bootstrapping_binding_runtime_(false), application_handler_(JS_UNDEFINED),
      application_handler_this_(JS_UNDEFINED), begin_request_(JS_UNDEFINED),
      request_chunk_(JS_UNDEFINED), request_end_(JS_UNDEFINED), cancel_request_(JS_UNDEFINED),
      handle_slow_result_(JS_UNDEFINED), fail_fast_request_(JS_UNDEFINED),
      settle_js_request_(JS_UNDEFINED), intrinsic_promise_then_(JS_UNDEFINED),
      intrinsic_promise_resolve_(JS_UNDEFINED), intrinsic_promise_ctor_(JS_UNDEFINED),
      intrinsic_promise_proto_(JS_UNDEFINED), intrinsic_promise_species_getter_(JS_UNDEFINED),
      intrinsic_function_proto_(JS_UNDEFINED), intrinsic_func_has_instance_(JS_UNDEFINED),
      attach_stream_reader_(JS_UNDEFINED), is_fetch_channel_stream_(JS_UNDEFINED),
      fetch_channel_stream_state_(JS_UNDEFINED), fetch_channel_stream_flag_(nullptr),
      native_stream_get_reader_(JS_UNDEFINED), native_stream_read_(JS_UNDEFINED),
      readable_stream_proto_(JS_UNDEFINED), wrapped_stream_get_reader_(JS_UNDEFINED),
      default_reader_proto_(JS_UNDEFINED), wrapped_reader_read_(JS_UNDEFINED),
      close_event_sources_(JS_UNDEFINED), clear_user_timing_scope_(JS_UNDEFINED),
      node_bootstrap_bridge_(JS_UNDEFINED), atom_then_(JS_ATOM_NULL),
      atom_constructor_(JS_ATOM_NULL), atom_symbol_species_(JS_ATOM_NULL),
      atom_symbol_has_instance_(JS_ATOM_NULL), atom_done_(JS_ATOM_NULL), atom_value_(JS_ATOM_NULL),
      atom_read_(JS_ATOM_NULL), atom_get_reader_(JS_ATOM_NULL), atom_cancelled_(JS_ATOM_NULL),
      atom_response_reader_(JS_ATOM_NULL), stream_pump_class_id_(0), execution_context_class_id_(0),
      execution_context_proto_(JS_UNDEFINED), execution_context_ctor_(JS_UNDEFINED),
      module_worker_env_(JS_UNDEFINED), microtask_error_reporter_(JS_UNDEFINED),
      next_token_generation_(1), current_token_(NULL), poisoned_(false), poison_reason_(NULL),
      poison_started_ns_(0), poison_deadline_ns_(0), poison_triggers_(0),
      poison_exit_started_(false), reclaim_pending_(false), gc_skipped_since_settle_(false),
      pending_memory_metrics_(0), retained_refs_(0), interrupted_request_id_(0), inspector_(this),
      borrowed_source_handle_(borrowed_source_handle), borrowed_source_size_(borrowed_source_size),
      tls_ca_handle_(tls_ca_handle),
#if defined(__APPLE__)
      darwin_mem_check_ticks_(0),
#endif
      ro_source_base_(nullptr), ro_source_len_(0) {
    std::memset(&poll_, 0, sizeof(poll_));
    std::memset(&deadline_timer_, 0, sizeof(deadline_timer_));
    std::memset(&binding_shutdown_timer_, 0, sizeof(binding_shutdown_timer_));
    responses_.reserve(128);
    head_frame_scratch_.payload.reserve(512);
    incoming_frame_scratch_.payload.reserve(1024);
    request_header_views_scratch_.reserve(32);
    token_registry_.reserve(128);
    http_tokens_by_request_id_.reserve(128);
}

WorkerRuntime::~WorkerRuntime() {
    destroying_runtimes_ = true;
    if (ctx_) {
        clear_connections();
        for (ResponseMap::iterator it = responses_.begin(); it != responses_.end(); ++it) {
            reject_pending(it->second, "worker shutting down");
        }
        free_bridge_functions();
    }
    // §7.6: free every pending binding call, stream, and handle before runtimes go.
    teardown_all_binding_handles(false);
    teardown_all_binding_streams();
    for (std::map<uint64_t, PendingBindingCall>::iterator it = pending_binding_calls_.begin();
         it != pending_binding_calls_.end(); ++it) {
        self_finish_binding_call(it->second);
    }
    pending_binding_calls_.clear();
    binding_ledger_.clear();
    inspector_.teardown_sessions();
    binding_scheduler_.detach();
    binding_scheduler_.clear_queues();
    // §7.5: free every Binding Runtime before the User runtime, so its
    // handles close on the shared loop while the User runtime still
    // owns the loop. Runtimes are freed in reverse creation order.
    for (size_t index = binding_tables_.size(); index > 0; --index) {
        release_binding_table(&binding_tables_[index - 1]);
    }
    binding_tables_.clear();
    release_binding_call_scope(current_binding_call_scope_);
    current_binding_call_scope_ = NULL;
    if (ctx_) {
        JS_FreeValue(ctx_, binding_init_stats_fn_);
        binding_init_stats_fn_ = JS_UNDEFINED;
        free_binding_js_bridge(ctx_, &user_binding_bridge_);
        workerlet::free_binding_rpc_intrinsics(ctx_, &user_binding_intrinsics_);
    }
    if (runtime_) {
        // §7.5: close workerlet-owned loop handles before the txiki
        // runtime frees the loop. TJS_Run can return through paths
        // that never called shutdown() — a job exception stops the
        // runtime from tjs__drain_microtasks (upstream fatal
        // behavior), and the poisoned worker's rejection jobs throw
        // "worker poisoned" from native entry points. TJS_FreeRuntime
        // then finds poll_/deadline_timer_ still open, uv_loop_close
        // fails on the non-internal handles, and debug builds abort
        // on the assertion. shutdown() is idempotent, so the normal
        // exit paths (EOF/poison drain) are unaffected.
        shutdown();
        for (ResponseMap::iterator it = responses_.begin(); it != responses_.end(); ++it) {
            if (it->second.fast_request_signal != nullptr) {
                it->second.fast_request_signal->mark_settled();
                it->second.fast_request_signal = nullptr;
            }
        }
        TJS_FreeRuntime(runtime_);
        // NC-P0-2: release WorkerNodeCompatState only AFTER TJS_FreeRuntime has
        // drained all uv_work_t async KDF callbacks and finalized JS closures.
        node_compat_.reset();
        // §7.5: a poison exit can leave registry tokens behind — refs
        // held by parked JS continuations are never released, because
        // the job machinery does not fire release hooks for values
        // freed by the runtime teardown. The JS side is gone by now;
        // free the survivors. A token released during teardown has
        // already removed itself from the registry.
        http_tokens_by_request_id_.clear();
        for (auto it = token_registry_.begin(); it != token_registry_.end(); ++it) {
            RequestToken* token = it->second;
            token->registered = false;
            delete token;
        }
        token_registry_.clear();
        active_connection_tokens_ = 0;
        while (retired_connection_tokens_) {
            RequestToken* token = retired_connection_tokens_;
            retired_connection_tokens_ = token->retired_next;
            delete token;
        }
    }
    token_pool_.clear();
    workerlet::clear_binding_descriptors(&bindings_);
    startup_state_.clear_sensitive_and_release();
    release_borrowed_source();
    close_tls_ca_handle();
    if (fd_ >= 0) {
        close(fd_);
    }
    if (g_worker == this) {
        g_worker = NULL;
    }
}

int WorkerRuntime::run() {
    if (!read_startup(false)) {
        return 1;
    }
    // §4.3 startup order: every LOAD_BINDING and the App bundle are
    // received (as bounded bytes, no JavaScript) before the sandbox
    // installs, so Binding sandbox profiles can widen the worker's
    // kernel-level union.
    if (!read_startup(true)) {
        return 1;
    }
    // §7.2: zero LOAD_BINDING keeps the exact single-runtime path — an
    // empty list allocates nothing beyond the vector itself. Move
    // descriptors directly so plaintext secret buffers are never copied.
    bindings_ = startup_state_.take_bindings();
    std::string inspector_startup_error;
    if (!inspector_.configure_startup(config_.host_capabilities, startup_state_.inspector_config(),
                                      bundle_is_trusted_bytecode_, &inspector_startup_error)) {
        send_error(0, inspector_startup_error);
        flush_blocking();
        return 1;
    }
    uint32_t sandbox_features = 0;
    uint32_t sandbox_landlock_abi = 0;
    uint32_t sandbox_seccomp_mode = 0;
    std::string sandbox_namespace_identity;
    std::string policy_sandbox_error;
    if (!configure_startup_policies_and_sandbox(&sandbox_features, &sandbox_landlock_abi,
                                                &sandbox_seccomp_mode, &sandbox_namespace_identity,
                                                &policy_sandbox_error)) {
        send_error(0, policy_sandbox_error);
        flush_blocking();
        return 1;
    }

    TJSRunOptions options;
    TJS_DefaultOptions(&options);
    options.mem_limit = static_cast<int>(
        std::min(config_.js_heap_limit, static_cast<uint64_t>(std::numeric_limits<int>::max())));
    options.stack_size = config_.js_stack_size;
    options.skip_run_main = true;
    options.bootstrap = bootstrap;
    options.bootstrap_opaque = this;

    g_worker = this;
    const char* diag_env = std::getenv("WORKERLET_PERF_DIAG");
    diag_enabled_ = diag_env != NULL && std::strcmp(diag_env, "1") == 0;
    runtime_ = TJS_NewRuntimeOptions(&options);
    if (!runtime_ || !ctx_) {
        send_error(0, "worker runtime initialization failed after sandbox installation");
        flush_blocking();
        return 1;
    }
    JS_SetInterruptHandler(JS_GetRuntime(ctx_), interrupt_handler, this);
    JSJobContextHooks job_hooks;
    job_hooks.capture = promise_job_capture_hook;
    job_hooks.enter = promise_job_enter_hook;
    job_hooks.leave = promise_job_leave_hook;
    job_hooks.release = job_release_hook;
    JS_SetJobContextHooks(JS_GetRuntime(ctx_), &job_hooks, this);
    JS_SetJobContextCanRunHook(JS_GetRuntime(ctx_), connection_job_can_run, this);
    JSPromiseContextHooks promise_hooks;
    promise_hooks.capture = promise_scope_capture;
    promise_hooks.enter = promise_scope_enter;
    promise_hooks.leave = job_leave_hook;
    promise_hooks.release = promise_scope_release;
    promise_hooks.can_run = promise_scope_can_run;
    promise_hooks.same_context = promise_scope_matches;
    JS_SetPromiseContextHooks(JS_GetRuntime(ctx_), &promise_hooks, this);
    JS_SetJobHardUnwindHook(JS_GetRuntime(ctx_), user_job_hard_unwind_hook, this);
    // §7.2: the same four hooks drive the txiki-layer async context so
    // native resources (timers, httpclient, webcrypto ops) capture the
    // owning token across libuv callbacks and re-enter it when their
    // callbacks fire.
    TJSAsyncContextHooks async_ctx_hooks;
    async_ctx_hooks.capture = async_job_capture_hook;
    async_ctx_hooks.enter = job_enter_hook;
    async_ctx_hooks.leave = job_leave_hook;
    async_ctx_hooks.release = async_job_release_hook;
    tjs_set_async_context_hooks(ctx_, &async_ctx_hooks, this);
    TJSAsyncContextControlHooks context_control;
    std::memset(&context_control, 0, sizeof(context_control));
    context_control.can_run = connection_job_can_run;
    context_control.timer_allowed = connection_timer_allowed;
    context_control.checkpoint = connection_checkpoint;
    context_control.top_level_timer_denied = user_top_level_timer_denied;
    tjs_set_async_context_control_hooks(ctx_, &context_control, this);
    tjs_set_timer_exception_hook(ctx_, scoped_timer_exception, this);
    tjs_set_hard_unwind_hook(ctx_, user_call_handler_hard_unwind_hook, this);
    std::string bridge_error;
    if (!load_bridge_functions(&bridge_error)) {
        send_error(0, bridge_error);
        flush_blocking();
        return 1;
    }
    seal_module_loader();
    // §7.5: create the Binding Runtime(s) before inspector attachment so
    // --inspect-brk-binding can register Binding targets and pause on the
    // first Binding module statement before evaluating any user/Binding JS.
    std::string binding_runtime_error;
    if (!init_binding_runtimes(&binding_runtime_error)) {
        send_error(0, std::string("binding runtime setup failed: ") + binding_runtime_error);
        flush_blocking();
        return 1;
    }
#if defined(_WIN32)
    snapshot_win32_baseline_handles();
#endif
    if (inspector_.is_enabled()) {
        std::string inspector_error;
        if (!inspector_.setup_before_eval(&inspector_error)) {
            send_error(0, inspector_error);
            flush_blocking();
            return 1;
        }
        if (!inspector_.run_startup_barrier(&inspector_error)) {
            if (!inspector_.is_shutdown_prepared() && !shutting_down_ && !inspector_error.empty()) {
                send_error(0, inspector_error);
                flush_blocking();
            }
            return inspector_.is_shutdown_prepared() ? 0 : 1;
        }
    }
    if (!load_binding_packages(&binding_runtime_error)) {
        send_error(0, std::string("binding runtime setup failed: ") + binding_runtime_error);
        flush_blocking();
        return 1;
    }
    if (config_.module_worker_present) {
        std::string module_worker_error;
        if (!init_module_worker_runtime(&module_worker_error)) {
            send_error(0, std::string("module worker setup failed: ") + module_worker_error);
            flush_blocking();
            return 1;
        }
    }
    if (config_.nodejs_compat_enabled || config_.service_worker_syntax_enabled) {
        node_compat_.reset(new WorkerNodeCompatState(this));
        std::string compat_error;
        if (config_.nodejs_compat_enabled &&
            !node_compat_->init_nodejs_compat(ctx_, tjs_get_loop(ctx_), &compat_error)) {
            send_error(0, std::string("nodejs_compat setup failed: ") + compat_error);
            flush_blocking();
            return 1;
        }
        if (config_.service_worker_syntax_enabled) {
            if (!config_.module_worker_present) {
                send_error(0, "service_worker_syntax requires kCapModuleWorker tail lifecycle");
                flush_blocking();
                return 1;
            }
            if (!node_compat_->init_service_worker_syntax(ctx_, &compat_error)) {
                send_error(0, std::string("service_worker_syntax setup failed: ") + compat_error);
                flush_blocking();
                return 1;
            }
        }
    }

    const bool allow_eval = config_.capability_policy.engine_operation_allowed("eval");
    QJS_SetAllowDynamicCode(ctx_, allow_eval);
    if (QJS_GetAllowDynamicCode(ctx_) != allow_eval) {
        send_error(0, "worker could not apply the dynamic code policy");
        flush_blocking();
        return 1;
    }

    std::string load_error;
    if (!load_application(&load_error)) {
        if (startup_hard_terminated_ && runtime_) {
            TJS_StopRuntimeMicrotasks(runtime_);
        }
        send_error(0, load_error);
        flush_blocking();
        return 1;
    }
    if (inspector_.is_shutdown_prepared() || shutting_down_) {
        flush_blocking();
        return 0;
    }
    // A lazy image borrows the IPC bytes through TJS_FreeRuntime.
    if (!bundle_is_trusted_bytecode_) {
        std::vector<uint8_t>().swap(bundle_);
    }

    // Binding RPC v2 (M4A): once both Binding packages and the App bundle
    // have finished module startup, cap per-turn microtasks on User and
    // Binding runtimes so neither runtime can starve its siblings. Zero-
    // Binding workers leave max_jobs_per_turn == 0 (unbounded baseline).
    if (!binding_tables_.empty()) {
        const size_t job_budget = binding_scheduler_.config().max_jobs_per_runtime_turn;
        TJS_SetMaxJobsPerTurn(runtime_, job_budget);
        for (size_t i = 0; i < binding_tables_.size(); ++i) {
            if (binding_tables_[i].runtime != NULL) {
                TJS_SetMaxJobsPerTurn(binding_tables_[i].runtime, job_budget);
            }
        }
    }

    // Reclaim any Property IC slabs allocated during one-shot bootstrap or
    // module initialization before READY so idle worker PSS stays minimal;
    // hot request handlers re-warm lazily after READY.
    JS_PurgePropertyIC(JS_GetRuntime(ctx_));
    for (size_t i = 0; i < binding_tables_.size(); ++i) {
        if (binding_tables_[i].ctx != NULL) {
            JS_PurgePropertyIC(JS_GetRuntime(binding_tables_[i].ctx));
        }
    }

    const std::string binding_profile_digest = workerlet::compute_binding_profile_digest(bindings_);
    workerlet::clear_binding_descriptors(&bindings_);
    startup_state_.clear_sensitive_and_release();

    set_nonblocking();
    if (uv_poll_init(TJS_GetLoop(runtime_), &poll_, fd_) != 0) {
        return 1;
    }
    poll_.data = this;
    poll_started_ = true;
    if (uv_timer_init(TJS_GetLoop(runtime_), &deadline_timer_) != 0) {
        return 1;
    }
    deadline_timer_.data = this;
    deadline_timer_initialized_ = true;
    if (diag_enabled_ || !is_timer_idle()) {
        ensure_deadline_timer_armed();
    }
    update_poll();
    if (top_level_has_user_timing_) {
        clear_user_timing_scope(0);
        top_level_has_user_timing_ = false;
    }
    flush_all_unscoped_binding_user_timing();
    // Reclaim transient bootstrap/module-load cycles, startup IPC parser
    // peak capacity (kLoadBundle / kLoadBindings), and allocator residue
    // strictly in order before advertising READY.
    JS_RunGC(JS_GetRuntime(ctx_));
    for (size_t i = 0; i < binding_tables_.size(); ++i) {
        if (binding_tables_[i].ctx != NULL) {
            JS_RunGC(JS_GetRuntime(binding_tables_[i].ctx));
        }
    }
    parser_.compact_after_startup();
    outbound_.compact_after_startup();
    apply_gc_threshold_floor();
#if defined(__linux__) && defined(__GLIBC__)
    malloc_trim(0);
#endif
    // The READY payload is the 71-byte compatibility ID from the single
    // generated identity source, so a host can compare the running
    // worker against the linked library and the bytecode compiler
    // without trusting either side. sandbox features stay in flags.
    // §4.3: workers with bindings append the sandbox proof; zero
    // binding workers keep the exact baseline payload.
    static_assert(sizeof(WORKERLET_BUILD_COMPATIBILITY_ID) - 1 == 71,
                  "compatibility ID must be sha256: plus 64 hex digits");
    std::vector<uint8_t> ready_payload(
        reinterpret_cast<const std::uint8_t*>(WORKERLET_BUILD_COMPATIBILITY_ID),
        reinterpret_cast<const std::uint8_t*>(WORKERLET_BUILD_COMPATIBILITY_ID) +
            sizeof(WORKERLET_BUILD_COMPATIBILITY_ID) - 1);
    // seccomp_mode/landlock_abi and the namespace identity are filled
    // by the Linux launcher (Binding §7.9); the digest is computed
    // from the canonical profile union either way.
    workerlet::append_ready_proof(&ready_payload, sandbox_features, sandbox_seccomp_mode,
                                  sandbox_landlock_abi, sandbox_namespace_identity,
                                  binding_profile_digest);
    // Channel adapters require the confirmation barrier. Optional
    // fetch metadata is usable only when the Host announces it too;
    // other connections retain ordinary HTTP transport.
    const uint32_t caps = compute_confirmed_capabilities();
    workerlet::protocol::append_u32(&ready_payload, caps);
    workerlet::protocol::append_u32(&ready_payload, 0);
    if (channels_) {
        workerlet::protocol::Frame ready;
        ready.type = workerlet::protocol::kReady;
        ready.flags = sandbox_features;
        ready.payload = ready_payload;
        if (!channels_->commit_local(ready).accepted)
            return 1;
    }
    send_payload(workerlet::protocol::kReady, 0, sandbox_features, ready_payload.data(),
                 ready_payload.size());
    ready_sent_ = true;
    flush_output();

    const int run_result = TJS_Run(runtime_);
    // §7.5: a clean exit — not poisoned and with no response state
    // left (a host EOF with inflight requests legitimately still
    // holds token refs) — must not retain a live continuation on any
    // token. The same discriminator as reclaim_settled_tokens: a
    // token awaiting its tick reclaim (terminal or response already
    // gone, refs == 1, nothing left to resume it) is fine; anything
    // with refs > 1 is a leak. The poison exit path reports its own
    // retained count on POISON EXIT.
    bool token_leak = false;
    if (!poisoned_ && responses_.empty() && connections_.empty() &&
        candidate_tail_groups_.empty() && published_tail_groups_.empty() &&
        pending_tail_terminals_.empty()) {
        // The last response can be followed immediately by Shutdown or
        // host EOF, before the deadline tick performs its scheduled GC.
        // Completed Promise cycles still own captured token references
        // until collected. Collect unreachable values before inspecting
        // those references; live timers/jobs remain reachable and must
        // still fail the unchanged leak check below. Do not run jobs or
        // advance the event loop after the shutdown boundary.
        if (ctx_ != NULL) {
            if (node_compat_) {
                // NC-P0-2: cancel queued async KDF work and release retained
                // RequestTokens / JSValues before GC and the clean-exit leak check.
                node_compat_->shutdown(ctx_);
            }
            tjs_cancel_unreffed_context_timers(ctx_, resource_matches_settled_http_token, this);
        }
        JS_RunGC(JS_GetRuntime(ctx_));
        for (auto it = token_registry_.begin(); it != token_registry_.end(); ++it) {
            const RequestToken* token = it->second;
            const bool response_gone = responses_.find(token->request_id) == responses_.end();
            const bool reclaimable = (token->terminal || response_gone) && token->refs == 1;
            if (!reclaimable) {
                token_leak = true;
            }
        }
        if (!token_leak) {
            // Every survivor now has only its registry reference. Drop
            // that final owner before reporting a successful exit.
            while (!token_registry_.empty()) {
                release_token(token_registry_.begin()->second);
            }
        }
    }
    if (token_leak) {
        std::fprintf(stderr, "TOKEN LEAK on clean exit: retained=%llu\n",
                     static_cast<unsigned long long>(retained_refs_));
        return 1;
    }
    // A poisoned realm or timed-out Binding onShutdown hook is an abnormal
    // Worker termination even when the event loop stopped without a JS exception.
    return (poisoned_ || binding_shutdown_timed_out_) ? 1 : run_result;
}

int WorkerRuntime::bootstrap(TJSRuntime* runtime, JSContext* ctx, void* opaque) {
    StartupGCWindow gc_window(ctx);
    WorkerRuntime* self = static_cast<WorkerRuntime*>(opaque);
    // Binding v1 §5.1: the Binding Runtime reuses the same bootstrap
    // bytecode for the profile global surface, but must never claim
    // the User runtime pointers or install the User request bridge.
    const bool binding_runtime = self->bootstrapping_binding_runtime_;
    if (!binding_runtime) {
        self->runtime_ = runtime;
        self->ctx_ = ctx;
    }

    JSValue core = TJS_GetInternalCore(runtime);
    if (!self->define_native(ctx, core, "workerletDefineLazyGlobal", js_define_lazy_global, 3) ||
        !self->define_native(ctx, core, "workerletInstallStreamBridge", js_install_stream_bridge,
                             6)) {
        return -1;
    }
    if (binding_runtime) {
        // §4.1: bindings read/write through the raw core.fs module,
        // registered here for the Binding Runtime only and gated per
        // entry point by the binding's FS policy.
        if (workerlet_tjs_install_binding_fs(runtime) != 0) {
            JS_ThrowInternalError(ctx, "failed to install Binding fs module");
            return -1;
        }
        // §3.3: the Binding Runtime has no User request bridge; the
        // bridge natives throw so bootstrap wiring cannot cross the
        // runtime boundary. Fetch limits stay readable (harmless) and
        // workerletInstallBridge becomes a no-op.
        if (!self->define_native(ctx, core, "workerletRequestCredit", js_bridge_forbidden, 2) ||
            !self->define_native(ctx, core, "workerletResponseHead", js_bridge_forbidden, 4) ||
            !self->define_native(ctx, core, "workerletResponseWrite", js_bridge_forbidden, 2) ||
            !self->define_native(ctx, core, "workerletResponseEnd", js_bridge_forbidden, 1) ||
            !self->define_native(ctx, core, "workerletResponseError", js_bridge_forbidden, 2) ||
            !self->define_native(ctx, core, "workerletResponseFinal", js_bridge_forbidden, 5) ||
            !self->define_native(ctx, core, "workerletResponseFixed", js_bridge_forbidden, 5) ||
            !self->define_native(ctx, core, "workerletCompleteResponseFast", js_bridge_forbidden,
                                 3) ||
            !self->define_native(ctx, core, "workerletAttachJsRequestState", js_bridge_forbidden,
                                 1) ||
            !self->define_native(ctx, core, "workerletRequestSettled", js_bridge_forbidden, 1) ||
            !self->define_native(ctx, core, "workerletPumpStreamResponse", js_bridge_forbidden,
                                 3) ||
            !self->install_channel_natives(ctx, core, true) ||
            !self->define_native(ctx, core, "workerletLog", js_log, 2) ||
            !self->define_native(ctx, core, "workerletFetchRequestBodyLimit",
                                 js_fetch_request_body_limit, 0) ||
            !self->define_native(ctx, core, "workerletFetchResponseBodyLimit",
                                 js_fetch_response_body_limit, 0) ||
            !self->define_native(ctx, core, "workerletFixedResponseBodyLimit",
                                 js_fixed_response_body_limit, 0) ||
            !self->define_native(ctx, core, "workerletCurrentRequestId", js_current_request_id,
                                 0) ||
            !self->define_native(ctx, core, "workerletCurrentTimingScope", js_current_timing_scope,
                                 1) ||
            !self->define_native(ctx, core, "workerletWasmDynamicCompileAllowed",
                                 js_wasm_dynamic_compile_allowed, 0) ||
            !self->define_native(ctx, core, "workerletInTopLevelEval", js_in_top_level_eval, 0) ||
            !self->define_native(ctx, core, "workerletSuppressPromiseHooks",
                                 js_suppress_promise_hooks, 1) ||
            !workerlet::install_encoding_tables(ctx, core) ||
            !workerlet::install_fetch_helpers(ctx, core) ||
            !self->define_native(ctx, core, "workerletInstallBridge", js_install_bridge, 9) ||
            !self->define_native(ctx, core, "workerletInstallBindingBridge",
                                 js_install_binding_bridge, 1)) {
            if (!JS_HasException(ctx)) {
                JS_ThrowInternalError(ctx, "failed to install workerlet binding bootstrap");
            }
            return -1;
        }
        // §7.7: the Binding Runtime's egress gate consults the
        // current binding's policy — never the User policy.
        if (workerlet_tjs_set_cookie_jar_path(runtime, "") != 0 ||
            workerlet_tjs_set_egress_policy(runtime, binding_egress_check, self) != 0 ||
            workerlet_tjs_set_fs_policy(runtime, binding_fs_check, self) != 0 ||
            workerlet_tjs_set_wasm_policy(runtime, binding_wasm_compile_check, sqlite_deadline,
                                          self) != 0 ||
            workerlet_tjs_set_sqlite_deadline(runtime, sqlite_deadline, self) != 0 ||
            workerlet_tjs_set_stdio_policy(runtime, binding_stdio_check, self) != 0 ||
            (!self->tls_ca_pem_blob_.empty() &&
             workerlet_tjs_set_ca_bundle_pem(runtime, self->config_.tls_ca_bundle_path.c_str(),
                                             self->tls_ca_pem_blob_.data(),
                                             self->tls_ca_pem_blob_.size()) != 0)) {
            if (!JS_HasException(ctx)) {
                JS_ThrowInternalError(ctx, "failed to install workerlet binding native gates");
            }
            return -1;
        }
        int bootstrap_result =
            TJS_EvalBytecode(ctx, workerlet__bootstrap, workerlet__bootstrap_size, true);
        if (bootstrap_result == 0) {
            bootstrap_result = TJS_EvalBytecode(ctx, workerlet__binding_bridge,
                                                workerlet__binding_bridge_size, true);
        }
        {
            JSAtom hook_atom = JS_NewAtom(ctx, "workerletInstallBindingBridge");
            JS_DeleteProperty(ctx, core, hook_atom, 0);
            JS_FreeAtom(ctx, hook_atom);
        }
        if (bootstrap_result != 0 || workerlet_tjs_harden_binding_core(runtime) != 0) {
            // Drop host-owned references before txiki tears down the failed runtime.
            free_binding_js_bridge(ctx, &self->pending_binding_bridge_);
            JS_FreeValue(ctx, self->pending_binding_clear_user_timing_scope_);
            self->pending_binding_clear_user_timing_scope_ = JS_UNDEFINED;
            return -1;
        }
        return 0;
    }
    const bool has_bindings = !self->bindings_.empty();
    if (workerlet_tjs_set_cookie_jar_path(runtime, "") != 0 ||
        workerlet_tjs_set_egress_policy(runtime, egress_check, self) != 0 ||
        workerlet_tjs_set_wasm_policy(runtime, user_wasm_compile_check, user_wasm_deadline, self) !=
            0 ||
        (!self->tls_ca_pem_blob_.empty() &&
         workerlet_tjs_set_ca_bundle_pem(runtime, self->config_.tls_ca_bundle_path.c_str(),
                                         self->tls_ca_pem_blob_.data(),
                                         self->tls_ca_pem_blob_.size()) != 0) ||
        !self->define_native(ctx, core, "workerletLog", js_log, 2) ||
        !self->define_native(ctx, core, "workerletRequestCredit", js_request_credit, 2) ||
        !self->define_native(ctx, core, "workerletResponseHead", js_response_head, 4) ||
        !self->define_native(ctx, core, "workerletResponseWrite", js_response_write, 2) ||
        !self->define_native(ctx, core, "workerletResponseEnd", js_response_end, 1) ||
        !self->define_native(ctx, core, "workerletResponseError", js_response_error, 2) ||
        !self->define_native(ctx, core, "workerletResponseFinal", js_response_final, 5) ||
        !self->define_native(ctx, core, "workerletResponseFixed", js_response_fixed, 5) ||
        !self->define_native(ctx, core, "workerletCompleteResponseFast", js_complete_response_fast,
                             3) ||
        !self->define_native(ctx, core, "workerletAttachJsRequestState", js_attach_js_request_state,
                             1) ||
        !self->define_native(ctx, core, "workerletRequestSettled", js_request_settled, 1) ||
        !self->define_native(ctx, core, "workerletPumpStreamResponse", js_pump_stream_response,
                             3) ||
        !self->install_channel_natives(ctx, core, false) ||
        !self->define_native(ctx, core, "workerletFetchRequestBodyLimit",
                             js_fetch_request_body_limit, 0) ||
        !self->define_native(ctx, core, "workerletFetchResponseBodyLimit",
                             js_fetch_response_body_limit, 0) ||
        !self->define_native(ctx, core, "workerletFixedResponseBodyLimit",
                             js_fixed_response_body_limit, 0) ||
        !self->define_native(ctx, core, "workerletCurrentRequestId", js_current_request_id, 0) ||
        !self->define_native(ctx, core, "workerletCurrentTimingScope", js_current_timing_scope,
                             1) ||
        !self->define_native(ctx, core, "workerletWasmDynamicCompileAllowed",
                             js_wasm_dynamic_compile_allowed, 0) ||
        !self->define_native(ctx, core, "workerletInTopLevelEval", js_in_top_level_eval, 0) ||
        !self->define_native(ctx, core, "workerletSuppressPromiseHooks", js_suppress_promise_hooks,
                             1) ||
        !workerlet::install_encoding_tables(ctx, core) ||
        !workerlet::install_fetch_helpers(ctx, core) ||
        !self->define_native(ctx, core, "workerletInstallBridge", js_install_bridge, 9) ||
        (self->diag_enabled_ && !self->define_native(ctx, core, "workerletRegisterBindingInitStats",
                                                     js_register_binding_init_stats, 1)) ||
        (has_bindings && (!self->define_native(ctx, core, "workerletInstallBindingBridge",
                                               js_install_binding_bridge, 1) ||
                          JS_DefinePropertyValueStr(ctx, core, "workerletEnableStreamFencing",
                                                    JS_TRUE, JS_PROP_CONFIGURABLE) < 0))) {
        if (!JS_HasException(ctx)) {
            JS_ThrowInternalError(ctx, "failed to install workerlet native bridge");
        }
        return -1;
    }
    int user_bootstrap_result =
        TJS_EvalBytecode(ctx, workerlet__bootstrap, workerlet__bootstrap_size, true);
    if (user_bootstrap_result == 0 && has_bindings) {
        user_bootstrap_result =
            TJS_EvalBytecode(ctx, workerlet__binding_bridge, workerlet__binding_bridge_size, true);
    }
    if (self->diag_enabled_) {
        JSAtom stats_atom = JS_NewAtom(ctx, "workerletRegisterBindingInitStats");
        JS_DeleteProperty(ctx, core, stats_atom, 0);
        JS_FreeAtom(ctx, stats_atom);
    }
    if (has_bindings) {
        JSAtom hook_atom = JS_NewAtom(ctx, "workerletInstallBindingBridge");
        JS_DeleteProperty(ctx, core, hook_atom, 0);
        JS_FreeAtom(ctx, hook_atom);
        JSAtom fence_atom = JS_NewAtom(ctx, "workerletEnableStreamFencing");
        JS_DeleteProperty(ctx, core, fence_atom, 0);
        JS_FreeAtom(ctx, fence_atom);
    }
    return user_bootstrap_result;
}

JSValue WorkerRuntime::js_current_request_id(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    const uint64_t id = g_worker != NULL ? g_worker->active_request_id() : 0;
    return JS_NewInt64(ctx, static_cast<int64_t>(id));
}

JSValue WorkerRuntime::js_current_timing_scope(JSContext* ctx, JSValueConst, int argc,
                                               JSValueConst* argv) {
    WorkerRuntime* self = g_worker;
    if (self == NULL) {
        return JS_NewInt32(ctx, 0);
    }
    const bool mark_used = argc >= 1 && JS_ToBool(ctx, argv[0]) > 0;
    if (ctx == self->ctx_) {
        if (self->current_token_ != NULL) {
            const uint64_t scope_gen = io_state_identity(self->current_token_) != 0
                                           ? io_state_identity(self->current_token_)
                                           : self->current_token_->generation;
            if (mark_used) {
                self->current_token_->has_user_timing = true;
            }
            return JS_NewFloat64(ctx, static_cast<double>(scope_gen));
        }
        if (mark_used) {
            self->top_level_has_user_timing_ = true;
        }
        return JS_NewInt32(ctx, 0);
    }
    if (self->current_binding_call_scope_ != NULL) {
        if (mark_used) {
            self->current_binding_call_scope_->has_user_timing = true;
        }
        return JS_NewFloat64(ctx, static_cast<double>(self->current_binding_call_scope_->call_id));
    }
    if (mark_used) {
        if (self->loading_binding_table_ != NULL && self->loading_binding_table_->ctx == ctx) {
            self->loading_binding_table_->unscoped_has_user_timing = true;
        } else {
            for (size_t i = 0; i < self->binding_tables_.size(); ++i) {
                if (self->binding_tables_[i].ctx == ctx) {
                    self->binding_tables_[i].unscoped_has_user_timing = true;
                    break;
                }
            }
        }
    }
    return JS_NewInt32(ctx, 0);
}

JSValue WorkerRuntime::js_in_top_level_eval(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    const WorkerRuntime* self = g_worker;
    return JS_NewBool(ctx, self != NULL && ctx == self->ctx_ && self->in_user_top_level_eval_);
}

JSValue WorkerRuntime::js_suppress_promise_hooks(JSContext* ctx, JSValueConst, int argc,
                                                 JSValueConst* argv) {
    WorkerRuntime* self = g_worker;
    if (self == NULL || ctx != self->ctx_ || !self->node_compat_ ||
        !self->node_compat_->has_active_promise_hooks()) {
        return JS_FALSE;
    }
    const bool enable = argc > 0 && JS_ToBool(ctx, argv[0]) > 0;
    if (enable && argc >= 2 && !self->has_default_promise_species(ctx, argv[1])) {
        return JS_FALSE;
    }
    self->node_compat_->set_suppress_promise_hooks(enable);
    return JS_TRUE;
}

JSValue WorkerRuntime::js_register_binding_init_stats(JSContext* ctx, JSValueConst, int argc,
                                                      JSValueConst* argv) {
    WorkerRuntime* self = g_worker;
    if (self != NULL && argc >= 1 && JS_IsFunction(ctx, argv[0])) {
        JS_FreeValue(ctx, self->binding_init_stats_fn_);
        self->binding_init_stats_fn_ = JS_DupValue(ctx, argv[0]);
    }
    return JS_UNDEFINED;
}

// §5.1: natives must be defined with the context that owns `core` —
// the User ctx for the User bootstrap, the Binding ctx for the Binding
// bootstrap. Cross-runtime JSValue mutation corrupts the shape hash.
bool WorkerRuntime::define_native(JSContext* ctx, JSValue core, const char* name,
                                  JSCFunction* function, int length) {
    const int result = JS_DefinePropertyValueStr(
        ctx, core, name, JS_NewCFunction(ctx, function, name, length), JS_PROP_C_W_E);
    return result > 0;
}

JSValue WorkerRuntime::js_log(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (!g_worker || argc < 2) {
        return JS_UNDEFINED;
    }
    // §6.3: LOG is worker-scope legal (module load phase, id 0) but
    // must carry the active token's id during request execution.
    RequestToken* token = g_worker->require_active_request(ctx, 0, false, true);
    if (!token && JS_HasException(ctx)) {
        return JS_EXCEPTION; // poisoned / settled
    }
    const std::string level = to_string(ctx, argv[0]);
    const std::string message = to_string(ctx, argv[1]);
    workerlet::protocol::Frame frame;
    frame.type = workerlet::protocol::kLog;
    frame.flags = 0;
    frame.request_id = token ? token->request_id : 0;
    append_string16(&frame.payload, reinterpret_cast<const uint8_t*>(level.data()), level.size());
    frame.payload.insert(frame.payload.end(), message.begin(), message.end());
    g_worker->queue_output(frame);
    return JS_UNDEFINED;
}

JSValue WorkerRuntime::js_fetch_request_body_limit(JSContext* ctx, JSValueConst, int,
                                                   JSValueConst*) {
    return JS_NewInt64(
        ctx, static_cast<int64_t>(g_worker ? g_worker->config_.max_fetch_request_body_bytes : 0));
}

JSValue WorkerRuntime::js_fetch_response_body_limit(JSContext* ctx, JSValueConst, int,
                                                    JSValueConst*) {
    return JS_NewInt64(
        ctx, static_cast<int64_t>(g_worker ? g_worker->config_.max_fetch_response_body_bytes : 0));
}

JSValue WorkerRuntime::js_fixed_response_body_limit(JSContext* ctx, JSValueConst, int,
                                                    JSValueConst*) {
    return JS_NewInt64(ctx, static_cast<int64_t>(workerlet::protocol::kMaxFixedBodySize));
}

// §6.4: the only lifecycle entry a terminal token may still call. The
// bootstrap calls it after requests.delete(id) and the final cleanup;
// native validates the token and marks it terminal. The post-drain
// reclaim then drops the token (or poisons the worker) by refcount.
JSValue WorkerRuntime::js_request_settled(JSContext* ctx, JSValueConst, int argc,
                                          JSValueConst* argv) {
    uint64_t id = 0;
    if (!g_worker || argc < 1 || JS_ToBigUint64(ctx, &id, argv[0]) || id == 0) {
        return JS_ThrowInternalError(ctx, "invalid settled request id");
    }
    if (g_worker->settle_request(id)) {
        return JS_UNDEFINED;
    }
    return JS_ThrowInternalError(ctx, "cannot settle unknown request");
}

JSValue WorkerRuntime::js_install_stream_bridge(JSContext* ctx, JSValueConst, int argc,
                                                JSValueConst* argv) {
    if (!g_worker || ctx != g_worker->ctx_) {
        return JS_UNDEFINED;
    }
    if (argc != 6 || !JS_IsFunction(ctx, argv[0]) || !JS_IsFunction(ctx, argv[1]) ||
        !JS_IsObject(argv[2]) || !JS_IsFunction(ctx, argv[3]) || !JS_IsObject(argv[4]) ||
        !JS_IsFunction(ctx, argv[5]) || !JS_IsUndefined(g_worker->native_stream_get_reader_)) {
        return JS_ThrowInternalError(ctx, "invalid stream bridge installation");
    }
    g_worker->native_stream_get_reader_ = JS_DupValue(ctx, argv[0]);
    g_worker->native_stream_read_ = JS_DupValue(ctx, argv[1]);
    g_worker->readable_stream_proto_ = JS_DupValue(ctx, argv[2]);
    g_worker->wrapped_stream_get_reader_ = JS_DupValue(ctx, argv[3]);
    g_worker->default_reader_proto_ = JS_DupValue(ctx, argv[4]);
    g_worker->wrapped_reader_read_ = JS_DupValue(ctx, argv[5]);
    return JS_UNDEFINED;
}

JSValue WorkerRuntime::js_install_bridge(JSContext* ctx, JSValueConst, int argc,
                                         JSValueConst* argv) {
    if (!g_worker || argc < 8) {
        return JS_ThrowInternalError(ctx, "invalid workerlet bridge installation");
    }
    if (g_worker->bootstrapping_binding_runtime_) {
        // §3.3/§5.1: the bootstrap bytecode wires the request bridge
        // unconditionally; inside the Binding Runtime the bridge must
        // not exist — accept and drop the request bridge wiring while
        // retaining only the Binding context's own User Timing cleanup
        // handle so per-RPC call_id and startup scopes never leak.
        if (argc >= 9 && JS_IsObject(argv[8])) {
            JS_FreeValue(ctx, g_worker->pending_binding_clear_user_timing_scope_);
            g_worker->pending_binding_clear_user_timing_scope_ = JS_UNDEFINED;
            JSValue fn = JS_GetPropertyStr(ctx, argv[8], "clearUserTimingScope");
            if (JS_IsException(fn)) {
                JS_FreeValue(ctx, JS_GetException(ctx));
            } else {
                g_worker->pending_binding_clear_user_timing_scope_ = fn;
            }
        }
        return JS_UNDEFINED;
    }
    for (int i = 0; i < 8; ++i) {
        if (!JS_IsFunction(ctx, argv[i])) {
            return JS_ThrowTypeError(ctx, "workerlet request bridge entries must be functions");
        }
    }

    JS_FreeValue(ctx, g_worker->begin_request_);
    JS_FreeValue(ctx, g_worker->request_chunk_);
    JS_FreeValue(ctx, g_worker->request_end_);
    JS_FreeValue(ctx, g_worker->cancel_request_);
    JS_FreeValue(ctx, g_worker->handle_slow_result_);
    JS_FreeValue(ctx, g_worker->fail_fast_request_);
    JS_FreeValue(ctx, g_worker->settle_js_request_);
    JS_FreeValue(ctx, g_worker->intrinsic_promise_then_);
    JS_FreeValue(ctx, g_worker->intrinsic_promise_ctor_);
    JS_FreeValue(ctx, g_worker->intrinsic_promise_proto_);
    JS_FreeValue(ctx, g_worker->intrinsic_promise_species_getter_);
    JS_FreeValue(ctx, g_worker->intrinsic_function_proto_);
    JS_FreeValue(ctx, g_worker->intrinsic_func_has_instance_);
    JS_FreeValue(ctx, g_worker->attach_stream_reader_);
    JS_FreeValue(ctx, g_worker->is_fetch_channel_stream_);
    JS_FreeValue(ctx, g_worker->fetch_channel_stream_state_);
    JS_FreeValue(ctx, g_worker->native_stream_get_reader_);
    JS_FreeValue(ctx, g_worker->native_stream_read_);
    JS_FreeValue(ctx, g_worker->readable_stream_proto_);
    JS_FreeValue(ctx, g_worker->wrapped_stream_get_reader_);
    JS_FreeValue(ctx, g_worker->default_reader_proto_);
    JS_FreeValue(ctx, g_worker->wrapped_reader_read_);
    JS_FreeValue(ctx, g_worker->close_event_sources_);
    JS_FreeValue(ctx, g_worker->clear_user_timing_scope_);
    JS_FreeValue(ctx, g_worker->node_bootstrap_bridge_);
    g_worker->fetch_channel_stream_flag_ = nullptr;
    if (g_worker->atom_then_ != JS_ATOM_NULL) {
        JS_FreeAtom(ctx, g_worker->atom_then_);
        g_worker->atom_then_ = JS_ATOM_NULL;
    }
    if (g_worker->atom_constructor_ != JS_ATOM_NULL) {
        JS_FreeAtom(ctx, g_worker->atom_constructor_);
        g_worker->atom_constructor_ = JS_ATOM_NULL;
    }
    if (g_worker->atom_symbol_species_ != JS_ATOM_NULL) {
        JS_FreeAtom(ctx, g_worker->atom_symbol_species_);
        g_worker->atom_symbol_species_ = JS_ATOM_NULL;
    }
    if (g_worker->atom_symbol_has_instance_ != JS_ATOM_NULL) {
        JS_FreeAtom(ctx, g_worker->atom_symbol_has_instance_);
        g_worker->atom_symbol_has_instance_ = JS_ATOM_NULL;
    }
    if (g_worker->atom_done_ != JS_ATOM_NULL) {
        JS_FreeAtom(ctx, g_worker->atom_done_);
        g_worker->atom_done_ = JS_ATOM_NULL;
    }
    if (g_worker->atom_value_ != JS_ATOM_NULL) {
        JS_FreeAtom(ctx, g_worker->atom_value_);
        g_worker->atom_value_ = JS_ATOM_NULL;
    }
    if (g_worker->atom_read_ != JS_ATOM_NULL) {
        JS_FreeAtom(ctx, g_worker->atom_read_);
        g_worker->atom_read_ = JS_ATOM_NULL;
    }
    if (g_worker->atom_get_reader_ != JS_ATOM_NULL) {
        JS_FreeAtom(ctx, g_worker->atom_get_reader_);
        g_worker->atom_get_reader_ = JS_ATOM_NULL;
    }
    if (g_worker->atom_cancelled_ != JS_ATOM_NULL) {
        JS_FreeAtom(ctx, g_worker->atom_cancelled_);
        g_worker->atom_cancelled_ = JS_ATOM_NULL;
    }
    if (g_worker->atom_response_reader_ != JS_ATOM_NULL) {
        JS_FreeAtom(ctx, g_worker->atom_response_reader_);
        g_worker->atom_response_reader_ = JS_ATOM_NULL;
    }
    g_worker->begin_request_ = JS_DupValue(ctx, argv[0]);
    g_worker->request_chunk_ = JS_DupValue(ctx, argv[1]);
    g_worker->request_end_ = JS_DupValue(ctx, argv[2]);
    g_worker->cancel_request_ = JS_DupValue(ctx, argv[3]);
    g_worker->handle_slow_result_ = JS_DupValue(ctx, argv[4]);
    g_worker->fail_fast_request_ = JS_DupValue(ctx, argv[5]);
    g_worker->settle_js_request_ = JS_DupValue(ctx, argv[6]);
    g_worker->intrinsic_promise_then_ = JS_DupValue(ctx, argv[7]);
    g_worker->intrinsic_promise_resolve_ = JS_UNDEFINED;
    g_worker->intrinsic_promise_ctor_ = JS_UNDEFINED;
    g_worker->intrinsic_promise_proto_ = JS_UNDEFINED;
    g_worker->intrinsic_promise_species_getter_ = JS_UNDEFINED;
    g_worker->intrinsic_function_proto_ = JS_UNDEFINED;
    g_worker->intrinsic_func_has_instance_ = JS_UNDEFINED;
    g_worker->attach_stream_reader_ = JS_UNDEFINED;
    g_worker->is_fetch_channel_stream_ = JS_UNDEFINED;
    g_worker->fetch_channel_stream_state_ = JS_UNDEFINED;
    g_worker->fetch_channel_stream_flag_ = nullptr;
    g_worker->native_stream_get_reader_ = JS_UNDEFINED;
    g_worker->native_stream_read_ = JS_UNDEFINED;
    g_worker->readable_stream_proto_ = JS_UNDEFINED;
    g_worker->wrapped_stream_get_reader_ = JS_UNDEFINED;
    g_worker->default_reader_proto_ = JS_UNDEFINED;
    g_worker->wrapped_reader_read_ = JS_UNDEFINED;
    g_worker->close_event_sources_ = JS_UNDEFINED;
    g_worker->clear_user_timing_scope_ = JS_UNDEFINED;
    g_worker->node_bootstrap_bridge_ = JS_UNDEFINED;
    g_worker->atom_then_ = JS_NewAtomLen(ctx, "then", 4);
    g_worker->atom_constructor_ = JS_NewAtomLen(ctx, "constructor", 11);
    g_worker->atom_done_ = JS_NewAtomLen(ctx, "done", 4);
    g_worker->atom_value_ = JS_NewAtomLen(ctx, "value", 5);
    g_worker->atom_read_ = JS_NewAtomLen(ctx, "read", 4);
    g_worker->atom_get_reader_ = JS_NewAtomLen(ctx, "getReader", 9);
    g_worker->atom_cancelled_ = JS_NewAtomLen(ctx, "cancelled", 9);
    g_worker->atom_response_reader_ = JS_NewAtomLen(ctx, "responseReader", 14);
    if (argc >= 9 && JS_IsObject(argv[8])) {
        auto load_field = [&](const char* name, JSValue* dst) {
            JSValue v = JS_GetPropertyStr(ctx, argv[8], name);
            if (JS_IsException(v)) {
                JS_FreeValue(ctx, JS_GetException(ctx));
            } else {
                *dst = v;
            }
        };
        load_field("attachStreamReader", &g_worker->attach_stream_reader_);
        load_field("isFetchChannelStream", &g_worker->is_fetch_channel_stream_);
        load_field("fetchChannelStreamState", &g_worker->fetch_channel_stream_state_);
        load_field("closeEventSources", &g_worker->close_event_sources_);
        load_field("clearUserTimingScope", &g_worker->clear_user_timing_scope_);
        if (g_worker->config_.nodejs_compat_enabled) {
            load_field("nodeBootstrapBridge", &g_worker->node_bootstrap_bridge_);
        }
        if (JS_IsObject(g_worker->fetch_channel_stream_state_)) {
            size_t flag_size = 0;
            uint8_t* ptr = JS_GetUint8Array(ctx, &flag_size, g_worker->fetch_channel_stream_state_);
            if (ptr != nullptr && flag_size >= 1) {
                g_worker->fetch_channel_stream_flag_ = ptr;
            } else if (JS_HasException(ctx)) {
                JS_FreeValue(ctx, JS_GetException(ctx));
            }
        }
    }

    JSValue global = JS_GetGlobalObject(ctx);
    JSValue promise_ctor = JS_GetPropertyStr(ctx, global, "Promise");
    JSValue promise_proto = JS_IsObject(promise_ctor)
                                ? JS_GetPropertyStr(ctx, promise_ctor, "prototype")
                                : JS_UNDEFINED;
    JSValue function_ctor = JS_GetPropertyStr(ctx, global, "Function");
    JSValue function_proto = JS_IsObject(function_ctor)
                                 ? JS_GetPropertyStr(ctx, function_ctor, "prototype")
                                 : JS_UNDEFINED;
    JS_FreeValue(ctx, function_ctor);
    JSValue symbol_ctor = JS_GetPropertyStr(ctx, global, "Symbol");
    JSValue symbol_species =
        JS_IsObject(symbol_ctor) ? JS_GetPropertyStr(ctx, symbol_ctor, "species") : JS_UNDEFINED;
    JSValue symbol_has_instance = JS_IsObject(symbol_ctor)
                                      ? JS_GetPropertyStr(ctx, symbol_ctor, "hasInstance")
                                      : JS_UNDEFINED;
    JS_FreeValue(ctx, symbol_ctor);
    JS_FreeValue(ctx, global);

    if (JS_IsSymbol(symbol_species)) {
        g_worker->atom_symbol_species_ = JS_ValueToAtom(ctx, symbol_species);
    }
    JS_FreeValue(ctx, symbol_species);
    if (JS_IsSymbol(symbol_has_instance)) {
        g_worker->atom_symbol_has_instance_ = JS_ValueToAtom(ctx, symbol_has_instance);
    }
    JS_FreeValue(ctx, symbol_has_instance);

    if (JS_IsObject(promise_ctor) && JS_IsObject(promise_proto) &&
        g_worker->atom_symbol_species_ != JS_ATOM_NULL) {
        JSPropertyDescriptor desc;
        if (JS_GetOwnProperty(ctx, &desc, promise_ctor, g_worker->atom_symbol_species_) == 1) {
            if ((desc.flags & JS_PROP_GETSET) != 0 && JS_IsFunction(ctx, desc.getter)) {
                g_worker->intrinsic_promise_ctor_ = JS_DupValue(ctx, promise_ctor);
                g_worker->intrinsic_promise_proto_ = JS_DupValue(ctx, promise_proto);
                g_worker->intrinsic_promise_species_getter_ = JS_DupValue(ctx, desc.getter);
                JSValue p_resolve = JS_GetPropertyStr(ctx, promise_ctor, "resolve");
                if (JS_IsFunction(ctx, p_resolve)) {
                    g_worker->intrinsic_promise_resolve_ = p_resolve;
                } else {
                    JS_FreeValue(ctx, p_resolve);
                }
            }
            JS_FreeValue(ctx, desc.value);
            JS_FreeValue(ctx, desc.getter);
            JS_FreeValue(ctx, desc.setter);
        }
    }
    if (JS_IsObject(function_proto) && g_worker->atom_symbol_has_instance_ != JS_ATOM_NULL) {
        JSPropertyDescriptor hi_desc;
        if (JS_GetOwnProperty(ctx, &hi_desc, function_proto, g_worker->atom_symbol_has_instance_) ==
            1) {
            if ((hi_desc.flags & JS_PROP_GETSET) == 0 && JS_IsFunction(ctx, hi_desc.value)) {
                g_worker->intrinsic_function_proto_ = JS_DupValue(ctx, function_proto);
                g_worker->intrinsic_func_has_instance_ = JS_DupValue(ctx, hi_desc.value);
            }
            JS_FreeValue(ctx, hi_desc.value);
            JS_FreeValue(ctx, hi_desc.getter);
            JS_FreeValue(ctx, hi_desc.setter);
        }
    }
    JS_FreeValue(ctx, function_proto);
    JS_FreeValue(ctx, promise_proto);
    JS_FreeValue(ctx, promise_ctor);
    return JS_UNDEFINED;
}

JSValue WorkerRuntime::js_install_binding_bridge(JSContext* ctx, JSValueConst, int argc,
                                                 JSValueConst* argv) {
    if (!g_worker || argc < 1 || !JS_IsObject(argv[0])) {
        return JS_ThrowInternalError(ctx, "invalid Binding RPC bridge installation");
    }
    BindingJsBridge* target = g_worker->bootstrapping_binding_runtime_
                                  ? &g_worker->pending_binding_bridge_
                                  : &g_worker->user_binding_bridge_;
    free_binding_js_bridge(ctx, target);
    struct Entry {
        const char* name;
        JSValue* slot;
    };
    const Entry entries[] = {
        {"isReadableStream", &target->is_readable_stream},
        {"isWritableStream", &target->is_writable_stream},
        {"checkReadableTransferable", &target->check_readable_transferable},
        {"checkWritableTransferable", &target->check_writable_transferable},
        {"extractBytes", &target->extract_bytes},
        {"attachReadableSource", &target->attach_readable_source},
        {"createReadableProxy", &target->create_readable_proxy},
        {"attachWritableSource", &target->attach_writable_source},
        {"createWritableProxy", &target->create_writable_proxy},
        {"isRequest", &target->is_request},
        {"isResponse", &target->is_response},
        {"inspectRequest", &target->inspect_request},
        {"createProxyRequest", &target->create_proxy_request},
        {"inspectResponse", &target->inspect_response},
        {"createProxyResponse", &target->create_proxy_response},
        {"prepareHttpBodyConsumePlan", &target->prepare_http_body_consume_plan},
        {"applyHttpBodyConsumePlan", &target->apply_http_body_consume_plan},
        {"createProxyAbortController", &target->create_proxy_abort_controller},
        {"RpcTarget", &target->rpc_target_ctor},
        {"isRpcTarget", &target->is_rpc_target},
        {"getRpcTargetLeaseMs", &target->get_rpc_target_lease_ms},
        {"disposeRpcTarget", &target->dispose_rpc_target},
        {"disposeLateValue", &target->dispose_late_value},
    };
    for (size_t i = 0; i < sizeof(entries) / sizeof(entries[0]); ++i) {
        JSValue fn = JS_GetPropertyStr(ctx, argv[0], entries[i].name);
        if (JS_IsException(fn) || !JS_IsFunction(ctx, fn)) {
            if (JS_IsException(fn)) {
                JSValue exc = JS_GetException(ctx);
                JS_FreeValue(ctx, exc);
            } else {
                JS_FreeValue(ctx, fn);
            }
            free_binding_js_bridge(ctx, target);
            return JS_ThrowInternalError(ctx, "missing Binding RPC bridge helper");
        }
        *entries[i].slot = fn;
    }
    return JS_UNDEFINED;
}

// Binding v1 §3.3: the User request bridge never exists inside the
// Binding Runtime; the bootstrap-native stubs throw on any call.
JSValue WorkerRuntime::js_bridge_forbidden(JSContext* ctx, JSValueConst, int argc,
                                           JSValueConst* argv) {
    (void)argc;
    (void)argv;
    return JS_ThrowInternalError(
        ctx, "the workerlet request bridge is unavailable in the Binding Runtime");
}

std::string WorkerRuntime::to_string(JSContext* ctx, JSValueConst value) {
    const char* text = JS_ToCString(ctx, value);
    if (!text) {
        return std::string();
    }
    const std::string result(text);
    JS_FreeCString(ctx, text);
    return result;
}

bool WorkerRuntime::to_bytes(JSContext* ctx, JSValueConst value, std::string* result) {
    size_t size = 0;
    const char* text = JS_ToCStringLen(ctx, &size, value);
    if (!text) {
        return false;
    }
    result->assign(text, size);
    JS_FreeCString(ctx, text);
    return true;
}

void WorkerRuntime::append_string16(std::vector<uint8_t>* output, const uint8_t* data,
                                    size_t size) {
    (void)workerlet::protocol::append_string16(output, data, size);
}

void WorkerRuntime::append_string32(std::vector<uint8_t>* output, const uint8_t* data,
                                    size_t size) {
    (void)workerlet::protocol::append_string32(output, data, size);
}

bool WorkerRuntime::read_startup(bool require_bundle) {
    while (!startup_state_.hello_received() ||
           (require_bundle && !startup_state_.bundle_complete())) {
        workerlet::protocol::Frame frame;
        const workerlet::protocol::ParseResult result = parser_.next(&frame);
        if (result == workerlet::protocol::kParseError) {
            return false;
        }
        if (result == workerlet::protocol::kParseFrame) {
            if (!handle_startup_frame(frame)) {
                return false;
            }
            continue;
        }
        size_t avail = 0;
        uint8_t* dst = parser_.prepare_write(parser_.recommended_read_size(), &avail);
        if (!dst || avail == 0) {
            return false;
        }
        const ssize_t count =
#if defined(_WIN32)
            workerlet::win32::read_fd(fd_, dst, avail);
#else
            read(fd_, dst, avail);
#endif
        if (count > 0) {
            parser_.commit_write(static_cast<size_t>(count));
            continue;
        }
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count < 0 && errno == EAGAIN) {
            // The channel may arrive nonblocking on Windows before
            // set_nonblocking() has been reached (line 532); wait for
            // readability instead of treating the transient state as
            // a dead worker.
            workerlet_pollfd descriptor = {};
            descriptor.fd = fd_;
            descriptor.events = POLLIN;
            const int polled = workerlet::win32::workerlet_poll(&descriptor, 1, 2000);
            if (polled > 0 && (descriptor.revents & POLLIN) != 0) {
                continue;
            }
        }
        return false;
    }
    return true;
}

bool WorkerRuntime::handle_startup_frame(const workerlet::protocol::Frame& frame) {
    std::string error;
    if (!startup_state_.consume(frame, &error)) {
        return false;
    }
    config_ = startup_state_.config();
    std::string injected_fail_end;
    fail_request_end_bridge_ = config_.capability_policy.env_value(
                                   "WORKERLET_TEST_FAIL_REQUEST_END_BRIDGE", &injected_fail_end) &&
                               injected_fail_end == "1";
    if (frame.type == workerlet::protocol::kHello) {
        workerlet::ChannelRegistry::Options options;
        options.local_side = workerlet::ChannelSide::Worker;
        options.max_channels = config_.channel_limits.max_channels;
        options.max_message_bytes = config_.channel_limits.max_message_bytes;
        options.reassembly_budget_bytes = config_.channel_limits.reassembly_budget_bytes;
        options.send_budget_bytes = config_.channel_limits.send_budget_bytes;
        options.per_channel_queue_bytes = config_.channel_limits.per_channel_queue_bytes;
        options.dial_timeout_ms = config_.channel_limits.dial_timeout_ms;
        options.close_timeout_ms = config_.channel_limits.close_timeout_ms;
        options.allow_tail_task_owner = config_.module_worker_present;
        channels_.reset(new workerlet::ChannelIO(options));
        channel_clock_ms_ = uv_hrtime() / 1000000;
        if (!channels_->receive(frame).accepted)
            return false;
    }
    if (startup_state_.bundle_complete()) {
        bundle_.swap(startup_state_.bundle());
        bundle_name_ = startup_state_.bundle_name();
        bundle_is_trusted_bytecode_ = startup_state_.bundle_is_trusted_bytecode();
    }
    return true;
}

void WorkerRuntime::set_nonblocking() {
#if defined(_WIN32)
    workerlet::win32::set_socket_nonblocking(fd_);
#else
    const int flags = fcntl(fd_, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(fd_, F_SETFL, flags | O_NONBLOCK);
    }
#endif
}

bool WorkerRuntime::load_bridge_functions(std::string* error) {
    if (!JS_IsFunction(ctx_, begin_request_) || !JS_IsFunction(ctx_, request_chunk_) ||
        !JS_IsFunction(ctx_, request_end_) || !JS_IsFunction(ctx_, cancel_request_) ||
        !JS_IsFunction(ctx_, handle_slow_result_) || !JS_IsFunction(ctx_, fail_fast_request_) ||
        !JS_IsFunction(ctx_, settle_js_request_) || !JS_IsFunction(ctx_, intrinsic_promise_then_)) {
        *error = "workerlet bootstrap did not install its request bridge";
        return false;
    }
    return true;
}

void WorkerRuntime::free_bridge_functions() {
    JS_FreeValue(ctx_, application_handler_);
    JS_FreeValue(ctx_, application_handler_this_);
    JS_FreeValue(ctx_, begin_request_);
    JS_FreeValue(ctx_, request_chunk_);
    JS_FreeValue(ctx_, request_end_);
    JS_FreeValue(ctx_, cancel_request_);
    JS_FreeValue(ctx_, handle_slow_result_);
    JS_FreeValue(ctx_, fail_fast_request_);
    JS_FreeValue(ctx_, settle_js_request_);
    JS_FreeValue(ctx_, intrinsic_promise_then_);
    JS_FreeValue(ctx_, intrinsic_promise_resolve_);
    JS_FreeValue(ctx_, intrinsic_promise_ctor_);
    JS_FreeValue(ctx_, intrinsic_promise_proto_);
    JS_FreeValue(ctx_, intrinsic_promise_species_getter_);
    JS_FreeValue(ctx_, intrinsic_function_proto_);
    JS_FreeValue(ctx_, intrinsic_func_has_instance_);
    JS_FreeValue(ctx_, attach_stream_reader_);
    JS_FreeValue(ctx_, is_fetch_channel_stream_);
    JS_FreeValue(ctx_, fetch_channel_stream_state_);
    JS_FreeValue(ctx_, native_stream_get_reader_);
    JS_FreeValue(ctx_, native_stream_read_);
    JS_FreeValue(ctx_, readable_stream_proto_);
    JS_FreeValue(ctx_, wrapped_stream_get_reader_);
    JS_FreeValue(ctx_, default_reader_proto_);
    JS_FreeValue(ctx_, wrapped_reader_read_);
    JS_FreeValue(ctx_, close_event_sources_);
    JS_FreeValue(ctx_, clear_user_timing_scope_);
    JS_FreeValue(ctx_, node_bootstrap_bridge_);
    fetch_channel_stream_flag_ = nullptr;
    if (atom_then_ != JS_ATOM_NULL) {
        JS_FreeAtom(ctx_, atom_then_);
        atom_then_ = JS_ATOM_NULL;
    }
    if (atom_constructor_ != JS_ATOM_NULL) {
        JS_FreeAtom(ctx_, atom_constructor_);
        atom_constructor_ = JS_ATOM_NULL;
    }
    if (atom_symbol_species_ != JS_ATOM_NULL) {
        JS_FreeAtom(ctx_, atom_symbol_species_);
        atom_symbol_species_ = JS_ATOM_NULL;
    }
    if (atom_symbol_has_instance_ != JS_ATOM_NULL) {
        JS_FreeAtom(ctx_, atom_symbol_has_instance_);
        atom_symbol_has_instance_ = JS_ATOM_NULL;
    }
    if (atom_done_ != JS_ATOM_NULL) {
        JS_FreeAtom(ctx_, atom_done_);
        atom_done_ = JS_ATOM_NULL;
    }
    if (atom_value_ != JS_ATOM_NULL) {
        JS_FreeAtom(ctx_, atom_value_);
        atom_value_ = JS_ATOM_NULL;
    }
    if (atom_read_ != JS_ATOM_NULL) {
        JS_FreeAtom(ctx_, atom_read_);
        atom_read_ = JS_ATOM_NULL;
    }
    if (atom_get_reader_ != JS_ATOM_NULL) {
        JS_FreeAtom(ctx_, atom_get_reader_);
        atom_get_reader_ = JS_ATOM_NULL;
    }
    if (atom_cancelled_ != JS_ATOM_NULL) {
        JS_FreeAtom(ctx_, atom_cancelled_);
        atom_cancelled_ = JS_ATOM_NULL;
    }
    if (atom_response_reader_ != JS_ATOM_NULL) {
        JS_FreeAtom(ctx_, atom_response_reader_);
        atom_response_reader_ = JS_ATOM_NULL;
    }
    if (node_compat_) {
        node_compat_->shutdown(ctx_);
    }
    JS_FreeValue(ctx_, module_worker_env_);
    JS_FreeValue(ctx_, execution_context_proto_);
    JS_FreeValue(ctx_, execution_context_ctor_);
    JS_FreeValue(ctx_, microtask_error_reporter_);
    application_handler_ = JS_UNDEFINED;
    application_handler_this_ = JS_UNDEFINED;
    begin_request_ = JS_UNDEFINED;
    request_chunk_ = JS_UNDEFINED;
    request_end_ = JS_UNDEFINED;
    cancel_request_ = JS_UNDEFINED;
    handle_slow_result_ = JS_UNDEFINED;
    fail_fast_request_ = JS_UNDEFINED;
    settle_js_request_ = JS_UNDEFINED;
    intrinsic_promise_then_ = JS_UNDEFINED;
    intrinsic_promise_resolve_ = JS_UNDEFINED;
    intrinsic_promise_ctor_ = JS_UNDEFINED;
    intrinsic_promise_proto_ = JS_UNDEFINED;
    intrinsic_promise_species_getter_ = JS_UNDEFINED;
    intrinsic_function_proto_ = JS_UNDEFINED;
    intrinsic_func_has_instance_ = JS_UNDEFINED;
    attach_stream_reader_ = JS_UNDEFINED;
    is_fetch_channel_stream_ = JS_UNDEFINED;
    fetch_channel_stream_state_ = JS_UNDEFINED;
    native_stream_get_reader_ = JS_UNDEFINED;
    native_stream_read_ = JS_UNDEFINED;
    readable_stream_proto_ = JS_UNDEFINED;
    wrapped_stream_get_reader_ = JS_UNDEFINED;
    default_reader_proto_ = JS_UNDEFINED;
    wrapped_reader_read_ = JS_UNDEFINED;
    module_worker_env_ = JS_UNDEFINED;
    execution_context_proto_ = JS_UNDEFINED;
    execution_context_ctor_ = JS_UNDEFINED;
    close_event_sources_ = JS_UNDEFINED;
    clear_user_timing_scope_ = JS_UNDEFINED;
    node_bootstrap_bridge_ = JS_UNDEFINED;
    microtask_error_reporter_ = JS_UNDEFINED;
}

JSValue WorkerRuntime::take_node_bootstrap_bridge() {
    JSValue bridge = node_bootstrap_bridge_;
    node_bootstrap_bridge_ = JS_UNDEFINED;
    return bridge;
}

bool WorkerRuntime::init_module_worker_runtime(std::string* error) {
    JSRuntime* rt = JS_GetRuntime(ctx_);
    if (execution_context_class_id_ == 0) {
        JS_NewClassID(rt, &execution_context_class_id_);
        JSClassDef def;
        std::memset(&def, 0, sizeof(def));
        def.class_name = "ExecutionContext";
        def.finalizer = execution_context_finalizer;
        if (JS_NewClass(rt, execution_context_class_id_, &def) < 0) {
            *error = "failed to register ExecutionContext class";
            return false;
        }
    }
    execution_context_proto_ = JS_NewObject(ctx_);
    execution_context_ctor_ = JS_NewCFunction2(ctx_, js_execution_context_ctor, "ExecutionContext",
                                               0, JS_CFUNC_constructor, 0);
    JSValue wait_until_fn = JS_NewCFunction(ctx_, js_execution_context_wait_until, "waitUntil", 1);
    if (JS_IsException(execution_context_proto_) || JS_IsException(execution_context_ctor_) ||
        JS_IsException(wait_until_fn)) {
        JS_FreeValue(ctx_, wait_until_fn);
        *error = "failed to allocate ExecutionContext prototype";
        return false;
    }
    if (JS_FreezeObject(ctx_, wait_until_fn) < 0 ||
        JS_DefinePropertyValueStr(ctx_, execution_context_proto_, "waitUntil", wait_until_fn,
                                  JS_PROP_ENUMERABLE) < 0) {
        *error = "failed to install ExecutionContext.prototype.waitUntil";
        return false;
    }
    if (JS_DefinePropertyValueStr(ctx_, execution_context_proto_, "constructor",
                                  JS_DupValue(ctx_, execution_context_ctor_), 0) < 0 ||
        JS_DefinePropertyValueStr(ctx_, execution_context_ctor_, "prototype",
                                  JS_DupValue(ctx_, execution_context_proto_), 0) < 0) {
        *error = "failed to wire ExecutionContext constructor";
        return false;
    }
    JSValue global = JS_GetGlobalObject(ctx_);
    JSValue symbol_ctor = JS_GetPropertyStr(ctx_, global, "Symbol");
    JSValue sym_to_string_tag = JS_IsObject(symbol_ctor)
                                    ? JS_GetPropertyStr(ctx_, symbol_ctor, "toStringTag")
                                    : JS_UNDEFINED;
    JS_FreeValue(ctx_, symbol_ctor);
    JS_FreeValue(ctx_, global);
    if (JS_IsSymbol(sym_to_string_tag)) {
        JSAtom tag_atom = JS_ValueToAtom(ctx_, sym_to_string_tag);
        const int rc = JS_DefinePropertyValue(ctx_, execution_context_proto_, tag_atom,
                                              JS_NewStringLen(ctx_, "ExecutionContext", 16), 0);
        JS_FreeAtom(ctx_, tag_atom);
        JS_FreeValue(ctx_, sym_to_string_tag);
        if (rc < 0) {
            *error = "failed to define ExecutionContext Symbol.toStringTag";
            return false;
        }
    } else {
        JS_FreeValue(ctx_, sym_to_string_tag);
    }
    if (JS_FreezeObject(ctx_, execution_context_ctor_) < 0 ||
        JS_FreezeObject(ctx_, execution_context_proto_) < 0) {
        *error = "failed to freeze ExecutionContext prototype";
        return false;
    }

    // Assemble Generation-stable, recursively frozen env object (module-worker-runtime.md §3.2).
    module_worker_env_ = JS_NewObject(ctx_);
    if (JS_IsException(module_worker_env_)) {
        *error = "failed to allocate module worker env object";
        return false;
    }
    for (const std::pair<std::string, std::string>& kv : config_.capability_policy.env_entries()) {
        JSValue val = JS_NewStringLen(ctx_, kv.second.data(), kv.second.size());
        if (JS_IsException(val) ||
            JS_DefinePropertyValueStr(ctx_, module_worker_env_, kv.first.c_str(), val,
                                      JS_PROP_ENUMERABLE) < 0) {
            *error = "failed to populate module worker env variable";
            return false;
        }
    }
    std::map<std::string, std::string> alias_by_id;
    for (const std::pair<std::string, std::string>& entry :
         config_.module_worker.binding_env_entries) {
        alias_by_id[entry.first] = entry.second;
    }
    for (size_t table_index = 0; table_index < binding_tables_.size(); ++table_index) {
        const std::string& binding_id = binding_tables_[table_index].id;
        const auto found = alias_by_id.find(binding_id);
        const std::string& env_name = found != alias_by_id.end() ? found->second : binding_id;
        JSValue facade = build_binding_facade(ctx_, table_index);
        if (JS_IsException(facade) ||
            JS_DefinePropertyValueStr(ctx_, module_worker_env_, env_name.c_str(), facade,
                                      JS_PROP_ENUMERABLE) < 0) {
            *error = "failed to attach binding facade to module worker env";
            return false;
        }
    }
    if (JS_FreezeObject(ctx_, module_worker_env_) < 0) {
        *error = "failed to freeze module worker env object";
        return false;
    }
    return true;
}

bool WorkerRuntime::load_application(std::string* error) {
    StartupGCWindow gc_window(ctx_);
    if (bundle_.empty()) {
        *error = "application bundle is empty";
        return false;
    }
    builtin_modules_.denied_module.clear();
    builtin_modules_.module_error.clear();
    JSValue module = JS_UNDEFINED;
    if (bundle_is_trusted_bytecode_) {
        const auto* image = bundle_.data();
        const size_t image_size = bundle_.size();
        if (ro_source_base_) {
            // Only use shared code after matching the complete trusted IPC payload.
            // The mapping outlives the runtime, including all lazy closures.
            size_t source_offset = 0;
            if (ro_source_len_ > image_size && image_size >= 8 &&
                std::memcmp(ro_source_base_, "QBC\0", 4) == 0) {
                if (std::memcmp(ro_source_base_, image, image_size) != 0) {
                    *error = "shared QBC image differs from trusted application bytecode";
                    return false;
                }
                image = reinterpret_cast<const uint8_t*>(ro_source_base_);
                source_offset = image_size;
                std::vector<uint8_t>().swap(bundle_);
            }
            QJS_SetImmutableSource(JS_GetRuntime(ctx_), ro_source_base_ + source_offset,
                                   ro_source_len_ - source_offset);
        }
        module =
            QJS_ReadLazyBytecode(ctx_, image, image_size, nullptr, nullptr, JS_READ_OBJ_BYTECODE);
        if (JS_IsException(module)) {
            const std::string exception = exception_string();
            if (!builtin_modules_.denied_module.empty()) {
                *error = std::string("application module resolution failed: "
                                     "ReferenceError: ") +
                         builtin_modules_.module_error;
            } else {
                *error = std::string("trusted application bytecode load failed: ") + exception;
            }
            return false;
        }
        if (JS_VALUE_GET_TAG(module) != JS_TAG_MODULE) {
            JS_FreeValue(ctx_, module);
            *error = "trusted application bytecode is not a module";
            return false;
        }
        TopLevelEvalFlagGuard top_level_guard(&in_user_top_level_eval_);

        JSModuleDef* definition = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(module));
        JSAtom module_name_atom = JS_GetModuleName(ctx_, definition);
        const char* module_name = JS_AtomToCString(ctx_, module_name_atom);
        const bool name_matches = module_name && bundle_name_ == module_name;
        if (module_name) {
            JS_FreeCString(ctx_, module_name);
        }
        JS_FreeAtom(ctx_, module_name_atom);
        if (!name_matches) {
            JS_FreeValue(ctx_, module);
            *error = "trusted application bytecode module name mismatch";
            return false;
        }
    } else {
        /*
             * QuickJS' lexer normally respects input_len, but some
             * end-of-input lookahead paths still expect a readable NUL
             * sentinel. The IPC payload is an exact-sized vector, so provide
             * that sentinel without including it in the source length.
             */
        const size_t source_size = bundle_.size();
        bundle_.push_back(0);
        module = JS_Eval(ctx_, reinterpret_cast<const char*>(&bundle_[0]), source_size,
                         bundle_name_.c_str(), JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    }
    if (JS_IsException(module)) {
        const std::string exception = exception_string();
        if (!builtin_modules_.denied_module.empty()) {
            *error = std::string("application module resolution failed: "
                                 "ReferenceError: ") +
                     builtin_modules_.module_error;
        } else {
            *error = std::string("application compile failed: ") + exception;
        }
        return false;
    }
    if (JS_ResolveModule(ctx_, module) < 0) {
        const std::string exception = exception_string();
        JS_FreeValue(ctx_, module);
        if (!builtin_modules_.denied_module.empty()) {
            *error = std::string("application module resolution failed: "
                                 "ReferenceError: ") +
                     builtin_modules_.module_error;
        } else {
            *error = std::string("application module resolution failed: ") + exception;
        }
        return false;
    }

    TopLevelEvalFlagGuard top_level_guard(&in_user_top_level_eval_);

    JSModuleDef* definition = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(module));
    JSValue evaluation = JS_EvalFunction(ctx_, JS_DupValue(ctx_, module));
    if (JS_IsException(evaluation)) {
        JS_FreeValue(ctx_, module);
        *error = std::string("application evaluation failed: ") + exception_string();
        return false;
    }
    drain_jobs();
    if (JS_PromiseState(ctx_, evaluation) == JS_PROMISE_REJECTED) {
        JSValue reason = JS_PromiseResult(ctx_, evaluation);
        *error = std::string("application evaluation rejected: ") + to_string(ctx_, reason);
        JS_FreeValue(ctx_, reason);
        JS_FreeValue(ctx_, evaluation);
        JS_FreeValue(ctx_, module);
        return false;
    }
    if (JS_PromiseState(ctx_, evaluation) == JS_PROMISE_PENDING) {
        *error = "application top-level await must settle without external I/O";
        JS_FreeValue(ctx_, evaluation);
        JS_FreeValue(ctx_, module);
        return false;
    }
    JS_FreeValue(ctx_, evaluation);

    JSValue module_namespace = JS_GetModuleNamespace(ctx_, definition);
    JSValue default_export = JS_GetPropertyStr(ctx_, module_namespace, "default");
    JSValue handler = JS_UNDEFINED;
    JSValue this_value = JS_UNDEFINED;
    if (JS_IsObject(default_export)) {
        JSValue candidate = JS_GetPropertyStr(ctx_, default_export, "fetch");
        if (JS_IsFunction(ctx_, candidate)) {
            handler = candidate;
            this_value = JS_DupValue(ctx_, default_export);
        } else {
            JS_FreeValue(ctx_, candidate);
        }
    }
    if (!JS_IsFunction(ctx_, handler)) {
        JS_FreeValue(ctx_, handler);
        handler = JS_GetPropertyStr(ctx_, module_namespace, "fetch");
        this_value = JS_UNDEFINED;
    }

    bool installed = false;
    if (JS_IsFunction(ctx_, handler)) {
        application_handler_ = JS_DupValue(ctx_, handler);
        application_handler_this_ = JS_DupValue(ctx_, this_value);
        installed = true;
    } else if (config_.service_worker_syntax_enabled && node_compat_ &&
               node_compat_->has_fetch_listeners()) {
        application_handler_ = node_compat_->get_service_worker_fetch_adapter(ctx_);
        application_handler_this_ = JS_UNDEFINED;
        installed = JS_IsFunction(ctx_, application_handler_) != 0;
    } else {
        *error = "application must export default.fetch or a named fetch function";
    }

    JS_FreeValue(ctx_, this_value);
    JS_FreeValue(ctx_, handler);
    JS_FreeValue(ctx_, default_export);
    JS_FreeValue(ctx_, module_namespace);
    JS_FreeValue(ctx_, module);
    if (installed) {
        // Module evaluation is a completed JavaScript task. Report its
        // deferred rejections before TJS_Run can dispatch already-due
        // timers, including handlers registered while the module ran.
        // Draining promise jobs alone lets such a timer erase the pending
        // rejection before either lifecycle event can be observed.
        PhaseGuard guard(this, WorkerPhase::kJS);
        tjs__execute_jobs(ctx_);
    }
    return installed;
}

void WorkerRuntime::drain_jobs() {
    if (runtime_ == NULL || TJS_AreRuntimeMicrotasksStopped(runtime_)) {
        return;
    }
    PhaseGuard guard(this, WorkerPhase::kJS);
    JSContext* job_ctx = NULL;
    while (!TJS_AreRuntimeMicrotasksStopped(runtime_) && JS_IsJobPending(JS_GetRuntime(ctx_))) {
        const int result = JS_ExecutePendingJob(JS_GetRuntime(ctx_), &job_ctx);
        if (result <= 0) {
            if (result == JS_JOB_TERMINAL_STOP) {
                TJS_StopRuntimeMicrotasks(runtime_);
            }
            if (diag_enabled_ && result < 0) {
                std::fprintf(stderr, "DRAIN EXCEPTION: %s\n", exception_string().c_str());
            }
            if (diag_enabled_) {
                std::fprintf(stderr, "DRAIN STOP result=%d jobs-pending=%d retained=%llu\n", result,
                             JS_IsJobPending(JS_GetRuntime(ctx_)) ? 1 : 0,
                             static_cast<unsigned long long>(retained_refs_));
            }
            break;
        }
    }
    // §7.4: the post-drain reclaim is deferred to the deadline tick
    // (callers set reclaim_pending_). Draining synchronously here
    // would reclaim while uv-loop timers that captured ctx_data at
    // creation (e.g. the abort path's setTimeout(reject, 0)) have
    // not fired yet, false-poisoning a clean cancellation.
    finish_connection_turns();
    if (inspector_.is_enabled() && !inspector_.is_paused() && !inspector_.in_interrupt_ipc_poll()) {
        inspector_.drain_pending_cdp_inboxes();
        inspector_.drain_deferred_runtime_frames();
        flush_output();
    }
}

std::string WorkerRuntime::exception_string() {
    JSValue exception = JS_GetException(ctx_);
    const std::string description = to_string(ctx_, exception);
    JSValue stack = JS_GetPropertyStr(ctx_, exception, "stack");
    const std::string stack_text = JS_IsUndefined(stack) ? std::string() : to_string(ctx_, stack);
    JS_FreeValue(ctx_, stack);
    JS_FreeValue(ctx_, exception);
    if (stack_text.empty()) {
        return description;
    }
    if (description.empty() || stack_text.find(description) != std::string::npos) {
        return stack_text;
    }
    return description + "\n" + stack_text;
}

void WorkerRuntime::poll_callback(uv_poll_t* handle, int status, int events) {
    WorkerRuntime* self = static_cast<WorkerRuntime*>(handle->data);
    if (status < 0) {
        self->shutdown();
        return;
    }
    if ((events & UV_READABLE) != 0) {
        self->read_input();
    }
    if ((events & UV_WRITABLE) != 0) {
        self->flush_output();
    }
}

bool WorkerRuntime::read_and_parse_ipc_nonblocking(size_t max_read_chunk, IpcReadMode mode) {
    const bool allow_shutdown = (mode != IpcReadMode::kInterruptPoll);
    const char* invalid_msg = (mode == IpcReadMode::kInspectorPausePump)
                                  ? "invalid IPC frame while paused"
                                  : "invalid IPC frame";
    for (;;) {
        size_t avail = 0;
        const size_t chunk = std::min(max_read_chunk, parser_.recommended_read_size());
        uint8_t* dst = parser_.prepare_write(chunk, &avail);
        if (!dst || avail == 0) {
            if (allow_shutdown) {
                shutdown();
                return false;
            }
            return true;
        }
        const ssize_t count =
#if defined(_WIN32)
            workerlet::win32::read_fd(fd_, dst, avail);
#else
            read(fd_, dst, avail);
#endif
        if (count > 0) {
            parser_.commit_write(static_cast<size_t>(count));
            if (mode == IpcReadMode::kEventLoop) {
                process_frames();
                if (shutting_down_) {
                    return false;
                }
            } else {
                workerlet::protocol::Frame frame;
                for (;;) {
                    const workerlet::protocol::ParseResult pr = parser_.next(&frame);
                    if (pr == workerlet::protocol::kParseNeedMore) {
                        if (mode == IpcReadMode::kInspectorPausePump) {
                            inspector_.maybe_flush_runtime_consumption_ack(true);
                        }
                        break;
                    }
                    if (pr == workerlet::protocol::kParseError) {
                        if (allow_shutdown) {
                            send_error(frame.request_id, invalid_msg);
                            flush_output();
                            shutdown();
                            return false;
                        }
                        return true;
                    }
                    if (!handle_frame(frame) && allow_shutdown) {
                        send_error(frame.request_id, invalid_msg);
                        flush_output();
                        shutdown();
                        return false;
                    }
                }
                if (shutting_down_) {
                    return false;
                }
            }
            continue;
        }
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return true;
        }
        if (allow_shutdown) {
            shutdown();
            return false;
        }
        return true;
    }
}

void WorkerRuntime::read_input() {
    PhaseGuard guard(this, WorkerPhase::kRead);
    (void)read_and_parse_ipc_nonblocking(64 * 1024, IpcReadMode::kEventLoop);
}

void WorkerRuntime::process_frames() {
    PhaseGuard guard(this, WorkerPhase::kProcess);
    for (;;) {
        const workerlet::protocol::ParseResult result = parser_.next(&incoming_frame_scratch_);
        if (result == workerlet::protocol::kParseNeedMore) {
            inspector_.maybe_flush_runtime_consumption_ack(true);
            return;
        }
        if (result == workerlet::protocol::kParseError || !handle_frame(incoming_frame_scratch_)) {
            send_error(incoming_frame_scratch_.request_id, "invalid IPC frame");
            flush_output();
            shutdown();
            return;
        }
    }
}

bool WorkerRuntime::handle_frame(const workerlet::protocol::Frame& frame) {
    if (frame.type >= workerlet::protocol::kInspectorConfig &&
        frame.type <= workerlet::protocol::kInspectorMessage) {
        if (!inspector_.is_enabled()) {
            return false;
        }
        if (frame.type == workerlet::protocol::kInspectorConfig) {
            // kInspectorConfig (29) is valid only once during startup before READY.
            return false;
        }
        if (frame.type == workerlet::protocol::kInspectorControl) {
            return inspector_.handle_control(frame);
        }
        return inspector_.handle_message(frame);
    }
    if (inspector_.is_enabled() && (inspector_.is_paused() || inspector_.in_interrupt_ipc_poll()) &&
        !inspector_.is_shutdown_prepared()) {
        return inspector_.defer_runtime_frame(frame);
    }
    if (binding_shutdown_in_progress_) {
        // Ignore late in-flight frames or duplicate SHUTDOWN once graceful
        // Binding onShutdown teardown has already begun; Host EOF still
        // aborts immediately in read_input().
        return true;
    }
    const bool ok = dispatch_runtime_frame(frame);
    if (ok && inspector_.is_enabled() && ready_sent_ &&
        frame.type != workerlet::protocol::kShutdown) {
        inspector_.account_runtime_frame_consumed(frame);
    }
    return ok;
}

bool WorkerRuntime::dispatch_runtime_frame(const workerlet::protocol::Frame& frame) {
    // The worker now shares the endpoint state and native queue core.
    // READY remains carriage-only until the JS connection owner and
    // network adapters are complete; an unnegotiated channel/Upgrade
    // frame is rejected here before it can create an HTTP request.
    workerlet::ChannelRegistry::ApplyResult channel_result;
    if (channels_) {
        channel_result = channels_->receive(frame, true);
        if (!channel_result.accepted)
            return false;
        if (frame.type >= workerlet::protocol::kChannelOpen &&
            frame.type <= workerlet::protocol::kConnectionLifetime) {
            const bool ok = handle_channel_frame(frame, channel_result);
            if (ok && !shutting_down_ && (!is_timer_idle() || diag_enabled_)) {
                ensure_deadline_timer_armed();
            }
            return ok;
        }
    }
    bool ok = false;
    switch (frame.type) {
    case workerlet::protocol::kRequestHead:
        if (inspector_.is_shutdown_prepared()) {
            // Deferred or late kRequestHead after op = 5: record terminal
            // without dispatching new fetch().
            remember_terminal(frame.request_id);
            return true;
        }
        ok = begin_request(frame);
        break;
    case workerlet::protocol::kRequestBody:
        ok = inspector_.is_shutdown_prepared() ? true : request_body(frame);
        break;
    case workerlet::protocol::kRequestEnd:
        ok = inspector_.is_shutdown_prepared() ? true : end_request(frame.request_id);
        break;
    case workerlet::protocol::kWindowUpdate:
        ok = inspector_.is_shutdown_prepared() ? true : add_response_credit(frame);
        break;
    case workerlet::protocol::kCancel:
        ok = cancel_request(frame.request_id);
        break;
    case workerlet::protocol::kMemoryMetricsRequest:
        ok = send_memory_metrics(frame);
        break;
    case workerlet::protocol::kShutdown:
        begin_graceful_shutdown();
        return true;
    default:
        return false;
    }
    if (ok && !shutting_down_ && (!is_timer_idle() || diag_enabled_)) {
        ensure_deadline_timer_armed();
    }
    return ok;
}

uint64_t WorkerRuntime::nonnegative_metric(int64_t value) {
    return value < 0 ? 0 : static_cast<uint64_t>(value);
}

bool WorkerRuntime::send_memory_metrics(const workerlet::protocol::Frame& request) {
    if (request.request_id != 0 || !request.payload.empty()) {
        return false;
    }
    // Input silence does not acknowledge cancellation or the token GC
    // already scheduled for the next deadline tick. Do not snapshot that
    // transient heap before its ordinary reclaim round has run. This does
    // not force an extra GC, await live work, or extend any token deadline.
    if (reclaim_pending_) {
        if (pending_memory_metrics_ == std::numeric_limits<uint64_t>::max()) {
            return false;
        }
        ++pending_memory_metrics_;
        ensure_deadline_timer_armed();
        return true;
    }
    return write_memory_metrics();
}

bool WorkerRuntime::write_memory_metrics() {
    if (gc_skipped_since_settle_) {
        gc_skipped_since_settle_ = false;
        JS_RunGC(JS_GetRuntime(ctx_));
    }
    JSMemoryUsage usage;
    std::memset(&usage, 0, sizeof(usage));
    JS_ComputeMemoryUsage(JS_GetRuntime(ctx_), &usage);

    workerlet::protocol::Frame response;
    response.type = workerlet::protocol::kMemoryMetricsResponse;
    response.flags = 0;
    response.request_id = 0;
    workerlet::protocol::append_u32(&response.payload, WORKERLET_MEMORY_METRICS_VERSION);
    const int64_t fields[] = {
        usage.malloc_size,       usage.malloc_limit,        usage.memory_used_size,
        usage.atom_count,        usage.atom_size,           usage.str_count,
        usage.str_size,          usage.obj_count,           usage.obj_size,
        usage.prop_count,        usage.prop_size,           usage.shape_count,
        usage.shape_size,        usage.js_func_count,       usage.js_func_size,
        usage.js_func_code_size, usage.binary_object_count, usage.binary_object_size};
    for (size_t index = 0; index < sizeof(fields) / sizeof(fields[0]); ++index) {
        workerlet::protocol::append_u64(&response.payload, nonnegative_metric(fields[index]));
    }
    return queue_output(response);
}

// 0 = invalid token byte, 1 = lowercase/non-alpha token byte, 2 = uppercase 'A'..'Z'.
uint8_t WorkerRuntime::canonical_header_token_class(unsigned char c) {
    static const uint8_t kTable[256] = {
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, // 0x00..0x0f
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, // 0x10..0x1f
        0, 1, 0, 1, 1, 1, 1, 1, 0, 0, 1, 1, 0, 1, 1, 0, // 0x20..0x2f (!#$%&'*+-.)
        1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, // 0x30..0x3f (0-9)
        0, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, // 0x40..0x4f (A-O)
        2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 0, 0, 0, 1, 1, // 0x50..0x5f (P-Z^_)
        1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, // 0x60..0x6f (`a-o)
        1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 1, 0, 1, 0, // 0x70..0x7f (p-z|~)
    };
    return kTable[c];
}

bool WorkerRuntime::populate_canonical_request_headers(
    const std::vector<workerlet::WorkerRequestHeaderView>& views, workerlet::HeaderBagData* bag) {
    if (views.empty()) {
        return true;
    }
    bag->entries.reserve(views.size());
    char lower_stack[128];
    std::string lower_heap;
    for (size_t i = 0; i < views.size(); ++i) {
        const workerlet::WorkerSlice raw_name = views[i].name;
        const workerlet::WorkerSlice raw_value = views[i].value;
        if (raw_name.empty()) {
            return false;
        }
        uint8_t name_class_or = 0;
        for (size_t k = 0; k < raw_name.size(); ++k) {
            const uint8_t cls =
                canonical_header_token_class(static_cast<unsigned char>(raw_name[k]));
            if (cls == 0) {
                return false;
            }
            name_class_or |= cls;
        }
        for (size_t k = 0; k < raw_value.size(); ++k) {
            const unsigned char c = static_cast<unsigned char>(raw_value[k]);
            if (!(c == '\t' || (c >= 0x20 && c <= 0x7e))) {
                return false;
            }
        }
        workerlet::HeaderSlice name_view(raw_name.data(), raw_name.size());
        if ((name_class_or & 2u) != 0) {
            if (raw_name.size() <= sizeof(lower_stack)) {
                for (size_t k = 0; k < raw_name.size(); ++k) {
                    const char ch = raw_name[k];
                    lower_stack[k] =
                        (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch;
                }
                name_view = workerlet::HeaderSlice(lower_stack, raw_name.size());
            } else {
                lower_heap.resize(raw_name.size());
                for (size_t k = 0; k < raw_name.size(); ++k) {
                    const char ch = raw_name[k];
                    lower_heap[k] =
                        (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch;
                }
                name_view = lower_heap;
            }
        }
        size_t begin = 0;
        size_t end = raw_value.size();
        while (begin < end && (raw_value[begin] == ' ' || raw_value[begin] == '\t')) {
            ++begin;
        }
        while (end > begin && (raw_value[end - 1] == ' ' || raw_value[end - 1] == '\t')) {
            --end;
        }
        bag->append_normalized(
            name_view, workerlet::HeaderSlice(raw_value.data() + begin, end - begin), false);
    }
    return true;
}

bool WorkerRuntime::begin_request(const workerlet::protocol::Frame& frame) {
    if (poisoned_) {
        // §7.4: reject new RequestHead frames. The error terminal plus
        // the pending EXIT makes the host treat the worker as a
        // capacity drop and replace it.
        send_error(frame.request_id, "worker poisoned");
        return true;
    }
    if (responses_.find(frame.request_id) != responses_.end() ||
        responses_.size() >= config_.max_inflight ||
        published_tail_groups_.contains(frame.request_id)) {
        return false;
    }
    workerlet::WorkerRequestHeadView decoded;
    std::string decode_error;
    if (!workerlet::decode_worker_request_head_views(frame, config_.max_header_bytes, &decoded,
                                                     &request_header_views_scratch_,
                                                     &decode_error)) {
        return false;
    }

    const bool is_get =
        decoded.method.size() == 3 && std::memcmp(decoded.method.data(), "GET", 3) == 0;
    const bool is_head =
        decoded.method.size() == 4 && std::memcmp(decoded.method.data(), "HEAD", 4) == 0;

    workerlet::HeaderBagData* bag = workerlet::HeaderBagData::create();
    const bool canonical_ascii =
        populate_canonical_request_headers(request_header_views_scratch_, bag);
    const bool fast_bodyless_dispatch = canonical_ascii && (is_get || is_head);

    workerlet::HeaderBagData* fast_bag = nullptr;
    JSValue headers = JS_UNDEFINED;
    if (canonical_ascii) {
        if (fast_bodyless_dispatch) {
            fast_bag = bag;
        } else {
            headers = workerlet::wrap_header_bag(ctx_, bag);
        }
    } else {
        bag->release();
        headers = JS_NewArray(ctx_);
        for (size_t i = 0; i < request_header_views_scratch_.size(); ++i) {
            const workerlet::WorkerSlice raw_name = request_header_views_scratch_[i].name;
            const workerlet::WorkerSlice raw_value = request_header_views_scratch_[i].value;
            JSValue name_val = JS_NewStringLen(ctx_, raw_name.data(), raw_name.size());
            JSValue val_val = JS_NewStringLen(ctx_, raw_value.data(), raw_value.size());
            JS_SetPropertyUint32(ctx_, headers, static_cast<uint32_t>(i * 2), name_val);
            JS_SetPropertyUint32(ctx_, headers, static_cast<uint32_t>(i * 2 + 1), val_val);
        }
    }

    const uint64_t now = uv_hrtime();
    const uint64_t timeout_ns = config_.timeout_ms > std::numeric_limits<uint64_t>::max() / 1000000u
                                    ? std::numeric_limits<uint64_t>::max()
                                    : config_.timeout_ms * 1000000u;
    const uint64_t deadline_ns = timeout_ns > std::numeric_limits<uint64_t>::max() - now
                                     ? std::numeric_limits<uint64_t>::max()
                                     : now + timeout_ns;
    // WP-02 §6.2: the token is created here, before the bridge runs,
    // and the bridge executes inside the token scope — the handler's
    // first Promise reaction is enqueued by the bridge call itself and
    // must capture the token. Never defer this to a JS-side enter.
    RequestToken* token = acquire_token(next_token_generation_++, frame.request_id, deadline_ns);
    token->registered = true;
    token_registry_[token->generation] = token;
    http_tokens_by_request_id_[token->request_id] = token;
    // Registry owner ref, balanced by the final release_token; keeps
    // retained_refs_ == sum(refs) over live tokens (reaches zero on
    // a clean worker exit).
    retained_refs_ += 1;
    // §6.2: the ResponseState holds an owner reference. Without this
    // retain, the post-drain reclaim sees refs==1 (registry only) once
    // the chain jobs release, frees the token while the response entry
    // still points at it, and the next transport touch (e.g. the
    // deadline tick) is a use-after-free.
    retain_token(token);
    ResponseState& inserted_state = responses_[frame.request_id];
    inserted_state.upgrade_channel_id = decoded.upgrade_channel_id;
    inserted_state.t_begin_ns = diag_enabled_ ? now : 0;
    inserted_state.credit = config_.initial_window;
    // Bodyless requests (kFlagRequestEnd): no request-direction credit
    // and the request direction ends immediately, exactly as if the
    // request-end frame had been processed.
    inserted_state.request_credit = decoded.bodyless ? 0 : config_.initial_window;
    inserted_state.request_ended = decoded.bodyless;
    inserted_state.has_js_state = !fast_bodyless_dispatch;
    inserted_state.deadline_ns = deadline_ns;
    inserted_state.token = token;

    bool called = false;
    if (fast_bodyless_dispatch) {
        JSValue id_val = JS_NewBigUint64(ctx_, frame.request_id);
        JSValue url_val = JS_NewStringLen(ctx_, decoded.url.data(), decoded.url.size());
        workerlet::IncomingRequestSignal* signal_handle = nullptr;
        JSValue req_val = workerlet::create_incoming_bodyless_request(
            ctx_, url_val, is_head, fast_bag, id_val, &signal_handle);
        JS_FreeValue(ctx_, url_val);
        if (!JS_IsException(req_val)) {
            if (signal_handle != nullptr) {
                signal_handle->attach(frame.request_id, this,
                                      &WorkerRuntime::on_incoming_request_gc);
                inserted_state.fast_request_signal = signal_handle;
            }
            RequestToken* saved_token = current_token_;
            current_token_ = token;
            JSValue saved_als = JS_SwapAsyncLocalSnapshot(ctx_, JS_UNDEFINED);
            if (config_.module_worker_present) {
                JSValue ctx_obj = create_execution_context(frame.request_id, token->generation);
                if (!JS_IsException(ctx_obj)) {
                    JSValue job_args[3] = {id_val, req_val, ctx_obj};
                    called = JS_EnqueueJob(ctx_, dispatch_request_job, 3, job_args) >= 0;
                    JS_FreeValue(ctx_, ctx_obj);
                }
            } else {
                JSValue job_args[2] = {id_val, req_val};
                called = JS_EnqueueJob(ctx_, dispatch_request_job, 2, job_args) >= 0;
            }
            JS_FreeValue(ctx_, JS_SwapAsyncLocalSnapshot(ctx_, saved_als));
            current_token_ = saved_token;
            if (!called) {
                if (inserted_state.fast_request_signal != nullptr) {
                    inserted_state.fast_request_signal->mark_settled();
                    inserted_state.fast_request_signal = nullptr;
                }
                JS_FreeValue(ctx_, JS_GetException(ctx_));
            }
        } else {
            JS_FreeValue(ctx_, JS_GetException(ctx_));
        }
        JS_FreeValue(ctx_, req_val);
        JS_FreeValue(ctx_, id_val);
    } else {
        const int flags = (decoded.bodyless ? 1 : 0) | (canonical_ascii ? 2 : 0);
        if (config_.module_worker_present) {
            JSValue ctx_obj = create_execution_context(frame.request_id, token->generation);
            if (JS_IsException(ctx_obj)) {
                JS_FreeValue(ctx_, JS_GetException(ctx_));
                JS_FreeValue(ctx_, headers);
                called = false;
            } else {
                JSValue arguments[9] = {
                    JS_DupValue(ctx_, application_handler_),
                    JS_DupValue(ctx_, application_handler_this_),
                    JS_NewBigUint64(ctx_, frame.request_id),
                    JS_NewStringLen(ctx_, decoded.method.data(), decoded.method.size()),
                    JS_NewStringLen(ctx_, decoded.url.data(), decoded.url.size()),
                    headers,
                    JS_NewInt32(ctx_, flags),
                    JS_DupValue(ctx_, module_worker_env_),
                    ctx_obj,
                };
                RequestToken* saved_token = current_token_;
                current_token_ = token;
                JSValue saved_als = JS_SwapAsyncLocalSnapshot(ctx_, JS_UNDEFINED);
                called = call_bridge(begin_request_, 9, arguments);
                JS_FreeValue(ctx_, JS_SwapAsyncLocalSnapshot(ctx_, saved_als));
                current_token_ = saved_token;
                for (size_t i = 0; i < 9; ++i) {
                    JS_FreeValue(ctx_, arguments[i]);
                }
            }
        } else {
            JSValue arguments[7] = {
                JS_DupValue(ctx_, application_handler_),
                JS_DupValue(ctx_, application_handler_this_),
                JS_NewBigUint64(ctx_, frame.request_id),
                JS_NewStringLen(ctx_, decoded.method.data(), decoded.method.size()),
                JS_NewStringLen(ctx_, decoded.url.data(), decoded.url.size()),
                headers,
                JS_NewInt32(ctx_, flags),
            };
            RequestToken* saved_token = current_token_;
            current_token_ = token;
            JSValue saved_als = JS_SwapAsyncLocalSnapshot(ctx_, JS_UNDEFINED);
            called = call_bridge(begin_request_, 7, arguments);
            JS_FreeValue(ctx_, JS_SwapAsyncLocalSnapshot(ctx_, saved_als));
            current_token_ = saved_token;
            for (size_t i = 0; i < 7; ++i) {
                JS_FreeValue(ctx_, arguments[i]);
            }
        }
    }
    if (called && !decoded.bodyless) {
        // Bodyless requests get no request-direction window update.
        send_window_update(frame.request_id, config_.initial_window);
    }
    if (called && decoded.bodyless && fail_request_end_bridge_) {
        // Preserve test injection for worker_bodyless_end_failure.
        return false;
    }
    return called;
}

bool WorkerRuntime::request_body(const workerlet::protocol::Frame& frame) {
    if (frame.request_id == 0) {
        return false;
    }
    ResponseMap::iterator state = responses_.find(frame.request_id);
    if (state == responses_.end()) {
        // A late request-body frame for a request whose response already
        // ended is an idempotent no-op (see remember_terminal); ids that
        // never existed still fail closed.
        return is_terminal(frame.request_id);
    }
    if (state->second.request_ended || frame.payload.size() > state->second.request_credit) {
        return false;
    }
    state->second.request_credit -= frame.payload.size();
    JSValue arguments[2] = {
        JS_NewBigUint64(ctx_, frame.request_id),
        JS_NewUint8ArrayCopy(ctx_, frame.payload.empty() ? NULL : &frame.payload[0],
                             frame.payload.size()),
    };
    // Request-direction bridges run in the token scope too: their
    // promise reactions are request identity.
    RequestToken* saved_token = current_token_;
    current_token_ = state->second.token;
    const bool called = call_bridge(request_chunk_, 2, arguments);
    current_token_ = saved_token;
    JS_FreeValue(ctx_, arguments[1]);
    JS_FreeValue(ctx_, arguments[0]);
    return called;
}

bool WorkerRuntime::end_request(uint64_t id) {
    if (id == 0) {
        return false;
    }
    ResponseMap::iterator state = responses_.find(id);
    if (state == responses_.end()) {
        // A late request-end for a request whose response already ended
        // is an idempotent no-op (see remember_terminal); ids that never
        // existed still fail closed.
        return is_terminal(id);
    }
    if (state->second.request_ended) {
        return false;
    }
    state->second.request_ended = true;
    if (!state->second.has_js_state) {
        return true;
    }
    RequestToken* saved_token = current_token_;
    current_token_ = state->second.token;
    const bool called = call_id_bridge(request_end_, id);
    current_token_ = saved_token;
    return called;
}

bool WorkerRuntime::call_id_bridge(JSValue function, uint64_t id) {
    if (id == 0) {
        return false;
    }
    JSValue argument = JS_NewBigUint64(ctx_, id);
    const bool result = call_bridge(function, 1, &argument);
    JS_FreeValue(ctx_, argument);
    return result;
}

bool WorkerRuntime::call_bridge(JSValue function, int argc, JSValue* argv) {
    const uint64_t t0 = diag_enabled_ ? uv_hrtime() : 0;
    // NC-P1-2: clear ambient ALS snapshot across host->JS bridge entry points
    // (request chunks, cancels, upgrade/channel callbacks) so no unrelated
    // AsyncLocalStorage store leaks into another request's callback.
    JSValue saved_als = JS_SwapAsyncLocalSnapshot(ctx_, JS_UNDEFINED);
    JSValue result = JS_Call(ctx_, function, JS_UNDEFINED, argc, argv);
    JS_FreeValue(ctx_, JS_SwapAsyncLocalSnapshot(ctx_, saved_als));
    if (diag_enabled_) {
        bridge_calls_ += 1;
        bridge_us_ += uv_hrtime() - t0;
        if (bridge_calls_ % 500 == 0) {
            std::fprintf(stderr, "BRIDGE calls=%llu avg_us=%.1f\n",
                         static_cast<unsigned long long>(bridge_calls_),
                         static_cast<double>(bridge_us_) / bridge_calls_ / 1000.0);
        }
    }
    if (JS_IsHardUnwindActive(JS_GetRuntime(ctx_))) {
        JS_FreeValue(ctx_, result);
        JSHardUnwindDiag diag;
        std::memset(&diag, 0, sizeof(diag));
        diag.line_num = -1;
        diag.col_num = -1;
        (void)JS_ConsumeHardUnwindException(ctx_, &diag);
        (void)user_job_hard_unwind_hook(ctx_, current_token_, &diag, this);
        return false;
    }
    if (JS_IsException(result)) {
        // §7.5: a poisoned worker must not emit identity-0 events; the
        // poison exit path owns all diagnostics.
        if (!poisoned_) {
            send_error(0, exception_string());
        }
        return false;
    }
    JS_FreeValue(ctx_, result);
    return true;
}

JSValue WorkerRuntime::create_execution_context_for_sw(uint64_t request_id, uint64_t generation) {
    return create_execution_context(request_id, generation);
}

JSValue WorkerRuntime::invoke_execution_context_wait_until(JSContext* ctx, JSValueConst exec_ctx,
                                                           int argc, JSValueConst* argv) {
    return js_execution_context_wait_until(ctx, exec_ctx, argc, argv);
}

bool WorkerRuntime::mount_service_worker_global_bindings(JSContext* ctx, JSValue global,
                                                         std::string* error) {
    std::map<std::string, std::string> alias_by_id;
    for (const std::pair<std::string, std::string>& entry :
         config_.module_worker.binding_env_entries) {
        alias_by_id[entry.first] = entry.second;
    }
    for (size_t table_index = 0; table_index < binding_tables_.size(); ++table_index) {
        const std::string& binding_id = binding_tables_[table_index].id;
        const auto found = alias_by_id.find(binding_id);
        const std::string& env_name = found != alias_by_id.end() ? found->second : binding_id;
        JSAtom prop_atom = JS_NewAtomLen(ctx, env_name.data(), env_name.size());
        if (prop_atom == JS_ATOM_NULL) {
            if (JS_HasException(ctx)) {
                JS_FreeValue(ctx, JS_GetException(ctx));
            }
            if (error) {
                *error = "failed to allocate global Binding property name";
            }
            return false;
        }
        // RA-P2-1: Check the full prototype chain (JS_HasProperty) so a Binding envName
        // cannot shadow inherited EventTarget.prototype methods (addEventListener, etc.).
        const int has_prop = JS_HasProperty(ctx, global, prop_atom);
        if (has_prop < 0) {
            JS_FreeAtom(ctx, prop_atom);
            if (JS_HasException(ctx)) {
                JS_FreeValue(ctx, JS_GetException(ctx));
            }
            if (error) {
                *error = "failed to inspect global property '" + env_name + "'";
            }
            return false;
        }
        if (has_prop > 0) {
            JS_FreeAtom(ctx, prop_atom);
            if (error) {
                *error = "service_worker_syntax cannot mount global binding '" + env_name +
                         "': collides with existing global property";
            }
            return false;
        }
        JSValue facade = build_binding_facade(ctx, table_index);
        if (JS_IsException(facade)) {
            JS_FreeAtom(ctx, prop_atom);
            JS_FreeValue(ctx, JS_GetException(ctx));
            if (error) {
                *error = "failed to construct global Binding facade for '" + env_name + "'";
            }
            return false;
        }
        const int rc = JS_DefinePropertyValue(ctx, global, prop_atom, facade, 0);
        JS_FreeAtom(ctx, prop_atom);
        if (rc < 0) {
            if (JS_HasException(ctx)) {
                JS_FreeValue(ctx, JS_GetException(ctx));
            }
            if (error) {
                *error = "failed to mount read-only global Binding facade '" + env_name + "'";
            }
            return false;
        }
    }
    return true;
}

TJSRuntime* WorkerRuntime::find_binding_tjs_runtime_by_ctx(JSContext* ctx) const {
    for (size_t i = 0; i < binding_tables_.size(); ++i) {
        if (binding_tables_[i].ctx == ctx) {
            return binding_tables_[i].runtime;
        }
    }
    return NULL;
}

void WorkerRuntime::fail_request_hard_terminated(uint64_t request_id, const std::string& reason,
                                                 uint32_t error_flags) {
    if (request_id == 0) {
        return;
    }
    ResponseMap::iterator it = responses_.find(request_id);
    if (it != responses_.end()) {
        RequestToken* tok = it->second.token;
        if (tok != NULL) {
            tok->http_failed_hard = true;
            cancel_binding_calls_for_owner(request_id, io_context_identity(tok));
        } else {
            cancel_all_binding_calls_for_request(request_id);
        }
        if (config_.module_worker_present) {
            if (TailGroup* pub = published_tail_groups_.find_ptr(request_id)) {
                if (pub->awaiting_http_terminal) {
                    terminate_published_tail(request_id, workerlet::protocol::kTailCancelled);
                }
            } else {
                drop_candidate_tail_silent(request_id);
            }
        }
        if (!it->second.settled) {
            const bool debugger_terminated =
                inspector_.is_enabled() && ready_sent_ && !shutting_down_ &&
                !inspector_.is_shutdown_prepared() &&
                (error_flags & workerlet::protocol::kErrorFlagTimeout) == 0 &&
                reason == "execution terminated";
            send_error(request_id, reason, error_flags, debugger_terminated);
            if (config_.module_worker_present && tok != NULL) {
                finalize_invocation(tok, request_id);
            } else if (tok) {
                request_reclaim(tok);
            }
            flush_output();
        }
    } else if (!config_.module_worker_present) {
        cancel_all_binding_calls_for_request(request_id);
    }
}

bool WorkerRuntime::map_borrowed_source(std::string* error) {
    static constexpr uint64_t kMaxBorrowedSourceBytes = 16ULL * 1024ULL * 1024ULL;
    if (borrowed_source_handle_ < 0) {
        return true;
    }
    if (borrowed_source_size_ == 0 || borrowed_source_size_ > kMaxBorrowedSourceBytes) {
        release_borrowed_source();
        if (error != nullptr) {
            *error = "borrowed source size out of range";
        }
        return false;
    }
#if defined(_WIN32)
    HANDLE handle = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(borrowed_source_handle_));
    borrowed_source_handle_ = -1;
    void* writable_probe = MapViewOfFile(handle, FILE_MAP_WRITE, 0, 0, 0);
    if (writable_probe != NULL) {
        UnmapViewOfFile(writable_probe);
        CloseHandle(handle);
        if (error != nullptr) {
            *error = "borrowed source handle must be read-only";
        }
        return false;
    }
    void* view =
        MapViewOfFile(handle, FILE_MAP_READ, 0, 0, static_cast<SIZE_T>(borrowed_source_size_));
    CloseHandle(handle);
    if (view == nullptr) {
        if (error != nullptr) {
            *error = "MapViewOfFile failed";
        }
        return false;
    }
    MEMORY_BASIC_INFORMATION mbi;
    std::memset(&mbi, 0, sizeof(mbi));
    if (VirtualQuery(view, &mbi, sizeof(mbi)) != sizeof(mbi) || mbi.State != MEM_COMMIT ||
        mbi.Protect != PAGE_READONLY ||
        mbi.RegionSize < static_cast<SIZE_T>(borrowed_source_size_)) {
        UnmapViewOfFile(view);
        if (error != nullptr) {
            *error = "borrowed source mapping failed read-only commit verification";
        }
        return false;
    }
    ro_source_base_ = static_cast<const char*>(view);
    ro_source_len_ = static_cast<size_t>(borrowed_source_size_);
    return true;
#else
    const int source_fd = static_cast<int>(borrowed_source_handle_);
    borrowed_source_handle_ = -1;
    const int flags = fcntl(source_fd, F_GETFL);
    if (flags < 0 || (flags & O_ACCMODE) != O_RDONLY) {
        close(source_fd);
        if (error != nullptr) {
            *error = "borrowed source descriptor must be O_RDONLY";
        }
        return false;
    }
    struct stat st;
    if (fstat(source_fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        static_cast<uint64_t>(st.st_size) != borrowed_source_size_) {
        close(source_fd);
        if (error != nullptr) {
            *error = "borrowed source descriptor size/type mismatch";
        }
        return false;
    }
    void* mapped = mmap(nullptr, static_cast<size_t>(borrowed_source_size_), PROT_READ, MAP_SHARED,
                        source_fd, 0);
    close(source_fd);
    if (mapped == MAP_FAILED) {
        if (error != nullptr) {
            *error = std::string("mmap failed: ") + std::strerror(errno);
        }
        return false;
    }
    ro_source_base_ = static_cast<const char*>(mapped);
    ro_source_len_ = static_cast<size_t>(borrowed_source_size_);
    return true;
#endif
}

void WorkerRuntime::release_borrowed_source() {
    if (ro_source_base_ != nullptr && ro_source_len_ > 0) {
#if defined(_WIN32)
        UnmapViewOfFile(ro_source_base_);
#else
        munmap(const_cast<char*>(ro_source_base_), ro_source_len_);
#endif
        ro_source_base_ = nullptr;
        ro_source_len_ = 0;
    }
    if (borrowed_source_handle_ >= 0) {
#if defined(_WIN32)
        CloseHandle(reinterpret_cast<HANDLE>(static_cast<uintptr_t>(borrowed_source_handle_)));
#else
        close(static_cast<int>(borrowed_source_handle_));
#endif
        borrowed_source_handle_ = -1;
    }
}

void WorkerRuntime::close_tls_ca_handle() {
    if (tls_ca_handle_ >= 0) {
#if defined(_WIN32)
        CloseHandle(reinterpret_cast<HANDLE>(static_cast<uintptr_t>(tls_ca_handle_)));
#else
        close(static_cast<int>(tls_ca_handle_));
#endif
        tls_ca_handle_ = -1;
    }
}

bool WorkerRuntime::preload_tls_ca_bundle(std::string* error) {
    static constexpr size_t kMaxTlsCaBundleBytes = 4U * 1024U * 1024U;
    if (config_.tls_ca_bundle_path.empty()) {
        close_tls_ca_handle();
        return true;
    }
    std::vector<uint8_t> pem;
#if defined(_WIN32)
    HANDLE h = INVALID_HANDLE_VALUE;
    if (tls_ca_handle_ >= 0) {
        h = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(tls_ca_handle_));
        tls_ca_handle_ = -1;
    } else {
        std::wstring wide_path;
        if (!workerlet::win32::utf8_to_wide(config_.tls_ca_bundle_path, &wide_path) ||
            wide_path.empty()) {
            if (error != nullptr) {
                *error = "invalid UTF-8 in TLS CA bundle path";
            }
            return false;
        }
        h = CreateFileW(wide_path.c_str(), GENERIC_READ,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                        FILE_ATTRIBUTE_NORMAL, NULL);
    }
    if (h == INVALID_HANDLE_VALUE) {
        if (error != nullptr) {
            *error = "cannot open TLS CA bundle";
        }
        return false;
    }
    uint8_t chunk[16384];
    for (;;) {
        DWORD n = 0;
        if (!ReadFile(h, chunk, sizeof(chunk), &n, NULL)) {
            CloseHandle(h);
            if (error != nullptr) {
                *error = "cannot read TLS CA bundle";
            }
            return false;
        }
        if (n == 0) {
            break;
        }
        if (pem.size() + static_cast<size_t>(n) > kMaxTlsCaBundleBytes) {
            CloseHandle(h);
            if (error != nullptr) {
                *error = "TLS CA bundle exceeds 4 MiB limit";
            }
            return false;
        }
        pem.insert(pem.end(), chunk, chunk + n);
    }
    CloseHandle(h);
#else
    close_tls_ca_handle();
    const int fd = open(config_.tls_ca_bundle_path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) {
        if (error != nullptr) {
            *error = std::string("cannot open TLS CA bundle: ") + std::strerror(errno);
        }
        return false;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        if (error != nullptr) {
            *error = "TLS CA bundle must be a regular file";
        }
        return false;
    }
    uint8_t chunk[16384];
    for (;;) {
        const ssize_t n = read(fd, chunk, sizeof(chunk));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            const int saved = errno;
            close(fd);
            if (error != nullptr) {
                *error = std::string("cannot read TLS CA bundle: ") + std::strerror(saved);
            }
            return false;
        }
        if (n == 0) {
            break;
        }
        if (pem.size() + static_cast<size_t>(n) > kMaxTlsCaBundleBytes) {
            close(fd);
            if (error != nullptr) {
                *error = "TLS CA bundle exceeds 4 MiB limit";
            }
            return false;
        }
        pem.insert(pem.end(), chunk, chunk + n);
    }
    close(fd);
#endif
    if (pem.empty()) {
        if (error != nullptr) {
            *error = "TLS CA bundle is empty";
        }
        return false;
    }
    tls_ca_pem_blob_.swap(pem);
    return true;
}

} // namespace worker
} // namespace workerlet

int workerlet_run_worker(int ipc_fd, int network_namespace_fd) {
    return workerlet_run_worker(ipc_fd, network_namespace_fd, -1, 0, -1, nullptr);
}

int workerlet_run_worker(int ipc_fd, int network_namespace_fd, const WorkerCoreIo* io) {
    return workerlet_run_worker(ipc_fd, network_namespace_fd, -1, 0, -1, io);
}

int workerlet_run_worker(int ipc_fd, int network_namespace_fd, int64_t borrowed_source_handle,
                         uint64_t borrowed_source_size, const WorkerCoreIo* io) {
    return workerlet_run_worker(ipc_fd, network_namespace_fd, borrowed_source_handle,
                                borrowed_source_size, -1, io);
}

int workerlet_run_worker(int ipc_fd, int network_namespace_fd, int64_t borrowed_source_handle,
                         uint64_t borrowed_source_size, int64_t tls_ca_handle,
                         const WorkerCoreIo* io) {
    workerlet::worker::WorkerRuntime runtime(ipc_fd, network_namespace_fd, borrowed_source_handle,
                                             borrowed_source_size, tls_ca_handle, io);
    return runtime.run();
}
