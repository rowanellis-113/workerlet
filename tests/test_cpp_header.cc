#include "workerlet/runtime.hpp"

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <type_traits>
#include <vector>

static_assert(!std::is_copy_constructible<workerlet::Worker>::value, "Worker must be move-only");
static_assert(!std::is_copy_assignable<workerlet::Worker>::value, "Worker must not copy-assign");
static_assert(std::is_move_constructible<workerlet::Worker>::value, "Worker must be movable");
static_assert(std::is_move_assignable<workerlet::Worker>::value, "Worker must move-assign");
static_assert(!std::is_copy_constructible<workerlet::CapabilityPolicyBuilder>::value,
              "CapabilityPolicyBuilder must not expose stale copied pointers");
static_assert(std::is_base_of<std::runtime_error, workerlet::Error>::value,
              "workerlet::Error must inherit std::runtime_error");
static_assert(std::is_same<decltype(workerlet::recommended_worker_count()), uint32_t>::value,
              "recommended worker count type drifted");

namespace {

bool check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
    }
    return cond;
}

} // namespace

int main() {
    // 1. CapabilityPolicyBuilder: allow, scoped deny, boolean deny, environment,
    //    net_default without rules, and net_default with rules.
    {
        workerlet::CapabilityPolicyBuilder net_only;
        net_only.net_default(WORKERLET_EGRESS_ALLOW);
        const workerlet_capability_policy& net_desc = net_only.descriptor();
        if (!check(net_desc.net_policy != NULL &&
                       net_desc.net_policy->default_action == WORKERLET_EGRESS_ALLOW &&
                       net_desc.net_policy->rule_count == 0 && net_desc.net_policy->rules == NULL,
                   "CapabilityPolicyBuilder::net_default without rules")) {
            return 1;
        }
    }

    workerlet::CapabilityPolicyBuilder builder;
    builder.application_identity("cpp-test")
        .allow_module("workerlet:permissions")
        .allow_module("workerlet:env")
        .allow(WORKERLET_PERMISSION_RAW_SOCKET, 1)
        .allow(WORKERLET_PERMISSION_ENV, "APP_*", 2)
        .deny(WORKERLET_PERMISSION_ENV, "APP_SECRET", 3)
        .deny(WORKERLET_PERMISSION_FFI, 4)
        .environment("APP_MODE", "test")
        .net_default(WORKERLET_EGRESS_ALLOW)
        .net(WORKERLET_EGRESS_DENY, "internal.example.com", 443, 443, 5);
    const workerlet_capability_policy& policy = builder.descriptor();
    if (!check(policy.application_identity != NULL &&
                   std::string(policy.application_identity) == "cpp-test" &&
                   policy.allowed_module_count == 2 && policy.rule_count == 4 &&
                   policy.rules[2].action == WORKERLET_PERMISSION_DENY &&
                   policy.rules[2].resource != NULL &&
                   std::string(policy.rules[2].resource) == "APP_SECRET" &&
                   policy.rules[3].action == WORKERLET_PERMISSION_DENY &&
                   policy.rules[3].permission == WORKERLET_PERMISSION_FFI &&
                   policy.rules[3].resource == NULL && policy.rules[3].rule_id == 4 &&
                   policy.env_entry_count == 1 &&
                   std::string(policy.env_entries[0].name) == "APP_MODE" &&
                   std::string(policy.env_entries[0].value) == "test" &&
                   policy.net_policy != NULL &&
                   policy.net_policy->default_action == WORKERLET_EGRESS_ALLOW &&
                   policy.net_policy->rule_count == 1 &&
                   policy.net_policy->rules[0].action == WORKERLET_EGRESS_DENY &&
                   policy.net_policy->rules[0].rule_id == 5,
               "CapabilityPolicyBuilder full descriptor")) {
        return 1;
    }

    // 2. recommended_worker_count() and available_cpus() consistency.
    const uint32_t rec = workerlet::recommended_worker_count();
    const std::vector<uint32_t> cpus = workerlet::available_cpus();
    if (!check(cpus.size() == static_cast<size_t>(workerlet_available_cpu_count()),
               "available_cpus count matches C ABI")) {
        return 1;
    }
#if defined(__linux__) || defined(_WIN32)
    if (!check(rec >= 1 && !cpus.empty(), "topology returns non-empty CPUs")) {
        return 1;
    }
#else
    (void)rec;
#endif

    // 3. workerlet_channel_event_init_sized two-way size negotiation.
    if (!check(workerlet_channel_event_init_sized(NULL, sizeof(workerlet_channel_event)) ==
                   WORKERLET_INVALID_ARGUMENT,
               "channel_event_init_sized rejects NULL")) {
        return 1;
    }
    workerlet_channel_event ev_view;
    if (!check(workerlet_channel_event_init_sized(
                   &ev_view, static_cast<uint32_t>(offsetof(workerlet_channel_event, kind))) ==
                   WORKERLET_INVALID_ARGUMENT,
               "channel_event_init_sized rejects undersized buffer")) {
        return 1;
    }
    const uint32_t prefix_size =
        static_cast<uint32_t>(offsetof(workerlet_channel_event, kind) + sizeof(uint32_t));
    std::memset(&ev_view, 0x5A, sizeof(ev_view));
    if (!check(workerlet_channel_event_init_sized(&ev_view, prefix_size) == WORKERLET_OK &&
                   ev_view.struct_size == prefix_size &&
                   ev_view.version == WORKERLET_CHANNEL_EVENT_VERSION && ev_view.kind == 0,
               "channel_event_init_sized initializes prefix")) {
        return 1;
    }
    const uint8_t* raw_ev = reinterpret_cast<const uint8_t*>(&ev_view);
    for (size_t i = prefix_size; i < sizeof(ev_view); ++i) {
        if (!check(raw_ev[i] == 0x5A, "channel_event_init_sized preserves trailing canary")) {
            return 1;
        }
    }

    // 4. > 16 MiB source rejection on workerlet_compile_module_bytecode and
    //    workerlet_immutable_source_create, plus workerlet::Error formatting
    //    with and without workerlet_last_error().
    {
        workerlet_worker* dummy = NULL;
        const workerlet_result null_spawn = workerlet_worker_spawn_ex(NULL, NULL, &dummy);
        if (!check(null_spawn == WORKERLET_INVALID_ARGUMENT && workerlet_last_error() == NULL,
                   "null spawn clears last_error")) {
            return 1;
        }
        workerlet::Error plain_err(null_spawn);
        if (!check(plain_err.result() == WORKERLET_INVALID_ARGUMENT &&
                       std::string(plain_err.what()) == "invalid argument",
                   "workerlet::Error without detail")) {
            return 1;
        }

        const size_t kOver16MiB = 16U * 1024U * 1024U + 1U;
        std::vector<uint8_t> oversized(kOver16MiB, static_cast<uint8_t>(';'));

        workerlet_compile_options copts;
        if (!check(workerlet_compile_options_init(&copts, sizeof(copts)) == WORKERLET_OK,
                   "compile_options_init")) {
            return 1;
        }
        copts.source_name = "file:///oversized.js";
        workerlet_compile_result cresult = {NULL, 0};
        const workerlet_result crc =
            workerlet_compile_module_bytecode(&copts, &oversized[0], oversized.size(), &cresult);
        const char* cdetail = workerlet_last_error();
        if (!check(crc == WORKERLET_INVALID_ARGUMENT && cdetail != NULL && cdetail[0] != '\0',
                   "compile_module_bytecode rejects > 16 MiB with detail")) {
            return 1;
        }
        workerlet::Error detailed_err(crc);
        const std::string expected_what = std::string("invalid argument: ") + cdetail;
        if (!check(detailed_err.result() == WORKERLET_INVALID_ARGUMENT &&
                       std::string(detailed_err.what()) == expected_what,
                   "workerlet::Error appends ': ' + workerlet_last_error()")) {
            return 1;
        }

        int64_t ro_handle = 42;
        const workerlet_result irc =
            workerlet_immutable_source_create(&oversized[0], oversized.size(), &ro_handle);
        const char* idetail = workerlet_last_error();
        if (!check(irc == WORKERLET_INVALID_ARGUMENT && idetail != NULL && idetail[0] != '\0',
                   "immutable_source_create rejects > 16 MiB with detail")) {
            return 1;
        }
    }

    return 0;
}
