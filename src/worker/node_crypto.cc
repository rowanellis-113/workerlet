// Native mbedcrypto + TweetNaCl Ed25519 + RFC 7914 scrypt + RFC 7693 BLAKE2
// bindings for workerlet node:crypto (NC-P0-2, NC-P0-4, NC-P1-1, NC-P1-2, CRYPTO-QUOTA-01).
//
// Zero OpenSSL dependency in workerlet-core: reuses vendored mbedcrypto and
// ed25519 already linked into libtjs, keeping disabled-feature Worker PSS at
// +0.0 KiB vs main while working inside strict Linux/macOS/Windows sandboxes.

#include "worker/node_crypto.h"
#include "worker/node_crypto_internal.h"
#include "worker/worker_runtime_internal.h"

extern "C" {
#include "ed25519.h"
int tjs_capture_ctx(JSContext* ctx, void** out_ctx_data);
void tjs_release_ctx(JSContext* ctx, void* ctx_data);
void tjs_call_timer_handler_ctx(JSContext* ctx, void* ctx_data, JSValue func, int argc,
                                JSValue* argv);
bool tjs_top_level_timer_denied(JSContext* ctx);
}

#include <mbedtls/aes.h>
#include <mbedtls/asn1.h>
#include <mbedtls/asn1write.h>
#include <mbedtls/base64.h>
#include <mbedtls/bignum.h>
#include <mbedtls/chachapoly.h>
#include <mbedtls/cipher.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/ecp.h>
#include <mbedtls/gcm.h>
#include <mbedtls/hkdf.h>
#include <mbedtls/md.h>
#include <mbedtls/pk.h>
#include <mbedtls/pkcs5.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/rsa.h>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#elif defined(__APPLE__)
#include <stdlib.h>
#else
#include <cerrno>
#include <sys/random.h>
#endif

#include <algorithm>
#include <cctype>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <string>
#include <vector>

namespace workerlet {
namespace worker {

enum class AsyncKdfKind { kPbkdf2, kScrypt, kHkdf };

int ct_memcmp_const_time(const uint8_t* a, const uint8_t* b, size_t len) {
    volatile uint8_t diff = 0;
    for (size_t i = 0; i < len; ++i) {
        diff |= static_cast<uint8_t>(a[i] ^ b[i]);
    }
    return diff != 0 ? 1 : 0;
}

enum class HashAlgoKind {
    kInvalid = 0,
    kMbedMd,
    kBlake2b512,
    kBlake2s256,
    kShake128,
    kShake256,
};

struct HashAlgoSpec {
    HashAlgoKind kind;
    mbedtls_md_type_t md_type;
    size_t digest_len;
    size_t block_len;
    HashAlgoSpec()
        : kind(HashAlgoKind::kInvalid), md_type(MBEDTLS_MD_NONE), digest_len(0), block_len(64) {}
    HashAlgoSpec(HashAlgoKind k, mbedtls_md_type_t m, size_t d, size_t b)
        : kind(k), md_type(m), digest_len(d), block_len(b) {}
};

struct AsyncKdfWork {
    uv_work_t req{};
    AsyncKdfKind kind = AsyncKdfKind::kPbkdf2;
    JSContext* ctx = nullptr;
    uv_loop_t* loop = nullptr;
    std::shared_ptr<NodeCryptoQuotaState> quota;
    uint64_t reserved_bytes = 0;
    bool queued_in_uv = false;
    JSValue callback = JS_UNDEFINED;
    JSValue als_snapshot = JS_UNDEFINED;
    void* ctx_data = nullptr;

    // Inputs
    std::vector<uint8_t> a;
    std::vector<uint8_t> b;
    std::vector<uint8_t> c;
    HashAlgoSpec hash_spec;
    uint32_t iterations = 0;
    uint32_t keylen = 0;
    uint64_t N = 0;
    uint64_t r = 0;
    uint64_t p = 0;
    uint64_t maxmem = 0;

    // Output
    std::vector<uint8_t> out;
    bool ok = false;
    std::string error;
};

// ---- FIPS 202 Keccak-f[1600] & SHAKE128 / SHAKE256 XOF ----
namespace {

static constexpr uint64_t kKeccakRC[24] = {
    0x0000000000000001ULL, 0x0000000000008082ULL, 0x800000000000808aULL, 0x8000000080008000ULL,
    0x000000000000808bULL, 0x0000000080000001ULL, 0x8000000080008081ULL, 0x8000000000008009ULL,
    0x000000000000008aULL, 0x0000000000000088ULL, 0x0000000080008009ULL, 0x000000008000000aULL,
    0x000000008000808bULL, 0x800000000000008bULL, 0x8000000000008089ULL, 0x8000000000008003ULL,
    0x8000000000008002ULL, 0x8000000000000080ULL, 0x000000000000800aULL, 0x800000008000000aULL,
    0x8000000080008081ULL, 0x8000000000008080ULL, 0x0000000080000001ULL, 0x8000000080008008ULL,
};
static constexpr unsigned kKeccakRho[24] = {
    1, 3, 6, 10, 15, 21, 28, 36, 45, 55, 2, 14, 27, 41, 56, 8, 25, 43, 62, 18, 39, 61, 20, 44,
};
static constexpr unsigned kKeccakPi[24] = {
    10, 7, 11, 17, 18, 3, 5, 16, 8, 21, 24, 4, 15, 23, 19, 13, 12, 2, 20, 14, 22, 9, 6, 1,
};

inline uint64_t rotl64_keccak(uint64_t x, unsigned n) { return (x << n) | (x >> (64u - n)); }

void keccak_f1600(uint64_t st[25]) {
    uint64_t bc[5];
    for (int round = 0; round < 24; ++round) {
        for (int i = 0; i < 5; ++i) {
            bc[i] = st[i] ^ st[i + 5] ^ st[i + 10] ^ st[i + 15] ^ st[i + 20];
        }
        for (int i = 0; i < 5; ++i) {
            const uint64_t t = bc[(i + 4) % 5] ^ rotl64_keccak(bc[(i + 1) % 5], 1);
            for (int j = 0; j < 25; j += 5) {
                st[j + i] ^= t;
            }
        }
        uint64_t t = st[1];
        for (int i = 0; i < 24; ++i) {
            const unsigned j = kKeccakPi[i];
            bc[0] = st[j];
            st[j] = rotl64_keccak(t, kKeccakRho[i]);
            t = bc[0];
        }
        for (int j = 0; j < 25; j += 5) {
            for (int i = 0; i < 5; ++i)
                bc[i] = st[j + i];
            for (int i = 0; i < 5; ++i) {
                st[j + i] ^= (~bc[(i + 1) % 5]) & bc[(i + 2) % 5];
            }
        }
        st[0] ^= kKeccakRC[round];
    }
}

} // namespace

void shake_init(ShakeState* st, size_t rate_bytes) {
    std::memset(st->s, 0, sizeof(st->s));
    st->rate = rate_bytes;
    st->pos = 0;
}

void shake_update(ShakeState* st, const uint8_t* data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        const size_t lane = st->pos >> 3;
        const unsigned shift = static_cast<unsigned>((st->pos & 7u) << 3);
        st->s[lane] ^= static_cast<uint64_t>(data[i]) << shift;
        if (++st->pos == st->rate) {
            keccak_f1600(st->s);
            st->pos = 0;
        }
    }
}

void shake_final(ShakeState* st, uint8_t* out, size_t out_len) {
    st->s[st->pos >> 3] ^= static_cast<uint64_t>(0x1fu) << ((st->pos & 7u) << 3);
    const size_t last = st->rate - 1;
    st->s[last >> 3] ^= static_cast<uint64_t>(0x80u) << ((last & 7u) << 3);
    keccak_f1600(st->s);
    size_t produced = 0;
    while (produced < out_len) {
        const size_t chunk = std::min<size_t>(st->rate, out_len - produced);
        for (size_t i = 0; i < chunk; ++i) {
            const uint64_t lane = st->s[i >> 3];
            out[produced + i] = static_cast<uint8_t>((lane >> ((i & 7u) << 3)) & 0xffu);
        }
        produced += chunk;
        if (produced < out_len) {
            keccak_f1600(st->s);
        }
    }
}

namespace {

// ---- OS CSPRNG (sandbox-safe on Linux Landlock/seccomp, macOS Seatbelt, Windows Low-IL) ----
bool os_random_bytes(uint8_t* out, size_t len) {
    if (len == 0)
        return true;
#if defined(_WIN32)
    size_t done = 0;
    while (done < len) {
        const ULONG chunk = static_cast<ULONG>(
            std::min<size_t>(len - done, static_cast<size_t>(std::numeric_limits<ULONG>::max())));
        if (BCryptGenRandom(nullptr, out + done, chunk, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
            return false;
        }
        done += chunk;
    }
    return true;
#elif defined(__APPLE__)
    arc4random_buf(out, len);
    return true;
#else
    size_t done = 0;
    while (done < len) {
        const ssize_t n = getrandom(out + done, len - done, 0);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (n == 0)
            return false;
        done += static_cast<size_t>(n);
    }
    return true;
#endif
}

int mbedtls_os_rng(void*, unsigned char* output, size_t len) {
    return os_random_bytes(output, len) ? 0 : MBEDTLS_ERR_PK_BAD_INPUT_DATA;
}

// ---- Minimal RFC 7693 BLAKE2b-512 & BLAKE2s-256 (zero .data.rel.ro) ----
struct Blake2bState {
    uint64_t h[8];
    uint64_t t[2];
    uint8_t buf[128];
    size_t buflen;
    size_t outlen;
};

static constexpr uint64_t kBlake2bIV[8] = {
    0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
    0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL, 0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL,
};
static constexpr uint8_t kBlake2Sigma[12][16] = {
    {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15},
    {14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3},
    {11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4},
    {7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8},
    {9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13},
    {2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9},
    {12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11},
    {13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10},
    {6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5},
    {10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0},
    {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15},
    {14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3},
};

inline uint64_t rotr64(uint64_t x, unsigned n) { return (x >> n) | (x << (64u - n)); }
inline uint32_t rotr32(uint32_t x, unsigned n) { return (x >> n) | (x << (32u - n)); }
inline uint32_t rotl32(uint32_t x, unsigned n) { return (x << n) | (x >> (32u - n)); }

inline uint64_t load64_le(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i)
        v |= static_cast<uint64_t>(p[i]) << (8 * i);
    return v;
}
inline uint32_t load32_le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
inline void store64_le(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; ++i)
        p[i] = static_cast<uint8_t>((v >> (8 * i)) & 0xffu);
}
inline void store32_le(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xffu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xffu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xffu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xffu);
}

void blake2b_compress(Blake2bState* S, const uint8_t block[128], bool last) {
    uint64_t m[16];
    uint64_t v[16];
    for (int i = 0; i < 16; ++i)
        m[i] = load64_le(block + i * 8);
    for (int i = 0; i < 8; ++i) {
        v[i] = S->h[i];
        v[i + 8] = kBlake2bIV[i];
    }
    v[12] ^= S->t[0];
    v[13] ^= S->t[1];
    if (last)
        v[14] = ~v[14];
    auto G = [&](int a, int b, int c, int d, uint64_t x, uint64_t y) {
        v[a] = v[a] + v[b] + x;
        v[d] = rotr64(v[d] ^ v[a], 32);
        v[c] = v[c] + v[d];
        v[b] = rotr64(v[b] ^ v[c], 24);
        v[a] = v[a] + v[b] + y;
        v[d] = rotr64(v[d] ^ v[a], 16);
        v[c] = v[c] + v[d];
        v[b] = rotr64(v[b] ^ v[c], 63);
    };
    for (int r = 0; r < 12; ++r) {
        const uint8_t* s = kBlake2Sigma[r];
        G(0, 4, 8, 12, m[s[0]], m[s[1]]);
        G(1, 5, 9, 13, m[s[2]], m[s[3]]);
        G(2, 6, 10, 14, m[s[4]], m[s[5]]);
        G(3, 7, 11, 15, m[s[6]], m[s[7]]);
        G(0, 5, 10, 15, m[s[8]], m[s[9]]);
        G(1, 6, 11, 12, m[s[10]], m[s[11]]);
        G(2, 7, 8, 13, m[s[12]], m[s[13]]);
        G(3, 4, 9, 14, m[s[14]], m[s[15]]);
    }
    for (int i = 0; i < 8; ++i)
        S->h[i] ^= v[i] ^ v[i + 8];
}

void blake2b_init(Blake2bState* S, size_t outlen) {
    std::memset(S, 0, sizeof(*S));
    for (int i = 0; i < 8; ++i)
        S->h[i] = kBlake2bIV[i];
    S->outlen = outlen;
    S->h[0] ^= 0x01010000ULL ^ static_cast<uint64_t>(outlen);
}

void blake2b_update(Blake2bState* S, const uint8_t* in, size_t inlen) {
    while (inlen > 0) {
        if (S->buflen == 128) {
            S->t[0] += 128;
            if (S->t[0] < 128)
                S->t[1] += 1;
            blake2b_compress(S, S->buf, false);
            S->buflen = 0;
        }
        const size_t take = std::min<size_t>(128 - S->buflen, inlen);
        std::memcpy(S->buf + S->buflen, in, take);
        S->buflen += take;
        in += take;
        inlen -= take;
    }
}

void blake2b_final(Blake2bState* S, uint8_t* out) {
    S->t[0] += S->buflen;
    if (S->t[0] < S->buflen)
        S->t[1] += 1;
    if (S->buflen < 128)
        std::memset(S->buf + S->buflen, 0, 128 - S->buflen);
    blake2b_compress(S, S->buf, true);
    uint8_t tmp[64];
    for (int i = 0; i < 8; ++i)
        store64_le(tmp + i * 8, S->h[i]);
    std::memcpy(out, tmp, S->outlen);
}

struct Blake2sState {
    uint32_t h[8];
    uint32_t t[2];
    uint8_t buf[64];
    size_t buflen;
    size_t outlen;
};

static constexpr uint32_t kBlake2sIV[8] = {
    0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
    0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
};

void blake2s_compress(Blake2sState* S, const uint8_t block[64], bool last) {
    uint32_t m[16];
    uint32_t v[16];
    for (int i = 0; i < 16; ++i)
        m[i] = load32_le(block + i * 4);
    for (int i = 0; i < 8; ++i) {
        v[i] = S->h[i];
        v[i + 8] = kBlake2sIV[i];
    }
    v[12] ^= S->t[0];
    v[13] ^= S->t[1];
    if (last)
        v[14] = ~v[14];
    auto G = [&](int a, int b, int c, int d, uint32_t x, uint32_t y) {
        v[a] = v[a] + v[b] + x;
        v[d] = rotr32(v[d] ^ v[a], 16);
        v[c] = v[c] + v[d];
        v[b] = rotr32(v[b] ^ v[c], 12);
        v[a] = v[a] + v[b] + y;
        v[d] = rotr32(v[d] ^ v[a], 8);
        v[c] = v[c] + v[d];
        v[b] = rotr32(v[b] ^ v[c], 7);
    };
    for (int r = 0; r < 10; ++r) {
        const uint8_t* s = kBlake2Sigma[r];
        G(0, 4, 8, 12, m[s[0]], m[s[1]]);
        G(1, 5, 9, 13, m[s[2]], m[s[3]]);
        G(2, 6, 10, 14, m[s[4]], m[s[5]]);
        G(3, 7, 11, 15, m[s[6]], m[s[7]]);
        G(0, 5, 10, 15, m[s[8]], m[s[9]]);
        G(1, 6, 11, 12, m[s[10]], m[s[11]]);
        G(2, 7, 8, 13, m[s[12]], m[s[13]]);
        G(3, 4, 9, 14, m[s[14]], m[s[15]]);
    }
    for (int i = 0; i < 8; ++i)
        S->h[i] ^= v[i] ^ v[i + 8];
}

void blake2s_init(Blake2sState* S, size_t outlen) {
    std::memset(S, 0, sizeof(*S));
    for (int i = 0; i < 8; ++i)
        S->h[i] = kBlake2sIV[i];
    S->outlen = outlen;
    S->h[0] ^= 0x01010000u ^ static_cast<uint32_t>(outlen);
}

void blake2s_update(Blake2sState* S, const uint8_t* in, size_t inlen) {
    while (inlen > 0) {
        if (S->buflen == 64) {
            S->t[0] += 64;
            if (S->t[0] < 64)
                S->t[1] += 1;
            blake2s_compress(S, S->buf, false);
            S->buflen = 0;
        }
        const size_t take = std::min<size_t>(64 - S->buflen, inlen);
        std::memcpy(S->buf + S->buflen, in, take);
        S->buflen += take;
        in += take;
        inlen -= take;
    }
}

void blake2s_final(Blake2sState* S, uint8_t* out) {
    S->t[0] += static_cast<uint32_t>(S->buflen);
    if (S->t[0] < static_cast<uint32_t>(S->buflen))
        S->t[1] += 1;
    if (S->buflen < 64)
        std::memset(S->buf + S->buflen, 0, 64 - S->buflen);
    blake2s_compress(S, S->buf, true);
    uint8_t tmp[32];
    for (int i = 0; i < 8; ++i)
        store32_le(tmp + i * 4, S->h[i]);
    std::memcpy(out, tmp, S->outlen);
}

// ---- Minimal RFC 7914 scrypt (uses mbedtls_pkcs5_pbkdf2_hmac_ext SHA-256) ----
void salsa20_8_core(uint32_t B[16]) {
    uint32_t x[16];
    std::memcpy(x, B, sizeof(x));
    for (int i = 0; i < 8; i += 2) {
        x[4] ^= rotl32(x[0] + x[12], 7);
        x[8] ^= rotl32(x[4] + x[0], 9);
        x[12] ^= rotl32(x[8] + x[4], 13);
        x[0] ^= rotl32(x[12] + x[8], 18);
        x[9] ^= rotl32(x[5] + x[1], 7);
        x[13] ^= rotl32(x[9] + x[5], 9);
        x[1] ^= rotl32(x[13] + x[9], 13);
        x[5] ^= rotl32(x[1] + x[13], 18);
        x[14] ^= rotl32(x[10] + x[6], 7);
        x[2] ^= rotl32(x[14] + x[10], 9);
        x[6] ^= rotl32(x[2] + x[14], 13);
        x[10] ^= rotl32(x[6] + x[2], 18);
        x[3] ^= rotl32(x[15] + x[11], 7);
        x[7] ^= rotl32(x[3] + x[15], 9);
        x[11] ^= rotl32(x[7] + x[3], 13);
        x[15] ^= rotl32(x[11] + x[7], 18);

        x[1] ^= rotl32(x[0] + x[3], 7);
        x[2] ^= rotl32(x[1] + x[0], 9);
        x[3] ^= rotl32(x[2] + x[1], 13);
        x[0] ^= rotl32(x[3] + x[2], 18);
        x[6] ^= rotl32(x[5] + x[4], 7);
        x[7] ^= rotl32(x[6] + x[5], 9);
        x[4] ^= rotl32(x[7] + x[6], 13);
        x[5] ^= rotl32(x[4] + x[7], 18);
        x[11] ^= rotl32(x[10] + x[9], 7);
        x[8] ^= rotl32(x[11] + x[10], 9);
        x[9] ^= rotl32(x[8] + x[11], 13);
        x[10] ^= rotl32(x[9] + x[8], 18);
        x[12] ^= rotl32(x[15] + x[14], 7);
        x[13] ^= rotl32(x[12] + x[15], 9);
        x[14] ^= rotl32(x[13] + x[12], 13);
        x[15] ^= rotl32(x[14] + x[13], 18);
    }
    for (int i = 0; i < 16; ++i)
        B[i] += x[i];
}

void scrypt_blockmix(const uint32_t* B, uint32_t* Y, size_t r) {
    uint32_t X[16];
    std::memcpy(X, B + (2 * r - 1) * 16, sizeof(X));
    for (size_t i = 0; i < 2 * r; ++i) {
        for (int k = 0; k < 16; ++k)
            X[k] ^= B[i * 16 + k];
        salsa20_8_core(X);
        const size_t dst = (i & 1u) ? (r + (i >> 1)) : (i >> 1);
        std::memcpy(Y + dst * 16, X, sizeof(X));
    }
}

// ZeroizeGuard is declared in node_crypto_internal.h.

bool run_scrypt_rfc7914(const uint8_t* pass, size_t pass_len, const uint8_t* salt, size_t salt_len,
                        uint64_t N, uint64_t r, uint64_t p, uint8_t* out, size_t out_len,
                        const std::atomic<bool>* cancel_flag) {
    static const uint8_t kEmpty = 0;
    const uint8_t* pass_p = pass_len > 0 && pass ? pass : &kEmpty;
    const uint8_t* salt_p = salt_len > 0 && salt ? salt : &kEmpty;
    const size_t block_bytes = static_cast<size_t>(128ULL * r);
    const size_t block_words = static_cast<size_t>(32ULL * r);
    const size_t b_bytes = static_cast<size_t>(128ULL * r * p);
    std::vector<uint8_t> B(b_bytes);
    ZeroizeGuard guard_b(B.data(), B.size());
    if (mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256, pass_p, pass_len, salt_p, salt_len, 1,
                                      static_cast<uint32_t>(b_bytes), B.data()) != 0) {
        return false;
    }
    std::vector<uint32_t> V(static_cast<size_t>(N) * block_words);
    ZeroizeGuard guard_v(V.data(), V.size() * sizeof(uint32_t));
    std::vector<uint32_t> X(block_words);
    ZeroizeGuard guard_x(X.data(), X.size() * sizeof(uint32_t));
    std::vector<uint32_t> Y(block_words);
    ZeroizeGuard guard_y(Y.data(), Y.size() * sizeof(uint32_t));
    const uint64_t n_mask = N - 1;
    for (uint64_t lane = 0; lane < p; ++lane) {
        const uint8_t* lane_b = B.data() + lane * block_bytes;
        for (size_t k = 0; k < block_words; ++k)
            X[k] = load32_le(lane_b + k * 4);
        for (uint64_t i = 0; i < N; ++i) {
            if (cancel_flag && (i & 0x3ffu) == 0 && cancel_flag->load(std::memory_order_acquire)) {
                return false;
            }
            std::memcpy(V.data() + static_cast<size_t>(i) * block_words, X.data(),
                        block_words * sizeof(uint32_t));
            scrypt_blockmix(X.data(), Y.data(), static_cast<size_t>(r));
            X.swap(Y);
        }
        for (uint64_t i = 0; i < N; ++i) {
            if (cancel_flag && (i & 0x3ffu) == 0 && cancel_flag->load(std::memory_order_acquire)) {
                return false;
            }
            const uint64_t j =
                (static_cast<uint64_t>(X[(2 * static_cast<size_t>(r) - 1) * 16]) |
                 (static_cast<uint64_t>(X[(2 * static_cast<size_t>(r) - 1) * 16 + 1]) << 32)) &
                n_mask;
            const uint32_t* vj = V.data() + static_cast<size_t>(j) * block_words;
            for (size_t k = 0; k < block_words; ++k)
                X[k] ^= vj[k];
            scrypt_blockmix(X.data(), Y.data(), static_cast<size_t>(r));
            X.swap(Y);
        }
        uint8_t* dst = B.data() + lane * block_bytes;
        for (size_t k = 0; k < block_words; ++k)
            store32_le(dst + k * 4, X[k]);
    }
    return mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256, pass_p, pass_len, B.data(), B.size(), 1,
                                         static_cast<uint32_t>(out_len), out) == 0;
}

// ---- JS Helpers ----
static JSClassID g_hash_class_id = 0;
static JSClassID g_hmac_class_id = 0;
static JSClassID g_cipher_class_id = 0;
static JSClassID g_key_class_id = 0;
static JSClassID g_bridge_holder_class_id = 0;

JSValue throw_coded(JSContext* ctx, const char* code, const char* msg, bool range = false) {
    if (range) {
        (void)JS_ThrowRangeError(ctx, "%s", msg);
    } else {
        (void)JS_ThrowTypeError(ctx, "%s", msg);
    }
    JSValue exc = JS_GetException(ctx);
    if (JS_IsObject(exc)) {
        JS_DefinePropertyValueStr(ctx, exc, "code", JS_NewString(ctx, code),
                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    }
    return JS_Throw(ctx, exc);
}

JSValue throw_error_coded(JSContext* ctx, const char* code, const char* msg) {
    JSValue err = JS_NewError(ctx);
    if (JS_IsObject(err)) {
        JS_DefinePropertyValueStr(ctx, err, "message", JS_NewString(ctx, msg),
                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        JS_DefinePropertyValueStr(ctx, err, "code", JS_NewString(ctx, code),
                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    }
    return JS_Throw(ctx, err);
}

JSValue make_coded_error(JSContext* ctx, const char* code, const char* msg) {
    JSValue err = JS_NewError(ctx);
    if (JS_IsObject(err)) {
        JS_DefinePropertyValueStr(ctx, err, "message", JS_NewString(ctx, msg),
                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        JS_DefinePropertyValueStr(ctx, err, "code", JS_NewString(ctx, code),
                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    }
    return err;
}

bool read_bytes_view(JSContext* ctx, JSValueConst val, const uint8_t** data, size_t* size) {
    size_t offset = 0;
    size_t length = 0;
    size_t bpe = 0;
    JSValue ab = JS_GetTypedArrayBuffer(ctx, val, &offset, &length, &bpe);
    if (!JS_IsException(ab)) {
        size_t ab_size = 0;
        uint8_t* ptr = JS_GetArrayBuffer(ctx, &ab_size, ab);
        JS_FreeValue(ctx, ab);
        // RA-P1-1: Detached ArrayBuffer sets ab_size = 0 and a pending TypeError.
        if (!ptr) {
            if (JS_HasException(ctx)) {
                JS_FreeValue(ctx, JS_GetException(ctx));
                return false;
            }
            if (length > 0)
                return false;
        }
        *data = ptr ? ptr + offset : nullptr;
        *size = length;
        return true;
    }
    JS_FreeValue(ctx, JS_GetException(ctx));
    size_t ab_size = 0;
    uint8_t* ptr = JS_GetArrayBuffer(ctx, &ab_size, val);
    if (!ptr) {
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

// Always returns a raw ArrayBuffer so native code never looks up mutable globalThis.Uint8Array.
JSValue make_ab(JSContext* ctx, const uint8_t* data, size_t size) {
    static const uint8_t kEmpty = 0;
    return JS_NewArrayBufferCopy(ctx, size > 0 && data ? data : &kEmpty, size);
}

std::string normalize_algo_name(const char* raw) {
    std::string out;
    if (!raw)
        return out;
    for (const char* p = raw; *p; ++p) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(*p))));
    }
    return out;
}

HashAlgoSpec lookup_hash_algo(const std::string& name) {
    if (name == "md5")
        return {HashAlgoKind::kMbedMd, MBEDTLS_MD_MD5, 16, 64};
    if (name == "sha1" || name == "sha-1" || name == "rsa-sha1")
        return {HashAlgoKind::kMbedMd, MBEDTLS_MD_SHA1, 20, 64};
    if (name == "sha224" || name == "sha-224" || name == "rsa-sha224")
        return {HashAlgoKind::kMbedMd, MBEDTLS_MD_SHA224, 28, 64};
    if (name == "sha256" || name == "sha-256" || name == "rsa-sha256")
        return {HashAlgoKind::kMbedMd, MBEDTLS_MD_SHA256, 32, 64};
    if (name == "sha384" || name == "sha-384" || name == "rsa-sha384")
        return {HashAlgoKind::kMbedMd, MBEDTLS_MD_SHA384, 48, 128};
    if (name == "sha512" || name == "sha-512" || name == "rsa-sha512")
        return {HashAlgoKind::kMbedMd, MBEDTLS_MD_SHA512, 64, 128};
    if (name == "sha3-224")
        return {HashAlgoKind::kMbedMd, MBEDTLS_MD_SHA3_224, 28, 144};
    if (name == "sha3-256")
        return {HashAlgoKind::kMbedMd, MBEDTLS_MD_SHA3_256, 32, 136};
    if (name == "sha3-384")
        return {HashAlgoKind::kMbedMd, MBEDTLS_MD_SHA3_384, 48, 104};
    if (name == "sha3-512")
        return {HashAlgoKind::kMbedMd, MBEDTLS_MD_SHA3_512, 64, 72};
    if (name == "blake2b512")
        return {HashAlgoKind::kBlake2b512, MBEDTLS_MD_NONE, 64, 128};
    if (name == "blake2s256")
        return {HashAlgoKind::kBlake2s256, MBEDTLS_MD_NONE, 32, 64};
    if (name == "shake128")
        return {HashAlgoKind::kShake128, MBEDTLS_MD_NONE, 16, 168};
    if (name == "shake256")
        return {HashAlgoKind::kShake256, MBEDTLS_MD_NONE, 32, 136};
    return {};
}

bool compute_oneshot_hash(const HashAlgoSpec& spec, const uint8_t* data, size_t len, uint8_t* out) {
    static const uint8_t kEmpty = 0;
    const uint8_t* ptr = len > 0 && data ? data : &kEmpty;
    if (spec.kind == HashAlgoKind::kMbedMd) {
        const mbedtls_md_info_t* info = mbedtls_md_info_from_type(spec.md_type);
        return info != nullptr && mbedtls_md(info, ptr, len, out) == 0;
    }
    if (spec.kind == HashAlgoKind::kBlake2b512) {
        Blake2bState st;
        blake2b_init(&st, 64);
        blake2b_update(&st, ptr, len);
        blake2b_final(&st, out);
        return true;
    }
    if (spec.kind == HashAlgoKind::kBlake2s256) {
        Blake2sState st;
        blake2s_init(&st, 32);
        blake2s_update(&st, ptr, len);
        blake2s_final(&st, out);
        return true;
    }
    return false;
}

bool compute_hmac_generic(const HashAlgoSpec& spec, const uint8_t* key, size_t key_len,
                          const uint8_t* msg, size_t msg_len, uint8_t* out) {
    static const uint8_t kEmpty = 0;
    const uint8_t* kp = key_len > 0 && key ? key : &kEmpty;
    const uint8_t* mp = msg_len > 0 && msg ? msg : &kEmpty;
    if (spec.kind == HashAlgoKind::kMbedMd) {
        const mbedtls_md_info_t* info = mbedtls_md_info_from_type(spec.md_type);
        return info != nullptr && mbedtls_md_hmac(info, kp, key_len, mp, msg_len, out) == 0;
    }
    // Generic RFC 2104 HMAC for BLAKE2b512 / BLAKE2s256
    std::vector<uint8_t> kblock(spec.block_len, 0);
    if (key_len > spec.block_len) {
        if (!compute_oneshot_hash(spec, kp, key_len, kblock.data()))
            return false;
    } else if (key_len > 0) {
        std::memcpy(kblock.data(), kp, key_len);
    }
    std::vector<uint8_t> inner(spec.block_len + msg_len);
    for (size_t i = 0; i < spec.block_len; ++i)
        inner[i] = static_cast<uint8_t>(kblock[i] ^ 0x36u);
    if (msg_len > 0)
        std::memcpy(inner.data() + spec.block_len, mp, msg_len);
    uint8_t inner_hash[64];
    if (!compute_oneshot_hash(spec, inner.data(), inner.size(), inner_hash))
        return false;
    std::vector<uint8_t> outer(spec.block_len + spec.digest_len);
    for (size_t i = 0; i < spec.block_len; ++i)
        outer[i] = static_cast<uint8_t>(kblock[i] ^ 0x5cu);
    std::memcpy(outer.data() + spec.block_len, inner_hash, spec.digest_len);
    const bool ok = compute_oneshot_hash(spec, outer.data(), outer.size(), out);
    mbedtls_platform_zeroize(kblock.data(), kblock.size());
    return ok;
}

// ---- Native Hash Handle ----
static constexpr size_t kMaxXofOutputBytes = 16u * 1024u * 1024u;

bool is_xof_hash(HashAlgoKind kind) {
    return kind == HashAlgoKind::kShake128 || kind == HashAlgoKind::kShake256;
}

struct NativeHash {
    HashAlgoSpec spec;
    std::string raw_name;
    mbedtls_md_context_t md_ctx;
    bool md_initialized = false;
    Blake2bState b2b{};
    Blake2sState b2s{};
    ShakeState shake{};
    size_t xof_out_len = 0;
    bool finalized = false;

    NativeHash() { mbedtls_md_init(&md_ctx); }
    ~NativeHash() {
        if (md_initialized)
            mbedtls_md_free(&md_ctx);
    }
};

void hash_finalizer(JSRuntime*, JSValue val) {
    auto* h = static_cast<NativeHash*>(JS_GetOpaque(val, g_hash_class_id));
    delete h;
}

JSValue js_hash_create(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "hash algorithm required");
    const char* raw = JS_ToCString(ctx, argv[0]);
    if (!raw)
        return JS_EXCEPTION;
    const std::string raw_name(raw);
    const HashAlgoSpec spec = lookup_hash_algo(normalize_algo_name(raw));
    JS_FreeCString(ctx, raw);
    if (spec.kind == HashAlgoKind::kInvalid) {
        return throw_coded(ctx, "ERR_CRYPTO_HASH_UNKNOWN", "Digest method not supported");
    }
    size_t effective_out_len = spec.digest_len;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        int32_t out_len = -1;
        if (JS_ToInt32(ctx, &out_len, argv[1]) < 0)
            return JS_EXCEPTION;
        if (out_len >= 0) {
            if (is_xof_hash(spec.kind)) {
                if (static_cast<size_t>(out_len) > kMaxXofOutputBytes) {
                    return throw_coded(ctx, "ERR_OUT_OF_RANGE",
                                       "XOF outputLength exceeds 16 MiB limit", true);
                }
                effective_out_len = static_cast<size_t>(out_len);
            } else if (static_cast<size_t>(out_len) != spec.digest_len) {
                const std::string msg = "Output length " + std::to_string(out_len) +
                                        " is invalid for " + raw_name +
                                        ", which does not support XOF";
                return throw_coded(ctx, "ERR_CRYPTO_INVALID_DIGEST", msg.c_str());
            }
        }
    }
    auto* h = new (std::nothrow) NativeHash();
    if (!h)
        return JS_ThrowOutOfMemory(ctx);
    h->spec = spec;
    h->raw_name = raw_name;
    h->xof_out_len = effective_out_len;
    if (spec.kind == HashAlgoKind::kMbedMd) {
        const mbedtls_md_info_t* info = mbedtls_md_info_from_type(spec.md_type);
        if (!info || mbedtls_md_setup(&h->md_ctx, info, 0) != 0 ||
            mbedtls_md_starts(&h->md_ctx) != 0) {
            delete h;
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                     "Failed to initialize hash");
        }
        h->md_initialized = true;
    } else if (spec.kind == HashAlgoKind::kBlake2b512) {
        blake2b_init(&h->b2b, 64);
    } else if (spec.kind == HashAlgoKind::kBlake2s256) {
        blake2s_init(&h->b2s, 32);
    } else if (spec.kind == HashAlgoKind::kShake128) {
        shake_init(&h->shake, 168);
    } else {
        shake_init(&h->shake, 136);
    }
    JSValue obj = JS_NewObjectClass(ctx, g_hash_class_id);
    if (JS_IsException(obj)) {
        delete h;
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, h);
    return obj;
}

