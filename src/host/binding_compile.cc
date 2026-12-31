// Binding v1 host compile pipeline. The subset proofs are static: a net
// rule is contained only by exact match, wildcard-label suffix match or
// CIDR block containment (never DNS results); fs paths by prefix; env and
// stdio by exact membership.

#include "common/win32_compat.h"

#include "host/binding_compile.h"

#include "host/config.h"
#include "host/json_codec.h"
#include "host/policy_compiler.h"
#include "host/units.h"
#include "common/ipc_validation.h"
#include "host/net_target.h"

#include <jansson.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace workerlet::host {
namespace {

bool fail(std::string* error, const char* message) {
    if (error != nullptr) {
        *error = message;
    }
    return false;
}

bool read_string_array(json_t* parent, const char* key, std::vector<std::string>* out,
                       std::string* error) {
    json_t* value = json_object_get(parent, key);
    if (value == nullptr) {
        return true;
    }
    if (!json_is_array(value)) {
        return fail(error, "binding permission list is not an array");
    }
    std::size_t index = 0;
    json_t* item = nullptr;
    json_array_foreach(value, index, item) {
        if (!json_is_string(item)) {
            return fail(error, "binding permission entry is not a string");
        }
        out->push_back(json_string_value(item));
    }
    return true;
}

// Binding manifests grant one port per target. Compile the App's port lists into
// the same concrete rule strings that the Worker and the committed snapshot consume.
bool compile_binding_net_rules(const std::vector<std::string>& requested,
                               const std::vector<std::string>& manifest,
                               std::vector<std::string>* effective) {
    std::vector<FetchTarget> grants;
    for (const std::string& rule : manifest) {
        FetchTarget grant;
        if (!parse_outbound_target_text(rule, &grant) || grant.ports.size() != 1)
            return false;
        grants.push_back(std::move(grant));
    }
    std::unordered_set<std::string> seen;
    for (const std::string& rule : requested) {
        FetchTarget target;
        if (!parse_outbound_target_text(rule, &target) || target.ports.empty())
            return false;
        const std::string wire_host =
            target.host.find(':') == std::string::npos ? target.host : "[" + target.host + "]";
        for (std::uint16_t port : target.ports) {
            std::string endpoint = wire_host + ":" + std::to_string(port);
            if (!seen.insert(endpoint).second)
                continue;
            if (seen.size() > workerlet::kMaxBindingRules ||
                std::none_of(grants.begin(), grants.end(), [&](const FetchTarget& grant) {
                    return port == grant.ports.front() &&
                           workerlet::net_host_contained(target.host, grant.host);
                }))
                return false;
            effective->push_back(std::move(endpoint));
        }
    }
    return true;
}

inline bool fs_path_contained(const std::string& app, const std::string& manifest) {
    return units::fs_path_contained(app, manifest);
}

bool contains_exact(const std::vector<std::string>& list, const std::string& value) {
    return std::find(list.begin(), list.end(), value) != list.end();
}

// Manifest JSON -> typed fields. The manifest already passed
// validate_binding_manifest, so every lookup is of a known shape.
bool parse_manifest_fields(const std::string& manifest_json, std::vector<std::string>* profiles,
                           std::vector<std::string>* modules, std::vector<std::string>* net_rules,
                           std::vector<std::string>* fs_read, std::vector<std::string>* fs_write,
                           std::vector<std::string>* env, std::vector<std::string>* stdio,
                           std::string* error) {
    StrictJsonResult parsed = parse_strict_json(manifest_json, kMaxBindingManifestBytes, 64U, true);
    if (!parsed.ok) {
        return fail(error, "binding manifest is unparseable");
    }
    json_t* root = parsed.root.get();
    json_t* sandbox = json_object_get(root, "sandbox");
    json_t* permissions = json_object_get(root, "permissions");
    if (sandbox != nullptr && !read_string_array(sandbox, "requires", profiles, error)) {
        return false;
    }
    if (permissions == nullptr || !read_string_array(permissions, "modules", modules, error) ||
        !read_string_array(permissions, "env", env, error) ||
        !read_string_array(permissions, "stdio", stdio, error)) {
        return fail(error, "binding manifest is malformed");
    }
    json_t* net = json_object_get(permissions, "net");
    if (net != nullptr && !read_string_array(net, "allow", net_rules, error)) {
        return false;
    }
    json_t* fs = json_object_get(permissions, "fs");
    if (fs != nullptr && (!read_string_array(fs, "read", fs_read, error) ||
                          !read_string_array(fs, "write", fs_write, error))) {
        return false;
    }
    return true;
}

} // namespace

void fill_digest_entry(EffectiveBinding& binding);

