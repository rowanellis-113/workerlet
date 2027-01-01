#include "worker/worker_runtime_internal.h"

namespace workerlet {
namespace worker {

StagedAdmitStatus WorkerRuntime::admit_staged_chunk(uint64_t stream_id,
                                                    workerlet::BindingStreamRecord* rec,
                                                    StagedStreamChunk* chunk,
                                                    std::string* err_msg) {
    if (chunk->is_bytes) {
        if (chunk->blocks.empty()) {
            const bool ok = binding_streams_.admit_staged_shared_bytes(
                stream_id, std::shared_ptr<const std::vector<std::uint8_t>>(), 0, 0, 0,
                chunk->staged_frames_remaining, err_msg);
            chunk->staged_frames_remaining = 0;
            return ok ? StagedAdmitStatus::kCompleted : StagedAdmitStatus::kError;
        }
        while (!chunk->blocks.empty() && rec->credit_bytes > 0) {
            StagedByteBlock& blk = chunk->blocks.front();
            const size_t blk_size = blk.data ? blk.data->size() : 0;
            const size_t remaining = blk_size - blk.offset;
            const size_t piece =
                (std::min)(remaining,
                           (std::min)(rec->credit_bytes, workerlet::kBindingStreamMaxChunkBytes));
            const bool completes_block = (blk.offset + piece >= blk_size);
            const size_t transfer_bytes = completes_block ? blk_size : 0;
            const size_t consume_frames =
                completes_block
                    ? (chunk->blocks.size() == 1 ? chunk->staged_frames_remaining
                                                 : (chunk->staged_frames_remaining > 1 ? 1 : 0))
                    : 0;
            if (!binding_streams_.admit_staged_shared_bytes(stream_id, blk.data, blk.offset, piece,
                                                            transfer_bytes, consume_frames,
                                                            err_msg)) {
                return StagedAdmitStatus::kError;
            }
            blk.offset += piece;
            chunk->staged_frames_remaining -= consume_frames;
            if (completes_block) {
                chunk->blocks.pop_front();
            }
        }
        return chunk->blocks.empty() ? StagedAdmitStatus::kCompleted : StagedAdmitStatus::kBlocked;
    }
    const size_t weight = chunk->accounted_bytes > 0 ? chunk->accounted_bytes : 1;
    if (rec->credit_bytes < weight) {
        return StagedAdmitStatus::kBlocked;
    }
    const bool ok =
        binding_streams_.admit_staged_value(stream_id, std::move(chunk->value), weight, err_msg);
    chunk->staged_frames_remaining = 0;
    return ok ? StagedAdmitStatus::kCompleted : StagedAdmitStatus::kError;
}

bool WorkerRuntime::is_pending_consume_target(const BindingCloneContext* cctx, JSValueConst value) {
    return cctx != NULL && cctx->consume_batch.contains(value);
}

bool WorkerRuntime::reserve_binding_clone_bytes(size_t delta, std::string* error, void* opaque) {
    BindingCloneContext* cctx = static_cast<BindingCloneContext*>(opaque);
    if (delta == 0 || cctx == NULL || cctx->self == NULL || !cctx->reserve_ledger_bytes) {
        return true;
    }
    workerlet::BindingQuotaError qerr = workerlet::BindingQuotaError::kOk;
    if (!cctx->self->binding_ledger_.reserve_bytes(cctx->request_id, cctx->binding_id, delta,
                                                   &qerr)) {
        if (error != NULL) {
            *error = workerlet::binding_quota_error_message(qerr);
        }
        return false;
    }
    cctx->reserved_bytes += delta;
    return true;
}

bool WorkerRuntime::read_js_string_prop(JSContext* ctx, JSValueConst obj, const char* name,
                                        std::string* out) {
    JSValue val = JS_GetPropertyStr(ctx, obj, name);
    if (JS_IsException(val)) {
        JSValue exc = JS_GetException(ctx);
        JS_FreeValue(ctx, exc);
        return false;
    }
    if (!JS_IsString(val)) {
        JS_FreeValue(ctx, val);
        return false;
    }
    size_t len = 0;
    const char* s = JS_ToCStringLen(ctx, &len, val);
    if (s == NULL) {
        JSValue exc = JS_GetException(ctx);
        JS_FreeValue(ctx, exc);
        JS_FreeValue(ctx, val);
        return false;
    }
    out->assign(s, len);
    JS_FreeCString(ctx, s);
    JS_FreeValue(ctx, val);
    return true;
}

JSValue WorkerRuntime::make_js_flat_headers(
    JSContext* ctx, const std::vector<std::pair<std::string, std::string>>& headers) {
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        return arr;
    }
    uint32_t idx = 0;
    for (size_t i = 0; i < headers.size(); ++i) {
        JSValue k = JS_NewStringLen(ctx, headers[i].first.data(), headers[i].first.size());
        JSValue v = JS_NewStringLen(ctx, headers[i].second.data(), headers[i].second.size());
        if (JS_IsException(k) || JS_IsException(v) ||
            JS_SetPropertyUint32(ctx, arr, idx++, k) < 0 ||
            JS_SetPropertyUint32(ctx, arr, idx++, v) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

uint64_t WorkerRuntime::allocate_signal_bridge_id() {
    for (size_t probe = 0; probe <= active_signal_bridges_.size(); ++probe) {
        const uint64_t id = next_signal_bridge_id_++;
        if (next_signal_bridge_id_ == 0)
            next_signal_bridge_id_ = 1;
        if (id != 0 && active_signal_bridges_.count(id) == 0) {
            return id;
        }
    }
    return 0;
}

JSValue WorkerRuntime::on_binding_request_signal_abort(JSContext* ctx, JSValueConst, int,
                                                       JSValueConst*, int,
                                                       JSValueConst* func_data) {
    WorkerRuntime* self = g_worker;
    uint64_t bridge_id = 0;
    if (self == NULL || func_data == NULL ||
        !workerlet::binding_call_id_from_js(ctx, func_data[0], &bridge_id)) {
        return JS_UNDEFINED;
    }
    auto it = self->active_signal_bridges_.find(bridge_id);
    if (it == self->active_signal_bridges_.end() || it->second.aborted) {
        return JS_UNDEFINED;
    }
    ActiveBindingSignalBridge& sb = it->second;
    const workerlet::BindingRpcIntrinsics* intr =
        (sb.source_side == workerlet::BindingStreamSide::kUser)
            ? &self->user_binding_intrinsics_
            : (sb.table_index < self->binding_tables_.size()
                   ? &self->binding_tables_[sb.table_index].intrinsics
                   : NULL);
    JSValue reason_val = JS_UNDEFINED;
    workerlet::binding_signal_read_reason(ctx, sb.source_signal, intr, &reason_val);
    workerlet::capture_abort_reason(ctx, reason_val, intr, &sb.reason);
    JS_FreeValue(ctx, reason_val);
    sb.aborted = true;
    sb.abort_pending = true;
    self->signal_work_queue_.push_back(bridge_id);
    self->binding_scheduler_.wake();
    return JS_UNDEFINED;
}

void WorkerRuntime::teardown_signal_bridge(uint64_t bridge_id) {
    auto it = active_signal_bridges_.find(bridge_id);
    if (it == active_signal_bridges_.end()) {
        return;
    }
    ActiveBindingSignalBridge sb = std::move(it->second);
    active_signal_bridges_.erase(it);
    JSContext* src_ctx =
        (sb.source_side == workerlet::BindingStreamSide::kUser)
            ? ctx_
            : (sb.table_index < binding_tables_.size() ? binding_tables_[sb.table_index].ctx
                                                       : NULL);
    JSContext* dst_ctx =
        (sb.source_side == workerlet::BindingStreamSide::kUser)
            ? (sb.table_index < binding_tables_.size() ? binding_tables_[sb.table_index].ctx : NULL)
            : ctx_;
    const workerlet::BindingRpcIntrinsics* src_intr =
        (sb.source_side == workerlet::BindingStreamSide::kUser)
            ? &user_binding_intrinsics_
            : (sb.table_index < binding_tables_.size() ? &binding_tables_[sb.table_index].intrinsics
                                                       : NULL);
    if (src_ctx != NULL) {
        if (!JS_IsUndefined(sb.source_signal) && !JS_IsUndefined(sb.source_listener)) {
            workerlet::binding_signal_remove_abort_listener(src_ctx, sb.source_signal,
                                                            sb.source_listener, src_intr);
        }
        JS_FreeValue(src_ctx, sb.source_listener);
        JS_FreeValue(src_ctx, sb.source_signal);
    }
    if (dst_ctx != NULL) {
        JS_FreeValue(dst_ctx, sb.target_controller);
    }
}

bool WorkerRuntime::pump_binding_signal_bridges(size_t* control_budget) {
    if (control_budget == NULL) {
        return false;
    }
    while (*control_budget > 0 && !signal_work_queue_.empty() && !shutting_down_) {
        --(*control_budget);
        const uint64_t bridge_id = signal_work_queue_.front();
        signal_work_queue_.pop_front();
        auto it = active_signal_bridges_.find(bridge_id);
        if (it == active_signal_bridges_.end() || !it->second.abort_pending) {
            continue;
        }
        ActiveBindingSignalBridge& sb = it->second;
        sb.abort_pending = false;
        const workerlet::BindingStreamSide dst_side =
            (sb.source_side == workerlet::BindingStreamSide::kUser)
                ? workerlet::BindingStreamSide::kBinding
                : workerlet::BindingStreamSide::kUser;
        JSContext* dst_ctx =
            (dst_side == workerlet::BindingStreamSide::kUser)
                ? ctx_
                : (sb.table_index < binding_tables_.size() ? binding_tables_[sb.table_index].ctx
                                                           : NULL);
        const workerlet::BindingRpcIntrinsics* dst_intr =
            (dst_side == workerlet::BindingStreamSide::kUser)
                ? &user_binding_intrinsics_
                : (sb.table_index < binding_tables_.size()
                       ? &binding_tables_[sb.table_index].intrinsics
                       : NULL);
        if (dst_ctx != NULL && JS_IsObject(sb.target_controller)) {
            auto fire = [&]() {
                JSValue reason = workerlet::materialize_abort_reason(dst_ctx, sb.reason, dst_intr);
                if (JS_IsException(reason)) {
                    JSValue exc = JS_GetException(dst_ctx);
                    JS_FreeValue(dst_ctx, exc);
                    call_js_method_ignore(dst_ctx, sb.target_controller, "abort", 0, NULL);
                } else {
                    call_js_method_ignore(dst_ctx, sb.target_controller, "abort", 1, &reason);
                    JS_FreeValue(dst_ctx, reason);
                }
            };
            run_in_stream_side(dst_side, sb.owner_binding_id, sb.owner_request_id,
                               sb.owner_generation, fire);
            teardown_signal_bridge(bridge_id);
        } else {
            // F6: Target proxy controller has not materialized yet (call is
            // still queued). Detach source listener now, but retain
            // `sb.aborted == true` and `sb.reason` until target
            // materialization delivers the abort once (or request/call
            // teardown cleans it up).
            JSContext* src_ctx =
                (sb.source_side == workerlet::BindingStreamSide::kUser)
                    ? ctx_
                    : (sb.table_index < binding_tables_.size() ? binding_tables_[sb.table_index].ctx
                                                               : NULL);
            const workerlet::BindingRpcIntrinsics* src_intr =
                (sb.source_side == workerlet::BindingStreamSide::kUser)
                    ? &user_binding_intrinsics_
                    : (sb.table_index < binding_tables_.size()
                           ? &binding_tables_[sb.table_index].intrinsics
                           : NULL);
            if (src_ctx != NULL) {
                if (!JS_IsUndefined(sb.source_signal) && !JS_IsUndefined(sb.source_listener)) {
                    workerlet::binding_signal_remove_abort_listener(src_ctx, sb.source_signal,
                                                                    sb.source_listener, src_intr);
                }
                JS_FreeValue(src_ctx, sb.source_listener);
                sb.source_listener = JS_UNDEFINED;
                JS_FreeValue(src_ctx, sb.source_signal);
                sb.source_signal = JS_UNDEFINED;
            }
        }
    }
    return !signal_work_queue_.empty() && !shutting_down_;
}

JSContext* WorkerRuntime::stream_side_ctx(const workerlet::BindingStreamRecord& rec,
                                          workerlet::BindingStreamSide side) const {
    if (side == workerlet::BindingStreamSide::kUser) {
        return ctx_;
    }
    return rec.table_index < binding_tables_.size() ? binding_tables_[rec.table_index].ctx : NULL;
}

const BindingJsBridge* WorkerRuntime::stream_side_bridge(const workerlet::BindingStreamRecord& rec,
                                                         workerlet::BindingStreamSide side) const {
    if (side == workerlet::BindingStreamSide::kUser) {
        return &user_binding_bridge_;
    }
    return rec.table_index < binding_tables_.size() ? &binding_tables_[rec.table_index].js_bridge
                                                    : NULL;
}

const workerlet::BindingRpcIntrinsics*
WorkerRuntime::stream_side_intrinsics(const workerlet::BindingStreamRecord& rec,
                                      workerlet::BindingStreamSide side) const {
    if (side == workerlet::BindingStreamSide::kUser) {
        return &user_binding_intrinsics_;
    }
    return rec.table_index < binding_tables_.size() ? &binding_tables_[rec.table_index].intrinsics
                                                    : NULL;
}

void WorkerRuntime::schedule_stream_work(uint64_t stream_id) {
    if (stream_id == 0 || shutting_down_) {
        return;
    }
    if (stream_work_set_.insert(stream_id).second) {
        stream_work_queue_.push_back(stream_id);
    }
    binding_scheduler_.wake();
}

void WorkerRuntime::call_js_method_ignore(JSContext* ctx, JSValueConst obj, const char* name,
                                          int argc, JSValueConst* argv) {
    if (ctx == NULL || !JS_IsObject(obj)) {
        return;
    }
    JSValue fn = JS_GetPropertyStr(ctx, obj, name);
    if (JS_IsException(fn)) {
        JSValue exc = JS_GetException(ctx);
        JS_FreeValue(ctx, exc);
        return;
    }
    if (JS_IsFunction(ctx, fn)) {
        JSValue ret = JS_Call(ctx, fn, obj, argc, argv);
        if (JS_IsException(ret)) {
            JSValue exc = JS_GetException(ctx);
            JS_FreeValue(ctx, exc);
        } else {
            JS_FreeValue(ctx, ret);
        }
    }
    JS_FreeValue(ctx, fn);
}

void WorkerRuntime::settle_and_clear_promise(JSContext* ctx, JSValue* resolve_slot,
                                             JSValue* reject_slot, bool is_reject,
                                             JSValueConst arg) {
    if (ctx == NULL) {
        return;
    }
    JSValue fn = is_reject ? *reject_slot : *resolve_slot;
    JSValue other = is_reject ? *resolve_slot : *reject_slot;
    *resolve_slot = JS_UNDEFINED;
    *reject_slot = JS_UNDEFINED;
    JS_FreeValue(ctx, other);
    if (JS_IsFunction(ctx, fn)) {
        JSValue val = JS_DupValue(ctx, arg);
        JSValue ret = JS_Call(ctx, fn, JS_UNDEFINED, 1, &val);
        JS_FreeValue(ctx, val);
        if (JS_IsException(ret)) {
            JSValue exc = JS_GetException(ctx);
            JS_FreeValue(ctx, exc);
        } else {
            JS_FreeValue(ctx, ret);
        }
    }
    JS_FreeValue(ctx, fn);
}

// F4: Synchronous native owner predicate invoked by User-side stream proxy
// guards BEFORE js/streams.js mutates stream, reader, writer, or controller
// state.
JSValue WorkerRuntime::js_binding_stream_check_owner(JSContext* ctx, JSValueConst, int,
                                                     JSValueConst*, int, JSValueConst* func_data) {
    WorkerRuntime* self = g_worker;
    uint64_t owner_request_id = 0;
    if (self == NULL || func_data == NULL ||
        !workerlet::binding_call_id_from_js(ctx, func_data[0], &owner_request_id)) {
        return JS_FALSE;
    }
    if (ctx != self->ctx_) {
        return JS_TRUE;
    }
    RequestToken* token = self->require_active_request(ctx, 0, false, true);
    if (JS_HasException(ctx)) {
        JSValue exc = JS_GetException(ctx);
        JS_FreeValue(ctx, exc);
        return JS_FALSE;
    }
    return (token != NULL && token->request_id == owner_request_id) ? JS_TRUE : JS_FALSE;
}

bool WorkerRuntime::verify_user_stream_owner(JSContext* ctx,
                                             const workerlet::BindingStreamRecord& rec,
                                             JSValue* out_rejection) {
    if (ctx != ctx_) {
        return true;
    }
    RequestToken* token = require_active_request(ctx, 0, false, true);
    if (token != NULL && token->request_id == rec.owner_request_id) {
        return true;
    }
    JSValue err = workerlet::materialize_remote_error(
        ctx,
        workerlet::RemoteErrorInfo::make_dom_exception(
            "InvalidStateError", "Cannot use Binding stream proxy outside its owning request"),
        &user_binding_intrinsics_);
    *out_rejection = make_binding_rejected_promise(ctx, err);
    return false;
}

workerlet::BindingCloneHookResult
WorkerRuntime::try_capture_binding_object(JSContext* ctx, JSValueConst value,
                                          workerlet::NeutralValue* out, std::string* error,
                                          void* opaque) {
    BindingCloneContext* cctx = static_cast<BindingCloneContext*>(opaque);
    if (cctx == NULL || cctx->self == NULL) {
        return workerlet::BindingCloneHookResult::kUnhandled;
    }
    WorkerRuntime* self = cctx->self;
    const BindingJsBridge* bridge = (cctx->side == workerlet::BindingStreamSide::kUser)
                                        ? &self->user_binding_bridge_
                                        : (cctx->table_index < self->binding_tables_.size()
                                               ? &self->binding_tables_[cctx->table_index].js_bridge
                                               : NULL);
    if (bridge == NULL) {
        return workerlet::BindingCloneHookResult::kUnhandled;
    }
    // Internal stream/HTTP brand checks execute precompiled bootstrap JS
    // (including intentional caught TypeErrors for non-stream objects) and
    // must never pause stepping or pause-on-caught-exceptions.
    InspectorSkipPausesGuard skip_pauses(ctx);

    // 1. ReadableStream transfer check (brand + unlocked + undisturbed).
    if (JS_IsFunction(ctx, bridge->check_readable_transferable)) {
        JSValue arg = JS_DupValue(ctx, value);
        JSValue rc = JS_Call(ctx, bridge->check_readable_transferable, JS_UNDEFINED, 1, &arg);
        JS_FreeValue(ctx, arg);
        if (JS_IsException(rc)) {
            JSValue exc = JS_GetException(ctx);
            JS_FreeValue(ctx, exc);
        } else {
            int32_t status = -1;
            JS_ToInt32(ctx, &status, rc);
            JS_FreeValue(ctx, rc);
            if (status == 1) {
                if (error != NULL)
                    *error = "ReadableStream is locked";
                return workerlet::BindingCloneHookResult::kFailed;
            }
            if (status == 2) {
                if (error != NULL)
                    *error = "ReadableStream is disturbed or errored";
                return workerlet::BindingCloneHookResult::kFailed;
            }
            if (status == 3) {
                if (error != NULL)
                    *error = "InvalidStateError: Cannot transfer Binding stream proxy outside "
                             "its owning request";
                return workerlet::BindingCloneHookResult::kFailed;
            }
            if (status == 0) {
                if (!reserve_binding_clone_bytes(16, error, opaque)) {
                    return workerlet::BindingCloneHookResult::kFailed;
                }
                uint64_t stream_id = 0;
                workerlet::BindingQuotaError qerr = workerlet::BindingQuotaError::kOk;
                if (!self->binding_streams_.open_stream(
                        workerlet::BindingStreamKind::kReadable, cctx->side, cctx->request_id,
                        cctx->binding_id, cctx->table_index, &stream_id, &qerr,
                        workerlet::kBindingStreamInitialCreditBytes, cctx->owner_generation)) {
                    if (error != NULL)
                        *error = workerlet::binding_quota_error_message(qerr);
                    return workerlet::BindingCloneHookResult::kFailed;
                }
                JSValue id_js = workerlet::binding_call_id_to_js(ctx, stream_id);
                JSValue on_chunk = JS_NewCFunctionData2(ctx, on_binding_readable_chunk,
                                                        "onStreamChunk", 1, 0, 1, &id_js);
                JSValue on_end = JS_NewCFunctionData2(ctx, on_binding_readable_end, "onStreamEnd",
                                                      0, 0, 1, &id_js);
                JSValue on_err = JS_NewCFunctionData2(ctx, on_binding_readable_error,
                                                      "onStreamError", 1, 0, 1, &id_js);
                JS_FreeValue(ctx, id_js);
                if (JS_IsException(on_chunk) || JS_IsException(on_end) || JS_IsException(on_err)) {
                    JS_FreeValue(ctx, on_chunk);
                    JS_FreeValue(ctx, on_end);
                    JS_FreeValue(ctx, on_err);
                    self->binding_streams_.close_and_erase(stream_id);
                    if (error != NULL)
                        *error = "failed to allocate stream callbacks";
                    return workerlet::BindingCloneHookResult::kFailed;
                }
                JSValue args[4] = {JS_DupValue(ctx, value), on_chunk, on_end, on_err};
                JSValue src_handle =
                    JS_Call(ctx, bridge->attach_readable_source, JS_UNDEFINED, 4, args);
                JS_FreeValue(ctx, args[0]);
                if (JS_IsException(src_handle) || !JS_IsObject(src_handle)) {
                    if (JS_IsException(src_handle)) {
                        JSValue exc = JS_GetException(ctx);
                        JS_FreeValue(ctx, exc);
                    } else {
                        JS_FreeValue(ctx, src_handle);
                    }
                    JS_FreeValue(ctx, on_chunk);
                    JS_FreeValue(ctx, on_end);
                    JS_FreeValue(ctx, on_err);
                    self->binding_streams_.close_and_erase(stream_id);
                    if (error != NULL)
                        *error = "failed to lock ReadableStream source";
                    return workerlet::BindingCloneHookResult::kFailed;
                }
                ActiveBindingStream ep;
                ep.readable_source = src_handle;
                ep.on_chunk_cb = on_chunk;
                ep.on_end_cb = on_end;
                ep.on_error_cb = on_err;
                self->active_binding_streams_.emplace(stream_id, std::move(ep));
                cctx->opened_streams.push_back(stream_id);
                out->kind = workerlet::NeutralValue::Kind::kReadableStreamProxy;
                out->stream_id = stream_id;
                return workerlet::BindingCloneHookResult::kCaptured;
            }
        }
    }

    // 2. WritableStream transfer check (brand + unlocked + writable).
    if (JS_IsFunction(ctx, bridge->check_writable_transferable)) {
        JSValue arg = JS_DupValue(ctx, value);
        JSValue rc = JS_Call(ctx, bridge->check_writable_transferable, JS_UNDEFINED, 1, &arg);
        JS_FreeValue(ctx, arg);
        if (JS_IsException(rc)) {
            JSValue exc = JS_GetException(ctx);
            JS_FreeValue(ctx, exc);
        } else {
            int32_t status = -1;
            JS_ToInt32(ctx, &status, rc);
            JS_FreeValue(ctx, rc);
            if (status == 1) {
                if (error != NULL)
                    *error = "WritableStream is locked";
                return workerlet::BindingCloneHookResult::kFailed;
            }
            if (status == 2) {
                if (error != NULL)
                    *error = "WritableStream is closed or errored";
                return workerlet::BindingCloneHookResult::kFailed;
            }
            if (status == 3) {
                if (error != NULL)
                    *error = "InvalidStateError: Cannot transfer Binding stream proxy outside "
                             "its owning request";
                return workerlet::BindingCloneHookResult::kFailed;
            }
            if (status == 0) {
                if (!reserve_binding_clone_bytes(16, error, opaque)) {
                    return workerlet::BindingCloneHookResult::kFailed;
                }
                // For WritableStream, the transferring side owns the sink
                // (consumer) while the receiving side gets the writer proxy
                // (producer).
                const workerlet::BindingStreamSide producer_side =
                    (cctx->side == workerlet::BindingStreamSide::kUser)
                        ? workerlet::BindingStreamSide::kBinding
                        : workerlet::BindingStreamSide::kUser;
                uint64_t stream_id = 0;
                workerlet::BindingQuotaError qerr = workerlet::BindingQuotaError::kOk;
                if (!self->binding_streams_.open_stream(
                        workerlet::BindingStreamKind::kWritable, producer_side, cctx->request_id,
                        cctx->binding_id, cctx->table_index, &stream_id, &qerr,
                        workerlet::kBindingStreamInitialCreditBytes, cctx->owner_generation)) {
                    if (error != NULL)
                        *error = workerlet::binding_quota_error_message(qerr);
                    return workerlet::BindingCloneHookResult::kFailed;
                }
                JSValue id_js = workerlet::binding_call_id_to_js(ctx, stream_id);
                JSValue on_wdone = JS_NewCFunctionData2(ctx, on_binding_writable_write_done,
                                                        "onSinkWriteDone", 0, 0, 1, &id_js);
                JSValue on_werr = JS_NewCFunctionData2(ctx, on_binding_writable_write_err,
                                                       "onSinkWriteErr", 1, 0, 1, &id_js);
                JSValue on_cdone = JS_NewCFunctionData2(ctx, on_binding_writable_close_done,
                                                        "onSinkCloseDone", 0, 0, 1, &id_js);
                JSValue on_cerr = JS_NewCFunctionData2(ctx, on_binding_writable_close_err,
                                                       "onSinkCloseErr", 1, 0, 1, &id_js);
                JS_FreeValue(ctx, id_js);
                if (JS_IsException(on_wdone) || JS_IsException(on_werr) ||
                    JS_IsException(on_cdone) || JS_IsException(on_cerr)) {
                    JS_FreeValue(ctx, on_wdone);
                    JS_FreeValue(ctx, on_werr);
                    JS_FreeValue(ctx, on_cdone);
                    JS_FreeValue(ctx, on_cerr);
                    self->binding_streams_.close_and_erase(stream_id);
                    if (error != NULL)
                        *error = "failed to allocate writable sink callbacks";
                    return workerlet::BindingCloneHookResult::kFailed;
                }
                JSValue sink_arg = JS_DupValue(ctx, value);
                JSValue sink_handle =
                    JS_Call(ctx, bridge->attach_writable_source, JS_UNDEFINED, 1, &sink_arg);
                JS_FreeValue(ctx, sink_arg);
                if (JS_IsException(sink_handle) || !JS_IsObject(sink_handle)) {
                    if (JS_IsException(sink_handle)) {
                        JSValue exc = JS_GetException(ctx);
                        JS_FreeValue(ctx, exc);
                    } else {
                        JS_FreeValue(ctx, sink_handle);
                    }
                    JS_FreeValue(ctx, on_wdone);
                    JS_FreeValue(ctx, on_werr);
                    JS_FreeValue(ctx, on_cdone);
                    JS_FreeValue(ctx, on_cerr);
                    self->binding_streams_.close_and_erase(stream_id);
                    if (error != NULL)
                        *error = "failed to lock WritableStream sink";
                    return workerlet::BindingCloneHookResult::kFailed;
                }
                ActiveBindingStream ep;
                ep.writable_sink = sink_handle;
                ep.on_write_done_cb = on_wdone;
                ep.on_write_err_cb = on_werr;
                ep.on_close_done_cb = on_cdone;
                ep.on_close_err_cb = on_cerr;
                self->active_binding_streams_.emplace(stream_id, std::move(ep));
                cctx->opened_streams.push_back(stream_id);
                out->kind = workerlet::NeutralValue::Kind::kWritableStreamProxy;
                out->stream_id = stream_id;
                return workerlet::BindingCloneHookResult::kCaptured;
            }
        }
    }

    // 3. Controlled Request proxy (M4C).
    if (JS_IsFunction(ctx, bridge->inspect_request)) {
        JSValue arg = JS_DupValue(ctx, value);
        JSValue info = JS_Call(ctx, bridge->inspect_request, JS_UNDEFINED, 1, &arg);
        JS_FreeValue(ctx, arg);
        if (JS_IsException(info)) {
            JSValue exc = JS_GetException(ctx);
            JS_FreeValue(ctx, exc);
            if (error != NULL)
                *error = "Request inspection failed";
            return workerlet::BindingCloneHookResult::kFailed;
        }
        if (JS_IsObject(info)) {
            std::string inspect_err;
            if (read_js_string_prop(ctx, info, "error", &inspect_err)) {
                JS_FreeValue(ctx, info);
                if (error != NULL)
                    *error = inspect_err;
                return workerlet::BindingCloneHookResult::kFailed;
            }
            if (is_pending_consume_target(cctx, value)) {
                JS_FreeValue(ctx, info);
                if (error != NULL)
                    *error = "Request body is already used";
                return workerlet::BindingCloneHookResult::kFailed;
            }
            workerlet::NeutralHttpRequest req;
            if (!workerlet::extract_neutral_http_request_meta(
                    ctx, info, &req, reserve_binding_clone_bytes, opaque, error)) {
                JS_FreeValue(ctx, info);
                return workerlet::BindingCloneHookResult::kFailed;
            }
            JSValue headers_val = JS_GetPropertyStr(ctx, info, "headers");
            const bool headers_ok = workerlet::extract_neutral_header_pairs(
                ctx, headers_val, &req.headers, reserve_binding_clone_bytes, opaque, error);
            JS_FreeValue(ctx, headers_val);
            if (!headers_ok) {
                JS_FreeValue(ctx, info);
                return workerlet::BindingCloneHookResult::kFailed;
            }

            JSValue body_kind_val = JS_GetPropertyStr(ctx, info, "bodyKind");
            int32_t body_kind = 0;
            JS_ToInt32(ctx, &body_kind, body_kind_val);
            JS_FreeValue(ctx, body_kind_val);
            req.body_kind = body_kind;
            if (body_kind == 1) {
                JSValue bytes_val = JS_GetPropertyStr(ctx, info, "inlineBytes");
                if (JS_IsException(bytes_val)) {
                    workerlet::qjs::js_clear_catchable_exception(ctx);
                    JS_FreeValue(ctx, info);
                    if (error != NULL) {
                        *error = "Request inlineBytes is unreadable";
                    }
                    return workerlet::BindingCloneHookResult::kFailed;
                }
                size_t blen = 0;
                uint8_t* bptr = JS_GetUint8Array(ctx, &blen, bytes_val);
                if (bptr == NULL && JS_HasException(ctx)) {
                    workerlet::qjs::js_clear_catchable_exception(ctx);
                    JS_FreeValue(ctx, bytes_val);
                    JS_FreeValue(ctx, info);
                    if (error != NULL) {
                        *error = "Request inlineBytes is detached or invalid";
                    }
                    return workerlet::BindingCloneHookResult::kFailed;
                }
                if (bptr != NULL && blen > 0) {
                    if (!reserve_binding_clone_bytes(blen, error, opaque)) {
                        JS_FreeValue(ctx, bytes_val);
                        JS_FreeValue(ctx, info);
                        return workerlet::BindingCloneHookResult::kFailed;
                    }
                    req.inline_bytes.assign(bptr, bptr + blen);
                }
                JS_FreeValue(ctx, bytes_val);
            } else if (body_kind == 2) {
                JSValue bstream = JS_GetPropertyStr(ctx, info, "bodyStream");
                workerlet::NeutralValue stream_nv;
                const workerlet::BindingCloneHookResult sres =
                    try_capture_binding_object(ctx, bstream, &stream_nv, error, opaque);
                JS_FreeValue(ctx, bstream);
                if (sres != workerlet::BindingCloneHookResult::kCaptured ||
                    stream_nv.kind != workerlet::NeutralValue::Kind::kReadableStreamProxy) {
                    JS_FreeValue(ctx, info);
                    if (error != NULL && error->empty()) {
                        *error = "Request body stream is not transferable";
                    }
                    return workerlet::BindingCloneHookResult::kFailed;
                }
                req.body_stream_id = stream_nv.stream_id;
            }

            JSValue sig_val = JS_GetPropertyStr(ctx, info, "signal");
            if (JS_IsObject(sig_val)) {
                const workerlet::BindingRpcIntrinsics* src_intr =
                    (cctx->side == workerlet::BindingStreamSide::kUser)
                        ? &self->user_binding_intrinsics_
                        : (cctx->table_index < self->binding_tables_.size()
                               ? &self->binding_tables_[cctx->table_index].intrinsics
                               : NULL);
                bool is_aborted = false;
                if (workerlet::binding_signal_is_aborted(ctx, sig_val, src_intr, &is_aborted)) {
                    const uint64_t bid = self->allocate_signal_bridge_id();
                    if (bid != 0) {
                        ActiveBindingSignalBridge sb;
                        sb.bridge_id = bid;
                        sb.owner_request_id = cctx->request_id;
                        sb.owner_generation = cctx->owner_generation;
                        sb.owner_binding_id = cctx->binding_id;
                        sb.table_index = cctx->table_index;
                        sb.source_side = cctx->side;
                        if (is_aborted) {
                            JSValue reason_val = JS_UNDEFINED;
                            workerlet::binding_signal_read_reason(ctx, sig_val, src_intr,
                                                                  &reason_val);
                            workerlet::capture_abort_reason(ctx, reason_val, src_intr, &sb.reason);
                            JS_FreeValue(ctx, reason_val);
                            sb.aborted = true;
                            req.signal_pre_aborted = true;
                        } else {
                            JSValue bid_js = workerlet::binding_call_id_to_js(ctx, bid);
                            JSValue listener =
                                JS_NewCFunctionData2(ctx, on_binding_request_signal_abort,
                                                     "onReqSignalAbort", 0, 0, 1, &bid_js);
                            JS_FreeValue(ctx, bid_js);
                            if (!JS_IsException(listener) &&
                                workerlet::binding_signal_add_abort_listener(ctx, sig_val, listener,
                                                                             src_intr)) {
                                sb.source_signal = JS_DupValue(ctx, sig_val);
                                sb.source_listener = listener;
                            } else {
                                if (JS_IsException(listener)) {
                                    JSValue exc = JS_GetException(ctx);
                                    JS_FreeValue(ctx, exc);
                                } else {
                                    JS_FreeValue(ctx, listener);
                                }
                            }
                        }
                        self->active_signal_bridges_.emplace(bid, std::move(sb));
                        cctx->opened_signals.push_back(bid);
                        req.signal_bridge_id = bid;
                    }
                }
            }
            JS_FreeValue(ctx, sig_val);
            JSValue needs_consume_val = JS_GetPropertyStr(ctx, info, "needsCommitConsume");
            const bool needs_commit_consume =
                !JS_IsException(needs_consume_val) && JS_ToBool(ctx, needs_consume_val) != 0;
            if (JS_IsException(needs_consume_val)) {
                JSValue exc = JS_GetException(ctx);
                JS_FreeValue(ctx, exc);
            } else {
                JS_FreeValue(ctx, needs_consume_val);
            }
            if (needs_commit_consume) {
                cctx->consume_batch.add_target(ctx, value);
            }
            JS_FreeValue(ctx, info);
            out->kind = workerlet::NeutralValue::Kind::kRequestProxy;
            out->request = std::move(req);
            return workerlet::BindingCloneHookResult::kCaptured;
        }
        JS_FreeValue(ctx, info);
    }

    // 4. Controlled Response proxy (M4C).
    if (JS_IsFunction(ctx, bridge->inspect_response)) {
        JSValue arg = JS_DupValue(ctx, value);
        JSValue info = JS_Call(ctx, bridge->inspect_response, JS_UNDEFINED, 1, &arg);
        JS_FreeValue(ctx, arg);
        if (JS_IsException(info)) {
            JSValue exc = JS_GetException(ctx);
            JS_FreeValue(ctx, exc);
            if (error != NULL)
                *error = "Response inspection failed";
            return workerlet::BindingCloneHookResult::kFailed;
        }
        if (JS_IsObject(info)) {
            std::string inspect_err;
            if (read_js_string_prop(ctx, info, "error", &inspect_err)) {
                JS_FreeValue(ctx, info);
                if (error != NULL)
                    *error = inspect_err;
                return workerlet::BindingCloneHookResult::kFailed;
            }
            if (is_pending_consume_target(cctx, value)) {
                JS_FreeValue(ctx, info);
                if (error != NULL)
                    *error = "Response body is already used";
                return workerlet::BindingCloneHookResult::kFailed;
            }
            workerlet::NeutralHttpResponse res;
            if (!workerlet::extract_neutral_http_response_meta(
                    ctx, info, &res, reserve_binding_clone_bytes, opaque, error)) {
                JS_FreeValue(ctx, info);
                return workerlet::BindingCloneHookResult::kFailed;
            }
            JSValue headers_val = JS_GetPropertyStr(ctx, info, "headers");
            const bool headers_ok = workerlet::extract_neutral_header_pairs(
                ctx, headers_val, &res.headers, reserve_binding_clone_bytes, opaque, error);
            JS_FreeValue(ctx, headers_val);
            if (!headers_ok) {
                JS_FreeValue(ctx, info);
                return workerlet::BindingCloneHookResult::kFailed;
            }

            JSValue body_kind_val = JS_GetPropertyStr(ctx, info, "bodyKind");
            int32_t body_kind = 0;
            JS_ToInt32(ctx, &body_kind, body_kind_val);
            JS_FreeValue(ctx, body_kind_val);
            res.body_kind = body_kind;
            if (body_kind == 1) {
                JSValue bytes_val = JS_GetPropertyStr(ctx, info, "inlineBytes");
                if (JS_IsException(bytes_val)) {
                    workerlet::qjs::js_clear_catchable_exception(ctx);
                    JS_FreeValue(ctx, info);
                    if (error != NULL) {
                        *error = "Response inlineBytes is unreadable";
                    }
                    return workerlet::BindingCloneHookResult::kFailed;
                }
                size_t blen = 0;
                uint8_t* bptr = JS_GetUint8Array(ctx, &blen, bytes_val);
                if (bptr == NULL && JS_HasException(ctx)) {
                    workerlet::qjs::js_clear_catchable_exception(ctx);
                    JS_FreeValue(ctx, bytes_val);
                    JS_FreeValue(ctx, info);
                    if (error != NULL) {
                        *error = "Response inlineBytes is detached or invalid";
                    }
                    return workerlet::BindingCloneHookResult::kFailed;
                }
                if (bptr != NULL && blen > 0) {
                    if (!reserve_binding_clone_bytes(blen, error, opaque)) {
                        JS_FreeValue(ctx, bytes_val);
                        JS_FreeValue(ctx, info);
                        return workerlet::BindingCloneHookResult::kFailed;
                    }
                    res.inline_bytes.assign(bptr, bptr + blen);
                }
                JS_FreeValue(ctx, bytes_val);
            } else if (body_kind == 2) {
                JSValue bstream = JS_GetPropertyStr(ctx, info, "bodyStream");
                workerlet::NeutralValue stream_nv;
                const workerlet::BindingCloneHookResult sres =
                    try_capture_binding_object(ctx, bstream, &stream_nv, error, opaque);
                JS_FreeValue(ctx, bstream);
                if (sres != workerlet::BindingCloneHookResult::kCaptured ||
                    stream_nv.kind != workerlet::NeutralValue::Kind::kReadableStreamProxy) {
                    JS_FreeValue(ctx, info);
                    if (error != NULL && error->empty()) {
                        *error = "Response body stream is not transferable";
                    }
                    return workerlet::BindingCloneHookResult::kFailed;
                }
                res.body_stream_id = stream_nv.stream_id;
            }
            JSValue needs_consume_val = JS_GetPropertyStr(ctx, info, "needsCommitConsume");
            const bool needs_commit_consume =
                !JS_IsException(needs_consume_val) && JS_ToBool(ctx, needs_consume_val) != 0;
            if (JS_IsException(needs_consume_val)) {
                JSValue exc = JS_GetException(ctx);
                JS_FreeValue(ctx, exc);
            } else {
                JS_FreeValue(ctx, needs_consume_val);
            }
            if (needs_commit_consume) {
                cctx->consume_batch.add_target(ctx, value);
            }
            JS_FreeValue(ctx, info);
            out->kind = workerlet::NeutralValue::Kind::kResponseProxy;
            out->response = std::move(res);
            return workerlet::BindingCloneHookResult::kCaptured;
        }
        JS_FreeValue(ctx, info);
    }

    // 5. Reject passing User RpcHandleStub values across Binding calls
    // (and fence foreign-request handle misuse fail-closed).
    if (cctx->side == workerlet::BindingStreamSide::kUser &&
        self->binding_handle_stub_class_id_ != 0) {
        BindingHandleStubOpaque* op = static_cast<BindingHandleStubOpaque*>(
            JS_GetOpaque(value, self->binding_handle_stub_class_id_));
        if (op != NULL) {
            if (op->owner_request_id != cctx->request_id) {
                if (error != NULL) {
                    *error = "InvalidStateError: Cannot pass binding handle outside its "
                             "owning request";
                }
            } else {
                if (error != NULL) {
                    *error = "RpcTarget handle stub cannot be passed back to Binding";
                }
            }
            return workerlet::BindingCloneHookResult::kFailed;
        }
    }

    // 6. Native-branded RpcTarget capture (M4D: Binding -> User).
    if (cctx->side == workerlet::BindingStreamSide::kBinding &&
        JS_IsFunction(ctx, bridge->is_rpc_target) &&
        cctx->table_index < self->binding_tables_.size()) {
        JSValue arg = JS_DupValue(ctx, value);
        JSValue is_target = JS_Call(ctx, bridge->is_rpc_target, JS_UNDEFINED, 1, &arg);
        JS_FreeValue(ctx, arg);
        if (JS_IsException(is_target)) {
            JSValue exc = JS_GetException(ctx);
            JS_FreeValue(ctx, exc);
            if (error != NULL)
                *error = "RpcTarget brand check failed";
            return workerlet::BindingCloneHookResult::kFailed;
        }
        const bool matched = JS_ToBool(ctx, is_target) != 0;
        JS_FreeValue(ctx, is_target);
        if (matched) {
            const BindingRuntimeMethodTable& table = self->binding_tables_[cctx->table_index];
            std::vector<std::string> methods;
            std::map<std::string, JSValue> method_fns;
            if (!workerlet::inspect_rpc_target_methods(
                    ctx, value, table.rpc_target_proto, table.intrinsics.object_proto,
                    workerlet::kBindingHandleMaxMethods, &methods, &method_fns,
                    reserve_binding_clone_bytes, opaque, error)) {
                return workerlet::BindingCloneHookResult::kFailed;
            }
            auto free_method_fns = [&]() {
                for (auto mit = method_fns.begin(); mit != method_fns.end(); ++mit) {
                    JS_FreeValue(ctx, mit->second);
                }
                method_fns.clear();
            };
            // Lease deadline is strictly clamped <= request_deadline_ns (or active tail
            // deadline_ns when responses_ is already erased).
            uint64_t lease_deadline_ns = 0;
            const auto resp_it = self->responses_.find(cctx->request_id);
            if (resp_it != self->responses_.end()) {
                lease_deadline_ns = resp_it->second.deadline_ns;
            } else {
                const auto tok_it = self->token_registry_.find(cctx->owner_generation);
                if (tok_it != self->token_registry_.end() && tok_it->second != NULL) {
                    lease_deadline_ns = tok_it->second->deadline_ns;
                }
            }
            if (JS_IsFunction(ctx, bridge->get_rpc_target_lease_ms)) {
                JSValue larg = JS_DupValue(ctx, value);
                JSValue lval =
                    JS_Call(ctx, bridge->get_rpc_target_lease_ms, JS_UNDEFINED, 1, &larg);
                JS_FreeValue(ctx, larg);
                if (!JS_IsException(lval)) {
                    double lms = 0;
                    if (JS_ToFloat64(ctx, &lms, lval) == 0 && std::isfinite(lms) && lms > 0.0) {
                        const uint64_t now_ns = uv_hrtime();
                        const uint64_t max_ms =
                            (std::numeric_limits<uint64_t>::max)() / UINT64_C(1000000);
                        const uint64_t clamped_ms = (lms >= static_cast<double>(max_ms))
                                                        ? max_ms
                                                        : static_cast<uint64_t>(lms);
                        const uint64_t delta_ns = clamped_ms * UINT64_C(1000000);
                        const uint64_t requested_deadline =
                            ((std::numeric_limits<uint64_t>::max)() - now_ns >= delta_ns)
                                ? (now_ns + delta_ns)
                                : (std::numeric_limits<uint64_t>::max)();
                        if (lease_deadline_ns == 0 || requested_deadline < lease_deadline_ns) {
                            lease_deadline_ns = requested_deadline;
                        }
                    }
                } else {
                    JSValue exc = JS_GetException(ctx);
                    JS_FreeValue(ctx, exc);
                }
                JS_FreeValue(ctx, lval);
            }

            uint64_t handle_id = 0;
            workerlet::BindingQuotaError qerr = workerlet::BindingQuotaError::kOk;
            if (!self->binding_handles_.open_handle(cctx->request_id, cctx->binding_id,
                                                    cctx->table_index, lease_deadline_ns, methods,
                                                    &handle_id, &qerr, cctx->owner_generation)) {
                free_method_fns();
                if (error != NULL) {
                    *error = (qerr != workerlet::BindingQuotaError::kOk)
                                 ? workerlet::binding_quota_error_message(qerr)
                                 : "failed to open RpcTarget handle";
                }
                return workerlet::BindingCloneHookResult::kFailed;
            }
            ActiveBindingHandle active;
            active.handle_id = handle_id;
            active.owner_request_id = cctx->request_id;
            active.owner_binding_id = cctx->binding_id;
            active.table_index = cctx->table_index;
            active.target_obj = JS_DupValue(ctx, value);
            active.method_fns = std::move(method_fns);
            self->active_binding_handles_.emplace(handle_id, std::move(active));
            cctx->opened_handles.push_back(handle_id);
            out->kind = workerlet::NeutralValue::Kind::kRpcHandleProxy;
            out->handle_id = handle_id;
            out->handle_methods = std::move(methods);
            return workerlet::BindingCloneHookResult::kCaptured;
        }
    }
    return workerlet::BindingCloneHookResult::kUnhandled;
}

JSValue WorkerRuntime::materialize_binding_object(JSContext* ctx,
                                                  const workerlet::NeutralValue& value,
                                                  void* opaque) {
    BindingCloneContext* mctx = static_cast<BindingCloneContext*>(opaque);
    if (mctx == NULL || mctx->self == NULL) {
        return JS_ThrowInternalError(ctx, "binding proxy context missing");
    }
    WorkerRuntime* self = mctx->self;
    const BindingJsBridge* bridge = (mctx->side == workerlet::BindingStreamSide::kUser)
                                        ? &self->user_binding_bridge_
                                        : (mctx->table_index < self->binding_tables_.size()
                                               ? &self->binding_tables_[mctx->table_index].js_bridge
                                               : NULL);
    if (bridge == NULL) {
        return JS_ThrowInternalError(ctx, "binding js bridge missing");
    }

    if (value.kind == workerlet::NeutralValue::Kind::kReadableStreamProxy) {
        workerlet::BindingStreamRecord* rec = self->binding_streams_.find(value.stream_id);
        auto ep_it = self->active_binding_streams_.find(value.stream_id);
        if (rec == NULL || ep_it == self->active_binding_streams_.end()) {
            return JS_ThrowInternalError(ctx, "binding readable stream proxy expired");
        }
        JSValue id_js = workerlet::binding_call_id_to_js(ctx, value.stream_id);
        JSValue on_pull =
            JS_NewCFunctionData2(ctx, js_binding_readable_pull, "onProxyPull", 0, 0, 1, &id_js);
        JSValue on_cancel =
            JS_NewCFunctionData2(ctx, js_binding_readable_cancel, "onProxyCancel", 1, 0, 1, &id_js);
        JS_FreeValue(ctx, id_js);
        JSValue check_owner = JS_NULL;
        if (mctx->side == workerlet::BindingStreamSide::kUser) {
            JSValue owner_js = workerlet::binding_call_id_to_js(ctx, rec->owner_request_id);
            check_owner = JS_NewCFunctionData2(ctx, js_binding_stream_check_owner,
                                               "checkStreamOwner", 0, 0, 1, &owner_js);
            JS_FreeValue(ctx, owner_js);
        }
        if (JS_IsException(on_pull) || JS_IsException(on_cancel) || JS_IsException(check_owner)) {
            JS_FreeValue(ctx, on_pull);
            JS_FreeValue(ctx, on_cancel);
            JS_FreeValue(ctx, check_owner);
            return JS_EXCEPTION;
        }
        JSValue args[3] = {on_pull, on_cancel, check_owner};
        JSValue created = JS_Call(ctx, bridge->create_readable_proxy, JS_UNDEFINED, 3, args);
        JS_FreeValue(ctx, on_pull);
        JS_FreeValue(ctx, on_cancel);
        JS_FreeValue(ctx, check_owner);
        if (JS_IsException(created) || !JS_IsObject(created)) {
            JS_FreeValue(ctx, created);
            return JS_EXCEPTION;
        }
        JSValue stream = JS_GetPropertyStr(ctx, created, "stream");
        if (JS_IsException(stream)) {
            JS_FreeValue(ctx, created);
            return stream;
        }
        ep_it->second.readable_proxy_ctrl = created;
        self->schedule_stream_work(value.stream_id);
        return stream;
    }

    if (value.kind == workerlet::NeutralValue::Kind::kWritableStreamProxy) {
        workerlet::BindingStreamRecord* rec = self->binding_streams_.find(value.stream_id);
        auto ep_it = self->active_binding_streams_.find(value.stream_id);
        if (rec == NULL || ep_it == self->active_binding_streams_.end()) {
            return JS_ThrowInternalError(ctx, "binding writable stream proxy expired");
        }
        JSValue id_js = workerlet::binding_call_id_to_js(ctx, value.stream_id);
        JSValue on_write =
            JS_NewCFunctionData2(ctx, js_binding_writable_write, "onProxyWrite", 1, 0, 1, &id_js);
        JSValue on_close =
            JS_NewCFunctionData2(ctx, js_binding_writable_close, "onProxyClose", 0, 0, 1, &id_js);
        JSValue on_abort =
            JS_NewCFunctionData2(ctx, js_binding_writable_abort, "onProxyAbort", 1, 0, 1, &id_js);
        JS_FreeValue(ctx, id_js);
        JSValue check_owner = JS_NULL;
        if (mctx->side == workerlet::BindingStreamSide::kUser) {
            JSValue owner_js = workerlet::binding_call_id_to_js(ctx, rec->owner_request_id);
            check_owner = JS_NewCFunctionData2(ctx, js_binding_stream_check_owner,
                                               "checkStreamOwner", 0, 0, 1, &owner_js);
            JS_FreeValue(ctx, owner_js);
        }
        if (JS_IsException(on_write) || JS_IsException(on_close) || JS_IsException(on_abort) ||
            JS_IsException(check_owner)) {
            JS_FreeValue(ctx, on_write);
            JS_FreeValue(ctx, on_close);
            JS_FreeValue(ctx, on_abort);
            JS_FreeValue(ctx, check_owner);
            return JS_EXCEPTION;
        }
        JSValue args[4] = {on_write, on_close, on_abort, check_owner};
        JSValue created = JS_Call(ctx, bridge->create_writable_proxy, JS_UNDEFINED, 4, args);
        JS_FreeValue(ctx, on_write);
        JS_FreeValue(ctx, on_close);
        JS_FreeValue(ctx, on_abort);
        JS_FreeValue(ctx, check_owner);
        if (JS_IsException(created) || !JS_IsObject(created)) {
            JS_FreeValue(ctx, created);
            return JS_EXCEPTION;
        }
        JSValue stream = JS_GetPropertyStr(ctx, created, "stream");
        if (JS_IsException(stream)) {
            JS_FreeValue(ctx, created);
            return stream;
        }
        ep_it->second.writable_proxy_ctrl = created;
        return stream;
    }

    if (value.kind == workerlet::NeutralValue::Kind::kRequestProxy) {
        const workerlet::NeutralHttpRequest& req = value.request;
        JSValue meta = JS_NewObjectProto(ctx, JS_NULL);
        JSValue flat_headers = make_js_flat_headers(ctx, req.headers);
        if (JS_IsException(meta) || JS_IsException(flat_headers)) {
            JS_FreeValue(ctx, meta);
            JS_FreeValue(ctx, flat_headers);
            return JS_EXCEPTION;
        }
        bool ok =
            JS_SetPropertyStr(ctx, meta, "url",
                              JS_NewStringLen(ctx, req.url.data(), req.url.size())) >= 0 &&
            JS_SetPropertyStr(ctx, meta, "method",
                              JS_NewStringLen(ctx, req.method.data(), req.method.size())) >= 0 &&
            JS_SetPropertyStr(
                ctx, meta, "credentials",
                JS_NewStringLen(ctx, req.credentials.data(), req.credentials.size())) >= 0 &&
            JS_SetPropertyStr(ctx, meta, "redirect",
                              JS_NewStringLen(ctx, req.redirect.data(), req.redirect.size())) >=
                0 &&
            JS_SetPropertyStr(ctx, meta, "headers", flat_headers) >= 0;
        if (req.has_mode) {
            ok = ok &&
                 JS_SetPropertyStr(ctx, meta, "mode",
                                   JS_NewStringLen(ctx, req.mode.data(), req.mode.size())) >= 0;
        } else {
            ok = ok && JS_SetPropertyStr(ctx, meta, "mode", JS_NULL) >= 0;
        }
        ok = ok &&
             JS_SetPropertyStr(ctx, meta, "referrer",
                               JS_NewStringLen(ctx, req.referrer.data(), req.referrer.size())) >= 0;
        if (!ok) {
            JS_FreeValue(ctx, meta);
            return JS_EXCEPTION;
        }

        JSValue body = JS_NULL;
        if (req.body_kind == 1) {
            body = JS_NewUint8ArrayCopy(ctx, req.inline_bytes.data(), req.inline_bytes.size());
            if (JS_IsException(body)) {
                JS_FreeValue(ctx, meta);
                return body;
            }
        } else if (req.body_kind == 2 && req.body_stream_id != 0) {
            workerlet::NeutralValue snv;
            snv.kind = workerlet::NeutralValue::Kind::kReadableStreamProxy;
            snv.stream_id = req.body_stream_id;
            body = materialize_binding_object(ctx, snv, opaque);
            if (JS_IsException(body)) {
                JS_FreeValue(ctx, meta);
                return body;
            }
        }

        JSValue signal = JS_NULL;
        if (req.signal_bridge_id != 0) {
            auto sb_it = self->active_signal_bridges_.find(req.signal_bridge_id);
            if (sb_it != self->active_signal_bridges_.end() &&
                JS_IsFunction(ctx, bridge->create_proxy_abort_controller)) {
                JSValue ctrl =
                    JS_Call(ctx, bridge->create_proxy_abort_controller, JS_UNDEFINED, 0, NULL);
                if (!JS_IsException(ctrl) && JS_IsObject(ctrl)) {
                    signal = JS_GetPropertyStr(ctx, ctrl, "signal");
                    if (sb_it->second.aborted) {
                        const workerlet::BindingRpcIntrinsics* dst_intr =
                            (mctx->side == workerlet::BindingStreamSide::kUser)
                                ? &self->user_binding_intrinsics_
                                : (mctx->table_index < self->binding_tables_.size()
                                       ? &self->binding_tables_[mctx->table_index].intrinsics
                                       : NULL);
                        JSValue reason = workerlet::materialize_abort_reason(
                            ctx, sb_it->second.reason, dst_intr);
                        if (JS_IsException(reason)) {
                            JSValue exc = JS_GetException(ctx);
                            JS_FreeValue(ctx, exc);
                            call_js_method_ignore(ctx, ctrl, "abort", 0, NULL);
                        } else {
                            call_js_method_ignore(ctx, ctrl, "abort", 1, &reason);
                            JS_FreeValue(ctx, reason);
                        }
                        JS_FreeValue(ctx, ctrl);
                        self->teardown_signal_bridge(req.signal_bridge_id);
                    } else {
                        sb_it->second.target_controller = ctrl;
                    }
                } else {
                    if (JS_IsException(ctrl)) {
                        JSValue exc = JS_GetException(ctx);
                        JS_FreeValue(ctx, exc);
                    } else {
                        JS_FreeValue(ctx, ctrl);
                    }
                }
            }
        }

        JSValue args[3] = {meta, body, signal};
        JSValue req_obj = JS_Call(ctx, bridge->create_proxy_request, JS_UNDEFINED, 3, args);
        JS_FreeValue(ctx, meta);
        JS_FreeValue(ctx, body);
        JS_FreeValue(ctx, signal);
        return req_obj;
    }

    if (value.kind == workerlet::NeutralValue::Kind::kResponseProxy) {
        const workerlet::NeutralHttpResponse& res = value.response;
        JSValue meta = JS_NewObjectProto(ctx, JS_NULL);
        JSValue flat_headers = make_js_flat_headers(ctx, res.headers);
        if (JS_IsException(meta) || JS_IsException(flat_headers)) {
            JS_FreeValue(ctx, meta);
            JS_FreeValue(ctx, flat_headers);
            return JS_EXCEPTION;
        }
        const bool ok =
            JS_SetPropertyStr(ctx, meta, "status", JS_NewInt32(ctx, res.status)) >= 0 &&
            JS_SetPropertyStr(
                ctx, meta, "statusText",
                JS_NewStringLen(ctx, res.status_text.data(), res.status_text.size())) >= 0 &&
            JS_SetPropertyStr(ctx, meta, "url",
                              JS_NewStringLen(ctx, res.url.data(), res.url.size())) >= 0 &&
            JS_SetPropertyStr(ctx, meta, "redirected", res.redirected ? JS_TRUE : JS_FALSE) >= 0 &&
            JS_SetPropertyStr(ctx, meta, "type",
                              JS_NewStringLen(ctx, res.type.data(), res.type.size())) >= 0 &&
            JS_SetPropertyStr(ctx, meta, "headers", flat_headers) >= 0;
        if (!ok) {
            JS_FreeValue(ctx, meta);
            return JS_EXCEPTION;
        }

        JSValue body = JS_NULL;
        if (res.body_kind == 1) {
            body = JS_NewUint8ArrayCopy(ctx, res.inline_bytes.data(), res.inline_bytes.size());
            if (JS_IsException(body)) {
                JS_FreeValue(ctx, meta);
                return body;
            }
        } else if (res.body_kind == 2 && res.body_stream_id != 0) {
            workerlet::NeutralValue snv;
            snv.kind = workerlet::NeutralValue::Kind::kReadableStreamProxy;
            snv.stream_id = res.body_stream_id;
            body = materialize_binding_object(ctx, snv, opaque);
            if (JS_IsException(body)) {
                JS_FreeValue(ctx, meta);
                return body;
            }
        }

        JSValue args[2] = {meta, body};
        JSValue res_obj = JS_Call(ctx, bridge->create_proxy_response, JS_UNDEFINED, 2, args);
        JS_FreeValue(ctx, meta);
        JS_FreeValue(ctx, body);
        return res_obj;
    }

    if (value.kind == workerlet::NeutralValue::Kind::kRpcHandleProxy) {
        if (mctx->side != workerlet::BindingStreamSide::kUser ||
            self->binding_handle_stub_class_id_ == 0) {
            return JS_ThrowInternalError(ctx, "RpcHandleStub cannot materialize outside User");
        }
        JSValue stub = JS_NewObjectProtoClass(ctx, JS_NULL, self->binding_handle_stub_class_id_);
        if (JS_IsException(stub)) {
            return stub;
        }
        BindingHandleStubOpaque* op = new (std::nothrow) BindingHandleStubOpaque();
        if (op == NULL) {
            JS_FreeValue(ctx, stub);
            return JS_ThrowOutOfMemory(ctx);
        }
        op->worker = self;
        op->handle_id = value.handle_id;
        op->owner_request_id = mctx->request_id;
        op->table_index = mctx->table_index;
        JS_SetOpaque(stub, op);

        JSValue id_js = workerlet::binding_call_id_to_js(ctx, value.handle_id);
        if (JS_IsException(id_js)) {
            JS_FreeValue(ctx, stub);
            return id_js;
        }

        bool ok = true;
        for (size_t i = 0; i < value.handle_methods.size(); ++i) {
            JSValue mname = JS_NewStringLen(ctx, value.handle_methods[i].data(),
                                            value.handle_methods[i].size());
            if (JS_IsException(mname)) {
                ok = false;
                break;
            }
            JSValue fdata[2] = {id_js, mname};
            JSValue fn = JS_NewCFunctionData2(ctx, binding_handle_method_call,
                                              value.handle_methods[i].c_str(), 1, 0, 2, fdata);
            JS_FreeValue(ctx, mname);
            if (JS_IsException(fn) ||
                JS_DefinePropertyValueStr(ctx, stub, value.handle_methods[i].c_str(), fn,
                                          JS_PROP_ENUMERABLE) < 0) {
                if (JS_IsException(fn)) {
                    JSValue exc = JS_GetException(ctx);
                    JS_FreeValue(ctx, exc);
                }
                ok = false;
                break;
            }
        }

        // Explicit .dispose(), [Symbol.dispose](), and [Symbol.asyncDispose]().
        if (ok) {
            JSValue sync_disp =
                JS_NewCFunctionData2(ctx, binding_handle_dispose_call, "dispose", 0, 0, 1, &id_js);
            JSValue async_disp = JS_NewCFunctionData2(ctx, binding_handle_dispose_call,
                                                      "asyncDispose", 0, 1, 1, &id_js);
            if (JS_IsException(sync_disp) || JS_IsException(async_disp)) {
                JS_FreeValue(ctx, sync_disp);
                JS_FreeValue(ctx, async_disp);
                ok = false;
            } else {
                if (JS_DefinePropertyValueStr(ctx, stub, "dispose", JS_DupValue(ctx, sync_disp),
                                              0) < 0) {
                    ok = false;
                }
                if (ok && JS_IsSymbol(self->user_binding_intrinsics_.symbol_dispose)) {
                    JSAtom sym_atom =
                        JS_ValueToAtom(ctx, self->user_binding_intrinsics_.symbol_dispose);
                    if (sym_atom != JS_ATOM_NULL) {
                        if (JS_DefinePropertyValue(ctx, stub, sym_atom, JS_DupValue(ctx, sync_disp),
                                                   0) < 0) {
                            ok = false;
                        }
                        JS_FreeAtom(ctx, sym_atom);
                    }
                }
                if (ok && JS_IsSymbol(self->user_binding_intrinsics_.symbol_async_dispose)) {
                    JSAtom sym_atom =
                        JS_ValueToAtom(ctx, self->user_binding_intrinsics_.symbol_async_dispose);
                    if (sym_atom != JS_ATOM_NULL) {
                        if (JS_DefinePropertyValue(ctx, stub, sym_atom,
                                                   JS_DupValue(ctx, async_disp), 0) < 0) {
                            ok = false;
                        }
                        JS_FreeAtom(ctx, sym_atom);
                    }
                }
                JS_FreeValue(ctx, sync_disp);
                JS_FreeValue(ctx, async_disp);
            }
        }
        JS_FreeValue(ctx, id_js);
        if (!ok || JS_FreezeObject(ctx, stub) < 0) {
            JS_FreeValue(ctx, stub);
            return JS_ThrowInternalError(ctx, "failed to build RpcHandleStub");
        }
        return stub;
    }

    return JS_ThrowInternalError(ctx, "unsupported binding proxy kind");
}

bool WorkerRuntime::prepare_opened_proxies(BindingCloneContext& cctx, std::string* error) {
    if (cctx.consume_batch.empty()) {
        return true;
    }
    const BindingJsBridge* bridge = (cctx.side == workerlet::BindingStreamSide::kUser)
                                        ? &user_binding_bridge_
                                        : (cctx.table_index < binding_tables_.size()
                                               ? &binding_tables_[cctx.table_index].js_bridge
                                               : NULL);
    if (bridge == NULL) {
        if (error != NULL) {
            *error = "HTTP body consumption prepare bridge missing";
        }
        return false;
    }
    return cctx.consume_batch.prepare(bridge->prepare_http_body_consume_plan, error);
}

bool WorkerRuntime::commit_opened_proxies(BindingCloneContext& cctx, std::string* error) {
    if (cctx.consume_batch.empty()) {
        cctx.consume_batch.reset();
        return true;
    }
    const BindingJsBridge* bridge = (cctx.side == workerlet::BindingStreamSide::kUser)
                                        ? &user_binding_bridge_
                                        : (cctx.table_index < binding_tables_.size()
                                               ? &binding_tables_[cctx.table_index].js_bridge
                                               : NULL);
    if (bridge == NULL) {
        cctx.consume_batch.reset();
        if (error != NULL) {
            *error = "HTTP body consumption commit bridge missing";
        }
        return false;
    }
    return cctx.consume_batch.commit(bridge->apply_http_body_consume_plan, error);
}

void WorkerRuntime::rollback_opened_proxies(BindingCloneContext& cctx) {
    cctx.consume_batch.reset();
    if (cctx.reserved_bytes > 0) {
        binding_ledger_.release_bytes(cctx.request_id, cctx.binding_id, cctx.reserved_bytes);
        cctx.reserved_bytes = 0;
    }
    for (size_t i = 0; i < cctx.opened_streams.size(); ++i) {
        teardown_binding_stream(cctx.opened_streams[i], true, true);
    }
    cctx.opened_streams.clear();
    for (size_t i = 0; i < cctx.opened_signals.size(); ++i) {
        teardown_signal_bridge(cctx.opened_signals[i]);
    }
    cctx.opened_signals.clear();
    for (size_t i = 0; i < cctx.opened_handles.size(); ++i) {
        dispose_binding_handle_now(cctx.opened_handles[i], true);
    }
    cctx.opened_handles.clear();
}

void WorkerRuntime::teardown_unmaterialized_streams_in_value(const workerlet::NeutralValue& value) {
    if (value.kind == workerlet::NeutralValue::Kind::kReadableStreamProxy ||
        value.kind == workerlet::NeutralValue::Kind::kWritableStreamProxy) {
        teardown_binding_stream(value.stream_id, true);
        return;
    }
    if (value.kind == workerlet::NeutralValue::Kind::kRpcHandleProxy) {
        dispose_binding_handle_now(value.handle_id, true);
        return;
    }
    if (value.kind == workerlet::NeutralValue::Kind::kRequestProxy) {
        if (value.request.body_kind == 2 && value.request.body_stream_id != 0) {
            teardown_binding_stream(value.request.body_stream_id, true);
        }
        if (value.request.signal_bridge_id != 0) {
            teardown_signal_bridge(value.request.signal_bridge_id);
        }
        return;
    }
    if (value.kind == workerlet::NeutralValue::Kind::kResponseProxy) {
        if (value.response.body_kind == 2 && value.response.body_stream_id != 0) {
            teardown_binding_stream(value.response.body_stream_id, true);
        }
        return;
    }
    if (value.kind == workerlet::NeutralValue::Kind::kArray) {
        for (size_t i = 0; i < value.array.size(); ++i) {
            teardown_unmaterialized_streams_in_value(value.array[i]);
        }
    } else if (value.kind == workerlet::NeutralValue::Kind::kObject) {
        for (size_t i = 0; i < value.object.size(); ++i) {
            teardown_unmaterialized_streams_in_value(value.object[i].second);
        }
    }
}

size_t WorkerRuntime::binding_stream_frames_for_bytes(size_t bytes) {
    if (bytes == 0) {
        return 1;
    }
    return (bytes + workerlet::kBindingStreamMaxChunkBytes - 1) /
           workerlet::kBindingStreamMaxChunkBytes;
}

bool WorkerRuntime::split_staged_byte_blocks(const uint8_t* ptr, size_t len,
                                             std::deque<StagedByteBlock>* out) {
    out->clear();
    if (ptr == NULL || len == 0) {
        return true;
    }
    try {
        size_t pos = 0;
        while (pos < len) {
            const size_t piece = (std::min)(len - pos, workerlet::kBindingStreamMaxChunkBytes);
            StagedByteBlock blk;
            blk.data.reset(new std::vector<std::uint8_t>(ptr + pos, ptr + pos + piece));
            blk.offset = 0;
            out->push_back(std::move(blk));
            pos += piece;
        }
        return true;
    } catch (const std::bad_alloc&) {
        out->clear();
        return false;
    }
}

// ReadableStream producer callbacks
JSValue WorkerRuntime::on_binding_readable_chunk(JSContext* ctx, JSValueConst, int argc,
                                                 JSValueConst* argv, int, JSValueConst* func_data) {
    WorkerRuntime* self = g_worker;
    uint64_t stream_id = 0;
    if (self == NULL || func_data == NULL ||
        !workerlet::binding_call_id_from_js(ctx, func_data[0], &stream_id)) {
        return JS_UNDEFINED;
    }
    workerlet::BindingStreamRecord* rec = self->binding_streams_.find(stream_id);
    auto ep_it = self->active_binding_streams_.find(stream_id);
    if (rec == NULL || ep_it == self->active_binding_streams_.end()) {
        return JS_UNDEFINED;
    }
    rec->producer_pull_inflight = false;
    if (rec->state != workerlet::BindingStreamState::kOpen) {
        self->schedule_stream_work(stream_id);
        return JS_UNDEFINED;
    }
    JSValueConst chunk = argc > 0 ? argv[0] : JS_UNDEFINED;
    const BindingJsBridge* bridge = self->stream_side_bridge(*rec, rec->producer_side);
    bool enqueued_ok = false;
    std::string err_msg;

    if (bridge != NULL && JS_IsFunction(ctx, bridge->extract_bytes)) {
        JSValue arg = JS_DupValue(ctx, chunk);
        JSValue bytes_val = JS_Call(ctx, bridge->extract_bytes, JS_UNDEFINED, 1, &arg);
        JS_FreeValue(ctx, arg);
        if (JS_IsException(bytes_val)) {
            JSValue exc = JS_GetException(ctx);
            JS_FreeValue(ctx, exc);
        } else if (!JS_IsNull(bytes_val) && !JS_IsUndefined(bytes_val)) {
            size_t len = 0;
            uint8_t* ptr = JS_GetUint8Array(ctx, &len, bytes_val);
            if (ptr == NULL && JS_HasException(ctx)) {
                workerlet::qjs::js_clear_catchable_exception(ctx);
                err_msg = "stream chunk byte view is detached or invalid";
            } else if (ptr != NULL || len == 0) {
                if (len == 0) {
                    enqueued_ok =
                        self->binding_streams_.enqueue_bytes(stream_id, NULL, 0, &err_msg);
                } else if (!ep_it->second.staged_read.active && len <= rec->credit_bytes &&
                           len <= workerlet::kBindingStreamMaxChunkBytes) {
                    enqueued_ok =
                        self->binding_streams_.enqueue_bytes(stream_id, ptr, len, &err_msg);
                } else if (!ep_it->second.staged_read.active) {
                    // F3 + F5: Stage oversized/over-credit chunks against
                    // the stream ceiling and 3-tier ledger BEFORE copying
                    // bytes natively; `advance_binding_stream` will slice
                    // strictly within `rec->credit_bytes`.
                    const size_t frames_needed = binding_stream_frames_for_bytes(len);
                    if (self->binding_streams_.stage_pending(stream_id, len, frames_needed,
                                                             &err_msg)) {
                        PendingStreamRead& sr = ep_it->second.staged_read;
                        if (!split_staged_byte_blocks(ptr, len, &sr.staged.blocks)) {
                            self->binding_streams_.release_staged(stream_id, len, frames_needed);
                            JS_FreeValue(ctx, bytes_val);
                            return JS_ThrowOutOfMemory(ctx);
                        }
                        sr.active = true;
                        sr.staged.is_bytes = true;
                        sr.staged.accounted_bytes = len;
                        sr.staged.staged_frames_remaining = frames_needed;
                        enqueued_ok = true;
                    }
                } else {
                    err_msg = "readable stream producer already has staged bytes";
                }
            }
            JS_FreeValue(ctx, bytes_val);
            if (!enqueued_ok) {
                self->binding_streams_.fail_from_producer(
                    stream_id, workerlet::RemoteErrorInfo::make_error(
                                   err_msg.empty() ? "stream chunk failed" : err_msg));
                self->schedule_stream_work(stream_id);
                return JS_UNDEFINED;
            }
            self->schedule_stream_work(stream_id);
            return JS_UNDEFINED;
        } else {
            JS_FreeValue(ctx, bytes_val);
        }
    }

    // Non-byte chunk: structured clone as bounded NeutralValue.
    workerlet::NeutralValue nv;
    if (!workerlet::neutral_from_js(ctx, chunk, &nv, &err_msg)) {
        self->binding_streams_.fail_from_producer(stream_id,
                                                  workerlet::RemoteErrorInfo::make_type_error(
                                                      "stream chunk is not cloneable: " + err_msg));
    } else {
        const size_t raw_weight = workerlet::estimate_neutral_value_bytes(nv);
        const size_t weight = raw_weight > 0 ? raw_weight : 1;
        if (weight > workerlet::kBindingStreamMaxChunkBytes) {
            self->binding_streams_.fail_from_producer(
                stream_id, workerlet::RemoteErrorInfo::make_error(
                               "binding stream chunk exceeds maximum frame size"));
        } else if (!ep_it->second.staged_read.active && weight <= rec->credit_bytes) {
            if (!self->binding_streams_.enqueue_value(stream_id, std::move(nv), weight, &err_msg)) {
                self->binding_streams_.fail_from_producer(
                    stream_id, workerlet::RemoteErrorInfo::make_error(err_msg));
            }
        } else if (!ep_it->second.staged_read.active) {
            if (!self->binding_streams_.stage_pending(stream_id, weight, 1, &err_msg)) {
                self->binding_streams_.fail_from_producer(
                    stream_id, workerlet::RemoteErrorInfo::make_error(err_msg));
            } else {
                PendingStreamRead& sr = ep_it->second.staged_read;
                sr.active = true;
                sr.staged.is_bytes = false;
                sr.staged.value = std::move(nv);
                sr.staged.accounted_bytes = weight;
                sr.staged.staged_frames_remaining = 1;
            }
        } else {
            self->binding_streams_.fail_from_producer(
                stream_id, workerlet::RemoteErrorInfo::make_error(
                               "readable stream producer already has staged chunk"));
        }
    }
    self->schedule_stream_work(stream_id);
    return JS_UNDEFINED;
}

JSValue WorkerRuntime::on_binding_readable_end(JSContext* ctx, JSValueConst, int, JSValueConst*,
                                               int, JSValueConst* func_data) {
    WorkerRuntime* self = g_worker;
    uint64_t stream_id = 0;
    if (self == NULL || func_data == NULL ||
        !workerlet::binding_call_id_from_js(ctx, func_data[0], &stream_id)) {
        return JS_UNDEFINED;
    }
    workerlet::BindingStreamRecord* rec = self->binding_streams_.find(stream_id);
    if (rec == NULL) {
        return JS_UNDEFINED;
    }
    rec->producer_pull_inflight = false;
    self->binding_streams_.enqueue_end(stream_id);
    self->schedule_stream_work(stream_id);
    return JS_UNDEFINED;
}

JSValue WorkerRuntime::on_binding_readable_error(JSContext* ctx, JSValueConst, int argc,
                                                 JSValueConst* argv, int, JSValueConst* func_data) {
    WorkerRuntime* self = g_worker;
    uint64_t stream_id = 0;
    if (self == NULL || func_data == NULL ||
        !workerlet::binding_call_id_from_js(ctx, func_data[0], &stream_id)) {
        return JS_UNDEFINED;
    }
    workerlet::BindingStreamRecord* rec = self->binding_streams_.find(stream_id);
    if (rec == NULL) {
        return JS_UNDEFINED;
    }
    rec->producer_pull_inflight = false;
    workerlet::RemoteErrorInfo info;
    workerlet::capture_remote_error(ctx, argc > 0 ? argv[0] : JS_UNDEFINED,
                                    self->stream_side_intrinsics(*rec, rec->producer_side),
                                    "binding stream errored", &info);
    self->binding_streams_.fail_from_producer(stream_id, info);
    self->schedule_stream_work(stream_id);
    return JS_UNDEFINED;
}

// ReadableStream consumer proxy callbacks
JSValue WorkerRuntime::js_binding_readable_pull(JSContext* ctx, JSValueConst, int, JSValueConst*,
                                                int, JSValueConst* func_data) {
    WorkerRuntime* self = g_worker;
    uint64_t stream_id = 0;
    if (self == NULL || func_data == NULL ||
        !workerlet::binding_call_id_from_js(ctx, func_data[0], &stream_id)) {
        return make_binding_resolved_undefined_promise(ctx);
    }
    workerlet::BindingStreamRecord* rec = self->binding_streams_.find(stream_id);
    auto ep_it = self->active_binding_streams_.find(stream_id);
    if (rec == NULL || ep_it == self->active_binding_streams_.end()) {
        return make_binding_resolved_undefined_promise(ctx);
    }
    JSValue rejection = JS_UNDEFINED;
    if (!self->verify_user_stream_owner(ctx, *rec, &rejection)) {
        return rejection;
    }
    JSValue resolving[2];
    JSValue promise = JS_NewPromiseCapability(ctx, resolving);
    if (JS_IsException(promise)) {
        return promise;
    }
    JS_FreeValue(ctx, ep_it->second.pull_resolve);
    JS_FreeValue(ctx, ep_it->second.pull_reject);
    ep_it->second.pull_resolve = resolving[0];
    ep_it->second.pull_reject = resolving[1];
    rec->consumer_waiting = true;
    self->schedule_stream_work(stream_id);
    return promise;
}

JSValue WorkerRuntime::js_binding_readable_cancel(JSContext* ctx, JSValueConst, int argc,
                                                  JSValueConst* argv, int,
                                                  JSValueConst* func_data) {
    WorkerRuntime* self = g_worker;
    uint64_t stream_id = 0;
    if (self == NULL || func_data == NULL ||
        !workerlet::binding_call_id_from_js(ctx, func_data[0], &stream_id)) {
        return make_binding_resolved_undefined_promise(ctx);
    }
    workerlet::BindingStreamRecord* rec = self->binding_streams_.find(stream_id);
    auto ep_it = self->active_binding_streams_.find(stream_id);
    if (rec == NULL || ep_it == self->active_binding_streams_.end()) {
        return make_binding_resolved_undefined_promise(ctx);
    }
    JSValue rejection = JS_UNDEFINED;
    if (!self->verify_user_stream_owner(ctx, *rec, &rejection)) {
        return rejection;
    }
    workerlet::RemoteErrorInfo reason;
    workerlet::capture_remote_error(ctx, argc > 0 ? argv[0] : JS_UNDEFINED,
                                    self->stream_side_intrinsics(*rec, rec->consumer_side),
                                    "stream canceled", &reason);
    self->binding_streams_.cancel_from_consumer(stream_id, reason);
    rec->consumer_waiting = false;
    settle_and_clear_promise(ctx, &ep_it->second.pull_resolve, &ep_it->second.pull_reject, false,
                             JS_UNDEFINED);
    self->schedule_stream_work(stream_id);
    return make_binding_resolved_undefined_promise(ctx);
}

// WritableStream producer proxy callbacks
JSValue WorkerRuntime::js_binding_writable_write(JSContext* ctx, JSValueConst, int argc,
                                                 JSValueConst* argv, int, JSValueConst* func_data) {
    WorkerRuntime* self = g_worker;
    uint64_t stream_id = 0;
    if (self == NULL || func_data == NULL ||
        !workerlet::binding_call_id_from_js(ctx, func_data[0], &stream_id)) {
        return make_binding_rejected_promise(
            ctx, workerlet::materialize_remote_error(
                     ctx,
                     workerlet::RemoteErrorInfo::make_dom_exception(
                         "InvalidStateError", "binding writable stream closed"),
                     NULL));
    }
    workerlet::BindingStreamRecord* rec = self->binding_streams_.find(stream_id);
    auto ep_it = self->active_binding_streams_.find(stream_id);
    if (rec == NULL || ep_it == self->active_binding_streams_.end()) {
        return make_binding_rejected_promise(
            ctx, workerlet::materialize_remote_error(
                     ctx,
                     workerlet::RemoteErrorInfo::make_dom_exception(
                         "InvalidStateError", "binding writable stream closed"),
                     ctx == self->ctx_ ? &self->user_binding_intrinsics_ : NULL));
    }
    JSValue rejection = JS_UNDEFINED;
    if (!self->verify_user_stream_owner(ctx, *rec, &rejection)) {
        return rejection;
    }
    const workerlet::BindingRpcIntrinsics* intr =
        self->stream_side_intrinsics(*rec, rec->producer_side);
    if (rec->state != workerlet::BindingStreamState::kOpen) {
        const workerlet::RemoteErrorInfo err =
            rec->has_terminal_error ? rec->terminal_error
                                    : workerlet::RemoteErrorInfo::make_dom_exception(
                                          "InvalidStateError", "binding writable stream closed");
        return make_binding_rejected_promise(ctx,
                                             workerlet::materialize_remote_error(ctx, err, intr));
    }

    PendingStreamWrite pw;
    JSValueConst chunk = argc > 0 ? argv[0] : JS_UNDEFINED;
    const BindingJsBridge* bridge = self->stream_side_bridge(*rec, rec->producer_side);
    bool parsed_bytes = false;
    std::string stage_err;
    if (bridge != NULL && JS_IsFunction(ctx, bridge->extract_bytes)) {
        JSValue arg = JS_DupValue(ctx, chunk);
        JSValue bytes_val = JS_Call(ctx, bridge->extract_bytes, JS_UNDEFINED, 1, &arg);
        JS_FreeValue(ctx, arg);
        if (JS_IsException(bytes_val)) {
            JSValue exc = JS_GetException(ctx);
            JS_FreeValue(ctx, exc);
        } else if (!JS_IsNull(bytes_val) && !JS_IsUndefined(bytes_val)) {
            size_t len = 0;
            uint8_t* ptr = JS_GetUint8Array(ctx, &len, bytes_val);
            if (ptr == NULL && JS_HasException(ctx)) {
                workerlet::qjs::js_clear_catchable_exception(ctx);
                JS_FreeValue(ctx, bytes_val);
                return make_binding_rejected_promise(
                    ctx, workerlet::materialize_remote_error(
                             ctx,
                             workerlet::RemoteErrorInfo::make_type_error(
                                 "writable stream chunk byte view is detached or invalid"),
                             intr));
            }
            if (ptr != NULL || len == 0) {
                // F3: Reserve staged bytes & frames against the 2 MiB
                // per-stream cap and 3-tier ledger BEFORE allocating the
                // native byte copy.
                const size_t frames_needed = binding_stream_frames_for_bytes(len);
                if (!self->binding_streams_.stage_pending(stream_id, len, frames_needed,
                                                          &stage_err)) {
                    JS_FreeValue(ctx, bytes_val);
                    return make_binding_rejected_promise(
                        ctx, workerlet::materialize_remote_error(
                                 ctx, workerlet::RemoteErrorInfo::make_error(stage_err), intr));
                }
                if (!split_staged_byte_blocks(ptr, len, &pw.staged.blocks)) {
                    self->binding_streams_.release_staged(stream_id, len, frames_needed);
                    JS_FreeValue(ctx, bytes_val);
                    return JS_ThrowOutOfMemory(ctx);
                }
                pw.staged.is_bytes = true;
                pw.staged.accounted_bytes = len;
                pw.staged.staged_frames_remaining = frames_needed;
                parsed_bytes = true;
            }
            JS_FreeValue(ctx, bytes_val);
        } else {
            JS_FreeValue(ctx, bytes_val);
        }
    }
    if (!parsed_bytes) {
        std::string clone_err;
        if (!workerlet::neutral_from_js(ctx, chunk, &pw.staged.value, &clone_err)) {
            return make_binding_rejected_promise(
                ctx, workerlet::materialize_remote_error(
                         ctx,
                         workerlet::RemoteErrorInfo::make_type_error(
                             "writable stream chunk is not cloneable: " + clone_err),
                         intr));
        }
        const size_t raw_weight = workerlet::estimate_neutral_value_bytes(pw.staged.value);
        const size_t weight = raw_weight > 0 ? raw_weight : 1;
        if (weight > workerlet::kBindingStreamMaxChunkBytes) {
            return make_binding_rejected_promise(
                ctx, workerlet::materialize_remote_error(
                         ctx,
                         workerlet::RemoteErrorInfo::make_error(
                             "binding stream chunk exceeds maximum frame size"),
                         intr));
        }
        if (!self->binding_streams_.stage_pending(stream_id, weight, 1, &stage_err)) {
            return make_binding_rejected_promise(
                ctx, workerlet::materialize_remote_error(
                         ctx, workerlet::RemoteErrorInfo::make_error(stage_err), intr));
        }
        pw.staged.accounted_bytes = weight;
        pw.staged.staged_frames_remaining = 1;
    }

    JSValue resolving[2];
    JSValue promise = JS_NewPromiseCapability(ctx, resolving);
    if (JS_IsException(promise)) {
        self->binding_streams_.release_staged(stream_id, pw.staged.accounted_bytes,
                                              pw.staged.staged_frames_remaining);
        return promise;
    }
    pw.resolve = resolving[0];
    pw.reject = resolving[1];
    ep_it->second.pending_writes.push_back(std::move(pw));
    self->schedule_stream_work(stream_id);
    return promise;
}

JSValue WorkerRuntime::js_binding_writable_close(JSContext* ctx, JSValueConst, int, JSValueConst*,
                                                 int, JSValueConst* func_data) {
    WorkerRuntime* self = g_worker;
    uint64_t stream_id = 0;
    if (self == NULL || func_data == NULL ||
        !workerlet::binding_call_id_from_js(ctx, func_data[0], &stream_id)) {
        return make_binding_resolved_undefined_promise(ctx);
    }
    workerlet::BindingStreamRecord* rec = self->binding_streams_.find(stream_id);
    auto ep_it = self->active_binding_streams_.find(stream_id);
    if (rec == NULL || ep_it == self->active_binding_streams_.end()) {
        return make_binding_resolved_undefined_promise(ctx);
    }
    JSValue rejection = JS_UNDEFINED;
    if (!self->verify_user_stream_owner(ctx, *rec, &rejection)) {
        return rejection;
    }
    JSValue resolving[2];
    JSValue promise = JS_NewPromiseCapability(ctx, resolving);
    if (JS_IsException(promise)) {
        return promise;
    }
    JS_FreeValue(ctx, ep_it->second.close_resolve);
    JS_FreeValue(ctx, ep_it->second.close_reject);
    ep_it->second.close_resolve = resolving[0];
    ep_it->second.close_reject = resolving[1];
    ep_it->second.close_waiting = true;
    self->schedule_stream_work(stream_id);
    return promise;
}

JSValue WorkerRuntime::js_binding_writable_abort(JSContext* ctx, JSValueConst, int argc,
                                                 JSValueConst* argv, int, JSValueConst* func_data) {
    WorkerRuntime* self = g_worker;
    uint64_t stream_id = 0;
    if (self == NULL || func_data == NULL ||
        !workerlet::binding_call_id_from_js(ctx, func_data[0], &stream_id)) {
        return make_binding_resolved_undefined_promise(ctx);
    }
    workerlet::BindingStreamRecord* rec = self->binding_streams_.find(stream_id);
    if (rec == NULL) {
        return make_binding_resolved_undefined_promise(ctx);
    }
    JSValue rejection = JS_UNDEFINED;
    if (!self->verify_user_stream_owner(ctx, *rec, &rejection)) {
        return rejection;
    }
    workerlet::RemoteErrorInfo reason;
    workerlet::capture_remote_error(ctx, argc > 0 ? argv[0] : JS_UNDEFINED,
                                    self->stream_side_intrinsics(*rec, rec->producer_side),
                                    "writable stream aborted", &reason);
    self->binding_streams_.fail_from_producer(stream_id, reason);
    self->schedule_stream_work(stream_id);
    return make_binding_resolved_undefined_promise(ctx);
}

// WritableStream consumer sink callbacks
JSValue WorkerRuntime::on_binding_writable_write_done(JSContext* ctx, JSValueConst, int,
                                                      JSValueConst*, int, JSValueConst* func_data) {
    WorkerRuntime* self = g_worker;
    uint64_t stream_id = 0;
    if (self == NULL || func_data == NULL ||
        !workerlet::binding_call_id_from_js(ctx, func_data[0], &stream_id)) {
        return JS_UNDEFINED;
    }
    auto ep_it = self->active_binding_streams_.find(stream_id);
    if (ep_it == self->active_binding_streams_.end()) {
        return JS_UNDEFINED;
    }
    ep_it->second.sink_write_inflight = false;
    const size_t drained = ep_it->second.last_sink_write_bytes;
    ep_it->second.last_sink_write_bytes = 0;
    if (drained > 0) {
        self->binding_streams_.grant_credit(stream_id, drained);
    }
    self->schedule_stream_work(stream_id);
    return JS_UNDEFINED;
}

JSValue WorkerRuntime::on_binding_writable_write_err(JSContext* ctx, JSValueConst, int argc,
                                                     JSValueConst* argv, int,
                                                     JSValueConst* func_data) {
    WorkerRuntime* self = g_worker;
    uint64_t stream_id = 0;
    if (self == NULL || func_data == NULL ||
        !workerlet::binding_call_id_from_js(ctx, func_data[0], &stream_id)) {
        return JS_UNDEFINED;
    }
    workerlet::BindingStreamRecord* rec = self->binding_streams_.find(stream_id);
    auto ep_it = self->active_binding_streams_.find(stream_id);
    if (rec == NULL || ep_it == self->active_binding_streams_.end()) {
        return JS_UNDEFINED;
    }
    ep_it->second.sink_write_inflight = false;
    workerlet::RemoteErrorInfo err;
    workerlet::capture_remote_error(ctx, argc > 0 ? argv[0] : JS_UNDEFINED,
                                    self->stream_side_intrinsics(*rec, rec->consumer_side),
                                    "writable sink write failed", &err);
    self->binding_streams_.cancel_from_consumer(stream_id, err);
    self->schedule_stream_work(stream_id);
    return JS_UNDEFINED;
}

JSValue WorkerRuntime::on_binding_writable_close_done(JSContext* ctx, JSValueConst, int,
                                                      JSValueConst*, int, JSValueConst* func_data) {
    WorkerRuntime* self = g_worker;
    uint64_t stream_id = 0;
    if (self == NULL || func_data == NULL ||
        !workerlet::binding_call_id_from_js(ctx, func_data[0], &stream_id)) {
        return JS_UNDEFINED;
    }
    workerlet::BindingStreamRecord* rec = self->binding_streams_.find(stream_id);
    auto ep_it = self->active_binding_streams_.find(stream_id);
    if (rec == NULL || ep_it == self->active_binding_streams_.end()) {
        return JS_UNDEFINED;
    }
    ep_it->second.sink_close_inflight = false;
    JSContext* producer_ctx = self->stream_side_ctx(*rec, rec->producer_side);
    if (producer_ctx != NULL) {
        self->run_in_stream_side(rec->producer_side, rec->owner_binding_id, rec->owner_request_id,
                                 rec->owner_generation, [&]() {
                                     settle_and_clear_promise(
                                         producer_ctx, &ep_it->second.close_resolve,
                                         &ep_it->second.close_reject, false, JS_UNDEFINED);
                                 });
    }
    self->teardown_binding_stream(stream_id, false);
    return JS_UNDEFINED;
}

JSValue WorkerRuntime::on_binding_writable_close_err(JSContext* ctx, JSValueConst, int argc,
                                                     JSValueConst* argv, int,
                                                     JSValueConst* func_data) {
    WorkerRuntime* self = g_worker;
    uint64_t stream_id = 0;
    if (self == NULL || func_data == NULL ||
        !workerlet::binding_call_id_from_js(ctx, func_data[0], &stream_id)) {
        return JS_UNDEFINED;
    }
    workerlet::BindingStreamRecord* rec = self->binding_streams_.find(stream_id);
    auto ep_it = self->active_binding_streams_.find(stream_id);
    if (rec == NULL || ep_it == self->active_binding_streams_.end()) {
        return JS_UNDEFINED;
    }
    ep_it->second.sink_close_inflight = false;
    workerlet::RemoteErrorInfo err;
    workerlet::capture_remote_error(ctx, argc > 0 ? argv[0] : JS_UNDEFINED,
                                    self->stream_side_intrinsics(*rec, rec->consumer_side),
                                    "writable sink close failed", &err);
    JSContext* producer_ctx = self->stream_side_ctx(*rec, rec->producer_side);
    if (producer_ctx != NULL) {
        JSValue mat = workerlet::materialize_remote_error(
            producer_ctx, err, self->stream_side_intrinsics(*rec, rec->producer_side));
        self->run_in_stream_side(rec->producer_side, rec->owner_binding_id, rec->owner_request_id,
                                 rec->owner_generation, [&]() {
                                     settle_and_clear_promise(
                                         producer_ctx, &ep_it->second.close_resolve,
                                         &ep_it->second.close_reject, true, mat);
                                 });
        JS_FreeValue(producer_ctx, mat);
    }
    self->teardown_binding_stream(stream_id, false);
    return JS_UNDEFINED;
}

bool WorkerRuntime::pump_binding_streams(size_t* control_budget) {
    if (control_budget == NULL) {
        return false;
    }
    while (*control_budget > 0 && !stream_work_queue_.empty() && !shutting_down_) {
        --(*control_budget);
        const uint64_t stream_id = stream_work_queue_.front();
        stream_work_queue_.pop_front();
        stream_work_set_.erase(stream_id);
        advance_binding_stream(stream_id);
    }
    return !stream_work_queue_.empty() && !shutting_down_;
}

void WorkerRuntime::advance_binding_stream(uint64_t stream_id) {
    workerlet::BindingStreamRecord* rec = binding_streams_.find(stream_id);
    auto ep_it = active_binding_streams_.find(stream_id);
    if (rec == NULL || ep_it == active_binding_streams_.end()) {
        return;
    }
    ActiveBindingStream& ep = ep_it->second;
    JSContext* producer_ctx = stream_side_ctx(*rec, rec->producer_side);
    JSContext* consumer_ctx = stream_side_ctx(*rec, rec->consumer_side);
    if (producer_ctx == NULL || consumer_ctx == NULL) {
        teardown_binding_stream(stream_id, false);
        return;
    }

    if (rec->kind == workerlet::BindingStreamKind::kReadable) {
        if (rec->state == workerlet::BindingStreamState::kCanceled) {
            teardown_binding_stream(stream_id, true);
            return;
        }
        auto admit_staged_read = [&]() {
            if (rec == NULL || ep_it == active_binding_streams_.end()) {
                return;
            }
            PendingStreamRead& sr = ep_it->second.staged_read;
            if (!sr.active || rec->state != workerlet::BindingStreamState::kOpen) {
                return;
            }
            std::string err_msg;
            const StagedAdmitStatus st = admit_staged_chunk(stream_id, rec, &sr.staged, &err_msg);
            if (st == StagedAdmitStatus::kCompleted) {
                sr = PendingStreamRead();
            } else if (st == StagedAdmitStatus::kError) {
                sr = PendingStreamRead();
                binding_streams_.fail_from_producer(
                    stream_id, workerlet::RemoteErrorInfo::make_error(err_msg));
            }
        };

        // 0. Admit staged readable slices strictly within available credit.
        admit_staged_read();

        // 1. Deliver 1 frame to waiting consumer.
        if (rec->consumer_waiting && !rec->queue.empty() && JS_IsObject(ep.readable_proxy_ctrl)) {
            workerlet::BindingStreamFrame frame;
            if (binding_streams_.pop_frame(stream_id, &frame)) {
                rec->consumer_waiting = false;
                auto deliver = [&]() {
                    if (frame.type == workerlet::BindingStreamFrame::Type::kBytes) {
                        JSValue chunk =
                            JS_NewUint8ArrayCopy(consumer_ctx, frame.data(), frame.size());
                        call_js_method_ignore(consumer_ctx, ep.readable_proxy_ctrl, "enqueue", 1,
                                              &chunk);
                        JS_FreeValue(consumer_ctx, chunk);
                        if (frame.credit_bytes > 0) {
                            binding_streams_.grant_credit(stream_id, frame.credit_bytes);
                        }
                        settle_and_clear_promise(consumer_ctx, &ep.pull_resolve, &ep.pull_reject,
                                                 false, JS_UNDEFINED);
                    } else if (frame.type == workerlet::BindingStreamFrame::Type::kValue) {
                        JSValue chunk = workerlet::neutral_to_js(consumer_ctx, frame.value);
                        if (JS_IsException(chunk)) {
                            JSValue exc = JS_GetException(consumer_ctx);
                            call_js_method_ignore(consumer_ctx, ep.readable_proxy_ctrl, "error", 1,
                                                  &exc);
                            JS_FreeValue(consumer_ctx, exc);
                        } else {
                            call_js_method_ignore(consumer_ctx, ep.readable_proxy_ctrl, "enqueue",
                                                  1, &chunk);
                            JS_FreeValue(consumer_ctx, chunk);
                        }
                        if (frame.credit_bytes > 0) {
                            binding_streams_.grant_credit(stream_id, frame.credit_bytes);
                        }
                        settle_and_clear_promise(consumer_ctx, &ep.pull_resolve, &ep.pull_reject,
                                                 false, JS_UNDEFINED);
                    } else if (frame.type == workerlet::BindingStreamFrame::Type::kEnd) {
                        call_js_method_ignore(consumer_ctx, ep.readable_proxy_ctrl, "close", 0,
                                              NULL);
                        settle_and_clear_promise(consumer_ctx, &ep.pull_resolve, &ep.pull_reject,
                                                 false, JS_UNDEFINED);
                    } else if (frame.type == workerlet::BindingStreamFrame::Type::kError) {
                        JSValue err = workerlet::materialize_remote_error(
                            consumer_ctx, frame.error,
                            stream_side_intrinsics(*rec, rec->consumer_side));
                        call_js_method_ignore(consumer_ctx, ep.readable_proxy_ctrl, "error", 1,
                                              &err);
                        JS_FreeValue(consumer_ctx, err);
                        settle_and_clear_promise(consumer_ctx, &ep.pull_resolve, &ep.pull_reject,
                                                 false, JS_UNDEFINED);
                    }
                };
                run_in_stream_side(rec->consumer_side, rec->owner_binding_id, rec->owner_request_id,
                                   rec->owner_generation, deliver);
                if (frame.type == workerlet::BindingStreamFrame::Type::kEnd ||
                    frame.type == workerlet::BindingStreamFrame::Type::kError) {
                    teardown_binding_stream(stream_id, false);
                    return;
                }
            }
        }
        // Re-lookup in case consumer callback mutated stream state.
        rec = binding_streams_.find(stream_id);
        ep_it = active_binding_streams_.find(stream_id);
        if (rec == NULL || ep_it == active_binding_streams_.end()) {
            return;
        }
        // Admit next slice immediately if delivery replenished credit.
        admit_staged_read();
        if (rec->state == workerlet::BindingStreamState::kErrored && !rec->queue.empty() &&
            rec->consumer_waiting) {
            schedule_stream_work(stream_id);
            return;
        }
        // 2. Pull next chunk from producer ONLY when no staged read remains
        // and credit > 0.
        if (rec->state == workerlet::BindingStreamState::kOpen &&
            !ep_it->second.staged_read.active && rec->credit_bytes > 0 &&
            !rec->producer_pull_inflight &&
            (rec->queued_frames + rec->staged_frames) < workerlet::kBindingStreamMaxQueuedFrames &&
            JS_IsObject(ep_it->second.readable_source)) {
            rec->producer_pull_inflight = true;
            run_in_stream_side(rec->producer_side, rec->owner_binding_id, rec->owner_request_id,
                               rec->owner_generation, [&]() {
                                   call_js_method_ignore(producer_ctx,
                                                         ep_it->second.readable_source, "pull", 0,
                                                         NULL);
                               });
        }
        return;
    }

    // WritableStream state machine
    if (rec->state == workerlet::BindingStreamState::kCanceled ||
        rec->state == workerlet::BindingStreamState::kErrored) {
        teardown_binding_stream(stream_id, true);
        return;
    }

    // 1. Admit backpressured staged producer writes strictly within
    // `rec->credit_bytes` (F3 + F5). Large chunks slice progressively
    // across credit refills without double-charging the 3-tier ledger.
    while (!ep_it->second.pending_writes.empty() &&
           rec->state == workerlet::BindingStreamState::kOpen && rec->credit_bytes > 0) {
        PendingStreamWrite& pw = ep_it->second.pending_writes.front();
        std::string err_msg;
        const StagedAdmitStatus st = admit_staged_chunk(stream_id, rec, &pw.staged, &err_msg);
        if (st == StagedAdmitStatus::kBlocked) {
            break;
        }
        const bool ok = (st == StagedAdmitStatus::kCompleted);
        PendingStreamWrite done_pw = std::move(ep_it->second.pending_writes.front());
        ep_it->second.pending_writes.pop_front();
        auto settle_pw = [&]() {
            if (ok) {
                settle_and_clear_promise(producer_ctx, &done_pw.resolve, &done_pw.reject, false,
                                         JS_UNDEFINED);
            } else {
                JSValue err = workerlet::materialize_remote_error(
                    producer_ctx, workerlet::RemoteErrorInfo::make_error(err_msg),
                    stream_side_intrinsics(*rec, rec->producer_side));
                settle_and_clear_promise(producer_ctx, &done_pw.resolve, &done_pw.reject, true,
                                         err);
                JS_FreeValue(producer_ctx, err);
            }
        };
        run_in_stream_side(rec->producer_side, rec->owner_binding_id, rec->owner_request_id,
                           rec->owner_generation, settle_pw);
        if (!ok) {
            binding_streams_.fail_from_producer(stream_id,
                                                workerlet::RemoteErrorInfo::make_error(err_msg));
            teardown_binding_stream(stream_id, true);
            return;
        }
        rec = binding_streams_.find(stream_id);
        ep_it = active_binding_streams_.find(stream_id);
        if (rec == NULL || ep_it == active_binding_streams_.end()) {
            return;
        }
    }

    // 2. If producer called close() and all pending writes are admitted, enqueue END.
    if (ep_it->second.close_waiting && ep_it->second.pending_writes.empty() &&
        rec->state == workerlet::BindingStreamState::kOpen) {
        binding_streams_.enqueue_end(stream_id);
    }

    // 3. Drive consumer sink write/close one frame at a time.
    if (!ep_it->second.sink_write_inflight && !ep_it->second.sink_close_inflight &&
        !rec->queue.empty() && JS_IsObject(ep_it->second.writable_sink)) {
        ActiveBindingStream& writable_ep = ep_it->second;
        workerlet::BindingStreamFrame frame;
        if (binding_streams_.pop_frame(stream_id, &frame)) {
            auto drive_sink = [&]() {
                if (frame.type == workerlet::BindingStreamFrame::Type::kBytes) {
                    writable_ep.sink_write_inflight = true;
                    writable_ep.last_sink_write_bytes = frame.credit_bytes;
                    JSValue chunk = JS_NewUint8ArrayCopy(consumer_ctx, frame.data(), frame.size());
                    JSValue args[3] = {chunk, writable_ep.on_write_done_cb,
                                       writable_ep.on_write_err_cb};
                    call_js_method_ignore(consumer_ctx, writable_ep.writable_sink, "write", 3,
                                          args);
                    JS_FreeValue(consumer_ctx, chunk);
                } else if (frame.type == workerlet::BindingStreamFrame::Type::kValue) {
                    writable_ep.sink_write_inflight = true;
                    writable_ep.last_sink_write_bytes = frame.credit_bytes;
                    JSValue chunk = workerlet::neutral_to_js(consumer_ctx, frame.value);
                    JSValue args[3] = {chunk, writable_ep.on_write_done_cb,
                                       writable_ep.on_write_err_cb};
                    call_js_method_ignore(consumer_ctx, writable_ep.writable_sink, "write", 3,
                                          args);
                    JS_FreeValue(consumer_ctx, chunk);
                } else if (frame.type == workerlet::BindingStreamFrame::Type::kEnd) {
                    writable_ep.sink_close_inflight = true;
                    JSValue args[2] = {writable_ep.on_close_done_cb, writable_ep.on_close_err_cb};
                    call_js_method_ignore(consumer_ctx, writable_ep.writable_sink, "close", 2,
                                          args);
                }
            };
            run_in_stream_side(rec->consumer_side, rec->owner_binding_id, rec->owner_request_id,
                               rec->owner_generation, drive_sink);
        }
    }
}

void WorkerRuntime::teardown_binding_stream(uint64_t stream_id, bool notify_endpoints,
                                            bool release_only) {
    workerlet::BindingStreamRecord* rec_ptr = binding_streams_.find(stream_id);
    auto ep_it = active_binding_streams_.find(stream_id);
    if (rec_ptr == NULL && ep_it == active_binding_streams_.end()) {
        return;
    }
    workerlet::BindingStreamRecord rec_copy;
    bool had_rec = false;
    if (rec_ptr != NULL) {
        rec_copy = *rec_ptr;
        had_rec = true;
    }
    ActiveBindingStream ep;
    bool had_ep = false;
    if (ep_it != active_binding_streams_.end()) {
        ep = std::move(ep_it->second);
        active_binding_streams_.erase(ep_it);
        had_ep = true;
    }
    binding_streams_.close_and_erase(stream_id);

    if (!had_rec || !had_ep) {
        return;
    }
    JSContext* producer_ctx = stream_side_ctx(rec_copy, rec_copy.producer_side);
    JSContext* consumer_ctx = stream_side_ctx(rec_copy, rec_copy.consumer_side);
    const workerlet::RemoteErrorInfo reason =
        rec_copy.has_terminal_error ? rec_copy.terminal_error
                                    : workerlet::RemoteErrorInfo::make_dom_exception(
                                          "AbortError", "binding stream was canceled");

    if (notify_endpoints && !shutting_down_) {
        if (producer_ctx != NULL) {
            auto notify_prod = [&]() {
                if (release_only) {
                    if (JS_IsObject(ep.readable_source)) {
                        call_js_method_ignore(producer_ctx, ep.readable_source, "detach", 0, NULL);
                    }
                    return;
                }
                JSValue err = workerlet::materialize_remote_error(
                    producer_ctx, reason, stream_side_intrinsics(rec_copy, rec_copy.producer_side));
                if (JS_IsObject(ep.readable_source)) {
                    call_js_method_ignore(producer_ctx, ep.readable_source, "cancel", 1, &err);
                }
                if (JS_IsObject(ep.writable_proxy_ctrl)) {
                    call_js_method_ignore(producer_ctx, ep.writable_proxy_ctrl, "error", 1, &err);
                }
                while (!ep.pending_writes.empty()) {
                    PendingStreamWrite pw = std::move(ep.pending_writes.front());
                    ep.pending_writes.pop_front();
                    settle_and_clear_promise(producer_ctx, &pw.resolve, &pw.reject, true, err);
                }
                if (!JS_IsUndefined(ep.close_reject) || !JS_IsUndefined(ep.close_resolve)) {
                    settle_and_clear_promise(producer_ctx, &ep.close_resolve, &ep.close_reject,
                                             true, err);
                }
                JS_FreeValue(producer_ctx, err);
            };
            run_in_stream_side(rec_copy.producer_side, rec_copy.owner_binding_id,
                               rec_copy.owner_request_id, rec_copy.owner_generation, notify_prod);
        }
        if (consumer_ctx != NULL) {
            auto notify_cons = [&]() {
                if (release_only) {
                    if (JS_IsObject(ep.writable_sink)) {
                        call_js_method_ignore(consumer_ctx, ep.writable_sink, "detach", 0, NULL);
                    }
                    return;
                }
                JSValue err = workerlet::materialize_remote_error(
                    consumer_ctx, reason, stream_side_intrinsics(rec_copy, rec_copy.consumer_side));
                if (JS_IsObject(ep.readable_proxy_ctrl)) {
                    call_js_method_ignore(consumer_ctx, ep.readable_proxy_ctrl, "error", 1, &err);
                }
                if (!JS_IsUndefined(ep.pull_resolve) || !JS_IsUndefined(ep.pull_reject)) {
                    settle_and_clear_promise(consumer_ctx, &ep.pull_resolve, &ep.pull_reject, false,
                                             JS_UNDEFINED);
                }
                if (JS_IsObject(ep.writable_sink)) {
                    call_js_method_ignore(consumer_ctx, ep.writable_sink, "abort", 1, &err);
                }
                JS_FreeValue(consumer_ctx, err);
            };
            run_in_stream_side(rec_copy.consumer_side, rec_copy.owner_binding_id,
                               rec_copy.owner_request_id, rec_copy.owner_generation, notify_cons);
        }
    }

    // Unconditionally free every JSValue owned in producer_ctx and consumer_ctx.
    if (producer_ctx != NULL) {
        JS_FreeValue(producer_ctx, ep.readable_source);
        JS_FreeValue(producer_ctx, ep.writable_proxy_ctrl);
        JS_FreeValue(producer_ctx, ep.on_chunk_cb);
        JS_FreeValue(producer_ctx, ep.on_end_cb);
        JS_FreeValue(producer_ctx, ep.on_error_cb);
        while (!ep.pending_writes.empty()) {
            JS_FreeValue(producer_ctx, ep.pending_writes.front().resolve);
            JS_FreeValue(producer_ctx, ep.pending_writes.front().reject);
            ep.pending_writes.pop_front();
        }
        JS_FreeValue(producer_ctx, ep.close_resolve);
        JS_FreeValue(producer_ctx, ep.close_reject);
    }
    if (consumer_ctx != NULL) {
        JS_FreeValue(consumer_ctx, ep.readable_proxy_ctrl);
        JS_FreeValue(consumer_ctx, ep.pull_resolve);
        JS_FreeValue(consumer_ctx, ep.pull_reject);
        JS_FreeValue(consumer_ctx, ep.writable_sink);
        JS_FreeValue(consumer_ctx, ep.on_write_done_cb);
        JS_FreeValue(consumer_ctx, ep.on_write_err_cb);
        JS_FreeValue(consumer_ctx, ep.on_close_done_cb);
        JS_FreeValue(consumer_ctx, ep.on_close_err_cb);
    }
}

void WorkerRuntime::teardown_binding_streams_for_owner(uint64_t request_id,
                                                       uint64_t owner_generation) {
    const std::vector<uint64_t> ids =
        binding_streams_.collect_for_owner(request_id, owner_generation);
    for (size_t i = 0; i < ids.size(); ++i) {
        teardown_binding_stream(ids[i], true);
    }
    std::vector<uint64_t> sig_ids;
    for (auto it = active_signal_bridges_.begin(); it != active_signal_bridges_.end(); ++it) {
        if (it->second.owner_request_id == request_id &&
            it->second.owner_generation == owner_generation) {
            sig_ids.push_back(it->first);
        }
    }
    for (size_t i = 0; i < sig_ids.size(); ++i) {
        teardown_signal_bridge(sig_ids[i]);
    }
}

void WorkerRuntime::teardown_all_binding_streams_for_request(uint64_t request_id) {
    const std::vector<uint64_t> ids = binding_streams_.collect_for_request(request_id);
    for (size_t i = 0; i < ids.size(); ++i) {
        teardown_binding_stream(ids[i], true);
    }
    std::vector<uint64_t> sig_ids;
    for (auto it = active_signal_bridges_.begin(); it != active_signal_bridges_.end(); ++it) {
        if (it->second.owner_request_id == request_id) {
            sig_ids.push_back(it->first);
        }
    }
    for (size_t i = 0; i < sig_ids.size(); ++i) {
        teardown_signal_bridge(sig_ids[i]);
    }
}

void WorkerRuntime::teardown_all_binding_streams() {
    const std::vector<uint64_t> ids = binding_streams_.collect_all();
    for (size_t i = 0; i < ids.size(); ++i) {
        teardown_binding_stream(ids[i], false);
    }
    stream_work_queue_.clear();
    stream_work_set_.clear();
    while (!active_signal_bridges_.empty()) {
        teardown_signal_bridge(active_signal_bridges_.begin()->first);
    }
    signal_work_queue_.clear();
}

} // namespace worker
} // namespace workerlet
