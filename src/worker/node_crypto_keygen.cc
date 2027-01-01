// Native mbedcrypto DH, ECDH, RFC 8032 Ed448, X25519/X448, and generateKeyPair
// bindings for workerlet node:crypto (Wave 5 D3: zero OpenSSL dependency).

#include "worker/node_crypto_internal.h"
#include "worker/qjs_raii.h"

extern "C" {
#include "ed25519.h"
int tjs_capture_ctx(JSContext* ctx, void** out_ctx_data);
void tjs_release_ctx(JSContext* ctx, void* ctx_data);
void tjs_call_timer_handler_ctx(JSContext* ctx, void* ctx_data, JSValue func, int argc,
                                JSValue* argv);
bool tjs_top_level_timer_denied(JSContext* ctx);
}

#include <mbedtls/bignum.h>
#include <mbedtls/ecdh.h>
#include <mbedtls/ecp.h>
#include <mbedtls/pk.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/rsa.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <vector>

namespace workerlet {
namespace worker {

namespace {

static JSClassID g_dh_class_id = 0;
static JSClassID g_ecdh_class_id = 0;

// ---- Standard RFC 2412 / RFC 3526 MODP Groups ----
struct ModpGroupDef {
    const char* name;
    const char* prime_hex;
    uint32_t generator;
};

static constexpr ModpGroupDef kModpGroups[] = {
    {"modp1",
     "FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD1"
     "29024E088A67CC74020BBEA63B139B22514A08798E3404DD"
     "EF9519B3CD3A431B302B0A6DF25F14374FE1356D6D51C245"
     "E485B576625E7EC6F44C42E9A63A3620FFFFFFFFFFFFFFFF",
     2},
    {"modp2",
     "FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD1"
     "29024E088A67CC74020BBEA63B139B22514A08798E3404DD"
     "EF9519B3CD3A431B302B0A6DF25F14374FE1356D6D51C245"
     "E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7ED"
     "EE386BFB5A899FA5AE9F24117C4B1FE649286651ECE65381"
     "FFFFFFFFFFFFFFFF",
     2},
    {"modp5",
     "FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD1"
     "29024E088A67CC74020BBEA63B139B22514A08798E3404DD"
     "EF9519B3CD3A431B302B0A6DF25F14374FE1356D6D51C245"
     "E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7ED"
     "EE386BFB5A899FA5AE9F24117C4B1FE649286651ECE45B3D"
     "C2007CB8A163BF0598DA48361C55D39A69163FA8FD24CF5F"
     "83655D23DCA3AD961C62F356208552BB9ED529077096966D"
     "670C354E4ABC9804F1746C08CA237327FFFFFFFFFFFFFFFF",
     2},
    {"modp14",
     "FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD1"
     "29024E088A67CC74020BBEA63B139B22514A08798E3404DD"
     "EF9519B3CD3A431B302B0A6DF25F14374FE1356D6D51C245"
     "E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7ED"
     "EE386BFB5A899FA5AE9F24117C4B1FE649286651ECE45B3D"
     "C2007CB8A163BF0598DA48361C55D39A69163FA8FD24CF5F"
     "83655D23DCA3AD961C62F356208552BB9ED529077096966D"
     "670C354E4ABC9804F1746C08CA18217C32905E462E36CE3B"
     "E39E772C180E86039B2783A2EC07A28FB5C55DF06F4C52C9"
     "DE2BCBF6955817183995497CEA956AE515D2261898FA0510"
     "15728E5A8AACAA68FFFFFFFFFFFFFFFF",
     2},
    {"modp15",
     "FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD1"
     "29024E088A67CC74020BBEA63B139B22514A08798E3404DD"
     "EF9519B3CD3A431B302B0A6DF25F14374FE1356D6D51C245"
     "E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7ED"
     "EE386BFB5A899FA5AE9F24117C4B1FE649286651ECE45B3D"
     "C2007CB8A163BF0598DA48361C55D39A69163FA8FD24CF5F"
     "83655D23DCA3AD961C62F356208552BB9ED529077096966D"
     "670C354E4ABC9804F1746C08CA18217C32905E462E36CE3B"
     "E39E772C180E86039B2783A2EC07A28FB5C55DF06F4C52C9"
     "DE2BCBF6955817183995497CEA956AE515D2261898FA0510"
     "15728E5A8AAAC42DAD33170D04507A33A85521ABDF1CBA64"
     "ECFB850458DBEF0A8AEA71575D060C7DB3970F85A6E1E4C7"
     "ABF5AE8CDB0933D71E8C94E04A25619DCEE3D2261AD2EE6B"
     "F12FFA06D98A0864D87602733EC86A64521F2B18177B200C"
     "BBE117577A615D6C770988C0BAD946E208E24FA074E5AB31"
     "43DB5BFCE0FD108E4B82D120A93AD2CAFFFFFFFFFFFFFFFF",
     2},
    {"modp16",
     "FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD1"
     "29024E088A67CC74020BBEA63B139B22514A08798E3404DD"
     "EF9519B3CD3A431B302B0A6DF25F14374FE1356D6D51C245"
     "E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7ED"
     "EE386BFB5A899FA5AE9F24117C4B1FE649286651ECE45B3D"
     "C2007CB8A163BF0598DA48361C55D39A69163FA8FD24CF5F"
     "83655D23DCA3AD961C62F356208552BB9ED529077096966D"
     "670C354E4ABC9804F1746C08CA18217C32905E462E36CE3B"
     "E39E772C180E86039B2783A2EC07A28FB5C55DF06F4C52C9"
     "DE2BCBF6955817183995497CEA956AE515D2261898FA0510"
     "15728E5A8AAAC42DAD33170D04507A33A85521ABDF1CBA64"
     "ECFB850458DBEF0A8AEA71575D060C7DB3970F85A6E1E4C7"
     "ABF5AE8CDB0933D71E8C94E04A25619DCEE3D2261AD2EE6B"
     "F12FFA06D98A0864D87602733EC86A64521F2B18177B200C"
     "BBE117577A615D6C770988C0BAD946E208E24FA074E5AB31"
     "43DB5BFCE0FD108E4B82D120A92108011A723C12A787E6D7"
     "88719A10BDBA5B2699C327186AF4E23C1A946834B6150BDA"
     "2583E9CA2AD44CE8DBBBC2DB04DE8EF92E8EFC141FBECAA6"
     "287C59474E6BC05D99B2964FA090C3A2233BA186515BE7ED"
     "1F612970CEE2D7AFB81BDD762170481CD0069127D5B05AA9"
     "93B4EA988D8FDDC186FFB7DC90A6C08F4DF435C934063199"
     "FFFFFFFFFFFFFFFF",
     2},
    {"modp17",
     "FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD1"
     "29024E088A67CC74020BBEA63B139B22514A08798E3404DD"
     "EF9519B3CD3A431B302B0A6DF25F14374FE1356D6D51C245"
     "E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7ED"
     "EE386BFB5A899FA5AE9F24117C4B1FE649286651ECE45B3D"
     "C2007CB8A163BF0598DA48361C55D39A69163FA8FD24CF5F"
     "83655D23DCA3AD961C62F356208552BB9ED529077096966D"
     "670C354E4ABC9804F1746C08CA18217C32905E462E36CE3B"
     "E39E772C180E86039B2783A2EC07A28FB5C55DF06F4C52C9"
     "DE2BCBF6955817183995497CEA956AE515D2261898FA0510"
     "15728E5A8AAAC42DAD33170D04507A33A85521ABDF1CBA64"
     "ECFB850458DBEF0A8AEA71575D060C7DB3970F85A6E1E4C7"
     "ABF5AE8CDB0933D71E8C94E04A25619DCEE3D2261AD2EE6B"
     "F12FFA06D98A0864D87602733EC86A64521F2B18177B200C"
     "BBE117577A615D6C770988C0BAD946E208E24FA074E5AB31"
     "43DB5BFCE0FD108E4B82D120A92108011A723C12A787E6D7"
     "88719A10BDBA5B2699C327186AF4E23C1A946834B6150BDA"
     "2583E9CA2AD44CE8DBBBC2DB04DE8EF92E8EFC141FBECAA6"
     "287C59474E6BC05D99B2964FA090C3A2233BA186515BE7ED"
     "1F612970CEE2D7AFB81BDD762170481CD0069127D5B05AA9"
     "93B4EA988D8FDDC186FFB7DC90A6C08F4DF435C934028492"
     "36C3FAB4D27C7026C1D4DCB2602646DEC9751E763DBA37BD"
     "F8FF9406AD9E530EE5DB382F413001AEB06A53ED9027D831"
     "179727B0865A8918DA3EDBEBCF9B14ED44CE6CBACED4BB1B"
     "DB7F1447E6CC254B332051512BD7AF426FB8F401378CD2BF"
     "5983CA01C64B92ECF032EA15D1721D03F482D7CE6E74FEF6"
     "D55E702F46980C82B5A84031900B1C9E59E7C97FBEC7E8F3"
     "23A97A7E36CC88BE0F1D45B7FF585AC54BD407B22B4154AA"
     "CC8F6D7EBF48E1D814CC5ED20F8037E0A79715EEF29BE328"
     "06A1D58BB7C5DA76F550AA3D8A1FBFF0EB19CCB1A313D55C"
     "DA56C9EC2EF29632387FE8D76E3C0468043E8F663F4860EE"
     "12BF2D5B0B7474D6E694F91E6DCC4024FFFFFFFFFFFFFFFF",
     2},
    {"modp18",
     "FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD1"
     "29024E088A67CC74020BBEA63B139B22514A08798E3404DD"
     "EF9519B3CD3A431B302B0A6DF25F14374FE1356D6D51C245"
     "E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7ED"
     "EE386BFB5A899FA5AE9F24117C4B1FE649286651ECE45B3D"
     "C2007CB8A163BF0598DA48361C55D39A69163FA8FD24CF5F"
     "83655D23DCA3AD961C62F356208552BB9ED529077096966D"
     "670C354E4ABC9804F1746C08CA18217C32905E462E36CE3B"
     "E39E772C180E86039B2783A2EC07A28FB5C55DF06F4C52C9"
     "DE2BCBF6955817183995497CEA956AE515D2261898FA0510"
     "15728E5A8AAAC42DAD33170D04507A33A85521ABDF1CBA64"
     "ECFB850458DBEF0A8AEA71575D060C7DB3970F85A6E1E4C7"
     "ABF5AE8CDB0933D71E8C94E04A25619DCEE3D2261AD2EE6B"
     "F12FFA06D98A0864D87602733EC86A64521F2B18177B200C"
     "BBE117577A615D6C770988C0BAD946E208E24FA074E5AB31"
     "43DB5BFCE0FD108E4B82D120A92108011A723C12A787E6D7"
     "88719A10BDBA5B2699C327186AF4E23C1A946834B6150BDA"
     "2583E9CA2AD44CE8DBBBC2DB04DE8EF92E8EFC141FBECAA6"
     "287C59474E6BC05D99B2964FA090C3A2233BA186515BE7ED"
     "1F612970CEE2D7AFB81BDD762170481CD0069127D5B05AA9"
     "93B4EA988D8FDDC186FFB7DC90A6C08F4DF435C934028492"
     "36C3FAB4D27C7026C1D4DCB2602646DEC9751E763DBA37BD"
     "F8FF9406AD9E530EE5DB382F413001AEB06A53ED9027D831"
     "179727B0865A8918DA3EDBEBCF9B14ED44CE6CBACED4BB1B"
     "DB7F1447E6CC254B332051512BD7AF426FB8F401378CD2BF"
     "5983CA01C64B92ECF032EA15D1721D03F482D7CE6E74FEF6"
     "D55E702F46980C82B5A84031900B1C9E59E7C97FBEC7E8F3"
     "23A97A7E36CC88BE0F1D45B7FF585AC54BD407B22B4154AA"
     "CC8F6D7EBF48E1D814CC5ED20F8037E0A79715EEF29BE328"
     "06A1D58BB7C5DA76F550AA3D8A1FBFF0EB19CCB1A313D55C"
     "DA56C9EC2EF29632387FE8D76E3C0468043E8F663F4860EE"
     "12BF2D5B0B7474D6E694F91E6DBE115974A3926F12FEE5E4"
     "38777CB6A932DF8CD8BEC4D073B931BA3BC832B68D9DD300"
     "741FA7BF8AFC47ED2576F6936BA424663AAB639C5AE4F568"
     "3423B4742BF1C978238F16CBE39D652DE3FDB8BEFC848AD9"
     "22222E04A4037C0713EB57A81A23F0C73473FC646CEA306B"
     "4BCBC8862F8385DDFA9D4B7FA2C087E879683303ED5BDD3A"
     "062B3CF5B3A278A66D2A13F83F44F82DDF310EE074AB6A36"
     "4597E899A0255DC164F31CC50846851DF9AB48195DED7EA1"
     "B1D510BD7EE74D73FAF36BC31ECFA268359046F4EB879F92"
     "4009438B481C6CD7889A002ED5EE382BC9190DA6FC026E47"
     "9558E4475677E9AA9E3050E2765694DFC81F56E880B96E71"
     "60C980DD98EDD3DFFFFFFFFFFFFFFFFF",
     2},
};

const ModpGroupDef* find_modp_group(const std::string& name) {
    for (const auto& g : kModpGroups) {
        if (name == g.name)
            return &g;
    }
    return nullptr;
}

uint32_t compute_dh_verify_error(const mbedtls_mpi* P, const mbedtls_mpi* G) {
    uint32_t err = 0;
    if (mbedtls_mpi_cmp_int(P, 3) < 0 ||
        mbedtls_mpi_is_prime_ext(P, 8, crypto_mbedtls_os_rng, nullptr) != 0) {
        err |= 0x01u; // DH_CHECK_P_NOT_PRIME
    }
    if (mbedtls_mpi_cmp_int(G, 2) < 0 || mbedtls_mpi_cmp_mpi(G, P) >= 0) {
        err |= 0x08u; // DH_NOT_SUITABLE_GENERATOR
    }
    return err;
}

bool dh_generate_keypair_mpi(const mbedtls_mpi* P, const mbedtls_mpi* G, mbedtls_mpi* X,
                             mbedtls_mpi* Y) {
    const size_t p_bytes = mbedtls_mpi_size(P);
    if (p_bytes == 0 || mbedtls_mpi_cmp_int(P, 3) <= 0)
        return false;
    mbedtls_mpi p_minus_2;
    mbedtls_mpi_init(&p_minus_2);
    if (mbedtls_mpi_sub_int(&p_minus_2, P, 2) != 0) {
        mbedtls_mpi_free(&p_minus_2);
        return false;
    }
    std::vector<uint8_t> rnd(p_bytes);
    ZeroizeGuard rnd_guard(rnd.data(), rnd.size());
    bool ok = false;
    for (int tries = 0; tries < 32; ++tries) {
        if (!crypto_os_random_bytes(rnd.data(), rnd.size()))
            break;
        if (mbedtls_mpi_read_binary(X, rnd.data(), rnd.size()) != 0)
            break;
        if (mbedtls_mpi_mod_mpi(X, X, &p_minus_2) != 0)
            break;
        if (mbedtls_mpi_add_int(X, X, 2) != 0)
            break;
        if (mbedtls_mpi_cmp_int(X, 1) > 0 && mbedtls_mpi_cmp_mpi(X, P) < 0) {
            ok = (mbedtls_mpi_exp_mod(Y, G, X, P, nullptr) == 0);
            break;
        }
    }
    mbedtls_mpi_free(&p_minus_2);
    return ok;
}

JSValue mpi_to_ab(JSContext* ctx, const mbedtls_mpi* m, size_t fixed_len = 0) {
    const size_t sz = fixed_len > 0 ? fixed_len : std::max<size_t>(1, mbedtls_mpi_size(m));
    std::vector<uint8_t> buf(sz, 0);
    if (mbedtls_mpi_write_binary(m, buf.data(), buf.size()) != 0) {
        return crypto_throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "MPI export failed");
    }
    JSValue ab = crypto_make_ab(ctx, buf.data(), buf.size());
    mbedtls_platform_zeroize(buf.data(), buf.size());
    return ab;
}

struct NativeDH {
    mbedtls_mpi P;
    mbedtls_mpi G;
    mbedtls_mpi X;
    mbedtls_mpi Y;
    bool has_priv = false;
    bool has_pub = false;
    uint32_t verify_error = 0;

