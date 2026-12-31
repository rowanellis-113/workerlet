// Frozen RED: host_secret_file_provider (M1D).
//
// Covers the secret file provider boundary across Linux, macOS, and Windows:
//   - a legal secret reads with the frozen file-v1 revision and its value;
//   - NUL bytes, invalid UTF-8, over-limit size, missing file, duplicate
//     request entries and hostile key ids reject;
//   - an extra file on disk (not requested) is never read or leaked;
//   - FIFO (POSIX), directory junction / AF_UNIX socket / weak DACL /
//     case-alias / NTFS ADS (Windows) reject without leaking;
//   - a high-entropy canary never appears in any error string or in a
//     serialization of the outcomes (values excluded).

#include "host_win32_test_fs.h"

#include "host/managed_fs.h"
#include "host/secret_file_provider.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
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

void write_secret_fixture(const std::string& root, const char* name, const std::string& content) {
    require(workerlet::test_fs::write_file_owner_only(root + "/" + name, content),
            std::string("cannot write fixture file: ") + name);
}

std::string serialize_outcomes(const std::vector<workerlet::host::SecretFileOutcome>& outcomes) {
    // Serialization of everything except values: errors and revisions only.
    std::string out;
    for (const workerlet::host::SecretFileOutcome& outcome : outcomes) {
        out += "error=" + outcome.error + ";revision=" + outcome.revision + "|";
    }
    return out;
}

} // namespace

