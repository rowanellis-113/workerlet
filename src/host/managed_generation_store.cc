#include "host/managed_generation_store.h"

#include "common/bytecode_attestation_format.h"
#include "common/json_escape.h"
#include "host/artifact_safe_read.h"
#include "host/config.h"
#include "host/json_codec.h"
#include "host/secret_file_provider.h"
#include "host/secret_snapshot.h"
#include "host/structured_log.h"
#include "host/worker_launch_builder.h"

#include <jansson.h>

#include <set>
#include <sstream>

namespace workerlet::host {

namespace {

constexpr const char* kCompleteMarker = "COMPLETE";

enum class ReadFileStatus {
    kOk,
    kNotFound,
    kInvalid,
};

void emit_store_log(StructuredLog* log, LogLane lane, LogFields fields) {
    if (log != nullptr) {
        log->log(lane, std::move(fields));
    }
}

bool write_file_at(const ManagedDir& dir, std::string_view name, const std::string& content,
                   std::string* error, bool barrier_sync = false) {
    return dir.write_exclusive_file(name, content, barrier_sync, error);
}

bool prepare_subdir_at(const ManagedDir& parent, std::string_view name, ManagedDir* out) {
    return parent.ensure_verified_subdir(name, out);
}

bool open_verified_subdir(const ManagedDir& parent, std::string_view name, ManagedDir* out,
                          ManagedFsError* err_code = nullptr) {
    return parent.open_verified_subdir(name, out, nullptr, err_code);
}

ReadFileStatus read_file_at(const ManagedDir& dir, std::string_view name, std::size_t max_bytes,
                            std::string* content, FileStatIdentity* out_stat = nullptr) {
    std::vector<std::uint8_t> bytes;
    const ManagedFsError st = dir.read_regular_file(name, max_bytes, &bytes, out_stat);
    if (st == ManagedFsError::kNotFound) {
        return ReadFileStatus::kNotFound;
    }
    if (st != ManagedFsError::kOk) {
        return ReadFileStatus::kInvalid;
    }
    content->assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    return ReadFileStatus::kOk;
}

bool bundle_stat_matches(const FileStatIdentity& actual, const FileStatIdentity& expected) {
    return actual.dev == expected.dev && actual.inode == expected.inode &&
           actual.size == expected.size && actual.mtime_sec == expected.mtime_sec &&
           actual.mtime_nsec == expected.mtime_nsec && actual.ctime_sec == expected.ctime_sec &&
           actual.ctime_nsec == expected.ctime_nsec;
}

std::span<const std::uint8_t> effective_local_cache_hmac_key(const GenerationStoreContext& ctx) {
    if (ctx.local_cache_hmac_key != nullptr) {
        return std::span<const std::uint8_t>(ctx.local_cache_hmac_key->data(),
                                             ctx.local_cache_hmac_key->size());
    }
    return process_local_bytecode_cache_hmac_key();
}

bool generation_is_complete(const ManagedDir& app_dir, const std::string& generation) {
    ManagedDir gen_dir;
    if (!open_generation_dir(app_dir, generation, &gen_dir)) {
        return false;
    }
    return gen_dir.stat_regular_file(kCompleteMarker) == ManagedFsError::kOk;
}

bool open_verified_app_secret_dir(const GenerationStoreContext& ctx, ManagedDir* out) {
    if (ctx.secret_root_template_dir != nullptr) {
        return ctx.secret_root_template_dir->open_verified_subdir(ctx.application, out);
    }
    return false;
}

bool has_secret_root_configured(const GenerationStoreContext& ctx) {
    return ctx.secret_root_template_dir != nullptr && ctx.secret_root_template_dir->is_open();
}

bool parse_generation_digest_document(const std::string& bytes, std::string* out) {
    if (bytes.empty() || bytes.size() > 4096) {
        return false;
    }
    json_error_t parse_error;
    UniqueJson root(json_loadb(bytes.data(), bytes.size(), JSON_REJECT_DUPLICATES, &parse_error));
    if (!root || !json_is_object(root.get()) || json_object_size(root.get()) != 1) {
        return false;
    }
    json_t* generation = json_object_get(root.get(), "generation");
    if (!json_is_string(generation)) {
        return false;
    }
    const std::string digest = json_string_value(generation);
    if (digest.size() != 71 || digest.compare(0, 7, "sha256:") != 0) {
        return false;
    }
    for (std::size_t index = 7; index < digest.size(); ++index) {
        const char c = digest[index];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            return false;
        }
    }
    *out = digest;
    return true;
}

bool reject_unknown_keys(json_t* object, const std::set<std::string>& allowed) {
    const char* key = nullptr;
    json_t* value = nullptr;
    json_object_foreach(object, key, value) {
        if (allowed.find(key) == allowed.end()) {
            return false;
        }
    }
    return true;
}

bool parse_env_metadata(const std::string& json, std::vector<EnvironmentSnapshotMetadata>* out,
                        std::string* error) {
    json_error_t parse_error;
    UniqueJson root(json_loadb(json.data(), json.size(), JSON_REJECT_DUPLICATES, &parse_error));
    if (!root || !json_is_object(root.get()) || json_object_size(root.get()) != 1) {
        *error = "invalid environment metadata snapshot";
        return false;
    }
    json_t* environment = json_object_get(root.get(), "environment");
    if (!json_is_array(environment)) {
        *error = "invalid environment metadata snapshot";
        return false;
    }
    std::size_t index = 0;
    json_t* item = nullptr;
    json_array_foreach(environment, index, item) {
        if (!json_is_object(item)) {
            *error = "invalid environment metadata entry";
            return false;
        }
        static const std::set<std::string> kEntryFields = {
            "name",
            "source",
            "keyId",
            "revision",
        };
        if (!reject_unknown_keys(item, kEntryFields)) {
            *error = "unknown environment metadata field";
            return false;
        }
        json_t* name = json_object_get(item, "name");
        json_t* source = json_object_get(item, "source");
        json_t* key_id = json_object_get(item, "keyId");
        json_t* revision = json_object_get(item, "revision");
        if (!json_is_string(name) || !json_is_string(source)) {
            *error = "invalid environment metadata entry";
            return false;
        }
        EnvironmentSnapshotMetadata metadata;
        metadata.name = json_string_value(name);
        const std::string source_text = json_string_value(source);
        if (source_text == "secret") {
            if (!json_is_string(key_id) || !json_is_string(revision)) {
                *error = "invalid secret environment metadata entry";
                return false;
            }
            metadata.source = EnvironmentValueSource::kSecret;
            metadata.secret_key_id = json_string_value(key_id);
            metadata.opaque_revision = json_string_value(revision);
        } else if (source_text == "literal") {
            metadata.source = EnvironmentValueSource::kLiteral;
        } else {
            *error = "invalid environment metadata source";
            return false;
        }
        out->push_back(std::move(metadata));
    }
    return true;
}

bool env_metadata_equal(const std::vector<EnvironmentSnapshotMetadata>& left,
                        const std::vector<EnvironmentSnapshotMetadata>& right) {
    if (left.size() != right.size()) {
        return false;
    }
    for (std::size_t index = 0; index < left.size(); ++index) {
        const EnvironmentSnapshotMetadata& a = left[index];
        const EnvironmentSnapshotMetadata& b = right[index];
        if (a.name != b.name || a.source != b.source || a.secret_key_id != b.secret_key_id ||
            a.opaque_revision != b.opaque_revision) {
            return false;
        }
    }
    return true;
}

bool parse_artifact_json(const std::string& json, SelectedArtifactKind* selected,
                         std::string* source_name, std::string* attestation_digest,
                         std::string* error) {
    json_error_t parse_error;
    UniqueJson root(json_loadb(json.data(), json.size(), JSON_REJECT_DUPLICATES, &parse_error));
    if (!root || !json_is_object(root.get())) {
        *error = "invalid artifact snapshot";
        return false;
    }
    static const std::set<std::string> kArtifactFields = {
        "selected",
        "sourceName",
        "attestationDigest",
        "reason",
    };
    if (!reject_unknown_keys(root.get(), kArtifactFields)) {
        *error = "unknown artifact snapshot field";
        return false;
    }
    json_t* kind = json_object_get(root.get(), "selected");
    json_t* name = json_object_get(root.get(), "sourceName");
    json_t* digest = json_object_get(root.get(), "attestationDigest");
    json_t* reason = json_object_get(root.get(), "reason");
    if (!json_is_string(kind) || !json_is_string(name) || !json_is_string(digest) ||
        (reason != nullptr && !json_is_string(reason))) {
        *error = "invalid artifact snapshot record";
        return false;
    }
    const std::string kind_text = json_string_value(kind);
    if (kind_text == "trusted-bytecode") {
        *selected = SelectedArtifactKind::kTrustedBytecode;
    } else if (kind_text == "source") {
        *selected = SelectedArtifactKind::kSource;
    } else {
        *error = "invalid artifact kind";
        return false;
    }
    *source_name = json_string_value(name);
    *attestation_digest = json_is_string(digest) ? json_string_value(digest) : "";
    return true;
}

std::string format_artifact_json(SelectedArtifactKind selected, const std::string& source_name,
                                 const std::string& attestation_digest,
                                 const std::string& reason = "") {
    std::ostringstream out;
    out << "{\"selected\":\""
        << (selected == SelectedArtifactKind::kTrustedBytecode ? "trusted-bytecode" : "source")
        << "\",\"sourceName\":\"" << workerlet::json_escape(source_name)
        << "\",\"attestationDigest\":\"" << workerlet::json_escape(attestation_digest) << "\"";
    if (!reason.empty()) {
        out << ",\"reason\":\"" << workerlet::json_escape(reason) << "\"";
    }
    out << "}";
    return out.str();
}

bool config_entry_name(const std::string& workerlet_json, std::string* out) {
    json_error_t parse_error;
    UniqueJson root(json_loadb(workerlet_json.data(), workerlet_json.size(), JSON_REJECT_DUPLICATES,
                               &parse_error));
    if (!root || !json_is_object(root.get())) {
        return false;
    }
    json_t* entry = json_object_get(root.get(), "entry");
    if (entry == nullptr) {
        *out = "bundle.mjs";
        return true;
    }
    const bool ok =
        json_is_string(entry) && !json_is_null(entry) && json_string_value(entry)[0] != '\0';
    if (ok) {
        *out = json_string_value(entry);
    }
    return ok;
}

std::string expected_source_suffix(const std::string& workerlet_json,
                                   bool bytecode_attestation_present) {
    if (bytecode_attestation_present) {
        return workerlet::bytecode_format::kBytecodeArtifactFile;
    }
    std::string entry;
    if (config_entry_name(workerlet_json, &entry)) {
        return entry;
    }
    return "";
}

bool collect_mapping_versions(const ManagedDir& app_state_dir, const std::string& generation,
                              std::set<std::string>* versions_out) {
    ManagedDir versions_dir;
    ManagedFsError err = ManagedFsError::kOk;
    if (!open_verified_subdir(app_state_dir, "versions", &versions_dir, &err)) {
        return err == ManagedFsError::kNotFound;
    }
    std::vector<ManagedDirEntry> entries;
    if (!versions_dir.list_entries(&entries)) {
        return false;
    }
    for (const ManagedDirEntry& entry : entries) {
        const std::string& name = entry.name;
        if (name.size() <= 5 || name.compare(name.size() - 5, 5, ".json") != 0) {
            continue;
        }
        const std::string version_name = name.substr(0, name.size() - 5);
        if (version_name.empty()) {
            continue;
        }
        std::string bytes;
        if (read_file_at(versions_dir, name, 4096, &bytes) != ReadFileStatus::kOk) {
            return false;
        }
        std::string mapped;
        if (!parse_generation_digest_document(bytes, &mapped)) {
            return false;
        }
        if (mapped == generation) {
            versions_out->insert(version_name);
        }
    }
    return true;
}

bool parse_source_name_structure(const std::string& application, const std::string& workerlet_json,
                                 bool bytecode_attestation_present, const std::string& source_name,
                                 std::string* version_out) {
    const std::string expected_suffix =
        expected_source_suffix(workerlet_json, bytecode_attestation_present);
    if (expected_suffix.empty()) {
        return false;
    }
    const std::string prefix = "file://" + application + "/";
    if (source_name.size() <= prefix.size() + 1 + expected_suffix.size() ||
        source_name.compare(0, prefix.size(), prefix) != 0) {
        return false;
    }
    const std::string::size_type separator = source_name.find('/', prefix.size());
    if (separator == std::string::npos ||
        separator + 1 + expected_suffix.size() != source_name.size()) {
        return false;
    }
    const std::string version_text = source_name.substr(prefix.size(), separator - prefix.size());
    if (version_text.empty()) {
        return false;
    }
    if (source_name.compare(separator + 1, expected_suffix.size(), expected_suffix) != 0) {
        return false;
    }
    if (version_out != nullptr) {
        *version_out = version_text;
    }
    return true;
}

} // namespace