    NativeDH() {
        mbedtls_mpi_init(&P);
        mbedtls_mpi_init(&G);
        mbedtls_mpi_init(&X);
        mbedtls_mpi_init(&Y);
    }
    ~NativeDH() {
        mbedtls_mpi_free(&P);
        mbedtls_mpi_free(&G);
        mbedtls_mpi_free(&X);
        mbedtls_mpi_free(&Y);
    }
};

void dh_finalizer(JSRuntime*, JSValue val) {
    auto* dh = static_cast<NativeDH*>(JS_GetOpaque(val, g_dh_class_id));
    delete dh;
}

JSValue js_dh_create_group(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "group name required");
    const char* raw = JS_ToCString(ctx, argv[0]);
    if (!raw)
        return JS_EXCEPTION;
    const std::string name(raw);
    JS_FreeCString(ctx, raw);
    const ModpGroupDef* def = find_modp_group(name);
    if (!def) {
        return crypto_throw_error_coded(ctx, "ERR_CRYPTO_UNKNOWN_DH_GROUP",
                                        "Unknown Diffie-Hellman group");
    }
    auto* dh = new (std::nothrow) NativeDH();
    if (!dh)
        return JS_ThrowOutOfMemory(ctx);
    if (mbedtls_mpi_read_string(&dh->P, 16, def->prime_hex) != 0 ||
        mbedtls_mpi_lset(&dh->G, static_cast<mbedtls_mpi_sint>(def->generator)) != 0) {
        delete dh;
        return crypto_throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                        "Failed to initialize DH group");
    }
    dh->verify_error = 0;
    JSValue obj = JS_NewObjectClass(ctx, g_dh_class_id);
    if (JS_IsException(obj)) {
        delete dh;
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, dh);
    return obj;
}

JSValue js_dh_create_prime(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "prime and generator required");
    const uint8_t* pb = nullptr;
    size_t plen = 0;
    const uint8_t* gb = nullptr;
    size_t glen = 0;
    if (!crypto_read_bytes_view(ctx, argv[0], &pb, &plen) ||
        !crypto_read_bytes_view(ctx, argv[1], &gb, &glen) || plen == 0 || glen == 0) {
        return JS_ThrowTypeError(ctx, "prime and generator must be non-empty byte views");
    }
    if (plen > kMaxAsymmetricModulusBits / 8u) {
        return crypto_throw_coded(ctx, "ERR_OUT_OF_RANGE",
                                  "DH prime exceeds maximum supported modulus size (4096 bits)",
                                  true);
    }
    auto* dh = new (std::nothrow) NativeDH();
    if (!dh)
        return JS_ThrowOutOfMemory(ctx);
    if (mbedtls_mpi_read_binary(&dh->P, pb, plen) != 0 ||
        mbedtls_mpi_read_binary(&dh->G, gb, glen) != 0) {
        delete dh;
        return crypto_throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                        "Failed to parse DH prime/generator");
    }
    dh->verify_error = compute_dh_verify_error(&dh->P, &dh->G);
    JSValue obj = JS_NewObjectClass(ctx, g_dh_class_id);
    if (JS_IsException(obj)) {
        delete dh;
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, dh);
    return obj;
}

JSValue js_dh_create_length(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "primeLength and generator required");
    uint32_t bits = 0;
    if (JS_ToUint32(ctx, &bits, argv[0]) < 0 || bits < 8 || bits > kMaxAsymmetricModulusBits) {
        return crypto_throw_coded(ctx, "ERR_OUT_OF_RANGE", "primeLength out of range", true);
    }
    const uint8_t* gb = nullptr;
    size_t glen = 0;
    if (!crypto_read_bytes_view(ctx, argv[1], &gb, &glen) || glen == 0) {
        return JS_ThrowTypeError(ctx, "generator must be a byte view");
    }
    auto* dh = new (std::nothrow) NativeDH();
    if (!dh)
        return JS_ThrowOutOfMemory(ctx);
    if (mbedtls_mpi_read_binary(&dh->G, gb, glen) != 0 ||
        mbedtls_mpi_gen_prime(&dh->P, bits, 0, crypto_interruptible_os_rng, nullptr) != 0) {
        delete dh;
        return crypto_throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                        "Failed to generate DH prime");
    }
    dh->verify_error = 0;
    JSValue obj = JS_NewObjectClass(ctx, g_dh_class_id);
    if (JS_IsException(obj)) {
        delete dh;
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, dh);
    return obj;
}

JSValue js_dh_generate_keys(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "DH handle required");
    auto* dh = static_cast<NativeDH*>(JS_GetOpaque2(ctx, argv[0], g_dh_class_id));
    if (!dh)
        return JS_EXCEPTION;
    if (!dh_generate_keypair_mpi(&dh->P, &dh->G, &dh->X, &dh->Y)) {
        return crypto_throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                        "Failed to generate DH keys");
    }
    dh->has_priv = true;
    dh->has_pub = true;
    return mpi_to_ab(ctx, &dh->Y);
}

