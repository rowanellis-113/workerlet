// Cross-platform filesystem, AF_UNIX, and process test helpers for Host C++
// suites (Linux, macOS, Windows).
//
// Windows header ordering rule: this header includes "common/win32_compat.h"
// BEFORE <afunix.h>, <aclapi.h>, <sddl.h>, <winioctl.h>, and <tlhelp32.h> so
// winsock2.h always precedes windows.h with WIN32_LEAN_AND_MEAN and NOMINMAX.

#ifndef WORKERLET_TESTS_HOST_WIN32_TEST_FS_H
#define WORKERLET_TESTS_HOST_WIN32_TEST_FS_H

#include "common/win32_compat.h"

#if defined(_WIN32)
#include <aclapi.h>
#include <afunix.h>
#include <sddl.h>
#include <tlhelp32.h>
#include <winioctl.h>
#ifndef IO_REPARSE_TAG_AF_UNIX
#define IO_REPARSE_TAG_AF_UNIX (0x80000023L)
#endif
#ifndef IO_REPARSE_TAG_MOUNT_POINT
#define IO_REPARSE_TAG_MOUNT_POINT (0xA0000003L)
#endif
#else
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#include <sys/proc.h>
#include <sys/sysctl.h>
#endif
#endif

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace workerlet::test_fs {

inline std::int64_t current_pid() {
#if defined(_WIN32)
    return static_cast<std::int64_t>(GetCurrentProcessId());
#else
    return static_cast<std::int64_t>(getpid());
#endif
}

inline int close_fd(int fd) {
#if defined(_WIN32)
    return _close(fd);
#else
    return close(fd);
#endif
}

inline bool is_fd_open(int fd) {
    if (fd < 0) {
        return false;
    }
#if defined(_WIN32)
    return _get_osfhandle(fd) != -1;
#else
    return fcntl(fd, F_GETFD) >= 0;
#endif
}

inline int shutdown_write_fd(int fd) {
#if defined(_WIN32)
    if (!workerlet::win32::ensure_winsock()) {
        errno = EIO;
        return -1;
    }
    const SOCKET sock = static_cast<SOCKET>(_get_osfhandle(fd));
    if (sock == INVALID_SOCKET) {
        errno = EBADF;
        return -1;
    }
    const int rc = shutdown(sock, SD_SEND);
    if (rc != 0) {
        workerlet::win32::map_winsock_errno();
    }
    return rc;
#else
    return shutdown(fd, SHUT_WR);
#endif
}

inline bool socket_fionread(int fd, int* available) {
    if (available == nullptr) {
        return false;
    }
#if defined(_WIN32)
    if (!workerlet::win32::ensure_winsock()) {
        return false;
    }
    const SOCKET sock = static_cast<SOCKET>(_get_osfhandle(fd));
    if (sock == INVALID_SOCKET) {
        return false;
    }
    u_long bytes = 0;
    if (ioctlsocket(sock, FIONREAD, &bytes) != 0) {
        return false;
    }
    *available = static_cast<int>(bytes);
    return true;
#else
    int bytes = 0;
    if (ioctl(fd, FIONREAD, &bytes) != 0) {
        return false;
    }
    *available = bytes;
    return true;
#endif
}

inline bool drain_socket_nonblocking(int fd) {
    char discarded[4096];
#if defined(_WIN32)
    if (!workerlet::win32::set_socket_nonblocking(fd)) {
        return false;
    }
    for (;;) {
        const ssize_t count = workerlet::win32::recv_fd(fd, discarded, sizeof(discarded), 0);
        if (count > 0 || (count < 0 && errno == EINTR)) {
            continue;
        }
        return count == 0 || errno == EAGAIN;
    }
#else
    for (;;) {
        const ssize_t count = recv(fd, discarded, sizeof(discarded), MSG_DONTWAIT);
        if (count > 0 || (count < 0 && errno == EINTR)) {
            continue;
        }
        return count == 0 || errno == EAGAIN || errno == EWOULDBLOCK;
    }
#endif
}

#if defined(_WIN32)

inline bool query_current_user_sid(std::string* out_sid) {
    if (out_sid == nullptr) {
        return false;
    }
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return false;
    }
    DWORD needed = 0;
    (void)GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
    if (needed == 0 || GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
        CloseHandle(token);
        return false;
    }
    std::vector<std::uint8_t> buf(needed);
    if (!GetTokenInformation(token, TokenUser, buf.data(), needed, &needed)) {
        CloseHandle(token);
        return false;
    }
    CloseHandle(token);
    const TOKEN_USER* tu = reinterpret_cast<const TOKEN_USER*>(buf.data());
    LPSTR sid_str = nullptr;
    if (tu->User.Sid == nullptr || !IsValidSid(tu->User.Sid) ||
        !ConvertSidToStringSidA(tu->User.Sid, &sid_str) || sid_str == nullptr) {
        if (sid_str != nullptr) {
            LocalFree(sid_str);
        }
        return false;
    }
    out_sid->assign(sid_str);
    LocalFree(sid_str);
    return true;
}

