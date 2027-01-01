#ifndef WORKERLET_COMMON_SANDBOX_WIN32_TOKEN_H
#define WORKERLET_COMMON_SANDBOX_WIN32_TOKEN_H

#if defined(_WIN32)

#include "common/win32_compat.h"
#include <cstdint>
#include <string>
#include <windows.h>

namespace workerlet {
namespace win32_sandbox {

struct StrictTokenOptions {
    bool keep_current_user = false;
    bool low_integrity_for_write = false;
};

// Creates a finalized Primary Token for CreateProcessAsUserW:
// - Disables Administrators and privileged groups (and CurrentUser when
//   !keep_current_user), always populating restricting SIDs ({Everyone,
//   BUILTIN\Users, LogonSID}, plus CurrentUser when keep_current_user is true)
//   so IsTokenRestricted() is always true and SeAccessCheck enforces the
//   double-DACL check.
// - Strips privileged capabilities via DISABLE_MAX_PRIVILEGE (leaving only
//   SeChangeNotifyPrivilege for DLL loader traversal).
// - Sets TokenIntegrityLevel to Low (S-1-16-4096).
bool create_strict_primary_token(const StrictTokenOptions& options, HANDLE* out_token,
                                 std::string* error);

// Creates a Nested Job Object enforcing ActiveProcessLimit=1,
// DIE_ON_UNHANDLED_EXCEPTION, all 8 JOB_OBJECT_UILIMIT_* restrictions,
// optional KILL_ON_JOB_CLOSE, and optional PROCESS_MEMORY limit.
bool create_strict_job_object(uint64_t memory_limit_bytes, bool kill_on_job_close, HANDLE* out_job,
                              std::string* error, bool apply_ui_restrictions = true);

// Inspects the current process token (TOKEN_QUERY only — succeeds even at
// Untrusted IL).
bool query_current_token_state(bool* out_is_restricted, DWORD* out_integrity_rid,
                               DWORD* out_privilege_count, std::string* error);

// Returns true when `path` resides under a CurrentUser-only DACL (such as
// %USERPROFILE%) that requires keep_current_user on Windows.
bool path_requires_current_user_read(const std::string& path);

// Verifies that `path` exists and neither it nor any of its ancestor
// components is a symlink or reparse point (FILE_ATTRIBUTE_REPARSE_POINT).
bool target_has_no_reparse_ancestors(const std::string& path, std::string* error);

// Checks whether a write target carries a Low (or lower) Mandatory Integrity
// Label (S:(ML;;NW;;;LW)) so Low-IL strict workers can write inside it.
bool target_allows_low_integrity_write(const std::string& dir_path, std::string* error);

} // namespace win32_sandbox
} // namespace workerlet

#endif // defined(_WIN32)

#endif
