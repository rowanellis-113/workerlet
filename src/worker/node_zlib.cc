// Hardened vendored zlib 1.3.1 + brotli 1.1.0 + zstd 1.5.7 bindings for node:zlib
// (ZLIB-QUOTA-01 & ZLIB-STREAM-01).
//
// Security invariants:
// 1. ALL codec allocations (zlib zalloc/zfree, brotli alloc/free, zstd customMem)
//    AND all intermediate/dictionary buffers route directly through QuickJS
//    js_malloc_rt / js_realloc_rt / js_free_rt so working memory is billed to
//    js_heap_limit.
// 2. Every compression/decompression iteration checks cumulative maxOutputLength
//    BEFORE growing output, throwing RangeError(ERR_BUFFER_TOO_LARGE) before OOM.
// 3. Native code returns raw ArrayBuffers directly (immune to globalThis.Uint8Array).
// 4. Zero file I/O (no gz* symbols compiled) and single-threaded zstd (sandbox-safe).

#include "worker/node_zlib.h"
#include "worker/qjs_raii.h"

#include <brotli/decode.h>
#include <brotli/encode.h>
#include <zlib.h>
#include <zstd.h>
#include <zstd_errors.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <string>

namespace workerlet {
namespace worker {
namespace {

constexpr int kModeDeflate = 0;
constexpr int kModeInflate = 1;
constexpr int kModeGzip = 2;
constexpr int kModeGunzip = 3;
constexpr int kModeDeflateRaw = 4;
constexpr int kModeInflateRaw = 5;
constexpr int kModeUnzip = 6;
constexpr int kModeBrotliCompress = 7;
constexpr int kModeBrotliDecompress = 8;
constexpr int kModeZstdCompress = 9;
constexpr int kModeZstdDecompress = 10;

constexpr uint32_t kDefaultMaxOutputBytes = 32u * 1024u * 1024u;
constexpr uint32_t kHardMaxOutputBytes = 64u * 1024u * 1024u;
constexpr size_t kChunkBytes = 16u * 1024u;

static JSClassID g_zlib_stream_class_id = 0;

// ---- QuickJS-billed allocators for zlib, brotli, and zstd (ZLIB-QUOTA-01) ----
voidpf qjs_zlib_alloc(voidpf opaque, uInt items, uInt size) {
    JSRuntime* rt = static_cast<JSRuntime*>(opaque);
    if (!rt || items == 0 || size == 0)
        return Z_NULL;
    const size_t n = static_cast<size_t>(items);
    const size_t s = static_cast<size_t>(size);
    if (n > std::numeric_limits<size_t>::max() / s)
        return Z_NULL;
    return js_malloc_rt(rt, n * s);
}

void qjs_zlib_free(voidpf opaque, voidpf address) {
    JSRuntime* rt = static_cast<JSRuntime*>(opaque);
    if (rt && address)
        js_free_rt(rt, address);
}

void* qjs_brotli_alloc(void* opaque, size_t size) {
    JSRuntime* rt = static_cast<JSRuntime*>(opaque);
    if (!rt || size == 0)
        return nullptr;
    return js_malloc_rt(rt, size);
}

void qjs_brotli_free(void* opaque, void* address) {
    JSRuntime* rt = static_cast<JSRuntime*>(opaque);
    if (rt && address)
        js_free_rt(rt, address);
}

void* qjs_zstd_alloc(void* opaque, size_t size) {
    JSRuntime* rt = static_cast<JSRuntime*>(opaque);
    if (!rt || size == 0)
        return nullptr;
    return js_malloc_rt(rt, size);
}

void qjs_zstd_free(void* opaque, void* address) {
    JSRuntime* rt = static_cast<JSRuntime*>(opaque);
    if (rt && address)
        js_free_rt(rt, address);
}

// QuickJS-heap-billed byte buffer (avoids unbilled std::vector growth).
class QjsByteBuffer {
  public:
    explicit QjsByteBuffer(JSRuntime* rt) : rt_(rt) {}
    ~QjsByteBuffer() { release(); }
    QjsByteBuffer(const QjsByteBuffer&) = delete;
    QjsByteBuffer& operator=(const QjsByteBuffer&) = delete;

    void clear() { size_ = 0; }

    void release() {
        if (data_) {
            js_free_rt(rt_, data_);
            data_ = nullptr;
        }
        size_ = 0;
        cap_ = 0;
    }

    bool append(const uint8_t* src, size_t n) {
        if (n == 0)
            return true;
        if (n > std::numeric_limits<size_t>::max() - size_)
            return false;
        const size_t needed = size_ + n;
        if (needed > cap_) {
            size_t new_cap = cap_ == 0 ? std::max<size_t>(256u, needed) : cap_;
            while (new_cap < needed) {
                if (new_cap > std::numeric_limits<size_t>::max() / 2) {
                    new_cap = needed;
                    break;
                }
                new_cap *= 2;
            }
            uint8_t* next = static_cast<uint8_t*>(js_realloc_rt(rt_, data_, new_cap));
            if (!next)
                return false;
            data_ = next;
            cap_ = new_cap;
        }
        std::memcpy(data_ + size_, src, n);
        size_ += n;
        return true;
    }

    const uint8_t* data() const { return data_; }
    size_t size() const { return size_; }

