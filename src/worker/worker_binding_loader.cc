#include "worker/worker_runtime_internal.h"

namespace workerlet {
namespace worker {

void WorkerRuntime::free_binding_js_bridge(JSContext* ctx, BindingJsBridge* bridge) {
    if (ctx == NULL || bridge == NULL) {
        return;
    }
    JSValue* fields[] = {
        &bridge->is_readable_stream,
        &bridge->is_writable_stream,
        &bridge->check_readable_transferable,
        &bridge->check_writable_transferable,
        &bridge->extract_bytes,
        &bridge->attach_readable_source,
        &bridge->create_readable_proxy,
        &bridge->attach_writable_source,
        &bridge->create_writable_proxy,
        &bridge->is_request,
        &bridge->is_response,
        &bridge->inspect_request,
        &bridge->create_proxy_request,
        &bridge->inspect_response,
        &bridge->create_proxy_response,
        &bridge->prepare_http_body_consume_plan,
        &bridge->apply_http_body_consume_plan,
        &bridge->create_proxy_abort_controller,
        &bridge->rpc_target_ctor,
        &bridge->is_rpc_target,
        &bridge->get_rpc_target_lease_ms,
        &bridge->dispose_rpc_target,
        &bridge->dispose_late_value,
    };
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        JS_FreeValue(ctx, *fields[i]);
        *fields[i] = JS_UNDEFINED;
    }
}

WorkerRuntime* WorkerRuntime::binding_worker_from_context(JSContext* ctx) {
    TJSRuntime* runtime = TJS_GetRuntime(ctx);
    return runtime != NULL ? static_cast<WorkerRuntime*>(TJS_GetBootstrapOpaque(runtime)) : NULL;
}

std::string WorkerRuntime::json_escape_fragment(const std::string& value) {
    return workerlet::json_escape(value);
}

bool WorkerRuntime::decode_hex4(const char* p, uint16_t* out) {
    uint16_t v = 0;
    for (int i = 0; i < 4; ++i) {
        const char c = p[i];
        int d = -1;
        if (c >= '0' && c <= '9')
            d = c - '0';
        else if (c >= 'a' && c <= 'f')
            d = 10 + (c - 'a');
        else if (c >= 'A' && c <= 'F')
            d = 10 + (c - 'A');
        else
            return false;
        v = static_cast<uint16_t>((v << 4) | static_cast<uint16_t>(d));
    }
    *out = v;
    return true;
}

// JS_JSONStringify preserves JS unpaired UTF-16 surrogates (either as raw
// 3-byte WTF-8 sequences or \ud800..\udfff escapes); normalize any unpaired
// surrogate to U+FFFD so emitted log JSON is strictly valid UTF-8.
void WorkerRuntime::sanitize_json_lone_surrogates(std::string* json) {
    if (!json || json->empty()) {
        return;
    }
    std::string out;
    out.reserve(json->size());
    const size_t n = json->size();
    for (size_t i = 0; i < n;) {
        const unsigned char b0 = static_cast<unsigned char>((*json)[i]);
        if (b0 == '\\' && i + 1 < n) {
            if ((*json)[i + 1] == 'u' && i + 6 <= n) {
                uint16_t cp = 0;
                if (decode_hex4(&(*json)[i + 2], &cp) && cp >= 0xD800u && cp <= 0xDFFFu) {
                    if (cp <= 0xDBFFu && i + 12 <= n && (*json)[i + 6] == '\\' &&
                        (*json)[i + 7] == 'u') {
                        uint16_t low = 0;
                        if (decode_hex4(&(*json)[i + 8], &low) && low >= 0xDC00u &&
                            low <= 0xDFFFu) {
                            out.append(*json, i, 12);
                            i += 12;
                            continue;
                        }
                    }
                    out += "\\ufffd";
                    i += 6;
                    continue;
                }
            }
            out.append(*json, i, 2);
            i += 2;
            continue;
        }
        if (b0 == 0xEDu && i + 2 < n) {
            const unsigned char b1 = static_cast<unsigned char>((*json)[i + 1]);
            const unsigned char b2 = static_cast<unsigned char>((*json)[i + 2]);
            if (b1 >= 0xA0u && b1 <= 0xBFu && (b2 & 0xC0u) == 0x80u) {
                out += "\xEF\xBF\xBD";
                i += 3;
                continue;
            }
        }
        out.push_back((*json)[i]);
        ++i;
    }
    if (out != *json) {
        json->swap(out);
    }
}

bool WorkerRuntime::replace_all(std::string* text, const std::string& needle,
                                const char* replacement) {
    if (needle.empty()) {
        return false;
    }
    bool modified = false;
    size_t offset = 0;
    const size_t replacement_size = std::strlen(replacement);
    while ((offset = text->find(needle, offset)) != std::string::npos) {
        text->replace(offset, needle.size(), replacement);
        offset += replacement_size;
        modified = true;
    }
    return modified;
}

void WorkerRuntime::redact_binding_log(const std::string& binding_id, std::string* text) const {
    const std::map<std::string, std::vector<std::string>>::const_iterator found =
        binding_log_secret_values_.find(binding_id);
    if (found == binding_log_secret_values_.end()) {
        return;
    }
    for (const std::string& secret : found->second) {
        replace_all(text, secret, "[REDACTED]");
        const std::string escaped = json_escape_fragment(secret);
        if (escaped != secret) {
            replace_all(text, escaped, "[REDACTED]");
        }
    }
}

bool WorkerRuntime::redact_binding_log_fields(const std::string& binding_id,
                                              std::string* text) const {
    const std::map<std::string, std::vector<std::string>>::const_iterator found =
        binding_log_secret_values_.find(binding_id);
    if (found == binding_log_secret_values_.end()) {
        return false;
    }
    // `text` is JSON. Replacing a raw secret such as `"` or `{` could
    // rewrite JSON syntax rather than a string value. Match the JSON
    // representation instead, then re-parse only when a replacement occurred.
    // If an unescaped punctuation-only secret is ambiguous with JSON
    // syntax, the parse fails and the log call emits nothing: fail
    // closed rather than forwarding either a secret or malformed JSON.
    bool modified = false;
    for (const std::string& secret : found->second) {
        if (replace_all(text, json_escape_fragment(secret), "[REDACTED]")) {
            modified = true;
        }
    }
    return modified;
}

JSValue WorkerRuntime::binding_log_fn(JSContext* ctx, JSValue this_val, int argc, JSValue* argv,
                                      int magic, JSValue* func_data) {
    (void)this_val;
    static const char* const levels[] = {"debug", "info", "warn", "error"};
    const char* level = levels[magic & 3];
    std::string message;
    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        size_t length = 0;
        const char* text = JS_ToCStringLen(ctx, &length, argv[0]);
        if (text == NULL) {
            return JS_EXCEPTION;
        }
        message.assign(text, length);
        JS_FreeCString(ctx, text);
    }
    std::string fields = "{}";
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        const bool is_array = JS_IsArray(argv[1]);
        if (!JS_IsObject(argv[1]) || JS_IsNull(argv[1]) || is_array || JS_IsProxy(argv[1])) {
            return JS_ThrowTypeError(ctx, "binding log fields must be a non-Proxy object");
        }
        JSValue encoded = JS_JSONStringify(ctx, argv[1], JS_UNDEFINED, JS_UNDEFINED);
        if (JS_IsException(encoded)) {
            return encoded;
        }
        if (JS_IsUndefined(encoded)) {
            JS_FreeValue(ctx, encoded);
            return JS_ThrowTypeError(ctx, "binding log fields must serialize to an object");
        }
        size_t length = 0;
        const char* text = JS_ToCStringLen(ctx, &length, encoded);
        if (text == NULL) {
            JS_FreeValue(ctx, encoded);
            return JS_EXCEPTION;
        }
        fields.assign(text, length);
        JS_FreeCString(ctx, text);
        JS_FreeValue(ctx, encoded);
        sanitize_json_lone_surrogates(&fields);
    }
    if (message.size() > kStdioMessageLimit || fields.size() > kStdioMessageLimit) {
        return JS_ThrowRangeError(ctx, "binding log message or fields exceeds 16384 bytes");
    }
    WorkerRuntime* self = binding_worker_from_context(ctx);
    if (!self) {
        return JS_ThrowInternalError(ctx, "binding log runtime owner is unavailable");
    }
    size_t binding_id_size = 0;
    const char* binding_id_text = JS_ToCStringLen(ctx, &binding_id_size, func_data[0]);
    if (binding_id_text == NULL) {
        return JS_EXCEPTION;
    }
    const std::string binding_id(binding_id_text, binding_id_size);
    JS_FreeCString(ctx, binding_id_text);
    // The log object belongs to exactly one Binding. A call from another
    // Binding is rejected. During factory warm-up there is no dispatch
    // window; the loading identity is the authoritative owner there.
    const std::string& authoritative_binding =
        !self->current_binding_id_.empty() ? self->current_binding_id_ : self->loading_binding_id_;
    if (authoritative_binding != binding_id) {
        return JS_ThrowTypeError(ctx, "binding log object cannot be called from another binding");
    }
    self->redact_binding_log(binding_id, &message);
    const bool fields_modified = self->redact_binding_log_fields(binding_id, &fields);
    if (message.size() > kStdioMessageLimit || fields.size() > kStdioMessageLimit) {
        return JS_ThrowRangeError(ctx, "redacted binding log exceeds 16384 bytes");
    }
    if (fields_modified) {
        JSValue validated_fields =
            JS_ParseJSON(ctx, fields.data(), fields.size(), "<binding-log-fields>");
        if (JS_IsException(validated_fields)) {
            return validated_fields;
        }
        const bool fields_is_array = JS_IsArray(validated_fields);
        const bool fields_is_object =
            JS_IsObject(validated_fields) && !JS_IsNull(validated_fields) && !fields_is_array;
        JS_FreeValue(ctx, validated_fields);
        if (!fields_is_object) {
            return JS_ThrowTypeError(ctx, "binding log fields must serialize to an object");
        }
    } else if (fields.empty() || fields.front() != '{') {
        // Unmodified JS_JSONStringify output is already valid JSON; only a
        // root JSON object begins with '{' (rejecting Date/toJSON() primitives
        // and arrays in O(1) without a redundant JS_ParseJSON round-trip).
        return JS_ThrowTypeError(ctx, "binding log fields must serialize to an object");
    }
    workerlet::protocol::Frame frame;
    frame.type = workerlet::protocol::kLog;
    frame.flags = workerlet::protocol::kFlagBindingLog;
    frame.request_id = self->current_binding_request_id_;
    append_string16(&frame.payload, reinterpret_cast<const uint8_t*>(binding_id.data()),
                    binding_id.size());
    append_string16(&frame.payload, reinterpret_cast<const uint8_t*>(level), std::strlen(level));
    append_string32(&frame.payload, reinterpret_cast<const uint8_t*>(message.data()),
                    message.size());
    append_string32(&frame.payload, reinterpret_cast<const uint8_t*>(fields.data()), fields.size());
    if (!self->queue_output(frame)) {
        return JS_ThrowInternalError(ctx, "binding log output queue is full");
    }
    return JS_UNDEFINED;
}