bool open_verified_state_root(const std::string& state_root, ManagedDir* out,
                              ManagedFsError* err_code) {
    return ManagedDir::open_verified_root(state_root, out, nullptr, err_code);
}

bool open_verified_app_state_dir(const ManagedDir& state_dir, const std::string& application,
                                 bool create, ManagedDir* out, ManagedFsError* err_code) {
    ManagedDir apps_dir;
    const bool got_apps =
        create ? state_dir.ensure_verified_subdir("apps", &apps_dir, nullptr, err_code)
               : state_dir.open_verified_subdir("apps", &apps_dir, nullptr, err_code);
    if (!got_apps) {
        return false;
    }
    return create ? apps_dir.ensure_verified_subdir(application, out, nullptr, err_code)
                  : apps_dir.open_verified_subdir(application, out, nullptr, err_code);
}

bool open_generation_dir(const ManagedDir& app_state_dir, std::string_view logical_generation,
                         ManagedDir* out, bool ensure_generations_parent,
                         ManagedFsError* err_code) {
    const std::string storage_name = generation_storage_dir_name(logical_generation);
    if (storage_name.empty()) {
        if (err_code != nullptr) {
            *err_code = ManagedFsError::kInvalidName;
        }
        return false;
    }
    ManagedDir generations_dir;
    const bool got_parent = ensure_generations_parent
                                ? app_state_dir.ensure_verified_subdir(
                                      "generations", &generations_dir, nullptr, err_code)
                                : app_state_dir.open_verified_subdir(
                                      "generations", &generations_dir, nullptr, err_code);
    if (!got_parent) {
        return false;
    }
    return generations_dir.open_verified_subdir(storage_name, out, nullptr, err_code);
}

