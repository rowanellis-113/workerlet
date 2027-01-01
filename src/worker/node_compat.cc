// workerlet v0.7.0 nodejs_compat and service_worker_syntax runtime bridge.
//
// Enforces:
// - ENV-ISO-01: process.env reads authorized Host env snapshot, never OS getenv;
//   writes live in a per-RequestToken COW overlay cleared when the token dies.
// - NEXTTICK-01: process.nextTick uses JS_EnqueueJob (inherits RequestToken,
//   ALS snapshot, max_jobs_per_turn budget, hard-unwind stop, and cancellation).
// - ALS-ISO-01: AsyncLocalStorage uses JS_GetAsyncLocalSnapshot /
//   JS_SwapAsyncLocalSnapshot on JSContext's tail slot.
// - PROTO-ISO-01: Startup-captured primordials + C-level authoritative checks.
// - V070-DELTA-P2-2: Strict FetchEvent dispatch state machine with C++
//   RequestToken slot and non-enumerable read-only global Binding facades.

#include "worker/node_compat.h"

#include "common/node_builtin_modules.h"
#include "worker/node_zlib.h"
#include "worker/worker_runtime_internal.h"

#include <cstring>
#include <set>

extern "C" {
extern const uint8_t workerlet__node_compat_globals[];
extern const uint32_t workerlet__node_compat_globals_size;
extern const uint8_t workerlet__node_compat_path[];
extern const uint32_t workerlet__node_compat_path_size;
extern const uint8_t workerlet__node_compat_util[];
extern const uint32_t workerlet__node_compat_util_size;
extern const uint8_t workerlet__node_compat_observables[];
extern const uint32_t workerlet__node_compat_observables_size;
extern const uint8_t workerlet__node_compat_events[];
extern const uint32_t workerlet__node_compat_events_size;
extern const uint8_t workerlet__node_compat_url[];
extern const uint32_t workerlet__node_compat_url_size;
extern const uint8_t workerlet__node_compat_assert_decoder[];
extern const uint32_t workerlet__node_compat_assert_decoder_size;
extern const uint8_t workerlet__node_compat_perf_hooks[];
extern const uint32_t workerlet__node_compat_perf_hooks_size;
extern const uint8_t workerlet__node_compat_misc[];
extern const uint32_t workerlet__node_compat_misc_size;
extern const uint8_t workerlet__node_compat_crypto[];
extern const uint32_t workerlet__node_compat_crypto_size;
extern const uint8_t workerlet__node_compat_zlib[];
extern const uint32_t workerlet__node_compat_zlib_size;
extern const uint8_t workerlet__node_compat_stream[];
extern const uint32_t workerlet__node_compat_stream_size;
}