bool parse_app_bindings(const std::vector<std::uint8_t>& bytes, std::vector<AppBindingRequest>* out,
                        std::string* error) {
    if (out == nullptr) {
        return fail(error, "binding parse output is null");
    }
    json_error_t parse_error;
    UniqueJson root(json_loadb(reinterpret_cast<const char*>(bytes.data()), bytes.size(),
                               JSON_REJECT_DUPLICATES, &parse_error));
    if (!root || !json_is_object(root.get())) {
        return fail(error, "invalid workerlet.json");
    }
    json_t* bindings = json_object_get(root.get(), "bindings");
    if (bindings == nullptr) {
        return true; // zero bindings
    }
    if (!json_is_object(bindings)) {
        return fail(error, "app bindings is not an object");
    }
    std::vector<AppBindingRequest> parsed;
    void* iter = json_object_iter(bindings);
    for (; iter != nullptr; iter = json_object_iter_next(bindings, iter)) {
        AppBindingRequest request;
        request.id = json_object_iter_key(iter);
        json_t* entry = json_object_iter_value(iter);
        json_t* permissions = json_object_get(entry, "permissions");
        if (permissions != nullptr) {
            json_t* net = json_object_get(permissions, "net");
            if (net != nullptr && !read_string_array(net, "allow", &request.net_rules, error)) {
                return false;
            }
            json_t* fs = json_object_get(permissions, "fs");
            if (fs != nullptr && (!read_string_array(fs, "read", &request.fs_read, error) ||
                                  !read_string_array(fs, "write", &request.fs_write, error))) {
                return false;
            }
            if (!read_string_array(permissions, "env", &request.env, error) ||
                !read_string_array(permissions, "stdio", &request.stdio, error)) {
                return false;
            }
        }
        json_t* config = json_object_get(entry, "config");
        if (config != nullptr) {
            char* canonical = json_dumps(config, JSON_COMPACT | JSON_SORT_KEYS | JSON_ENSURE_ASCII);
            if (canonical == nullptr) {
                return fail(error, "binding config is unreadable");
            }
            request.config_json = canonical;
            std::free(canonical);
        }
        json_t* secrets = json_object_get(entry, "secrets");
        if (secrets != nullptr) {
            void* secret_iter = json_object_iter(secrets);
            for (; secret_iter != nullptr;
                 secret_iter = json_object_iter_next(secrets, secret_iter)) {
                // The map key is the public name the factory receives;
                // the valueFrom string is the provider key id.
                json_t* reference =
                    json_object_get(json_object_iter_value(secret_iter), "valueFrom");
                if (reference != nullptr && json_is_string(reference)) {
                    BindingSecretRef secret_ref;
                    secret_ref.name = json_object_iter_key(secret_iter);
                    secret_ref.key_id = json_string_value(reference);
                    request.secrets.push_back(std::move(secret_ref));
                }
            }
        }
        std::sort(request.secrets.begin(), request.secrets.end(),
                  [](const BindingSecretRef& a, const BindingSecretRef& b) {
                      return a.key_id < b.key_id;
                  });
        parsed.push_back(std::move(request));
    }
    std::sort(parsed.begin(), parsed.end(),
              [](const AppBindingRequest& a, const AppBindingRequest& b) { return a.id < b.id; });
    *out = std::move(parsed);
    return true;
}

std::string compute_effective_profile_digest(const std::vector<EffectiveBinding>& bindings) {
    if (bindings.empty()) {
        return {};
    }
    std::vector<std::string> profiles;
    for (const EffectiveBinding& binding : bindings) {
        for (const std::string& profile : binding.profiles) {
            profiles.push_back(profile);
        }
    }
    std::sort(profiles.begin(), profiles.end());
    profiles.erase(std::unique(profiles.begin(), profiles.end()), profiles.end());
    std::string canonical;
    for (const std::string& profile : profiles) {
        canonical += profile;
        canonical += '\n';
    }
    return sha256_hex(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(canonical.data()), canonical.size()));
}

workerlet::WorkerReadyProof
expected_worker_ready_proof(const std::vector<EffectiveBinding>& bindings,
                            const workerlet_worker_config& config, bool inspector_enabled) {
    std::vector<std::string> profiles;
    for (const EffectiveBinding& binding : bindings) {
        profiles.insert(profiles.end(), binding.profiles.begin(), binding.profiles.end());
    }
    const bool has_cgroup =
        config.sandbox_cgroup_path != nullptr && config.sandbox_cgroup_path[0] != '\0';
    return workerlet::compute_expected_ready_proof(
        profiles, !bindings.empty(), config.strict_sandbox != 0, config.sandbox_required_features,
        config.process_memory_limit, has_cgroup, inspector_enabled, std::string());
}

bool verify_worker_ready(const std::vector<std::uint8_t>& payload,
                         const std::string& compatibility_id,
                         const workerlet::WorkerReadyProof& expected, std::string* error) {
    return workerlet::verify_worker_ready_proof(payload, compatibility_id, expected, error);
}