ActiveStateIoStatus ManagedActiveStateFilesystem::cleanup_stale_active_temps() {
    std::vector<ManagedDirEntry> entries;
    if (!app_dir_.list_entries(&entries)) {
        return ActiveStateIoStatus::kError;
    }
    for (const ManagedDirEntry& entry : entries) {
        if (!entry.is_directory && entry.name.compare(0, 16, "active.json.tmp.") == 0) {
            (void)app_dir_.unlink_file(entry.name, /*ignore_missing=*/true);
        }
    }
    return ActiveStateIoStatus::kOk;
}

ActiveStateReadResult ManagedActiveStateFilesystem::read_active_file() {
    ActiveStateReadResult result;
    std::vector<std::uint8_t> bytes;
    const ManagedFsError st =
        app_dir_.read_regular_file("active.json", kMaxActiveStateBytes, &bytes);
    if (st == ManagedFsError::kNotFound) {
        result.status = ActiveStateIoStatus::kNotFound;
        return result;
    }
    if (st != ManagedFsError::kOk) {
        result.status = ActiveStateIoStatus::kError;
        return result;
    }
    result.status = ActiveStateIoStatus::kOk;
    result.bytes.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    return result;
}

GenerationCompleteness
ManagedActiveStateFilesystem::inspect_generation(std::string_view generation) {
    ManagedDir gen_dir;
    ManagedFsError err = ManagedFsError::kOk;
    if (!open_generation_dir(app_dir_, generation, &gen_dir,
                             /*ensure_generations_parent=*/false, &err)) {
        return err == ManagedFsError::kNotFound ? GenerationCompleteness::kMissing
                                                : GenerationCompleteness::kError;
    }
    const ManagedFsError marker_status = gen_dir.stat_regular_file(kCompleteMarker);
    if (marker_status == ManagedFsError::kNotFound) {
        return GenerationCompleteness::kMissing;
    }
    return marker_status == ManagedFsError::kOk ? GenerationCompleteness::kComplete
                                                : GenerationCompleteness::kError;
}

ActiveStateIoStatus
ManagedActiveStateFilesystem::create_active_temp_exclusive(std::string_view temp_name) {
    ManagedFsError err = ManagedFsError::kOk;
    if (app_dir_.create_exclusive_empty_file(temp_name, &err)) {
        return ActiveStateIoStatus::kOk;
    }
    return err == ManagedFsError::kAlreadyExists ? ActiveStateIoStatus::kAlreadyExists
                                                 : ActiveStateIoStatus::kError;
}

ActiveStateIoStatus ManagedActiveStateFilesystem::write_active_temp(std::string_view temp_name,
                                                                    std::string_view bytes) {
    return app_dir_.write_existing_regular_file(temp_name, bytes) ? ActiveStateIoStatus::kOk
                                                                  : ActiveStateIoStatus::kError;
}

ActiveStateIoStatus ManagedActiveStateFilesystem::sync_active_temp(std::string_view temp_name) {
    return app_dir_.sync_existing_regular_file(temp_name, /*barrier_sync=*/true)
               ? ActiveStateIoStatus::kOk
               : ActiveStateIoStatus::kError;
}

ActiveStateIoStatus
ManagedActiveStateFilesystem::rename_temp_over_active(std::string_view temp_name) {
    return app_dir_.atomic_replace_file(temp_name, "active.json") ? ActiveStateIoStatus::kOk
                                                                  : ActiveStateIoStatus::kError;
}

ActiveStateIoStatus ManagedActiveStateFilesystem::sync_app_directory() {
    return app_dir_.sync_dir_barrier() ? ActiveStateIoStatus::kOk : ActiveStateIoStatus::kError;
}

std::string host_policy_identity(const HostPolicy& host) {
    std::ostringstream out;
    std::set<std::string> modules(host.module_allowlist.begin(), host.module_allowlist.end());
    for (const std::string& module : modules) {
        out << "m:" << module << ';';
    }
    std::set<std::string> patterns(host.env_patterns.begin(), host.env_patterns.end());
    for (const std::string& pattern : patterns) {
        out << "e:" << pattern << ';';
    }
    std::set<std::string> denies(host.env_deny_patterns.begin(), host.env_deny_patterns.end());
    for (const std::string& pattern : denies) {
        out << "d:" << pattern << ';';
    }
    std::set<std::string> roots(host.fs_read_roots.begin(), host.fs_read_roots.end());
    for (const std::string& root : roots) {
        out << "f:" << root << ';';
    }
    std::set<std::string> targets;
    for (const FetchTarget& target : host.fetch_targets) {
        std::ostringstream entry;
        entry << target.host << ':';
        std::set<std::uint16_t> ports(target.ports.begin(), target.ports.end());
        for (const std::uint16_t port : ports) {
            entry << port << ',';
        }
        targets.insert(entry.str());
    }
    for (const std::string& target : targets) {
        out << "t:" << target << ';';
    }
    std::set<std::string> storage_sets(host.storage_namespaces.begin(),
                                       host.storage_namespaces.end());
    for (const std::string& namespace_name : storage_sets) {
        out << "sn:" << namespace_name << ';';
    }
    std::set<std::string> stdio_sets(host.stdio_streams.begin(), host.stdio_streams.end());
    for (const std::string& stream : stdio_sets) {
        out << "ss:" << stream << ';';
    }
    if (!host.engine_deny.empty()) {
        std::set<std::string> engine_deny_sets(host.engine_deny.begin(), host.engine_deny.end());
        out << "ed:";
        for (const std::string& op : engine_deny_sets) {
            out << op << ',';
        }
        out << ';';
    }
    out << "storage:" << (host.storage_allowed ? 1 : 0) << ";stdio:" << (host.stdio_allowed ? 1 : 0)
        << ";workers:" << host.max_workers << ";rps:" << host.max_requests_per_worker
        << ";mem:" << host.max_worker_memory_bytes << ";qreq:" << host.max_queue_requests
        << ";qtimeout:" << host.max_queue_timeout_ms
        << ";sandbox:" << (host.strict_sandbox ? 1 : 0);
    if (host.default_request_timeout_ms != 0) {
        out << ";requestTimeoutDefault:" << host.default_request_timeout_ms;
    }
    if (host.max_request_timeout_ms != 0) {
        out << ";requestTimeoutMaximum:" << host.max_request_timeout_ms;
    }
    if (host.has_default_tail_timeout) {
        out << ";tailTimeoutDefault:" << host.default_tail_timeout_ms;
    }
    if (host.has_max_tail_timeout) {
        out << ";tailTimeoutMaximum:" << host.max_tail_timeout_ms;
    }
    if (host.max_js_heap_bytes != 0) {
        out << ";maxHeap:" << host.max_js_heap_bytes;
    }
    if (host.max_file_descriptors != 0) {
        out << ";maxFds:" << host.max_file_descriptors;
    }
    if (host.default_worker_memory_bytes != 0) {
        out << ";defMem:" << host.default_worker_memory_bytes;
    }
    if (host.default_js_heap_bytes != 0) {
        out << ";defHeap:" << host.default_js_heap_bytes;
    }
    if (host.default_file_descriptors != 0) {
        out << ";defFds:" << host.default_file_descriptors;
    }
    if (host.default_requests_per_worker != 0) {
        out << ";defRps:" << host.default_requests_per_worker;
    }
    if (host.default_queue_requests != 0) {
        out << ";defQreq:" << host.default_queue_requests;
    }
    if (host.default_queue_timeout_ms != 0) {
        out << ";defQtimeout:" << host.default_queue_timeout_ms;
    }
    if (host.default_workers != 0) {
        out << ";defWorkers:" << host.default_workers;
    }
    if (host.has_default_min_ready) {
        out << ";defMinReady:" << host.default_min_ready;
    }
    if (host.default_max_workers != 0) {
        out << ";defMaxWorkers:" << host.default_max_workers;
    }
    if (host.default_idle_timeout_ms != 0) {
        out << ";defIdleMs:" << host.default_idle_timeout_ms;
    }
    if (host.max_pool_workers != 0) {
        out << ";maxPoolWorkers:" << host.max_pool_workers;
    }
    if (host.max_idle_timeout_ms != 0) {
        out << ";maxIdleMs:" << host.max_idle_timeout_ms;
    }
    if (host.effective_isolation_required_mask != 0) {
        out << ";isoMask:" << host.effective_isolation_required_mask;
    }
    if (!host.effective_isolation_cgroup_root.empty()) {
        out << ";cgroupRoot:" << host.effective_isolation_cgroup_root;
    }
    if (!host.default_compatibility_date.empty()) {
        out << ";defCompatDate:" << host.default_compatibility_date;
    }
    if (!host.default_compatibility_flags.empty()) {
        std::set<std::string> def_flags(host.default_compatibility_flags.begin(),
                                        host.default_compatibility_flags.end());
        out << ";defCompatFlags:";
        for (const std::string& flag : def_flags) {
            out << flag << ',';
        }
    }
    if (host.has_allowed_compatibility_flags) {
        std::set<std::string> allowed_flags(host.allowed_compatibility_flags.begin(),
                                            host.allowed_compatibility_flags.end());
        out << ";allowedCompatFlags:";
        for (const std::string& flag : allowed_flags) {
            out << flag << ',';
        }
    }
    return sha256_raw_hex(out.str());
}

