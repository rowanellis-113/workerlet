// WP-05 PR-08 §9.5: TrustedKeyStore verification-contract tests. Every
// negative here is deterministic: the store must fail closed (empty store,
// stable error without path or key material) on any deviation from the
// contract — relative path, missing file, wrong size, symlink, non-regular
// file, group/world-writable, duplicate id, oversized id, oversized set.

#include "host/trusted_key_store.h"

#include "host/managed_fs.h"

#include <fcntl.h>
#if defined(_WIN32)
#include "common/win32_compat.h"
#include <aclapi.h>
#include <winioctl.h>
#ifndef SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE
#define SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE 0x2
#endif
#else
#include <sys/stat.h>
#endif
#if !defined(_WIN32)
#include <unistd.h>
#endif

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <type_traits>
#include <vector>

namespace {

using workerlet::host::kMaxTrustedKeyIdBytes;
using workerlet::host::kMaxTrustedKeys;
using workerlet::host::TrustedBytecodeKey;
using workerlet::host::TrustedKeyDescriptor;
using workerlet::host::TrustedKeyStore;

[[noreturn]] void fail(const std::string& message) {
    std::cerr << "test-host-trusted-key-store: " << message << std::endl;
    std::exit(1);
}

void require(bool condition, const std::string& message) {
    if (!condition) {
        fail(message);
    }
}

// 32 raw bytes, deliberately distinguishable per index for content checks.
const std::vector<std::uint8_t> kKeyBytes = [] {
    std::vector<std::uint8_t> bytes(32);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        bytes[i] = static_cast<std::uint8_t>(0x10 + i);
    }
    return bytes;
}();

struct Fixture {
#if defined(_WIN32)
    std::string dir =
        (std::filesystem::temp_directory_path() / "workerlet-key-store-XXXXXX").string();
#else
    std::string dir = "/tmp/workerlet-key-store-XXXXXX";
#endif

