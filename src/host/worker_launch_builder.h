#ifndef WORKERLET_HOST_WORKER_LAUNCH_BUILDER_H
#define WORKERLET_HOST_WORKER_LAUNCH_BUILDER_H

#include "workerlet/runtime.h"
#include "runtime/client_inspector.h"
#include "host/binding_compile.h"
#include "host/binding_registry.h"
#include "host/bytecode_attestation.h"
#include "host/generation_identity.h"
#include "host/host_config_model.h"
#include "host/policy_compiler.h"
#include "host/protocol_launch.h"
#include "host/resource_diagnostics.h"
#include "host/secret_file_provider.h"
#include "host/secret_snapshot.h"
#include "common/ipc_validation.h"
#include "common/protocol.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace workerlet::host {

// Default allowed OS owner IDs when scanning a bindings root directory.
std::vector<BindingOwnerId> default_binding_allowed_owners();

// Converts host.json channel configuration into wire protocol limits.
workerlet::protocol::ChannelLimits protocol_limits_from_config(const ChannelsConfig& channels);

// Resolves the initial HTTP stream credit window, honoring
// WORKERLET_INITIAL_STREAM_WINDOW only when requested_window is the default 64 KiB.
std::uint32_t resolve_initial_stream_window(std::uint32_t requested_window);

// Unified artifact selection policy shared by LocalDevHost and ManagedHost.
enum class ArtifactSelectionPolicy {
    kSourceOnly = 0,
    kAutoFallback,
    kRequireBytecode,
};

struct ArtifactSelectionInput {
    ArtifactSelectionPolicy policy = ArtifactSelectionPolicy::kAutoFallback;
    std::string application;
    std::string version;
    std::string entry_name = "bundle.mjs";
    std::string runtime_compatibility_id;
    std::span<const TrustedBytecodeKey> trusted_keys;
    std::span<const std::uint8_t> source_bytes;
    std::optional<std::span<const std::uint8_t>> bytecode_bytes;
    std::optional<std::string_view> attestation_json;
    std::optional<std::span<const std::uint8_t>> signature_bytes;
    // When true (ManagedHost), a compatibility-mismatch fallback keeps the
    // attested bundle.qjsb source name because attestation.json is retained in
    // the committed generation. When false (LocalDevHost), fallback derives the
    // entry-based source name.
    bool preserve_attested_source_name_on_fallback = false;
};

struct ArtifactSelectionResult {
    bool ok = false;
    std::string error;
    SelectedArtifactKind selected = SelectedArtifactKind::kSource;
    std::string source_name;
    std::string attestation_digest;
    std::string fallback_reason;

    bool use_trusted_bytecode() const noexcept {
        return selected == SelectedArtifactKind::kTrustedBytecode;
    }
};

ArtifactSelectionResult select_worker_artifact(const ArtifactSelectionInput& input);

// Collects secret key IDs in deterministic provider-read order: env valueFrom
// key IDs first, followed by binding secret key IDs in declaration order.
void collect_env_and_binding_secret_key_ids(const AppRequest& app_request,
                                            const std::vector<AppBindingRequest>& binding_requests,
                                            std::vector<std::string>* key_ids_out,
                                            std::size_t* env_secret_count_out = nullptr);

void collect_env_and_binding_secret_key_ids(const AppRequest& app_request,
                                            const std::vector<EffectiveBinding>& bindings,
                                            std::vector<std::string>* key_ids_out,
                                            std::size_t* env_secret_count_out = nullptr);

// Attaches resolved secret values (from the tail of provider outcomes starting
// at start_offset) to compiled or committed EffectiveBinding entries.
// When verify_existing_revision is true (committed generation validation),
// checks each secret's opaque revision against the committed metadata.
// When false (fresh deploy), populates opaque_revision from the provider.
bool attach_resolved_binding_secrets(std::vector<EffectiveBinding>* bindings,
                                     const std::vector<SecretFileOutcome>& outcomes,
                                     std::size_t start_offset, bool verify_existing_revision,
                                     std::string* error);

