/*
 * win32_compat.h — portability shims for the POSIX APIs workerlet's runtime
 * sources use on fd-based IPC, sockets and process primitives.
 *
 * Windows rules for this header:
 *   - winsock2.h must precede windows.h, so include this header FIRST in
 *     any translation unit that also includes windows.h (directly or via
 *     libuv/txiki headers). WIN32_LEAN_AND_MEAN and NOMINMAX keep the
 *     windows.h surface from leaking min/max macros into std:: code.
 *   - CRT descriptors on Windows are NOT Winsock sockets: winsock calls
 *     (send/recv/accept/shutdown/ioctlsocket) take the raw SOCKET handle.
 *     The *_fd helpers below convert CRT fd <-> SOCKET, so callers must
 *     use them instead of calling winsock directly with an int fd.
 *   - This header is PRIVATE to src/ and tools/. It must never leak into
 *     include/workerlet (the public ABI stays platform-neutral).
 *
 * On POSIX the helpers degrade to their standard equivalents, so shared
 * call sites can use them unconditionally when the header is included on
 * every platform (host sources do this; the runtime core includes it only
 * under _WIN32 to keep the Linux build surface unchanged).
 */
#ifndef WORKERLET_SRC_WIN32_COMPAT_H
#define WORKERLET_SRC_WIN32_COMPAT_H

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
/* Pin the Windows API target to Windows 10 (0x0A00): strict sandbox
 * mitigations (SetProcessMitigationPolicy / ProcessChildProcessPolicy /
 * ProcessDynamicCodePolicy / ProcessSystemCallDisablePolicy) require
 * Win10 headers, matching workerlet's supported Windows 10/11 target. */
#define _WIN32_WINNT 0x0A00
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <windows.h>
#include <shellapi.h>

#if defined(_MSC_VER)
#pragma comment(lib, "shell32.lib")
#endif

#ifndef WSA_FLAG_NO_HANDLE_INHERIT
#define WSA_FLAG_NO_HANDLE_INHERIT 0x80
#endif

#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <sys/stat.h>

#include <climits>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

typedef SSIZE_T ssize_t;
#ifndef socklen_t
typedef int socklen_t;
#endif
#ifndef pid_t
typedef DWORD pid_t;
#endif
#ifndef mode_t
typedef unsigned int mode_t;
#endif
#ifndef uid_t
typedef unsigned int uid_t;
#endif
#ifndef gid_t
typedef unsigned int gid_t;
#endif
/* off_t: provided by MSVC sys/types.h (pulled in by io.h). */

#define STDIN_FILENO 0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2

// MSVC errno.h has no ELOOP (its symlink-detection value is EDEADLOCK);
// the safe-read path uses ELOOP as its reparse-point rejection marker.
#ifndef ELOOP
#define ELOOP EDEADLOCK
#endif

// waitpid-status accessors: Windows has no signal deaths, so the status
// value IS the exit code (see graceful_worker_exit.h, which stores the
// GetExitCodeProcess result there).
#ifndef WIFSIGNALED
#define WIFSIGNALED(status) 0
#endif
#ifndef WTERMSIG
#define WTERMSIG(status) 0
#endif
#ifndef WIFEXITED
#define WIFEXITED(status) 1
#endif
#ifndef WEXITSTATUS
#define WEXITSTATUS(status) (status)
#endif

// rmdir lives in the CRT as _rmdir only.
#ifndef rmdir
#define rmdir _rmdir
#endif

// mkdtemp for test scaffolding: replaces the XXXXXX suffix with unique
// characters and creates the directory (the POSIX contract).
inline char* mkdtemp(char* path_template) {
    const errno_t err = _mktemp_s(path_template, std::strlen(path_template) + 1);
    if (err != 0) {
        errno = err;
        return nullptr;
    }
    if (_mkdir(path_template) != 0) {
        return nullptr;
    }
    return path_template;
}

// access() constants: MSVC io.h defines only F_OK.
#ifndef F_OK
#define F_OK 0
#endif
#ifndef R_OK
#define R_OK 4
#endif
#ifndef W_OK
#define W_OK 2
#endif
#ifndef X_OK
#define X_OK 1
#endif