inline bool apply_win32_owner_only_dacl_on_path(const std::string& path) {
    std::wstring wide_path;
    std::string sid_str;
    std::wstring wide_sid;
    if (!workerlet::win32::utf8_to_wide(path, &wide_path) || !query_current_user_sid(&sid_str) ||
        !workerlet::win32::utf8_to_wide(sid_str, &wide_sid)) {
        return false;
    }
    const std::wstring sddl = L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;" + wide_sid + L")";
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd,
                                                              nullptr)) {
        return false;
    }
    BOOL dacl_present = FALSE;
    BOOL dacl_defaulted = FALSE;
    PACL dacl = nullptr;
    bool ok = false;
    if (GetSecurityDescriptorDacl(sd, &dacl_present, &dacl, &dacl_defaulted) && dacl_present &&
        dacl != nullptr) {
        const HANDLE h = CreateFileW(
            wide_path.c_str(), READ_CONTROL | WRITE_DAC,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            const DWORD rc = SetSecurityInfo(
                h, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                nullptr, nullptr, dacl, nullptr);
            CloseHandle(h);
            ok = (rc == ERROR_SUCCESS);
        }
    }
    LocalFree(sd);
    return ok;
}

inline bool grant_win32_well_known_sid_on_path(const std::string& path,
                                               WELL_KNOWN_SID_TYPE sid_type, DWORD access_mask) {
    std::wstring wide_path;
    if (!workerlet::win32::utf8_to_wide(path, &wide_path)) {
        return false;
    }
    BYTE sid_buf[SECURITY_MAX_SID_SIZE];
    DWORD sid_size = sizeof(sid_buf);
    if (!CreateWellKnownSid(sid_type, nullptr, sid_buf, &sid_size)) {
        return false;
    }
    PACL old_dacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (GetNamedSecurityInfoW(wide_path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr,
                              nullptr, &old_dacl, nullptr, &sd) != ERROR_SUCCESS) {
        return false;
    }
    const DWORD attrs = GetFileAttributesW(wide_path.c_str());
    const bool is_dir =
        (attrs != INVALID_FILE_ATTRIBUTES) && ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0);

    EXPLICIT_ACCESSW ea = {};
    ea.grfAccessPermissions = access_mask;
    ea.grfAccessMode = GRANT_ACCESS;
    ea.grfInheritance = is_dir ? SUB_CONTAINERS_AND_OBJECTS_INHERIT : NO_INHERITANCE;
    ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    ea.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
    ea.Trustee.ptstrName = reinterpret_cast<LPWSTR>(sid_buf);

    PACL new_dacl = nullptr;
    const DWORD set_err = SetEntriesInAclW(1, &ea, old_dacl, &new_dacl);
    LocalFree(sd);
    if (set_err != ERROR_SUCCESS || new_dacl == nullptr) {
        return false;
    }
    const DWORD apply_err =
        SetNamedSecurityInfoW(wide_path.data(), SE_FILE_OBJECT,
                              DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                              nullptr, nullptr, new_dacl, nullptr);
    LocalFree(new_dacl);
    return apply_err == ERROR_SUCCESS;
}

