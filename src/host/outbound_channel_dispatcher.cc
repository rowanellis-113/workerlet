#include "host/outbound_channel_dispatcher.h"

#include "host/async_resolver.h"
#include "host/channel_ledger.h"
#include "host/websocket_session.h"

#include <boost/asio/connect.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509_vfy.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincrypt.h>
#undef X509_NAME
#undef X509_EXTENSIONS
#undef X509_CERT_PAIR
#undef PKCS7_SIGNER_INFO
#undef OCSP_REQUEST
#undef OCSP_RESPONSE
#elif defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string_view>
#include "common/host_thread.h"
#include <utility>
#include <vector>

namespace workerlet::host {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
using tcp = asio::ip::tcp;
using Error = beast::error_code;

namespace {

std::size_t count_store_certs(X509_STORE* store) {
    if (store == nullptr)
        return 0;
#if OPENSSL_VERSION_NUMBER >= 0x30300000L
    STACK_OF(X509_OBJECT)* objs = X509_STORE_get1_objects(store);
    if (objs == nullptr)
        return 0;
    const int n = sk_X509_OBJECT_num(objs);
    sk_X509_OBJECT_pop_free(objs, X509_OBJECT_free);
    return n > 0 ? static_cast<std::size_t>(n) : 0U;
#else
    STACK_OF(X509_OBJECT)* objs = X509_STORE_get0_objects(store);
    if (objs == nullptr)
        return 0;
    const int n = sk_X509_OBJECT_num(objs);
    return n > 0 ? static_cast<std::size_t>(n) : 0U;
#endif
}

bool is_readable_nonempty_regular_file(const char* path) {
    if (path == nullptr || path[0] == '\0')
        return false;
    std::error_code ec;
    const std::filesystem::path fs_path(path);
    const std::filesystem::file_status st = std::filesystem::status(fs_path, ec);
    if (ec || !std::filesystem::is_regular_file(st))
        return false;
    const auto sz = std::filesystem::file_size(fs_path, ec);
    if (ec || sz == 0)
        return false;
    std::ifstream in(fs_path, std::ios::binary);
    return in.good();
}

#if !defined(_WIN32) && !defined(__APPLE__)
bool is_nonempty_directory(const char* path) {
    if (path == nullptr || path[0] == '\0')
        return false;
    std::error_code ec;
    const std::filesystem::path fs_path(path);
    if (!std::filesystem::is_directory(fs_path, ec) || ec)
        return false;
    std::filesystem::directory_iterator it(fs_path, ec);
    return !ec && it != std::filesystem::directory_iterator();
}
#endif

struct Target {
    bool tls = false;
    std::string host, authority, path;
    uint16_t port = 0;
};

bool parse_target(const std::string& url, Target* target, bool fetch = false) {
    *target = Target();
    if (url.size() > 16384 || url.find_first_of(" #") != std::string::npos ||
        std::any_of(url.begin(), url.end(), [](unsigned char c) { return c < 0x20 || c == 0x7f; }))
        return false;
    size_t begin = 0;
    if (url.starts_with(fetch ? "http://" : "ws://")) {
        begin = fetch ? 7 : 5;
        target->port = 80;
    } else if (url.starts_with(fetch ? "https://" : "wss://")) {
        begin = fetch ? 8 : 6;
        target->port = 443;
        target->tls = true;
    } else
        return false;
    auto end = url.find_first_of("/?", begin);
    if (end == std::string::npos)
        end = url.size();
    target->authority = url.substr(begin, end - begin);
    if (target->authority.empty() || target->authority.find('@') != std::string::npos)
        return false;
    std::string port;
    if (target->authority[0] == '[') {
        auto close = target->authority.find(']');
        if (close == std::string::npos)
            return false;
        target->host = target->authority.substr(1, close - 1);
        if (close + 1 < target->authority.size()) {
            if (target->authority[close + 1] != ':')
                return false;
            port = target->authority.substr(close + 2);
            if (port.empty())
                return false;
        }
    } else {
        auto colon = target->authority.find(':');
        target->host = target->authority.substr(0, colon);
        if (colon != std::string::npos) {
            port = target->authority.substr(colon + 1);
            if (port.empty())
                return false;
        }
    }
    if (target->host.empty())
        return false;
    if (!port.empty()) {
        unsigned value = 0;
        for (unsigned char c : port) {
            if (!std::isdigit(c))
                return false;
            value = value * 10 + c - '0';
            if (value > 65535)
                return false;
        }
        if (!value)
            return false;
        target->port = static_cast<uint16_t>(value);
    }
    target->path = end == url.size() ? "/"
                   : url[end] == '?' ? "/" + url.substr(end)
                                     : url.substr(end);
    return true;
}

bool has_token(beast::string_view input, const char* expected) {
    std::string text(input);
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return char(std::tolower(c)); });
    size_t begin = 0;
    while (begin < text.size()) {
        auto end = text.find(',', begin);
        if (end == std::string::npos)
            end = text.size();
        auto token = text.substr(begin, end - begin);
        auto first = token.find_first_not_of(" \t");
        auto last = token.find_last_not_of(" \t");
        if (first != std::string::npos && token.substr(first, last - first + 1) == expected)
            return true;
        begin = end + 1;
    }
    return false;
}

// Slots are reserved before DNS/socket creation and retained through
// provisional ACCEPT. The dial slot returns on result; the channel slot
// follows the network session, including cancellation before result ACK.
struct Slots {
    std::shared_ptr<ServiceChannelBudget> budget;
    explicit Slots(std::shared_ptr<ServiceChannelBudget> value) : budget(std::move(value)) {}
    bool dial = false, channel = false, active = false;
    ~Slots() {
        release_dial();
        if (active)
            budget->deactivate_channel();
        if (channel)
            budget->release_channel();
    }
    bool reserve() {
        dial = budget->try_reserve_dial();
        if (!dial)
            return false;
        channel = budget->try_reserve_channel();
        if (!channel)
            release_dial();
        return channel;
    }
    void release_dial() {
        if (dial) {
            budget->release_dial();
            dial = false;
        }
    }
};

} // namespace