namespace workerlet {
namespace win32 {

// Refcounted WSAStartup; safe to call from every thread and process that
// touches Winsock sockets or CRT wrappers over sockets.
inline bool ensure_winsock() {
    static const bool initialized = []() -> bool {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    return initialized;
}

// CRT opens default to text mode on Windows; binary mode makes open()/
// fopen() byte-transparent so IPC frames and artifacts are never subject
// to CRLF translation.
inline void set_binary_file_defaults() { _set_fmode(_O_BINARY); }

inline int getpid() { return static_cast<int>(_getpid()); }

inline int setenv(const char* name, const char* value, int overwrite) {
    if (!overwrite && std::getenv(name) != nullptr) {
        return 0;
    }
    return _putenv_s(name, value) == 0 ? 0 : -1;
}

// _putenv with a bare NAME (no '=') removes the variable — the CRT's
// documented removal form.
inline int unsetenv(const char* name) { return _putenv(name) == 0 ? 0 : -1; }

// usleep: millisecond-resolution sleep (test scaffolding; the ceiling
// round matches POSIX "sleep at least this long").
inline int usleep(unsigned long usec) {
    Sleep((usec + 999u) / 1000u);
    return 0;
}

// gettimeofday via the precision file-time clock (struct timeval comes
// from winsock2.h above). The timezone argument is ignored.
inline int gettimeofday(struct timeval* tv, void* /*timezone*/) {
    if (tv == NULL) {
        errno = EINVAL;
        return -1;
    }
    FILETIME file_time;
    GetSystemTimeAsFileTime(&file_time);
    ULARGE_INTEGER value;
    value.LowPart = file_time.dwLowDateTime;
    value.HighPart = file_time.dwHighDateTime;
    const unsigned long long unix_epoch_offset = 116444736000000000ull;
    const unsigned long long usecs = (value.QuadPart - unix_epoch_offset) / 10ull;
    tv->tv_sec = static_cast<long>(usecs / 1000000ull);
    tv->tv_usec = static_cast<long>(usecs % 1000000ull);
    return 0;
}

// Process-identity checks are uid-based on POSIX; Windows has no uid
// namespace for AF_UNIX peers and relies on the socket directory's NTFS
// ACLs instead (see docs/guides/build-on-windows.md).
inline unsigned long long geteuid() { return 0ull; }

// Strict UTF-8 <-> UTF-16 conversions rejecting ill-formed sequences.
inline bool utf8_to_wide(const char* data, size_t len, std::wstring* out) {
    if (out == NULL || (len > 0 && data == NULL) || len > static_cast<size_t>(INT_MAX)) {
        return false;
    }
    if (len == 0) {
        out->clear();
        return true;
    }
    const int needed =
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data, static_cast<int>(len), NULL, 0);
    if (needed <= 0) {
        return false;
    }
    std::wstring wide(static_cast<size_t>(needed), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data, static_cast<int>(len), &wide[0],
                            needed) != needed) {
        return false;
    }
    out->swap(wide);
    return true;
}

inline bool utf8_to_wide(const std::string& s, std::wstring* out) {
    return utf8_to_wide(s.data(), s.size(), out);
}

inline bool wide_to_utf8(const wchar_t* data, size_t len, std::string* out) {
    if (out == NULL || (len > 0 && data == NULL) || len > static_cast<size_t>(INT_MAX)) {
        return false;
    }
    if (len == 0) {
        out->clear();
        return true;
    }
    const int needed = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, data,
                                           static_cast<int>(len), NULL, 0, NULL, NULL);
    if (needed <= 0) {
        return false;
    }
    std::string utf8(static_cast<size_t>(needed), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, data, static_cast<int>(len), &utf8[0],
                            needed, NULL, NULL) != needed) {
        return false;
    }
    out->swap(utf8);
    return true;
}

inline bool wide_to_utf8(const std::wstring& w, std::string* out) {
    return wide_to_utf8(w.data(), w.size(), out);
}

// CommandLineToArgvW-exact wide argument escaping.
inline void append_windows_quoted_arg_w(std::wstring* dst, const wchar_t* arg, size_t len) {
    dst->push_back(L'"');
    size_t backslashes = 0;
    for (size_t i = 0; i < len; ++i) {
        const wchar_t c = arg[i];
        if (c == L'\\') {
            ++backslashes;
            continue;
        }
        if (c == L'"') {
            dst->append(backslashes * 2U + 1U, L'\\');
            dst->push_back(L'"');
            backslashes = 0;
        } else {
            if (backslashes > 0) {
                dst->append(backslashes, L'\\');
                backslashes = 0;
            }
            dst->push_back(c);
        }
    }
    if (backslashes > 0) {
        dst->append(backslashes * 2U, L'\\');
    }
    dst->push_back(L'"');
}