// Stamps a directory (and inherited children) with Everyone full access + Low
// Mandatory Integrity Label so a strict-sandboxed Low-IL worker gate helper
// (test-managed-worker-gate.exe) can execute from it and read/write its gate
// sidecar files without weakening any ManagedDir owner-only roots.
inline bool apply_win32_sandbox_accessible_acl(const std::string& path) {
    std::wstring wide_path;
    if (!workerlet::win32::utf8_to_wide(path, &wide_path)) {
        return false;
    }
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;WD)S:(ML;OICI;NW;;;LW)",
            SDDL_REVISION_1, &sd, nullptr)) {
        return false;
    }
    BOOL dacl_present = FALSE;
    BOOL dacl_defaulted = FALSE;
    PACL dacl = nullptr;
    BOOL sacl_present = FALSE;
    BOOL sacl_defaulted = FALSE;
    PACL sacl = nullptr;
    bool ok = false;
    if (GetSecurityDescriptorDacl(sd, &dacl_present, &dacl, &dacl_defaulted) && dacl_present &&
        dacl != nullptr && GetSecurityDescriptorSacl(sd, &sacl_present, &sacl, &sacl_defaulted) &&
        sacl_present && sacl != nullptr) {
        const DWORD rc =
            SetNamedSecurityInfoW(wide_path.data(), SE_FILE_OBJECT,
                                  DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION |
                                      LABEL_SECURITY_INFORMATION,
                                  nullptr, nullptr, dacl, sacl);
        ok = (rc == ERROR_SUCCESS);
    }
    LocalFree(sd);
    return ok;
}

// Unprivileged NTFS directory junction (IO_REPARSE_TAG_MOUNT_POINT). Does not
// require SeCreateSymbolicLinkPrivilege or Windows Developer Mode.
inline bool create_win32_directory_junction(const std::string& junction_path,
                                            const std::string& target_dir) {
    std::wstring wide_junction;
    std::wstring wide_target;
    if (!workerlet::win32::utf8_to_wide(junction_path, &wide_junction) ||
        !workerlet::win32::utf8_to_wide(target_dir, &wide_target)) {
        return false;
    }
    const DWORD full_needed = GetFullPathNameW(wide_target.c_str(), 0, nullptr, nullptr);
    if (full_needed == 0) {
        return false;
    }
    std::wstring full_target(full_needed, L'\0');
    const DWORD full_written =
        GetFullPathNameW(wide_target.c_str(), full_needed, full_target.data(), nullptr);
    if (full_written == 0 || full_written >= full_needed) {
        return false;
    }
    full_target.resize(full_written);
    if (full_target.rfind(L"\\\\?\\", 0) == 0) {
        full_target.erase(0, 4);
    }
    while (full_target.size() > 3 && full_target.back() == L'\\') {
        full_target.pop_back();
    }

    if (!CreateDirectoryW(wide_junction.c_str(), nullptr)) {
        return false;
    }
    const HANDLE handle =
        CreateFileW(wide_junction.c_str(), GENERIC_WRITE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        (void)RemoveDirectoryW(wide_junction.c_str());
        return false;
    }

    const std::wstring substitute = L"\\??\\" + full_target;
    const std::wstring& print_name = full_target;
    const std::size_t sub_bytes = substitute.size() * sizeof(wchar_t);
    const std::size_t print_bytes = print_name.size() * sizeof(wchar_t);
    const std::size_t path_bytes = sub_bytes + sizeof(wchar_t) + print_bytes + sizeof(wchar_t);

    struct MountPointHeader {
        DWORD ReparseTag;
        WORD ReparseDataLength;
        WORD Reserved;
        WORD SubstituteNameOffset;
        WORD SubstituteNameLength;
        WORD PrintNameOffset;
        WORD PrintNameLength;
    };
    static_assert(sizeof(MountPointHeader) == 16, "unexpected MountPointHeader size");

    std::vector<std::uint8_t> buffer(sizeof(MountPointHeader) + path_bytes, 0);
    auto* hdr = reinterpret_cast<MountPointHeader*>(buffer.data());
    hdr->ReparseTag = static_cast<DWORD>(IO_REPARSE_TAG_MOUNT_POINT);
    hdr->ReparseDataLength = static_cast<WORD>(8U + path_bytes);
    hdr->Reserved = 0;
    hdr->SubstituteNameOffset = 0;
    hdr->SubstituteNameLength = static_cast<WORD>(sub_bytes);
    hdr->PrintNameOffset = static_cast<WORD>(sub_bytes + sizeof(wchar_t));
    hdr->PrintNameLength = static_cast<WORD>(print_bytes);

    std::uint8_t* path_dst = buffer.data() + sizeof(MountPointHeader);
    std::memcpy(path_dst, substitute.data(), sub_bytes);
    std::memcpy(path_dst + hdr->PrintNameOffset, print_name.data(), print_bytes);

    DWORD bytes_returned = 0;
    const BOOL ok =
        DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, buffer.data(),
                        static_cast<DWORD>(buffer.size()), nullptr, 0, &bytes_returned, nullptr);
    CloseHandle(handle);
    if (!ok) {
        (void)RemoveDirectoryW(wide_junction.c_str());
        return false;
    }
    return true;
}