TlsTrustStoreResult configure_tls_trust_store(SSL_CTX* ctx) {
    TlsTrustStoreResult result;
    if (ctx == nullptr)
        return result;
    X509_STORE* store = SSL_CTX_get_cert_store(ctx);
    if (store == nullptr)
        return result;

    const char* file_env_name = X509_get_default_cert_file_env();
    const char* dir_env_name = X509_get_default_cert_dir_env();
    const char* env_file = file_env_name != nullptr ? std::getenv(file_env_name) : nullptr;
    const char* env_dir = dir_env_name != nullptr ? std::getenv(dir_env_name) : nullptr;
    const bool has_env_file = env_file != nullptr && env_file[0] != '\0';
    const bool has_env_dir = env_dir != nullptr && env_dir[0] != '\0';

    if (has_env_file || has_env_dir) {
        result.used_env_override = true;
        if (has_env_file && !is_readable_nonempty_regular_file(env_file)) {
            ERR_clear_error();
            return result;
        }
        if (has_env_dir) {
            std::error_code ec;
            if (!std::filesystem::is_directory(std::filesystem::path(env_dir), ec) || ec) {
                ERR_clear_error();
                return result;
            }
        }
        if (SSL_CTX_load_verify_locations(ctx, has_env_file ? env_file : nullptr,
                                          has_env_dir ? env_dir : nullptr) != 1) {
            ERR_clear_error();
            return result;
        }
        ERR_clear_error();
        result.certs_loaded = count_store_certs(store);
        if (has_env_file && result.certs_loaded == 0)
            return result;
        result.ok = true;
        return result;
    }

#if defined(_WIN32)
    const char* default_file = X509_get_default_cert_file();
    if (is_readable_nonempty_regular_file(default_file)) {
        (void)SSL_CTX_load_verify_locations(ctx, default_file, nullptr);
        ERR_clear_error();
    }
    HCERTSTORE sys_store = CertOpenSystemStoreW(0, L"ROOT");
    if (sys_store != nullptr) {
#ifdef CERT_DISALLOWED_FILETIME_PROP_ID
        constexpr DWORD kDisallowedPropId = CERT_DISALLOWED_FILETIME_PROP_ID;
#else
        constexpr DWORD kDisallowedPropId = 104;
#endif
#ifdef szOID_PKIX_KP_SERVER_AUTH
        constexpr const char* kServerAuthOid = szOID_PKIX_KP_SERVER_AUTH;
#else
        constexpr const char* kServerAuthOid = "1.3.6.1.5.5.7.3.1";
#endif
#ifdef szOID_ANY_ENHANCED_KEY_USAGE
        constexpr const char* kAnyEkuOid = szOID_ANY_ENHANCED_KEY_USAGE;
#else
        constexpr const char* kAnyEkuOid = "2.5.29.37.0";
#endif
        PCCERT_CONTEXT cert_ctx = nullptr;
        while ((cert_ctx = CertEnumCertificatesInStore(sys_store, cert_ctx)) != nullptr) {
            if ((cert_ctx->dwCertEncodingType & X509_ASN_ENCODING) == 0 ||
                cert_ctx->pbCertEncoded == nullptr || cert_ctx->cbCertEncoded == 0 ||
                cert_ctx->pCertInfo == nullptr) {
                continue;
            }
            DWORD disallowed_cb = 0;
            if (CertGetCertificateContextProperty(cert_ctx, kDisallowedPropId, nullptr,
                                                  &disallowed_cb)) {
                continue;
            }
            if (CertVerifyTimeValidity(nullptr, cert_ctx->pCertInfo) > 0) {
                continue;
            }
            DWORD eku_bytes = 0;
            SetLastError(ERROR_SUCCESS);
            if (CertGetEnhancedKeyUsage(cert_ctx, CERT_FIND_PROP_ONLY_ENHKEY_USAGE_FLAG, nullptr,
                                        &eku_bytes)) {
                if (eku_bytes < sizeof(CERT_ENHKEY_USAGE)) {
                    continue;
                }
                std::vector<unsigned char> eku_buf(eku_bytes);
                auto* usage = reinterpret_cast<CERT_ENHKEY_USAGE*>(eku_buf.data());
                SetLastError(ERROR_SUCCESS);
                if (!CertGetEnhancedKeyUsage(cert_ctx, CERT_FIND_PROP_ONLY_ENHKEY_USAGE_FLAG, usage,
                                             &eku_bytes)) {
                    if (GetLastError() != static_cast<DWORD>(CRYPT_E_NOT_FOUND)) {
                        continue;
                    }
                } else if (usage->cUsageIdentifier == 0) {
                    if (GetLastError() != static_cast<DWORD>(CRYPT_E_NOT_FOUND)) {
                        continue;
                    }
                } else {
                    bool allows_server_auth = false;
                    if (usage->rgpszUsageIdentifier != nullptr) {
                        for (DWORD i = 0; i < usage->cUsageIdentifier; ++i) {
                            const char* oid = usage->rgpszUsageIdentifier[i];
                            if (oid != nullptr && (std::strcmp(oid, kServerAuthOid) == 0 ||
                                                   std::strcmp(oid, kAnyEkuOid) == 0)) {
                                allows_server_auth = true;
                                break;
                            }
                        }
                    }
                    if (!allows_server_auth) {
                        continue;
                    }
                }
            } else if (GetLastError() != static_cast<DWORD>(CRYPT_E_NOT_FOUND)) {
                continue;
            }
            const unsigned char* der = cert_ctx->pbCertEncoded;
            X509* x509 = d2i_X509(nullptr, &der, static_cast<long>(cert_ctx->cbCertEncoded));
            if (x509 != nullptr) {
                (void)X509_STORE_add_cert(store, x509);
                ERR_clear_error();
                X509_free(x509);
            } else {
                ERR_clear_error();
            }
        }
        (void)CertCloseStore(sys_store, 0);
    }
    result.certs_loaded = count_store_certs(store);
    result.ok = result.certs_loaded > 0;
    ERR_clear_error();
    return result;
#elif defined(__APPLE__)
    using Sha256Fingerprint = std::array<unsigned char, 32>;
    const auto x509_sha256 = [](X509* cert, Sha256Fingerprint* out) -> bool {
        if (cert == nullptr || out == nullptr) {
            return false;
        }
        unsigned int md_len = 0;
        if (X509_digest(cert, EVP_sha256(), out->data(), &md_len) != 1 || md_len != out->size()) {
            ERR_clear_error();
            return false;
        }
        return true;
    };
    enum class AppleSslTrust { kUnspecified, kTrust, kDeny };
    const auto evaluate_darwin_ssl_trust = [](SecCertificateRef cert,
                                              SecTrustSettingsDomain domain) -> AppleSslTrust {
        CFArrayRef trust_settings = nullptr;
        const OSStatus st = SecTrustSettingsCopyTrustSettings(cert, domain, &trust_settings);
        if (st == errSecItemNotFound) {
            return AppleSslTrust::kUnspecified;
        }
        if (st != errSecSuccess || trust_settings == nullptr) {
            if (trust_settings != nullptr) {
                CFRelease(trust_settings);
            }
            return AppleSslTrust::kUnspecified;
        }
        const CFIndex count = CFArrayGetCount(trust_settings);
        if (count == 0) {
            // An empty trust settings array unconditionally means TrustRoot for all policies.
            CFRelease(trust_settings);
            return AppleSslTrust::kTrust;
        }
        AppleSslTrust ssl_specific_decision = AppleSslTrust::kUnspecified;
        AppleSslTrust wildcard_decision = AppleSslTrust::kUnspecified;
        for (CFIndex i = 0; i < count; ++i) {
            const void* entry = CFArrayGetValueAtIndex(trust_settings, i);
            if (entry == nullptr || CFGetTypeID(entry) != CFDictionaryGetTypeID()) {
                continue;
            }
            auto dict = static_cast<CFDictionaryRef>(entry);
            // Do not promote hostname-scoped trust exceptions into global trust roots.
            if (CFDictionaryGetValue(dict, kSecTrustSettingsPolicyString) != nullptr) {
                continue;
            }
            bool is_ssl_specific = false;
            const void* policy_val = CFDictionaryGetValue(dict, kSecTrustSettingsPolicy);
            if (policy_val != nullptr) {
                if (CFGetTypeID(policy_val) != SecPolicyGetTypeID()) {
                    continue;
                }
                auto policy_ref = static_cast<SecPolicyRef>(const_cast<void*>(policy_val));
                CFDictionaryRef props = SecPolicyCopyProperties(policy_ref);
                if (props == nullptr) {
                    continue;
                }
                const void* oid_val = CFDictionaryGetValue(props, kSecPolicyOid);
                const bool matches_ssl = oid_val != nullptr &&
                                         CFGetTypeID(oid_val) == CFStringGetTypeID() &&
                                         CFEqual(oid_val, kSecPolicyAppleSSL);
                CFRelease(props);
                if (!matches_ssl) {
                    continue;
                }
                is_ssl_specific = true;
            }
            SInt32 trust_result = static_cast<SInt32>(kSecTrustSettingsResultTrustRoot);
            const void* res_val = CFDictionaryGetValue(dict, kSecTrustSettingsResult);
            if (res_val != nullptr) {
                if (CFGetTypeID(res_val) != CFNumberGetTypeID() ||
                    !CFNumberGetValue(static_cast<CFNumberRef>(res_val), kCFNumberSInt32Type,
                                      &trust_result)) {
                    continue;
                }
            }
            if (trust_result < 0) {
                continue;
            }
            const std::uint32_t result_code = static_cast<std::uint32_t>(trust_result);
            AppleSslTrust& target_decision =
                is_ssl_specific ? ssl_specific_decision : wildcard_decision;
            if (result_code == static_cast<std::uint32_t>(kSecTrustSettingsResultDeny)) {
                target_decision = AppleSslTrust::kDeny;
            } else if ((result_code ==
                            static_cast<std::uint32_t>(kSecTrustSettingsResultTrustRoot) ||
                        result_code ==
                            static_cast<std::uint32_t>(kSecTrustSettingsResultTrustAsRoot)) &&
                       target_decision != AppleSslTrust::kDeny) {
                target_decision = AppleSslTrust::kTrust;
            }
        }
        CFRelease(trust_settings);
        return ssl_specific_decision != AppleSslTrust::kUnspecified ? ssl_specific_decision
                                                                    : wildcard_decision;
    };

    std::set<Sha256Fingerprint> decided_fingerprints;
    std::set<Sha256Fingerprint> denied_fingerprints;
    std::set<Sha256Fingerprint> added_fingerprints;

    // Strict Apple domain precedence: User > Admin > System. A certificate
    // explicitly decided (Trust or Deny) in a higher-precedence domain is not
    // overridden by a lower-precedence domain.
    const SecTrustSettingsDomain domains[] = {
        kSecTrustSettingsDomainUser,
        kSecTrustSettingsDomainAdmin,
        kSecTrustSettingsDomainSystem,
    };
    for (const SecTrustSettingsDomain domain : domains) {
        CFArrayRef certs = nullptr;
        if (SecTrustSettingsCopyCertificates(domain, &certs) != errSecSuccess || certs == nullptr) {
            if (certs != nullptr) {
                CFRelease(certs);
            }
            continue;
        }
        const CFIndex count = CFArrayGetCount(certs);
        for (CFIndex i = 0; i < count; ++i) {
            const void* item = CFArrayGetValueAtIndex(certs, i);
            if (item == nullptr || CFGetTypeID(item) != SecCertificateGetTypeID()) {
                continue;
            }
            auto cert_ref = static_cast<SecCertificateRef>(const_cast<void*>(item));
            const AppleSslTrust trust = evaluate_darwin_ssl_trust(cert_ref, domain);
            if (trust == AppleSslTrust::kUnspecified) {
                continue;
            }
            CFDataRef der_data = SecCertificateCopyData(cert_ref);
            if (der_data == nullptr) {
                continue;
            }
            const unsigned char* der = CFDataGetBytePtr(der_data);
            const CFIndex der_len = CFDataGetLength(der_data);
            if (der != nullptr && der_len > 0) {
                X509* x509 = d2i_X509(nullptr, &der, static_cast<long>(der_len));
                if (x509 != nullptr) {
                    Sha256Fingerprint fp{};
                    if (x509_sha256(x509, &fp) && decided_fingerprints.insert(fp).second) {
                        if (trust == AppleSslTrust::kDeny) {
                            denied_fingerprints.insert(fp);
                        } else if (added_fingerprints.insert(fp).second) {
                            (void)X509_STORE_add_cert(store, x509);
                            ERR_clear_error();
                        }
                    }
                    X509_free(x509);
                } else {
                    ERR_clear_error();
                }
            }
            CFRelease(der_data);
        }
        CFRelease(certs);
    }

    const char* const bundle_candidates[] = {
        X509_get_default_cert_file(),
        "/etc/ssl/cert.pem",
    };
    std::set<std::string> seen_files;
    bool loaded_pem_bundle = false;
    for (const char* candidate : bundle_candidates) {
        if (candidate == nullptr || candidate[0] == '\0' || !seen_files.insert(candidate).second) {
            continue;
        }
        if (!is_readable_nonempty_regular_file(candidate)) {
            continue;
        }
        BIO* bio = BIO_new_file(candidate, "r");
        if (bio == nullptr) {
            ERR_clear_error();
            continue;
        }
        X509* x509 = nullptr;
        while ((x509 = PEM_read_bio_X509(bio, nullptr, nullptr, nullptr)) != nullptr) {
            Sha256Fingerprint fp{};
            if (x509_sha256(x509, &fp) &&
                denied_fingerprints.find(fp) == denied_fingerprints.end() &&
                added_fingerprints.insert(fp).second) {
                (void)X509_STORE_add_cert(store, x509);
                ERR_clear_error();
                loaded_pem_bundle = true;
            }
            X509_free(x509);
        }
        ERR_clear_error();
        BIO_free(bio);
    }
    if (!loaded_pem_bundle && count_store_certs(store) == 0) {
        CFArrayRef anchors = nullptr;
        if (SecTrustCopyAnchorCertificates(&anchors) == errSecSuccess && anchors != nullptr) {
            const CFIndex count = CFArrayGetCount(anchors);
            for (CFIndex i = 0; i < count; ++i) {
                const void* item = CFArrayGetValueAtIndex(anchors, i);
                if (item == nullptr || CFGetTypeID(item) != SecCertificateGetTypeID()) {
                    continue;
                }
                auto cert_ref = static_cast<SecCertificateRef>(const_cast<void*>(item));
                CFDataRef der_data = SecCertificateCopyData(cert_ref);
                if (der_data == nullptr) {
                    continue;
                }
                const unsigned char* der = CFDataGetBytePtr(der_data);
                const CFIndex der_len = CFDataGetLength(der_data);
                if (der != nullptr && der_len > 0) {
                    X509* x509 = d2i_X509(nullptr, &der, static_cast<long>(der_len));
                    if (x509 != nullptr) {
                        Sha256Fingerprint fp{};
                        if (x509_sha256(x509, &fp) &&
                            denied_fingerprints.find(fp) == denied_fingerprints.end() &&
                            added_fingerprints.insert(fp).second) {
                            (void)X509_STORE_add_cert(store, x509);
                            ERR_clear_error();
                        }
                        X509_free(x509);
                    } else {
                        ERR_clear_error();
                    }
                }
                CFRelease(der_data);
            }
            CFRelease(anchors);
        }
    }
    result.certs_loaded = count_store_certs(store);
    result.ok = result.certs_loaded > 0;
    ERR_clear_error();
    return result;
#else
    const char* const bundle_candidates[] = {
        X509_get_default_cert_file(),       "/etc/ssl/certs/ca-certificates.crt",
        "/etc/pki/tls/certs/ca-bundle.crt", "/etc/ssl/cert.pem",
        "/etc/ssl/ca-bundle.pem",           "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem",
        "/etc/pki/tls/cacert.pem",
    };
    std::set<std::string> seen_files;
    for (const char* candidate : bundle_candidates) {
        if (candidate == nullptr || candidate[0] == '\0' || !seen_files.insert(candidate).second)
            continue;
        if (is_readable_nonempty_regular_file(candidate)) {
            if (SSL_CTX_load_verify_locations(ctx, candidate, nullptr) == 1 &&
                count_store_certs(store) > 0) {
                ERR_clear_error();
                break;
            }
            ERR_clear_error();
        }
    }
    const char* const dir_candidates[] = {
        X509_get_default_cert_dir(),
        "/etc/ssl/certs",
        "/etc/pki/tls/certs",
    };
    std::set<std::string> seen_dirs;
    bool loaded_dir = false;
    for (const char* dir : dir_candidates) {
        if (dir == nullptr || dir[0] == '\0' || !seen_dirs.insert(dir).second)
            continue;
        if (is_nonempty_directory(dir)) {
            if (SSL_CTX_load_verify_locations(ctx, nullptr, dir) == 1) {
                loaded_dir = true;
            }
            ERR_clear_error();
        }
    }
    result.certs_loaded = count_store_certs(store);
    result.ok = (result.certs_loaded > 0) || loaded_dir;
    ERR_clear_error();
    return result;
#endif
}