JSValue WorkerRuntime::build_binding_log_object(JSContext* ctx, const std::string& binding_id) {
    JSValue log = JS_NewObjectProto(ctx, JS_NULL);
    if (JS_IsException(log)) {
        return log;
    }
    static const char* const names[] = {"debug", "info", "warn", "error"};
    for (int index = 0; index < 4; ++index) {
        JSValue data[1] = {JS_NewStringLen(ctx, binding_id.data(), binding_id.size())};
        if (JS_IsException(data[0])) {
            JS_FreeValue(ctx, log);
            return JS_EXCEPTION;
        }
        JSValue function =
            JS_NewCFunctionData2(ctx, binding_log_fn, names[index], 1, index, 1, data);
        JS_FreeValue(ctx, data[0]);
        if (JS_IsException(function)) {
            JS_FreeValue(ctx, log);
            return JS_EXCEPTION;
        }
        if (JS_SetPropertyStr(ctx, log, names[index], function) < 0) {
            JS_FreeValue(ctx, log);
            return JS_EXCEPTION;
        }
    }
    if (JS_FreezeObject(ctx, log) < 0) {
        JS_FreeValue(ctx, log);
        return JS_EXCEPTION;
    }
    return log;
}

JSValue WorkerRuntime::binding_on_shutdown_fn(JSContext* ctx, JSValue this_val, int argc,
                                              JSValue* argv, int magic, JSValue* func_data) {
    (void)this_val;
    (void)magic;
    WorkerRuntime* self = binding_worker_from_context(ctx);
    if (!self) {
        return JS_ThrowInternalError(ctx, "binding onShutdown runtime owner is unavailable");
    }
    size_t binding_id_size = 0;
    const char* binding_id_text = JS_ToCStringLen(ctx, &binding_id_size, func_data[0]);
    if (binding_id_text == NULL) {
        return JS_EXCEPTION;
    }
    const std::string binding_id(binding_id_text, binding_id_size);
    JS_FreeCString(ctx, binding_id_text);
    const std::string& authoritative_binding =
        !self->current_binding_id_.empty() ? self->current_binding_id_ : self->loading_binding_id_;
    BindingRuntimeMethodTable* table = NULL;
    if (self->loading_binding_table_ != NULL && self->loading_binding_id_ == binding_id) {
        table = self->loading_binding_table_;
    } else {
        std::map<std::string, size_t>::const_iterator found =
            self->binding_table_index_.find(binding_id);
        if (found != self->binding_table_index_.end() &&
            found->second < self->binding_tables_.size()) {
            table = &self->binding_tables_[found->second];
        }
    }
    return workerlet::register_binding_shutdown_callback(
        ctx, authoritative_binding, binding_id,
        self->shutting_down_ || self->binding_shutdown_in_progress_ || self->destroying_runtimes_ ||
            self->poisoned_,
        table && table->ctx == ctx ? &table->shutdown_callbacks : nullptr,
        argc > 0 ? argv[0] : JS_UNDEFINED);
}