std::string serialize_bindings_snapshot(const std::vector<EffectiveBinding>& bindings) {
    UniqueJson root(json_array());
    if (!root) {
        return {};
    }
    std::vector<const EffectiveBinding*> ordered;
    ordered.reserve(bindings.size());
    for (const EffectiveBinding& binding : bindings) {
        ordered.push_back(&binding);
    }
    std::sort(ordered.begin(), ordered.end(),
              [](const EffectiveBinding* left, const EffectiveBinding* right) {
                  return left->id < right->id;
              });
    std::uint64_t total_source_bytes = 0;
    std::string previous_id;
    for (const EffectiveBinding* binding_pointer : ordered) {
        const EffectiveBinding& binding = *binding_pointer;
        if (!valid_binding_id(binding.id) || (!previous_id.empty() && binding.id <= previous_id) ||
            binding.package.manifest_json.size() > kMaxBindingManifestBytes ||
            binding.package.source.size() > kMaxBindingSourceBytes ||
            binding.request.config_json.size() > kMaxBindingConfigBytes ||
            binding.package.source.size() > kMaxBindingGenerationSourceBytes - total_source_bytes ||
            !validate_binding_manifest(binding.package.manifest_json).ok) {
            return {};
        }
        previous_id = binding.id;
        total_source_bytes += binding.package.source.size();
        UniqueJson entry(json_object());
        const auto set_string = [&entry](const char* key, const std::string& value) {
            json_t* encoded = json_stringn(value.data(), value.size());
            return encoded != nullptr && json_object_set_new(entry.get(), key, encoded) == 0;
        };
        if (!entry || !set_string("id", binding.id) ||
            !set_string("manifest", binding.package.manifest_json) ||
            !set_string("source", binding.package.source) ||
            !set_string("config", binding.request.config_json)) {
            return {};
        }
        const auto list = [](const std::vector<std::string>& values) -> UniqueJson {
            UniqueJson array(json_array());
            if (!array) {
                return nullptr;
            }
            for (const std::string& value : values) {
                json_t* encoded = json_stringn(value.data(), value.size());
                if (encoded == nullptr || json_array_append_new(array.get(), encoded) != 0) {
                    return nullptr;
                }
            }
            return array;
        };
        const auto set_list = [&list, &entry](const char* key,
                                              const std::vector<std::string>& values) {
            UniqueJson array = list(values);
            // Jansson's _new APIs consume a non-null value on both success
            // and failure, so transfer ownership via release().
            return array && json_object_set_new(entry.get(), key, array.release()) == 0;
        };
        if (!set_list("net", binding.request.net_rules) ||
            !set_list("fs_read", binding.request.fs_read) ||
            !set_list("fs_write", binding.request.fs_write) ||
            !set_list("env", binding.request.env) || !set_list("stdio", binding.request.stdio) ||
            !set_list("profiles", binding.profiles) || !set_list("modules", binding.modules)) {
            return {};
        }
        UniqueJson secret_array(json_array());
        if (!secret_array) {
            return {};
        }
        std::vector<BindingSecretRef> sorted_secrets = binding.request.secrets;
        std::sort(sorted_secrets.begin(), sorted_secrets.end(),
                  [](const BindingSecretRef& left, const BindingSecretRef& right) {
                      if (left.name != right.name) {
                          return left.name < right.name;
                      }
                      if (left.key_id != right.key_id) {
                          return left.key_id < right.key_id;
                      }
                      return left.opaque_revision < right.opaque_revision;
                  });
        std::string previous_secret_name;
        for (const BindingSecretRef& secret_ref : sorted_secrets) {
            if (secret_ref.opaque_revision.empty() ||
                (!previous_secret_name.empty() && secret_ref.name == previous_secret_name)) {
                return {};
            }
            previous_secret_name = secret_ref.name;
            UniqueJson pair(json_array());
            const auto append_string = [&pair](const std::string& value) {
                json_t* encoded = json_stringn(value.data(), value.size());
                return encoded != nullptr && json_array_append_new(pair.get(), encoded) == 0;
            };
            if (!pair || !append_string(secret_ref.name) || !append_string(secret_ref.key_id) ||
                !append_string(secret_ref.opaque_revision) ||
                json_array_append_new(secret_array.get(), pair.release()) != 0) {
                return {};
            }
        }
        if (json_object_set_new(entry.get(), "secrets", secret_array.release()) != 0 ||
            json_array_append_new(root.get(), entry.release()) != 0) {
            return {};
        }
    }
    char* text = json_dumps(root.get(), JSON_COMPACT | JSON_ENSURE_ASCII);
    root.reset();
    if (text == nullptr) {
        return {};
    }
    std::string result(text);
    std::free(text);
    if (result.size() > kMaxBindingsSnapshotBytes) {
        return {};
    }
    return result;
}