struct SharedTlsContext::Impl {
    asio::ssl::context tls{asio::ssl::context::tls_client};
    bool ready = false;
};

SharedTlsContext::SharedTlsContext(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
SharedTlsContext::~SharedTlsContext() = default;

std::shared_ptr<SharedTlsContext> SharedTlsContext::create_default() {
    auto impl = std::make_unique<Impl>();
    impl->ready = configure_tls_trust_store(impl->tls.native_handle()).ok &&
                  SSL_CTX_set_min_proto_version(impl->tls.native_handle(), TLS1_2_VERSION) == 1;
    return std::shared_ptr<SharedTlsContext>(new SharedTlsContext(std::move(impl)));
}

std::shared_ptr<SharedTlsContext>
SharedTlsContext::create_with_ca_bundle(const std::string& ca_file, const std::string& ca_dir) {
    auto impl = std::make_unique<Impl>();
    SSL_CTX* ctx = impl->tls.native_handle();
    const bool has_file = !ca_file.empty();
    const bool has_dir = !ca_dir.empty();
    if (ctx != nullptr && (has_file || has_dir)) {
        bool valid_inputs = true;
        if (has_file && !is_readable_nonempty_regular_file(ca_file.c_str())) {
            valid_inputs = false;
        }
        if (valid_inputs && has_dir) {
            std::error_code ec;
            if (!std::filesystem::is_directory(std::filesystem::path(ca_dir), ec) || ec) {
                valid_inputs = false;
            }
        }
        if (valid_inputs &&
            SSL_CTX_load_verify_locations(ctx, has_file ? ca_file.c_str() : nullptr,
                                          has_dir ? ca_dir.c_str() : nullptr) == 1) {
            X509_STORE* store = SSL_CTX_get_cert_store(ctx);
            const std::size_t loaded = count_store_certs(store);
            if ((!has_file || loaded > 0) &&
                SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION) == 1) {
                impl->ready = true;
            }
        }
        ERR_clear_error();
    }
    return std::shared_ptr<SharedTlsContext>(new SharedTlsContext(std::move(impl)));
}

