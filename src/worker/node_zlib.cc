// Hardened miniz C bindings for node:zlib (ZLIB-QUOTA-01 & ZLIB-STREAM-01).
//
// Security invariants:
// 1. mz_stream.zalloc / zfree AND all intermediate output/header buffers route
//    directly through QuickJS js_malloc_rt / js_realloc_rt / js_free_rt so all
//    working memory is billed to js_heap_limit.
// 2. Compression and decompression check cumulative max_output_length on EVERY
//    mz_deflate() / mz_inflate() iteration BEFORE growing output, defeating zip
//    bombs before OOM.
// 3. Returns raw ArrayBuffers directly (never looking up mutable globalThis.Uint8Array).
// 4. Z_BLOCK (5) fails closed with ERR_ZLIB_UNSUPPORTED (miniz rejects it).
// 5. zipCreate / zipExtract are NEVER exposed.

#include "worker/node_zlib.h"

#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include <miniz.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>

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

constexpr int kZBlockFlush = 5;

constexpr uint32_t kDefaultMaxOutputBytes = 32u * 1024u * 1024u;
constexpr uint32_t kHardMaxOutputBytes = 64u * 1024u * 1024u;
constexpr size_t kChunkBytes = 16u * 1024u;
constexpr size_t kMaxGzipHeaderBytes = 64u * 1024u;

static JSClassID g_zlib_stream_class_id = 0;

void* qjs_miniz_alloc(void* opaque, size_t items, size_t size) {
    JSRuntime* rt = static_cast<JSRuntime*>(opaque);
    if (!rt || items == 0 || size == 0) {
        return nullptr;
    }
    if (items > std::numeric_limits<size_t>::max() / size) {
        return nullptr;
    }
    return js_malloc_rt(rt, items * size);
}

