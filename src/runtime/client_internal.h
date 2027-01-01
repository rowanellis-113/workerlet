#ifndef WORKERLET_RUNTIME_CLIENT_INTERNAL_H
#define WORKERLET_RUNTIME_CLIENT_INTERNAL_H

#include "workerlet/runtime.h"
#include "runtime/client_inspector.h"

#include "common/capability_policy.h"
#include "common/channel_registry.h"
#include "common/egress_policy.h"
#include "common/flat_u64_map.h"
#include "common/protocol.h"
#include "common/win32_compat.h"
#if !defined(_WIN32)
#include <sys/types.h>
#endif

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <limits>
#include <map>
#include <new>
#include <set>
#include <string>
#include <vector>

#ifndef WORKERLET_WORKER_DEFAULT_PATH
#define WORKERLET_WORKER_DEFAULT_PATH "workerlet-core"
#endif

struct workerlet_worker {
    struct RequestState {
        uint32_t upgrade_channel_id = 0;
        uint64_t credit;
        bool ended;
        std::chrono::steady_clock::time_point deadline;
        // Arm once when the cooperative host first observes an overdue
        // read. Continuous polling retains the submission-time watchdog;
        // a host that resumes after withholding reads gets one bounded
        // opportunity to drain already queued worker timeout terminals.
        std::chrono::steady_clock::time_point observed_watchdog_deadline{};

        RequestState() : credit(0), ended(false) {}
    };

    using FlatRequestMap = workerlet::FlatU64Map<RequestState, 70>;

    int fd;
#if defined(_WIN32)
    // Worker process handle; NULL while no process is attached. The
    // public ABI reports the numeric pid via workerlet_worker_pid().
    HANDLE process;
    // Outer KILL_ON_JOB_CLOSE Nested Job Object owned by the parent for strict
    // Windows workers (NULL when non-strict or sanitizer).
    HANDLE job_handle = NULL;
    ~workerlet_worker() {
        if (job_handle != NULL) {
            CloseHandle(job_handle);
            job_handle = NULL;
        }
    }
#else
    pid_t pid;
#endif
    bool closed;
    // Binding v1: set by the first successful workerlet_worker_load_bundle*;
    // workerlet_worker_load_binding after it fails with INVALID_ARGUMENT.
    bool bundle_loaded;
    bool strict_sandbox = false;
    uint32_t sandbox_required_features = 0;
    uint64_t process_memory_limit = 0;
    bool has_cgroup_path = false;
    std::string sandbox_netns_identity;
    size_t loaded_binding_count = 0;
    std::vector<std::string> binding_sandbox_profiles;
    uint64_t request_timeout_ms;
    uint32_t max_inflight_requests;
    uint32_t max_header_bytes;
    uint32_t max_queued_bytes;
    // Startup artifacts larger than the wire queue are encoded incrementally.
    // Keep ownership until flush, including across nonblocking partial writes.
    struct StartupArtifact {
        uint16_t type;
        uint32_t flags;
        std::vector<uint8_t> bytes;
    };
    std::deque<StartupArtifact> startup_artifacts;
    size_t startup_offset = 0;
    size_t startup_bytes = 0;
    size_t write_offset;
    // The C++11 count/value/allocator overload selects a throwing empty
    // constructor, retaining value initialization and Debug iterator checks.
    std::vector<uint8_t> write_buffer{0, uint8_t{0}, std::allocator<uint8_t>{}};
    // Pinned from the spawn config; v4 pins the parser and the Hello
    // capability tail. worker_capabilities lands from the READY tail.
    uint32_t protocol_capabilities = 0;
    uint64_t memory_budget = UINT64_MAX;
    uint32_t worker_capabilities = 0;
    bool protocol_ready = false;
    // FetchRPC v4 A2 (T07): one registry validates both sides of the
    // channel frame stream; only live for spawn_ex at wire version 4.
    bool channel_registry_live = false;
    bool channel_clock_active = false;
    workerlet::ChannelRegistry channel_registry;
    std::chrono::steady_clock::time_point channel_clock = std::chrono::steady_clock::now();
    // Limits snapshot used to compose the Hello A2 extension.
    workerlet::protocol::ChannelLimits protocol_limits;
    // Native Module Worker (v0.5.0, module-worker-runtime.md §5.2/§5.3).
    bool module_worker_enabled = false;
    workerlet::protocol::ModuleWorkerHelloExtension module_worker_ext;
    workerlet::FlatU64Map<uint8_t, 70> active_tail_ids;
    struct PendingCancelState {
        std::chrono::steady_clock::time_point deadline;
        std::chrono::steady_clock::time_point observed_watchdog_deadline{};
        uint32_t upgrade_channel_id = 0;
    };
    using FlatPendingCancelMap = workerlet::FlatU64Map<PendingCancelState, 70>;
    FlatPendingCancelMap pending_cancel_requests;
    workerlet::EgressPolicy user_egress_snapshot;
    workerlet::protocol::Parser parser;
    FlatRequestMap requests;
    std::map<uint64_t, workerlet::protocol::UpgradeTail> staged_upgrades;
    uint32_t announced_channel_id = 0;
    std::set<uint64_t> canceled_requests;
    std::deque<uint64_t> canceled_request_order;
    // §13.2: ids of requests still inflight when the hard timeout killed
    // the worker. They drain one REQUEST_TIMEOUT event per next_event call
    // (stable map order) before the channel reports WORKERLET_CLOSED.
    std::vector<uint64_t> pending_timeouts{0, uint64_t{0}, std::allocator<uint64_t>{}};