namespace {

bool snapshot_string(json_t* parent, const char* key, std::string* out) {
    json_t* value = json_object_get(parent, key);
    if (!json_is_string(value)) {
        return false;
    }
    out->assign(json_string_value(value), json_string_length(value));
    return true;
}

bool snapshot_list(json_t* parent, const char* key, std::vector<std::string>* out) {
    json_t* value = json_object_get(parent, key);
    if (!json_is_array(value)) {
        return false;
    }
    std::unordered_set<std::string> seen;
    std::size_t index = 0;
    json_t* item = nullptr;
    json_array_foreach(value, index, item) {
        if (!json_is_string(item)) {
            return false;
        }
        std::string text(json_string_value(item), json_string_length(item));
        if (!seen.insert(text).second) {
            return false;
        }
        out->push_back(std::move(text));
    }
    return true;
}

bool canonical_config(const std::string& config, UniqueJson* parsed) {
    if (config.size() > kMaxBindingConfigBytes) {
        return false;
    }
    json_error_t parse_error;
    UniqueJson value(
        json_loadb(config.data(), config.size(), JSON_REJECT_DUPLICATES, &parse_error));
    if (!value || !json_is_object(value.get())) {
        return false;
    }
    char* dumped = json_dumps(value.get(), JSON_COMPACT | JSON_SORT_KEYS | JSON_ENSURE_ASCII);
    if (dumped == nullptr) {
        return false;
    }
    const bool matches = config == dumped;
    std::free(dumped);
    if (!matches) {
        return false;
    }
    *parsed = std::move(value);
    return true;
}

UniqueJson snapshot_json_list(const std::vector<std::string>& values) {
    UniqueJson array(json_array());
    if (!array) {
        return nullptr;
    }
    for (const std::string& value : values) {
        json_t* item = json_stringn(value.data(), value.size());
        if (item == nullptr || json_array_append_new(array.get(), item) != 0) {
            // json_array_append_new consumes non-null item even on failure.
            return nullptr;
        }
    }
    return array;
}

// Rebuild one minimal workerlet/app-v4 document and pass it through the same
// schema boundary as deployment. This re-establishes Binding ID, net/env,
// secret-name/key, config depth/size, and typed permission invariants during
// recovery instead of trusting the committed JSON wrapper.
bool validate_snapshot_request(const AppBindingRequest& request, json_t* config) {
    UniqueJson app(json_object());
    UniqueJson bindings(json_object());
    UniqueJson binding(json_object());
    UniqueJson permissions(json_object());
    UniqueJson net(json_object());
    UniqueJson fs(json_object());
    UniqueJson secrets(json_object());
    if (!app || !bindings || !binding || !permissions || !net || !fs || !secrets) {
        return false;
    }
    const auto put_raw_new = [](json_t* object, const char* key, json_t* value) {
        return value != nullptr && json_object_set_new(object, key, value) == 0;
    };
    const auto put_unique = [](json_t* object, const char* key, UniqueJson value) {
        return value && json_object_set_new(object, key, value.release()) == 0;
    };
    if (!put_raw_new(app.get(), "apiVersion", json_string("workerlet/app-v4")) ||
        !put_unique(net.get(), "allow", snapshot_json_list(request.net_rules)) ||
        !put_unique(fs.get(), "read", snapshot_json_list(request.fs_read)) ||
        !put_unique(fs.get(), "write", snapshot_json_list(request.fs_write)) ||
        !put_unique(permissions.get(), "net", std::move(net)) ||
        !put_unique(permissions.get(), "fs", std::move(fs)) ||
        !put_unique(permissions.get(), "env", snapshot_json_list(request.env)) ||
        !put_unique(permissions.get(), "stdio", snapshot_json_list(request.stdio)) ||
        !put_unique(binding.get(), "permissions", std::move(permissions)) ||
        json_object_set(binding.get(), "config", config) != 0) {
        return false;
    }
    for (const BindingSecretRef& secret : request.secrets) {
        UniqueJson reference(json_object());
        if (!reference ||
            !put_raw_new(reference.get(), "valueFrom",
                         json_stringn(secret.key_id.data(), secret.key_id.size())) ||
            json_object_set_new_nocheck(secrets.get(), secret.name.c_str(), reference.release()) !=
                0) {
            return false;
        }
    }
    if (!put_unique(binding.get(), "secrets", std::move(secrets)) ||
        json_object_set_new_nocheck(bindings.get(), request.id.c_str(), binding.release()) != 0 ||
        !put_unique(app.get(), "bindings", std::move(bindings))) {
        return false;
    }
    char* text = json_dumps(app.get(), JSON_COMPACT | JSON_ENSURE_ASCII);
    app.reset();
    if (text == nullptr) {
        return false;
    }
    const ConfigValidationResult validation =
        validate_config_json(ConfigDocument::kApplication, text);
    std::free(text);
    return validation.ok;
}

} // namespace