JSValue js_dh_compute_secret(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "DH handle and peer key required");
    auto* dh = static_cast<NativeDH*>(JS_GetOpaque2(ctx, argv[0], g_dh_class_id));
    if (!dh)
        return JS_EXCEPTION;
    if (!dh->has_priv) {
        return crypto_throw_error_coded(ctx, "ERR_CRYPTO_INVALID_STATE",
                                        "No private key set on DiffieHellman");
    }
    const uint8_t* peer_b = nullptr;
    size_t peer_len = 0;
    if (!crypto_read_bytes_view(ctx, argv[1], &peer_b, &peer_len) || peer_len == 0) {
        return crypto_throw_error_coded(ctx, "ERR_CRYPTO_INVALID_KEYLEN",
                                        "Supplied key is too small");
    }
    mbedtls_mpi peer, secret;
    mbedtls_mpi_init(&peer);
    mbedtls_mpi_init(&secret);
    bool ok = (mbedtls_mpi_read_binary(&peer, peer_b, peer_len) == 0) &&
              (mbedtls_mpi_cmp_int(&peer, 1) > 0) && (mbedtls_mpi_cmp_mpi(&peer, &dh->P) < 0) &&
              (mbedtls_mpi_exp_mod(&secret, &peer, &dh->X, &dh->P, nullptr) == 0);
    if (!ok) {
        mbedtls_mpi_free(&peer);
        mbedtls_mpi_free(&secret);
        return crypto_throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                        "Supplied key is not valid for DH group");
    }
    // RFC 4346 / Node test-crypto-dh-padding: left-pad shared secret to prime byte length!
    const size_t prime_bytes = mbedtls_mpi_size(&dh->P);
    JSValue res = mpi_to_ab(ctx, &secret, prime_bytes);
    mbedtls_mpi_free(&peer);
    mbedtls_mpi_free(&secret);
    return res;
}

JSValue js_dh_get_prime(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* dh =
        argc >= 1 ? static_cast<NativeDH*>(JS_GetOpaque2(ctx, argv[0], g_dh_class_id)) : nullptr;
    if (!dh)
        return JS_EXCEPTION;
    return mpi_to_ab(ctx, &dh->P);
}

JSValue js_dh_get_generator(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* dh =
        argc >= 1 ? static_cast<NativeDH*>(JS_GetOpaque2(ctx, argv[0], g_dh_class_id)) : nullptr;
    if (!dh)
        return JS_EXCEPTION;
    return mpi_to_ab(ctx, &dh->G);
}

JSValue js_dh_get_public_key(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* dh =
        argc >= 1 ? static_cast<NativeDH*>(JS_GetOpaque2(ctx, argv[0], g_dh_class_id)) : nullptr;
    if (!dh)
        return JS_EXCEPTION;
    if (!dh->has_pub)
        return crypto_throw_error_coded(ctx, "ERR_CRYPTO_INVALID_STATE", "No public key");
    return mpi_to_ab(ctx, &dh->Y);
}

JSValue js_dh_get_private_key(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* dh =
        argc >= 1 ? static_cast<NativeDH*>(JS_GetOpaque2(ctx, argv[0], g_dh_class_id)) : nullptr;
    if (!dh)
        return JS_EXCEPTION;
    if (!dh->has_priv)
        return crypto_throw_error_coded(ctx, "ERR_CRYPTO_INVALID_STATE", "No private key");
    return mpi_to_ab(ctx, &dh->X);
}

JSValue js_dh_set_public_key(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "handle and key required");
    auto* dh = static_cast<NativeDH*>(JS_GetOpaque2(ctx, argv[0], g_dh_class_id));
    if (!dh)
        return JS_EXCEPTION;
    const uint8_t* b = nullptr;
    size_t len = 0;
    if (!crypto_read_bytes_view(ctx, argv[1], &b, &len) || len == 0)
        return JS_ThrowTypeError(ctx, "public key must be non-empty byte view");
    if (mbedtls_mpi_read_binary(&dh->Y, b, len) != 0)
        return crypto_throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "Invalid public key");
    dh->has_pub = true;
    return JS_UNDEFINED;
}

JSValue js_dh_set_private_key(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "handle and key required");
    auto* dh = static_cast<NativeDH*>(JS_GetOpaque2(ctx, argv[0], g_dh_class_id));
    if (!dh)
        return JS_EXCEPTION;
    const uint8_t* b = nullptr;
    size_t len = 0;
    if (!crypto_read_bytes_view(ctx, argv[1], &b, &len) || len == 0)
        return JS_ThrowTypeError(ctx, "private key must be non-empty byte view");
    if (mbedtls_mpi_read_binary(&dh->X, b, len) != 0)
        return crypto_throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED", "Invalid private key");
    dh->has_priv = true;
    return JS_UNDEFINED;
}

JSValue js_dh_get_verify_error(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* dh =
        argc >= 1 ? static_cast<NativeDH*>(JS_GetOpaque2(ctx, argv[0], g_dh_class_id)) : nullptr;
    if (!dh)
        return JS_EXCEPTION;
    return JS_NewUint32(ctx, dh->verify_error);
}

// ---- ECDH & Point Conversion ----
struct EcCurveSpec {
    mbedtls_ecp_group_id grp_id;
    size_t coord_len;
    const char* canonical_name;
};

bool lookup_ec_curve(const std::string& raw, EcCurveSpec* out) {
    const std::string low = crypto_normalize_algo_name(raw.c_str());
    if (low == "prime256v1" || low == "secp256r1" || low == "p-256") {
        *out = {MBEDTLS_ECP_DP_SECP256R1, 32, "prime256v1"};
        return true;
    }
    if (low == "secp384r1" || low == "p-384") {
        *out = {MBEDTLS_ECP_DP_SECP384R1, 48, "secp384r1"};
        return true;
    }
    if (low == "secp521r1" || low == "p-521") {
        *out = {MBEDTLS_ECP_DP_SECP521R1, 66, "secp521r1"};
        return true;
    }
    if (low == "secp256k1") {
        *out = {MBEDTLS_ECP_DP_SECP256K1, 32, "secp256k1"};
        return true;
    }
    if (low == "secp224r1" || low == "p-224") {
        *out = {MBEDTLS_ECP_DP_SECP224R1, 28, "secp224r1"};
        return true;
    }
    return false;
}

bool ec_read_point_any(const mbedtls_ecp_group* grp, size_t coord_len, mbedtls_ecp_point* Q,
                       const uint8_t* data, size_t len) {
    if (!data || len == 0)
        return false;
    if (data[0] == 0x06 || data[0] == 0x07) {
        if (len != 1 + 2 * coord_len)
            return false;
        const uint8_t expected_parity = static_cast<uint8_t>(data[0] & 1u);
        const uint8_t actual_parity = static_cast<uint8_t>(data[len - 1] & 1u);
        if (expected_parity != actual_parity)
            return false;
        std::vector<uint8_t> tmp(data, data + len);
        tmp[0] = 0x04;
        if (mbedtls_ecp_point_read_binary(grp, Q, tmp.data(), tmp.size()) != 0)
            return false;
        return mbedtls_ecp_check_pubkey(grp, Q) == 0;
    }
    if (data[0] == 0x04) {
        if (len != 1 + 2 * coord_len)
            return false;
    } else if (data[0] == 0x02 || data[0] == 0x03) {
        if (len != 1 + coord_len)
            return false;
    } else {
        return false;
    }
    if (mbedtls_ecp_point_read_binary(grp, Q, data, len) != 0)
        return false;
    return mbedtls_ecp_check_pubkey(grp, Q) == 0;
}

// format_code: 0 = uncompressed, 1 = compressed, 2 = hybrid
bool ec_write_point_format(const mbedtls_ecp_group* grp, size_t coord_len,
                           const mbedtls_ecp_point* Q, int format_code, std::vector<uint8_t>* out) {
    if (format_code == 1) {
        out->resize(1 + coord_len);
        size_t olen = 0;
        if (mbedtls_ecp_point_write_binary(grp, Q, MBEDTLS_ECP_PF_COMPRESSED, &olen, out->data(),
                                           out->size()) != 0 ||
            olen != out->size()) {
            return false;
        }
        return true;
    }
    out->resize(1 + 2 * coord_len);
    size_t olen = 0;
    if (mbedtls_ecp_point_write_binary(grp, Q, MBEDTLS_ECP_PF_UNCOMPRESSED, &olen, out->data(),
                                       out->size()) != 0 ||
        olen != out->size()) {
        return false;
    }
    if (format_code == 2) {
        (*out)[0] = ((*out)[out->size() - 1] & 1u) ? 0x07u : 0x06u;
    }
    return true;
}

struct NativeECDH {
    EcCurveSpec spec{};
    mbedtls_ecp_group grp;
    mbedtls_mpi d;
    mbedtls_ecp_point Q;
    bool has_priv = false;
    bool has_pub = false;
    bool pub_matches_priv = false;

    NativeECDH() {
        mbedtls_ecp_group_init(&grp);
        mbedtls_mpi_init(&d);
        mbedtls_ecp_point_init(&Q);
    }
    ~NativeECDH() {
        mbedtls_ecp_group_free(&grp);
        mbedtls_mpi_free(&d);
        mbedtls_ecp_point_free(&Q);
    }
};

void ecdh_finalizer(JSRuntime*, JSValue val) {
    auto* e = static_cast<NativeECDH*>(JS_GetOpaque(val, g_ecdh_class_id));
    delete e;
}

JSValue js_get_curves(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    static constexpr const char* kCurves[] = {
        "prime256v1", "secp256k1", "secp384r1", "secp521r1", "secp224r1",
    };
    workerlet::qjs::JsValueGuard arr(ctx, JS_NewArray(ctx));
    if (arr.is_exception())
        return JS_EXCEPTION;
    uint32_t i = 0;
    for (const char* c : kCurves) {
        JSValue s = JS_NewString(ctx, c);
        if (JS_IsException(s) ||
            JS_DefinePropertyValueUint32(ctx, arr.get(), i++, s, JS_PROP_C_W_E) < 0) {
            return JS_EXCEPTION;
        }
    }
    return arr.release();
}

