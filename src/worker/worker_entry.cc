#include "common/win32_compat.h"
#include "worker/worker_runtime.h"

#if defined(_WIN32)
#include <cstdio>
#include <string>
#include <vector>
#endif

int main(int argc, char** argv) {
#if defined(_WIN32)
    (void)argc;
    (void)argv;
    std::vector<std::string> utf8_storage;
    std::vector<char*> utf8_argv;
    if (!workerlet::win32::parse_wide_command_line_utf8(&utf8_storage, &utf8_argv)) {
        std::fputs("workerlet-core: invalid UTF-16 command line\n", stderr);
        return 2;
    }
    return workerlet_worker_main(static_cast<int>(utf8_storage.size()), &utf8_argv[0], nullptr);
#else
    return workerlet_worker_main(argc, argv, nullptr);
#endif
}