inline bool create_win32_af_unix_socket_file(const std::string& path) {
    if (!workerlet::win32::ensure_winsock()) {
        return false;
    }
    const SOCKET s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s == INVALID_SOCKET) {
        return false;
    }
    struct sockaddr_un addr = {};
    addr.sun_family = AF_UNIX;
    if (path.size() < sizeof(addr.sun_path)) {
        std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
        const bool bound =
            bind(s, reinterpret_cast<const struct sockaddr*>(&addr), sizeof(addr)) == 0;
        closesocket(s);
        return bound;
    }
    // Path exceeds Winsock sockaddr_un::sun_path (108 bytes). Bind under a
    // short same-volume temp path and atomically rename into place.
    static std::atomic<std::uint64_t> short_seq{0};
    std::error_code ec;
    const std::filesystem::path base = std::filesystem::temp_directory_path(ec);
    if (ec || base.empty()) {
        closesocket(s);
        return false;
    }
    const std::string tmp_sock =
        (base / ("wlu-" + std::to_string(current_pid()) + "-" +
                 std::to_string(short_seq.fetch_add(1, std::memory_order_relaxed)) + ".s"))
            .string();
    if (tmp_sock.size() >= sizeof(addr.sun_path)) {
        closesocket(s);
        return false;
    }
    std::memcpy(addr.sun_path, tmp_sock.c_str(), tmp_sock.size() + 1);
    const bool bound = bind(s, reinterpret_cast<const struct sockaddr*>(&addr), sizeof(addr)) == 0;
    closesocket(s);
    if (!bound) {
        return false;
    }
    std::wstring wide_src;
    std::wstring wide_dst;
    const bool moved =
        workerlet::win32::utf8_to_wide(tmp_sock, &wide_src) &&
        workerlet::win32::utf8_to_wide(path, &wide_dst) &&
        MoveFileExW(wide_src.c_str(), wide_dst.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
    if (!moved && !wide_src.empty()) {
        (void)DeleteFileW(wide_src.c_str());
    }
    return moved;
}