std::string derive_managed_source_name(const std::string& application, const std::string& version,
                                       const std::string& workerlet_json,
                                       bool bytecode_attestation_present) {
    if (bytecode_attestation_present) {
        return derive_attested_source_name(application, version, {}, true);
    }
    std::string entry;
    if (config_entry_name(workerlet_json, &entry)) {
        return derive_attested_source_name(application, version, entry, false);
    }
    return "";
}

int check_version_mapping(const ManagedDir& app_dir, const std::string& version,
                          const std::string& generation) {
    const std::string mapping_name = version + ".json";
    ManagedDir versions_dir;
    ManagedFsError err = ManagedFsError::kOk;
    if (!open_verified_subdir(app_dir, "versions", &versions_dir, &err)) {
        return err == ManagedFsError::kNotFound ? -1 : -2;
    }
    std::string bytes;
    const ReadFileStatus read_status = read_file_at(versions_dir, mapping_name, 4096, &bytes);
    if (read_status == ReadFileStatus::kNotFound) {
        return -1;
    }
    if (read_status != ReadFileStatus::kOk) {
        return -2;
    }
    std::string recorded;
    if (!parse_generation_digest_document(bytes, &recorded)) {
        return -2;
    }
    return recorded == generation ? 0 : 1;
}

bool write_version_mapping(const ManagedDir& app_dir, const std::string& version,
                           const std::string& generation, std::string* error) {
    ManagedDir versions_dir;
    if (!prepare_subdir_at(app_dir, "versions", &versions_dir)) {
        *error = "cannot prepare version mapping directory";
        return false;
    }
    const bool ok = write_file_at(versions_dir, version + ".json",
                                  "{\"generation\":\"" + generation + "\"}\n", error,
                                  /*barrier_sync=*/true);
    if (ok && !versions_dir.sync_dir_barrier(error)) {
        *error = "cannot sync version mapping directory";
        return false;
    }
    return ok;
}

std::shared_ptr<const ImmutableRoSourceHandle> GenerationSealedSource::acquire(
    const ManagedDir& gen_dir, std::string_view expected_source_sha256_hex,
    std::size_t expected_bundle_size, const CommittedBundleMeta* expected_meta,
    std::span<const std::uint8_t> image) {
    const auto mapping_size = local_cache_mapping_size(expected_bundle_size, image.size());
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (handle_ && handle_->valid() && handle_->size() == mapping_size) {
            return handle_;
        }
    }
    std::string bundle_str;
    FileStatIdentity st;
    if (read_file_at(gen_dir, "bundle.bin", kMaxArtifactFileBytes, &bundle_str, &st) !=
        ReadFileStatus::kOk) {
        return nullptr;
    }
    if (bundle_str.size() != expected_bundle_size ||
        bundle_str.size() > kMaxLocalBytecodeCacheBytes) {
        return nullptr;
    }
    if (expected_meta != nullptr && expected_meta->has_stat &&
        !bundle_stat_matches(st, expected_meta->bundle_stat)) {
        return nullptr;
    }
    const std::vector<std::uint8_t> bundle_bytes(bundle_str.begin(), bundle_str.end());
    const std::string actual_hex = sha256_hex(bundle_bytes);
    std::string_view actual_view(actual_hex);
    if (actual_view.starts_with("sha256:")) {
        actual_view.remove_prefix(7U);
    }
    if (actual_view != expected_source_sha256_hex) {
        return nullptr;
    }
    ImmutableRoSourceHandle created;
    if (!create_local_cache_mapping(bundle_bytes, image, &created, nullptr) || !created.valid()) {
        return nullptr;
    }
    auto shared = std::make_shared<ImmutableRoSourceHandle>(std::move(created));
    std::lock_guard<std::mutex> lock(mu_);
    if (handle_ && handle_->valid() && handle_->size() == mapping_size) {
        return handle_;
    }
    handle_ = std::move(shared);
    return handle_;
}

