#include "worker/worker_runtime_internal.h"

namespace workerlet {
namespace worker {

uint64_t WorkerRuntime::allocate_binding_call_id() {
    return binding_call_id_allocator_.allocate_ordinary(
        pending_binding_calls_.size(),
        [this](uint64_t id) { return pending_binding_calls_.count(id) != 0; });
}

uint64_t WorkerRuntime::allocate_synth_cdp_call_id() {
    return binding_call_id_allocator_.allocate_synth(
        inspector_.active_synth_eval_scope_count(),
        [this](uint64_t id) { return inspector_.is_active_synth_eval_scope(id); });
}

JSValue WorkerRuntime::binding_facade_call(JSContext* ctx, JSValueConst this_val, int argc,
                                           JSValueConst* argv, int magic, JSValueConst* func_data) {
    (void)this_val;
    WorkerRuntime* self = g_worker;
    if (self == NULL || func_data == NULL) {
        return JS_ThrowInternalError(ctx, "worker is not available");
    }
    int table_index = -1;
    if (JS_ToInt32(ctx, &table_index, func_data[0]) != 0 || table_index < 0 ||
        static_cast<size_t>(table_index) >= self->binding_tables_.size()) {
        return JS_ThrowInternalError(ctx, "binding facade is corrupt");
    }
    const size_t method_index = static_cast<size_t>(magic);
    const BindingRuntimeMethodTable& table = self->binding_tables_[table_index];
    if (method_index >= table.method_names.size()) {
        return JS_ThrowInternalError(ctx, "binding method is corrupt");
    }

    // §2.4: calls require an active request context; anything else
    // resolves to a rejected promise.
    RequestToken* token = self->require_active_request(ctx, 0, false, true);
    if (token == NULL) {
        JSValue error = JS_NewError(ctx);
        JS_DefinePropertyValueStr(ctx, error, "message",
                                  JS_NewString(ctx, "binding calls require an active request"),
                                  JS_PROP_C_W_E);
        return make_binding_rejected_promise(ctx, error);
    }
    return self->enqueue_binding_rpc_call(ctx, token, static_cast<size_t>(table_index), 0, 0,
                                          table.method_names[method_index], argc, argv);
}

JSValue WorkerRuntime::enqueue_binding_rpc_call(JSContext* ctx, RequestToken* token,
                                                size_t table_index, uint64_t handle_id,
                                                uint64_t lease_deadline_ns,
                                                const std::string& method_name, int argc,
                                                JSValueConst* argv) {
    // U1: Reject new Binding calls once an HTTP request has timed out, been
    // canceled, or finished its response (`responses_` erased or marked
    // `kFailurePending`). Otherwise a continuation resuming inside
    // `expire_requests()`/`cancel_request()` could enqueue an orphan call
    // with `deadline_ns == 0` that keeps the RequestToken alive and later
    // triggers `WORKER POISONED: detached resource after response end`.
    const bool is_http_token = (token->connection_id == 0 && token->connection_dial_id == 0);
    const ResponseMap::const_iterator active_resp = responses_.find(token->request_id);
    const bool tail_or_draining =
        !token->terminal && !token->hard_terminated &&
        (token->phase == workerlet::InvocationPhase::kHttpDraining || token->tail_active);
    if (is_http_token &&
        (token->http_failed_hard || (active_resp == responses_.end() && !tail_or_draining) ||
         (active_resp != responses_.end() &&
          active_resp->second.phase == ResponsePhase::kFailurePending))) {
        JSValue error = workerlet::materialize_remote_error(
            ctx,
            workerlet::RemoteErrorInfo::make_dom_exception(
                "InvalidStateError", "binding calls require an active request"),
            &user_binding_intrinsics_);
        return make_binding_rejected_promise(ctx, error);
    }

    const BindingRuntimeMethodTable& table = binding_tables_[table_index];
    // Three-tier quota check precedes options parsing and payload cloning so
    // overflow fails closed before inspecting untrusted inputs.
    workerlet::BindingQuotaError quota_error = workerlet::BindingQuotaError::kOk;
    if (!binding_ledger_.reserve_call(token->request_id, table.id, &quota_error)) {
        JSValue error = JS_NewError(ctx);
        JS_DefinePropertyValueStr(
            ctx, error, "message",
            JS_NewString(ctx, workerlet::binding_quota_error_message(quota_error)), JS_PROP_C_W_E);
        return make_binding_rejected_promise(ctx, error);
    }

    // Optional second argument: `{ signal?, timeoutMs? }`.
    // F1: `call_options.signal` holds an owned strong reference in `ctx`
    // across input cloning and listener registration; RAII frees it on
    // every exit path.
    workerlet::BindingCallOptions call_options;
    struct CallOptionsGuard {
        JSContext* ctx;
        workerlet::BindingCallOptions* opts;
        ~CallOptionsGuard() { workerlet::free_binding_call_options(ctx, opts); }
    } call_options_guard{ctx, &call_options};
    std::string options_error;
    JSValueConst options_value = argc > 1 ? argv[1] : JS_UNDEFINED;
    if (!workerlet::parse_binding_call_options(ctx, options_value, &user_binding_intrinsics_,
                                               &call_options, &options_error)) {
        binding_ledger_.release_call(token->request_id, table.id);
        JSValue error = workerlet::materialize_remote_error(
            ctx, workerlet::RemoteErrorInfo::make_type_error(options_error),
            &user_binding_intrinsics_);
        return make_binding_rejected_promise(ctx, error);
    }

    auto reject_with_aborted_signal = [&]() -> JSValue {
        JSValue reason = JS_UNDEFINED;
        workerlet::binding_signal_read_reason(ctx, call_options.signal, &user_binding_intrinsics_,
                                              &reason);
        if (JS_IsUndefined(reason)) {
            reason =
                workerlet::materialize_remote_error(ctx,
                                                    workerlet::RemoteErrorInfo::make_dom_exception(
                                                        "AbortError", "The operation was aborted"),
                                                    &user_binding_intrinsics_);
        }
        return make_binding_rejected_promise(ctx, reason);
    };

    // Pre-aborted signal fails immediately without cloning input or
    // entering the Binding Runtime.
    if (call_options.has_signal) {
        bool already_aborted = false;
        if (workerlet::binding_signal_is_aborted(ctx, call_options.signal,
                                                 &user_binding_intrinsics_, &already_aborted) &&
            already_aborted) {
            binding_ledger_.release_call(token->request_id, table.id);
            return reject_with_aborted_signal();
        }
    }

    uint64_t call_deadline_ns = token->deadline_ns;
    bool has_custom_timeout = false;
    if (lease_deadline_ns != 0 && (call_deadline_ns == 0 || lease_deadline_ns < call_deadline_ns)) {
        call_deadline_ns = lease_deadline_ns;
        has_custom_timeout = true;
    }
    if (call_options.has_timeout_ms) {
        if (call_options.timeout_ms == 0) {
            binding_ledger_.release_call(token->request_id, table.id);
            JSValue error =
                workerlet::materialize_remote_error(ctx,
                                                    workerlet::RemoteErrorInfo::make_dom_exception(
                                                        "TimeoutError", "binding call timed out"),
                                                    &user_binding_intrinsics_);
            return make_binding_rejected_promise(ctx, error);
        }
        const uint64_t now_ns = uv_hrtime();
        const uint64_t delta_ns = call_options.timeout_ms * UINT64_C(1000000);
        const uint64_t tightened = ((std::numeric_limits<uint64_t>::max)() - now_ns >= delta_ns)
                                       ? (now_ns + delta_ns)
                                       : (std::numeric_limits<uint64_t>::max)();
        if (call_deadline_ns == 0 || tightened < call_deadline_ns) {
            call_deadline_ns = tightened;
            has_custom_timeout = true;
        }
    }

    // §5.3 + Binding RPC v2 (M4B/M4C/M4D/R2): reserve the queued RPC frame
    // slot upfront and charge payload bytes incrementally during cloning so
    // native retention never exceeds 3-tier byte caps even mid-clone.
    if (!binding_ledger_.reserve_frame(token->request_id, table.id, 0, &quota_error)) {
        binding_ledger_.release_call(token->request_id, table.id);
        JSValue error = JS_NewError(ctx);
        JS_DefinePropertyValueStr(
            ctx, error, "message",
            JS_NewString(ctx, workerlet::binding_quota_error_message(quota_error)), JS_PROP_C_W_E);
        return make_binding_rejected_promise(ctx, error);
    }

    workerlet::NeutralValue input;
    std::string clone_error;
    JSValueConst input_value = argc > 0 ? argv[0] : JS_UNDEFINED;
    BindingCloneContext clone_ctx;
    clone_ctx.self = this;
    clone_ctx.request_id = token->request_id;
    clone_ctx.owner_generation = io_context_identity(token);
    clone_ctx.binding_id = table.id;
    clone_ctx.table_index = table_index;
    clone_ctx.side = workerlet::BindingStreamSide::kUser;
    clone_ctx.reserve_ledger_bytes = true;
    workerlet::BindingCloneHooks clone_hooks;
    clone_hooks.try_capture = try_capture_binding_object;
    clone_hooks.reserve_bytes = reserve_binding_clone_bytes;
    clone_hooks.opaque = &clone_ctx;
    if (!workerlet::neutral_from_js_ex(ctx, input_value, &input, &clone_error, &clone_hooks)) {
        rollback_opened_proxies(clone_ctx);
        binding_ledger_.release_frame(token->request_id, table.id, 0);
        binding_ledger_.release_call(token->request_id, table.id);
        if (JS_IsHardUnwindActive(JS_GetRuntime(ctx))) {
            return JS_EXCEPTION;
        }
        const char* invalid_prefix = "InvalidStateError: ";
        if (clone_error.compare(0, std::strlen(invalid_prefix), invalid_prefix) == 0) {
            JSValue error = workerlet::materialize_remote_error(
                ctx,
                workerlet::RemoteErrorInfo::make_dom_exception(
                    "InvalidStateError", clone_error.substr(std::strlen(invalid_prefix))),
                &user_binding_intrinsics_);
            return make_binding_rejected_promise(ctx, error);
        }
        JSValue error = JS_NewError(ctx);
        JS_DefinePropertyValueStr(ctx, error, "message", JS_NewString(ctx, clone_error.c_str()),
                                  JS_PROP_C_W_E);
        return make_binding_rejected_promise(ctx, error);
    }

    // F1: Re-check abort state after input cloning (which may invoke JS
    // bridge helpers) so an abort occurring during clone is never lost.
    if (call_options.has_signal) {
        bool aborted_during_clone = false;
        if (workerlet::binding_signal_is_aborted(
                ctx, call_options.signal, &user_binding_intrinsics_, &aborted_during_clone) &&
            aborted_during_clone) {
            rollback_opened_proxies(clone_ctx);
            binding_ledger_.release_frame(token->request_id, table.id, 0);
            binding_ledger_.release_call(token->request_id, table.id);
            return reject_with_aborted_signal();
        }
    }

    // Transfer incrementally reserved clone bytes into the pending call
    // frame ownership (released on dispatch materialization or cancel).
    const size_t input_bytes = clone_ctx.reserved_bytes;
    clone_ctx.reserved_bytes = 0;

    if (!token->promise_creation_scope) {
        token->promise_creation_scope = new (std::nothrow) PromiseCreationScope(token);
        if (!token->promise_creation_scope) {
            binding_ledger_.release_frame(token->request_id, table.id, input_bytes);
            rollback_opened_proxies(clone_ctx);
            binding_ledger_.release_call(token->request_id, table.id);
            return JS_ThrowOutOfMemory(ctx);
        }
    }

    JSValue resolving[2];
    JSValue promise = JS_NewPromiseCapability(ctx, resolving);
    if (JS_IsException(promise)) {
        binding_ledger_.release_frame(token->request_id, table.id, input_bytes);
        rollback_opened_proxies(clone_ctx);
        binding_ledger_.release_call(token->request_id, table.id);
        return promise;
    }

    const uint64_t call_id = allocate_binding_call_id();
    if (call_id == 0) {
        binding_ledger_.release_frame(token->request_id, table.id, input_bytes);
        rollback_opened_proxies(clone_ctx);
        JS_FreeValue(ctx, resolving[0]);
        JS_FreeValue(ctx, resolving[1]);
        JS_FreeValue(ctx, promise);
        binding_ledger_.release_call(token->request_id, table.id);
        return JS_ThrowInternalError(ctx, "binding call id space is exhausted");
    }

    PendingBindingCall call;
    call.binding_id = table.id;
    call.table_index = table_index;
    call.handle_id = handle_id;
    call.method = method_name;
    call.input = std::move(input);
    call.input_accounted_bytes = input_bytes;
    call.input_frame_reserved = true;
    call.request_id = token->request_id;
    call.owner_generation = io_context_identity(token);
    call.deadline_ns = call_deadline_ns;
    call.has_custom_timeout = has_custom_timeout;
    call.user_resolve = resolving[0];
    call.user_reject = resolving[1];
    call.abort_controller = new_binding_abort_controller(table);
    call.owner_scope = token->promise_creation_scope;
    ++call.owner_scope->refs;
    call.call_scope = new (std::nothrow) BindingCallScope(table.id, token->request_id, call_id,
                                                          on_binding_scope_final_release, this);
    call.step_into_binding = inspector_.consume_app_step_into(token->request_id);

    if (call_options.has_signal) {
        JSValue call_id_js = workerlet::binding_call_id_to_js(ctx, call_id);
        JSValue listener = JS_NewCFunctionData2(ctx, on_user_binding_call_abort, "onBindingAbort",
                                                0, 0, 1, &call_id_js);
        JS_FreeValue(ctx, call_id_js);
        if (JS_IsException(listener) ||
            !workerlet::binding_signal_add_abort_listener(ctx, call_options.signal, listener,
                                                          &user_binding_intrinsics_)) {
            const bool hard_unwind = JS_IsHardUnwindActive(JS_GetRuntime(ctx));
            if (JS_IsException(listener)) {
                workerlet::qjs::js_clear_catchable_exception(ctx);
            } else {
                JS_FreeValue(ctx, listener);
            }
            rollback_opened_proxies(clone_ctx);
            self_finish_binding_call(call);
            JS_FreeValue(ctx, promise);
            binding_ledger_.release_call(token->request_id, table.id);
            if (hard_unwind) {
                return JS_EXCEPTION;
            }
            return JS_ThrowInternalError(ctx, "failed to attach binding call abort listener");
        }
        call.user_signal = JS_DupValue(ctx, call_options.signal);
        call.user_abort_listener = listener;
        // F1: Final abort re-check after listener registration so no race
        // window exists before the call enters the scheduler queue.
        bool aborted_after_attach = false;
        if (workerlet::binding_signal_is_aborted(
                ctx, call_options.signal, &user_binding_intrinsics_, &aborted_after_attach) &&
            aborted_after_attach) {
            rollback_opened_proxies(clone_ctx);
            self_finish_binding_call(call);
            JS_FreeValue(ctx, promise);
            binding_ledger_.release_call(token->request_id, table.id);
            return reject_with_aborted_signal();
        }
    }

    // U2: Two-phase atomic HTTP inline-body commit:
    // Phase 1 prepares the shared commit token and all terminal consumed
    // streams BEFORE changing any observable source Request/Response state
    // or enqueueing.
    std::string commit_err;
    if (!prepare_opened_proxies(clone_ctx, &commit_err)) {
        rollback_opened_proxies(clone_ctx);
        self_finish_binding_call(call);
        JS_FreeValue(ctx, promise);
        binding_ledger_.release_call(token->request_id, table.id);
        JSValue err = workerlet::materialize_remote_error(
            ctx,
            workerlet::RemoteErrorInfo::make_error(
                commit_err.empty() ? "failed to prepare HTTP body consumption" : commit_err),
            &user_binding_intrinsics_);
        return make_binding_rejected_promise(ctx, err);
    }
    auto inserted = pending_binding_calls_.emplace(call_id, std::move(call));
    binding_scheduler_.enqueue_call(table_index, call_id);
    // Phase 2 publishes the prepared batch in a single native property store,
    // then runs best-effort retryable eager sync; only missing commit state
    // or native publication failure cancels the queued call and rejects.
    if (!commit_opened_proxies(clone_ctx, &commit_err)) {
        binding_scheduler_.cancel_call(table_index, call_id);
        rollback_opened_proxies(clone_ctx);
        finish_binding_call(inserted.first);
        JS_FreeValue(ctx, promise);
        JSValue err = workerlet::materialize_remote_error(
            ctx,
            workerlet::RemoteErrorInfo::make_error(
                commit_err.empty() ? "failed to commit HTTP body consumption" : commit_err),
            &user_binding_intrinsics_);
        return make_binding_rejected_promise(ctx, err);
    }
    ensure_deadline_timer_armed();
    return promise;
}

bool WorkerRuntime::expire_binding_handles(size_t* control_budget) {
    if (binding_handles_.empty() || control_budget == NULL) {
        return false;
    }
    const std::vector<uint64_t> expired = binding_handles_.collect_expired(uv_hrtime());
    size_t processed = 0;
    for (; processed < expired.size() && *control_budget > 0 && !shutting_down_; ++processed) {
        --(*control_budget);
        binding_handles_.mark_disposed(expired[processed]);
        dispose_binding_handle_now(expired[processed], true);
    }
    return processed < expired.size() && !shutting_down_;
}

JSValue WorkerRuntime::binding_handle_method_call(JSContext* ctx, JSValueConst, int argc,
                                                  JSValueConst* argv, int,
                                                  JSValueConst* func_data) {
    WorkerRuntime* self = g_worker;
    if (self == NULL || func_data == NULL) {
        return JS_ThrowInternalError(ctx, "worker is not available");
    }
    uint64_t handle_id = 0;
    if (!workerlet::binding_call_id_from_js(ctx, func_data[0], &handle_id)) {
        return JS_ThrowInternalError(ctx, "binding handle stub is corrupt");
    }
    const char* raw_method = JS_ToCString(ctx, func_data[1]);
    if (raw_method == NULL) {
        return JS_ThrowInternalError(ctx, "binding handle method name is corrupt");
    }
    const std::string method_name(raw_method);
    JS_FreeCString(ctx, raw_method);

    RequestToken* token = self->require_active_request(ctx, 0, false, true);
    if (token == NULL) {
        JSValue err = workerlet::materialize_remote_error(
            ctx,
            workerlet::RemoteErrorInfo::make_dom_exception(
                "InvalidStateError", "binding handle calls require an active request"),
            &self->user_binding_intrinsics_);
        return make_binding_rejected_promise(ctx, err);
    }
    workerlet::BindingHandleRecord* rec = self->binding_handles_.find(handle_id);
    if (rec == NULL) {
        JSValue err = workerlet::materialize_remote_error(
            ctx,
            workerlet::RemoteErrorInfo::make_dom_exception("InvalidStateError",
                                                           "binding handle is disposed"),
            &self->user_binding_intrinsics_);
        return make_binding_rejected_promise(ctx, err);
    }
    if (rec->owner_request_id != token->request_id) {
        JSValue err = workerlet::materialize_remote_error(
            ctx,
            workerlet::RemoteErrorInfo::make_dom_exception(
                "InvalidStateError", "Cannot use binding handle outside its owning request"),
            &self->user_binding_intrinsics_);
        return make_binding_rejected_promise(ctx, err);
    }
    if (rec->state != workerlet::BindingHandleState::kActive) {
        JSValue err = workerlet::materialize_remote_error(
            ctx,
            workerlet::RemoteErrorInfo::make_dom_exception("InvalidStateError",
                                                           "binding handle is disposed"),
            &self->user_binding_intrinsics_);
        return make_binding_rejected_promise(ctx, err);
    }
    if (rec->lease_deadline_ns != 0 && uv_hrtime() >= rec->lease_deadline_ns) {
        if (self->binding_handles_.mark_disposed(handle_id)) {
            self->enqueue_handle_disposal(handle_id);
        }
        JSValue err = workerlet::materialize_remote_error(
            ctx,
            workerlet::RemoteErrorInfo::make_dom_exception("InvalidStateError",
                                                           "binding handle lease expired"),
            &self->user_binding_intrinsics_);
        return make_binding_rejected_promise(ctx, err);
    }
    if (!self->binding_handles_.has_method(handle_id, method_name) ||
        rec->table_index >= self->binding_tables_.size()) {
        JSValue err = workerlet::materialize_remote_error(
            ctx,
            workerlet::RemoteErrorInfo::make_dom_exception("InvalidStateError",
                                                           "binding handle method unavailable"),
            &self->user_binding_intrinsics_);
        return make_binding_rejected_promise(ctx, err);
    }
    return self->enqueue_binding_rpc_call(ctx, token, rec->table_index, handle_id,
                                          rec->lease_deadline_ns, method_name, argc, argv);
}

// Creates an AbortController inside the target Binding Runtime; cancel
// and deadline abort it, and the call object exposes its signal.
JSValue WorkerRuntime::new_binding_abort_controller(const BindingRuntimeMethodTable& table) {
    if (table.ctx == NULL || !JS_IsConstructor(table.ctx, table.abort_controller_ctor)) {
        return JS_UNDEFINED;
    }
    return JS_CallConstructor(table.ctx, table.abort_controller_ctor, 0, NULL);
}

JSValue WorkerRuntime::binding_abort_signal(const BindingRuntimeMethodTable& table,
                                            JSValueConst controller) {
    JSContext* ctx = table.ctx;
    // Invoke the intrinsic AbortController.prototype.signal getter captured
    // before any Binding package evaluates so a package cannot replace the
    // prototype getter and execute code inside the RPC setup path.
    if (ctx == NULL || !JS_IsFunction(ctx, table.abort_signal_getter)) {
        return JS_EXCEPTION;
    }
    return JS_Call(ctx, table.abort_signal_getter, controller, 0, NULL);
}

void WorkerRuntime::abort_binding_controller(PendingBindingCall& call, bool use_custom_reason) {
    if (call.call_scope) {
        call.call_scope->cancelled = true;
    }
    if (call.table_index >= binding_tables_.size() || JS_IsUndefined(call.abort_controller)) {
        return;
    }
    const BindingRuntimeMethodTable& table = binding_tables_[call.table_index];
    if (table.ctx == NULL) {
        return;
    }
    // AbortSignal listeners run synchronously. They are Binding code and
    // may close owned sockets/files, so restore the same immutable owner
    // token and per-call timing scope used by the original dispatch.
    BindingWindowGuard binding_window(current_binding_id_, current_binding_request_id_,
                                      current_binding_call_scope_, call.binding_id, call.request_id,
                                      call.call_scope);
    JSValue ignored = JS_UNDEFINED;
    if (use_custom_reason) {
        JSValue reason =
            workerlet::materialize_abort_reason(table.ctx, call.cancel_reason, &table.intrinsics);
        if (JS_IsException(reason)) {
            if (JS_IsHardUnwindActive(JS_GetRuntime(table.ctx))) {
                (void)binding_call_handler_hard_unwind_hook(table.ctx, this);
                return;
            }
            workerlet::qjs::js_clear_catchable_exception(table.ctx);
            ignored = JS_Call(table.ctx, table.abort, call.abort_controller, 0, NULL);
        } else {
            ignored = JS_Call(table.ctx, table.abort, call.abort_controller, 1, &reason);
            JS_FreeValue(table.ctx, reason);
        }
    } else {
        ignored = JS_Call(table.ctx, table.abort, call.abort_controller, 0, NULL);
    }
    if (JS_IsException(ignored)) {
        if (JS_IsHardUnwindActive(JS_GetRuntime(table.ctx))) {
            (void)binding_call_handler_hard_unwind_hook(table.ctx, this);
        } else {
            workerlet::qjs::js_clear_catchable_exception(table.ctx);
        }
    }
    JS_FreeValue(table.ctx, ignored);
}

JSValue WorkerRuntime::on_user_binding_call_abort(JSContext* ctx, JSValueConst this_val, int argc,
                                                  JSValueConst* argv, int magic,
                                                  JSValueConst* func_data) {
    (void)this_val;
    (void)argc;
    (void)argv;
    (void)magic;
    WorkerRuntime* self = g_worker;
    if (self == NULL || func_data == NULL) {
        return JS_UNDEFINED;
    }
    uint64_t call_id = 0;
    if (!workerlet::binding_call_id_from_js(ctx, func_data[0], &call_id)) {
        return JS_UNDEFINED;
    }
    std::map<uint64_t, PendingBindingCall>::iterator found =
        self->pending_binding_calls_.find(call_id);
    if (found == self->pending_binding_calls_.end()) {
        return JS_UNDEFINED;
    }
    PendingBindingCall& call = found->second;
    if (call.state == BindingCallState::kSettled || call.state == BindingCallState::kCanceling) {
        return JS_UNDEFINED;
    }

    JSValue user_reason = JS_UNDEFINED;
    if (!JS_IsUndefined(call.user_signal)) {
        workerlet::binding_signal_read_reason(ctx, call.user_signal,
                                              &self->user_binding_intrinsics_, &user_reason);
    }
    if (JS_IsUndefined(user_reason)) {
        user_reason =
            workerlet::materialize_remote_error(ctx,
                                                workerlet::RemoteErrorInfo::make_dom_exception(
                                                    "AbortError", "The operation was aborted"),
                                                &self->user_binding_intrinsics_);
    }
    workerlet::capture_abort_reason(ctx, user_reason, &self->user_binding_intrinsics_,
                                    &call.cancel_reason);

    bool hard_unwind = false;
    if (!JS_IsUndefined(call.user_reject)) {
        JSValue settle = JS_Call(ctx, call.user_reject, JS_UNDEFINED, 1, &user_reason);
        if (JS_IsException(settle)) {
            if (JS_IsHardUnwindActive(JS_GetRuntime(ctx))) {
                hard_unwind = true;
            } else {
                workerlet::qjs::js_clear_catchable_exception(ctx);
            }
        }
        JS_FreeValue(ctx, settle);
        JS_FreeValue(ctx, call.user_resolve);
        call.user_resolve = JS_UNDEFINED;
        JS_FreeValue(ctx, call.user_reject);
        call.user_reject = JS_UNDEFINED;
    }
    JS_FreeValue(ctx, user_reason);

    if (call.state == BindingCallState::kQueued) {
        self->binding_scheduler_.cancel_call(call.table_index, call_id);
        self->finish_binding_call(found);
        return hard_unwind ? JS_EXCEPTION : JS_UNDEFINED;
    }

    if (!self->binding_scheduler_.in_turn()) {
        self->abort_binding_controller(call, true);
        self->finish_binding_call(found);
        return hard_unwind ? JS_EXCEPTION : JS_UNDEFINED;
    }

    // Reentrancy guard active: defer Binding-side abort to the next turn.
    if (call.call_scope) {
        call.call_scope->cancelled = true;
    }
    call.state = BindingCallState::kCanceling;
    self->binding_scheduler_.enqueue_control(call_id);
    return hard_unwind ? JS_EXCEPTION : JS_UNDEFINED;
}

JSValue WorkerRuntime::binding_fulfilled(JSContext* ctx, JSValueConst this_val, int argc,
                                         JSValueConst* argv, int magic, JSValueConst* func_data) {
    (void)this_val;
    (void)magic;
    WorkerRuntime* self = g_worker;
    if (self == NULL || func_data == NULL) {
        return JS_UNDEFINED;
    }
    uint64_t call_id = 0;
    if (!workerlet::binding_call_id_from_js(ctx, func_data[0], &call_id)) {
        return JS_UNDEFINED;
    }
    std::map<uint64_t, PendingBindingCall>::iterator found =
        self->pending_binding_calls_.find(call_id);
    if (found == self->pending_binding_calls_.end() ||
        found->second.state != BindingCallState::kDispatched) {
        self->dispose_late_binding_result(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
        return JS_UNDEFINED;
    }
    PendingBindingCall& call = found->second;
    JS_FreeValue(ctx, call.binding_result);
    call.binding_result = argc > 0 ? JS_DupValue(ctx, argv[0]) : JS_UNDEFINED;
    call.has_binding_error = false;
    call.state = BindingCallState::kSettled;
    self->binding_scheduler_.enqueue_result(call_id);
    return JS_UNDEFINED;
}

JSValue WorkerRuntime::binding_rejected(JSContext* ctx, JSValueConst this_val, int argc,
                                        JSValueConst* argv, int magic, JSValueConst* func_data) {
    (void)this_val;
    (void)magic;
    WorkerRuntime* self = g_worker;
    if (self == NULL || func_data == NULL) {
        return JS_UNDEFINED;
    }
    uint64_t call_id = 0;
    if (!workerlet::binding_call_id_from_js(ctx, func_data[0], &call_id)) {
        return JS_UNDEFINED;
    }
    std::map<uint64_t, PendingBindingCall>::iterator found =
        self->pending_binding_calls_.find(call_id);
    if (found == self->pending_binding_calls_.end() ||
        found->second.state != BindingCallState::kDispatched) {
        return JS_UNDEFINED;
    }
    PendingBindingCall& call = found->second;
    const workerlet::BindingRpcIntrinsics* intrinsics =
        call.table_index < self->binding_tables_.size()
            ? &self->binding_tables_[call.table_index].intrinsics
            : NULL;
    workerlet::capture_remote_error(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, intrinsics,
                                    "binding call failed", &call.binding_error);
    call.has_binding_error = true;
    JS_FreeValue(ctx, call.binding_result);
    call.binding_result = JS_UNDEFINED;
    call.state = BindingCallState::kSettled;
    self->binding_scheduler_.enqueue_result(call_id);
    return JS_UNDEFINED;
}

// Takes ownership of `error`. Only a live dispatched call may enter the
// result queue; cancellation erases the table entry, so a late Promise
// reaction is an idempotent no-op.
void WorkerRuntime::settle_binding_call_error(uint64_t call_id,
                                              const BindingRuntimeMethodTable& table,
                                              JSValue error) {
    JSContext* ctx = table.ctx;
    std::map<uint64_t, PendingBindingCall>::iterator found = pending_binding_calls_.find(call_id);
    if (found == pending_binding_calls_.end() ||
        found->second.state != BindingCallState::kDispatched) {
        JS_FreeValue(ctx, error);
        return;
    }
    PendingBindingCall& call = found->second;
    workerlet::capture_remote_error(ctx, error, &table.intrinsics, "binding call failed",
                                    &call.binding_error);
    JS_FreeValue(ctx, error);
    call.has_binding_error = true;
    JS_FreeValue(ctx, call.binding_result);
    call.binding_result = JS_UNDEFINED;
    call.state = BindingCallState::kSettled;
    binding_scheduler_.enqueue_result(call_id);
}

JSValue WorkerRuntime::take_binding_exception(const BindingRuntimeMethodTable& table,
                                              const char* fallback) {
    JSContext* ctx = table.ctx;
    if (JS_IsHardUnwindActive(JS_GetRuntime(ctx))) {
        JSHardUnwindDiag diag;
        std::memset(&diag, 0, sizeof(diag));
        diag.line_num = -1;
        diag.col_num = -1;
        (void)JS_ConsumeHardUnwindException(ctx, &diag);
        return workerlet::materialize_remote_error(
            ctx, workerlet::RemoteErrorInfo::make_error("binding execution terminated"),
            &table.intrinsics);
    }
    JSValue exception = JS_HasException(ctx) ? JS_GetException(ctx) : JS_UNDEFINED;
    if (!JS_IsUndefined(exception) && !JS_IsNull(exception)) {
        return exception;
    }
    JS_FreeValue(ctx, exception);
    JSValue error = JS_NewError(ctx);
    if (JS_IsException(error)) {
        if (JS_IsHardUnwindActive(JS_GetRuntime(ctx))) {
            (void)JS_ConsumeHardUnwindException(ctx, NULL);
            return JS_UNDEFINED;
        }
        return JS_HasException(ctx) ? JS_GetException(ctx) : JS_UNDEFINED;
    }
    JSValue msg = JS_NewString(ctx, fallback);
    if (JS_IsException(msg) ||
        JS_DefinePropertyValueStr(ctx, error, "message", msg, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, error);
        if (JS_IsHardUnwindActive(JS_GetRuntime(ctx))) {
            (void)JS_ConsumeHardUnwindException(ctx, NULL);
            return JS_UNDEFINED;
        }
        return JS_HasException(ctx) ? JS_GetException(ctx) : JS_UNDEFINED;
    }
    return error;
}

// Binding RPC v2 (M4A/F10/R5): fair single-turn scheduler entry point
// invoked by BindingScheduler::on_check (immediate wake) or
// deadline_timer_callback. ALL six control-plane stages (including per-call
// timeout expirations and stale-entry dequeues) share one bounded per-turn
// `control_budget` (32) via `BindingScheduler::run_control_stages` with a
// rotating start cursor so control backlogs defer cleanly across turns
// while ordinary RPC dispatch/results proceed in the current turn.
bool WorkerRuntime::stage_expire_binding_calls(size_t* budget, void* opaque) {
    return static_cast<WorkerRuntime*>(opaque)->expire_binding_calls(budget);
}

bool WorkerRuntime::stage_expire_binding_handles(size_t* budget, void* opaque) {
    return static_cast<WorkerRuntime*>(opaque)->expire_binding_handles(budget);
}

bool WorkerRuntime::stage_pump_binding_control_frames(size_t* budget, void* opaque) {
    return static_cast<WorkerRuntime*>(opaque)->pump_binding_control_frames(budget);
}

bool WorkerRuntime::stage_pump_binding_signal_bridges(size_t* budget, void* opaque) {
    return static_cast<WorkerRuntime*>(opaque)->pump_binding_signal_bridges(budget);
}

bool WorkerRuntime::stage_pump_binding_handle_disposals(size_t* budget, void* opaque) {
    return static_cast<WorkerRuntime*>(opaque)->pump_binding_handle_disposals(budget);
}

bool WorkerRuntime::stage_pump_binding_streams(size_t* budget, void* opaque) {
    return static_cast<WorkerRuntime*>(opaque)->pump_binding_streams(budget);
}

void WorkerRuntime::binding_scheduler_turn(void* opaque) {
    WorkerRuntime* self = static_cast<WorkerRuntime*>(opaque);
    if (self == NULL || self->shutting_down_ || self->binding_tables_.empty()) {
        return;
    }
    static const workerlet::BindingScheduler::ControlStageCallback kStages[6] = {
        stage_expire_binding_calls,          stage_expire_binding_handles,
        stage_pump_binding_control_frames,   stage_pump_binding_signal_bridges,
        stage_pump_binding_handle_disposals, stage_pump_binding_streams,
    };
    self->binding_scheduler_.run_control_stages(kStages, 6, self);
    if (!self->shutting_down_) {
        self->pump_binding_calls();
        self->pump_binding_results();
    }
    self->flush_all_unscoped_binding_user_timing();
}

bool WorkerRuntime::has_expired_binding_call(uint64_t now) const {
    for (std::map<uint64_t, PendingBindingCall>::const_iterator it = pending_binding_calls_.begin();
         it != pending_binding_calls_.end(); ++it) {
        const PendingBindingCall& call = it->second;
        if (call.has_custom_timeout && call.deadline_ns != 0 && now >= call.deadline_ns &&
            call.state != BindingCallState::kCanceling &&
            call.state != BindingCallState::kSettled) {
            return true;
        }
    }
    return false;
}

void WorkerRuntime::expire_single_binding_call(
    std::map<uint64_t, PendingBindingCall>::iterator found, bool cancel_from_scheduler) {
    if (found == pending_binding_calls_.end()) {
        return;
    }
    PendingBindingCall& call = found->second;
    if (cancel_from_scheduler && call.state == BindingCallState::kQueued) {
        binding_scheduler_.cancel_call(call.table_index, found->first);
    }
    call.cancel_reason.kind = workerlet::BindingAbortReason::Kind::kRemoteError;
    call.cancel_reason.error =
        workerlet::RemoteErrorInfo::make_dom_exception("TimeoutError", "binding call timed out");
    if (call.state == BindingCallState::kDispatched) {
        abort_binding_controller(call, true);
    }
    if (!JS_IsUndefined(call.user_reject)) {
        UserRequestTokenGuard token_guard(this, call.request_id, call.owner_generation);
        JSValue error = workerlet::materialize_remote_error(ctx_, call.cancel_reason.error,
                                                            &user_binding_intrinsics_);
        JSValue settle = JS_Call(ctx_, call.user_reject, JS_UNDEFINED, 1, &error);
        if (JS_IsException(settle)) {
            if (JS_IsHardUnwindActive(JS_GetRuntime(ctx_))) {
                (void)user_call_handler_hard_unwind_hook(ctx_, this);
            } else {
                workerlet::qjs::js_clear_catchable_exception(ctx_);
            }
        }
        JS_FreeValue(ctx_, settle);
        JS_FreeValue(ctx_, error);
    }
    finish_binding_call(found);
}

// Cancels up to `*control_budget` calls whose per-call `timeoutMs` deadline
// has elapsed with a structured TimeoutError DOMException without aborting
// the parent request. Returns true if additional expired calls remain for
// the next scheduler turn.
bool WorkerRuntime::expire_binding_calls(size_t* control_budget) {
    if (pending_binding_calls_.empty() || control_budget == NULL) {
        return false;
    }
    const uint64_t now = uv_hrtime();
    bool more_expired = false;
    for (std::map<uint64_t, PendingBindingCall>::iterator it = pending_binding_calls_.begin();
         it != pending_binding_calls_.end() && !shutting_down_;) {
        PendingBindingCall& call = it->second;
        if (!call.has_custom_timeout ||
            !workerlet::is_binding_call_expired(now, call.deadline_ns) ||
            call.state == BindingCallState::kCanceling ||
            call.state == BindingCallState::kSettled) {
            ++it;
            continue;
        }
        if (*control_budget == 0) {
            more_expired = true;
            break;
        }
        --(*control_budget);
        std::map<uint64_t, PendingBindingCall>::iterator doomed = it++;
        expire_single_binding_call(doomed, true);
    }
    return more_expired && !shutting_down_;
}

bool WorkerRuntime::pump_binding_control_frames(size_t* control_budget) {
    if (control_budget == NULL) {
        return false;
    }
    while (*control_budget > 0 && !shutting_down_) {
        uint64_t item_id = 0;
        if (!binding_scheduler_.pop_next_control(&item_id)) {
            break;
        }
        --(*control_budget);
        std::map<uint64_t, PendingBindingCall>::iterator found =
            pending_binding_calls_.find(item_id);
        if (found == pending_binding_calls_.end() ||
            found->second.state != BindingCallState::kCanceling) {
            continue;
        }
        abort_binding_controller(found->second, true);
        finish_binding_call(found);
    }
    return binding_scheduler_.pending_controls() > 0 && !shutting_down_;
}

// Dispatches up to `max_dispatches_per_turn` queued calls round-robin
// across Binding runtimes on the worker's single thread.
void WorkerRuntime::pump_binding_calls() {
    if (binding_tables_.empty() || binding_scheduler_.pending_calls() == 0) {
        return;
    }
    const size_t budget = binding_scheduler_.config().max_dispatches_per_turn;
    for (size_t dispatched = 0; dispatched < budget && !poisoned_ && !shutting_down_;
         ++dispatched) {
        uint64_t call_id = 0;
        if (!binding_scheduler_.pop_next_call(&call_id)) {
            break;
        }
        std::map<uint64_t, PendingBindingCall>::iterator found =
            pending_binding_calls_.find(call_id);
        if (found == pending_binding_calls_.end()) {
            continue;
        }
        PendingBindingCall& call = found->second;
        if (call.state != BindingCallState::kQueued) {
            continue;
        }
        // T2/R5: Re-check the effective call deadline at dequeue time so a
        // queued call deferred by a saturated control budget never enters
        // its Binding provider method after expiry.
        if (workerlet::is_binding_call_expired(uv_hrtime(), call.deadline_ns)) {
            expire_single_binding_call(found, false);
            continue;
        }
        call.state = BindingCallState::kDispatched;
        BindingDispatchScope dispatch_scope(this);
        BindingWindowGuard binding_window(current_binding_id_, current_binding_request_id_,
                                          current_binding_call_scope_, call.binding_id,
                                          call.request_id, call.call_scope);
        const BindingRuntimeMethodTable& table = binding_tables_[call.table_index];
        JSContext* ctx = table.ctx;
        JSValueConst receiver = table.factory_object;
        JSValue method = JS_UNDEFINED;
        if (call.handle_id != 0) {
            const workerlet::BindingHandleRecord* hrec = binding_handles_.find(call.handle_id);
            auto hit = active_binding_handles_.find(call.handle_id);
            if (hrec == NULL || hrec->state != workerlet::BindingHandleState::kActive ||
                (hrec->lease_deadline_ns != 0 && uv_hrtime() >= hrec->lease_deadline_ns) ||
                hit == active_binding_handles_.end() || !JS_IsObject(hit->second.target_obj)) {
                JSValue err = workerlet::materialize_remote_error(
                    ctx,
                    workerlet::RemoteErrorInfo::make_dom_exception(
                        "InvalidStateError", "binding handle is disposed or expired"),
                    &table.intrinsics);
                settle_binding_call_error(call_id, table, err);
                continue;
            }
            receiver = hit->second.target_obj;
            // F7: Dispatch strictly through the callable snapshotted at
            // export time without touching mutable properties/getters.
            auto mit = hit->second.method_fns.find(call.method);
            if (mit == hit->second.method_fns.end() || !JS_IsFunction(ctx, mit->second)) {
                JSValue error = JS_NewError(ctx);
                JSValue msg = JS_IsException(error)
                                  ? JS_EXCEPTION
                                  : JS_NewString(ctx, "binding method is unavailable");
                if (JS_IsException(error) || JS_IsException(msg) ||
                    JS_DefinePropertyValueStr(ctx, error, "message", msg, JS_PROP_C_W_E) < 0) {
                    JS_FreeValue(ctx, error);
                    error = take_binding_exception(table, "binding method is unavailable");
                }
                settle_binding_call_error(call_id, table, error);
                continue;
            }
            method = JS_DupValue(ctx, mit->second);
        } else {
            method = JS_GetPropertyStr(ctx, receiver, call.method.c_str());
            if (JS_IsException(method)) {
                JS_FreeValue(ctx, method);
                settle_binding_call_error(
                    call_id, table, take_binding_exception(table, "binding method lookup failed"));
                continue;
            }
            if (!JS_IsFunction(ctx, method)) {
                JS_FreeValue(ctx, method);
                JSValue error = JS_NewError(ctx);
                JSValue msg = JS_IsException(error)
                                  ? JS_EXCEPTION
                                  : JS_NewString(ctx, "binding method is unavailable");
                if (JS_IsException(error) || JS_IsException(msg) ||
                    JS_DefinePropertyValueStr(ctx, error, "message", msg, JS_PROP_C_W_E) < 0) {
                    JS_FreeValue(ctx, error);
                    error = take_binding_exception(table, "binding method is unavailable");
                }
                settle_binding_call_error(call_id, table, error);
                continue;
            }
        }
        BindingCloneContext mat_ctx;
        mat_ctx.self = this;
        mat_ctx.request_id = call.request_id;
        mat_ctx.owner_generation = call.owner_generation;
        mat_ctx.binding_id = call.binding_id;
        mat_ctx.table_index = call.table_index;
        mat_ctx.side = workerlet::BindingStreamSide::kBinding;
        workerlet::BindingCloneHooks mat_hooks;
        mat_hooks.materialize = materialize_binding_object;
        mat_hooks.opaque = &mat_ctx;
        JSValue input = workerlet::neutral_to_js_ex(ctx, call.input, &mat_hooks);
        if (JS_IsException(input)) {
            teardown_unmaterialized_streams_in_value(call.input);
        }
        // F3: Release the queued input neutral payload and its 3-tier
        // ledger reservation immediately upon materialization.
        call.input = workerlet::NeutralValue();
        if (call.input_frame_reserved) {
            binding_ledger_.release_frame(call.request_id, call.binding_id,
                                          call.input_accounted_bytes);
            call.input_frame_reserved = false;
            call.input_accounted_bytes = 0;
        }
        JSValue call_object = JS_NewObjectProto(ctx, JS_NULL);
        if (JS_IsException(input) || JS_IsException(call_object)) {
            JS_FreeValue(ctx, input);
            JS_FreeValue(ctx, call_object);
            JS_FreeValue(ctx, method);
            settle_binding_call_error(call_id, table,
                                      take_binding_exception(table, "binding call setup failed"));
            continue;
        }
        bool call_object_ok =
            JS_DefinePropertyValueStr(ctx, call_object, "requestId",
                                      JS_NewBigUint64(ctx, call.request_id), JS_PROP_C_W_E) >= 0 &&
            JS_DefinePropertyValueStr(ctx, call_object, "deadline",
                                      JS_NewBigUint64(ctx, call.deadline_ns), JS_PROP_C_W_E) >= 0;
        if (call_object_ok) {
            if (!JS_IsUndefined(call.abort_controller)) {
                JSValue signal = binding_abort_signal(table, call.abort_controller);
                if (JS_IsException(signal)) {
                    JS_FreeValue(ctx, signal);
                    call_object_ok = false;
                } else if (JS_DefinePropertyValueStr(ctx, call_object, "signal", signal,
                                                     JS_PROP_C_W_E) < 0) {
                    call_object_ok = false;
                }
            } else if (JS_DefinePropertyValueStr(ctx, call_object, "signal", JS_UNDEFINED,
                                                 JS_PROP_C_W_E) < 0) {
                call_object_ok = false;
            }
        }
        call_object_ok = call_object_ok && JS_FreezeObject(ctx, call_object) >= 0;
        if (!call_object_ok) {
            JS_FreeValue(ctx, input);
            JS_FreeValue(ctx, call_object);
            JS_FreeValue(ctx, method);
            settle_binding_call_error(
                call_id, table, take_binding_exception(table, "binding call metadata failed"));
            continue;
        }
        JSValue args[2] = {input, call_object};
        if (call.step_into_binding) {
            call.step_into_binding = false;
            inspector_.maybe_pause_binding_for_step_into(call.table_index);
        }
        JSValue result = JS_Call(ctx, method, receiver, 2, args);
        JS_FreeValue(ctx, input);
        JS_FreeValue(ctx, call_object);
        JS_FreeValue(ctx, method);
        if (JS_IsException(result)) {
            const bool interrupted = binding_interrupted_call_id_ == call_id;
            const bool hard_unwind = JS_IsHardUnwindActive(JS_GetRuntime(ctx));
            JS_FreeValue(ctx, result);
            if (hard_unwind) {
                (void)binding_call_handler_hard_unwind_hook(ctx, this);
            } else {
                settle_binding_call_error(call_id, table,
                                          take_binding_exception(table, "binding call threw"));
            }
            if (interrupted) {
                enter_poison("binding call interrupted");
                break;
            }
            continue;
        }
        // §5.2: Promise.resolve() unifies sync and async returns.
        JSValue resolved = JS_Call(ctx, table.promise_resolve, table.promise_ctor, 1, &result);
        JS_FreeValue(ctx, result);
        if (JS_IsException(resolved)) {
            const bool interrupted = binding_interrupted_call_id_ == call_id;
            const bool hard_unwind = JS_IsHardUnwindActive(JS_GetRuntime(ctx));
            JS_FreeValue(ctx, resolved);
            if (hard_unwind) {
                (void)binding_call_handler_hard_unwind_hook(ctx, this);
            } else {
                settle_binding_call_error(
                    call_id, table,
                    take_binding_exception(table, "binding result normalization failed"));
            }
            if (interrupted) {
                enter_poison("binding call interrupted");
                break;
            }
            continue;
        }
        JSValue data = workerlet::binding_call_id_to_js(ctx, call_id);
        JSValue on_fulfilled =
            JS_NewCFunctionData2(ctx, binding_fulfilled, "onFulfilled", 1, 0, 1, &data);
        JSValue on_rejected =
            JS_NewCFunctionData2(ctx, binding_rejected, "onRejected", 1, 0, 1, &data);
        JS_FreeValue(ctx, data);
        if (JS_IsException(on_fulfilled) || JS_IsException(on_rejected)) {
            const bool interrupted = binding_interrupted_call_id_ == call_id;
            const bool hard_unwind = JS_IsHardUnwindActive(JS_GetRuntime(ctx));
            JS_FreeValue(ctx, on_fulfilled);
            JS_FreeValue(ctx, on_rejected);
            JS_FreeValue(ctx, resolved);
            if (hard_unwind) {
                (void)binding_call_handler_hard_unwind_hook(ctx, this);
            } else {
                settle_binding_call_error(
                    call_id, table,
                    take_binding_exception(table, "binding settlement setup failed"));
            }
            if (interrupted) {
                enter_poison("binding call interrupted");
                break;
            }
            continue;
        }
        JSValue handlers[2] = {on_fulfilled, on_rejected};
        JSValue then_result = JS_Call(ctx, table.promise_then, resolved, 2, handlers);
        JS_FreeValue(ctx, on_fulfilled);
        JS_FreeValue(ctx, on_rejected);
        JS_FreeValue(ctx, resolved);
        if (JS_IsException(then_result)) {
            const bool interrupted = binding_interrupted_call_id_ == call_id;
            const bool hard_unwind = JS_IsHardUnwindActive(JS_GetRuntime(ctx));
            JS_FreeValue(ctx, then_result);
            if (hard_unwind) {
                (void)binding_call_handler_hard_unwind_hook(ctx, this);
            } else {
                settle_binding_call_error(
                    call_id, table, take_binding_exception(table, "binding settlement failed"));
            }
            if (interrupted) {
                enter_poison("binding call interrupted");
                break;
            }
            continue;
        }
        JS_FreeValue(ctx, then_result);
    }
}

// Resolves/rejects up to `max_results_per_turn` User-side promises from
// settled Binding calls (runs in the User phase; values & structured
// errors cross cleanly without sharing JSValues).
void WorkerRuntime::pump_binding_results() {
    const size_t budget = binding_scheduler_.config().max_results_per_turn;
    for (size_t delivered = 0; delivered < budget; ++delivered) {
        uint64_t call_id = 0;
        if (!binding_scheduler_.pop_next_result(&call_id)) {
            break;
        }
        std::map<uint64_t, PendingBindingCall>::iterator found =
            pending_binding_calls_.find(call_id);
        if (found == pending_binding_calls_.end()) {
            continue;
        }
        PendingBindingCall& call = found->second;
        if (call.state != BindingCallState::kSettled) {
            continue;
        }
        const BindingRuntimeMethodTable& table = binding_tables_[call.table_index];
        JSContext* binding_ctx = table.ctx;
        // A native method can finish between timer ticks. Check before
        // transferring any result or exposing a late native error.
        if (call.has_custom_timeout && !inspector_.is_paused() &&
            workerlet::is_binding_call_expired(uv_hrtime(), call.deadline_ns)) {
            if (!call.has_binding_error) {
                dispose_late_binding_result(binding_ctx, call.binding_result);
            }
            expire_single_binding_call(found, false);
            continue;
        }
        JSValue handler = call.has_binding_error ? call.user_reject : call.user_resolve;
        JSValue payload = JS_UNDEFINED;
        if (!call.has_binding_error) {
            // Clone the Binding value (including stream proxies) into User.
            workerlet::NeutralValue neutral;
            std::string clone_error;
            BindingCloneContext cap_ctx;
            cap_ctx.self = this;
            cap_ctx.request_id = call.request_id;
            cap_ctx.owner_generation = call.owner_generation;
            cap_ctx.binding_id = call.binding_id;
            cap_ctx.table_index = call.table_index;
            cap_ctx.side = workerlet::BindingStreamSide::kBinding;
            cap_ctx.reserve_ledger_bytes = true;
            workerlet::BindingCloneHooks cap_hooks;
            cap_hooks.try_capture = try_capture_binding_object;
            cap_hooks.reserve_bytes = reserve_binding_clone_bytes;
            cap_hooks.opaque = &cap_ctx;
            if (!workerlet::neutral_from_js_ex(binding_ctx, call.binding_result, &neutral,
                                               &clone_error, &cap_hooks)) {
                rollback_opened_proxies(cap_ctx);
                payload = JS_NewError(ctx_);
                JS_DefinePropertyValueStr(
                    ctx_, payload, "message",
                    JS_NewString(ctx_, ("binding result is not cloneable: " + clone_error).c_str()),
                    JS_PROP_C_W_E);
                handler = call.user_reject;
            } else {
                std::string commit_err;
                if (!prepare_opened_proxies(cap_ctx, &commit_err)) {
                    rollback_opened_proxies(cap_ctx);
                    payload = JS_NewError(ctx_);
                    JS_DefinePropertyValueStr(
                        ctx_, payload, "message",
                        JS_NewString(ctx_, commit_err.empty()
                                               ? "binding result commit preparation failed"
                                               : commit_err.c_str()),
                        JS_PROP_C_W_E);
                    handler = call.user_reject;
                } else {
                    UserRequestTokenGuard token_guard(this, call.request_id, call.owner_generation);
                    BindingCloneContext mat_ctx;
                    mat_ctx.self = this;
                    mat_ctx.request_id = call.request_id;
                    mat_ctx.owner_generation = call.owner_generation;
                    mat_ctx.binding_id = call.binding_id;
                    mat_ctx.table_index = call.table_index;
                    mat_ctx.side = workerlet::BindingStreamSide::kUser;
                    workerlet::BindingCloneHooks mat_hooks;
                    mat_hooks.materialize = materialize_binding_object;
                    mat_hooks.opaque = &mat_ctx;
                    payload = workerlet::neutral_to_js_ex(ctx_, neutral, &mat_hooks);
                    neutral = workerlet::NeutralValue();
                    if (cap_ctx.reserved_bytes > 0) {
                        binding_ledger_.release_bytes(call.request_id, call.binding_id,
                                                      cap_ctx.reserved_bytes);
                        cap_ctx.reserved_bytes = 0;
                    }
                    if (JS_IsException(payload)) {
                        if (JS_IsHardUnwindActive(JS_GetRuntime(ctx_))) {
                            (void)user_call_handler_hard_unwind_hook(ctx_, this);
                            rollback_opened_proxies(cap_ctx);
                            payload = JS_UNDEFINED;
                            handler = JS_UNDEFINED;
                        } else {
                            workerlet::qjs::js_clear_catchable_exception(ctx_);
                            rollback_opened_proxies(cap_ctx);
                            payload = JS_NewError(ctx_);
                            JS_DefinePropertyValueStr(
                                ctx_, payload, "message",
                                JS_NewString(ctx_, "binding result materialization failed"),
                                JS_PROP_C_W_E);
                            handler = call.user_reject;
                        }
                    } else if (!commit_opened_proxies(cap_ctx, &commit_err)) {
                        JS_FreeValue(ctx_, payload);
                        rollback_opened_proxies(cap_ctx);
                        payload = JS_NewError(ctx_);
                        JS_DefinePropertyValueStr(
                            ctx_, payload, "message",
                            JS_NewString(ctx_, commit_err.empty() ? "binding result commit failed"
                                                                  : commit_err.c_str()),
                            JS_PROP_C_W_E);
                        handler = call.user_reject;
                    }
                }
            }
        } else {
            payload = workerlet::materialize_remote_error(ctx_, call.binding_error,
                                                          &user_binding_intrinsics_);
        }
        if (!JS_IsUndefined(handler)) {
            UserRequestTokenGuard settle_guard(this, call.request_id, call.owner_generation);
            JSValue settle = JS_Call(ctx_, handler, JS_UNDEFINED, 1, &payload);
            if (JS_IsException(settle)) {
                if (JS_IsHardUnwindActive(JS_GetRuntime(ctx_))) {
                    (void)user_call_handler_hard_unwind_hook(ctx_, this);
                } else {
                    workerlet::qjs::js_clear_catchable_exception(ctx_);
                }
            }
            JS_FreeValue(ctx_, settle);
        }
        JS_FreeValue(ctx_, payload);
        finish_binding_call(found);
    }
}

// Frees every cross-runtime JSValue a pending call owns and detaches any
// User AbortSignal listener so long-lived signals never retain settled calls.
void WorkerRuntime::self_finish_binding_call(PendingBindingCall& call) {
    teardown_unmaterialized_streams_in_value(call.input);
    call.input = workerlet::NeutralValue();
    if (call.input_frame_reserved) {
        binding_ledger_.release_frame(call.request_id, call.binding_id, call.input_accounted_bytes);
        call.input_frame_reserved = false;
        call.input_accounted_bytes = 0;
    }
    if (call.table_index < binding_tables_.size()) {
        JSContext* ctx = binding_tables_[call.table_index].ctx;
        if (ctx != NULL) {
            if (!JS_IsUndefined(call.abort_controller)) {
                JS_FreeValue(ctx, call.abort_controller);
                call.abort_controller = JS_UNDEFINED;
            }
            JS_FreeValue(ctx, call.binding_result);
            call.binding_result = JS_UNDEFINED;
        }
    }
    if (ctx_ != NULL) {
        if (!JS_IsUndefined(call.user_signal) && !JS_IsUndefined(call.user_abort_listener)) {
            workerlet::binding_signal_remove_abort_listener(
                ctx_, call.user_signal, call.user_abort_listener, &user_binding_intrinsics_);
        }
        JS_FreeValue(ctx_, call.user_abort_listener);
        call.user_abort_listener = JS_UNDEFINED;
        JS_FreeValue(ctx_, call.user_signal);
        call.user_signal = JS_UNDEFINED;
        JS_FreeValue(ctx_, call.user_resolve);
        call.user_resolve = JS_UNDEFINED;
        JS_FreeValue(ctx_, call.user_reject);
        call.user_reject = JS_UNDEFINED;
    }
    if (call.call_scope != NULL) {
        if (call.call_scope->has_user_timing && call.table_index < binding_tables_.size()) {
            call.call_scope->has_user_timing = false;
            clear_binding_user_timing_scope(binding_tables_[call.table_index],
                                            call.call_scope->call_id);
        }
        release_binding_call_scope(call.call_scope);
        call.call_scope = NULL;
    }
    if (call.owner_scope != NULL) {
        if (--call.owner_scope->refs == 0) {
            delete call.owner_scope;
        }
        call.owner_scope = NULL;
    }
}

void WorkerRuntime::finish_binding_call(std::map<uint64_t, PendingBindingCall>::iterator found) {
    if (found == pending_binding_calls_.end()) {
        return;
    }
    const uint64_t request_id = found->second.request_id;
    const std::string binding_id = found->second.binding_id;
    self_finish_binding_call(found->second);
    pending_binding_calls_.erase(found);
    binding_ledger_.release_call(request_id, binding_id);
}

// Exact-owner Binding teardown family (module-worker-runtime.md §4.3):
// unconditionally matches (request_id, owner_generation), treating
// owner_generation == 0 as an ordinary exact generation (never a wildcard).
void WorkerRuntime::cancel_binding_calls_for_owner(uint64_t request_id, uint64_t owner_generation) {
    for (std::map<uint64_t, PendingBindingCall>::iterator it = pending_binding_calls_.begin();
         it != pending_binding_calls_.end();) {
        PendingBindingCall& call = it->second;
        if (call.request_id != request_id || call.owner_generation != owner_generation) {
            ++it;
            continue;
        }
        if (call.state == BindingCallState::kQueued) {
            binding_scheduler_.cancel_call(call.table_index, it->first);
        }
        if (call.state == BindingCallState::kDispatched ||
            call.state == BindingCallState::kCanceling) {
            abort_binding_controller(call, call.state == BindingCallState::kCanceling);
        }
        if (!JS_IsUndefined(call.user_reject)) {
            UserRequestTokenGuard cancel_guard(this, call.request_id, call.owner_generation);
            JSValue error = JS_NewError(ctx_);
            JS_DefinePropertyValueStr(ctx_, error, "message",
                                      JS_NewString(ctx_, "binding call was canceled"),
                                      JS_PROP_C_W_E);
            JSValue settle = JS_Call(ctx_, call.user_reject, JS_UNDEFINED, 1, &error);
            if (JS_IsException(settle)) {
                JSValue exc = JS_GetException(ctx_);
                JS_FreeValue(ctx_, exc);
            }
            JS_FreeValue(ctx_, settle);
            JS_FreeValue(ctx_, error);
        }
        std::map<uint64_t, PendingBindingCall>::iterator doomed = it++;
        finish_binding_call(doomed);
    }
    teardown_binding_streams_for_owner(request_id, owner_generation);
    teardown_binding_handles_for_owner(request_id, owner_generation);
}

// Full-request Binding teardown family: allowed ONLY from enter_poison()
// and begin_graceful_shutdown() (and fallback when token is already NULL).
void WorkerRuntime::cancel_all_binding_calls_for_request(uint64_t request_id) {
    for (std::map<uint64_t, PendingBindingCall>::iterator it = pending_binding_calls_.begin();
         it != pending_binding_calls_.end();) {
        PendingBindingCall& call = it->second;
        if (call.request_id != request_id) {
            ++it;
            continue;
        }
        if (call.state == BindingCallState::kQueued) {
            binding_scheduler_.cancel_call(call.table_index, it->first);
        }
        if (call.state == BindingCallState::kDispatched ||
            call.state == BindingCallState::kCanceling) {
            abort_binding_controller(call, call.state == BindingCallState::kCanceling);
        }
        if (!JS_IsUndefined(call.user_reject)) {
            UserRequestTokenGuard cancel_guard(this, call.request_id, call.owner_generation);
            JSValue error = JS_NewError(ctx_);
            JS_DefinePropertyValueStr(ctx_, error, "message",
                                      JS_NewString(ctx_, "binding call was canceled"),
                                      JS_PROP_C_W_E);
            JSValue settle = JS_Call(ctx_, call.user_reject, JS_UNDEFINED, 1, &error);
            if (JS_IsException(settle)) {
                JSValue exc = JS_GetException(ctx_);
                JS_FreeValue(ctx_, exc);
            }
            JS_FreeValue(ctx_, settle);
            JS_FreeValue(ctx_, error);
        }
        std::map<uint64_t, PendingBindingCall>::iterator doomed = it++;
        finish_binding_call(doomed);
    }
    teardown_all_binding_streams_for_request(request_id);
    teardown_all_binding_handles_for_request(request_id);
}

} // namespace worker
} // namespace workerlet
