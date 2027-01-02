#include "host/safe_fd_read.h"

#include "common/win32_compat.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace workerlet::host {

namespace {

#if defined(_WIN32)
void win32_invalid_param_noop(const wchar_t*, const wchar_t*, const wchar_t*, unsigned int,
                              std::uintptr_t) {}

void split_win32_ticks_100ns(std::int64_t ticks, std::int64_t* out_sec,
                             std::int64_t* out_nsec) noexcept {
    constexpr std::int64_t kTicksPerSecond = 10000000LL;
    constexpr std::int64_t kUnixEpochSeconds = 11644473600LL;
    std::int64_t sec = ticks / kTicksPerSecond;
    std::int64_t rem = ticks % kTicksPerSecond;
    if (rem < 0) {
        --sec;
        rem += kTicksPerSecond;
    }
    *out_sec = sec - kUnixEpochSeconds;
    *out_nsec = rem * 100LL;
}
#elif defined(__APPLE__)
#define WORKERLET_SAFE_FD_MTIME_SEC(st) ((st).st_mtimespec.tv_sec)
#define WORKERLET_SAFE_FD_MTIME_NSEC(st) ((st).st_mtimespec.tv_nsec)
#define WORKERLET_SAFE_FD_CTIME_SEC(st) ((st).st_ctimespec.tv_sec)
#define WORKERLET_SAFE_FD_CTIME_NSEC(st) ((st).st_ctimespec.tv_nsec)
#else
#define WORKERLET_SAFE_FD_MTIME_SEC(st) ((st).st_mtim.tv_sec)
#define WORKERLET_SAFE_FD_MTIME_NSEC(st) ((st).st_mtim.tv_nsec)
#define WORKERLET_SAFE_FD_CTIME_SEC(st) ((st).st_ctim.tv_sec)
#define WORKERLET_SAFE_FD_CTIME_NSEC(st) ((st).st_ctim.tv_nsec)
#endif

} // namespace

bool fstat_identity(int fd, FileStatIdentity* out, bool* is_regular) {
    if (fd < 0 || out == nullptr) {
        return false;
    }
#if defined(_WIN32)
    const _invalid_parameter_handler prev_handler =
        _set_thread_local_invalid_parameter_handler(&win32_invalid_param_noop);
    const intptr_t osf = _get_osfhandle(fd);
    _set_thread_local_invalid_parameter_handler(prev_handler);
    if (osf == -1) {
        return false;
    }
    const HANDLE handle = reinterpret_cast<HANDLE>(osf);
    SetLastError(NO_ERROR);
    const DWORD file_type = GetFileType(handle);
    if (file_type != FILE_TYPE_DISK) {
        if (file_type == FILE_TYPE_UNKNOWN && GetLastError() != NO_ERROR) {
            return false;
        }
        *out = FileStatIdentity{};
        if (is_regular != nullptr) {
            *is_regular = false;
        }
        return true;
    }
    BY_HANDLE_FILE_INFORMATION info = {};
    if (!GetFileInformationByHandle(handle, &info)) {
        return false;
    }
    FILE_BASIC_INFO basic_info = {};
    if (!GetFileInformationByHandleEx(handle, FileBasicInfo, &basic_info, sizeof(basic_info))) {
        return false;
    }
    const bool regular =
        (info.dwFileAttributes &
         (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_REPARSE_POINT)) == 0;
    if (is_regular != nullptr) {
        *is_regular = regular;
    }
    out->dev = static_cast<std::uint64_t>(info.dwVolumeSerialNumber);
    out->inode = (static_cast<std::uint64_t>(info.nFileIndexHigh) << 32) |
                 static_cast<std::uint64_t>(info.nFileIndexLow);
    out->size = (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32) |
                static_cast<std::uint64_t>(info.nFileSizeLow);
    split_win32_ticks_100ns(basic_info.LastWriteTime.QuadPart, &out->mtime_sec, &out->mtime_nsec);
    split_win32_ticks_100ns(basic_info.ChangeTime.QuadPart, &out->ctime_sec, &out->ctime_nsec);
    return true;
#else
    struct stat st = {};
    if (fstat(fd, &st) != 0) {
        return false;
    }
    if (is_regular != nullptr) {
        *is_regular = S_ISREG(st.st_mode);
    }
    if (st.st_size < 0) {
        return false;
    }
    out->dev = static_cast<std::uint64_t>(st.st_dev);
    out->inode = static_cast<std::uint64_t>(st.st_ino);
    out->size = static_cast<std::uint64_t>(st.st_size);
    out->mtime_sec = static_cast<std::int64_t>(WORKERLET_SAFE_FD_MTIME_SEC(st));
    out->mtime_nsec = static_cast<std::int64_t>(WORKERLET_SAFE_FD_MTIME_NSEC(st));
    out->ctime_sec = static_cast<std::int64_t>(WORKERLET_SAFE_FD_CTIME_SEC(st));
    out->ctime_nsec = static_cast<std::int64_t>(WORKERLET_SAFE_FD_CTIME_NSEC(st));
    out->uid = static_cast<std::uint32_t>(st.st_uid);
    out->mode = static_cast<std::uint32_t>(st.st_mode);
    return true;
#endif
}