BindingSnapshotParseResult parse_bindings_snapshot(const std::string& json) {
    BindingSnapshotParseResult result;
    result.ok = false;
    if (json.size() > kMaxBindingsSnapshotBytes) {
        result.error = "bindings snapshot exceeds the size limit";
        return result;
    }
    json_error_t parse_error;
    UniqueJson root(json_loadb(json.data(), json.size(), JSON_REJECT_DUPLICATES, &parse_error));
    if (!root || !json_is_array(root.get())) {
        result.error = "bindings snapshot is malformed";
        return result;
    }

    static const char* const kFields[] = {
        "id",       "manifest", "source", "config",   "net",     "fs_read",
        "fs_write", "env",      "stdio",  "profiles", "modules", "secrets",
    };
    BindingRegistrySnapshot registry;
    std::vector<AppBindingRequest> requests;
    std::vector<std::vector<std::string>> committed_profiles;
    std::vector<std::vector<std::string>> committed_modules;
    std::uint64_t total_source_bytes = 0;
    std::string previous_id;
    std::size_t index = 0;
    json_t* entry = nullptr;
    json_array_foreach(root.get(), index, entry) {
        if (!json_is_object(entry) ||
            json_object_size(entry) != sizeof(kFields) / sizeof(kFields[0])) {
            result.error = "bindings snapshot entry has an invalid field set";
            return result;
        }
        for (const char* field : kFields) {
            if (json_object_get(entry, field) == nullptr) {
                result.error = "bindings snapshot entry has an invalid field set";
                return result;
            }
        }

        BindingPackageSnapshot package;
        AppBindingRequest request;
        std::vector<std::string> profiles;
        std::vector<std::string> modules;
        if (!snapshot_string(entry, "id", &package.id) ||
            !snapshot_string(entry, "manifest", &package.manifest_json) ||
            !snapshot_string(entry, "source", &package.source) ||
            !snapshot_string(entry, "config", &request.config_json) ||
            !valid_binding_id(package.id) || (!previous_id.empty() && package.id <= previous_id)) {
            result.error = "bindings snapshot binding IDs are invalid";
            return result;
        }
        previous_id = package.id;
        request.id = package.id;
        if (package.manifest_json.size() > kMaxBindingManifestBytes ||
            package.source.size() > kMaxBindingSourceBytes ||
            package.source.size() > kMaxBindingGenerationSourceBytes - total_source_bytes) {
            result.error = "bindings snapshot artifact exceeds a size limit";
            return result;
        }
        total_source_bytes += package.source.size();
        const ConfigValidationResult manifest_validation =
            validate_binding_manifest(package.manifest_json);
        if (!manifest_validation.ok) {
            result.error = "bindings snapshot manifest is invalid";
            return result;
        }
        if (!snapshot_list(entry, "net", &request.net_rules) ||
            !snapshot_list(entry, "fs_read", &request.fs_read) ||
            !snapshot_list(entry, "fs_write", &request.fs_write) ||
            !snapshot_list(entry, "env", &request.env) ||
            !snapshot_list(entry, "stdio", &request.stdio) ||
            !snapshot_list(entry, "profiles", &profiles) ||
            !snapshot_list(entry, "modules", &modules)) {
            result.error = "bindings snapshot list is invalid";
            return result;
        }

        json_t* secret_array = json_object_get(entry, "secrets");
        if (!json_is_array(secret_array)) {
            result.error = "bindings snapshot secrets are invalid";
            return result;
        }
        std::unordered_set<std::string> secret_names;
        std::size_t pair_index = 0;
        json_t* pair = nullptr;
        json_array_foreach(secret_array, pair_index, pair) {
            if (!json_is_array(pair) || json_array_size(pair) != 3) {
                result.error = "bindings snapshot secrets are invalid";
                return result;
            }
            BindingSecretRef secret;
            json_t* public_name = json_array_get(pair, 0);
            json_t* key_id = json_array_get(pair, 1);
            json_t* revision = json_array_get(pair, 2);
            if (!json_is_string(public_name) || !json_is_string(key_id) ||
                !json_is_string(revision)) {
                result.error = "bindings snapshot secrets are invalid";
                return result;
            }
            secret.name.assign(json_string_value(public_name), json_string_length(public_name));
            secret.key_id.assign(json_string_value(key_id), json_string_length(key_id));
            secret.opaque_revision.assign(json_string_value(revision),
                                          json_string_length(revision));
            if (secret.opaque_revision.empty() || !secret_names.insert(secret.name).second) {
                result.error = "bindings snapshot secrets are invalid";
                return result;
            }
            request.secrets.push_back(std::move(secret));
        }

        UniqueJson config;
        if (!canonical_config(request.config_json, &config) ||
            !validate_snapshot_request(request, config.get())) {
            result.error = "bindings snapshot request is invalid";
            return result;
        }

        package.manifest_digest = compute_binding_manifest_digest(package.manifest_json);
        package.source_digest = sha256_hex(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(package.source.data()), package.source.size()));
        registry.packages.push_back(std::move(package));
        requests.push_back(std::move(request));
        committed_profiles.push_back(std::move(profiles));
        committed_modules.push_back(std::move(modules));
    }
    root.reset();

    BindingCompileResult compiled = compile_effective_bindings(registry, requests);
    if (!compiled.ok || compiled.bindings.size() != committed_profiles.size()) {
        result.error = "bindings snapshot effective policy is invalid";
        return result;
    }
    for (std::size_t binding_index = 0; binding_index < compiled.bindings.size(); ++binding_index) {
        if (compiled.bindings[binding_index].profiles != committed_profiles[binding_index] ||
            compiled.bindings[binding_index].modules != committed_modules[binding_index]) {
            result.error = "bindings snapshot manifest-derived fields do not match";
            return result;
        }
    }
    result.bindings = std::move(compiled.bindings);
    result.ok = true;
    return result;
}
bool build_binding_descriptor(const EffectiveBinding& binding, workerlet_binding_descriptor* out) {
    if (out == nullptr) {
        return false;
    }
    std::memset(out, 0, sizeof(*out));
    out->struct_size = sizeof(*out);
    out->version = WORKERLET_BINDING_DESCRIPTOR_VERSION;
    out->binding_name = binding.id.c_str();
    out->source.data = reinterpret_cast<const std::uint8_t*>(binding.package.source.data());
    out->source.size = binding.package.source.size();
    out->config_json.data =
        reinterpret_cast<const std::uint8_t*>(binding.request.config_json.data());
    out->config_json.size = binding.request.config_json.size();
    // The descriptor's policy/sandbox views below must stay alive for the
    // duration of the call; workerlet_worker_load_binding copies them.
    static thread_local std::vector<std::string> net_rules;
    static thread_local std::vector<const char*> net_views;
    static thread_local std::vector<std::string> fs_read;
    static thread_local std::vector<const char*> fs_read_views;
    static thread_local std::vector<std::string> fs_write;
    static thread_local std::vector<const char*> fs_write_views;
    static thread_local std::vector<std::string> env;
    static thread_local std::vector<const char*> env_views;
    static thread_local std::vector<std::string> stdio;
    static thread_local std::vector<const char*> stdio_views;
    static thread_local std::vector<std::string> modules;
    static thread_local std::vector<const char*> module_views;
    static thread_local std::vector<std::string> profiles;
    static thread_local std::vector<const char*> profile_views;
    static thread_local std::vector<workerlet_binding_secret> secrets;
    static thread_local workerlet_binding_policy policy;
    static thread_local workerlet_sandbox_requirements sandbox;
    net_rules = binding.request.net_rules;
    fs_read = binding.request.fs_read;
    fs_write = binding.request.fs_write;
    env = binding.request.env;
    stdio = binding.request.stdio;
    modules = binding.modules;
    profiles = binding.profiles;
    const auto views = [](const std::vector<std::string>& values,
                          std::vector<const char*>* out_views) {
        out_views->clear();
        out_views->reserve(values.size());
        for (const std::string& value : values) {
            out_views->push_back(value.c_str());
        }
    };
    views(net_rules, &net_views);
    views(fs_read, &fs_read_views);
    views(fs_write, &fs_write_views);
    views(env, &env_views);
    views(stdio, &stdio_views);
    views(modules, &module_views);
    views(profiles, &profile_views);
    std::memset(&policy, 0, sizeof(policy));
    policy.modules = module_views.empty() ? nullptr : &module_views[0];
    policy.module_count = static_cast<uint32_t>(module_views.size());
    policy.net_rules = net_views.empty() ? nullptr : &net_views[0];
    policy.net_rule_count = static_cast<uint32_t>(net_views.size());
    policy.fs_read = fs_read_views.empty() ? nullptr : &fs_read_views[0];
    policy.fs_read_count = static_cast<uint32_t>(fs_read_views.size());
    policy.fs_write = fs_write_views.empty() ? nullptr : &fs_write_views[0];
    policy.fs_write_count = static_cast<uint32_t>(fs_write_views.size());
    policy.env = env_views.empty() ? nullptr : &env_views[0];
    policy.env_count = static_cast<uint32_t>(env_views.size());
    policy.stdio = stdio_views.empty() ? nullptr : &stdio_views[0];
    policy.stdio_count = static_cast<uint32_t>(stdio_views.size());
    out->policy = &policy;
    std::memset(&sandbox, 0, sizeof(sandbox));
    sandbox.profiles = profile_views.empty() ? nullptr : &profile_views[0];
    sandbox.profile_count = static_cast<uint32_t>(profile_views.size());
    out->sandbox = &sandbox;
    secrets.clear();
    secrets.reserve(binding.secret_values.size());
    for (const auto& value : binding.secret_values) {
        workerlet_binding_secret secret;
        std::memset(&secret, 0, sizeof(secret));
        secret.key = value.name.c_str();
        secret.value.data = reinterpret_cast<const std::uint8_t*>(value.value.data());
        secret.value.size = value.value.size();
        secrets.push_back(secret);
    }
    if (!secrets.empty()) {
        out->secrets = &secrets[0];
        out->secret_count = static_cast<uint32_t>(secrets.size());
    }
    return true;
}

