#ifndef WORKERLET_SRC_WORKER_QJS_RAII_H
#define WORKERLET_SRC_WORKER_QJS_RAII_H

#include "quickjs.h"
#include "quickjs-turbo.h"

#include <cstddef>
#include <cstring>

namespace workerlet {
namespace qjs {

// QuickJS intrinsic JS_CLASS_OBJECT id (private enum in quickjs.c).
constexpr JSClassID kJsClassObject = 1;

class JsValueGuard {
  public:
    JsValueGuard() : ctx_(NULL), val_(JS_UNDEFINED) {}
    JsValueGuard(JSContext* ctx, JSValue val) : ctx_(ctx), val_(val) {}

    JsValueGuard(JsValueGuard&& other) noexcept : ctx_(other.ctx_), val_(other.val_) {
        other.ctx_ = NULL;
        other.val_ = JS_UNDEFINED;
    }

    JsValueGuard& operator=(JsValueGuard&& other) noexcept {
        if (this != &other) {
            reset();
            ctx_ = other.ctx_;
            val_ = other.val_;
            other.ctx_ = NULL;
            other.val_ = JS_UNDEFINED;
        }
        return *this;
    }

    JsValueGuard(const JsValueGuard&) = delete;
    JsValueGuard& operator=(const JsValueGuard&) = delete;

    ~JsValueGuard() { reset(); }

    JSContext* ctx() const { return ctx_; }
    JSValue get() const { return val_; }
    JSValue* ptr() { return &val_; }

    bool is_exception() const { return JS_IsException(val_) != 0; }
    bool is_undefined() const { return JS_IsUndefined(val_) != 0; }

    void reset() {
        if (ctx_ != NULL) {
            JS_FreeValue(ctx_, val_);
        }
        val_ = JS_UNDEFINED;
    }

    void reset(JSContext* ctx, JSValue val) {
        reset();
        ctx_ = ctx;
        val_ = val;
    }

    void reset(JSValue val) {
        if (ctx_ != NULL) {
            JS_FreeValue(ctx_, val_);
        }
        val_ = val;
    }

    JSValue release() {
        JSValue out = val_;
        val_ = JS_UNDEFINED;
        return out;
    }

  private:
    JSContext* ctx_;
    JSValue val_;
};

class JsAtomGuard {
  public:
    JsAtomGuard() : ctx_(NULL), atom_(JS_ATOM_NULL) {}
    JsAtomGuard(JSContext* ctx, JSAtom atom) : ctx_(ctx), atom_(atom) {}

    JsAtomGuard(JsAtomGuard&& other) noexcept : ctx_(other.ctx_), atom_(other.atom_) {
        other.ctx_ = NULL;
        other.atom_ = JS_ATOM_NULL;
    }

    JsAtomGuard& operator=(JsAtomGuard&& other) noexcept {
        if (this != &other) {
            reset();
            ctx_ = other.ctx_;
            atom_ = other.atom_;
            other.ctx_ = NULL;
            other.atom_ = JS_ATOM_NULL;
        }
        return *this;
    }

    JsAtomGuard(const JsAtomGuard&) = delete;
    JsAtomGuard& operator=(const JsAtomGuard&) = delete;

    ~JsAtomGuard() { reset(); }

    JSContext* ctx() const { return ctx_; }
    JSAtom get() const { return atom_; }
    bool valid() const { return atom_ != JS_ATOM_NULL; }

    void reset() {
        if (ctx_ != NULL && atom_ != JS_ATOM_NULL) {
            JS_FreeAtom(ctx_, atom_);
        }
        atom_ = JS_ATOM_NULL;
    }

    void reset(JSContext* ctx, JSAtom atom) {
        reset();
        ctx_ = ctx;
        atom_ = atom;
    }

    JSAtom release() {
        JSAtom out = atom_;
        atom_ = JS_ATOM_NULL;
        return out;
    }