JSValue WorkerRuntime::build_binding_on_shutdown_fn(JSContext* ctx, const std::string& binding_id) {
    JSValue data[1] = {JS_NewStringLen(ctx, binding_id.data(), binding_id.size())};
    if (JS_IsException(data[0])) {
        return JS_EXCEPTION;
    }
    JSValue function =
        JS_NewCFunctionData2(ctx, binding_on_shutdown_fn, "onShutdown", 1, 0, 1, data);
    JS_FreeValue(ctx, data[0]);
    return function;
}

// Prepares JS_ParseJSON-derived config values: plain objects receive null
// prototypes recursively and all objects/arrays are frozen. Callers only pass
// freshly parsed JSON trees (no cycles, proxies, symbols, or accessors).
bool WorkerRuntime::prepare_binding_init_value(JSContext* ctx, JSValueConst value, size_t depth,
                                               std::string* reason) {
    if (!JS_IsObject(value)) {
        return true;
    }
    if (depth > 64) {
        *reason = "factory input exceeds the nesting limit";
        return false;
    }
    JSPropertyEnum* tab = NULL;
    uint32_t count = 0;
    if (JS_GetOwnPropertyNames(ctx, &tab, &count, value, JS_GPN_STRING_MASK | JS_GPN_SET_ENUM) <
        0) {
        *reason = "factory input property enumeration failed";
        return false;
    }
    for (uint32_t index = 0; index < count; ++index) {
        JSValue child = JS_GetProperty(ctx, value, tab[index].atom);
        if (JS_IsException(child)) {
            JS_FreePropertyEnum(ctx, tab, count);
            *reason = "factory input property is unreadable";
            return false;
        }
        const bool child_ok = prepare_binding_init_value(ctx, child, depth + 1, reason);
        JS_FreeValue(ctx, child);
        if (!child_ok) {
            JS_FreePropertyEnum(ctx, tab, count);
            return false;
        }
    }
    JS_FreePropertyEnum(ctx, tab, count);
    if (!JS_IsArray(value) && JS_SetPrototype(ctx, value, JS_NULL) < 0) {
        *reason = "factory input prototype could not be removed";
        return false;
    }
    if (JS_FreezeObject(ctx, value) < 0) {
        *reason = "factory input could not be frozen";
        return false;
    }
    return true;
}

std::string WorkerRuntime::js_error_text(JSContext* ctx) {
    JSValue exception = JS_GetException(ctx);
    const char* text = JS_ToCString(ctx, exception);
    std::string result = text ? text : "<unprintable>";
    if (text != NULL) {
        JS_FreeCString(ctx, text);
    }
    JS_FreeValue(ctx, exception);
    return result;
}