JSValue js_hash_update(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "hashUpdate requires handle and data");
    auto* h = static_cast<NativeHash*>(JS_GetOpaque2(ctx, argv[0], g_hash_class_id));
    if (!h)
        return JS_EXCEPTION;
    if (h->finalized) {
        return throw_error_coded(ctx, "ERR_CRYPTO_HASH_FINALIZED", "Digest already called");
    }
    const uint8_t* data = nullptr;
    size_t len = 0;
    if (!read_bytes_view(ctx, argv[1], &data, &len)) {
        return JS_ThrowTypeError(ctx, "hash data must be a byte view");
    }
    if (len > 0 && data) {
        if (h->spec.kind == HashAlgoKind::kMbedMd) {
            if (mbedtls_md_update(&h->md_ctx, data, len) != 0) {
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "Hash update failed");
            }
        } else if (h->spec.kind == HashAlgoKind::kBlake2b512) {
            blake2b_update(&h->b2b, data, len);
        } else if (h->spec.kind == HashAlgoKind::kBlake2s256) {
            blake2s_update(&h->b2s, data, len);
        } else {
            shake_update(&h->shake, data, len);
        }
    }
    return JS_UNDEFINED;
}

JSValue js_hash_digest(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "hashDigest requires handle");
    auto* h = static_cast<NativeHash*>(JS_GetOpaque2(ctx, argv[0], g_hash_class_id));
    if (!h)
        return JS_EXCEPTION;
    if (h->finalized) {
        return throw_error_coded(ctx, "ERR_CRYPTO_HASH_FINALIZED", "Digest already called");
    }
    h->finalized = true;
    if (is_xof_hash(h->spec.kind)) {
        if (h->xof_out_len == 0) {
            return make_ab(ctx, nullptr, 0);
        }
        JSRuntime* rt = JS_GetRuntime(ctx);
        uint8_t* out_buf = static_cast<uint8_t*>(js_malloc_rt(rt, h->xof_out_len));
        if (!out_buf) {
            return JS_ThrowOutOfMemory(ctx);
        }
        shake_final(&h->shake, out_buf, h->xof_out_len);
        JSValue ab = make_ab(ctx, out_buf, h->xof_out_len);
        js_free_rt(rt, out_buf);
        return ab;
    }
    uint8_t out[64];
    if (h->spec.kind == HashAlgoKind::kMbedMd) {
        if (mbedtls_md_finish(&h->md_ctx, out) != 0) {
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "Hash digest failed");
        }
    } else if (h->spec.kind == HashAlgoKind::kBlake2b512) {
        blake2b_final(&h->b2b, out);
    } else {
        blake2s_final(&h->b2s, out);
    }
    return make_ab(ctx, out, h->spec.digest_len);
}

JSValue js_hash_copy(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "hashCopy requires handle");
    auto* src = static_cast<NativeHash*>(JS_GetOpaque2(ctx, argv[0], g_hash_class_id));
    if (!src)
        return JS_EXCEPTION;
    if (src->finalized) {
        return throw_error_coded(ctx, "ERR_CRYPTO_HASH_FINALIZED", "Digest already called");
    }
    size_t effective_out_len = src->xof_out_len;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        int32_t out_len = -1;
        if (JS_ToInt32(ctx, &out_len, argv[1]) < 0)
            return JS_EXCEPTION;
        if (out_len >= 0) {
            if (is_xof_hash(src->spec.kind)) {
                if (static_cast<size_t>(out_len) > kMaxXofOutputBytes) {
                    return throw_coded(ctx, "ERR_OUT_OF_RANGE",
                                       "XOF outputLength exceeds 16 MiB limit", true);
                }
                effective_out_len = static_cast<size_t>(out_len);
            } else if (static_cast<size_t>(out_len) != src->spec.digest_len) {
                const std::string msg = "Output length " + std::to_string(out_len) +
                                        " is invalid for " + src->raw_name +
                                        ", which does not support XOF";
                return throw_coded(ctx, "ERR_CRYPTO_INVALID_DIGEST", msg.c_str());
            }
        }
    }
    auto* dst = new (std::nothrow) NativeHash();
    if (!dst)
        return JS_ThrowOutOfMemory(ctx);
    dst->spec = src->spec;
    dst->raw_name = src->raw_name;
    dst->xof_out_len = effective_out_len;
    if (src->spec.kind == HashAlgoKind::kMbedMd) {
        const mbedtls_md_info_t* info = mbedtls_md_info_from_type(src->spec.md_type);
        if (!info || mbedtls_md_setup(&dst->md_ctx, info, 0) != 0 ||
            mbedtls_md_clone(&dst->md_ctx, &src->md_ctx) != 0) {
            delete dst;
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "Hash copy failed");
        }
        dst->md_initialized = true;
    } else if (src->spec.kind == HashAlgoKind::kBlake2b512) {
        dst->b2b = src->b2b;
    } else if (src->spec.kind == HashAlgoKind::kBlake2s256) {
        dst->b2s = src->b2s;
    } else {
        dst->shake = src->shake;
    }
    JSValue obj = JS_NewObjectClass(ctx, g_hash_class_id);
    if (JS_IsException(obj)) {
        delete dst;
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, dst);
    return obj;
}

// ---- Native HMAC Handle ----
struct NativeHmac {
    HashAlgoSpec spec;
    mbedtls_md_context_t md_ctx;
    bool md_initialized = false;
    // For BLAKE2 HMAC: store inner hash state and opad block.
    std::vector<uint8_t> opad;
    Blake2bState b2b{};
    Blake2sState b2s{};
    bool finalized = false;

    NativeHmac() { mbedtls_md_init(&md_ctx); }
    ~NativeHmac() {
        if (md_initialized)
            mbedtls_md_free(&md_ctx);
        if (!opad.empty())
            mbedtls_platform_zeroize(opad.data(), opad.size());
    }
};

void hmac_finalizer(JSRuntime*, JSValue val) {
    auto* h = static_cast<NativeHmac*>(JS_GetOpaque(val, g_hmac_class_id));
    delete h;
}

JSValue js_hmac_create(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "hmacCreate requires algorithm and key");
    const char* raw = JS_ToCString(ctx, argv[0]);
    if (!raw)
        return JS_EXCEPTION;
    const HashAlgoSpec spec = lookup_hash_algo(normalize_algo_name(raw));
    JS_FreeCString(ctx, raw);
    if (spec.kind == HashAlgoKind::kInvalid || is_xof_hash(spec.kind)) {
        return throw_coded(ctx, "ERR_CRYPTO_HASH_UNKNOWN", "Invalid digest");
    }
    const uint8_t* key = nullptr;
    size_t key_len = 0;
    if (!read_bytes_view(ctx, argv[1], &key, &key_len)) {
        return JS_ThrowTypeError(ctx, "hmac key must be a byte view");
    }
    auto* h = new (std::nothrow) NativeHmac();
    if (!h)
        return JS_ThrowOutOfMemory(ctx);
    h->spec = spec;
    static const uint8_t kEmpty = 0;
    const uint8_t* kp = key_len > 0 && key ? key : &kEmpty;
    if (spec.kind == HashAlgoKind::kMbedMd) {
        const mbedtls_md_info_t* info = mbedtls_md_info_from_type(spec.md_type);
        if (!info || mbedtls_md_setup(&h->md_ctx, info, 1) != 0 ||
            mbedtls_md_hmac_starts(&h->md_ctx, kp, key_len) != 0) {
            delete h;
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                     "Failed to initialize HMAC");
        }
        h->md_initialized = true;
    } else {
        std::vector<uint8_t> kblock(spec.block_len, 0);
        if (key_len > spec.block_len) {
            compute_oneshot_hash(spec, kp, key_len, kblock.data());
        } else if (key_len > 0) {
            std::memcpy(kblock.data(), kp, key_len);
        }
        std::vector<uint8_t> ipad(spec.block_len);
        h->opad.resize(spec.block_len);
        for (size_t i = 0; i < spec.block_len; ++i) {
            ipad[i] = static_cast<uint8_t>(kblock[i] ^ 0x36u);
            h->opad[i] = static_cast<uint8_t>(kblock[i] ^ 0x5cu);
        }
        if (spec.kind == HashAlgoKind::kBlake2b512) {
            blake2b_init(&h->b2b, 64);
            blake2b_update(&h->b2b, ipad.data(), ipad.size());
        } else {
            blake2s_init(&h->b2s, 32);
            blake2s_update(&h->b2s, ipad.data(), ipad.size());
        }
        mbedtls_platform_zeroize(kblock.data(), kblock.size());
        mbedtls_platform_zeroize(ipad.data(), ipad.size());
    }
    JSValue obj = JS_NewObjectClass(ctx, g_hmac_class_id);
    if (JS_IsException(obj)) {
        delete h;
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, h);
    return obj;
}

JSValue js_hmac_update(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "hmacUpdate requires handle and data");
    auto* h = static_cast<NativeHmac*>(JS_GetOpaque2(ctx, argv[0], g_hmac_class_id));
    if (!h)
        return JS_EXCEPTION;
    if (h->finalized) {
        return throw_error_coded(ctx, "ERR_CRYPTO_HASH_FINALIZED", "Digest already called");
    }
    const uint8_t* data = nullptr;
    size_t len = 0;
    if (!read_bytes_view(ctx, argv[1], &data, &len)) {
        return JS_ThrowTypeError(ctx, "hmac data must be a byte view");
    }
    if (len > 0 && data) {
        if (h->spec.kind == HashAlgoKind::kMbedMd) {
            if (mbedtls_md_hmac_update(&h->md_ctx, data, len) != 0) {
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "HMAC update failed");
            }
        } else if (h->spec.kind == HashAlgoKind::kBlake2b512) {
            blake2b_update(&h->b2b, data, len);
        } else {
            blake2s_update(&h->b2s, data, len);
        }
    }
    return JS_UNDEFINED;
}

JSValue js_hmac_digest(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "hmacDigest requires handle");
    auto* h = static_cast<NativeHmac*>(JS_GetOpaque2(ctx, argv[0], g_hmac_class_id));
    if (!h)
        return JS_EXCEPTION;
    if (h->finalized) {
        return make_ab(ctx, nullptr, 0);
    }
    h->finalized = true;
    uint8_t out[64];
    if (h->spec.kind == HashAlgoKind::kMbedMd) {
        if (mbedtls_md_hmac_finish(&h->md_ctx, out) != 0) {
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "HMAC digest failed");
        }
    } else if (h->spec.kind == HashAlgoKind::kBlake2b512) {
        uint8_t inner[64];
        blake2b_final(&h->b2b, inner);
        Blake2bState ost;
        blake2b_init(&ost, 64);
        blake2b_update(&ost, h->opad.data(), h->opad.size());
        blake2b_update(&ost, inner, 64);
        blake2b_final(&ost, out);
    } else {
        uint8_t inner[32];
        blake2s_final(&h->b2s, inner);
        Blake2sState ost;
        blake2s_init(&ost, 32);
        blake2s_update(&ost, h->opad.data(), h->opad.size());
        blake2s_update(&ost, inner, 32);
        blake2s_final(&ost, out);
    }
    return make_ab(ctx, out, h->spec.digest_len);
}

// ---- Symmetric Ciphers (AES-CBC/CTR/ECB, AES-GCM, ChaCha20-Poly1305, AES-KW/KWP) ----
enum class CipherKind {
    kInvalid = 0,
    kMbedBlockOrStream,
    kAesGcm,
    kChaChaPoly,
    kAesKw,
};

struct CipherSpec {
    CipherKind kind;
    mbedtls_cipher_type_t mbed_type;
    size_t key_len;
    size_t iv_len; // For AES-GCM: 0 means variable >= 1
    bool is_ecb;
    bool is_cbc;
    bool is_kwp;
    CipherSpec()
        : kind(CipherKind::kInvalid), mbed_type(MBEDTLS_CIPHER_NONE), key_len(0), iv_len(0),
          is_ecb(false), is_cbc(false), is_kwp(false) {}
    CipherSpec(CipherKind k, mbedtls_cipher_type_t m, size_t kl, size_t il, bool ecb, bool cbc,
               bool kwp = false)
        : kind(k), mbed_type(m), key_len(kl), iv_len(il), is_ecb(ecb), is_cbc(cbc), is_kwp(kwp) {}
};

CipherSpec lookup_cipher_spec(const std::string& name) {
    if (name == "aes-128-cbc" || name == "aes128")
        return {CipherKind::kMbedBlockOrStream, MBEDTLS_CIPHER_AES_128_CBC, 16, 16, false, true};
    if (name == "aes-192-cbc" || name == "aes192")
        return {CipherKind::kMbedBlockOrStream, MBEDTLS_CIPHER_AES_192_CBC, 24, 16, false, true};
    if (name == "aes-256-cbc" || name == "aes256")
        return {CipherKind::kMbedBlockOrStream, MBEDTLS_CIPHER_AES_256_CBC, 32, 16, false, true};
    if (name == "aes-128-ctr")
        return {CipherKind::kMbedBlockOrStream, MBEDTLS_CIPHER_AES_128_CTR, 16, 16, false, false};
    if (name == "aes-192-ctr")
        return {CipherKind::kMbedBlockOrStream, MBEDTLS_CIPHER_AES_192_CTR, 24, 16, false, false};
    if (name == "aes-256-ctr")
        return {CipherKind::kMbedBlockOrStream, MBEDTLS_CIPHER_AES_256_CTR, 32, 16, false, false};
    if (name == "aes-128-ecb")
        return {CipherKind::kMbedBlockOrStream, MBEDTLS_CIPHER_AES_128_ECB, 16, 0, true, false};
    if (name == "aes-192-ecb")
        return {CipherKind::kMbedBlockOrStream, MBEDTLS_CIPHER_AES_192_ECB, 24, 0, true, false};
    if (name == "aes-256-ecb")
        return {CipherKind::kMbedBlockOrStream, MBEDTLS_CIPHER_AES_256_ECB, 32, 0, true, false};
    if (name == "aes-128-gcm")
        return {CipherKind::kAesGcm, MBEDTLS_CIPHER_NONE, 16, 0, false, false};
    if (name == "aes-192-gcm")
        return {CipherKind::kAesGcm, MBEDTLS_CIPHER_NONE, 24, 0, false, false};
    if (name == "aes-256-gcm")
        return {CipherKind::kAesGcm, MBEDTLS_CIPHER_NONE, 32, 0, false, false};
    if (name == "chacha20-poly1305")
        return {CipherKind::kChaChaPoly, MBEDTLS_CIPHER_NONE, 32, 12, false, false};
    if (name == "id-aes128-wrap" || name == "aes128-wrap")
        return {CipherKind::kAesKw, MBEDTLS_CIPHER_NONE, 16, 8, false, false, false};
    if (name == "id-aes192-wrap" || name == "aes192-wrap")
        return {CipherKind::kAesKw, MBEDTLS_CIPHER_NONE, 24, 8, false, false, false};
    if (name == "id-aes256-wrap" || name == "aes256-wrap")
        return {CipherKind::kAesKw, MBEDTLS_CIPHER_NONE, 32, 8, false, false, false};
    if (name == "id-aes128-wrap-pad" || name == "aes128-wrap-pad")
        return {CipherKind::kAesKw, MBEDTLS_CIPHER_NONE, 16, 4, false, false, true};
    if (name == "id-aes192-wrap-pad" || name == "aes192-wrap-pad")
        return {CipherKind::kAesKw, MBEDTLS_CIPHER_NONE, 24, 4, false, false, true};
    if (name == "id-aes256-wrap-pad" || name == "aes256-wrap-pad")
        return {CipherKind::kAesKw, MBEDTLS_CIPHER_NONE, 32, 4, false, false, true};
    return {};
}

// RFC 3394 (KW) & RFC 5649 (KWP) over mbedtls_aes_context
bool aes_kw_wrap_impl(const uint8_t* kek, size_t kek_len, const uint8_t* iv, size_t iv_len,
                      bool is_kwp, const uint8_t* in, size_t in_len, std::vector<uint8_t>* out) {
    static constexpr uint8_t kDefaultKwIv[8] = {0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6};
    static constexpr uint8_t kDefaultKwpIv[4] = {0xa6, 0x59, 0x59, 0xa6};
    uint8_t A[8]{};
    std::vector<uint8_t> padded;
    if (is_kwp) {
        if (in_len == 0 || in_len > (1u << 24))
            return false;
        const uint8_t* p4 = (iv && iv_len == 4) ? iv : kDefaultKwpIv;
        std::memcpy(A, p4, 4);
        const uint32_t mli = static_cast<uint32_t>(in_len);
        A[4] = static_cast<uint8_t>((mli >> 24) & 0xffu);
        A[5] = static_cast<uint8_t>((mli >> 16) & 0xffu);
        A[6] = static_cast<uint8_t>((mli >> 8) & 0xffu);
        A[7] = static_cast<uint8_t>(mli & 0xffu);
        const size_t pad_len = (8u - (in_len % 8u)) % 8u;
        padded.assign(in, in + in_len);
        padded.insert(padded.end(), pad_len, 0u);
    } else {
        if (in_len < 16u || (in_len % 8u) != 0)
            return false;
        const uint8_t* p8 = (iv && iv_len == 8) ? iv : kDefaultKwIv;
        std::memcpy(A, p8, 8);
        padded.assign(in, in + in_len);
    }
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    if (mbedtls_aes_setkey_enc(&aes, kek, static_cast<unsigned int>(kek_len * 8u)) != 0) {
        mbedtls_aes_free(&aes);
        return false;
    }
    const size_t n = padded.size() / 8u;
    out->assign(8u + padded.size(), 0u);
    if (is_kwp && n == 1u) {
        uint8_t blk[16];
        std::memcpy(blk, A, 8);
        std::memcpy(blk + 8, padded.data(), 8);
        const int rc = mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_ENCRYPT, blk, out->data());
        mbedtls_aes_free(&aes);
        mbedtls_platform_zeroize(blk, sizeof(blk));
        return rc == 0;
    }
    std::memcpy(out->data() + 8u, padded.data(), padded.size());
    uint8_t blk[16], enc[16];
    for (uint64_t j = 0; j < 6u; ++j) {
        for (size_t i = 1u; i <= n; ++i) {
            std::memcpy(blk, A, 8);
            std::memcpy(blk + 8, out->data() + i * 8u, 8);
            if (mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_ENCRYPT, blk, enc) != 0) {
                mbedtls_aes_free(&aes);
                return false;
            }
            const uint64_t t = n * j + i;
            for (int b = 0; b < 8; ++b) {
                A[b] = enc[b] ^ static_cast<uint8_t>((t >> (56 - b * 8)) & 0xffu);
            }
            std::memcpy(out->data() + i * 8u, enc + 8, 8);
        }
    }
    std::memcpy(out->data(), A, 8);
    mbedtls_aes_free(&aes);
    mbedtls_platform_zeroize(blk, sizeof(blk));
    mbedtls_platform_zeroize(enc, sizeof(enc));
    return true;
}

bool aes_kw_unwrap_impl(const uint8_t* kek, size_t kek_len, const uint8_t* iv, size_t iv_len,
                        bool is_kwp, const uint8_t* in, size_t in_len, std::vector<uint8_t>* out) {
    static constexpr uint8_t kDefaultKwIv[8] = {0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6};
    static constexpr uint8_t kDefaultKwpIv[4] = {0xa6, 0x59, 0x59, 0xa6};
    if ((in_len % 8u) != 0 || (is_kwp ? in_len < 16u : in_len < 24u))
        return false;
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    if (mbedtls_aes_setkey_dec(&aes, kek, static_cast<unsigned int>(kek_len * 8u)) != 0) {
        mbedtls_aes_free(&aes);
        return false;
    }
    const size_t n = (in_len / 8u) - 1u;
    uint8_t A[8];
    std::vector<uint8_t> R(n * 8u);
    if (is_kwp && n == 1u) {
        uint8_t dec[16];
        if (mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_DECRYPT, in, dec) != 0) {
            mbedtls_aes_free(&aes);
            return false;
        }
        std::memcpy(A, dec, 8);
        std::memcpy(R.data(), dec + 8, 8);
        mbedtls_platform_zeroize(dec, sizeof(dec));
    } else {
        std::memcpy(A, in, 8);
        std::memcpy(R.data(), in + 8, n * 8u);
        uint8_t blk[16], dec[16];
        for (int j = 5; j >= 0; --j) {
            for (size_t i = n; i >= 1u; --i) {
                const uint64_t t = n * static_cast<uint64_t>(j) + i;
                for (int b = 0; b < 8; ++b) {
                    blk[b] = A[b] ^ static_cast<uint8_t>((t >> (56 - b * 8)) & 0xffu);
                }
                std::memcpy(blk + 8, R.data() + (i - 1u) * 8u, 8);
                if (mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_DECRYPT, blk, dec) != 0) {
                    mbedtls_aes_free(&aes);
                    return false;
                }
                std::memcpy(A, dec, 8);
                std::memcpy(R.data() + (i - 1u) * 8u, dec + 8, 8);
            }
        }
        mbedtls_platform_zeroize(blk, sizeof(blk));
        mbedtls_platform_zeroize(dec, sizeof(dec));
    }
    mbedtls_aes_free(&aes);
    if (is_kwp) {
        const uint8_t* exp4 = (iv && iv_len == 4) ? iv : kDefaultKwpIv;
        if (ct_memcmp_const_time(A, exp4, 4) != 0)
            return false;
        const uint32_t mli = (static_cast<uint32_t>(A[4]) << 24) |
                             (static_cast<uint32_t>(A[5]) << 16) |
                             (static_cast<uint32_t>(A[6]) << 8) | static_cast<uint32_t>(A[7]);
        const size_t max_len = n * 8u;
        const size_t min_len = max_len >= 8u ? (max_len - 7u) : 1u;
        if (mli < min_len || mli > max_len)
            return false;
        uint8_t pad_or = 0;
        for (size_t i = mli; i < max_len; ++i)
            pad_or |= R[i];
        if (pad_or != 0)
            return false;
        out->assign(R.begin(), R.begin() + static_cast<ptrdiff_t>(mli));
        return true;
    }
    const uint8_t* exp8 = (iv && iv_len == 8) ? iv : kDefaultKwIv;
    if (ct_memcmp_const_time(A, exp8, 8) != 0)
        return false;
    *out = std::move(R);
    return true;
}

bool is_valid_gcm_tag_length(uint32_t len) {
    return len == 4 || len == 8 || (len >= 12 && len <= 16);
}

struct NativeCipher {
    CipherSpec spec;
    bool encrypt = true;
    bool finalized = false;
    bool data_started = false;
    bool auto_padding = true;
    uint32_t auth_tag_len = 16;
    bool auth_tag_len_explicit = false;
    bool has_auth_tag = false;
    uint8_t auth_tag[16]{};
    // AES-ECB partial-block buffer (AES-KW/KWP operates per update() slice)
    std::vector<uint8_t> ecb_buf;
    std::vector<uint8_t> kw_key;
    std::vector<uint8_t> kw_iv;
    mbedtls_cipher_context_t cipher_ctx;
    bool cipher_init = false;
    mbedtls_gcm_context gcm_ctx;
    bool gcm_init = false;
    mbedtls_chachapoly_context chacha_ctx;
    bool chacha_init = false;

    NativeCipher() {
        mbedtls_cipher_init(&cipher_ctx);
        mbedtls_gcm_init(&gcm_ctx);
        mbedtls_chachapoly_init(&chacha_ctx);
    }
    ~NativeCipher() {
        if (cipher_init)
            mbedtls_cipher_free(&cipher_ctx);
        if (gcm_init)
            mbedtls_gcm_free(&gcm_ctx);
        if (chacha_init)
            mbedtls_chachapoly_free(&chacha_ctx);
        mbedtls_platform_zeroize(auth_tag, sizeof(auth_tag));
        if (!ecb_buf.empty())
            mbedtls_platform_zeroize(ecb_buf.data(), ecb_buf.size());
        if (!kw_key.empty())
            mbedtls_platform_zeroize(kw_key.data(), kw_key.size());
        if (!kw_iv.empty())
            mbedtls_platform_zeroize(kw_iv.data(), kw_iv.size());
    }
};

void cipher_finalizer(JSRuntime*, JSValue val) {
    auto* c = static_cast<NativeCipher*>(JS_GetOpaque(val, g_cipher_class_id));
    delete c;
}

JSValue js_cipher_create(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 4)
        return JS_ThrowTypeError(ctx, "cipherCreate requires algorithm, key, iv, encrypt");
    const char* raw = JS_ToCString(ctx, argv[0]);
    if (!raw)
        return JS_EXCEPTION;
    const CipherSpec spec = lookup_cipher_spec(normalize_algo_name(raw));
    JS_FreeCString(ctx, raw);
    if (spec.kind == CipherKind::kInvalid) {
        return throw_coded(ctx, "ERR_CRYPTO_UNKNOWN_CIPHER", "Unknown cipher");
    }
    const int enc_bool = JS_ToBool(ctx, argv[3]);
    if (enc_bool < 0)
        return JS_EXCEPTION;
    const bool encrypt = enc_bool != 0;
    uint32_t requested_tag_len = 0;
    bool tag_len_explicit = false;
    if (argc >= 5 && !JS_IsUndefined(argv[4])) {
        int32_t tl = 0;
        if (JS_ToInt32(ctx, &tl, argv[4]) < 0)
            return JS_EXCEPTION;
        if (tl < 0) {
            return throw_coded(ctx, "ERR_CRYPTO_INVALID_AUTH_TAG",
                               "Invalid authentication tag length", true);
        }
        if (tl > 0) {
            requested_tag_len = static_cast<uint32_t>(tl);
            tag_len_explicit = true;
        }
    }
    const uint8_t* key = nullptr;
    size_t key_len = 0;
    const uint8_t* iv = nullptr;
    size_t iv_len = 0;
    if (!read_bytes_view(ctx, argv[1], &key, &key_len) ||
        !read_bytes_view(ctx, argv[2], &iv, &iv_len)) {
        return JS_ThrowTypeError(ctx, "cipher key and iv must be byte views");
    }
    if (key_len != spec.key_len) {
        return throw_coded(ctx, "ERR_CRYPTO_INVALID_KEYLEN", "Invalid key length", true);
    }

    auto* c = new (std::nothrow) NativeCipher();
    if (!c)
        return JS_ThrowOutOfMemory(ctx);
    c->spec = spec;
    c->encrypt = encrypt;

    if (spec.kind == CipherKind::kAesGcm) {
        if (iv_len == 0) {
            delete c;
            return throw_coded(ctx, "ERR_CRYPTO_INVALID_IV", "Invalid initialization vector", true);
        }
        if (tag_len_explicit) {
            if (!is_valid_gcm_tag_length(requested_tag_len)) {
                delete c;
                return throw_coded(ctx, "ERR_CRYPTO_INVALID_AUTH_TAG",
                                   "Invalid authentication tag length", true);
            }
            c->auth_tag_len = requested_tag_len;
            c->auth_tag_len_explicit = true;
        } else {
            c->auth_tag_len = 16;
            c->auth_tag_len_explicit = false;
        }
        if (mbedtls_gcm_setkey(&c->gcm_ctx, MBEDTLS_CIPHER_ID_AES, key,
                               static_cast<unsigned int>(key_len * 8)) != 0 ||
            mbedtls_gcm_starts(&c->gcm_ctx, encrypt ? MBEDTLS_GCM_ENCRYPT : MBEDTLS_GCM_DECRYPT, iv,
                               iv_len) != 0) {
            delete c;
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                     "Failed to initialize AES-GCM");
        }
        c->gcm_init = true;
    } else if (spec.kind == CipherKind::kChaChaPoly) {
        if (iv_len != 12) {
            delete c;
            return throw_coded(ctx, "ERR_CRYPTO_INVALID_IV",
                               "ChaCha20-Poly1305 requires a 12-byte IV", true);
        }
        if (tag_len_explicit && requested_tag_len != 16) {
            delete c;
            return throw_coded(ctx, "ERR_CRYPTO_INVALID_AUTH_TAG",
                               "ChaCha20-Poly1305 requires a 16-byte authentication tag", true);
        }
        c->auth_tag_len = 16;
        c->auth_tag_len_explicit = true;
        if (mbedtls_chachapoly_setkey(&c->chacha_ctx, key) != 0 ||
            mbedtls_chachapoly_starts(&c->chacha_ctx, iv,
                                      encrypt ? MBEDTLS_CHACHAPOLY_ENCRYPT
                                              : MBEDTLS_CHACHAPOLY_DECRYPT) != 0) {
            delete c;
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                     "Failed to initialize ChaCha20-Poly1305");
        }
        c->chacha_init = true;
    } else if (spec.kind == CipherKind::kAesKw) {
        if (iv_len != 0 && iv_len != spec.iv_len) {
            delete c;
            return throw_coded(ctx, "ERR_CRYPTO_INVALID_IV", "Invalid initialization vector", true);
        }
        c->kw_key.assign(key, key + key_len);
        if (iv && iv_len > 0)
            c->kw_iv.assign(iv, iv + iv_len);
    } else {
        if (spec.is_ecb) {
            if (iv_len != 0) {
                delete c;
                return throw_coded(ctx, "ERR_CRYPTO_INVALID_IV", "ECB mode does not accept an IV",
                                   true);
            }
        } else if (iv_len != spec.iv_len) {
            delete c;
            return throw_coded(ctx, "ERR_CRYPTO_INVALID_IV", "Invalid initialization vector", true);
        }
        const mbedtls_cipher_info_t* info = mbedtls_cipher_info_from_type(spec.mbed_type);
        if (!info || mbedtls_cipher_setup(&c->cipher_ctx, info) != 0 ||
            mbedtls_cipher_setkey(&c->cipher_ctx, key, static_cast<int>(key_len * 8),
                                  encrypt ? MBEDTLS_ENCRYPT : MBEDTLS_DECRYPT) != 0) {
            delete c;
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                     "Failed to initialize cipher");
        }
        c->cipher_init = true;
        if (spec.is_cbc) {
            (void)mbedtls_cipher_set_padding_mode(&c->cipher_ctx, MBEDTLS_PADDING_PKCS7);
        }
        if (!spec.is_ecb && mbedtls_cipher_set_iv(&c->cipher_ctx, iv, iv_len) != 0) {
            delete c;
            return throw_coded(ctx, "ERR_CRYPTO_INVALID_IV", "Invalid initialization vector", true);
        }
        if (mbedtls_cipher_reset(&c->cipher_ctx) != 0) {
            delete c;
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "Cipher reset failed");
        }
    }

    JSValue obj = JS_NewObjectClass(ctx, g_cipher_class_id);
    if (JS_IsException(obj)) {
        delete c;
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, c);
    return obj;
}