  private:
    JSContext* ctx_;
    JSAtom atom_;
};

class JsCStringGuard {
  public:
    JsCStringGuard() : ctx_(NULL), str_(NULL), len_(0) {}

    JsCStringGuard(JSContext* ctx, JSValueConst val) : ctx_(ctx), str_(NULL), len_(0) {
        if (ctx_ != NULL) {
            str_ = JS_ToCStringLen(ctx_, &len_, val);
            if (str_ == NULL) {
                len_ = 0;
            }
        }
    }

    JsCStringGuard(JSContext* ctx, JSAtom atom) : ctx_(ctx), str_(NULL), len_(0) {
        if (ctx_ != NULL && atom != JS_ATOM_NULL) {
            str_ = JS_AtomToCString(ctx_, atom);
            if (str_ != NULL) {
                len_ = std::strlen(str_);
            }
        }
    }

    JsCStringGuard(JsCStringGuard&& other) noexcept
        : ctx_(other.ctx_), str_(other.str_), len_(other.len_) {
        other.ctx_ = NULL;
        other.str_ = NULL;
        other.len_ = 0;
    }

    JsCStringGuard& operator=(JsCStringGuard&& other) noexcept {
        if (this != &other) {
            reset();
            ctx_ = other.ctx_;
            str_ = other.str_;
            len_ = other.len_;
            other.ctx_ = NULL;
            other.str_ = NULL;
            other.len_ = 0;
        }
        return *this;
    }

    JsCStringGuard(const JsCStringGuard&) = delete;
    JsCStringGuard& operator=(const JsCStringGuard&) = delete;

    ~JsCStringGuard() { reset(); }

    const char* get() const { return str_; }
    const char* c_str() const { return str_ != NULL ? str_ : ""; }
    size_t size() const { return len_; }
    explicit operator bool() const { return str_ != NULL; }

    void reset() {
        if (ctx_ != NULL && str_ != NULL) {
            JS_FreeCString(ctx_, str_);
        }
        str_ = NULL;
        len_ = 0;
    }

  private:
    JSContext* ctx_;
    const char* str_;
    size_t len_;
};

inline void js_clear_catchable_exception(JSContext* ctx) {
    if (ctx != NULL && !JS_IsHardUnwindActive(JS_GetRuntime(ctx)) && JS_HasException(ctx)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
    }
}

// Consumes `error`. Maintains JS_IsException(ret) <==> JS_HasException(ctx)
// across incoming exceptions, hard-unwind interruptions, and OOM failures.
inline JSValue js_make_rejected_promise(JSContext* ctx, JSValue error) {
    if (ctx == NULL) {
        return JS_EXCEPTION;
    }
    JSRuntime* rt = JS_GetRuntime(ctx);
    if (JS_IsException(error)) {
        if (JS_IsHardUnwindActive(rt)) {
            return JS_EXCEPTION;
        }
        error = JS_HasException(ctx) ? JS_GetException(ctx) : JS_UNDEFINED;
    }
    JsValueGuard err_guard(ctx, error);
    if (JS_IsHardUnwindActive(rt)) {
        return JS_EXCEPTION;
    }
    JSValue resolving[2] = {JS_UNDEFINED, JS_UNDEFINED};
    JsValueGuard promise_guard(ctx, JS_NewPromiseCapability(ctx, resolving));
    JsValueGuard resolve_guard(ctx, resolving[0]);
    JsValueGuard reject_guard(ctx, resolving[1]);
    if (promise_guard.is_exception()) {
        return JS_EXCEPTION;
    }
    JSValue err_arg = err_guard.get();
    JsValueGuard call_res(ctx, JS_Call(ctx, reject_guard.get(), JS_UNDEFINED, 1, &err_arg));
    if (call_res.is_exception()) {
        return JS_EXCEPTION;
    }
    return promise_guard.release();
}

} // namespace qjs
} // namespace workerlet

#endif // WORKERLET_SRC_WORKER_QJS_RAII_H