inline void append_windows_quoted_arg_w(std::wstring* dst, const std::wstring& arg) {
    append_windows_quoted_arg_w(dst, arg.data(), arg.size());
}

inline void append_windows_quoted_arg_w(std::wstring* dst, const wchar_t* arg) {
    append_windows_quoted_arg_w(dst, arg, std::wcslen(arg));
}

// Dynamic long-path-safe current executable path (up to 65536 wchar_t).
inline bool current_module_path_w(std::wstring* out) {
    if (out == NULL) {
        return false;
    }
    for (size_t cap = 512U; cap <= 65536U; cap *= 2U) {
        std::vector<wchar_t> buf(cap, L'\0');
        SetLastError(ERROR_SUCCESS);
        const DWORD len = GetModuleFileNameW(NULL, &buf[0], static_cast<DWORD>(buf.size()));
        if (len == 0) {
            return false;
        }
        if (len < buf.size()) {
            out->assign(&buf[0], static_cast<size_t>(len));
            return true;
        }
    }
    return false;
}

// Builds a double-NUL-terminated wide environment block L"SystemRoot=<dir>\0\0".
inline bool build_system_root_env_block_w(std::vector<wchar_t>* out) {
    if (out == NULL) {
        return false;
    }
    const UINT needed = GetWindowsDirectoryW(NULL, 0);
    if (needed == 0) {
        return false;
    }
    std::vector<wchar_t> dir(static_cast<size_t>(needed) + 1U, L'\0');
    const UINT len = GetWindowsDirectoryW(&dir[0], static_cast<UINT>(dir.size()));
    if (len == 0 || len >= dir.size()) {
        return false;
    }
    static const wchar_t kPrefix[] = L"SystemRoot=";
    const size_t prefix_len = (sizeof(kPrefix) / sizeof(kPrefix[0])) - 1U;
    out->clear();
    out->reserve(prefix_len + static_cast<size_t>(len) + 2U);
    out->insert(out->end(), kPrefix, kPrefix + prefix_len);
    out->insert(out->end(), &dir[0], &dir[0] + len);
    out->push_back(L'\0');
    out->push_back(L'\0');
    return true;
}

// Parses GetCommandLineW() into UTF-8 storage and a NULL-terminated argv array.
inline bool parse_wide_command_line_utf8(std::vector<std::string>* storage,
                                         std::vector<char*>* argv_out) {
    if (storage == NULL || argv_out == NULL) {
        return false;
    }
    const LPWSTR cmd_line = GetCommandLineW();
    if (cmd_line == NULL) {
        return false;
    }
    int wargc = 0;
    LPWSTR* wargv = CommandLineToArgvW(cmd_line, &wargc);
    if (wargv == NULL || wargc <= 0) {
        if (wargv != NULL) {
            LocalFree(wargv);
        }
        return false;
    }
    std::vector<std::string> converted(static_cast<size_t>(wargc));
    for (int i = 0; i < wargc; ++i) {
        if (wargv[i] == NULL ||
            !wide_to_utf8(wargv[i], std::wcslen(wargv[i]), &converted[static_cast<size_t>(i)])) {
            LocalFree(wargv);
            return false;
        }
    }
    LocalFree(wargv);
    storage->swap(converted);
    argv_out->resize(storage->size() + 1U, NULL);
    for (size_t i = 0; i < storage->size(); ++i) {
        (*argv_out)[i] = &(*storage)[i][0];
    }
    (*argv_out)[storage->size()] = NULL;
    return true;
}

// Configures HANDLE_FLAG_INHERIT explicitly and wraps SOCKET into a CRT fd,
// closing the raw SOCKET on any failure so handles never leak.
inline int wrap_socket_osfhandle(SOCKET s, bool inheritable = false) {
    if (s == INVALID_SOCKET) {
        errno = EBADF;
        return -1;
    }
    if (!SetHandleInformation(reinterpret_cast<HANDLE>(s), HANDLE_FLAG_INHERIT,
                              inheritable ? HANDLE_FLAG_INHERIT : 0)) {
        closesocket(s);
        errno = EIO;
        return -1;
    }
    const int fd = _open_osfhandle(static_cast<intptr_t>(s), _O_RDWR | _O_BINARY);
    if (fd < 0) {
        closesocket(s);
        return -1;
    }
    return fd;
}

