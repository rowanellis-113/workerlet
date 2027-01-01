// M1D managed host coordinator. See managed_host.h.
//
// The deploy pipeline follows the frozen commit sequence and never reports
// Active before the real worker is READY: safe-read, attestation
// verification with the frozen selection rules (trusted bytecode / source
// fallback / fail closed), policy + secret compilation, real generation
// identity, unique exclusive staging, per-file fsync, COMPLETE last,
// rename into generations, version mapping, worker spawn + load + READY +
// compatibility check, and finally the active-state persist API.

#include "host/managed_host.h"

#include "workerlet/runtime.h"
#include "host/active_state.h"
#include "host/artifact_safe_read.h"
#include "host/config.h"
#include "host/generation_identity.h"
#include "host/json_codec.h"
#include "host/local_bytecode_cache.h"
#include "host/managed_fs.h"
#include "host/managed_generation_store.h"
#include "host/managed_registry.h"
#include "host/metrics.h"
#include "host/resource_diagnostics.h"
#include "host/secret_file_provider.h"
#include "host/secret_snapshot.h"
#include "host/structured_log.h"
#include "host/worker_event_source.h"
#include "host/worker_launch_builder.h"
#if defined(_WIN32)
#include "common/win32_compat.h"
#else
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace workerlet::host {
namespace {

// M2 item 7 (design §12.2): single write path for coordinator events.
// Null log (unit fixtures without the process-wide instance) is a no-op.
void emit_log(StructuredLog* log, LogLane lane, LogFields fields) {
    if (log != nullptr) {
        log->log(lane, std::move(fields));
    }
}

void emit_worker_log(StructuredLog* log, const WorkerEvent& event) {
    if (log == nullptr) {
        return;
    }
    const WorkerLogExtra* log_extra = event.log_extra.get();
    LogFields fields;
    fields.level = (log_extra && log_extra->binding_log) ? log_extra->log_level : "info";
    fields.event = log_events::kAppLog;
    if (log_extra != nullptr) {
        fields.app = log_extra->application_id;
        fields.generation = log_extra->generation_digest;
        fields.binding = log_extra->binding_id;
        fields.fields = log_extra->log_fields_json;
    }
    if (event.request_id != 0) {
        fields.request_id = std::to_string(event.request_id);
    }
    fields.message = event.text;
    log->log(LogLane::kApp, std::move(fields));
}

void emit_deploy_stage(MetricsRegistry* metrics, const std::string& stage,
                       const std::string& result, const std::string& app) {
    if (metrics != nullptr) {
        metrics->count_deploy_stage(stage, result, app);
    }
}

void count_event(MetricsRegistry* metrics, const std::string& event, const std::string& app,
                 const std::string& generation) {
    if (metrics != nullptr) {
        metrics->count_worker_event(event, app, generation);
    }
}

void refresh_log_dropped(MetricsRegistry* metrics, StructuredLog* log, const std::string& app) {
    if (metrics != nullptr) {
        metrics->set_log_dropped(app, log != nullptr ? log->dropped_app_events() : 0);
    }
}

GenerationStoreContext make_store_context(const ManagedHostOptions& options) {
    GenerationStoreContext ctx;
    ctx.state_root = options.state_root;
    ctx.application = options.application;
    ctx.worker_path = options.worker_path;
    ctx.runtime_compatibility_id = options.runtime_compatibility_id;
    ctx.host_policy = options.host_policy;
    ctx.channels = options.channels;
    ctx.secret_root_template_dir = options.secret_root_template_dir;
    ctx.trusted_keys = options.trusted_keys;
    ctx.local_cache_hmac_key = options.local_cache_hmac_key;
    ctx.stop_requested = options.stop_requested;
    ctx.log = options.log;
    return ctx;
}

bool open_verified_app_secret_dir(const ManagedHostOptions& options, ManagedDir* out) {
    if (options.secret_root_template_dir != nullptr) {
        return options.secret_root_template_dir->open_verified_subdir(options.application, out);
    }
    return false;
}

bool has_secret_root_configured(const ManagedHostOptions& options) {
    return options.secret_root_template_dir != nullptr &&
           options.secret_root_template_dir->is_open();
}

bool has_applications_root_configured(const ManagedHostOptions& options) {
    return options.applications_root_dir != nullptr && options.applications_root_dir->is_open();
}

// Unique per-operation id: pid + a process-wide atomic counter.
std::string unique_operation_id() {
    static std::atomic<std::uint64_t> counter{0};
    const std::uint64_t id = counter.fetch_add(1, std::memory_order_relaxed);
    std::ostringstream out;
#if defined(_WIN32)
    out << "op-" << static_cast<unsigned long long>(GetCurrentProcessId()) << "-" << id;
#else
    out << "op-" << static_cast<long long>(getpid()) << "-" << id;
#endif
    return out.str();
}

// ---- worker warm-up: spawn, load, READY, compatibility check ----

struct WarmResult {
    bool ok = false;
    workerlet_worker* worker = nullptr;
    std::string error; // static text
};

bool build_managed_launch_plan(const ManagedHostOptions& options, const std::string& tenant,
                               const EffectiveConfig& effective,
                               const std::vector<std::pair<std::string, std::string>>& env_values,
                               const std::vector<EffectiveBinding>& bindings, WorkerLaunchPlan* out,
                               std::string* error) {
    WorkerLaunchPlanInput input;
    input.worker_path = options.worker_path;
    input.tenant = tenant;
    input.tenant_hard_memory_bytes =
        options.tenancy ? options.tenancy->quota_for(tenant).hard_memory_bytes : 0;
    input.effective = effective;
    input.env_values = env_values;
    input.bindings = bindings;
    input.base_protocol = ProtocolLaunch::from(options.channels);
    input.isolation_required_mask = options.host_policy.effective_isolation_required_mask;
    input.cgroup_root = options.host_policy.effective_isolation_cgroup_root;
    input.local_mode = false;
    input.append_spawn_result_detail = false;
    return build_worker_launch_plan(input, out, error);
}

workerlet_worker* spawn_loaded_worker_from_plan(
    const ManagedHostOptions& options, const WorkerLaunchPlan& plan,
    const std::vector<EffectiveBinding>& bindings, const std::vector<std::uint8_t>& bundle,
    bool trusted_bytecode, const std::string& source_name, std::string* error,
    workerlet::WorkerReadyProof* expected_ready = nullptr, std::int64_t borrowed_source_handle = -1,
    std::uint64_t borrowed_source_size = 0) {
    workerlet_worker* worker = nullptr;
    const auto on_spawned = [&options, strict = plan.strict_sandbox] {
        emit_deploy_stage(options.metrics, "spawn", "ok", options.application);
        if (options.metrics != nullptr) {
            options.metrics->set_isolation_required_features(options.application, 1);
            options.metrics->set_isolation_applied_features(options.application, strict ? 1 : 0);
        }
    };
    if (!spawn_and_load_worker(plan, bindings, bundle, trusted_bytecode, source_name,
                               borrowed_source_handle, borrowed_source_size, &worker, error,
                               expected_ready, on_spawned)) {
        return nullptr;
    }
    return worker;
}

WarmResult warm_worker(const ManagedHostOptions& options, const GenerationStoreContext& store_ctx,
                       const std::string& tenant, const std::vector<std::uint8_t>& bundle,
                       bool trusted_bytecode, const std::string& source_name,
                       const std::string& generation, const EffectiveConfig& effective,
                       const std::vector<std::pair<std::string, std::string>>& env_values,
                       const std::vector<EffectiveBinding>& bindings,
                       const CommittedBundleMeta* expected_meta,
                       const std::shared_ptr<GenerationSealedSource>& sealed_source) {
    WarmResult out;
    emit_log(options.log, LogLane::kControl,
             {.event = log_events::kWorkerStarting,
              .app = options.application,
              .generation = generation});
    count_event(options.metrics, "starting", options.application, generation);

    WorkerLaunchPlan plan;
    std::string spawn_error;
    if (!build_managed_launch_plan(options, tenant, effective, env_values, bindings, &plan,
                                   &spawn_error)) {
        out.error = spawn_error;
        return out;
    }

    workerlet::WorkerReadyProof expected_ready;
    std::vector<std::uint8_t> cached_bytecode;
    std::shared_ptr<const ImmutableRoSourceHandle> borrowed_source;
    const std::vector<std::uint8_t>* launch_bundle = &bundle;
    bool launch_as_bytecode = trusted_bytecode;
    if (!trusted_bytecode && bundle.size() >= kMinLocalBytecodeCacheSourceBytes &&
        try_load_cached_generation_artifact(store_ctx, generation, sha256_hex(bundle),
                                            bundle.size(), expected_meta, source_name,
                                            sealed_source, &cached_bytecode, &borrowed_source)) {
        launch_bundle = &cached_bytecode;
        launch_as_bytecode = true;
    }
    workerlet_worker* spawned = spawn_loaded_worker_from_plan(
        options, plan, bindings, *launch_bundle, launch_as_bytecode, source_name, &spawn_error,
        &expected_ready, borrowed_source ? borrowed_source->handle() : -1,
        borrowed_source ? borrowed_source->size() : 0);
    borrowed_source.reset();
    if (spawned == nullptr) {
        out.error = spawn_error;
        return out;
    }
    out.worker = spawned;

    // ---- READY handshake ----
    WorkerEventSource event_source;
    event_source.set_worker(out.worker);
    emit_deploy_stage(options.metrics, "load", "ok", options.application);
    const std::chrono::steady_clock::time_point deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(15);
    for (;;) {
        const workerlet_result flush = workerlet_worker_flush(out.worker);
        if (flush != WORKERLET_OK && flush != WORKERLET_WOULD_BLOCK) {
            destroy_unadopted_worker(out.worker);
            out.worker = nullptr;
            out.error = "worker flush failed";
            return out;
        }
        workerlet_event event = {};
        event.struct_size = sizeof(event);
        const workerlet_result result = workerlet_worker_next_event(out.worker, &event);
        if (result == WORKERLET_OK) {
            if (event.type == WORKERLET_EVENT_LOG) {
                WorkerEvent decoded;
                std::string log_error;
                if (!decode_worker_log_event(event, &decoded, &log_error)) {
                    destroy_unadopted_worker(out.worker);
                    out.worker = nullptr;
                    out.error = "invalid worker log before READY";
                    return out;
                }
                auto& log_extra = decoded.ensure_log_extra();
                log_extra.application_id = options.application;
                log_extra.generation_digest = generation;
                emit_worker_log(options.log, decoded);
                continue;
            }
            if (event.type == WORKERLET_EVENT_READY) {
                std::string ready_error;
                if (!verify_worker_ready(
                        std::vector<std::uint8_t>(event.payload.data,
                                                  event.payload.data + event.payload.size),
                        options.runtime_compatibility_id, expected_ready, &ready_error)) {
                    destroy_unadopted_worker(out.worker);
                    out.worker = nullptr;
                    out.error = ready_error;
                    emit_deploy_stage(options.metrics, "health", "fail", options.application);
                    return out;
                }
                out.ok = true;
                emit_log(options.log, LogLane::kControl,
                         {.event = log_events::kWorkerReady,
                          .app = options.application,
                          .generation = generation});
                count_event(options.metrics, "ready", options.application, generation);
                emit_deploy_stage(options.metrics, "health", "ok", options.application);
                return out;
            }
            if (event.type == WORKERLET_EVENT_ERROR) {
                const std::string detail(reinterpret_cast<const char*>(event.payload.data),
                                         event.payload.size);
                destroy_unadopted_worker(out.worker);
                out.worker = nullptr;
                out.error = detail.empty() ? "worker failed before READY" : detail;
                return out;
            }
            if (event.type == WORKERLET_EVENT_EXIT) {
                destroy_unadopted_worker(out.worker);
                out.worker = nullptr;
                out.error = "worker failed before READY";
                return out;
            }
            continue;
        }
        if (result != WORKERLET_WOULD_BLOCK) {
            destroy_unadopted_worker(out.worker);
            out.worker = nullptr;
            out.error = "worker event error";
            return out;
        }
        if (options.stop_requested != nullptr && options.stop_requested->load()) {
            destroy_unadopted_worker(out.worker);
            out.worker = nullptr;
            out.error = "worker READY interrupted";
            return out;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            destroy_unadopted_worker(out.worker);
            out.worker = nullptr;
            out.error = "worker READY timeout";
            return out;
        }
        const std::chrono::steady_clock::time_point wait_until =
            std::min(deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(100));
        event_source.wait(wait_until);
    }
}

struct WarmPoolResult {
    bool ok = false;
    std::vector<workerlet_worker*> workers;
    std::string error; // static text
};

WarmPoolResult warm_worker_pool(const ManagedHostOptions& options,
                                const GenerationStoreContext& store_ctx, const std::string& tenant,
                                std::uint32_t count, const std::vector<std::uint8_t>& bundle,
                                bool trusted_bytecode, const std::string& source_name,
                                const std::string& generation, const EffectiveConfig& effective,
                                const std::vector<std::pair<std::string, std::string>>& env_values,
                                const std::vector<EffectiveBinding>& bindings,
                                const CommittedBundleMeta* expected_meta,
                                const std::shared_ptr<GenerationSealedSource>& sealed_source) {
    WarmPoolResult out;
    out.workers.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index) {
        const WarmResult warm =
            warm_worker(options, store_ctx, tenant, bundle, trusted_bytecode, source_name,
                        generation, effective, env_values, bindings, expected_meta, sealed_source);
        if (!warm.ok) {
            for (workerlet_worker* worker : out.workers) {
                destroy_unadopted_worker(worker);
            }
            out.workers.clear();
            out.error = warm.error;
            return out;
        }
        out.workers.push_back(warm.worker);
    }
    out.ok = true;
    return out;
}

WorkerExecutor::WorkerFactory make_generation_factory(
    const ManagedHostOptions& options, const std::string& tenant,
    const std::vector<std::uint8_t>& bundle, const std::string& generation_digest,
    bool trusted_bytecode, const std::string& source_name, const EffectiveConfig& effective,
    const std::vector<std::pair<std::string, std::string>>& env_values,
    const std::vector<EffectiveBinding>& bindings, const CommittedBundleMeta& expected_bundle_meta,
    const std::shared_ptr<GenerationSealedSource>& sealed_source) {
    WorkerLaunchPlan plan;
    std::string configuration_error;
    const bool configured = build_managed_launch_plan(options, tenant, effective, env_values,
                                                      bindings, &plan, &configuration_error);
    const GenerationStoreContext store_ctx = make_store_context(options);
    const std::string expected_bundle_sha256 = sha256_hex(bundle);
    const std::size_t expected_bundle_size = bundle.size();
    const bool disk_backed = !options.state_root.empty() && !generation_digest.empty();
    const std::vector<std::uint8_t> inline_bundle =
        disk_backed ? std::vector<std::uint8_t>{} : bundle;
    WorkerExecutor::WorkerFactory factory =
        [options, store_ctx, plan, inline_bundle, generation_digest, expected_bundle_sha256,
         expected_bundle_size, expected_bundle_meta, sealed_source, disk_backed, trusted_bytecode,
         source_name, bindings, configured,
         configuration_error](workerlet_worker** out, std::string* factory_error) -> bool {
        if (!configured) {
            *factory_error = configuration_error;
            return false;
        }
        if (options.stop_requested != nullptr && options.stop_requested->load()) {
            *factory_error = "host stop requested";
            return false;
        }
        std::vector<std::uint8_t> loaded_bundle;
        std::shared_ptr<const ImmutableRoSourceHandle> borrowed_source;
        const std::vector<std::uint8_t>* bundle_ptr = &inline_bundle;
        bool launch_as_bytecode = trusted_bytecode;
        if (disk_backed && !trusted_bytecode &&
            expected_bundle_size >= kMinLocalBytecodeCacheSourceBytes &&
            try_load_cached_generation_artifact(
                store_ctx, generation_digest, expected_bundle_sha256, expected_bundle_size,
                expected_bundle_meta.has_stat ? &expected_bundle_meta : nullptr, source_name,
                sealed_source, &loaded_bundle, &borrowed_source)) {
            bundle_ptr = &loaded_bundle;
            launch_as_bytecode = true;
        } else if (disk_backed) {
            if (!read_verified_committed_bundle(store_ctx, generation_digest,
                                                expected_bundle_sha256, &loaded_bundle,
                                                factory_error)) {
                return false;
            }
            bundle_ptr = &loaded_bundle;
        }
        std::string spawn_error;
        workerlet_worker* worker = spawn_loaded_worker_from_plan(
            options, plan, bindings, *bundle_ptr, launch_as_bytecode, source_name, &spawn_error,
            nullptr, borrowed_source ? borrowed_source->handle() : -1,
            borrowed_source ? borrowed_source->size() : 0);
        borrowed_source.reset();
        if (worker == nullptr) {
            *factory_error = spawn_error;
            return false;
        }
        *out = worker;
        return true;
    };
    if (configured) {
        factory.expected_ready = plan.expected_ready;
    }
    return factory;
}

bool reserve_tenant_quota_for_deploy(ManagedHostOptions* options, const std::string& tenant,
                                     std::uint32_t min_ready, std::uint32_t warm_workers,
                                     std::string* error) {
    if (options->reserve_tenant_deploy) {
        return options->reserve_tenant_deploy(tenant, min_ready, warm_workers, error);
    }
    if (options->check_tenant_deploy && warm_workers > 0) {
        return options->check_tenant_deploy(tenant, min_ready, error);
    }
    return true;
}

void release_tenant_quota_for_deploy(ManagedHostOptions* options) {
    if (options != nullptr && options->release_tenant_deploy) {
        options->release_tenant_deploy();
    }
}

void release_pre_acquired_elastic(ManagedHostOptions* options, DeployOutcome* outcome) {
    if (options != nullptr && options->ledger != nullptr && outcome != nullptr &&
        outcome->pre_acquired_elastic > 0) {
        options->ledger->release_elastic(options->application, outcome->pre_acquired_elastic);
        outcome->pre_acquired_elastic = 0;
    }
}

bool reserve_deploy_capacity(ManagedHostOptions* options, const std::string& effective_tenant,
                             std::uint32_t min_ready, bool* replacement,
                             std::uint32_t* pre_acquired_elastic, std::string* error_out) {
    *pre_acquired_elastic = 0;
    if (options->ledger == nullptr) {
        return true;
    }
    *replacement = options->ledger->holds(options->application);
    bool reserved = *replacement ? options->ledger->reserve_replace(options->application, min_ready)
                                 : options->ledger->reserve_fresh(options->application, min_ready);
    while (!reserved && options->ledger->reaping_available() && options->reclaim_elastic_slot &&
           options->reclaim_elastic_slot()) {
        reserved = *replacement ? options->ledger->reserve_replace(options->application, min_ready)
                                : options->ledger->reserve_fresh(options->application, min_ready);
    }
    if (!reserved) {
        record_pool_rejection(options->metrics, options->log, options->application,
                              effective_tenant, {}, "host_capacity_exhausted");
        if (error_out != nullptr) {
            *error_out = "worker capacity exceeded";
        }
        return false;
    }
    if (min_ready == 0) {
        bool elastic_ok = options->ledger->try_acquire_elastic(options->application);
        while (!elastic_ok && options->ledger->reaping_available() &&
               options->reclaim_elastic_slot && options->reclaim_elastic_slot()) {
            elastic_ok = options->ledger->try_acquire_elastic(options->application);
        }
        if (!elastic_ok) {
            options->ledger->abort_reserve(options->application, min_ready, *replacement);
            record_pool_rejection(options->metrics, options->log, options->application,
                                  effective_tenant, {}, "host_capacity_exhausted");
            if (error_out != nullptr) {
                *error_out = "worker capacity exceeded";
            }
            return false;
        }
        *pre_acquired_elastic = 1;
    }
    return true;
}

bool finish_activation(ManagedHostOptions* options, DeployOutcome* outcome,
                       const std::vector<workerlet_worker*>& warm, const std::string& version,
                       const std::string& generation_digest, const ManagedDir& app_state_dir,
                       bool replacement, OperationStatus* status) {
    status->state = OperationState::kActivating;
    outcome->workers = warm;
    std::string plan_error;
    auto plan = options->prepare_activation(options->application, *outcome, &plan_error);
    outcome->workers.clear();
    if (plan == nullptr) {
        release_pre_acquired_elastic(options, outcome);
        if (options->ledger)
            options->ledger->abort_reserve(options->application, outcome->effective.min_ready,
                                           replacement);
        release_tenant_quota_for_deploy(options);
        status->state = OperationState::kFailed;
        status->error = plan_error.empty() ? "cannot activate the new generation" : plan_error;
        outcome->error = status->error;
        return false;
    }
    const auto capacity = plan->new_pool ? plan->new_pool->capacity_lease() : nullptr;
    if (capacity && replacement && (!plan->old_pool || !plan->old_pool->capacity_lease())) {
        options->abort_activation(plan.get());
        plan->new_pool->stop_and_join();
        capacity->abort(true);
        release_tenant_quota_for_deploy(options);
        status->state = OperationState::kFailed;
        status->error = "replacement capacity ownership missing";
        outcome->error = status->error;
        return false;
    }
    // ---- persist (may fail) ----
    ActiveStateDocument document;
    document.state = ActiveServiceState::kActive;
    document.application = options->application;
    if (!outcome->tenant.empty() && outcome->tenant != options->application) {
        document.tenant = outcome->tenant;
    }
    document.version = version;
    document.generation = generation_digest;
    ManagedActiveStateFilesystem filesystem(app_state_dir);
    const ActiveStatePersistResult persisted =
        persist_active_state(document, outcome->operation_id, filesystem);
    if (!persisted.ok) {
        options->abort_activation(plan.get());
        if (plan->new_pool)
            plan->new_pool->stop_and_join();
        if (options->ledger != nullptr) {
            if (capacity)
                capacity->abort(replacement);
            else
                options->ledger->abort_reserve(options->application, outcome->effective.min_ready,
                                               replacement);
        }
        release_tenant_quota_for_deploy(options);
        status->state = OperationState::kFailed;
        status->error = "cannot persist active state";
        outcome->error = status->error;
        return false;
    }
    // ---- commit (noexcept; see activation_transaction.h) ----
    if (options->ledger != nullptr) {
        if (capacity) {
            if (replacement)
                capacity->activate_replacement(plan->old_pool ? plan->old_pool->capacity_lease()
                                                              : nullptr);
            else
                capacity->activate_fresh();
        } else if (replacement) {
            options->ledger->commit_replace(options->application, outcome->effective.min_ready,
                                            options->ledger->steady_of(options->application));
        } else {
            options->ledger->commit_fresh(options->application);
        }
    }
    options->commit_activation(plan.get());
    release_tenant_quota_for_deploy(options);
    status->state = OperationState::kActive;
    outcome->ok = true;
    emit_deploy_stage(options->metrics, "activate", "ok", options->application);
    emit_log(options->log, LogLane::kControl,
             {.event = log_events::kDeployStage,
              .app = options->application,
              .generation = generation_digest,
              .stage = "activate",
              .result = "ok"});
    return true;
}

struct PreparedDeployment {
    bool ok = false;
    std::string error;
    std::vector<std::uint8_t> bundle_bytes;
    SelectedArtifactKind selected = SelectedArtifactKind::kSource;
    std::string source_name;
    EffectiveConfig effective;
    std::vector<std::pair<std::string, std::string>> env_values;
    std::string generation_digest;
    std::vector<EffectiveBinding> bindings;
    std::string bindings_json;
    std::vector<std::uint8_t> source_bytes;
    std::vector<std::uint8_t> bytecode_bytes;
    std::string attestation_json_text;
    std::vector<std::uint8_t> signature_bytes;
    std::string attestation_digest;
    std::string workerlet_json;
    std::string env_metadata_json;
    std::string fallback_reason;
};

PreparedDeployment prepare_deployment(ManagedHostOptions* options, const std::string& version,
                                      OperationStatus* status) {
    PreparedDeployment prepared;
    const auto fail = [&](const std::string& message) {
        status->state = OperationState::kFailed;
        status->error = message;
        prepared.error = message;
    };

    // ---- 1. safe-read the version artifacts ----
    const SafeReadResult artifacts =
        options->applications_root_dir != nullptr
            ? safe_read_version_artifacts_dir(*options->applications_root_dir, options->application,
                                              version, kMaxVersionArtifactTotalBytes)
            : SafeReadResult{
                  SafeReadErrorCode::kInvalidPath, "applications root not configured", {}, {}};
    if (artifacts.code != SafeReadErrorCode::kNone) {
        fail(artifacts.message);
        return prepared;
    }

    // ---- 2-4. artifact selection with real attestation verification ----
    SelectedArtifactKind selected = SelectedArtifactKind::kSource;
    std::string attestation_digest;
    std::string source_name;
    std::string attestation_json_text;
    if (artifacts.artifacts.has_bytecode) {
        attestation_json_text.assign(artifacts.artifacts.attestation.bytes.begin(),
                                     artifacts.artifacts.attestation.bytes.end());
        ArtifactSelectionInput sel_in;
        sel_in.policy = ArtifactSelectionPolicy::kAutoFallback;
        sel_in.application = options->application;
        sel_in.version = version;
        sel_in.entry_name.clear();
        sel_in.runtime_compatibility_id = options->runtime_compatibility_id;
        sel_in.trusted_keys = std::span<const TrustedBytecodeKey>(options->trusted_keys.data(),
                                                                  options->trusted_keys.size());
        sel_in.source_bytes = std::span<const std::uint8_t>(
            artifacts.artifacts.bundle.bytes.data(), artifacts.artifacts.bundle.bytes.size());
        sel_in.bytecode_bytes = std::span<const std::uint8_t>(
            artifacts.artifacts.bytecode.bytes.data(), artifacts.artifacts.bytecode.bytes.size());
        sel_in.attestation_json = std::string_view(attestation_json_text);
        sel_in.signature_bytes = std::span<const std::uint8_t>(
            artifacts.artifacts.signature.bytes.data(), artifacts.artifacts.signature.bytes.size());
        sel_in.preserve_attested_source_name_on_fallback = true;

        const ArtifactSelectionResult sel = select_worker_artifact(sel_in);
        if (!sel.ok) {
            fail(sel.error);
            return prepared;
        }
        selected = sel.selected;
        source_name = sel.source_name;
        attestation_digest = sel.attestation_digest;
        prepared.fallback_reason = sel.fallback_reason;
    }
    prepared.bundle_bytes = selected == SelectedArtifactKind::kTrustedBytecode
                                ? artifacts.artifacts.bytecode.bytes
                                : artifacts.artifacts.bundle.bytes;

    // ---- 5. authoritative schema, then policy + secret compilation ----
    const std::string workerlet_json(artifacts.artifacts.workerlet_json.bytes.begin(),
                                     artifacts.artifacts.workerlet_json.bytes.end());
    const ConfigValidationResult validated =
        validate_config_json(ConfigDocument::kApplication, workerlet_json);
    if (!validated.ok) {
        fail("workerlet.json rejected at " + validated.error.path + ": " + validated.error.message);
        return prepared;
    }
    if (selected == SelectedArtifactKind::kSource && attestation_digest.empty()) {
        source_name = derive_managed_source_name(options->application, version, workerlet_json,
                                                 /*bytecode_attestation_present=*/false);
        if (source_name.empty()) {
            fail("workerlet.json has no usable entry");
            return prepared;
        }
    }
    AppRequest app_request;
    std::string config_error;
    if (!parse_app_request(artifacts.artifacts.workerlet_json.bytes, &app_request, &config_error)) {
        fail(config_error);
        return prepared;
    }

    std::vector<AppBindingRequest> binding_requests;
    {
        std::string binding_parse_error;
        if (!parse_app_bindings(artifacts.artifacts.workerlet_json.bytes, &binding_requests,
                                &binding_parse_error)) {
            fail(binding_parse_error);
            return prepared;
        }
        if (!binding_requests.empty() && options->bindings_root.empty() &&
            !options->binding_registry_loaded) {
            fail("bindings requested by app but bindingsRoot is not configured");
            return prepared;
        }
    }

    std::vector<std::string> key_ids;
    std::size_t env_secret_count = 0;
    collect_env_and_binding_secret_key_ids(app_request, binding_requests, &key_ids,
                                           &env_secret_count);
    std::vector<SecretFileOutcome> outcomes;
    if (!key_ids.empty()) {
        if (!has_secret_root_configured(*options)) {
            fail("secret root not configured");
            return prepared;
        }
        ManagedDir app_secret_dir;
        if (!open_verified_app_secret_dir(*options, &app_secret_dir)) {
            fail("secret app directory unverified");
            return prepared;
        }
        outcomes = read_secret_files(app_secret_dir, key_ids);
    }

    const ManagedEnvPolicyCompileResult env_policy = compile_managed_env_and_policy(
        options->application, options->host_policy, app_request, outcomes);
    if (!env_policy.ok) {
        fail(env_policy.error);
        return prepared;
    }
    const std::string snapshot_revision = env_policy.snapshot.snapshot.secret_revision();
    prepared.env_values = env_policy.env_values;
    prepared.effective = env_policy.compiled.effective;
    const PolicyCompileResult& compiled = env_policy.compiled;
    const SecretSnapshotCompileResult& snapshot = env_policy.snapshot;

    // ---- 5b. Binding v1 compilation ----
    std::string binding_set_digest;
    if (!options->bindings_root.empty() && !binding_requests.empty()) {
        const BindingRegistrySnapshot* registry = &options->binding_registry;
        BindingRegistrySnapshot fallback;
        if (!options->binding_registry_loaded) {
            std::string scan_error;
            if (!scan_bindings_root(options->bindings_root, default_binding_allowed_owners(),
                                    &fallback, &scan_error)) {
                fail(scan_error);
                return prepared;
            }
            registry = &fallback;
        }
        BindingCompileResult binding_result =
            compile_effective_bindings(*registry, binding_requests);
        if (!binding_result.ok) {
            fail(binding_result.error);
            return prepared;
        }
        prepared.bindings = std::move(binding_result.bindings);
        std::string binding_secret_error;
        if (!attach_resolved_binding_secrets(&prepared.bindings, outcomes, env_secret_count,
                                             /*verify_existing_revision=*/false,
                                             &binding_secret_error)) {
            fail(binding_secret_error);
            return prepared;
        }
        binding_set_digest = refresh_binding_set_digest(&prepared.bindings);
        prepared.bindings_json = serialize_bindings_snapshot(prepared.bindings);
        if (prepared.bindings_json.empty()) {
            fail("binding snapshot serialization failed");
            return prepared;
        }
    }

    // ---- 6. real generation identity ----
    GenerationIdentityInput identity;
    identity.application_id = options->application;
    identity.source_digest = sha256_raw_hex(
        std::string_view(reinterpret_cast<const char*>(artifacts.artifacts.bundle.bytes.data()),
                         artifacts.artifacts.bundle.bytes.size()));
    identity.bytecode_attestation_digest = attestation_digest;
    identity.selected_artifact = selected;
    identity.normalized_app_config_digest = compiled.effective.app_config_digest;
    identity.effective_policy_digest = compiled.effective.effective_digest;
    identity.effective_resource_digest = compiled.effective.effective_digest;
    identity.host_config_digest = host_policy_identity(options->host_policy);
    identity.secret_revision = snapshot_revision;
    identity.runtime_compatibility_id = options->runtime_compatibility_id;
    identity.binding_set_digest = std::move(binding_set_digest);
    identity.protocol_limits_digest =
        compute_protocol_limits_digest(4, protocol_limits_from_config(options->channels));
    prepared.generation_digest = compute_generation_digest(identity);
    prepared.selected = selected;
    prepared.source_name = std::move(source_name);
    prepared.source_bytes = artifacts.artifacts.bundle.bytes;
    prepared.bytecode_bytes = artifacts.artifacts.bytecode.bytes;
    prepared.attestation_json_text = std::move(attestation_json_text);
    prepared.signature_bytes = artifacts.artifacts.signature.bytes;
    prepared.attestation_digest = std::move(attestation_digest);
    prepared.workerlet_json = workerlet_json;
    prepared.env_metadata_json = snapshot.snapshot.effective_environment_json();
    prepared.ok = true;
    return prepared;
}

DeployOutcome run_deploy_operation(ManagedHostOptions* options, const std::string& version,
                                   const std::string& tenant, OperationStatus* status) {
    DeployOutcome outcome;
    outcome.operation_id = unique_operation_id();
    status->operation_id = outcome.operation_id;
    status->version = version;
    status->state = OperationState::kValidating;
    if (!options->prepare_activation || !options->commit_activation || !options->abort_activation) {
        outcome.error = "activation transaction misconfigured";
        status->state = OperationState::kFailed;
        status->error = outcome.error;
        return outcome;
    }
    if (!tenant.empty() && !valid_tenant_id(tenant)) {
        outcome.error = "invalid tenant id";
        status->state = OperationState::kFailed;
        status->error = outcome.error;
        return outcome;
    }
    const std::string effective_tenant = tenant.empty() ? options->application : tenant;
    outcome.tenant = effective_tenant;

    // ---- 1-6. prepare pipeline ----
    const PreparedDeployment prepared = prepare_deployment(options, version, status);
    if (!prepared.ok) {
        outcome.error = prepared.error;
        return outcome;
    }
    std::string diag_fields;
    {
        WorkerResourceConfigInput res_in;
        res_in.worker_path = options->worker_path;
        res_in.effective = prepared.effective;
        res_in.isolation_required_mask = options->host_policy.effective_isolation_required_mask;
        res_in.cgroup_root = options->host_policy.effective_isolation_cgroup_root;
        res_in.local_mode = false;
        workerlet_worker_config diag_config{};
        workerlet_resource_limits diag_limits{};
        bool diag_has_limits = false;
        ResourceLimitDiagnostics diag;
        std::string diag_error;
        if (prepare_worker_resource_config(res_in, &diag_config, &diag_limits, &diag_has_limits,
                                           &diag, &diag_error)) {
            diag_fields = format_resource_limits_fields_json(diag);
        }
    }
    emit_deploy_stage(options->metrics, "validate", "ok", options->application);
    emit_log(options->log, LogLane::kControl,
             {.event = log_events::kDeployStage,
              .app = options->application,
              .generation = prepared.generation_digest,
              .stage = "validate",
              .result = "ok",
              .fields = diag_fields});

    const SelectedArtifactKind selected = prepared.selected;
    std::string source_name = prepared.source_name;
    const EffectiveConfig& effective = prepared.effective;
    const std::vector<std::pair<std::string, std::string>>& env_values = prepared.env_values;
    const std::string& generation_digest = prepared.generation_digest;
    const std::vector<std::uint8_t>& bundle_bytes = prepared.bundle_bytes;
    const GenerationStoreContext store_ctx = make_store_context(*options);

    // ---- 7. immutable version mapping gate ----
    if (!is_valid_managed_component(version)) {
        outcome.error = "invalid version id";
        status->state = OperationState::kFailed;
        return outcome;
    }
    ManagedDir state_dir;
    if (!open_verified_state_root(options->state_root, &state_dir)) {
        outcome.error = "cannot open state root";
        status->state = OperationState::kFailed;
        return outcome;
    }
    ManagedDir app_state_dir;
    if (!open_verified_app_state_dir(state_dir, options->application, /*create=*/true,
                                     &app_state_dir)) {
        outcome.error = "cannot prepare state directories";
        status->state = OperationState::kFailed;
        return outcome;
    }
    AppOperationLock app_lock(options->application);
    const int mapping = check_version_mapping(app_state_dir, version, generation_digest);
    if (mapping == -2) {
        outcome.error = "cannot read version mapping";
        status->state = OperationState::kFailed;
        return outcome;
    }
    if (mapping == 1) {
        outcome.error = "version id already published with different content";
        status->state = OperationState::kFailed;
        return outcome;
    }
    if (mapping == 0) {
        status->state = OperationState::kValidating;
        const ValidatedGeneration validated =
            validate_committed_generation(app_state_dir, store_ctx, generation_digest);
        if (!validated.ok) {
            status->state = OperationState::kFailed;
            status->error = validated.error;
            outcome.error = validated.error;
            return outcome;
        }
        status->state = OperationState::kWarming;
        const std::vector<std::uint8_t> bundle(validated.bundle_bin.begin(),
                                               validated.bundle_bin.end());
        const std::uint32_t warm_count = std::max<std::uint32_t>(1U, validated.effective.min_ready);
        {
            std::string tenant_error;
            if (!reserve_tenant_quota_for_deploy(options, effective_tenant,
                                                 validated.effective.min_ready, warm_count,
                                                 &tenant_error)) {
                status->state = OperationState::kFailed;
                status->error = tenant_error.empty() ? "tenant quota exceeded" : tenant_error;
                outcome.error = status->error;
                return outcome;
            }
        }
        bool replacement = false;
        std::uint32_t pre_acquired_elastic = 0;
        std::string reserve_error;
        if (!reserve_deploy_capacity(options, effective_tenant, validated.effective.min_ready,
                                     &replacement, &pre_acquired_elastic, &reserve_error)) {
            release_tenant_quota_for_deploy(options);
            status->state = OperationState::kFailed;
            status->error = reserve_error;
            outcome.error = status->error;
            return outcome;
        }
        outcome.pre_acquired_elastic = pre_acquired_elastic;
        if (validated.selected == SelectedArtifactKind::kSource) {
            ensure_generation_local_bytecode_cache(
                app_state_dir, store_ctx, generation_digest, bundle, validated.source_name,
                validated.effective.strict_sandbox, outcome.operation_id);
        }
        const CommittedBundleMeta expected_bundle_meta =
            (validated.selected == SelectedArtifactKind::kSource &&
             bundle.size() >= kMinLocalBytecodeCacheSourceBytes)
                ? capture_committed_bundle_meta(store_ctx, generation_digest, bundle.size())
                : CommittedBundleMeta{};
        auto sealed_source = std::make_shared<GenerationSealedSource>();
        const WarmPoolResult warm = warm_worker_pool(
            *options, store_ctx, effective_tenant, warm_count, bundle,
            validated.selected == SelectedArtifactKind::kTrustedBytecode, validated.source_name,
            generation_digest, validated.effective, validated.env_values, validated.bindings,
            expected_bundle_meta.has_stat ? &expected_bundle_meta : nullptr, sealed_source);
        if (!warm.ok) {
            release_pre_acquired_elastic(options, &outcome);
            if (options->ledger != nullptr) {
                options->ledger->abort_reserve(options->application, validated.effective.min_ready,
                                               replacement);
            }
            release_tenant_quota_for_deploy(options);
            status->state = OperationState::kFailed;
            status->error = warm.error;
            outcome.error = warm.error;
            return outcome;
        }
        state_dir.reset();
        outcome.version = version;
        outcome.generation_digest = generation_digest;
        outcome.effective = validated.effective;
        outcome.generation_factory = make_generation_factory(
            *options, effective_tenant, bundle, generation_digest,
            validated.selected == SelectedArtifactKind::kTrustedBytecode, validated.source_name,
            validated.effective, validated.env_values, validated.bindings, expected_bundle_meta,
            sealed_source);
        outcome.release_idle_resources = [sealed_source] { sealed_source->release(); };
        finish_activation(options, &outcome, warm.workers, version, generation_digest,
                          app_state_dir, replacement, status);
        return outcome;
    }

    // mapping == -1: first publish of this Version ID; stage and commit it.
    status->state = OperationState::kStaging;
    PreparedGenerationSnapshot snapshot;
    snapshot.generation_digest = generation_digest;
    snapshot.selected = selected;
    snapshot.source_name = source_name;
    snapshot.bundle_bytes = bundle_bytes;
    snapshot.source_bytes = prepared.source_bytes;
    snapshot.bytecode_bytes = prepared.bytecode_bytes;
    snapshot.attestation_json_text = prepared.attestation_json_text;
    snapshot.signature_bytes = prepared.signature_bytes;
    snapshot.attestation_digest = prepared.attestation_digest;
    snapshot.effective_json = effective.effective_json;
    snapshot.env_metadata_json = prepared.env_metadata_json;
    snapshot.bindings_json = prepared.bindings_json;
    snapshot.workerlet_json = prepared.workerlet_json;
    snapshot.fallback_reason = prepared.fallback_reason;
    snapshot.strict_sandbox = effective.strict_sandbox;

    const StageCommitResult stage_result = stage_and_commit_generation(
        state_dir, app_state_dir, store_ctx, outcome.operation_id, version, snapshot);
    if (!stage_result.ok) {
        outcome.error = stage_result.error;
        status->state = OperationState::kFailed;
        status->error = outcome.error;
        return outcome;
    }
    const bool shared_generation = stage_result.shared_generation;
    source_name = stage_result.resolved_source_name;

    emit_deploy_stage(options->metrics, "stage", "ok", options->application);
    emit_log(options->log, LogLane::kControl,
             {.event = log_events::kDeployStage,
              .app = options->application,
              .generation = generation_digest,
              .stage = "stage",
              .result = "ok"});

    // ---- 9. immutable version mapping, after the generation commit ----
    std::string error;
    if (!write_version_mapping(app_state_dir, version, generation_digest, &error)) {
        outcome.error = error.empty() ? "cannot record version mapping" : error;
        status->state = OperationState::kFailed;
        return outcome;
    }
    state_dir.reset();

    // ---- 10-12. worker warm-up ----
    const std::uint32_t warm_count = std::max<std::uint32_t>(1U, effective.min_ready);
    {
        std::string tenant_error;
        if (!reserve_tenant_quota_for_deploy(options, effective_tenant, effective.min_ready,
                                             warm_count, &tenant_error)) {
            status->state = OperationState::kFailed;
            status->error = tenant_error.empty() ? "tenant quota exceeded" : tenant_error;
            outcome.error = status->error;
            return outcome;
        }
    }
    bool replacement = false;
    std::uint32_t pre_acquired_elastic = 0;
    std::string reserve_error;
    if (!reserve_deploy_capacity(options, effective_tenant, effective.min_ready, &replacement,
                                 &pre_acquired_elastic, &reserve_error)) {
        release_tenant_quota_for_deploy(options);
        status->state = OperationState::kFailed;
        status->error = reserve_error;
        outcome.error = status->error;
        return outcome;
    }
    outcome.pre_acquired_elastic = pre_acquired_elastic;
    status->state = OperationState::kWarming;
    if (shared_generation && selected == SelectedArtifactKind::kSource) {
        ensure_generation_local_bytecode_cache(app_state_dir, store_ctx, generation_digest,
                                               bundle_bytes, source_name, effective.strict_sandbox,
                                               outcome.operation_id);
    }
    const CommittedBundleMeta expected_bundle_meta =
        (selected == SelectedArtifactKind::kSource &&
         bundle_bytes.size() >= kMinLocalBytecodeCacheSourceBytes)
            ? capture_committed_bundle_meta(store_ctx, generation_digest, bundle_bytes.size())
            : CommittedBundleMeta{};
    auto sealed_source = std::make_shared<GenerationSealedSource>();
    const WarmPoolResult warm = warm_worker_pool(
        *options, store_ctx, effective_tenant, warm_count, bundle_bytes,
        selected == SelectedArtifactKind::kTrustedBytecode, source_name, generation_digest,
        effective, env_values, prepared.bindings,
        expected_bundle_meta.has_stat ? &expected_bundle_meta : nullptr, sealed_source);
    if (!warm.ok) {
        release_pre_acquired_elastic(options, &outcome);
        if (options->ledger != nullptr) {
            options->ledger->abort_reserve(options->application, effective.min_ready, replacement);
        }
        release_tenant_quota_for_deploy(options);
        status->state = OperationState::kFailed;
        status->error = warm.error;
        outcome.error = warm.error;
        return outcome;
    }
    outcome.version = version;
    outcome.generation_digest = generation_digest;
    outcome.effective = effective;
    outcome.generation_factory = make_generation_factory(
        *options, effective_tenant, bundle_bytes, generation_digest,
        selected == SelectedArtifactKind::kTrustedBytecode, source_name, effective, env_values,
        prepared.bindings, expected_bundle_meta, sealed_source);
    outcome.release_idle_resources = [sealed_source] { sealed_source->release(); };
    finish_activation(options, &outcome, warm.workers, version, generation_digest, app_state_dir,
                      replacement, status);
    return outcome;
}

DeployOutcome run_retire_operation(ManagedHostOptions* options, OperationStatus* status) {
    DeployOutcome outcome;
    outcome.operation_id = unique_operation_id();
    status->operation_id = outcome.operation_id;
    if (!options->prepare_retire || !options->commit_retire || !options->abort_retire) {
        outcome.error = "retire transaction misconfigured";
        status->state = OperationState::kFailed;
        status->error = outcome.error;
        return outcome;
    }
    ManagedDir state_dir;
    if (!open_verified_state_root(options->state_root, &state_dir)) {
        outcome.error = "cannot open state root";
        status->state = OperationState::kFailed;
        return outcome;
    }
    ManagedDir app_state_dir;
    if (!open_verified_app_state_dir(state_dir, options->application, /*create=*/false,
                                     &app_state_dir)) {
        outcome.error = "cannot open app state directory";
        status->state = OperationState::kFailed;
        return outcome;
    }
    state_dir.reset();
    AppOperationLock app_lock(options->application);
    ManagedActiveStateFilesystem filesystem(app_state_dir);
    const ActiveStateReadResult current = filesystem.read_active_file();
    ActiveStateDocument document;
    document.state = ActiveServiceState::kRetired;
    document.application = options->application;
    if (current.status == ActiveStateIoStatus::kOk) {
        const ActiveStateDocumentResult parsed =
            parse_active_state_json(options->application, current.bytes);
        if (parsed.ok) {
            document.tenant = parsed.document.tenant;
            if (parsed.document.state == ActiveServiceState::kRetired) {
                document.previous_version = parsed.document.previous_version;
                document.previous_generation = parsed.document.previous_generation;
            } else {
                document.previous_version = parsed.document.version;
                document.previous_generation = parsed.document.generation;
            }
        }
    }
    std::string plan_error;
    auto plan = options->prepare_retire(options->application, &plan_error);
    if (!plan) {
        outcome.error = plan_error.empty() ? "cannot prepare the retire" : plan_error;
        status->state = OperationState::kFailed;
        status->error = outcome.error;
        return outcome;
    }
    const ActiveStatePersistResult persisted =
        persist_active_state(document, outcome.operation_id, filesystem);
    if (!persisted.ok) {
        options->abort_retire(plan.get());
        outcome.error = "cannot persist retire tombstone";
        status->state = OperationState::kFailed;
        return outcome;
    }
    if (options->ledger != nullptr) {
        const auto capacity = plan->pool ? plan->pool->capacity_lease() : nullptr;
        if (capacity)
            capacity->begin_drain();
        else
            options->ledger->begin_retire(options->application,
                                          options->ledger->steady_of(options->application));
    }
    options->commit_retire(plan.get());
    status->state = OperationState::kActive;
    outcome.ok = true;
    if (options->metrics != nullptr) {
        options->metrics->count_recovery_retire(options->application);
        refresh_log_dropped(options->metrics, options->log, options->application);
    }
    emit_log(options->log, LogLane::kControl,
             {.event = log_events::kRetire, .app = options->application, .result = "ok"});
    return outcome;
}

DeployOutcome run_quarantine_operation(ManagedHostOptions* options,
                                       const std::string& expected_generation,
                                       OperationStatus* status,
                                       const std::function<bool()>& still_current) {
    DeployOutcome outcome;
    outcome.operation_id = unique_operation_id();
    status->operation_id = outcome.operation_id;
    ManagedDir state_dir;
    if (!open_verified_state_root(options->state_root, &state_dir)) {
        outcome.error = "cannot open state root";
        status->state = OperationState::kFailed;
        return outcome;
    }
    ManagedDir app_state_dir;
    if (!open_verified_app_state_dir(state_dir, options->application, /*create=*/false,
                                     &app_state_dir)) {
        outcome.error = "cannot open app state directory";
        status->state = OperationState::kFailed;
        return outcome;
    }
    state_dir.reset();
    ManagedActiveStateFilesystem filesystem(app_state_dir);
    AppOperationLock app_lock(options->application);
    if (still_current && !still_current()) {
        outcome.ok = true;
        status->state = OperationState::kActive;
        return outcome;
    }
    const ActiveStateReadResult current = filesystem.read_active_file();
    if (current.status == ActiveStateIoStatus::kNotFound) {
        outcome.ok = true;
        status->state = OperationState::kActive;
        return outcome;
    }
    if (current.status != ActiveStateIoStatus::kOk) {
        outcome.error = "cannot read active state";
        status->state = OperationState::kFailed;
        return outcome;
    }
    const ActiveStateDocumentResult parsed =
        parse_active_state_json(options->application, current.bytes);
    if (!parsed.ok) {
        outcome.error = "cannot parse active state";
        status->state = OperationState::kFailed;
        return outcome;
    }
    if (parsed.document.state != ActiveServiceState::kActive) {
        outcome.ok = true;
        status->state = OperationState::kActive;
        return outcome;
    }
    if (parsed.document.generation != expected_generation) {
        outcome.ok = true;
        status->state = OperationState::kActive;
        return outcome;
    }
    ActiveStateDocument document;
    document.state = ActiveServiceState::kQuarantined;
    document.application = options->application;
    document.tenant = parsed.document.tenant;
    document.version = parsed.document.version;
    document.generation = parsed.document.generation;
    document.reason = std::string(kCrashBudgetExceededReason);
    const ActiveStatePersistResult persisted =
        persist_active_state(document, outcome.operation_id, filesystem);
    if (!persisted.ok) {
        outcome.error = "cannot persist quarantine tombstone";
        status->state = OperationState::kFailed;
        return outcome;
    }
    status->state = OperationState::kActive;
    outcome.ok = true;
    if (options->metrics != nullptr) {
        options->metrics->count_recovery_quarantine(options->application);
        refresh_log_dropped(options->metrics, options->log, options->application);
    }
    emit_log(options->log, LogLane::kControl,
             {.event = log_events::kQuarantine, .app = options->application, .result = "ok"});
    return outcome;
}

DeployOutcome run_recover_operation(ManagedHostOptions* options, OperationStatus* status) {
    DeployOutcome outcome;
    outcome.operation_id = unique_operation_id();
    status->operation_id = outcome.operation_id;
    ManagedDir state_dir;
    ManagedFsError err = ManagedFsError::kOk;
    if (!open_verified_state_root(options->state_root, &state_dir, &err)) {
        if (err == ManagedFsError::kNotFound) {
            outcome.ok = true;
            return outcome;
        }
        outcome.error = "cannot open state root";
        status->state = OperationState::kFailed;
        return outcome;
    }
    ManagedDir app_state_dir;
    if (!open_verified_app_state_dir(state_dir, options->application, /*create=*/false,
                                     &app_state_dir, &err)) {
        if (err == ManagedFsError::kNotFound) {
            outcome.ok = true;
            return outcome;
        }
        outcome.error = "cannot open app state directory";
        status->state = OperationState::kFailed;
        return outcome;
    }
    state_dir.reset();
    AppOperationLock app_lock(options->application);
    ManagedActiveStateFilesystem filesystem(app_state_dir);
    const ActiveStateRecoveryResult recovered =
        recover_active_state(options->application, filesystem);
    if (!recovered.ok) {
        outcome.error = "active state recovery failed";
        status->state = OperationState::kFailed;
        status->error = outcome.error;
        return outcome;
    }
    outcome.recovery_action = recovered.action;
    if (recovered.action != ActiveStateRecoveryAction::kActivate) {
        outcome.ok = true;
        return outcome;
    }
    status->version = recovered.document.version;
    const std::string& active_generation = recovered.document.generation;
    const GenerationStoreContext store_ctx = make_store_context(*options);
    status->state = OperationState::kValidating;
    const ValidatedGeneration validated =
        validate_committed_generation(app_state_dir, store_ctx, active_generation);
    if (!validated.ok) {
        outcome.error = validated.error;
        status->state = OperationState::kFailed;
        status->error = outcome.error;
        return outcome;
    }
    status->state = OperationState::kWarming;
    const std::vector<std::uint8_t> bundle(validated.bundle_bin.begin(),
                                           validated.bundle_bin.end());
    const std::string effective_tenant(recovered.document.effective_tenant());
    const std::uint32_t warm_count = validated.effective.min_ready;
    {
        std::string tenant_error;
        if (!reserve_tenant_quota_for_deploy(options, effective_tenant,
                                             validated.effective.min_ready, warm_count,
                                             &tenant_error)) {
            status->state = OperationState::kFailed;
            status->error = tenant_error.empty() ? "tenant quota exceeded" : tenant_error;
            outcome.error = status->error;
            return outcome;
        }
    }
    if (options->ledger != nullptr &&
        !options->ledger->reserve_fresh(options->application, validated.effective.min_ready)) {
        release_tenant_quota_for_deploy(options);
        record_pool_rejection(options->metrics, options->log, options->application,
                              effective_tenant, active_generation, "host_capacity_exhausted");
        status->state = OperationState::kFailed;
        status->error = "worker capacity exceeded";
        outcome.error = status->error;
        return outcome;
    }
    if (validated.selected == SelectedArtifactKind::kSource) {
        ensure_generation_local_bytecode_cache(
            app_state_dir, store_ctx, active_generation, bundle, validated.source_name,
            validated.effective.strict_sandbox, outcome.operation_id);
    }
    const CommittedBundleMeta expected_bundle_meta =
        (validated.selected == SelectedArtifactKind::kSource &&
         bundle.size() >= kMinLocalBytecodeCacheSourceBytes)
            ? capture_committed_bundle_meta(store_ctx, active_generation, bundle.size())
            : CommittedBundleMeta{};
    auto sealed_source = std::make_shared<GenerationSealedSource>();
    WarmPoolResult warm = warm_worker_pool(
        *options, store_ctx, effective_tenant, validated.effective.min_ready, bundle,
        validated.selected == SelectedArtifactKind::kTrustedBytecode, validated.source_name,
        active_generation, validated.effective, validated.env_values, validated.bindings,
        expected_bundle_meta.has_stat ? &expected_bundle_meta : nullptr, sealed_source);
    if (!warm.ok) {
        if (options->ledger != nullptr) {
            options->ledger->abort_reserve(options->application, validated.effective.min_ready,
                                           /*replacement=*/false);
        }
        release_tenant_quota_for_deploy(options);
        status->state = OperationState::kFailed;
        status->error = warm.error;
        outcome.error = warm.error;
        return outcome;
    }
    release_tenant_quota_for_deploy(options);
    status->state = OperationState::kActive;
    outcome.ok = true;
    outcome.version = recovered.document.version;
    outcome.generation_digest = active_generation;
    outcome.tenant = effective_tenant;
    outcome.effective = validated.effective;
    outcome.generation_factory =
        make_generation_factory(*options, effective_tenant, bundle, active_generation,
                                validated.selected == SelectedArtifactKind::kTrustedBytecode,
                                validated.source_name, validated.effective, validated.env_values,
                                validated.bindings, expected_bundle_meta, sealed_source);
    outcome.release_idle_resources = [sealed_source] { sealed_source->release(); };
    outcome.workers = std::move(warm.workers);
    return outcome;
}

} // namespace