    // Single-worker developer CDP debugger three-lane IPC state
    // (single-worker-cdp.md §7.4.4). Dormant when inspector_enabled == false so
    // production non-inspector workers retain the flat write_buffer fast path.
    struct OutboundFrame {
        std::vector<uint8_t> wire;
        uint16_t type = 0;
        uint64_t request_id = 0;
        uint32_t conn_seq = 0;
        bool accounts_runtime_window = false;
        bool reserved_shutdown_prepare = false;
    };
    bool inspector_enabled = false;
    bool inspector_ready = false;
    uint32_t inspector_confirmed_capabilities = 0;
    bool inspector_paused = false;
    std::chrono::steady_clock::time_point inspector_pause_started{};
    bool client_shutting_down = false;
    bool shutdown_prepare_sent = false;
    bool has_current_wire_frame = false;
    OutboundFrame current_wire_frame;
    size_t current_wire_offset = 0;
    std::deque<OutboundFrame> inspector_control_lane;
    size_t inspector_control_bytes = 0;
    std::deque<OutboundFrame> runtime_lane;
    size_t runtime_lane_bytes = 0;
    std::deque<OutboundFrame> inspector_payload_lane;
    size_t inspector_payload_bytes = 0;
    bool last_picked_lane2 = false;
    uint64_t runtime_tx_bytes_total = 0;
    uint64_t runtime_tx_frames_total = 0;
    uint64_t runtime_acked_bytes = 0;
    uint64_t runtime_acked_frames = 0;
    uint64_t inspector_rx_frames = 0;
    bool inspector_test_write_budget_enabled = false;
    size_t inspector_test_write_budget = 0;
    workerlet::inspector::EventCallback inspector_event_callback;
};

namespace workerlet {
namespace abi {

void clear_error();
void set_error(const char* detail);

// §10.2: no C++ exception may cross an extern "C" boundary. std::bad_alloc
// becomes WORKERLET_OUT_OF_MEMORY (only static text is stored), any other
// exception becomes WORKERLET_INTERNAL_ERROR. The guard itself allocates
// nothing.
template <typename Fn>
workerlet_result guard_result(Fn&& fn, const char* oom_detail, const char* error_detail_text) {
    clear_error();
    try {
        return fn();
    } catch (const std::bad_alloc&) {
        set_error(oom_detail);
        return WORKERLET_OUT_OF_MEMORY;
    } catch (const std::exception& exception) {
        set_error(error_detail_text ? error_detail_text : exception.what());
        return WORKERLET_INTERNAL_ERROR;
    } catch (...) {
        set_error(error_detail_text);
        return WORKERLET_INTERNAL_ERROR;
    }
}

// §10.2: for non-result entry points (CPU topology) an internal exception
// yields a documented conservative value plus a recorded error.
template <typename Fn, typename Value>
Value guard_value(Fn&& fn, Value conservative, const char* error_detail_text) {
    clear_error();
    try {
        return fn();
    } catch (const std::bad_alloc&) {
        set_error(error_detail_text);
        return conservative;
    } catch (const std::exception& exception) {
        set_error(error_detail_text ? error_detail_text : exception.what());
        return conservative;
    } catch (...) {
        set_error(error_detail_text);
        return conservative;
    }
}

// §10.3: checked accumulation helpers. Every reserve/insert/strlen
// accumulation before a payload write goes through these; overflow is an
// INVALID_ARGUMENT-class failure for the caller.
inline bool checked_add(size_t a, size_t b, size_t* out) {
    if (a > std::numeric_limits<size_t>::max() - b) {
        return false;
    }
    *out = a + b;
    return true;
}

inline bool checked_mul(size_t a, size_t b, size_t* out) {
    if (b != 0 && a > std::numeric_limits<size_t>::max() / b) {
        return false;
    }
    *out = a * b;
    return true;
}

} // namespace abi

namespace detail {

// Validate spawn options before creating a worker or acquiring OS resources.
struct ResolvedProtocol {
    uint64_t memory_budget = UINT64_MAX;
    uint16_t spawn_flags = 0;
    uint32_t capabilities = 0;
    protocol::ChannelLimits limits;
    bool module_worker = false;
    protocol::ModuleWorkerHelloExtension module_worker_ext;
    int64_t borrowed_source_handle = -1;
    uint64_t borrowed_source_size = 0;
};

void sync_channel_clock_arm(workerlet_worker* worker);
workerlet_result advance_channel_clock(workerlet_worker* worker);
void clear_inspector_lanes(workerlet_worker* worker);
void close_worker_transport(workerlet_worker* worker, bool teardown_channels);
size_t inspector_runtime_queued_bytes(const workerlet_worker* worker);
bool inspector_runtime_window_allows(const workerlet_worker* worker, uint16_t type,
                                     size_t wire_bytes, size_t frame_count);
workerlet_result queue_runtime_frame_inspector(workerlet_worker* worker, uint16_t type,
                                               uint64_t request_id, std::vector<uint8_t>&& wire);
bool withdraw_unwritten_request_inspector(workerlet_worker* worker, uint64_t request_id);
workerlet_result queue_frame(workerlet_worker* worker, const protocol::Frame& frame);
workerlet_result resolve_protocol_options(const workerlet_protocol_options* options,
                                          ResolvedProtocol* out);
workerlet_result send_hello(workerlet_worker* worker, const workerlet_worker_config& config,
                            const CapabilityPolicy& validated_capability,
                            uint32_t file_descriptor_limit, uint32_t preinstalled_sandbox_features);
workerlet_result spawn_worker_internal(const workerlet_worker_config* input,
                                       const ResolvedProtocol& resolved,
                                       workerlet_worker** out_worker);

} // namespace detail
} // namespace workerlet

#endif