JSValue js_cipher_set_aad(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "setAAD requires handle and buffer");
    auto* c = static_cast<NativeCipher*>(JS_GetOpaque2(ctx, argv[0], g_cipher_class_id));
    if (!c)
        return JS_EXCEPTION;
    if (c->spec.kind != CipherKind::kAesGcm && c->spec.kind != CipherKind::kChaChaPoly) {
        return throw_coded(ctx, "ERR_CRYPTO_INVALID_STATE", "AAD is only valid for AEAD ciphers");
    }
    if (c->finalized || c->data_started) {
        return throw_coded(ctx, "ERR_CRYPTO_INVALID_STATE", "Cannot set AAD after update/final");
    }
    const uint8_t* aad = nullptr;
    size_t aad_len = 0;
    if (!read_bytes_view(ctx, argv[1], &aad, &aad_len)) {
        return JS_ThrowTypeError(ctx, "AAD must be a byte view");
    }
    if (aad_len > 0 && aad) {
        int rc = 0;
        if (c->spec.kind == CipherKind::kAesGcm) {
            rc = mbedtls_gcm_update_ad(&c->gcm_ctx, aad, aad_len);
        } else {
            rc = mbedtls_chachapoly_update_aad(&c->chacha_ctx, aad, aad_len);
        }
        if (rc != 0) {
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "Failed to set AAD");
        }
    }
    return JS_UNDEFINED;
}

JSValue js_cipher_set_auth_tag(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "setAuthTag requires handle and buffer");
    auto* c = static_cast<NativeCipher*>(JS_GetOpaque2(ctx, argv[0], g_cipher_class_id));
    if (!c)
        return JS_EXCEPTION;
    if ((c->spec.kind != CipherKind::kAesGcm && c->spec.kind != CipherKind::kChaChaPoly) ||
        c->encrypt || c->finalized) {
        return throw_coded(ctx, "ERR_CRYPTO_INVALID_STATE",
                           "setAuthTag is only valid on an active AEAD decipher");
    }
    const uint8_t* tag = nullptr;
    size_t tag_len = 0;
    if (!read_bytes_view(ctx, argv[1], &tag, &tag_len)) {
        return JS_ThrowTypeError(ctx, "auth tag must be a byte view");
    }
    // NC-P1-1.1: Strict NIST SP 800-38D / RFC 8439 auth tag length enforcement!
    // Defeats 1-byte AES-GCM tag truncation forgery.
    if (c->spec.kind == CipherKind::kChaChaPoly) {
        if (tag_len != 16) {
            return throw_coded(
                ctx, "ERR_CRYPTO_INVALID_AUTH_TAG",
                "Invalid authentication tag length (ChaCha20-Poly1305 requires 16 bytes)", true);
        }
    } else {
        // AES-GCM
        if (c->auth_tag_len_explicit) {
            if (tag_len != c->auth_tag_len) {
                return throw_coded(ctx, "ERR_CRYPTO_INVALID_AUTH_TAG",
                                   "Invalid authentication tag length", true);
            }
        } else {
            if (!is_valid_gcm_tag_length(static_cast<uint32_t>(tag_len))) {
                return throw_coded(
                    ctx, "ERR_CRYPTO_INVALID_AUTH_TAG",
                    "Invalid authentication tag length (AES-GCM requires 4, 8, or 12..16 bytes)",
                    true);
            }
            c->auth_tag_len = static_cast<uint32_t>(tag_len);
        }
    }
    std::memcpy(c->auth_tag, tag, tag_len);
    c->has_auth_tag = true;
    return JS_UNDEFINED;
}

JSValue js_cipher_set_auto_padding(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "setAutoPadding requires handle and flag");
    auto* c = static_cast<NativeCipher*>(JS_GetOpaque2(ctx, argv[0], g_cipher_class_id));
    if (!c)
        return JS_EXCEPTION;
    if (c->finalized) {
        return throw_coded(ctx, "ERR_CRYPTO_INVALID_STATE", "Cipher already finalized");
    }
    c->auto_padding = JS_ToBool(ctx, argv[1]) != 0;
    if (c->spec.kind == CipherKind::kMbedBlockOrStream && c->spec.is_cbc) {
        (void)mbedtls_cipher_set_padding_mode(
            &c->cipher_ctx, c->auto_padding ? MBEDTLS_PADDING_PKCS7 : MBEDTLS_PADDING_NONE);
    }
    return JS_UNDEFINED;
}

JSValue js_cipher_update(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "cipherUpdate requires handle and data");
    auto* c = static_cast<NativeCipher*>(JS_GetOpaque2(ctx, argv[0], g_cipher_class_id));
    if (!c)
        return JS_EXCEPTION;
    if (c->finalized) {
        return throw_coded(ctx, "ERR_CRYPTO_INVALID_STATE", "Cipher already finalized");
    }
    const uint8_t* in = nullptr;
    size_t in_len = 0;
    if (!read_bytes_view(ctx, argv[1], &in, &in_len)) {
        return JS_ThrowTypeError(ctx, "cipher data must be a byte view");
    }
    if (in_len == 0)
        return make_ab(ctx, nullptr, 0);
    c->data_started = true;

    try {
        if (c->spec.kind == CipherKind::kAesGcm) {
            std::vector<uint8_t> out(in_len + 16);
            size_t out_len = 0;
            if (mbedtls_gcm_update(&c->gcm_ctx, in, in_len, out.data(), out.size(), &out_len) !=
                0) {
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                         "AES-GCM update failed");
            }
            return make_ab(ctx, out.data(), out_len);
        }
        if (c->spec.kind == CipherKind::kChaChaPoly) {
            std::vector<uint8_t> out(in_len);
            if (mbedtls_chachapoly_update(&c->chacha_ctx, in_len, in, out.data()) != 0) {
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                         "ChaCha20-Poly1305 update failed");
            }
            return make_ab(ctx, out.data(), out.size());
        }
        if (c->spec.kind == CipherKind::kAesKw) {
            if (in_len > 16u * 1024u * 1024u) {
                return throw_coded(ctx, "ERR_OUT_OF_RANGE", "AES-KW input exceeds limit", true);
            }
            std::vector<uint8_t> out;
            const bool ok =
                c->encrypt ? aes_kw_wrap_impl(c->kw_key.data(), c->kw_key.size(),
                                              c->kw_iv.empty() ? nullptr : c->kw_iv.data(),
                                              c->kw_iv.size(), c->spec.is_kwp, in, in_len, &out)
                           : aes_kw_unwrap_impl(c->kw_key.data(), c->kw_key.size(),
                                                c->kw_iv.empty() ? nullptr : c->kw_iv.data(),
                                                c->kw_iv.size(), c->spec.is_kwp, in, in_len, &out);
            if (!ok) {
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                         c->encrypt ? "AES-KW wrap failed"
                                                    : "AES-KW unwrap failed");
            }
            return make_ab(ctx, out.data(), out.size());
        }
        if (c->spec.is_ecb) {
            // Buffer ECB blocks so multi-block update + PKCS#7 padding match Node.js
            c->ecb_buf.insert(c->ecb_buf.end(), in, in + in_len);
            size_t ready = (c->ecb_buf.size() / 16u) * 16u;
            if (!c->encrypt && c->auto_padding && ready > 0 && ready == c->ecb_buf.size()) {
                // Keep final block for PKCS#7 unpadding in final()
                ready -= 16u;
            }
            if (ready == 0)
                return make_ab(ctx, nullptr, 0);
            std::vector<uint8_t> out(ready);
            for (size_t off = 0; off < ready; off += 16u) {
                size_t olen = 0;
                if (mbedtls_cipher_update(&c->cipher_ctx, c->ecb_buf.data() + off, 16u,
                                          out.data() + off, &olen) != 0 ||
                    olen != 16u) {
                    return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                             "ECB update failed");
                }
            }
            c->ecb_buf.erase(c->ecb_buf.begin(),
                             c->ecb_buf.begin() + static_cast<ptrdiff_t>(ready));
            return make_ab(ctx, out.data(), out.size());
        }
        std::vector<uint8_t> out(in_len + 32);
        size_t out_len = 0;
        if (mbedtls_cipher_update(&c->cipher_ctx, in, in_len, out.data(), &out_len) != 0) {
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "Cipher update failed");
        }
        return make_ab(ctx, out.data(), out_len);
    } catch (const std::bad_alloc&) {
        return JS_ThrowOutOfMemory(ctx);
    }
}

JSValue js_cipher_final(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "cipherFinal requires handle");
    auto* c = static_cast<NativeCipher*>(JS_GetOpaque2(ctx, argv[0], g_cipher_class_id));
    if (!c)
        return JS_EXCEPTION;
    if (c->finalized) {
        return throw_coded(ctx, "ERR_CRYPTO_INVALID_STATE", "Cipher already finalized");
    }
    c->finalized = true;

    if (c->spec.kind == CipherKind::kAesGcm) {
        uint8_t tail[32];
        size_t tail_len = 0;
        uint8_t computed_tag[16];
        if (!c->encrypt && !c->has_auth_tag) {
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                     "Unsupported state or unable to authenticate data");
        }
        if (mbedtls_gcm_finish(&c->gcm_ctx, tail, sizeof(tail), &tail_len, computed_tag,
                               c->auth_tag_len) != 0) {
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                     "Unsupported state or unable to authenticate data");
        }
        if (c->encrypt) {
            std::memcpy(c->auth_tag, computed_tag, c->auth_tag_len);
            c->has_auth_tag = true;
        } else {
            if (ct_memcmp_const_time(computed_tag, c->auth_tag, c->auth_tag_len) != 0) {
                mbedtls_platform_zeroize(tail, sizeof(tail));
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                         "Unsupported state or unable to authenticate data");
            }
        }
        return make_ab(ctx, tail, tail_len);
    }

    if (c->spec.kind == CipherKind::kChaChaPoly) {
        uint8_t computed_tag[16];
        if (!c->encrypt && !c->has_auth_tag) {
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                     "Unsupported state or unable to authenticate data");
        }
        if (mbedtls_chachapoly_finish(&c->chacha_ctx, computed_tag) != 0) {
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                     "Unsupported state or unable to authenticate data");
        }
        if (c->encrypt) {
            std::memcpy(c->auth_tag, computed_tag, 16);
            c->has_auth_tag = true;
        } else {
            if (ct_memcmp_const_time(computed_tag, c->auth_tag, 16) != 0) {
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                         "Unsupported state or unable to authenticate data");
            }
        }
        return make_ab(ctx, nullptr, 0);
    }

    if (c->spec.kind == CipherKind::kAesKw) {
        return make_ab(ctx, nullptr, 0);
    }

    if (c->spec.is_ecb) {
        if (c->encrypt) {
            if (c->auto_padding) {
                const uint8_t pad = static_cast<uint8_t>(16u - (c->ecb_buf.size() % 16u));
                c->ecb_buf.insert(c->ecb_buf.end(), pad, pad);
            } else if ((c->ecb_buf.size() % 16u) != 0) {
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                         "Wrong final block length");
            }
            if (c->ecb_buf.empty())
                return make_ab(ctx, nullptr, 0);
            std::vector<uint8_t> out(c->ecb_buf.size());
            for (size_t off = 0; off < c->ecb_buf.size(); off += 16u) {
                size_t olen = 0;
                if (mbedtls_cipher_update(&c->cipher_ctx, c->ecb_buf.data() + off, 16u,
                                          out.data() + off, &olen) != 0 ||
                    olen != 16u) {
                    return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                             "ECB final failed");
                }
            }
            c->ecb_buf.clear();
            return make_ab(ctx, out.data(), out.size());
        } else {
            if ((c->ecb_buf.size() % 16u) != 0) {
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                         "Wrong final block length");
            }
            if (c->ecb_buf.empty()) {
                if (c->auto_padding) {
                    return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "Bad decrypt");
                }
                return make_ab(ctx, nullptr, 0);
            }
            std::vector<uint8_t> out(c->ecb_buf.size());
            for (size_t off = 0; off < c->ecb_buf.size(); off += 16u) {
                size_t olen = 0;
                if (mbedtls_cipher_update(&c->cipher_ctx, c->ecb_buf.data() + off, 16u,
                                          out.data() + off, &olen) != 0 ||
                    olen != 16u) {
                    return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                             "ECB final failed");
                }
            }
            c->ecb_buf.clear();
            if (c->auto_padding) {
                const uint8_t pad = out.back();
                if (pad == 0 || pad > 16u || pad > out.size()) {
                    return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "Bad decrypt");
                }
                uint8_t bad = 0;
                for (size_t i = 0; i < pad; ++i) {
                    bad |= static_cast<uint8_t>(out[out.size() - 1 - i] ^ pad);
                }
                if (bad != 0) {
                    return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "Bad decrypt");
                }
                out.resize(out.size() - pad);
            }
            return make_ab(ctx, out.data(), out.size());
        }
    }

    uint8_t out[64];
    size_t out_len = 0;
    if (mbedtls_cipher_finish(&c->cipher_ctx, out, &out_len) != 0) {
        return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                 "Unsupported state or unable to authenticate data");
    }
    return make_ab(ctx, out, out_len);
}

JSValue js_cipher_get_auth_tag(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "getAuthTag requires handle");
    auto* c = static_cast<NativeCipher*>(JS_GetOpaque2(ctx, argv[0], g_cipher_class_id));
    if (!c)
        return JS_EXCEPTION;
    if ((c->spec.kind != CipherKind::kAesGcm && c->spec.kind != CipherKind::kChaChaPoly) ||
        !c->encrypt || !c->finalized || !c->has_auth_tag) {
        return throw_coded(ctx, "ERR_CRYPTO_INVALID_STATE",
                           "Unable to get auth tag before final()");
    }
    return make_ab(ctx, c->auth_tag, c->auth_tag_len);
}

// ---- Base64URL helpers for JWK ----
std::string b64url_encode(const uint8_t* data, size_t len) {
    if (len == 0)
        return {};
    size_t olen = 0;
    (void)mbedtls_base64_encode(nullptr, 0, &olen, data, len);
    std::string b64(olen, '\0');
    if (mbedtls_base64_encode(reinterpret_cast<unsigned char*>(&b64[0]), b64.size(), &olen, data,
                              len) != 0) {
        return {};
    }
    b64.resize(olen);
    while (!b64.empty() && b64.back() == '=')
        b64.pop_back();
    for (char& ch : b64) {
        if (ch == '+')
            ch = '-';
        else if (ch == '/')
            ch = '_';
    }
    return b64;
}

bool b64url_decode(const std::string& in, std::vector<uint8_t>* out) {
    std::string b64 = in;
    for (char& ch : b64) {
        if (ch == '-')
            ch = '+';
        else if (ch == '_')
            ch = '/';
    }
    while ((b64.size() & 3u) != 0)
        b64.push_back('=');
    size_t olen = 0;
    const int rc1 = mbedtls_base64_decode(
        nullptr, 0, &olen, reinterpret_cast<const unsigned char*>(b64.data()), b64.size());
    if (rc1 != MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL && rc1 != 0)
        return false;
    out->assign(olen, 0);
    if (olen == 0)
        return true;
    if (mbedtls_base64_decode(out->data(), out->size(), &olen,
                              reinterpret_cast<const unsigned char*>(b64.data()),
                              b64.size()) != 0) {
        return false;
    }
    out->resize(olen);
    return true;
}

// ---- PEM / RFC 8410 OKP DER helpers ----

bool decode_pem_block(const uint8_t* data, size_t len, const char* begin_marker,
                      const char* end_marker, std::vector<uint8_t>* der_out) {
    const std::string s(reinterpret_cast<const char*>(data), len);
    const size_t bpos = s.find(begin_marker);
    if (bpos == std::string::npos)
        return false;
    const size_t start = bpos + std::strlen(begin_marker);
    const size_t epos = s.find(end_marker, start);
    if (epos == std::string::npos)
        return false;
    std::string b64;
    b64.reserve(epos - start);
    for (size_t i = start; i < epos; ++i) {
        const unsigned char ch = static_cast<unsigned char>(s[i]);
        if (!std::isspace(ch))
            b64.push_back(static_cast<char>(ch));
    }
    size_t olen = 0;
    const int rc1 = mbedtls_base64_decode(
        nullptr, 0, &olen, reinterpret_cast<const unsigned char*>(b64.data()), b64.size());
    if (rc1 != MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL && rc1 != 0)
        return false;
    der_out->assign(olen, 0);
    if (olen == 0)
        return false;
    if (mbedtls_base64_decode(der_out->data(), der_out->size(), &olen,
                              reinterpret_cast<const unsigned char*>(b64.data()),
                              b64.size()) != 0) {
        return false;
    }
    der_out->resize(olen);
    return true;
}

std::string encode_pem_block(const uint8_t* der, size_t len, const char* label) {
    size_t olen = 0;
    (void)mbedtls_base64_encode(nullptr, 0, &olen, der, len);
    std::string b64(olen, '\0');
    if (mbedtls_base64_encode(reinterpret_cast<unsigned char*>(&b64[0]), b64.size(), &olen, der,
                              len) != 0) {
        return {};
    }
    b64.resize(olen);
    std::string pem = "-----BEGIN ";
    pem += label;
    pem += "-----\n";
    for (size_t i = 0; i < b64.size(); i += 64) {
        pem.append(b64, i, std::min<size_t>(64, b64.size() - i));
        pem.push_back('\n');
    }
    pem += "-----END ";
    pem += label;
    pem += "-----\n";
    return pem;
}

bool parse_okp_spki_der(const uint8_t* der, size_t len, KeyFamily* fam_out,
                        std::vector<uint8_t>* pub_out) {
    unsigned char* p = const_cast<unsigned char*>(der);
    const unsigned char* end = der + len;
    size_t seq_len = 0;
    if (mbedtls_asn1_get_tag(&p, end, &seq_len, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE) !=
            0 ||
        p + seq_len != end)
        return false;
    size_t alg_len = 0;
    if (mbedtls_asn1_get_tag(&p, end, &alg_len, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE) !=
        0)
        return false;
    unsigned char* alg_end = p + alg_len;
    size_t oid_len = 0;
    if (mbedtls_asn1_get_tag(&p, alg_end, &oid_len, MBEDTLS_ASN1_OID) != 0 || oid_len != 3 ||
        p[0] != 0x2bu || p[1] != 0x65u || p + oid_len != alg_end)
        return false;
    const uint8_t last = p[2];
    size_t expected_len = 0;
    if (last == 0x6eu) {
        *fam_out = KeyFamily::kX25519;
        expected_len = 32u;
    } else if (last == 0x6fu) {
        *fam_out = KeyFamily::kX448;
        expected_len = 56u;
    } else if (last == 0x70u) {
        *fam_out = KeyFamily::kEd25519;
        expected_len = 32u;
    } else if (last == 0x71u) {
        *fam_out = KeyFamily::kEd448;
        expected_len = 57u;
    } else {
        return false;
    }
    p = alg_end;
    mbedtls_asn1_bitstring bs{};
    if (mbedtls_asn1_get_bitstring(&p, end, &bs) != 0 || p != end || bs.unused_bits != 0 ||
        bs.len != expected_len)
        return false;
    pub_out->assign(bs.p, bs.p + bs.len);
    return true;
}

bool parse_okp_pkcs8_der(const uint8_t* der, size_t len, KeyFamily* fam_out,
                         std::vector<uint8_t>* priv_out) {
    unsigned char* p = const_cast<unsigned char*>(der);
    const unsigned char* end = der + len;
    size_t seq_len = 0;
    if (mbedtls_asn1_get_tag(&p, end, &seq_len, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE) !=
            0 ||
        p + seq_len != end)
        return false;
    int version = 0;
    if (mbedtls_asn1_get_int(&p, end, &version) != 0 || (version != 0 && version != 1))
        return false;
    size_t alg_len = 0;
    if (mbedtls_asn1_get_tag(&p, end, &alg_len, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE) !=
        0)
        return false;
    unsigned char* alg_end = p + alg_len;
    size_t oid_len = 0;
    if (mbedtls_asn1_get_tag(&p, alg_end, &oid_len, MBEDTLS_ASN1_OID) != 0 || oid_len != 3 ||
        p[0] != 0x2bu || p[1] != 0x65u || p + oid_len != alg_end)
        return false;
    const uint8_t last = p[2];
    size_t expected_len = 0;
    if (last == 0x6eu) {
        *fam_out = KeyFamily::kX25519;
        expected_len = 32u;
    } else if (last == 0x6fu) {
        *fam_out = KeyFamily::kX448;
        expected_len = 56u;
    } else if (last == 0x70u) {
        *fam_out = KeyFamily::kEd25519;
        expected_len = 32u;
    } else if (last == 0x71u) {
        *fam_out = KeyFamily::kEd448;
        expected_len = 57u;
    } else {
        return false;
    }
    p = alg_end;
    size_t oct_len = 0;
    if (mbedtls_asn1_get_tag(&p, end, &oct_len, MBEDTLS_ASN1_OCTET_STRING) != 0)
        return false;
    unsigned char* inner = p;
    const unsigned char* inner_end = p + oct_len;
    size_t seed_len = 0;
    if (mbedtls_asn1_get_tag(&inner, inner_end, &seed_len, MBEDTLS_ASN1_OCTET_STRING) != 0 ||
        seed_len != expected_len || inner + seed_len != inner_end)
        return false;
    p = const_cast<unsigned char*>(inner_end);
    if (p != end) {
        if (version == 0) {
            size_t attr_len = 0;
            if (mbedtls_asn1_get_tag(&p, end, &attr_len,
                                     MBEDTLS_ASN1_CONTEXT_SPECIFIC | MBEDTLS_ASN1_CONSTRUCTED |
                                         0) != 0 ||
                p + attr_len != end) {
                return false;
            }
        } else {
            if (p < end && *p == (MBEDTLS_ASN1_CONTEXT_SPECIFIC | MBEDTLS_ASN1_CONSTRUCTED | 0)) {
                size_t attr_len = 0;
                if (mbedtls_asn1_get_tag(&p, end, &attr_len,
                                         MBEDTLS_ASN1_CONTEXT_SPECIFIC | MBEDTLS_ASN1_CONSTRUCTED |
                                             0) != 0) {
                    return false;
                }
                p += attr_len;
            }
            if (p < end && *p == (MBEDTLS_ASN1_CONTEXT_SPECIFIC | 1)) {
                size_t pub_len = 0;
                if (mbedtls_asn1_get_tag(&p, end, &pub_len, MBEDTLS_ASN1_CONTEXT_SPECIFIC | 1) !=
                        0 ||
                    pub_len != expected_len + 1 || p[0] != 0) {
                    return false;
                }
                p += pub_len;
            }
            if (p != end)
                return false;
        }
    }
    priv_out->assign(inner, inner + seed_len);
    return true;
}

bool derive_okp_public_from_private(KeyFamily fam, const std::vector<uint8_t>& priv,
                                    std::vector<uint8_t>* pub_out) {
    if (fam == KeyFamily::kEd448 && priv.size() == 57u) {
        return crypto_generate_ed448_pub(priv.data(), pub_out);
    }
    if ((fam == KeyFamily::kX25519 && priv.size() == 32u) ||
        (fam == KeyFamily::kX448 && priv.size() == 56u)) {
        // PR32-R2-P1-5: Clamp a temporary copy per RFC 7748 before passing to mbedtls_ecp_mul
        // so unclamped PKCS#8 / JWK private keys are accepted while preserving raw seed in okp_priv.
        std::vector<uint8_t> clamped(priv);
        ZeroizeGuard clamped_guard(clamped.data(), clamped.size());
        if (fam == KeyFamily::kX25519) {
            clamped[0] &= 248u;
            clamped[31] = static_cast<uint8_t>((clamped[31] & 127u) | 64u);
        } else {
            clamped[0] &= 252u;
            clamped[55] |= 128u;
        }
        const mbedtls_ecp_group_id gid =
            (fam == KeyFamily::kX25519) ? MBEDTLS_ECP_DP_CURVE25519 : MBEDTLS_ECP_DP_CURVE448;
        mbedtls_ecp_group grp;
        mbedtls_mpi d;
        mbedtls_ecp_point Q;
        mbedtls_ecp_group_init(&grp);
        mbedtls_mpi_init(&d);
        mbedtls_ecp_point_init(&Q);
        bool ok = (mbedtls_ecp_group_load(&grp, gid) == 0) &&
                  (mbedtls_mpi_read_binary_le(&d, clamped.data(), clamped.size()) == 0) &&
                  (mbedtls_ecp_mul(&grp, &Q, &d, &grp.G, mbedtls_os_rng, nullptr) == 0);
        if (ok) {
            pub_out->assign(priv.size(), 0u);
            ok = (mbedtls_mpi_write_binary_le(&Q.MBEDTLS_PRIVATE(X), pub_out->data(),
                                              pub_out->size()) == 0);
        }
        mbedtls_ecp_point_free(&Q);
        mbedtls_mpi_free(&d);
        mbedtls_ecp_group_free(&grp);
        return ok;
    }
    return false;
}

const char* oid_to_pss_hash_name(const unsigned char* oid, size_t len) {
    static constexpr uint8_t kSha1[] = {0x2b, 0x0e, 0x03, 0x02, 0x1a};
    static constexpr uint8_t kSha256[] = {0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x01};
    static constexpr uint8_t kSha384[] = {0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x02};
    static constexpr uint8_t kSha512[] = {0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x03};
    static constexpr uint8_t kSha224[] = {0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x04};
    if (len == sizeof(kSha1) && std::memcmp(oid, kSha1, len) == 0)
        return "sha1";
    if (len == sizeof(kSha256) && std::memcmp(oid, kSha256, len) == 0)
        return "sha256";
    if (len == sizeof(kSha384) && std::memcmp(oid, kSha384, len) == 0)
        return "sha384";
    if (len == sizeof(kSha512) && std::memcmp(oid, kSha512, len) == 0)
        return "sha512";
    if (len == sizeof(kSha224) && std::memcmp(oid, kSha224, len) == 0)
        return "sha224";
    return nullptr;
}

void parse_rsa_pss_alg_params(const unsigned char* p, const unsigned char* end,
                              RsaPssKeyParams* out) {
    if (!out || p >= end)
        return;
    unsigned char* cur = const_cast<unsigned char*>(p);
    size_t seq_len = 0;
    if (mbedtls_asn1_get_tag(&cur, end, &seq_len,
                             MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE) != 0) {
        return;
    }
    const unsigned char* seq_end = cur + seq_len;
    if (seq_len == 0)
        return;
    out->has_params = true;
    out->hash_algo = "sha1";
    out->mgf1_algo = "sha1";
    out->salt_len = 20;
    while (cur < seq_end) {
        const unsigned char tag = *cur;
        size_t flen = 0;
        if (mbedtls_asn1_get_tag(&cur, seq_end, &flen, tag) != 0)
            break;
        unsigned char* fp = cur;
        const unsigned char* fend = cur + flen;
        if (tag == (MBEDTLS_ASN1_CONTEXT_SPECIFIC | MBEDTLS_ASN1_CONSTRUCTED | 0)) {
            size_t alen = 0;
            if (mbedtls_asn1_get_tag(&fp, fend, &alen,
                                     MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE) == 0) {
                size_t olen = 0;
                if (mbedtls_asn1_get_tag(&fp, fp + alen, &olen, MBEDTLS_ASN1_OID) == 0) {
                    if (const char* hn = oid_to_pss_hash_name(fp, olen))
                        out->hash_algo = hn;
                }
            }
        } else if (tag == (MBEDTLS_ASN1_CONTEXT_SPECIFIC | MBEDTLS_ASN1_CONSTRUCTED | 1)) {
            size_t alen = 0;
            if (mbedtls_asn1_get_tag(&fp, fend, &alen,
                                     MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE) == 0) {
                const unsigned char* aend = fp + alen;
                size_t olen = 0;
                if (mbedtls_asn1_get_tag(&fp, aend, &olen, MBEDTLS_ASN1_OID) == 0) {
                    fp += olen;
                    size_t hseq = 0;
                    if (mbedtls_asn1_get_tag(&fp, aend, &hseq,
                                             MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE) ==
                        0) {
                        size_t holen = 0;
                        if (mbedtls_asn1_get_tag(&fp, fp + hseq, &holen, MBEDTLS_ASN1_OID) == 0) {
                            if (const char* hn = oid_to_pss_hash_name(fp, holen))
                                out->mgf1_algo = hn;
                        }
                    }
                }
            }
        } else if (tag == (MBEDTLS_ASN1_CONTEXT_SPECIFIC | MBEDTLS_ASN1_CONSTRUCTED | 2)) {
            int sl = 20;
            if (mbedtls_asn1_get_int(&fp, fend, &sl) == 0 && sl >= 0) {
                out->salt_len = sl;
            }
        }
        cur = const_cast<unsigned char*>(fend);
    }
}