bool load_effective_bindings_into_worker(workerlet_worker* worker,
                                         const std::vector<EffectiveBinding>& bindings,
                                         std::string* error) {
    if (worker == nullptr) {
        if (error != nullptr) {
            *error = "binding worker is null";
        }
        return false;
    }
    for (const EffectiveBinding& binding : bindings) {
        workerlet_binding_descriptor descriptor;
        if (!build_binding_descriptor(binding, &descriptor)) {
            if (error != nullptr) {
                *error = "binding descriptor build failed: " + binding.id;
            }
            return false;
        }
        const workerlet_result result = workerlet_worker_load_binding(worker, &descriptor);
        if (result != WORKERLET_OK) {
            if (error != nullptr) {
                *error =
                    "binding load failed: " + binding.id + ": " + workerlet_result_string(result);
            }
            return false;
        }
    }
    return true;
}

bool load_worker_bindings_and_artifact(workerlet_worker* worker,
                                       const std::vector<EffectiveBinding>& bindings,
                                       std::span<const std::uint8_t> artifact,
                                       bool trusted_bytecode, const std::string& source_name,
                                       std::string* error) {
    if (!load_effective_bindings_into_worker(worker, bindings, error)) {
        return false;
    }
    const workerlet_result load_result =
        trusted_bytecode ? workerlet_worker_load_trusted_bytecode_named(
                               worker, artifact.data(), artifact.size(), source_name.c_str())
                         : workerlet_worker_load_bundle_named(worker, artifact.data(),
                                                              artifact.size(), source_name.c_str());
    if (load_result != WORKERLET_OK) {
        if (error != nullptr) {
            *error = "bundle load failed: " + std::string(workerlet_result_string(load_result));
        }
        return false;
    }
    const workerlet_result flush_result = workerlet_worker_flush(worker);
    if (flush_result != WORKERLET_OK && flush_result != WORKERLET_WOULD_BLOCK) {
        if (error != nullptr) {
            *error = "bundle flush failed: " + std::string(workerlet_result_string(flush_result));
        }
        return false;
    }
    return true;
}