// Loads one binding package into the Binding Runtime: evaluate the
// module, call the synchronous factory with (config, secrets, log),
// and freeze the returned method table. Any violation fails the
// worker startup (generation warmup failure, §2.4).
bool WorkerRuntime::load_binding_package(const workerlet::WorkerBindingDescriptor& descriptor,
                                         BindingRuntimeMethodTable* table, std::string* error) {
    JSContext* ctx = table->ctx;
    StartupGCWindow gc_window(ctx);
    const std::string module_name = "workerlet:binding/" + descriptor.name;
    // Mirror the production bundle sequence: compile only, resolve the
    // module graph, evaluate, drain the job queue, then read the
    // exports from the namespace. The lexer contract is the same as
    // load_application: end-of-input lookahead expects a readable NUL
    // sentinel, so compile from a NUL-terminated copy.
    const std::string source_nul(reinterpret_cast<const char*>(descriptor.source.data()),
                                 descriptor.source.size());
    JSValue module = JS_Eval(ctx, source_nul.c_str(), source_nul.size(), module_name.c_str(),
                             JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(module)) {
        *error = "binding '" + descriptor.name + "' module compile failed: " + js_error_text(ctx);
        JS_FreeValue(ctx, module);
        return false;
    }
    if (JS_ResolveModule(ctx, module) < 0) {
        *error =
            "binding '" + descriptor.name + "' module resolution failed: " + js_error_text(ctx);
        JS_FreeValue(ctx, module);
        return false;
    }
    TopLevelEvalFlagGuard top_level_guard(&in_user_top_level_eval_);

    JSModuleDef* definition = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(module));
    JSValue evaluation = JS_EvalFunction(ctx, JS_DupValue(ctx, module));
    if (JS_IsException(evaluation)) {
        JS_FreeValue(ctx, module);
        *error =
            "binding '" + descriptor.name + "' module evaluation failed: " + js_error_text(ctx);
        return false;
    }
    tjs__execute_jobs(ctx);
    if (JS_PromiseState(ctx, evaluation) == JS_PROMISE_REJECTED) {
        JSValue reason = JS_PromiseResult(ctx, evaluation);
        *error = "binding '" + descriptor.name +
                 "' module evaluation rejected: " + to_string(ctx, reason);
        JS_FreeValue(ctx, reason);
        JS_FreeValue(ctx, evaluation);
        JS_FreeValue(ctx, module);
        return false;
    }
    if (JS_PromiseState(ctx, evaluation) == JS_PROMISE_PENDING) {
        *error =
            "binding '" + descriptor.name + "' top-level await must settle without external I/O";
        JS_FreeValue(ctx, evaluation);
        JS_FreeValue(ctx, module);
        return false;
    }
    JS_FreeValue(ctx, evaluation);
    JSValue module_namespace = JS_GetModuleNamespace(ctx, definition);
    JS_FreeValue(ctx, module);
    if (JS_IsException(module_namespace)) {
        *error =
            "binding '" + descriptor.name + "' namespace resolution failed: " + js_error_text(ctx);
        JS_FreeValue(ctx, module_namespace);
        return false;
    }
    JSValue factory = JS_GetPropertyStr(ctx, module_namespace, "default");
    JS_FreeValue(ctx, module_namespace);
    if (!JS_IsFunction(ctx, factory)) {
        JS_FreeValue(ctx, factory);
        *error = "binding '" + descriptor.name + "' default export is not a synchronous factory";
        return false;
    }
    JSValue config = JS_ParseJSON(ctx, descriptor.config_json.data(), descriptor.config_json.size(),
                                  "binding-config");
    if (JS_IsException(config)) {
        *error =
            "binding '" + descriptor.name + "' config is not valid JSON: " + js_error_text(ctx);
        JS_FreeValue(ctx, config);
        JS_FreeValue(ctx, factory);
        return false;
    }
    if (!JS_IsObject(config) || JS_IsArray(config)) {
        *error = "binding '" + descriptor.name + "' config must be a JSON object";
        JS_FreeValue(ctx, config);
        JS_FreeValue(ctx, factory);
        return false;
    }
    JSValue secrets = JS_NewObjectProto(ctx, JS_NULL);
    if (JS_IsException(secrets)) {
        *error = "binding '" + descriptor.name + "' secrets object allocation failed";
        JS_FreeValue(ctx, secrets);
        JS_FreeValue(ctx, config);
        JS_FreeValue(ctx, factory);
        return false;
    }
    for (size_t index = 0; index < descriptor.secrets.size(); ++index) {
        JSValue secret_value = JS_NewStringLen(
            ctx, reinterpret_cast<const char*>(descriptor.secrets[index].value.data()),
            descriptor.secrets[index].value.size());
        if (JS_IsException(secret_value) ||
            JS_SetPropertyStr(ctx, secrets, descriptor.secrets[index].key.c_str(), secret_value) <
                0) {
            *error = "binding '" + descriptor.name +
                     "' secrets object construction failed: " + js_error_text(ctx);
            JS_FreeValue(ctx, secrets);
            JS_FreeValue(ctx, config);
            JS_FreeValue(ctx, factory);
            return false;
        }
    }
    std::vector<std::string>& log_secrets = binding_log_secret_values_[descriptor.name];
    log_secrets.clear();
    for (size_t index = 0; index < descriptor.secrets.size(); ++index) {
        const std::vector<uint8_t>& bytes = descriptor.secrets[index].value;
        if (!bytes.empty()) {
            log_secrets.push_back(
                std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
        }
    }
    std::sort(log_secrets.begin(), log_secrets.end(),
              [](const std::string& left, const std::string& right) {
                  if (left.size() != right.size()) {
                      return left.size() > right.size();
                  }
                  return left < right;
              });
    log_secrets.erase(std::unique(log_secrets.begin(), log_secrets.end()), log_secrets.end());
    // §2.4: every plain object in config is null-prototype and frozen; secrets
    // was constructed directly above with JS_NULL prototype and string values.
    std::string preparation_error;
    if (!prepare_binding_init_value(ctx, config, 1, &preparation_error) ||
        JS_FreezeObject(ctx, secrets) < 0) {
        if (preparation_error.empty()) {
            preparation_error = "factory input could not be frozen";
        }
        if (JS_HasException(ctx)) {
            preparation_error += ": " + js_error_text(ctx);
        }
        *error = "binding '" + descriptor.name + "' invalid factory input: " + preparation_error;
        JS_FreeValue(ctx, secrets);
        JS_FreeValue(ctx, config);
        JS_FreeValue(ctx, factory);
        return false;
    }
    JSValue log = build_binding_log_object(ctx, descriptor.name);
    if (JS_IsException(log)) {
        *error = "binding '" + descriptor.name +
                 "' log object construction failed: " + js_error_text(ctx);
        JS_FreeValue(ctx, log);
        JS_FreeValue(ctx, secrets);
        JS_FreeValue(ctx, config);
        JS_FreeValue(ctx, factory);
        return false;
    }
    JSValue on_shutdown = build_binding_on_shutdown_fn(ctx, descriptor.name);
    if (JS_IsException(on_shutdown)) {
        *error = "binding '" + descriptor.name +
                 "' onShutdown construction failed: " + js_error_text(ctx);
        JS_FreeValue(ctx, on_shutdown);
        JS_FreeValue(ctx, log);
        JS_FreeValue(ctx, secrets);
        JS_FreeValue(ctx, config);
        JS_FreeValue(ctx, factory);
        return false;
    }
    // §2.4: the factory runs outside any binding context — factory
    // initialization is pure JavaScript, so every native gate fails
    // closed during it.
    current_binding_id_.clear();
    current_binding_request_id_ = 0;
    // §2.4: the factory receives one frozen object argument
    // { config, secrets, log, onShutdown }. Duplicates are transferred
    // into `init`; the local references are released immediately after
    // freezing it.
    JSValue init = JS_NewObjectProto(ctx, JS_NULL);
    if (JS_IsException(init) ||
        JS_SetPropertyStr(ctx, init, "config", JS_DupValue(ctx, config)) < 0 ||
        JS_SetPropertyStr(ctx, init, "secrets", JS_DupValue(ctx, secrets)) < 0 ||
        JS_SetPropertyStr(ctx, init, "log", JS_DupValue(ctx, log)) < 0 ||
        JS_SetPropertyStr(ctx, init, "onShutdown", JS_DupValue(ctx, on_shutdown)) < 0 ||
        JS_FreezeObject(ctx, init) < 0) {
        *error = "binding '" + descriptor.name +
                 "' init object construction failed: " + js_error_text(ctx);
        JS_FreeValue(ctx, init);
        JS_FreeValue(ctx, on_shutdown);
        JS_FreeValue(ctx, log);
        JS_FreeValue(ctx, secrets);
        JS_FreeValue(ctx, config);
        JS_FreeValue(ctx, factory);
        return false;
    }
    JS_FreeValue(ctx, on_shutdown);
    JS_FreeValue(ctx, log);
    JS_FreeValue(ctx, secrets);
    JS_FreeValue(ctx, config);
    JSValue args[1] = {init};
    JSValue result = JS_Call(ctx, factory, JS_UNDEFINED, 1, args);
    JS_FreeValue(ctx, init);
    JS_FreeValue(ctx, factory);
    if (JS_IsException(result)) {
        *error = "binding '" + descriptor.name + "' factory threw: " + js_error_text(ctx);
        JS_FreeValue(ctx, result);
        return false;
    }
    if (!JS_IsObject(result)) {
        JS_FreeValue(ctx, result);
        *error = "binding '" + descriptor.name + "' factory must return an object";
        return false;
    }
    // A Proxy can execute arbitrary ownKeys/getOwnPropertyDescriptor
    // traps during discovery. Reject it before making any reflective
    // call, so even a hostile trap is never invoked.
    if (JS_IsProxy(result)) {
        JS_FreeValue(ctx, result);
        *error = "binding '" + descriptor.name + "' factory returned a Proxy method table";
        return false;
    }

    JSPropertyEnum* tab = NULL;
    uint32_t count = 0;
    if (JS_GetOwnPropertyNames(ctx, &tab, &count, result,
                               JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK | JS_GPN_SET_ENUM) < 0) {
        JS_FreeValue(ctx, result);
        *error = "binding '" + descriptor.name + "' method enumeration failed";
        return false;
    }
    std::vector<std::string> method_names;
    for (uint32_t index = 0; index < count; ++index) {
        JSValue atom_value = JS_AtomToValue(ctx, tab[index].atom);
        const bool is_symbol = JS_IsSymbol(atom_value);
        JS_FreeValue(ctx, atom_value);
        if (is_symbol) {
            JS_FreePropertyEnum(ctx, tab, count);
            JS_FreeValue(ctx, result);
            *error = "binding '" + descriptor.name + "' method table contains a symbol property";
            return false;
        }
        const char* name = JS_AtomToCString(ctx, tab[index].atom);
        if (name == NULL) {
            JS_FreePropertyEnum(ctx, tab, count);
            JS_FreeValue(ctx, result);
            *error = "binding '" + descriptor.name + "' method name is not printable";
            return false;
        }
        const std::string method_name(name);
        JS_FreeCString(ctx, name);
        JSPropertyDescriptor member_descriptor;
        if (JS_GetOwnProperty(ctx, &member_descriptor, result, tab[index].atom) != 1) {
            JS_FreePropertyEnum(ctx, tab, count);
            JS_FreeValue(ctx, result);
            *error = "binding '" + descriptor.name + "' method property is unreadable";
            return false;
        }
        const bool is_accessor =
            !JS_IsUndefined(member_descriptor.getter) || !JS_IsUndefined(member_descriptor.setter);
        const bool is_function = JS_IsFunction(ctx, member_descriptor.value);
        JS_FreeValue(ctx, member_descriptor.getter);
        JS_FreeValue(ctx, member_descriptor.setter);
        JS_FreeValue(ctx, member_descriptor.value);
        if (is_accessor) {
            JS_FreePropertyEnum(ctx, tab, count);
            JS_FreeValue(ctx, result);
            *error = "binding '" + descriptor.name +
                     "' method table contains an accessor: " + method_name;
            return false;
        }
        if (!tab[index].is_enumerable) {
            continue;
        }
        if (!workerlet::valid_binding_method_name(method_name)) {
            JS_FreePropertyEnum(ctx, tab, count);
            JS_FreeValue(ctx, result);
            *error =
                "binding '" + descriptor.name + "' exposes an invalid method name: " + method_name;
            return false;
        }
        if (!is_function) {
            JS_FreePropertyEnum(ctx, tab, count);
            JS_FreeValue(ctx, result);
            *error = "binding '" + descriptor.name + "' method is not a function: " + method_name;
            return false;
        }
        // Method identifiers cross the Runtime boundary only as owned
        // bytes. QuickJS atoms belong to one JSRuntime; retaining a
        // Binding atom and decoding it in the User Runtime can address
        // an unrelated or invalid atom slot.
        method_names.push_back(method_name);
    }
    JS_FreePropertyEnum(ctx, tab, count);
    if (method_names.empty() || method_names.size() > 128) {
        JS_FreeValue(ctx, result);
        *error = "binding '" + descriptor.name + "' must expose between 1 and 128 methods";
        return false;
    }
    // Freeze before any queued Promise job can run. Dispatch resolves
    // methods from this exact object, so a package cannot change the
    // audited surface after factory return.
    if (JS_FreezeObject(ctx, result) < 0) {
        *error = "binding '" + descriptor.name +
                 "' method table could not be frozen: " + js_error_text(ctx);
        JS_FreeValue(ctx, result);
        return false;
    }
    table->id = descriptor.name;
    table->policy = binding_policies_.policy(descriptor.name);
    table->factory_object = JS_DupValue(ctx, result);
    table->method_names = std::move(method_names);
    JS_FreeValue(ctx, result);
    return true;
}

