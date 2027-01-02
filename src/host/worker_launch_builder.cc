#include "host/worker_launch_builder.h"

#include "runtime/client_memory.h"
#include "host/json_codec.h"
#include "host/worker_cgroup.h"

#if defined(_WIN32)
#include "common/sandbox_win32_token.h"
#else
#include <unistd.h>
#endif

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <utility>

namespace workerlet::host {

namespace {

#if defined(_WIN32)
bool strict_sandbox_requires_win32_user_fs(const EffectiveConfig& effective,
                                           const std::vector<EffectiveBinding>& bindings) {
    if (!effective.strict_sandbox) {
        return false;
    }
    for (const std::string& path : effective.fs_read) {
        if (workerlet::win32_sandbox::path_requires_current_user_read(path)) {
            return true;
        }
    }
    for (const EffectiveBinding& binding : bindings) {
        for (const std::string& path : binding.request.fs_read) {
            if (workerlet::win32_sandbox::path_requires_current_user_read(path)) {
                return true;
            }
        }
        for (const std::string& path : binding.request.fs_write) {
            if (workerlet::win32_sandbox::path_requires_current_user_read(path)) {
                return true;
            }
        }
    }
    return false;
}
#endif

} // namespace

std::vector<BindingOwnerId> default_binding_allowed_owners() {
#if defined(_WIN32)
    return {0};
#else
    return {0, geteuid()};
#endif
}

workerlet::protocol::ChannelLimits protocol_limits_from_config(const ChannelsConfig& channels) {
    workerlet::protocol::ChannelLimits limits;
    limits.max_channels = channels.max_channels;
    limits.max_message_bytes = channels.max_message_bytes;
    limits.reassembly_budget_bytes = channels.reassembly_budget_bytes;
    limits.send_budget_bytes = channels.send_budget_bytes;
    limits.close_timeout_ms = channels.close_timeout_ms;
    limits.dial_timeout_ms = channels.dial_timeout_ms;
    limits.idle_timeout_ms = channels.idle_timeout_ms;
    limits.per_channel_queue_bytes = channels.per_channel_queue_bytes;
    return limits;
}

std::uint32_t resolve_initial_stream_window(std::uint32_t requested_window) {
    std::uint32_t stream_window = requested_window;
    if (stream_window == 65536U) {
        if (const char* win_env = std::getenv("WORKERLET_INITIAL_STREAM_WINDOW")) {
            errno = 0;
            char* end = nullptr;
            const unsigned long long parsed = std::strtoull(win_env, &end, 10);
            if (win_env[0] >= '0' && win_env[0] <= '9' && errno == 0 && end != nullptr &&
                *end == '\0' && parsed > 0 &&
                parsed <=
                    static_cast<unsigned long long>(std::numeric_limits<std::uint32_t>::max())) {
                stream_window = static_cast<std::uint32_t>(parsed);
            }
        }
    }
    return stream_window;
}

ArtifactSelectionResult select_worker_artifact(const ArtifactSelectionInput& input) {
    ArtifactSelectionResult out;
    if (input.policy == ArtifactSelectionPolicy::kSourceOnly) {
        out.ok = true;
        out.selected = SelectedArtifactKind::kSource;
        if (!input.entry_name.empty()) {
            out.source_name = derive_attested_source_name(input.application, input.version,
                                                          input.entry_name, false);
        }
        return out;
    }

    const std::string expected_qjsb_name =
        derive_attested_source_name(input.application, input.version, input.entry_name, true);
    BytecodeAttestationInput att_in;
    att_in.source = input.source_bytes;
    att_in.bytecode = input.bytecode_bytes;
    att_in.attestation_json = input.attestation_json;
    att_in.signature = input.signature_bytes;
    att_in.expected_application = input.application;
    att_in.expected_version = input.version;
    att_in.expected_source_name = expected_qjsb_name;
    att_in.runtime_compatibility_id = input.runtime_compatibility_id;
    att_in.trusted_keys = input.trusted_keys;

    const BytecodeAttestationResult att_res = verify_bytecode_attestation(att_in);
    if (input.policy == ArtifactSelectionPolicy::kRequireBytecode) {
        if (att_res.selection != BytecodeArtifactSelection::kTrustedBytecode ||
            att_res.code != BytecodeAttestationErrorCode::kNone) {
            out.error = "bytecode artifact mode rejected: " +
                        (att_res.message.empty() ? std::string("trusted bytecode artifacts missing")
                                                 : att_res.message);
            return out;
        }
        out.ok = true;
        out.selected = SelectedArtifactKind::kTrustedBytecode;
        out.source_name = expected_qjsb_name;
        if (input.attestation_json.has_value()) {
            out.attestation_digest = sha256_raw_hex(*input.attestation_json);
        }
        return out;
    }

    // kAutoFallback
    if (att_res.selection == BytecodeArtifactSelection::kTrustedBytecode &&
        att_res.code == BytecodeAttestationErrorCode::kNone) {
        out.ok = true;
        out.selected = SelectedArtifactKind::kTrustedBytecode;
        out.source_name = expected_qjsb_name;
        if (input.attestation_json.has_value()) {
            out.attestation_digest = sha256_raw_hex(*input.attestation_json);
        }
        return out;
    }
    if (att_res.selection == BytecodeArtifactSelection::kSource &&
        att_res.code == BytecodeAttestationErrorCode::kNone) {
        out.ok = true;
        out.selected = SelectedArtifactKind::kSource;
        if (!input.entry_name.empty()) {
            out.source_name = derive_attested_source_name(input.application, input.version,
                                                          input.entry_name, false);
        }
        return out;
    }
    if (att_res.selection == BytecodeArtifactSelection::kSource &&
        att_res.code == BytecodeAttestationErrorCode::kCompatibilityMismatch) {
        out.ok = true;
        out.selected = SelectedArtifactKind::kSource;
        out.fallback_reason = "compatibility-mismatch";
        if (input.attestation_json.has_value()) {
            out.attestation_digest = sha256_raw_hex(*input.attestation_json);
        }
        if (input.preserve_attested_source_name_on_fallback) {
            out.source_name = expected_qjsb_name;
        } else if (!input.entry_name.empty()) {
            out.source_name = derive_attested_source_name(input.application, input.version,
                                                          input.entry_name, false);
        }
        return out;
    }
    out.error = "bytecode attestation rejected: " + att_res.message;
    return out;
}

void collect_env_and_binding_secret_key_ids(const AppRequest& app_request,
                                            const std::vector<AppBindingRequest>& binding_requests,
                                            std::vector<std::string>* key_ids_out,
                                            std::size_t* env_secret_count_out) {
    if (key_ids_out == nullptr) {
        return;
    }
    key_ids_out->clear();
    std::size_t env_count = 0;
    for (const AppRequest::EnvRequest& request : app_request.env) {
        if (request.from_secret) {
            key_ids_out->push_back(request.secret_key_id);
            ++env_count;
        }
    }
    for (const AppBindingRequest& binding : binding_requests) {
        for (const BindingSecretRef& ref : binding.secrets) {
            key_ids_out->push_back(ref.key_id);
        }
    }
    if (env_secret_count_out != nullptr) {
        *env_secret_count_out = env_count;
    }
}

void collect_env_and_binding_secret_key_ids(const AppRequest& app_request,
                                            const std::vector<EffectiveBinding>& bindings,
                                            std::vector<std::string>* key_ids_out,
                                            std::size_t* env_secret_count_out) {
    if (key_ids_out == nullptr) {
        return;
    }
    key_ids_out->clear();
    std::size_t env_count = 0;
    for (const AppRequest::EnvRequest& request : app_request.env) {
        if (request.from_secret) {
            key_ids_out->push_back(request.secret_key_id);
            ++env_count;
        }
    }
    for (const EffectiveBinding& binding : bindings) {
        for (const BindingSecretRef& ref : binding.request.secrets) {
            key_ids_out->push_back(ref.key_id);
        }
    }
    if (env_secret_count_out != nullptr) {
        *env_secret_count_out = env_count;
    }
}

bool attach_resolved_binding_secrets(std::vector<EffectiveBinding>* bindings,
                                     const std::vector<SecretFileOutcome>& outcomes,
                                     std::size_t start_offset, bool verify_existing_revision,
                                     std::string* error) {
    if (bindings == nullptr) {
        return true;
    }
    std::size_t outcome_index = start_offset;
    for (EffectiveBinding& binding : *bindings) {
        for (BindingSecretRef& secret_ref : binding.request.secrets) {
            if (outcome_index >= outcomes.size() || !outcomes[outcome_index].error.empty()) {
                if (error != nullptr) {
                    *error = (verify_existing_revision ? "binding secret resolution failed: "
                                                       : "binding secret is not resolved: ") +
                             secret_ref.key_id;
                }
                return false;
            }
            if (verify_existing_revision) {
                if (outcomes[outcome_index].revision != secret_ref.opaque_revision) {
                    if (error != nullptr) {
                        *error = "committed binding secret revision mismatch: " + secret_ref.key_id;
                    }
                    return false;
                }
            } else {
                secret_ref.opaque_revision = outcomes[outcome_index].revision;
                if (secret_ref.opaque_revision.empty()) {
                    if (error != nullptr) {
                        *error = "binding secret revision is empty: " + secret_ref.key_id;
                    }
                    return false;
                }
            }
            EffectiveBinding::SecretValue value;
            value.name = secret_ref.name;
            value.key_id = secret_ref.key_id;
            value.value.assign(outcomes[outcome_index].value.begin(),
                               outcomes[outcome_index].value.end());
            binding.secret_values.push_back(std::move(value));
            ++outcome_index;
        }
    }
    return true;
}

ManagedEnvPolicyCompileResult compile_managed_env_and_policy(
    const std::string& application, const HostPolicy& host_policy, const AppRequest& app_request,
    const std::vector<SecretFileOutcome>& outcomes,
    std::function<bool(const SecretSnapshotCompileResult&, std::string*)> pre_policy_check) {
    ManagedEnvPolicyCompileResult out;
    std::vector<std::string_view> host_names;
    host_names.reserve(host_policy.env_patterns.size());
    for (const std::string& pattern : host_policy.env_patterns) {
        host_names.push_back(pattern);
    }
    std::vector<EnvironmentRequest> requests;
    requests.reserve(app_request.env.size());
    for (const AppRequest::EnvRequest& request : app_request.env) {
        EnvironmentRequest parsed;
        parsed.name = request.name;
        if (request.from_secret) {
            parsed.value_from = request.secret_key_id;
        } else {
            parsed.value = request.literal;
        }
        requests.push_back(parsed);
    }
    std::vector<ResolvedSecret> resolved;
    std::size_t secret_index = 0;
    for (const AppRequest::EnvRequest& request : app_request.env) {
        if (!request.from_secret) {
            continue;
        }
        if (secret_index >= outcomes.size() || !outcomes[secret_index].error.empty()) {
            out.error = "secret resolution failed";
            return out;
        }
        const SecretFileOutcome& resolved_outcome = outcomes[secret_index];
        resolved.push_back(ResolvedSecret{
            request.secret_key_id,
            std::string_view(reinterpret_cast<const char*>(resolved_outcome.value.data()),
                             resolved_outcome.value.size()),
            resolved_outcome.revision,
        });
        ++secret_index;
    }
    SecretSnapshotCompileInput snapshot_input;
    snapshot_input.application_id = application;
    snapshot_input.host_environment_names = host_names;
    snapshot_input.requests = requests;
    snapshot_input.resolved_secrets = resolved;
    out.snapshot = compile_secret_snapshot(snapshot_input);
    if (!out.snapshot.ok) {
        out.error = "secret snapshot rejected at " + out.snapshot.error.path + ": " +
                    out.snapshot.error.message;
        return out;
    }
    if (pre_policy_check && !pre_policy_check(out.snapshot, &out.error)) {
        return out;
    }
    for (const EnvironmentSnapshotEntry& entry : out.snapshot.snapshot.entries()) {
        out.env_values.emplace_back(entry.name, entry.value);
    }
    std::vector<EffectiveEnvEntry> resolved_secrets;
    resolved_secrets.reserve(out.snapshot.snapshot.metadata().size());
    for (const EnvironmentSnapshotMetadata& meta : out.snapshot.snapshot.metadata()) {
        EffectiveEnvEntry entry;
        entry.name = meta.name;
        if (meta.source == EnvironmentValueSource::kSecret) {
            entry.from_secret = true;
            entry.secret_key_id = meta.secret_key_id;
            entry.secret_revision = meta.opaque_revision;
        } else {
            for (const AppRequest::EnvRequest& request : app_request.env) {
                if (request.name == meta.name && !request.from_secret) {
                    entry.literal = request.literal;
                    break;
                }
            }
        }
        resolved_secrets.push_back(std::move(entry));
    }
    out.compiled = compile_policy(host_policy, app_request, resolved_secrets);
    if (!out.compiled.ok) {
        out.error = out.compiled.error;
        return out;
    }
    out.ok = true;
    return out;
}

bool prepare_worker_resource_config(const WorkerResourceConfigInput& input,
                                    workerlet_worker_config* config,
                                    workerlet_resource_limits* limits, bool* has_resource_limits,
                                    ResourceLimitDiagnostics* out_diagnostics, std::string* error) {
    if (config == nullptr || limits == nullptr) {
        return false;
    }
    workerlet_worker_config_init(config);
    workerlet_resource_limits_init(limits);
    bool limits_enabled = false;

    config->worker_path = input.worker_path.c_str();
    if (input.local_mode || input.effective.request_timeout_ms != 0) {
        config->request_timeout_ms = input.effective.request_timeout_ms;
    }
    if (input.initial_stream_window != 0) {
        config->initial_stream_window = input.initial_stream_window;
    }
    if (input.effective.js_heap_bytes > 0) {
        config->js_heap_limit = input.effective.js_heap_bytes;
    }
    if (input.effective.file_descriptors > 0) {
        if (input.effective.file_descriptors > std::numeric_limits<std::uint32_t>::max()) {
            if (error != nullptr) {
                *error = input.local_mode ? "file descriptor limit exceeds worker range"
                                          : "file descriptor limit exceeds the worker window";
            }
            return false;
        }
        limits->enabled_fields |= WORKERLET_RESOURCE_LIMIT_FILE_DESCRIPTORS;
        limits->file_descriptors = static_cast<std::uint32_t>(input.effective.file_descriptors);
        limits_enabled = true;
    }

    const bool has_delegated_cgroup =
        input.effective.strict_sandbox && !input.cgroup_root.empty() && !input.local_mode;
    if (has_delegated_cgroup && input.effective.memory_bytes > 0) {
        limits->enabled_fields |= WORKERLET_RESOURCE_LIMIT_CGROUP_MEMORY_MAX;
        limits->cgroup_memory_max_bytes = input.effective.memory_bytes;
        limits_enabled = true;
        constexpr std::uint64_t kSdkImplicitAddressSpaceLimit = 256ULL * 1024ULL * 1024ULL;
        if (input.effective.memory_bytes > kSdkImplicitAddressSpaceLimit &&
            config->process_memory_limit == kSdkImplicitAddressSpaceLimit) {
            config->process_memory_limit = 0;
        }
    }
#if (defined(_WIN32) || defined(__APPLE__)) && !defined(WORKERLET_ASAN_BUILD) &&                   \
    !defined(WORKERLET_TSAN_BUILD)
    if (input.effective.memory_bytes > 0) {
        config->process_memory_limit = input.effective.memory_bytes;
    }
#endif
    if (limits_enabled) {
        config->resource_limits = limits;
    }
    if (has_resource_limits != nullptr) {
        *has_resource_limits = limits_enabled;
    }

    const ResourceLimitDiagnostics diag =
        inspect_resource_limits(input.effective, *config, *limits, has_delegated_cgroup);
    if (out_diagnostics != nullptr) {
        *out_diagnostics = diag;
    }
    if (config->process_memory_limit != 0 && config->js_heap_limit > config->process_memory_limit) {
        if (error != nullptr) {
            *error = format_resource_limit_mismatch_error(diag, input.local_mode);
        }
        return false;
    }

    if (input.local_mode) {
        config->max_inflight_requests = static_cast<std::uint32_t>(std::min<std::uint64_t>(
            input.effective.requests_per_worker, std::numeric_limits<std::uint32_t>::max()));
    } else if (input.effective.requests_per_worker > 0) {
        if (input.effective.requests_per_worker >
            static_cast<std::uint64_t>(std::numeric_limits<std::uint32_t>::max())) {
            if (error != nullptr) {
                *error = "request limit exceeds the worker window";
            }
            return false;
        }
        config->max_inflight_requests =
            static_cast<std::uint32_t>(input.effective.requests_per_worker);
    }

    config->strict_sandbox = input.effective.strict_sandbox ? 1U : 0U;
    if (input.effective.strict_sandbox) {
        config->sandbox_required_features |= input.isolation_required_mask;
        if (!input.local_mode && !input.cgroup_root.empty()) {
            config->sandbox_required_features |= WORKERLET_SANDBOX_FEATURE_CGROUP_V2;
        }
    }
    return true;
}

WorkerLaunchPlan::WorkerLaunchPlan(const WorkerLaunchPlan& other)
    : worker_path(other.worker_path), cgroup_root(other.cgroup_root), tenant(other.tenant),
      tenant_hard_memory_bytes(other.tenant_hard_memory_bytes),
      strict_sandbox(other.strict_sandbox),
      append_spawn_result_detail(other.append_spawn_result_detail), protocol(other.protocol),
      runtime_policy(other.runtime_policy), limits(other.limits),
      has_resource_limits(other.has_resource_limits), config(other.config),
      diagnostics(other.diagnostics), memory_budget(other.memory_budget),
      inspector_launch(other.inspector_launch), expected_ready(other.expected_ready) {
    rebind_pointers();
}

WorkerLaunchPlan& WorkerLaunchPlan::operator=(const WorkerLaunchPlan& other) {
    if (this != &other) {
        worker_path = other.worker_path;
        cgroup_root = other.cgroup_root;
        tenant = other.tenant;
        tenant_hard_memory_bytes = other.tenant_hard_memory_bytes;
        strict_sandbox = other.strict_sandbox;
        append_spawn_result_detail = other.append_spawn_result_detail;
        protocol = other.protocol;
        runtime_policy = other.runtime_policy;
        limits = other.limits;
        has_resource_limits = other.has_resource_limits;
        config = other.config;
        diagnostics = other.diagnostics;
        memory_budget = other.memory_budget;
        inspector_launch = other.inspector_launch;
        expected_ready = other.expected_ready;
        rebind_pointers();
    }
    return *this;
}

WorkerLaunchPlan::WorkerLaunchPlan(WorkerLaunchPlan&& other) noexcept
    : worker_path(std::move(other.worker_path)), cgroup_root(std::move(other.cgroup_root)),
      tenant(std::move(other.tenant)), tenant_hard_memory_bytes(other.tenant_hard_memory_bytes),
      strict_sandbox(other.strict_sandbox),
      append_spawn_result_detail(other.append_spawn_result_detail),
      protocol(std::move(other.protocol)), runtime_policy(std::move(other.runtime_policy)),
      limits(other.limits), has_resource_limits(other.has_resource_limits), config(other.config),
      diagnostics(other.diagnostics), memory_budget(other.memory_budget),
      inspector_launch(std::move(other.inspector_launch)),
      expected_ready(std::move(other.expected_ready)) {
    rebind_pointers();
}

WorkerLaunchPlan& WorkerLaunchPlan::operator=(WorkerLaunchPlan&& other) noexcept {
    if (this != &other) {
        worker_path = std::move(other.worker_path);
        cgroup_root = std::move(other.cgroup_root);
        tenant = std::move(other.tenant);
        tenant_hard_memory_bytes = other.tenant_hard_memory_bytes;
        strict_sandbox = other.strict_sandbox;
        append_spawn_result_detail = other.append_spawn_result_detail;
        protocol = std::move(other.protocol);
        runtime_policy = std::move(other.runtime_policy);
        limits = other.limits;
        has_resource_limits = other.has_resource_limits;
        config = other.config;
        diagnostics = other.diagnostics;
        memory_budget = other.memory_budget;
        inspector_launch = std::move(other.inspector_launch);
        expected_ready = std::move(other.expected_ready);
        rebind_pointers();
    }
    return *this;
}

void WorkerLaunchPlan::rebind_pointers() {
    protocol.rebind_module_worker_pointers();
    config.worker_path = worker_path.c_str();
    config.resource_limits = has_resource_limits ? &limits : nullptr;
    runtime_policy.apply(&config);
}

bool build_worker_launch_plan(const WorkerLaunchPlanInput& input, WorkerLaunchPlan* out,
                              std::string* error) {
    if (out == nullptr) {
        return false;
    }
    WorkerLaunchPlan plan;
    plan.worker_path = input.worker_path;
    plan.cgroup_root = input.cgroup_root;
    plan.tenant = input.tenant;
    plan.tenant_hard_memory_bytes = input.tenant_hard_memory_bytes;
    plan.strict_sandbox = input.effective.strict_sandbox;
    plan.append_spawn_result_detail = input.append_spawn_result_detail;
    plan.protocol = input.base_protocol;
    plan.protocol.configure_module_worker(
        static_cast<std::uint32_t>(input.effective.tail_timeout_ms),
        static_cast<std::uint32_t>(input.effective.max_active_tails),
        input.effective.explicit_binding_env_names);
    plan.protocol.configure_compatibility(input.effective.nodejs_compat,
                                          input.effective.service_worker_syntax);
#if defined(_WIN32)
    if (strict_sandbox_requires_win32_user_fs(input.effective, input.bindings)) {
        plan.protocol.options.spawn_flags |= WORKERLET_SPAWN_FLAG_WIN32_USER_FS;
    }
#endif
    plan.inspector_launch = input.inspector_launch;
    if (!input.bindings.empty() && input.effective.memory_bytes != 0) {
        plan.memory_budget = input.effective.memory_bytes;
    }

    if (!build_runtime_policy(input.effective, input.env_values, &plan.runtime_policy, error)) {
        return false;
    }

    WorkerResourceConfigInput res_input;
    res_input.worker_path = plan.worker_path;
    res_input.effective = input.effective;
    res_input.initial_stream_window = input.initial_stream_window;
    res_input.isolation_required_mask = input.isolation_required_mask;
    res_input.cgroup_root = plan.cgroup_root;
    res_input.local_mode = input.local_mode;
    if (!prepare_worker_resource_config(res_input, &plan.config, &plan.limits,
                                        &plan.has_resource_limits, &plan.diagnostics, error)) {
        return false;
    }

    plan.rebind_pointers();
    plan.expected_ready =
        expected_worker_ready_proof(input.bindings, plan.config, plan.inspector_launch.enabled);
    *out = std::move(plan);
    return true;
}

bool spawn_and_load_worker(const WorkerLaunchPlan& plan,
                           const std::vector<EffectiveBinding>& bindings,
                           std::span<const std::uint8_t> artifact, bool trusted_bytecode,
                           const std::string& source_name, std::int64_t borrowed_source_handle,
                           std::uint64_t borrowed_source_size, workerlet_worker** out_worker,
                           std::string* error, workerlet::WorkerReadyProof* out_expected_ready,
                           const std::function<void()>& on_spawned) {
    if (out_worker == nullptr) {
        return false;
    }
    *out_worker = nullptr;

    ProtocolLaunch launch = plan.protocol;
    if (borrowed_source_handle >= 0 && borrowed_source_size > 0) {
        launch.configure_borrowed_source(borrowed_source_handle, borrowed_source_size);
    }

    workerlet_worker_config cfg = plan.config;
    std::string env_tls_ca_bundle;
    if (cfg.tls_ca_bundle_path == nullptr || cfg.tls_ca_bundle_path[0] == '\0') {
#if defined(_WIN32)
        const wchar_t* ssl_cert_file = _wgetenv(L"SSL_CERT_FILE");
        if (ssl_cert_file != nullptr && ssl_cert_file[0] != L'\0') {
            if (!workerlet::win32::wide_to_utf8(ssl_cert_file, &env_tls_ca_bundle) ||
                env_tls_ca_bundle.empty()) {
                if (error != nullptr) {
                    *error = "SSL_CERT_FILE contains invalid UTF-16";
                }
                return false;
            }
            std::error_code ec;
            const std::filesystem::path ca_path(ssl_cert_file);
            const bool is_reg = std::filesystem::is_regular_file(ca_path, ec) && !ec;
            const std::uintmax_t size = is_reg ? std::filesystem::file_size(ca_path, ec) : 0U;
            if (!is_reg || ec || size == 0U) {
                if (error != nullptr) {
                    *error = "SSL_CERT_FILE is not a readable non-empty regular file";
                }
                return false;
            }
            cfg.tls_ca_bundle_path = env_tls_ca_bundle.c_str();
        }
#else
        const char* ssl_cert_file = std::getenv("SSL_CERT_FILE");
        if (ssl_cert_file != nullptr && ssl_cert_file[0] != '\0') {
            std::error_code ec;
            const std::filesystem::path ca_path(ssl_cert_file);
            const bool is_reg = std::filesystem::is_regular_file(ca_path, ec) && !ec;
            const std::uintmax_t size = is_reg ? std::filesystem::file_size(ca_path, ec) : 0U;
            if (!is_reg || ec || size == 0U) {
                if (error != nullptr) {
                    *error = "SSL_CERT_FILE is not a readable non-empty regular file";
                }
                return false;
            }
            env_tls_ca_bundle = ssl_cert_file;
            cfg.tls_ca_bundle_path = env_tls_ca_bundle.c_str();
        }
#endif
    }
    std::shared_ptr<WorkerCgroupLease> cgroup_lease;
    if (plan.strict_sandbox && !plan.cgroup_root.empty()) {
        cgroup_lease = create_worker_cgroup(plan.cgroup_root, error, plan.tenant,
                                            plan.tenant_hard_memory_bytes);
        if (!cgroup_lease) {
            return false;
        }
        cfg.sandbox_cgroup_path = cgroup_lease->path.c_str();
    }
    if (out_expected_ready != nullptr) {
        *out_expected_ready =
            expected_worker_ready_proof(bindings, cfg, plan.inspector_launch.enabled);
    }

    workerlet_worker* worker = nullptr;
    const workerlet_result spawn_result =
        plan.inspector_launch.enabled
            ? workerlet::inspector::spawn_worker_with_inspector(
                  &cfg, &launch.options, plan.inspector_launch, plan.memory_budget, &worker)
            : workerlet::spawn_with_memory_budget(&cfg, &launch.options, plan.memory_budget,
                                                  &worker);
    if (spawn_result != WORKERLET_OK) {
        if (error != nullptr) {
            if (plan.append_spawn_result_detail) {
                *error =
                    "worker spawn failed: " + std::string(workerlet_result_string(spawn_result));
            } else {
                *error = "worker spawn failed";
            }
        }
        return false;
    }
    if (on_spawned) {
        on_spawned();
    }
    if (!load_worker_bindings_and_artifact(worker, bindings, artifact, trusted_bytecode,
                                           source_name, error)) {
        destroy_unadopted_worker(worker);
        return false;
    }
    if (cgroup_lease) {
        register_worker_cgroup(worker, std::move(cgroup_lease));
    }
    *out_worker = worker;
    return true;
}

void destroy_unadopted_worker(workerlet_worker* worker) {
    workerlet_worker_destroy(worker);
    release_worker_cgroup(worker);
}

} // namespace workerlet::host