bool SharedTlsContext::ready() const noexcept { return impl_ && impl_->ready; }

SSL_CTX* SharedTlsContext::native_handle() const noexcept {
    return impl_ ? impl_->tls.native_handle() : nullptr;
}

struct OutboundChannelDispatcher::Impl {
    using WorkGuard = asio::executor_work_guard<asio::io_context::executor_type>;

    explicit Impl(OutboundDispatcherOptions opts) : options(std::move(opts)) {}

    OutboundDispatcherOptions options;
    mutable std::mutex mutex;
    bool started = false;
    bool stopped = false;
    bool io_threads_joined = false;
    std::size_t active_thread_count = 0;
    std::unique_ptr<asio::io_context> io;
    std::unique_ptr<WorkGuard> work_guard;
    std::shared_ptr<SharedTlsContext> tls_context;
    std::vector<workerlet::HostThread> threads;
    std::map<std::uint8_t, OutboundKindHandler> kind_handlers;
    std::vector<std::weak_ptr<OutboundChannelEndpoint::State>> endpoints;

    bool ensure_started_locked() {
        if (stopped) {
            return false;
        }
        if (started) {
            return true;
        }
        std::size_t thread_count = options.io_threads;
        if (thread_count == 0) {
            const std::size_t hc = static_cast<std::size_t>(std::thread::hardware_concurrency());
            thread_count = std::clamp<std::size_t>(hc == 0 ? 1U : hc, 1U, 4U);
        }
        io = std::make_unique<asio::io_context>(static_cast<int>(thread_count));
        work_guard = std::make_unique<WorkGuard>(io->get_executor());
        tls_context =
            options.tls_context ? options.tls_context : SharedTlsContext::create_default();
        active_thread_count = thread_count;
        threads.reserve(thread_count);
        for (std::size_t i = 0; i < thread_count; ++i) {
            threads.emplace_back([io_ptr = io.get()] { io_ptr->run(); });
        }
        started = true;
        return true;
    }

    OutboundKindHandler find_kind_handler(std::uint8_t channel_kind) const {
        std::lock_guard<std::mutex> lock(mutex);
        const auto it = kind_handlers.find(channel_kind);
        return it == kind_handlers.end() ? OutboundKindHandler{} : it->second;
    }
};

struct OutboundChannelEndpoint::State : std::enable_shared_from_this<State> {
    struct Dial : std::enable_shared_from_this<Dial> {
        std::shared_ptr<State> owner;
        uint64_t id;
        uint32_t channel = 0;
        bool stopped = false, result_sent = false;
        bool fetch = false, body_active = false, body_reading = false, body_finished = false;
        uint64_t body_credit = protocol::kInitialChannelCredit;
        std::string url;
        protocol::FetchUpgradeRequest fetch_request;
        std::shared_ptr<void> metadata_reservation;
        std::array<uint8_t, 16384> body_bytes{};
        Target target;
        std::vector<std::string> protocols;
        uint64_t max_message;
        bool refused;
        uint32_t refused_reason;
        std::shared_ptr<Slots> slots;
        AsyncResolver resolver;
        asio::steady_timer timer;
        std::shared_ptr<beast::tcp_stream> plain;
        std::shared_ptr<asio::ssl::stream<beast::tcp_stream>> secure;
        std::vector<tcp::endpoint> endpoints;
        beast::flat_buffer buffer{65536};
        http::request<http::empty_body> request;
        http::response_parser<http::buffer_body> response;
        std::string key, selected;
        std::shared_ptr<WebSocketSession> session;

        Dial(std::shared_ptr<State> parent, WorkerEvent event)
            : owner(std::move(parent)), id(event.dial_id),
              protocols(event.dial_extra ? std::move(event.dial_extra->protocols)
                                         : std::vector<std::string>{}),
              max_message(event.channel_max_message), refused(event.dial_refused),
              refused_reason(event.channel_flags), resolver(*owner->strand), timer(*owner->strand) {
            fetch = event.channel_kind == protocol::kChannelKindFetchUpgrade;
            url = std::move(event.text);
            if (event.dial_extra) {
                fetch_request = std::move(event.dial_extra->http_request);
            }
            if (!parse_target(url, &target, fetch))
                target.host.clear();
            response.header_limit(
                fetch ? static_cast<uint32_t>(protocol::kMaxChannelHttpHeaderBytes) : 16384);
            response.body_limit(std::numeric_limits<uint64_t>::max());
            if (!fetch)
                response.skip(true);
        }

        beast::tcp_stream& lowest() { return secure ? secure->next_layer() : *plain; }

        void phase(DialPhase value) {
            if (owner->network_options.on_phase)
                owner->network_options.on_phase(id, value);
        }

        void stop() {
            if (stopped)
                return;
            stopped = true;
            resolver.cancel();
            timer.cancel();
            if (session) {
                session->abort(false);
                session.reset();
            }
            if (secure || plain) {
                Error error;
                lowest().socket().cancel(error);
                lowest().close();
            }
            metadata_reservation.reset();
            slots.reset();
            phase(DialPhase::kStopped);
        }

        void reject(uint32_t reason, std::string message) {
            if (stopped || result_sent)
                return;
            stop();
            result_sent = true;
            Command command;
            command.type = CommandType::kDialReject;
            command.dial_id = id;
            command.channel_flags = reason;
            command.ensure_channel_extra().close_reason = std::move(message);
            owner->send(std::move(command));
        }