bool WorkerRuntime::init_binding_runtimes(std::string* error) {
    if (bindings_.empty()) {
        // §7.2: zero bindings keep the exact single-runtime path.
        return true;
    }
    const uint64_t heap_limit = workerlet::binding_heap_limit(config_, bindings_.size());
    if (heap_limit < 2 * 1024 * 1024) {
        *error = "insufficient worker memory for Binding heaps (minimum 2 MiB per Binding)";
        return false;
    }
    if (diag_enabled_) {
        std::fprintf(stderr, "BINDING_HEAP_DIAG count=%zu limit_bytes=%llu\n", bindings_.size(),
                     static_cast<unsigned long long>(heap_limit));
    }
    if (!workerlet::capture_binding_rpc_intrinsics(ctx_, &user_binding_intrinsics_)) {
        *error = "user runtime RPC intrinsics are unavailable";
        return false;
    }
    // M4D: register the User-side native RpcTarget stub class once per
    // worker runtime (never registered on zero-Binding workers).
    if (binding_handle_stub_class_id_ == 0) {
        JSRuntime* user_rt = JS_GetRuntime(ctx_);
        JS_NewClassID(user_rt, &binding_handle_stub_class_id_);
        JSClassDef def;
        std::memset(&def, 0, sizeof(def));
        def.class_name = "RpcHandleStub";
        def.finalizer = binding_handle_stub_finalizer;
        if (JS_NewClass(user_rt, binding_handle_stub_class_id_, &def) < 0) {
            *error = "failed to register RpcHandleStub class";
            return false;
        }
    }
    // §5.1: one runtime/context per Binding. Each table owns its
    // runtime, globals, module cache and job queue; nothing crosses
    // between Binding packages except the neutral C++ RPC queues.
    for (size_t index = 0; index < bindings_.size(); ++index) {
        BindingRuntimeMethodTable table;
        table.id = bindings_[index].name;
        table.policy = binding_policies_.policy(bindings_[index].name);
        TJSRunOptions options;
        TJS_DefaultOptions(&options);
        options.mem_limit = static_cast<int>(heap_limit);
        options.stack_size = config_.js_stack_size;
        options.skip_run_main = true;
        // The same bootstrap bytecode installs the profile global
        // surface; the bootstrapping_binding_runtime_ flag switches the
        // native layer to the bridge-less Binding shape.
        options.bootstrap = bootstrap;
        options.bootstrap_opaque = this;
        options.shared_loop = TJS_GetLoop(runtime_);
        pending_binding_bridge_ = BindingJsBridge();
        pending_binding_clear_user_timing_scope_ = JS_UNDEFINED;
        bootstrapping_binding_runtime_ = true;
        table.runtime = TJS_NewRuntimeOptions(&options);
        bootstrapping_binding_runtime_ = false;
        if (table.runtime == NULL) {
            pending_binding_bridge_ = BindingJsBridge();
            pending_binding_clear_user_timing_scope_ = JS_UNDEFINED;
            *error = "binding runtime creation failed for " + table.id;
            return false;
        }
        table.ctx = TJS_GetJSContext(table.runtime);
        if (table.ctx == NULL) {
            pending_binding_bridge_ = BindingJsBridge();
            pending_binding_clear_user_timing_scope_ = JS_UNDEFINED;
            release_binding_table(&table);
            *error = "binding runtime has no context: " + table.id;
            return false;
        }
        table.js_bridge = pending_binding_bridge_;
        table.clear_user_timing_scope = pending_binding_clear_user_timing_scope_;
        pending_binding_bridge_ = BindingJsBridge();
        pending_binding_clear_user_timing_scope_ = JS_UNDEFINED;
        JS_SetInterruptHandler(JS_GetRuntime(table.ctx), binding_interrupt_handler, this);
        // Capture this runtime's intrinsics before any Host package
        // evaluates. A package may mutate its own global, but RPC
        // plumbing for this package must continue to use the original
        // Promise and abort operations rather than attacker-visible
        // property lookups.
        JSValue global = JS_GetGlobalObject(table.ctx);
        table.promise_ctor = JS_GetPropertyStr(table.ctx, global, "Promise");
        table.abort_controller_ctor = JS_GetPropertyStr(table.ctx, global, "AbortController");
        // M4D: expose the frozen, unforgeable RpcTarget constructor ONLY on
        // the Binding Runtime globalThis (never in the User Runtime).
        if (JS_IsConstructor(table.ctx, table.js_bridge.rpc_target_ctor)) {
            table.rpc_target_proto =
                JS_GetPropertyStr(table.ctx, table.js_bridge.rpc_target_ctor, "prototype");
            JS_DefinePropertyValueStr(table.ctx, global, "RpcTarget",
                                      JS_DupValue(table.ctx, table.js_bridge.rpc_target_ctor), 0);
        }
        JS_FreeValue(table.ctx, global);
        if (JS_IsException(table.promise_ctor) ||
            !JS_IsConstructor(table.ctx, table.promise_ctor) ||
            JS_IsException(table.abort_controller_ctor) ||
            !JS_IsConstructor(table.ctx, table.abort_controller_ctor)) {
            release_binding_table(&table);
            *error = "binding runtime intrinsics are unavailable: " + table.id;
            return false;
        }
        table.promise_resolve = JS_GetPropertyStr(table.ctx, table.promise_ctor, "resolve");
        JSValue promise_prototype = JS_GetPropertyStr(table.ctx, table.promise_ctor, "prototype");
        if (!JS_IsException(promise_prototype)) {
            table.promise_then = JS_GetPropertyStr(table.ctx, promise_prototype, "then");
        }
        JS_FreeValue(table.ctx, promise_prototype);
        JSValue abort_prototype =
            JS_GetPropertyStr(table.ctx, table.abort_controller_ctor, "prototype");
        if (!JS_IsException(abort_prototype) && JS_IsObject(abort_prototype)) {
            table.abort = JS_GetPropertyStr(table.ctx, abort_prototype, "abort");
            JSAtom signal_atom = JS_NewAtom(table.ctx, "signal");
            JSPropertyDescriptor signal_desc;
            const int has_signal =
                JS_GetOwnProperty(table.ctx, &signal_desc, abort_prototype, signal_atom);
            JS_FreeAtom(table.ctx, signal_atom);
            if (has_signal > 0) {
                table.abort_signal_getter = signal_desc.getter;
                JS_FreeValue(table.ctx, signal_desc.setter);
                JS_FreeValue(table.ctx, signal_desc.value);
            }
        }
        JS_FreeValue(table.ctx, abort_prototype);
        if (!JS_IsFunction(table.ctx, table.promise_resolve) ||
            !JS_IsFunction(table.ctx, table.promise_then) ||
            !JS_IsFunction(table.ctx, table.abort) ||
            !JS_IsFunction(table.ctx, table.abort_signal_getter)) {
            release_binding_table(&table);
            *error = "binding runtime control intrinsics are unavailable: " + table.id;
            return false;
        }
        if (!workerlet::capture_binding_rpc_intrinsics(table.ctx, &table.intrinsics)) {
            release_binding_table(&table);
            *error = "binding runtime RPC intrinsics are unavailable: " + table.id;
            return false;
        }
        seal_binding_module_loader(table.ctx);
        install_binding_async_hooks(table.ctx);
        // Each Binding Runtime's job queue is pumped by the User
        // runtime's loop; it never calls TJS_Run itself.
        TJS_StartRuntimeJobs(table.runtime);
        binding_table_index_[table.id] = binding_tables_.size();
        binding_tables_.push_back(std::move(table));
    }
    return true;
}