// Non-blocking mode for a CRT fd backed by a socket handle.
inline bool set_socket_nonblocking(int fd) {
    if (!ensure_winsock()) {
        return false;
    }
    const SOCKET socket_handle = static_cast<SOCKET>(_get_osfhandle(fd));
    if (socket_handle == INVALID_SOCKET) {
        return false;
    }
    u_long mode = 1;
    return ioctlsocket(socket_handle, FIONBIO, &mode) == 0;
}

// Maps a winsock failure to errno so callers can keep their
// errno == EINTR / EAGAIN checks shared with POSIX. WSAEWOULDBLOCK maps
// to EAGAIN (what a nonblocking read would report on POSIX).
inline void map_winsock_errno() {
    const int error = WSAGetLastError();
    switch (error) {
    case WSAEINTR:
        errno = EINTR;
        break;
    case WSAEWOULDBLOCK:
        errno = EAGAIN;
        break;
    case WSAENOTSOCK:
        errno = EBADF;
        break;
    case WSAEADDRINUSE:
        errno = EADDRINUSE;
        break;
    case WSAECONNREFUSED:
        errno = ECONNREFUSED;
        break;
    case WSAEACCES:
        errno = EACCES;
        break;
    case WSAEADDRNOTAVAIL:
        errno = EADDRNOTAVAIL;
        break;
    case WSAEINVAL:
        errno = EINVAL;
        break;
    default:
        errno = EIO;
        break;
    }
}

// send() on a CRT fd (the fd must wrap a socket).
inline ssize_t send_fd(int fd, const void* data, size_t size, int flags) {
    if (!ensure_winsock()) {
        errno = EIO;
        return -1;
    }
    const SOCKET socket_handle = static_cast<SOCKET>(_get_osfhandle(fd));
    if (socket_handle == INVALID_SOCKET) {
        errno = EBADF;
        return -1;
    }
    const int sent =
        send(socket_handle, static_cast<const char*>(data), static_cast<int>(size), flags);
    if (sent == SOCKET_ERROR) {
        map_winsock_errno();
        return -1;
    }
    return static_cast<ssize_t>(sent);
}

// write() on a CRT fd that may wrap EITHER a socket (the READY/wake
// channels are socketpairs) or a real pipe (a harness may pass a stdio
// pipe as the READY fd). Winsock send() rejects pipe handles with
// WSAENOTSOCK (mapped to EBADF); fall back to the CRT for those.
inline ssize_t write_any_fd(int fd, const void* data, size_t size) {
    const ssize_t via_socket = send_fd(fd, data, size, 0);
    if (via_socket >= 0 || errno != EBADF) {
        return via_socket;
    }
    return _write(fd, data, static_cast<unsigned int>(size));
}

// accept() on a CRT listener fd; the accepted socket becomes a CRT fd.
inline int accept_fd(int listener) {
    if (!ensure_winsock()) {
        errno = EIO;
        return -1;
    }
    const SOCKET listener_socket = static_cast<SOCKET>(_get_osfhandle(listener));
    if (listener_socket == INVALID_SOCKET) {
        errno = EBADF;
        return -1;
    }
    const SOCKET accepted = accept(listener_socket, NULL, NULL);
    if (accepted == INVALID_SOCKET) {
        map_winsock_errno();
        return -1;
    }
    return wrap_socket_osfhandle(accepted, false);
}

// shutdown(SHUT_RDWR) on a CRT fd.
inline int shutdown_fd(int fd) {
    if (!ensure_winsock()) {
        errno = EIO;
        return -1;
    }
    const SOCKET socket_handle = static_cast<SOCKET>(_get_osfhandle(fd));
    if (socket_handle == INVALID_SOCKET) {
        errno = EBADF;
        return -1;
    }
    const int result = shutdown(socket_handle, SD_BOTH);
    if (result != 0) {
        map_winsock_errno();
    }
    return result;
}

