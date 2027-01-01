// C++11-compatible cross-platform sandbox test helpers (Linux, macOS, Windows):
// - canonicalize_test_path: resolves macOS /tmp|/var|/etc symlinks via realpath
//   and Windows 8.3 short paths (e.g. RUNNER~1) via GetLongPathNameW with '/'
//   separators and uppercase ASCII drive letter.
// - make_unique_test_dir / remove_test_tree: per-test isolated directories that
//   never follow NTFS junctions or POSIX symlinks during cleanup.
// - grant_win32_low_il_writable_dir: stamps SACL Low Mandatory Integrity Label
//   S:(ML;OICI;NW;;;LW) (optional, for negative tests) and DACL GENERIC_ALL for
//   CurrentUser + current LogonSID (SE_GROUP_LOGON_ID) on Windows.
// - create_win32_directory_junction: unprivileged NTFS directory junction
//   (IO_REPARSE_TAG_MOUNT_POINT) requiring zero elevation or Developer Mode.

#ifndef WORKERLET_TESTS_WIN32_SANDBOX_TEST_HELPERS_H
#define WORKERLET_TESTS_WIN32_SANDBOX_TEST_HELPERS_H

#include "common/win32_compat.h"

#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <cwchar>
#include <aclapi.h>
#include <sddl.h>
#include <winioctl.h>
#ifndef IO_REPARSE_TAG_MOUNT_POINT
#define IO_REPARSE_TAG_MOUNT_POINT (0xA0000003L)
#endif
#else
#include <dirent.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace workerlet_sandbox_test {

inline std::string canonicalize_test_path(const std::string& raw) {
    if (raw.empty()) {
        return raw;
    }
#if defined(_WIN32)
    std::wstring wide;
    if (!workerlet::win32::utf8_to_wide(raw, &wide)) {
        return raw;
    }
    for (size_t i = 0; i < wide.size(); ++i) {
        if (wide[i] == L'/') {
            wide[i] = L'\\';
        }
    }
    const DWORD full_needed = GetFullPathNameW(wide.c_str(), 0, NULL, NULL);
    if (full_needed == 0) {
        return raw;
    }
    std::wstring full(full_needed, L'\0');
    const DWORD full_written = GetFullPathNameW(wide.c_str(), full_needed, &full[0], NULL);
    if (full_written == 0 || full_written >= full_needed) {
        return raw;
    }
    full.resize(full_written);

    const DWORD long_needed = GetLongPathNameW(full.c_str(), NULL, 0);
    if (long_needed > 0) {
        std::wstring long_path(long_needed, L'\0');
        const DWORD long_written = GetLongPathNameW(full.c_str(), &long_path[0], long_needed);
        if (long_written > 0 && long_written < long_needed) {
            long_path.resize(long_written);
            full.swap(long_path);
        }
    }
    if (full.compare(0, 4, L"\\\\?\\") == 0) {
        full.erase(0, 4);
    }
    while (full.size() > 3 && full[full.size() - 1] == L'\\') {
        full.pop_back();
    }
    const int utf8_needed = WideCharToMultiByte(CP_UTF8, 0, full.c_str(), -1, NULL, 0, NULL, NULL);
    if (utf8_needed <= 1) {
        return raw;
    }
    std::string out(static_cast<size_t>(utf8_needed), '\0');
    if (WideCharToMultiByte(CP_UTF8, 0, full.c_str(), -1, &out[0], utf8_needed, NULL, NULL) !=
        utf8_needed) {
        return raw;
    }
    out.pop_back();
    for (size_t i = 0; i < out.size(); ++i) {
        if (out[i] == '\\') {
            out[i] = '/';
        }
    }
    if (out.size() >= 2 && out[1] == ':' && std::isalpha(static_cast<unsigned char>(out[0])) != 0) {
        out[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(out[0])));
    }
    return out;
#else
    char resolved[PATH_MAX];
    if (realpath(raw.c_str(), resolved) != NULL) {
        return std::string(resolved);
    }
    return raw;
#endif
}