bool WorkerRuntime::load_binding_packages(std::string* error) {
    if (binding_tables_.empty()) {
        return true;
    }
    for (size_t index = 0; index < binding_tables_.size(); ++index) {
        BindingRuntimeMethodTable& table = binding_tables_[index];
        // Resolve imports as this package, while module evaluation,
        // factory execution and method-table inspection retain no
        // native capability/owner token.
        loading_binding_id_ = table.id;
        loading_binding_table_ = &table;
        current_binding_id_.clear();
        current_binding_request_id_ = 0;
        const bool loaded = load_binding_package(bindings_[index], &table, error);
        loading_binding_table_ = NULL;
        loading_binding_id_.clear();
        current_binding_id_.clear();
        current_binding_request_id_ = 0;
        if (table.unscoped_has_user_timing) {
            clear_binding_user_timing_scope(table, 0);
            table.unscoped_has_user_timing = false;
        }
        if (!loaded) {
            return false;
        }
    }
    binding_scheduler_.configure_bindings(binding_tables_.size());
    if (!binding_scheduler_.attach(TJS_GetLoop(runtime_), binding_scheduler_turn, this)) {
        *error = "binding scheduler failed to attach to the shared loop";
        return false;
    }
    return true;
}

// The synthetic user facade: workerlet:binding/<id> resolves to a frozen
// default export whose methods enqueue neutral-value calls.
JSValue WorkerRuntime::build_binding_facade(JSContext* ctx, size_t table_index) {
    const BindingRuntimeMethodTable& table = binding_tables_[table_index];
    JSValue facade = JS_NewObjectProto(ctx, JS_NULL);
    if (JS_IsException(facade)) {
        return facade;
    }
    for (size_t index = 0; index < table.method_names.size(); ++index) {
        JSValue data = JS_NewInt32(ctx, static_cast<int32_t>(table_index));
        JSValue function =
            JS_NewCFunctionData2(ctx, binding_facade_call, table.method_names[index].c_str(), 1,
                                 static_cast<int>(index), 1, &data);
        JS_FreeValue(ctx, data);
        if (JS_IsException(function)) {
            JS_FreeValue(ctx, facade);
            return JS_EXCEPTION;
        }
        if (JS_FreezeObject(ctx, function) < 0) {
            JS_FreeValue(ctx, function);
            JS_FreeValue(ctx, facade);
            return JS_EXCEPTION;
        }
        if (JS_SetPropertyStr(ctx, facade, table.method_names[index].c_str(), function) < 0) {
            JS_FreeValue(ctx, facade);
            return JS_EXCEPTION;
        }
    }
    if (JS_FreezeObject(ctx, facade) < 0) {
        JS_FreeValue(ctx, facade);
        return JS_EXCEPTION;
    }
    return facade;
}