    Fixture() {
        require(mkdtemp(&dir[0]) != nullptr, "cannot create temp dir");
#if defined(_WIN32)
        // Strip inherited non-owner write ACEs from %TEMP% so positive-control
        // key files inherit an owner-only protected DACL.
        const std::wstring wdir = std::filesystem::path(dir).wstring();
        const HANDLE h = CreateFileW(
            wdir.c_str(), READ_CONTROL | WRITE_DAC,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        require(h != INVALID_HANDLE_VALUE, "cannot open temp key dir for DACL setup");
        std::string dacl_err;
        const bool ok = workerlet::host::apply_win32_protected_owner_only_dacl(h, &dacl_err);
        CloseHandle(h);
        require(ok, "cannot secure temp key dir DACL: " + dacl_err);
#endif
    }

    ~Fixture() {
#if defined(_WIN32)
        for (const std::wstring& junc : junctions) {
            (void)RemoveDirectoryW(junc.c_str());
        }
#endif
        for (const std::string& entry : entries) {
            unlink((dir + "/" + entry).c_str());
        }
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    std::vector<std::string> entries;
#if defined(_WIN32)
    std::vector<std::wstring> junctions;
#endif

    std::string path(const std::string& name) const { return dir + "/" + name; }

    // Writes `name` in `dir` with the given bytes, mode and ownership.
    // chown to root when `root_owned` (a no-op when the test runs as root,
    // which makes root-ownership the default and cannot be falsified).
    // On Windows the mode/ownership parameters are meaningless (the store
    // skips the uid/mode gate there; NTFS ACLs are the boundary) and are
    // ignored.
    void write_key(const std::string& name, const void* bytes, std::size_t size, mode_t mode,
                   bool root_owned) {
        const int fd = open(path(name).c_str(), O_CREAT | O_EXCL | O_WRONLY, 0600);
        require(fd >= 0, "cannot create key file");
#if defined(_WIN32)
        require(write(fd, bytes, static_cast<unsigned int>(size)) == static_cast<ssize_t>(size),
                "cannot write key file");
        (void)mode;
        (void)root_owned;
#else
        require(write(fd, bytes, size) == static_cast<ssize_t>(size), "cannot write key file");
#endif
        require(close(fd) == 0, "cannot close key file");
#if !defined(_WIN32)
        require(chmod(path(name).c_str(), mode) == 0, "cannot chmod key file");
        if (root_owned) {
            // Best effort: the owner check accepts root OR the Host euid,
            // so chown failure (unprivileged) leaves euid ownership, which
            // is also acceptable. The group/world-writable bits are the
            // falsifiable part of the permission gate.
            const int chown_result = chown(path(name).c_str(), 0, 0);
            (void)chown_result;
        }
#endif
        entries.push_back(name);
    }

    void write_key(const std::string& name) {
        write_key(name, kKeyBytes.data(), kKeyBytes.size(), 0600, false);
    }
};

TrustedKeyDescriptor descriptor(const std::string& id, const std::string& file_path) {
    TrustedKeyDescriptor d;
    d.key_id = id;
    d.key_path = file_path;
    return d;
}

void require_ok(const std::vector<TrustedKeyDescriptor>& descriptors, const std::string& label) {
    std::string error;
    TrustedKeyStore store = TrustedKeyStore::load(descriptors, &error);
    require(store.size() == descriptors.size(), label + ": load failed: " + error);
    require(error.empty(), label + ": success with an error text");
}

void require_rejected(const std::vector<TrustedKeyDescriptor>& descriptors,
                      const std::string& label) {
    std::string error;
    TrustedKeyStore store = TrustedKeyStore::load(descriptors, &error);
    require(store.size() == 0, label + ": load accepted a bad descriptor");
    require(!error.empty(), label + ": no error text on rejection");
    require(error.find('/') == std::string::npos && error.find('\\') == std::string::npos,
            label + ": error leaks a path: '" + error + "'");
}

#if defined(_WIN32)
void create_win32_directory_junction(const std::filesystem::path& junction_path,
                                     const std::filesystem::path& target_dir) {
    const std::wstring junc_w = junction_path.wstring();
    require(CreateDirectoryW(junc_w.c_str(), nullptr) != FALSE,
            "cannot create junction mount directory");
    const std::wstring target_abs = std::filesystem::absolute(target_dir).wstring();
    const std::wstring subst = L"\\??\\" + target_abs;
    const std::wstring& print = target_abs;

    const WORD subst_bytes = static_cast<WORD>(subst.size() * sizeof(WCHAR));
    const WORD print_offset = static_cast<WORD>((subst.size() + 1) * sizeof(WCHAR));
    const WORD print_bytes = static_cast<WORD>(print.size() * sizeof(WCHAR));
    const WORD path_buf_bytes =
        static_cast<WORD>((subst.size() + 1 + print.size() + 1) * sizeof(WCHAR));
    const WORD reparse_data_len = static_cast<WORD>(8 + path_buf_bytes);

    std::vector<std::uint8_t> buf(8 + reparse_data_len, 0);
    const DWORD tag = IO_REPARSE_TAG_MOUNT_POINT;
    std::memcpy(buf.data(), &tag, sizeof(DWORD));
    std::memcpy(buf.data() + 4, &reparse_data_len, sizeof(WORD));
    const WORD subst_offset = 0;
    std::memcpy(buf.data() + 8, &subst_offset, sizeof(WORD));
    std::memcpy(buf.data() + 10, &subst_bytes, sizeof(WORD));
    std::memcpy(buf.data() + 12, &print_offset, sizeof(WORD));
    std::memcpy(buf.data() + 14, &print_bytes, sizeof(WORD));
    std::memcpy(buf.data() + 16, subst.c_str(), (subst.size() + 1) * sizeof(WCHAR));
    std::memcpy(buf.data() + 16 + print_offset, print.c_str(), (print.size() + 1) * sizeof(WCHAR));

    const HANDLE h =
        CreateFileW(junc_w.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    require(h != INVALID_HANDLE_VALUE,
            "cannot open junction directory for FSCTL_SET_REPARSE_POINT");
    DWORD returned = 0;
    const BOOL ok = DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, buf.data(),
                                    static_cast<DWORD>(buf.size()), nullptr, 0, &returned, nullptr);
    CloseHandle(h);
    require(ok != FALSE, "FSCTL_SET_REPARSE_POINT failed");
}

void grant_win32_well_known_sid_on_handle(HANDLE h, WELL_KNOWN_SID_TYPE sid_type,
                                          DWORD access_mask) {
    BYTE sid_buf[SECURITY_MAX_SID_SIZE] = {};
    DWORD sid_size = sizeof(sid_buf);
    require(CreateWellKnownSid(sid_type, nullptr, sid_buf, &sid_size) != FALSE,
            "CreateWellKnownSid failed");
    PACL old_dacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    require(GetSecurityInfo(h, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr,
                            &old_dacl, nullptr, &sd) == ERROR_SUCCESS,
            "GetSecurityInfo failed");
    EXPLICIT_ACCESSW ea = {};
    ea.grfAccessPermissions = access_mask;
    ea.grfAccessMode = GRANT_ACCESS;
    ea.grfInheritance = NO_INHERITANCE;
    BuildTrusteeWithSidW(&ea.Trustee, sid_buf);
    PACL new_dacl = nullptr;
    const DWORD acl_rc = SetEntriesInAclW(1, &ea, old_dacl, &new_dacl);
    if (acl_rc != ERROR_SUCCESS || new_dacl == nullptr) {
        if (sd != nullptr) {
            LocalFree(sd);
        }
        fail("SetEntriesInAclW failed");
    }
    const DWORD set_rc = SetSecurityInfo(
        h, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr,
        nullptr, new_dacl, nullptr);
    LocalFree(new_dacl);
    if (sd != nullptr) {
        LocalFree(sd);
    }
    require(set_rc == ERROR_SUCCESS, "SetSecurityInfo failed");
}

void grant_win32_well_known_sid_on_path(const std::string& file_path, WELL_KNOWN_SID_TYPE sid_type,
                                        DWORD access_mask) {
    const std::wstring wpath = std::filesystem::path(file_path).wstring();
    const HANDLE h = CreateFileW(wpath.c_str(), READ_CONTROL | WRITE_DAC,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    require(h != INVALID_HANDLE_VALUE, "cannot open key file for DACL grant");
    grant_win32_well_known_sid_on_handle(h, sid_type, access_mask);
    CloseHandle(h);
}

int open_win32_key_fd_for_hook(const std::string& file_path, DWORD desired_access) {
    const std::wstring wpath = std::filesystem::path(file_path).wstring();
    const HANDLE h = CreateFileW(wpath.c_str(), desired_access,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    require(h != INVALID_HANDLE_VALUE, "cannot open Win32 key handle for verification test");
    const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(h), _O_RDONLY | _O_BINARY);
    if (fd < 0) {
        CloseHandle(h);
        fail("_open_osfhandle failed");
    }
    return fd;
}
#endif

void test_valid_key_loads_and_owns_memory() {
    Fixture fixture;
    fixture.write_key("release.raw");
    require_ok({descriptor("release", fixture.path("release.raw"))}, "valid key");

    std::string error;
    TrustedKeyStore store = TrustedKeyStore::load(
        std::vector{descriptor("release", fixture.path("release.raw"))}, &error);
    require(store.size() == 1, "valid store size");
    require(store.keys().size() == 1, "valid keys() size");
    const TrustedBytecodeKey& key = store.keys()[0];
    require(key.key_id == "release", "key id view mismatch");
    require(key.public_key.size() == 32, "public key view size");
    require(std::memcmp(key.public_key.data(), kKeyBytes.data(), 32) == 0,
            "public key view content mismatch");
    // The views must point at the store's OWNED memory — mutate the
    // descriptor input after load and the store must be unaffected.
    TrustedKeyDescriptor d = descriptor("release", fixture.path("release.raw"));
    std::string shadow_error;
    TrustedKeyStore shadow = TrustedKeyStore::load(std::vector{d}, &shadow_error);
    d.key_path = "/etc/hostname"; // must not touch the loaded store
    require(shadow.keys()[0].key_id == "release", "key id view aliases the descriptor");
}

void test_relative_path_rejected() {
    Fixture fixture;
    fixture.write_key("release.raw");
    require_rejected({descriptor("release", "release.raw")}, "relative key path");
}

void test_missing_file_rejected() {
    Fixture fixture;
    require_rejected({descriptor("release", fixture.path("does-not-exist.raw"))},
                     "missing key file");
}

void test_wrong_size_rejected() {
    Fixture fixture;
    const std::vector<std::uint8_t> short_key(kKeyBytes.begin(), kKeyBytes.begin() + 31);
    const std::vector<std::uint8_t> long_key = [] {
        std::vector<std::uint8_t> bytes = kKeyBytes;
        bytes.push_back(0xff);
        return bytes;
    }();
    fixture.write_key("short.raw", short_key.data(), short_key.size(), 0600, false);
    fixture.write_key("long.raw", long_key.data(), long_key.size(), 0600, false);
    require_rejected({descriptor("short", fixture.path("short.raw"))}, "31-byte key");
    require_rejected({descriptor("long", fixture.path("long.raw"))}, "33-byte key");
}

void test_symlink_rejected() {
    Fixture fixture;
    fixture.write_key("real.raw");
#if defined(_WIN32)
    // 1. Unprivileged NTFS directory junction reparse point.
    const std::filesystem::path target_dir = std::filesystem::path(fixture.path("real-dir"));
    std::error_code ec;
    require(std::filesystem::create_directory(target_dir, ec) && !ec,
            "cannot create Win32 junction target dir");
    const std::filesystem::path junc_path = std::filesystem::path(fixture.path("junc.raw"));
    create_win32_directory_junction(junc_path, target_dir);
    fixture.junctions.push_back(junc_path.wstring());
    require_rejected({descriptor("junc", fixture.path("junc.raw"))},
                     "Win32 directory junction key");

    // 2. File symlink when permitted (Developer Mode or elevated CI runner).
    const std::wstring real_w = std::filesystem::path(fixture.path("real.raw")).wstring();
    const std::wstring link_w = std::filesystem::path(fixture.path("link.raw")).wstring();
    if (CreateSymbolicLinkW(link_w.c_str(), real_w.c_str(),
                            SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE) != 0 ||
        CreateSymbolicLinkW(link_w.c_str(), real_w.c_str(), 0) != 0) {
        fixture.entries.push_back("link.raw");
        require_rejected({descriptor("link", fixture.path("link.raw"))}, "Win32 file symlink key");
    }
#else
    require(symlink(fixture.path("real.raw").c_str(), fixture.path("link.raw").c_str()) == 0,
            "cannot create symlink");
    fixture.entries.push_back("link.raw");
    require_rejected({descriptor("link", fixture.path("link.raw"))}, "symlinked key");
#endif
}

void test_non_regular_file_rejected() {
    Fixture fixture;
#if defined(_WIN32)
    // 1. Directory path rejected.
    const std::filesystem::path dir_key = std::filesystem::path(fixture.path("dir.raw"));
    std::error_code ec;
    require(std::filesystem::create_directory(dir_key, ec) && !ec,
            "cannot create Win32 directory fixture");
    require_rejected({descriptor("dir", fixture.path("dir.raw"))}, "Win32 directory key");

    // 2. Anonymous pipe descriptor rejected as non-regular file.
    int pipe_fds[2] = {-1, -1};
    require(_pipe(pipe_fds, 4096, _O_BINARY) == 0, "cannot create Win32 _pipe");
    std::array<std::uint8_t, workerlet::host::kEd25519PublicKeyBytes> raw{};
    std::string error;
    const bool ok = TrustedKeyStore::load_verified_key_fd(pipe_fds[0], &raw, &error);
    _close(pipe_fds[0]);
    _close(pipe_fds[1]);
    require(!ok && error == "trusted key file is not a regular file",
            "Win32 pipe fd must be rejected as non-regular: '" + error + "'");
#else
    require(mkfifo(fixture.path("fifo.raw").c_str(), 0600) == 0, "cannot create fifo");
    fixture.entries.push_back("fifo.raw");
    require_rejected({descriptor("fifo", fixture.path("fifo.raw"))}, "fifo key");
#endif
}

void test_group_or_world_writable_rejected() {
    Fixture fixture;
#if defined(_WIN32)
    fixture.write_key("auth-users-writable.raw");
    grant_win32_well_known_sid_on_path(fixture.path("auth-users-writable.raw"),
                                       WinAuthenticatedUserSid,
                                       FILE_GENERIC_READ | FILE_GENERIC_WRITE);
    fixture.write_key("world-writable.raw");
    grant_win32_well_known_sid_on_path(fixture.path("world-writable.raw"), WinWorldSid,
                                       FILE_GENERIC_READ | FILE_GENERIC_WRITE);
    fixture.write_key("world-readable.raw");
    grant_win32_well_known_sid_on_path(fixture.path("world-readable.raw"), WinWorldSid,
                                       FILE_GENERIC_READ);

    require_rejected({descriptor("auw", fixture.path("auth-users-writable.raw"))},
                     "Authenticated Users writable key");
    require_rejected({descriptor("ww", fixture.path("world-writable.raw"))},
                     "Everyone writable key");
    // Read-only for Everyone (no write/modify/DAC bits) is allowed, matching POSIX 0644.
    require_ok({descriptor("wr", fixture.path("world-readable.raw"))}, "Everyone readable key");
#else
    fixture.write_key("group-writable.raw", kKeyBytes.data(), kKeyBytes.size(), 0620, false);
    fixture.write_key("world-writable.raw", kKeyBytes.data(), kKeyBytes.size(), 0602, false);
    fixture.write_key("world-readable.raw", kKeyBytes.data(), kKeyBytes.size(), 0644, false);
    require_rejected({descriptor("gw", fixture.path("group-writable.raw"))}, "group-writable key");
    require_rejected({descriptor("ww", fixture.path("world-writable.raw"))}, "world-writable key");
    // Read-only for other is fine: 0644 must LOAD (readable, not writable).
    require_ok({descriptor("wr", fixture.path("world-readable.raw"))}, "world-readable key");
#endif
}

void test_duplicate_id_rejected() {
    Fixture fixture;
    fixture.write_key("a.raw");
    fixture.write_key("b.raw");
    require_rejected(
        {descriptor("same", fixture.path("a.raw")), descriptor("same", fixture.path("b.raw"))},
        "duplicate key id");
}

void test_oversized_id_rejected() {
    Fixture fixture;
    fixture.write_key("release.raw");
    std::string long_id(kMaxTrustedKeyIdBytes + 1, 'x');
    require_rejected({descriptor(long_id, fixture.path("release.raw"))}, "oversized key id");
}

void test_oversized_set_rejected() {
    Fixture fixture;
    fixture.write_key("release.raw");
    std::vector<TrustedKeyDescriptor> descriptors;
    for (std::size_t i = 0; i < kMaxTrustedKeys + 1; ++i) {
        descriptors.push_back(descriptor("key-" + std::to_string(i), fixture.path("release.raw")));
    }
    require_rejected(descriptors, "oversized key set");
}

void test_maximum_set_loads() {
    Fixture fixture;
    fixture.write_key("release.raw");
    std::vector<TrustedKeyDescriptor> descriptors;
    for (std::size_t i = 0; i < kMaxTrustedKeys; ++i) {
        descriptors.push_back(descriptor("key-" + std::to_string(i), fixture.path("release.raw")));
    }
    require_ok(descriptors, "maximum key set");
}

void test_metadata_change_between_authorize_and_read_rejected() {
    Fixture fixture;
    fixture.write_key("mutable.raw", kKeyBytes.data(), kKeyBytes.size(), 0600, false);
#if defined(_WIN32)
    // 1. Stable authorized key loads cleanly via the single-snapshot path.
    {
        const int fd = open_win32_key_fd_for_hook(fixture.path("mutable.raw"), GENERIC_READ);
        std::array<std::uint8_t, workerlet::host::kEd25519PublicKeyBytes> raw{};
        std::string error;
        const bool ok = TrustedKeyStore::load_verified_key_fd(fd, &raw, &error);
        _close(fd);
        require(ok, "stable Win32 authorized key must load: " + error);
        require(std::memcmp(raw.data(), kKeyBytes.data(), kKeyBytes.size()) == 0,
                "stable Win32 key bytes mismatch");
    }

    // 2a. Mid-read DACL weakening immediately after initial DACL authorization
    //     (caught deterministically by post-read DACL re-validation even within
    //     the same NTFS ChangeTime clock quantum).
    {
        const int fd = open_win32_key_fd_for_hook(fixture.path("mutable.raw"),
                                                  GENERIC_READ | READ_CONTROL | WRITE_DAC);
        std::array<std::uint8_t, workerlet::host::kEd25519PublicKeyBytes> raw{};
        std::string error;
        const bool ok = TrustedKeyStore::load_verified_key_fd(fd, &raw, &error, [](int open_fd) {
            const HANDLE h = reinterpret_cast<HANDLE>(_get_osfhandle(open_fd));
            require(h != INVALID_HANDLE_VALUE, "hook osfhandle");
            grant_win32_well_known_sid_on_handle(h, WinWorldSid, FILE_GENERIC_WRITE);
        });
        _close(fd);
        require(!ok, "key whose Win32 DACL weakened after authorization must be rejected");
        require(error == "trusted key file changed during verification",
                "unexpected Win32 DACL race error: '" + error + "'");
    }

    // 2b. Same-second (+1 100ns) ChangeTime mutation between initial stat/authorize
    //     and read (without weakening DACL or altering bytes).
    fixture.write_key("mutable-ctime.raw", kKeyBytes.data(), kKeyBytes.size(), 0600, false);
    {
        const int fd = open_win32_key_fd_for_hook(fixture.path("mutable-ctime.raw"),
                                                  GENERIC_READ | FILE_WRITE_ATTRIBUTES);
        std::array<std::uint8_t, workerlet::host::kEd25519PublicKeyBytes> raw{};
        std::string error;
        const bool ok = TrustedKeyStore::load_verified_key_fd(fd, &raw, &error, [](int open_fd) {
            const HANDLE h = reinterpret_cast<HANDLE>(_get_osfhandle(open_fd));
            require(h != INVALID_HANDLE_VALUE, "ctime hook osfhandle");
            FILE_BASIC_INFO basic = {};
            require(GetFileInformationByHandleEx(h, FileBasicInfo, &basic, sizeof(basic)) != 0,
                    "query FileBasicInfo in hook");
            if ((basic.ChangeTime.QuadPart % 10000000LL) == 9999999LL) {
                basic.ChangeTime.QuadPart -= 1;
            } else {
                basic.ChangeTime.QuadPart += 1;
            }
            require(SetFileInformationByHandle(h, FileBasicInfo, &basic, sizeof(basic)) != 0,
                    "bump ChangeTime by 100ns in hook");
        });
        _close(fd);
        require(!ok, "key whose Win32 100ns ChangeTime changed must be rejected");
        require(error == "trusted key file changed during verification",
                "unexpected Win32 ChangeTime race error: '" + error + "'");
    }
#else
    // 1. Stable authorized key loads cleanly via the single-snapshot path.
    {
        const int fd = open(fixture.path("mutable.raw").c_str(),
                            O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        require(fd >= 0, "cannot open stable key fd");
        std::array<std::uint8_t, workerlet::host::kEd25519PublicKeyBytes> raw{};
        std::string error;
        const bool ok = TrustedKeyStore::load_verified_key_fd(fd, &raw, &error);
        close(fd);
        require(ok, "stable authorized key must load: " + error);
        require(std::memcmp(raw.data(), kKeyBytes.data(), kKeyBytes.size()) == 0,
                "stable key bytes mismatch");
    }

    // 2. Deterministic permission mutation immediately after authorization and
    //    before reading must be detected and rejected against the SAME initial
    //    fstat snapshot.
    {
        const int fd = open(fixture.path("mutable.raw").c_str(),
                            O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        require(fd >= 0, "cannot open mutable key fd");
        std::array<std::uint8_t, workerlet::host::kEd25519PublicKeyBytes> raw{};
        std::string error;
        const bool ok = TrustedKeyStore::load_verified_key_fd(
            fd, &raw, &error, [](int open_fd) { require(fchmod(open_fd, 0666) == 0, "fchmod"); });
        close(fd);
        require(!ok, "key whose mode changed after authorization must be rejected");
        require(error == "trusted key file changed during verification",
                "unexpected error on metadata change: '" + error + "'");
    }
#endif
}

static_assert(
    !std::is_copy_constructible_v<TrustedKeyStore>,
    "TrustedKeyStore must not be copy-constructible (keys_ holds views into ids_/raw_keys_)");
static_assert(
    !std::is_copy_assignable_v<TrustedKeyStore>,
    "TrustedKeyStore must not be copy-assignable (keys_ holds views into ids_/raw_keys_)");
static_assert(std::is_move_constructible_v<TrustedKeyStore>,
              "TrustedKeyStore must remain move-constructible");
static_assert(std::is_move_assignable_v<TrustedKeyStore>,
              "TrustedKeyStore must remain move-assignable");

void test_move_preserves_owned_key_views() {
    Fixture fixture;
    fixture.write_key("release.raw");
    std::string error;
    TrustedKeyStore moved;
    {
        TrustedKeyStore source = TrustedKeyStore::load(
            std::vector{descriptor("release-key-long-id-0123456789", fixture.path("release.raw"))},
            &error);
        require(source.size() == 1 && error.empty(), "initial load failed: " + error);
        TrustedKeyStore move_constructed(std::move(source));
        require(move_constructed.size() == 1, "move-constructed store lost key");
        moved = std::move(move_constructed);
    }
    require(moved.size() == 1, "move-assigned store lost key after source destruction");
    require(moved.keys()[0].key_id == "release-key-long-id-0123456789",
            "moved store key_id view corrupted");
    require(std::memcmp(moved.keys()[0].public_key.data(), kKeyBytes.data(), kKeyBytes.size()) == 0,
            "moved store public_key view corrupted");
}

void test_error_never_leaks_key_material() {
    Fixture fixture;
    fixture.write_key("release.raw");
    // A missing-file rejection must not name the id or the path.
    std::string error;
    TrustedKeyStore store = TrustedKeyStore::load(
        std::vector{descriptor("top-secret-id", fixture.path("absent.raw"))}, &error);
    require(store.size() == 0, "missing key loaded");
    require(error.find("top-secret-id") == std::string::npos,
            "error leaks the key id: '" + error + "'");
    require(error.find("absent.raw") == std::string::npos, "error leaks the path: '" + error + "'");
}

} // namespace

int main() {
    test_valid_key_loads_and_owns_memory();
    test_relative_path_rejected();
    test_missing_file_rejected();
    test_wrong_size_rejected();
    test_symlink_rejected();
    test_non_regular_file_rejected();
    test_group_or_world_writable_rejected();
    test_duplicate_id_rejected();
    test_oversized_id_rejected();
    test_oversized_set_rejected();
    test_maximum_set_loads();
    test_metadata_change_between_authorize_and_read_rejected();
    test_move_preserves_owned_key_views();
    test_error_never_leaks_key_material();
    std::cout << "test-host-trusted-key-store: all tests passed" << std::endl;
    return 0;
}
