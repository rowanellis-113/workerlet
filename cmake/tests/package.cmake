# workerlet package test suite (Stage 7.4.1 S-01).
workerlet_register_test(package_platform_naming TIMEOUT 10 LABELS "build;package;architecture" COMMAND
    "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_package_platform.cmake")
workerlet_add_cc_test(test-bytecode-publish CXX_STD 20 SOURCES tests/test_bytecode_publish.cc INCLUDES
    tools)
workerlet_register_test(bytecode_publish_operations TIMEOUT 10 LABELS "compiler;bytecode;filesystem"
    COMMAND test-bytecode-publish)
if(TARGET workerlet-compile)
    workerlet_register_test(bytecode_output_publication TIMEOUT 60 LABELS "compiler;bytecode;filesystem"
        COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_bytecode_output_publication.py" --compiler
        "$<TARGET_FILE:workerlet-compile>")
    workerlet_register_test(txiki_upgrade_report_contract_controls TIMEOUT 30 LABELS
        "build;provenance;negative-controls" COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_txiki_upgrade_report.py")
endif()
workerlet_register_test(txiki_upgrade_report_generator_controls TIMEOUT 30 LABELS
    "build;provenance;negative-controls" COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_generate_txiki_upgrade_report.py")
workerlet_register_test(source_mirror_read_only_verify TIMEOUT 30 LABELS
    "build;provenance;negative-controls" COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_verify_source_mirror.py")
workerlet_register_test(release_package_architecture_controls TIMEOUT 10 LABELS
    "build;package;architecture;negative-controls" COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_release_package_architecture.py")
workerlet_register_test(package_sbom_unit_controls TIMEOUT 30 LABELS
    "build;package;provenance;negative-controls" COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_package_sbom.py")
workerlet_register_test(release_package_provider_controls TIMEOUT 60 LABELS
    "build;package;provenance;negative-controls" COMMAND "${CMAKE_COMMAND}" -E env
    "WORKERLET_CMAKE_EXECUTABLE=${CMAKE_COMMAND}" "WORKERLET_TEST_GENERATOR=${CMAKE_GENERATOR}"
    "WORKERLET_TEST_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}" "${WORKERLET_PYTHON3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_release_package_providers.py")
if(MSVC AND CMAKE_GENERATOR MATCHES "Ninja")
    workerlet_register_test(msvc_header_dependencies TIMEOUT 60 LABELS "build;windows" COMMAND
        "${CMAKE_COMMAND}"
        "-DWORKERLET_PREFIX_MODULE=${CMAKE_CURRENT_SOURCE_DIR}/cmake/msvc_dependency_prefix.cmake"
        "-DWORKERLET_PREFIX_TEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/msvc-header-dependency-tests"
        "-DWORKERLET_PREFIX_C_COMPILER=${CMAKE_C_COMPILER}"
        "-DWORKERLET_PREFIX_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
        "-DWORKERLET_PREFIX_NINJA=${CMAKE_MAKE_PROGRAM}" -P
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/TestMsvcDependencyPrefix.cmake")
    workerlet_register_test(msvc_header_dependency_encodings TIMEOUT 150 LABELS "build;windows;contract"
        COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_msvc_header_dependency_encodings.py" --cmake
        "${CMAKE_COMMAND}" --prefix-module
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/msvc_dependency_prefix.cmake" --fixture-script
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/TestMsvcDependencyPrefix.cmake" --test-root
        "${CMAKE_CURRENT_BINARY_DIR}/mhd" --c-compiler "${CMAKE_C_COMPILER}" --cxx-compiler
        "${CMAKE_CXX_COMPILER}" --ninja "${CMAKE_MAKE_PROGRAM}")
endif()
if(WORKERLET_BUILD_WORKER)
    set(_workerlet_product_name_args "-DWORKERLET_WORKER=$<TARGET_FILE:workerlet-core>"
        "-DWORKERLET_RUNTIME_ARCHIVE=$<TARGET_FILE:workerlet_runtime>")
    if(TARGET workerlet)
        list(APPEND _workerlet_product_name_args "-DWORKERLET_HOST=$<TARGET_FILE:workerlet>")
    endif()
    if(TARGET workerlet-compile)
        list(APPEND _workerlet_product_name_args "-DWORKERLET_COMPILE=$<TARGET_FILE:workerlet-compile>")
    endif()
    workerlet_register_test(workerlet_product_artifact_names COMMAND "${CMAKE_COMMAND}"
        ${_workerlet_product_name_args} -P
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/test-workerlet-product-names.cmake")
endif()
if(WORKERLET_BUILD_WORKER)
    workerlet_register_test(worker_build_identity_matrix TIMEOUT 300 COMMAND "${CMAKE_COMMAND}"
        "-DWORKERLET_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DWORKERLET_CMAKE_COMMAND=${CMAKE_COMMAND}"
        "-DWORKERLET_MATRIX_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/identity-matrix" -P
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_build_identity_matrix.cmake")
    workerlet_register_test(worker_build_identity_git_refresh TIMEOUT 60 COMMAND "${CMAKE_COMMAND}"
        "-DWORKERLET_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DWORKERLET_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/identity-git-refresh"
        "-DWORKERLET_TEST_GENERATOR=${CMAKE_GENERATOR}"
        "-DWORKERLET_TEST_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}" -P
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_build_identity_git_refresh.cmake")
    if(TARGET workerlet-core)
        if(TARGET workerlet)
            set(WORKERLET_HOST_TARGET_PRESENT ON)
        else()
            set(WORKERLET_HOST_TARGET_PRESENT OFF)
        endif()
        workerlet_register_test(package_freshness_controls TIMEOUT 120 LABELS "package;contract" COMMAND
            "${CMAKE_COMMAND}" "-DWORKERLET_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DWORKERLET_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/package-freshness-controls"
            "-DWORKERLET_TEST_GENERATOR=${CMAKE_GENERATOR}"
            "-DWORKERLET_TEST_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}" -P
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_package_freshness_controls.cmake")
        workerlet_register_test(package_reproducibility_controls TIMEOUT 30 LABELS "package;contract"
            COMMAND "${CMAKE_COMMAND}" "-DWORKERLET_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DWORKERLET_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/package-comparison-controls"
            "-DWORKERLET_PYTHON3_EXECUTABLE=${WORKERLET_PYTHON3_EXECUTABLE}" -P
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_package_repro_controls.cmake")
        workerlet_register_test(worker_install_tree TIMEOUT 300 COMMAND "${CMAKE_COMMAND}"
            "-DWORKERLET_BUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
            "-DWORKERLET_PREFIX=${CMAKE_CURRENT_BINARY_DIR}/install-tree-prefix"
            -DWORKERLET_HOST_TARGET=${WORKERLET_HOST_TARGET_PRESENT}
            -DWORKERLET_BUILD_BYTECODE_COMPILER=${WORKERLET_BUILD_BYTECODE_COMPILER} -P
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_install_tree.cmake")
        workerlet_register_test(worker_package_contents RUN_SERIAL TIMEOUT 1800 FIXTURES_SETUP
            workerlet_package COMMAND "${CMAKE_COMMAND}"
            "-DWORKERLET_BUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
            "-DWORKERLET_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/package-contents-work"
            -DWORKERLET_HOST_TARGET=${WORKERLET_HOST_TARGET_PRESENT}
            -DWORKERLET_BUILD_BYTECODE_COMPILER=${WORKERLET_BUILD_BYTECODE_COMPILER} -P
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_package_contents.cmake")
        workerlet_register_test(worker_package_metadata_controls TIMEOUT 120 LABELS "package;contract"
            FIXTURES_REQUIRED workerlet_package COMMAND "${CMAKE_COMMAND}"
            "-DWORKERLET_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DWORKERLET_BUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
            "-DWORKERLET_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/package-metadata-controls"
            "-DWORKERLET_PYTHON3_EXECUTABLE=${WORKERLET_PYTHON3_EXECUTABLE}" -P
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_package_metadata_controls.cmake")
        workerlet_register_test(worker_package_smoke TIMEOUT 600 FIXTURES_REQUIRED workerlet_package
            DEPENDS worker_package_contents COMMAND "${CMAKE_COMMAND}"
            "-DWORKERLET_BUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
            "-DWORKERLET_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/package-smoke-work"
            "-DWORKERLET_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DWORKERLET_C_COMPILER=${CMAKE_C_COMPILER}"
            "-DWORKERLET_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
            "-DWORKERLET_SMOKE_SAMPLE_C=${CMAKE_CURRENT_SOURCE_DIR}/tests/package_smoke_sample.c"
            "-DWORKERLET_SMOKE_SAMPLE_CC=${CMAKE_CURRENT_SOURCE_DIR}/tests/package_smoke_sample.cc"
            "-DWORKERLET_SMOKE_BUILD_TYPE=$<CONFIG>" "-DWORKERLET_SMOKE_GENERATOR=${CMAKE_GENERATOR}"
            "-DWORKERLET_SMOKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
            -DWORKERLET_SMOKE_SYSTEM_NAME=${CMAKE_SYSTEM_NAME}
            -DWORKERLET_HOST_TARGET=${WORKERLET_HOST_TARGET_PRESENT}
            -DWORKERLET_BUILD_BYTECODE_COMPILER=${WORKERLET_BUILD_BYTECODE_COMPILER}
            "-DWORKERLET_NODE_EXECUTABLE=${WORKERLET_NODE_EXECUTABLE}"
            "-DWORKERLET_PYTHON3_EXECUTABLE=${WORKERLET_PYTHON3_EXECUTABLE}"
            "-DWORKERLET_HOST_FIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/host-single-worker.js"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/package_smoke.cmake")
        workerlet_register_test(worker_package_consumer_controls TIMEOUT 180 FIXTURES_REQUIRED
            workerlet_package COMMAND "${CMAKE_COMMAND}"
            "-DWORKERLET_BUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
            "-DWORKERLET_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/Testing/pc"
            "-DWORKERLET_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DWORKERLET_C_COMPILER=${CMAKE_C_COMPILER}"
            "-DWORKERLET_CXX_COMPILER=${CMAKE_CXX_COMPILER}" "-DWORKERLET_SMOKE_BUILD_TYPE=$<CONFIG>"
            "-DWORKERLET_SMOKE_GENERATOR=${CMAKE_GENERATOR}"
            "-DWORKERLET_SMOKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
            "-DWORKERLET_PYTHON3_EXECUTABLE=${WORKERLET_PYTHON3_EXECUTABLE}" -P
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_package_consumer_controls.cmake")
        if(DEFINED CMAKE_BUILD_PARALLEL_LEVEL AND NOT CMAKE_BUILD_PARALLEL_LEVEL STREQUAL "")
            set(WORKERLET_REPRO_PARALLEL "${CMAKE_BUILD_PARALLEL_LEVEL}")
        else()
            set(WORKERLET_REPRO_PARALLEL 2)
        endif()
        workerlet_register_test(worker_package_reproducibility RUN_SERIAL TIMEOUT 1800 DEPENDS
            worker_package_smoke COMMAND "${CMAKE_COMMAND}"
            "-DWORKERLET_BUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
            "-DWORKERLET_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DWORKERLET_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/package-repro-work"
            "-DWORKERLET_CMAKE_COMMAND=${CMAKE_COMMAND}"
            "-DWORKERLET_REPRO_ESBUILD_EXECUTABLE=${WORKERLET_ESBUILD_EXECUTABLE}"
            "-DWORKERLET_REPRO_GENERATOR=${CMAKE_GENERATOR}"
            "-DWORKERLET_REPRO_PARALLEL=${WORKERLET_REPRO_PARALLEL}"
            "-DWORKERLET_REPRO_PREFIX_PATH=${CMAKE_PREFIX_PATH}"
            "-DWORKERLET_REPRO_OPENSSL_ROOT_DIR=${OPENSSL_ROOT_DIR}"
            "-DWORKERLET_REPRO_OPENSSL_PROVIDER_REPORT=${WORKERLET_OPENSSL_PROVIDER_REPORT}"
            "-DWORKERLET_REPRO_CARES_PROVIDER_REPORT=${WORKERLET_CARES_PROVIDER_REPORT}"
            "-DWORKERLET_REPRO_CARES_PROVIDER_DIR=${WORKERLET_CARES_PROVIDER_DIR}"
            "-DWORKERLET_REPRO_BOOST_DIR=${Boost_DIR}"
            "-DWORKERLET_REPRO_BOOST_INCLUDE_DIR=${Boost_INCLUDE_DIR}"
            "-DWORKERLET_REPRO_BOOST_SYSTEM_LIBRARY=${Boost_SYSTEM_LIBRARY_RELEASE}"
            "-DWORKERLET_C_COMPILER=${CMAKE_C_COMPILER}"
            "-DWORKERLET_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
            -DWORKERLET_BUILD_BYTECODE_COMPILER=${WORKERLET_BUILD_BYTECODE_COMPILER}
            -DWORKERLET_STRICT_WARNINGS=${WORKERLET_STRICT_WARNINGS}
            -DWORKERLET_ENABLE_FFI_CAPABILITY=${WORKERLET_ENABLE_FFI_CAPABILITY}
            -DWORKERLET_ENABLE_RAW_SOCKET_CAPABILITY=${WORKERLET_ENABLE_RAW_SOCKET_CAPABILITY}
            "-DWORKERLET_PYTHON3_EXECUTABLE=${WORKERLET_PYTHON3_EXECUTABLE}" -P
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_reproducibility.cmake")
    endif()
endif()