int WorkerRuntime::binding_facade_init(JSContext* ctx, JSModuleDef* module) {
    WorkerRuntime* self = g_worker;
    if (self == NULL) {
        return -1;
    }
    workerlet::qjs::JsAtomGuard name_atom(ctx, JS_GetModuleName(ctx, module));
    if (!name_atom.valid()) {
        return -1;
    }
    workerlet::qjs::JsCStringGuard name(ctx, name_atom.get());
    if (!name) {
        return -1;
    }
    const std::string module_name(name.get(), name.size());
    name.reset();
    name_atom.reset();
    if (module_name.compare(0, 18, "workerlet:binding/") != 0) {
        return -1;
    }
    const std::string binding_id = module_name.substr(18);
    const std::map<std::string, size_t>::const_iterator found =
        self->binding_table_index_.find(binding_id);
    if (found == self->binding_table_index_.end()) {
        return -1;
    }
    JSValue facade = self->build_binding_facade(ctx, found->second);
    if (JS_IsException(facade)) {
        return -1;
    }
    if (JS_SetModuleExport(ctx, module, "default", facade) < 0) {
        return -1;
    }
    return 0;
}

void WorkerRuntime::binding_handle_stub_finalizer(JSRuntime*, JSValue val) {
    WorkerRuntime* worker = g_worker;
    if (worker == NULL || worker->binding_handle_stub_class_id_ == 0) {
        return;
    }
    BindingHandleStubOpaque* op = static_cast<BindingHandleStubOpaque*>(
        JS_GetOpaque(val, worker->binding_handle_stub_class_id_));
    if (op == NULL) {
        return;
    }
    const uint64_t handle_id = op->handle_id;
    delete op;
    JS_SetOpaque(val, NULL);
    // Never invoke JS from a finalizer: only enqueue async disposal when
    // the worker is live and not tearing down runtimes.
    if (!worker->shutting_down_ && !worker->destroying_runtimes_) {
        worker->enqueue_handle_disposal(handle_id);
    }
}

void WorkerRuntime::enqueue_handle_disposal(uint64_t handle_id) {
    if (handle_id == 0 || shutting_down_ || destroying_runtimes_) {
        return;
    }
    if (binding_handles_.find(handle_id) == NULL && active_binding_handles_.count(handle_id) == 0) {
        return;
    }
    if (pending_handle_disposal_set_.insert(handle_id).second) {
        pending_handle_disposals_.push_back(handle_id);
    }
    binding_scheduler_.wake();
}

