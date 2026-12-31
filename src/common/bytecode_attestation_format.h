#ifndef WORKERLET_COMMON_BYTECODE_ATTESTATION_FORMAT_H
#define WORKERLET_COMMON_BYTECODE_ATTESTATION_FORMAT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace workerlet {
namespace bytecode_format {

constexpr std::size_t kMaxBundleOrBytecodeBytes = 16U * 1024U * 1024U;
constexpr std::size_t kMaxAttestationBytes = 64U * 1024U;
constexpr std::size_t kMaxAttestationClaimBytes = 1024U;
constexpr std::size_t kEd25519PublicKeyBytes = 32U;
constexpr std::size_t kEd25519SignatureBytes = 64U;
constexpr std::size_t kCompatibilityIdBytes = 71U; // "sha256:" + 64 lowercase hex digits
constexpr std::size_t kMaxCacheSourceNameBytes = 4096U;

constexpr const char* kAttestationSchema = "workerlet-bytecode-v1";
constexpr const char* kBytecodeArtifactFile = "bundle.qjsb";
constexpr const char* kAttestationArtifactFile = "bytecode.json";
constexpr const char* kSignatureArtifactFile = "bytecode.sig";
constexpr const char* kLocalCacheSidecarFile = "bundle.cache.qjsb";

constexpr char kCacheSidecarMagic[8] = {'W', 'L', 'B', 'C', 'A', 'C', '0', '2'};
constexpr std::size_t kCacheSidecarAuthPrefixBytes = 152U;
constexpr std::size_t kCacheSidecarHmacBytes = 32U;
constexpr std::size_t kCacheSidecarFixedHeaderBytes =
    kCacheSidecarAuthPrefixBytes + kCacheSidecarHmacBytes;

// Frozen signed message: domain string including its terminating NUL (34 bytes),
// followed by each of the 8 claims encoded as a 32-bit big-endian byte length
// plus raw UTF-8 bytes in the canonical order:
//   schema, application, version, sourceName, sourceSha256, bytecodeSha256,
//   compatibilityId, keyId.
// Note: source_sha256_claim and bytecode_sha256_claim must include the "sha256:" prefix.
inline void build_attestation_signing_message(
    const std::string& schema, const std::string& application, const std::string& version,
    const std::string& source_name, const std::string& source_sha256_claim,
    const std::string& bytecode_sha256_claim, const std::string& compatibility_id,
    const std::string& key_id, std::vector<std::uint8_t>* out) {
    static const char kDomain[] = "workerlet-bytecode-attestation-v1\0";
    out->assign(reinterpret_cast<const std::uint8_t*>(kDomain),
                reinterpret_cast<const std::uint8_t*>(kDomain) + sizeof(kDomain) - 1U);
    const std::string* const fields[8] = {
        &schema,
        &application,
        &version,
        &source_name,
        &source_sha256_claim,
        &bytecode_sha256_claim,
        &compatibility_id,
        &key_id,
    };
    for (std::size_t i = 0; i < 8U; ++i) {
        const std::string& field = *fields[i];
        const std::uint32_t size = static_cast<std::uint32_t>(field.size());
        out->push_back(static_cast<std::uint8_t>(size >> 24));
        out->push_back(static_cast<std::uint8_t>(size >> 16));
        out->push_back(static_cast<std::uint8_t>(size >> 8));
        out->push_back(static_cast<std::uint8_t>(size));
        out->insert(out->end(), field.begin(), field.end());
    }
}

} // namespace bytecode_format
} // namespace workerlet

#endif // WORKERLET_COMMON_BYTECODE_ATTESTATION_FORMAT_H