JSValue js_ecdh_convert_key(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 3)
        return JS_ThrowTypeError(ctx, "key, curve, format required");
    // R-06: Coerce curve string and format scalar BEFORE extracting raw byte
    // pointers from argv[0] so user toString()/valueOf() cannot detach argv[0].
    workerlet::qjs::JsCStringGuard raw_curve(ctx, argv[1]);
    if (!raw_curve)
        return JS_EXCEPTION;
    EcCurveSpec spec{};
    const bool found = lookup_ec_curve(raw_curve.c_str(), &spec);
    raw_curve.reset();
    int32_t fmt = 0;
    if (JS_ToInt32(ctx, &fmt, argv[2]) < 0)
        return JS_EXCEPTION;
    const uint8_t* kb = nullptr;
    size_t klen = 0;
    if (!crypto_read_bytes_view(ctx, argv[0], &kb, &klen))
        return JS_ThrowTypeError(ctx, "key must be a byte view");
    if (!found) {
        return JS_ThrowTypeError(ctx, "Invalid EC curve name");
    }
    if (fmt < 0 || fmt > 2)
        return JS_ThrowTypeError(ctx, "Invalid ECDH format");
    mbedtls_ecp_group grp;
    mbedtls_ecp_point Q;
    mbedtls_ecp_group_init(&grp);
    mbedtls_ecp_point_init(&Q);
    std::vector<uint8_t> out;
    bool ok = false;
    try {
        ok = (mbedtls_ecp_group_load(&grp, spec.grp_id) == 0) &&
             ec_read_point_any(&grp, spec.coord_len, &Q, kb, klen) &&
             ec_write_point_format(&grp, spec.coord_len, &Q, fmt, &out);
    } catch (const std::bad_alloc&) {
        mbedtls_ecp_point_free(&Q);
        mbedtls_ecp_group_free(&grp);
        return JS_ThrowOutOfMemory(ctx);
    }
    mbedtls_ecp_point_free(&Q);
    mbedtls_ecp_group_free(&grp);
    if (!ok) {
        JSValue err = JS_NewError(ctx);
        JS_DefinePropertyValueStr(ctx, err, "message",
                                  JS_NewString(ctx, "Failed to convert Buffer to EC_POINT"),
                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        return JS_Throw(ctx, err);
    }
    return crypto_make_ab(ctx, out.data(), out.size());
}

JSValue js_ecdh_create(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "curve name required");
    const char* raw = JS_ToCString(ctx, argv[0]);
    if (!raw)
        return JS_EXCEPTION;
    EcCurveSpec spec{};
    const bool found = lookup_ec_curve(raw, &spec);
    JS_FreeCString(ctx, raw);
    if (!found)
        return JS_ThrowTypeError(ctx, "Invalid EC curve name");
    auto* e = new (std::nothrow) NativeECDH();
    if (!e)
        return JS_ThrowOutOfMemory(ctx);
    e->spec = spec;
    if (mbedtls_ecp_group_load(&e->grp, spec.grp_id) != 0) {
        delete e;
        return crypto_throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                        "Failed to load EC group");
    }
    JSValue obj = JS_NewObjectClass(ctx, g_ecdh_class_id);
    if (JS_IsException(obj)) {
        delete e;
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, e);
    return obj;
}

JSValue js_ecdh_generate_keys(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "ECDH handle and format required");
    auto* e = static_cast<NativeECDH*>(JS_GetOpaque2(ctx, argv[0], g_ecdh_class_id));
    if (!e)
        return JS_EXCEPTION;
    int32_t fmt = 0;
    if (JS_ToInt32(ctx, &fmt, argv[1]) < 0 || fmt < 0 || fmt > 2)
        return JS_ThrowTypeError(ctx, "Invalid ECDH format");
    if (mbedtls_ecp_gen_keypair(&e->grp, &e->d, &e->Q, crypto_mbedtls_os_rng, nullptr) != 0) {
        return crypto_throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                        "Failed to generate ECDH keys");
    }
    e->has_priv = true;
    e->has_pub = true;
    e->pub_matches_priv = true;
    std::vector<uint8_t> out;
    if (!ec_write_point_format(&e->grp, e->spec.coord_len, &e->Q, fmt, &out)) {
        return crypto_throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                        "Failed to encode ECDH public key");
    }
    return crypto_make_ab(ctx, out.data(), out.size());
}

JSValue js_ecdh_get_public_key(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "ECDH handle and format required");
    auto* e = static_cast<NativeECDH*>(JS_GetOpaque2(ctx, argv[0], g_ecdh_class_id));
    if (!e)
        return JS_EXCEPTION;
    int32_t fmt = 0;
    if (JS_ToInt32(ctx, &fmt, argv[1]) < 0 || fmt < 0 || fmt > 2)
        return JS_ThrowTypeError(ctx, "Invalid ECDH format");
    if (!e->has_pub) {
        JSValue err = JS_NewError(ctx);
        JS_DefinePropertyValueStr(ctx, err, "message",
                                  JS_NewString(ctx, "Failed to get ECDH public key"),
                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        return JS_Throw(ctx, err);
    }
    std::vector<uint8_t> out;
    if (!ec_write_point_format(&e->grp, e->spec.coord_len, &e->Q, fmt, &out)) {
        return crypto_throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                        "Failed to encode ECDH public key");
    }
    return crypto_make_ab(ctx, out.data(), out.size());
}