        void start() {
            if (refused) {
                reject(refused_reason, "WebSocket channel reservation refused");
                return;
            }
            if (target.host.empty()) {
                reject(6, "Invalid WebSocket URL");
                return;
            }
            std::set<std::string> seen;
            for (const auto& protocol_name : protocols) {
                const bool valid =
                    !protocol_name.empty() &&
                    std::all_of(protocol_name.begin(), protocol_name.end(), [](unsigned char c) {
                        return c >= 0x21 && c <= 0x7e &&
                               std::string_view("()<>@,;:\\\"/[]?={}").find(c) ==
                                   std::string_view::npos;
                    });
                if (!valid || !seen.insert(protocol_name).second) {
                    reject(6, "Invalid WebSocket subprotocol offer");
                    return;
                }
            }
            if (!owner->authority.decide_host(target.host, target.port).allowed) {
                reject(1, "WebSocket egress denied");
                return;
            }
            slots = std::make_shared<Slots>(owner->network_options.budget);
            if (!slots->reserve()) {
                reject(8, "WebSocket service capacity exhausted");
                return;
            }
            if (fetch) {
                size_t bytes =
                    protocol::kMaxChannelHttpHeaderBytes + body_bytes.size() + url.size();
                for (const auto& header : fetch_request.headers)
                    bytes += header.first.size() + header.second.size() + 64;
                metadata_reservation = slots->budget->reserve_queue(bytes);
                if (!metadata_reservation) {
                    reject(8, "HTTP upgrade header budget exhausted");
                    return;
                }
            }
            timer.expires_after(std::chrono::milliseconds(std::max<uint32_t>(
                1, owner->limits.dial_timeout_ms > 100 ? owner->limits.dial_timeout_ms - 100 : 1)));
            timer.async_wait([self = shared_from_this()](Error error) {
                if (!error)
                    self->reject(7, "WebSocket dial timed out");
            });
            phase(DialPhase::kDns);
            resolver.resolve(
                target.host, target.port,
                [self = shared_from_this()](Error error, std::vector<tcp::endpoint> results) {
                    if (self->stopped)
                        return;
                    if (error) {
                        self->reject(error == asio::error::no_buffer_space ? 8 : 2,
                                     "WebSocket DNS failed");
                        return;
                    }
                    // These are this owner's actual resolution results. No
                    // worker-supplied numeric address enters this check.
                    for (const auto& endpoint : results) {
                        if (self->owner->authority
                                .decide_resolved_address_authoritative(
                                    endpoint.data(), static_cast<socklen_t>(endpoint.size()),
                                    self->target.port)
                                .allowed)
                            self->endpoints.push_back(endpoint);
                    }
                    if (self->endpoints.empty()) {
                        self->reject(1, "WebSocket resolved addresses denied");
                        return;
                    }
                    self->connect();
                },
                owner->network_options.dns_servers);
        }

        void connect() {
            if (target.tls) {
                if (!owner->tls_context || !owner->tls_context->ready()) {
                    reject(4, "WebSocket TLS trust initialization failed");
                    return;
                }
                secure = std::make_shared<asio::ssl::stream<beast::tcp_stream>>(
                    *owner->strand, owner->tls_context->impl().tls);
                secure->set_verify_mode(asio::ssl::verify_peer);
                secure->set_verify_callback(asio::ssl::host_name_verification(target.host));
                Error numeric_error;
                asio::ip::make_address(target.host, numeric_error);
                // Match workerd's locked fetch()-upgrade TLS boundary/transition
                // contract (which sends IP-literal SNI for fetch upgrades); plain
                // WebSocket() omits SNI for IP literals per RFC 6066 §3.
                if ((fetch || numeric_error) &&
                    SSL_set_tlsext_host_name(secure->native_handle(), target.host.c_str()) != 1) {
                    reject(4, "WebSocket TLS SNI failed");
                    return;
                }
            } else {
                plain = std::make_shared<beast::tcp_stream>(*owner->strand);
            }
            phase(DialPhase::kTcp);
            asio::async_connect(
                lowest().socket(), endpoints,
                [self = shared_from_this()](Error error, const tcp::endpoint&) {
                    if (self->stopped)
                        return;
                    if (error) {
                        self->reject(3, "WebSocket connect failed");
                        return;
                    }
                    if (self->secure) {
                        self->phase(DialPhase::kTls);
                        self->secure->async_handshake(
                            asio::ssl::stream_base::client, [self](Error tls_error) {
                                if (self->stopped)
                                    return;
                                if (tls_error)
                                    self->reject(4, "WebSocket TLS verification failed");
                                else
                                    self->handshake();
                            });
                    } else {
                        self->handshake();
                    }
                });
        }

        void handshake() {
            phase(DialPhase::kHandshake);
            unsigned char nonce[16], encoded[25];
            if (RAND_bytes(nonce, sizeof(nonce)) != 1 ||
                EVP_EncodeBlock(encoded, nonce, sizeof(nonce)) != 24) {
                reject(8, "WebSocket nonce generation failed");
                return;
            }
            key.assign(reinterpret_cast<const char*>(encoded), 24);
            request.version(11);
            request.method(http::verb::get);
            request.target(target.path);
            request.set(http::field::host, target.authority);
            request.set(http::field::upgrade, "websocket");
            request.set(http::field::connection, "Upgrade");
            request.set(http::field::sec_websocket_key, key);
            request.set(http::field::sec_websocket_version, "13");
            if (fetch) {
                for (const auto& header : fetch_request.headers) {
                    std::string name = header.first;
                    std::transform(name.begin(), name.end(), name.begin(),
                                   [](unsigned char c) { return char(std::tolower(c)); });
                    if (name == "host" || name == "upgrade" || name == "connection" ||
                        name == "sec-websocket-key" || name == "sec-websocket-version" ||
                        name == "content-length" || name == "transfer-encoding")
                        continue;
                    request.insert(header.first, header.second);
                }
            }
            std::string offered;
            for (const auto& protocol_name : protocols) {
                if (!offered.empty())
                    offered += ", ";
                offered += protocol_name;
            }
            if (!offered.empty())
                request.set(http::field::sec_websocket_protocol, offered);
            auto done = [self = shared_from_this()](Error error, size_t) {
                if (self->stopped)
                    return;
                if (error) {
                    self->reject(5, "WebSocket handshake write failed");
                    return;
                }
                self->read_head();
            };
            if (secure)
                http::async_write(*secure, request, std::move(done));
            else
                http::async_write(*plain, request, std::move(done));
        }

        void read_head() {
            auto done = [self = shared_from_this()](Error error, size_t) {
                if (self->stopped)
                    return;
                if (error) {
                    self->reject(5, "WebSocket handshake read failed");
                    return;
                }
                const auto& head = self->response.get();
                if (head.result_int() != 101 && !self->fetch) {
                    self->reject(
                        5,
                        "Failed to establish the WebSocket connection: expected server to reply with HTTP status code 101 (switching protocols), but received " +
                            std::to_string(head.result_int()) + " instead.");
                    return;
                }
                if (head.result_int() == 101 &&
                    (head.version() != 11 || head.count(http::field::upgrade) != 1 ||
                     head.count(http::field::connection) != 1 ||
                     !has_token(head[http::field::upgrade], "websocket") ||
                     !has_token(head[http::field::connection], "upgrade") ||
                     head.count(http::field::sec_websocket_accept) != 1 ||
                     head[http::field::sec_websocket_accept] != ws::compute_accept_key(self->key) ||
                     head.count(http::field::sec_websocket_protocol) > 1 ||
                     head.count(http::field::sec_websocket_extensions) ||
                     head.count(http::field::transfer_encoding) ||
                     (head.count(http::field::content_length) &&
                      head[http::field::content_length] != "0"))) {
                    self->reject(6, "Invalid WebSocket handshake response");
                    return;
                }
                if (!self->fetch)
                    self->selected = std::string(head[http::field::sec_websocket_protocol]);
                if (!self->fetch && head.count(http::field::sec_websocket_protocol) &&
                    (self->selected.empty() ||
                     std::find(self->protocols.begin(), self->protocols.end(), self->selected) ==
                         self->protocols.end())) {
                    self->reject(6, "Unrequested WebSocket subprotocol");
                    return;
                }
                Command command;
                command.type = CommandType::kDialAccept;
                command.dial_id = self->id;
                command.channel_max_message = self->max_message;
                auto& extra = command.ensure_channel_extra();
                extra.close_reason = self->selected;
                if (self->fetch) {
                    command.fetch_upgrade = true;
                    auto& metadata = extra.http_response;
                    metadata.status = static_cast<uint16_t>(head.result_int());
                    metadata.status_text = std::string(head.reason());
                    metadata.url = self->url;
                    for (const auto& header : head.base())
                        metadata.headers.emplace_back(std::string(header.name_string()),
                                                      std::string(header.value()));
                    protocol::ChannelAcceptPayload probe;
                    probe.dial_id = self->id;
                    probe.channel_id = 1;
                    probe.accepted_max_message_bytes = self->max_message;
                    probe.has_http_response = true;
                    probe.http_response = metadata;
                    std::vector<uint8_t> encoded;
                    if (!protocol::encode_channel_accept(probe, &encoded, 123)) {
                        self->reject(6, "Invalid HTTP upgrade response metadata");
                        return;
                    }
                    extra.channel_reservation =
                        self->slots->budget->reserve_queue(encoded.size() + 1024);
                    if (!extra.channel_reservation) {
                        self->reject(8, "HTTP upgrade result queue exhausted");
                        return;
                    }
                }
                self->timer.cancel();
                self->result_sent = true;
                self->slots->release_dial();
                self->phase(DialPhase::kProvisional);
                self->owner->send(std::move(command));
            };
            if (secure)
                http::async_read_header(*secure, buffer, response, std::move(done));
            else
                http::async_read_header(*plain, buffer, response, std::move(done));
        }