// F2: Single bounded (100 ms interrupt-enforced) entry point shared by
// explicit handle disposal, lease expiry, GC disposal, and late-result
// cleanup so runaway Binding cleanup can never monopolize the worker.
void WorkerRuntime::run_bounded_binding_disposal(size_t table_index, uint64_t owner_request_id,
                                                 JSValueConst dispose_fn, JSValueConst arg_val,
                                                 const char* poison_msg) {
    if (shutting_down_ || destroying_runtimes_ || poisoned_ ||
        table_index >= binding_tables_.size()) {
        return;
    }
    const BindingRuntimeMethodTable& table = binding_tables_[table_index];
    if (table.ctx == NULL || !JS_IsFunction(table.ctx, dispose_fn) || !JS_IsObject(arg_val)) {
        return;
    }
    BindingWindowGuard binding_window(current_binding_id_, current_binding_request_id_, table.id,
                                      owner_request_id);
    const bool prev_interrupted = binding_disposal_state_.interrupted;
    const uint64_t prev_deadline = binding_disposal_state_.enter_scope(uv_hrtime());
    JSValue arg = JS_DupValue(table.ctx, arg_val);
    JSValue ret = JS_Call(table.ctx, dispose_fn, JS_UNDEFINED, 1, &arg);
    const bool interrupted = binding_disposal_state_.leave_async(prev_deadline);
    if (prev_interrupted || interrupted) {
        binding_disposal_state_.interrupted = true;
    }
    JS_FreeValue(table.ctx, arg);
    if (JS_IsException(ret)) {
        JSValue exc = JS_GetException(table.ctx);
        JS_FreeValue(table.ctx, exc);
    } else {
        JS_FreeValue(table.ctx, ret);
    }
    flush_unscoped_binding_user_timing_by_index(table_index);
    if (interrupted) {
        enter_poison(poison_msg);
    }
}

void WorkerRuntime::dispose_binding_handle_now(uint64_t handle_id, bool invoke_js_dispose) {
    pending_handle_disposal_set_.erase(handle_id);
    binding_handles_.close_and_erase(handle_id);
    auto it = active_binding_handles_.find(handle_id);
    if (it == active_binding_handles_.end()) {
        return;
    }
    ActiveBindingHandle handle = std::move(it->second);
    active_binding_handles_.erase(it);
    if (handle.table_index >= binding_tables_.size()) {
        return;
    }
    const BindingRuntimeMethodTable& table = binding_tables_[handle.table_index];
    if (table.ctx == NULL) {
        return;
    }
    if (invoke_js_dispose) {
        run_bounded_binding_disposal(handle.table_index, handle.owner_request_id,
                                     table.js_bridge.dispose_rpc_target, handle.target_obj,
                                     "binding handle disposal interrupted");
    }
    for (auto mit = handle.method_fns.begin(); mit != handle.method_fns.end(); ++mit) {
        JS_FreeValue(table.ctx, mit->second);
    }
    handle.method_fns.clear();
    JS_FreeValue(table.ctx, handle.target_obj);
}

bool WorkerRuntime::pump_binding_handle_disposals(size_t* control_budget) {
    if (control_budget == NULL) {
        return false;
    }
    while (*control_budget > 0 && !pending_handle_disposals_.empty() && !shutting_down_) {
        --(*control_budget);
        const uint64_t handle_id = pending_handle_disposals_.front();
        pending_handle_disposals_.pop_front();
        pending_handle_disposal_set_.erase(handle_id);
        dispose_binding_handle_now(handle_id, true);
    }
    return !pending_handle_disposals_.empty() && !shutting_down_;
}

void WorkerRuntime::teardown_binding_handles_for_owner(uint64_t request_id,
                                                       uint64_t owner_generation) {
    const std::vector<uint64_t> ids =
        binding_handles_.collect_for_owner(request_id, owner_generation);
    for (size_t i = 0; i < ids.size(); ++i) {
        dispose_binding_handle_now(ids[i], !shutting_down_ && !poisoned_);
    }
}

void WorkerRuntime::teardown_all_binding_handles_for_request(uint64_t request_id) {
    const std::vector<uint64_t> ids = binding_handles_.collect_for_request(request_id);
    for (size_t i = 0; i < ids.size(); ++i) {
        dispose_binding_handle_now(ids[i], !shutting_down_ && !poisoned_);
    }
}

void WorkerRuntime::teardown_all_binding_handles(bool invoke_js_dispose) {
    const std::vector<uint64_t> ids = binding_handles_.collect_all();
    for (size_t i = 0; i < ids.size(); ++i) {
        dispose_binding_handle_now(ids[i], invoke_js_dispose);
    }
    while (!active_binding_handles_.empty()) {
        dispose_binding_handle_now(active_binding_handles_.begin()->first, false);
    }
    pending_handle_disposals_.clear();
    pending_handle_disposal_set_.clear();
}

JSValue WorkerRuntime::binding_handle_dispose_call(JSContext* ctx, JSValueConst, int, JSValueConst*,
                                                   int magic, JSValueConst* func_data) {
    WorkerRuntime* self = g_worker;
    if (self == NULL || func_data == NULL) {
        return magic == 1 ? make_binding_resolved_undefined_promise(ctx) : JS_UNDEFINED;
    }
    uint64_t handle_id = 0;
    if (!workerlet::binding_call_id_from_js(ctx, func_data[0], &handle_id)) {
        return magic == 1 ? make_binding_resolved_undefined_promise(ctx) : JS_UNDEFINED;
    }
    workerlet::BindingHandleRecord* rec = self->binding_handles_.find(handle_id);
    if (rec != NULL) {
        RequestToken* token = self->require_active_request(ctx, 0, false, true);
        if (token == NULL || token->request_id != rec->owner_request_id) {
            JSValue err = workerlet::materialize_remote_error(
                ctx,
                workerlet::RemoteErrorInfo::make_dom_exception(
                    "InvalidStateError",
                    "Cannot dispose binding handle outside its owning request"),
                &self->user_binding_intrinsics_);
            if (magic == 1) {
                return make_binding_rejected_promise(ctx, err);
            }
            return JS_Throw(ctx, err);
        }
        if (self->binding_handles_.mark_disposed(handle_id)) {
            self->enqueue_handle_disposal(handle_id);
        }
    }
    return magic == 1 ? make_binding_resolved_undefined_promise(ctx) : JS_UNDEFINED;
}

// Invoked inside the Binding Runtime when a Promise for an already
// canceled/expired call fulfills late. Runs under the same 100 ms bounded
// disposal interrupt window as explicit handle disposal (F2).
void WorkerRuntime::dispose_late_binding_result(JSContext* binding_ctx, JSValueConst value) {
    if (binding_ctx == NULL || !JS_IsObject(value)) {
        return;
    }
    for (size_t i = 0; i < binding_tables_.size(); ++i) {
        if (binding_tables_[i].ctx == binding_ctx) {
            run_bounded_binding_disposal(i, current_binding_request_id_,
                                         binding_tables_[i].js_bridge.dispose_late_value, value,
                                         "binding late-result disposal interrupted");
            return;
        }
    }
}

} // namespace worker
} // namespace workerlet