CommittedBundleMeta capture_committed_bundle_meta(const GenerationStoreContext& ctx,
                                                  const std::string& generation_digest,
                                                  std::size_t expected_bundle_size) {
    CommittedBundleMeta meta;
    if (ctx.state_root.empty() || generation_digest.empty() || expected_bundle_size == 0) {
        return meta;
    }
    ManagedDir state_dir;
    ManagedDir app_state_dir;
    ManagedDir gen_dir;
    if (!open_verified_state_root(ctx.state_root, &state_dir) ||
        !open_verified_app_state_dir(state_dir, ctx.application, /*create=*/false,
                                     &app_state_dir) ||
        !open_generation_dir(app_state_dir, generation_digest, &gen_dir)) {
        return meta;
    }
    FileStatIdentity st;
    if (gen_dir.stat_regular_file("bundle.bin", &st) == ManagedFsError::kOk && st.size > 0 &&
        st.size == static_cast<std::uint64_t>(expected_bundle_size)) {
        meta.has_stat = true;
        meta.bundle_stat = st;
    }
    std::string sidecar_str;
    FileStatIdentity cache_st;
    if (read_file_at(gen_dir, workerlet::bytecode_format::kLocalCacheSidecarFile,
                     kMaxArtifactFileBytes, &sidecar_str, &cache_st) == ReadFileStatus::kOk &&
        cache_st.size > 0) {
        const std::vector<std::uint8_t> sidecar_bytes(sidecar_str.begin(), sidecar_str.end());
        meta.has_cache_stat = true;
        meta.cache_stat = cache_st;
        meta.cache_sha256 = sha256_hex(sidecar_bytes);
    }
    return meta;
}

void ensure_generation_local_bytecode_cache(const ManagedDir& app_state_dir,
                                            const GenerationStoreContext& ctx,
                                            const std::string& generation_digest,
                                            const std::vector<std::uint8_t>& bundle,
                                            const std::string& source_name, bool strict_sandbox,
                                            const std::string& operation_id) {
    if (!app_state_dir.is_open() || ctx.worker_path.empty() ||
        ctx.runtime_compatibility_id.empty() || generation_digest.empty() || operation_id.empty() ||
        bundle.size() < kMinLocalBytecodeCacheSourceBytes ||
        bundle.size() > kMaxLocalBytecodeCacheBytes) {
        return;
    }
    const std::span<const std::uint8_t> hmac_key = effective_local_cache_hmac_key(ctx);
    if (hmac_key.size() != kLocalBytecodeCacheHmacKeyBytes) {
        return;
    }
    ManagedDir gen_dir;
    if (!open_generation_dir(app_state_dir, generation_digest, &gen_dir)) {
        return;
    }
    const std::string expected_hex_full = sha256_hex(bundle);
    std::string_view expected_hex(expected_hex_full);
    if (expected_hex.starts_with("sha256:")) {
        expected_hex.remove_prefix(7U);
    }
    std::string existing_sidecar;
    if (read_file_at(gen_dir, workerlet::bytecode_format::kLocalCacheSidecarFile,
                     kMaxArtifactFileBytes, &existing_sidecar) == ReadFileStatus::kOk) {
        const std::span<const std::uint8_t> span(
            reinterpret_cast<const std::uint8_t*>(existing_sidecar.data()),
            existing_sidecar.size());
        std::vector<std::uint8_t> verified;
        if (decode_and_verify_local_bytecode_cache_sidecar(span, ctx.runtime_compatibility_id,
                                                           expected_hex, source_name, hmac_key,
                                                           &verified, nullptr)) {
            return;
        }
    }
    std::vector<std::uint8_t> compiled_qjsb;
    std::string compile_err;
    if (!compile_local_bytecode_cache(ctx.worker_path, source_name, bundle, strict_sandbox,
                                      kDefaultLocalCompileTimeoutMs, &compiled_qjsb, &compile_err,
                                      ctx.stop_requested)) {
        return;
    }
    std::vector<std::uint8_t> sidecar_bytes;
    std::string encode_err;
    if (!encode_local_bytecode_cache_sidecar(ctx.runtime_compatibility_id, source_name, bundle,
                                             compiled_qjsb, hmac_key, &sidecar_bytes,
                                             &encode_err)) {
        return;
    }
    const std::string tmp_name =
        std::string(workerlet::bytecode_format::kLocalCacheSidecarFile) + ".tmp." + operation_id;
    std::string write_err;
    if (write_file_at(gen_dir, tmp_name, std::string(sidecar_bytes.begin(), sidecar_bytes.end()),
                      &write_err)) {
        if (gen_dir.atomic_replace_file(tmp_name,
                                        workerlet::bytecode_format::kLocalCacheSidecarFile)) {
            (void)gen_dir.sync_dir_barrier();
        } else {
            (void)gen_dir.unlink_file(tmp_name, /*ignore_missing=*/true);
        }
    } else {
        (void)gen_dir.unlink_file(tmp_name, /*ignore_missing=*/true);
    }
}

bool try_load_cached_generation_artifact(
    const GenerationStoreContext& ctx, const std::string& generation_digest,
    const std::string& expected_source_sha256_hex, std::size_t expected_bundle_size,
    const CommittedBundleMeta* expected_meta, const std::string& source_name,
    const std::shared_ptr<GenerationSealedSource>& sealed_source,
    std::vector<std::uint8_t>* out_bytecode,
    std::shared_ptr<const ImmutableRoSourceHandle>* out_ro_source) {
    std::string_view expected_hex(expected_source_sha256_hex);
    if (expected_hex.starts_with("sha256:")) {
        expected_hex.remove_prefix(7U);
    }
    const std::span<const std::uint8_t> hmac_key = effective_local_cache_hmac_key(ctx);
    if (ctx.state_root.empty() || generation_digest.empty() ||
        ctx.runtime_compatibility_id.empty() || expected_hex.size() != 64U ||
        expected_bundle_size == 0 || expected_bundle_size > kMaxLocalBytecodeCacheBytes ||
        hmac_key.size() != kLocalBytecodeCacheHmacKeyBytes || out_bytecode == nullptr ||
        out_ro_source == nullptr) {
        return false;
    }
    if (expected_meta != nullptr && !expected_meta->has_cache_stat) {
        return false;
    }
    ManagedDir state_dir;
    ManagedDir app_state_dir;
    ManagedDir gen_dir;
    if (!open_verified_state_root(ctx.state_root, &state_dir) ||
        !open_verified_app_state_dir(state_dir, ctx.application, /*create=*/false,
                                     &app_state_dir) ||
        !open_generation_dir(app_state_dir, generation_digest, &gen_dir)) {
        return false;
    }
    std::string sidecar_str;
    FileStatIdentity cache_st;
    const ReadFileStatus sidecar_status =
        read_file_at(gen_dir, workerlet::bytecode_format::kLocalCacheSidecarFile,
                     kMaxArtifactFileBytes, &sidecar_str, &cache_st);
    if (sidecar_status != ReadFileStatus::kOk) {
        return false;
    }
    if (expected_meta != nullptr && expected_meta->has_cache_stat) {
        if (!bundle_stat_matches(cache_st, expected_meta->cache_stat)) {
            return false;
        }
        const std::vector<std::uint8_t> sidecar_bytes(sidecar_str.begin(), sidecar_str.end());
        if (sha256_hex(sidecar_bytes) != expected_meta->cache_sha256) {
            return false;
        }
    }
    const std::span<const std::uint8_t> sidecar_span(
        reinterpret_cast<const std::uint8_t*>(sidecar_str.data()), sidecar_str.size());
    std::vector<std::uint8_t> verified_qjsb;
    if (!decode_and_verify_local_bytecode_cache_sidecar(sidecar_span, ctx.runtime_compatibility_id,
                                                        expected_hex, source_name, hmac_key,
                                                        &verified_qjsb, nullptr)) {
        return false;
    }
    FileStatIdentity st;
    if (gen_dir.stat_regular_file("bundle.bin", &st) != ManagedFsError::kOk || st.size == 0 ||
        st.size != static_cast<std::uint64_t>(expected_bundle_size) ||
        st.size > kMaxLocalBytecodeCacheBytes) {
        return false;
    }
    if (expected_meta != nullptr && expected_meta->has_stat &&
        !bundle_stat_matches(st, expected_meta->bundle_stat)) {
        return false;
    }
    std::shared_ptr<const ImmutableRoSourceHandle> ro_source;
    if (sealed_source != nullptr) {
        ro_source = sealed_source->acquire(gen_dir, expected_hex, expected_bundle_size,
                                           expected_meta, verified_qjsb);
    } else {
        GenerationSealedSource ephemeral;
        ro_source = ephemeral.acquire(gen_dir, expected_hex, expected_bundle_size, expected_meta,
                                      verified_qjsb);
    }
    if (!ro_source || !ro_source->valid()) {
        return false;
    }
    *out_bytecode = std::move(verified_qjsb);
    *out_ro_source = std::move(ro_source);
    return true;
}