inline bool is_win32_af_unix_socket_path(const std::string& path) {
    std::wstring wide_path;
    if (!workerlet::win32::utf8_to_wide(path, &wide_path)) {
        return false;
    }
    const HANDLE h = CreateFileW(wide_path.c_str(), FILE_READ_ATTRIBUTES,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    FILE_ATTRIBUTE_TAG_INFO tag = {};
    const bool ok = GetFileInformationByHandleEx(h, FileAttributeTagInfo, &tag, sizeof(tag)) != 0 &&
                    (tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 &&
                    tag.ReparseTag == static_cast<DWORD>(IO_REPARSE_TAG_AF_UNIX);
    CloseHandle(h);
    return ok;
}

#endif // _WIN32

inline std::string create_secure_temp_dir(const char* prefix) {
    static std::atomic<std::uint64_t> counter{0};
    std::error_code ec;
    std::filesystem::path base = std::filesystem::temp_directory_path(ec);
    if (ec || base.empty()) {
        return {};
    }
    std::filesystem::path canonical_base = std::filesystem::canonical(base, ec);
    if (!ec && !canonical_base.empty()) {
        base = canonical_base;
    }
#if defined(__APPLE__)
    // Keep AF_UNIX socket paths well under macOS's 104-byte sun_path limit.
    if (base.string().size() > 32) {
        std::filesystem::path tmp_canonical = std::filesystem::canonical("/tmp", ec);
        if (!ec && !tmp_canonical.empty()) {
            base = tmp_canonical;
        }
    }
#endif
    const std::int64_t pid = current_pid();
    for (int attempt = 0; attempt < 128; ++attempt) {
        const std::uint64_t seq = counter.fetch_add(1, std::memory_order_relaxed);
        const std::string name =
            std::string(prefix) + "-" + std::to_string(pid) + "-" + std::to_string(seq);
        const std::filesystem::path candidate = base / name;
        ec.clear();
        if (!std::filesystem::create_directory(candidate, ec) || ec) {
            continue;
        }
#if defined(_WIN32)
        const std::string result = candidate.string();
        if (!apply_win32_owner_only_dacl_on_path(result)) {
            std::filesystem::remove(candidate, ec);
            return {};
        }
        return result;
#else
        const std::string result = candidate.string();
        if (chmod(result.c_str(), 0700) != 0) {
            std::filesystem::remove(candidate, ec);
            return {};
        }
        return result;
#endif
    }
    return {};
}

inline bool mkdir_owner_only(const std::string& path) {
    std::error_code ec;
    if (!std::filesystem::create_directory(std::filesystem::path(path), ec) || ec) {
        return false;
    }
#if defined(_WIN32)
    return apply_win32_owner_only_dacl_on_path(path);
#else
    return chmod(path.c_str(), 0700) == 0;
#endif
}

inline bool write_file_owner_only(const std::string& path, std::string_view content) {
#if defined(_WIN32)
    std::ofstream out(std::filesystem::path(path), std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }
    if (!content.empty()) {
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
    }
    out.flush();
    if (!out.good()) {
        return false;
    }
    out.close();
    return apply_win32_owner_only_dacl_on_path(path);
#else
    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        return false;
    }
    std::size_t offset = 0;
    while (offset < content.size()) {
        const ssize_t n = write(fd, content.data() + offset, content.size() - offset);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            close(fd);
            return false;
        }
        offset += static_cast<std::size_t>(n);
    }
    return close(fd) == 0;
#endif
}

