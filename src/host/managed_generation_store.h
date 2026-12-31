#ifndef WORKERLET_HOST_MANAGED_GENERATION_STORE_H
#define WORKERLET_HOST_MANAGED_GENERATION_STORE_H

#include "host/active_state.h"
#include "host/binding_compile.h"
#include "host/bytecode_attestation.h"
#include "host/generation_identity.h"
#include "host/host_config_model.h"
#include "host/local_bytecode_cache.h"
#include "host/managed_fs.h"
#include "host/policy_compiler.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace workerlet::host {

class StructuredLog;

bool open_verified_state_root(const std::string& state_root, ManagedDir* out,
                              ManagedFsError* err_code = nullptr);

bool open_verified_app_state_dir(const ManagedDir& state_dir, const std::string& application,
                                 bool create, ManagedDir* out, ManagedFsError* err_code = nullptr);

bool open_generation_dir(const ManagedDir& app_state_dir, std::string_view logical_generation,
                         ManagedDir* out, bool ensure_generations_parent = false,
                         ManagedFsError* err_code = nullptr);

// Cross-platform adapter for the active-state persist contract built on
// ManagedDir (Linux / macOS / Windows). Borrows app_dir by const-ref and never
// duplicates or closes its descriptor.
class ManagedActiveStateFilesystem final : public ActiveStateFilesystem {
  public:
    explicit ManagedActiveStateFilesystem(const ManagedDir& app_dir) : app_dir_(app_dir) {}
    ~ManagedActiveStateFilesystem() override = default;
    ManagedActiveStateFilesystem(const ManagedActiveStateFilesystem&) = delete;
    ManagedActiveStateFilesystem& operator=(const ManagedActiveStateFilesystem&) = delete;

    ActiveStateIoStatus cleanup_stale_active_temps() override;
    ActiveStateReadResult read_active_file() override;
    GenerationCompleteness inspect_generation(std::string_view generation) override;
    ActiveStateIoStatus create_active_temp_exclusive(std::string_view temp_name) override;
    ActiveStateIoStatus write_active_temp(std::string_view temp_name,
                                          std::string_view bytes) override;
    ActiveStateIoStatus sync_active_temp(std::string_view temp_name) override;
    ActiveStateIoStatus rename_temp_over_active(std::string_view temp_name) override;
    ActiveStateIoStatus sync_app_directory() override;

  private:
    const ManagedDir& app_dir_;
};

// Canonical Host-policy serialization for generation identity hashing.
std::string host_policy_identity(const HostPolicy& host);

// Derives the frozen sourceName for a managed generation from either the
// bytecode compile convention (bundle.qjsb) or workerlet.json's "entry".
std::string derive_managed_source_name(const std::string& application, const std::string& version,
                                       const std::string& workerlet_json,
                                       bool bytecode_attestation_present);

// Version-mapping immutability check:
//   -1: version never published
//    0: recorded generation matches (idempotent redeploy)
//    1: version already points to a different generation (conflict)
//   -2: I/O error or malformed mapping document
int check_version_mapping(const ManagedDir& app_dir, const std::string& version,
                          const std::string& generation);

bool write_version_mapping(const ManagedDir& app_dir, const std::string& version,
                           const std::string& generation, std::string* error);

struct CommittedBundleMeta {
    bool has_stat = false;
    FileStatIdentity bundle_stat;

    bool has_cache_stat = false;
    FileStatIdentity cache_stat;
    std::string cache_sha256;
};

// Holds a single generation-scoped immutable read-only source handle (sealed
// memfd on Linux, unlinked O_RDONLY temp file fallback) shared across all
// workers of an active generation. Calling release() on pool idle/drain closes
// the handle so scale-to-zero tenants hold zero persistent Host FDs.
class GenerationSealedSource {
  public:
    std::shared_ptr<const ImmutableRoSourceHandle>
    acquire(const ManagedDir& gen_dir, std::string_view expected_source_sha256_hex,
            std::size_t expected_bundle_size, const CommittedBundleMeta* expected_meta,
            std::span<const std::uint8_t> image);

    void release() {
        std::shared_ptr<const ImmutableRoSourceHandle> dropped;
        {
            std::lock_guard<std::mutex> lock(mu_);
            dropped = std::move(handle_);
        }
    }

  private:
    std::mutex mu_;
    std::shared_ptr<const ImmutableRoSourceHandle> handle_;
};