bool read_verified_committed_bundle(const GenerationStoreContext& ctx,
                                    const std::string& generation_digest,
                                    const std::string& expected_bundle_sha256,
                                    std::vector<std::uint8_t>* out_bundle, std::string* error) {
    if (out_bundle == nullptr) {
        return false;
    }
    ManagedDir state_dir;
    ManagedDir app_state_dir;
    ManagedDir gen_dir;
    if (!open_verified_state_root(ctx.state_root, &state_dir)) {
        if (error != nullptr) {
            *error = "cannot open verified state root";
        }
        return false;
    }
    if (!open_verified_app_state_dir(state_dir, ctx.application, /*create=*/false,
                                     &app_state_dir)) {
        if (error != nullptr) {
            *error = "cannot open verified app state directory";
        }
        return false;
    }
    if (!open_generation_dir(app_state_dir, generation_digest, &gen_dir)) {
        if (error != nullptr) {
            *error = "cannot open committed generation";
        }
        return false;
    }
    std::string disk_bytes;
    if (read_file_at(gen_dir, "bundle.bin", kMaxArtifactFileBytes, &disk_bytes) !=
        ReadFileStatus::kOk) {
        if (error != nullptr) {
            *error = "cannot read committed generation bundle";
        }
        return false;
    }
    out_bundle->assign(disk_bytes.begin(), disk_bytes.end());
    if (sha256_hex(*out_bundle) != expected_bundle_sha256) {
        out_bundle->clear();
        if (error != nullptr) {
            *error = "committed generation bundle digest mismatch";
        }
        return false;
    }
    return true;
}

StageCommitResult stage_and_commit_generation(const ManagedDir& state_dir,
                                              const ManagedDir& app_state_dir,
                                              const GenerationStoreContext& ctx,
                                              const std::string& operation_id,
                                              const std::string& version,
                                              const PreparedGenerationSnapshot& snapshot) {
    StageCommitResult out;
    out.resolved_source_name = snapshot.source_name;

    ManagedDir staging_root_dir;
    if (!prepare_subdir_at(state_dir, "staging", &staging_root_dir)) {
        out.error = "staging directory is not a verified directory";
        return out;
    }
    ManagedDir staging_dir;
    if (!staging_root_dir.create_exclusive_subdir(operation_id, &staging_dir)) {
        out.error = "cannot create exclusive staging directory";
        return out;
    }

    std::vector<std::uint8_t> local_cache_sidecar;
    if (snapshot.selected == SelectedArtifactKind::kSource &&
        snapshot.bundle_bytes.size() >= kMinLocalBytecodeCacheSourceBytes &&
        !ctx.worker_path.empty() && !ctx.runtime_compatibility_id.empty()) {
        std::vector<std::uint8_t> compiled_qjsb;
        std::string compile_err;
        if (compile_local_bytecode_cache(ctx.worker_path, snapshot.source_name,
                                         snapshot.bundle_bytes, snapshot.strict_sandbox,
                                         kDefaultLocalCompileTimeoutMs, &compiled_qjsb,
                                         &compile_err, ctx.stop_requested)) {
            std::string encode_err;
            const std::span<const std::uint8_t> hmac_key = effective_local_cache_hmac_key(ctx);
            if (!encode_local_bytecode_cache_sidecar(
                    ctx.runtime_compatibility_id, snapshot.source_name, snapshot.bundle_bytes,
                    compiled_qjsb, hmac_key, &local_cache_sidecar, &encode_err)) {
                local_cache_sidecar.clear();
            }
        }
    }

    const std::string generation_storage = generation_storage_dir_name(snapshot.generation_digest);
    std::string error;
    bool committed = false;
    bool shared_generation = false;
    if (!generation_storage.empty() &&
        write_file_at(staging_dir, "bundle.bin",
                      std::string(snapshot.bundle_bytes.begin(), snapshot.bundle_bytes.end()),
                      &error) &&
        write_file_at(staging_dir, "source.bin",
                      std::string(snapshot.source_bytes.begin(), snapshot.source_bytes.end()),
                      &error) &&
        (local_cache_sidecar.empty() ||
         write_file_at(staging_dir, workerlet::bytecode_format::kLocalCacheSidecarFile,
                       std::string(local_cache_sidecar.begin(), local_cache_sidecar.end()),
                       &error)) &&
        (snapshot.bytecode_bytes.empty() ||
         write_file_at(staging_dir, "bytecode.bin",
                       std::string(snapshot.bytecode_bytes.begin(), snapshot.bytecode_bytes.end()),
                       &error)) &&
        (snapshot.attestation_json_text.empty() ||
         write_file_at(staging_dir, "attestation.json", snapshot.attestation_json_text, &error)) &&
        (snapshot.signature_bytes.empty() ||
         write_file_at(
             staging_dir, workerlet::bytecode_format::kSignatureArtifactFile,
             std::string(snapshot.signature_bytes.begin(), snapshot.signature_bytes.end()),
             &error)) &&
        write_file_at(staging_dir, "effective.json", snapshot.effective_json, &error) &&
        write_file_at(staging_dir, "env.json", snapshot.env_metadata_json, &error) &&
        (snapshot.bindings_json.empty() ||
         write_file_at(staging_dir, "bindings.json", snapshot.bindings_json, &error)) &&
        (snapshot.grants_json.empty() ||
         write_file_at(staging_dir, "grants.json", snapshot.grants_json, &error)) &&
        write_file_at(staging_dir, "workerlet.json", snapshot.workerlet_json, &error) &&
        write_file_at(staging_dir, "artifact.json",
                      format_artifact_json(snapshot.selected, snapshot.source_name,
                                           snapshot.attestation_digest, snapshot.fallback_reason),
                      &error) &&
        write_file_at(staging_dir, "generation.json",
                      "{\"generation\":\"" + snapshot.generation_digest + "\"}", &error) &&
        write_file_at(staging_dir, kCompleteMarker, "ok\n", &error, /*barrier_sync=*/true)) {
        ManagedDir generations_dir;
        if (!prepare_subdir_at(app_state_dir, "generations", &generations_dir)) {
            error = "cannot prepare generations directory";
        } else if (!staging_dir.sync_dir_barrier(&error)) {
            error = "cannot sync the staged generation";
        } else {
            // Close the staged directory handle BEFORE moving it so Windows
            // NTFS never rejects the directory rename with ERROR_ACCESS_DENIED.
            staging_dir.reset();
            const CommitSubdirStatus pub_status = ManagedDir::commit_staged_subdir(
                staging_root_dir, operation_id, generations_dir, generation_storage, &error);
            bool shared_ok = false;
            if (pub_status == CommitSubdirStatus::kAlreadyExists) {
                shared_generation = true;
                const ValidatedGeneration shared = validate_committed_generation(
                    app_state_dir, ctx, snapshot.generation_digest, version);
                shared_ok = shared.ok;
                if (shared.ok) {
                    out.resolved_source_name = shared.source_name;
                } else {
                    error = "cannot share an invalid generation";
                }
            }
            const bool accepted =
                pub_status == CommitSubdirStatus::kCommitted || (shared_generation && shared_ok);
            if (accepted && generations_dir.sync_dir_barrier(&error)) {
                committed = true;
            } else if (!accepted && error.empty()) {
                error = "cannot publish the generation";
            }
            if (committed && shared_generation) {
                (void)staging_root_dir.remove_subdir_tree(operation_id);
            }
        }
    }
    staging_dir.reset();
    if (!committed) {
        (void)staging_root_dir.remove_subdir_tree(operation_id);
        out.error = error.empty() ? "staging failed" : error;
        return out;
    }
    out.ok = true;
    out.shared_generation = shared_generation;
    return out;
}