JSValue js_ecdh_get_private_key(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto* e = argc >= 1 ? static_cast<NativeECDH*>(JS_GetOpaque2(ctx, argv[0], g_ecdh_class_id))
                        : nullptr;
    if (!e)
        return JS_EXCEPTION;
    if (!e->has_priv) {
        JSValue err = JS_NewError(ctx);
        JS_DefinePropertyValueStr(ctx, err, "message",
                                  JS_NewString(ctx, "Failed to get ECDH private key"),
                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        return JS_Throw(ctx, err);
    }
    return mpi_to_ab(ctx, &e->d, e->spec.coord_len);
}

JSValue js_ecdh_set_private_key(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "ECDH handle and key required");
    auto* e = static_cast<NativeECDH*>(JS_GetOpaque2(ctx, argv[0], g_ecdh_class_id));
    if (!e)
        return JS_EXCEPTION;
    const uint8_t* kb = nullptr;
    size_t klen = 0;
    if (!crypto_read_bytes_view(ctx, argv[1], &kb, &klen) || klen == 0) {
        JSValue err = JS_NewError(ctx);
        JS_DefinePropertyValueStr(ctx, err, "message",
                                  JS_NewString(ctx, "Private key is not valid for specified curve"),
                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        return JS_Throw(ctx, err);
    }
    mbedtls_mpi new_d;
    mbedtls_ecp_point new_Q;
    mbedtls_mpi_init(&new_d);
    mbedtls_ecp_point_init(&new_Q);
    bool ok =
        (mbedtls_mpi_read_binary(&new_d, kb, klen) == 0) &&
        (mbedtls_ecp_check_privkey(&e->grp, &new_d) == 0) &&
        (mbedtls_ecp_mul(&e->grp, &new_Q, &new_d, &e->grp.G, crypto_mbedtls_os_rng, nullptr) == 0);
    if (!ok) {
        mbedtls_mpi_free(&new_d);
        mbedtls_ecp_point_free(&new_Q);
        JSValue err = JS_NewError(ctx);
        JS_DefinePropertyValueStr(ctx, err, "message",
                                  JS_NewString(ctx, "Private key is not valid for specified curve"),
                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        return JS_Throw(ctx, err);
    }
    mbedtls_mpi_copy(&e->d, &new_d);
    mbedtls_ecp_copy(&e->Q, &new_Q);
    mbedtls_mpi_free(&new_d);
    mbedtls_ecp_point_free(&new_Q);
    e->has_priv = true;
    e->has_pub = true;
    e->pub_matches_priv = true;
    return JS_UNDEFINED;
}

JSValue js_ecdh_set_public_key(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "ECDH handle and key required");
    auto* e = static_cast<NativeECDH*>(JS_GetOpaque2(ctx, argv[0], g_ecdh_class_id));
    if (!e)
        return JS_EXCEPTION;
    const uint8_t* kb = nullptr;
    size_t klen = 0;
    if (!crypto_read_bytes_view(ctx, argv[1], &kb, &klen) || klen == 0) {
        JSValue err = JS_NewError(ctx);
        JS_DefinePropertyValueStr(ctx, err, "message",
                                  JS_NewString(ctx, "Failed to convert Buffer to EC_POINT"),
                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        return JS_Throw(ctx, err);
    }
    mbedtls_ecp_point new_Q;
    mbedtls_ecp_point_init(&new_Q);
    if (!ec_read_point_any(&e->grp, e->spec.coord_len, &new_Q, kb, klen)) {
        mbedtls_ecp_point_free(&new_Q);
        JSValue err = JS_NewError(ctx);
        JS_DefinePropertyValueStr(ctx, err, "message",
                                  JS_NewString(ctx, "Failed to convert Buffer to EC_POINT"),
                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        return JS_Throw(ctx, err);
    }
    mbedtls_ecp_copy(&e->Q, &new_Q);
    mbedtls_ecp_point_free(&new_Q);
    e->has_pub = true;
    if (e->has_priv) {
        mbedtls_ecp_point derived;
        mbedtls_ecp_point_init(&derived);
        e->pub_matches_priv = (mbedtls_ecp_mul(&e->grp, &derived, &e->d, &e->grp.G,
                                               crypto_mbedtls_os_rng, nullptr) == 0) &&
                              (mbedtls_ecp_point_cmp(&derived, &e->Q) == 0);
        mbedtls_ecp_point_free(&derived);
    }
    return JS_UNDEFINED;
}

JSValue js_ecdh_compute_secret(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "ECDH handle and peer key required");
    auto* e = static_cast<NativeECDH*>(JS_GetOpaque2(ctx, argv[0], g_ecdh_class_id));
    if (!e)
        return JS_EXCEPTION;
    if (!e->has_priv || (e->has_pub && !e->pub_matches_priv)) {
        JSValue err = JS_NewError(ctx);
        JS_DefinePropertyValueStr(ctx, err, "message", JS_NewString(ctx, "Invalid key pair"),
                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        return JS_Throw(ctx, err);
    }
    const uint8_t* kb = nullptr;
    size_t klen = 0;
    if (!crypto_read_bytes_view(ctx, argv[1], &kb, &klen) || klen == 0) {
        return crypto_throw_error_coded(ctx, "ERR_CRYPTO_ECDH_INVALID_PUBLIC_KEY",
                                        "Public key is not valid for specified curve");
    }
    mbedtls_ecp_point peerQ;
    mbedtls_ecp_point_init(&peerQ);
    if (!ec_read_point_any(&e->grp, e->spec.coord_len, &peerQ, kb, klen)) {
        mbedtls_ecp_point_free(&peerQ);
        return crypto_throw_error_coded(ctx, "ERR_CRYPTO_ECDH_INVALID_PUBLIC_KEY",
                                        "Public key is not valid for specified curve");
    }
    mbedtls_mpi z;
    mbedtls_mpi_init(&z);
    const int rc =
        mbedtls_ecdh_compute_shared(&e->grp, &z, &peerQ, &e->d, crypto_mbedtls_os_rng, nullptr);
    mbedtls_ecp_point_free(&peerQ);
    if (rc != 0) {
        mbedtls_mpi_free(&z);
        return crypto_throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                        "ECDH computeSecret failed");
    }
    JSValue res = mpi_to_ab(ctx, &z, e->spec.coord_len);
    mbedtls_mpi_free(&z);
    return res;
}

// ---- RFC 8032 §5.2.5 Ed448 Key Generation over mbedtls_mpi + SHAKE256 ----
struct Ed448Point {
    mbedtls_mpi X, Y, Z;
    Ed448Point() {
        mbedtls_mpi_init(&X);
        mbedtls_mpi_init(&Y);
        mbedtls_mpi_init(&Z);
    }
    ~Ed448Point() {
        mbedtls_mpi_free(&X);
        mbedtls_mpi_free(&Y);
        mbedtls_mpi_free(&Z);
    }
};

void ed448_mod(mbedtls_mpi* r, const mbedtls_mpi* a, const mbedtls_mpi* p) {
    mbedtls_mpi_mod_mpi(r, a, p);
}

void ed448_add(Ed448Point* R, const Ed448Point* P1, const Ed448Point* P2, const mbedtls_mpi* p,
               const mbedtls_mpi* d) {
    mbedtls_mpi A, B, C, D, E, F, G, H, T1, T2;
    mbedtls_mpi_init(&A);
    mbedtls_mpi_init(&B);
    mbedtls_mpi_init(&C);
    mbedtls_mpi_init(&D);
    mbedtls_mpi_init(&E);
    mbedtls_mpi_init(&F);
    mbedtls_mpi_init(&G);
    mbedtls_mpi_init(&H);
    mbedtls_mpi_init(&T1);
    mbedtls_mpi_init(&T2);

    mbedtls_mpi_mul_mpi(&A, &P1->Z, &P2->Z);
    ed448_mod(&A, &A, p);
    mbedtls_mpi_mul_mpi(&B, &A, &A);
    ed448_mod(&B, &B, p);
    mbedtls_mpi_mul_mpi(&C, &P1->X, &P2->X);
    ed448_mod(&C, &C, p);
    mbedtls_mpi_mul_mpi(&D, &P1->Y, &P2->Y);
    ed448_mod(&D, &D, p);
    mbedtls_mpi_mul_mpi(&E, &C, &D);
    ed448_mod(&E, &E, p);
    mbedtls_mpi_mul_mpi(&E, &E, d);
    ed448_mod(&E, &E, p);
    mbedtls_mpi_sub_mpi(&F, &B, &E);
    ed448_mod(&F, &F, p);
    mbedtls_mpi_add_mpi(&G, &B, &E);
    ed448_mod(&G, &G, p);
    mbedtls_mpi_add_mpi(&T1, &P1->X, &P1->Y);
    mbedtls_mpi_add_mpi(&T2, &P2->X, &P2->Y);
    mbedtls_mpi_mul_mpi(&H, &T1, &T2);
    ed448_mod(&H, &H, p);

    mbedtls_mpi_sub_mpi(&T1, &H, &C);
    mbedtls_mpi_sub_mpi(&T1, &T1, &D);
    ed448_mod(&T1, &T1, p);
    mbedtls_mpi_mul_mpi(&T2, &A, &F);
    ed448_mod(&T2, &T2, p);
    mbedtls_mpi_mul_mpi(&R->X, &T2, &T1);
    ed448_mod(&R->X, &R->X, p);

    mbedtls_mpi_sub_mpi(&T1, &D, &C);
    ed448_mod(&T1, &T1, p);
    mbedtls_mpi_mul_mpi(&T2, &A, &G);
    ed448_mod(&T2, &T2, p);
    mbedtls_mpi_mul_mpi(&R->Y, &T2, &T1);
    ed448_mod(&R->Y, &R->Y, p);

    mbedtls_mpi_mul_mpi(&R->Z, &F, &G);
    ed448_mod(&R->Z, &R->Z, p);

    mbedtls_mpi_free(&A);
    mbedtls_mpi_free(&B);
    mbedtls_mpi_free(&C);
    mbedtls_mpi_free(&D);
    mbedtls_mpi_free(&E);
    mbedtls_mpi_free(&F);
    mbedtls_mpi_free(&G);
    mbedtls_mpi_free(&H);
    mbedtls_mpi_free(&T1);
    mbedtls_mpi_free(&T2);
}

void ed448_double(Ed448Point* R, const Ed448Point* P1, const mbedtls_mpi* p) {
    mbedtls_mpi B, C, D, E, H, J, T1;
    mbedtls_mpi_init(&B);
    mbedtls_mpi_init(&C);
    mbedtls_mpi_init(&D);
    mbedtls_mpi_init(&E);
    mbedtls_mpi_init(&H);
    mbedtls_mpi_init(&J);
    mbedtls_mpi_init(&T1);

    mbedtls_mpi_add_mpi(&T1, &P1->X, &P1->Y);
    mbedtls_mpi_mul_mpi(&B, &T1, &T1);
    ed448_mod(&B, &B, p);
    mbedtls_mpi_mul_mpi(&C, &P1->X, &P1->X);
    ed448_mod(&C, &C, p);
    mbedtls_mpi_mul_mpi(&D, &P1->Y, &P1->Y);
    ed448_mod(&D, &D, p);
    mbedtls_mpi_add_mpi(&E, &C, &D);
    ed448_mod(&E, &E, p);
    mbedtls_mpi_mul_mpi(&H, &P1->Z, &P1->Z);
    ed448_mod(&H, &H, p);
    mbedtls_mpi_add_mpi(&T1, &H, &H);
    mbedtls_mpi_sub_mpi(&J, &E, &T1);
    ed448_mod(&J, &J, p);

    mbedtls_mpi_sub_mpi(&T1, &B, &E);
    ed448_mod(&T1, &T1, p);
    mbedtls_mpi_mul_mpi(&R->X, &T1, &J);
    ed448_mod(&R->X, &R->X, p);

    mbedtls_mpi_sub_mpi(&T1, &C, &D);
    ed448_mod(&T1, &T1, p);
    mbedtls_mpi_mul_mpi(&R->Y, &E, &T1);
    ed448_mod(&R->Y, &R->Y, p);

    mbedtls_mpi_mul_mpi(&R->Z, &E, &J);
    ed448_mod(&R->Z, &R->Z, p);

    mbedtls_mpi_free(&B);
    mbedtls_mpi_free(&C);
    mbedtls_mpi_free(&D);
    mbedtls_mpi_free(&E);
    mbedtls_mpi_free(&H);
    mbedtls_mpi_free(&J);
    mbedtls_mpi_free(&T1);
}

bool derive_ed448_pub_from_seed(const uint8_t* seed, std::vector<uint8_t>* pub_out) {
    uint8_t h[114];
    ZeroizeGuard h_guard(h, sizeof(h));
    ShakeState st;
    shake_init(&st, 136); // SHAKE256
    shake_update(&st, seed, 57);
    shake_final(&st, h, 114);
    h[0] &= 0xfcu;
    h[55] |= 0x80u;
    h[56] = 0x00u;

    mbedtls_mpi p, d, zinv, x, y;
    mbedtls_mpi_init(&p);
    mbedtls_mpi_init(&d);
    mbedtls_mpi_init(&zinv);
    mbedtls_mpi_init(&x);
    mbedtls_mpi_init(&y);
    Ed448Point B, Q, T, A;
    const char* kP = "fffffffffffffffffffffffffffffffffffffffffffffffffffffffe"
                     "ffffffffffffffffffffffffffffffffffffffffffffffffffffffff";
    const char* kBx = "4f1970c66bed0ded221d15a622bf36da9e146570470f1767ea6de324"
                      "a3d3a46412ae1af72ab66511433b80e18b00938e2626a82bc70cc05e";
    const char* kBy = "693f46716eb6bc248876203756c9c7624bea73736ca3984087789c1e"
                      "05a0c2d73ad3ff1ce67c39c4fdbd132c4ed7c8ad9808795bf230fa14";
    bool ok = (mbedtls_mpi_read_string(&p, 16, kP) == 0) &&
              (mbedtls_mpi_sub_int(&d, &p, 39081) == 0) &&
              (mbedtls_mpi_read_string(&B.X, 16, kBx) == 0) &&
              (mbedtls_mpi_read_string(&B.Y, 16, kBy) == 0) && (mbedtls_mpi_lset(&B.Z, 1) == 0) &&
              (mbedtls_mpi_lset(&Q.X, 0) == 0) && (mbedtls_mpi_lset(&Q.Y, 1) == 0) &&
              (mbedtls_mpi_lset(&Q.Z, 1) == 0);
    if (ok) {
        for (int bit = 447; bit >= 0; --bit) {
            ed448_double(&T, &Q, &p);
            mbedtls_mpi_copy(&Q.X, &T.X);
            mbedtls_mpi_copy(&Q.Y, &T.Y);
            mbedtls_mpi_copy(&Q.Z, &T.Z);
            // PR32-P2-5: constant-time add-and-select (no secret-dependent branch).
            ed448_add(&A, &Q, &B, &p, &d);
            const unsigned char bit_val =
                static_cast<unsigned char>((h[bit / 8] >> (bit % 8)) & 1u);
            mbedtls_mpi_safe_cond_assign(&Q.X, &A.X, bit_val);
            mbedtls_mpi_safe_cond_assign(&Q.Y, &A.Y, bit_val);
            mbedtls_mpi_safe_cond_assign(&Q.Z, &A.Z, bit_val);
        }
        ok = (mbedtls_mpi_inv_mod(&zinv, &Q.Z, &p) == 0);
        if (ok) {
            mbedtls_mpi_mul_mpi(&x, &Q.X, &zinv);
            ed448_mod(&x, &x, &p);
            mbedtls_mpi_mul_mpi(&y, &Q.Y, &zinv);
            ed448_mod(&y, &y, &p);
            pub_out->assign(57, 0);
            ok = (mbedtls_mpi_write_binary_le(&y, pub_out->data(), 57) == 0);
            if (ok && mbedtls_mpi_get_bit(&x, 0)) {
                (*pub_out)[56] |= 0x80u;
            }
        }
    }
    mbedtls_mpi_free(&p);
    mbedtls_mpi_free(&d);
    mbedtls_mpi_free(&zinv);
    mbedtls_mpi_free(&x);
    mbedtls_mpi_free(&y);
    return ok;
}

bool generate_ed448_keypair(std::vector<uint8_t>* pub_out, std::vector<uint8_t>* priv_out) {
    priv_out->resize(57);
    if (!crypto_os_random_bytes(priv_out->data(), 57))
        return false;
    return derive_ed448_pub_from_seed(priv_out->data(), pub_out);
}

// ---- KeyPair Generation Spec & Worker ----
struct KeygenRequest {
    std::string type;
    uint32_t modulus_length = 2048;
    uint32_t public_exponent = 65537;
    RsaPssKeyParams pss_params;
    std::string named_curve;
    std::string dh_group;
    uint32_t dh_prime_length = 0;
    std::vector<uint8_t> dh_prime;
    uint32_t dh_generator = 2;
};

bool run_keygen(const KeygenRequest& req, std::unique_ptr<NativeKeyObject>* pub_out,
                std::unique_ptr<NativeKeyObject>* priv_out, std::string* err_code,
                std::string* err_msg, const std::atomic<bool>* shutting_down = nullptr) {
    void* rng_ctx = const_cast<std::atomic<bool>*>(shutting_down);
    auto pub = std::unique_ptr<NativeKeyObject>(new (std::nothrow) NativeKeyObject());
    auto priv = std::unique_ptr<NativeKeyObject>(new (std::nothrow) NativeKeyObject());
    if (!pub || !priv) {
        *err_code = "ERR_CRYPTO_OPERATION_FAILED";
        *err_msg = "Out of memory";
        return false;
    }
    pub->kind = KeyKind::kPublic;
    priv->kind = KeyKind::kPrivate;

    if (req.type == "rsa" || req.type == "rsa-pss") {
        const bool is_pss = (req.type == "rsa-pss");
        if (mbedtls_pk_setup(&priv->pk, mbedtls_pk_info_from_type(MBEDTLS_PK_RSA)) != 0 ||
            mbedtls_pk_setup(&pub->pk, mbedtls_pk_info_from_type(MBEDTLS_PK_RSA)) != 0) {
            *err_code = "ERR_CRYPTO_OPERATION_FAILED";
            *err_msg = "Failed to setup RSA context";
            return false;
        }
        priv->pk_init = true;
        pub->pk_init = true;
        priv->family = KeyFamily::kMbedPk;
        pub->family = KeyFamily::kMbedPk;
        priv->is_rsa_pss = is_pss;
        pub->is_rsa_pss = is_pss;
        priv->pss_params = req.pss_params;
        pub->pss_params = req.pss_params;

        mbedtls_rsa_context* rsa_priv = mbedtls_pk_rsa(priv->pk);
        bool rsa_ok = false;
        if (req.modulus_length > kMaxAsymmetricModulusBits) {
            *err_code = "ERR_OUT_OF_RANGE";
            *err_msg = "RSA modulusLength exceeds maximum supported ceiling (4096 bits)";
            return false;
        }
        if (req.modulus_length >= MBEDTLS_RSA_GEN_KEY_MIN_BITS) {
            rsa_ok = (mbedtls_rsa_gen_key(rsa_priv, crypto_interruptible_os_rng, rng_ctx,
                                          req.modulus_length,
                                          static_cast<int>(req.public_exponent)) == 0);
        } else if (req.modulus_length >= 256 && (req.modulus_length % 2) == 0 &&
                   req.public_exponent >= 3 && (req.public_exponent & 1u) != 0) {
            // mbedtls_rsa_gen_key enforces a 1024-bit floor; generate smaller test moduli
            // (e.g. 512-bit) via mbedtls_mpi_gen_prime + mbedtls_rsa_import/complete.
            mbedtls_mpi P, Q, N, E, P1, Q1, H, G, D;
            mbedtls_mpi_init(&P);
            mbedtls_mpi_init(&Q);
            mbedtls_mpi_init(&N);
            mbedtls_mpi_init(&E);
            mbedtls_mpi_init(&P1);
            mbedtls_mpi_init(&Q1);
            mbedtls_mpi_init(&H);
            mbedtls_mpi_init(&G);
            mbedtls_mpi_init(&D);
            if (mbedtls_mpi_lset(&E, static_cast<mbedtls_mpi_sint>(req.public_exponent)) == 0) {
                for (int attempt = 0; attempt < 64 && !rsa_ok; ++attempt) {
                    if (mbedtls_mpi_gen_prime(&P, req.modulus_length >> 1, 0,
                                              crypto_interruptible_os_rng, rng_ctx) != 0 ||
                        mbedtls_mpi_gen_prime(&Q, req.modulus_length >> 1, 0,
                                              crypto_interruptible_os_rng, rng_ctx) != 0) {
                        break;
                    }
                    if (mbedtls_mpi_cmp_mpi(&P, &Q) == 0)
                        continue;
                    if (mbedtls_mpi_cmp_mpi(&P, &Q) < 0)
                        mbedtls_mpi_swap(&P, &Q);
                    if (mbedtls_mpi_mul_mpi(&N, &P, &Q) != 0 ||
                        mbedtls_mpi_bitlen(&N) != req.modulus_length) {
                        continue;
                    }
                    if (mbedtls_mpi_sub_int(&P1, &P, 1) != 0 ||
                        mbedtls_mpi_sub_int(&Q1, &Q, 1) != 0 ||
                        mbedtls_mpi_mul_mpi(&H, &P1, &Q1) != 0 ||
                        mbedtls_mpi_gcd(&G, &E, &H) != 0 || mbedtls_mpi_cmp_int(&G, 1) != 0) {
                        continue;
                    }
                    if (mbedtls_mpi_inv_mod(&D, &E, &H) != 0)
                        continue;
                    if (mbedtls_rsa_import(rsa_priv, &N, &P, &Q, &D, &E) == 0 &&
                        mbedtls_rsa_complete(rsa_priv) == 0 &&
                        mbedtls_rsa_check_privkey(rsa_priv) == 0) {
                        rsa_ok = true;
                    }
                }
            }
            mbedtls_mpi_free(&P);
            mbedtls_mpi_free(&Q);
            mbedtls_mpi_free(&N);
            mbedtls_mpi_free(&E);
            mbedtls_mpi_free(&P1);
            mbedtls_mpi_free(&Q1);
            mbedtls_mpi_free(&H);
            mbedtls_mpi_free(&G);
            mbedtls_mpi_free(&D);
        }
        if (!rsa_ok) {
            *err_code = "ERR_CRYPTO_OPERATION_FAILED";
            *err_msg = "RSA key generation failed";
            return false;
        }
        uint8_t pub_der[4096];
        const int n = mbedtls_pk_write_pubkey_der(&priv->pk, pub_der, sizeof(pub_der));
        if (n <= 0) {
            *err_code = "ERR_CRYPTO_OPERATION_FAILED";
            *err_msg = "RSA public key derivation failed";
            return false;
        }
        mbedtls_pk_free(&pub->pk);
        mbedtls_pk_init(&pub->pk);
        if (mbedtls_pk_parse_public_key(&pub->pk, pub_der + sizeof(pub_der) - n,
                                        static_cast<size_t>(n)) != 0) {
            *err_code = "ERR_CRYPTO_OPERATION_FAILED";
            *err_msg = "RSA public key parse failed";
            return false;
        }
        pub->pk_init = true;
        *pub_out = std::move(pub);
        *priv_out = std::move(priv);
        return true;
    }

    if (req.type == "ec") {
        EcCurveSpec spec{};
        if (!lookup_ec_curve(req.named_curve, &spec)) {
            *err_code = "ERR_CRYPTO_INVALID_CURVE";
            *err_msg = "Invalid EC curve name";
            return false;
        }
        if (mbedtls_pk_setup(&priv->pk, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) != 0) {
            *err_code = "ERR_CRYPTO_OPERATION_FAILED";
            *err_msg = "Failed to setup EC context";
            return false;
        }
        priv->pk_init = true;
        priv->family = KeyFamily::kMbedPk;
        mbedtls_ecp_keypair* ec = mbedtls_pk_ec(priv->pk);
        if (mbedtls_ecp_gen_key(spec.grp_id, ec, crypto_mbedtls_os_rng, nullptr) != 0) {
            *err_code = "ERR_CRYPTO_OPERATION_FAILED";
            *err_msg = "EC key generation failed";
            return false;
        }
        uint8_t pub_der[512];
        const int n = mbedtls_pk_write_pubkey_der(&priv->pk, pub_der, sizeof(pub_der));
        if (n <= 0 || mbedtls_pk_parse_public_key(&pub->pk, pub_der + sizeof(pub_der) - n,
                                                  static_cast<size_t>(n)) != 0) {
            *err_code = "ERR_CRYPTO_OPERATION_FAILED";
            *err_msg = "EC public key derivation failed";
            return false;
        }
        pub->pk_init = true;
        pub->family = KeyFamily::kMbedPk;
        *pub_out = std::move(pub);
        *priv_out = std::move(priv);
        return true;
    }

    if (req.type == "ed25519") {
        uint8_t seed[32];
        ZeroizeGuard sg(seed, sizeof(seed));
        if (!crypto_os_random_bytes(seed, sizeof(seed))) {
            *err_code = "ERR_CRYPTO_OPERATION_FAILED";
            *err_msg = "CSPRNG failed";
            return false;
        }
        priv->family = KeyFamily::kEd25519;
        pub->family = KeyFamily::kEd25519;
        crypto_sign_ed25519_seed_keypair(priv->ed_pk, priv->ed_sk, seed);
        priv->ed_has_sk = true;
        std::memcpy(pub->ed_pk, priv->ed_pk, 32);
        pub->ed_has_sk = false;
        *pub_out = std::move(pub);
        *priv_out = std::move(priv);
        return true;
    }

    if (req.type == "ed448") {
        std::vector<uint8_t> pub_bytes, priv_bytes;
        if (!generate_ed448_keypair(&pub_bytes, &priv_bytes)) {
            *err_code = "ERR_CRYPTO_OPERATION_FAILED";
            *err_msg = "Ed448 key generation failed";
            return false;
        }
        priv->family = KeyFamily::kEd448;
        pub->family = KeyFamily::kEd448;
        pub->okp_pub = pub_bytes;
        priv->okp_pub = std::move(pub_bytes);
        priv->okp_priv = std::move(priv_bytes);
        *pub_out = std::move(pub);
        *priv_out = std::move(priv);
        return true;
    }

    if (req.type == "x25519" || req.type == "x448") {
        const bool is_25519 = (req.type == "x25519");
        const mbedtls_ecp_group_id gid =
            is_25519 ? MBEDTLS_ECP_DP_CURVE25519 : MBEDTLS_ECP_DP_CURVE448;
        const size_t klen = is_25519 ? 32u : 56u;
        mbedtls_ecp_keypair kp;
        mbedtls_ecp_keypair_init(&kp);
        const int rc = mbedtls_ecp_gen_key(gid, &kp, crypto_mbedtls_os_rng, nullptr);
        std::vector<uint8_t> pub_bytes(klen, 0);
        std::vector<uint8_t> priv_bytes(klen, 0);
        const bool ok =
            (rc == 0) &&
            (mbedtls_mpi_write_binary_le(&kp.MBEDTLS_PRIVATE(Q).MBEDTLS_PRIVATE(X),
                                         pub_bytes.data(), klen) == 0) &&
            (mbedtls_mpi_write_binary_le(&kp.MBEDTLS_PRIVATE(d), priv_bytes.data(), klen) == 0);
        mbedtls_ecp_keypair_free(&kp);
        if (!ok) {
            mbedtls_platform_zeroize(priv_bytes.data(), priv_bytes.size());
            *err_code = "ERR_CRYPTO_OPERATION_FAILED";
            *err_msg = "Montgomery key generation failed";
            return false;
        }
        const KeyFamily fam = is_25519 ? KeyFamily::kX25519 : KeyFamily::kX448;
        priv->family = fam;
        pub->family = fam;
        pub->okp_pub = pub_bytes;
        priv->okp_pub = std::move(pub_bytes);
        priv->okp_priv = std::move(priv_bytes);
        *pub_out = std::move(pub);
        *priv_out = std::move(priv);
        return true;
    }

    if (req.type == "dh") {
        priv->family = KeyFamily::kDh;
        pub->family = KeyFamily::kDh;
        bool ok = false;
        if (!req.dh_group.empty()) {
            const ModpGroupDef* def = find_modp_group(req.dh_group);
            if (!def) {
                *err_code = "ERR_CRYPTO_UNKNOWN_DH_GROUP";
                *err_msg = "Unknown Diffie-Hellman group";
                return false;
            }
            ok =
                (mbedtls_mpi_read_string(&priv->dh_p, 16, def->prime_hex) == 0) &&
                (mbedtls_mpi_lset(&priv->dh_g, static_cast<mbedtls_mpi_sint>(def->generator)) == 0);
        } else if (!req.dh_prime.empty()) {
            ok = (mbedtls_mpi_read_binary(&priv->dh_p, req.dh_prime.data(), req.dh_prime.size()) ==
                  0) &&
                 (mbedtls_mpi_lset(&priv->dh_g, static_cast<mbedtls_mpi_sint>(req.dh_generator)) ==
                  0);
        } else if (req.dh_prime_length >= 8 && req.dh_prime_length <= kMaxAsymmetricModulusBits) {
            ok = (mbedtls_mpi_gen_prime(&priv->dh_p, req.dh_prime_length, 0,
                                        crypto_interruptible_os_rng, rng_ctx) == 0) &&
                 (mbedtls_mpi_lset(&priv->dh_g, static_cast<mbedtls_mpi_sint>(req.dh_generator)) ==
                  0);
        }
        if (!ok || !dh_generate_keypair_mpi(&priv->dh_p, &priv->dh_g, &priv->dh_x, &priv->dh_y)) {
            *err_code = "ERR_CRYPTO_OPERATION_FAILED";
            *err_msg = "DH key generation failed";
            return false;
        }
        mbedtls_mpi_copy(&pub->dh_p, &priv->dh_p);
        mbedtls_mpi_copy(&pub->dh_g, &priv->dh_g);
        mbedtls_mpi_copy(&pub->dh_y, &priv->dh_y);
        priv->dh_init = true;
        pub->dh_init = true;
        *pub_out = std::move(pub);
        *priv_out = std::move(priv);
        return true;
    }

    *err_code = "ERR_INVALID_ARG_VALUE";
    *err_msg = "Unsupported key type";
    return false;
}

bool parse_keygen_spec(JSContext* ctx, JSValueConst type_val, JSValueConst opts_val,
                       KeygenRequest* out) {
    const char* raw_type = JS_ToCString(ctx, type_val);
    if (!raw_type)
        return false;
    out->type = raw_type;
    JS_FreeCString(ctx, raw_type);
    if (!JS_IsObject(opts_val))
        return true;

    auto read_str = [&](const char* key, std::string* dst) {
        JSValue v = JS_GetPropertyStr(ctx, opts_val, key);
        if (JS_IsString(v)) {
            const char* s = JS_ToCString(ctx, v);
            if (s) {
                *dst = s;
                JS_FreeCString(ctx, s);
            }
        }
        JS_FreeValue(ctx, v);
    };
    auto read_u32 = [&](const char* key, uint32_t* dst) {
        JSValue v = JS_GetPropertyStr(ctx, opts_val, key);
        if (JS_IsNumber(v)) {
            uint32_t n = 0;
            if (JS_ToUint32(ctx, &n, v) == 0)
                *dst = n;
        }
        JS_FreeValue(ctx, v);
    };
    auto read_i32 = [&](const char* key, int32_t* dst) {
        JSValue v = JS_GetPropertyStr(ctx, opts_val, key);
        if (JS_IsNumber(v)) {
            int32_t n = 0;
            if (JS_ToInt32(ctx, &n, v) == 0)
                *dst = n;
        }
        JS_FreeValue(ctx, v);
    };
    read_u32("modulusLength", &out->modulus_length);
    read_u32("publicExponent", &out->public_exponent);
    read_str("namedCurve", &out->named_curve);
    read_str("group", &out->dh_group);
    read_u32("primeLength", &out->dh_prime_length);
    read_u32("generator", &out->dh_generator);
    JSValue prime_v = JS_GetPropertyStr(ctx, opts_val, "prime");
    if (!JS_IsUndefined(prime_v) && !JS_IsNull(prime_v)) {
        const uint8_t* pb = nullptr;
        size_t plen = 0;
        if (crypto_read_bytes_view(ctx, prime_v, &pb, &plen) && pb && plen > 0) {
            out->dh_prime.assign(pb, pb + plen);
        }
    }
    JS_FreeValue(ctx, prime_v);

    JSValue has_pss = JS_GetPropertyStr(ctx, opts_val, "_hasPssParams");
    if (JS_ToBool(ctx, has_pss) > 0) {
        out->pss_params.has_params = true;
        read_str("hashAlgorithm", &out->pss_params.hash_algo);
        read_str("mgf1HashAlgorithm", &out->pss_params.mgf1_algo);
        read_i32("saltLength", &out->pss_params.salt_len);
    }
    JS_FreeValue(ctx, has_pss);
    if ((out->type == "rsa" || out->type == "rsa-pss") &&
        out->modulus_length > kMaxAsymmetricModulusBits) {
        (void)crypto_throw_coded(ctx, "ERR_OUT_OF_RANGE",
                                 "RSA modulusLength exceeds maximum supported ceiling (4096 bits)",
                                 true);
        return false;
    }
    if (out->type == "dh") {
        if (out->dh_prime_length > kMaxAsymmetricModulusBits ||
            out->dh_prime.size() > kMaxAsymmetricModulusBits / 8u) {
            (void)crypto_throw_coded(ctx, "ERR_OUT_OF_RANGE",
                                     "DH prime exceeds maximum supported ceiling (4096 bits)",
                                     true);
            return false;
        }
    }
    return true;
}

JSValue js_generate_keypair_sync(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "type and options required");
    KeygenRequest req;
    if (!parse_keygen_spec(ctx, argv[0], argv[1], &req))
        return JS_EXCEPTION;
    std::unique_ptr<NativeKeyObject> pub, priv;
    std::string err_code, err_msg;
    if (!run_keygen(req, &pub, &priv, &err_code, &err_msg)) {
        return crypto_throw_error_coded(ctx, err_code.c_str(), err_msg.c_str());
    }
    workerlet::qjs::JsValueGuard arr(ctx, JS_NewArray(ctx));
    if (arr.is_exception())
        return JS_EXCEPTION;
    workerlet::qjs::JsValueGuard pub_val(ctx, crypto_wrap_key_object(ctx, std::move(pub)));
    if (pub_val.is_exception()) {
        return JS_EXCEPTION;
    }
    workerlet::qjs::JsValueGuard priv_val(ctx, crypto_wrap_key_object(ctx, std::move(priv)));
    if (priv_val.is_exception()) {
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueUint32(ctx, arr.get(), 0, pub_val.release(), JS_PROP_C_W_E) < 0 ||
        JS_DefinePropertyValueUint32(ctx, arr.get(), 1, priv_val.release(), JS_PROP_C_W_E) < 0) {
        return JS_EXCEPTION;
    }
    return arr.release();
}

} // namespace

