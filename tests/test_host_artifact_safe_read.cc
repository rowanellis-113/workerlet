// Frozen RED: host_artifact_safe_read (M1D).
//
// Covers the deployment-input safe-read boundary:
//   - a legal source-only version reads fully with identity;
//   - a legal trusted-bytecode version (all three files) reads fully;
//   - symlink, FIFO, device, socket, directory and hostile paths reject;
//   - over-limit files reject;
//   - an in-place replacement / mid-read truncation fails as an identity
//     change;
//   - a partial bytecode triple (bundle.qjsb without the attestation or
//     signature) rejects all-or-none;
//   - error messages never contain file content.

#include "host/artifact_safe_read.h"
#include "host/managed_fs.h"

#include <fcntl.h>
#if defined(_WIN32)
#include "common/win32_compat.h"
#else
#include <sys/socket.h>
#endif
#if !defined(_WIN32)
#include <sys/stat.h>
#endif
#include <sys/types.h>
#if !defined(_WIN32)
#include <sys/un.h>
#endif
#if !defined(_WIN32)
#include <unistd.h>
#endif

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

void fail(const std::string& message) {
    std::cerr << "FAIL: " << message << std::endl;
    std::exit(1);
}

void require(bool condition, const std::string& message) {
    if (!condition) {
        fail(message);
    }
}

void write_file_in(const std::string& root, const std::string& rel_path,
                   const std::string& content) {
    const std::string full = root + "/" + rel_path;
    const int fd = open(full.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        fail("cannot create fixture file: " + rel_path);
    }
    const bool ok = content.empty() || write(fd, content.data(), content.size()) ==
                                           static_cast<ssize_t>(content.size());
    close(fd);
    require(ok, "cannot write fixture file");
}

struct Fixture {
    std::string root;
    workerlet::host::ManagedDir root_dir;

    Fixture() = default;
    Fixture(Fixture&&) noexcept = default;
    Fixture& operator=(Fixture&&) noexcept = default;
    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;

    ~Fixture() {
        root_dir.reset();
        if (!root.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(root, ec);
        }
    }
};

Fixture make_fixture(const char* app, const char* version) {
    Fixture fixture;
    fixture.root = "/tmp/workerlet-safe-read-XXXXXX";
    char* dir = mkdtemp(&fixture.root[0]);
    require(dir != nullptr, "cannot create fixture root");
    fixture.root = dir;
    require(chmod(fixture.root.c_str(), 0700) == 0, "cannot chmod fixture root");
    const std::string app_dir = fixture.root + "/" + app;
    require(mkdir(app_dir.c_str(), 0700) == 0, "cannot create app dir");
    const std::string version_dir = app_dir + "/" + version;
    require(mkdir(version_dir.c_str(), 0700) == 0, "cannot create version dir");
    std::string open_err;
    require(
        workerlet::host::ManagedDir::open_verified_root(fixture.root, &fixture.root_dir, &open_err),
        "cannot open verified fixture root: " + open_err);
    return fixture;
}

void require_error_code(workerlet::host::SafeReadErrorCode code,
                        workerlet::host::SafeReadErrorCode expected, const char* label) {
    if (code != expected) {
        fail(std::string(label) + ": unexpected error code");
    }
}

} // namespace