ValidatedGeneration validate_committed_generation(const ManagedDir& app_state_dir,
                                                  const GenerationStoreContext& ctx,
                                                  const std::string& generation,
                                                  const std::string& unmapped_version_hint) {
    ValidatedGeneration validated;
    const auto fail = [&](const std::string& message) {
        validated.ok = false;
        validated.error = message;
    };
    if (!generation_is_complete(app_state_dir, generation)) {
        fail("committed generation is not complete");
        return validated;
    }
    std::string error;
    std::string bundle_bin;
    std::string source_bin;
    std::string bytecode_bin;
    std::string attestation_json;
    std::string signature_bytes;
    std::string effective_json;
    std::string env_json;
    std::string artifact_text;
    std::string workerlet_json;
    std::string generation_text;
    std::string bindings_json;
    ReadFileStatus bindings_status = ReadFileStatus::kInvalid;
    {
        ManagedDir generation_dir;
        if (!open_generation_dir(app_state_dir, generation, &generation_dir,
                                 /*ensure_generations_parent=*/true)) {
            fail("cannot open committed generation");
            return validated;
        }
        const ReadFileStatus bundle_status =
            read_file_at(generation_dir, "bundle.bin", kMaxArtifactFileBytes, &bundle_bin);
        const ReadFileStatus source_status =
            read_file_at(generation_dir, "source.bin", kMaxArtifactFileBytes, &source_bin);
        const ReadFileStatus effective_status =
            read_file_at(generation_dir, "effective.json", kMaxConfigFileBytes, &effective_json);
        const ReadFileStatus env_status =
            read_file_at(generation_dir, "env.json", kMaxEnvironmentMetadataJsonBytes, &env_json);
        const ReadFileStatus artifact_status =
            read_file_at(generation_dir, "artifact.json", kMaxConfigFileBytes, &artifact_text);
        const ReadFileStatus workerlet_status =
            read_file_at(generation_dir, "workerlet.json", kMaxConfigFileBytes, &workerlet_json);
        bindings_status = read_file_at(generation_dir, "bindings.json", kMaxBindingsSnapshotBytes,
                                       &bindings_json);
        const ReadFileStatus generation_status =
            read_file_at(generation_dir, "generation.json", 4096, &generation_text);
        const ReadFileStatus bytecode_status =
            read_file_at(generation_dir, "bytecode.bin", kMaxArtifactFileBytes, &bytecode_bin);
        const ReadFileStatus attestation_status = read_file_at(
            generation_dir, "attestation.json", kMaxAttestationFileBytes, &attestation_json);
        const ReadFileStatus signature_status =
            read_file_at(generation_dir, workerlet::bytecode_format::kSignatureArtifactFile,
                         kBytecodeSignatureBytes, &signature_bytes);
        const bool complete_snapshot =
            bundle_status == ReadFileStatus::kOk && source_status == ReadFileStatus::kOk &&
            effective_status == ReadFileStatus::kOk && env_status == ReadFileStatus::kOk &&
            artifact_status == ReadFileStatus::kOk && workerlet_status == ReadFileStatus::kOk &&
            generation_status == ReadFileStatus::kOk;
        const bool optional_snapshot_clean = bytecode_status != ReadFileStatus::kInvalid &&
                                             attestation_status != ReadFileStatus::kInvalid &&
                                             signature_status != ReadFileStatus::kInvalid &&
                                             bindings_status != ReadFileStatus::kInvalid;
        if (!complete_snapshot) {
            fail("committed generation snapshot is incomplete");
            return validated;
        }
        if (!optional_snapshot_clean) {
            fail("committed generation snapshot is invalid");
            return validated;
        }
        if (ctx.verify_committed_grants) {
            std::string grants_error;
            if (!ctx.verify_committed_grants(generation_dir, &grants_error)) {
                fail(grants_error.empty() ? "committed grants snapshot is invalid" : grants_error);
                return validated;
            }
        }
        if (bindings_status == ReadFileStatus::kOk) {
            const BindingSnapshotParseResult bindings_parsed =
                parse_bindings_snapshot(bindings_json);
            if (!bindings_parsed.ok) {
                fail("committed bindings snapshot is invalid");
                return validated;
            }
            validated.bindings = bindings_parsed.bindings;
        }
    }

    std::string recorded_generation;
    if (!parse_generation_digest_document(generation_text, &recorded_generation) ||
        recorded_generation != generation) {
        fail("committed generation record mismatch");
        return validated;
    }

    SelectedArtifactKind selected = SelectedArtifactKind::kSource;
    std::string snapshot_source_name;
    std::string snapshot_attestation_digest;
    if (!parse_artifact_json(artifact_text, &selected, &snapshot_source_name,
                             &snapshot_attestation_digest, &error)) {
        fail(error);
        return validated;
    }

    std::string embedded_version;
    if (!parse_source_name_structure(ctx.application, workerlet_json, !attestation_json.empty(),
                                     snapshot_source_name, &embedded_version)) {
        fail("committed source name mismatch");
        return validated;
    }
    std::set<std::string> mapped_versions;
    if (!collect_mapping_versions(app_state_dir, generation, &mapped_versions)) {
        fail("cannot read version mappings");
        return validated;
    }
    if (mapped_versions.find(embedded_version) == mapped_versions.end() &&
        (unmapped_version_hint.empty() || embedded_version != unmapped_version_hint)) {
        fail("committed source name mismatch");
        return validated;
    }
    const std::string derived_source_name = snapshot_source_name;

    const ConfigValidationResult validated_config =
        validate_config_json(ConfigDocument::kApplication, workerlet_json);
    if (!validated_config.ok) {
        fail("committed config rejected at " + validated_config.error.path + ": " +
             validated_config.error.message);
        return validated;
    }
    AppRequest app_request;
    if (!parse_app_request(std::vector<std::uint8_t>(workerlet_json.begin(), workerlet_json.end()),
                           &app_request, &error)) {
        fail(error);
        return validated;
    }

    if (!attestation_json.empty()) {
        BytecodeAttestationInput input;
        input.source = std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(source_bin.data()), source_bin.size());
        input.bytecode = std::optional<std::span<const std::uint8_t>>(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(bytecode_bin.data()), bytecode_bin.size()));
        input.attestation_json = std::string_view(attestation_json);
        input.signature =
            std::optional<std::span<const std::uint8_t>>(std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t*>(signature_bytes.data()),
                signature_bytes.size()));
        input.expected_application = ctx.application;
        input.expected_version = embedded_version;
        input.expected_source_name = derived_source_name;
        input.runtime_compatibility_id = ctx.runtime_compatibility_id;
        input.trusted_keys =
            std::span<const TrustedBytecodeKey>(ctx.trusted_keys.data(), ctx.trusted_keys.size());
        const BytecodeAttestationResult verified = verify_bytecode_attestation(input);
        if (selected == SelectedArtifactKind::kTrustedBytecode) {
            if (verified.selection != BytecodeArtifactSelection::kTrustedBytecode ||
                sha256_raw_hex(bundle_bin) != sha256_raw_hex(bytecode_bin)) {
                fail("committed trusted generation failed re-verification");
                return validated;
            }
            if (sha256_raw_hex(attestation_json) != snapshot_attestation_digest) {
                fail("committed attestation digest mismatch");
                return validated;
            }
        } else if (verified.selection != BytecodeArtifactSelection::kSource ||
                   verified.code != BytecodeAttestationErrorCode::kCompatibilityMismatch ||
                   sha256_raw_hex(attestation_json) != snapshot_attestation_digest) {
            fail("committed fallback generation failed re-verification");
            return validated;
        }
    } else if (selected == SelectedArtifactKind::kTrustedBytecode ||
               !snapshot_attestation_digest.empty()) {
        fail("committed generation lost its attestation");
        return validated;
    }

    std::vector<std::string> key_ids;
    std::size_t env_secret_count = 0;
    collect_env_and_binding_secret_key_ids(app_request, validated.bindings, &key_ids,
                                           &env_secret_count);
    std::vector<SecretFileOutcome> outcomes;
    if (!key_ids.empty()) {
        if (!has_secret_root_configured(ctx)) {
            fail("secret root not configured");
            return validated;
        }
        ManagedDir app_secret_dir;
        if (!open_verified_app_secret_dir(ctx, &app_secret_dir)) {
            fail("secret app directory unverified");
            return validated;
        }
        outcomes = read_secret_files(app_secret_dir, key_ids);
    }

    std::string binding_secret_error;
    if (!attach_resolved_binding_secrets(&validated.bindings, outcomes, env_secret_count,
                                         /*verify_existing_revision=*/true,
                                         &binding_secret_error)) {
        fail(binding_secret_error);
        return validated;
    }

    ManagedEnvPolicyCompileResult env_policy = compile_managed_env_and_policy(
        ctx.application, ctx.host_policy, app_request, outcomes,
        [&env_json](const SecretSnapshotCompileResult& compiled_snapshot, std::string* err) {
            std::vector<EnvironmentSnapshotMetadata> committed_metadata;
            if (!parse_env_metadata(env_json, &committed_metadata, err)) {
                return false;
            }
            if (!env_metadata_equal(compiled_snapshot.snapshot.metadata(), committed_metadata)) {
                *err = "committed environment metadata mismatch";
                return false;
            }
            return true;
        });
    if (!env_policy.ok) {
        fail(env_policy.error);
        return validated;
    }
    PolicyCompileResult& compiled = env_policy.compiled;
    const SecretSnapshotCompileResult& snapshot = env_policy.snapshot;
    if (compiled.effective.effective_json != effective_json) {
        fail("committed effective config mismatch");
        return validated;
    }

    GenerationIdentityInput identity;
    identity.application_id = ctx.application;
    identity.source_digest = sha256_raw_hex(source_bin);
    identity.bytecode_attestation_digest = snapshot_attestation_digest;
    identity.selected_artifact = selected;
    identity.normalized_app_config_digest = compiled.effective.app_config_digest;
    identity.effective_policy_digest = compiled.effective.effective_digest;
    identity.effective_resource_digest = compiled.effective.effective_digest;
    identity.host_config_digest = host_policy_identity(ctx.host_policy);
    identity.secret_revision = snapshot.snapshot.secret_revision();
    identity.runtime_compatibility_id = ctx.runtime_compatibility_id;
    if (!validated.bindings.empty()) {
        identity.binding_set_digest = refresh_binding_set_digest(&validated.bindings);
    }
    identity.protocol_limits_digest =
        compute_protocol_limits_digest(4, protocol_limits_from_config(ctx.channels));
    const std::string recomputed_digest = compute_generation_digest(identity);
    if (recomputed_digest != generation) {
        fail("committed generation identity mismatch");
        return validated;
    }

    if (selected == SelectedArtifactKind::kSource &&
        sha256_raw_hex(bundle_bin) != sha256_raw_hex(source_bin)) {
        fail("committed bundle tampered");
        return validated;
    }
    validated.ok = true;
    validated.selected = selected;
    validated.source_name = derived_source_name;
    validated.bundle_bin = std::move(bundle_bin);
    validated.effective = std::move(compiled.effective);
    validated.env_values = std::move(env_policy.env_values);
    return validated;
}