bool parse_rsa_pss_der(const uint8_t* der, size_t der_len, bool want_private,
                       NativeKeyObject* out) {
    static constexpr uint8_t kOidRsaPss[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x0a};
    unsigned char* p = const_cast<unsigned char*>(der);
    const unsigned char* end = der + der_len;
    size_t seq_len = 0;
    if (mbedtls_asn1_get_tag(&p, end, &seq_len, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE) !=
            0 ||
        p + seq_len != end) {
        return false;
    }
    // Check whether PKCS#8 (starts with INTEGER version) or SPKI (starts with AlgorithmIdentifier).
    if (p < end && *p == MBEDTLS_ASN1_INTEGER) {
        int ver = -1;
        if (mbedtls_asn1_get_int(&p, end, &ver) != 0 || (ver != 0 && ver != 1))
            return false;
        size_t alg_len = 0;
        if (mbedtls_asn1_get_tag(&p, end, &alg_len,
                                 MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE) != 0)
            return false;
        const unsigned char* alg_end = p + alg_len;
        size_t oid_len = 0;
        if (mbedtls_asn1_get_tag(&p, alg_end, &oid_len, MBEDTLS_ASN1_OID) != 0 ||
            oid_len != sizeof(kOidRsaPss) || std::memcmp(p, kOidRsaPss, oid_len) != 0) {
            return false;
        }
        p += oid_len;
        RsaPssKeyParams pss;
        parse_rsa_pss_alg_params(p, alg_end, &pss);
        p = const_cast<unsigned char*>(alg_end);
        size_t oct_len = 0;
        if (mbedtls_asn1_get_tag(&p, end, &oct_len, MBEDTLS_ASN1_OCTET_STRING) != 0)
            return false;
        NativeKeyObject tmp;
        if (mbedtls_pk_parse_key(&tmp.pk, p, oct_len, nullptr, 0, mbedtls_os_rng, nullptr) != 0)
            return false;
        tmp.pk_init = true;
        tmp.family = KeyFamily::kMbedPk;
        tmp.kind = KeyKind::kPrivate;
        tmp.is_rsa_pss = true;
        tmp.pss_params = pss;
        if (want_private) {
            if (mbedtls_pk_parse_key(&out->pk, p, oct_len, nullptr, 0, mbedtls_os_rng, nullptr) !=
                0) {
                return false;
            }
            out->pk_init = true;
            out->family = KeyFamily::kMbedPk;
            out->kind = KeyKind::kPrivate;
            out->is_rsa_pss = true;
            out->pss_params = pss;
            return true;
        }
        uint8_t pub_der[4096]{};
        const int n = mbedtls_pk_write_pubkey_der(&tmp.pk, pub_der, sizeof(pub_der));
        if (n <= 0 || mbedtls_pk_parse_public_key(&out->pk, pub_der + sizeof(pub_der) - n,
                                                  static_cast<size_t>(n)) != 0) {
            return false;
        }
        out->pk_init = true;
        out->family = KeyFamily::kMbedPk;
        out->kind = KeyKind::kPublic;
        out->is_rsa_pss = true;
        out->pss_params = pss;
        return true;
    }
    if (want_private)
        return false;
    size_t alg_len = 0;
    if (mbedtls_asn1_get_tag(&p, end, &alg_len, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE) !=
        0)
        return false;
    const unsigned char* alg_end = p + alg_len;
    size_t oid_len = 0;
    if (mbedtls_asn1_get_tag(&p, alg_end, &oid_len, MBEDTLS_ASN1_OID) != 0 ||
        oid_len != sizeof(kOidRsaPss) || std::memcmp(p, kOidRsaPss, oid_len) != 0) {
        return false;
    }
    p += oid_len;
    RsaPssKeyParams pss;
    parse_rsa_pss_alg_params(p, alg_end, &pss);
    p = const_cast<unsigned char*>(alg_end);
    size_t bit_len = 0;
    if (mbedtls_asn1_get_tag(&p, end, &bit_len, MBEDTLS_ASN1_BIT_STRING) != 0 || bit_len < 2 ||
        p[0] != 0 || p + bit_len != end) {
        return false;
    }
    if (mbedtls_pk_parse_public_key(&out->pk, p + 1, bit_len - 1) != 0)
        return false;
    out->pk_init = true;
    out->family = KeyFamily::kMbedPk;
    out->kind = KeyKind::kPublic;
    out->is_rsa_pss = true;
    out->pss_params = pss;
    return true;
}

bool parse_dh_der(const uint8_t* der, size_t der_len, bool want_private, NativeKeyObject* out) {
    static constexpr uint8_t kOidDh[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x03, 0x01};
    unsigned char* p = const_cast<unsigned char*>(der);
    const unsigned char* end = der + der_len;
    size_t seq_len = 0;
    if (mbedtls_asn1_get_tag(&p, end, &seq_len, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE) !=
            0 ||
        p + seq_len != end) {
        return false;
    }
    bool is_pkcs8 = false;
    if (p < end && *p == MBEDTLS_ASN1_INTEGER) {
        int ver = -1;
        if (mbedtls_asn1_get_int(&p, end, &ver) != 0 || (ver != 0 && ver != 1))
            return false;
        is_pkcs8 = true;
    }
    if (want_private && !is_pkcs8)
        return false;
    size_t alg_len = 0;
    if (mbedtls_asn1_get_tag(&p, end, &alg_len, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE) !=
        0)
        return false;
    const unsigned char* alg_end = p + alg_len;
    size_t oid_len = 0;
    if (mbedtls_asn1_get_tag(&p, alg_end, &oid_len, MBEDTLS_ASN1_OID) != 0 ||
        oid_len != sizeof(kOidDh) || std::memcmp(p, kOidDh, oid_len) != 0) {
        return false;
    }
    p += oid_len;
    size_t param_len = 0;
    if (mbedtls_asn1_get_tag(&p, alg_end, &param_len,
                             MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE) != 0)
        return false;
    const unsigned char* param_end = p + param_len;
    if (mbedtls_asn1_get_mpi(&p, param_end, &out->dh_p) != 0 ||
        mbedtls_asn1_get_mpi(&p, param_end, &out->dh_g) != 0) {
        return false;
    }
    if (mbedtls_mpi_bitlen(&out->dh_p) > kMaxAsymmetricModulusBits)
        return false;
    p = const_cast<unsigned char*>(alg_end);
    if (is_pkcs8) {
        size_t oct_len = 0;
        if (mbedtls_asn1_get_tag(&p, end, &oct_len, MBEDTLS_ASN1_OCTET_STRING) != 0)
            return false;
        unsigned char* xp = p;
        const unsigned char* xend = p + oct_len;
        if (mbedtls_asn1_get_mpi(&xp, xend, &out->dh_x) != 0)
            return false;
        if (mbedtls_mpi_exp_mod(&out->dh_y, &out->dh_g, &out->dh_x, &out->dh_p, nullptr) != 0)
            return false;
        out->family = KeyFamily::kDh;
        out->dh_init = true;
        if (want_private) {
            out->kind = KeyKind::kPrivate;
        } else {
            mbedtls_mpi_free(&out->dh_x);
            mbedtls_mpi_init(&out->dh_x);
            out->kind = KeyKind::kPublic;
        }
        return true;
    }
    size_t bit_len = 0;
    if (mbedtls_asn1_get_tag(&p, end, &bit_len, MBEDTLS_ASN1_BIT_STRING) != 0 || bit_len < 2 ||
        p[0] != 0 || p + bit_len != end) {
        return false;
    }
    unsigned char* yp = p + 1;
    const unsigned char* yend = p + bit_len;
    if (mbedtls_asn1_get_mpi(&yp, yend, &out->dh_y) != 0)
        return false;
    out->family = KeyFamily::kDh;
    out->kind = KeyKind::kPublic;
    out->dh_init = true;
    return true;
}

// ---- KeyObject (declared in node_crypto_internal.h) ----

void key_finalizer(JSRuntime*, JSValue val) {
    auto* k = static_cast<NativeKeyObject*>(JS_GetOpaque(val, g_key_class_id));
    delete k;
}

const char* ecp_group_to_node_curve(mbedtls_ecp_group_id id) {
    switch (id) {
    case MBEDTLS_ECP_DP_SECP256R1:
        return "prime256v1";
    case MBEDTLS_ECP_DP_SECP384R1:
        return "secp384r1";
    case MBEDTLS_ECP_DP_SECP521R1:
        return "secp521r1";
    case MBEDTLS_ECP_DP_SECP256K1:
        return "secp256k1";
    case MBEDTLS_ECP_DP_SECP224R1:
        return "secp224r1";
    default:
        return nullptr;
    }
}

bool clone_as_public_only(const NativeKeyObject& src, NativeKeyObject* dst) {
    if (src.kind == KeyKind::kSecret)
        return false;
    dst->kind = KeyKind::kPublic;
    dst->family = src.family;
    dst->is_rsa_pss = src.is_rsa_pss;
    dst->pss_params = src.pss_params;
    if (src.family == KeyFamily::kEd25519) {
        std::memcpy(dst->ed_pk, src.ed_pk, 32);
        dst->ed_has_sk = false;
        return true;
    }
    if (src.family == KeyFamily::kEd448 || src.family == KeyFamily::kX25519 ||
        src.family == KeyFamily::kX448) {
        if (!src.okp_pub.empty()) {
            dst->okp_pub = src.okp_pub;
            return true;
        }
        return derive_okp_public_from_private(src.family, src.okp_priv, &dst->okp_pub);
    }
    if (src.family == KeyFamily::kDh && src.dh_init) {
        if (mbedtls_mpi_copy(&dst->dh_p, &src.dh_p) != 0 ||
            mbedtls_mpi_copy(&dst->dh_g, &src.dh_g) != 0 ||
            mbedtls_mpi_copy(&dst->dh_y, &src.dh_y) != 0) {
            return false;
        }
        dst->dh_init = true;
        return true;
    }
    if (src.family == KeyFamily::kMbedPk && src.pk_init) {
        uint8_t der[4096]{};
        const int n = mbedtls_pk_write_pubkey_der(&src.pk, der, sizeof(der));
        if (n <= 0)
            return false;
        if (mbedtls_pk_parse_public_key(&dst->pk, der + sizeof(der) - n, static_cast<size_t>(n)) !=
            0) {
            return false;
        }
        dst->pk_init = true;
        return true;
    }
    return false;
}

bool get_jwk_str_field(JSContext* ctx, JSValueConst obj, const char* name, std::string* out) {
    static constexpr size_t kMaxJwkFieldBytes = 16u * 1024u;
    JSValue v = JS_GetPropertyStr(ctx, obj, name);
    if (JS_IsException(v))
        return false;
    if (!JS_IsString(v)) {
        JS_FreeValue(ctx, v);
        return false;
    }
    size_t slen = 0;
    const char* s = JS_ToCStringLen(ctx, &slen, v);
    JS_FreeValue(ctx, v);
    if (!s)
        return false;
    if (slen > kMaxJwkFieldBytes) {
        JS_FreeCString(ctx, s);
        return false;
    }
    out->assign(s, slen);
    JS_FreeCString(ctx, s);
    return true;
}

bool parse_jwk_key(JSContext* ctx, JSValueConst jwk_obj, bool want_private, NativeKeyObject* out,
                   std::string* err_msg) {
    std::string kty;
    if (!get_jwk_str_field(ctx, jwk_obj, "kty", &kty)) {
        *err_msg = "JWK missing kty";
        return false;
    }
    if (kty == "OKP") {
        std::string crv, x_str, d_str;
        if (!get_jwk_str_field(ctx, jwk_obj, "crv", &crv)) {
            *err_msg = "OKP JWK missing crv";
            return false;
        }
        KeyFamily fam = KeyFamily::kEd25519;
        size_t expected_len = 32u;
        if (crv == "Ed25519") {
            fam = KeyFamily::kEd25519;
            expected_len = 32u;
        } else if (crv == "Ed448") {
            fam = KeyFamily::kEd448;
            expected_len = 57u;
        } else if (crv == "X25519") {
            fam = KeyFamily::kX25519;
            expected_len = 32u;
        } else if (crv == "X448") {
            fam = KeyFamily::kX448;
            expected_len = 56u;
        } else {
            *err_msg = "Unsupported OKP JWK curve";
            return false;
        }
        out->family = fam;
        if (fam != KeyFamily::kEd25519) {
            if (want_private) {
                if (!get_jwk_str_field(ctx, jwk_obj, "d", &d_str)) {
                    *err_msg = "OKP private JWK missing d";
                    return false;
                }
                std::vector<uint8_t> priv_b;
                if (!b64url_decode(d_str, &priv_b) || priv_b.size() != expected_len) {
                    if (!priv_b.empty())
                        mbedtls_platform_zeroize(priv_b.data(), priv_b.size());
                    *err_msg = "Invalid OKP JWK d";
                    return false;
                }
                std::vector<uint8_t> derived_pub;
                if (!derive_okp_public_from_private(fam, priv_b, &derived_pub)) {
                    mbedtls_platform_zeroize(priv_b.data(), priv_b.size());
                    *err_msg = "Failed to derive OKP public key";
                    return false;
                }
                if (get_jwk_str_field(ctx, jwk_obj, "x", &x_str)) {
                    std::vector<uint8_t> pk;
                    if (!b64url_decode(x_str, &pk) || pk.size() != expected_len ||
                        ct_memcmp_const_time(pk.data(), derived_pub.data(), expected_len) != 0) {
                        mbedtls_platform_zeroize(priv_b.data(), priv_b.size());
                        *err_msg = "OKP private JWK x does not match d";
                        return false;
                    }
                }
                out->kind = KeyKind::kPrivate;
                out->okp_priv = std::move(priv_b);
                out->okp_pub = std::move(derived_pub);
                return true;
            }
            if (get_jwk_str_field(ctx, jwk_obj, "x", &x_str)) {
                std::vector<uint8_t> pk;
                if (!b64url_decode(x_str, &pk) || pk.size() != expected_len) {
                    *err_msg = "Invalid OKP JWK x";
                    return false;
                }
                out->kind = KeyKind::kPublic;
                out->okp_pub = std::move(pk);
                return true;
            }
            if (get_jwk_str_field(ctx, jwk_obj, "d", &d_str)) {
                std::vector<uint8_t> priv_b;
                if (!b64url_decode(d_str, &priv_b) || priv_b.size() != expected_len ||
                    !derive_okp_public_from_private(fam, priv_b, &out->okp_pub)) {
                    if (!priv_b.empty())
                        mbedtls_platform_zeroize(priv_b.data(), priv_b.size());
                    *err_msg = "Invalid OKP JWK d";
                    return false;
                }
                mbedtls_platform_zeroize(priv_b.data(), priv_b.size());
                out->kind = KeyKind::kPublic;
                return true;
            }
            *err_msg = "OKP JWK missing x";
            return false;
        }
        if (want_private) {
            if (!get_jwk_str_field(ctx, jwk_obj, "d", &d_str)) {
                *err_msg = "Ed25519 private JWK missing d";
                return false;
            }
            std::vector<uint8_t> seed;
            if (!b64url_decode(d_str, &seed) || seed.size() != 32) {
                if (!seed.empty())
                    mbedtls_platform_zeroize(seed.data(), seed.size());
                *err_msg = "Invalid Ed25519 JWK d";
                return false;
            }
            ZeroizeGuard seed_guard(seed.data(), seed.size());
            out->kind = KeyKind::kPrivate;
            crypto_sign_ed25519_seed_keypair(out->ed_pk, out->ed_sk, seed.data());
            // RA-P2-2: Verify RFC 8037 "x" public coordinate matches derived public key.
            if (get_jwk_str_field(ctx, jwk_obj, "x", &x_str)) {
                std::vector<uint8_t> pk;
                if (!b64url_decode(x_str, &pk) || pk.size() != 32 ||
                    ct_memcmp_const_time(pk.data(), out->ed_pk, 32) != 0) {
                    mbedtls_platform_zeroize(out->ed_sk, sizeof(out->ed_sk));
                    *err_msg = "Ed25519 private JWK x does not match d";
                    return false;
                }
            }
            out->ed_has_sk = true;
            return true;
        }
        if (get_jwk_str_field(ctx, jwk_obj, "x", &x_str)) {
            std::vector<uint8_t> pk;
            if (!b64url_decode(x_str, &pk) || pk.size() != 32) {
                *err_msg = "Invalid Ed25519 JWK x";
                return false;
            }
            out->kind = KeyKind::kPublic;
            std::memcpy(out->ed_pk, pk.data(), 32);
            out->ed_has_sk = false;
            return true;
        }
        if (get_jwk_str_field(ctx, jwk_obj, "d", &d_str)) {
            std::vector<uint8_t> seed;
            if (!b64url_decode(d_str, &seed) || seed.size() != 32) {
                *err_msg = "Invalid Ed25519 JWK d";
                return false;
            }
            uint8_t tmp_sk[64];
            crypto_sign_ed25519_seed_keypair(out->ed_pk, tmp_sk, seed.data());
            mbedtls_platform_zeroize(tmp_sk, sizeof(tmp_sk));
            mbedtls_platform_zeroize(seed.data(), seed.size());
            out->kind = KeyKind::kPublic;
            out->ed_has_sk = false;
            return true;
        }
        *err_msg = "Ed25519 JWK missing x";
        return false;
    }

    if (kty == "EC") {
        std::string crv, x_str, y_str, d_str;
        if (!get_jwk_str_field(ctx, jwk_obj, "crv", &crv)) {
            *err_msg = "EC JWK missing crv";
            return false;
        }
        mbedtls_ecp_group_id grp_id = MBEDTLS_ECP_DP_NONE;
        size_t coord_len = 0;
        if (crv == "P-256") {
            grp_id = MBEDTLS_ECP_DP_SECP256R1;
            coord_len = 32;
        } else if (crv == "P-384") {
            grp_id = MBEDTLS_ECP_DP_SECP384R1;
            coord_len = 48;
        } else if (crv == "P-521") {
            grp_id = MBEDTLS_ECP_DP_SECP521R1;
            coord_len = 66;
        } else {
            *err_msg = "Unsupported EC JWK curve";
            return false;
        }
        if (!get_jwk_str_field(ctx, jwk_obj, "x", &x_str) ||
            !get_jwk_str_field(ctx, jwk_obj, "y", &y_str)) {
            *err_msg = "EC JWK missing x/y";
            return false;
        }
        std::vector<uint8_t> xb, yb;
        if (!b64url_decode(x_str, &xb) || !b64url_decode(y_str, &yb) || xb.size() != coord_len ||
            yb.size() != coord_len) {
            *err_msg = "Invalid EC JWK x/y";
            return false;
        }
        if (mbedtls_pk_setup(&out->pk, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) != 0) {
            *err_msg = "Failed to setup EC key";
            return false;
        }
        out->pk_init = true;
        out->family = KeyFamily::kMbedPk;
        mbedtls_ecp_keypair* ec = mbedtls_pk_ec(out->pk);
        if (mbedtls_ecp_group_load(&ec->MBEDTLS_PRIVATE(grp), grp_id) != 0) {
            *err_msg = "Failed to load EC group";
            return false;
        }
        std::vector<uint8_t> uncompressed(1 + 2 * coord_len);
        uncompressed[0] = 0x04;
        std::memcpy(uncompressed.data() + 1, xb.data(), coord_len);
        std::memcpy(uncompressed.data() + 1 + coord_len, yb.data(), coord_len);
        if (mbedtls_ecp_point_read_binary(&ec->MBEDTLS_PRIVATE(grp), &ec->MBEDTLS_PRIVATE(Q),
                                          uncompressed.data(), uncompressed.size()) != 0 ||
            mbedtls_ecp_check_pubkey(&ec->MBEDTLS_PRIVATE(grp), &ec->MBEDTLS_PRIVATE(Q)) != 0) {
            *err_msg = "Invalid EC public point";
            return false;
        }
        if (want_private) {
            if (!get_jwk_str_field(ctx, jwk_obj, "d", &d_str)) {
                *err_msg = "EC private JWK missing d";
                return false;
            }
            std::vector<uint8_t> db;
            const bool dec_ok = b64url_decode(d_str, &db);
            ZeroizeGuard db_guard(db.data(), db.size());
            if (!dec_ok || db.size() != coord_len ||
                mbedtls_mpi_read_binary(&ec->MBEDTLS_PRIVATE(d), db.data(), db.size()) != 0 ||
                mbedtls_ecp_check_privkey(&ec->MBEDTLS_PRIVATE(grp), &ec->MBEDTLS_PRIVATE(d)) !=
                    0 ||
                mbedtls_ecp_check_pub_priv(ec, ec, mbedtls_os_rng, nullptr) != 0) {
                *err_msg = "Invalid EC private key";
                return false;
            }
            out->kind = KeyKind::kPrivate;
        } else {
            out->kind = KeyKind::kPublic;
        }
        return true;
    }

    if (kty == "RSA") {
        std::string n_str, e_str;
        if (!get_jwk_str_field(ctx, jwk_obj, "n", &n_str) ||
            !get_jwk_str_field(ctx, jwk_obj, "e", &e_str)) {
            *err_msg = "RSA JWK missing n/e";
            return false;
        }
        std::vector<uint8_t> nb, eb;
        if (!b64url_decode(n_str, &nb) || !b64url_decode(e_str, &eb) || nb.empty() || eb.empty()) {
            *err_msg = "Invalid RSA JWK n/e";
            return false;
        }
        if (mbedtls_pk_setup(&out->pk, mbedtls_pk_info_from_type(MBEDTLS_PK_RSA)) != 0) {
            *err_msg = "Failed to setup RSA key";
            return false;
        }
        out->pk_init = true;
        out->family = KeyFamily::kMbedPk;
        mbedtls_rsa_context* rsa = mbedtls_pk_rsa(out->pk);
        if (want_private) {
            std::string d_str, p_str, q_str;
            if (!get_jwk_str_field(ctx, jwk_obj, "d", &d_str) ||
                !get_jwk_str_field(ctx, jwk_obj, "p", &p_str) ||
                !get_jwk_str_field(ctx, jwk_obj, "q", &q_str)) {
                *err_msg = "RSA private JWK missing d/p/q";
                return false;
            }
            std::vector<uint8_t> db, pb, qb;
            const bool dec_ok =
                b64url_decode(d_str, &db) && b64url_decode(p_str, &pb) && b64url_decode(q_str, &qb);
            ZeroizeGuard db_guard(db.data(), db.size());
            ZeroizeGuard pb_guard(pb.data(), pb.size());
            ZeroizeGuard qb_guard(qb.data(), qb.size());
            if (!dec_ok ||
                mbedtls_rsa_import_raw(rsa, nb.data(), nb.size(), pb.data(), pb.size(), qb.data(),
                                       qb.size(), db.data(), db.size(), eb.data(),
                                       eb.size()) != 0 ||
                mbedtls_rsa_complete(rsa) != 0 || mbedtls_rsa_check_privkey(rsa) != 0) {
                *err_msg = "Invalid RSA private JWK";
                return false;
            }
            out->kind = KeyKind::kPrivate;
        } else {
            if (mbedtls_rsa_import_raw(rsa, nb.data(), nb.size(), nullptr, 0, nullptr, 0, nullptr,
                                       0, eb.data(), eb.size()) != 0 ||
                mbedtls_rsa_complete(rsa) != 0 || mbedtls_rsa_check_pubkey(rsa) != 0) {
                *err_msg = "Invalid RSA public JWK";
                return false;
            }
            out->kind = KeyKind::kPublic;
        }
        return true;
    }

    *err_msg = "Unsupported JWK kty";
    return false;
}

bool parse_key_input_into(JSContext* ctx, JSValueConst key_input, bool want_private,
                          NativeKeyObject* out, std::string* err_msg) {
    // 1. Existing KeyObject handle
    JSValue handle = JS_GetPropertyStr(ctx, key_input, "handle");
    if (JS_IsException(handle)) {
        *err_msg = "Failed to read key handle";
        return false;
    }
    if (!JS_IsUndefined(handle)) {
        auto* k = static_cast<NativeKeyObject*>(JS_GetOpaque(handle, g_key_class_id));
        JS_FreeValue(ctx, handle);
        if (!k) {
            *err_msg = "Invalid KeyObject handle";
            return false;
        }
        if (k->kind == KeyKind::kSecret) {
            *err_msg = "Secret key cannot be used as asymmetric key";
            return false;
        }
        // NC-P1-1.2: Strictly enforce KeyKind::kPrivate when private key is required!
        if (want_private) {
            if (k->kind != KeyKind::kPrivate) {
                *err_msg = "Public KeyObject cannot be used where a private key is required";
                return false;
            }
            out->kind = KeyKind::kPrivate;
            out->family = k->family;
            out->is_rsa_pss = k->is_rsa_pss;
            out->pss_params = k->pss_params;
            if (k->family == KeyFamily::kEd25519) {
                std::memcpy(out->ed_pk, k->ed_pk, 32);
                std::memcpy(out->ed_sk, k->ed_sk, 64);
                out->ed_has_sk = true;
                return true;
            }
            if (k->family == KeyFamily::kEd448 || k->family == KeyFamily::kX25519 ||
                k->family == KeyFamily::kX448) {
                out->okp_pub = k->okp_pub;
                out->okp_priv = k->okp_priv;
                return true;
            }
            if (k->family == KeyFamily::kDh && k->dh_init && k->kind == KeyKind::kPrivate) {
                if (mbedtls_mpi_copy(&out->dh_p, &k->dh_p) != 0 ||
                    mbedtls_mpi_copy(&out->dh_g, &k->dh_g) != 0 ||
                    mbedtls_mpi_copy(&out->dh_y, &k->dh_y) != 0 ||
                    mbedtls_mpi_copy(&out->dh_x, &k->dh_x) != 0) {
                    *err_msg = "Failed to clone DH private key";
                    return false;
                }
                out->dh_init = true;
                return true;
            }
            uint8_t der[4096]{};
            const int n = mbedtls_pk_write_key_der(&k->pk, der, sizeof(der));
            if (n <= 0) {
                *err_msg = "Failed to clone private key";
                return false;
            }
            const int rc =
                mbedtls_pk_parse_key(&out->pk, der + sizeof(der) - n, static_cast<size_t>(n),
                                     nullptr, 0, mbedtls_os_rng, nullptr);
            mbedtls_platform_zeroize(der, sizeof(der));
            if (rc != 0) {
                *err_msg = "Failed to clone private key";
                return false;
            }
            out->pk_init = true;
            return true;
        }
        // Public key requested: ALWAYS strip private material (NC-P1-1.2)!
        if (!clone_as_public_only(*k, out)) {
            *err_msg = "Failed to derive public key";
            return false;
        }
        return true;
    }
    JS_FreeValue(ctx, handle);

    // 2. Check format (pem / der / jwk)
    std::string fmt = "pem";
    JSValue fmt_val = JS_GetPropertyStr(ctx, key_input, "format");
    if (JS_IsException(fmt_val)) {
        *err_msg = "Invalid key format";
        return false;
    }
    if (JS_IsString(fmt_val)) {
        const char* fs = JS_ToCString(ctx, fmt_val);
        if (fs) {
            fmt = fs;
            JS_FreeCString(ctx, fs);
        }
    }
    JS_FreeValue(ctx, fmt_val);

    if (fmt == "jwk") {
        JSValue jwk_val = JS_GetPropertyStr(ctx, key_input, "jwkObj");
        if (JS_IsException(jwk_val)) {
            *err_msg = "Invalid JWK object";
            return false;
        }
        if (!JS_IsObject(jwk_val)) {
            JS_FreeValue(ctx, jwk_val);
            *err_msg = "Missing JWK object";
            return false;
        }
        const bool ok = parse_jwk_key(ctx, jwk_val, want_private, out, err_msg);
        JS_FreeValue(ctx, jwk_val);
        return ok;
    }

    JSValue bytes_val = JS_GetPropertyStr(ctx, key_input, "key");
    if (JS_IsException(bytes_val)) {
        *err_msg = "Invalid key bytes";
        return false;
    }
    const uint8_t* raw_bytes = nullptr;
    size_t raw_len = 0;
    if (!read_bytes_view(ctx, bytes_val, &raw_bytes, &raw_len) || raw_len == 0 ||
        raw_len > 64u * 1024u) {
        JS_FreeValue(ctx, bytes_val);
        *err_msg = "Invalid key bytes";
        return false;
    }
    std::vector<uint8_t> key_buf(raw_bytes, raw_bytes + raw_len);
    JS_FreeValue(ctx, bytes_val);

    std::vector<uint8_t> pass_buf;
    JSValue pass_val = JS_GetPropertyStr(ctx, key_input, "passphrase");
    if (!JS_IsException(pass_val) && !JS_IsUndefined(pass_val)) {
        const uint8_t* pp = nullptr;
        size_t pl = 0;
        if (read_bytes_view(ctx, pass_val, &pp, &pl) && pp && pl > 0) {
            pass_buf.assign(pp, pp + pl);
        }
    }
    JS_FreeValue(ctx, pass_val);

    const bool is_der = (fmt == "der");

    // 3. Try Ed25519 (PEM or DER) first since mbedtls_pk does not implement Ed25519
    std::vector<uint8_t> ed_der;
    bool has_ed_der = false;
    if (is_der) {
        ed_der = key_buf;
        has_ed_der = true;
    } else {
        if (decode_pem_block(key_buf.data(), key_buf.size(), "-----BEGIN PRIVATE KEY-----",
                             "-----END PRIVATE KEY-----", &ed_der) ||
            decode_pem_block(key_buf.data(), key_buf.size(), "-----BEGIN PUBLIC KEY-----",
                             "-----END PUBLIC KEY-----", &ed_der)) {
            has_ed_der = true;
        }
    }
    if (has_ed_der) {
        KeyFamily okp_fam = KeyFamily::kEd25519;
        std::vector<uint8_t> okp_bytes;
        if (parse_okp_pkcs8_der(ed_der.data(), ed_der.size(), &okp_fam, &okp_bytes)) {
            ZeroizeGuard okp_guard(okp_bytes.data(), okp_bytes.size());
            out->family = okp_fam;
            if (okp_fam == KeyFamily::kEd25519) {
                if (want_private) {
                    out->kind = KeyKind::kPrivate;
                    crypto_sign_ed25519_seed_keypair(out->ed_pk, out->ed_sk, okp_bytes.data());
                    out->ed_has_sk = true;
                } else {
                    uint8_t tmp_sk[64];
                    crypto_sign_ed25519_seed_keypair(out->ed_pk, tmp_sk, okp_bytes.data());
                    mbedtls_platform_zeroize(tmp_sk, sizeof(tmp_sk));
                    out->kind = KeyKind::kPublic;
                    out->ed_has_sk = false;
                }
                return true;
            }
            std::vector<uint8_t> derived_pub;
            if (!derive_okp_public_from_private(okp_fam, okp_bytes, &derived_pub)) {
                *err_msg = "Failed to derive OKP public key";
                return false;
            }
            out->okp_pub = std::move(derived_pub);
            if (want_private) {
                out->kind = KeyKind::kPrivate;
                out->okp_priv.assign(okp_bytes.begin(), okp_bytes.end());
            } else {
                out->kind = KeyKind::kPublic;
            }
            return true;
        }
        if (!want_private &&
            parse_okp_spki_der(ed_der.data(), ed_der.size(), &okp_fam, &okp_bytes)) {
            out->family = okp_fam;
            out->kind = KeyKind::kPublic;
            if (okp_fam == KeyFamily::kEd25519) {
                std::memcpy(out->ed_pk, okp_bytes.data(), 32);
                out->ed_has_sk = false;
            } else {
                out->okp_pub = std::move(okp_bytes);
            }
            return true;
        }
        if (parse_rsa_pss_der(ed_der.data(), ed_der.size(), want_private, out)) {
            return true;
        }
        if (parse_dh_der(ed_der.data(), ed_der.size(), want_private, out)) {
            return true;
        }
    }

    // 4. Parse RSA / ECDSA via mbedtls_pk (mbedtls requires NUL-terminated PEM)
    if (!is_der) {
        key_buf.push_back(0);
    }
    const unsigned char* pwd = pass_buf.empty() ? nullptr : pass_buf.data();
    const size_t pwd_len = pass_buf.size();
    if (want_private) {
        if (mbedtls_pk_parse_key(&out->pk, key_buf.data(), key_buf.size(), pwd, pwd_len,
                                 mbedtls_os_rng, nullptr) != 0) {
            *err_msg = "Failed to parse private key";
            return false;
        }
        out->pk_init = true;
        out->family = KeyFamily::kMbedPk;
        out->kind = KeyKind::kPrivate;
        return true;
    }

    // Public key requested: try public key parse first; if input is a private PEM/DER,
    // parse it into a temporary pk and strip private components via clone_as_public_only!
    if (mbedtls_pk_parse_public_key(&out->pk, key_buf.data(), key_buf.size()) == 0) {
        out->pk_init = true;
        out->family = KeyFamily::kMbedPk;
        out->kind = KeyKind::kPublic;
        return true;
    }
    NativeKeyObject tmp_priv;
    if (mbedtls_pk_parse_key(&tmp_priv.pk, key_buf.data(), key_buf.size(), pwd, pwd_len,
                             mbedtls_os_rng, nullptr) == 0) {
        tmp_priv.pk_init = true;
        tmp_priv.family = KeyFamily::kMbedPk;
        tmp_priv.kind = KeyKind::kPrivate;
        if (clone_as_public_only(tmp_priv, out)) {
            return true;
        }
    }
    *err_msg = "Failed to parse public key";
    return false;
}