// Hardened loopback TCP socket pair replacing socketpair(AF_UNIX, SOCK_STREAM).
// Uses WSA_FLAG_NO_HANDLE_INHERIT, SO_EXCLUSIVEADDRUSE, and peer endpoint
// verification so no concurrent local process can hijack the ephemeral port
// or inherit intermediate handles. fds[1] is marked inheritable only when
// inherit_second is true.
inline bool create_socket_pair(int fds[2], bool inherit_second = false) {
    if (fds == NULL || !ensure_winsock()) {
        return false;
    }
    fds[0] = -1;
    fds[1] = -1;
    const SOCKET listener = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, NULL, 0,
                                       WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    if (listener == INVALID_SOCKET) {
        return false;
    }
    const BOOL exclusive = TRUE;
    if (setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                   reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) != 0) {
        closesocket(listener);
        return false;
    }
    SOCKET child = INVALID_SOCKET;
    SOCKET parent = INVALID_SOCKET;
    struct sockaddr_in listen_addr;
    std::memset(&listen_addr, 0, sizeof(listen_addr));
    listen_addr.sin_family = AF_INET;
    listen_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    listen_addr.sin_port = 0;
    socklen_t listen_addr_len = sizeof(listen_addr);
    struct sockaddr_in child_addr;
    std::memset(&child_addr, 0, sizeof(child_addr));
    socklen_t child_addr_len = sizeof(child_addr);
    struct sockaddr_in peer_addr;
    std::memset(&peer_addr, 0, sizeof(peer_addr));
    socklen_t peer_addr_len = sizeof(peer_addr);
    bool ok =
        bind(listener, reinterpret_cast<const struct sockaddr*>(&listen_addr),
             sizeof(listen_addr)) == 0 &&
        listen(listener, 1) == 0 &&
        getsockname(listener, reinterpret_cast<struct sockaddr*>(&listen_addr), &listen_addr_len) ==
            0 &&
        listen_addr_len == static_cast<socklen_t>(sizeof(listen_addr)) &&
        listen_addr.sin_family == AF_INET &&
        listen_addr.sin_addr.s_addr == htonl(INADDR_LOOPBACK) && listen_addr.sin_port != 0 &&
        (child = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, NULL, 0,
                            WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT)) != INVALID_SOCKET &&
        connect(child, reinterpret_cast<const struct sockaddr*>(&listen_addr),
                sizeof(listen_addr)) == 0 &&
        getsockname(child, reinterpret_cast<struct sockaddr*>(&child_addr), &child_addr_len) == 0 &&
        child_addr_len == static_cast<socklen_t>(sizeof(child_addr)) &&
        child_addr.sin_family == AF_INET && child_addr.sin_addr.s_addr == htonl(INADDR_LOOPBACK) &&
        child_addr.sin_port != 0 &&
        (parent = accept(listener, reinterpret_cast<struct sockaddr*>(&peer_addr),
                         &peer_addr_len)) != INVALID_SOCKET &&
        peer_addr_len == static_cast<socklen_t>(sizeof(peer_addr)) &&
        peer_addr.sin_family == AF_INET && peer_addr.sin_addr.s_addr == htonl(INADDR_LOOPBACK) &&
        peer_addr.sin_port == child_addr.sin_port;
    if (ok) {
        // Re-bind the accepted socket to the listener's context before the
        // listener closes so AFD never recycles the endpoint name onto active I/O.
        ok = setsockopt(parent, SOL_SOCKET, SO_UPDATE_ACCEPT_CONTEXT,
                        reinterpret_cast<const char*>(&listener), sizeof(listener)) == 0;
    }
    closesocket(listener);
    if (!ok) {
        if (child != INVALID_SOCKET) {
            closesocket(child);
        }
        if (parent != INVALID_SOCKET) {
            closesocket(parent);
        }
        return false;
    }
    fds[0] = wrap_socket_osfhandle(parent, false);
    if (fds[0] < 0) {
        closesocket(child);
        return false;
    }
    fds[1] = wrap_socket_osfhandle(child, inherit_second);
    if (fds[1] < 0) {
        _close(fds[0]);
        fds[0] = -1;
        return false;
    }
    return true;
}

} // namespace win32
} // namespace workerlet

#endif // _WIN32

// ---- socket-fd wrappers (both platforms) ---------------------------------
// Tests and host sources drive sockets through CRT fds; these wrappers
// translate to raw SOCKET handles on Windows and pass through on POSIX,
// so call sites stay platform-neutral.

#if defined(_WIN32)

