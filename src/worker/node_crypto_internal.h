#ifndef WORKERLET_WORKER_NODE_CRYPTO_INTERNAL_H
#define WORKERLET_WORKER_NODE_CRYPTO_INTERNAL_H

#include "worker/node_crypto.h"

#include <mbedtls/bignum.h>
#include <mbedtls/ecp.h>
#include <mbedtls/pk.h>
#include <mbedtls/platform_util.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace workerlet {
namespace worker {

struct CryptoBridgeContext {
    JSContext* ctx = nullptr;
    uv_loop_t* loop = nullptr;
    std::shared_ptr<NodeCryptoQuotaState> quota;
};

struct ZeroizeGuard {
    void* ptr;
    size_t len;
    ZeroizeGuard(void* p, size_t n) : ptr(p), len(n) {}
    ~ZeroizeGuard() {
        if (ptr && len > 0)
            mbedtls_platform_zeroize(ptr, len);
    }
    ZeroizeGuard(const ZeroizeGuard&) = delete;
    ZeroizeGuard& operator=(const ZeroizeGuard&) = delete;
};

// FIPS 202 SHAKE128 / SHAKE256 sponge state (zero heap allocation, copyable).
struct ShakeState {
    uint64_t s[25]{};
    size_t rate = 168;
    size_t pos = 0;
};

void shake_init(ShakeState* st, size_t rate_bytes);
void shake_update(ShakeState* st, const uint8_t* data, size_t len);
void shake_final(ShakeState* st, uint8_t* out, size_t out_len);

// Shared KeyObject definition across node_crypto.cc and node_crypto_keygen.cc.
enum class KeyKind { kSecret, kPublic, kPrivate };
enum class KeyFamily { kSecretBytes, kMbedPk, kEd25519, kEd448, kX25519, kX448, kDh };

struct RsaPssKeyParams {
    bool has_params = false;
    std::string hash_algo;
    std::string mgf1_algo;
    int32_t salt_len = -1;
};

struct NativeKeyObject {
    KeyKind kind = KeyKind::kSecret;
    KeyFamily family = KeyFamily::kSecretBytes;
    bool is_rsa_pss = false;
    RsaPssKeyParams pss_params;
    std::vector<uint8_t> secret;
    mbedtls_pk_context pk;
    bool pk_init = false;
    // Ed25519 storage: kPublic ONLY stores ed_pk (ed_has_sk is ALWAYS false for kPublic!).
    uint8_t ed_pk[32]{};
    uint8_t ed_sk[64]{};
    bool ed_has_sk = false;
    // X25519 / X448 / Ed448 raw public & private bytes (okp_priv always empty for kPublic).
    std::vector<uint8_t> okp_pub;
    std::vector<uint8_t> okp_priv;
    // Classic DH parameters & key values (dh_x always zero for kPublic).
    mbedtls_mpi dh_p;
    mbedtls_mpi dh_g;
    mbedtls_mpi dh_x;
    mbedtls_mpi dh_y;
    bool dh_init = false;

    NativeKeyObject() {
        mbedtls_pk_init(&pk);
        mbedtls_mpi_init(&dh_p);
        mbedtls_mpi_init(&dh_g);
        mbedtls_mpi_init(&dh_x);
        mbedtls_mpi_init(&dh_y);
    }
    ~NativeKeyObject() {
        if (pk_init)
            mbedtls_pk_free(&pk);
        if (!secret.empty())
            mbedtls_platform_zeroize(secret.data(), secret.size());
        mbedtls_platform_zeroize(ed_sk, sizeof(ed_sk));
        if (!okp_priv.empty())
            mbedtls_platform_zeroize(okp_priv.data(), okp_priv.size());
        mbedtls_mpi_free(&dh_p);
        mbedtls_mpi_free(&dh_g);
        mbedtls_mpi_free(&dh_x);
        mbedtls_mpi_free(&dh_y);
    }
};

// Shared helpers exposed by node_crypto.cc for node_crypto_keygen.cc.
static constexpr uint32_t kMaxAsymmetricModulusBits = 4096u;
bool crypto_os_random_bytes(uint8_t* out, size_t len);
int crypto_mbedtls_os_rng(void* rng_state, unsigned char* output, size_t len);
int crypto_interruptible_os_rng(void* rng_state, unsigned char* output, size_t len);
bool crypto_generate_ed448_pub(const uint8_t* seed, std::vector<uint8_t>* pub_out);
JSValue crypto_throw_coded(JSContext* ctx, const char* code, const char* msg, bool range = false);
JSValue crypto_throw_error_coded(JSContext* ctx, const char* code, const char* msg);
JSValue crypto_make_coded_error(JSContext* ctx, const char* code, const char* msg);
bool crypto_read_bytes_view(JSContext* ctx, JSValueConst val, const uint8_t** data, size_t* size);
JSValue crypto_make_ab(JSContext* ctx, const uint8_t* data, size_t size);
std::string crypto_normalize_algo_name(const char* raw);
std::string crypto_b64url_encode(const uint8_t* data, size_t len);
std::string crypto_encode_pem_block(const uint8_t* der, size_t len, const char* label);
void crypto_ensure_class_registered(JSRuntime* rt, JSClassID* id, const char* name,
                                    JSClassFinalizer* finalizer);
JSValue crypto_wrap_key_object(JSContext* ctx, std::unique_ptr<NativeKeyObject> key);
JSValue crypto_export_key_object(JSContext* ctx, const NativeKeyObject& k,
                                 JSValueConst options_val);
bool crypto_try_acquire_kdf_quota(NodeCryptoQuotaState* q, uint64_t bytes);
void crypto_release_kdf_quota(NodeCryptoQuotaState* q, uint64_t bytes);
void crypto_pump_pending_queue(NodeCryptoQuotaState* q, uv_loop_t* loop);

// Installs DH, ECDH, getCurves, and generateKeyPair/Sync native bindings.
bool install_node_crypto_asymmetric_natives(JSContext* ctx, uv_loop_t* loop, JSValue native_obj,
                                            const std::shared_ptr<NodeCryptoQuotaState>& quota);
void shutdown_node_crypto_keygen(JSContext* ctx,
                                 const std::shared_ptr<NodeCryptoQuotaState>& quota);
void cancel_node_crypto_keygen_context(JSContext* ctx,
                                       const std::shared_ptr<NodeCryptoQuotaState>& quota,
                                       bool (*matches)(void* ctx_data, void* opaque), void* opaque);

} // namespace worker
} // namespace workerlet

#endif // WORKERLET_WORKER_NODE_CRYPTO_INTERNAL_H