JSValue js_create_secret_key(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "secret key bytes required");
    const uint8_t* data = nullptr;
    size_t len = 0;
    if (!read_bytes_view(ctx, argv[0], &data, &len)) {
        return JS_ThrowTypeError(ctx, "secret key must be a byte view");
    }
    if (len > 64u * 1024u) {
        return throw_coded(ctx, "ERR_OUT_OF_RANGE", "secret key length exceeds 64 KiB ceiling",
                           true);
    }
    auto* k = new (std::nothrow) NativeKeyObject();
    if (!k)
        return JS_ThrowOutOfMemory(ctx);
    k->kind = KeyKind::kSecret;
    k->family = KeyFamily::kSecretBytes;
    if (len > 0 && data) {
        try {
            k->secret.assign(data, data + len);
        } catch (const std::bad_alloc&) {
            delete k;
            return JS_ThrowOutOfMemory(ctx);
        }
    }
    JSValue obj = JS_NewObjectClass(ctx, g_key_class_id);
    if (JS_IsException(obj)) {
        delete k;
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, k);
    return obj;
}

JSValue js_create_public_key(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "public key input required");
    auto* k = new (std::nothrow) NativeKeyObject();
    if (!k)
        return JS_ThrowOutOfMemory(ctx);
    std::string err;
    if (!parse_key_input_into(ctx, argv[0], false, k, &err)) {
        delete k;
        return throw_error_coded(ctx, "ERR_CRYPTO_INVALID_KEY_OBJECT_TYPE", err.c_str());
    }
    JSValue obj = JS_NewObjectClass(ctx, g_key_class_id);
    if (JS_IsException(obj)) {
        delete k;
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, k);
    return obj;
}

JSValue js_create_private_key(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "private key input required");
    auto* k = new (std::nothrow) NativeKeyObject();
    if (!k)
        return JS_ThrowOutOfMemory(ctx);
    std::string err;
    if (!parse_key_input_into(ctx, argv[0], true, k, &err)) {
        delete k;
        return throw_error_coded(ctx, "ERR_CRYPTO_INVALID_KEY_OBJECT_TYPE", err.c_str());
    }
    JSValue obj = JS_NewObjectClass(ctx, g_key_class_id);
    if (JS_IsException(obj)) {
        delete k;
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, k);
    return obj;
}

JSValue js_key_type(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1)
        return JS_UNDEFINED;
    auto* k = static_cast<NativeKeyObject*>(JS_GetOpaque2(ctx, argv[0], g_key_class_id));
    if (!k)
        return JS_EXCEPTION;
    if (k->kind == KeyKind::kSecret)
        return JS_NewString(ctx, "secret");
    if (k->kind == KeyKind::kPublic)
        return JS_NewString(ctx, "public");
    return JS_NewString(ctx, "private");
}

JSValue js_key_asymmetric_type(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1)
        return JS_UNDEFINED;
    auto* k = static_cast<NativeKeyObject*>(JS_GetOpaque2(ctx, argv[0], g_key_class_id));
    if (!k)
        return JS_EXCEPTION;
    if (k->kind == KeyKind::kSecret)
        return JS_UNDEFINED;
    if (k->family == KeyFamily::kEd25519)
        return JS_NewString(ctx, "ed25519");
    if (k->family == KeyFamily::kEd448)
        return JS_NewString(ctx, "ed448");
    if (k->family == KeyFamily::kX25519)
        return JS_NewString(ctx, "x25519");
    if (k->family == KeyFamily::kX448)
        return JS_NewString(ctx, "x448");
    if (k->family == KeyFamily::kDh)
        return JS_NewString(ctx, "dh");
    const mbedtls_pk_type_t t = mbedtls_pk_get_type(&k->pk);
    if (t == MBEDTLS_PK_RSA || t == MBEDTLS_PK_RSASSA_PSS)
        return JS_NewString(ctx, k->is_rsa_pss ? "rsa-pss" : "rsa");
    if (t == MBEDTLS_PK_ECKEY || t == MBEDTLS_PK_ECDSA)
        return JS_NewString(ctx, "ec");
    return JS_UNDEFINED;
}

JSValue js_key_asymmetric_details(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1)
        return JS_UNDEFINED;
    auto* k = static_cast<NativeKeyObject*>(JS_GetOpaque2(ctx, argv[0], g_key_class_id));
    if (!k)
        return JS_EXCEPTION;
    if (k->kind == KeyKind::kSecret)
        return JS_UNDEFINED;
    workerlet::qjs::JsValueGuard details(ctx, JS_NewObject(ctx));
    if (details.is_exception())
        return JS_EXCEPTION;
    if (k->family == KeyFamily::kEd25519 || k->family == KeyFamily::kEd448 ||
        k->family == KeyFamily::kX25519 || k->family == KeyFamily::kX448 ||
        k->family == KeyFamily::kDh) {
        return details.release();
    }
    const mbedtls_pk_type_t t = mbedtls_pk_get_type(&k->pk);
    if (t == MBEDTLS_PK_RSA || t == MBEDTLS_PK_RSASSA_PSS) {
        const mbedtls_rsa_context* rsa = mbedtls_pk_rsa(k->pk);
        const uint32_t mod_bits =
            static_cast<uint32_t>(mbedtls_mpi_bitlen(&rsa->MBEDTLS_PRIVATE(N)));
        uint64_t pub_exp = 0;
        const size_t e_len = mbedtls_mpi_size(&rsa->MBEDTLS_PRIVATE(E));
        if (e_len <= 8) {
            uint8_t eb[8]{};
            if (mbedtls_mpi_write_binary(&rsa->MBEDTLS_PRIVATE(E), eb + (8 - e_len), e_len) == 0) {
                for (int i = 0; i < 8; ++i)
                    pub_exp = (pub_exp << 8) | eb[i];
            }
        }
        if (JS_DefinePropertyValueStr(ctx, details.get(), "modulusLength",
                                      JS_NewUint32(ctx, mod_bits), JS_PROP_C_W_E) < 0 ||
            JS_DefinePropertyValueStr(ctx, details.get(), "publicExponent",
                                      JS_NewBigUint64(ctx, pub_exp), JS_PROP_C_W_E) < 0) {
            return JS_EXCEPTION;
        }
        if (k->is_rsa_pss && k->pss_params.has_params) {
            if (!k->pss_params.hash_algo.empty()) {
                if (JS_DefinePropertyValueStr(ctx, details.get(), "hashAlgorithm",
                                              JS_NewStringLen(ctx, k->pss_params.hash_algo.data(),
                                                              k->pss_params.hash_algo.size()),
                                              JS_PROP_C_W_E) < 0) {
                    return JS_EXCEPTION;
                }
            }
            if (!k->pss_params.mgf1_algo.empty()) {
                if (JS_DefinePropertyValueStr(ctx, details.get(), "mgf1HashAlgorithm",
                                              JS_NewStringLen(ctx, k->pss_params.mgf1_algo.data(),
                                                              k->pss_params.mgf1_algo.size()),
                                              JS_PROP_C_W_E) < 0) {
                    return JS_EXCEPTION;
                }
            }
            if (k->pss_params.salt_len >= 0) {
                if (JS_DefinePropertyValueStr(ctx, details.get(), "saltLength",
                                              JS_NewInt32(ctx, k->pss_params.salt_len),
                                              JS_PROP_C_W_E) < 0) {
                    return JS_EXCEPTION;
                }
            }
        }
        return details.release();
    }
    if (t == MBEDTLS_PK_ECKEY || t == MBEDTLS_PK_ECDSA) {
        const mbedtls_ecp_keypair* ec = mbedtls_pk_ec(k->pk);
        const char* cname = ecp_group_to_node_curve(ec->MBEDTLS_PRIVATE(grp).id);
        if (cname) {
            if (JS_DefinePropertyValueStr(ctx, details.get(), "namedCurve",
                                          JS_NewString(ctx, cname), JS_PROP_C_W_E) < 0) {
                return JS_EXCEPTION;
            }
        }
        return details.release();
    }
    return details.release();
}

JSValue js_key_symmetric_size(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1)
        return JS_UNDEFINED;
    auto* k = static_cast<NativeKeyObject*>(JS_GetOpaque2(ctx, argv[0], g_key_class_id));
    if (!k)
        return JS_EXCEPTION;
    if (k->kind != KeyKind::kSecret)
        return JS_UNDEFINED;
    return JS_NewUint32(ctx, static_cast<uint32_t>(k->secret.size()));
}

JSValue export_jwk(JSContext* ctx, const NativeKeyObject& k) {
    workerlet::qjs::JsValueGuard jwk(ctx, JS_NewObject(ctx));
    if (jwk.is_exception())
        return JS_EXCEPTION;
    auto def_str = [&](const char* prop, const char* s, size_t len) -> bool {
        JSValue val = JS_NewStringLen(ctx, s, len);
        return !JS_IsException(val) &&
               JS_DefinePropertyValueStr(ctx, jwk.get(), prop, val, JS_PROP_C_W_E) >= 0;
    };
    auto def_cstr = [&](const char* prop, const char* s) -> bool {
        return def_str(prop, s, std::strlen(s));
    };
    if (k.kind == KeyKind::kSecret) {
        const std::string k64 = b64url_encode(k.secret.data(), k.secret.size());
        if (!def_cstr("kty", "oct") || !def_str("k", k64.data(), k64.size()))
            return JS_EXCEPTION;
        return jwk.release();
    }
    if (k.family == KeyFamily::kEd25519) {
        const std::string x = b64url_encode(k.ed_pk, 32);
        if (!def_cstr("kty", "OKP") || !def_cstr("crv", "Ed25519") ||
            !def_str("x", x.data(), x.size())) {
            return JS_EXCEPTION;
        }
        if (k.kind == KeyKind::kPrivate && k.ed_has_sk) {
            const std::string d = b64url_encode(k.ed_sk, 32);
            if (!def_str("d", d.data(), d.size()))
                return JS_EXCEPTION;
        }
        return jwk.release();
    }
    if (k.family == KeyFamily::kEd448 || k.family == KeyFamily::kX25519 ||
        k.family == KeyFamily::kX448) {
        const char* crv = (k.family == KeyFamily::kEd448)
                              ? "Ed448"
                              : (k.family == KeyFamily::kX25519 ? "X25519" : "X448");
        const std::string x = b64url_encode(k.okp_pub.data(), k.okp_pub.size());
        if (!def_cstr("kty", "OKP") || !def_cstr("crv", crv) || !def_str("x", x.data(), x.size())) {
            return JS_EXCEPTION;
        }
        if (k.kind == KeyKind::kPrivate && !k.okp_priv.empty()) {
            const std::string d = b64url_encode(k.okp_priv.data(), k.okp_priv.size());
            if (!def_str("d", d.data(), d.size()))
                return JS_EXCEPTION;
        }
        return jwk.release();
    }
    if (k.family == KeyFamily::kDh) {
        return throw_error_coded(ctx, "ERR_CRYPTO_JWK_UNSUPPORTED_KEY_TYPE",
                                 "Unsupported JWK Key Type.");
    }
    const mbedtls_pk_type_t t = mbedtls_pk_get_type(&k.pk);
    if (t == MBEDTLS_PK_ECKEY || t == MBEDTLS_PK_ECDSA) {
        const mbedtls_ecp_keypair* ec = mbedtls_pk_ec(k.pk);
        const char* crv = nullptr;
        size_t coord_len = 0;
        if (ec->MBEDTLS_PRIVATE(grp).id == MBEDTLS_ECP_DP_SECP256R1) {
            crv = "P-256";
            coord_len = 32;
        } else if (ec->MBEDTLS_PRIVATE(grp).id == MBEDTLS_ECP_DP_SECP384R1) {
            crv = "P-384";
            coord_len = 48;
        } else if (ec->MBEDTLS_PRIVATE(grp).id == MBEDTLS_ECP_DP_SECP521R1) {
            crv = "P-521";
            coord_len = 66;
        } else if (ec->MBEDTLS_PRIVATE(grp).id == MBEDTLS_ECP_DP_SECP256K1) {
            crv = "secp256k1";
            coord_len = 32;
        } else {
            const char* cname = ecp_group_to_node_curve(ec->MBEDTLS_PRIVATE(grp).id);
            const std::string msg =
                std::string("Unsupported JWK EC curve: ") + (cname ? cname : "unknown") + ".";
            return throw_error_coded(ctx, "ERR_CRYPTO_JWK_UNSUPPORTED_CURVE", msg.c_str());
        }
        std::vector<uint8_t> pt(1 + 2 * coord_len);
        size_t olen = 0;
        if (mbedtls_ecp_point_write_binary(&ec->MBEDTLS_PRIVATE(grp), &ec->MBEDTLS_PRIVATE(Q),
                                           MBEDTLS_ECP_PF_UNCOMPRESSED, &olen, pt.data(),
                                           pt.size()) != 0 ||
            olen != pt.size()) {
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "Failed to export EC JWK");
        }
        const std::string x = b64url_encode(pt.data() + 1, coord_len);
        const std::string y = b64url_encode(pt.data() + 1 + coord_len, coord_len);
        if (!def_cstr("kty", "EC") || !def_cstr("crv", crv) || !def_str("x", x.data(), x.size()) ||
            !def_str("y", y.data(), y.size())) {
            return JS_EXCEPTION;
        }
        if (k.kind == KeyKind::kPrivate) {
            std::vector<uint8_t> db(coord_len);
            if (mbedtls_mpi_write_binary(&ec->MBEDTLS_PRIVATE(d), db.data(), db.size()) != 0) {
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                         "Failed to export EC private JWK");
            }
            const std::string d = b64url_encode(db.data(), db.size());
            mbedtls_platform_zeroize(db.data(), db.size());
            if (!def_str("d", d.data(), d.size()))
                return JS_EXCEPTION;
        }
        return jwk.release();
    }
    if (t == MBEDTLS_PK_RSA || t == MBEDTLS_PK_RSASSA_PSS) {
        const mbedtls_rsa_context* rsa = mbedtls_pk_rsa(k.pk);
        auto mpi_b64 = [](const mbedtls_mpi* m) -> std::string {
            const size_t n = std::max<size_t>(1, mbedtls_mpi_size(m));
            std::vector<uint8_t> buf(n);
            if (mbedtls_mpi_write_binary(m, buf.data(), buf.size()) != 0)
                return {};
            const std::string s = b64url_encode(buf.data(), buf.size());
            mbedtls_platform_zeroize(buf.data(), buf.size());
            return s;
        };
        const std::string n = mpi_b64(&rsa->MBEDTLS_PRIVATE(N));
        const std::string e = mpi_b64(&rsa->MBEDTLS_PRIVATE(E));
        if (!def_cstr("kty", "RSA") || !def_str("n", n.data(), n.size()) ||
            !def_str("e", e.data(), e.size())) {
            return JS_EXCEPTION;
        }
        if (k.kind == KeyKind::kPrivate) {
            const std::string d = mpi_b64(&rsa->MBEDTLS_PRIVATE(D));
            const std::string p = mpi_b64(&rsa->MBEDTLS_PRIVATE(P));
            const std::string q = mpi_b64(&rsa->MBEDTLS_PRIVATE(Q));
            const std::string dp = mpi_b64(&rsa->MBEDTLS_PRIVATE(DP));
            const std::string dq = mpi_b64(&rsa->MBEDTLS_PRIVATE(DQ));
            const std::string qi = mpi_b64(&rsa->MBEDTLS_PRIVATE(QP));
            if (!def_str("d", d.data(), d.size()) || !def_str("p", p.data(), p.size()) ||
                !def_str("q", q.data(), q.size()) || !def_str("dp", dp.data(), dp.size()) ||
                !def_str("dq", dq.data(), dq.size()) || !def_str("qi", qi.data(), qi.size())) {
                return JS_EXCEPTION;
            }
        }
        return jwk.release();
    }
    return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "Unsupported key type for JWK");
}

bool build_rsa_pss_alg_id(const RsaPssKeyParams& params, std::vector<uint8_t>* out) {
    // OID 1.2.840.113549.1.1.10 (id-RSASSA-PSS)
    static constexpr uint8_t kOidRsaPss[] = {0x06, 0x09, 0x2a, 0x86, 0x48, 0x86,
                                             0xf7, 0x0d, 0x01, 0x01, 0x0a};
    if (!params.has_params) {
        // RFC 4055 / Node #39936: Omit RSASSA-PSS-params sequence when no params given.
        // 30 0b 06 09 2a 86 48 86 f7 0d 01 01 0a -> length byte is 11.
        out->assign({0x30, 0x0b});
        out->insert(out->end(), kOidRsaPss, kOidRsaPss + sizeof(kOidRsaPss));
        return true;
    }
    auto write_hash_alg_id = [](const std::string& h, uint8_t** p, uint8_t* start) -> int {
        static constexpr uint8_t kSha1[] = {0x30, 0x09, 0x06, 0x05, 0x2b, 0x0e,
                                            0x03, 0x02, 0x1a, 0x05, 0x00};
        static constexpr uint8_t kSha224[] = {0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
                                              0x65, 0x03, 0x04, 0x02, 0x04, 0x05, 0x00};
        static constexpr uint8_t kSha256[] = {0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
                                              0x65, 0x03, 0x04, 0x02, 0x01, 0x05, 0x00};
        static constexpr uint8_t kSha384[] = {0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
                                              0x65, 0x03, 0x04, 0x02, 0x02, 0x05, 0x00};
        static constexpr uint8_t kSha512[] = {0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
                                              0x65, 0x03, 0x04, 0x02, 0x03, 0x05, 0x00};
        if (h == "sha1")
            return mbedtls_asn1_write_raw_buffer(p, start, kSha1, sizeof(kSha1));
        if (h == "sha224")
            return mbedtls_asn1_write_raw_buffer(p, start, kSha224, sizeof(kSha224));
        if (h == "sha256")
            return mbedtls_asn1_write_raw_buffer(p, start, kSha256, sizeof(kSha256));
        if (h == "sha384")
            return mbedtls_asn1_write_raw_buffer(p, start, kSha384, sizeof(kSha384));
        if (h == "sha512")
            return mbedtls_asn1_write_raw_buffer(p, start, kSha512, sizeof(kSha512));
        return -1;
    };
    uint8_t buf[256]{};
    uint8_t* p = buf + sizeof(buf);
    size_t seq_len = 0;
    if (params.salt_len >= 0 && params.salt_len != 20) {
        int r = mbedtls_asn1_write_int(&p, buf, params.salt_len);
        if (r < 0)
            return false;
        size_t inner = static_cast<size_t>(r);
        r = mbedtls_asn1_write_len(&p, buf, inner);
        if (r < 0)
            return false;
        inner += static_cast<size_t>(r);
        r = mbedtls_asn1_write_tag(&p, buf,
                                   MBEDTLS_ASN1_CONTEXT_SPECIFIC | MBEDTLS_ASN1_CONSTRUCTED | 2);
        if (r < 0)
            return false;
        seq_len += inner + static_cast<size_t>(r);
    }
    if (!params.mgf1_algo.empty() && params.mgf1_algo != "sha1") {
        // id-mgf1 (1.2.840.113549.1.1.8) + hashAlgId
        static constexpr uint8_t kOidMgf1[] = {0x06, 0x09, 0x2a, 0x86, 0x48, 0x86,
                                               0xf7, 0x0d, 0x01, 0x01, 0x08};
        int r = write_hash_alg_id(params.mgf1_algo, &p, buf);
        if (r < 0)
            return false;
        size_t mgf_inner = static_cast<size_t>(r);
        r = mbedtls_asn1_write_raw_buffer(&p, buf, kOidMgf1, sizeof(kOidMgf1));
        if (r < 0)
            return false;
        mgf_inner += static_cast<size_t>(r);
        r = mbedtls_asn1_write_len(&p, buf, mgf_inner);
        if (r < 0)
            return false;
        mgf_inner += static_cast<size_t>(r);
        r = mbedtls_asn1_write_tag(&p, buf, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE);
        if (r < 0)
            return false;
        mgf_inner += static_cast<size_t>(r);
        r = mbedtls_asn1_write_len(&p, buf, mgf_inner);
        if (r < 0)
            return false;
        mgf_inner += static_cast<size_t>(r);
        r = mbedtls_asn1_write_tag(&p, buf,
                                   MBEDTLS_ASN1_CONTEXT_SPECIFIC | MBEDTLS_ASN1_CONSTRUCTED | 1);
        if (r < 0)
            return false;
        seq_len += mgf_inner + static_cast<size_t>(r);
    }
    if (!params.hash_algo.empty() && params.hash_algo != "sha1") {
        int r = write_hash_alg_id(params.hash_algo, &p, buf);
        if (r < 0)
            return false;
        size_t h_inner = static_cast<size_t>(r);
        r = mbedtls_asn1_write_len(&p, buf, h_inner);
        if (r < 0)
            return false;
        h_inner += static_cast<size_t>(r);
        r = mbedtls_asn1_write_tag(&p, buf,
                                   MBEDTLS_ASN1_CONTEXT_SPECIFIC | MBEDTLS_ASN1_CONSTRUCTED | 0);
        if (r < 0)
            return false;
        seq_len += h_inner + static_cast<size_t>(r);
    }
    int r = mbedtls_asn1_write_len(&p, buf, seq_len);
    if (r < 0)
        return false;
    seq_len += static_cast<size_t>(r);
    r = mbedtls_asn1_write_tag(&p, buf, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE);
    if (r < 0)
        return false;
    seq_len += static_cast<size_t>(r);
    r = mbedtls_asn1_write_raw_buffer(&p, buf, kOidRsaPss, sizeof(kOidRsaPss));
    if (r < 0)
        return false;
    seq_len += static_cast<size_t>(r);
    r = mbedtls_asn1_write_len(&p, buf, seq_len);
    if (r < 0)
        return false;
    seq_len += static_cast<size_t>(r);
    r = mbedtls_asn1_write_tag(&p, buf, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE);
    if (r < 0)
        return false;
    seq_len += static_cast<size_t>(r);
    out->assign(p, p + seq_len);
    return true;
}

bool encrypt_pkcs8_pbes2(const uint8_t* pkcs8_der, size_t pkcs8_len, const std::string& cipher_name,
                         const uint8_t* passphrase, size_t pass_len,
                         std::vector<uint8_t>* enc_der_out) {
    const std::string norm = normalize_algo_name(cipher_name.c_str());
    mbedtls_cipher_type_t mbed_cipher = MBEDTLS_CIPHER_NONE;
    size_t key_len = 0;
    const uint8_t* enc_oid = nullptr;
    size_t enc_oid_len = 0;
    static constexpr uint8_t kOidAes128Cbc[] = {0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
                                                0x65, 0x03, 0x04, 0x01, 0x02};
    static constexpr uint8_t kOidAes192Cbc[] = {0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
                                                0x65, 0x03, 0x04, 0x01, 0x16};
    static constexpr uint8_t kOidAes256Cbc[] = {0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
                                                0x65, 0x03, 0x04, 0x01, 0x2a};
    if (norm == "aes-128-cbc") {
        mbed_cipher = MBEDTLS_CIPHER_AES_128_CBC;
        key_len = 16;
        enc_oid = kOidAes128Cbc;
        enc_oid_len = sizeof(kOidAes128Cbc);
    } else if (norm == "aes-192-cbc") {
        mbed_cipher = MBEDTLS_CIPHER_AES_192_CBC;
        key_len = 24;
        enc_oid = kOidAes192Cbc;
        enc_oid_len = sizeof(kOidAes192Cbc);
    } else if (norm == "aes-256-cbc") {
        mbed_cipher = MBEDTLS_CIPHER_AES_256_CBC;
        key_len = 32;
        enc_oid = kOidAes256Cbc;
        enc_oid_len = sizeof(kOidAes256Cbc);
    } else {
        return false;
    }

    uint8_t salt[16], iv[16], derived_key[32];
    ZeroizeGuard key_guard(derived_key, sizeof(derived_key));
    if (!os_random_bytes(salt, sizeof(salt)) || !os_random_bytes(iv, sizeof(iv)))
        return false;
    static const uint8_t kEmpty = 0;
    const uint8_t* pp = (pass_len > 0 && passphrase) ? passphrase : &kEmpty;
    constexpr uint32_t kIters = 2048;
    if (mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256, pp, pass_len, salt, sizeof(salt), kIters,
                                      static_cast<uint32_t>(key_len), derived_key) != 0) {
        return false;
    }

    mbedtls_cipher_context_t cctx;
    mbedtls_cipher_init(&cctx);
    const mbedtls_cipher_info_t* cinfo = mbedtls_cipher_info_from_type(mbed_cipher);
    std::vector<uint8_t> ciphertext(pkcs8_len + 32);
    size_t out_len1 = 0, out_len2 = 0;
    bool ok =
        cinfo && mbedtls_cipher_setup(&cctx, cinfo) == 0 &&
        mbedtls_cipher_setkey(&cctx, derived_key, static_cast<int>(key_len * 8), MBEDTLS_ENCRYPT) ==
            0 &&
        mbedtls_cipher_set_padding_mode(&cctx, MBEDTLS_PADDING_PKCS7) == 0 &&
        mbedtls_cipher_set_iv(&cctx, iv, sizeof(iv)) == 0 && mbedtls_cipher_reset(&cctx) == 0 &&
        mbedtls_cipher_update(&cctx, pkcs8_der, pkcs8_len, ciphertext.data(), &out_len1) == 0 &&
        mbedtls_cipher_finish(&cctx, ciphertext.data() + out_len1, &out_len2) == 0;
    mbedtls_cipher_free(&cctx);
    if (!ok)
        return false;
    ciphertext.resize(out_len1 + out_len2);

    // Build ASN.1 EncryptedPrivateKeyInfo (RFC 8018 PBES2).
    static constexpr uint8_t kOidPbes2[] = {0x06, 0x09, 0x2a, 0x86, 0x48, 0x86,
                                            0xf7, 0x0d, 0x01, 0x05, 0x0d};
    static constexpr uint8_t kOidPbkdf2[] = {0x06, 0x09, 0x2a, 0x86, 0x48, 0x86,
                                             0xf7, 0x0d, 0x01, 0x05, 0x0c};
    static constexpr uint8_t kAlgHmacSha256[] = {0x30, 0x0c, 0x06, 0x08, 0x2a, 0x86, 0x48,
                                                 0x86, 0xf7, 0x0d, 0x02, 0x09, 0x05, 0x00};
    std::vector<uint8_t> buf(ciphertext.size() + 256);
    uint8_t* p = buf.data() + buf.size();
    uint8_t* start = buf.data();
    size_t total = 0;
    int r = mbedtls_asn1_write_octet_string(&p, start, ciphertext.data(), ciphertext.size());
    if (r < 0)
        return false;
    total += static_cast<size_t>(r);

    // encryptionScheme ::= SEQUENCE { enc_oid, OCTET STRING iv }
    size_t enc_scheme_len = 0;
    r = mbedtls_asn1_write_octet_string(&p, start, iv, sizeof(iv));
    if (r < 0)
        return false;
    enc_scheme_len += static_cast<size_t>(r);
    r = mbedtls_asn1_write_raw_buffer(&p, start, enc_oid, enc_oid_len);
    if (r < 0)
        return false;
    enc_scheme_len += static_cast<size_t>(r);
    r = mbedtls_asn1_write_len(&p, start, enc_scheme_len);
    if (r < 0)
        return false;
    enc_scheme_len += static_cast<size_t>(r);
    r = mbedtls_asn1_write_tag(&p, start, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE);
    if (r < 0)
        return false;
    enc_scheme_len += static_cast<size_t>(r);

    // keyDerivationFunc ::= SEQUENCE { kOidPbkdf2, SEQUENCE { salt, iter, hmacSha256 } }
    size_t kdf_params_len = 0;
    r = mbedtls_asn1_write_raw_buffer(&p, start, kAlgHmacSha256, sizeof(kAlgHmacSha256));
    if (r < 0)
        return false;
    kdf_params_len += static_cast<size_t>(r);
    r = mbedtls_asn1_write_int(&p, start, static_cast<int>(kIters));
    if (r < 0)
        return false;
    kdf_params_len += static_cast<size_t>(r);
    r = mbedtls_asn1_write_octet_string(&p, start, salt, sizeof(salt));
    if (r < 0)
        return false;
    kdf_params_len += static_cast<size_t>(r);
    r = mbedtls_asn1_write_len(&p, start, kdf_params_len);
    if (r < 0)
        return false;
    kdf_params_len += static_cast<size_t>(r);
    r = mbedtls_asn1_write_tag(&p, start, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE);
    if (r < 0)
        return false;
    kdf_params_len += static_cast<size_t>(r);

    size_t kdf_len = kdf_params_len;
    r = mbedtls_asn1_write_raw_buffer(&p, start, kOidPbkdf2, sizeof(kOidPbkdf2));
    if (r < 0)
        return false;
    kdf_len += static_cast<size_t>(r);
    r = mbedtls_asn1_write_len(&p, start, kdf_len);
    if (r < 0)
        return false;
    kdf_len += static_cast<size_t>(r);
    r = mbedtls_asn1_write_tag(&p, start, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE);
    if (r < 0)
        return false;
    kdf_len += static_cast<size_t>(r);

    // PBES2-params ::= SEQUENCE { kdf, enc_scheme }
    size_t pbes2_params_len = kdf_len + enc_scheme_len;
    r = mbedtls_asn1_write_len(&p, start, pbes2_params_len);
    if (r < 0)
        return false;
    pbes2_params_len += static_cast<size_t>(r);
    r = mbedtls_asn1_write_tag(&p, start, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE);
    if (r < 0)
        return false;
    pbes2_params_len += static_cast<size_t>(r);

    size_t alg_len = pbes2_params_len;
    r = mbedtls_asn1_write_raw_buffer(&p, start, kOidPbes2, sizeof(kOidPbes2));
    if (r < 0)
        return false;
    alg_len += static_cast<size_t>(r);
    r = mbedtls_asn1_write_len(&p, start, alg_len);
    if (r < 0)
        return false;
    alg_len += static_cast<size_t>(r);
    r = mbedtls_asn1_write_tag(&p, start, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE);
    if (r < 0)
        return false;
    alg_len += static_cast<size_t>(r);

    total += alg_len;
    r = mbedtls_asn1_write_len(&p, start, total);
    if (r < 0)
        return false;
    total += static_cast<size_t>(r);
    r = mbedtls_asn1_write_tag(&p, start, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE);
    if (r < 0)
        return false;
    total += static_cast<size_t>(r);
    enc_der_out->assign(p, p + total);
    return true;
}