namespace workerlet {
namespace win32 {

// socket(family, SOCK_STREAM, 0) as a CRT fd.
inline int create_socket_fd(int family) {
    if (!ensure_winsock()) {
        errno = EIO;
        return -1;
    }
    const SOCKET handle = WSASocketW(family, SOCK_STREAM, 0, NULL, 0,
                                     WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    if (handle == INVALID_SOCKET) {
        map_winsock_errno();
        return -1;
    }
    return wrap_socket_osfhandle(handle, false);
}

// socket(AF_INET, SOCK_STREAM, 0) as a CRT fd.
inline int create_tcp_socket_fd() {
    if (!ensure_winsock()) {
        errno = EIO;
        return -1;
    }
    const SOCKET handle = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, NULL, 0,
                                     WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    if (handle == INVALID_SOCKET) {
        map_winsock_errno();
        return -1;
    }
    return wrap_socket_osfhandle(handle, false);
}

inline int connect_fd(int fd, const struct sockaddr* address, socklen_t address_size) {
    if (!ensure_winsock()) {
        errno = EIO;
        return -1;
    }
    const SOCKET socket_handle = static_cast<SOCKET>(_get_osfhandle(fd));
    if (socket_handle == INVALID_SOCKET) {
        errno = EBADF;
        return -1;
    }
    const int result = connect(socket_handle, address, address_size);
    if (result != 0) {
        map_winsock_errno();
    }
    return result;
}

inline int bind_fd(int fd, const struct sockaddr* address, socklen_t address_size) {
    if (!ensure_winsock()) {
        errno = EIO;
        return -1;
    }
    const SOCKET socket_handle = static_cast<SOCKET>(_get_osfhandle(fd));
    if (socket_handle == INVALID_SOCKET) {
        errno = EBADF;
        return -1;
    }
    const int result = bind(socket_handle, address, address_size);
    if (result != 0) {
        map_winsock_errno();
    }
    return result;
}

inline int listen_fd(int fd, int backlog) {
    if (!ensure_winsock()) {
        errno = EIO;
        return -1;
    }
    const SOCKET socket_handle = static_cast<SOCKET>(_get_osfhandle(fd));
    if (socket_handle == INVALID_SOCKET) {
        errno = EBADF;
        return -1;
    }
    const int result = listen(socket_handle, backlog);
    if (result != 0) {
        map_winsock_errno();
    }
    return result;
}

inline int getsockname_fd(int fd, struct sockaddr* address, socklen_t* address_size) {
    if (!ensure_winsock()) {
        errno = EIO;
        return -1;
    }
    const SOCKET socket_handle = static_cast<SOCKET>(_get_osfhandle(fd));
    if (socket_handle == INVALID_SOCKET) {
        errno = EBADF;
        return -1;
    }
    const int result = getsockname(socket_handle, address, address_size);
    if (result != 0) {
        map_winsock_errno();
    }
    return result;
}

inline ssize_t recv_fd(int fd, void* buffer, size_t size, int flags) {
    if (!ensure_winsock()) {
        errno = EIO;
        return -1;
    }
    const SOCKET socket_handle = static_cast<SOCKET>(_get_osfhandle(fd));
    if (socket_handle == INVALID_SOCKET) {
        errno = EBADF;
        return -1;
    }
    const int received =
        recv(socket_handle, static_cast<char*>(buffer), static_cast<int>(size), flags);
    if (received == SOCKET_ERROR) {
        const int error = WSAGetLastError();
        // A hard peer death surfaces as RST on Windows (POSIX read()
        // reports EOF for the same event); the IPC channel and the HTTP
        // test clients treat it as a closed stream.
        if (error == WSAECONNRESET || error == WSAENOTCONN || error == WSAESHUTDOWN) {
            return 0;
        }
        map_winsock_errno();
        return -1;
    }
    return static_cast<ssize_t>(received);
}

// read() on a CRT fd: Winsock sockets must go through recv — the CRT's
// own read() does not handle _open_osfhandle socket fds (EINVAL).
inline ssize_t read_fd(int fd, void* buffer, size_t size) {
    if (!ensure_winsock()) {
        errno = EIO;
        return -1;
    }
    const intptr_t osfhandle = _get_osfhandle(fd);
    if (osfhandle < 0) {
        errno = EBADF;
        return -1;
    }
    const SOCKET socket_handle = static_cast<SOCKET>(osfhandle);
    const int received = recv(socket_handle, static_cast<char*>(buffer), static_cast<int>(size), 0);
    if (received == SOCKET_ERROR) {
        const int error = WSAGetLastError();
        // A hard peer death surfaces as RST on Windows (POSIX read()
        // reports EOF for the same event); the IPC channel and the HTTP
        // test clients treat it as a closed stream.
        if (error == WSAECONNRESET || error == WSAENOTCONN || error == WSAESHUTDOWN) {
            return 0;
        }
        map_winsock_errno();
        return -1;
    }
    return static_cast<ssize_t>(received);
}

// Exclusive listening bind on Windows (Winsock SO_REUSEADDR allows port
// hijacking by unprivileged local processes and silences duplicate binds;
// SO_EXCLUSIVEADDRUSE prevents both).
inline int setsockopt_reuseaddr_fd(int fd) {
    if (!ensure_winsock()) {
        errno = EIO;
        return -1;
    }
    const SOCKET socket_handle = static_cast<SOCKET>(_get_osfhandle(fd));
    if (socket_handle == INVALID_SOCKET) {
        errno = EBADF;
        return -1;
    }
    const BOOL exclusive = TRUE;
    const int result = setsockopt(socket_handle, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                                  reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
    if (result != 0) {
        map_winsock_errno();
    }
    return result;
}

// SO_RCVTIMEO as a millisecond budget (Windows takes DWORD ms; POSIX
// takes struct timeval).
inline int setsockopt_recv_timeout_fd(int fd, unsigned timeout_ms) {
    if (!ensure_winsock()) {
        errno = EIO;
        return -1;
    }
    const SOCKET socket_handle = static_cast<SOCKET>(_get_osfhandle(fd));
    if (socket_handle == INVALID_SOCKET) {
        errno = EBADF;
        return -1;
    }
    const DWORD ms = static_cast<DWORD>(timeout_ms);
    const int result = setsockopt(socket_handle, SOL_SOCKET, SO_RCVTIMEO,
                                  reinterpret_cast<const char*>(&ms), sizeof(ms));
    if (result != 0) {
        map_winsock_errno();
    }
    return result;
}

} // namespace win32
} // namespace workerlet

#else // POSIX passthroughs

// The passthroughs below call the socket/process APIs directly, and this
// header is included first by tests and host sources on every platform;
// bring in the POSIX declarations the call sites rely on.
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

// macOS has no SOCK_CLOEXEC; the runtime sets FD_CLOEXEC explicitly on
// every descriptor it creates, so 0 is a faithful fallback there.
#ifndef SOCK_CLOEXEC
#define SOCK_CLOEXEC 0
#endif

namespace workerlet {
namespace win32 {

inline void set_socket_nosigpipe(int fd) {
#ifdef SO_NOSIGPIPE
    if (fd >= 0) {
        const int one = 1;
        (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
    }
#else
    (void)fd;
#endif
}

inline bool create_socket_pair(int fds[2], bool inherit_second = false) {
    (void)inherit_second;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
        return false;
    }
    set_socket_nosigpipe(fds[0]);
    set_socket_nosigpipe(fds[1]);
    return true;
}

inline int create_socket_fd(int family) {
    const int fd = socket(family, SOCK_STREAM | SOCK_CLOEXEC, 0);
    set_socket_nosigpipe(fd);
    return fd;
}

inline int create_tcp_socket_fd() {
    const int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    set_socket_nosigpipe(fd);
    return fd;
}

inline int connect_fd(int fd, const struct sockaddr* address, socklen_t address_size) {
    return connect(fd, address, address_size);
}

inline int bind_fd(int fd, const struct sockaddr* address, socklen_t address_size) {
    return bind(fd, address, address_size);
}

inline int listen_fd(int fd, int backlog) { return listen(fd, backlog); }

inline int getsockname_fd(int fd, struct sockaddr* address, socklen_t* address_size) {
    return getsockname(fd, address, address_size);
}

inline ssize_t recv_fd(int fd, void* buffer, size_t size, int flags) {
    return recv(fd, buffer, size, flags);
}

inline ssize_t read_fd(int fd, void* buffer, size_t size) { return read(fd, buffer, size); }

inline int setsockopt_reuseaddr_fd(int fd) {
    const int reuse = 1;
    return setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
}

inline int setsockopt_recv_timeout_fd(int fd, unsigned timeout_ms) {
    struct timeval timeout = {};
    timeout.tv_sec = static_cast<time_t>(timeout_ms / 1000u);
    timeout.tv_usec = static_cast<suseconds_t>((timeout_ms % 1000u) * 1000u);
    return setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
}

// Remaining Windows-shim passthroughs used by shared call sites. The
// POSIX side implements them with the native equivalents so ported code
// can call the shims unconditionally.
inline bool ensure_winsock() { return true; }

inline void set_binary_file_defaults() {}

inline ssize_t send_fd(int fd, const void* data, size_t size, int flags) {
#ifdef MSG_NOSIGNAL
    // The pre-port call sites always sent with MSG_NOSIGNAL: a peer that
    // closes mid-write must yield EPIPE, not a process-killing SIGPIPE.
    flags |= MSG_NOSIGNAL;
#endif
    return send(fd, data, size, flags);
}

inline ssize_t write_any_fd(int fd, const void* data, size_t size) { return write(fd, data, size); }

inline int accept_fd(int listener) {
    const int fd = accept(listener, NULL, NULL);
    set_socket_nosigpipe(fd);
    return fd;
}

inline int shutdown_fd(int fd) { return shutdown(fd, SHUT_RDWR); }

inline bool set_socket_nonblocking(int fd) {
    const int status_flags = fcntl(fd, F_GETFL, 0);
    return status_flags >= 0 && fcntl(fd, F_SETFL, status_flags | O_NONBLOCK) == 0;
}

inline void map_winsock_errno() {}

inline int getpid() { return ::getpid(); }

inline uid_t geteuid() { return ::geteuid(); }

inline int setenv(const char* name, const char* value, int overwrite) {
    return ::setenv(name, value, overwrite);
}

inline int unsetenv(const char* name) { return ::unsetenv(name); }

inline int usleep(unsigned long usec) { return ::usleep(usec); }

inline int gettimeofday(struct timeval* tv, void* tz) {
    return ::gettimeofday(tv, static_cast<struct timezone*>(tz));
}

inline char* mkdtemp(char* templ) { return ::mkdtemp(templ); }

} // namespace win32
} // namespace workerlet

#endif // _WIN32

// ---- poll() compatibility ------------------------------------------------
// Shared call sites use workerlet_poll/workerlet_pollfd. On Windows the shim is
// WSAPoll over CRT socket fds (pipe handles are not supported — use
// workerlet::win32::create_socket_pair for stop channels). On POSIX it is
// plain poll(). POLLIN/POLLOUT bits are value-identical across the two
// implementations for the flags both define.
#if defined(_WIN32)
struct workerlet_pollfd {
    intptr_t fd;
    short events;
    short revents;
};
namespace workerlet {
namespace win32 {
inline int workerlet_poll(workerlet_pollfd* fds, size_t count, int timeout_ms) {
    std::vector<WSAPOLLFD> descriptors(count);
    for (size_t index = 0; index < count; ++index) {
        descriptors[index].fd =
            static_cast<SOCKET>(_get_osfhandle(static_cast<int>(fds[index].fd)));
        descriptors[index].events = fds[index].events;
        descriptors[index].revents = 0;
    }
    const int result = WSAPoll(descriptors.empty() ? NULL : &descriptors[0],
                               static_cast<ULONG>(count), timeout_ms);
    if (result == SOCKET_ERROR) {
        map_winsock_errno();
        return -1;
    }
    for (size_t index = 0; index < count; ++index) {
        fds[index].revents = descriptors[index].revents;
    }
    return result;
}
} // namespace win32
} // namespace workerlet
#else
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
typedef struct pollfd workerlet_pollfd;
namespace workerlet {
namespace win32 {
inline int workerlet_poll(workerlet_pollfd* fds, size_t count, int timeout_ms) {
    return poll(fds, static_cast<nfds_t>(count), timeout_ms);
}
} // namespace win32
} // namespace workerlet
#endif

#include <cstddef>
#include <cstring>
#include <string>

namespace workerlet {
namespace win32 {

// Standard Windows UCRT / CommandLineToArgvW argument escaping: consecutive
// backslashes before '"' become 2*N + 1 backslashes + '"', and trailing
// backslashes before the closing '"' become 2*N backslashes.
inline void append_windows_quoted_arg(std::string* dst, const char* arg, size_t len) {
    dst->push_back('"');
    size_t backslashes = 0;
    for (size_t i = 0; i < len; ++i) {
        const char c = arg[i];
        if (c == '\\') {
            ++backslashes;
            continue;
        }
        if (c == '"') {
            dst->append(backslashes * 2U + 1U, '\\');
            dst->push_back('"');
            backslashes = 0;
        } else {
            if (backslashes > 0) {
                dst->append(backslashes, '\\');
                backslashes = 0;
            }
            dst->push_back(c);
        }
    }
    if (backslashes > 0) {
        dst->append(backslashes * 2U, '\\');
    }
    dst->push_back('"');
}

inline void append_windows_quoted_arg(std::string* dst, const std::string& arg) {
    append_windows_quoted_arg(dst, arg.data(), arg.size());
}

inline void append_windows_quoted_arg(std::string* dst, const char* arg) {
    append_windows_quoted_arg(dst, arg, std::strlen(arg));
}

} // namespace win32
} // namespace workerlet

#endif // WORKERLET_SRC_WIN32_COMPAT_H