inline std::string read_file_bytes(const std::string& path) {
    std::ifstream in(std::filesystem::path(path), std::ios::binary);
    if (!in.is_open()) {
        return {};
    }
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

inline bool path_exists_nofollow(const std::string& path) {
#if defined(_WIN32)
    std::wstring wide_path;
    if (!workerlet::win32::utf8_to_wide(path, &wide_path)) {
        return false;
    }
    return GetFileAttributesW(wide_path.c_str()) != INVALID_FILE_ATTRIBUTES;
#else
    struct stat st = {};
    return lstat(path.c_str(), &st) == 0;
#endif
}

inline bool is_regular_file_nofollow(const std::string& path) {
#if defined(_WIN32)
    std::wstring wide_path;
    if (!workerlet::win32::utf8_to_wide(path, &wide_path)) {
        return false;
    }
    const DWORD attrs = GetFileAttributesW(wide_path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES &&
           (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == 0;
#else
    struct stat st = {};
    return lstat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
#endif
}

inline bool is_socket_nofollow(const std::string& path) {
#if defined(_WIN32)
    return is_win32_af_unix_socket_path(path);
#else
    struct stat st = {};
    return lstat(path.c_str(), &st) == 0 && S_ISSOCK(st.st_mode);
#endif
}

inline void remove_tree_best_effort(const std::string& path) {
    if (path.empty()) {
        return;
    }
    std::error_code ec;
    std::filesystem::remove_all(std::filesystem::path(path), ec);
}

inline bool unlink_path(const std::string& path) {
#if defined(_WIN32)
    std::wstring wide_path;
    if (!workerlet::win32::utf8_to_wide(path, &wide_path)) {
        return false;
    }
    return DeleteFileW(wide_path.c_str()) != 0;
#else
    return unlink(path.c_str()) == 0;
#endif
}

inline bool set_file_sparse_and_size(const std::string& path, std::uint64_t size) {
#if defined(_WIN32)
    std::wstring wide_path;
    if (!workerlet::win32::utf8_to_wide(path, &wide_path)) {
        return false;
    }
    const HANDLE h = CreateFileW(wide_path.c_str(), GENERIC_WRITE,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD ignored = 0;
    (void)DeviceIoControl(h, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &ignored, nullptr);
    LARGE_INTEGER li = {};
    li.QuadPart = static_cast<LONGLONG>(size);
    const bool ok = SetFilePointerEx(h, li, nullptr, FILE_BEGIN) != 0 && SetEndOfFile(h) != 0;
    CloseHandle(h);
    return ok && apply_win32_owner_only_dacl_on_path(path);
#else
    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        return false;
    }
    const bool ok = ftruncate(fd, static_cast<off_t>(size)) == 0;
    const bool closed = close(fd) == 0;
    return ok && closed;
#endif
}

// Creates a connected AF_UNIX stream pair across Linux, macOS, and Windows.
// On Windows, this uses a real Winsock AF_UNIX listener/connect/accept pair
// (NOT a TCP loopback pair) so SIO_AF_UNIX_GETPEERPID works on both endpoints.
inline bool create_af_unix_connected_pair(int fds[2]) {
    if (fds == nullptr) {
        return false;
    }
    fds[0] = -1;
    fds[1] = -1;
#if defined(_WIN32)
    if (!workerlet::win32::ensure_winsock()) {
        return false;
    }
    const std::string dir = create_secure_temp_dir("wl-sp");
    if (dir.empty()) {
        return false;
    }
    const std::string sock_path = dir + "\\s.sock";
    struct sockaddr_un addr = {};
    addr.sun_family = AF_UNIX;
    if (sock_path.size() >= sizeof(addr.sun_path)) {
        remove_tree_best_effort(dir);
        return false;
    }
    std::memcpy(addr.sun_path, sock_path.c_str(), sock_path.size() + 1);

    const SOCKET listener = socket(AF_UNIX, SOCK_STREAM, 0);
    if (listener == INVALID_SOCKET) {
        remove_tree_best_effort(dir);
        return false;
    }
    SOCKET client = INVALID_SOCKET;
    SOCKET server = INVALID_SOCKET;
    const bool ok =
        bind(listener, reinterpret_cast<const struct sockaddr*>(&addr), sizeof(addr)) == 0 &&
        listen(listener, 1) == 0 && (client = socket(AF_UNIX, SOCK_STREAM, 0)) != INVALID_SOCKET &&
        connect(client, reinterpret_cast<const struct sockaddr*>(&addr), sizeof(addr)) == 0 &&
        (server = accept(listener, nullptr, nullptr)) != INVALID_SOCKET;
    closesocket(listener);
    (void)unlink_path(sock_path);
    remove_tree_best_effort(dir);
    if (!ok) {
        if (client != INVALID_SOCKET) {
            closesocket(client);
        }
        if (server != INVALID_SOCKET) {
            closesocket(server);
        }
        return false;
    }
    fds[0] = workerlet::win32::wrap_socket_osfhandle(server, false);
    if (fds[0] < 0) {
        closesocket(client);
        return false;
    }
    fds[1] = workerlet::win32::wrap_socket_osfhandle(client, false);
    if (fds[1] < 0) {
        _close(fds[0]);
        fds[0] = -1;
        return false;
    }
    return true;
#else
    return socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0;
#endif
}

inline int connect_af_unix_client(const std::string& path, unsigned recv_timeout_ms = 2000) {
#if defined(_WIN32)
    if (!workerlet::win32::ensure_winsock()) {
        return -1;
    }
    const SOCKET s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s == INVALID_SOCKET) {
        return -1;
    }
    struct sockaddr_un addr = {};
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof(addr.sun_path)) {
        closesocket(s);
        return -1;
    }
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    if (connect(s, reinterpret_cast<const struct sockaddr*>(&addr), sizeof(addr)) != 0) {
        closesocket(s);
        return -1;
    }
    const DWORD timeout_ms = static_cast<DWORD>(recv_timeout_ms);
    if (setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms),
                   sizeof(timeout_ms)) != 0) {
        closesocket(s);
        return -1;
    }
    return workerlet::win32::wrap_socket_osfhandle(s, false);