bool same_file_identity(const FileStatIdentity& a, const FileStatIdentity& b) noexcept {
    return a.dev == b.dev && a.inode == b.inode && a.size == b.size && a.mtime_sec == b.mtime_sec &&
           a.mtime_nsec == b.mtime_nsec && a.ctime_sec == b.ctime_sec &&
           a.ctime_nsec == b.ctime_nsec
#if !defined(_WIN32)
           && a.uid == b.uid && a.mode == b.mode
#endif
        ;
}

ReadFdStatus read_regular_fd_bounded_from_stat(int fd, const FileStatIdentity& before,
                                               std::size_t max_bytes,
                                               std::vector<std::uint8_t>* out,
                                               FileStatIdentity* identity_out) {
    if (out == nullptr || fd < 0) {
        return ReadFdStatus::kStatFailed;
    }
    out->clear();
    if (before.size > max_bytes) {
        return ReadFdStatus::kTooLarge;
    }

    const std::size_t expected = static_cast<std::size_t>(before.size);
    out->resize(expected);
#if defined(_WIN32)
    if (_lseeki64(fd, 0, SEEK_SET) != 0) {
        out->clear();
        return ReadFdStatus::kReadFailed;
    }
#endif
    std::size_t offset = 0;
    while (offset < expected) {
#if defined(_WIN32)
        const std::size_t chunk = std::min<std::size_t>(expected - offset, 16U * 1024U * 1024U);
        const ssize_t count = read(fd, out->data() + offset, static_cast<unsigned int>(chunk));
#else
        const ssize_t count =
            pread(fd, out->data() + offset, expected - offset, static_cast<off_t>(offset));
#endif
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            out->clear();
            return ReadFdStatus::kReadFailed;
        }
        if (count == 0) {
            out->clear();
            return ReadFdStatus::kChangedDuringRead;
        }
        offset += static_cast<std::size_t>(count);
    }

    // Verify no extra byte exists past the stated size (catches concurrent growth).
    std::uint8_t extra = 0;
    ssize_t extra_count = 0;
    do {
#if defined(_WIN32)
        extra_count = read(fd, &extra, 1);
#else
        extra_count = pread(fd, &extra, 1, static_cast<off_t>(expected));
#endif
    } while (extra_count < 0 && errno == EINTR);
    if (extra_count < 0) {
        out->clear();
        return ReadFdStatus::kReadFailed;
    }
    if (extra_count > 0) {
        out->clear();
        return ReadFdStatus::kChangedDuringRead;
    }

    FileStatIdentity after;
    bool after_regular = false;
    if (!fstat_identity(fd, &after, &after_regular) || !after_regular ||
        !same_file_identity(before, after)) {
        out->clear();
        return ReadFdStatus::kChangedDuringRead;
    }
    if (identity_out != nullptr) {
        *identity_out = before;
    }
    return ReadFdStatus::kOk;
}

ReadFdStatus read_regular_fd_bounded(int fd, std::size_t max_bytes, std::vector<std::uint8_t>* out,
                                     FileStatIdentity* identity_out) {
    if (out == nullptr || fd < 0) {
        return ReadFdStatus::kStatFailed;
    }
    out->clear();
    FileStatIdentity before;
    bool regular = false;
    if (!fstat_identity(fd, &before, &regular)) {
        return ReadFdStatus::kStatFailed;
    }
    if (!regular) {
        return ReadFdStatus::kNotRegular;
    }
    return read_regular_fd_bounded_from_stat(fd, before, max_bytes, out, identity_out);
}