  private:
    JSRuntime* rt_ = nullptr;
    uint8_t* data_ = nullptr;
    size_t size_ = 0;
    size_t cap_ = 0;
};

JSValue throw_coded_error(JSContext* ctx, const char* code, const char* msg, bool range_err = false,
                          int32_t err_no = 0, bool set_errno = false) {
    JSValue err = JS_UNDEFINED;
    if (range_err) {
        (void)JS_ThrowRangeError(ctx, "%s", msg);
        err = JS_GetException(ctx);
    } else {
        err = JS_NewError(ctx);
        if (JS_IsException(err))
            return JS_EXCEPTION;
        if (JS_IsObject(err)) {
            JS_DefinePropertyValueStr(ctx, err, "message", JS_NewString(ctx, msg),
                                      JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        }
    }
    if (JS_IsObject(err)) {
        JS_DefinePropertyValueStr(ctx, err, "code", JS_NewString(ctx, code),
                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        if (set_errno) {
            JS_DefinePropertyValueStr(ctx, err, "errno", JS_NewInt32(ctx, err_no),
                                      JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        }
    }
    return JS_Throw(ctx, err);
}

bool get_bytes_view(JSContext* ctx, JSValueConst val, const uint8_t** data, size_t* size) {
    size_t byte_offset = 0;
    size_t byte_length = 0;
    size_t bytes_per_element = 0;
    JSValue ab = JS_GetTypedArrayBuffer(ctx, val, &byte_offset, &byte_length, &bytes_per_element);
    if (!JS_IsException(ab)) {
        size_t ab_size = 0;
        uint8_t* ptr = JS_GetArrayBuffer(ctx, &ab_size, ab);
        JS_FreeValue(ctx, ab);
        if (ptr == nullptr) {
            if (JS_HasException(ctx)) {
                JS_FreeValue(ctx, JS_GetException(ctx));
                return false;
            }
            if (byte_length > 0)
                return false;
        }
        *data = ptr ? ptr + byte_offset : nullptr;
        *size = byte_length;
        return true;
    }
    JS_FreeValue(ctx, JS_GetException(ctx));
    size_t ab_size = 0;
    uint8_t* ptr = JS_GetArrayBuffer(ctx, &ab_size, val);
    if (ptr == nullptr) {
        if (JS_HasException(ctx)) {
            JS_FreeValue(ctx, JS_GetException(ctx));
            return false;
        }
        *data = nullptr;
        *size = 0;
        return true;
    }
    *data = ptr;
    *size = ab_size;
    return true;
}

JSValue make_arraybuffer(JSContext* ctx, const uint8_t* data, size_t size) {
    static const uint8_t kEmpty = 0;
    return JS_NewArrayBufferCopy(ctx, size > 0 && data ? data : &kEmpty, size);
}

const char* zlib_err_code_str(int zrc) {
    switch (zrc) {
    case Z_NEED_DICT:
        return "Z_NEED_DICT";
    case Z_ERRNO:
        return "Z_ERRNO";
    case Z_STREAM_ERROR:
        return "Z_STREAM_ERROR";
    case Z_DATA_ERROR:
        return "Z_DATA_ERROR";
    case Z_MEM_ERROR:
        return "Z_MEM_ERROR";
    case Z_BUF_ERROR:
        return "Z_BUF_ERROR";
    case Z_VERSION_ERROR:
        return "Z_VERSION_ERROR";
    default:
        return "Z_DATA_ERROR";
    }
}

const char* zstd_err_code_str(ZSTD_ErrorCode code) {
    switch (code) {
    case ZSTD_error_GENERIC:
        return "ZSTD_error_GENERIC";
    case ZSTD_error_prefix_unknown:
        return "ZSTD_error_prefix_unknown";
    case ZSTD_error_version_unsupported:
        return "ZSTD_error_version_unsupported";
    case ZSTD_error_frameParameter_unsupported:
        return "ZSTD_error_frameParameter_unsupported";
    case ZSTD_error_frameParameter_windowTooLarge:
        return "ZSTD_error_frameParameter_windowTooLarge";
    case ZSTD_error_corruption_detected:
        return "ZSTD_error_corruption_detected";
    case ZSTD_error_checksum_wrong:
        return "ZSTD_error_checksum_wrong";
    case ZSTD_error_literals_headerWrong:
        return "ZSTD_error_literals_headerWrong";
    case ZSTD_error_dictionary_corrupted:
        return "ZSTD_error_dictionary_corrupted";
    case ZSTD_error_dictionary_wrong:
        return "ZSTD_error_dictionary_wrong";
    case ZSTD_error_dictionaryCreation_failed:
        return "ZSTD_error_dictionaryCreation_failed";
    case ZSTD_error_parameter_unsupported:
        return "ZSTD_error_parameter_unsupported";
    case ZSTD_error_parameter_combination_unsupported:
        return "ZSTD_error_parameter_combination_unsupported";
    case ZSTD_error_parameter_outOfBound:
        return "ZSTD_error_parameter_outOfBound";
    case ZSTD_error_tableLog_tooLarge:
        return "ZSTD_error_tableLog_tooLarge";
    case ZSTD_error_maxSymbolValue_tooLarge:
        return "ZSTD_error_maxSymbolValue_tooLarge";
    case ZSTD_error_maxSymbolValue_tooSmall:
        return "ZSTD_error_maxSymbolValue_tooSmall";
    case ZSTD_error_stage_wrong:
        return "ZSTD_error_stage_wrong";
    case ZSTD_error_init_missing:
        return "ZSTD_error_init_missing";
    case ZSTD_error_memory_allocation:
        return "ZSTD_error_memory_allocation";
    case ZSTD_error_workSpace_tooSmall:
        return "ZSTD_error_workSpace_tooSmall";
    case ZSTD_error_dstSize_tooSmall:
        return "ZSTD_error_dstSize_tooSmall";
    case ZSTD_error_srcSize_wrong:
        return "ZSTD_error_srcSize_wrong";
    case ZSTD_error_dstBuffer_null:
        return "ZSTD_error_dstBuffer_null";
    default:
        return "ZSTD_error_GENERIC";
    }
}

struct ParamPair {
    int32_t key;
    int32_t value;
};

// ---- Unified Stateful Compression Stream (zlib + brotli + zstd) ----
struct ZlibStreamState {
    JSRuntime* rt = nullptr;
    int mode = kModeDeflate;
    int level = Z_DEFAULT_COMPRESSION;
    int window_bits = 15;
    int mem_level = 8;
    int strategy = Z_DEFAULT_STRATEGY;
    uint32_t max_output = kDefaultMaxOutputBytes;
    uint64_t total_out_bytes = 0;
    uint64_t bytes_written = 0;
    int64_t pledged_src_size = -1;

    bool closed = false;
    bool stream_ended = false;
    bool saw_input = false;
    bool awaiting_next_gzip = false;
    bool unzip_is_gzip = false;
    uint8_t sniff_bytes[2] = {0, 0};
    size_t sniff_len = 0;
    uint8_t pending_magic = 0;
    bool has_pending_magic = false;

    QjsByteBuffer dictionary;

    // Saved brotli/zstd parameter pairs for reset()
    ParamPair params_buf[64]{};
    size_t params_count = 0;

    // Codec handles
    z_stream zstrm{};
    bool z_init = false;
    bool z_is_deflate = false;

    BrotliEncoderState* br_enc = nullptr;
    BrotliDecoderState* br_dec = nullptr;

    ZSTD_CCtx* zstd_cctx = nullptr;
    ZSTD_DCtx* zstd_dctx = nullptr;
    size_t zstd_last_rc = 0;

    explicit ZlibStreamState(JSRuntime* runtime) : rt(runtime), dictionary(runtime) {
        std::memset(&zstrm, 0, sizeof(zstrm));
    }

    ~ZlibStreamState() { close_stream(); }

    void close_stream() {
        if (z_init) {
            if (z_is_deflate)
                deflateEnd(&zstrm);
            else
                inflateEnd(&zstrm);
            z_init = false;
        }
        if (br_enc) {
            BrotliEncoderDestroyInstance(br_enc);
            br_enc = nullptr;
        }
        if (br_dec) {
            BrotliDecoderDestroyInstance(br_dec);
            br_dec = nullptr;
        }
        if (zstd_cctx) {
            ZSTD_freeCCtx(zstd_cctx);
            zstd_cctx = nullptr;
        }
        if (zstd_dctx) {
            ZSTD_freeDCtx(zstd_dctx);
            zstd_dctx = nullptr;
        }
        dictionary.release();
        closed = true;
    }

    int effective_zlib_wbits() const {
        if (mode == kModeDeflate || mode == kModeInflate) {
            return window_bits;
        }
        if (mode == kModeDeflateRaw || mode == kModeInflateRaw) {
            return -std::abs(window_bits);
        }
        if (mode == kModeGzip) {
            return window_bits + 16;
        }
        if (mode == kModeGunzip) {
            return window_bits == 0 ? 16 : (window_bits + 16);
        }
        if (mode == kModeUnzip) {
            return window_bits == 0 ? 32 : (window_bits + 32);
        }
        return window_bits;
    }

    bool apply_zlib_dictionary_if_ready(JSContext* ctx, JSValue* out_err) {
        if (dictionary.size() == 0)
            return true;
        if (mode == kModeDeflate || mode == kModeDeflateRaw) {
            if (deflateSetDictionary(&zstrm, dictionary.data(),
                                     static_cast<uInt>(dictionary.size())) != Z_OK) {
                *out_err = throw_coded_error(ctx, "Z_STREAM_ERROR", "Failed to set dictionary",
                                             false, Z_STREAM_ERROR, true);
                return false;
            }
        } else if (mode == kModeInflateRaw) {
            if (inflateSetDictionary(&zstrm, dictionary.data(),
                                     static_cast<uInt>(dictionary.size())) != Z_OK) {
                *out_err = throw_coded_error(ctx, "Z_DATA_ERROR", "Bad dictionary", false,
                                             Z_DATA_ERROR, true);
                return false;
            }
        }
        return true;
    }

    bool init_codec(JSContext* ctx, JSValue* out_err) {
        total_out_bytes = 0;
        bytes_written = 0;
        stream_ended = false;
        saw_input = false;
        awaiting_next_gzip = false;
        unzip_is_gzip = false;
        sniff_len = 0;
        has_pending_magic = false;
        zstd_last_rc = 0;

        if (mode <= kModeUnzip) {
            std::memset(&zstrm, 0, sizeof(zstrm));
            zstrm.zalloc = qjs_zlib_alloc;
            zstrm.zfree = qjs_zlib_free;
            zstrm.opaque = rt;
            z_is_deflate = (mode == kModeDeflate || mode == kModeGzip || mode == kModeDeflateRaw);
            const int wbits = effective_zlib_wbits();
            const int rc = z_is_deflate
                               ? deflateInit2(&zstrm, level, Z_DEFLATED, wbits, mem_level, strategy)
                               : inflateInit2(&zstrm, wbits);
            if (rc != Z_OK) {
                *out_err = throw_coded_error(ctx, "ERR_ZLIB_INITIALIZATION_FAILED",
                                             zstrm.msg ? zstrm.msg : "Zlib initialization failed",
                                             false, rc, true);
                return false;
            }
            z_init = true;
            return apply_zlib_dictionary_if_ready(ctx, out_err);
        }

        if (mode == kModeBrotliCompress) {
            br_enc = BrotliEncoderCreateInstance(qjs_brotli_alloc, qjs_brotli_free, rt);
            if (!br_enc) {
                *out_err = throw_coded_error(ctx, "ERR_ZLIB_INITIALIZATION_FAILED",
                                             "Failed to initialize Brotli encoder");
                return false;
            }
            for (size_t i = 0; i < params_count; ++i) {
                if (!BrotliEncoderSetParameter(
                        br_enc, static_cast<BrotliEncoderParameter>(params_buf[i].key),
                        static_cast<uint32_t>(params_buf[i].value))) {
                    *out_err = throw_coded_error(ctx, "ERR_ZLIB_INITIALIZATION_FAILED",
                                                 "Failed to set Brotli encoder parameter");
                    return false;
                }
            }
            return true;
        }

        if (mode == kModeBrotliDecompress) {
            br_dec = BrotliDecoderCreateInstance(qjs_brotli_alloc, qjs_brotli_free, rt);
            if (!br_dec) {
                *out_err = throw_coded_error(ctx, "ERR_ZLIB_INITIALIZATION_FAILED",
                                             "Failed to initialize Brotli decoder");
                return false;
            }
            for (size_t i = 0; i < params_count; ++i) {
                if (params_buf[i].key == BROTLI_DECODER_PARAM_LARGE_WINDOW &&
                    params_buf[i].value != 0) {
                    *out_err =
                        throw_coded_error(ctx, "ERR_ZLIB_INITIALIZATION_FAILED",
                                          "Brotli large-window mode exceeds sandbox memory budget");
                    return false;
                }
                if (!BrotliDecoderSetParameter(
                        br_dec, static_cast<BrotliDecoderParameter>(params_buf[i].key),
                        static_cast<uint32_t>(params_buf[i].value))) {
                    *out_err = throw_coded_error(ctx, "ERR_ZLIB_INITIALIZATION_FAILED",
                                                 "Failed to set Brotli decoder parameter");
                    return false;
                }
            }
            return true;
        }

        ZSTD_customMem cmem{};
        cmem.customAlloc = qjs_zstd_alloc;
        cmem.customFree = qjs_zstd_free;
        cmem.opaque = rt;

        if (mode == kModeZstdCompress) {
            zstd_cctx = ZSTD_createCCtx_advanced(cmem);
            if (!zstd_cctx) {
                *out_err = throw_coded_error(ctx, "ERR_ZLIB_INITIALIZATION_FAILED",
                                             "Failed to initialize Zstd compressor");
                return false;
            }
            for (size_t i = 0; i < params_count; ++i) {
                const size_t rc = ZSTD_CCtx_setParameter(
                    zstd_cctx, static_cast<ZSTD_cParameter>(params_buf[i].key),
                    params_buf[i].value);
                if (ZSTD_isError(rc)) {
                    *out_err = throw_coded_error(ctx, zstd_err_code_str(ZSTD_getErrorCode(rc)),
                                                 ZSTD_getErrorName(rc));
                    return false;
                }
            }
            if (dictionary.size() > 0) {
                const size_t rc =
                    ZSTD_CCtx_loadDictionary(zstd_cctx, dictionary.data(), dictionary.size());
                if (ZSTD_isError(rc)) {
                    *out_err = throw_coded_error(ctx, zstd_err_code_str(ZSTD_getErrorCode(rc)),
                                                 ZSTD_getErrorName(rc));
                    return false;
                }
            }
            if (pledged_src_size >= 0) {
                const size_t rc = ZSTD_CCtx_setPledgedSrcSize(
                    zstd_cctx, static_cast<unsigned long long>(pledged_src_size));
                if (ZSTD_isError(rc)) {
                    *out_err = throw_coded_error(ctx, zstd_err_code_str(ZSTD_getErrorCode(rc)),
                                                 ZSTD_getErrorName(rc));
                    return false;
                }
            }
            return true;
        }

        if (mode == kModeZstdDecompress) {
            zstd_dctx = ZSTD_createDCtx_advanced(cmem);
            if (!zstd_dctx) {
                *out_err = throw_coded_error(ctx, "ERR_ZLIB_INITIALIZATION_FAILED",
                                             "Failed to initialize Zstd decompressor");
                return false;
            }
            // PR32-R2-P1-1: Cap Zstd decoder windowLog at 27 (ZSTD_WINDOWLOG_LIMIT_DEFAULT,
            // 128 MiB) so levels 20-22 self-round-trip within QuickJS js_heap_limit while
            // rejecting 256 MiB - 2 GiB large-window header bombs.
            constexpr int32_t kMaxZstdWindowLog = 27;
            (void)ZSTD_DCtx_setParameter(zstd_dctx, ZSTD_d_windowLogMax, kMaxZstdWindowLog);
            for (size_t i = 0; i < params_count; ++i) {
                if (params_buf[i].key == ZSTD_d_windowLogMax &&
                    params_buf[i].value > kMaxZstdWindowLog) {
                    *out_err = throw_coded_error(ctx, "ERR_ZLIB_INITIALIZATION_FAILED",
                                                 "Zstd windowLogMax exceeds sandbox limit");
                    return false;
                }
                const size_t rc = ZSTD_DCtx_setParameter(
                    zstd_dctx, static_cast<ZSTD_dParameter>(params_buf[i].key),
                    params_buf[i].value);
                if (ZSTD_isError(rc)) {
                    *out_err = throw_coded_error(ctx, zstd_err_code_str(ZSTD_getErrorCode(rc)),
                                                 ZSTD_getErrorName(rc));
                    return false;
                }
            }
            if (dictionary.size() > 0) {
                const size_t rc =
                    ZSTD_DCtx_loadDictionary(zstd_dctx, dictionary.data(), dictionary.size());
                if (ZSTD_isError(rc)) {
                    *out_err = throw_coded_error(ctx, zstd_err_code_str(ZSTD_getErrorCode(rc)),
                                                 ZSTD_getErrorName(rc));
                    return false;
                }
            }
            return true;
        }

        *out_err = throw_coded_error(ctx, "ERR_ZLIB_INITIALIZATION_FAILED", "Invalid codec mode");
        return false;
    }

    bool reset(JSContext* ctx, JSValue* out_err) {
        if (closed)
            return true;
        total_out_bytes = 0;
        bytes_written = 0;
        stream_ended = false;
        saw_input = false;
        awaiting_next_gzip = false;
        unzip_is_gzip = false;
        sniff_len = 0;
        has_pending_magic = false;
        zstd_last_rc = 0;

        if (mode <= kModeUnzip && z_init) {
            const int rc = z_is_deflate ? deflateReset(&zstrm) : inflateReset(&zstrm);
            if (rc != Z_OK) {
                *out_err = throw_coded_error(ctx, "ERR_ZLIB_INITIALIZATION_FAILED",
                                             "Failed to reset zlib stream", false, rc, true);
                return false;
            }
            return apply_zlib_dictionary_if_ready(ctx, out_err);
        }
        if (mode == kModeBrotliCompress && br_enc) {
            BrotliEncoderDestroyInstance(br_enc);
            br_enc = nullptr;
            return init_codec(ctx, out_err);
        }
        if (mode == kModeBrotliDecompress && br_dec) {
            BrotliDecoderDestroyInstance(br_dec);
            br_dec = nullptr;
            return init_codec(ctx, out_err);
        }
        if (mode == kModeZstdCompress && zstd_cctx) {
            ZSTD_CCtx_reset(zstd_cctx, ZSTD_reset_session_only);
            if (pledged_src_size >= 0) {
                ZSTD_CCtx_setPledgedSrcSize(zstd_cctx,
                                            static_cast<unsigned long long>(pledged_src_size));
            }
            return true;
        }
        if (mode == kModeZstdDecompress && zstd_dctx) {
            ZSTD_DCtx_reset(zstd_dctx, ZSTD_reset_session_only);
            zstd_last_rc = 0;
            return true;
        }
        return true;
    }

    bool append_quota_checked(QjsByteBuffer& output, const uint8_t* data, size_t n, JSContext* ctx,
                              JSValue* out_err) {
        if (n == 0)
            return true;
        if (n > max_output || total_out_bytes > static_cast<uint64_t>(max_output) - n) {
            const std::string msg =
                "Cannot create a Buffer larger than " + std::to_string(max_output) + " bytes";
            *out_err = throw_coded_error(ctx, "ERR_BUFFER_TOO_LARGE", msg.c_str(), true);
            return false;
        }
        if (!output.append(data, n)) {
            *out_err = JS_ThrowOutOfMemory(ctx);
            return false;
        }
        total_out_bytes += n;
        return true;
    }

    JSValue make_result(JSContext* ctx, const QjsByteBuffer& output, bool ended,
                        size_t consumed = 0, bool has_more = false) {
        workerlet::qjs::JsValueGuard obj(ctx, JS_NewObject(ctx));
        if (obj.is_exception())
            return JS_EXCEPTION;
        JSValue ab = make_arraybuffer(ctx, output.data(), output.size());
        if (JS_IsException(ab)) {
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueStr(ctx, obj.get(), "buf", ab, JS_PROP_C_W_E) < 0 ||
            JS_DefinePropertyValueStr(ctx, obj.get(), "bytesWritten",
                                      JS_NewInt64(ctx, static_cast<int64_t>(bytes_written)),
                                      JS_PROP_C_W_E) < 0 ||
            JS_DefinePropertyValueStr(ctx, obj.get(), "ended", JS_NewBool(ctx, ended),
                                      JS_PROP_C_W_E) < 0 ||
            JS_DefinePropertyValueStr(ctx, obj.get(), "consumed",
                                      JS_NewInt64(ctx, static_cast<int64_t>(consumed)),
                                      JS_PROP_C_W_E) < 0 ||
            JS_DefinePropertyValueStr(ctx, obj.get(), "hasMore", JS_NewBool(ctx, has_more),
                                      JS_PROP_C_W_E) < 0) {
            return JS_EXCEPTION;
        }
        return obj.release();
    }

    JSValue process_zlib(JSContext* ctx, const uint8_t* input, size_t input_len, int flush_flag,
                         size_t max_step_bytes) {
        JSValue err = JS_UNDEFINED;
        QjsByteBuffer output(rt);
        uint8_t chunk[kChunkBytes];
        // PR32-R2-P0-4: Always clear zstrm I/O pointers on every exit path so subsequent
        // deflateParams() never writes through a dangling stack buffer pointer.
        struct ZStreamIoResetGuard {
            z_stream* s;
            ~ZStreamIoResetGuard() {
                s->next_in = Z_NULL;
                s->avail_in = 0;
                s->next_out = Z_NULL;
                s->avail_out = 0;
            }
        } io_guard{&zstrm};

        if (z_is_deflate) {
            if (stream_ended)
                return make_result(ctx, output, true, input_len, false);
            size_t pos = 0;
            bool has_more = false;
            while (true) {
                const size_t want =
                    max_step_bytes > 0
                        ? std::min<size_t>(sizeof(chunk), max_step_bytes - output.size())
                        : sizeof(chunk);
                const uInt step_in = static_cast<uInt>(
                    std::min<size_t>(input_len - pos, std::numeric_limits<uInt>::max()));
                const int step_flush = (pos + step_in == input_len) ? flush_flag : Z_NO_FLUSH;
                zstrm.next_in = (step_in > 0 && input) ? const_cast<Bytef*>(input + pos) : Z_NULL;
                zstrm.avail_in = step_in;
                zstrm.next_out = chunk;
                zstrm.avail_out = static_cast<uInt>(want);
                const uInt before_in = zstrm.avail_in;
                const int rc = deflate(&zstrm, step_flush);
                const size_t consumed = static_cast<size_t>(before_in - zstrm.avail_in);
                pos += consumed;
                bytes_written += consumed;
                const size_t produced = want - zstrm.avail_out;
                if (rc != Z_OK && rc != Z_STREAM_END && rc != Z_BUF_ERROR) {
                    return throw_coded_error(ctx, zlib_err_code_str(rc),
                                             zstrm.msg ? zstrm.msg : "deflate failed", false, rc,
                                             true);
                }
                if (!append_quota_checked(output, chunk, produced, ctx, &err))
                    return err;
                if (rc == Z_STREAM_END) {
                    stream_ended = true;
                    break;
                }
                if (max_step_bytes > 0 && output.size() >= max_step_bytes) {
                    has_more =
                        (pos < input_len) || (zstrm.avail_out == 0) || (step_flush == Z_FINISH);
                    break;
                }
                if (step_flush == Z_FINISH) {
                    if (rc == Z_BUF_ERROR && produced == 0 && consumed == 0) {
                        stream_ended = true;
                        break;
                    }
                    continue;
                }
                if (pos == input_len && zstrm.avail_out > 0)
                    break;
                if (pos == input_len && produced == 0 && rc == Z_BUF_ERROR)
                    break;
            }
            return make_result(ctx, output, stream_ended, pos, has_more);
        }

        // ---- zlib Decompression (Inflate / InflateRaw / Gunzip / Unzip) ----
        if (stream_ended)
            return make_result(ctx, output, true, input_len, false);
        if (!saw_input && input_len == 0 && flush_flag == Z_FINISH) {
            stream_ended = true;
            return make_result(ctx, output, true, 0, false);
        }
        if (input_len > 0) {
            if (mode == kModeUnzip && sniff_len < 2) {
                size_t i = 0;
                while (sniff_len < 2 && i < input_len) {
                    sniff_bytes[sniff_len++] = input[i++];
                }
                if (sniff_len == 2) {
                    unzip_is_gzip = (sniff_bytes[0] == 0x1f && sniff_bytes[1] == 0x8b);
                }
            }
            saw_input = true;
        }

        const bool is_gzip_mode = (mode == kModeGunzip) || (mode == kModeUnzip && unzip_is_gzip);

        // Prepend buffered single 0x1f byte if awaiting concatenated gzip member.
        QjsByteBuffer combined(rt);
        const uint8_t* in_ptr = input;
        size_t in_len = input_len;
        size_t prepended = 0;
        if (has_pending_magic) {
            uint8_t m = pending_magic;
            has_pending_magic = false;
            if (!combined.append(&m, 1) || (input_len > 0 && !combined.append(input, input_len))) {
                has_pending_magic = true;
                return JS_ThrowOutOfMemory(ctx);
            }
            in_ptr = combined.data();
            in_len = combined.size();
            prepended = 1;
        }

        size_t pos = 0;
        bool has_more = false;
        while (true) {
            if (awaiting_next_gzip) {
                const size_t rem = in_len - pos;
                if (rem == 0) {
                    if (flush_flag == Z_FINISH)
                        stream_ended = true;
                    break;
                }
                if (rem == 1 && in_ptr[pos] == 0x1f && flush_flag != Z_FINISH) {
                    pending_magic = 0x1f;
                    has_pending_magic = true;
                    pos += 1;
                    break;
                }
                if (rem >= 2 && in_ptr[pos] == 0x1f && in_ptr[pos + 1] == 0x8b) {
                    if (inflateReset(&zstrm) != Z_OK) {
                        return throw_coded_error(ctx, "Z_STREAM_ERROR", "inflateReset failed",
                                                 false, Z_STREAM_ERROR, true);
                    }
                    awaiting_next_gzip = false;
                } else {
                    // Trailing non-gzip garbage after complete gzip member: ignore cleanly.
                    stream_ended = true;
                    break;
                }
            }

            const size_t want =
                max_step_bytes > 0 ? std::min<size_t>(sizeof(chunk), max_step_bytes - output.size())
                                   : sizeof(chunk);
            const uInt step_in =
                static_cast<uInt>(std::min<size_t>(in_len - pos, std::numeric_limits<uInt>::max()));
            zstrm.next_in = (step_in > 0 && in_ptr) ? const_cast<Bytef*>(in_ptr + pos) : Z_NULL;
            zstrm.avail_in = step_in;
            zstrm.next_out = chunk;
            zstrm.avail_out = static_cast<uInt>(want);
            const uInt before_in = zstrm.avail_in;
            int rc = inflate(&zstrm, flush_flag);
            const size_t consumed = static_cast<size_t>(before_in - zstrm.avail_in);
            pos += consumed;
            bytes_written += consumed;
            const size_t produced = want - zstrm.avail_out;

            if (rc == Z_NEED_DICT) {
                if (dictionary.size() == 0) {
                    return throw_coded_error(ctx, "Z_NEED_DICT", "Missing dictionary", false,
                                             Z_NEED_DICT, true);
                }
                const int drc = inflateSetDictionary(&zstrm, dictionary.data(),
                                                     static_cast<uInt>(dictionary.size()));
                if (drc != Z_OK) {
                    return throw_coded_error(ctx, "Z_DATA_ERROR", "Bad dictionary", false,
                                             Z_DATA_ERROR, true);
                }
                continue;
            }

            if (rc != Z_OK && rc != Z_STREAM_END && rc != Z_BUF_ERROR) {
                const char* msg = zstrm.msg ? zstrm.msg : "invalid compressed data";
                return throw_coded_error(ctx, zlib_err_code_str(rc), msg, false, rc, true);
            }
            if (!append_quota_checked(output, chunk, produced, ctx, &err))
                return err;

            if (rc == Z_STREAM_END) {
                if (is_gzip_mode) {
                    awaiting_next_gzip = true;
                    if (max_step_bytes > 0 && output.size() >= max_step_bytes) {
                        has_more = (pos < in_len) || (flush_flag == Z_FINISH);
                        break;
                    }
                    if (pos < in_len)
                        continue;
                    if (flush_flag == Z_FINISH)
                        stream_ended = true;
                    break;
                }
                stream_ended = true;
                break;
            }

            if (max_step_bytes > 0 && output.size() >= max_step_bytes) {
                has_more = (pos < in_len) || (zstrm.avail_out == 0) || (flush_flag == Z_FINISH);
                break;
            }

            if (pos >= in_len && zstrm.avail_out > 0) {
                if (flush_flag == Z_FINISH && !awaiting_next_gzip && !stream_ended) {
                    return throw_coded_error(ctx, "Z_BUF_ERROR", "unexpected end of file", false,
                                             Z_BUF_ERROR, true);
                }
                break;
            }
            if (consumed == 0 && produced == 0) {
                if (flush_flag == Z_FINISH && !awaiting_next_gzip && !stream_ended) {
                    return throw_coded_error(ctx, "Z_BUF_ERROR", "unexpected end of file", false,
                                             Z_BUF_ERROR, true);
                }
                break;
            }
        }
        size_t input_consumed = 0;
        if (prepended > 0) {
            if (pos == 0) {
                has_pending_magic = true;
                input_consumed = 0;
            } else {
                input_consumed = pos - prepended;
            }
        } else {
            input_consumed = pos;
        }
        return make_result(ctx, output, stream_ended, input_consumed, has_more);
    }

    JSValue process_brotli(JSContext* ctx, const uint8_t* input, size_t input_len, int flush_flag,
                           size_t max_step_bytes) {
        JSValue err = JS_UNDEFINED;
        QjsByteBuffer output(rt);
        uint8_t chunk[kChunkBytes];

        if (mode == kModeBrotliCompress) {
            if (stream_ended)
                return make_result(ctx, output, true, input_len, false);
            const BrotliEncoderOperation op = static_cast<BrotliEncoderOperation>(flush_flag);
            size_t avail_in = input_len;
            const uint8_t* next_in = input;
            bool has_more = false;
            while (true) {
                const size_t want =
                    max_step_bytes > 0
                        ? std::min<size_t>(sizeof(chunk), max_step_bytes - output.size())
                        : sizeof(chunk);
                size_t avail_out = want;
                uint8_t* next_out = chunk;
                const size_t before_in = avail_in;
                const BROTLI_BOOL ok = BrotliEncoderCompressStream(br_enc, op, &avail_in, &next_in,
                                                                   &avail_out, &next_out, nullptr);
                bytes_written += (before_in - avail_in);
                if (!ok) {
                    return throw_coded_error(ctx, "ERR_BROTLI_COMPRESSION_FAILED",
                                             "Brotli compression failed");
                }
                const size_t produced = want - avail_out;
                if (!append_quota_checked(output, chunk, produced, ctx, &err))
                    return err;
                if (BrotliEncoderIsFinished(br_enc)) {
                    stream_ended = true;
                    break;
                }
                if (max_step_bytes > 0 && output.size() >= max_step_bytes) {
                    has_more = (avail_in > 0) || BrotliEncoderHasMoreOutput(br_enc) ||
                               (op == BROTLI_OPERATION_FINISH);
                    break;
                }
                if (avail_in == 0 && avail_out > 0 && !BrotliEncoderHasMoreOutput(br_enc)) {
                    if (op == BROTLI_OPERATION_FINISH)
                        continue;
                    break;
                }
            }
            return make_result(ctx, output, stream_ended, input_len - avail_in, has_more);
        }

        // Brotli Decompress
        if (stream_ended)
            return make_result(ctx, output, true, input_len, false);
        if (!saw_input && input_len == 0 && flush_flag == BROTLI_OPERATION_FINISH) {
            stream_ended = true;
            return make_result(ctx, output, true, 0, false);
        }
        if (input_len > 0)
            saw_input = true;
        size_t avail_in = input_len;
        const uint8_t* next_in = input;
        bool has_more = false;
        while (true) {
            const size_t want =
                max_step_bytes > 0 ? std::min<size_t>(sizeof(chunk), max_step_bytes - output.size())
                                   : sizeof(chunk);
            size_t avail_out = want;
            uint8_t* next_out = chunk;
            const size_t before_in = avail_in;
            const BrotliDecoderResult res = BrotliDecoderDecompressStream(
                br_dec, &avail_in, &next_in, &avail_out, &next_out, nullptr);
            bytes_written += (before_in - avail_in);
            const size_t produced = want - avail_out;
            if (!append_quota_checked(output, chunk, produced, ctx, &err))
                return err;
            if (res == BROTLI_DECODER_RESULT_SUCCESS) {
                stream_ended = true;
                break;
            }
            if (res == BROTLI_DECODER_RESULT_ERROR) {
                const BrotliDecoderErrorCode ec = BrotliDecoderGetErrorCode(br_dec);
                const char* msg = BrotliDecoderErrorString(ec);
                return throw_coded_error(ctx, "ERR_BROTLI_DECOMPRESSION_FAILED",
                                         msg ? msg : "Brotli decompression failed", false,
                                         static_cast<int32_t>(ec), true);
            }
            if (res == BROTLI_DECODER_RESULT_NEEDS_MORE_INPUT) {
                if (flush_flag == BROTLI_OPERATION_FINISH) {
                    return throw_coded_error(ctx, "ERR_BROTLI_DECOMPRESSION_FAILED",
                                             "unexpected end of file");
                }
                break;
            }
            // BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT
            if (max_step_bytes > 0 && output.size() >= max_step_bytes) {
                has_more = true;
                break;
            }
        }
        return make_result(ctx, output, stream_ended, input_len - avail_in, has_more);
    }

    JSValue process_zstd(JSContext* ctx, const uint8_t* input, size_t input_len, int flush_flag,
                         size_t max_step_bytes) {
        JSValue err = JS_UNDEFINED;
        QjsByteBuffer output(rt);
        uint8_t chunk[kChunkBytes];

        if (mode == kModeZstdCompress) {
            if (stream_ended)
                return make_result(ctx, output, true, input_len, false);
            const ZSTD_EndDirective op = static_cast<ZSTD_EndDirective>(flush_flag);
            ZSTD_inBuffer in_buf{input, input_len, 0};
            bool has_more = false;
            while (true) {
                const size_t want =
                    max_step_bytes > 0
                        ? std::min<size_t>(sizeof(chunk), max_step_bytes - output.size())
                        : sizeof(chunk);
                ZSTD_outBuffer out_buf{chunk, want, 0};
                const size_t before_pos = in_buf.pos;
                const size_t rc = ZSTD_compressStream2(zstd_cctx, &out_buf, &in_buf, op);
                bytes_written += (in_buf.pos - before_pos);
                if (ZSTD_isError(rc)) {
                    const ZSTD_ErrorCode ec = ZSTD_getErrorCode(rc);
                    return throw_coded_error(ctx, zstd_err_code_str(ec), ZSTD_getErrorName(rc),
                                             false, static_cast<int32_t>(ec), true);
                }
                if (!append_quota_checked(output, chunk, out_buf.pos, ctx, &err))
                    return err;
                if (op == ZSTD_e_end && rc == 0) {
                    stream_ended = true;
                    break;
                }
                if (max_step_bytes > 0 && output.size() >= max_step_bytes) {
                    has_more = (in_buf.pos < in_buf.size) || (out_buf.pos == want) ||
                               (op != ZSTD_e_continue && rc > 0);
                    break;
                }
                if (op == ZSTD_e_continue && in_buf.pos == in_buf.size &&
                    out_buf.pos < out_buf.size) {
                    break;
                }
                if (op == ZSTD_e_flush && rc == 0 && in_buf.pos == in_buf.size) {
                    break;
                }
            }
            return make_result(ctx, output, stream_ended, in_buf.pos, has_more);
        }

        // Zstd Decompress
        if (stream_ended)
            return make_result(ctx, output, true, input_len, false);
        if (input_len == 0 && flush_flag == ZSTD_e_end && (!saw_input || zstd_last_rc == 0)) {
            stream_ended = true;
            return make_result(ctx, output, true, 0, false);
        }
        if (input_len > 0)
            saw_input = true;
        ZSTD_inBuffer in_buf{input, input_len, 0};
        bool has_more = false;
        while (true) {
            const size_t want =
                max_step_bytes > 0 ? std::min<size_t>(sizeof(chunk), max_step_bytes - output.size())
                                   : sizeof(chunk);
            ZSTD_outBuffer out_buf{chunk, want, 0};
            const size_t before_pos = in_buf.pos;
            const size_t rc = ZSTD_decompressStream(zstd_dctx, &out_buf, &in_buf);
            bytes_written += (in_buf.pos - before_pos);
            if (ZSTD_isError(rc)) {
                const ZSTD_ErrorCode ec = ZSTD_getErrorCode(rc);
                return throw_coded_error(ctx, zstd_err_code_str(ec), ZSTD_getErrorName(rc), false,
                                         static_cast<int32_t>(ec), true);
            }
            if (in_buf.pos > before_pos || out_buf.pos > 0 || rc == 0) {
                zstd_last_rc = rc;
            }
            if (!append_quota_checked(output, chunk, out_buf.pos, ctx, &err))
                return err;
            if (max_step_bytes > 0 && output.size() >= max_step_bytes) {
                has_more = (in_buf.pos < in_buf.size) || (out_buf.pos == want) ||
                           (flush_flag == ZSTD_e_end && zstd_last_rc != 0);
                break;
            }
            if (in_buf.pos >= in_buf.size && out_buf.pos < out_buf.size) {
                break;
            }
            if (in_buf.pos == before_pos && out_buf.pos == 0) {
                break;
            }
        }
        if (!has_more && flush_flag == ZSTD_e_end) {
            if (zstd_last_rc != 0) {
                return throw_coded_error(ctx, "ZSTD_error_corruption_detected",
                                         "unexpected end of file");
            }
            stream_ended = true;
        }
        return make_result(ctx, output, stream_ended, in_buf.pos, has_more);
    }

    JSValue process(JSContext* ctx, const uint8_t* input, size_t input_len, int flush_flag,
                    size_t max_step_bytes = 0) {
        if (closed) {
            QjsByteBuffer empty(rt);
            return make_result(ctx, empty, true, input_len, false);
        }
        if (mode <= kModeUnzip)
            return process_zlib(ctx, input, input_len, flush_flag, max_step_bytes);
        if (mode == kModeBrotliCompress || mode == kModeBrotliDecompress)
            return process_brotli(ctx, input, input_len, flush_flag, max_step_bytes);
        return process_zstd(ctx, input, input_len, flush_flag, max_step_bytes);
    }
};

void zlib_stream_finalizer(JSRuntime*, JSValue val) {
    auto* st = static_cast<ZlibStreamState*>(JS_GetOpaque(val, g_zlib_stream_class_id));
    delete st;
}

JSValue js_zlib_stream_create(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "zlibStreamCreate requires mode and options");
    int32_t mode = -1;
    if (JS_ToInt32(ctx, &mode, argv[0]) < 0 || mode < 0 || mode > kModeZstdDecompress) {
        return JS_ThrowRangeError(ctx, "invalid zlib mode");
    }

    JSRuntime* rt = JS_GetRuntime(ctx);
    auto* st = new (std::nothrow) ZlibStreamState(rt);
    if (!st)
        return JS_ThrowOutOfMemory(ctx);
    st->mode = mode;

    if (JS_IsObject(argv[1])) {
        auto read_i32 = [&](const char* key, int* dst) {
            JSValue v = JS_GetPropertyStr(ctx, argv[1], key);
            if (JS_IsNumber(v)) {
                int32_t n = 0;
                if (JS_ToInt32(ctx, &n, v) == 0)
                    *dst = n;
            }
            JS_FreeValue(ctx, v);
        };
        read_i32("level", &st->level);
        read_i32("windowBits", &st->window_bits);
        read_i32("memLevel", &st->mem_level);
        read_i32("strategy", &st->strategy);

        JSValue mol_v = JS_GetPropertyStr(ctx, argv[1], "maxOutputLength");
        if (JS_IsNumber(mol_v)) {
            int64_t m = 0;
            if (JS_ToInt64(ctx, &m, mol_v) == 0 && m >= 0) {
                st->max_output = static_cast<uint32_t>(
                    std::min<uint64_t>(static_cast<uint64_t>(m), kHardMaxOutputBytes));
            }
        }
        JS_FreeValue(ctx, mol_v);

        JSValue pss_v = JS_GetPropertyStr(ctx, argv[1], "pledgedSrcSize");
        if (JS_IsNumber(pss_v)) {
            int64_t ps = -1;
            if (JS_ToInt64(ctx, &ps, pss_v) == 0 && ps >= 0) {
                st->pledged_src_size = ps;
            }
        }
        JS_FreeValue(ctx, pss_v);

        JSValue dict_v = JS_GetPropertyStr(ctx, argv[1], "dictionary");
        if (!JS_IsUndefined(dict_v) && !JS_IsNull(dict_v)) {
            const uint8_t* dp = nullptr;
            size_t dlen = 0;
            if (get_bytes_view(ctx, dict_v, &dp, &dlen) && dp && dlen > 0) {
                if (!st->dictionary.append(dp, dlen)) {
                    JS_FreeValue(ctx, dict_v);
                    delete st;
                    return JS_ThrowOutOfMemory(ctx);
                }
            }
        }
        JS_FreeValue(ctx, dict_v);

        JSValue params_v = JS_GetPropertyStr(ctx, argv[1], "paramsPairs");
        if (JS_IsArray(params_v)) {
            JSValue len_v = JS_GetPropertyStr(ctx, params_v, "length");
            uint32_t plen = 0;
            (void)JS_ToUint32(ctx, &plen, len_v);
            JS_FreeValue(ctx, len_v);
            for (uint32_t i = 0; i + 1 < plen && st->params_count < 64; i += 2) {
                JSValue kv = JS_GetPropertyUint32(ctx, params_v, i);
                JSValue vv = JS_GetPropertyUint32(ctx, params_v, i + 1);
                int32_t k = 0, v = 0;
                if (JS_ToInt32(ctx, &k, kv) == 0 && JS_ToInt32(ctx, &v, vv) == 0) {
                    st->params_buf[st->params_count++] = {k, v};
                }
                JS_FreeValue(ctx, kv);
                JS_FreeValue(ctx, vv);
            }
        }
        JS_FreeValue(ctx, params_v);
    }

    JSValue err = JS_UNDEFINED;
    if (!st->init_codec(ctx, &err)) {
        delete st;
        return err;
    }

    JSValue obj = JS_NewObjectClass(ctx, g_zlib_stream_class_id);
    if (JS_IsException(obj)) {
        delete st;
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, st);
    return obj;
}

JSValue js_zlib_stream_process(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 3)
        return JS_ThrowTypeError(ctx, "zlibStreamProcess requires handle, input, and flush");
    auto* st = static_cast<ZlibStreamState*>(JS_GetOpaque2(ctx, argv[0], g_zlib_stream_class_id));
    if (!st)
        return JS_EXCEPTION;
    // R-06: Coerce all scalar arguments BEFORE extracting raw byte pointers from
    // argv[1] so user valueOf() callbacks cannot detach argv[1]'s ArrayBuffer.
    int32_t flush_flag = 0;
    if (JS_ToInt32(ctx, &flush_flag, argv[2]) < 0)
        return JS_EXCEPTION;
    size_t max_step_bytes = 0;
    if (argc >= 4 && !JS_IsUndefined(argv[3]) && !JS_IsNull(argv[3])) {
        int64_t ms = 0;
        if (JS_ToInt64(ctx, &ms, argv[3]) < 0)
            return JS_EXCEPTION;
        if (ms > 0)
            max_step_bytes = static_cast<size_t>(std::min<int64_t>(ms, kHardMaxOutputBytes));
    }
    const uint8_t* input = nullptr;
    size_t input_len = 0;
    if (!JS_IsNull(argv[1]) && !JS_IsUndefined(argv[1])) {
        if (!get_bytes_view(ctx, argv[1], &input, &input_len)) {
            return JS_ThrowTypeError(ctx, "zlib input must be a byte view");
        }
    }
    return st->process(ctx, input, input_len, flush_flag, max_step_bytes);
}

JSValue js_zlib_stream_params(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 3)
        return JS_ThrowTypeError(ctx, "zlibStreamParams requires handle, level, strategy");
    auto* st = static_cast<ZlibStreamState*>(JS_GetOpaque2(ctx, argv[0], g_zlib_stream_class_id));
    if (!st)
        return JS_EXCEPTION;
    int32_t level = -1, strategy = 0;
    if (JS_ToInt32(ctx, &level, argv[1]) < 0 || JS_ToInt32(ctx, &strategy, argv[2]) < 0)
        return JS_EXCEPTION;
    if (!st->closed && st->z_init && st->z_is_deflate) {
        st->level = level;
        st->strategy = strategy;
        QjsByteBuffer output(st->rt);
        uint8_t chunk[kChunkBytes];
        struct ZStreamIoResetGuard {
            z_stream* s;
            ~ZStreamIoResetGuard() {
                s->next_in = Z_NULL;
                s->avail_in = 0;
                s->next_out = Z_NULL;
                s->avail_out = 0;
            }
        } io_guard{&st->zstrm};
        JSValue err = JS_UNDEFINED;
        while (true) {
            st->zstrm.next_in = Z_NULL;
            st->zstrm.avail_in = 0;
            st->zstrm.next_out = chunk;
            st->zstrm.avail_out = static_cast<uInt>(sizeof(chunk));
            const int rc = deflateParams(&st->zstrm, level, strategy);
            const size_t produced = sizeof(chunk) - st->zstrm.avail_out;
            if (!st->append_quota_checked(output, chunk, produced, ctx, &err))
                return err;
            if (rc == Z_OK)
                break;
            if (rc == Z_BUF_ERROR) {
                if (produced > 0)
                    continue;
                break;
            }
            return throw_coded_error(ctx, zlib_err_code_str(rc),
                                     st->zstrm.msg ? st->zstrm.msg : "deflateParams failed", false,
                                     rc, true);
        }
        return st->make_result(ctx, output, st->stream_ended);
    }
    QjsByteBuffer empty(st->rt);
    return st->make_result(ctx, empty, st->stream_ended);
}

JSValue js_zlib_stream_reset(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "zlibStreamReset requires handle");
    auto* st = static_cast<ZlibStreamState*>(JS_GetOpaque2(ctx, argv[0], g_zlib_stream_class_id));
    if (!st)
        return JS_EXCEPTION;
    JSValue err = JS_UNDEFINED;
    if (!st->reset(ctx, &err))
        return err;
    return JS_UNDEFINED;
}

JSValue js_zlib_stream_close(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "zlibStreamClose requires handle");
    auto* st = static_cast<ZlibStreamState*>(JS_GetOpaque2(ctx, argv[0], g_zlib_stream_class_id));
    if (!st)
        return JS_EXCEPTION;
    st->close_stream();
    return JS_UNDEFINED;
}

JSValue js_zlib_crc32(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "zlibCrc32 requires input");
    // R-06: Coerce `init` BEFORE extracting raw byte pointers from argv[0] so
    // user valueOf() cannot detach argv[0]'s ArrayBuffer.
    uint32_t init = 0;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (JS_ToUint32(ctx, &init, argv[1]) < 0)
            return JS_EXCEPTION;
    }
    const uint8_t* data = nullptr;
    size_t len = 0;
    if (!get_bytes_view(ctx, argv[0], &data, &len)) {
        return JS_ThrowTypeError(ctx, "crc32 input must be a byte view");
    }
    uLong crc = init;
    size_t pos = 0;
    while (pos < len) {
        const uInt step =
            static_cast<uInt>(std::min<size_t>(len - pos, std::numeric_limits<uInt>::max()));
        crc = crc32(crc, data + pos, step);
        pos += step;
    }
    return JS_NewUint32(ctx, static_cast<uint32_t>(crc));
}

} // namespace