#else
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    struct sockaddr_un addr = {};
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof(addr.sun_path)) {
        close(fd);
        return -1;
    }
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    if (connect(fd, reinterpret_cast<const struct sockaddr*>(&addr), sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    struct timeval tv = {};
    tv.tv_sec = static_cast<time_t>(recv_timeout_ms / 1000U);
    tv.tv_usec = static_cast<suseconds_t>((recv_timeout_ms % 1000U) * 1000U);
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
#endif
}

// Receives from an AF_UNIX client socket while guarding against the Windows
// afunix.sys race where WSAPoll reports POLLHUP (peer closed with zero bytes
// remaining) yet a subsequent blocking recv() hangs until SO_RCVTIMEO.
inline ssize_t recv_af_unix_eof_aware(int fd, void* buffer, std::size_t size, int timeout_ms) {
#if defined(_WIN32)
    workerlet_pollfd pfd = {};
    pfd.fd = fd;
    pfd.events = POLLIN;
    const int ready = workerlet::win32::workerlet_poll(&pfd, 1, timeout_ms);
    if (ready == 0) {
        errno = EAGAIN;
        return -1;
    }
    if (ready < 0) {
        return -1;
    }
    if ((pfd.revents & POLLIN) == 0 && (pfd.revents & (POLLHUP | POLLERR)) != 0) {
        return 0;
    }
#else
    (void)timeout_ms;
#endif
    return workerlet::win32::recv_fd(fd, buffer, size, 0);
}

inline bool kill_process_hard(std::int64_t pid) {
    if (pid <= 0) {
        return false;
    }
#if defined(_WIN32)
    const HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid));
    if (h == nullptr) {
        return false;
    }
    const BOOL ok = TerminateProcess(h, 1);
    CloseHandle(h);
    return ok != 0;
#else
    return kill(static_cast<pid_t>(pid), SIGKILL) == 0;
#endif
}

inline bool is_process_alive(std::int64_t pid) {
    if (pid <= 0) {
        return false;
    }
#if defined(_WIN32)
    const HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE,
                                 static_cast<DWORD>(pid));
    if (h == nullptr) {
        return false;
    }
    DWORD exit_code = 0;
    const bool active = GetExitCodeProcess(h, &exit_code) != 0 && exit_code == STILL_ACTIVE &&
                        WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    CloseHandle(h);
    return active;
#else
    return kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM;
#endif
}

inline std::vector<std::int64_t> live_worker_children(std::int64_t parent_pid) {
    std::vector<std::int64_t> children;
    if (parent_pid <= 0) {
        return children;
    }
#if defined(_WIN32)
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return children;
    }
    PROCESSENTRY32W entry = {};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snap, &entry)) {
        do {
            if (static_cast<std::int64_t>(entry.th32ParentProcessID) == parent_pid &&
                entry.th32ProcessID != 0 &&
                is_process_alive(static_cast<std::int64_t>(entry.th32ProcessID))) {
                children.push_back(static_cast<std::int64_t>(entry.th32ProcessID));
            }
        } while (Process32NextW(snap, &entry));
    }
    CloseHandle(snap);
#elif defined(__APPLE__)
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0};
    std::size_t size = 0;
    if (sysctl(mib, 3, nullptr, &size, nullptr, 0) != 0 || size == 0) {
        return children;
    }
    std::vector<struct kinfo_proc> procs(size / sizeof(struct kinfo_proc) + 16U);
    size = procs.size() * sizeof(struct kinfo_proc);
    if (sysctl(mib, 3, procs.data(), &size, nullptr, 0) != 0) {
        return children;
    }
    const std::size_t count = size / sizeof(struct kinfo_proc);
    for (std::size_t i = 0; i < count; ++i) {
        const auto& p = procs[i];
        if (static_cast<std::int64_t>(p.kp_eproc.e_ppid) == parent_pid &&
            p.kp_proc.p_stat != SZOMB && p.kp_proc.p_pid > 0) {
            children.push_back(static_cast<std::int64_t>(p.kp_proc.p_pid));
        }
    }