inline std::string make_unique_test_dir(const char* prefix) {
    static std::atomic<uint64_t> counter(0);
#if defined(_WIN32)
    wchar_t temp_w[MAX_PATH] = {};
    const DWORD temp_len = GetTempPathW(MAX_PATH, temp_w);
    if (temp_len == 0 || temp_len >= MAX_PATH) {
        return std::string();
    }
    std::wstring base_w(temp_w, temp_len);
    const DWORD long_len = GetLongPathNameW(base_w.c_str(), NULL, 0);
    if (long_len > 0) {
        std::wstring long_w(long_len, L'\0');
        const DWORD w = GetLongPathNameW(base_w.c_str(), &long_w[0], long_len);
        if (w > 0 && w < long_len) {
            long_w.resize(w);
            base_w.swap(long_w);
        }
    }
    while (!base_w.empty() &&
           (base_w[base_w.size() - 1] == L'\\' || base_w[base_w.size() - 1] == L'/')) {
        base_w.pop_back();
    }
    const DWORD pid = GetCurrentProcessId();
    std::wstring prefix_w;
    if (!workerlet::win32::utf8_to_wide(prefix ? prefix : "workerlet-test", &prefix_w)) {
        return std::string();
    }
    for (int attempt = 0; attempt < 256; ++attempt) {
        const uint64_t seq = counter.fetch_add(1, std::memory_order_relaxed);
        const std::wstring candidate =
            base_w + L"\\" + prefix_w + L"-" + std::to_wstring(pid) + L"-" + std::to_wstring(seq);
        if (CreateDirectoryW(candidate.c_str(), NULL) != FALSE) {
            const int utf8_needed =
                WideCharToMultiByte(CP_UTF8, 0, candidate.c_str(), -1, NULL, 0, NULL, NULL);
            if (utf8_needed <= 1) {
                RemoveDirectoryW(candidate.c_str());
                return std::string();
            }
            std::string utf8(static_cast<size_t>(utf8_needed), '\0');
            if (WideCharToMultiByte(CP_UTF8, 0, candidate.c_str(), -1, &utf8[0], utf8_needed, NULL,
                                    NULL) != utf8_needed) {
                RemoveDirectoryW(candidate.c_str());
                return std::string();
            }
            utf8.pop_back();
            return canonicalize_test_path(utf8);
        }
    }
    return std::string();
#else
    const std::string base = canonicalize_test_path("/tmp");
    const long long pid = static_cast<long long>(getpid());
    const std::string pfx = prefix ? prefix : "workerlet-test";
    for (int attempt = 0; attempt < 256; ++attempt) {
        const uint64_t seq = counter.fetch_add(1, std::memory_order_relaxed);
        const std::string candidate =
            base + "/" + pfx + "-" + std::to_string(pid) + "-" + std::to_string(seq);
        if (mkdir(candidate.c_str(), 0700) == 0) {
            return canonicalize_test_path(candidate);
        }
    }
    return std::string();
#endif
}

inline bool make_test_subdir(const std::string& path) {
#if defined(_WIN32)
    std::wstring wide;
    if (!workerlet::win32::utf8_to_wide(path, &wide)) {
        return false;
    }
    for (size_t i = 0; i < wide.size(); ++i) {
        if (wide[i] == L'/') {
            wide[i] = L'\\';
        }
    }
    if (CreateDirectoryW(wide.c_str(), NULL) != FALSE) {
        return true;
    }
    return GetLastError() == ERROR_ALREADY_EXISTS;
#else
    if (mkdir(path.c_str(), 0700) == 0) {
        return true;
    }
    return errno == EEXIST;
#endif
}

#if defined(_WIN32)
inline void remove_test_tree_wide(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        return;
    }
    if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            RemoveDirectoryW(path.c_str());
        } else {
            DeleteFileW(path.c_str());
        }
        return;
    }
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(path.c_str());
        return;
    }
    WIN32_FIND_DATAW fd;
    std::memset(&fd, 0, sizeof(fd));
    const std::wstring pattern = path + L"\\*";
    HANDLE find = FindFirstFileW(pattern.c_str(), &fd);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (std::wcscmp(fd.cFileName, L".") == 0 || std::wcscmp(fd.cFileName, L"..") == 0) {
                continue;
            }
            remove_test_tree_wide(path + L"\\" + fd.cFileName);
        } while (FindNextFileW(find, &fd) != FALSE);
        FindClose(find);
    }
    RemoveDirectoryW(path.c_str());
}
#endif

inline void remove_test_tree(const std::string& path) {
    if (path.empty()) {
        return;
    }
#if defined(_WIN32)
    std::wstring wide;
    if (!workerlet::win32::utf8_to_wide(path, &wide)) {
        return;
    }
    for (size_t i = 0; i < wide.size(); ++i) {
        if (wide[i] == L'/') {
            wide[i] = L'\\';
        }
    }
    remove_test_tree_wide(wide);
#else
    struct stat st;
    std::memset(&st, 0, sizeof(st));
    if (lstat(path.c_str(), &st) != 0) {
        return;
    }
    if (!S_ISDIR(st.st_mode)) {
        (void)unlink(path.c_str());
        return;
    }
    DIR* dir = opendir(path.c_str());
    if (dir != NULL) {
        for (;;) {
            struct dirent* entry = readdir(dir);
            if (entry == NULL) {
                break;
            }
            if (std::strcmp(entry->d_name, ".") == 0 || std::strcmp(entry->d_name, "..") == 0) {
                continue;
            }
            remove_test_tree(path + "/" + entry->d_name);
        }
        closedir(dir);
    }
    (void)rmdir(path.c_str());
#endif
}

