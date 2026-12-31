// Frozen M1D managed Admin adapter RED suite (Linux, macOS, Windows).
//
// Freezes two distinct production roles:
//   1. ManagedAdminBackend maps an exact App ID to its ManagedHostOptions and
//      calls the real managed_* coordinator functions.
//   2. AsyncAdminBackend places deploy/retire work on a bounded background
//      queue, returns an operation ID immediately, and owns observable
//      validating -> terminal operation status without leaking inner errors.

#include "host_win32_test_fs.h"

#include "host/admin_api.h"
#include "host/managed_admin_backend.h"
#include "host/managed_host.h"
#include "host/worker_executor.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

[[noreturn]] void fail(const std::string& message) {
    std::cerr << "FAIL: " << message << std::endl;
    std::exit(1);
}

void require(bool condition, const std::string& message) {
    if (!condition) {
        fail(message);
    }
}

bool valid_operation_id(const std::string& value) {
    if (value.empty() || value.size() > 64) {
        return false;
    }
    const auto alnum = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    };
    if (!alnum(value.front())) {
        return false;
    }
    for (const char c : value) {
        if (!alnum(c) && c != '_' && c != '-') {
            return false;
        }
    }
    return true;
}

class BlockingAdminBackend final : public workerlet::host::AdminBackend {
  public:
    workerlet::host::DeployOutcome deploy(const std::string& application,
                                          const std::string& version,
                                          workerlet::host::OperationStatus* status) override {
        (void)application;
        std::unique_lock<std::mutex> lock(mutex_);
        ++calls_;
        started_ = true;
        condition_.notify_all();
        condition_.wait(lock, [&]() { return released_; });
        workerlet::host::DeployOutcome outcome;
        outcome.operation_id = "inner-operation-must-not-escape";
        status->operation_id = outcome.operation_id;
        status->version = version;
        if (fail_) {
            outcome.error = sensitive_error_;
            status->state = workerlet::host::OperationState::kFailed;
            status->error = sensitive_error_;
        } else {
            outcome.ok = true;
            status->state = workerlet::host::OperationState::kActive;
        }
        return outcome;
    }

    workerlet::host::DeployOutcome retire(const std::string& application,
                                          workerlet::host::OperationStatus* status) override {
        return deploy(application, {}, status);
    }

    workerlet::host::OperationStatus operation_status(const std::string& operation_id) override {
        workerlet::host::OperationStatus status;
        status.operation_id = operation_id;
        status.state = workerlet::host::OperationState::kFailed;
        status.error = "inner operation not found";
        return status;
    }

    workerlet::host::AppStatus app_status(const std::string& application) override {
        return {.active = false, .app = application};
    }

    void wait_started() {
        std::unique_lock<std::mutex> lock(mutex_);
        require(condition_.wait_for(lock, std::chrono::seconds(2), [&]() { return started_; }),
                "async Admin operation never reached its backend");
    }

    void release(bool fail_operation = false) {
        std::lock_guard<std::mutex> lock(mutex_);
        fail_ = fail_operation;
        released_ = true;
        condition_.notify_all();
    }

    int calls() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return calls_;
    }

    const std::string& sensitive_error() const { return sensitive_error_; }

  private:
    mutable std::mutex mutex_;
    std::condition_variable condition_;
    bool started_ = false;
    bool released_ = false;
    bool fail_ = false;
    int calls_ = 0;
    std::string sensitive_error_ = "secret-canary-from-inner-managed-operation";
};