// Rebuilds every identity-relevant digest field from the binding's own
// committed bytes — used by both the deploy compile and the recovery
// parse so both re-derive identical digest material.
void fill_digest_entry(EffectiveBinding& binding) {
    const auto append_u32 = [](std::vector<std::uint8_t>* output, std::size_t count) {
        const std::uint32_t value = static_cast<std::uint32_t>(count);
        output->push_back(static_cast<std::uint8_t>(value >> 24));
        output->push_back(static_cast<std::uint8_t>(value >> 16));
        output->push_back(static_cast<std::uint8_t>(value >> 8));
        output->push_back(static_cast<std::uint8_t>(value));
    };
    const auto append_field = [&append_u32](std::vector<std::uint8_t>* output,
                                            std::string_view value) {
        append_u32(output, value.size());
        output->insert(output->end(), value.begin(), value.end());
    };
    binding.digest_entry.id = binding.id;
    binding.digest_entry.manifest_digest = binding.package.manifest_digest;
    binding.digest_entry.source_digest = binding.package.source_digest;
    binding.digest_entry.config_digest = sha256_hex(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(binding.request.config_json.data()),
        binding.request.config_json.size()));
    std::vector<std::uint8_t> canonical;
    static constexpr char kPermissionDomain[] = "workerlet-binding-permissions-v1\0";
    canonical.insert(canonical.end(), kPermissionDomain,
                     kPermissionDomain + sizeof(kPermissionDomain) - 1);
    const std::vector<std::string>* permission_lists[] = {
        &binding.request.net_rules, &binding.request.fs_read, &binding.request.fs_write,
        &binding.request.env,       &binding.request.stdio,
    };
    for (const std::vector<std::string>* list : permission_lists) {
        append_u32(&canonical, list->size());
        for (const std::string& value : *list) {
            append_field(&canonical, value);
        }
    }
    binding.digest_entry.permission_digest =
        sha256_hex(std::span<const std::uint8_t>(canonical.data(), canonical.size()));
    std::string profile_canonical;
    std::vector<std::string> sorted_profiles = binding.profiles;
    std::sort(sorted_profiles.begin(), sorted_profiles.end());
    for (const std::string& profile : sorted_profiles) {
        profile_canonical += profile + "\n";
    }
    binding.digest_entry.profile_digest = sha256_hex(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(profile_canonical.data()), profile_canonical.size()));
    binding.digest_entry.binding_runtime_compatibility =
        std::string(kBindingRuntimeCompatibilityVersion);
    binding.digest_entry.secret_key_ids.clear();
    std::vector<BindingSecretRef> sorted_secrets = binding.request.secrets;
    std::sort(sorted_secrets.begin(), sorted_secrets.end(),
              [](const BindingSecretRef& left, const BindingSecretRef& right) {
                  if (left.name != right.name) {
                      return left.name < right.name;
                  }
                  if (left.key_id != right.key_id) {
                      return left.key_id < right.key_id;
                  }
                  return left.opaque_revision < right.opaque_revision;
              });
    std::vector<std::uint8_t> revision_record;
    static constexpr char kSecretDomain[] = "workerlet-binding-secret-revisions-v1\0";
    revision_record.insert(revision_record.end(), kSecretDomain,
                           kSecretDomain + sizeof(kSecretDomain) - 1);
    append_u32(&revision_record, sorted_secrets.size());
    for (const BindingSecretRef& secret_ref : sorted_secrets) {
        binding.digest_entry.secret_key_ids.push_back(secret_ref.key_id);
        append_field(&revision_record, secret_ref.name);
        append_field(&revision_record, secret_ref.key_id);
        append_field(&revision_record, secret_ref.opaque_revision);
    }
    std::sort(binding.digest_entry.secret_key_ids.begin(),
              binding.digest_entry.secret_key_ids.end());
    binding.digest_entry.secret_revision =
        sha256_hex(std::span<const std::uint8_t>(revision_record.data(), revision_record.size()));
}