void qjs_miniz_free(void* opaque, void* address) {
    JSRuntime* rt = static_cast<JSRuntime*>(opaque);
    if (rt && address) {
        js_free_rt(rt, address);
    }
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
        if (n == 0) {
            return true;
        }
        if (n > std::numeric_limits<size_t>::max() - size_) {
            return false;
        }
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
            if (!next) {
                return false;
            }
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

JSValue throw_coded_error(JSContext* ctx, const char* code, const char* msg,
                          bool range_err = false) {
    if (range_err) {
        (void)JS_ThrowRangeError(ctx, "%s", msg);
        JSValue exc = JS_GetException(ctx);
        if (JS_IsObject(exc)) {
            JS_DefinePropertyValueStr(ctx, exc, "code", JS_NewString(ctx, code),
                                      JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        }
        return JS_Throw(ctx, exc);
    }
    // Use catchable Error (never JS_ThrowInternalError, which QuickJS treats as uncatchable).
    JSValue err = JS_NewError(ctx);
    if (JS_IsObject(err)) {
        JS_DefinePropertyValueStr(ctx, err, "message", JS_NewString(ctx, msg),
                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        JS_DefinePropertyValueStr(ctx, err, "code", JS_NewString(ctx, code),
                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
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
        // RA-P1-1: Detached ArrayBuffer sets ab_size = 0 and a pending TypeError.
        if (ptr == nullptr) {
            if (JS_HasException(ctx)) {
                JS_FreeValue(ctx, JS_GetException(ctx));
                return false;
            }
            if (byte_length > 0) {
                return false;
            }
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

bool is_valid_mode(int32_t mode) {
    return mode == kModeDeflate || mode == kModeInflate || mode == kModeGzip ||
           mode == kModeGunzip || mode == kModeDeflateRaw || mode == kModeInflateRaw ||
           mode == kModeUnzip;
}

bool validate_flush_flag(JSContext* ctx, int32_t flush, JSValue* out_err) {
    if (flush == kZBlockFlush) {
        *out_err =
            throw_coded_error(ctx, "ERR_ZLIB_UNSUPPORTED",
                              "Z_BLOCK flush mode is not supported in workerlet (miniz backend)");
        return false;
    }
    if (flush < MZ_NO_FLUSH || flush > MZ_FINISH) {
        *out_err = throw_coded_error(ctx, "ERR_OUT_OF_RANGE", "invalid flush value", true);
        return false;
    }
    return true;
}

// Incremental RFC 1952 gzip header parser:
//   1  => complete valid header (*header_len written)
//   0  => valid prefix, need more bytes
//  -1  => malformed header (incorrect header check)
int try_parse_gzip_header(const uint8_t* data, size_t size, size_t* header_len) {
    if (size >= 1 && data[0] != 0x1f)
        return -1;
    if (size >= 2 && data[1] != 0x8b)
        return -1;
    if (size >= 3 && data[2] != 8)
        return -1;
    if (size >= 4 && (data[3] & 0xe0u) != 0)
        return -1;
    if (size < 10)
        return 0;

    const uint8_t flg = data[3];
    size_t pos = 10;
    if (flg & 0x04u) { // FEXTRA
        if (pos + 2 > size)
            return 0;
        const uint16_t xlen = static_cast<uint16_t>(data[pos] | (data[pos + 1] << 8));
        pos += 2;
        if (pos + xlen > size)
            return 0;
        pos += xlen;
    }
    if (flg & 0x08u) { // FNAME
        while (pos < size && data[pos] != 0)
            ++pos;
        if (pos >= size)
            return 0;
        ++pos;
    }
    if (flg & 0x10u) { // FCOMMENT
        while (pos < size && data[pos] != 0)
            ++pos;
        if (pos >= size)
            return 0;
        ++pos;
    }
    if (flg & 0x02u) { // FHCRC
        if (pos + 2 > size)
            return 0;
        const uint16_t expected_hcrc = static_cast<uint16_t>(data[pos] | (data[pos + 1] << 8));
        const uint16_t actual_hcrc =
            static_cast<uint16_t>(mz_crc32(MZ_CRC32_INIT, data, pos) & 0xffffu);
        if (actual_hcrc != expected_hcrc)
            return -1;
        pos += 2;
    }
    *header_len = pos;
    return 1;
}

void write_gzip_trailer(uint8_t trailer[8], uint32_t crc, uint32_t isize) {
    trailer[0] = static_cast<uint8_t>(crc & 0xffu);
    trailer[1] = static_cast<uint8_t>((crc >> 8) & 0xffu);
    trailer[2] = static_cast<uint8_t>((crc >> 16) & 0xffu);
    trailer[3] = static_cast<uint8_t>((crc >> 24) & 0xffu);
    trailer[4] = static_cast<uint8_t>(isize & 0xffu);
    trailer[5] = static_cast<uint8_t>((isize >> 8) & 0xffu);
    trailer[6] = static_cast<uint8_t>((isize >> 16) & 0xffu);
    trailer[7] = static_cast<uint8_t>((isize >> 24) & 0xffu);
}

// ---- ZLIB-STREAM-01: Stateful mz_stream Incremental Engine ----
struct ZlibStreamState {
    enum class DecompPhase {
        kSniffUnzip,
        kGzipHeader,
        kInflate,
        kGzipTrailer,
        kDone,
    };

    JSRuntime* rt = nullptr;
    int initial_mode = kModeDeflate;
    int active_mode = kModeDeflate;
    int level = MZ_DEFAULT_COMPRESSION;
    int strategy = MZ_DEFAULT_STRATEGY;
    uint32_t max_output = kDefaultMaxOutputBytes;
    uint64_t total_out_bytes = 0;

    mz_stream strm;
    bool initialized = false;
    bool is_compress = false;
    bool closed = false;
    bool stream_ended = false;
    bool saw_input = false;

    // Gzip compress state
    bool gzip_header_emitted = false;
    bool gzip_trailer_emitted = false;
    uint32_t gzip_crc = MZ_CRC32_INIT;
    uint32_t gzip_isize = 0;

    // Decompress state
    DecompPhase phase = DecompPhase::kInflate;
    uint8_t sniff_buf[2] = {0, 0};
    size_t sniff_len = 0;
    QjsByteBuffer header_buf;
    uint8_t trailer_buf[8] = {0};
    size_t trailer_len = 0;
    uint32_t member_crc = MZ_CRC32_INIT;
    uint32_t member_isize = 0;

    explicit ZlibStreamState(JSRuntime* runtime) : rt(runtime), header_buf(runtime) {
        std::memset(&strm, 0, sizeof(strm));
    }

    ~ZlibStreamState() { close_stream(); }

    void close_stream() {
        if (initialized) {
            if (is_compress) {
                mz_deflateEnd(&strm);
            } else {
                mz_inflateEnd(&strm);
            }
            initialized = false;
        }
        header_buf.release();
        closed = true;
    }

    bool init_codec(int mode, int lvl, int strat, uint32_t max_out, JSContext* ctx,
                    JSValue* out_err) {
        initial_mode = mode;
        active_mode = mode;
        level = lvl;
        strategy = strat;
        max_output = max_out;
        is_compress = (mode == kModeDeflate || mode == kModeGzip || mode == kModeDeflateRaw);
        total_out_bytes = 0;
        closed = false;
        stream_ended = false;
        saw_input = false;
        gzip_header_emitted = false;
        gzip_trailer_emitted = false;
        gzip_crc = MZ_CRC32_INIT;
        gzip_isize = 0;
        sniff_len = 0;
        header_buf.clear();
        trailer_len = 0;
        member_crc = MZ_CRC32_INIT;
        member_isize = 0;

        std::memset(&strm, 0, sizeof(strm));
        strm.zalloc = qjs_miniz_alloc;
        strm.zfree = qjs_miniz_free;
        strm.opaque = rt;

        if (is_compress) {
            const int wbits =
                (mode == kModeDeflate) ? MZ_DEFAULT_WINDOW_BITS : -MZ_DEFAULT_WINDOW_BITS;
            if (mz_deflateInit2(&strm, level, MZ_DEFLATED, wbits, 9, strategy) != MZ_OK) {
                *out_err = throw_coded_error(ctx, "ERR_ZLIB_INITIALIZATION_FAILED",
                                             "failed to initialize deflate stream");
                return false;
            }
            initialized = true;
            return true;
        }

        if (mode == kModeUnzip) {
            phase = DecompPhase::kSniffUnzip;
            initialized = false;
            return true;
        }
        if (mode == kModeGunzip) {
            phase = DecompPhase::kGzipHeader;
            initialized = false;
            return true;
        }
        const int wbits = (mode == kModeInflate) ? MZ_DEFAULT_WINDOW_BITS : -MZ_DEFAULT_WINDOW_BITS;
        if (mz_inflateInit2(&strm, wbits) != MZ_OK) {
            *out_err = throw_coded_error(ctx, "ERR_ZLIB_INITIALIZATION_FAILED",
                                         "failed to initialize inflate stream");
            return false;
        }
        initialized = true;
        phase = DecompPhase::kInflate;
        return true;
    }

    bool init_inflate_if_needed(int wbits, JSContext* ctx, JSValue* out_err) {
        if (initialized) {
            if (mz_inflateReset(&strm) != MZ_OK) {
                *out_err = throw_coded_error(ctx, "ERR_ZLIB_INITIALIZATION_FAILED",
                                             "failed to reset inflate stream");
                return false;
            }
            return true;
        }
        std::memset(&strm, 0, sizeof(strm));
        strm.zalloc = qjs_miniz_alloc;
        strm.zfree = qjs_miniz_free;
        strm.opaque = rt;
        if (mz_inflateInit2(&strm, wbits) != MZ_OK) {
            *out_err = throw_coded_error(ctx, "ERR_ZLIB_INITIALIZATION_FAILED",
                                         "failed to initialize inflate stream");
            return false;
        }
        initialized = true;
        return true;
    }

    bool reset(JSContext* ctx, JSValue* out_err) {
        if (closed) {
            return true;
        }
        total_out_bytes = 0;
        stream_ended = false;
        saw_input = false;
        gzip_header_emitted = false;
        gzip_trailer_emitted = false;
        gzip_crc = MZ_CRC32_INIT;
        gzip_isize = 0;
        sniff_len = 0;
        header_buf.clear();
        trailer_len = 0;
        member_crc = MZ_CRC32_INIT;
        member_isize = 0;

        if (is_compress) {
            if (initialized && mz_deflateReset(&strm) != MZ_OK) {
                *out_err = throw_coded_error(ctx, "ERR_ZLIB_INITIALIZATION_FAILED",
                                             "failed to reset deflate stream");
                return false;
            }
            return true;
        }

        if (initial_mode == kModeUnzip) {
            if (initialized) {
                mz_inflateEnd(&strm);
                initialized = false;
            }
            active_mode = kModeUnzip;
            phase = DecompPhase::kSniffUnzip;
            return true;
        }
        if (initial_mode == kModeGunzip) {
            active_mode = kModeGunzip;
            phase = DecompPhase::kGzipHeader;
            if (initialized && mz_inflateReset(&strm) != MZ_OK) {
                *out_err = throw_coded_error(ctx, "ERR_ZLIB_INITIALIZATION_FAILED",
                                             "failed to reset inflate stream");
                return false;
            }
            return true;
        }
        active_mode = initial_mode;
        phase = DecompPhase::kInflate;
        if (initialized && mz_inflateReset(&strm) != MZ_OK) {
            *out_err = throw_coded_error(ctx, "ERR_ZLIB_INITIALIZATION_FAILED",
                                         "failed to reset inflate stream");
            return false;
        }
        return true;
    }

    bool append_quota_checked(QjsByteBuffer& output, const uint8_t* data, size_t n, JSContext* ctx,
                              JSValue* out_err) {
        if (n == 0)
            return true;
        if (n > max_output || total_out_bytes > static_cast<uint64_t>(max_output) - n) {
            *out_err = throw_coded_error(
                ctx, "ERR_BUFFER_OUT_OF_BOUNDS",
                "Cannot create final Buffer. It would be larger than maxOutputLength", true);
            return false;
        }
        if (!output.append(data, n)) {
            *out_err = JS_ThrowOutOfMemory(ctx);
            return false;
        }
        total_out_bytes += n;
        return true;
    }

    JSValue process(JSContext* ctx, const uint8_t* input, size_t input_len, int flush_flag) {
        JSValue err = JS_UNDEFINED;
        if (!validate_flush_flag(ctx, flush_flag, &err)) {
            return err;
        }
        if (closed) {
            return make_arraybuffer(ctx, nullptr, 0);
        }
        if (input_len > 0) {
            saw_input = true;
        }
        QjsByteBuffer output(rt);
        uint8_t chunk[kChunkBytes];

        if (is_compress) {
            if (stream_ended) {
                return make_arraybuffer(ctx, nullptr, 0);
            }
            const bool is_gzip = (active_mode == kModeGzip);
            if (is_gzip && !gzip_header_emitted) {
                static constexpr uint8_t kGzipHeader[10] = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 3};
                if (!append_quota_checked(output, kGzipHeader, sizeof(kGzipHeader), ctx, &err)) {
                    return err;
                }
                gzip_header_emitted = true;
            }
            if (is_gzip && input_len > 0 && input) {
                gzip_crc = static_cast<uint32_t>(mz_crc32(gzip_crc, input, input_len));
                gzip_isize = static_cast<uint32_t>((gzip_isize + input_len) & 0xffffffffu);
            }

            size_t remaining_in = input_len;
            while (true) {
                const unsigned int step_in = static_cast<unsigned int>(
                    std::min<size_t>(remaining_in, std::numeric_limits<unsigned int>::max()));
                const int step_flush = (remaining_in == step_in) ? flush_flag : MZ_NO_FLUSH;
                strm.next_in =
                    (step_in > 0 && input) ? (input + (input_len - remaining_in)) : nullptr;
                strm.avail_in = step_in;
                strm.next_out = chunk;
                strm.avail_out = static_cast<unsigned int>(sizeof(chunk));
                const unsigned int before_in = strm.avail_in;
                const int status = mz_deflate(&strm, step_flush);
                const size_t consumed = static_cast<size_t>(before_in - strm.avail_in);
                remaining_in -= consumed;
                const size_t produced = sizeof(chunk) - strm.avail_out;
                if (status != MZ_OK && status != MZ_STREAM_END && status != MZ_BUF_ERROR) {
                    return throw_coded_error(ctx, "Z_DATA_ERROR", "deflate failed");
                }
                if (!append_quota_checked(output, chunk, produced, ctx, &err)) {
                    return err;
                }
                if (status == MZ_STREAM_END) {
                    stream_ended = true;
                    break;
                }
                if (step_flush == MZ_FINISH) {
                    if (status == MZ_BUF_ERROR && produced == 0 && consumed == 0) {
                        stream_ended = true;
                        break;
                    }
                    continue;
                }
                if (remaining_in == 0 && strm.avail_out > 0) {
                    break;
                }
                if (remaining_in == 0 && produced == 0 && status == MZ_BUF_ERROR) {
                    break;
                }
            }

            if (is_gzip && stream_ended && !gzip_trailer_emitted) {
                uint8_t trailer[8];
                write_gzip_trailer(trailer, gzip_crc, gzip_isize);
                if (!append_quota_checked(output, trailer, sizeof(trailer), ctx, &err)) {
                    return err;
                }
                gzip_trailer_emitted = true;
            }
            return make_arraybuffer(ctx, output.data(), output.size());
        }

        // ---- Decompression streaming state machine ----
        if (!saw_input && input_len == 0 && flush_flag == MZ_FINISH) {
            return make_arraybuffer(ctx, nullptr, 0);
        }

        size_t pos = 0;
        while (pos < input_len || phase == DecompPhase::kInflate) {
            if (phase == DecompPhase::kDone) {
                break;
            }

            if (phase == DecompPhase::kSniffUnzip) {
                while (sniff_len < 2 && pos < input_len) {
                    sniff_buf[sniff_len++] = input[pos++];
                }
                if (sniff_len < 2 && flush_flag != MZ_FINISH) {
                    break;
                }
                if (sniff_len == 0) {
                    break;
                }
                if (sniff_len >= 2 && sniff_buf[0] == 0x1f && sniff_buf[1] == 0x8b) {
                    active_mode = kModeGunzip;
                    phase = DecompPhase::kGzipHeader;
                    if (!header_buf.append(sniff_buf, sniff_len)) {
                        return JS_ThrowOutOfMemory(ctx);
                    }
                    sniff_len = 0;
                    continue;
                }
                active_mode = kModeInflate;
                phase = DecompPhase::kInflate;
                if (!init_inflate_if_needed(MZ_DEFAULT_WINDOW_BITS, ctx, &err)) {
                    return err;
                }
                // Feed sniffed bytes into inflate first.
                strm.next_in = sniff_buf;
                strm.avail_in = static_cast<unsigned int>(sniff_len);
                while (strm.avail_in > 0) {
                    strm.next_out = chunk;
                    strm.avail_out = static_cast<unsigned int>(sizeof(chunk));
                    const unsigned int before_in = strm.avail_in;
                    const int inflate_flush =
                        (flush_flag == MZ_SYNC_FLUSH || flush_flag == MZ_FULL_FLUSH) ? MZ_SYNC_FLUSH
                                                                                     : MZ_NO_FLUSH;
                    const int status = mz_inflate(&strm, inflate_flush);
                    const size_t consumed = static_cast<size_t>(before_in - strm.avail_in);
                    const size_t produced = sizeof(chunk) - strm.avail_out;
                    if (status != MZ_OK && status != MZ_STREAM_END && status != MZ_BUF_ERROR) {
                        return throw_coded_error(ctx, "Z_DATA_ERROR",
                                                 "inflate failed: invalid compressed data");
                    }
                    if (!append_quota_checked(output, chunk, produced, ctx, &err)) {
                        return err;
                    }
                    if (status == MZ_STREAM_END) {
                        phase = DecompPhase::kDone;
                        stream_ended = true;
                        break;
                    }
                    if (consumed == 0 && produced == 0) {
                        break;
                    }
                }
                sniff_len = 0;
                if (phase == DecompPhase::kDone) {
                    break;
                }
                continue;
            }

            if (phase == DecompPhase::kGzipHeader) {
                if (pos < input_len) {
                    stream_ended = false;
                }
                // Feed bytes incrementally until RFC 1952 header completes.
                size_t hdr_len = 0;
                int hdr_res = try_parse_gzip_header(header_buf.data(), header_buf.size(), &hdr_len);
                while (hdr_res == 0 && pos < input_len) {
                    if (header_buf.size() >= kMaxGzipHeaderBytes) {
                        return throw_coded_error(ctx, "Z_DATA_ERROR", "incorrect header check");
                    }
                    const size_t step = std::min<size_t>(
                        input_len - pos,
                        std::min<size_t>(64u, kMaxGzipHeaderBytes - header_buf.size()));
                    if (!header_buf.append(input + pos, step)) {
                        return JS_ThrowOutOfMemory(ctx);
                    }
                    pos += step;
                    hdr_res = try_parse_gzip_header(header_buf.data(), header_buf.size(), &hdr_len);
                }
                if (hdr_res < 0) {
                    return throw_coded_error(ctx, "Z_DATA_ERROR", "incorrect header check");
                }
                if (hdr_res == 0) {
                    // Need more input for header.
                    if (flush_flag == MZ_FINISH && header_buf.size() > 0) {
                        return throw_coded_error(ctx, "Z_DATA_ERROR", "unexpected end of file");
                    }
                    break;
                }
                // Rewind any excess bytes appended past hdr_len back into pos!
                const size_t excess = header_buf.size() - hdr_len;
                pos -= excess;
                header_buf.clear();
                member_crc = MZ_CRC32_INIT;
                member_isize = 0;
                trailer_len = 0;
                if (!init_inflate_if_needed(-MZ_DEFAULT_WINDOW_BITS, ctx, &err)) {
                    return err;
                }
                phase = DecompPhase::kInflate;
                continue;
            }

            if (phase == DecompPhase::kGzipTrailer) {
                while (trailer_len < 8 && pos < input_len) {
                    trailer_buf[trailer_len++] = input[pos++];
                }
                if (trailer_len < 8) {
                    if (flush_flag == MZ_FINISH) {
                        return throw_coded_error(ctx, "Z_DATA_ERROR", "unexpected end of file");
                    }
                    break;
                }
                const uint32_t expected_crc = static_cast<uint32_t>(trailer_buf[0]) |
                                              (static_cast<uint32_t>(trailer_buf[1]) << 8) |
                                              (static_cast<uint32_t>(trailer_buf[2]) << 16) |
                                              (static_cast<uint32_t>(trailer_buf[3]) << 24);
                const uint32_t expected_isize = static_cast<uint32_t>(trailer_buf[4]) |
                                                (static_cast<uint32_t>(trailer_buf[5]) << 8) |
                                                (static_cast<uint32_t>(trailer_buf[6]) << 16) |
                                                (static_cast<uint32_t>(trailer_buf[7]) << 24);
                if (member_crc != expected_crc || member_isize != expected_isize) {
                    return throw_coded_error(ctx, "Z_DATA_ERROR", "incorrect data check");
                }
                trailer_len = 0;
                // Multi-member gzip support (RFC 1952 §2.2): remain ready for a
                // concatenated next member in the current or a subsequent chunk.
                phase = DecompPhase::kGzipHeader;
                stream_ended = true;
                if (pos < input_len) {
                    stream_ended = false;
                    continue;
                }
                break;
            }

            // phase == DecompPhase::kInflate
            const size_t avail_remaining = input_len - pos;
            const unsigned int step_in = static_cast<unsigned int>(
                std::min<size_t>(avail_remaining, std::numeric_limits<unsigned int>::max()));
            strm.next_in = (step_in > 0 && input) ? (input + pos) : nullptr;
            strm.avail_in = step_in;
            strm.next_out = chunk;
            strm.avail_out = static_cast<unsigned int>(sizeof(chunk));
            const unsigned int before_in = strm.avail_in;
            const int inflate_flush = (flush_flag == MZ_SYNC_FLUSH || flush_flag == MZ_FULL_FLUSH)
                                          ? MZ_SYNC_FLUSH
                                          : MZ_NO_FLUSH;
            const int status = mz_inflate(&strm, inflate_flush);
            const size_t consumed = static_cast<size_t>(before_in - strm.avail_in);
            pos += consumed;
            const size_t produced = sizeof(chunk) - strm.avail_out;
            if (status != MZ_OK && status != MZ_STREAM_END && status != MZ_BUF_ERROR) {
                return throw_coded_error(ctx, "Z_DATA_ERROR",
                                         "inflate failed: invalid compressed data");
            }
            if (produced > 0) {
                if (active_mode == kModeGunzip) {
                    member_crc = static_cast<uint32_t>(mz_crc32(member_crc, chunk, produced));
                    member_isize = static_cast<uint32_t>((member_isize + produced) & 0xffffffffu);
                }
                if (!append_quota_checked(output, chunk, produced, ctx, &err)) {
                    return err;
                }
            }
            if (status == MZ_STREAM_END) {
                if (active_mode == kModeGunzip) {
                    phase = DecompPhase::kGzipTrailer;
                    continue;
                }
                phase = DecompPhase::kDone;
                stream_ended = true;
                break;
            }
            if (pos >= input_len && produced == 0) {
                if (flush_flag == MZ_FINISH) {
                    return throw_coded_error(ctx, "Z_DATA_ERROR", "unexpected end of file");
                }
                break;
            }
            if (consumed == 0 && produced == 0) {
                if (flush_flag == MZ_FINISH) {
                    return throw_coded_error(ctx, "Z_DATA_ERROR", "unexpected end of file");
                }
                break;
            }
        }

        // Handle finish check if we stopped in an incomplete unzip/gzip member state.
        if (flush_flag == MZ_FINISH && !stream_ended && saw_input) {
            if (phase == DecompPhase::kSniffUnzip && sniff_len > 0) {
                return throw_coded_error(ctx, "Z_DATA_ERROR", "unexpected end of file");
            }
            if (phase == DecompPhase::kGzipHeader && header_buf.size() > 0) {
                return throw_coded_error(ctx, "Z_DATA_ERROR", "unexpected end of file");
            }
            if (phase == DecompPhase::kGzipTrailer) {
                return throw_coded_error(ctx, "Z_DATA_ERROR", "unexpected end of file");
            }
            if (phase == DecompPhase::kInflate) {
                return throw_coded_error(ctx, "Z_DATA_ERROR", "unexpected end of file");
            }
        }

        return make_arraybuffer(ctx, output.data(), output.size());
    }
};

void zlib_stream_finalizer(JSRuntime*, JSValue val) {
    auto* st = static_cast<ZlibStreamState*>(JS_GetOpaque(val, g_zlib_stream_class_id));
    delete st;
}

bool parse_codec_params(JSContext* ctx, int argc, JSValueConst* argv, int32_t* out_mode,
                        int32_t* out_level, int32_t* out_strategy, uint32_t* out_max_output,
                        int32_t* out_finish_flush, int base_idx) {
    if (JS_ToInt32(ctx, out_mode, argv[0]) < 0)
        return false;
    if (!is_valid_mode(*out_mode)) {
        (void)throw_coded_error(ctx, "ERR_INVALID_ARG_VALUE", "invalid zlib mode", true);
        return false;
    }
    *out_level = MZ_DEFAULT_COMPRESSION;
    if (argc > base_idx && !JS_IsUndefined(argv[base_idx])) {
        if (JS_ToInt32(ctx, out_level, argv[base_idx]) < 0)
            return false;
        if (*out_level < -1 || *out_level > 9) {
            (void)throw_coded_error(ctx, "ERR_OUT_OF_RANGE", "invalid compression level", true);
            return false;
        }
    }
    *out_max_output = kDefaultMaxOutputBytes;
    if (argc > base_idx + 1 && !JS_IsUndefined(argv[base_idx + 1])) {
        int64_t raw_max = 0;
        if (JS_ToInt64(ctx, &raw_max, argv[base_idx + 1]) < 0)
            return false;
        if (raw_max < 0) {
            (void)throw_coded_error(ctx, "ERR_OUT_OF_RANGE",
                                    "maxOutputLength must be a non-negative integer", true);
            return false;
        }
        *out_max_output = raw_max > static_cast<int64_t>(kHardMaxOutputBytes)
                              ? kHardMaxOutputBytes
                              : static_cast<uint32_t>(raw_max);
    }
    *out_finish_flush = MZ_FINISH;
    if (argc > base_idx + 2 && !JS_IsUndefined(argv[base_idx + 2])) {
        if (JS_ToInt32(ctx, out_finish_flush, argv[base_idx + 2]) < 0)
            return false;
        JSValue err = JS_UNDEFINED;
        if (!validate_flush_flag(ctx, *out_finish_flush, &err)) {
            return false;
        }
    }
    *out_strategy = MZ_DEFAULT_STRATEGY;
    if (argc > base_idx + 3 && !JS_IsUndefined(argv[base_idx + 3])) {
        if (JS_ToInt32(ctx, out_strategy, argv[base_idx + 3]) < 0)
            return false;
        if (*out_strategy < 0 || *out_strategy > 4) {
            (void)throw_coded_error(ctx, "ERR_OUT_OF_RANGE", "invalid strategy", true);
            return false;
        }
    }
    return true;
}

// One-shot native.zlibProcess(mode, input, level, maxOutputLength, finishFlush, strategy)
// Now delegates directly to ZlibStreamState so one-shot and streaming share the
// exact same RFC 1952 gzip, finishFlush, and cumulative maxOutputLength logic.
JSValue js_zlib_process(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2) {
        return JS_ThrowTypeError(ctx, "zlibProcess requires mode and input");
    }
    int32_t mode = 0;
    int32_t level = MZ_DEFAULT_COMPRESSION;
    int32_t strategy = MZ_DEFAULT_STRATEGY;
    uint32_t max_output = kDefaultMaxOutputBytes;
    int32_t finish_flush = MZ_FINISH;
    if (!parse_codec_params(ctx, argc, argv, &mode, &level, &strategy, &max_output, &finish_flush,
                            2)) {
        return JS_EXCEPTION;
    }
    const uint8_t* input = nullptr;
    size_t input_len = 0;
    if (!get_bytes_view(ctx, argv[1], &input, &input_len)) {
        return JS_ThrowTypeError(ctx, "zlib input must be a TypedArray or ArrayBuffer");
    }

    ZlibStreamState st(JS_GetRuntime(ctx));
    JSValue err = JS_UNDEFINED;
    if (!st.init_codec(mode, level, strategy, max_output, ctx, &err)) {
        return err;
    }
    return st.process(ctx, input, input_len, finish_flush);
}

// native.zlibStreamCreate(mode, level, maxOutputLength, strategy)
JSValue js_zlib_stream_create(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) {
        return JS_ThrowTypeError(ctx, "zlibStreamCreate requires mode");
    }
    int32_t mode = 0;
    if (JS_ToInt32(ctx, &mode, argv[0]) < 0)
        return JS_EXCEPTION;
    if (!is_valid_mode(mode)) {
        return throw_coded_error(ctx, "ERR_INVALID_ARG_VALUE", "invalid zlib mode", true);
    }
    int32_t level = MZ_DEFAULT_COMPRESSION;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (JS_ToInt32(ctx, &level, argv[1]) < 0)
            return JS_EXCEPTION;
        if (level < -1 || level > 9) {
            return throw_coded_error(ctx, "ERR_OUT_OF_RANGE", "invalid compression level", true);
        }
    }
    uint32_t max_output = kDefaultMaxOutputBytes;
    if (argc >= 3 && !JS_IsUndefined(argv[2])) {
        int64_t raw_max = 0;
        if (JS_ToInt64(ctx, &raw_max, argv[2]) < 0)
            return JS_EXCEPTION;
        if (raw_max < 0) {
            return throw_coded_error(ctx, "ERR_OUT_OF_RANGE",
                                     "maxOutputLength must be a non-negative integer", true);
        }
        max_output = raw_max > static_cast<int64_t>(kHardMaxOutputBytes)
                         ? kHardMaxOutputBytes
                         : static_cast<uint32_t>(raw_max);
    }
    int32_t strategy = MZ_DEFAULT_STRATEGY;
    if (argc >= 4 && !JS_IsUndefined(argv[3])) {
        if (JS_ToInt32(ctx, &strategy, argv[3]) < 0)
            return JS_EXCEPTION;
        if (strategy < 0 || strategy > 4) {
            return throw_coded_error(ctx, "ERR_OUT_OF_RANGE", "invalid strategy", true);
        }
    }

    JSRuntime* rt = JS_GetRuntime(ctx);
    auto* st = new (std::nothrow) ZlibStreamState(rt);
    if (!st) {
        return JS_ThrowOutOfMemory(ctx);
    }
    JSValue err = JS_UNDEFINED;
    if (!st->init_codec(mode, level, strategy, max_output, ctx, &err)) {
        delete st;
        return err;
    }
    JSValue handle = JS_NewObjectClass(ctx, g_zlib_stream_class_id);
    if (JS_IsException(handle)) {
        delete st;
        return JS_EXCEPTION;
    }
    JS_SetOpaque(handle, st);
    return handle;
}

// native.zlibStreamProcess(handle, inputOrNull, flushFlag)
JSValue js_zlib_stream_process(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 3) {
        return JS_ThrowTypeError(ctx, "zlibStreamProcess requires handle, input, flushFlag");
    }
    auto* st = static_cast<ZlibStreamState*>(JS_GetOpaque(argv[0], g_zlib_stream_class_id));
    if (!st) {
        return JS_ThrowTypeError(ctx, "invalid ZlibStreamState handle");
    }
    const uint8_t* input = nullptr;
    size_t input_len = 0;
    if (!JS_IsNull(argv[1]) && !JS_IsUndefined(argv[1])) {
        if (!get_bytes_view(ctx, argv[1], &input, &input_len)) {
            return JS_ThrowTypeError(ctx, "zlib input must be a TypedArray or ArrayBuffer");
        }
    }
    int32_t flush_flag = MZ_NO_FLUSH;
    if (JS_ToInt32(ctx, &flush_flag, argv[2]) < 0) {
        return JS_EXCEPTION;
    }
    return st->process(ctx, input, input_len, flush_flag);
}

// native.zlibStreamReset(handle)
JSValue js_zlib_stream_reset(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) {
        return JS_ThrowTypeError(ctx, "zlibStreamReset requires handle");
    }
    auto* st = static_cast<ZlibStreamState*>(JS_GetOpaque(argv[0], g_zlib_stream_class_id));
    if (!st) {
        return JS_ThrowTypeError(ctx, "invalid ZlibStreamState handle");
    }
    JSValue err = JS_UNDEFINED;
    if (!st->reset(ctx, &err)) {
        return err;
    }
    return JS_UNDEFINED;
}

// native.zlibStreamClose(handle)
JSValue js_zlib_stream_close(JSContext*, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) {
        return JS_UNDEFINED;
    }
    auto* st = static_cast<ZlibStreamState*>(JS_GetOpaque(argv[0], g_zlib_stream_class_id));
    if (st) {
        st->close_stream();
    }
    return JS_UNDEFINED;
}

