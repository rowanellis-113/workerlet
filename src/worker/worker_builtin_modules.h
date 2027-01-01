#ifndef WORKERLET_WORKER_BUILTIN_MODULES_H
#define WORKERLET_WORKER_BUILTIN_MODULES_H

#include <cstddef>
#include <map>
#include <set>
#include <string>

namespace workerlet {
namespace worker {

struct StorageNamespace {
    std::map<std::string, std::string> entries;
    size_t bytes;

    StorageNamespace() : bytes(0) {}
};

struct WorkerBuiltinModuleState {
    std::map<std::string, StorageNamespace> storage;
    std::set<std::string> storage_allow_audited;
    std::set<std::string> stdio_allow_audited;
    std::set<std::string> fs_allow_audited;
    std::string denied_module;
    std::string module_error;
};

} // namespace worker
} // namespace workerlet

#endif // WORKERLET_WORKER_BUILTIN_MODULES_H