BindingCompileResult compile_effective_bindings(const BindingRegistrySnapshot& registry,
                                                const std::vector<AppBindingRequest>& requests) {
    BindingCompileResult result;
    result.ok = false;

    // Every declared id must exist exactly once in the registry snapshot.
    std::unordered_set<std::string> declared;
    declared.reserve(requests.size());
    for (const AppBindingRequest& request : requests) {
        if (!declared.insert(request.id).second) {
            result.error = "duplicate binding declaration: " + request.id;
            return result;
        }
    }

    std::vector<EffectiveBinding> effective;
    effective.reserve(requests.size());
    for (const AppBindingRequest& request : requests) {
        const BindingPackageSnapshot* package = nullptr;
        for (const BindingPackageSnapshot& candidate : registry.packages) {
            if (candidate.id == request.id) {
                package = &candidate;
                break;
            }
        }
        if (package == nullptr) {
            result.error = "binding is not installed: " + request.id;
            return result;
        }

        EffectiveBinding binding;
        binding.id = request.id;
        binding.package = *package;
        binding.request = request;

        // Manifest maximums.
        std::string error;
        std::vector<std::string> manifest_net;
        std::vector<std::string> manifest_fs_read;
        std::vector<std::string> manifest_fs_write;
        std::vector<std::string> manifest_env;
        std::vector<std::string> manifest_stdio;
        if (!parse_manifest_fields(package->manifest_json, &binding.profiles, &binding.modules,
                                   &manifest_net, &manifest_fs_read, &manifest_fs_write,
                                   &manifest_env, &manifest_stdio, &error)) {
            result.error = "binding manifest is malformed: " + request.id;
            return result;
        }

        // Static subset proofs (§2.3): every App rule must be provably
        // covered by a manifest rule.
        binding.request.net_rules.clear();
        if (!compile_binding_net_rules(request.net_rules, manifest_net,
                                       &binding.request.net_rules)) {
            result.error = "invalid or uncovered binding net rules: " + request.id;
            return result;
        }
        for (std::string& app_path : binding.request.fs_read) {
            bool covered = false;
            for (const std::string& manifest_path : manifest_fs_read) {
                if (fs_path_contained(app_path, manifest_path)) {
                    covered = true;
                    break;
                }
            }
            std::string normalized;
            if (!covered || !units::normalize_posix_path(app_path, &normalized)) {
                result.error = "binding fs read path is not covered by the "
                               "manifest: " +
                               request.id + " " + app_path;
                return result;
            }
            app_path = std::move(normalized);
        }
        for (std::string& app_path : binding.request.fs_write) {
            bool covered = false;
            for (const std::string& manifest_path : manifest_fs_write) {
                if (fs_path_contained(app_path, manifest_path)) {
                    covered = true;
                    break;
                }
            }
            std::string normalized;
            if (!covered || !units::normalize_posix_path(app_path, &normalized)) {
                result.error = "binding fs write path is not covered by "
                               "the manifest: " +
                               request.id + " " + app_path;
                return result;
            }
            app_path = std::move(normalized);
        }
        for (const std::string& app_env : request.env) {
            if (!contains_exact(manifest_env, app_env)) {
                result.error = "binding env name is not covered by the "
                               "manifest: " +
                               request.id + " " + app_env;
                return result;
            }
        }
        for (const std::string& app_stream : request.stdio) {
            if (!contains_exact(manifest_stdio, app_stream)) {
                result.error = "binding stdio stream is not covered by "
                               "the manifest: " +
                               request.id + " " + app_stream;
                return result;
            }
        }

        fill_digest_entry(binding);
        effective.push_back(std::move(binding));
    }
    result.set_digest = refresh_binding_set_digest(&effective);
    result.bindings = std::move(effective);
    result.ok = true;
    return result;
}

std::string refresh_binding_set_digest(std::vector<EffectiveBinding>* bindings) {
    if (bindings == nullptr) {
        return {};
    }
    std::vector<BindingSetDigestEntry> digest_entries;
    digest_entries.reserve(bindings->size());
    for (EffectiveBinding& binding : *bindings) {
        fill_digest_entry(binding);
        digest_entries.push_back(binding.digest_entry);
    }
    return compute_binding_set_digest(digest_entries);
}

} // namespace workerlet::host
