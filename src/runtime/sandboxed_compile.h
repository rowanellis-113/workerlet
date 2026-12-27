#ifndef WORKERLET_RUNTIME_SANDBOXED_COMPILE_H
#define WORKERLET_RUNTIME_SANDBOXED_COMPILE_H

#include "workerlet/runtime.h"

#include <atomic>
#include <string>

namespace workerlet {

// Configures an optional Host-owned 0700 temp directory for transient unlinked
// read-only source files on POSIX platforms where memfd is unavailable (such as
// macOS under launchd without TMPDIR). Pass an empty string to restore the
// default TMPDIR / /tmp fallback.
void set_immutable_source_temp_dir(std::string dir);

// Host shutdown must interrupt both pipe I/O and the wait for process exit.
workerlet_result compile_module_bytecode(const workerlet_compile_options* options,
                                         const uint8_t* source, size_t source_size,
                                         workerlet_compile_result* out_result,
                                         const std::atomic<bool>* stop_requested);

} // namespace workerlet

#endif