struct AsyncKeygenWork {
    uv_work_t req{};
    JSContext* ctx = nullptr;
    uv_loop_t* loop = nullptr;
    std::shared_ptr<NodeCryptoQuotaState> quota;
    uint64_t reserved_bytes = 4096ULL;
    JSValue callback = JS_UNDEFINED;
    JSValue als_snapshot = JS_UNDEFINED;
    void* ctx_data = nullptr;
    KeygenRequest spec;
    std::unique_ptr<NativeKeyObject> pub;
    std::unique_ptr<NativeKeyObject> priv;
    std::atomic<bool> cancelled{false};
    bool ok = false;
    std::string err_code;
    std::string err_msg;
};

namespace {

static JSClassID g_asym_bridge_class_id = 0;

void asym_bridge_finalizer(JSRuntime*, JSValue val) {
    auto* b = static_cast<CryptoBridgeContext*>(JS_GetOpaque(val, g_asym_bridge_class_id));
    delete b;
}

void unregister_keygen_job(NodeCryptoQuotaState* quota, AsyncKeygenWork* job) {
    if (!quota)
        return;
    auto& jobs = quota->active_keygen_jobs;
    for (size_t i = 0; i < jobs.size(); ++i) {
        if (jobs[i] == job) {
            jobs[i] = jobs.back();
            jobs.pop_back();
            break;
        }
    }
}

void async_keygen_work_cb(uv_work_t* req) {
    auto* job = static_cast<AsyncKeygenWork*>(req->data);
    if (job->cancelled.load(std::memory_order_acquire) ||
        (job->quota && job->quota->shutting_down.load(std::memory_order_acquire))) {
        job->ok = false;
        job->err_code = "ERR_CRYPTO_OPERATION_FAILED";
        job->err_msg = "Key generation cancelled";
        return;
    }
    job->ok = run_keygen(job->spec, &job->pub, &job->priv, &job->err_code, &job->err_msg,
                         &job->cancelled);
}

void async_keygen_after_cb(uv_work_t* req, int status);

void pump_pending_keygen_queue(NodeCryptoQuotaState* quota, uv_loop_t* loop) {
    if (!quota || !loop || quota->shutting_down.load(std::memory_order_acquire))
        return;
    while (!quota->pending_keygen_queue.empty()) {
        AsyncKeygenWork* next = quota->pending_keygen_queue.front();
        if (!crypto_try_acquire_kdf_quota(quota, next->reserved_bytes))
            break;
        quota->pending_keygen_queue.pop_front();
        quota->active_keygen_jobs.push_back(next);
        if (uv_queue_work(loop, &next->req, async_keygen_work_cb, async_keygen_after_cb) != 0) {
            unregister_keygen_job(quota, next);
            crypto_release_kdf_quota(quota, next->reserved_bytes);
            if (next->ctx && !quota->shutting_down.load(std::memory_order_acquire)) {
                JSValue err = crypto_make_coded_error(next->ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                                      "Failed to queue key generation work");
                JSValue argv[3] = {err, JS_UNDEFINED, JS_UNDEFINED};
                tjs_call_timer_handler_ctx(next->ctx, next->ctx_data, next->callback, 3, argv);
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

void async_keygen_after_cb(uv_work_t* req, int status) {
    auto* job = static_cast<AsyncKeygenWork*>(req->data);
    NodeCryptoQuotaState* quota_raw = job->quota.get();
    uv_loop_t* loop = job->loop;
    unregister_keygen_job(quota_raw, job);
    crypto_release_kdf_quota(quota_raw, job->reserved_bytes);
    pump_pending_keygen_queue(quota_raw, loop);
    crypto_pump_pending_queue(quota_raw, loop);
    JSContext* ctx = job->ctx;
    if (quota_raw && !quota_raw->shutting_down.load(std::memory_order_acquire) && ctx) {
        JSValue prev_als = JS_SwapAsyncLocalSnapshot(ctx, job->als_snapshot);
        job->als_snapshot = JS_UNDEFINED;
        JSValue argv[3] = {JS_NULL, JS_UNDEFINED, JS_UNDEFINED};
        if (status != 0 || !job->ok) {
            argv[0] = crypto_make_coded_error(
                ctx, job->err_code.empty() ? "ERR_CRYPTO_OPERATION_FAILED" : job->err_code.c_str(),
                job->err_msg.empty() ? "Key generation failed" : job->err_msg.c_str());
        } else {
            argv[1] = crypto_wrap_key_object(ctx, std::move(job->pub));
            argv[2] = JS_IsException(argv[1]) ? JS_EXCEPTION
                                              : crypto_wrap_key_object(ctx, std::move(job->priv));
            if (JS_IsException(argv[1]) || JS_IsException(argv[2])) {
                JS_FreeValue(ctx, JS_GetException(ctx));
                if (!JS_IsException(argv[1]))
                    JS_FreeValue(ctx, argv[1]);
                if (!JS_IsException(argv[2]))
                    JS_FreeValue(ctx, argv[2]);
                argv[0] = crypto_make_coded_error(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                                  "Out of memory wrapping key pair");
                argv[1] = JS_UNDEFINED;
                argv[2] = JS_UNDEFINED;
            }
        }
        tjs_call_timer_handler_ctx(ctx, job->ctx_data, job->callback, 3, argv);
        JS_FreeValue(ctx, argv[0]);
        JS_FreeValue(ctx, argv[1]);
        JS_FreeValue(ctx, argv[2]);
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

JSValue js_generate_keypair_async_impl(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv,
                                       int, JSValue* func_data) {
    if (tjs_top_level_timer_denied(ctx)) {
        return JS_ThrowTypeError(
            ctx,
            "WORKERLET_TOP_LEVEL_IO_DENIED: Async crypto operations are not allowed during top-level module evaluation");
    }
    auto* b = static_cast<CryptoBridgeContext*>(JS_GetOpaque(func_data[0], g_asym_bridge_class_id));
    if (!b || !b->loop || !b->quota || b->quota->shutting_down.load(std::memory_order_acquire) ||
        argc < 3 || !JS_IsFunction(ctx, argv[2])) {
        return JS_ThrowTypeError(ctx, "invalid generateKeyPair arguments");
    }
    KeygenRequest req;
    if (!parse_keygen_spec(ctx, argv[0], argv[1], &req))
        return JS_EXCEPTION;
    auto* job = new (std::nothrow) AsyncKeygenWork();
    if (!job)
        return JS_ThrowOutOfMemory(ctx);
    job->ctx = ctx;
    job->loop = b->loop;
    job->quota = b->quota;
    job->spec = std::move(req);
    job->callback = JS_DupValue(ctx, argv[2]);
    job->als_snapshot = JS_GetAsyncLocalSnapshot(ctx);
    if (tjs_capture_ctx(ctx, &job->ctx_data) < 0) {
        JS_FreeValue(ctx, job->als_snapshot);
        JS_FreeValue(ctx, job->callback);
        delete job;
        return JS_EXCEPTION;
    }
    job->req.data = job;
    NodeCryptoQuotaState* q = b->quota.get();
    if (crypto_try_acquire_kdf_quota(q, job->reserved_bytes)) {
        q->active_keygen_jobs.push_back(job);
        if (uv_queue_work(b->loop, &job->req, async_keygen_work_cb, async_keygen_after_cb) != 0) {
            unregister_keygen_job(q, job);
            crypto_release_kdf_quota(q, job->reserved_bytes);
            tjs_release_ctx(ctx, job->ctx_data);
            JS_FreeValue(ctx, job->als_snapshot);
            JS_FreeValue(ctx, job->callback);
            delete job;
            return crypto_throw_error_coded(ctx, "ERR_CRYPTO_OPERATION_FAILED",
                                            "Failed to queue key generation work");
        }
        return JS_UNDEFINED;
    }
    if (q->pending_keygen_queue.size() < NodeCryptoQuotaState::kMaxQueuedKdfJobs) {
        q->pending_keygen_queue.push_back(job);
        return JS_UNDEFINED;
    }
    tjs_release_ctx(ctx, job->ctx_data);
    JS_FreeValue(ctx, job->als_snapshot);
    JS_FreeValue(ctx, job->callback);
    delete job;
    return crypto_throw_error_coded(
        ctx, "ERR_CRYPTO_OPERATION_FAILED",
        "Concurrent crypto quota exceeded (max 4 active / 32 queued / 64 MiB)");
}

} // namespace

void cancel_node_crypto_keygen_context(JSContext* ctx,
                                       const std::shared_ptr<NodeCryptoQuotaState>& quota,
                                       bool (*matches)(void* ctx_data, void* opaque),
                                       void* opaque) {
    if (!quota || !matches)
        return;
    for (auto it = quota->pending_keygen_queue.begin(); it != quota->pending_keygen_queue.end();) {
        AsyncKeygenWork* job = *it;
        if (job && job->ctx_data && matches(job->ctx_data, opaque)) {
            it = quota->pending_keygen_queue.erase(it);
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
    for (size_t i = 0; i < quota->active_keygen_jobs.size(); ++i) {
        AsyncKeygenWork* job = quota->active_keygen_jobs[i];
        if (job && job->ctx_data && matches(job->ctx_data, opaque)) {
            job->cancelled.store(true, std::memory_order_release);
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

void shutdown_node_crypto_keygen(JSContext* ctx,
                                 const std::shared_ptr<NodeCryptoQuotaState>& quota) {
    if (!quota)
        return;
    while (!quota->pending_keygen_queue.empty()) {
        AsyncKeygenWork* job = quota->pending_keygen_queue.front();
        quota->pending_keygen_queue.pop_front();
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
    for (size_t i = 0; i < quota->active_keygen_jobs.size(); ++i) {
        AsyncKeygenWork* job = quota->active_keygen_jobs[i];
        job->cancelled.store(true, std::memory_order_release);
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

bool crypto_generate_ed448_pub(const uint8_t* seed, std::vector<uint8_t>* pub_out) {
    return derive_ed448_pub_from_seed(seed, pub_out);
}

bool install_node_crypto_asymmetric_natives(JSContext* ctx, uv_loop_t* loop, JSValue native_obj,
                                            const std::shared_ptr<NodeCryptoQuotaState>& quota) {
    JSRuntime* rt = JS_GetRuntime(ctx);
    crypto_ensure_class_registered(rt, &g_dh_class_id, "NodeCryptoDH", dh_finalizer);
    crypto_ensure_class_registered(rt, &g_ecdh_class_id, "NodeCryptoECDH", ecdh_finalizer);
    crypto_ensure_class_registered(rt, &g_asym_bridge_class_id, "NodeCryptoAsymBridge",
                                   asym_bridge_finalizer);

    struct Entry {
        const char* name;
        JSCFunction* fn;
        int argc;
    };
    const Entry entries[] = {
        {"cryptoDhCreateGroup", js_dh_create_group, 1},
        {"cryptoDhCreatePrime", js_dh_create_prime, 2},
        {"cryptoDhCreateLength", js_dh_create_length, 2},
        {"cryptoDhGenerateKeys", js_dh_generate_keys, 1},
        {"cryptoDhComputeSecret", js_dh_compute_secret, 2},
        {"cryptoDhGetPrime", js_dh_get_prime, 1},
        {"cryptoDhGetGenerator", js_dh_get_generator, 1},
        {"cryptoDhGetPublicKey", js_dh_get_public_key, 1},
        {"cryptoDhGetPrivateKey", js_dh_get_private_key, 1},
        {"cryptoDhSetPublicKey", js_dh_set_public_key, 2},
        {"cryptoDhSetPrivateKey", js_dh_set_private_key, 2},
        {"cryptoDhGetVerifyError", js_dh_get_verify_error, 1},
        {"cryptoGetCurves", js_get_curves, 0},
        {"cryptoEcdhConvertKey", js_ecdh_convert_key, 3},
        {"cryptoEcdhCreate", js_ecdh_create, 1},
        {"cryptoEcdhGenerateKeys", js_ecdh_generate_keys, 2},
        {"cryptoEcdhGetPublicKey", js_ecdh_get_public_key, 2},
        {"cryptoEcdhGetPrivateKey", js_ecdh_get_private_key, 1},
        {"cryptoEcdhSetPrivateKey", js_ecdh_set_private_key, 2},
        {"cryptoEcdhSetPublicKey", js_ecdh_set_public_key, 2},
        {"cryptoEcdhComputeSecret", js_ecdh_compute_secret, 2},
        {"cryptoGenerateKeyPairSync", js_generate_keypair_sync, 2},
    };
    for (const auto& e : entries) {
        if (JS_DefinePropertyValueStr(ctx, native_obj, e.name,
                                      JS_NewCFunction(ctx, e.fn, e.name, e.argc), 0) < 0) {
            return false;
        }
    }

    auto* asym_bridge = new (std::nothrow) CryptoBridgeContext();
    if (!asym_bridge)
        return false;
    asym_bridge->ctx = ctx;
    asym_bridge->loop = loop;
    asym_bridge->quota = quota;
    JSValue holder = JS_NewObjectClass(ctx, g_asym_bridge_class_id);
    if (JS_IsException(holder)) {
        delete asym_bridge;
        return false;
    }
    JS_SetOpaque(holder, asym_bridge);
    JSValue fn = JS_NewCFunctionData(ctx, js_generate_keypair_async_impl, 3, 0, 1, &holder);
    JS_FreeValue(ctx, holder);
    if (JS_DefinePropertyValueStr(ctx, native_obj, "cryptoGenerateKeyPairAsync", fn, 0) < 0) {
        return false;
    }
    return true;
}

} // namespace worker
} // namespace workerlet