bool wrap_pkcs8_private_der(const NativeKeyObject& k, const uint8_t* raw_der, size_t raw_len,
                            std::vector<uint8_t>* pkcs8_out) {
    static constexpr uint8_t kAlgRsa[] = {0x30, 0x0d, 0x06, 0x09, 0x2a, 0x86, 0x48, 0x86,
                                          0xf7, 0x0d, 0x01, 0x01, 0x01, 0x05, 0x00};
    static constexpr uint8_t kAlgP256[] = {0x30, 0x13, 0x06, 0x07, 0x2a, 0x86, 0x48,
                                           0xce, 0x3d, 0x02, 0x01, 0x06, 0x08, 0x2a,
                                           0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07};
    static constexpr uint8_t kAlgP384[] = {0x30, 0x10, 0x06, 0x07, 0x2a, 0x86, 0x48, 0xce, 0x3d,
                                           0x02, 0x01, 0x06, 0x05, 0x2b, 0x81, 0x04, 0x00, 0x22};
    static constexpr uint8_t kAlgP521[] = {0x30, 0x10, 0x06, 0x07, 0x2a, 0x86, 0x48, 0xce, 0x3d,
                                           0x02, 0x01, 0x06, 0x05, 0x2b, 0x81, 0x04, 0x00, 0x23};
    static constexpr uint8_t kAlgSecp256k1[] = {0x30, 0x10, 0x06, 0x07, 0x2a, 0x86,
                                                0x48, 0xce, 0x3d, 0x02, 0x01, 0x06,
                                                0x05, 0x2b, 0x81, 0x04, 0x00, 0x0a};
    static constexpr uint8_t kAlgSecp224r1[] = {0x30, 0x10, 0x06, 0x07, 0x2a, 0x86,
                                                0x48, 0xce, 0x3d, 0x02, 0x01, 0x06,
                                                0x05, 0x2b, 0x81, 0x04, 0x00, 0x21};
    std::vector<uint8_t> dyn_alg;
    const uint8_t* alg = nullptr;
    size_t alg_len = 0;
    const mbedtls_pk_type_t pk_type = mbedtls_pk_get_type(&k.pk);
    if (pk_type == MBEDTLS_PK_RSA || pk_type == MBEDTLS_PK_RSASSA_PSS) {
        if (k.is_rsa_pss) {
            if (!build_rsa_pss_alg_id(k.pss_params, &dyn_alg))
                return false;
            alg = dyn_alg.data();
            alg_len = dyn_alg.size();
        } else {
            alg = kAlgRsa;
            alg_len = sizeof(kAlgRsa);
        }
    } else if (pk_type == MBEDTLS_PK_ECKEY || pk_type == MBEDTLS_PK_ECDSA) {
        const mbedtls_ecp_keypair* ec = mbedtls_pk_ec(k.pk);
        if (!ec)
            return false;
        switch (ec->MBEDTLS_PRIVATE(grp).id) {
        case MBEDTLS_ECP_DP_SECP256R1:
            alg = kAlgP256;
            alg_len = sizeof(kAlgP256);
            break;
        case MBEDTLS_ECP_DP_SECP384R1:
            alg = kAlgP384;
            alg_len = sizeof(kAlgP384);
            break;
        case MBEDTLS_ECP_DP_SECP521R1:
            alg = kAlgP521;
            alg_len = sizeof(kAlgP521);
            break;
        case MBEDTLS_ECP_DP_SECP256K1:
            alg = kAlgSecp256k1;
            alg_len = sizeof(kAlgSecp256k1);
            break;
        case MBEDTLS_ECP_DP_SECP224R1:
            alg = kAlgSecp224r1;
            alg_len = sizeof(kAlgSecp224r1);
            break;
        default:
            return false;
        }
    } else {
        return false;
    }

    uint8_t buf[4608];
    ZeroizeGuard buf_guard(buf, sizeof(buf));
    unsigned char* p = buf + sizeof(buf);
    size_t total = 0;
    int ret = mbedtls_asn1_write_octet_string(&p, buf, raw_der, raw_len);
    if (ret < 0)
        return false;
    total += static_cast<size_t>(ret);
    ret = mbedtls_asn1_write_raw_buffer(&p, buf, alg, alg_len);
    if (ret < 0)
        return false;
    total += static_cast<size_t>(ret);
    ret = mbedtls_asn1_write_int(&p, buf, 0);
    if (ret < 0)
        return false;
    total += static_cast<size_t>(ret);
    ret = mbedtls_asn1_write_len(&p, buf, total);
    if (ret < 0)
        return false;
    total += static_cast<size_t>(ret);
    ret = mbedtls_asn1_write_tag(&p, buf, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE);
    if (ret < 0)
        return false;
    total += static_cast<size_t>(ret);
    pkcs8_out->assign(p, p + total);
    return true;
}

JSValue export_key_object_impl(JSContext* ctx, const NativeKeyObject& k, JSValueConst options_val) {
    std::string fmt;
    std::string key_type;
    std::string cipher_name;
    bool has_passphrase = false;
    std::vector<uint8_t> passphrase;
    if (JS_IsObject(options_val)) {
        JSValue f = JS_GetPropertyStr(ctx, options_val, "format");
        if (JS_IsException(f))
            return JS_EXCEPTION;
        if (JS_IsString(f)) {
            const char* fs = JS_ToCString(ctx, f);
            if (!fs) {
                JS_FreeValue(ctx, f);
                return JS_EXCEPTION;
            }
            fmt = fs;
            JS_FreeCString(ctx, fs);
        }
        JS_FreeValue(ctx, f);

        JSValue t = JS_GetPropertyStr(ctx, options_val, "type");
        if (JS_IsException(t))
            return JS_EXCEPTION;
        if (JS_IsString(t)) {
            const char* ts = JS_ToCString(ctx, t);
            if (!ts) {
                JS_FreeValue(ctx, t);
                return JS_EXCEPTION;
            }
            key_type = ts;
            JS_FreeCString(ctx, ts);
        }
        JS_FreeValue(ctx, t);

        JSValue c = JS_GetPropertyStr(ctx, options_val, "cipher");
        if (JS_IsException(c))
            return JS_EXCEPTION;
        if (JS_IsString(c)) {
            const char* cs = JS_ToCString(ctx, c);
            if (!cs) {
                JS_FreeValue(ctx, c);
                return JS_EXCEPTION;
            }
            cipher_name = cs;
            JS_FreeCString(ctx, cs);
        }
        JS_FreeValue(ctx, c);

        JSValue p = JS_GetPropertyStr(ctx, options_val, "passphrase");
        if (JS_IsException(p))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(p)) {
            has_passphrase = true;
            if (JS_IsString(p)) {
                size_t plen = 0;
                const char* ps = JS_ToCStringLen(ctx, &plen, p);
                if (!ps) {
                    JS_FreeValue(ctx, p);
                    return JS_EXCEPTION;
                }
                passphrase.assign(reinterpret_cast<const uint8_t*>(ps),
                                  reinterpret_cast<const uint8_t*>(ps) + plen);
                JS_FreeCString(ctx, ps);
            } else {
                const uint8_t* pb = nullptr;
                size_t plen = 0;
                if (!read_bytes_view(ctx, p, &pb, &plen)) {
                    JS_FreeValue(ctx, p);
                    return JS_ThrowTypeError(ctx, "passphrase must be string or Buffer");
                }
                if (pb && plen > 0)
                    passphrase.assign(pb, pb + plen);
            }
        }
        JS_FreeValue(ctx, p);
    }
    ZeroizeGuard pass_guard(passphrase.data(), passphrase.size());
    if (fmt == "jwk") {
        return export_jwk(ctx, k);
    }
    if (k.kind == KeyKind::kSecret) {
        if ((!fmt.empty() && fmt != "buffer") || !key_type.empty()) {
            return throw_coded(ctx, "ERR_CRYPTO_INCOMPATIBLE_KEY_OPTIONS",
                               "Incompatible key export options for secret key");
        }
        return make_ab(ctx, k.secret.data(), k.secret.size());
    }
    if (fmt.empty())
        fmt = "pem";
    if (fmt != "pem" && fmt != "der") {
        return throw_coded(ctx, "ERR_INVALID_ARG_VALUE",
                           "The property 'options.format' must be 'pem', 'der', or 'jwk'");
    }
    const bool want_der = (fmt == "der");

    if (k.family == KeyFamily::kEd25519 || k.family == KeyFamily::kEd448 ||
        k.family == KeyFamily::kX25519 || k.family == KeyFamily::kX448) {
        const uint8_t oid_last = (k.family == KeyFamily::kX25519)
                                     ? 0x6eu
                                     : (k.family == KeyFamily::kX448
                                            ? 0x6fu
                                            : (k.family == KeyFamily::kEd25519 ? 0x70u : 0x71u));
        const uint8_t* pub_ptr = (k.family == KeyFamily::kEd25519) ? k.ed_pk : k.okp_pub.data();
        const size_t pub_len = (k.family == KeyFamily::kEd25519) ? 32u : k.okp_pub.size();
        const uint8_t* priv_ptr = (k.family == KeyFamily::kEd25519) ? k.ed_sk : k.okp_priv.data();
        const size_t priv_len = (k.family == KeyFamily::kEd25519) ? 32u : k.okp_priv.size();
        if (k.kind == KeyKind::kPublic) {
            if (!key_type.empty() && key_type != "spki") {
                return throw_coded(ctx, "ERR_CRYPTO_INCOMPATIBLE_KEY_OPTIONS",
                                   "OKP public key export requires type 'spki'");
            }
            uint8_t der[128]{};
            uint8_t* p = der + sizeof(der);
            size_t total = 0;
            int r = mbedtls_asn1_write_bitstring(&p, der, pub_ptr, pub_len * 8);
            if (r < 0)
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "OKP SPKI failed");
            total += static_cast<size_t>(r);
            const uint8_t alg[] = {0x30, 0x05, 0x06, 0x03, 0x2b, 0x65, oid_last};
            r = mbedtls_asn1_write_raw_buffer(&p, der, alg, sizeof(alg));
            if (r < 0)
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "OKP SPKI failed");
            total += static_cast<size_t>(r);
            r = mbedtls_asn1_write_len(&p, der, total);
            if (r < 0)
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "OKP SPKI failed");
            total += static_cast<size_t>(r);
            r = mbedtls_asn1_write_tag(&p, der, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE);
            if (r < 0)
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "OKP SPKI failed");
            total += static_cast<size_t>(r);
            if (want_der)
                return make_ab(ctx, p, total);
            const std::string pem = encode_pem_block(p, total, "PUBLIC KEY");
            return JS_NewStringLen(ctx, pem.data(), pem.size());
        }
        if (!key_type.empty() && key_type != "pkcs8") {
            return throw_coded(ctx, "ERR_CRYPTO_INCOMPATIBLE_KEY_OPTIONS",
                               "OKP private key export requires type 'pkcs8'");
        }
        uint8_t der[160]{};
        ZeroizeGuard der_guard(der, sizeof(der));
        uint8_t* p = der + sizeof(der);
        size_t inner = 0;
        int r = mbedtls_asn1_write_octet_string(&p, der, priv_ptr, priv_len);
        if (r < 0)
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "OKP PKCS8 failed");
        inner = static_cast<size_t>(r);
        r = mbedtls_asn1_write_len(&p, der, inner);
        if (r < 0)
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "OKP PKCS8 failed");
        size_t total = inner + static_cast<size_t>(r);
        r = mbedtls_asn1_write_tag(&p, der, MBEDTLS_ASN1_OCTET_STRING);
        if (r < 0)
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "OKP PKCS8 failed");
        total += static_cast<size_t>(r);
        const uint8_t alg[] = {0x30, 0x05, 0x06, 0x03, 0x2b, 0x65, oid_last};
        r = mbedtls_asn1_write_raw_buffer(&p, der, alg, sizeof(alg));
        if (r < 0)
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "OKP PKCS8 failed");
        total += static_cast<size_t>(r);
        r = mbedtls_asn1_write_int(&p, der, 0);
        if (r < 0)
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "OKP PKCS8 failed");
        total += static_cast<size_t>(r);
        r = mbedtls_asn1_write_len(&p, der, total);
        if (r < 0)
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "OKP PKCS8 failed");
        total += static_cast<size_t>(r);
        r = mbedtls_asn1_write_tag(&p, der, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE);
        if (r < 0)
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "OKP PKCS8 failed");
        total += static_cast<size_t>(r);
        if (!cipher_name.empty()) {
            std::vector<uint8_t> enc_der;
            if (!encrypt_pkcs8_pbes2(p, total, cipher_name, passphrase.data(), passphrase.size(),
                                     &enc_der)) {
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                         "Failed to encrypt private key");
            }
            if (want_der)
                return make_ab(ctx, enc_der.data(), enc_der.size());
            const std::string pem =
                encode_pem_block(enc_der.data(), enc_der.size(), "ENCRYPTED PRIVATE KEY");
            return JS_NewStringLen(ctx, pem.data(), pem.size());
        }
        if (want_der)
            return make_ab(ctx, p, total);
        const std::string pem = encode_pem_block(p, total, "PRIVATE KEY");
        return JS_NewStringLen(ctx, pem.data(), pem.size());
    }

    if (k.family == KeyFamily::kDh) {
        static constexpr uint8_t kOidDhKeyAgreement[] = {0x06, 0x09, 0x2a, 0x86, 0x48, 0x86,
                                                         0xf7, 0x0d, 0x01, 0x03, 0x01};
        if (k.kind == KeyKind::kPublic) {
            if (!key_type.empty() && key_type != "spki") {
                return throw_coded(ctx, "ERR_CRYPTO_INCOMPATIBLE_KEY_OPTIONS",
                                   "DH public key export requires type 'spki'");
            }
            uint8_t der[4096]{};
            uint8_t* p = der + sizeof(der);
            size_t total = 0;
            uint8_t y_buf[1024]{};
            uint8_t* yp = y_buf + sizeof(y_buf);
            const int y_len = mbedtls_asn1_write_mpi(&yp, y_buf, &k.dh_y);
            if (y_len <= 0)
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "DH export failed");
            int r = mbedtls_asn1_write_bitstring(&p, der, yp, static_cast<size_t>(y_len) * 8u);
            if (r < 0)
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "DH export failed");
            total += static_cast<size_t>(r);
            size_t param_len = 0;
            r = mbedtls_asn1_write_mpi(&p, der, &k.dh_g);
            if (r < 0)
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "DH export failed");
            param_len += static_cast<size_t>(r);
            r = mbedtls_asn1_write_mpi(&p, der, &k.dh_p);
            if (r < 0)
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "DH export failed");
            param_len += static_cast<size_t>(r);
            r = mbedtls_asn1_write_len(&p, der, param_len);
            if (r < 0)
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "DH export failed");
            param_len += static_cast<size_t>(r);
            r = mbedtls_asn1_write_tag(&p, der, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE);
            if (r < 0)
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "DH export failed");
            param_len += static_cast<size_t>(r);
            r = mbedtls_asn1_write_raw_buffer(&p, der, kOidDhKeyAgreement,
                                              sizeof(kOidDhKeyAgreement));
            if (r < 0)
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "DH export failed");
            size_t alg_len = param_len + static_cast<size_t>(r);
            r = mbedtls_asn1_write_len(&p, der, alg_len);
            if (r < 0)
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "DH export failed");
            alg_len += static_cast<size_t>(r);
            r = mbedtls_asn1_write_tag(&p, der, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE);
            if (r < 0)
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "DH export failed");
            total += alg_len + static_cast<size_t>(r);
            r = mbedtls_asn1_write_len(&p, der, total);
            if (r < 0)
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "DH export failed");
            total += static_cast<size_t>(r);
            r = mbedtls_asn1_write_tag(&p, der, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE);
            if (r < 0)
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "DH export failed");
            total += static_cast<size_t>(r);
            if (want_der)
                return make_ab(ctx, p, total);
            const std::string pem = encode_pem_block(p, total, "PUBLIC KEY");
            return JS_NewStringLen(ctx, pem.data(), pem.size());
        }
        if (!key_type.empty() && key_type != "pkcs8") {
            return throw_coded(ctx, "ERR_CRYPTO_INCOMPATIBLE_KEY_OPTIONS",
                               "DH private key export requires type 'pkcs8'");
        }
        uint8_t der[4096]{};
        ZeroizeGuard der_guard(der, sizeof(der));
        uint8_t* p = der + sizeof(der);
        size_t total = 0;
        uint8_t x_buf[1024]{};
        ZeroizeGuard x_guard(x_buf, sizeof(x_buf));
        uint8_t* xp = x_buf + sizeof(x_buf);
        const int x_len = mbedtls_asn1_write_mpi(&xp, x_buf, &k.dh_x);
        if (x_len <= 0)
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "DH export failed");
        int r = mbedtls_asn1_write_octet_string(&p, der, xp, static_cast<size_t>(x_len));
        if (r < 0)
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "DH export failed");
        total += static_cast<size_t>(r);
        size_t param_len = 0;
        r = mbedtls_asn1_write_mpi(&p, der, &k.dh_g);
        if (r < 0)
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "DH export failed");
        param_len += static_cast<size_t>(r);
        r = mbedtls_asn1_write_mpi(&p, der, &k.dh_p);
        if (r < 0)
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "DH export failed");
        param_len += static_cast<size_t>(r);
        r = mbedtls_asn1_write_len(&p, der, param_len);
        if (r < 0)
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "DH export failed");
        param_len += static_cast<size_t>(r);
        r = mbedtls_asn1_write_tag(&p, der, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE);
        if (r < 0)
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "DH export failed");
        param_len += static_cast<size_t>(r);
        r = mbedtls_asn1_write_raw_buffer(&p, der, kOidDhKeyAgreement, sizeof(kOidDhKeyAgreement));
        if (r < 0)
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "DH export failed");
        size_t alg_len = param_len + static_cast<size_t>(r);
        r = mbedtls_asn1_write_len(&p, der, alg_len);
        if (r < 0)
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "DH export failed");
        alg_len += static_cast<size_t>(r);
        r = mbedtls_asn1_write_tag(&p, der, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE);
        if (r < 0)
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "DH export failed");
        total += alg_len + static_cast<size_t>(r);
        r = mbedtls_asn1_write_int(&p, der, 0);
        if (r < 0)
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "DH export failed");
        total += static_cast<size_t>(r);
        r = mbedtls_asn1_write_len(&p, der, total);
        if (r < 0)
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "DH export failed");
        total += static_cast<size_t>(r);
        r = mbedtls_asn1_write_tag(&p, der, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE);
        if (r < 0)
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "DH export failed");
        total += static_cast<size_t>(r);
        if (want_der)
            return make_ab(ctx, p, total);
        const std::string pem = encode_pem_block(p, total, "PRIVATE KEY");
        return JS_NewStringLen(ctx, pem.data(), pem.size());
    }

    const mbedtls_pk_type_t pk_type = mbedtls_pk_get_type(&k.pk);
    const bool is_rsa = (pk_type == MBEDTLS_PK_RSA || pk_type == MBEDTLS_PK_RSASSA_PSS);
    const bool is_ec = (pk_type == MBEDTLS_PK_ECKEY || pk_type == MBEDTLS_PK_ECDSA);

    if (k.kind == KeyKind::kPublic) {
        if (key_type.empty())
            key_type = "spki";
        if (key_type == "spki") {
            if (is_rsa && k.is_rsa_pss) {
                uint8_t pk_der[4096]{};
                unsigned char* pk_p = pk_der + sizeof(pk_der);
                const int pk_n = mbedtls_pk_write_pubkey(&pk_p, pk_der, &k.pk);
                if (pk_n <= 0) {
                    return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                             "RSA-PSS public key export failed");
                }
                std::vector<uint8_t> alg_id;
                if (!build_rsa_pss_alg_id(k.pss_params, &alg_id)) {
                    return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                             "RSA-PSS AlgorithmIdentifier failed");
                }
                uint8_t spki[4608];
                uint8_t* sp = spki + sizeof(spki);
                size_t total = 0;
                int r =
                    mbedtls_asn1_write_bitstring(&sp, spki, pk_p, static_cast<size_t>(pk_n) * 8);
                if (r < 0)
                    return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                             "RSA-PSS SPKI bitstring failed");
                total += static_cast<size_t>(r);
                r = mbedtls_asn1_write_raw_buffer(&sp, spki, alg_id.data(), alg_id.size());
                if (r < 0)
                    return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                             "RSA-PSS SPKI algId failed");
                total += static_cast<size_t>(r);
                r = mbedtls_asn1_write_len(&sp, spki, total);
                if (r < 0)
                    return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                             "RSA-PSS SPKI len failed");
                total += static_cast<size_t>(r);
                r = mbedtls_asn1_write_tag(&sp, spki,
                                           MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE);
                if (r < 0)
                    return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                             "RSA-PSS SPKI tag failed");
                total += static_cast<size_t>(r);
                if (want_der)
                    return make_ab(ctx, sp, total);
                const std::string pem = encode_pem_block(sp, total, "PUBLIC KEY");
                return JS_NewStringLen(ctx, pem.data(), pem.size());
            }
            if (want_der) {
                uint8_t der[4096]{};
                const int n = mbedtls_pk_write_pubkey_der(&k.pk, der, sizeof(der));
                if (n <= 0) {
                    return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                             "Key DER export failed");
                }
                return make_ab(ctx, der + sizeof(der) - n, static_cast<size_t>(n));
            }
            unsigned char pem[8192];
            if (mbedtls_pk_write_pubkey_pem(&k.pk, pem, sizeof(pem)) != 0) {
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                         "Key PEM export failed");
            }
            return JS_NewString(ctx, reinterpret_cast<const char*>(pem));
        }
        if (key_type == "pkcs1" && is_rsa) {
            uint8_t der[4096]{};
            unsigned char* p = der + sizeof(der);
            const int n = mbedtls_pk_write_pubkey(&p, der, &k.pk);
            if (n <= 0) {
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                         "RSA PKCS#1 public key export failed");
            }
            if (want_der) {
                return make_ab(ctx, p, static_cast<size_t>(n));
            }
            const std::string pem = encode_pem_block(p, static_cast<size_t>(n), "RSA PUBLIC KEY");
            return JS_NewStringLen(ctx, pem.data(), pem.size());
        }
        return throw_coded(ctx, "ERR_CRYPTO_INCOMPATIBLE_KEY_OPTIONS",
                           "Incompatible public key export type");
    }

    // Private key export (RA-P1-2: honor pkcs8, pkcs1, sec1 + encrypted PKCS#8)
    if (key_type.empty())
        key_type = "pkcs8";
    const bool valid_priv_type =
        (key_type == "pkcs8") || (key_type == "pkcs1" && is_rsa) || (key_type == "sec1" && is_ec);
    if (!valid_priv_type) {
        return throw_coded(ctx, "ERR_CRYPTO_INCOMPATIBLE_KEY_OPTIONS",
                           "Incompatible private key export type");
    }

    uint8_t raw_der[4096]{};
    ZeroizeGuard raw_guard(raw_der, sizeof(raw_der));
    const int n = mbedtls_pk_write_key_der(&k.pk, raw_der, sizeof(raw_der));
    if (n <= 0) {
        return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "Key DER export failed");
    }
    const uint8_t* raw_ptr = raw_der + sizeof(raw_der) - n;
    const size_t raw_len = static_cast<size_t>(n);

    if (key_type == "pkcs8") {
        std::vector<uint8_t> pkcs8_der;
        if (!wrap_pkcs8_private_der(k, raw_ptr, raw_len, &pkcs8_der)) {
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                     "PKCS#8 private key export failed");
        }
        ZeroizeGuard p8_guard(pkcs8_der.data(), pkcs8_der.size());
        if (!cipher_name.empty()) {
            if (!has_passphrase) {
                return throw_coded(ctx, "ERR_MISSING_PASSPHRASE",
                                   "Passphrase required for encrypted key");
            }
            std::vector<uint8_t> enc_der;
            if (!encrypt_pkcs8_pbes2(pkcs8_der.data(), pkcs8_der.size(), cipher_name,
                                     passphrase.data(), passphrase.size(), &enc_der)) {
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                         "Failed to encrypt private key");
            }
            if (want_der)
                return make_ab(ctx, enc_der.data(), enc_der.size());
            const std::string pem =
                encode_pem_block(enc_der.data(), enc_der.size(), "ENCRYPTED PRIVATE KEY");
            return JS_NewStringLen(ctx, pem.data(), pem.size());
        }
        if (want_der) {
            return make_ab(ctx, pkcs8_der.data(), pkcs8_der.size());
        }
        const std::string pem = encode_pem_block(pkcs8_der.data(), pkcs8_der.size(), "PRIVATE KEY");
        return JS_NewStringLen(ctx, pem.data(), pem.size());
    }

    // Native PKCS#1 (RSA) or SEC1 (EC)
    if (want_der) {
        return make_ab(ctx, raw_ptr, raw_len);
    }
    unsigned char pem[8192];
    ZeroizeGuard pem_guard(pem, sizeof(pem));
    if (mbedtls_pk_write_key_pem(&k.pk, pem, sizeof(pem)) != 0) {
        return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "Key PEM export failed");
    }
    return JS_NewString(ctx, reinterpret_cast<const char*>(pem));
}

JSValue js_key_export(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "keyExport requires handle");
    auto* k = static_cast<NativeKeyObject*>(JS_GetOpaque2(ctx, argv[0], g_key_class_id));
    if (!k)
        return JS_EXCEPTION;
    return export_key_object_impl(ctx, *k, argc >= 2 ? argv[1] : JS_UNDEFINED);
}

// ---- Strict ECDSA DER <-> IEEE P1363 helpers (NC-P1-1.5: zero malleability, zero leaks) ----
bool ecdsa_der_to_p1363(const uint8_t* der, size_t der_len, size_t coord_len,
                        std::vector<uint8_t>* out) {
    unsigned char* p = const_cast<unsigned char*>(der);
    const unsigned char* end = der + der_len;
    size_t seq_len = 0;
    if (mbedtls_asn1_get_tag(&p, end, &seq_len, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE) !=
        0) {
        return false;
    }
    mbedtls_mpi r, s;
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&s);
    const bool ok = mbedtls_asn1_get_mpi(&p, end, &r) == 0 &&
                    mbedtls_asn1_get_mpi(&p, end, &s) == 0 && p == end;
    if (ok) {
        out->assign(2 * coord_len, 0);
        if (mbedtls_mpi_write_binary(&r, out->data(), coord_len) != 0 ||
            mbedtls_mpi_write_binary(&s, out->data() + coord_len, coord_len) != 0) {
            mbedtls_mpi_free(&r);
            mbedtls_mpi_free(&s);
            return false;
        }
    }
    mbedtls_mpi_free(&r);
    mbedtls_mpi_free(&s);
    return ok;
}

bool ecdsa_p1363_to_der(const uint8_t* raw, size_t raw_len, size_t expected_coord_len,
                        std::vector<uint8_t>* der_out) {
    // NC-P1-1.5: Strictly require exact 2 * coord_len bytes (rejects zero-padded/stripped sigs).
    if (expected_coord_len == 0 || raw_len != 2 * expected_coord_len)
        return false;
    mbedtls_mpi r, s;
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&s);
    if (mbedtls_mpi_read_binary(&r, raw, expected_coord_len) != 0 ||
        mbedtls_mpi_read_binary(&s, raw + expected_coord_len, expected_coord_len) != 0) {
        mbedtls_mpi_free(&r);
        mbedtls_mpi_free(&s);
        return false;
    }
    unsigned char buf[MBEDTLS_ECDSA_MAX_LEN]{};
    unsigned char* p = buf + sizeof(buf);
    int len = 0;
    int ret = mbedtls_asn1_write_mpi(&p, buf, &s);
    if (ret > 0) {
        len += ret;
        ret = mbedtls_asn1_write_mpi(&p, buf, &r);
    }
    if (ret > 0) {
        len += ret;
        ret = mbedtls_asn1_write_len(&p, buf, static_cast<size_t>(len));
    }
    if (ret > 0) {
        len += ret;
        ret = mbedtls_asn1_write_tag(&p, buf, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE);
    }
    mbedtls_mpi_free(&r);
    mbedtls_mpi_free(&s);
    if (ret <= 0)
        return false;
    len += ret;
    der_out->assign(p, p + len);
    return true;
}

