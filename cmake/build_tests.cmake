# Top-level test suite entrypoint (Stage 7.4.1 S-01).
if(BUILD_TESTING)
    include("${CMAKE_CURRENT_LIST_DIR}/WorkerletTestHelpers.cmake")
    include("${CMAKE_CURRENT_LIST_DIR}/tests/runtime.cmake")
    include("${CMAKE_CURRENT_LIST_DIR}/tests/worker.cmake")
    include("${CMAKE_CURRENT_LIST_DIR}/tests/host.cmake")
    include("${CMAKE_CURRENT_LIST_DIR}/tests/package.cmake")

    # Allocation rollback/admission tests replace global new/delete; Clang's
    # static TSan C++ runtime defines those symbols strongly, so link shared
    # TSan runtime for those test binaries only.
    if(WORKERLET_ENABLE_TSAN AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CXX_COMPILER_ID STREQUAL
        "Clang")
        execute_process(COMMAND "${CMAKE_CXX_COMPILER}" -print-runtime-dir RESULT_VARIABLE
            _workerlet_allocation_tsan_result OUTPUT_VARIABLE _workerlet_allocation_tsan_dir
            ERROR_VARIABLE _workerlet_allocation_tsan_error OUTPUT_STRIP_TRAILING_WHITESPACE)
        file(GLOB _workerlet_allocation_tsan_shared
            "${_workerlet_allocation_tsan_dir}/libclang_rt.tsan*.so")
        if(NOT _workerlet_allocation_tsan_result STREQUAL "0" OR NOT _workerlet_allocation_tsan_shared)
            message(FATAL_ERROR "Allocation tests require Clang's shared TSan runtime: "
                "${_workerlet_allocation_tsan_error}")
        endif()
        foreach(_workerlet_allocation_test IN ITEMS test-channel-io test-host-single-worker-lifecycle
            test-host-static-pool-adoption test-host-external-drain test-worker-spawn-rollback)
            if(TARGET "${_workerlet_allocation_test}")
                target_link_options("${_workerlet_allocation_test}" PRIVATE -shared-libsan)
                set_property(TARGET "${_workerlet_allocation_test}" APPEND PROPERTY BUILD_RPATH
                    "${_workerlet_allocation_tsan_dir}")
            endif()
        endforeach()
    endif()
endif()
