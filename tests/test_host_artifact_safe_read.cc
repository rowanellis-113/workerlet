// Frozen RED: host_artifact_safe_read (M1D).
//
// Covers the deployment-input safe-read boundary across Linux, macOS, and Windows:
//   - a legal source-only version reads fully with identity;
//   - a legal trusted-bytecode version (all three files) reads fully;
//   - symlink / directory junction, FIFO (POSIX), socket, directory, and hostile
//     paths (including NTFS ADS `:stream`, backslash, DOS device names, embedded
//     NUL in workerlet.json entry) reject;
//   - over-limit files reject;
//   - an in-place replacement / mid-read truncation fails as an identity change;
//   - a partial bytecode triple (bundle.qjsb without the attestation or
//     signature) rejects all-or-none;
//   - weak non-owner write DACL and case-alias mismatch reject on Windows;
//   - error messages never contain file content.

#include "host_win32_test_fs.h"

#include "host/artifact_safe_read.h"
#include "host/managed_fs.h"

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

[[noreturn]] void fail(const std::string& message) {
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
    require(workerlet::test_fs::write_file_owner_only(full, content),
            "cannot write fixture file: " + rel_path);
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
        workerlet::test_fs::remove_tree_best_effort(root);
    }
};

Fixture make_fixture(const char* app, const char* version) {
    Fixture fixture;
    fixture.root = workerlet::test_fs::create_secure_temp_dir("wl-sr");
    require(!fixture.root.empty(), "cannot create fixture root");
    const std::string app_dir = fixture.root + "/" + app;
    require(workerlet::test_fs::mkdir_owner_only(app_dir), "cannot create app dir");
    const std::string version_dir = app_dir + "/" + version;
    require(workerlet::test_fs::mkdir_owner_only(version_dir), "cannot create version dir");
    std::string open_err;
    require(
        workerlet::host::ManagedDir::open_verified_root(fixture.root, &fixture.root_dir, &open_err),
        "cannot open verified fixture root: " + open_err);
    return fixture;
}

void require_error_code(workerlet::host::SafeReadErrorCode code,
                        workerlet::host::SafeReadErrorCode expected, const char* label) {
    if (code != expected) {
        fail(std::string(label) + ": unexpected error code " +
             std::to_string(static_cast<int>(code)) + " (expected " +
             std::to_string(static_cast<int>(expected)) + ")");
    }
}

} // namespace