#if defined(_WIN32)

// Grants GENERIC_ALL (inherited to sub-containers and objects) for CurrentUser
// and the current session's LogonSID, and optionally stamps Low Mandatory
// Integrity Label S:(ML;OICI;NW;;;LW). Passing set_low_il_sacl=false is useful
// for negative controls verifying fail-closed startup without Low-IL SACL.
inline bool grant_win32_low_il_writable_dir(const std::string& utf8_dir,
                                            bool set_low_il_sacl = true) {
    std::wstring wide_dir;
    if (!workerlet::win32::utf8_to_wide(utf8_dir, &wide_dir) || wide_dir.empty()) {
        return false;
    }
    for (size_t i = 0; i < wide_dir.size(); ++i) {
        if (wide_dir[i] == L'/') {
            wide_dir[i] = L'\\';
        }
    }

    HANDLE tok = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
        return false;
    }
    DWORD user_len = 0;
    (void)GetTokenInformation(tok, TokenUser, NULL, 0, &user_len);
    std::vector<BYTE> user_buf(user_len);
    if (user_len == 0 ||
        !GetTokenInformation(tok, TokenUser, user_buf.data(), user_len, &user_len)) {
        CloseHandle(tok);
        return false;
    }
    TOKEN_USER* tu = reinterpret_cast<TOKEN_USER*>(user_buf.data());

    DWORD grp_len = 0;
    (void)GetTokenInformation(tok, TokenGroups, NULL, 0, &grp_len);
    std::vector<BYTE> grp_buf(grp_len);
    PSID logon_sid = NULL;
    if (grp_len > 0 && GetTokenInformation(tok, TokenGroups, grp_buf.data(), grp_len, &grp_len)) {
        TOKEN_GROUPS* tg = reinterpret_cast<TOKEN_GROUPS*>(grp_buf.data());
        for (DWORD i = 0; i < tg->GroupCount; ++i) {
            if ((tg->Groups[i].Attributes & SE_GROUP_LOGON_ID) != 0) {
                logon_sid = tg->Groups[i].Sid;
                break;
            }
        }
    }
    CloseHandle(tok);

    PACL old_dacl = NULL;
    PSECURITY_DESCRIPTOR dacl_sd = NULL;
    if (GetNamedSecurityInfoW(wide_dir.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL,
                              NULL, &old_dacl, NULL, &dacl_sd) != ERROR_SUCCESS) {
        return false;
    }

    EXPLICIT_ACCESSW eas[2];
    std::memset(eas, 0, sizeof(eas));
    ULONG ea_count = 0;

    eas[ea_count].grfAccessPermissions = GENERIC_ALL;
    eas[ea_count].grfAccessMode = GRANT_ACCESS;
    eas[ea_count].grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
    eas[ea_count].Trustee.TrusteeForm = TRUSTEE_IS_SID;
    eas[ea_count].Trustee.TrusteeType = TRUSTEE_IS_USER;
    eas[ea_count].Trustee.ptstrName = reinterpret_cast<LPWSTR>(tu->User.Sid);
    ++ea_count;

    if (logon_sid != NULL) {
        eas[ea_count].grfAccessPermissions = GENERIC_ALL;
        eas[ea_count].grfAccessMode = GRANT_ACCESS;
        eas[ea_count].grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
        eas[ea_count].Trustee.TrusteeForm = TRUSTEE_IS_SID;
        eas[ea_count].Trustee.TrusteeType = TRUSTEE_IS_GROUP;
        eas[ea_count].Trustee.ptstrName = reinterpret_cast<LPWSTR>(logon_sid);
        ++ea_count;
    }

    PACL new_dacl = NULL;
    const DWORD acl_rc = SetEntriesInAclW(ea_count, eas, old_dacl, &new_dacl);
    if (dacl_sd != NULL) {
        LocalFree(dacl_sd);
    }
    if (acl_rc != ERROR_SUCCESS || new_dacl == NULL) {
        return false;
    }
    const DWORD dacl_apply_rc = SetNamedSecurityInfoW(
        &wide_dir[0], SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, new_dacl, NULL);
    LocalFree(new_dacl);
    if (dacl_apply_rc != ERROR_SUCCESS) {
        return false;
    }

    if (!set_low_il_sacl) {
        return true;
    }

    PSECURITY_DESCRIPTOR label_sd = NULL;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"S:(ML;OICI;NW;;;LW)",
                                                              SDDL_REVISION_1, &label_sd, NULL)) {
        return false;
    }
    BOOL sacl_present = FALSE;
    BOOL sacl_defaulted = FALSE;
    PACL sacl = NULL;
    bool sacl_ok = false;
    if (GetSecurityDescriptorSacl(label_sd, &sacl_present, &sacl, &sacl_defaulted) &&
        sacl_present && sacl != NULL) {
        const DWORD sacl_rc = SetNamedSecurityInfoW(
            &wide_dir[0], SE_FILE_OBJECT, LABEL_SECURITY_INFORMATION, NULL, NULL, NULL, sacl);
        sacl_ok = (sacl_rc == ERROR_SUCCESS);
    }
    LocalFree(label_sd);
    return sacl_ok;
}