bool install_node_zlib_natives(JSContext* ctx, JSValue native_obj) {
    JSRuntime* rt = JS_GetRuntime(ctx);
    if (g_zlib_stream_class_id == 0) {
        JS_NewClassID(rt, &g_zlib_stream_class_id);
    }
    if (!JS_IsRegisteredClass(rt, g_zlib_stream_class_id)) {
        JSClassDef def{};
        def.class_name = "NodeZlibStream";
        def.finalizer = zlib_stream_finalizer;
        JS_NewClass(rt, g_zlib_stream_class_id, &def);
    }

    struct Entry {
        const char* name;
        JSCFunction* fn;
        int argc;
    };
    const Entry entries[] = {
        {"zlibStreamCreate", js_zlib_stream_create, 2},
        {"zlibStreamProcess", js_zlib_stream_process, 4},
        {"zlibStreamParams", js_zlib_stream_params, 3},
        {"zlibStreamReset", js_zlib_stream_reset, 1},
        {"zlibStreamClose", js_zlib_stream_close, 1},
        {"zlibCrc32", js_zlib_crc32, 2},
    };
    for (const auto& e : entries) {
        if (JS_DefinePropertyValueStr(ctx, native_obj, e.name,
                                      JS_NewCFunction(ctx, e.fn, e.name, e.argc), 0) < 0) {
            return false;
        }
    }
    return true;
}

} // namespace worker
} // namespace workerlet