// ---- Sign / Verify ----
JSValue js_sign(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 3)
        return JS_ThrowTypeError(ctx, "sign requires algorithm, data, key");
    try {
        workerlet::qjs::JsCStringGuard raw_algo(ctx, argv[0]);
        if (!raw_algo)
            return JS_EXCEPTION;
        const std::string algo = normalize_algo_name(raw_algo.c_str());
        raw_algo.reset();

        // R-06: Parse key AND read/coerce all RSA/DSA option properties BEFORE
        // extracting raw byte pointers from argv[1] so user getters/valueOf()
        // cannot detach argv[1]'s ArrayBuffer while C++ holds `data`.
        NativeKeyObject key;
        std::string key_err;
        if (!parse_key_input_into(ctx, argv[2], true, &key, &key_err)) {
            if (JS_HasException(ctx))
                return JS_EXCEPTION;
            return throw_error_coded(ctx, "ERR_CRYPTO_INVALID_KEY_OBJECT_TYPE", key_err.c_str());
        }

        int32_t padding = 1; // RSA_PKCS1_PADDING
        int32_t salt_len = -2;
        std::string dsa_enc = "der";
        if (JS_IsObject(argv[2])) {
            workerlet::qjs::JsValueGuard pv(ctx, JS_GetPropertyStr(ctx, argv[2], "padding"));
            if (pv.is_exception())
                return JS_EXCEPTION;
            if (!pv.is_undefined() && !JS_IsNull(pv.get())) {
                if (JS_ToInt32(ctx, &padding, pv.get()) < 0)
                    return JS_EXCEPTION;
            }
            workerlet::qjs::JsValueGuard sv(ctx, JS_GetPropertyStr(ctx, argv[2], "saltLength"));
            if (sv.is_exception())
                return JS_EXCEPTION;
            if (!sv.is_undefined() && !JS_IsNull(sv.get())) {
                if (JS_ToInt32(ctx, &salt_len, sv.get()) < 0)
                    return JS_EXCEPTION;
            }
            workerlet::qjs::JsValueGuard dv(ctx, JS_GetPropertyStr(ctx, argv[2], "dsaEncoding"));
            if (dv.is_exception())
                return JS_EXCEPTION;
            if (!dv.is_undefined() && !JS_IsNull(dv.get())) {
                workerlet::qjs::JsCStringGuard ds(ctx, dv.get());
                if (!ds)
                    return JS_EXCEPTION;
                dsa_enc.assign(ds.get(), ds.size());
            }
        }

        const uint8_t* data = nullptr;
        size_t data_len = 0;
        if (!read_bytes_view(ctx, argv[1], &data, &data_len)) {
            return JS_ThrowTypeError(ctx, "sign data must be a byte view");
        }

        if (key.family == KeyFamily::kEd25519) {
            if (!algo.empty()) {
                return throw_coded(ctx, "ERR_CRYPTO_INVALID_DIGEST",
                                   "Ed25519 signing requires null/empty digest algorithm");
            }
            static const uint8_t kEmpty = 0;
            std::vector<uint8_t> sm(data_len + crypto_sign_ed25519_BYTES);
            unsigned long long smlen = 0;
            crypto_sign_ed25519(sm.data(), &smlen, data_len > 0 && data ? data : &kEmpty,
                                static_cast<unsigned long long>(data_len), key.ed_sk);
            return make_ab(ctx, sm.data(), crypto_sign_ed25519_BYTES);
        }

        const HashAlgoSpec hspec = lookup_hash_algo(algo);
        if (hspec.kind != HashAlgoKind::kMbedMd) {
            return throw_coded(ctx, "ERR_CRYPTO_INVALID_DIGEST", "Invalid digest algorithm");
        }
        uint8_t digest[64];
        if (!compute_oneshot_hash(hspec, data, data_len, digest)) {
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "Hash computation failed");
        }

        unsigned char sig[MBEDTLS_PK_SIGNATURE_MAX_SIZE];
        size_t sig_len = 0;
        const mbedtls_pk_type_t pk_type = mbedtls_pk_get_type(&key.pk);
        int rc = 0;
        if (pk_type == MBEDTLS_PK_RSA || pk_type == MBEDTLS_PK_RSASSA_PSS) {
            // RA-P1-3: Reject unsupported RSA signing padding (never downgrade to PKCS#1 v1.5).
            if (padding != 1 && padding != 6) {
                return throw_coded(ctx, "ERR_INVALID_ARG_VALUE", "Unsupported RSA signing padding");
            }
            if (padding == 6) {
                if (salt_len < -2) {
                    return throw_coded(ctx, "ERR_OUT_OF_RANGE", "Invalid RSA-PSS saltLength", true);
                }
                mbedtls_rsa_context* rsa = mbedtls_pk_rsa(key.pk);
                mbedtls_rsa_set_padding(rsa, MBEDTLS_RSA_PKCS_V21, hspec.md_type);
                const size_t mod_bits = mbedtls_mpi_bitlen(&rsa->MBEDTLS_PRIVATE(N));
                const size_t em_len = (mod_bits > 0) ? ((mod_bits - 1u + 7u) / 8u) : 0u;
                if (em_len < hspec.digest_len + 2u) {
                    return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                             "RSA key too small for PSS digest");
                }
                const int max_salt = static_cast<int>(em_len - hspec.digest_len - 2u);
                int slen = 0;
                if (salt_len == -2) {
                    // RSA_PSS_SALTLEN_MAX_SIGN: maximum salt length permitted by modulus & digest.
                    slen = max_salt;
                } else if (salt_len == -1) {
                    // RSA_PSS_SALTLEN_DIGEST
                    slen = static_cast<int>(hspec.digest_len);
                } else {
                    if (salt_len > max_salt) {
                        return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                                 "RSA-PSS saltLength exceeds modulus limit");
                    }
                    slen = salt_len;
                }
                rc = mbedtls_rsa_rsassa_pss_sign_ext(rsa, mbedtls_os_rng, nullptr, hspec.md_type,
                                                     static_cast<unsigned int>(hspec.digest_len),
                                                     digest, slen, sig);
                sig_len = mbedtls_rsa_get_len(rsa);
            } else {
                mbedtls_rsa_context* rsa = mbedtls_pk_rsa(key.pk);
                mbedtls_rsa_set_padding(rsa, MBEDTLS_RSA_PKCS_V15, MBEDTLS_MD_NONE);
                rc = mbedtls_pk_sign(&key.pk, hspec.md_type, digest, hspec.digest_len, sig,
                                     sizeof(sig), &sig_len, mbedtls_os_rng, nullptr);
            }
        } else {
            rc = mbedtls_pk_sign(&key.pk, hspec.md_type, digest, hspec.digest_len, sig, sizeof(sig),
                                 &sig_len, mbedtls_os_rng, nullptr);
        }
        if (rc != 0) {
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "Signing failed");
        }

        if ((pk_type == MBEDTLS_PK_ECKEY || pk_type == MBEDTLS_PK_ECDSA) &&
            dsa_enc == "ieee-p1363") {
            const size_t coord_len = (mbedtls_pk_get_bitlen(&key.pk) + 7u) / 8u;
            std::vector<uint8_t> p1363;
            if (!ecdsa_der_to_p1363(sig, sig_len, coord_len, &p1363)) {
                return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                         "Failed to convert ECDSA signature to ieee-p1363");
            }
            return make_ab(ctx, p1363.data(), p1363.size());
        }
        return make_ab(ctx, sig, sig_len);
    } catch (const std::bad_alloc&) {
        return JS_ThrowOutOfMemory(ctx);
    }
}

JSValue js_verify(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 4)
        return JS_ThrowTypeError(ctx, "verify requires algorithm, data, key, signature");
    try {
        workerlet::qjs::JsCStringGuard raw_algo(ctx, argv[0]);
        if (!raw_algo)
            return JS_EXCEPTION;
        const std::string algo = normalize_algo_name(raw_algo.c_str());
        raw_algo.reset();

        // R-06: Parse key AND read/coerce all RSA/DSA option properties BEFORE
        // extracting raw byte pointers from argv[1] and argv[3].
        NativeKeyObject key;
        std::string key_err;
        if (!parse_key_input_into(ctx, argv[2], false, &key, &key_err)) {
            if (JS_HasException(ctx))
                return JS_EXCEPTION;
            return throw_error_coded(ctx, "ERR_CRYPTO_INVALID_KEY_OBJECT_TYPE", key_err.c_str());
        }

        int32_t padding = 1;
        int32_t salt_len = -2;
        std::string dsa_enc = "der";
        if (JS_IsObject(argv[2])) {
            workerlet::qjs::JsValueGuard pv(ctx, JS_GetPropertyStr(ctx, argv[2], "padding"));
            if (pv.is_exception())
                return JS_EXCEPTION;
            if (!pv.is_undefined() && !JS_IsNull(pv.get())) {
                if (JS_ToInt32(ctx, &padding, pv.get()) < 0)
                    return JS_EXCEPTION;
            }
            workerlet::qjs::JsValueGuard sv(ctx, JS_GetPropertyStr(ctx, argv[2], "saltLength"));
            if (sv.is_exception())
                return JS_EXCEPTION;
            if (!sv.is_undefined() && !JS_IsNull(sv.get())) {
                if (JS_ToInt32(ctx, &salt_len, sv.get()) < 0)
                    return JS_EXCEPTION;
            }
            workerlet::qjs::JsValueGuard dv(ctx, JS_GetPropertyStr(ctx, argv[2], "dsaEncoding"));
            if (dv.is_exception())
                return JS_EXCEPTION;
            if (!dv.is_undefined() && !JS_IsNull(dv.get())) {
                workerlet::qjs::JsCStringGuard ds(ctx, dv.get());
                if (!ds)
                    return JS_EXCEPTION;
                dsa_enc.assign(ds.get(), ds.size());
            }
        }

        const uint8_t* data = nullptr;
        size_t data_len = 0;
        const uint8_t* sig = nullptr;
        size_t sig_len = 0;
        if (!read_bytes_view(ctx, argv[1], &data, &data_len) ||
            !read_bytes_view(ctx, argv[3], &sig, &sig_len)) {
            return JS_ThrowTypeError(ctx, "verify data and signature must be byte views");
        }

        if (key.family == KeyFamily::kEd25519) {
            if (!algo.empty()) {
                return throw_coded(ctx, "ERR_CRYPTO_INVALID_DIGEST",
                                   "Ed25519 verify requires null/empty digest algorithm");
            }
            if (sig_len != crypto_sign_ed25519_BYTES || !sig)
                return JS_FALSE;
            std::vector<uint8_t> sm(crypto_sign_ed25519_BYTES + data_len);
            std::memcpy(sm.data(), sig, crypto_sign_ed25519_BYTES);
            if (data_len > 0 && data)
                std::memcpy(sm.data() + crypto_sign_ed25519_BYTES, data, data_len);
            std::vector<uint8_t> m(sm.size());
            unsigned long long mlen = 0;
            const int ok = crypto_sign_ed25519_open(
                m.data(), &mlen, sm.data(), static_cast<unsigned long long>(sm.size()), key.ed_pk);
            return JS_NewBool(ctx, ok == 0);
        }

        const HashAlgoSpec hspec = lookup_hash_algo(algo);
        if (hspec.kind != HashAlgoKind::kMbedMd) {
            return throw_coded(ctx, "ERR_CRYPTO_INVALID_DIGEST", "Invalid digest algorithm");
        }
        uint8_t digest[64];
        if (!compute_oneshot_hash(hspec, data, data_len, digest)) {
            return JS_FALSE;
        }

        const mbedtls_pk_type_t pk_type = mbedtls_pk_get_type(&key.pk);
        std::vector<uint8_t> sig_der;
        const uint8_t* verify_sig = sig;
        size_t verify_sig_len = sig_len;
        if ((pk_type == MBEDTLS_PK_ECKEY || pk_type == MBEDTLS_PK_ECDSA) &&
            dsa_enc == "ieee-p1363") {
            const size_t coord_len = (mbedtls_pk_get_bitlen(&key.pk) + 7u) / 8u;
            if (!ecdsa_p1363_to_der(sig, sig_len, coord_len, &sig_der)) {
                return JS_FALSE;
            }
            verify_sig = sig_der.data();
            verify_sig_len = sig_der.size();
        }

        int rc = 0;
        if (pk_type == MBEDTLS_PK_RSA || pk_type == MBEDTLS_PK_RSASSA_PSS) {
            // RA-P1-3: Reject unsupported RSA verification padding (never downgrade to PKCS#1 v1.5).
            if (padding != 1 && padding != 6) {
                return throw_coded(ctx, "ERR_INVALID_ARG_VALUE",
                                   "Unsupported RSA verification padding");
            }
            if (padding == 6) {
                if (salt_len < -2) {
                    return throw_coded(ctx, "ERR_OUT_OF_RANGE", "Invalid RSA-PSS saltLength", true);
                }
                mbedtls_rsa_context* rsa = mbedtls_pk_rsa(key.pk);
                // RA-P0-1: mbedtls_rsa_rsassa_pss_verify_ext takes no length and reads rsa_len
                // bytes; enforce exact modulus byte length to prevent heap-buffer-overflow, NULL
                // deref, and trailing-byte signature malleability.
                const size_t rsa_len = mbedtls_rsa_get_len(rsa);
                if (!verify_sig || verify_sig_len != rsa_len) {
                    return JS_FALSE;
                }
                mbedtls_rsa_set_padding(rsa, MBEDTLS_RSA_PKCS_V21, hspec.md_type);
                const int slen = (salt_len == -1)
                                     ? static_cast<int>(hspec.digest_len)
                                     : (salt_len >= 0 ? salt_len : MBEDTLS_RSA_SALT_LEN_ANY);
                rc = mbedtls_rsa_rsassa_pss_verify_ext(rsa, hspec.md_type,
                                                       static_cast<unsigned int>(hspec.digest_len),
                                                       digest, hspec.md_type, slen, verify_sig);
            } else {
                mbedtls_rsa_context* rsa = mbedtls_pk_rsa(key.pk);
                mbedtls_rsa_set_padding(rsa, MBEDTLS_RSA_PKCS_V15, MBEDTLS_MD_NONE);
                rc = mbedtls_pk_verify(&key.pk, hspec.md_type, digest, hspec.digest_len, verify_sig,
                                       verify_sig_len);
            }
        } else {
            rc = mbedtls_pk_verify(&key.pk, hspec.md_type, digest, hspec.digest_len, verify_sig,
                                   verify_sig_len);
        }
        return JS_NewBool(ctx, rc == 0);
    } catch (const std::bad_alloc&) {
        return JS_ThrowOutOfMemory(ctx);
    }
}

// ---- Random & timingSafeEqual ----
JSValue js_random_bytes(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "randomBytes requires size");
    uint32_t size = 0;
    if (JS_ToUint32(ctx, &size, argv[0]) < 0 || size > 64u * 1024u * 1024u) {
        return throw_coded(ctx, "ERR_OUT_OF_RANGE", "randomBytes size out of range", true);
    }
    if (size == 0)
        return make_ab(ctx, nullptr, 0);
    JSRuntime* rt = JS_GetRuntime(ctx);
    uint8_t* buf = static_cast<uint8_t*>(js_malloc_rt(rt, size));
    if (!buf) {
        return JS_ThrowOutOfMemory(ctx);
    }
    if (!os_random_bytes(buf, size)) {
        js_free_rt(rt, buf);
        return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "CSPRNG failed");
    }
    JSValue ab = make_ab(ctx, buf, size);
    mbedtls_platform_zeroize(buf, size);
    js_free_rt(rt, buf);
    return ab;
}

JSValue js_random_int(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "randomInt requires min and max");
    int64_t min_v = 0, max_v = 0;
    if (JS_ToInt64(ctx, &min_v, argv[0]) < 0 || JS_ToInt64(ctx, &max_v, argv[1]) < 0) {
        return JS_EXCEPTION;
    }
    if (max_v <= min_v) {
        return throw_coded(ctx, "ERR_OUT_OF_RANGE", "max must be greater than min", true);
    }
    const uint64_t range = static_cast<uint64_t>(max_v - min_v);
    const uint64_t limit =
        std::numeric_limits<uint64_t>::max() - (std::numeric_limits<uint64_t>::max() % range);
    uint64_t r = 0;
    do {
        if (!os_random_bytes(reinterpret_cast<uint8_t*>(&r), sizeof(r))) {
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "CSPRNG failed");
        }
    } while (r >= limit);
    return JS_NewInt64(ctx, min_v + static_cast<int64_t>(r % range));
}

JSValue js_timing_safe_equal(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "timingSafeEqual requires two buffers");
    const uint8_t* a = nullptr;
    size_t alen = 0;
    const uint8_t* b = nullptr;
    size_t blen = 0;
    if (!read_bytes_view(ctx, argv[0], &a, &alen) || !read_bytes_view(ctx, argv[1], &b, &blen)) {
        return JS_ThrowTypeError(ctx, "timingSafeEqual arguments must be byte views");
    }
    if (alen != blen) {
        return throw_coded(ctx, "ERR_CRYPTO_TIMING_SAFE_EQUAL_LENGTH",
                           "Input buffers must have the same byte length", true);
    }
    if (alen == 0)
        return JS_TRUE;
    return JS_NewBool(ctx, ct_memcmp_const_time(a, b, alen) == 0);
}

// ---- CRYPTO-QUOTA-01 KDF Quota & Parameter Validation (NC-P1-1.4) ----
bool validate_scrypt_params(uint64_t N, uint64_t r, uint64_t p, uint64_t maxmem, uint32_t keylen,
                            uint64_t* needed_out, const char** err_msg) {
    if (N < 2 || (N & (N - 1)) != 0) {
        *err_msg = "Invalid scrypt params: N must be a power of 2 >= 2";
        return false;
    }
    if (r == 0 || p == 0) {
        *err_msg = "Invalid scrypt params: r and p must be positive";
        return false;
    }
    if (keylen > NodeCryptoQuotaState::kMaxKdfKeylen) {
        *err_msg = "Invalid scrypt params: keylen exceeds maximum";
        return false;
    }
    // RFC 7914 / OpenSSL parameter bounds: N < 2^(16*r) and p <= (2^30 - 1) / r.
    if (r < 4 && N >= (1ULL << (16ULL * r))) {
        *err_msg = "Invalid scrypt params: memory limit exceeded";
        return false;
    }
    if (p > ((1ULL << 30) - 1ULL) / r) {
        *err_msg = "Invalid scrypt params: memory limit exceeded";
        return false;
    }
    if (N > NodeCryptoQuotaState::kMaxScryptN) {
        *err_msg = "Invalid scrypt params: memory limit exceeded";
        return false;
    }
    // NC-P1-1.4: Account for BOTH V array (128 * N * r) AND B array (128 * r * p)!
    if (N > std::numeric_limits<uint64_t>::max() / 128ULL ||
        r > std::numeric_limits<uint64_t>::max() / (128ULL * N)) {
        *err_msg = "Invalid scrypt params: memory limit exceeded";
        return false;
    }
    const uint64_t v_bytes = 128ULL * N * r;
    if (r > std::numeric_limits<uint64_t>::max() / 128ULL ||
        p > std::numeric_limits<uint64_t>::max() / (128ULL * r)) {
        *err_msg = "Invalid scrypt params: memory limit exceeded";
        return false;
    }
    const uint64_t b_bytes = 128ULL * r * p;
    if (v_bytes > std::numeric_limits<uint64_t>::max() - b_bytes) {
        *err_msg = "Invalid scrypt params: memory limit exceeded";
        return false;
    }
    const uint64_t needed = v_bytes + b_bytes;
    if (needed > maxmem || needed > NodeCryptoQuotaState::kMaxScryptMaxMem) {
        *err_msg = "Invalid scrypt params: memory limit exceeded";
        return false;
    }
    *needed_out = needed;
    return true;
}

bool try_acquire_kdf_quota(NodeCryptoQuotaState* q, uint64_t bytes) {
    if (!q)
        return true;
    uint32_t cur_jobs = q->inflight_kdf_jobs.load(std::memory_order_relaxed);
    while (true) {
        if (cur_jobs >= NodeCryptoQuotaState::kMaxInflightKdfJobs)
            return false;
        if (q->inflight_kdf_jobs.compare_exchange_weak(cur_jobs, cur_jobs + 1,
                                                       std::memory_order_acq_rel)) {
            break;
        }
    }
    uint64_t cur_bytes = q->inflight_kdf_bytes.load(std::memory_order_relaxed);
    while (true) {
        if (bytes > NodeCryptoQuotaState::kMaxInflightKdfBytes ||
            cur_bytes > NodeCryptoQuotaState::kMaxInflightKdfBytes - bytes) {
            q->inflight_kdf_jobs.fetch_sub(1, std::memory_order_acq_rel);
            return false;
        }
        if (q->inflight_kdf_bytes.compare_exchange_weak(cur_bytes, cur_bytes + bytes,
                                                        std::memory_order_acq_rel)) {
            return true;
        }
    }
}

void release_kdf_quota(NodeCryptoQuotaState* q, uint64_t bytes) {
    if (!q)
        return;
    q->inflight_kdf_bytes.fetch_sub(bytes, std::memory_order_acq_rel);
    q->inflight_kdf_jobs.fetch_sub(1, std::memory_order_acq_rel);
}

bool run_pbkdf2_impl(const HashAlgoSpec& spec, const uint8_t* pass, size_t pass_len,
                     const uint8_t* salt, size_t salt_len, uint32_t iterations, uint32_t keylen,
                     std::vector<uint8_t>* out) {
    out->resize(keylen);
    if (keylen == 0)
        return true;
    static const uint8_t kEmpty = 0;
    const uint8_t* pp = pass_len > 0 && pass ? pass : &kEmpty;
    const uint8_t* sp = salt_len > 0 && salt ? salt : &kEmpty;
    if (spec.kind == HashAlgoKind::kMbedMd) {
        return mbedtls_pkcs5_pbkdf2_hmac_ext(spec.md_type, pp, pass_len, sp, salt_len, iterations,
                                             keylen, out->data()) == 0;
    }
    // RFC 2898 PBKDF2 fallback for BLAKE2
    const size_t hlen = spec.digest_len;
    const uint32_t blocks = static_cast<uint32_t>((keylen + hlen - 1) / hlen);
    std::vector<uint8_t> salt_idx(salt_len + 4);
    if (salt_len > 0)
        std::memcpy(salt_idx.data(), sp, salt_len);
    uint8_t u[64], t[64];
    size_t pos = 0;
    for (uint32_t bi = 1; bi <= blocks; ++bi) {
        salt_idx[salt_len] = static_cast<uint8_t>((bi >> 24) & 0xffu);
        salt_idx[salt_len + 1] = static_cast<uint8_t>((bi >> 16) & 0xffu);
        salt_idx[salt_len + 2] = static_cast<uint8_t>((bi >> 8) & 0xffu);
        salt_idx[salt_len + 3] = static_cast<uint8_t>(bi & 0xffu);
        if (!compute_hmac_generic(spec, pp, pass_len, salt_idx.data(), salt_idx.size(), u))
            return false;
        std::memcpy(t, u, hlen);
        for (uint32_t iter = 1; iter < iterations; ++iter) {
            if (!compute_hmac_generic(spec, pp, pass_len, u, hlen, u))
                return false;
            for (size_t k = 0; k < hlen; ++k)
                t[k] ^= u[k];
        }
        const size_t take = std::min<size_t>(hlen, keylen - pos);
        std::memcpy(out->data() + pos, t, take);
        pos += take;
    }
    return true;
}

bool run_hkdf_impl(const HashAlgoSpec& spec, const std::vector<uint8_t>& ikm,
                   const std::vector<uint8_t>& salt, const std::vector<uint8_t>& info,
                   uint32_t keylen, std::vector<uint8_t>* out) {
    out->resize(keylen);
    if (keylen == 0)
        return true;
    static const uint8_t kEmpty = 0;
    const uint8_t* ikm_p = ikm.empty() ? &kEmpty : ikm.data();
    const uint8_t* salt_p = salt.empty() ? &kEmpty : salt.data();
    const uint8_t* info_p = info.empty() ? &kEmpty : info.data();
    if (spec.kind == HashAlgoKind::kMbedMd) {
        const mbedtls_md_info_t* md_info = mbedtls_md_info_from_type(spec.md_type);
        if (!md_info)
            return false;
        return mbedtls_hkdf(md_info, salt_p, salt.size(), ikm_p, ikm.size(), info_p, info.size(),
                            out->data(), keylen) == 0;
    }
    // RFC 5869 HKDF for BLAKE2
    if (keylen > 255u * spec.digest_len)
        return false;
    uint8_t prk[64];
    std::vector<uint8_t> zero_salt;
    const uint8_t* eff_salt = salt_p;
    size_t eff_salt_len = salt.size();
    if (eff_salt_len == 0) {
        zero_salt.assign(spec.digest_len, 0);
        eff_salt = zero_salt.data();
        eff_salt_len = zero_salt.size();
    }
    if (!compute_hmac_generic(spec, eff_salt, eff_salt_len, ikm_p, ikm.size(), prk))
        return false;
    uint8_t prev[64];
    size_t prev_len = 0;
    size_t pos = 0;
    uint8_t counter = 1;
    std::vector<uint8_t> buf;
    while (pos < keylen) {
        buf.clear();
        buf.insert(buf.end(), prev, prev + prev_len);
        buf.insert(buf.end(), info.begin(), info.end());
        buf.push_back(counter++);
        if (!compute_hmac_generic(spec, prk, spec.digest_len, buf.data(), buf.size(), prev))
            return false;
        prev_len = spec.digest_len;
        const size_t take = std::min<size_t>(prev_len, keylen - pos);
        std::memcpy(out->data() + pos, prev, take);
        pos += take;
    }
    mbedtls_platform_zeroize(prk, sizeof(prk));
    return true;
}

// ---- Sync KDFs ----
JSValue js_pbkdf2_sync(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 5)
        return JS_ThrowTypeError(ctx, "pbkdf2Sync requires 5 arguments");
    uint32_t iterations = 0, keylen = 0;
    if (JS_ToUint32(ctx, &iterations, argv[2]) < 0 || JS_ToUint32(ctx, &keylen, argv[3]) < 0) {
        return JS_ThrowTypeError(ctx, "invalid pbkdf2 arguments");
    }
    workerlet::qjs::JsCStringGuard raw_digest(ctx, argv[4]);
    if (!raw_digest)
        return JS_EXCEPTION;
    const HashAlgoSpec spec = lookup_hash_algo(normalize_algo_name(raw_digest.c_str()));
    raw_digest.reset();

    const uint8_t* pass = nullptr;
    size_t pass_len = 0;
    const uint8_t* salt = nullptr;
    size_t salt_len = 0;
    if (!read_bytes_view(ctx, argv[0], &pass, &pass_len) ||
        !read_bytes_view(ctx, argv[1], &salt, &salt_len)) {
        return JS_ThrowTypeError(ctx, "invalid pbkdf2 arguments");
    }
    if (iterations == 0 || iterations > NodeCryptoQuotaState::kMaxPbkdf2Iterations ||
        keylen > NodeCryptoQuotaState::kMaxKdfKeylen) {
        return throw_coded(ctx, "ERR_OUT_OF_RANGE", "pbkdf2 iterations or keylen out of range",
                           true);
    }
    if (spec.kind == HashAlgoKind::kInvalid)
        return throw_coded(ctx, "ERR_CRYPTO_INVALID_DIGEST", "Invalid digest");
    try {
        std::vector<uint8_t> out;
        if (!run_pbkdf2_impl(spec, pass, pass_len, salt, salt_len, iterations, keylen, &out)) {
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "PBKDF2 failed");
        }
        return make_ab(ctx, out.data(), out.size());
    } catch (const std::bad_alloc&) {
        return JS_ThrowOutOfMemory(ctx);
    }
}

JSValue js_scrypt_sync(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int,
                       JSValue* func_data) {
    auto* b =
        static_cast<CryptoBridgeContext*>(JS_GetOpaque(func_data[0], g_bridge_holder_class_id));
    if (argc < 7)
        return JS_ThrowTypeError(ctx, "scryptSync requires 7 arguments");
    uint32_t keylen = 0;
    int64_t N = 0, r = 0, p = 0, maxmem = 0;
    if (JS_ToUint32(ctx, &keylen, argv[2]) < 0 || JS_ToInt64(ctx, &N, argv[3]) < 0 ||
        JS_ToInt64(ctx, &r, argv[4]) < 0 || JS_ToInt64(ctx, &p, argv[5]) < 0 ||
        JS_ToInt64(ctx, &maxmem, argv[6]) < 0 || N < 0 || r < 0 || p < 0 || maxmem < 0) {
        return JS_ThrowTypeError(ctx, "invalid scrypt arguments");
    }
    const uint8_t* pass = nullptr;
    size_t pass_len = 0;
    const uint8_t* salt = nullptr;
    size_t salt_len = 0;
    if (!read_bytes_view(ctx, argv[0], &pass, &pass_len) ||
        !read_bytes_view(ctx, argv[1], &salt, &salt_len)) {
        return JS_ThrowTypeError(ctx, "invalid scrypt arguments");
    }
    uint64_t needed = 0;
    const char* err_msg = nullptr;
    if (!validate_scrypt_params(static_cast<uint64_t>(N), static_cast<uint64_t>(r),
                                static_cast<uint64_t>(p), static_cast<uint64_t>(maxmem), keylen,
                                &needed, &err_msg)) {
        return throw_coded(ctx, "ERR_CRYPTO_INVALID_SCRYPT_PARAMS", err_msg, true);
    }
    // NC-P1-1.4: Meter scryptSync against the 64 MiB worker KDF memory fence
    // without blocking on the 4-job async threadpool concurrency slot counter.
    NodeCryptoQuotaState* quota = b ? b->quota.get() : nullptr;
    if (quota) {
        uint64_t cur_bytes = quota->inflight_kdf_bytes.load(std::memory_order_relaxed);
        while (true) {
            if (needed > NodeCryptoQuotaState::kMaxInflightKdfBytes ||
                cur_bytes > NodeCryptoQuotaState::kMaxInflightKdfBytes - needed) {
                return throw_error_coded(
                    ctx, "ERR_CRYPTO_OPERATION_FAILED",
                    "Concurrent KDF quota exceeded (max 4 in-flight jobs / 64 MiB)");
            }
            if (quota->inflight_kdf_bytes.compare_exchange_weak(cur_bytes, cur_bytes + needed,
                                                                std::memory_order_acq_rel)) {
                break;
            }
        }
    }
    struct ScryptQuotaByteGuard {
        NodeCryptoQuotaState* q;
        uint64_t reserved;
        ~ScryptQuotaByteGuard() {
            if (q) {
                q->inflight_kdf_bytes.fetch_sub(reserved, std::memory_order_acq_rel);
            }
        }
    } quota_guard{quota, needed};
    try {
        std::vector<uint8_t> out(keylen);
        const bool ok = run_scrypt_rfc7914(pass, pass_len, salt, salt_len, static_cast<uint64_t>(N),
                                           static_cast<uint64_t>(r), static_cast<uint64_t>(p),
                                           out.data(), out.size(), nullptr);
        if (!ok) {
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "scrypt failed");
        }
        return make_ab(ctx, out.data(), out.size());
    } catch (const std::bad_alloc&) {
        return JS_ThrowOutOfMemory(ctx);
    }
}

JSValue js_hkdf_sync(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 5)
        return JS_ThrowTypeError(ctx, "hkdfSync requires 5 arguments");
    workerlet::qjs::JsCStringGuard raw_digest(ctx, argv[0]);
    if (!raw_digest)
        return JS_EXCEPTION;
    const HashAlgoSpec spec = lookup_hash_algo(normalize_algo_name(raw_digest.c_str()));
    raw_digest.reset();
    if (spec.kind == HashAlgoKind::kInvalid)
        return throw_coded(ctx, "ERR_CRYPTO_INVALID_DIGEST", "Invalid digest");
    uint32_t keylen = 0;
    if (JS_ToUint32(ctx, &keylen, argv[4]) < 0 || keylen > NodeCryptoQuotaState::kMaxKdfKeylen) {
        return throw_coded(ctx, "ERR_OUT_OF_RANGE", "invalid hkdf arguments", true);
    }
    const uint8_t* ikm = nullptr;
    size_t ikm_len = 0;
    const uint8_t* salt = nullptr;
    size_t salt_len = 0;
    const uint8_t* info = nullptr;
    size_t info_len = 0;
    if (!read_bytes_view(ctx, argv[1], &ikm, &ikm_len) ||
        !read_bytes_view(ctx, argv[2], &salt, &salt_len) ||
        !read_bytes_view(ctx, argv[3], &info, &info_len)) {
        return throw_coded(ctx, "ERR_OUT_OF_RANGE", "invalid hkdf arguments", true);
    }
    try {
        std::vector<uint8_t> v_ikm(ikm, ikm + ikm_len);
        std::vector<uint8_t> v_salt(salt, salt + salt_len);
        std::vector<uint8_t> v_info(info, info + info_len);
        std::vector<uint8_t> out;
        if (!run_hkdf_impl(spec, v_ikm, v_salt, v_info, keylen, &out)) {
            return throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "HKDF failed");
        }
        return make_ab(ctx, out.data(), out.size());
    } catch (const std::bad_alloc&) {
        return JS_ThrowOutOfMemory(ctx);
    }
}

// ---- Async KDF jobs on libuv threadpool (NC-P0-2 & NC-P1-2 hardened) ----
void async_kdf_work_cb(uv_work_t* req) {
    auto* job = static_cast<AsyncKdfWork*>(req->data);
    if (job->quota && job->quota->shutting_down.load(std::memory_order_acquire)) {
        job->ok = false;
        job->error = "worker shutting down";
        return;
    }
    try {
        if (job->kind == AsyncKdfKind::kPbkdf2) {
            job->ok = run_pbkdf2_impl(job->hash_spec, job->a.data(), job->a.size(), job->b.data(),
                                      job->b.size(), job->iterations, job->keylen, &job->out);
            if (!job->ok)
                job->error = "PBKDF2 failed";
        } else if (job->kind == AsyncKdfKind::kScrypt) {
            job->out.resize(job->keylen);
            job->ok = run_scrypt_rfc7914(job->a.data(), job->a.size(), job->b.data(), job->b.size(),
                                         job->N, job->r, job->p, job->out.data(), job->out.size(),
                                         job->quota ? &job->quota->shutting_down : nullptr);
            if (!job->ok)
                job->error = "scrypt failed";
        } else {
            job->ok = run_hkdf_impl(job->hash_spec, job->a, job->b, job->c, job->keylen, &job->out);
            if (!job->ok)
                job->error = "HKDF failed";
        }
    } catch (const std::bad_alloc&) {
        job->ok = false;
        job->error = "Out of memory";
    }
}

void unregister_active_job(NodeCryptoQuotaState* quota, AsyncKdfWork* job) {
    if (!quota)
        return;
    auto& jobs = quota->active_jobs;
    for (size_t i = 0; i < jobs.size(); ++i) {
        if (jobs[i] == job) {
            jobs[i] = jobs.back();
            jobs.pop_back();
            break;
        }
    }
}