DeployOutcome managed_deploy(ManagedHostOptions* options, const std::string& version,
                             OperationStatus* status) {
    return managed_deploy(options, version,
                          options != nullptr ? options->application : std::string(), status);
}

DeployOutcome managed_deploy(ManagedHostOptions* options, const std::string& version,
                             const std::string& tenant, OperationStatus* status) {
    DeployOutcome outcome;
    if (options == nullptr || !has_applications_root_configured(*options) ||
        options->worker_path.empty() || version.empty()) {
        outcome.error = "invalid managed host arguments";
        return outcome;
    }
    outcome = run_deploy_operation(options, version, tenant, status);
    record_operation(outcome.operation_id, *status);
    if (options->metrics != nullptr) {
        const bool ok = status->state == OperationState::kActive;
        options->metrics->count_deploy_operation(ok ? "ok" : "fail", options->application);
        refresh_log_dropped(options->metrics, options->log, options->application);
    }
    return outcome;
}

DeployOutcome managed_retire(ManagedHostOptions* options, OperationStatus* status) {
    DeployOutcome outcome;
    if (options == nullptr || options->state_root.empty()) {
        outcome.error = "invalid managed host arguments";
        return outcome;
    }
    outcome = run_retire_operation(options, status);
    record_operation(outcome.operation_id, *status);
    return outcome;
}