struct ManagedEnvPolicyCompileResult {
    bool ok = false;
    std::string error;
    SecretSnapshotCompileResult snapshot;
    PolicyCompileResult compiled;
    std::vector<std::pair<std::string, std::string>> env_values;
};

ManagedEnvPolicyCompileResult compile_managed_env_and_policy(
    const std::string& application, const HostPolicy& host_policy, const AppRequest& app_request,
    const std::vector<SecretFileOutcome>& outcomes,
    std::function<bool(const SecretSnapshotCompileResult&, std::string*)> pre_policy_check = {});

struct WorkerResourceConfigInput {
    std::string worker_path;
    EffectiveConfig effective;
    std::uint32_t initial_stream_window = 0;
    std::uint32_t isolation_required_mask = 0;
    std::string cgroup_root;
    bool local_mode = false;
};

// Populates workerlet_worker_config and workerlet_resource_limits from
// compiled policy, platform memory limits, and sanitizer build definitions.
bool prepare_worker_resource_config(const WorkerResourceConfigInput& input,
                                    workerlet_worker_config* config,
                                    workerlet_resource_limits* limits, bool* has_resource_limits,
                                    ResourceLimitDiagnostics* out_diagnostics, std::string* error);

struct WorkerLaunchPlanInput {
    std::string worker_path;
    std::string tenant;
    std::uint64_t tenant_hard_memory_bytes = 0;
    EffectiveConfig effective;
    std::vector<std::pair<std::string, std::string>> env_values;
    std::vector<EffectiveBinding> bindings;
    ProtocolLaunch base_protocol;
    std::uint32_t initial_stream_window = 0;
    std::uint32_t isolation_required_mask = 0;
    std::string cgroup_root;
    workerlet::inspector::LaunchConfig inspector_launch;
    bool local_mode = false;
    bool append_spawn_result_detail = false;
};

// Move-safe, self-contained worker launch plan shared by LocalDevHost and
// ManagedHost. Calling rebind_pointers() keeps C struct pointers valid after
// moves or copies.
struct WorkerLaunchPlan {
    std::string worker_path;
    std::string cgroup_root;
    std::string tenant;
    std::uint64_t tenant_hard_memory_bytes = 0;
    bool strict_sandbox = false;
    bool append_spawn_result_detail = false;
    ProtocolLaunch protocol;
    RuntimePolicy runtime_policy;
    workerlet_resource_limits limits{};
    bool has_resource_limits = false;
    workerlet_worker_config config{};
    ResourceLimitDiagnostics diagnostics{};
    std::uint64_t memory_budget = std::numeric_limits<std::uint64_t>::max();
    workerlet::inspector::LaunchConfig inspector_launch;
    workerlet::WorkerReadyProof expected_ready;

    WorkerLaunchPlan() = default;
    WorkerLaunchPlan(const WorkerLaunchPlan& other);
    WorkerLaunchPlan& operator=(const WorkerLaunchPlan& other);
    WorkerLaunchPlan(WorkerLaunchPlan&& other) noexcept;
    WorkerLaunchPlan& operator=(WorkerLaunchPlan&& other) noexcept;

    void rebind_pointers();
};

bool build_worker_launch_plan(const WorkerLaunchPlanInput& input, WorkerLaunchPlan* out,
                              std::string* error);

// Spawns a worker process from an immutable WorkerLaunchPlan, attaches any
// delegated cgroup lease, runs optional on_spawned telemetry hook, and loads
// bindings + artifact + initial flush. On failure destroys the worker and
// releases its cgroup lease cleanly.
bool spawn_and_load_worker(const WorkerLaunchPlan& plan,
                           const std::vector<EffectiveBinding>& bindings,
                           std::span<const std::uint8_t> artifact, bool trusted_bytecode,
                           const std::string& source_name, std::int64_t borrowed_source_handle,
                           std::uint64_t borrowed_source_size, workerlet_worker** out_worker,
                           std::string* error,
                           workerlet::WorkerReadyProof* out_expected_ready = nullptr,
                           const std::function<void()>& on_spawned = {});

void destroy_unadopted_worker(workerlet_worker* worker);

} // namespace workerlet::host

#endif // WORKERLET_HOST_WORKER_LAUNCH_BUILDER_H