HealthCheckConfig read_committed_generation_health_check(const GenerationStoreContext& ctx,
                                                         const std::string& generation) {
    HealthCheckConfig result;
    ManagedDir state_dir;
    ManagedDir app_state_dir;
    ManagedDir generation_dir;
    if (!open_verified_state_root(ctx.state_root, &state_dir) ||
        !open_verified_app_state_dir(state_dir, ctx.application, /*create=*/false,
                                     &app_state_dir) ||
        !open_generation_dir(app_state_dir, generation, &generation_dir,
                             /*ensure_generations_parent=*/true)) {
        return result;
    }
    std::string workerlet_json;
    const ReadFileStatus status =
        read_file_at(generation_dir, "workerlet.json", kMaxConfigFileBytes, &workerlet_json);
    if (status != ReadFileStatus::kOk) {
        emit_store_log(ctx.log, LogLane::kControl,
                       {.event = log_events::kHealthProbe,
                        .app = ctx.application,
                        .generation = generation,
                        .result = "error",
                        .message = "cannot read committed health check; "
                                   "passive signals only"});
        return result;
    }
    AppRequest app;
    std::string error;
    if (!parse_app_request(std::vector<std::uint8_t>(workerlet_json.begin(), workerlet_json.end()),
                           &app, &error)) {
        emit_store_log(ctx.log, LogLane::kControl,
                       {.event = log_events::kHealthProbe,
                        .app = ctx.application,
                        .generation = generation,
                        .result = "error",
                        .message = "cannot parse committed health check; "
                                   "passive signals only"});
        return result;
    }
    return app.health_check;
}

} // namespace workerlet::host