// Creates an unprivileged NTFS directory junction (IO_REPARSE_TAG_MOUNT_POINT).
// Does not require Administrator privileges or Windows Developer Mode.
inline bool create_win32_directory_junction(const std::string& link_utf8,
                                            const std::string& target_utf8) {
    std::wstring wide_link;
    std::wstring wide_target;
    if (!workerlet::win32::utf8_to_wide(link_utf8, &wide_link) ||
        !workerlet::win32::utf8_to_wide(target_utf8, &wide_target)) {
        return false;
    }
    for (size_t i = 0; i < wide_link.size(); ++i) {
        if (wide_link[i] == L'/') {
            wide_link[i] = L'\\';
        }
    }
    for (size_t i = 0; i < wide_target.size(); ++i) {
        if (wide_target[i] == L'/') {
            wide_target[i] = L'\\';
        }
    }
    const DWORD full_needed = GetFullPathNameW(wide_target.c_str(), 0, NULL, NULL);
    if (full_needed == 0) {
        return false;
    }
    std::wstring full_target(full_needed, L'\0');
    const DWORD full_written =
        GetFullPathNameW(wide_target.c_str(), full_needed, &full_target[0], NULL);
    if (full_written == 0 || full_written >= full_needed) {
        return false;
    }
    full_target.resize(full_written);
    if (full_target.compare(0, 4, L"\\\\?\\") == 0) {
        full_target.erase(0, 4);
    }
    while (full_target.size() > 3 && full_target[full_target.size() - 1] == L'\\') {
        full_target.pop_back();
    }

    if (!CreateDirectoryW(wide_link.c_str(), NULL)) {
        return false;
    }
    const HANDLE h = CreateFileW(
        wide_link.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        RemoveDirectoryW(wide_link.c_str());
        return false;
    }

    const std::wstring substitute = L"\\??\\" + full_target;
    const std::wstring& print_name = full_target;
    const size_t sub_bytes = substitute.size() * sizeof(wchar_t);
    const size_t print_bytes = print_name.size() * sizeof(wchar_t);
    const size_t path_bytes = sub_bytes + sizeof(wchar_t) + print_bytes + sizeof(wchar_t);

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

    std::vector<uint8_t> buffer(sizeof(MountPointHeader) + path_bytes, 0);
    MountPointHeader* hdr = reinterpret_cast<MountPointHeader*>(buffer.data());
    hdr->ReparseTag = static_cast<DWORD>(IO_REPARSE_TAG_MOUNT_POINT);
    hdr->ReparseDataLength = static_cast<WORD>(8U + path_bytes);
    hdr->Reserved = 0;
    hdr->SubstituteNameOffset = 0;
    hdr->SubstituteNameLength = static_cast<WORD>(sub_bytes);
    hdr->PrintNameOffset = static_cast<WORD>(sub_bytes + sizeof(wchar_t));
    hdr->PrintNameLength = static_cast<WORD>(print_bytes);

    uint8_t* path_dst = buffer.data() + sizeof(MountPointHeader);
    std::memcpy(path_dst, substitute.data(), sub_bytes);
    std::memcpy(path_dst + hdr->PrintNameOffset, print_name.data(), print_bytes);

    DWORD bytes_returned = 0;
    const BOOL ok =
        DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, buffer.data(),
                        static_cast<DWORD>(buffer.size()), NULL, 0, &bytes_returned, NULL);
    CloseHandle(h);
    if (!ok) {
        RemoveDirectoryW(wide_link.c_str());
        return false;
    }
    return true;
}

#endif // defined(_WIN32)

} // namespace workerlet_sandbox_test

#endif // WORKERLET_TESTS_WIN32_SANDBOX_TEST_HELPERS_H