void async_kdf_after_cb(uv_work_t* req, int status);

void pump_pending_kdf_queue(NodeCryptoQuotaState* quota, uv_loop_t* loop) {
    if (!quota || !loop || quota->shutting_down.load(std::memory_order_acquire))
        return;
    while (!quota->pending_queue.empty()) {
        AsyncKdfWork* next = quota->pending_queue.front();
        if (!try_acquire_kdf_quota(quota, next->reserved_bytes)) {
            break;
        }
        quota->pending_queue.pop_front();
        next->queued_in_uv = true;
        quota->active_jobs.push_back(next);
        if (uv_queue_work(loop, &next->req, async_kdf_work_cb, async_kdf_after_cb) != 0) {
            unregister_active_job(quota, next);
            release_kdf_quota(quota, next->reserved_bytes);
            if (next->ctx && !quota->shutting_down.load(std::memory_order_acquire)) {
                JSValue err = make_coded_error(next->ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                               "Failed to queue KDF work");
                JSValue argv[2] = {err, JS_UNDEFINED};
                tjs_call_timer_handler_ctx(next->ctx, next->ctx_data, next->callback, 2, argv);
                JS_FreeValue(next->ctx, err);
            }
            if (next->ctx_data && next->ctx)
                tjs_release_ctx(next->ctx, next->ctx_data);
            if (next->ctx) {
                JS_FreeValue(next->ctx, next->als_snapshot);
                JS_FreeValue(next->ctx, next->callback);
            }
            delete next;
        }
    }
}

bool enqueue_async_kdf_job(uv_loop_t* loop, AsyncKdfWork* job) {
    NodeCryptoQuotaState* q = job->quota.get();
    job->loop = loop;
    job->req.data = job;
    if (try_acquire_kdf_quota(q, job->reserved_bytes)) {
        job->queued_in_uv = true;
        try {
            q->active_jobs.push_back(job);
        } catch (const std::bad_alloc&) {
            job->queued_in_uv = false;
            release_kdf_quota(q, job->reserved_bytes);
            return false;
        }
        if (uv_queue_work(loop, &job->req, async_kdf_work_cb, async_kdf_after_cb) != 0) {
            unregister_active_job(q, job);
            release_kdf_quota(q, job->reserved_bytes);
            return false;
        }
        return true;
    }
    if (q->pending_queue.size() < NodeCryptoQuotaState::kMaxQueuedKdfJobs) {
        job->queued_in_uv = false;
        try {
            q->pending_queue.push_back(job);
        } catch (const std::bad_alloc&) {
            return false;
        }
        return true;
    }
    return false;
}

void async_kdf_after_cb(uv_work_t* req, int status) {
    auto* job = static_cast<AsyncKdfWork*>(req->data);
    NodeCryptoQuotaState* quota_raw = job->quota.get();
    uv_loop_t* loop = job->loop;
    unregister_active_job(quota_raw, job);
    release_kdf_quota(quota_raw, job->reserved_bytes);
    pump_pending_kdf_queue(quota_raw, loop);
    JSContext* ctx = job->ctx;
    if (quota_raw && !quota_raw->shutting_down.load(std::memory_order_acquire) && ctx) {
        JSValue prev_als = JS_SwapAsyncLocalSnapshot(ctx, job->als_snapshot);
        job->als_snapshot = JS_UNDEFINED;
        JSValue argv[2] = {JS_NULL, JS_UNDEFINED};
        if (status != 0 || !job->ok) {
            argv[0] = make_coded_error(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                       job->error.empty() ? "KDF cancelled" : job->error.c_str());
        } else {
            argv[1] = make_ab(ctx, job->out.data(), job->out.size());
            if (JS_IsException(argv[1])) {
                JS_FreeValue(ctx, JS_GetException(ctx));
                argv[0] = make_coded_error(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                           "Out of memory allocating KDF output");
                argv[1] = JS_UNDEFINED;
            }
        }
        // NC-P1-2: Use tjs_call_timer_handler_ctx so catchable exceptions thrown inside a user
        // KDF callback route through scoped_timer_exception instead of stopping the entire Worker.
        tjs_call_timer_handler_ctx(ctx, job->ctx_data, job->callback, 2, argv);
        JS_FreeValue(ctx, argv[0]);
        JS_FreeValue(ctx, argv[1]);
        JS_FreeValue(ctx, JS_SwapAsyncLocalSnapshot(ctx, prev_als));
    }
    if (job->ctx_data && ctx) {
        tjs_release_ctx(ctx, job->ctx_data);
        job->ctx_data = nullptr;
    }
    if (ctx) {
        JS_FreeValue(ctx, job->als_snapshot);
        JS_FreeValue(ctx, job->callback);
    }
    job->als_snapshot = JS_UNDEFINED;
    job->callback = JS_UNDEFINED;
    delete job;
}

void bridge_holder_finalizer(JSRuntime*, JSValue val) {
    auto* b = static_cast<CryptoBridgeContext*>(JS_GetOpaque(val, g_bridge_holder_class_id));
    delete b;
}

JSValue js_pbkdf2_async(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int,
                        JSValue* func_data) {
    if (tjs_top_level_timer_denied(ctx)) {
        return JS_ThrowTypeError(
            ctx,
            "WORKERLET_TOP_LEVEL_IO_DENIED: Async crypto operations are not allowed during top-level module evaluation");
    }
    auto* b =
        static_cast<CryptoBridgeContext*>(JS_GetOpaque(func_data[0], g_bridge_holder_class_id));
    if (!b || !b->loop || !b->quota || b->quota->shutting_down.load(std::memory_order_acquire) ||
        argc < 6 || !JS_IsFunction(ctx, argv[5])) {
        return JS_ThrowTypeError(ctx, "invalid pbkdf2 arguments");
    }
    uint32_t iterations = 0, keylen = 0;
    if (JS_ToUint32(ctx, &iterations, argv[2]) < 0 || JS_ToUint32(ctx, &keylen, argv[3]) < 0) {
        return JS_ThrowTypeError(ctx, "invalid pbkdf2 arguments");
    }
    workerlet::qjs::JsCStringGuard raw_digest(ctx, argv[4]);
    if (!raw_digest)
        return JS_EXCEPTION;
    const HashAlgoSpec spec = lookup_hash_algo(normalize_algo_name(raw_digest.c_str()));
    raw_digest.reset();

    const uint8_t* pass = nullptr;
    size_t pass_len = 0;
    const uint8_t* salt = nullptr;
    size_t salt_len = 0;
    if (!read_bytes_view(ctx, argv[0], &pass, &pass_len) ||
        !read_bytes_view(ctx, argv[1], &salt, &salt_len)) {
        return JS_ThrowTypeError(ctx, "invalid pbkdf2 arguments");
    }
    if (iterations == 0 || iterations > NodeCryptoQuotaState::kMaxPbkdf2Iterations ||
        keylen > NodeCryptoQuotaState::kMaxKdfKeylen) {
        return throw_coded(ctx, "ERR_OUT_OF_RANGE", "pbkdf2 iterations or keylen out of range",
                           true);
    }
    if (spec.kind == HashAlgoKind::kInvalid)
        return throw_coded(ctx, "ERR_CRYPTO_INVALID_DIGEST", "Invalid digest");

    const uint64_t reserved = 4096ULL + static_cast<uint64_t>(pass_len) +
                              static_cast<uint64_t>(salt_len) + static_cast<uint64_t>(keylen);
    auto* job = new (std::nothrow) AsyncKdfWork();
    if (!job)
        return JS_ThrowOutOfMemory(ctx);
    job->kind = AsyncKdfKind::kPbkdf2;
    job->ctx = ctx;
    job->quota = b->quota;
    job->reserved_bytes = reserved;
    job->callback = JS_DupValue(ctx, argv[5]);
    job->als_snapshot = JS_GetAsyncLocalSnapshot(ctx);
    if (tjs_capture_ctx(ctx, &job->ctx_data) < 0) {
        JS_FreeValue(ctx, job->als_snapshot);
        JS_FreeValue(ctx, job->callback);
        delete job;
        return JS_EXCEPTION;
    }
    try {
        if (pass && pass_len > 0)
            job->a.assign(pass, pass + pass_len);
        if (salt && salt_len > 0)
            job->b.assign(salt, salt + salt_len);
    } catch (const std::bad_alloc&) {
        tjs_release_ctx(ctx, job->ctx_data);
        JS_FreeValue(ctx, job->als_snapshot);
        JS_FreeValue(ctx, job->callback);
        delete job;
        return JS_ThrowOutOfMemory(ctx);
    }
    job->hash_spec = spec;
    job->iterations = iterations;
    job->keylen = keylen;
    if (!enqueue_async_kdf_job(b->loop, job)) {
        tjs_release_ctx(ctx, job->ctx_data);
        JS_FreeValue(ctx, job->als_snapshot);
        JS_FreeValue(ctx, job->callback);
        delete job;
        return throw_error_coded(
            ctx, "ERR_CRYPTO_OPERATION_FAILED",
            "Concurrent KDF quota exceeded (max 4 active / 32 queued / 64 MiB)");
    }
    return JS_UNDEFINED;
}

JSValue js_scrypt_async(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int,
                        JSValue* func_data) {
    if (tjs_top_level_timer_denied(ctx)) {
        return JS_ThrowTypeError(
            ctx,
            "WORKERLET_TOP_LEVEL_IO_DENIED: Async crypto operations are not allowed during top-level module evaluation");
    }
    auto* b =
        static_cast<CryptoBridgeContext*>(JS_GetOpaque(func_data[0], g_bridge_holder_class_id));
    if (!b || !b->loop || !b->quota || b->quota->shutting_down.load(std::memory_order_acquire) ||
        argc < 8 || !JS_IsFunction(ctx, argv[7])) {
        return JS_ThrowTypeError(ctx, "invalid scrypt arguments");
    }
    uint32_t keylen = 0;
    int64_t N = 0, r = 0, p = 0, maxmem = 0;
    if (JS_ToUint32(ctx, &keylen, argv[2]) < 0 || JS_ToInt64(ctx, &N, argv[3]) < 0 ||
        JS_ToInt64(ctx, &r, argv[4]) < 0 || JS_ToInt64(ctx, &p, argv[5]) < 0 ||
        JS_ToInt64(ctx, &maxmem, argv[6]) < 0 || N < 0 || r < 0 || p < 0 || maxmem < 0) {
        return JS_ThrowTypeError(ctx, "invalid scrypt arguments");
    }
    const uint8_t* pass = nullptr;
    size_t pass_len = 0;
    const uint8_t* salt = nullptr;
    size_t salt_len = 0;
    if (!read_bytes_view(ctx, argv[0], &pass, &pass_len) ||
        !read_bytes_view(ctx, argv[1], &salt, &salt_len)) {
        return JS_ThrowTypeError(ctx, "invalid scrypt arguments");
    }
    uint64_t needed = 0;
    const char* err_msg = nullptr;
    if (!validate_scrypt_params(static_cast<uint64_t>(N), static_cast<uint64_t>(r),
                                static_cast<uint64_t>(p), static_cast<uint64_t>(maxmem), keylen,
                                &needed, &err_msg)) {
        return throw_coded(ctx, "ERR_CRYPTO_INVALID_SCRYPT_PARAMS", err_msg, true);
    }
    auto* job = new (std::nothrow) AsyncKdfWork();
    if (!job)
        return JS_ThrowOutOfMemory(ctx);
    job->kind = AsyncKdfKind::kScrypt;
    job->ctx = ctx;
    job->quota = b->quota;
    job->reserved_bytes = needed + static_cast<uint64_t>(pass_len) +
                          static_cast<uint64_t>(salt_len) + static_cast<uint64_t>(keylen);
    job->callback = JS_DupValue(ctx, argv[7]);
    job->als_snapshot = JS_GetAsyncLocalSnapshot(ctx);
    if (tjs_capture_ctx(ctx, &job->ctx_data) < 0) {
        JS_FreeValue(ctx, job->als_snapshot);
        JS_FreeValue(ctx, job->callback);
        delete job;
        return JS_EXCEPTION;
    }
    try {
        if (pass && pass_len > 0)
            job->a.assign(pass, pass + pass_len);
        if (salt && salt_len > 0)
            job->b.assign(salt, salt + salt_len);
    } catch (const std::bad_alloc&) {
        tjs_release_ctx(ctx, job->ctx_data);
        JS_FreeValue(ctx, job->als_snapshot);
        JS_FreeValue(ctx, job->callback);
        delete job;
        return JS_ThrowOutOfMemory(ctx);
    }
    job->keylen = keylen;
    job->N = static_cast<uint64_t>(N);
    job->r = static_cast<uint64_t>(r);
    job->p = static_cast<uint64_t>(p);
    job->maxmem = static_cast<uint64_t>(maxmem);
    if (!enqueue_async_kdf_job(b->loop, job)) {
        tjs_release_ctx(ctx, job->ctx_data);
        JS_FreeValue(ctx, job->als_snapshot);
        JS_FreeValue(ctx, job->callback);
        delete job;
        return throw_error_coded(
            ctx, "ERR_CRYPTO_OPERATION_FAILED",
            "Concurrent KDF quota exceeded (max 4 active / 32 queued / 64 MiB)");
    }
    return JS_UNDEFINED;
}

JSValue js_hkdf_async(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int,
                      JSValue* func_data) {
    if (tjs_top_level_timer_denied(ctx)) {
        return JS_ThrowTypeError(
            ctx,
            "WORKERLET_TOP_LEVEL_IO_DENIED: Async crypto operations are not allowed during top-level module evaluation");
    }
    auto* b =
        static_cast<CryptoBridgeContext*>(JS_GetOpaque(func_data[0], g_bridge_holder_class_id));
    if (!b || !b->loop || !b->quota || b->quota->shutting_down.load(std::memory_order_acquire) ||
        argc < 6 || !JS_IsFunction(ctx, argv[5])) {
        return JS_ThrowTypeError(ctx, "invalid hkdf arguments");
    }
    workerlet::qjs::JsCStringGuard raw_digest(ctx, argv[0]);
    if (!raw_digest)
        return JS_EXCEPTION;
    const HashAlgoSpec spec = lookup_hash_algo(normalize_algo_name(raw_digest.c_str()));
    raw_digest.reset();
    if (spec.kind == HashAlgoKind::kInvalid)
        return throw_coded(ctx, "ERR_CRYPTO_INVALID_DIGEST", "Invalid digest");
    uint32_t keylen = 0;
    if (JS_ToUint32(ctx, &keylen, argv[4]) < 0 || keylen > NodeCryptoQuotaState::kMaxKdfKeylen) {
        return throw_coded(ctx, "ERR_OUT_OF_RANGE", "invalid hkdf arguments", true);
    }

    const uint8_t* ikm = nullptr;
    size_t ikm_len = 0;
    const uint8_t* salt = nullptr;
    size_t salt_len = 0;
    const uint8_t* info = nullptr;
    size_t info_len = 0;
    if (!read_bytes_view(ctx, argv[1], &ikm, &ikm_len) ||
        !read_bytes_view(ctx, argv[2], &salt, &salt_len) ||
        !read_bytes_view(ctx, argv[3], &info, &info_len)) {
        return throw_coded(ctx, "ERR_OUT_OF_RANGE", "invalid hkdf arguments", true);
    }
    const uint64_t reserved = 4096ULL + static_cast<uint64_t>(ikm_len) +
                              static_cast<uint64_t>(salt_len) + static_cast<uint64_t>(info_len) +
                              static_cast<uint64_t>(keylen);
    auto* job = new (std::nothrow) AsyncKdfWork();
    if (!job)
        return JS_ThrowOutOfMemory(ctx);
    job->kind = AsyncKdfKind::kHkdf;
    job->ctx = ctx;
    job->quota = b->quota;
    job->reserved_bytes = reserved;
    job->callback = JS_DupValue(ctx, argv[5]);
    job->als_snapshot = JS_GetAsyncLocalSnapshot(ctx);
    if (tjs_capture_ctx(ctx, &job->ctx_data) < 0) {
        JS_FreeValue(ctx, job->als_snapshot);
        JS_FreeValue(ctx, job->callback);
        delete job;
        return JS_EXCEPTION;
    }
    job->hash_spec = spec;
    try {
        if (ikm && ikm_len > 0)
            job->a.assign(ikm, ikm + ikm_len);
        if (salt && salt_len > 0)
            job->b.assign(salt, salt + salt_len);
        if (info && info_len > 0)
            job->c.assign(info, info + info_len);
    } catch (const std::bad_alloc&) {
        tjs_release_ctx(ctx, job->ctx_data);
        JS_FreeValue(ctx, job->als_snapshot);
        JS_FreeValue(ctx, job->callback);
        delete job;
        return JS_ThrowOutOfMemory(ctx);
    }
    job->keylen = keylen;
    if (!enqueue_async_kdf_job(b->loop, job)) {
        tjs_release_ctx(ctx, job->ctx_data);
        JS_FreeValue(ctx, job->als_snapshot);
        JS_FreeValue(ctx, job->callback);
        delete job;
        return throw_error_coded(
            ctx, "ERR_CRYPTO_OPERATION_FAILED",
            "Concurrent KDF quota exceeded (max 4 active / 32 queued / 64 MiB)");
    }
    return JS_UNDEFINED;
}

JSValue js_get_hashes(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    static constexpr const char* kHashes[] = {
        "md5",      "sha1",     "sha224",   "sha256",   "sha384",   "sha512",     "sha3-224",
        "sha3-256", "sha3-384", "sha3-512", "shake128", "shake256", "blake2b512", "blake2s256",
    };
    workerlet::qjs::JsValueGuard arr(ctx, JS_NewArray(ctx));
    if (arr.is_exception())
        return JS_EXCEPTION;
    uint32_t i = 0;
    for (const char* name : kHashes) {
        JSValue s = JS_NewString(ctx, name);
        if (JS_IsException(s) ||
            JS_DefinePropertyValueUint32(ctx, arr.get(), i++, s, JS_PROP_C_W_E) < 0) {
            return JS_EXCEPTION;
        }
    }
    return arr.release();
}

JSValue js_get_ciphers(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    static constexpr const char* kCiphers[] = {
        "aes128",
        "aes192",
        "aes256",
        "aes-128-cbc",
        "aes-192-cbc",
        "aes-256-cbc",
        "aes-128-ctr",
        "aes-192-ctr",
        "aes-256-ctr",
        "aes-128-ecb",
        "aes-192-ecb",
        "aes-256-ecb",
        "aes-128-gcm",
        "aes-192-gcm",
        "aes-256-gcm",
        "chacha20-poly1305",
        "aes128-wrap",
        "aes192-wrap",
        "aes256-wrap",
        "id-aes128-wrap",
        "id-aes192-wrap",
        "id-aes256-wrap",
        "id-aes128-wrap-pad",
        "id-aes192-wrap-pad",
        "id-aes256-wrap-pad",
    };
    workerlet::qjs::JsValueGuard arr(ctx, JS_NewArray(ctx));
    if (arr.is_exception())
        return JS_EXCEPTION;
    uint32_t i = 0;
    for (const char* name : kCiphers) {
        JSValue s = JS_NewString(ctx, name);
        if (JS_IsException(s) ||
            JS_DefinePropertyValueUint32(ctx, arr.get(), i++, s, JS_PROP_C_W_E) < 0) {
            return JS_EXCEPTION;
        }
    }
    return arr.release();
}

void ensure_class_registered(JSRuntime* rt, JSClassID* id, const char* name,
                             JSClassFinalizer* finalizer) {
    if (*id == 0) {
        JS_NewClassID(rt, id);
    }
    if (!JS_IsRegisteredClass(rt, *id)) {
        JSClassDef def;
        std::memset(&def, 0, sizeof(def));
        def.class_name = name;
        def.finalizer = finalizer;
        JS_NewClass(rt, *id, &def);
    }
}

} // namespace

bool crypto_os_random_bytes(uint8_t* out, size_t len) { return os_random_bytes(out, len); }
int crypto_mbedtls_os_rng(void* rng_state, unsigned char* output, size_t len) {
    return mbedtls_os_rng(rng_state, output, len);
}
int crypto_interruptible_os_rng(void* rng_state, unsigned char* output, size_t len) {
    if (rng_state != nullptr) {
        const auto* stop = static_cast<const std::atomic<bool>*>(rng_state);
        if (stop->load(std::memory_order_acquire)) {
            return -0x003c; // MBEDTLS_ERR_ENTROPY_SOURCE_FAILED
        }
    } else {
        WorkerRuntime* w = WorkerRuntime::current_instance();
        if (w) {
            const RequestToken* tok = w->active_token();
            if (tok && tok->deadline_ns != 0 && uv_hrtime() >= tok->deadline_ns) {
                return -0x003c;
            }
        }
    }
    return mbedtls_os_rng(nullptr, output, len);
}
JSValue crypto_throw_coded(JSContext* ctx, const char* code, const char* msg, bool range) {
    return throw_coded(ctx, code, msg, range);
}
JSValue crypto_throw_error_coded(JSContext* ctx, const char* code, const char* msg) {
    return throw_error_coded(ctx, code, msg);
}
JSValue crypto_make_coded_error(JSContext* ctx, const char* code, const char* msg) {
    return make_coded_error(ctx, code, msg);
}
bool crypto_read_bytes_view(JSContext* ctx, JSValueConst val, const uint8_t** data, size_t* size) {
    return read_bytes_view(ctx, val, data, size);
}
JSValue crypto_make_ab(JSContext* ctx, const uint8_t* data, size_t size) {
    return make_ab(ctx, data, size);
}
std::string crypto_normalize_algo_name(const char* raw) { return normalize_algo_name(raw); }
std::string crypto_b64url_encode(const uint8_t* data, size_t len) {
    return b64url_encode(data, len);
}
std::string crypto_encode_pem_block(const uint8_t* der, size_t len, const char* label) {
    return encode_pem_block(der, len, label);
}
void crypto_ensure_class_registered(JSRuntime* rt, JSClassID* id, const char* name,
                                    JSClassFinalizer* finalizer) {
    ensure_class_registered(rt, id, name, finalizer);
}
JSValue crypto_wrap_key_object(JSContext* ctx, std::unique_ptr<NativeKeyObject> key) {
    if (!key)
        return JS_ThrowOutOfMemory(ctx);
    JSValue obj = JS_NewObjectClass(ctx, g_key_class_id);
    if (JS_IsException(obj))
        return JS_EXCEPTION;
    JS_SetOpaque(obj, key.release());
    return obj;
}
JSValue crypto_export_key_object(JSContext* ctx, const NativeKeyObject& k,
                                 JSValueConst options_val) {
    return export_key_object_impl(ctx, k, options_val);
}
bool crypto_try_acquire_kdf_quota(NodeCryptoQuotaState* q, uint64_t bytes) {
    return try_acquire_kdf_quota(q, bytes);
}
void crypto_release_kdf_quota(NodeCryptoQuotaState* q, uint64_t bytes) {
    release_kdf_quota(q, bytes);
}
void crypto_pump_pending_queue(NodeCryptoQuotaState* q, uv_loop_t* loop) {
    pump_pending_kdf_queue(q, loop);
}

void cancel_node_crypto_context(JSContext* ctx, const std::shared_ptr<NodeCryptoQuotaState>& quota,
                                bool (*matches)(void* ctx_data, void* opaque), void* opaque) {
    if (!quota || !matches)
        return;
    for (auto it = quota->pending_queue.begin(); it != quota->pending_queue.end();) {
        AsyncKdfWork* job = *it;
        if (job && job->ctx_data && matches(job->ctx_data, opaque)) {
            it = quota->pending_queue.erase(it);
            if (ctx) {
                tjs_release_ctx(ctx, job->ctx_data);
                JS_FreeValue(ctx, job->als_snapshot);
                JS_FreeValue(ctx, job->callback);
            }
            job->ctx_data = nullptr;
            delete job;
        } else {
            ++it;
        }
    }
    cancel_node_crypto_keygen_context(ctx, quota, matches, opaque);
    for (size_t i = 0; i < quota->active_jobs.size(); ++i) {
        AsyncKdfWork* job = quota->active_jobs[i];
        if (job && job->ctx_data && matches(job->ctx_data, opaque)) {
            (void)uv_cancel(reinterpret_cast<uv_req_t*>(&job->req));
            if (ctx) {
                tjs_release_ctx(ctx, job->ctx_data);
                JS_FreeValue(ctx, job->als_snapshot);
                JS_FreeValue(ctx, job->callback);
            }
            job->ctx_data = nullptr;
            job->als_snapshot = JS_UNDEFINED;
            job->callback = JS_UNDEFINED;
            job->ctx = nullptr;
        }
    }
}

void shutdown_node_crypto(JSContext* ctx, const std::shared_ptr<NodeCryptoQuotaState>& quota) {
    if (!quota)
        return;
    quota->shutting_down.store(true, std::memory_order_release);
    // Drain unsubmitted pending jobs first (never passed to uv_queue_work, so safe to delete now).
    while (!quota->pending_queue.empty()) {
        AsyncKdfWork* job = quota->pending_queue.front();
        quota->pending_queue.pop_front();
        if (job->ctx_data && ctx) {
            tjs_release_ctx(ctx, job->ctx_data);
            job->ctx_data = nullptr;
        }
        if (ctx) {
            JS_FreeValue(ctx, job->als_snapshot);
            JS_FreeValue(ctx, job->callback);
        }
        delete job;
    }
    shutdown_node_crypto_keygen(ctx, quota);
    // Detach RequestToken and JSValue references on the main thread (T0) BEFORE
    // WorkerRuntime::run() performs JS_RunGC and the clean-exit token leak check.
    for (size_t i = 0; i < quota->active_jobs.size(); ++i) {
        AsyncKdfWork* job = quota->active_jobs[i];
        (void)uv_cancel(reinterpret_cast<uv_req_t*>(&job->req));
        if (job->ctx_data && ctx) {
            tjs_release_ctx(ctx, job->ctx_data);
            job->ctx_data = nullptr;
        }
        if (ctx) {
            JS_FreeValue(ctx, job->als_snapshot);
            JS_FreeValue(ctx, job->callback);
        }
        job->als_snapshot = JS_UNDEFINED;
        job->callback = JS_UNDEFINED;
        job->ctx = nullptr;
    }
}

bool install_node_crypto_natives(JSContext* ctx, uv_loop_t* loop, JSValue native_obj,
                                 const std::shared_ptr<NodeCryptoQuotaState>& quota) {
    JSRuntime* rt = JS_GetRuntime(ctx);
    ensure_class_registered(rt, &g_hash_class_id, "NodeCryptoHash", hash_finalizer);
    ensure_class_registered(rt, &g_hmac_class_id, "NodeCryptoHmac", hmac_finalizer);
    ensure_class_registered(rt, &g_cipher_class_id, "NodeCryptoCipher", cipher_finalizer);
    ensure_class_registered(rt, &g_key_class_id, "NodeCryptoKeyObject", key_finalizer);
    ensure_class_registered(rt, &g_bridge_holder_class_id, "NodeCryptoBridge",
                            bridge_holder_finalizer);

    auto* bridge = new (std::nothrow) CryptoBridgeContext();
    if (!bridge)
        return false;
    bridge->ctx = ctx;
    bridge->loop = loop;
    bridge->quota = quota;
    JSValue holder = JS_NewObjectClass(ctx, g_bridge_holder_class_id);
    if (JS_IsException(holder)) {
        delete bridge;
        return false;
    }
    JS_SetOpaque(holder, bridge);

    struct Entry {
        const char* name;
        JSCFunction* fn;
        int argc;
    };
    const Entry entries[] = {
        {"cryptoHashCreate", js_hash_create, 2},
        {"cryptoHashUpdate", js_hash_update, 2},
        {"cryptoHashDigest", js_hash_digest, 1},
        {"cryptoHashCopy", js_hash_copy, 2},
        {"cryptoHmacCreate", js_hmac_create, 2},
        {"cryptoHmacUpdate", js_hmac_update, 2},
        {"cryptoHmacDigest", js_hmac_digest, 1},
        {"cryptoCipherCreate", js_cipher_create, 5},
        {"cryptoCipherSetAAD", js_cipher_set_aad, 3},
        {"cryptoCipherSetAuthTag", js_cipher_set_auth_tag, 2},
        {"cryptoCipherSetAutoPadding", js_cipher_set_auto_padding, 2},
        {"cryptoCipherUpdate", js_cipher_update, 2},
        {"cryptoCipherFinal", js_cipher_final, 1},
        {"cryptoCipherGetAuthTag", js_cipher_get_auth_tag, 1},
        {"cryptoCreateSecretKey", js_create_secret_key, 1},
        {"cryptoCreatePublicKey", js_create_public_key, 1},
        {"cryptoCreatePrivateKey", js_create_private_key, 1},
        {"cryptoKeyType", js_key_type, 1},
        {"cryptoKeyAsymmetricType", js_key_asymmetric_type, 1},
        {"cryptoKeyAsymmetricDetails", js_key_asymmetric_details, 1},
        {"cryptoKeySymmetricSize", js_key_symmetric_size, 1},
        {"cryptoKeyExport", js_key_export, 2},
        {"cryptoSign", js_sign, 3},
        {"cryptoVerify", js_verify, 4},
        {"cryptoRandomBytes", js_random_bytes, 1},
        {"cryptoRandomInt", js_random_int, 2},
        {"cryptoTimingSafeEqual", js_timing_safe_equal, 2},
        {"cryptoPbkdf2Sync", js_pbkdf2_sync, 5},
        {"cryptoHkdfSync", js_hkdf_sync, 5},
        {"cryptoGetHashes", js_get_hashes, 0},
        {"cryptoGetCiphers", js_get_ciphers, 0},
    };
    for (const auto& e : entries) {
        if (JS_DefinePropertyValueStr(ctx, native_obj, e.name,
                                      JS_NewCFunction(ctx, e.fn, e.name, e.argc), 0) < 0) {
            JS_FreeValue(ctx, holder);
            return false;
        }
    }
    if (!install_node_crypto_asymmetric_natives(ctx, loop, native_obj, quota)) {
        JS_FreeValue(ctx, holder);
        return false;
    }
    workerlet::qjs::JsValueGuard scrypt_sync_fn(
        ctx, JS_NewCFunctionData(ctx, js_scrypt_sync, 7, 0, 1, &holder));
    workerlet::qjs::JsValueGuard pbkdf2_async_fn(
        ctx, JS_NewCFunctionData(ctx, js_pbkdf2_async, 6, 0, 1, &holder));
    workerlet::qjs::JsValueGuard scrypt_async_fn(
        ctx, JS_NewCFunctionData(ctx, js_scrypt_async, 8, 0, 1, &holder));
    workerlet::qjs::JsValueGuard hkdf_async_fn(
        ctx, JS_NewCFunctionData(ctx, js_hkdf_async, 6, 0, 1, &holder));
    JS_FreeValue(ctx, holder);
    if (scrypt_sync_fn.is_exception() || pbkdf2_async_fn.is_exception() ||
        scrypt_async_fn.is_exception() || hkdf_async_fn.is_exception() ||
        JS_DefinePropertyValueStr(ctx, native_obj, "cryptoScryptSync", scrypt_sync_fn.release(),
                                  0) < 0 ||
        JS_DefinePropertyValueStr(ctx, native_obj, "cryptoPbkdf2Async", pbkdf2_async_fn.release(),
                                  0) < 0 ||
        JS_DefinePropertyValueStr(ctx, native_obj, "cryptoScryptAsync", scrypt_async_fn.release(),
                                  0) < 0 ||
        JS_DefinePropertyValueStr(ctx, native_obj, "cryptoHkdfAsync", hkdf_async_fn.release(), 0) <
            0) {
        return false;
    }
    return true;
}

} // namespace worker
} // namespace workerlet