namespace workerlet {
namespace worker {
namespace {

static JSClassID g_compat_holder_class_id = 0;

// ENV-ISO-01 per-request COW overlay caps to bound C++ heap growth outside
// QuickJS js_heap_limit.
static const size_t kMaxEnvCowEntries = 512;
static const size_t kMaxEnvCowBytes = 256u * 1024u;

struct CompatHolder {
    std::shared_ptr<WorkerNodeCompatState::HolderAnchor> anchor;
    explicit CompatHolder(const std::shared_ptr<WorkerNodeCompatState::HolderAnchor>& a)
        : anchor(a) {}
};

void compat_holder_finalizer(JSRuntime*, JSValue val) {
    auto* h = static_cast<CompatHolder*>(JS_GetOpaque(val, g_compat_holder_class_id));
    delete h;
}

WorkerNodeCompatState* get_compat_state(JSValueConst holder_val) {
    auto* h = static_cast<CompatHolder*>(JS_GetOpaque(holder_val, g_compat_holder_class_id));
    return (h && h->anchor) ? h->anchor->state : nullptr;
}

uint64_t resolve_owner_generation(const RequestToken* tok) {
    if (!tok) {
        return 0;
    }
    if (tok->state_origin_generation != 0) {
        return tok->state_origin_generation;
    }
    if ((tok->connection_id != 0 || tok->connection_dial_id != 0) && tok->origin_generation != 0) {
        return tok->origin_generation;
    }
    return tok->generation;
}

JSValue throw_dom_invalid_state(JSContext* ctx, const char* msg) {
    WorkerRuntime* w = WorkerRuntime::current_instance();
    JSValue dom_exc =
        (w && w->node_compat()) ? w->node_compat()->get_dom_exception_ctor(ctx) : JS_UNDEFINED;
    if (JS_IsConstructor(ctx, dom_exc)) {
        JSValue args[2] = {JS_NewString(ctx, msg), JS_NewString(ctx, "InvalidStateError")};
        JSValue err = (JS_IsException(args[0]) || JS_IsException(args[1]))
                          ? JS_EXCEPTION
                          : JS_CallConstructor(ctx, dom_exc, 2, args);
        JS_FreeValue(ctx, args[0]);
        JS_FreeValue(ctx, args[1]);
        JS_FreeValue(ctx, dom_exc);
        if (!JS_IsException(err)) {
            return JS_Throw(ctx, err);
        }
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, dom_exc);
    return JS_ThrowTypeError(ctx, "InvalidStateError: %s", msg);
}

JSValue throw_coded_error(JSContext* ctx, const char* code, const char* msg) {
    (void)JS_ThrowTypeError(ctx, "%s", msg);
    JSValue exc = JS_GetException(ctx);
    if (JS_IsObject(exc)) {
        JS_DefinePropertyValueStr(ctx, exc, "code", JS_NewString(ctx, code),
                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    }
    return JS_Throw(ctx, exc);
}

// ---- process.env COW native callbacks (ENV-ISO-01) ----
JSValue js_env_get(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int,
                   JSValue* func_data) {
    WorkerNodeCompatState* st = get_compat_state(func_data[0]);
    if (!st || argc < 1)
        return JS_UNDEFINED;
    workerlet::qjs::JsCStringGuard key(ctx, argv[0]);
    if (!key)
        return JS_EXCEPTION;
    try {
        std::string k(key.get(), key.size());
        key.reset();
        return st->env_get(ctx, k);
    } catch (const std::bad_alloc&) {
        return JS_ThrowOutOfMemory(ctx);
    }
}

JSValue js_env_set(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int,
                   JSValue* func_data) {
    WorkerNodeCompatState* st = get_compat_state(func_data[0]);
    if (!st || argc < 2)
        return JS_UNDEFINED;
    workerlet::qjs::JsCStringGuard key(ctx, argv[0]);
    if (!key)
        return JS_EXCEPTION;
    workerlet::qjs::JsCStringGuard val(ctx, argv[1]);
    if (!val)
        return JS_EXCEPTION;
    try {
        std::string k(key.get(), key.size());
        std::string v(val.get(), val.size());
        key.reset();
        val.reset();
        if (!st->env_set(ctx, k, v)) {
            return JS_EXCEPTION;
        }
        return JS_UNDEFINED;
    } catch (const std::bad_alloc&) {
        return JS_ThrowOutOfMemory(ctx);
    }
}

JSValue js_env_has(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int,
                   JSValue* func_data) {
    WorkerNodeCompatState* st = get_compat_state(func_data[0]);
    if (!st || argc < 1)
        return JS_FALSE;
    workerlet::qjs::JsCStringGuard key(ctx, argv[0]);
    if (!key)
        return JS_EXCEPTION;
    try {
        std::string k(key.get(), key.size());
        key.reset();
        return JS_NewBool(ctx, st->env_has(k));
    } catch (const std::bad_alloc&) {
        return JS_ThrowOutOfMemory(ctx);
    }
}

JSValue js_env_delete(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int,
                      JSValue* func_data) {
    WorkerNodeCompatState* st = get_compat_state(func_data[0]);
    if (!st || argc < 1)
        return JS_TRUE;
    workerlet::qjs::JsCStringGuard key(ctx, argv[0]);
    if (!key)
        return JS_EXCEPTION;
    try {
        std::string k(key.get(), key.size());
        key.reset();
        if (!st->env_delete(ctx, k)) {
            return JS_EXCEPTION;
        }
        return JS_TRUE;
    } catch (const std::bad_alloc&) {
        return JS_ThrowOutOfMemory(ctx);
    }
}

JSValue js_env_keys(JSContext* ctx, JSValueConst, int, JSValueConst*, int, JSValue* func_data) {
    WorkerNodeCompatState* st = get_compat_state(func_data[0]);
    if (!st)
        return JS_NewArray(ctx);
    return st->env_keys(ctx);
}

// ---- NEXTTICK-01: process.nextTick via QuickJS JS_EnqueueJob ----
JSValue next_tick_job(JSContext* ctx, int argc, JSValueConst* argv) {
    if (argc < 1 || !JS_IsFunction(ctx, argv[0])) {
        return JS_UNDEFINED;
    }
    JSValue ret = JS_Call(ctx, argv[0], JS_UNDEFINED, 0, nullptr);
    if (JS_IsException(ret)) {
        // PR32-P0-3: never call JS_GetException while hard_unwind_active is set,
        // because JS_GetException clears rt->hard_unwind_active (hard-unwind.inc).
        if (JS_IsHardUnwindActive(JS_GetRuntime(ctx))) {
            return JS_EXCEPTION;
        }
        JSValue exc = JS_GetException(ctx);
        if (JS_IsUncatchableError(exc)) {
            return JS_Throw(ctx, exc);
        }
        WorkerRuntime* w = WorkerRuntime::current_instance();
        if (w && w->handle_scoped_microtask_exception(ctx, exc)) {
            JS_FreeValue(ctx, exc);
            return JS_UNDEFINED;
        }
        return JS_Throw(ctx, exc);
    }
    return ret;
}

JSValue js_enqueue_next_tick(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int,
                             JSValue* func_data) {
    if (argc < 1 || !JS_IsFunction(ctx, argv[0])) {
        return JS_ThrowTypeError(ctx, "callback must be a function");
    }
    WorkerNodeCompatState* st = get_compat_state(func_data[0]);
    if (st)
        st->set_non_promise_job_enqueue(true);
    const int rc = JS_EnqueueJob(ctx, next_tick_job, 1, &argv[0]);
    if (st)
        st->set_non_promise_job_enqueue(false);
    if (rc < 0) {
        return JS_EXCEPTION;
    }
    return JS_UNDEFINED;
}

JSValue js_with_non_promise_job(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int,
                                JSValue* func_data) {
    if (argc < 1 || !JS_IsFunction(ctx, argv[0]))
        return JS_UNDEFINED;
    WorkerNodeCompatState* st = get_compat_state(func_data[0]);
    if (st)
        st->set_non_promise_job_enqueue(true);
    JSValue res = JS_Call(ctx, argv[0], JS_UNDEFINED, argc - 1, argc > 1 ? argv + 1 : nullptr);
    if (st)
        st->set_non_promise_job_enqueue(false);
    return res;
}

// ---- ALS-ISO-01: AsyncLocalStorage C++ hooks ----
JSValue js_als_get_snapshot(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    return JS_GetAsyncLocalSnapshot(ctx);
}

JSValue js_als_swap_snapshot(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    JSValue next = argc >= 1 ? JS_DupValue(ctx, argv[0]) : JS_UNDEFINED;
    return JS_SwapAsyncLocalSnapshot(ctx, next);
}

JSValue js_als_is_top_level(JSContext* ctx, JSValueConst, int, JSValueConst*, int,
                            JSValue* func_data) {
    WorkerNodeCompatState* st = get_compat_state(func_data[0]);
    const bool top_level = !st || !st->worker() || st->worker()->is_in_user_top_level_eval();
    return JS_NewBool(ctx, top_level);
}

// ---- RequestToken generation isolation hooks (PR31-P0-2/P0-3/P0-5 & R-09) ----
JSValue js_current_request_generation(JSContext* ctx, JSValueConst, int, JSValueConst*, int,
                                      JSValue* func_data) {
    WorkerNodeCompatState* st = get_compat_state(func_data[0]);
    if (!st || !st->worker())
        return JS_NewFloat64(ctx, 0.0);
    const RequestToken* tok = st->worker()->active_token();
    return JS_NewFloat64(ctx, static_cast<double>(resolve_owner_generation(tok)));
}

JSValue js_is_request_active(JSContext* ctx, JSValueConst, int, JSValueConst*, int,
                             JSValue* func_data) {
    WorkerNodeCompatState* st = get_compat_state(func_data[0]);
    if (!st || !st->worker())
        return JS_FALSE;
    const RequestToken* tok = st->worker()->active_token();
    return JS_NewBool(ctx, tok != nullptr && !tok->terminal && !tok->connection_jobs_revoked);
}

JSValue js_get_compat_override(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int,
                               JSValue* func_data) {
    WorkerNodeCompatState* st = get_compat_state(func_data[0]);
    if (!st || argc < 2)
        return JS_UNDEFINED;
    int32_t slot = 0;
    double fallback = 0.0;
    if (JS_ToInt32(ctx, &slot, argv[0]) < 0 || JS_ToFloat64(ctx, &fallback, argv[1]) < 0)
        return JS_EXCEPTION;
    return JS_NewFloat64(ctx, st->get_compat_override(slot, fallback));
}

JSValue js_set_compat_override(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int,
                               JSValue* func_data) {
    WorkerNodeCompatState* st = get_compat_state(func_data[0]);
    if (!st || argc < 2)
        return JS_UNDEFINED;
    int32_t slot = 0;
    double value = 0.0;
    if (JS_ToInt32(ctx, &slot, argv[0]) < 0 || JS_ToFloat64(ctx, &value, argv[1]) < 0)
        return JS_EXCEPTION;
    try {
        st->set_compat_override(slot, value);
    } catch (const std::bad_alloc&) {
        return JS_ThrowOutOfMemory(ctx);
    }
    return JS_UNDEFINED;
}

JSValue js_get_request_bag(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int,
                           JSValue* func_data) {
    WorkerNodeCompatState* st = get_compat_state(func_data[0]);
    if (!st)
        return JS_UNDEFINED;
    const bool create = argc > 0 && JS_ToBool(ctx, argv[0]) > 0;
    return st->get_request_bag(ctx, create);
}

JSValue js_set_promise_hook_handler(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int,
                                    JSValue* func_data) {
    WorkerNodeCompatState* st = get_compat_state(func_data[0]);
    if (!st || argc < 1)
        return JS_FALSE;
    return JS_NewBool(ctx, st->set_promise_hook_handler(ctx, argv[0]));
}

JSValue js_acquire_promise_hook(JSContext* ctx, JSValueConst, int, JSValueConst*, int,
                                JSValue* func_data) {
    WorkerNodeCompatState* st = get_compat_state(func_data[0]);
    if (!st)
        return JS_FALSE;
    return JS_NewBool(ctx, st->acquire_promise_hook(ctx));
}

JSValue js_release_promise_hook(JSContext* ctx, JSValueConst, int, JSValueConst*, int,
                                JSValue* func_data) {
    WorkerNodeCompatState* st = get_compat_state(func_data[0]);
    if (!st)
        return JS_UNDEFINED;
    st->release_promise_hook(ctx);
    return JS_UNDEFINED;
}

JSValue js_get_non_index_own_keys(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    if (argc < 1 || !JS_IsObject(argv[0]))
        return arr;
    JSValueConst obj = argv[0];
    if (JS_GetTypedArrayType(obj) < 0)
        return arr;

    size_t byte_offset = 0;
    size_t byte_length = 0;
    size_t bytes_per_element = 1;
    JSValue ab = JS_GetTypedArrayBuffer(ctx, obj, &byte_offset, &byte_length, &bytes_per_element);
    if (JS_IsException(ab)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return arr;
    }
    JS_FreeValue(ctx, ab);

    // Avoid allocating huge temporary JSPropertyEnum arrays for multi-megabyte buffers.
    constexpr size_t kMaxEnumeratedTypedArrayElements = 1024 * 1024;
    const size_t elem_len = bytes_per_element > 0 ? (byte_length / bytes_per_element) : byte_length;
    if (elem_len > kMaxEnumeratedTypedArrayElements)
        return arr;

    JSPropertyEnum* props = nullptr;
    uint32_t count = 0;
    if (JS_GetOwnPropertyNames(ctx, &props, &count, obj, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) <
        0) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return arr;
    }

    uint32_t out_idx = 0;
    const uint32_t start =
        elem_len < static_cast<size_t>(count) ? static_cast<uint32_t>(elem_len) : count;
    for (uint32_t i = start; i < count; ++i) {
        JSValue k = JS_AtomToValue(ctx, props[i].atom);
        if (JS_IsException(k)) {
            workerlet::qjs::js_clear_catchable_exception(ctx);
            break;
        }
        if (JS_DefinePropertyValueUint32(ctx, arr, out_idx++, k, JS_PROP_C_W_E) < 0) {
            JS_FreePropertyEnum(ctx, props, count);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    JS_FreePropertyEnum(ctx, props, count);
    return arr;
}

// ---- node:module & process.getBuiltinModule C++ bridge ----
JSValue js_list_builtin_modules(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    workerlet::qjs::JsValueGuard arr(ctx, JS_NewArray(ctx));
    if (arr.is_exception())
        return JS_EXCEPTION;
    uint32_t idx = 0;
    for (const char* name : workerlet::kSupportedNodeBuiltinModules) {
        const char* bare = name + 5;
        JSValue s = JS_NewString(ctx, bare);
        if (JS_IsException(s) ||
            JS_DefinePropertyValueUint32(ctx, arr.get(), idx++, s, JS_PROP_C_W_E) < 0) {
            return JS_EXCEPTION;
        }
    }
    for (const char* name : workerlet::kUnsupportedNodeBuiltinModules) {
        const char* bare = name + 5;
        JSValue s = JS_NewString(ctx, bare);
        if (JS_IsException(s) ||
            JS_DefinePropertyValueUint32(ctx, arr.get(), idx++, s, JS_PROP_C_W_E) < 0) {
            return JS_EXCEPTION;
        }
    }
    return arr.release();
}

JSValue js_is_builtin_module(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_FALSE;
    const char* s = JS_ToCString(ctx, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    const bool ok = workerlet::is_standard_node_builtin(s);
    JS_FreeCString(ctx, s);
    return JS_NewBool(ctx, ok);
}

JSValue js_get_builtin_module(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int,
                              JSValue* func_data) {
    WorkerNodeCompatState* st = get_compat_state(func_data[0]);
    if (!st || argc < 1 || !JS_IsString(argv[0]))
        return JS_UNDEFINED;
    const char* s = JS_ToCString(ctx, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    JSValue mod = st->get_builtin_module_object(ctx, s);
    JS_FreeCString(ctx, s);
    return mod;
}

// ---- util/types native JS_GetClassID / tag inspection ----
// Boxed-primitive & SharedArrayBuffer class IDs are captured once from fresh
// intrinsic instances before user code executes (immune to prototype spoofing).
struct BuiltinClassIds {
    bool initialized = false;
    JSClassID sab = 0;
    JSClassID boxed_number = 0;
    JSClassID boxed_string = 0;
    JSClassID boxed_boolean = 0;
    JSClassID boxed_symbol = 0;
    JSClassID boxed_bigint = 0;
};

static BuiltinClassIds g_builtin_class_ids;

void ensure_builtin_class_ids(JSContext* ctx) {
    if (g_builtin_class_ids.initialized)
        return;
    auto probe = [&](const char* expr) -> JSClassID {
        JSValue v =
            JS_Eval(ctx, expr, std::strlen(expr), "<workerlet:classid>", JS_EVAL_TYPE_GLOBAL);
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, JS_GetException(ctx));
            return 0;
        }
        JSClassID id = JS_IsObject(v) ? JS_GetClassID(v) : 0;
        JS_FreeValue(ctx, v);
        return id;
    };
    g_builtin_class_ids.sab =
        probe("typeof SharedArrayBuffer === 'function' ? new SharedArrayBuffer(0) : null");
    g_builtin_class_ids.boxed_number = probe("new Number(0)");
    g_builtin_class_ids.boxed_string = probe("new String('')");
    g_builtin_class_ids.boxed_boolean = probe("new Boolean(false)");
    g_builtin_class_ids.boxed_symbol = probe("Object(Symbol())");
    g_builtin_class_ids.boxed_bigint = probe("Object(0n)");
    g_builtin_class_ids.initialized = true;
}

JSValue js_util_type_check(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2)
        return JS_FALSE;
    int32_t kind = 0;
    if (JS_ToInt32(ctx, &kind, argv[1]) < 0)
        return JS_EXCEPTION;
    JSValueConst v = argv[0];
    if (!JS_IsObject(v))
        return JS_FALSE;
    const JSClassID cid = JS_GetClassID(v);
    const bool is_sab = g_builtin_class_ids.sab != 0 && cid == g_builtin_class_ids.sab;
    const int ta = JS_GetTypedArrayType(v);
    switch (kind) {
    case 0:
        return JS_NewBool(ctx, JS_IsArrayBuffer(v) || is_sab);
    case 1:
        return JS_NewBool(ctx, JS_IsArrayBuffer(v) && !is_sab);
    case 2:
        return JS_NewBool(ctx, is_sab);
    case 3:
        return JS_NewBool(ctx, ta >= 0);
    case 4:
        return JS_NewBool(ctx, JS_IsDataView(v));
    case 5:
        return JS_NewBool(ctx, ta == JS_TYPED_ARRAY_UINT8);
    case 6:
        return JS_NewBool(ctx, ta == JS_TYPED_ARRAY_UINT8C);
    case 7:
        return JS_NewBool(ctx, ta == JS_TYPED_ARRAY_INT8);
    case 8:
        return JS_NewBool(ctx, ta == JS_TYPED_ARRAY_UINT16);
    case 9:
        return JS_NewBool(ctx, ta == JS_TYPED_ARRAY_INT16);
    case 10:
        return JS_NewBool(ctx, ta == JS_TYPED_ARRAY_UINT32);
    case 11:
        return JS_NewBool(ctx, ta == JS_TYPED_ARRAY_INT32);
    case 12:
        return JS_NewBool(ctx, ta == JS_TYPED_ARRAY_FLOAT32);
    case 13:
        return JS_NewBool(ctx, ta == JS_TYPED_ARRAY_FLOAT64);
    case 14:
        return JS_NewBool(ctx, ta == JS_TYPED_ARRAY_BIG_INT64);
    case 15:
        return JS_NewBool(ctx, ta == JS_TYPED_ARRAY_BIG_UINT64);
    case 16:
        return JS_NewBool(ctx, JS_IsDate(v));
    case 17:
        return JS_NewBool(ctx, JS_IsRegExp(v));
    case 18:
        return JS_NewBool(ctx, JS_IsPromise(v));
    case 19:
        return JS_NewBool(ctx, JS_IsMap(v));
    case 20:
        return JS_NewBool(ctx, JS_IsSet(v));
    case 21:
        return JS_NewBool(ctx, JS_IsWeakMap(v));
    case 22:
        return JS_NewBool(ctx, JS_IsWeakSet(v));
    case 23:
        return JS_NewBool(ctx, JS_IsProxy(v));
    case 24:
        return JS_NewBool(ctx, JS_IsError(v));
    case 25:
        return JS_NewBool(
            ctx,
            (g_builtin_class_ids.boxed_number != 0 && cid == g_builtin_class_ids.boxed_number) ||
                (g_builtin_class_ids.boxed_string != 0 &&
                 cid == g_builtin_class_ids.boxed_string) ||
                (g_builtin_class_ids.boxed_boolean != 0 &&
                 cid == g_builtin_class_ids.boxed_boolean) ||
                (g_builtin_class_ids.boxed_symbol != 0 &&
                 cid == g_builtin_class_ids.boxed_symbol) ||
                (g_builtin_class_ids.boxed_bigint != 0 && cid == g_builtin_class_ids.boxed_bigint));
    case 26:
        return JS_NewBool(ctx, g_builtin_class_ids.boxed_number != 0 &&
                                   cid == g_builtin_class_ids.boxed_number);
    case 27:
        return JS_NewBool(ctx, g_builtin_class_ids.boxed_string != 0 &&
                                   cid == g_builtin_class_ids.boxed_string);
    case 28:
        return JS_NewBool(ctx, g_builtin_class_ids.boxed_boolean != 0 &&
                                   cid == g_builtin_class_ids.boxed_boolean);
    case 29:
        return JS_NewBool(ctx, g_builtin_class_ids.boxed_symbol != 0 &&
                                   cid == g_builtin_class_ids.boxed_symbol);
    case 30:
        return JS_NewBool(ctx, g_builtin_class_ids.boxed_bigint != 0 &&
                                   cid == g_builtin_class_ids.boxed_bigint);
    default:
        return JS_FALSE;
    }
}

// ---- Low-stack C scoped trampoline for AsyncLocalStorage.run/exit & AsyncResource.runInAsyncScope ----
// Calls leaf enterFn -> JS_Call(callback) -> leaf leaveFn without keeping a JS try/finally
// frame on the call stack during deep recursion (handles 1000+ nested calls inside 1 MiB stack).
JSValue js_scoped_runner_trampoline(JSContext* ctx, JSValueConst this_val, int argc,
                                    JSValueConst* argv, int magic, JSValue* func_data) {
    JSValueConst enter_fn = func_data[0];
    JSValueConst leave_fn = func_data[1];

    JSValueConst cb = JS_UNDEFINED;
    JSValueConst call_this = JS_UNDEFINED;
    int cb_arg_start = 0;
    JSValue enter_args[2] = {this_val, JS_UNDEFINED};
    int enter_argc = 1;

    if (magic == 0) {
        // AsyncLocalStorage.prototype.run(store, callback, ...args)
        if (argc < 2 || !JS_IsFunction(ctx, argv[1])) {
            (void)JS_ThrowTypeError(ctx, "The \"callback\" argument must be of type function.");
            JSValue exc = JS_GetException(ctx);
            if (JS_IsObject(exc)) {
                JS_DefinePropertyValueStr(ctx, exc, "code",
                                          JS_NewString(ctx, "ERR_INVALID_ARG_TYPE"),
                                          JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
            }
            return JS_Throw(ctx, exc);
        }
        enter_args[1] = argv[0];
        enter_argc = 2;
        cb = argv[1];
        call_this = JS_UNDEFINED;
        cb_arg_start = 2;
    } else if (magic == 1) {
        // AsyncLocalStorage.prototype.exit(callback, ...args)
        if (argc < 1 || !JS_IsFunction(ctx, argv[0])) {
            (void)JS_ThrowTypeError(ctx, "The \"callback\" argument must be of type function.");
            JSValue exc = JS_GetException(ctx);
            if (JS_IsObject(exc)) {
                JS_DefinePropertyValueStr(ctx, exc, "code",
                                          JS_NewString(ctx, "ERR_INVALID_ARG_TYPE"),
                                          JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
            }
            return JS_Throw(ctx, exc);
        }
        cb = argv[0];
        call_this = JS_UNDEFINED;
        cb_arg_start = 1;
    } else {
        // AsyncResource.prototype.runInAsyncScope(fn, thisArg, ...args)
        if (argc < 1 || !JS_IsFunction(ctx, argv[0])) {
            (void)JS_ThrowTypeError(ctx, "The \"fn\" argument must be of type function.");
            JSValue exc = JS_GetException(ctx);
            if (JS_IsObject(exc)) {
                JS_DefinePropertyValueStr(ctx, exc, "code",
                                          JS_NewString(ctx, "ERR_INVALID_ARG_TYPE"),
                                          JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
            }
            return JS_Throw(ctx, exc);
        }
        cb = argv[0];
        call_this = (argc >= 2) ? argv[1] : JS_UNDEFINED;
        cb_arg_start = 2;
    }

    JSValue token = JS_Call(ctx, enter_fn, JS_UNDEFINED, enter_argc, enter_args);
    if (JS_IsException(token)) {
        return JS_EXCEPTION;
    }
    JSValue ret = JS_Call(ctx, cb, call_this, argc > cb_arg_start ? (argc - cb_arg_start) : 0,
                          argc > cb_arg_start ? (argv + cb_arg_start) : nullptr);
    const bool threw = JS_IsException(ret);
    if (threw && JS_IsHardUnwindActive(JS_GetRuntime(ctx))) {
        // PR32-P0-3: Hard unwind (CPU timeout / termination) must NEVER call
        // JS_GetException() or user JS leave_fn. Restore ALS snapshot directly in C++.
        if (magic == 0 || magic == 1) {
            if (JS_IsArray(token)) {
                JSValue prev_snap = JS_GetPropertyUint32(ctx, token, 0);
                if (!JS_IsException(prev_snap)) {
                    JSValue old = JS_SwapAsyncLocalSnapshot(ctx, prev_snap);
                    JS_FreeValue(ctx, old);
                }
                JS_FreeValue(ctx, prev_snap);
            }
        } else if (magic == 2 && !JS_IsUndefined(token)) {
            if (JS_IsArray(token)) {
                JSValue prev_snap = JS_GetPropertyUint32(ctx, token, 0);
                if (!JS_IsException(prev_snap)) {
                    JSValue old = JS_SwapAsyncLocalSnapshot(ctx, prev_snap);
                    JS_FreeValue(ctx, old);
                }
                JS_FreeValue(ctx, prev_snap);
            }
        }
        JS_FreeValue(ctx, token);
        return JS_EXCEPTION;
    }
    JSValue saved_exc = threw ? JS_GetException(ctx) : JS_UNDEFINED;
    if (threw && JS_IsUncatchableError(saved_exc)) {
        JS_FreeValue(ctx, token);
        return JS_Throw(ctx, saved_exc);
    }

    JSValue leave_args[2] = {this_val, token};
    JSValue leave_ret = JS_Call(ctx, leave_fn, JS_UNDEFINED, 2, leave_args);
    JS_FreeValue(ctx, token);
    if (JS_IsException(leave_ret)) {
        JS_FreeValue(ctx, saved_exc);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, leave_ret);
    if (threw) {
        return JS_Throw(ctx, saved_exc);
    }
    return ret;
}

JSValue js_make_scoped_runner(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 3 || !JS_IsFunction(ctx, argv[1]) || !JS_IsFunction(ctx, argv[2])) {
        return JS_ThrowTypeError(ctx, "makeScopedRunner requires kind, enterFn, leaveFn");
    }
    int32_t kind = 0;
    if (JS_ToInt32(ctx, &kind, argv[0]) < 0 || kind < 0 || kind > 2) {
        return JS_ThrowRangeError(ctx, "invalid scoped runner kind");
    }
    JSValue data[2] = {argv[1], argv[2]};
    return JS_NewCFunctionData(ctx, js_scoped_runner_trampoline, kind == 0 ? 2 : 1, kind, 2, data);
}

// ---- Dynamic C module init callback for node:* ESM imports ----
int node_c_module_init(JSContext* ctx, JSModuleDef* m) {
    WorkerRuntime* w = WorkerRuntime::current_instance();
    if (!w || !w->node_compat())
        return -1;
    JSValue res = w->node_compat()->populate_c_module_exports(ctx, m);
    if (JS_IsException(res))
        return -1;
    JS_FreeValue(ctx, res);
    return 0;
}

// ---- Strict FetchEvent state machine (V070-DELTA-P2-2) ----
struct FetchEventData {
    WorkerRuntime* worker = nullptr;
    uint64_t request_id = 0;
    uint64_t owner_generation = 0;
    bool host_dispatched = false;
    bool dispatching = false;
    bool respond_with_entered = false;
    JSValue request = JS_UNDEFINED;
    JSValue response_promise = JS_UNDEFINED;
    JSValue exec_ctx = JS_UNDEFINED;
};

static JSClassID g_fetch_event_class_id = 0;

void fetch_event_finalizer(JSRuntime* rt, JSValue val) {
    auto* fe = static_cast<FetchEventData*>(JS_GetOpaque(val, g_fetch_event_class_id));
    if (!fe)
        return;
    JS_FreeValueRT(rt, fe->request);
    JS_FreeValueRT(rt, fe->response_promise);
    JS_FreeValueRT(rt, fe->exec_ctx);
    delete fe;
}

void fetch_event_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func) {
    auto* fe = static_cast<FetchEventData*>(JS_GetOpaque(val, g_fetch_event_class_id));
    if (!fe)
        return;
    JS_MarkValue(rt, fe->request, mark_func);
    JS_MarkValue(rt, fe->response_promise, mark_func);
    JS_MarkValue(rt, fe->exec_ctx, mark_func);
}

JSValue js_fetch_event_create_user_state(JSContext* ctx, JSValueConst, int argc,
                                         JSValueConst* argv) {
    if (argc < 1 || !JS_IsObject(argv[0])) {
        return JS_ThrowTypeError(ctx, "FetchEvent init.request must be a Request object");
    }
    JSValue state_obj = JS_NewObjectClass(ctx, g_fetch_event_class_id);
    if (JS_IsException(state_obj))
        return JS_EXCEPTION;
    auto* fe = new (std::nothrow) FetchEventData();
    if (!fe) {
        JS_FreeValue(ctx, state_obj);
        return JS_ThrowOutOfMemory(ctx);
    }
    fe->host_dispatched = false;
    fe->dispatching = false;
    fe->request = JS_DupValue(ctx, argv[0]);
    JS_SetOpaque(state_obj, fe);
    return state_obj;
}

JSValue js_fetch_event_get_request(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Illegal invocation");
    auto* fe = static_cast<FetchEventData*>(JS_GetOpaque2(ctx, argv[0], g_fetch_event_class_id));
    if (!fe)
        return JS_EXCEPTION;
    return JS_DupValue(ctx, fe->request);
}

JSValue js_fetch_event_respond_with(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Illegal invocation");
    auto* fe = static_cast<FetchEventData*>(JS_GetOpaque2(ctx, argv[0], g_fetch_event_class_id));
    if (!fe)
        return JS_EXCEPTION;
    if (!fe->host_dispatched || !fe->dispatching) {
        return throw_dom_invalid_state(
            ctx, "FetchEvent.respondWith() may only be called synchronously during fetch dispatch");
    }
    if (fe->respond_with_entered) {
        return throw_dom_invalid_state(ctx, "FetchEvent.respondWith() has already been called");
    }
    if (argc < 2) {
        return JS_ThrowTypeError(ctx, "FetchEvent.respondWith() requires 1 argument");
    }
    fe->respond_with_entered = true;
    JS_FreeValue(ctx, fe->response_promise);
    fe->response_promise = JS_DupValue(ctx, argv[1]);
    return JS_UNDEFINED;
}

JSValue js_fetch_event_wait_until(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Illegal invocation");
    auto* fe = static_cast<FetchEventData*>(JS_GetOpaque2(ctx, argv[0], g_fetch_event_class_id));
    if (!fe)
        return JS_EXCEPTION;
    if (!fe->host_dispatched || JS_IsUndefined(fe->exec_ctx) || !fe->worker) {
        return throw_dom_invalid_state(
            ctx, "FetchEvent.waitUntil() is invalid on a detached or user-constructed FetchEvent");
    }
    if (argc < 2) {
        return JS_ThrowTypeError(ctx, "FetchEvent.waitUntil() requires 1 argument");
    }
    return WorkerRuntime::invoke_execution_context_wait_until(ctx, fe->exec_ctx, argc - 1,
                                                              argv + 1);
}

JSValue js_fetch_event_pass_through(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Illegal invocation");
    auto* fe = static_cast<FetchEventData*>(JS_GetOpaque2(ctx, argv[0], g_fetch_event_class_id));
    if (!fe)
        return JS_EXCEPTION;
    return throw_coded_error(
        ctx, "ERR_UNSUPPORTED_OPERATION",
        "FetchEvent.passThroughOnException() is not supported in workerlet (no origin passthrough)");
}

JSValue js_sw_fetch_adapter(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int,
                            JSValue* func_data) {
    WorkerNodeCompatState* st = get_compat_state(func_data[0]);
    if (!st || argc < 1) {
        return JS_ThrowTypeError(ctx, "Service Worker fetch adapter requires a Request");
    }
    JSValueConst existing_exec_ctx = argc >= 3 ? argv[2] : JS_UNDEFINED;
    return st->dispatch_service_worker_fetch(ctx, argv[0], existing_exec_ctx);
}

} // namespace

WorkerNodeCompatState::WorkerNodeCompatState(WorkerRuntime* worker)
    : worker_(worker), crypto_quota_(std::make_shared<NodeCryptoQuotaState>()),
      holder_anchor_(std::make_shared<HolderAnchor>()) {
    holder_anchor_->state = this;
}

WorkerNodeCompatState::~WorkerNodeCompatState() {
    if (holder_anchor_) {
        holder_anchor_->state = nullptr;
    }
    if (ctx_) {
        shutdown(ctx_);
    } else if (crypto_quota_) {
        crypto_quota_->shutting_down.store(true, std::memory_order_release);
    }
}

void WorkerNodeCompatState::shutdown(JSContext* ctx) {
    if (holder_anchor_) {
        holder_anchor_->state = nullptr;
    }
    JSContext* active_ctx = ctx ? ctx : ctx_;
    shutdown_node_crypto(active_ctx, crypto_quota_);
    if (!active_ctx)
        return;
    for (auto& kv : module_cache_) {
        JS_FreeValue(active_ctx, kv.second);
    }
    module_cache_.clear();
    JS_FreeValue(active_ctx, sw_has_listeners_fn_);
    sw_has_listeners_fn_ = JS_UNDEFINED;
    JS_FreeValue(active_ctx, sw_dispatch_fn_);
    sw_dispatch_fn_ = JS_UNDEFINED;
    JS_FreeValue(active_ctx, sw_fetch_adapter_);
    sw_fetch_adapter_ = JS_UNDEFINED;
    JS_FreeValue(active_ctx, dom_exception_ctor_);
    dom_exception_ctor_ = JS_UNDEFINED;
    JS_FreeValue(active_ctx, primordials_);
    primordials_ = JS_UNDEFINED;
    JS_FreeValue(active_ctx, globals_state_);
    globals_state_ = JS_UNDEFINED;
    JS_FreeValue(active_ctx, native_bridge_);
    native_bridge_ = JS_UNDEFINED;
    env_cow_by_generation_.clear();
    compat_overrides_by_generation_.clear();
    for (auto& kv : request_js_bag_by_generation_) {
        JS_FreeValue(active_ctx, kv.second);
    }
    request_js_bag_by_generation_.clear();
    JS_FreeValue(active_ctx, top_level_js_bag_);
    top_level_js_bag_ = JS_UNDEFINED;
    if (total_active_promise_hooks_ > 0) {
        JS_SetPromiseHook(JS_GetRuntime(active_ctx), nullptr, nullptr);
    }
    total_active_promise_hooks_ = 0;
    active_promise_hooks_by_generation_.clear();
    JS_FreeValue(active_ctx, promise_hook_js_cb_);
    promise_hook_js_cb_ = JS_UNDEFINED;
    hook_tracker_by_gen_.clear();
    active_job_stack_.clear();
    ctx_ = nullptr;
}

JSValue WorkerNodeCompatState::get_dom_exception_ctor(JSContext* ctx) const {
    if (JS_IsConstructor(ctx, dom_exception_ctor_)) {
        return JS_DupValue(ctx, dom_exception_ctor_);
    }
    if (JS_IsObject(primordials_)) {
        JSValue ctor = JS_GetPropertyStr(ctx, primordials_, "DOMException");
        if (JS_IsException(ctor)) {
            workerlet::qjs::js_clear_catchable_exception(ctx);
            return JS_UNDEFINED;
        }
        return ctor;
    }
    return JS_UNDEFINED;
}

void WorkerNodeCompatState::clear_request_env(uint64_t token_generation) {
    env_cow_by_generation_.erase(token_generation);
    compat_overrides_by_generation_.erase(token_generation);
    auto bag_it = request_js_bag_by_generation_.find(token_generation);
    if (bag_it != request_js_bag_by_generation_.end()) {
        if (ctx_) {
            JS_FreeValue(ctx_, bag_it->second);
        }
        request_js_bag_by_generation_.erase(bag_it);
    }
    hook_tracker_by_gen_.erase(token_generation);
    auto hook_it = active_promise_hooks_by_generation_.find(token_generation);
    if (hook_it != active_promise_hooks_by_generation_.end()) {
        const uint32_t count = hook_it->second;
        active_promise_hooks_by_generation_.erase(hook_it);
        total_active_promise_hooks_ =
            count >= total_active_promise_hooks_ ? 0 : (total_active_promise_hooks_ - count);
        if (total_active_promise_hooks_ == 0 && ctx_) {
            JS_SetPromiseHook(JS_GetRuntime(ctx_), nullptr, nullptr);
        }
    }
}

WorkerNodeCompatState::PromiseJobEnvelope*
WorkerNodeCompatState::capture_promise_job_envelope(JSContext*, RequestToken* tok) {
    if (total_active_promise_hooks_ == 0) {
        return nullptr;
    }
    const uint64_t gen = resolve_owner_generation(tok);
    auto* env = new (std::nothrow) PromiseJobEnvelope();
    if (!env) {
        return nullptr;
    }
    env->token = tok;
    if (in_non_promise_job_enqueue_ || suppress_promise_hooks_) {
        env->meta.is_promise = false;
        env->meta.emit_callbacks = false;
        env->meta.async_id = 0;
    } else {
        auto hit = active_promise_hooks_by_generation_.find(gen);
        if (hit == active_promise_hooks_by_generation_.end() || hit->second == 0) {
            env->meta.is_promise = false;
            env->meta.emit_callbacks = false;
            env->meta.async_id = 0;
        } else {
            env->meta.is_promise = true;
            auto tit = hook_tracker_by_gen_.find(gen);
            if (tit != hook_tracker_by_gen_.end()) {
                PerGenHookTracker& tr = tit->second;
                if (tr.last_hook_was_init && tr.last_init_async_id != 0) {
                    env->meta.async_id = tr.last_init_async_id;
                    env->meta.emit_callbacks = tr.last_init_had_parent;
                } else if (tr.last_resolve_async_id != 0) {
                    env->meta.async_id = tr.last_resolve_async_id;
                    env->meta.emit_callbacks =
                        !(tr.last_init_promise_ptr != 0 &&
                          tr.last_init_promise_ptr == tr.last_resolve_promise_ptr &&
                          !tr.last_init_had_parent);
                } else {
                    env->meta.async_id = 0;
                    env->meta.emit_callbacks = true;
                }
            } else {
                env->meta.async_id = 0;
                env->meta.emit_callbacks = true;
            }
        }
    }
    if (tok) {
        try {
            live_envelopes_by_token_[tok].push_back(env);
        } catch (const std::bad_alloc&) {
            delete env;
            return nullptr;
        }
    }
    return env;
}

void WorkerNodeCompatState::release_promise_job_envelope(PromiseJobEnvelope* env) {
    if (!env)
        return;
    if (env->token) {
        auto it = live_envelopes_by_token_.find(env->token);
        if (it != live_envelopes_by_token_.end()) {
            auto& vec = it->second;
            for (size_t i = 0; i < vec.size(); ++i) {
                if (vec[i] == env) {
                    vec[i] = vec.back();
                    vec.pop_back();
                    break;
                }
            }
            if (vec.empty()) {
                live_envelopes_by_token_.erase(it);
            }
        }
    }
    delete env;
}

bool WorkerNodeCompatState::has_pending_tagged_job(JSRuntime* rt, const RequestToken* token) const {
    if (!rt || !token)
        return false;
    auto it = live_envelopes_by_token_.find(token);
    if (it == live_envelopes_by_token_.end())
        return false;
    for (PromiseJobEnvelope* env : it->second) {
        void* tagged =
            reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(env) | static_cast<uintptr_t>(1));
        if (JS_IsJobPendingWithContext(rt, tagged)) {
            return true;
        }
    }
    return false;
}

void WorkerNodeCompatState::on_job_enter(JSContext* ctx, PromiseJobEnvelope* env) {
    const RequestToken* tok = worker_ ? worker_->active_token() : nullptr;
    const uint64_t gen = resolve_owner_generation(tok);
    ActiveJobFrame frame;
    if (env) {
        frame.is_promise = env->meta.is_promise;
        frame.emit_callbacks = env->meta.emit_callbacks;
        frame.async_id = env->meta.async_id;
    } else {
        // Pre-hook job (captured when no hooks were active): treat as anonymous promise job.
        frame.is_promise = true;
        frame.emit_callbacks = true;
        frame.async_id = 0;
    }
    JSRuntime* rt = JS_GetRuntime(ctx);
    if (!JS_IsHardUnwindActive(rt) && frame.is_promise && total_active_promise_hooks_ > 0 &&
        !in_promise_hook_dispatch_ && JS_IsFunction(ctx, promise_hook_js_cb_)) {
        auto hit = active_promise_hooks_by_generation_.find(gen);
        if (hit != active_promise_hooks_by_generation_.end() && hit->second > 0) {
            frame.before_emitted = true;
            in_promise_hook_dispatch_ = true;
            const bool had_exc = JS_HasException(ctx);
            JSValue saved_exc = had_exc ? JS_GetException(ctx) : JS_UNDEFINED;
            JSValue argv[3] = {
                JS_NewInt32(ctx, frame.emit_callbacks ? 4 : 6),
                JS_NewUint32(ctx, frame.async_id),
                JS_UNDEFINED,
            };
            JSValue res = JS_Call(ctx, promise_hook_js_cb_, JS_UNDEFINED, 3, argv);
            JS_FreeValue(ctx, argv[0]);
            JS_FreeValue(ctx, argv[1]);
            JS_FreeValue(ctx, argv[2]);
            if (JS_IsException(res)) {
                if (!JS_IsHardUnwindActive(rt)) {
                    JS_FreeValue(ctx, JS_GetException(ctx));
                }
            } else {
                JS_FreeValue(ctx, res);
            }
            if (had_exc) {
                if (!JS_IsHardUnwindActive(rt)) {
                    (void)JS_Throw(ctx, saved_exc);
                } else {
                    JS_FreeValue(ctx, saved_exc);
                }
            }
            in_promise_hook_dispatch_ = false;
        }
    }
    try {
        active_job_stack_.push_back(frame);
    } catch (const std::bad_alloc&) {
    }
}

void WorkerNodeCompatState::on_job_leave(JSContext* ctx) {
    if (active_job_stack_.empty())
        return;
    ActiveJobFrame frame = active_job_stack_.back();
    active_job_stack_.pop_back();
    JSRuntime* rt = JS_GetRuntime(ctx);
    if (!JS_IsHardUnwindActive(rt) && frame.is_promise && !frame.native_saw_before &&
        total_active_promise_hooks_ > 0 && !in_promise_hook_dispatch_ &&
        JS_IsFunction(ctx, promise_hook_js_cb_)) {
        const RequestToken* tok = worker_ ? worker_->active_token() : nullptr;
        const uint64_t gen = resolve_owner_generation(tok);
        auto hit = active_promise_hooks_by_generation_.find(gen);
        if (hit != active_promise_hooks_by_generation_.end() && hit->second > 0) {
            in_promise_hook_dispatch_ = true;
            const bool had_exc = JS_HasException(ctx);
            JSValue saved_exc = had_exc ? JS_GetException(ctx) : JS_UNDEFINED;
            JSValue argv[3] = {
                JS_NewInt32(ctx, frame.emit_callbacks ? 5 : 7),
                JS_NewUint32(ctx, frame.async_id),
                JS_UNDEFINED,
            };
            JSValue res = JS_Call(ctx, promise_hook_js_cb_, JS_UNDEFINED, 3, argv);
            JS_FreeValue(ctx, argv[0]);
            JS_FreeValue(ctx, argv[1]);
            JS_FreeValue(ctx, argv[2]);
            if (JS_IsException(res)) {
                if (!JS_IsHardUnwindActive(rt)) {
                    JS_FreeValue(ctx, JS_GetException(ctx));
                }
            } else {
                JS_FreeValue(ctx, res);
            }
            if (had_exc) {
                if (!JS_IsHardUnwindActive(rt)) {
                    (void)JS_Throw(ctx, saved_exc);
                } else {
                    JS_FreeValue(ctx, saved_exc);
                }
            }
            in_promise_hook_dispatch_ = false;
        }
    }
}

bool WorkerNodeCompatState::set_promise_hook_handler(JSContext* ctx, JSValueConst fn) {
    if (!JS_IsFunction(ctx, fn))
        return false;
    JS_FreeValue(ctx, promise_hook_js_cb_);
    promise_hook_js_cb_ = JS_DupValue(ctx, fn);
    return true;
}

bool WorkerNodeCompatState::acquire_promise_hook(JSContext* ctx) {
    const RequestToken* tok = worker_ ? worker_->active_token() : nullptr;
    const uint64_t gen = resolve_owner_generation(tok);
    try {
        uint32_t& count = active_promise_hooks_by_generation_[gen];
        count += 1;
    } catch (const std::bad_alloc&) {
        return false;
    }
    total_active_promise_hooks_ += 1;
    if (total_active_promise_hooks_ == 1) {
        JS_SetPromiseHook(JS_GetRuntime(ctx), &WorkerNodeCompatState::on_promise_hook, this);
    }
    return true;
}

void WorkerNodeCompatState::release_promise_hook(JSContext* ctx) {
    const RequestToken* tok = worker_ ? worker_->active_token() : nullptr;
    const uint64_t gen = resolve_owner_generation(tok);
    auto it = active_promise_hooks_by_generation_.find(gen);
    if (it == active_promise_hooks_by_generation_.end() || it->second == 0)
        return;
    it->second -= 1;
    if (it->second == 0) {
        active_promise_hooks_by_generation_.erase(it);
        hook_tracker_by_gen_.erase(gen);
    }
    if (total_active_promise_hooks_ > 0) {
        total_active_promise_hooks_ -= 1;
    }
    if (total_active_promise_hooks_ == 0) {
        JS_SetPromiseHook(JS_GetRuntime(ctx), nullptr, nullptr);
    }
}

void WorkerNodeCompatState::on_promise_hook(JSContext* ctx, JSPromiseHookType type,
                                            JSValueConst promise, JSValueConst parent_promise,
                                            void* opaque) {
    auto* self = static_cast<WorkerNodeCompatState*>(opaque);
    if (!self || self->in_promise_hook_dispatch_ || self->suppress_promise_hooks_ ||
        !JS_IsFunction(ctx, self->promise_hook_js_cb_))
        return;
    JSRuntime* rt = JS_GetRuntime(ctx);
    if (JS_IsHardUnwindActive(rt))
        return;
    // HOOK-ISO-01: only dispatch if the active request generation owns at least one hook.
    const RequestToken* tok = self->worker_ ? self->worker_->active_token() : nullptr;
    const uint64_t gen = resolve_owner_generation(tok);
    auto it = self->active_promise_hooks_by_generation_.find(gen);
    if (it == self->active_promise_hooks_by_generation_.end() || it->second == 0)
        return;
    if ((type == JS_PROMISE_HOOK_BEFORE || type == JS_PROMISE_HOOK_AFTER) &&
        !self->active_job_stack_.empty()) {
        self->active_job_stack_.back().native_saw_before = true;
    }
    self->in_promise_hook_dispatch_ = true;
    // PR32-P0-4: preserve any pending JS exception (e.g. thenable throw during
    // JS_PROMISE_HOOK_AFTER) so hook callbacks cannot clobber rt->current_exception.
    const bool had_exc = JS_HasException(ctx);
    JSValue saved_exc = had_exc ? JS_GetException(ctx) : JS_UNDEFINED;
    JSValue argv[3] = {
        JS_NewInt32(ctx, static_cast<int32_t>(type)),
        JS_DupValue(ctx, promise),
        JS_DupValue(ctx, parent_promise),
    };
    JSValue res = JS_Call(ctx, self->promise_hook_js_cb_, JS_UNDEFINED, 3, argv);
    JS_FreeValue(ctx, argv[0]);
    JS_FreeValue(ctx, argv[1]);
    JS_FreeValue(ctx, argv[2]);
    uint32_t assigned_id = 0;
    if (JS_IsException(res)) {
        if (!JS_IsHardUnwindActive(rt)) {
            JSValue exc = JS_GetException(ctx);
            JS_FreeValue(ctx, exc);
        }
    } else {
        if ((type == JS_PROMISE_HOOK_INIT || type == JS_PROMISE_HOOK_RESOLVE) && JS_IsNumber(res)) {
            (void)JS_ToUint32(ctx, &assigned_id, res);
        }
        JS_FreeValue(ctx, res);
    }
    try {
        if (type == JS_PROMISE_HOOK_INIT) {
            PerGenHookTracker& tr = self->hook_tracker_by_gen_[gen];
            tr.last_init_async_id = assigned_id;
            tr.last_init_promise_ptr =
                JS_IsObject(promise) ? reinterpret_cast<uintptr_t>(JS_VALUE_GET_PTR(promise)) : 0;
            tr.last_init_had_parent = !JS_IsUndefined(parent_promise) && !JS_IsNull(parent_promise);
            tr.last_hook_was_init = true;
        } else if (type == JS_PROMISE_HOOK_RESOLVE) {
            PerGenHookTracker& tr = self->hook_tracker_by_gen_[gen];
            tr.last_resolve_async_id = assigned_id;
            tr.last_resolve_promise_ptr =
                JS_IsObject(promise) ? reinterpret_cast<uintptr_t>(JS_VALUE_GET_PTR(promise)) : 0;
            tr.last_hook_was_init = false;
        }
    } catch (const std::bad_alloc&) {
    }
    if (had_exc) {
        if (!JS_IsHardUnwindActive(rt)) {
            (void)JS_Throw(ctx, saved_exc);
        } else {
            JS_FreeValue(ctx, saved_exc);
        }
    }
    self->in_promise_hook_dispatch_ = false;
}

JSValue WorkerNodeCompatState::get_request_bag(JSContext* ctx, bool create) {
    const RequestToken* tok = worker_ ? worker_->active_token() : nullptr;
    if (tok != nullptr) {
        const uint64_t gen = resolve_owner_generation(tok);
        auto it = request_js_bag_by_generation_.find(gen);
        if (it != request_js_bag_by_generation_.end()) {
            return JS_DupValue(ctx, it->second);
        }
        if (!create) {
            return JS_UNDEFINED;
        }
        JSValue bag = JS_NewObjectProto(ctx, JS_NULL);
        if (JS_IsException(bag)) {
            return JS_EXCEPTION;
        }
        try {
            request_js_bag_by_generation_[gen] = bag;
        } catch (const std::bad_alloc&) {
            JS_FreeValue(ctx, bag);
            return JS_ThrowOutOfMemory(ctx);
        }
        return JS_DupValue(ctx, bag);
    }
    if (!JS_IsUndefined(top_level_js_bag_)) {
        return JS_DupValue(ctx, top_level_js_bag_);
    }
    if (!create) {
        return JS_UNDEFINED;
    }
    JSValue bag = JS_NewObjectProto(ctx, JS_NULL);
    if (JS_IsException(bag)) {
        return JS_EXCEPTION;
    }
    top_level_js_bag_ = bag;
    return JS_DupValue(ctx, bag);
}

double WorkerNodeCompatState::get_compat_override(int slot, double fallback) const {
    if (slot < 0 || slot >= kCompatOverrideSlots)
        return fallback;
    if (!reading_canonical_defaults_) {
        const RequestToken* tok = worker_ ? worker_->active_token() : nullptr;
        if (tok != nullptr) {
            const uint64_t gen = resolve_owner_generation(tok);
            auto it = compat_overrides_by_generation_.find(gen);
            if (it != compat_overrides_by_generation_.end() && it->second.has[slot]) {
                return it->second.values[slot];
            }
        }
    }
    if (compat_defaults_.has[slot]) {
        return compat_defaults_.values[slot];
    }
    return fallback;
}

void WorkerNodeCompatState::set_compat_override(int slot, double value) {
    if (slot < 0 || slot >= kCompatOverrideSlots)
        return;
    const RequestToken* tok = worker_ ? worker_->active_token() : nullptr;
    if (tok != nullptr) {
        const uint64_t gen = resolve_owner_generation(tok);
        CompatOverrides& ov = compat_overrides_by_generation_[gen];
        ov.has[slot] = true;
        ov.values[slot] = value;
    } else {
        compat_defaults_.has[slot] = true;
        compat_defaults_.values[slot] = value;
    }
}

JSValue WorkerNodeCompatState::eval_bytecode_slice_export(JSContext* ctx, const uint8_t* bytes,
                                                          uint32_t size, const char* export_name) {
    JSValue mod = QJS_ReadLazyBytecode(ctx, bytes, size, nullptr, nullptr, JS_READ_OBJ_BYTECODE);
    if (JS_IsException(mod))
        return JS_EXCEPTION;
    if (JS_ResolveModule(ctx, mod) < 0) {
        JS_FreeValue(ctx, mod);
        return JS_EXCEPTION;
    }
    JSModuleDef* def = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(mod));
    JSValue eval_res = JS_EvalFunction(ctx, mod);
    if (JS_IsException(eval_res)) {
        return JS_EXCEPTION;
    }
    // PR33-P0-1: QuickJS js_evaluate_module() catches synchronous module
    // evaluation errors (including js_heap_limit OOM) into a rejected Promise
    // rather than returning JS_EXCEPTION. Propagate that rejection so callers
    // never swallow OOM or poison the lazy slice cache.
    if (JS_IsObject(eval_res) && JS_PromiseState(ctx, eval_res) == JS_PROMISE_REJECTED) {
        JSValue reason = JS_PromiseResult(ctx, eval_res);
        JS_FreeValue(ctx, eval_res);
        if (JS_IsNull(reason)) {
            return JS_ThrowOutOfMemory(ctx);
        }
        return JS_Throw(ctx, reason);
    }
    JS_FreeValue(ctx, eval_res);
    JSValue ns = JS_GetModuleNamespace(ctx, def);
    if (JS_IsException(ns))
        return JS_EXCEPTION;
    JSValue fn = JS_GetPropertyStr(ctx, ns, export_name);
    JS_FreeValue(ctx, ns);
    return fn;
}

bool WorkerNodeCompatState::init_nodejs_compat(JSContext* ctx, uv_loop_t* loop,
                                               std::string* error) {
    ctx_ = ctx;
    JSRuntime* rt = JS_GetRuntime(ctx);
    if (g_compat_holder_class_id == 0) {
        JS_NewClassID(rt, &g_compat_holder_class_id);
    }
    if (!JS_IsRegisteredClass(rt, g_compat_holder_class_id)) {
        JSClassDef def;
        std::memset(&def, 0, sizeof(def));
        def.class_name = "NodeCompatHolder";
        def.finalizer = compat_holder_finalizer;
        if (JS_NewClass(rt, g_compat_holder_class_id, &def) < 0) {
            *error = "failed to register NodeCompatHolder class";
            return false;
        }
    }

    ensure_builtin_class_ids(ctx);
    auto* holder = new (std::nothrow) CompatHolder(holder_anchor_);
    if (!holder) {
        *error = "out of memory allocating compat holder";
        return false;
    }
    JSValue holder_val = JS_NewObjectClass(ctx, g_compat_holder_class_id);
    if (JS_IsException(holder_val)) {
        delete holder;
        *error = "failed to create compat holder object";
        return false;
    }
    JS_SetOpaque(holder_val, holder);

    native_bridge_ = JS_NewObjectProto(ctx, JS_NULL);
    if (JS_IsException(native_bridge_)) {
        JS_FreeValue(ctx, holder_val);
        *error = "failed to create node_compat native bridge";
        return false;
    }

    const auto def_data = [&](const char* name, JSCFunctionData* fn, int len) -> bool {
        return JS_DefinePropertyValueStr(ctx, native_bridge_, name,
                                         JS_NewCFunctionData(ctx, fn, len, 0, 1, &holder_val),
                                         0) >= 0;
    };
    const auto def_fn = [&](const char* name, JSCFunction* fn, int len) -> bool {
        return JS_DefinePropertyValueStr(ctx, native_bridge_, name,
                                         JS_NewCFunction(ctx, fn, name, len), 0) >= 0;
    };

#if defined(__aarch64__) || defined(_M_ARM64)
    const char* arch_str = "arm64";
#else
    const char* arch_str = "x64";
#endif
    workerlet::qjs::JsValueGuard set_timeout_unref(ctx, JS_UNDEFINED);
    workerlet::qjs::JsValueGuard register_structured_clone_hook(ctx, JS_UNDEFINED);
    if (worker_ && worker_->tjs_runtime()) {
        JSValue core = TJS_GetInternalCore(worker_->tjs_runtime());
        set_timeout_unref.reset(JS_GetPropertyStr(ctx, core, "setTimeoutUnref"));
        if (set_timeout_unref.is_exception()) {
            workerlet::qjs::js_clear_catchable_exception(ctx);
            set_timeout_unref.reset(JS_UNDEFINED);
        }
        register_structured_clone_hook.reset(
            JS_GetPropertyStr(ctx, core, "_registerStructuredCloneHook"));
        if (register_structured_clone_hook.is_exception()) {
            workerlet::qjs::js_clear_catchable_exception(ctx);
            register_structured_clone_hook.reset(JS_UNDEFINED);
        }
    }
    bool ok = def_data("envGet", js_env_get, 1) && def_data("envSet", js_env_set, 2) &&
              def_data("envHas", js_env_has, 1) && def_data("envDelete", js_env_delete, 1) &&
              def_data("envKeys", js_env_keys, 0) &&
              def_data("enqueueNextTick", js_enqueue_next_tick, 1) &&
              def_data("withNonPromiseJob", js_with_non_promise_job, 2) &&
              def_fn("alsGetSnapshot", js_als_get_snapshot, 0) &&
              def_fn("alsSwapSnapshot", js_als_swap_snapshot, 1) &&
              def_fn("makeScopedRunner", js_make_scoped_runner, 3) &&
              def_data("alsIsTopLevel", js_als_is_top_level, 0) &&
              JS_DefinePropertyValueStr(ctx, native_bridge_, "setTimeoutUnref",
                                        set_timeout_unref.release(), 0) >= 0 &&
              JS_DefinePropertyValueStr(ctx, native_bridge_, "registerStructuredCloneHook",
                                        register_structured_clone_hook.release(), 0) >= 0 &&
              def_data("currentRequestGeneration", js_current_request_generation, 0) &&
              def_data("isRequestActive", js_is_request_active, 0) &&
              def_data("getCompatOverride", js_get_compat_override, 2) &&
              def_data("setCompatOverride", js_set_compat_override, 2) &&
              def_data("getRequestBag", js_get_request_bag, 1) &&
              def_data("setPromiseHookHandler", js_set_promise_hook_handler, 1) &&
              def_data("acquirePromiseHook", js_acquire_promise_hook, 0) &&
              def_data("releasePromiseHook", js_release_promise_hook, 0) &&
              def_fn("getNonIndexOwnKeys", js_get_non_index_own_keys, 1) &&
              def_fn("listBuiltinModules", js_list_builtin_modules, 0) &&
              def_fn("isBuiltinModule", js_is_builtin_module, 1) &&
              def_data("getBuiltinModule", js_get_builtin_module, 1) &&
              def_fn("utilTypeCheck", js_util_type_check, 2) &&
              JS_DefinePropertyValueStr(ctx, native_bridge_, "arch", JS_NewString(ctx, arch_str),
                                        0) >= 0 &&
              JS_DefinePropertyValueStr(ctx, native_bridge_, "workerletVersion",
                                        JS_NewString(ctx, WORKERLET_RUNTIME_VERSION), 0) >= 0 &&
              JS_DefinePropertyValueStr(
                  ctx, native_bridge_, "jsHeapLimit",
                  JS_NewFloat64(ctx, worker_ ? static_cast<double>(worker_->js_heap_limit())
                                             : 67108864.0),
                  0) >= 0 &&
              install_node_crypto_natives(ctx, loop, native_bridge_, crypto_quota_) &&
              install_node_zlib_natives(ctx, native_bridge_);

    JS_FreeValue(ctx, holder_val);
    if (!ok) {
        *error = "failed to populate node_compat native bridge";
        return false;
    }

    JSValue init_fn =
        eval_bytecode_slice_export(ctx, workerlet__node_compat_globals,
                                   workerlet__node_compat_globals_size, "initNodeCompatGlobals");
    if (JS_IsException(init_fn) || !JS_IsFunction(ctx, init_fn)) {
        JS_FreeValue(ctx, init_fn);
        *error = "failed to load node_compat globals slice";
        return false;
    }
    workerlet::qjs::JsValueGuard boot_bridge(ctx, worker_ ? worker_->take_node_bootstrap_bridge()
                                                          : JS_UNDEFINED);
    JSValue args[2] = {native_bridge_, boot_bridge.get()};
    globals_state_ = JS_Call(ctx, init_fn, JS_UNDEFINED, 2, args);
    JS_FreeValue(ctx, init_fn);
    boot_bridge.reset();
    if (JS_IsException(globals_state_) || !JS_IsObject(globals_state_)) {
        *error = "failed to evaluate node_compat globals";
        return false;
    }

    primordials_ = JS_GetPropertyStr(ctx, globals_state_, "primordials");
    if (JS_IsObject(primordials_)) {
        JS_FreeValue(ctx, dom_exception_ctor_);
        dom_exception_ctor_ = JS_GetPropertyStr(ctx, primordials_, "DOMException");
        if (JS_IsException(dom_exception_ctor_)) {
            workerlet::qjs::js_clear_catchable_exception(ctx);
            dom_exception_ctor_ = JS_UNDEFINED;
        }
    }
    JSValue buf_mod = JS_GetPropertyStr(ctx, globals_state_, "bufferModule");
    JSValue proc_mod = JS_GetPropertyStr(ctx, globals_state_, "processModule");
    if (JS_IsException(primordials_) || JS_IsException(buf_mod) || JS_IsException(proc_mod)) {
        JS_FreeValue(ctx, buf_mod);
        JS_FreeValue(ctx, proc_mod);
        *error = "failed to extract buffer/process modules";
        return false;
    }
    module_cache_["node:buffer"] = buf_mod;
    module_cache_["node:process"] = proc_mod;
    return true;
}

bool WorkerNodeCompatState::ensure_slice_loaded(JSContext* ctx, const std::string& canonical_name) {
    if (module_cache_.find(canonical_name) != module_cache_.end()) {
        return true;
    }

    struct SliceDescriptor {
        SliceId id;
        const uint8_t* bytes;
        const uint32_t* size;
        const char* export_name;
        // Non-null when the slice factory returns a single module object directly
        // instead of a { 'node:...': mod } map.
        const char* single_module_name;
    };

    static const SliceDescriptor kPathSlice{kSlicePath, workerlet__node_compat_path,
                                            &workerlet__node_compat_path_size,
                                            "initNodePathModules", nullptr};
    static const SliceDescriptor kUtilSlice{kSliceUtil, workerlet__node_compat_util,
                                            &workerlet__node_compat_util_size,
                                            "initNodeUtilModules", nullptr};
    static const SliceDescriptor kObservablesSlice{
        kSliceObservables, workerlet__node_compat_observables,
        &workerlet__node_compat_observables_size, "initNodeObservablesModules", nullptr};
    static const SliceDescriptor kEventsSlice{kSliceEvents, workerlet__node_compat_events,
                                              &workerlet__node_compat_events_size,
                                              "initNodeEventsModule", "node:events"};
    static const SliceDescriptor kUrlSlice{kSliceUrl, workerlet__node_compat_url,
                                           &workerlet__node_compat_url_size, "initNodeUrlModules",
                                           nullptr};
    static const SliceDescriptor kAssertDecoderSlice{
        kSliceAssertDecoder, workerlet__node_compat_assert_decoder,
        &workerlet__node_compat_assert_decoder_size, "initNodeAssertDecoderModules", nullptr};
    static const SliceDescriptor kPerfHooksSlice{kSlicePerfHooks, workerlet__node_compat_perf_hooks,
                                                 &workerlet__node_compat_perf_hooks_size,
                                                 "initNodePerfHooksModule", "node:perf_hooks"};
    static const SliceDescriptor kMiscSlice{kSliceMisc, workerlet__node_compat_misc,
                                            &workerlet__node_compat_misc_size,
                                            "initNodeMiscModules", nullptr};
    static const SliceDescriptor kCryptoSlice{kSliceCrypto, workerlet__node_compat_crypto,
                                              &workerlet__node_compat_crypto_size,
                                              "initNodeCryptoModule", "node:crypto"};
    static const SliceDescriptor kZlibSlice{kSliceZlib, workerlet__node_compat_zlib,
                                            &workerlet__node_compat_zlib_size, "initNodeZlibModule",
                                            "node:zlib"};
    static const SliceDescriptor kStreamSlice{kSliceStream, workerlet__node_compat_stream,
                                              &workerlet__node_compat_stream_size,
                                              "initNodeStreamModules", nullptr};

    const SliceDescriptor* desc = nullptr;
    if (canonical_name == "node:path" || canonical_name == "node:path/posix" ||
        canonical_name == "node:path/win32") {
        desc = &kPathSlice;
    } else if (canonical_name == "node:util" || canonical_name == "node:util/types") {
        desc = &kUtilSlice;
    } else if (canonical_name == "node:async_hooks" ||
               canonical_name == "node:diagnostics_channel" || canonical_name == "node:timers" ||
               canonical_name == "node:timers/promises") {
        desc = &kObservablesSlice;
    } else if (canonical_name == "node:events") {
        desc = &kEventsSlice;
    } else if (canonical_name == "node:url" || canonical_name == "node:querystring") {
        desc = &kUrlSlice;
    } else if (canonical_name == "node:assert" || canonical_name == "node:assert/strict" ||
               canonical_name == "node:string_decoder") {
        desc = &kAssertDecoderSlice;
    } else if (canonical_name == "node:perf_hooks") {
        desc = &kPerfHooksSlice;
    } else if (canonical_name == "node:module" || canonical_name == "node:net" ||
               canonical_name == "node:os" || canonical_name == "node:tty" ||
               canonical_name == "node:console" || canonical_name == "node:constants") {
        desc = &kMiscSlice;
    } else if (canonical_name == "node:crypto") {
        desc = &kCryptoSlice;
    } else if (canonical_name == "node:zlib") {
        desc = &kZlibSlice;
    } else if (canonical_name == "node:stream" || canonical_name == "node:stream/promises" ||
               canonical_name == "node:stream/web" || canonical_name == "node:stream/consumers") {
        desc = &kStreamSlice;
    } else {
        return false;
    }

    if (slice_loaded_[desc->id]) {
        return module_cache_.find(canonical_name) != module_cache_.end();
    }
    if (slice_loading_[desc->id]) {
        return false;
    }
    if (desc->id == kSliceStream && !ensure_slice_loaded(ctx, "node:events")) {
        return false;
    }

    // PR33-P0-1 / PR33-P1-1: Guard against re-entrant slice loading and
    // suppress user async_hooks promise callbacks while evaluating internal
    // ESM bytecode slices (js_evaluate_module allocates internal Promises).
    struct SliceLoadScope {
        bool& loading_flag;
        bool& suppress_hooks;
        bool prev_suppress;
        SliceLoadScope(bool& loading, bool& suppress)
            : loading_flag(loading), suppress_hooks(suppress), prev_suppress(suppress) {
            loading_flag = true;
            suppress_hooks = true;
        }
        ~SliceLoadScope() {
            loading_flag = false;
            suppress_hooks = prev_suppress;
        }
    } load_scope(slice_loading_[desc->id], suppress_promise_hooks_);

    JSValue init_fn = eval_bytecode_slice_export(ctx, desc->bytes, *desc->size, desc->export_name);
    if (JS_IsException(init_fn) || !JS_IsFunction(ctx, init_fn)) {
        JS_FreeValue(ctx, init_fn);
        return false;
    }
    JSValue args[3] = {primordials_, native_bridge_, globals_state_};
    JSValue result = JS_Call(ctx, init_fn, JS_UNDEFINED, 3, args);
    JS_FreeValue(ctx, init_fn);
    if (JS_IsException(result) || !JS_IsObject(result)) {
        JS_FreeValue(ctx, result);
        return false;
    }

    if (desc->single_module_name != nullptr) {
        module_cache_[desc->single_module_name] = result;
        slice_loaded_[desc->id] = true;
        return module_cache_.find(canonical_name) != module_cache_.end();
    }

    JSPropertyEnum* props = nullptr;
    uint32_t count = 0;
    if (JS_GetOwnPropertyNames(ctx, &props, &count, result, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) <
        0) {
        JS_FreeValue(ctx, result);
        return false;
    }

    std::vector<std::pair<std::string, JSValue>> staged;
    staged.reserve(count);
    bool ok = true;
    for (uint32_t i = 0; i < count; ++i) {
        const char* key = JS_AtomToCString(ctx, props[i].atom);
        if (!key) {
            ok = false;
            break;
        }
        JSValue val = JS_GetProperty(ctx, result, props[i].atom);
        if (JS_IsException(val)) {
            JS_FreeCString(ctx, key);
            ok = false;
            break;
        }
        staged.emplace_back(key, val);
        JS_FreeCString(ctx, key);
    }
    JS_FreePropertyEnum(ctx, props, count);
    JS_FreeValue(ctx, result);

    if (!ok || staged.empty()) {
        for (auto& kv : staged) {
            JS_FreeValue(ctx, kv.second);
        }
        return false;
    }
    for (auto& kv : staged) {
        auto prev = module_cache_.find(kv.first);
        if (prev != module_cache_.end()) {
            JS_FreeValue(ctx, prev->second);
            prev->second = kv.second;
        } else {
            module_cache_.emplace(std::move(kv.first), kv.second);
        }
    }
    slice_loaded_[desc->id] = true;
    return module_cache_.find(canonical_name) != module_cache_.end();
}

JSValue WorkerNodeCompatState::get_builtin_module_object(JSContext* ctx, const char* specifier) {
    if (!specifier || !specifier[0])
        return JS_UNDEFINED;
    std::string canonical;
    if (workerlet::classify_node_builtin_specifier(specifier, &canonical) !=
        workerlet::NodeBuiltinKind::kSupported) {
        return JS_UNDEFINED;
    }
    if (!ensure_slice_loaded(ctx, canonical)) {
        return JS_HasException(ctx) ? JS_EXCEPTION : JS_UNDEFINED;
    }
    auto it = module_cache_.find(canonical);
    if (it == module_cache_.end())
        return JS_UNDEFINED;
    return JS_DupValue(ctx, it->second);
}

JSModuleDef* WorkerNodeCompatState::load_esm_module(JSContext* ctx, const char* canonical_name) {
    if (!canonical_name || !ensure_slice_loaded(ctx, canonical_name)) {
        return nullptr;
    }
    auto it = module_cache_.find(canonical_name);
    if (it == module_cache_.end())
        return nullptr;
    JSValue mod_obj = it->second;

    JSModuleDef* m = JS_NewCModule(ctx, canonical_name, node_c_module_init);
    if (!m)
        return nullptr;

    JSPropertyEnum* props = nullptr;
    uint32_t count = 0;
    if (JS_GetOwnPropertyNames(ctx, &props, &count, mod_obj,
                               JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
        return nullptr;
    }
    bool ok = true;
    bool has_default = false;
    for (uint32_t i = 0; i < count; ++i) {
        const char* prop_name = JS_AtomToCString(ctx, props[i].atom);
        if (prop_name && std::strcmp(prop_name, "default") == 0) {
            has_default = true;
        }
        if (!prop_name || JS_AddModuleExport(ctx, m, prop_name) < 0) {
            ok = false;
        }
        if (prop_name)
            JS_FreeCString(ctx, prop_name);
        if (!ok)
            break;
    }
    JS_FreePropertyEnum(ctx, props, count);
    if (ok && !has_default) {
        JSAtom def_atom = JS_NewAtom(ctx, "default");
        int own = JS_GetOwnProperty(ctx, nullptr, mod_obj, def_atom);
        JS_FreeAtom(ctx, def_atom);
        if (own > 0 && JS_AddModuleExport(ctx, m, "default") < 0) {
            ok = false;
        }
    }
    return ok ? m : nullptr;
}

JSValue WorkerNodeCompatState::populate_c_module_exports(JSContext* ctx, JSModuleDef* m) {
    JSAtom name_atom = JS_GetModuleName(ctx, m);
    const char* name_c = JS_AtomToCString(ctx, name_atom);
    JS_FreeAtom(ctx, name_atom);
    if (!name_c)
        return JS_EXCEPTION;
    std::string canonical(name_c);
    JS_FreeCString(ctx, name_c);

    auto it = module_cache_.find(canonical);
    if (it == module_cache_.end()) {
        return JS_ThrowReferenceError(ctx, "node module unavailable: %s", canonical.c_str());
    }
    JSValue mod_obj = it->second;
    JSPropertyEnum* props = nullptr;
    uint32_t count = 0;
    if (JS_GetOwnPropertyNames(ctx, &props, &count, mod_obj,
                               JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
        return JS_EXCEPTION;
    }
    bool ok = true;
    bool has_default = false;
    const bool prev_canonical = reading_canonical_defaults_;
    reading_canonical_defaults_ = true;
    for (uint32_t i = 0; i < count; ++i) {
        const char* prop_name = JS_AtomToCString(ctx, props[i].atom);
        if (prop_name && std::strcmp(prop_name, "default") == 0) {
            has_default = true;
        }
        JSValue val = JS_GetProperty(ctx, mod_obj, props[i].atom);
        if (!prop_name || JS_IsException(val) || JS_SetModuleExport(ctx, m, prop_name, val) < 0) {
            JS_FreeValue(ctx, val);
            ok = false;
        }
        if (prop_name)
            JS_FreeCString(ctx, prop_name);
        if (!ok)
            break;
    }
    if (ok && !has_default) {
        JSAtom def_atom = JS_NewAtom(ctx, "default");
        int own = JS_GetOwnProperty(ctx, nullptr, mod_obj, def_atom);
        if (own > 0) {
            JSValue val = JS_GetProperty(ctx, mod_obj, def_atom);
            if (JS_IsException(val) || JS_SetModuleExport(ctx, m, "default", val) < 0) {
                JS_FreeValue(ctx, val);
                ok = false;
            }
        }
        JS_FreeAtom(ctx, def_atom);
    }
    reading_canonical_defaults_ = prev_canonical;
    JS_FreePropertyEnum(ctx, props, count);
    return ok ? JS_UNDEFINED : JS_EXCEPTION;
}

// ---- ENV-ISO-01 implementation ----
JSValue WorkerNodeCompatState::env_get(JSContext* ctx, const std::string& key) {
    const RequestToken* tok = worker_->active_token();
    if (tok != nullptr) {
        const uint64_t gen = resolve_owner_generation(tok);
        auto it = env_cow_by_generation_.find(gen);
        if (it != env_cow_by_generation_.end()) {
            auto kv = it->second.entries.find(key);
            if (kv != it->second.entries.end()) {
                if (!kv->second.present)
                    return JS_UNDEFINED;
                return JS_NewStringLen(ctx, kv->second.value.data(), kv->second.value.size());
            }
        }
    }
    const auto& base = worker_->authorized_env_entries();
    for (const auto& entry : base) {
        if (entry.first == key) {
            return JS_NewStringLen(ctx, entry.second.data(), entry.second.size());
        }
    }
    return JS_UNDEFINED;
}

bool WorkerNodeCompatState::env_set(JSContext* ctx, const std::string& key,
                                    const std::string& value) {
    const RequestToken* tok = worker_->active_token();
    if (tok == nullptr) {
        JS_ThrowTypeError(ctx, "process.env is read-only during top-level module evaluation");
        return false;
    }
    const uint64_t gen = resolve_owner_generation(tok);
    EnvCowOverlay& overlay = env_cow_by_generation_[gen];
    const size_t new_entry_bytes = key.size() + value.size();
    auto it = overlay.entries.find(key);
    if (it != overlay.entries.end()) {
        const size_t old_entry_bytes =
            key.size() + (it->second.present ? it->second.value.size() : 0);
        const size_t next_bytes = overlay.bytes - old_entry_bytes + new_entry_bytes;
        if (next_bytes > kMaxEnvCowBytes) {
            (void)JS_ThrowRangeError(ctx, "process.env per-request byte limit exceeded");
            JSValue exc = JS_GetException(ctx);
            if (JS_IsObject(exc)) {
                JS_DefinePropertyValueStr(ctx, exc, "code", JS_NewString(ctx, "ERR_OUT_OF_RANGE"),
                                          JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
            }
            (void)JS_Throw(ctx, exc);
            return false;
        }
        overlay.bytes = next_bytes;
        it->second.present = true;
        it->second.value = value;
        return true;
    }
    if (overlay.entries.size() >= kMaxEnvCowEntries || new_entry_bytes > kMaxEnvCowBytes ||
        overlay.bytes > kMaxEnvCowBytes - new_entry_bytes) {
        (void)JS_ThrowRangeError(ctx, "process.env per-request quota exceeded");
        JSValue exc = JS_GetException(ctx);
        if (JS_IsObject(exc)) {
            JS_DefinePropertyValueStr(ctx, exc, "code", JS_NewString(ctx, "ERR_OUT_OF_RANGE"),
                                      JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        }
        (void)JS_Throw(ctx, exc);
        return false;
    }
    EnvCowEntry entry;
    entry.present = true;
    entry.value = value;
    overlay.entries.emplace(key, std::move(entry));
    overlay.bytes += new_entry_bytes;
    return true;
}

bool WorkerNodeCompatState::env_has(const std::string& key) {
    const RequestToken* tok = worker_->active_token();
    if (tok != nullptr) {
        const uint64_t gen = resolve_owner_generation(tok);
        auto it = env_cow_by_generation_.find(gen);
        if (it != env_cow_by_generation_.end()) {
            auto kv = it->second.entries.find(key);
            if (kv != it->second.entries.end())
                return kv->second.present;
        }
    }
    const auto& base = worker_->authorized_env_entries();
    for (const auto& entry : base) {
        if (entry.first == key)
            return true;
    }
    return false;
}

bool WorkerNodeCompatState::env_delete(JSContext* ctx, const std::string& key) {
    const RequestToken* tok = worker_->active_token();
    if (tok == nullptr) {
        JS_ThrowTypeError(ctx, "process.env is read-only during top-level module evaluation");
        return false;
    }
    const uint64_t gen = resolve_owner_generation(tok);
    EnvCowOverlay& overlay = env_cow_by_generation_[gen];
    auto it = overlay.entries.find(key);
    if (it != overlay.entries.end()) {
        if (it->second.present) {
            overlay.bytes -= it->second.value.size();
            it->second.value.clear();
            it->second.present = false;
        }
        return true;
    }
    if (overlay.entries.size() >= kMaxEnvCowEntries || key.size() > kMaxEnvCowBytes ||
        overlay.bytes > kMaxEnvCowBytes - key.size()) {
        (void)JS_ThrowRangeError(ctx, "process.env per-request quota exceeded");
        JSValue exc = JS_GetException(ctx);
        if (JS_IsObject(exc)) {
            JS_DefinePropertyValueStr(ctx, exc, "code", JS_NewString(ctx, "ERR_OUT_OF_RANGE"),
                                      JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        }
        (void)JS_Throw(ctx, exc);
        return false;
    }
    EnvCowEntry tombstone;
    tombstone.present = false;
    overlay.entries.emplace(key, std::move(tombstone));
    overlay.bytes += key.size();
    return true;
}

JSValue WorkerNodeCompatState::env_keys(JSContext* ctx) {
    try {
        std::set<std::string> keys;
        for (const auto& kv : worker_->authorized_env_entries()) {
            keys.insert(kv.first);
        }
        const RequestToken* tok = worker_->active_token();
        if (tok != nullptr) {
            const uint64_t gen = resolve_owner_generation(tok);
            auto it = env_cow_by_generation_.find(gen);
            if (it != env_cow_by_generation_.end()) {
                for (const auto& kv : it->second.entries) {
                    if (kv.second.present)
                        keys.insert(kv.first);
                    else
                        keys.erase(kv.first);
                }
            }
        }
        workerlet::qjs::JsValueGuard arr(ctx, JS_NewArray(ctx));
        if (arr.is_exception())
            return JS_EXCEPTION;
        uint32_t idx = 0;
        for (const std::string& k : keys) {
            JSValue s = JS_NewStringLen(ctx, k.data(), k.size());
            if (JS_IsException(s) ||
                JS_DefinePropertyValueUint32(ctx, arr.get(), idx++, s, JS_PROP_C_W_E) < 0) {
                return JS_EXCEPTION;
            }
        }
        return arr.release();
    } catch (const std::bad_alloc&) {
        return JS_ThrowOutOfMemory(ctx);
    }
}

// ---- Service Worker syntax (V070-DELTA-P2-2, real Event/EventTarget) ----
bool WorkerNodeCompatState::init_service_worker_syntax(JSContext* ctx, std::string* error) {
    ctx_ = ctx;
    JSRuntime* rt = JS_GetRuntime(ctx);
    if (g_compat_holder_class_id == 0) {
        JS_NewClassID(rt, &g_compat_holder_class_id);
    }
    if (!JS_IsRegisteredClass(rt, g_compat_holder_class_id)) {
        JSClassDef def;
        std::memset(&def, 0, sizeof(def));
        def.class_name = "NodeCompatHolder";
        def.finalizer = compat_holder_finalizer;
        if (JS_NewClass(rt, g_compat_holder_class_id, &def) < 0) {
            *error = "failed to register compat holder class";
            return false;
        }
    }
    if (g_fetch_event_class_id == 0) {
        JS_NewClassID(rt, &g_fetch_event_class_id);
    }
    if (!JS_IsRegisteredClass(rt, g_fetch_event_class_id)) {
        JSClassDef def;
        std::memset(&def, 0, sizeof(def));
        def.class_name = "RuntimeFetchEventState";
        def.finalizer = fetch_event_finalizer;
        def.gc_mark = fetch_event_mark;
        if (JS_NewClass(rt, g_fetch_event_class_id, &def) < 0) {
            *error = "failed to register RuntimeFetchEventState class";
            return false;
        }
    }

    if (JS_IsUndefined(dom_exception_ctor_)) {
        JSValue global = JS_GetGlobalObject(ctx);
        dom_exception_ctor_ = JS_GetPropertyStr(ctx, global, "DOMException");
        JS_FreeValue(ctx, global);
        if (JS_IsException(dom_exception_ctor_)) {
            workerlet::qjs::js_clear_catchable_exception(ctx);
            dom_exception_ctor_ = JS_UNDEFINED;
        }
    }

    // Install genuine Event-subclass FetchEvent and transparent EventTarget
    // observer using startup-captured intrinsics (PROTO-ISO-01, WHATWG DOM).
    static const char kInitSwJs[] = R"JS(
(function(createUserState, getRequest, respondWith, waitUntil, passThrough, dispatchTrusted) {
  const IntrinsicEvent = globalThis.Event;
  const IntrinsicEventTarget = globalThis.EventTarget;
  const IntrinsicWeakMap = globalThis.WeakMap;
  const IntrinsicSet = globalThis.Set;
  const IntrinsicTypeError = globalThis.TypeError;
  const IntrinsicString = globalThis.String;
  const IntrinsicSymbolToStringTag = globalThis.Symbol.toStringTag;
  const IntrinsicReflectApply = globalThis.Reflect.apply;
  const IntrinsicObjectDefineProperty = globalThis.Object.defineProperty;
  const IntrinsicObjectGetPrototypeOf = globalThis.Object.getPrototypeOf;
  const addListener = IntrinsicEventTarget.prototype.addEventListener;
  const removeListener = IntrinsicEventTarget.prototype.removeEventListener;
  const dispatchEventFn =
    typeof dispatchTrusted === 'function' ? dispatchTrusted : IntrinsicEventTarget.prototype.dispatchEvent;
  const stopImmediateProp = IntrinsicEvent.prototype.stopImmediatePropagation;
  const wmGet = IntrinsicWeakMap.prototype.get;
  const wmSet = IntrinsicWeakMap.prototype.set;
  const setAdd = IntrinsicSet.prototype.add;
  const setDelete = IntrinsicSet.prototype.delete;

  const states = new IntrinsicWeakMap();
  const internalToken = {};
  const fetchCapture = new IntrinsicSet();
  const fetchBubble = new IntrinsicSet();

  class FetchEvent extends IntrinsicEvent {
    constructor(type, init) {
      if (arguments.length === 3 && init === internalToken) {
        super(type);
        wmSet.call(states, this, arguments[2]);
        return;
      }
      if (arguments.length < 2 || init === null || typeof init !== 'object') {
        throw new IntrinsicTypeError('FetchEvent requires (type, { request })');
      }
      const req = init.request;
      if (req === null || typeof req !== 'object') {
        throw new IntrinsicTypeError('FetchEvent init.request must be a Request object');
      }
      super(type, init);
      wmSet.call(states, this, createUserState(req));
    }
    get [IntrinsicSymbolToStringTag]() {
      return 'FetchEvent';
    }
    get request() {
      const st = wmGet.call(states, this);
      if (!st) throw new IntrinsicTypeError('Illegal invocation');
      return getRequest(st);
    }
    respondWith(response) {
      const st = wmGet.call(states, this);
      if (!st) throw new IntrinsicTypeError('Illegal invocation');
      const res = arguments.length === 0 ? respondWith(st) : respondWith(st, response);
      // Service Workers §4.6.7 step 5: stop propagation and immediate propagation once claimed.
      stopImmediateProp.call(this);
      return res;
    }
    waitUntil(promise) {
      const st = wmGet.call(states, this);
      if (!st) throw new IntrinsicTypeError('Illegal invocation');
      return arguments.length === 0 ? waitUntil(st) : waitUntil(st, promise);
    }
    passThroughOnException() {
      const st = wmGet.call(states, this);
      if (!st) throw new IntrinsicTypeError('Illegal invocation');
      return passThrough(st);
    }
  }

  function isCaptureOption(options) {
    if (options !== null && (typeof options === 'object' || typeof options === 'function')) {
      return !!options.capture;
    }
    return !!options;
  }

  const globalProto = IntrinsicObjectGetPrototypeOf(globalThis);
  const hostTarget = globalProto || globalThis;
  IntrinsicObjectDefineProperty(hostTarget, 'addEventListener', {
    value: function addEventListener(type, listener, options) {
      const target = this === undefined || this === null ? globalThis : this;
      const res = IntrinsicReflectApply(addListener, target, arguments);
      if (
        target === globalThis &&
        IntrinsicString(type) === 'fetch' &&
        listener !== null &&
        listener !== undefined &&
        (typeof listener === 'function' || typeof listener === 'object')
      ) {
        setAdd.call(isCaptureOption(options) ? fetchCapture : fetchBubble, listener);
      }
      return res;
    },
    writable: true,
    configurable: true,
    enumerable: true,
  });
  IntrinsicObjectDefineProperty(hostTarget, 'removeEventListener', {
    value: function removeEventListener(type, listener, options) {
      const target = this === undefined || this === null ? globalThis : this;
      const res = IntrinsicReflectApply(removeListener, target, arguments);
      if (
        target === globalThis &&
        IntrinsicString(type) === 'fetch' &&
        listener !== null &&
        listener !== undefined
      ) {
        setDelete.call(isCaptureOption(options) ? fetchCapture : fetchBubble, listener);
      }
      return res;
    },
    writable: true,
    configurable: true,
    enumerable: true,
  });

  IntrinsicObjectDefineProperty(globalThis, 'FetchEvent', {
    value: FetchEvent,
    writable: true,
    configurable: true,
    enumerable: false,
  });

  return {
    hasFetchListeners() {
      return fetchCapture.size > 0 || fetchBubble.size > 0;
    },
    dispatchFetch(nativeState) {
      const ev = new FetchEvent('fetch', internalToken, nativeState);
      IntrinsicReflectApply(dispatchEventFn, globalThis, [ev]);
    },
  };
})
)JS";

    JSValue init_fn =
        JS_Eval(ctx, kInitSwJs, sizeof(kInitSwJs) - 1, "<workerlet:sw-init>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(init_fn)) {
        *error = "failed to compile service_worker_syntax initializer";
        return false;
    }
    JSValue dispatch_trusted = JS_UNDEFINED;
    if (worker_ && worker_->tjs_runtime()) {
        JSValue core = TJS_GetInternalCore(worker_->tjs_runtime());
        dispatch_trusted = JS_GetPropertyStr(ctx, core, "dispatchTrustedEvent");
        if (JS_IsException(dispatch_trusted)) {
            JS_FreeValue(ctx, JS_GetException(ctx));
            dispatch_trusted = JS_UNDEFINED;
        }
    }
    JSValue native_args[6] = {
        JS_NewCFunction(ctx, js_fetch_event_create_user_state, "createUserState", 1),
        JS_NewCFunction(ctx, js_fetch_event_get_request, "getRequest", 1),
        JS_NewCFunction(ctx, js_fetch_event_respond_with, "respondWith", 2),
        JS_NewCFunction(ctx, js_fetch_event_wait_until, "waitUntil", 2),
        JS_NewCFunction(ctx, js_fetch_event_pass_through, "passThrough", 1),
        dispatch_trusted,
    };
    JSValue sw_api = JS_Call(ctx, init_fn, JS_UNDEFINED, 6, native_args);
    JS_FreeValue(ctx, init_fn);
    for (int i = 0; i < 6; ++i) {
        JS_FreeValue(ctx, native_args[i]);
    }
    if (JS_IsException(sw_api)) {
        *error = "failed to initialize service_worker_syntax runtime";
        return false;
    }
    sw_has_listeners_fn_ = JS_GetPropertyStr(ctx, sw_api, "hasFetchListeners");
    sw_dispatch_fn_ = JS_GetPropertyStr(ctx, sw_api, "dispatchFetch");
    JS_FreeValue(ctx, sw_api);
    if (!JS_IsFunction(ctx, sw_has_listeners_fn_) || !JS_IsFunction(ctx, sw_dispatch_fn_)) {
        *error = "service_worker_syntax initializer returned invalid hooks";
        return false;
    }

    auto* holder = new (std::nothrow) CompatHolder(holder_anchor_);
    if (!holder) {
        *error = "out of memory allocating sw holder";
        return false;
    }
    JSValue holder_val = JS_NewObjectClass(ctx, g_compat_holder_class_id);
    if (JS_IsException(holder_val)) {
        delete holder;
        *error = "failed to allocate sw holder object";
        return false;
    }
    JS_SetOpaque(holder_val, holder);
    sw_fetch_adapter_ = JS_NewCFunctionData(ctx, js_sw_fetch_adapter, 1, 0, 1, &holder_val);
    JS_FreeValue(ctx, holder_val);

    JSValue global = JS_GetGlobalObject(ctx);
    // Mount declared Trusted Binding facades as non-enumerable, read-only,
    // non-configurable globals (never mount env vars on globalThis!).
    if (!worker_->mount_service_worker_global_bindings(ctx, global, error)) {
        JS_FreeValue(ctx, global);
        return false;
    }
    JS_FreeValue(ctx, global);
    return !JS_IsException(sw_fetch_adapter_);
}

bool WorkerNodeCompatState::has_fetch_listeners() const {
    if (!ctx_ || !JS_IsFunction(ctx_, sw_has_listeners_fn_))
        return false;
    JSValue r = JS_Call(ctx_, sw_has_listeners_fn_, JS_UNDEFINED, 0, nullptr);
    if (JS_IsException(r)) {
        JS_FreeValue(ctx_, JS_GetException(ctx_));
        return false;
    }
    const bool has = JS_ToBool(ctx_, r) > 0;
    JS_FreeValue(ctx_, r);
    return has;
}

JSValue WorkerNodeCompatState::get_service_worker_fetch_adapter(JSContext* ctx) {
    return JS_DupValue(ctx, sw_fetch_adapter_);
}

JSValue WorkerNodeCompatState::dispatch_service_worker_fetch(JSContext* ctx, JSValueConst request,
                                                             JSValueConst existing_exec_ctx) {
    RequestToken* tok = worker_->active_token();
    if (!tok) {
        return throw_dom_invalid_state(ctx, "No active request for FetchEvent dispatch");
    }
    JSValue exec_ctx = JS_UNDEFINED;
    if (worker_->is_execution_context(existing_exec_ctx)) {
        exec_ctx = JS_DupValue(ctx, existing_exec_ctx);
    } else {
        exec_ctx = worker_->create_execution_context_for_sw(tok->request_id, tok->generation);
        if (JS_IsException(exec_ctx)) {
            return JS_EXCEPTION;
        }
    }
    JSValue state_obj = JS_NewObjectClass(ctx, g_fetch_event_class_id);
    if (JS_IsException(state_obj)) {
        JS_FreeValue(ctx, exec_ctx);
        return JS_EXCEPTION;
    }

    auto* fe = new (std::nothrow) FetchEventData();
    if (!fe) {
        JS_FreeValue(ctx, exec_ctx);
        JS_FreeValue(ctx, state_obj);
        return JS_ThrowOutOfMemory(ctx);
    }
    fe->worker = worker_;
    fe->request_id = tok->request_id;
    fe->owner_generation = tok->generation;
    fe->host_dispatched = true;
    fe->dispatching = true;
    fe->respond_with_entered = false;
    fe->request = JS_DupValue(ctx, request);
    fe->exec_ctx = exec_ctx;
    JS_SetOpaque(state_obj, fe);

    JSValue dispatch_res = JS_Call(ctx, sw_dispatch_fn_, JS_UNDEFINED, 1, &state_obj);
    // End of synchronous dispatch window (V070-DELTA-P2-2).
    fe->dispatching = false;
    if (JS_IsException(dispatch_res)) {
        JS_FreeValue(ctx, state_obj);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, dispatch_res);

    if (!fe->respond_with_entered) {
        JS_FreeValue(ctx, state_obj);
        return JS_ThrowTypeError(ctx, "FetchEvent listener did not call event.respondWith()");
    }
    JSValue resp = JS_DupValue(ctx, fe->response_promise);
    JS_FreeValue(ctx, state_obj);
    return resp;
}

} // namespace worker
} // namespace workerlet