#else
    DIR* dir = opendir("/proc");
    if (dir == nullptr) {
        return children;
    }
    while (struct dirent* entry = readdir(dir)) {
        char* end = nullptr;
        const long pid = std::strtol(entry->d_name, &end, 10);
        if (end == entry->d_name || *end != '\0' || pid <= 0) {
            continue;
        }
        std::ifstream stat_in("/proc/" + std::string(entry->d_name) + "/stat");
        std::string line;
        if (!std::getline(stat_in, line)) {
            continue;
        }
        const std::size_t close_paren = line.rfind(')');
        if (close_paren == std::string::npos || close_paren + 2 >= line.size()) {
            continue;
        }
        char state = '\0';
        long ppid = -1;
        if (std::sscanf(line.c_str() + close_paren + 2, "%c %ld", &state, &ppid) == 2 &&
            ppid == parent_pid && state != 'Z') {
            children.push_back(static_cast<std::int64_t>(pid));
        }
    }
    closedir(dir);
#endif
    return children;
}

inline std::string resolve_sibling_binary(const char* argv0, const char* base_name) {
    std::filesystem::path self_path;
#if defined(_WIN32)
    std::wstring wide_self;
    if (workerlet::win32::current_module_path_w(&wide_self)) {
        self_path = std::filesystem::path(wide_self);
    } else if (argv0 != nullptr) {
        self_path = std::filesystem::path(argv0);
    }
    const std::string file_name = std::string(base_name) + ".exe";
#elif defined(__APPLE__)
    uint32_t size = 0;
    (void)_NSGetExecutablePath(nullptr, &size);
    if (size > 0) {
        std::string buf(size, '\0');
        if (_NSGetExecutablePath(buf.data(), &size) == 0) {
            self_path = std::filesystem::path(buf.c_str());
        }
    }
    if (self_path.empty() && argv0 != nullptr) {
        self_path = std::filesystem::path(argv0);
    }
    const std::string file_name = std::string(base_name);
#else
    char buf[4096] = {};
    const ssize_t len = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (len > 0) {
        self_path = std::filesystem::path(std::string(buf, static_cast<std::size_t>(len)));
    } else if (argv0 != nullptr) {
        self_path = std::filesystem::path(argv0);
    }
    const std::string file_name = std::string(base_name);
#endif
    return (self_path.parent_path() / file_name).string();
}

inline std::string create_sandbox_accessible_gate_dir(const char* prefix) {
    const std::string dir = create_secure_temp_dir(prefix);
    if (dir.empty()) {
        return {};
    }
#if defined(_WIN32)
    if (!apply_win32_sandbox_accessible_acl(dir)) {
        remove_tree_best_effort(dir);
        return {};
    }
#endif
    return dir;
}

inline std::string install_gate_worker(const char* self_argv0, const std::string& gate_dir,
                                       const std::string& name, const std::string& cfg_text) {
    const std::string src = resolve_sibling_binary(self_argv0, "test-managed-worker-gate");
    std::error_code ec;
    if (!std::filesystem::exists(std::filesystem::path(src), ec)) {
        return {};
    }
#if defined(_WIN32)
    const std::string dst = gate_dir + "\\" + name + ".exe";
#else
    const std::string dst = gate_dir + "/" + name;
#endif
    if (!std::filesystem::copy_file(std::filesystem::path(src), std::filesystem::path(dst),
                                    std::filesystem::copy_options::overwrite_existing, ec) ||
        ec) {
        return {};
    }
    {
        std::ofstream cfg_out(std::filesystem::path(dst + ".cfg"),
                              std::ios::binary | std::ios::trunc);
        if (!cfg_out.is_open()) {
            return {};
        }
        cfg_out.write(cfg_text.data(), static_cast<std::streamsize>(cfg_text.size()));
        cfg_out.flush();
        if (!cfg_out.good()) {
            return {};
        }
    }
#if defined(_WIN32)
    if (!apply_win32_sandbox_accessible_acl(gate_dir) || !apply_win32_sandbox_accessible_acl(dst) ||
        !apply_win32_sandbox_accessible_acl(dst + ".cfg")) {
        return {};
    }
#else
    if (chmod(dst.c_str(), 0700) != 0) {
        return {};
    }
#endif
    return dst;
}

} // namespace workerlet::test_fs

#endif // WORKERLET_TESTS_HOST_WIN32_TEST_FS_H