        void confirmed() {
            if (stopped || session || body_active || !channel)
                return;
            phase(DialPhase::kOpen);
            slots->budget->activate_channel();
            slots->active = true;
            if (fetch && response.get().result_int() != 101) {
                buffer.reserve(body_bytes.size());
                body_active = true;
                read_body();
                return;
            }
            metadata_reservation.reset();
            fetch_request = {};
            url.clear();
            url.shrink_to_fit();
            auto network = std::make_shared<WebSocketSession::Network>();
            network->executor = *owner->strand;
            if (secure) {
                auto stream = secure;
                network->read = [stream](asio::mutable_buffer bytes,
                                         WebSocketSession::Completion done) {
                    stream->async_read_some(bytes, std::move(done));
                };
                network->write = [stream](asio::const_buffer bytes,
                                          WebSocketSession::Completion done) {
                    asio::async_write(*stream, bytes, std::move(done));
                };
                network->close = [stream] {
                    Error error;
                    stream->next_layer().socket().cancel(error);
                    stream->next_layer().close();
                };
            } else {
                auto stream = plain;
                network->read = [stream](asio::mutable_buffer bytes,
                                         WebSocketSession::Completion done) {
                    stream->async_read_some(bytes, std::move(done));
                };
                network->write = [stream](asio::const_buffer bytes,
                                          WebSocketSession::Completion done) {
                    asio::async_write(*stream, bytes, std::move(done));
                };
                network->close = [stream] {
                    Error error;
                    stream->socket().cancel(error);
                    stream->close();
                };
            }
            std::vector<uint8_t> leftovers(buffer.size());
            asio::buffer_copy(asio::buffer(leftovers), buffer.data());
            buffer.consume(buffer.size());
            auto options = owner->limits;
            options.max_message_bytes = std::min(options.max_message_bytes, max_message);
            std::weak_ptr<Dial> weak = shared_from_this();
            session = std::make_shared<WebSocketSession>(
                network, slots, channel, options, 60000,
                [weak](Command command) {
                    if (auto self = weak.lock()) {
                        if (!self->owner->stopping && self->owner->sender) {
                            return self->owner->sender(std::move(command));
                        }
                    }
                    return false;
                },
                [weak] {
                    if (auto self = weak.lock()) {
                        self->slots.reset();
                        self->owner->channels.erase(self->channel);
                        self->owner->dials.erase(self->id);
                    }
                },
                slots->budget);
            session->start_client(std::move(leftovers));
        }

        void end_body(bool failed, bool parse_failed = false) {
            if (stopped || body_finished)
                return;
            body_finished = true;
            Error ignored;
            lowest().socket().shutdown(tcp::socket::shutdown_both, ignored);
            lowest().socket().cancel(ignored);
            lowest().close();
            Command terminal;
            terminal.type = CommandType::kChannelClose;
            terminal.channel_id = channel;
            terminal.close_kind = failed ? protocol::kCloseTransport : protocol::kCloseFinal;
            terminal.close_code = failed ? 1006 : 0;
            if (failed)
                terminal.ensure_channel_extra().close_reason =
                    parse_failed ? "HTTP response body parse failed" : "Network connection lost.";
            owner->send(std::move(terminal));
        }

        void read_body() {
            if (stopped || body_reading || body_finished || !body_credit)
                return;
            if (response.is_done()) {
                end_body(false);
                return;
            }
            const size_t capacity = static_cast<size_t>(std::min<uint64_t>(
                std::min<uint64_t>(body_bytes.size(), max_message), body_credit));
            response.get().body().data = body_bytes.data();
            response.get().body().size = capacity;
            body_reading = true;
            auto done = [self = shared_from_this(), capacity](Error error, size_t) {
                self->body_reading = false;
                if (self->stopped || self->body_finished)
                    return;
                const size_t produced = capacity - self->response.get().body().size;
                if (error == http::error::need_buffer)
                    error = {};
                if (error) {
                    const bool parse_failed =
                        error.category() ==
                            http::make_error_code(http::error::bad_chunk).category() &&
                        error != http::error::partial_message &&
                        error != http::error::end_of_stream;
                    self->end_body(true, parse_failed);
                    return;
                }
                if (produced) {
                    Command data;
                    data.type = CommandType::kChannelData;
                    data.channel_id = self->channel;
                    data.channel_flags = protocol::kFlagStart | protocol::kFlagEnd;
                    data.ensure_channel_extra().channel_reservation =
                        self->slots->budget->reserve_queue(produced + 1024);
                    if (!data.channel_extra->channel_reservation) {
                        self->end_body(true);
                        return;
                    }
                    data.body.assign(self->body_bytes.begin(), self->body_bytes.begin() + produced);
                    self->body_credit -= produced;
                    self->owner->send(std::move(data));
                }
                if (self->response.is_done())
                    self->end_body(false);
                else
                    self->read_body();
            };
            if (secure)
                http::async_read_some(*secure, buffer, response, std::move(done));
            else
                http::async_read_some(*plain, buffer, response, std::move(done));
        }

        void body_event(const WorkerEvent& event) {
            if (event.type == WorkerEvent::Type::kChannelCredit && !body_finished) {
                if (event.channel_credit > std::numeric_limits<uint64_t>::max() - body_credit) {
                    end_body(true);
                    return;
                }
                body_credit += event.channel_credit;
                read_body();
            } else if (event.type == WorkerEvent::Type::kChannelCancel) {
                stop();
                Command ack;
                ack.type = CommandType::kChannelConfirm;
                ack.channel_id = channel;
                ack.channel_flags = protocol::kAckCancel;
                owner->send(std::move(ack));
                owner->channels.erase(channel);
                owner->dials.erase(id);
            } else if (event.type == WorkerEvent::Type::kChannelAck &&
                       event.ack_kind == protocol::kAckTransportClose) {
                stop();
                owner->channels.erase(channel);
                owner->dials.erase(id);
            }
        }
    };

    std::shared_ptr<OutboundChannelDispatcher::Impl> dispatcher;
    std::shared_ptr<SharedTlsContext> tls_context;
    EgressPolicy authority;
    protocol::ChannelLimits limits;
    OutboundEndpointOptions network_options;
    std::function<bool(Command)> sender;
    std::function<void(size_t)> release;
    std::optional<asio::strand<asio::io_context::executor_type>> strand;
    std::optional<asio::steady_timer> retry;
    bool attached_to_io = false;
    std::atomic<bool> stopping{false};
    std::mutex mutex;
    std::deque<WorkerEvent> events;
    std::deque<Command> commands;
    std::map<uint64_t, std::shared_ptr<Dial>> dials;
    std::map<uint32_t, std::shared_ptr<Dial>> channels;
    std::map<uint8_t, std::unique_ptr<OutboundChannelHandler>> custom_handlers;
    std::map<uint64_t, uint8_t> custom_dial_kinds;
    std::map<uint32_t, uint8_t> custom_channel_kinds;
    bool teardown_ran = false;
    std::mutex teardown_mutex;
    std::condition_variable teardown_cv;
    bool teardown_done = false;