int main() {
#if defined(_WIN32)
    require(workerlet::win32::ensure_winsock(), "cannot initialize Winsock");
    workerlet::win32::set_binary_file_defaults();
#endif

    using workerlet::host::read_secret_files;
    using workerlet::host::SecretFileOutcome;

    const std::string root = workerlet::test_fs::create_secure_temp_dir("wl-sec");
    require(!root.empty(), "cannot create secret fixture root");
    struct Cleanup {
        std::string dir;
        workerlet::host::ManagedDir secret_dir;
        ~Cleanup() {
            secret_dir.reset();
            workerlet::test_fs::remove_tree_best_effort(dir);
        }
    } cleanup{root, {}};

    std::string open_err;
    require(workerlet::host::ManagedDir::open_verified_root(root, &cleanup.secret_dir, &open_err),
            "cannot open secret fixture root: " + open_err);
    workerlet::host::ManagedDir& secret_dir = cleanup.secret_dir;

    const std::string canary = "canary-9f3a71c2-55b0-4d7e-9a1e-8f2c6d1b4a5e";

    // 1. Legal secret: value + frozen revision.
    {
        write_secret_fixture(root, "api-token", "sk-live-" + canary);
        const std::vector<SecretFileOutcome> outcomes =
            read_secret_files(secret_dir, {"api-token"});
        require(outcomes.size() == 1, "missing outcome");
        require(outcomes[0].error.empty(), "legal secret rejected: " + outcomes[0].error);
        require(outcomes[0].value.size() == std::strlen("sk-live-") + canary.size(),
                "legal secret value wrong");
        // Frozen revision: file-v1:<dev>:<inode>:<size>:<ctime-sec>:<ctime-nsec>
        require(outcomes[0].revision.rfind("file-v1:", 0) == 0, "revision prefix wrong");
        std::size_t colon_count = 0;
        for (const char c : outcomes[0].revision) {
            if (c == ':') {
                colon_count += 1;
            }
        }
        require(colon_count == 5, "revision field count wrong");
        require(outcomes[0].revision.find(canary) == std::string::npos,
                "revision leaked the value");
    }

    // 2. NUL byte rejects.
    {
        write_secret_fixture(root, "nul-secret", std::string("bad\0value", 9));
        const std::vector<SecretFileOutcome> outcomes =
            read_secret_files(secret_dir, {"nul-secret"});
        require(outcomes.size() == 1 && !outcomes[0].error.empty(), "NUL secret accepted");
        require(outcomes[0].value.empty(), "NUL secret value leaked");
    }

    // 3. Invalid UTF-8 rejects.
    {
        write_secret_fixture(root, "bad-utf8", std::string("\xc3\x28", 2)); // truncated sequence
        const std::vector<SecretFileOutcome> outcomes = read_secret_files(secret_dir, {"bad-utf8"});
        require(outcomes.size() == 1 && !outcomes[0].error.empty(),
                "invalid UTF-8 secret accepted");
    }

    // 4. Over-limit rejects (kMaxSecretFileBytes = 16 KiB + 1).
    {
        const std::string big(16U * 1024U + 2U, 'x');
        write_secret_fixture(root, "big-secret", big);
        const std::vector<SecretFileOutcome> outcomes =
            read_secret_files(secret_dir, {"big-secret"});
        require(outcomes.size() == 1 && !outcomes[0].error.empty(), "over-limit secret accepted");
    }

    // 5. Missing file rejects.
    {
        const std::vector<SecretFileOutcome> outcomes =
            read_secret_files(secret_dir, {"no-such-secret"});
        require(outcomes.size() == 1 && !outcomes[0].error.empty(), "missing secret accepted");
    }

    // 6. Duplicate request entries reject.
    {
        write_secret_fixture(root, "dup-secret", "value");
        const std::vector<SecretFileOutcome> outcomes =
            read_secret_files(secret_dir, {"dup-secret", "dup-secret"});
        require(outcomes.size() == 2, "duplicate outcome count wrong");
        require(outcomes[0].error.empty() && !outcomes[1].error.empty(),
                "duplicate request entry accepted");
    }

    // 7. Hostile key ids reject (never a path).
    {
        for (const char* bad : {"../escape", "a/b", "/abs", ".", "..", ""}) {
            const std::vector<SecretFileOutcome> outcomes = read_secret_files(secret_dir, {bad});
            require(outcomes.size() == 1 && !outcomes[0].error.empty(),
                    std::string("hostile key id accepted: ") + bad);
        }
    }

    // 8. Special filesystem entries reject without blocking.
#if !defined(_WIN32)
    {
        require(mkfifoat(secret_dir.posix_fd(), "fifo-secret", 0600) == 0,
                "cannot create FIFO fixture");
        const std::vector<SecretFileOutcome> outcomes =
            read_secret_files(secret_dir, {"fifo-secret"});
        require(outcomes.size() == 1 && !outcomes[0].error.empty(), "FIFO secret accepted");
    }
#else
    {
        const std::string junc_target = root + "/junc-target";
        require(workerlet::test_fs::mkdir_owner_only(junc_target), "cannot create junction target");
        require(
            workerlet::test_fs::create_win32_directory_junction(root + "/junc-secret", junc_target),
            "cannot create secret junction fixture");
        const std::vector<SecretFileOutcome> junc_out =
            read_secret_files(secret_dir, {"junc-secret"});
        require(junc_out.size() == 1 && !junc_out[0].error.empty(), "junction secret accepted");

        require(workerlet::test_fs::create_win32_af_unix_socket_file(root + "/sock-secret"),
                "cannot create AF_UNIX secret fixture");
        const std::vector<SecretFileOutcome> sock_out =
            read_secret_files(secret_dir, {"sock-secret"});
        require(sock_out.size() == 1 && !sock_out[0].error.empty(), "AF_UNIX secret accepted");

        const std::vector<SecretFileOutcome> ads_out =
            read_secret_files(secret_dir, {"api-token:hidden"});
        require(ads_out.size() == 1 && !ads_out[0].error.empty(), "NTFS ADS secret accepted");

        write_secret_fixture(root, "weak-dacl-secret", "secret-val");
        require(workerlet::test_fs::grant_win32_well_known_sid_on_path(
                    root + "/weak-dacl-secret", WinAuthenticatedUserSid, FILE_GENERIC_READ),
                "cannot weaken secret file DACL");
        const std::vector<SecretFileOutcome> dacl_out =
            read_secret_files(secret_dir, {"weak-dacl-secret"});
        require(dacl_out.size() == 1 && !dacl_out[0].error.empty(),
                "weak-read-DACL secret accepted");

        const std::vector<SecretFileOutcome> case_out =
            read_secret_files(secret_dir, {"API-TOKEN"});
        require(case_out.size() == 1 && !case_out[0].error.empty(),
                "case-alias secret accepted on Windows");
    }
#endif

    // 4b. Exactly 16 KiB accepts; 16 KiB + 1 rejects.
    {
        const std::string at_limit(16U * 1024U, 'v');
        write_secret_fixture(root, "limit-secret", at_limit);
        const std::vector<SecretFileOutcome> at_limit_outcomes =
            read_secret_files(secret_dir, {"limit-secret"});
        require(at_limit_outcomes.size() == 1 && at_limit_outcomes[0].error.empty(),
                "16 KiB secret rejected");
        const std::string over(16U * 1024U + 1U, 'v');
        write_secret_fixture(root, "over-secret", over);
        const std::vector<SecretFileOutcome> over_outcomes =
            read_secret_files(secret_dir, {"over-secret"});
        require(over_outcomes.size() == 1 && !over_outcomes[0].error.empty(),
                "16 KiB + 1 secret accepted");
    }

    // 7b. Key id grammar matrix: whitespace, colon, non-ASCII and ".."
    // all reject.
    {
        for (const char* bad : {"has space", "has:colon", "caf\xc3\xa9", "a..b", "..", "a/b"}) {
            const std::vector<SecretFileOutcome> outcomes = read_secret_files(secret_dir, {bad});
            require(outcomes.size() == 1 && !outcomes[0].error.empty(),
                    std::string("grammar-invalid key id accepted: ") + bad);
        }
    }

    // 7c. Read-failure regression: deterministic single outcome per requested key.
    {
        const std::string big(16U * 1024U - 1U, 'r');
        write_secret_fixture(root, "race-secret", big);
        const std::vector<SecretFileOutcome> outcomes =
            read_secret_files(secret_dir, {"race-secret"});
        require(outcomes.size() == 1, "read failure produced a wrong outcome count");
    }

    // 9. Extra file on disk is never read or leaked.
    {
        const std::string unrequested_name = "unrequested-" + canary;
        write_secret_fixture(root, unrequested_name.c_str(), "not-requested");
        const std::vector<SecretFileOutcome> outcomes =
            read_secret_files(secret_dir, {"api-token"});
        require(outcomes.size() == 1, "extra file changed the outcome set");
        require(serialize_outcomes(outcomes).find(canary) == std::string::npos,
                "unrequested file name leaked into outcomes");
    }

    // 10. Zero-leak: every error string and the full serialization must be
    // free of the canary value.
    {
        const std::vector<SecretFileOutcome> outcomes = read_secret_files(
            secret_dir, {"api-token", "no-such-secret", "big-secret", "bad-utf8", "nul-secret",
#if defined(_WIN32)
                         "sock-secret",
#else
                         "fifo-secret",
#endif
                         "../escape", "dup-secret", "dup-secret", "unrequested-" + canary});
        const std::string serialized = serialize_outcomes(outcomes);
        require(serialized.find(canary) == std::string::npos,
                "canary leaked into the serialized outcomes");
        for (const SecretFileOutcome& outcome : outcomes) {
            require(outcome.error.find(canary) == std::string::npos &&
                        outcome.revision.find(canary) == std::string::npos,
                    "canary leaked into an outcome field");
        }
    }

    std::cout << "PASS" << std::endl;
    return 0;
}