DeployOutcome managed_quarantine(ManagedHostOptions* options,
                                 const std::string& expected_generation, OperationStatus* status,
                                 const std::function<bool()>& still_current) {
    DeployOutcome outcome;
    if (options == nullptr || status == nullptr || options->state_root.empty() ||
        expected_generation.size() != 71 || expected_generation.compare(0, 7, "sha256:") != 0 ||
        expected_generation.find_first_not_of("0123456789abcdef", 7) != std::string::npos) {
        outcome.error = "invalid managed host arguments";
        if (status != nullptr) {
            status->state = OperationState::kFailed;
            status->error = outcome.error;
        }
        return outcome;
    }
    outcome = run_quarantine_operation(options, expected_generation, status, still_current);
    record_operation(outcome.operation_id, *status);
    return outcome;
}

ManagedLifecycleSnapshot managed_read_lifecycle(ManagedHostOptions* options) {
    ManagedLifecycleSnapshot snapshot;
    if (options == nullptr) {
        return snapshot;
    }
    ManagedDir state_dir;
    ManagedDir app_state_dir;
    if (!open_verified_state_root(options->state_root, &state_dir) ||
        !open_verified_app_state_dir(state_dir, options->application, /*create=*/false,
                                     &app_state_dir)) {
        return snapshot;
    }
    state_dir.reset();
    ManagedActiveStateFilesystem filesystem(app_state_dir);
    const ActiveStateRecoveryResult recovered =
        recover_active_state(options->application, filesystem);
    if (!recovered.ok) {
        return snapshot;
    }
    snapshot.ok = true;
    switch (recovered.action) {
    case ActiveStateRecoveryAction::kActivate:
        snapshot.state.phase = ServiceLifecyclePhase::kActive;
        snapshot.state.document = recovered.document;
        break;
    case ActiveStateRecoveryAction::kKeepRetired:
        snapshot.state.phase = ServiceLifecyclePhase::kRetired;
        snapshot.state.document = recovered.document;
        break;
    case ActiveStateRecoveryAction::kKeepQuarantined:
        snapshot.state.phase = ServiceLifecyclePhase::kQuarantined;
        snapshot.state.document = recovered.document;
        break;
    case ActiveStateRecoveryAction::kNone:
        snapshot.state.phase = ServiceLifecyclePhase::kAbsent;
        break;
    }
    return snapshot;
}