bool write_all_fd(int fd, std::string_view data) {
    std::size_t written = 0;
    while (written < data.size()) {
#if defined(_WIN32)
        const ssize_t n =
            workerlet::win32::write_any_fd(fd, data.data() + written, data.size() - written);
#else
        const ssize_t n = ::write(fd, data.data() + written, data.size() - written);
#endif
        if (n > 0) {
            written += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        return false;
    }
    return true;
}

#if defined(_WIN32)
bool utf8_to_wide(std::string_view utf8, std::wstring* out) {
    return workerlet::win32::utf8_to_wide(utf8.data(), utf8.size(), out);
}

Win32OpenStatus open_regular_file_no_reparse(const std::string& path, bool allow_shared_write,
                                             int* out_fd) {
    if (out_fd == nullptr) {
        return Win32OpenStatus::kOpenFailed;
    }
    *out_fd = -1;
    std::wstring wide_path;
    if (!utf8_to_wide(path, &wide_path)) {
        return Win32OpenStatus::kInvalidEncoding;
    }
    // Walk ancestor directory components to reject junctions/symlinks anywhere
    // above the leaf file before opening the leaf with FILE_FLAG_OPEN_REPARSE_POINT.
    std::wstring normalized_wide = wide_path;
    for (wchar_t& ch : normalized_wide) {
        if (ch == L'/') {
            ch = L'\\';
        }
    }
    // Reject any ".." segment before GetFullPathNameW can collapse
    // "junction\\.." past a reparse point.
    {
        std::size_t seg_pos = 0;
        while (seg_pos <= normalized_wide.size()) {
            const std::size_t sep = normalized_wide.find(L'\\', seg_pos);
            const std::size_t seg_end = sep == std::wstring::npos ? normalized_wide.size() : sep;
            if (seg_end - seg_pos == 2 && normalized_wide[seg_pos] == L'.' &&
                normalized_wide[seg_pos + 1] == L'.') {
                return Win32OpenStatus::kOpenFailed;
            }
            if (sep == std::wstring::npos) {
                break;
            }
            seg_pos = sep + 1;
        }
    }
    const DWORD full_needed = GetFullPathNameW(normalized_wide.c_str(), 0, nullptr, nullptr);
    if (full_needed == 0) {
        return Win32OpenStatus::kOpenFailed;
    }
    std::wstring full(full_needed, L'\0');
    const DWORD full_written =
        GetFullPathNameW(normalized_wide.c_str(), full_needed, full.data(), nullptr);
    if (full_written == 0 || full_written >= full_needed) {
        return Win32OpenStatus::kOpenFailed;
    }
    full.resize(full_written);
    if (full.compare(0, 4, L"\\\\?\\") == 0) {
        full.erase(0, 4);
    }
    while (full.size() > 3 && full.back() == L'\\') {
        full.pop_back();
    }
    std::size_t scan_start = 0;
    if (full.size() >= 3 && full[1] == L':' && full[2] == L'\\') {
        scan_start = 3;
    } else if (full.size() >= 2 && full[0] == L'\\' && full[1] == L'\\') {
        const std::size_t share_slash = full.find(L'\\', 2);
        if (share_slash != std::wstring::npos) {
            const std::size_t after_share = full.find(L'\\', share_slash + 1);
            scan_start = after_share == std::wstring::npos ? full.size() : after_share + 1;
        } else {
            scan_start = full.size();
        }
    }
    const std::size_t last_sep = full.find_last_of(L'\\');
    if (last_sep != std::wstring::npos && last_sep >= scan_start) {
        std::size_t pos = scan_start;
        while (pos < last_sep) {
            std::size_t slash = full.find(L'\\', pos);
            if (slash == std::wstring::npos || slash > last_sep) {
                slash = last_sep;
            }
            if (slash > pos) {
                const std::wstring prefix = full.substr(0, slash);
                const std::wstring probe =
                    (prefix.size() >= 3 && prefix[1] == L':' && prefix[2] == L'\\')
                        ? (L"\\\\?\\" + prefix)
                        : prefix;
                const DWORD ancestor_attrs = GetFileAttributesW(probe.c_str());
                if (ancestor_attrs == INVALID_FILE_ATTRIBUTES) {
                    const DWORD saved = GetLastError();
                    if (saved == ERROR_FILE_NOT_FOUND || saved == ERROR_PATH_NOT_FOUND) {
                        return Win32OpenStatus::kMissing;
                    }
                    return Win32OpenStatus::kOpenFailed;
                }
                if ((ancestor_attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                    return Win32OpenStatus::kReparsePoint;
                }
            }
            if (slash == last_sep) {
                break;
            }
            pos = slash + 1;
        }
    }
    const std::wstring open_target =
        (full.size() >= 3 && full[1] == L':' && full[2] == L'\\') ? (L"\\\\?\\" + full) : full;
    const DWORD share = allow_shared_write
                            ? (FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE)
                            : FILE_SHARE_READ;
    const HANDLE handle =
        CreateFileW(open_target.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        const DWORD saved = GetLastError();
        if (saved == ERROR_FILE_NOT_FOUND || saved == ERROR_PATH_NOT_FOUND) {
            return Win32OpenStatus::kMissing;
        }
        return Win32OpenStatus::kOpenFailed;
    }
    FILE_ATTRIBUTE_TAG_INFO attributes = {};
    if (!GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &attributes,
                                      sizeof(attributes))) {
        CloseHandle(handle);
        return Win32OpenStatus::kInspectFailed;
    }
    if ((attributes.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        CloseHandle(handle);
        return Win32OpenStatus::kReparsePoint;
    }
    const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(handle), _O_RDONLY | _O_BINARY);
    if (fd < 0) {
        CloseHandle(handle);
        return Win32OpenStatus::kOpenFailed;
    }
    *out_fd = fd;
    return Win32OpenStatus::kOk;
}
#endif

} // namespace workerlet::host