// Context passed to committed generation staging, validation, and sidecar cache
// operations. Includes an optional verify_committed_grants hook for v0.8.0
// grants/ validation (null in v0.7.4).
struct GenerationStoreContext {
    std::string state_root;
    std::string application;
    std::string worker_path;
    std::string runtime_compatibility_id;
    HostPolicy host_policy;
    ChannelsConfig channels;
    const ManagedDir* secret_root_template_dir = nullptr;
    std::vector<TrustedBytecodeKey> trusted_keys;
    const std::array<std::uint8_t, 32>* local_cache_hmac_key = nullptr;
    const std::atomic<bool>* stop_requested = nullptr;
    StructuredLog* log = nullptr;
    std::function<bool(const ManagedDir& generation_dir, std::string* error)>
        verify_committed_grants;
};

// Material staged into a content-addressed generation directory.
// grants_json is reserved for v0.8.0 committed grant snapshots (empty in v0.7.4).
struct PreparedGenerationSnapshot {
    std::string generation_digest;
    SelectedArtifactKind selected = SelectedArtifactKind::kSource;
    std::string source_name;
    std::vector<std::uint8_t> bundle_bytes;
    std::vector<std::uint8_t> source_bytes;
    std::vector<std::uint8_t> bytecode_bytes;
    std::string attestation_json_text;
    std::vector<std::uint8_t> signature_bytes;
    std::string attestation_digest;
    std::string effective_json;
    std::string env_metadata_json;
    std::string bindings_json;
    std::string workerlet_json;
    std::string fallback_reason;
    bool strict_sandbox = false;
    std::string grants_json;
};

struct StageCommitResult {
    bool ok = false;
    bool shared_generation = false;
    std::string resolved_source_name;
    std::string error;
};

// Stages and atomically commits a generation snapshot under state_dir/staging
// -> app_state_dir/generations/<digest>. Borrows state_dir and app_state_dir
// by const-ref and never duplicates or closes their descriptors.
StageCommitResult
stage_and_commit_generation(const ManagedDir& state_dir, const ManagedDir& app_state_dir,
                            const GenerationStoreContext& ctx, const std::string& operation_id,
                            const std::string& version, const PreparedGenerationSnapshot& snapshot);

struct ValidatedGeneration {
    bool ok = false;
    std::string error;
    SelectedArtifactKind selected = SelectedArtifactKind::kSource;
    std::string source_name;
    std::string bundle_bin;
    EffectiveConfig effective;
    std::vector<std::pair<std::string, std::string>> env_values;
    std::vector<EffectiveBinding> bindings;
};

// Validates a COMPLETE-marked committed generation in full against current
// authority (schema, attestation, secrets, policy, identity, and optional
// grants hook).
ValidatedGeneration validate_committed_generation(const ManagedDir& app_state_dir,
                                                  const GenerationStoreContext& ctx,
                                                  const std::string& generation,
                                                  const std::string& unmapped_version_hint = {});

CommittedBundleMeta capture_committed_bundle_meta(const GenerationStoreContext& ctx,
                                                  const std::string& generation_digest,
                                                  std::size_t expected_bundle_size);

void ensure_generation_local_bytecode_cache(const ManagedDir& app_state_dir,
                                            const GenerationStoreContext& ctx,
                                            const std::string& generation_digest,
                                            const std::vector<std::uint8_t>& bundle,
                                            const std::string& source_name, bool strict_sandbox,
                                            const std::string& operation_id);

bool try_load_cached_generation_artifact(
    const GenerationStoreContext& ctx, const std::string& generation_digest,
    const std::string& expected_source_sha256_hex, std::size_t expected_bundle_size,
    const CommittedBundleMeta* expected_meta, const std::string& source_name,
    const std::shared_ptr<GenerationSealedSource>& sealed_source,
    std::vector<std::uint8_t>* out_bytecode,
    std::shared_ptr<const ImmutableRoSourceHandle>* out_ro_source);

bool read_verified_committed_bundle(const GenerationStoreContext& ctx,
                                    const std::string& generation_digest,
                                    const std::string& expected_bundle_sha256,
                                    std::vector<std::uint8_t>* out_bundle, std::string* error);

HealthCheckConfig read_committed_generation_health_check(const GenerationStoreContext& ctx,
                                                         const std::string& generation);

} // namespace workerlet::host

#endif // WORKERLET_HOST_MANAGED_GENERATION_STORE_H
