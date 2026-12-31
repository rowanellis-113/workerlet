#ifndef WORKERLET_WORKER_POLICY_GATES_H
#define WORKERLET_WORKER_POLICY_GATES_H

#include "worker/worker_startup_policy.h"

#include <cstdint>
#include <string>

namespace workerlet {
namespace worker {

struct WorkerAuditGateState {
    uint64_t window_started_ns;
    uint32_t window_count;
    std::string repeat_key;
    uint32_t repeat_count;

    WorkerAuditGateState() : window_started_ns(0), window_count(0), repeat_count(0) {}
};

#if defined(_WIN32)
// Windows fs paths use the canonical drive-letter absolute form (C:/dir/file).
// Backslashes are accepted on input and normalized away; UNC and drive-relative
// paths fail closed.
bool normalize_windows_fs_path(const std::string& input, std::string* normalized);
#endif

// Pre-sandbox libuv threadpool warm-up. Strict sandboxes deny thread creation,
// so the worker primes libuv's process-global pool before apply_sandbox().
void warm_pre_sandbox_uv_threadpool(bool strict_sandbox,
                                    const workerlet::WorkerStartupCapabilities& caps);

} // namespace worker
} // namespace workerlet

#endif // WORKERLET_WORKER_POLICY_GATES_H