int main() {
    using workerlet::host::SafeReadErrorCode;
    using workerlet::host::safe_read_regular_file_dir;
    using workerlet::host::safe_read_version_artifacts_dir;

    // 1. Legal source-only version.
    {
        Fixture fixture = make_fixture("orders", "v1");
        const std::string vdir = "orders/v1";
        write_file_in(fixture.root, vdir + "/workerlet.json", "{\"app\":\"orders\"}");
        write_file_in(fixture.root, vdir + "/bundle.mjs",
                      "export default { fetch: () => new Response('ok') };");
        const workerlet::host::SafeReadResult result = safe_read_version_artifacts_dir(
            fixture.root_dir, "orders", "v1", workerlet::host::kMaxVersionArtifactTotalBytes);
        require(result.code == SafeReadErrorCode::kNone,
                "legal source version rejected: " + result.message);
        require(!result.artifacts.has_bytecode, "source-only version reported bytecode");
        require(result.artifacts.workerlet_json.identity.inode != 0 &&
                    result.artifacts.bundle.identity.size > 0,
                "identity not populated for legal files");
        require(result.artifacts.bundle.bytes.size() > 0, "bundle bytes empty");
    }

    // 2. Legal trusted-bytecode version (all three files).
    {
        Fixture fixture = make_fixture("orders", "v2");
        const std::string vdir = "orders/v2";
        write_file_in(fixture.root, vdir + "/workerlet.json", "{}");
        write_file_in(fixture.root, vdir + "/bundle.mjs", "x");
        write_file_in(fixture.root, vdir + "/bundle.qjsb", "bc");
        write_file_in(fixture.root, vdir + "/bytecode.json", "{}");
        write_file_in(fixture.root, vdir + "/bytecode.sig", "sig");
        const workerlet::host::SafeReadResult result = safe_read_version_artifacts_dir(
            fixture.root_dir, "orders", "v2", workerlet::host::kMaxVersionArtifactTotalBytes);
        require(result.code == SafeReadErrorCode::kNone,
                "legal trusted version rejected: " + result.message);
        require(result.artifacts.has_bytecode, "trusted version did not report bytecode");
        require(result.artifacts.bytecode.bytes.size() == 2 &&
                    result.artifacts.signature.bytes.size() == 3,
                "bytecode triple content wrong");
    }

    // 3. Symlink in the tree rejects.
    {
        Fixture fixture = make_fixture("orders", "v3");
        const std::string vdir = "orders/v3";
        write_file_in(fixture.root, vdir + "/workerlet.json", "{}");
        write_file_in(fixture.root, vdir + "/bundle.mjs", "x");
        require(symlink("bundle.mjs", (fixture.root + "/" + vdir + "/bundle.qjsb").c_str()) == 0,
                "cannot create symlink fixture");
        write_file_in(fixture.root, vdir + "/bytecode.json", "{}");
        write_file_in(fixture.root, vdir + "/bytecode.sig", "s");
        const workerlet::host::SafeReadResult result = safe_read_version_artifacts_dir(
            fixture.root_dir, "orders", "v3", workerlet::host::kMaxVersionArtifactTotalBytes);
        require_error_code(result.code, SafeReadErrorCode::kNotRegularFile, "symlink artifact");
    }

    // 4. FIFO rejects without blocking (O_NONBLOCK).
    {
        Fixture fixture = make_fixture("orders", "v4");
        const std::string vdir = "orders/v4";
        write_file_in(fixture.root, vdir + "/workerlet.json", "{}");
        require(mkfifo((fixture.root + "/" + vdir + "/bundle.mjs").c_str(), 0600) == 0,
                "cannot create FIFO fixture");
        const workerlet::host::SafeReadResult result = safe_read_version_artifacts_dir(
            fixture.root_dir, "orders", "v4", workerlet::host::kMaxVersionArtifactTotalBytes);
        require_error_code(result.code, SafeReadErrorCode::kNotRegularFile, "FIFO artifact");
    }

    // 5. Socket rejects.
    {
        Fixture fixture = make_fixture("orders", "v5");
        const std::string vdir = "orders/v5";
        write_file_in(fixture.root, vdir + "/workerlet.json", "{}");
        const std::string socket_path = fixture.root + "/" + vdir + "/bundle.mjs";
        const int socket_fd = socket(AF_UNIX, SOCK_STREAM, 0);
        require(socket_fd >= 0, "cannot create socket");
        struct sockaddr_un address = {};
        address.sun_family = AF_UNIX;
        std::strncpy(address.sun_path, socket_path.c_str(), sizeof(address.sun_path) - 1);
        require(bind(socket_fd, reinterpret_cast<struct sockaddr*>(&address), sizeof(address)) == 0,
                "cannot bind socket fixture");
        close(socket_fd);
        const workerlet::host::SafeReadResult result = safe_read_version_artifacts_dir(
            fixture.root_dir, "orders", "v5", workerlet::host::kMaxVersionArtifactTotalBytes);
        require_error_code(result.code, SafeReadErrorCode::kNotRegularFile, "socket artifact");
    }

    // 6. Directory rejects.
    {
        Fixture fixture = make_fixture("orders", "v6");
        const std::string vdir = "orders/v6";
        write_file_in(fixture.root, vdir + "/workerlet.json", "{}");
        require(mkdir((fixture.root + "/" + vdir + "/bundle.mjs").c_str(), 0700) == 0,
                "cannot create directory fixture");
        const workerlet::host::SafeReadResult result = safe_read_version_artifacts_dir(
            fixture.root_dir, "orders", "v6", workerlet::host::kMaxVersionArtifactTotalBytes);
        require_error_code(result.code, SafeReadErrorCode::kNotRegularFile, "directory artifact");
    }

    // 7. Over-limit file rejects.
    {
        Fixture fixture = make_fixture("orders", "v7");
        const std::string vdir = "orders/v7";
        write_file_in(fixture.root, vdir + "/workerlet.json", "{}");
        const std::string huge(1024U * 1024U, 'a');
        write_file_in(fixture.root, vdir + "/bundle.mjs", huge);
        const workerlet::host::SafeReadResult result =
            safe_read_version_artifacts_dir(fixture.root_dir, "orders", "v7",
                                            1024U); // tiny total limit
        require_error_code(result.code, SafeReadErrorCode::kOverLimit, "over-limit artifact");
    }

    // 8. Hostile paths reject.
    {
        Fixture fixture = make_fixture("orders", "v8");
        const std::string vdir = "orders/v8";
        write_file_in(fixture.root, vdir + "/workerlet.json", "{}");
        write_file_in(fixture.root, vdir + "/bundle.mjs", "x");
        for (const char* bad : {"orders/v8/../v8/workerlet.json", "/orders/v8/workerlet.json",
                                "orders//v8/workerlet.json", "orders/v8/./workerlet.json"}) {
            const workerlet::host::SafeReadResult result = safe_read_regular_file_dir(
                fixture.root_dir, bad, workerlet::host::kMaxArtifactFileBytes);
            require_error_code(result.code, SafeReadErrorCode::kInvalidPath, "hostile path");
        }
    }

    // 9. Partial bytecode triple rejects (all-or-none).
    {
        Fixture fixture = make_fixture("orders", "v9");
        const std::string vdir = "orders/v9";
        write_file_in(fixture.root, vdir + "/workerlet.json", "{}");
        write_file_in(fixture.root, vdir + "/bundle.mjs", "x");
        write_file_in(fixture.root, vdir + "/bundle.qjsb", "bc");
        // bytecode.json and bytecode.sig absent.
        const workerlet::host::SafeReadResult result = safe_read_version_artifacts_dir(
            fixture.root_dir, "orders", "v9", workerlet::host::kMaxVersionArtifactTotalBytes);
        require_error_code(result.code, SafeReadErrorCode::kMissingFile, "partial bytecode triple");
    }

    // 9b. Partial bytecode sets: any one or two files reject all-or-none.
    {
        struct PartialCase {
            bool qjsb;
            bool json;
            bool sig;
        };
        const PartialCase cases[] = {
            {true, false, false}, {false, true, false}, {false, false, true},
            {true, true, false},  {true, false, true},  {false, true, true},
        };
        int index = 0;
        for (const PartialCase& partial : cases) {
            const std::string ver = "v9p" + std::to_string(index);
            Fixture fixture = make_fixture("orders", ver.c_str());
            const std::string vdir = "orders/" + ver;
            write_file_in(fixture.root, vdir + "/workerlet.json", "{}");
            write_file_in(fixture.root, vdir + "/bundle.mjs", "x");
            if (partial.qjsb) {
                write_file_in(fixture.root, vdir + "/bundle.qjsb", "bc");
            }
            if (partial.json) {
                write_file_in(fixture.root, vdir + "/bytecode.json", "{}");
            }
            if (partial.sig) {
                write_file_in(fixture.root, vdir + "/bytecode.sig", "sig");
            }
            const workerlet::host::SafeReadResult result = safe_read_version_artifacts_dir(
                fixture.root_dir, "orders", ver, workerlet::host::kMaxVersionArtifactTotalBytes);
            require_error_code(result.code, SafeReadErrorCode::kMissingFile,
                               "partial bytecode set");
            index += 1;
        }
    }

    // 9c. Formal App/Version ID grammar: separators and traversal never
    // become nested paths.
    {
        Fixture fixture = make_fixture("orders", "v9g");
        const std::string vdir = "orders/v9g";
        write_file_in(fixture.root, vdir + "/workerlet.json", "{}");
        write_file_in(fixture.root, vdir + "/bundle.mjs", "x");
        for (const char* bad_app : {"foo/bar", "../orders", "", "a..b", ".hidden"}) {
            const workerlet::host::SafeReadResult result = safe_read_version_artifacts_dir(
                fixture.root_dir, bad_app, "v9g", workerlet::host::kMaxVersionArtifactTotalBytes);
            require_error_code(result.code, SafeReadErrorCode::kInvalidPath, "invalid app id");
        }
        for (const char* bad_version : {"v/1", "..", "", "v..1"}) {
            const workerlet::host::SafeReadResult result =
                safe_read_version_artifacts_dir(fixture.root_dir, "orders", bad_version,
                                                workerlet::host::kMaxVersionArtifactTotalBytes);
            require_error_code(result.code, SafeReadErrorCode::kInvalidPath, "invalid version id");
        }
    }

    // 10. In-place replacement / mid-read truncation: a large file
    // truncated by a concurrent thread while the reader is reading must
    // fail as an identity change.
    {
        Fixture fixture = make_fixture("orders", "v10");
        const std::string vdir = "orders/v10";
        const std::size_t big = 16U * 1024U * 1024U - 4096U;
        const std::string big_fill(big, 'b');
        write_file_in(fixture.root, vdir + "/workerlet.json", "{}");
        write_file_in(fixture.root, vdir + "/bundle.mjs", big_fill);
        const std::string path = fixture.root + "/" + vdir + "/bundle.mjs";
        constexpr int kTruncatorCount = 6;
        std::atomic<int> truncators_ready{0};
        std::atomic<bool> reader_done{false};
        std::atomic<bool> start{false};
        std::atomic<bool> restored{false};
        std::vector<std::thread> truncators;
        for (int t = 0; t < kTruncatorCount; ++t) {
            truncators.emplace_back([&, t]() {
                truncators_ready.fetch_add(1, std::memory_order_relaxed);
                while (!start.load()) {
                    std::this_thread::yield();
                }
                const auto toggle = [&]() {
                    return truncate(path.c_str(), static_cast<off_t>(big)) == 0 &&
                           truncate(path.c_str(), static_cast<off_t>(big + 4096)) == 0;
                };
                if (!toggle()) {
                    std::exit(2);
                }
                if (t == 0) {
                    restored.store(true);
                }
                for (int i = 0; i < 100000 && !reader_done.load(); ++i) {
                    if (!toggle()) {
                        std::exit(2);
                    }
                }
            });
        }
        while (truncators_ready.load(std::memory_order_relaxed) < kTruncatorCount) {
            std::this_thread::yield();
        }
        start.store(true);
        while (!restored.load()) {
            std::this_thread::yield();
        }
        const workerlet::host::SafeReadResult result = safe_read_version_artifacts_dir(
            fixture.root_dir, "orders", "v10", workerlet::host::kMaxVersionArtifactTotalBytes);
        reader_done.store(true);
        for (std::thread& truncator : truncators) {
            truncator.join();
        }
        require(result.code == SafeReadErrorCode::kIdentityChanged,
                "mid-read truncation was not detected (code " +
                    std::to_string(static_cast<int>(result.code)) + ")");
    }

    // 11. Error messages never contain file content.
    {
        Fixture fixture = make_fixture("orders", "v11");
        const std::string vdir = "orders/v11";
        const std::string secret_content = "super-secret-canary-4711";
        write_file_in(fixture.root, vdir + "/workerlet.json",
                      "{\"canary\":\"" + secret_content + "\"}");
        require(mkfifo((fixture.root + "/" + vdir + "/bundle.mjs").c_str(), 0600) == 0,
                "cannot create FIFO fixture");
        const workerlet::host::SafeReadResult result = safe_read_version_artifacts_dir(
            fixture.root_dir, "orders", "v11", workerlet::host::kMaxVersionArtifactTotalBytes);
        require(result.message.find(secret_content) == std::string::npos,
                "error message leaked file content");
    }

    std::cout << "PASS" << std::endl;
    return 0;
}