int main() {
#if defined(_WIN32)
    require(workerlet::win32::ensure_winsock(), "cannot initialize Winsock");
    workerlet::win32::set_binary_file_defaults();
#endif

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

    // 3. Symlink (POSIX) / Directory Junction (Windows) in the tree rejects.
    {
        Fixture fixture = make_fixture("orders", "v3");
        const std::string vdir = "orders/v3";
        write_file_in(fixture.root, vdir + "/workerlet.json", "{}");
        write_file_in(fixture.root, vdir + "/bundle.mjs", "x");
#if defined(_WIN32)
        const std::string target_dir = fixture.root + "/junc-target";
        require(workerlet::test_fs::mkdir_owner_only(target_dir), "cannot create junction target");
        require(workerlet::test_fs::create_win32_directory_junction(
                    fixture.root + "/" + vdir + "/bundle.qjsb", target_dir),
                "cannot create directory junction fixture");
#else
        require(symlink("bundle.mjs", (fixture.root + "/" + vdir + "/bundle.qjsb").c_str()) == 0,
                "cannot create symlink fixture");
#endif
        write_file_in(fixture.root, vdir + "/bytecode.json", "{}");
        write_file_in(fixture.root, vdir + "/bytecode.sig", "s");
        const workerlet::host::SafeReadResult result = safe_read_version_artifacts_dir(
            fixture.root_dir, "orders", "v3", workerlet::host::kMaxVersionArtifactTotalBytes);
        require_error_code(result.code, SafeReadErrorCode::kNotRegularFile,
                           "symlink/junction artifact");
    }

#if !defined(_WIN32)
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
#endif

    // 5. Socket rejects (POSIX AF_UNIX and Windows IO_REPARSE_TAG_AF_UNIX).
    {
        Fixture fixture = make_fixture("orders", "v5");
        const std::string vdir = "orders/v5";
        write_file_in(fixture.root, vdir + "/workerlet.json", "{}");
        const std::string socket_path = fixture.root + "/" + vdir + "/bundle.mjs";
#if defined(_WIN32)
        require(workerlet::test_fs::create_win32_af_unix_socket_file(socket_path),
                "cannot bind Win32 AF_UNIX socket fixture");
#else
        const int socket_fd = socket(AF_UNIX, SOCK_STREAM, 0);
        require(socket_fd >= 0, "cannot create socket");
        struct sockaddr_un address = {};
        address.sun_family = AF_UNIX;
        std::strncpy(address.sun_path, socket_path.c_str(), sizeof(address.sun_path) - 1);
        require(bind(socket_fd, reinterpret_cast<struct sockaddr*>(&address), sizeof(address)) == 0,
                "cannot bind socket fixture");
        close(socket_fd);
#endif
        const workerlet::host::SafeReadResult result = safe_read_version_artifacts_dir(
            fixture.root_dir, "orders", "v5", workerlet::host::kMaxVersionArtifactTotalBytes);
        require_error_code(result.code, SafeReadErrorCode::kNotRegularFile, "socket artifact");
    }

    // 6. Directory rejects.
    {
        Fixture fixture = make_fixture("orders", "v6");
        const std::string vdir = "orders/v6";
        write_file_in(fixture.root, vdir + "/workerlet.json", "{}");
        require(workerlet::test_fs::mkdir_owner_only(fixture.root + "/" + vdir + "/bundle.mjs"),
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

    // 8. Hostile paths reject (traversal, ADS `:stream`, backslash, DOS device, NUL entry).
    {
        Fixture fixture = make_fixture("orders", "v8");
        const std::string vdir = "orders/v8";
        write_file_in(fixture.root, vdir + "/workerlet.json", "{}");
        write_file_in(fixture.root, vdir + "/bundle.mjs", "x");
        for (const char* bad : {"orders/v8/../v8/workerlet.json", "/orders/v8/workerlet.json",
                                "orders//v8/workerlet.json", "orders/v8/./workerlet.json",
                                "orders/v8/bundle.mjs:hidden", "orders\\v8\\bundle.mjs",
                                "orders/v8/CON", "orders/v8/bundle.mjs."}) {
            const workerlet::host::SafeReadResult result = safe_read_regular_file_dir(
                fixture.root_dir, bad, workerlet::host::kMaxArtifactFileBytes);
            require_error_code(result.code, SafeReadErrorCode::kInvalidPath, "hostile path");
        }
        // Embedded NUL inside workerlet.json "entry" must never be silently truncated.
        write_file_in(fixture.root, vdir + "/workerlet.json",
                      "{\"entry\":\"bundle.mjs\\u0000ignored\"}");
        const workerlet::host::SafeReadResult nul_entry = safe_read_version_artifacts_dir(
            fixture.root_dir, "orders", "v8", workerlet::host::kMaxVersionArtifactTotalBytes);
        require_error_code(nul_entry.code, SafeReadErrorCode::kInvalidPath, "embedded NUL entry");
    }

    // 9. Partial bytecode triple rejects (all-or-none).
    {
        Fixture fixture = make_fixture("orders", "v9");
        const std::string vdir = "orders/v9";
        write_file_in(fixture.root, vdir + "/workerlet.json", "{}");
        write_file_in(fixture.root, vdir + "/bundle.mjs", "x");
        write_file_in(fixture.root, vdir + "/bundle.qjsb", "bc");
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
#if defined(_WIN32)
        std::wstring wide_path;
        require(workerlet::win32::utf8_to_wide(path, &wide_path), "cannot widen path");
#endif
        constexpr int kTruncatorCount = 6;
        std::atomic<int> truncators_ready{0};
        std::atomic<bool> reader_done{false};
        std::atomic<bool> start{false};
        std::atomic<bool> restored{false};
        std::vector<std::thread> truncators;
        for (int t = 0; t < kTruncatorCount; ++t) {
            truncators.emplace_back([&, t]() {
#if defined(_WIN32)
                const HANDLE h =
                    CreateFileW(wide_path.c_str(), FILE_WRITE_DATA,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (h == INVALID_HANDLE_VALUE) {
                    std::exit(2);
                }
                const auto toggle = [&]() {
                    FILE_END_OF_FILE_INFO eof_small = {};
                    eof_small.EndOfFile.QuadPart = static_cast<LONGLONG>(big);
                    FILE_END_OF_FILE_INFO eof_large = {};
                    eof_large.EndOfFile.QuadPart = static_cast<LONGLONG>(big + 4096U);
                    return SetFileInformationByHandle(h, FileEndOfFileInfo, &eof_small,
                                                      sizeof(eof_small)) != 0 &&
                           SetFileInformationByHandle(h, FileEndOfFileInfo, &eof_large,
                                                      sizeof(eof_large)) != 0;
                };
#else
                const auto toggle = [&]() {
                    return truncate(path.c_str(), static_cast<off_t>(big)) == 0 &&
                           truncate(path.c_str(), static_cast<off_t>(big + 4096)) == 0;
                };
#endif
                truncators_ready.fetch_add(1, std::memory_order_relaxed);
                while (!start.load()) {
                    std::this_thread::yield();
                }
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
#if defined(_WIN32)
                CloseHandle(h);
#endif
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
#if defined(_WIN32)
        require(workerlet::test_fs::create_win32_af_unix_socket_file(fixture.root + "/" + vdir +
                                                                     "/bundle.mjs"),
                "cannot create socket fixture");
#else
        require(mkfifo((fixture.root + "/" + vdir + "/bundle.mjs").c_str(), 0600) == 0,
                "cannot create FIFO fixture");
#endif
        const workerlet::host::SafeReadResult result = safe_read_version_artifacts_dir(
            fixture.root_dir, "orders", "v11", workerlet::host::kMaxVersionArtifactTotalBytes);
        require_error_code(result.code, SafeReadErrorCode::kNotRegularFile, "canary rejection");
        require(result.message.find(secret_content) == std::string::npos,
                "error message leaked file content");
    }

#if defined(_WIN32)
    // 12. Windows-specific NTFS security: weak Authenticated Users write DACL,
    // case-alias mismatch, and ADS entry in workerlet.json.
    {
        Fixture fixture = make_fixture("orders", "v12");
        const std::string vdir = "orders/v12";
        write_file_in(fixture.root, vdir + "/workerlet.json", "{}");
        write_file_in(fixture.root, vdir + "/bundle.mjs", "export default {};");

        // Case-alias mismatch on case-insensitive NTFS must reject as kMissingFile.
        const workerlet::host::SafeReadResult wrong_case = safe_read_regular_file_dir(
            fixture.root_dir, vdir + "/BUNDLE.MJS", workerlet::host::kMaxArtifactFileBytes);
        require_error_code(wrong_case.code, SafeReadErrorCode::kMissingFile, "case-alias mismatch");

        // NTFS ADS via workerlet.json "entry" must reject as kInvalidPath.
        write_file_in(fixture.root, vdir + "/workerlet.json", "{\"entry\":\"bundle.mjs:hidden\"}");
        const workerlet::host::SafeReadResult ads_entry = safe_read_version_artifacts_dir(
            fixture.root_dir, "orders", "v12", workerlet::host::kMaxVersionArtifactTotalBytes);
        require_error_code(ads_entry.code, SafeReadErrorCode::kInvalidPath, "NTFS ADS entry");

        // Weak Authenticated Users write DACL must reject as kIoError.
        write_file_in(fixture.root, vdir + "/workerlet.json", "{}");
        require(workerlet::test_fs::grant_win32_well_known_sid_on_path(
                    fixture.root + "/" + vdir + "/bundle.mjs", WinAuthenticatedUserSid,
                    FILE_WRITE_DATA),
                "cannot weaken bundle DACL");
        const workerlet::host::SafeReadResult weak_dacl = safe_read_version_artifacts_dir(
            fixture.root_dir, "orders", "v12", workerlet::host::kMaxVersionArtifactTotalBytes);
        require_error_code(weak_dacl.code, SafeReadErrorCode::kIoError, "weak write DACL");
    }
#endif

    std::cout << "PASS" << std::endl;
    return 0;
}