workerlet::host::OperationStatus wait_terminal(workerlet::host::AsyncAdminBackend* backend,
                                               const std::string& operation_id) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    for (;;) {
        const workerlet::host::OperationStatus status = backend->operation_status(operation_id);
        if (status.state == workerlet::host::OperationState::kActive ||
            status.state == workerlet::host::OperationState::kFailed) {
            return status;
        }
        require(std::chrono::steady_clock::now() < deadline,
                "async Admin operation did not reach a terminal state");
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

struct StateFixture {
    std::string root;

    StateFixture() {
        root = workerlet::test_fs::create_secure_temp_dir("wl-mab");
        require(!root.empty(), "cannot create managed Admin state fixture");
        require(workerlet::test_fs::mkdir_owner_only(root + "/apps"),
                "cannot create managed Admin apps directory");
        require(workerlet::test_fs::mkdir_owner_only(root + "/apps/orders") &&
                    workerlet::test_fs::mkdir_owner_only(root + "/apps/payments"),
                "cannot create managed Admin App directories");
        write_active("orders", "orders-v1", 'a');
        write_active("payments", "payments-v2", 'b');
    }

    ~StateFixture() { workerlet::test_fs::remove_tree_best_effort(root); }

    void write_active(const std::string& application, const std::string& version,
                      char digest_byte) {
        const std::string path = root + "/apps/" + application + "/active.json";
        const std::string bytes = "{\"schema\":\"workerlet-active-v1\",\"app\":\"" + application +
                                  "\",\"state\":\"active\",\"version\":\"" + version +
                                  "\",\"generation\":\"sha256:" + std::string(64, digest_byte) +
                                  "\"}";
        require(workerlet::test_fs::write_file_owner_only(path, bytes),
                "cannot write managed Admin active state");
    }

    std::string read_active(const std::string& application) const {
        return workerlet::test_fs::read_file_bytes(root + "/apps/" + application + "/active.json");
    }
};

} // namespace

