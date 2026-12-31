// bindingsRoot security scan (docs/design/bindings-v1.md §2.1).
//
// Single cross-platform package/layout/size/manifest/digest driver backed by
// platform-specific no-follow directory and regular-file primitives.

#include "common/win32_compat.h"

#include "host/binding_registry.h"

#include "host/config.h"
#include "host/generation_identity.h"
#include "host/json_codec.h"
#include "host/managed_fs.h"

#include <cerrno>
#if !defined(_WIN32)
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#include <aclapi.h>
#include <sddl.h>
#endif

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace workerlet::host {
namespace {

#if !defined(_WIN32)

class ScopedFd {
  public:
    explicit ScopedFd(int fd = -1) : fd_(fd) {}
    ~ScopedFd() {
        if (fd_ >= 0) {
            close(fd_);
        }
    }
    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;
    ScopedFd(ScopedFd&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }
    ScopedFd& operator=(ScopedFd&& other) noexcept {
        if (this != &other) {
            if (fd_ >= 0) {
                close(fd_);
            }
            fd_ = other.fd_;
            other.fd_ = -1;
        }
        return *this;
    }
    int get() const { return fd_; }

  private:
    int fd_;
};

long stat_mtime_nsec(const struct stat& st) {
#if defined(__APPLE__)
    return st.st_mtimespec.tv_nsec;
#else
    return st.st_mtim.tv_nsec;
#endif
}

long stat_ctime_nsec(const struct stat& st) {
#if defined(__APPLE__)
    return st.st_ctimespec.tv_nsec;
#else
    return st.st_ctim.tv_nsec;
#endif
}

bool same_file_version(const struct stat& left, const struct stat& right) {
    return left.st_dev == right.st_dev && left.st_ino == right.st_ino &&
           left.st_mode == right.st_mode && left.st_uid == right.st_uid &&
           left.st_gid == right.st_gid && left.st_nlink == right.st_nlink &&
           left.st_size == right.st_size && left.st_mtime == right.st_mtime &&
           stat_mtime_nsec(left) == stat_mtime_nsec(right) && left.st_ctime == right.st_ctime &&
           stat_ctime_nsec(left) == stat_ctime_nsec(right);
}

class PlatformBindingScanner {
  public:
    using DirHandle = ScopedFd;
    using EntryIdentity = struct stat;

    explicit PlatformBindingScanner(const std::vector<BindingOwnerId>& allowed_uids)
        : allowed_uids_(allowed_uids) {}

    bool validate_stat(const std::string& path, const struct stat& st, bool require_directory,
                       std::string* error) const {
        if (S_ISLNK(st.st_mode)) {
            *error = path + " is a symbolic link";
            return false;
        }
        if (require_directory ? !S_ISDIR(st.st_mode) : !S_ISREG(st.st_mode)) {
            *error =
                require_directory ? path + " is not a directory" : path + " is not a regular file";
            return false;
        }
        if (!require_directory && st.st_nlink != 1) {
            *error = path + " is a hard link";
            return false;
        }
        if (std::find(allowed_uids_.begin(), allowed_uids_.end(), st.st_uid) ==
            allowed_uids_.end()) {
            *error = path + " has a disallowed owner";
            return false;
        }
        if ((st.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
            *error = path + " is group- or world-writable";
            return false;
        }
        return true;
    }

    bool open_root(const std::string& root, DirHandle* out_dir, EntryIdentity* out_id,
                   std::string* error) const {
        struct stat path_st = {};
        if (lstat(root.c_str(), &path_st) != 0) {
            *error = root + " cannot be stat'ed";
            return false;
        }
        if (!validate_stat(root, path_st, true, error)) {
            return false;
        }
        ScopedFd fd(open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
        if (fd.get() < 0) {
            *error = root + " cannot be opened";
            return false;
        }
        struct stat opened_st = {};
        if (fstat(fd.get(), &opened_st) != 0 || !validate_stat(root, opened_st, true, error) ||
            !same_file_version(path_st, opened_st)) {
            if (error->empty()) {
                *error = root + " changed between scan and open";
            }
            return false;
        }
        *out_dir = std::move(fd);
        *out_id = opened_st;
        return true;
    }

    bool enumerate_dir(const DirHandle& dir, const std::string& display,
                       std::vector<std::string>* out, std::string* error) const {
        const int enum_fd = openat(dir.get(), ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        if (enum_fd < 0) {
            *error = display + " cannot be reopened for enumeration";
            return false;
        }
        DIR* stream = fdopendir(enum_fd);
        if (stream == nullptr) {
            close(enum_fd);
            *error = display + " cannot be opened for enumeration";
            return false;
        }
        out->clear();
        errno = 0;
        for (struct dirent* entry = readdir(stream); entry != nullptr; entry = readdir(stream)) {
            if (std::strcmp(entry->d_name, ".") == 0 || std::strcmp(entry->d_name, "..") == 0) {
                continue;
            }
            out->emplace_back(entry->d_name);
        }
        const int saved_errno = errno;
        closedir(stream);
        if (saved_errno != 0) {
            *error = display + " changed or failed during enumeration";
            return false;
        }
        std::sort(out->begin(), out->end());
        return true;
    }

    bool open_child_dir(const DirHandle& parent, const std::string& name,
                        const std::string& display, DirHandle* out_dir, EntryIdentity* out_id,
                        std::string* error) const {
        struct stat name_st = {};
        if (fstatat(parent.get(), name.c_str(), &name_st, AT_SYMLINK_NOFOLLOW) != 0) {
            *error = display + " cannot be stat'ed";
            return false;
        }
        if (!validate_stat(display, name_st, true, error)) {
            return false;
        }
        ScopedFd fd(
            openat(parent.get(), name.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
        if (fd.get() < 0) {
            *error = display + " cannot be opened";
            return false;
        }
        struct stat opened_st = {};
        if (fstat(fd.get(), &opened_st) != 0 || !same_file_version(name_st, opened_st)) {
            *error = display + " changed between scan and open";
            return false;
        }
        *out_dir = std::move(fd);
        *out_id = opened_st;
        return true;
    }

    bool inspect_child_file(const DirHandle& parent, const std::string& name,
                            const std::string& display, EntryIdentity* out_id,
                            std::uint64_t* out_size, std::string* error) const {
        struct stat st = {};
        if (fstatat(parent.get(), name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) {
            *error = display + " cannot be stat'ed";
            return false;
        }
        if (!validate_stat(display, st, false, error)) {
            return false;
        }
        if (st.st_size < 0) {
            *error = display + " exceeds the size limit";
            return false;
        }
        *out_id = st;
        *out_size = static_cast<std::uint64_t>(st.st_size);
        return true;
    }

    bool read_child_file(const DirHandle& parent, const std::string& name,
                         const std::string& display, std::size_t limit,
                         const EntryIdentity& expected, std::string* out,
                         std::string* error) const {
        ScopedFd fd(
            openat(parent.get(), name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
        if (fd.get() < 0) {
            *error = display + " cannot be opened";
            return false;
        }
        struct stat opened = {};
        if (fstat(fd.get(), &opened) != 0 || !S_ISREG(opened.st_mode)) {
            *error = display + " is not a regular file";
            return false;
        }
        if (!same_file_version(opened, expected)) {
            *error = display + " changed between scan and read";
            return false;
        }
        if (opened.st_size < 0 || static_cast<std::uint64_t>(opened.st_size) > limit) {
            *error = display + " exceeds the size limit";
            return false;
        }
        std::string content(static_cast<std::size_t>(opened.st_size), '\0');
        std::size_t offset = 0;
        while (offset < content.size()) {
            const ssize_t count = read(fd.get(), content.data() + offset, content.size() - offset);
            if (count < 0 && errno == EINTR) {
                continue;
            }
            if (count < 0) {
                *error = display + " cannot be read";
                return false;
            }
            if (count == 0) {
                *error = display + " shrank while being read";
                return false;
            }
            offset += static_cast<std::size_t>(count);
        }
        char extra = '\0';
        ssize_t extra_count = 0;
        do {
            extra_count = read(fd.get(), &extra, 1);
        } while (extra_count < 0 && errno == EINTR);
        if (extra_count < 0) {
            *error = display + " cannot be read";
            return false;
        }
        if (extra_count != 0) {
            *error = display + " grew while being read";
            return false;
        }
        struct stat after_read = {};
        struct stat final_name = {};
        if (fstat(fd.get(), &after_read) != 0 || !same_file_version(opened, after_read) ||
            fstatat(parent.get(), name.c_str(), &final_name, AT_SYMLINK_NOFOLLOW) != 0 ||
            !same_file_version(opened, final_name)) {
            *error = display + " changed while being read";
            return false;
        }
        *out = std::move(content);
        return true;
    }

    bool verify_child_dir_unchanged(const DirHandle& parent, const std::string& name,
                                    const DirHandle& /*child*/,
                                    const EntryIdentity& expected) const {
        struct stat after = {};
        return fstatat(parent.get(), name.c_str(), &after, AT_SYMLINK_NOFOLLOW) == 0 &&
               same_file_version(expected, after);
    }

    bool verify_root_unchanged(const std::string& root, const EntryIdentity& expected) const {
        struct stat after = {};
        return lstat(root.c_str(), &after) == 0 && same_file_version(expected, after);
    }

  private:
    const std::vector<BindingOwnerId>& allowed_uids_;
};

#else // _WIN32

class ScopedWinHandle {
  public:
    explicit ScopedWinHandle(HANDLE handle = INVALID_HANDLE_VALUE) : handle_(handle) {}
    ~ScopedWinHandle() {
        if (handle_ != INVALID_HANDLE_VALUE) {
            CloseHandle(handle_);
        }
    }
    ScopedWinHandle(const ScopedWinHandle&) = delete;
    ScopedWinHandle& operator=(const ScopedWinHandle&) = delete;
    ScopedWinHandle(ScopedWinHandle&& other) noexcept : handle_(other.handle_) {
        other.handle_ = INVALID_HANDLE_VALUE;
    }
    ScopedWinHandle& operator=(ScopedWinHandle&& other) noexcept {
        if (this != &other) {
            if (handle_ != INVALID_HANDLE_VALUE) {
                CloseHandle(handle_);
            }
            handle_ = other.handle_;
            other.handle_ = INVALID_HANDLE_VALUE;
        }
        return *this;
    }
    HANDLE get() const { return handle_; }

  private:
    HANDLE handle_;
};

struct WinFileEntry {
    DWORD attributes = 0;
    DWORD links = 0;
    DWORD volume = 0;
    std::uint64_t index = 0;
    std::uint64_t size = 0;
    FILETIME creation_time = {};
    FILETIME write_time = {};

    bool same_identity(const WinFileEntry& other) const {
        return volume == other.volume && index == other.index && links == other.links &&
               size == other.size && attributes == other.attributes &&
               CompareFileTime(&creation_time, &other.creation_time) == 0 &&
               CompareFileTime(&write_time, &other.write_time) == 0;
    }
};

bool win_read_entry(HANDLE handle, WinFileEntry* out) {
    BY_HANDLE_FILE_INFORMATION info = {};
    if (!GetFileInformationByHandle(handle, &info)) {
        return false;
    }
    out->attributes = info.dwFileAttributes;
    out->links = info.nNumberOfLinks;
    out->volume = info.dwVolumeSerialNumber;
    out->index = (static_cast<std::uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
    out->size = (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
    out->creation_time = info.ftCreationTime;
    out->write_time = info.ftLastWriteTime;
    return true;
}

std::wstring win_prefixed(const std::wstring& absolute) {
    if (absolute.rfind(L"\\\\?\\", 0) == 0) {
        return absolute;
    }
    if (absolute.size() >= 3 && absolute[1] == L':') {
        return L"\\\\?\\" + absolute;
    }
    if (absolute.rfind(L"\\\\", 0) == 0) {
        return L"\\\\?\\UNC" + absolute.substr(1);
    }
    return absolute;
}

bool win_current_user_sid(PSID* out) {
    HANDLE token = INVALID_HANDLE_VALUE;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return false;
    }
    DWORD needed = 0;
    (void)GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
    if (needed == 0) {
        CloseHandle(token);
        return false;
    }
    std::vector<unsigned char> buffer(needed);
    if (!GetTokenInformation(token, TokenUser, buffer.data(), needed, &needed)) {
        CloseHandle(token);
        return false;
    }
    CloseHandle(token);
    const TOKEN_USER* user = reinterpret_cast<const TOKEN_USER*>(buffer.data());
    const DWORD size = GetLengthSid(user->User.Sid);
    if (size == 0) {
        return false;
    }
    PSID copy = LocalAlloc(LPTR, size);
    if (copy == nullptr || !CopySid(size, copy, user->User.Sid)) {
        if (copy != nullptr) {
            LocalFree(copy);
        }
        return false;
    }
    *out = copy;
    return true;
}

bool win_token_contains_sid(PSID target) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return false;
    }
    DWORD needed = 0;
    (void)GetTokenInformation(token, TokenGroups, nullptr, 0, &needed);
    if (needed == 0) {
        CloseHandle(token);
        return false;
    }
    std::vector<unsigned char> buffer(needed);
    if (!GetTokenInformation(token, TokenGroups, buffer.data(), needed, &needed)) {
        CloseHandle(token);
        return false;
    }
    CloseHandle(token);
    const TOKEN_GROUPS* groups = reinterpret_cast<const TOKEN_GROUPS*>(buffer.data());
    for (DWORD i = 0; i < groups->GroupCount; ++i) {
        if ((groups->Groups[i].Attributes & SE_GROUP_ENABLED) != 0 &&
            EqualSid(groups->Groups[i].Sid, target)) {
            return true;
        }
    }
    return false;
}

class PlatformBindingScanner {
  public:
    struct DirHandle {
        ScopedWinHandle handle;
        std::wstring wide_path;
    };
    using EntryIdentity = WinFileEntry;

    explicit PlatformBindingScanner(const std::vector<BindingOwnerId>& allowed_uids)
        : allowed_uids_(allowed_uids) {}

    bool open_checked(const std::wstring& wide_path, bool require_directory, bool check_identity,
                      const WinFileEntry& expected, const std::string& display,
                      ScopedWinHandle* out_handle, WinFileEntry* out_entry,
                      std::string* error) const {
        if (allowed_uids_.empty()) {
            *error = display + " has no allowed owner set";
            return false;
        }
        const DWORD access =
            READ_CONTROL | (require_directory ? (FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES)
                                              : (FILE_READ_DATA | FILE_READ_ATTRIBUTES));
        const DWORD flags =
            FILE_FLAG_OPEN_REPARSE_POINT |
            (require_directory ? FILE_FLAG_BACKUP_SEMANTICS : FILE_FLAG_SEQUENTIAL_SCAN);
        ScopedWinHandle handle(CreateFileW(wide_path.c_str(), access,
                                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                           nullptr, OPEN_EXISTING, flags, nullptr));
        if (handle.get() == INVALID_HANDLE_VALUE) {
            *error = display + " cannot be opened";
            return false;
        }
        WinFileEntry opened = {};
        if (!win_read_entry(handle.get(), &opened)) {
            *error = display + " cannot be inspected";
            return false;
        }
        if ((opened.attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            *error = display + " is a reparse point (symlink/junction)";
            return false;
        }
        const bool is_directory = (opened.attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (require_directory ? !is_directory : is_directory) {
            *error = require_directory ? display + " is not a directory"
                                       : display + " is not a regular file";
            return false;
        }
        if (!require_directory && opened.links != 1) {
            *error = display + " is a hard link";
            return false;
        }
        if (check_identity && !expected.same_identity(opened)) {
            *error = display + " changed between scan and open";
            return false;
        }
        if (!validate_win32_no_non_owner_write_dacl(handle.get(), display, error)) {
            return false;
        }
        *out_handle = std::move(handle);
        *out_entry = opened;
        return true;
    }

    bool open_root(const std::string& root, DirHandle* out_dir, EntryIdentity* out_id,
                   std::string* error) {
        if (allowed_uids_.empty()) {
            *error = root + " has no allowed owner set";
            return false;
        }
        std::wstring input;
        if (!workerlet::win32::utf8_to_wide(root, &input) || input.empty()) {
            *error = "cannot encode path as UTF-8";
            return false;
        }
        const DWORD needed = GetFullPathNameW(input.c_str(), 0, nullptr, nullptr);
        if (needed == 0) {
            *error = root + " cannot be resolved to an absolute path";
            return false;
        }
        std::wstring absolute(needed, L'\0');
        const DWORD written = GetFullPathNameW(input.c_str(), needed, absolute.data(), nullptr);
        if (written == 0 || written >= needed) {
            *error = root + " cannot be resolved to an absolute path";
            return false;
        }
        absolute.resize(written);
        while (absolute.size() > 3 && (absolute.back() == L'\\' || absolute.back() == L'/')) {
            absolute.pop_back();
        }
        root_wide_ = win_prefixed(absolute);
        ScopedWinHandle handle;
        if (!open_checked(root_wide_, true, false, WinFileEntry{}, root, &handle, out_id, error)) {
            return false;
        }
        out_dir->handle = std::move(handle);
        out_dir->wide_path = root_wide_;
        return true;
    }

    bool enumerate_dir(const DirHandle& dir, const std::string& display,
                       std::vector<std::string>* out, std::string* error) const {
        const std::wstring search = dir.wide_path + L"\\*";
        WIN32_FIND_DATAW data = {};
        const HANDLE find = FindFirstFileW(search.c_str(), &data);
        if (find == INVALID_HANDLE_VALUE) {
            *error = display + " cannot be enumerated";
            return false;
        }
        out->clear();
        do {
            if (std::wcscmp(data.cFileName, L".") == 0 || std::wcscmp(data.cFileName, L"..") == 0) {
                continue;
            }
            std::string utf8_name;
            if (!workerlet::win32::wide_to_utf8(std::wstring(data.cFileName), &utf8_name)) {
                FindClose(find);
                *error = "cannot decode Windows path";
                return false;
            }
            out->push_back(std::move(utf8_name));
        } while (FindNextFileW(find, &data));
        const DWORD saved = GetLastError();
        FindClose(find);
        if (saved != ERROR_NO_MORE_FILES) {
            *error = display + " changed or failed during enumeration";
            return false;
        }
        std::sort(out->begin(), out->end());
        return true;
    }

    bool open_child_dir(const DirHandle& parent, const std::string& name,
                        const std::string& display, DirHandle* out_dir, EntryIdentity* out_id,
                        std::string* error) const {
        std::wstring wide_name;
        if (!workerlet::win32::utf8_to_wide(name, &wide_name)) {
            *error = "cannot encode path as UTF-8";
            return false;
        }
        const std::wstring child_wide = parent.wide_path + L"\\" + wide_name;
        ScopedWinHandle handle;
        if (!open_checked(child_wide, true, false, WinFileEntry{}, display, &handle, out_id,
                          error)) {
            return false;
        }
        out_dir->handle = std::move(handle);
        out_dir->wide_path = child_wide;
        return true;
    }

    bool inspect_child_file(const DirHandle& parent, const std::string& name,
                            const std::string& display, EntryIdentity* out_id,
                            std::uint64_t* out_size, std::string* error) const {
        std::wstring wide_name;
        if (!workerlet::win32::utf8_to_wide(name, &wide_name)) {
            *error = "cannot encode path as UTF-8";
            return false;
        }
        ScopedWinHandle handle;
        if (!open_checked(parent.wide_path + L"\\" + wide_name, false, false, WinFileEntry{},
                          display, &handle, out_id, error)) {
            return false;
        }
        *out_size = out_id->size;
        return true;
    }

    bool read_child_file(const DirHandle& parent, const std::string& name,
                         const std::string& display, std::size_t limit,
                         const EntryIdentity& expected, std::string* out,
                         std::string* error) const {
        std::wstring wide_name;
        if (!workerlet::win32::utf8_to_wide(name, &wide_name)) {
            *error = "cannot encode path as UTF-8";
            return false;
        }
        const std::wstring file_wide = parent.wide_path + L"\\" + wide_name;
        ScopedWinHandle handle;
        WinFileEntry opened = {};
        if (!open_checked(file_wide, false, true, expected, display, &handle, &opened, error)) {
            return false;
        }
        if (opened.size > limit) {
            *error = display + " exceeds the size limit";
            return false;
        }
        std::string content(static_cast<std::size_t>(opened.size), '\0');
        std::size_t offset = 0;
        while (offset < content.size()) {
            DWORD count = 0;
            if (!ReadFile(handle.get(), content.data() + offset,
                          static_cast<DWORD>(content.size() - offset), &count, nullptr) ||
                count == 0) {
                *error = display + " cannot be read";
                return false;
            }
            offset += count;
        }
        char extra = '\0';
        DWORD extra_count = 0;
        if (ReadFile(handle.get(), &extra, 1, &extra_count, nullptr) && extra_count != 0) {
            *error = display + " grew while being read";
            return false;
        }
        WinFileEntry after = {};
        if (!win_read_entry(handle.get(), &after) || !opened.same_identity(after)) {
            *error = display + " changed while being read";
            return false;
        }
        ScopedWinHandle final_handle;
        WinFileEntry final_entry = {};
        if (!open_checked(file_wide, false, true, opened, display, &final_handle, &final_entry,
                          error)) {
            return false;
        }
        *out = std::move(content);
        return true;
    }

    bool verify_child_dir_unchanged(const DirHandle& /*parent*/, const std::string& /*name*/,
                                    const DirHandle& child, const EntryIdentity& expected) const {
        ScopedWinHandle after_handle;
        WinFileEntry after_entry = {};
        std::string ignored;
        return open_checked(child.wide_path, true, true, expected, "", &after_handle, &after_entry,
                            &ignored);
    }

    bool verify_root_unchanged(const std::string& /*root*/, const EntryIdentity& expected) const {
        ScopedWinHandle after_handle;
        WinFileEntry after_entry = {};
        std::string ignored;
        return open_checked(root_wide_, true, true, expected, "", &after_handle, &after_entry,
                            &ignored);
    }

  private:
    const std::vector<BindingOwnerId>& allowed_uids_;
    std::wstring root_wide_;
};

#endif

bool run_binding_scan(const std::string& root, const std::vector<BindingOwnerId>& allowed_uids,
                      const BindingRegistryScanHook& hook, BindingRegistrySnapshot* out,
                      std::string* error) {
    if (out == nullptr || error == nullptr) {
        return false;
    }
    out->packages.clear();
    error->clear();

    PlatformBindingScanner scanner(allowed_uids);
    PlatformBindingScanner::DirHandle root_dir;
    PlatformBindingScanner::EntryIdentity root_id{};
    if (!scanner.open_root(root, &root_dir, &root_id, error)) {
        return false;
    }

    std::vector<std::string> entries;
    if (!scanner.enumerate_dir(root_dir, root, &entries, error)) {
        return false;
    }
    if (hook) {
        hook(BindingRegistryScanPhase::kRootEnumerated, {});
    }

    std::uint64_t total_source_bytes = 0;
    std::vector<BindingPackageSnapshot> packages;
    packages.reserve(entries.size());
    for (const std::string& name : entries) {
        const std::string package_path = root + "/" + name;
        if (!valid_binding_id(name)) {
            *error = package_path + " is not a valid binding package directory name";
            return false;
        }
        PlatformBindingScanner::DirHandle package_dir;
        PlatformBindingScanner::EntryIdentity package_id{};
        if (!scanner.open_child_dir(root_dir, name, package_path, &package_dir, &package_id,
                                    error)) {
            return false;
        }

        std::vector<std::string> files;
        if (!scanner.enumerate_dir(package_dir, package_path, &files, error)) {
            return false;
        }
        if (hook) {
            hook(BindingRegistryScanPhase::kPackageEnumerated, name);
        }
        static const std::vector<std::string> kExpectedFiles = {"index.js", "manifest.json"};
        if (files != kExpectedFiles) {
            for (const std::string& file : files) {
                if (file != "index.js" && file != "manifest.json") {
                    *error = package_path + "/" + file + " is an unexpected entry";
                    return false;
                }
            }
            const bool has_manifest =
                std::binary_search(files.begin(), files.end(), std::string("manifest.json"));
            *error = has_manifest ? package_path + "/index.js is missing"
                                  : package_path + "/manifest.json is missing";
            return false;
        }

        PlatformBindingScanner::EntryIdentity manifest_id{};
        PlatformBindingScanner::EntryIdentity source_id{};
        std::uint64_t manifest_size = 0;
        std::uint64_t source_size = 0;
        if (!scanner.inspect_child_file(package_dir, "manifest.json",
                                        package_path + "/manifest.json", &manifest_id,
                                        &manifest_size, error) ||
            !scanner.inspect_child_file(package_dir, "index.js", package_path + "/index.js",
                                        &source_id, &source_size, error)) {
            return false;
        }
        if (manifest_size > kMaxBindingManifestBytes) {
            *error = package_path + "/manifest.json exceeds the size limit";
            return false;
        }
        if (source_size > kMaxBindingSourceBytes) {
            *error = package_path + "/index.js exceeds the size limit";
            return false;
        }
        if (source_size > kMaxBindingGenerationSourceBytes - total_source_bytes) {
            *error = root + " exceeds the aggregate source size limit";
            return false;
        }

        BindingPackageSnapshot snapshot;
        snapshot.id = name;
        if (!scanner.read_child_file(package_dir, "manifest.json", package_path + "/manifest.json",
                                     kMaxBindingManifestBytes, manifest_id, &snapshot.manifest_json,
                                     error) ||
            !scanner.read_child_file(package_dir, "index.js", package_path + "/index.js",
                                     kMaxBindingSourceBytes, source_id, &snapshot.source, error)) {
            return false;
        }
        total_source_bytes += source_size;

        std::vector<std::string> files_after;
        if (!scanner.enumerate_dir(package_dir, package_path, &files_after, error) ||
            files_after != files ||
            !scanner.verify_child_dir_unchanged(root_dir, name, package_dir, package_id)) {
            *error = package_path + " changed during scan";
            return false;
        }

        const ConfigValidationResult validation = validate_binding_manifest(snapshot.manifest_json);
        if (!validation.ok) {
            *error = package_path +
                     "/manifest.json is not a valid binding manifest: " + validation.error.message;
            return false;
        }
        snapshot.manifest_digest = compute_binding_manifest_digest(snapshot.manifest_json);
        snapshot.source_digest = sha256_hex(std::string_view(snapshot.source));
        packages.push_back(std::move(snapshot));
    }

    std::vector<std::string> entries_after;
    if (!scanner.enumerate_dir(root_dir, root, &entries_after, error) || entries_after != entries ||
        !scanner.verify_root_unchanged(root, root_id)) {
        *error = root + " changed during scan";
        return false;
    }

    std::sort(packages.begin(), packages.end(),
              [](const BindingPackageSnapshot& left, const BindingPackageSnapshot& right) {
                  return left.id < right.id;
              });
    out->packages = std::move(packages);
    return true;
}

} // namespace

#if defined(_WIN32)
bool binding_owner_is_trusted(const void* owner_sid) {
    if (owner_sid == nullptr) {
        return false;
    }
    PSID owner = const_cast<PSID>(owner_sid);
    PSID current_user = nullptr;
    if (!win_current_user_sid(&current_user)) {
        return false;
    }
    const bool is_privileged = IsWellKnownSid(owner, WinLocalSystemSid) != 0 ||
                               IsWellKnownSid(owner, WinBuiltinAdministratorsSid) != 0;
    const bool trusted =
        EqualSid(owner, current_user) || (is_privileged && win_token_contains_sid(owner));
    LocalFree(current_user);
    return trusted;
}
#endif

bool scan_bindings_root(const std::string& root, const std::vector<BindingOwnerId>& allowed_uids,
                        BindingRegistrySnapshot* out, std::string* error) {
    return scan_bindings_root_with_test_hook(root, allowed_uids, {}, out, error);
}

bool scan_bindings_root_with_test_hook(const std::string& root,
                                       const std::vector<BindingOwnerId>& allowed_uids,
                                       const BindingRegistryScanHook& hook,
                                       BindingRegistrySnapshot* out, std::string* error) {
    const bool ok = run_binding_scan(root, allowed_uids, hook, out, error);
#if defined(_WIN32)
    if (!ok && error != nullptr && error->empty()) {
        *error = root + " rejected by the Windows registry scanner (code=" +
                 std::to_string(GetLastError()) + ")";
    }
#endif
    return ok;
}

} // namespace workerlet::host