HealthCheckConfig managed_read_health_check(ManagedHostOptions* options,
                                            const std::string& generation) {
    if (options == nullptr) {
        return HealthCheckConfig{};
    }
    return read_committed_generation_health_check(make_store_context(*options), generation);
}

DeployOutcome managed_recover(ManagedHostOptions* options, OperationStatus* status) {
    DeployOutcome outcome;
    if (options == nullptr || options->state_root.empty()) {
        outcome.error = "invalid managed host arguments";
        return outcome;
    }
    outcome = run_recover_operation(options, status);
    record_operation(outcome.operation_id, *status);
    return outcome;
}

OperationStatus managed_operation_status(const ManagedHostOptions& options,
                                         const std::string& operation_id) {
    (void)options;
    OperationStatus status;
    status.operation_id = operation_id;
    status.state = OperationState::kFailed;
    status.error = "operation not found";
    lookup_operation(operation_id, &status);
    return status;
}

AppStatus managed_app_status(const ManagedHostOptions& options) {
    AppStatus status;
    status.active = false;
    status.app = options.application;
    if (options.metrics != nullptr) {
        AppPoolDiagnostics diagnostics = options.metrics->app_pool_diagnostics(options.application);
        status.evictions = std::move(diagnostics.evictions);
        status.last_eviction_reason = std::move(diagnostics.last_eviction_reason);
        status.rejections = std::move(diagnostics.rejections);
        status.last_rejection_reason = std::move(diagnostics.last_rejection_reason);
    }
    ManagedDir state_dir;
    ManagedDir app_state_dir;
    if (!open_verified_state_root(options.state_root, &state_dir) ||
        !open_verified_app_state_dir(state_dir, options.application, /*create=*/false,
                                     &app_state_dir)) {
        return status;
    }
    state_dir.reset();
    ManagedActiveStateFilesystem filesystem(app_state_dir);
    const ActiveStateReadResult current = filesystem.read_active_file();
    if (current.status != ActiveStateIoStatus::kOk) {
        return status;
    }
    const ActiveStateDocumentResult parsed =
        parse_active_state_json(options.application, current.bytes);
    if (!parsed.ok) {
        return status;
    }
    if (parsed.document.state == ActiveServiceState::kRetired) {
        return status;
    }
    status.active = parsed.document.state == ActiveServiceState::kActive;
    if (!parsed.document.tenant.empty() && parsed.document.tenant != options.application) {
        status.tenant = parsed.document.tenant;
    }
    status.version = parsed.document.version;
    status.generation = parsed.document.generation;
    return status;
}

} // namespace workerlet::host