    State(std::shared_ptr<OutboundChannelDispatcher::Impl> disp,
          std::shared_ptr<SharedTlsContext> tls, asio::io_context& io, EgressPolicy policy,
          protocol::ChannelLimits channel_limits, std::function<bool(Command)> send_cb,
          std::function<void(size_t)> release_cb, OutboundEndpointOptions opts)
        : dispatcher(std::move(disp)), tls_context(std::move(tls)), authority(std::move(policy)),
          limits(channel_limits), network_options(std::move(opts)), sender(std::move(send_cb)),
          release(std::move(release_cb)), strand(asio::make_strand(io)), retry(*strand),
          attached_to_io(true) {
        if (!network_options.budget)
            network_options.budget = default_channel_budget();
    }

    void send(Command command) {
        if (!stopping) {
            commands.push_back(std::move(command));
            pump_commands();
        }
    }

    void pump_commands() {
        while (!stopping && !commands.empty() && sender && sender(commands.front()))
            commands.pop_front();
        if (!commands.empty() && !stopping && retry.has_value()) {
            retry->expires_after(std::chrono::milliseconds(5));
            retry->async_wait([self = shared_from_this()](Error error) {
                if (!error && !self->stopping)
                    self->pump_commands();
            });
        }
    }

    OutboundChannelHandler* get_or_create_custom_handler(uint8_t channel_kind) {
        auto existing = custom_handlers.find(channel_kind);
        if (existing != custom_handlers.end()) {
            return existing->second.get();
        }
        if (!dispatcher) {
            return nullptr;
        }
        OutboundKindHandler factory = dispatcher->find_kind_handler(channel_kind);
        if (!factory) {
            return nullptr;
        }
        OutboundEndpointContext ctx;
        std::weak_ptr<State> weak = shared_from_this();
        ctx.send_command = [weak](Command cmd) {
            if (auto self = weak.lock()) {
                if (cmd.type == CommandType::kChannelConfirm) {
                    if (cmd.channel_id != 0) {
                        self->custom_channel_kinds.erase(cmd.channel_id);
                    }
                    if (cmd.dial_id != 0) {
                        self->custom_dial_kinds.erase(cmd.dial_id);
                    }
                }
                self->send(std::move(cmd));
            }
        };
        ctx.authority = &authority;
        ctx.limits = limits;
        ctx.budget = network_options.budget;
        ctx.dns_servers = network_options.dns_servers;
        ctx.on_phase = network_options.on_phase;
        ctx.tls_context = tls_context;
        auto handler = factory(ctx);
        if (!handler) {
            return nullptr;
        }
        OutboundChannelHandler* ptr = handler.get();
        custom_handlers.emplace(channel_kind, std::move(handler));
        return ptr;
    }

    void consume(WorkerEvent event) {
        if (event.type == WorkerEvent::Type::kChannelDial) {
            if (OutboundChannelHandler* custom = get_or_create_custom_handler(event.channel_kind)) {
                custom_dial_kinds[event.dial_id] = event.channel_kind;
                custom->on_event(std::move(event));
                return;
            }
            if (event.channel_kind != protocol::kChannelKindWebSocket &&
                event.channel_kind != protocol::kChannelKindFetchUpgrade) {
                Command rejected;
                rejected.type = CommandType::kDialReject;
                rejected.dial_id = event.dial_id;
                rejected.channel_flags = 6;
                rejected.ensure_channel_extra().close_reason = "Unsupported outbound channel kind";
                send(std::move(rejected));
                return;
            }
            auto dial = std::make_shared<Dial>(shared_from_this(), std::move(event));
            dials.emplace(dial->id, dial);
            if (dials.size() > limits.max_channels)
                dial->reject(8, "WebSocket worker dial capacity exhausted");
            else
                dial->start();
            return;
        }
        if (event.type == WorkerEvent::Type::kChannelReady) {
            auto custom_it = custom_dial_kinds.find(event.dial_id);
            if (custom_it != custom_dial_kinds.end()) {
                const uint8_t kind = custom_it->second;
                if (event.channel_id) {
                    custom_channel_kinds[event.channel_id] = kind;
                }
                custom_dial_kinds.erase(custom_it);
                auto h = custom_handlers.find(kind);
                if (h != custom_handlers.end() && h->second) {
                    h->second->on_event(std::move(event));
                }
                return;
            }
            auto found = dials.find(event.dial_id);
            if (found == dials.end())
                return;
            if (!event.channel_id) {
                found->second->stop();
                return;
            }
            found->second->channel = event.channel_id;
            channels.emplace(event.channel_id, found->second);
            return;
        }
        if (event.channel_id) {
            auto cit = custom_channel_kinds.find(event.channel_id);
            if (cit != custom_channel_kinds.end()) {
                const uint8_t kind = cit->second;
                const bool terminal_channel = event.type == WorkerEvent::Type::kChannelCancel ||
                                              (event.type == WorkerEvent::Type::kChannelClose &&
                                               event.close_kind == protocol::kCloseFinal) ||
                                              (event.type == WorkerEvent::Type::kChannelAck &&
                                               (event.ack_kind == protocol::kAckCancel ||
                                                event.ack_kind == protocol::kAckTransportClose));
                if (terminal_channel) {
                    custom_channel_kinds.erase(cit);
                }
                auto h = custom_handlers.find(kind);
                if (h != custom_handlers.end() && h->second) {
                    h->second->on_event(std::move(event));
                }
                return;
            }
        }
        if (event.dial_id) {
            auto dit = custom_dial_kinds.find(event.dial_id);
            if (dit != custom_dial_kinds.end()) {
                const uint8_t kind = dit->second;
                const bool terminal_dial = event.type == WorkerEvent::Type::kChannelCancel ||
                                           (event.type == WorkerEvent::Type::kChannelAck &&
                                            (event.ack_kind == protocol::kAckDialResult ||
                                             event.ack_kind == protocol::kAckCancel ||
                                             event.ack_kind == protocol::kAckTransportClose));
                if (terminal_dial) {
                    custom_dial_kinds.erase(dit);
                }
                auto h = custom_handlers.find(kind);
                if (h != custom_handlers.end() && h->second) {
                    h->second->on_event(std::move(event));
                }
                return;
            }
        }
        auto found = event.channel_id ? channels.find(event.channel_id) : channels.end();
        std::shared_ptr<Dial> dial = found == channels.end() ? nullptr : found->second;
        if (!dial && event.dial_id) {
            auto pending = dials.find(event.dial_id);
            if (pending != dials.end())
                dial = pending->second;
        }
        if (!dial)
            return;
        if (event.type == WorkerEvent::Type::kChannelAck && event.ack_kind == 0) {
            if (event.channel_id)
                dial->confirmed();
            else
                dials.erase(dial->id);
        } else if (dial->body_active) {
            dial->body_event(event);
        } else if (event.type == WorkerEvent::Type::kChannelCancel && !dial->session) {
            dial->stop();
            Command ack;
            ack.type = CommandType::kChannelConfirm;
            ack.channel_id = event.channel_id;
            ack.dial_id = event.channel_id ? 0 : event.dial_id;
            ack.channel_flags = 1;
            send(std::move(ack));
            if (dial->channel)
                channels.erase(dial->channel);
            dials.erase(dial->id);
        } else if (dial->session) {
            dial->session->on_event(std::move(event));
        }
    }