JSValue js_zlib_crc32(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) {
        return JS_ThrowTypeError(ctx, "crc32 requires data");
    }
    const uint8_t* data = nullptr;
    size_t len = 0;
    if (!get_bytes_view(ctx, argv[0], &data, &len)) {
        return JS_ThrowTypeError(ctx, "crc32 data must be a TypedArray or ArrayBuffer");
    }
    uint32_t init = 0;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (JS_ToUint32(ctx, &init, argv[1]) < 0) {
            return JS_EXCEPTION;
        }
    }
    static const uint8_t kEmpty = 0;
    const uint32_t crc =
        static_cast<uint32_t>(mz_crc32(init, len > 0 && data ? data : &kEmpty, len));
    return JS_NewUint32(ctx, crc);
}

} // namespace

bool install_node_zlib_natives(JSContext* ctx, JSValue native_obj) {
    JSRuntime* rt = JS_GetRuntime(ctx);
    if (g_zlib_stream_class_id == 0) {
        JS_NewClassID(rt, &g_zlib_stream_class_id);
    }
    if (!JS_IsRegisteredClass(rt, g_zlib_stream_class_id)) {
        JSClassDef def;
        std::memset(&def, 0, sizeof(def));
        def.class_name = "ZlibStreamState";
        def.finalizer = zlib_stream_finalizer;
        if (JS_NewClass(rt, g_zlib_stream_class_id, &def) < 0) {
            return false;
        }
    }
    if (JS_DefinePropertyValueStr(ctx, native_obj, "zlibProcess",
                                  JS_NewCFunction(ctx, js_zlib_process, "zlibProcess", 6), 0) < 0) {
        return false;
    }
    if (JS_DefinePropertyValueStr(
            ctx, native_obj, "zlibStreamCreate",
            JS_NewCFunction(ctx, js_zlib_stream_create, "zlibStreamCreate", 4), 0) < 0) {
        return false;
    }
    if (JS_DefinePropertyValueStr(
            ctx, native_obj, "zlibStreamProcess",
            JS_NewCFunction(ctx, js_zlib_stream_process, "zlibStreamProcess", 3), 0) < 0) {
        return false;
    }
    if (JS_DefinePropertyValueStr(ctx, native_obj, "zlibStreamReset",
                                  JS_NewCFunction(ctx, js_zlib_stream_reset, "zlibStreamReset", 1),
                                  0) < 0) {
        return false;
    }
    if (JS_DefinePropertyValueStr(ctx, native_obj, "zlibStreamClose",
                                  JS_NewCFunction(ctx, js_zlib_stream_close, "zlibStreamClose", 1),
                                  0) < 0) {
        return false;
    }
    if (JS_DefinePropertyValueStr(ctx, native_obj, "zlibCrc32",
                                  JS_NewCFunction(ctx, js_zlib_crc32, "zlibCrc32", 2), 0) < 0) {
        return false;
    }
    return true;
}

} // namespace worker
} // namespace workerlet