int main(int argc, char** argv) {
#if defined(_WIN32)
    require(workerlet::win32::ensure_winsock(), "cannot initialize Winsock");
    workerlet::win32::set_binary_file_defaults();
#endif
    require(argc == 2, "expected one managed Admin backend test mode");
    const std::string mode = argv[1];

    if (mode == "host_admin_async_deploy_progress") {
        BlockingAdminBackend inner;
        workerlet::host::AsyncAdminBackendOptions options;
        options.max_pending_operations = 4;
        workerlet::host::AsyncAdminBackend backend(&inner, options);
        workerlet::host::OperationStatus submitted;
        const auto started = std::chrono::steady_clock::now();
        const workerlet::host::DeployOutcome outcome = backend.deploy("orders", "v1", &submitted);
        const auto elapsed = std::chrono::steady_clock::now() - started;
        require(outcome.ok && valid_operation_id(outcome.operation_id),
                "async Admin deploy was not accepted with a valid ID");
        require(elapsed < std::chrono::milliseconds(250),
                "Admin deploy blocked on the managed operation");
        require(submitted.operation_id == outcome.operation_id && submitted.version == "v1" &&
                    submitted.state == workerlet::host::OperationState::kValidating,
                "Admin deploy did not publish its initial progress");
        inner.wait_started();
        const workerlet::host::OperationStatus running =
            backend.operation_status(outcome.operation_id);
        require(running.operation_id == outcome.operation_id &&
                    running.state != workerlet::host::OperationState::kActive &&
                    running.state != workerlet::host::OperationState::kFailed,
                "async Admin operation became terminal before backend exit");
        inner.release();
        const workerlet::host::OperationStatus terminal =
            wait_terminal(&backend, outcome.operation_id);
        require(terminal.operation_id == outcome.operation_id && terminal.version == "v1" &&
                    terminal.state == workerlet::host::OperationState::kActive,
                "async Admin success lost its public operation identity");
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_async_failure_and_capacity") {
        BlockingAdminBackend inner;
        workerlet::host::AsyncAdminBackendOptions options;
        options.max_pending_operations = 1;
        workerlet::host::AsyncAdminBackend backend(&inner, options);
        workerlet::host::OperationStatus first_status;
        const workerlet::host::DeployOutcome first = backend.deploy("orders", "v1", &first_status);
        require(first.ok, "first bounded Admin operation was not accepted");
        inner.wait_started();
        workerlet::host::OperationStatus second_status;
        const workerlet::host::DeployOutcome second = backend.retire("payments", &second_status);
        require(!second.ok && inner.calls() == 1, "Admin operation capacity was not fail-closed");
        inner.release(true);
        const workerlet::host::OperationStatus terminal =
            wait_terminal(&backend, first.operation_id);
        require(terminal.state == workerlet::host::OperationState::kFailed,
                "failed managed operation was not recorded as failed");
        require(terminal.error.find(inner.sensitive_error()) == std::string::npos,
                "async Admin registry retained a sensitive inner error");
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_managed_admin_routes_real_coordinator") {
        StateFixture state;
        workerlet::host::ManagedHostOptions orders;
        orders.application = "orders";
        orders.state_root = state.root;
        workerlet::host::ManagedHostOptions payments;
        payments.application = "payments";
        payments.state_root = state.root;
        std::string committed_application;
        orders.prepare_retire = [](const std::string& application, std::string*) {
            auto plan = std::make_unique<workerlet::host::RetirePlan>();
            plan->application = application;
            return plan;
        };
        orders.commit_retire = [&](workerlet::host::RetirePlan* plan) {
            committed_application = plan->application;
        };
        orders.abort_retire = [](workerlet::host::RetirePlan*) { fail("unexpected retire abort"); };
        std::vector<workerlet::host::ManagedHostOptions*> applications = {
            &orders,
            &payments,
        };
        workerlet::host::ManagedAdminBackend backend(applications);

        const workerlet::host::AppStatus orders_status = backend.app_status("orders");
        const workerlet::host::AppStatus payments_status = backend.app_status("payments");
        require(orders_status.active && orders_status.app == "orders" &&
                    orders_status.version == "orders-v1" && payments_status.active &&
                    payments_status.app == "payments" && payments_status.version == "payments-v2",
                "managed Admin backend routed App status to wrong options");

        workerlet::host::OperationStatus retire_status;
        const workerlet::host::DeployOutcome retired = backend.retire("orders", &retire_status);
        require(retired.ok && retire_status.operation_id == retired.operation_id &&
                    committed_application == "orders",
                "managed Admin backend did not invoke real retire");
        const std::string retired_state = state.read_active("orders");
        require(retired_state.find("\"state\":\"retired\"") != std::string::npos &&
                    retired_state.find("orders-v1") != std::string::npos,
                "real coordinator did not persist the retire tombstone");

        workerlet::host::OperationStatus unknown_status;
        const workerlet::host::DeployOutcome unknown =
            backend.deploy("unknown", "v1", &unknown_status);
        require(!unknown.ok, "managed Admin backend accepted an unconfigured App");
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_managed_status_dispatch_round_trip") {
        StateFixture state;
        workerlet::host::ManagedHostOptions orders;
        orders.application = "orders";
        orders.state_root = state.root;
        std::vector<workerlet::host::ManagedHostOptions*> applications = {
            &orders,
        };
        workerlet::host::ManagedAdminBackend managed(applications);
        workerlet::host::AsyncAdminBackendOptions async_options;
        async_options.max_pending_operations = 2;
        workerlet::host::AsyncAdminBackend backend(&managed, async_options);

        workerlet::host::AdminApiOptions api_options;
        workerlet::host::AdminPeerCredentials peer;
#if defined(_WIN32)
        require(
            workerlet::test_fs::query_current_user_sid(&api_options.authorization.allowed_user_sid),
            "cannot query current Windows user SID");
        peer.user_sid = api_options.authorization.allowed_user_sid;
#else
        api_options.authorization.allowed_uid = static_cast<std::uint64_t>(geteuid());
        peer.uid = static_cast<std::uint64_t>(geteuid());
        peer.gid = static_cast<std::uint64_t>(getegid());
#endif
        workerlet::host::AdminRequest request;
        request.method = "GET";
        request.target = "/v1/apps/orders";
        request.header_bytes = 64;
        const workerlet::host::AdminResponse response =
            workerlet::host::handle_admin_request(api_options, peer, request, &backend);
        require(response.status == 200 && response.content_type == "application/json",
                "real managed App status did not cross Admin dispatch");
        require(response.body.find("\"app\":\"orders\"") != std::string::npos &&
                    response.body.find("orders-v1") != std::string::npos,
                "Admin dispatch lost or changed real managed App status");
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_async_rejects_submission_after_stop") {
        BlockingAdminBackend inner;
        std::atomic<bool> stop{true};
        workerlet::host::AsyncAdminBackendOptions options;
        options.max_pending_operations = 2;
        options.external_stop = &stop;
        workerlet::host::AsyncAdminBackend backend(&inner, options);
        workerlet::host::OperationStatus submitted;
        const workerlet::host::DeployOutcome outcome = backend.deploy("orders", "v1", &submitted);
        require(!outcome.ok && inner.calls() == 0 &&
                    submitted.state == workerlet::host::OperationState::kFailed,
                "Admin accepted a new operation after shutdown began");
        std::cout << "PASS" << std::endl;
        return 0;
    }

    fail("unknown managed Admin backend test mode: " + mode);
}