    void drain_events_on_strand() {
        std::deque<WorkerEvent> local;
        std::function<void(size_t)> rel;
        {
            std::lock_guard<std::mutex> lock(mutex);
            local.swap(events);
            rel = release;
        }
        for (auto& item : local) {
            const size_t charge = item.channel_charge;
            if (!stopping) {
                consume(std::move(item));
            }
            if (rel) {
                rel(charge);
            }
        }
    }

    void post(WorkerEvent event) {
        std::function<void(size_t)> immediate_release;
        bool wake = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (stopping || !attached_to_io || !strand.has_value()) {
                immediate_release = release;
            } else {
                if (event.type == WorkerEvent::Type::kChannelCredit) {
                    for (auto& queued : events) {
                        if (queued.type == event.type && queued.channel_id == event.channel_id &&
                            event.channel_credit <=
                                std::numeric_limits<uint64_t>::max() - queued.channel_credit) {
                            queued.channel_credit += event.channel_credit;
                            return;
                        }
                    }
                }
                wake = events.empty();
                events.push_back(std::move(event));
                if (wake) {
                    asio::post(*strand,
                               [self = shared_from_this()] { self->drain_events_on_strand(); });
                }
            }
        }
        if (immediate_release) {
            immediate_release(event.channel_charge);
            return;
        }
    }

    void teardown_on_strand() {
        if (teardown_ran) {
            return;
        }
        teardown_ran = true;
        if (retry.has_value()) {
            retry->cancel();
        }
        commands.clear();
        auto pending = std::move(dials);
        channels.clear();
        for (auto& item : pending) {
            item.second->stop();
        }
        auto handlers = std::move(custom_handlers);
        custom_dial_kinds.clear();
        custom_channel_kinds.clear();
        for (auto& item : handlers) {
            if (item.second) {
                item.second->stop();
            }
        }
        std::deque<WorkerEvent> local;
        std::function<void(size_t)> rel;
        {
            std::lock_guard<std::mutex> lock(mutex);
            local.swap(events);
            rel = release;
        }
        for (const auto& item : local) {
            if (rel) {
                rel(item.channel_charge);
            }
        }
        sender = {};
        network_options.on_phase = {};
        {
            std::lock_guard<std::mutex> lock(teardown_mutex);
            teardown_done = true;
        }
        teardown_cv.notify_all();
    }

    void request_stop() {
        if (stopping.exchange(true)) {
            return;
        }
        bool posted = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (attached_to_io && strand.has_value()) {
                asio::post(*strand, [self = shared_from_this()] { self->teardown_on_strand(); });
                posted = true;
            }
        }
        if (!posted) {
            teardown_on_strand();
        }
    }

    void destroy_io_objects_after_join() {
        stopping.store(true);
        teardown_on_strand();
        std::lock_guard<std::mutex> lock(mutex);
        attached_to_io = false;
        retry.reset();
        strand.reset();
    }

    void notify_io_threads_joined() { teardown_cv.notify_all(); }

    void stop_and_join() {
        request_stop();
        bool need_inline_teardown = false;
        {
            std::unique_lock<std::mutex> lock(teardown_mutex);
            teardown_cv.wait(lock, [this] {
                if (teardown_done) {
                    return true;
                }
                if (dispatcher) {
                    std::lock_guard<std::mutex> dlock(dispatcher->mutex);
                    return dispatcher->io_threads_joined;
                }
                return true;
            });
            need_inline_teardown = !teardown_done;
        }
        if (need_inline_teardown) {
            // Safe: all dispatcher I/O threads have already been joined.
            teardown_on_strand();
        }
    }
};

OutboundChannelEndpoint::OutboundChannelEndpoint(std::shared_ptr<State> state,
                                                 std::function<void(size_t)> stopped_release)
    : state_(std::move(state)), stopped_release_(std::move(stopped_release)) {}

OutboundChannelEndpoint::~OutboundChannelEndpoint() { stop_and_join(); }

void OutboundChannelEndpoint::post(WorkerEvent event) {
    if (state_) {
        state_->post(std::move(event));
    } else if (stopped_release_) {
        stopped_release_(event.channel_charge);
    }
}

void OutboundChannelEndpoint::request_stop() {
    if (state_) {
        state_->request_stop();
    }
}

void OutboundChannelEndpoint::stop_and_join() {
    if (state_) {
        state_->stop_and_join();
    }
    stopped_release_ = {};
}

OutboundChannelDispatcher::OutboundChannelDispatcher(std::shared_ptr<Impl> impl)
    : impl_(std::move(impl)) {}

OutboundChannelDispatcher::~OutboundChannelDispatcher() { stop_and_join(); }

std::shared_ptr<OutboundChannelDispatcher>
OutboundChannelDispatcher::create(OutboundDispatcherOptions options) {
    auto impl = std::make_shared<Impl>(std::move(options));
    return std::shared_ptr<OutboundChannelDispatcher>(
        new OutboundChannelDispatcher(std::move(impl)));
}

void OutboundChannelDispatcher::register_kind_handler(std::uint8_t channel_kind,
                                                      OutboundKindHandler handler) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (handler) {
        impl_->kind_handlers[channel_kind] = std::move(handler);
    } else {
        impl_->kind_handlers.erase(channel_kind);
    }
}

std::unique_ptr<OutboundChannelEndpoint> OutboundChannelDispatcher::open_worker_endpoint(
    EgressPolicy authority, protocol::ChannelLimits limits, std::function<bool(Command)> sender,
    std::function<void(size_t)> release, OutboundEndpointOptions options) {
    std::shared_ptr<OutboundChannelEndpoint::State> state;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (!impl_->ensure_started_locked()) {
            // Dispatcher already stopped; return an inert stopped endpoint.
            return std::make_unique<OutboundChannelEndpoint>(nullptr, std::move(release));
        }
        state = std::make_shared<OutboundChannelEndpoint::State>(
            impl_, impl_->tls_context, *impl_->io, std::move(authority), limits, std::move(sender),
            std::move(release), std::move(options));
        impl_->endpoints.erase(
            std::remove_if(impl_->endpoints.begin(), impl_->endpoints.end(),
                           [](const std::weak_ptr<OutboundChannelEndpoint::State>& weak) {
                               return weak.expired();
                           }),
            impl_->endpoints.end());
        impl_->endpoints.push_back(state);
    }
    return std::make_unique<OutboundChannelEndpoint>(std::move(state));
}

void OutboundChannelDispatcher::stop_and_join() {
    std::vector<std::shared_ptr<OutboundChannelEndpoint::State>> live_endpoints;
    std::unique_ptr<Impl::WorkGuard> guard;
    std::vector<workerlet::HostThread> threads;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->stopped = true;
        for (const auto& weak : impl_->endpoints) {
            if (auto ep = weak.lock()) {
                live_endpoints.push_back(std::move(ep));
            }
        }
        impl_->endpoints.clear();
        guard = std::move(impl_->work_guard);
        threads = std::move(impl_->threads);
        impl_->active_thread_count = 0;
    }
    for (const auto& ep : live_endpoints) {
        ep->request_stop();
    }
    guard.reset();
    for (workerlet::HostThread& thread : threads) {
        if (thread.joinable()) {
            thread.join();
        }
    }
    // Destroy all Asio I/O objects (retry timers, strands, dials) bound to
    // impl_->io BEFORE resetting impl_->io so no io_object_impl destructor
    // ever touches a destroyed deadline_timer_service.
    for (const auto& ep : live_endpoints) {
        ep->destroy_io_objects_after_join();
    }
    live_endpoints.clear();
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->io_threads_joined = true;
        impl_->io.reset();
        impl_->tls_context.reset();
    }
}

bool OutboundChannelDispatcher::is_started() const noexcept {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->started;
}

std::size_t OutboundChannelDispatcher::io_thread_count() const noexcept {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->active_thread_count;
}

std::shared_ptr<SharedTlsContext> OutboundChannelDispatcher::shared_tls_context() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->tls_context;
}

} // namespace workerlet::host
