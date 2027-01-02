# workerlet worker test suite (Stage 7.4.1 S-01).
if(TARGET workerlet_winiconv)
    workerlet_add_cc_test(test-win-iconv SOURCES tests/test_win_iconv.c LIBS workerlet_winiconv)
    workerlet_register_test(win_iconv_native_contract LABELS "worker;encoding;windows" COMMAND
        test-win-iconv)
endif()
if(WORKERLET_BUILD_WORKER)
    set(WORKERLET_GLOBAL_SURFACE_FIXTURE "${WORKERLET_GENERATED_DIR}/test-global-surface.js")
    add_custom_command(OUTPUT "${WORKERLET_GLOBAL_SURFACE_FIXTURE}" COMMAND "${WORKERLET_ESBUILD}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/global-surface.js" --bundle --target=esnext
        --platform=neutral --format=esm "--outfile=${WORKERLET_GLOBAL_SURFACE_FIXTURE}" DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/global-surface.js"
        "${CMAKE_CURRENT_SOURCE_DIR}/js/profile-manifest.js" VERBATIM)
    add_custom_target(test-global-surface-fixture DEPENDS "${WORKERLET_GLOBAL_SURFACE_FIXTURE}")
    set(WORKERLET_WASM_FIXTURE "${WORKERLET_GENERATED_DIR}/test-wasm-minimal.js")
    add_custom_command(OUTPUT "${WORKERLET_WASM_FIXTURE}" COMMAND "${WORKERLET_ESBUILD}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/wasm-minimal.js" --bundle --target=esnext
        --platform=neutral --format=esm "--outfile=${WORKERLET_WASM_FIXTURE}" DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/wasm-minimal.js" VERBATIM)
    add_custom_target(test-wasm-fixture DEPENDS "${WORKERLET_WASM_FIXTURE}")
    set(WORKERLET_WASM_EDGE_TEST_IDS shared_memory shared_global shared_table exported_funcref_table
        exported_global_reimport exported_memory_reimport)
    set(WORKERLET_WASM_EDGE_FIXTURE_TARGETS "")
    foreach(WORKERLET_WASM_EDGE_TEST_ID IN LISTS WORKERLET_WASM_EDGE_TEST_IDS)
        string(REPLACE "_" "-" WORKERLET_WASM_EDGE_FILE_ID "${WORKERLET_WASM_EDGE_TEST_ID}")
        set(WORKERLET_WASM_EDGE_SOURCE
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/wasm-${WORKERLET_WASM_EDGE_FILE_ID}.js")
        set(WORKERLET_WASM_EDGE_FIXTURE
            "${WORKERLET_GENERATED_DIR}/test-wasm-${WORKERLET_WASM_EDGE_FILE_ID}.js")
        add_custom_command(OUTPUT "${WORKERLET_WASM_EDGE_FIXTURE}" COMMAND "${WORKERLET_ESBUILD}"
            "${WORKERLET_WASM_EDGE_SOURCE}" --bundle --target=esnext --platform=neutral --format=esm
            "--outfile=${WORKERLET_WASM_EDGE_FIXTURE}" DEPENDS "${WORKERLET_WASM_EDGE_SOURCE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/wasm-edge-cases.js" VERBATIM)
        set(WORKERLET_WASM_EDGE_FIXTURE_TARGET "test-wasm-${WORKERLET_WASM_EDGE_FILE_ID}-fixture")
        add_custom_target("${WORKERLET_WASM_EDGE_FIXTURE_TARGET}" DEPENDS "${WORKERLET_WASM_EDGE_FIXTURE}")
        list(APPEND WORKERLET_WASM_EDGE_FIXTURE_TARGETS "${WORKERLET_WASM_EDGE_FIXTURE_TARGET}")
        set("WORKERLET_WASM_EDGE_FIXTURE_${WORKERLET_WASM_EDGE_TEST_ID}" "${WORKERLET_WASM_EDGE_FIXTURE}")
    endforeach()
    set(WORKERLET_FETCH_FIXTURE "${WORKERLET_GENERATED_DIR}/test-fetch-local.js")
    add_custom_command(OUTPUT "${WORKERLET_FETCH_FIXTURE}" COMMAND "${WORKERLET_ESBUILD}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/fetch-local.js" --bundle --target=esnext
        --platform=neutral --format=esm "--outfile=${WORKERLET_FETCH_FIXTURE}" DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/fetch-local.js" VERBATIM)
    add_custom_target(test-fetch-fixture DEPENDS "${WORKERLET_FETCH_FIXTURE}")
    set(WORKERLET_DIRECT_FETCH_MATRIX_FIXTURE "${WORKERLET_GENERATED_DIR}/test-direct-fetch-matrix.js")
    add_custom_command(OUTPUT "${WORKERLET_DIRECT_FETCH_MATRIX_FIXTURE}" COMMAND "${WORKERLET_ESBUILD}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/direct-fetch-matrix.js" --bundle --target=esnext
        --platform=neutral --format=esm "--outfile=${WORKERLET_DIRECT_FETCH_MATRIX_FIXTURE}" DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/direct-fetch-matrix.js" VERBATIM)
    add_custom_target(test-direct-fetch-matrix-fixture DEPENDS "${WORKERLET_DIRECT_FETCH_MATRIX_FIXTURE}")
    set(WORKERLET_DIRECT_FETCH_TLS_FIXTURE "${WORKERLET_GENERATED_DIR}/test-direct-fetch-tls.js")
    add_custom_command(OUTPUT "${WORKERLET_DIRECT_FETCH_TLS_FIXTURE}" COMMAND "${WORKERLET_ESBUILD}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/direct-fetch-tls.js" --bundle --target=esnext
        --platform=neutral --format=esm "--outfile=${WORKERLET_DIRECT_FETCH_TLS_FIXTURE}" DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/direct-fetch-tls.js" VERBATIM)
    add_custom_target(test-direct-fetch-tls-fixture DEPENDS "${WORKERLET_DIRECT_FETCH_TLS_FIXTURE}")
    set(WORKERLET_P0_FIXTURE "${WORKERLET_GENERATED_DIR}/test-p0-contract.js")
    add_custom_command(OUTPUT "${WORKERLET_P0_FIXTURE}" COMMAND "${WORKERLET_ESBUILD}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/p0-contract.js" --bundle --target=esnext
        --platform=neutral --format=esm "--outfile=${WORKERLET_P0_FIXTURE}" DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/p0-contract.js" VERBATIM)
    add_custom_target(test-p0-fixture DEPENDS "${WORKERLET_P0_FIXTURE}")
    set(WORKERLET_BINDING_IMPORT_FIXTURE "${WORKERLET_GENERATED_DIR}/test-binding-import.js")
    add_custom_command(OUTPUT "${WORKERLET_BINDING_IMPORT_FIXTURE}" COMMAND "${WORKERLET_ESBUILD}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/binding-import.js" --bundle --target=esnext
        --platform=neutral --format=esm "--external:workerlet:binding/*"
        "--outfile=${WORKERLET_BINDING_IMPORT_FIXTURE}" DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/binding-import.js" VERBATIM)
    add_custom_target(test-binding-import-fixture DEPENDS "${WORKERLET_BINDING_IMPORT_FIXTURE}")
    set(WORKERLET_BINDING_CALL_FIXTURE "${WORKERLET_GENERATED_DIR}/test-binding-call.js")
    add_custom_command(OUTPUT "${WORKERLET_BINDING_CALL_FIXTURE}" COMMAND "${WORKERLET_ESBUILD}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/binding-call.js" --bundle --target=esnext
        --platform=neutral --format=esm "--external:workerlet:binding/*"
        "--outfile=${WORKERLET_BINDING_CALL_FIXTURE}" DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/binding-call.js" VERBATIM)
    add_custom_target(test-binding-call-fixture DEPENDS "${WORKERLET_BINDING_CALL_FIXTURE}")
    set(WORKERLET_BINDING_OWNER_FIXTURE "${WORKERLET_GENERATED_DIR}/test-binding-owner.js")
    add_custom_command(OUTPUT "${WORKERLET_BINDING_OWNER_FIXTURE}" COMMAND "${WORKERLET_ESBUILD}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/binding-owner.js" --bundle --target=esnext
        --platform=neutral --format=esm "--external:workerlet:binding/*"
        "--outfile=${WORKERLET_BINDING_OWNER_FIXTURE}" DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/binding-owner.js" VERBATIM)
    add_custom_target(test-binding-owner-fixture DEPENDS "${WORKERLET_BINDING_OWNER_FIXTURE}")
    set(WORKERLET_BINDING_LIFECYCLE_FIXTURE "${WORKERLET_GENERATED_DIR}/test-binding-lifecycle.js")
    add_custom_command(OUTPUT "${WORKERLET_BINDING_LIFECYCLE_FIXTURE}" COMMAND "${WORKERLET_ESBUILD}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/binding-lifecycle.js" --bundle --target=esnext
        --platform=neutral --format=esm "--external:workerlet:binding/*"
        "--outfile=${WORKERLET_BINDING_LIFECYCLE_FIXTURE}" DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/binding-lifecycle.js" VERBATIM)
    add_custom_target(test-binding-lifecycle-fixture DEPENDS "${WORKERLET_BINDING_LIFECYCLE_FIXTURE}")
    set(WORKERLET_P1_PLATFORM_FIXTURE "${WORKERLET_GENERATED_DIR}/test-p1-platform-contract.js")
    add_custom_command(OUTPUT "${WORKERLET_P1_PLATFORM_FIXTURE}" COMMAND "${WORKERLET_ESBUILD}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/p1-platform-contract.js" --bundle --target=esnext
        --platform=neutral --format=esm "--outfile=${WORKERLET_P1_PLATFORM_FIXTURE}" DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/p1-platform-contract.js" VERBATIM)
    add_custom_target(test-p1-platform-fixture DEPENDS "${WORKERLET_P1_PLATFORM_FIXTURE}")
    set(WORKERLET_HONO_REFERENCE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/examples/hono-reference")
    set(WORKERLET_HONO_VERSION "5.0.5")
    set(WORKERLET_HONO_INSTALL_COMMAND "npm ci --ignore-scripts --prefix examples/hono-reference")
    if(NOT EXISTS "${WORKERLET_HONO_REFERENCE_ROOT}/node_modules/hono/package.json")
        message(FATAL_ERROR "Hono ${WORKERLET_HONO_VERSION} is missing. Run\n"
            "  ${WORKERLET_HONO_INSTALL_COMMAND}")
    endif()
    file(READ "${WORKERLET_HONO_REFERENCE_ROOT}/node_modules/hono/package.json"
        WORKERLET_HONO_INSTALLED_PACKAGE)
    string(FIND "${WORKERLET_HONO_INSTALLED_PACKAGE}" "\"version\": \"${WORKERLET_HONO_VERSION}\""
        WORKERLET_HONO_VERSION_OFFSET)
    if(WORKERLET_HONO_VERSION_OFFSET EQUAL -1)
        message(FATAL_ERROR "examples/hono-reference must contain exactly "
            "Hono ${WORKERLET_HONO_VERSION}. Run\n" "  ${WORKERLET_HONO_INSTALL_COMMAND}")
    endif()
    workerlet_register_test(testing_validity_workflow_audit TIMEOUT 20 LABELS "security;ci;audit"
        COMMAND "${WORKERLET_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/audit-testing-validity-workflow.mjs"
        "${CMAKE_CURRENT_SOURCE_DIR}")
    workerlet_register_test(testing_validity_workflow_controls TIMEOUT 60 LABELS "ci;audit;contract"
        COMMAND "${WORKERLET_NODE_EXECUTABLE}" --test
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_testing_validity_workflow.mjs")
    if(WORKERLET_PYTHON3_EXECUTABLE)
        workerlet_register_test(native_provider_patch_controls TIMEOUT 20 LABELS
            "build;dependency;sanitizer;contract" COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_provider_patches.py")
    endif()
    workerlet_register_test(documentation_archive_contract_controls TIMEOUT 20 LABELS
        "documentation;audit;contract" COMMAND "${WORKERLET_NODE_EXECUTABLE}" --test
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_documentation_archive.mjs")
    workerlet_register_test(current_documentation_audit TIMEOUT 20 LABELS "documentation;audit" COMMAND
        "${WORKERLET_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/audit-current-docs.mjs"
        "${CMAKE_CURRENT_SOURCE_DIR}")
    workerlet_register_test(cli_entrypoint_controls TIMEOUT 30 LABELS "audit" COMMAND
        "${WORKERLET_NODE_EXECUTABLE}" --test
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cli_entrypoints.mjs")
    workerlet_register_test(txiki_async_context_inventory_audit TIMEOUT 20 LABELS "security;ci;audit"
        COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/audit-txiki-async-context.py"
        "${WORKERLET_TXIKI_OVERLAY}/src")
    file(GLOB_RECURSE WORKERLET_HONO_BUNDLE_DEPS CONFIGURE_DEPENDS
        "${WORKERLET_HONO_REFERENCE_ROOT}/src/*.js"
        "${WORKERLET_HONO_REFERENCE_ROOT}/node_modules/hono/dist/*.js"
        "${WORKERLET_HONO_REFERENCE_ROOT}/package.json"
        "${WORKERLET_HONO_REFERENCE_ROOT}/package-lock.json")
    function(workerlet_add_hono_fixture name entry)
        set(output "${WORKERLET_GENERATED_DIR}/test-hono-${name}.js")
        set(metafile "${output}.meta.json")
        add_custom_command(OUTPUT "${output}" "${metafile}" COMMAND "${WORKERLET_ESBUILD}"
            "${WORKERLET_HONO_REFERENCE_ROOT}/src/${entry}" --bundle --minify --keep-names
            --tree-shaking=true --target=esnext --platform=neutral --format=esm "--metafile=${metafile}"
            "--outfile=${output}" COMMAND "${WORKERLET_NODE_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/hono/audit-bundle.mjs" "${output}" "${metafile}" DEPENDS
            ${WORKERLET_HONO_BUNDLE_DEPS} "${CMAKE_CURRENT_SOURCE_DIR}/tests/hono/audit-bundle.mjs"
            VERBATIM)
        add_custom_target("test-hono-${name}-fixture" DEPENDS "${output}" "${metafile}")
        set("WORKERLET_HONO_${name}_FIXTURE" "${output}" PARENT_SCOPE)
    endfunction()
    workerlet_add_hono_fixture(DEFAULT entry-default.js)
    workerlet_add_hono_fixture(OBJECT entry-object.js)
    workerlet_add_hono_fixture(NAMED entry-named.js)
    set(WORKERLET_ITTY_ROUTER_REFERENCE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/examples/itty-router-reference")
    set(WORKERLET_ITTY_ROUTER_VERSION "5.0.24")
    if(NOT EXISTS "${WORKERLET_ITTY_ROUTER_REFERENCE_ROOT}/node_modules/itty-router/package.json")
        message(FATAL_ERROR "itty-router ${WORKERLET_ITTY_ROUTER_VERSION} is missing; run "
            "npm ci --ignore-scripts --prefix " "examples/itty-router-reference")
    endif()
    file(READ "${WORKERLET_ITTY_ROUTER_REFERENCE_ROOT}/node_modules/itty-router/package.json"
        WORKERLET_ITTY_ROUTER_INSTALLED_PACKAGE)
    string(FIND "${WORKERLET_ITTY_ROUTER_INSTALLED_PACKAGE}"
        "\"version\": \"${WORKERLET_ITTY_ROUTER_VERSION}\"" WORKERLET_ITTY_ROUTER_VERSION_OFFSET)
    if(WORKERLET_ITTY_ROUTER_VERSION_OFFSET EQUAL -1)
        message(FATAL_ERROR "examples/itty-router-reference must contain exactly "
            "itty-router ${WORKERLET_ITTY_ROUTER_VERSION}")
    endif()
    file(GLOB_RECURSE WORKERLET_ITTY_ROUTER_BUNDLE_DEPS CONFIGURE_DEPENDS
        "${WORKERLET_ITTY_ROUTER_REFERENCE_ROOT}/src/*.js"
        "${WORKERLET_ITTY_ROUTER_REFERENCE_ROOT}/node_modules/itty-router/*.mjs"
        "${WORKERLET_ITTY_ROUTER_REFERENCE_ROOT}/package.json"
        "${WORKERLET_ITTY_ROUTER_REFERENCE_ROOT}/package-lock.json")
    function(workerlet_add_itty_router_fixture name entry)
        set(output "${WORKERLET_GENERATED_DIR}/test-itty-router-${name}.js")
        set(metafile "${output}.meta.json")
        add_custom_command(OUTPUT "${output}" "${metafile}" COMMAND "${WORKERLET_NODE_EXECUTABLE}"
            "${WORKERLET_ITTY_ROUTER_REFERENCE_ROOT}/build.mjs" --esbuild "${WORKERLET_ESBUILD}" --entry
            "${WORKERLET_ITTY_ROUTER_REFERENCE_ROOT}/src/${entry}" --outfile "${output}" --metafile
            "${metafile}" COMMAND "${WORKERLET_NODE_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/itty-router/audit-bundle.mjs" "${output}" "${metafile}"
            DEPENDS ${WORKERLET_ITTY_ROUTER_BUNDLE_DEPS}
            "${WORKERLET_ITTY_ROUTER_REFERENCE_ROOT}/build.mjs"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/itty-router/audit-bundle.mjs" VERBATIM)
        add_custom_target("test-itty-router-${name}-fixture" DEPENDS "${output}" "${metafile}")
        set("WORKERLET_ITTY_ROUTER_${name}_FIXTURE" "${output}" PARENT_SCOPE)
    endfunction()
    workerlet_add_itty_router_fixture(AUTOROUTER entry-autorouter.js)
    workerlet_add_itty_router_fixture(ROUTER entry-router.js)
    workerlet_add_itty_router_fixture(ITTY entry-itty-router.js)
    set(WORKERLET_H3_V2_REFERENCE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/examples/h3-v2-reference")
    set(WORKERLET_H3_V2_VERSION "2.1.2")
    set(WORKERLET_H3_V2_INSTALL_COMMAND "npm ci --ignore-scripts --prefix examples/h3-v2-reference")
    if(NOT EXISTS "${WORKERLET_H3_V2_REFERENCE_ROOT}/node_modules/h3/package.json")
        message(FATAL_ERROR "H3 ${WORKERLET_H3_V2_VERSION} is missing. Run\n"
            "  ${WORKERLET_H3_V2_INSTALL_COMMAND}")
    endif()
    file(READ "${WORKERLET_H3_V2_REFERENCE_ROOT}/package.json" WORKERLET_H3_V2_REFERENCE_PACKAGE)
    file(READ "${WORKERLET_H3_V2_REFERENCE_ROOT}/package-lock.json" WORKERLET_H3_V2_REFERENCE_LOCK)
    file(READ "${WORKERLET_H3_V2_REFERENCE_ROOT}/node_modules/h3/package.json"
        WORKERLET_H3_V2_INSTALLED_PACKAGE)
    string(FIND "${WORKERLET_H3_V2_REFERENCE_PACKAGE}" "\"h3\": \"${WORKERLET_H3_V2_VERSION}\""
        WORKERLET_H3_V2_PACKAGE_VERSION_OFFSET)
    string(FIND "${WORKERLET_H3_V2_REFERENCE_LOCK}" "\"h3\": \"${WORKERLET_H3_V2_VERSION}\""
        WORKERLET_H3_V2_LOCK_VERSION_OFFSET)
    string(FIND "${WORKERLET_H3_V2_INSTALLED_PACKAGE}" "\"version\": \"${WORKERLET_H3_V2_VERSION}\""
        WORKERLET_H3_V2_INSTALLED_VERSION_OFFSET)
    if(WORKERLET_H3_V2_PACKAGE_VERSION_OFFSET EQUAL -1 OR WORKERLET_H3_V2_LOCK_VERSION_OFFSET EQUAL -1
        OR WORKERLET_H3_V2_INSTALLED_VERSION_OFFSET EQUAL -1)
        message(FATAL_ERROR "examples/h3-v2-reference package, lockfile and install "
            "must all pin exactly H3 ${WORKERLET_H3_V2_VERSION}. Run\n"
            "  ${WORKERLET_H3_V2_INSTALL_COMMAND}")
    endif()
    file(GLOB_RECURSE WORKERLET_H3_V2_BUNDLE_DEPS CONFIGURE_DEPENDS
        "${WORKERLET_H3_V2_REFERENCE_ROOT}/src/*.js"
        "${WORKERLET_H3_V2_REFERENCE_ROOT}/node_modules/h3/dist/*.mjs"
        "${WORKERLET_H3_V2_REFERENCE_ROOT}/node_modules/rou3/dist/*.mjs"
        "${WORKERLET_H3_V2_REFERENCE_ROOT}/node_modules/srvx/dist/*.mjs"
        "${WORKERLET_H3_V2_REFERENCE_ROOT}/package.json"
        "${WORKERLET_H3_V2_REFERENCE_ROOT}/package-lock.json")
    function(workerlet_add_h3_v2_fixture name entry)
        set(output "${WORKERLET_GENERATED_DIR}/test-h3-v2-${name}.js")
        set(metafile "${output}.meta.json")
        add_custom_command(OUTPUT "${output}" "${metafile}" COMMAND "${WORKERLET_NODE_EXECUTABLE}"
            "${WORKERLET_H3_V2_REFERENCE_ROOT}/build.mjs" --esbuild "${WORKERLET_ESBUILD}" --entry
            "${WORKERLET_H3_V2_REFERENCE_ROOT}/src/${entry}" --outfile "${output}" --metafile
            "${metafile}" COMMAND "${WORKERLET_NODE_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/h3-v2/audit-bundle.mjs" "${output}" "${metafile}" DEPENDS
            ${WORKERLET_H3_V2_BUNDLE_DEPS} "${WORKERLET_H3_V2_REFERENCE_ROOT}/build.mjs"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/h3-v2/audit-bundle.mjs" VERBATIM)
        add_custom_target("test-h3-v2-${name}-fixture" DEPENDS "${output}" "${metafile}")
        set("WORKERLET_H3_V2_${name}_FIXTURE" "${output}" PARENT_SCOPE)
    endfunction()
    workerlet_add_h3_v2_fixture(DEFAULT_APP entry-default-app.js)
    workerlet_add_h3_v2_fixture(DEFAULT_OBJECT entry-default-object.js)
    workerlet_add_h3_v2_fixture(NAMED entry-named.js)
    workerlet_add_h3_v2_fixture(WRAPPER entry-wrapper.js)
    workerlet_add_h3_v2_fixture(HANDLER entry-handler.js)
    workerlet_add_h3_v2_fixture(MALFORMED entry-malformed.js)
    workerlet_add_h3_v2_fixture(DEBUG entry-debug.js)
    set(WORKERLET_ELYSIA_REFERENCE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/examples/elysia-reference")
    set(WORKERLET_ELYSIA_VERSION "1.4.34")
    set(WORKERLET_ELYSIA_INSTALL_COMMAND "npm ci --ignore-scripts --prefix examples/elysia-reference")
    if(NOT EXISTS "${WORKERLET_ELYSIA_REFERENCE_ROOT}/node_modules/elysia/package.json")
        message(FATAL_ERROR "Elysia ${WORKERLET_ELYSIA_VERSION} is missing. Run\n"
            "  ${WORKERLET_ELYSIA_INSTALL_COMMAND}")
    endif()
    file(READ "${WORKERLET_ELYSIA_REFERENCE_ROOT}/package.json" WORKERLET_ELYSIA_REFERENCE_PACKAGE)
    file(READ "${WORKERLET_ELYSIA_REFERENCE_ROOT}/package-lock.json" WORKERLET_ELYSIA_REFERENCE_LOCK)
    file(READ "${WORKERLET_ELYSIA_REFERENCE_ROOT}/node_modules/elysia/package.json"
        WORKERLET_ELYSIA_INSTALLED_PACKAGE)
    string(FIND "${WORKERLET_ELYSIA_REFERENCE_PACKAGE}" "\"elysia\": \"${WORKERLET_ELYSIA_VERSION}\""
        WORKERLET_ELYSIA_PACKAGE_VERSION_OFFSET)
    string(FIND "${WORKERLET_ELYSIA_REFERENCE_LOCK}" "\"elysia\": \"${WORKERLET_ELYSIA_VERSION}\""
        WORKERLET_ELYSIA_LOCK_VERSION_OFFSET)
    string(FIND "${WORKERLET_ELYSIA_INSTALLED_PACKAGE}" "\"version\": \"${WORKERLET_ELYSIA_VERSION}\""
        WORKERLET_ELYSIA_INSTALLED_VERSION_OFFSET)
    if(WORKERLET_ELYSIA_PACKAGE_VERSION_OFFSET EQUAL -1 OR WORKERLET_ELYSIA_LOCK_VERSION_OFFSET EQUAL -1
        OR WORKERLET_ELYSIA_INSTALLED_VERSION_OFFSET EQUAL -1)
        message(FATAL_ERROR "examples/elysia-reference package, lockfile and install "
            "must all pin exactly Elysia ${WORKERLET_ELYSIA_VERSION}. Run\n"
            "  ${WORKERLET_ELYSIA_INSTALL_COMMAND}")
    endif()
    file(GLOB_RECURSE WORKERLET_ELYSIA_BUNDLE_DEPS CONFIGURE_DEPENDS
        "${WORKERLET_ELYSIA_REFERENCE_ROOT}/src/*.js"
        "${WORKERLET_ELYSIA_REFERENCE_ROOT}/node_modules/elysia/dist/*"
        "${WORKERLET_ELYSIA_REFERENCE_ROOT}/node_modules/cookie/dist/*"
        "${WORKERLET_ELYSIA_REFERENCE_ROOT}/node_modules/memoirist/dist/*"
        "${WORKERLET_ELYSIA_REFERENCE_ROOT}/node_modules/exact-mirror/dist/*"
        "${WORKERLET_ELYSIA_REFERENCE_ROOT}/node_modules/fast-decode-uri-component/*"
        "${WORKERLET_ELYSIA_REFERENCE_ROOT}/node_modules/@sinclair/typebox/build/*"
        "${WORKERLET_ELYSIA_REFERENCE_ROOT}/node_modules/@elysiajs/*/dist/*"
        "${WORKERLET_ELYSIA_REFERENCE_ROOT}/node_modules/jose/dist/*"
        "${WORKERLET_ELYSIA_REFERENCE_ROOT}/node_modules/nanoid/*"
        "${WORKERLET_ELYSIA_REFERENCE_ROOT}/package.json"
        "${WORKERLET_ELYSIA_REFERENCE_ROOT}/package-lock.json")
    function(workerlet_add_elysia_fixture name entry)
        set(output "${WORKERLET_GENERATED_DIR}/test-elysia-${name}.js")
        set(metafile "${output}.meta.json")
        add_custom_command(OUTPUT "${output}" "${metafile}" COMMAND "${WORKERLET_ESBUILD}"
            "${WORKERLET_ELYSIA_REFERENCE_ROOT}/src/${entry}" --bundle --minify --keep-names
            --tree-shaking=true --target=esnext --platform=neutral --format=esm
            --main-fields=main,module --external:file-type
            "--alias:nanoid=${WORKERLET_ELYSIA_REFERENCE_ROOT}/node_modules/nanoid/index.browser.js"
            "--metafile=${metafile}" "--outfile=${output}" COMMAND "${WORKERLET_NODE_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/elysia/audit-bundle.mjs" "${output}" "${metafile}"
            DEPENDS ${WORKERLET_ELYSIA_BUNDLE_DEPS}
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/elysia/audit-bundle.mjs" VERBATIM)
        add_custom_target("test-elysia-${name}-fixture" DEPENDS "${output}" "${metafile}")
        set("WORKERLET_ELYSIA_${name}_FIXTURE" "${output}" PARENT_SCOPE)
    endfunction()
    workerlet_add_elysia_fixture(DEFAULT entry-default.js)
    workerlet_add_elysia_fixture(NAMED entry-named.js)
    if(WORKERLET_WPT_ROOT)
        set(WORKERLET_WPT_CONFIGURE_MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/manifest.json")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
            "${WORKERLET_WPT_CONFIGURE_MANIFEST}")
        file(READ "${WORKERLET_WPT_CONFIGURE_MANIFEST}" WORKERLET_WPT_MANIFEST_JSON)
        string(JSON WORKERLET_WPT_REVISION ERROR_VARIABLE WORKERLET_WPT_JSON_ERROR GET
            "${WORKERLET_WPT_MANIFEST_JSON}" commit)
        if(WORKERLET_WPT_JSON_ERROR)
            message(FATAL_ERROR "tests/wpt/manifest.json has no pinned commit: "
                "${WORKERLET_WPT_JSON_ERROR}")
        endif()
        execute_process(COMMAND git -C "${WORKERLET_WPT_ROOT}" rev-parse HEAD OUTPUT_VARIABLE
            WORKERLET_WPT_ACTUAL_REVISION OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE
            WORKERLET_WPT_REVISION_RESULT)
        if(NOT WORKERLET_WPT_REVISION_RESULT EQUAL 0 OR NOT WORKERLET_WPT_ACTUAL_REVISION STREQUAL
            WORKERLET_WPT_REVISION)
            message(FATAL_ERROR "WORKERLET_WPT_ROOT must be WPT commit ${WORKERLET_WPT_REVISION}; "
                "got '${WORKERLET_WPT_ACTUAL_REVISION}'")
        endif()
        string(JSON WORKERLET_WPT_EXPECTED_FAILURE_COUNT ERROR_VARIABLE WORKERLET_WPT_JSON_ERROR LENGTH
            "${WORKERLET_WPT_MANIFEST_JSON}" expectedFailures)
        if(WORKERLET_WPT_JSON_ERROR OR WORKERLET_WPT_EXPECTED_FAILURE_COUNT LESS 1)
            message(FATAL_ERROR "tests/wpt/manifest.json must declare expectedFailures")
        endif()
        math(EXPR WORKERLET_WPT_EXPECTED_FAILURE_LAST "${WORKERLET_WPT_EXPECTED_FAILURE_COUNT} - 1")
        foreach(WORKERLET_EXPECTED_INDEX RANGE 0 ${WORKERLET_WPT_EXPECTED_FAILURE_LAST})
            string(JSON WORKERLET_EXPECTED_PATH GET "${WORKERLET_WPT_MANIFEST_JSON}" expectedFailures
                ${WORKERLET_EXPECTED_INDEX} path)
            string(JSON WORKERLET_EXPECTED_SUBTEST GET "${WORKERLET_WPT_MANIFEST_JSON}" expectedFailures
                ${WORKERLET_EXPECTED_INDEX} subtest)
            string(JSON WORKERLET_EXPECTED_DEVIATION GET "${WORKERLET_WPT_MANIFEST_JSON}"
                expectedFailures ${WORKERLET_EXPECTED_INDEX} deviation)
            string(JSON WORKERLET_EXPECTED_ERROR_NAME GET "${WORKERLET_WPT_MANIFEST_JSON}"
                expectedFailures ${WORKERLET_EXPECTED_INDEX} errorName)
            string(JSON WORKERLET_EXPECTED_MESSAGE GET "${WORKERLET_WPT_MANIFEST_JSON}" expectedFailures
                ${WORKERLET_EXPECTED_INDEX} message)
            string(REPLACE "\\" "\\\\" WORKERLET_EXPECTED_SUBTEST_JS "${WORKERLET_EXPECTED_SUBTEST}")
            string(REPLACE "'" "\\'" WORKERLET_EXPECTED_SUBTEST_JS "${WORKERLET_EXPECTED_SUBTEST_JS}")
            string(REPLACE "\\" "\\\\" WORKERLET_EXPECTED_DEVIATION_JS "${WORKERLET_EXPECTED_DEVIATION}")
            string(REPLACE "'" "\\'" WORKERLET_EXPECTED_DEVIATION_JS "${WORKERLET_EXPECTED_DEVIATION_JS}")
            foreach(WORKERLET_EXPECTED_FIELD ERROR_NAME MESSAGE)
                string(REPLACE "\\" "\\\\" WORKERLET_EXPECTED_${WORKERLET_EXPECTED_FIELD}_JS
                    "${WORKERLET_EXPECTED_${WORKERLET_EXPECTED_FIELD}}")
                string(REPLACE "'" "\\'" WORKERLET_EXPECTED_${WORKERLET_EXPECTED_FIELD}_JS
                    "${WORKERLET_EXPECTED_${WORKERLET_EXPECTED_FIELD}_JS}")
            endforeach()
            string(MAKE_C_IDENTIFIER "${WORKERLET_EXPECTED_PATH}" WORKERLET_EXPECTED_PATH_ID)
            set(WORKERLET_EXPECTED_VARIABLE "WORKERLET_WPT_EXPECTED_FAILURES_${WORKERLET_EXPECTED_PATH_ID}")
            set(WORKERLET_EXPECTED_OBJECT
                "{ name: '${WORKERLET_EXPECTED_SUBTEST_JS}', deviation: '${WORKERLET_EXPECTED_DEVIATION_JS}', errorName: '${WORKERLET_EXPECTED_ERROR_NAME_JS}', message: '${WORKERLET_EXPECTED_MESSAGE_JS}' }")
            if(DEFINED ${WORKERLET_EXPECTED_VARIABLE})
                set("${WORKERLET_EXPECTED_VARIABLE}"
                    "${${WORKERLET_EXPECTED_VARIABLE}}, ${WORKERLET_EXPECTED_OBJECT}")
            else()
                set("${WORKERLET_EXPECTED_VARIABLE}" "${WORKERLET_EXPECTED_OBJECT}")
            endif()
        endforeach()
        set(WORKERLET_WPT_BATCH1
        dom/events/EventTarget-constructible.any.js
        dom/events/EventTarget-add-remove-listener.any.js
        dom/events/AddEventListenerOptions-once.any.js
        dom/abort/AbortSignal.any.js
        dom/abort/abort-signal-any.any.js
        dom/abort/event.any.js
        dom/abort/timeout.any.js
        html/webappapis/timers/clearinterval-from-callback.any.js
        html/webappapis/timers/negative-setinterval.any.js
        html/webappapis/microtask-queuing/queue-microtask.any.js
        scheduler/scheduler-replaceable.any.js
        html/webappapis/scripting/reporterror.any.js
        html/webappapis/scripting/processing-model-2/unhandled-promise-rejections/promise-rejection-event-constructor.html
        html/webappapis/scripting/processing-model-2/unhandled-promise-rejections/support/promise-rejection-events.js
        encoding/textdecoder-fatal.any.js
        encoding/api-basics.any.js
        encoding/api-invalid-label.any.js
        encoding/api-replacement-encodings.any.js
        encoding/api-surrogates-utf8.any.js
        encoding/encodeInto.any.js
        encoding/single-byte-decoder.any.js
        encoding/textdecoder-arguments.any.js
        encoding/textdecoder-byte-order-marks.any.js
        encoding/textdecoder-copy.any.js
        encoding/textdecoder-fatal-single-byte.any.js
        encoding/textdecoder-fatal-streaming.any.js
        encoding/textdecoder-ignorebom.any.js
        encoding/textdecoder-labels.any.js
        encoding/textdecoder-streaming.any.js
        encoding/textdecoder-utf16-surrogates.any.js
        encoding/textencoder-constructor-non-utf.any.js
        encoding/textencoder-utf16-surrogates.any.js
        encoding/legacy-mb-schinese/gbk/gbk-decoder.any.js
        encoding/legacy-mb-schinese/gb18030/gb18030-decoder.any.js
        encoding/iso-2022-jp-decoder.any.js
        encoding/legacy-mb-tchinese/big5/big5-decode.html
        encoding/legacy-mb-japanese/euc-jp/eucjp-decode.html
        encoding/legacy-mb-japanese/shift_jis/sjis-decode.html
        encoding/legacy-mb-korean/euc-kr/euckr-decode.html
        encoding/textdecoder-eof.any.js
        encoding/textdecoder-mistakes.any.js
        encoding/streams/backpressure.any.js
        encoding/streams/decode-attributes.any.js
        encoding/streams/decode-bad-chunks.any.js
        encoding/streams/decode-ignore-bom.any.js
        encoding/streams/decode-incomplete-input.any.js
        encoding/streams/decode-non-utf8.any.js
        encoding/streams/decode-split-character.any.js
        encoding/streams/decode-utf8.any.js
        encoding/streams/encode-bad-chunks.any.js
        encoding/streams/encode-utf8.any.js
        encoding/streams/readable-writable-properties.any.js
        encoding/idlharness.any.js
        url/url-constructor.any.js
        url/url-origin.any.js
        url/url-searchparams.any.js
        url/url-setters-stripping.any.js
        url/url-statics-canparse.any.js
        url/url-statics-parse.any.js
        url/url-tojson.any.js
        url/urlencoded-parser.any.js
        url/urlsearchparams-append.any.js
        url/urlsearchparams-constructor.any.js
        url/urlsearchparams-delete.any.js
        url/urlsearchparams-foreach.any.js
        url/urlsearchparams-get.any.js
        url/urlsearchparams-getall.any.js
        url/urlsearchparams-has.any.js
        url/urlsearchparams-set.any.js
        url/urlsearchparams-size.any.js
        url/urlsearchparams-sort.any.js
        url/urlsearchparams-stringifier.any.js
        urlpattern/urlpattern-constructor.any.js
        urlpattern/urlpattern-hasregexpgroups.any.js
        FileAPI/blob/Blob-array-buffer.any.js
        FileAPI/blob/Blob-bytes.any.js
        FileAPI/blob/Blob-constructor-endings.any.js
        FileAPI/blob/Blob-constructor.any.js
        FileAPI/blob/Blob-newobject.any.js
        FileAPI/blob/Blob-slice-overflow.any.js
        FileAPI/blob/Blob-slice.any.js
        FileAPI/blob/Blob-text.any.js
        FileAPI/file/File-constructor-endings.any.js
        FileAPI/file/File-constructor.any.js
        xhr/formdata/append.any.js
        xhr/formdata/constructor.any.js
        xhr/formdata/delete.any.js
        xhr/formdata/foreach.any.js
        xhr/formdata/get.any.js
        xhr/formdata/has.any.js
        xhr/formdata/iteration.any.js
        xhr/formdata/set-blob.any.js
        xhr/formdata/set.any.js
        streams/piping/throwing-options.any.js
        streams/readable-byte-streams/crashtests/tee-locked-stream.any.js
        streams/readable-byte-streams/respond-after-enqueue.any.js
        streams/readable-streams/bad-strategies.any.js
        streams/readable-streams/bad-underlying-sources.any.js
        streams/readable-streams/constructor.any.js
        streams/readable-streams/count-queuing-strategy-integration.any.js
        streams/readable-streams/floating-point-total-queue-size.any.js
        streams/writable-streams/bad-strategies.any.js
        streams/writable-streams/byte-length-queuing-strategy.any.js
        streams/writable-streams/constructor.any.js
        streams/writable-streams/count-queuing-strategy.any.js
        streams/writable-streams/error.any.js
        streams/writable-streams/floating-point-total-queue-size.any.js
        streams/writable-streams/properties.any.js
        streams/transform-streams/properties.any.js
        streams/queuing-strategies.any.js
        webmessaging/message-channels/basics.any.js
        webmessaging/message-channels/close.any.js
        webmessaging/message-channels/implied-start.any.js
        webmessaging/MessagePort_initial_disabled.any.js
        compression/compression-stream.any.js
        WebCryptoAPI/getRandomValues.any.js
        WebCryptoAPI/randomUUID.https.any.js
        WebCryptoAPI/crypto_key_cached_slots.https.any.js
        WebCryptoAPI/digest/digest.https.any.js
        WebCryptoAPI/encrypt_decrypt/aes_cbc.https.any.js
        WebCryptoAPI/encrypt_decrypt/aes_ctr.https.any.js
        WebCryptoAPI/encrypt_decrypt/aes_gcm.https.any.js
        WebCryptoAPI/normalize-algorithm-name.https.any.js
        WebCryptoAPI/sign_verify/ecdsa.https.any.js
        WebCryptoAPI/sign_verify/eddsa_curve25519.https.any.js
        WebCryptoAPI/sign_verify/hmac.https.any.js
        fetch/api/headers/headers-basic.any.js
        fetch/api/headers/headers-errors.any.js
        fetch/api/body/formdata.any.js
        fetch/api/body/mime-type.any.js
        fetch/api/response/response-init-001.any.js
        fetch/api/response/response-static-json.any.js
        fetch/api/response/response-error-from-stream.any.js
        fetch/api/response/response-static-error.any.js
        fetch/api/response/response-static-redirect.any.js
        fetch/api/response/response-stream-bad-chunk.any.js
        fetch/api/response/response-stream-disturbed-6.any.js
        fetch/api/response/response-stream-disturbed-by-pipe.any.js
        fetch/api/request/request-init-002.any.js
        fetch/api/request/forbidden-method.any.js
        fetch/api/request/request-clone-readable-stream-body.any.js
        fetch/api/request/request-constructor-init-body-override.any.js
        fetch/api/request/request-init-contenttype.any.js
        wasm/jsapi/constructor/compile.any.js
        wasm/jsapi/constructor/instantiate.any.js
        wasm/jsapi/constructor/instantiate-bad-imports.any.js
        wasm/jsapi/constructor/validate.any.js
        wasm/jsapi/memory/constructor.any.js
        wasm/jsapi/memory/grow.any.js
        wasm/jsapi/table/constructor.any.js
        wasm/jsapi/table/grow.any.js
        wasm/jsapi/global/constructor.any.js
        wasm/jsapi/global/value-get-set.any.js
        wasm/webapi/instantiateStreaming-bad-imports.any.js
        wasm/webapi/instantiateStreaming.any.js
        console/console-is-a-namespace.any.js
        console/console-label-conversion.any.js
        console/console-log-symbol.any.js
        console/console-namespace-object-class-string.any.js
        hr-time/basic.any.js
        hr-time/monotonic-clock.any.js
        user-timing/clear_all_marks.any.js
        user-timing/clear_all_measures.any.js
        user-timing/clear_non_existent_mark.any.js
        user-timing/clear_non_existent_measure.any.js
        user-timing/clear_one_measure.any.js
        user-timing/entry_type.any.js
        user-timing/mark-entry-constructor.any.js
        user-timing/mark-errors.any.js
        user-timing/mark-measure-return-objects.any.js
        user-timing/mark.any.js
        user-timing/measure-l3.any.js
        user-timing/measure_syntax_err.any.js
        user-timing/structured-serialize-detail.any.js
        user-timing/user_timing_exists.any.js
        )
        set(WORKERLET_WPT_REGISTERED_PATHS_FILE "${WORKERLET_GENERATED_DIR}/wpt-registered-paths.txt")
        string(REPLACE ";" "\n" WORKERLET_WPT_REGISTERED_PATHS_TEXT "${WORKERLET_WPT_BATCH1}")
        file(GENERATE OUTPUT "${WORKERLET_WPT_REGISTERED_PATHS_FILE}" CONTENT
            "${WORKERLET_WPT_REGISTERED_PATHS_TEXT}\n")
        set(WORKERLET_WPT_FIXTURE_TARGETS)
        set(WORKERLET_WPT_TEST_IDS)
        set(WORKERLET_WPT_INPUT_PATHS resources/testharness.js)
        foreach(WORKERLET_WPT_PATH IN LISTS WORKERLET_WPT_BATCH1)
            if(NOT EXISTS "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}")
                message(FATAL_ERROR "locked WPT path is missing: ${WORKERLET_WPT_PATH}")
            endif()
            string(MAKE_C_IDENTIFIER "${WORKERLET_WPT_PATH}" WORKERLET_WPT_TEST_ID)
            set("WORKERLET_WPT_SOURCE_URL_${WORKERLET_WPT_TEST_ID}"
                "https://wpt.local/${WORKERLET_WPT_PATH}")
            set(WORKERLET_WPT_SOURCE "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}")
            set(WORKERLET_WPT_SOURCE_DEPS "${WORKERLET_WPT_SOURCE}")
            if(WORKERLET_WPT_PATH MATCHES
                "^encoding/legacy-mb-(tchinese/big5/big5|japanese/euc-jp/eucjp|japanese/shift_jis/sjis|korean/euc-kr/euckr)-decode\\.html$")
                set(WORKERLET_WPT_SOURCE
                    "${WORKERLET_GENERATED_DIR}/wpt-${WORKERLET_WPT_TEST_ID}-combined.js")
                set(WORKERLET_WPT_INDEX_SOURCES)
                if(WORKERLET_WPT_PATH MATCHES "tchinese/big5")
                    list(APPEND WORKERLET_WPT_INDEX_SOURCES
                        "${WORKERLET_WPT_ROOT}/encoding/legacy-mb-tchinese/big5/big5_index.js")
                elseif(WORKERLET_WPT_PATH MATCHES "japanese/euc-jp")
                    list(APPEND WORKERLET_WPT_INDEX_SOURCES
                        "${WORKERLET_WPT_ROOT}/encoding/legacy-mb-japanese/euc-jp/jis0208_index.js"
                        "${WORKERLET_WPT_ROOT}/encoding/legacy-mb-japanese/euc-jp/jis0212_index.js")
                elseif(WORKERLET_WPT_PATH MATCHES "japanese/shift_jis")
                    list(APPEND WORKERLET_WPT_INDEX_SOURCES
                        "${WORKERLET_WPT_ROOT}/encoding/legacy-mb-japanese/shift_jis/jis0208_index.js")
                elseif(WORKERLET_WPT_PATH MATCHES "korean/euc-kr")
                    list(APPEND WORKERLET_WPT_INDEX_SOURCES
                        "${WORKERLET_WPT_ROOT}/encoding/legacy-mb-korean/euc-kr/euckr_index.js")
                endif()
                add_custom_command(OUTPUT "${WORKERLET_WPT_SOURCE}" COMMAND node
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs" "${WORKERLET_WPT_SOURCE}"
                    ${WORKERLET_WPT_INDEX_SOURCES}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/multibyte-index-decoder.js" DEPENDS
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    ${WORKERLET_WPT_INDEX_SOURCES}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/multibyte-index-decoder.js"
                    "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}" VERBATIM)
                list(APPEND WORKERLET_WPT_SOURCE_DEPS
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    ${WORKERLET_WPT_INDEX_SOURCES}
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/multibyte-index-decoder.js")
            elseif(WORKERLET_WPT_PATH MATCHES "\\.html$")
                set(WORKERLET_WPT_SOURCE
                    "${WORKERLET_GENERATED_DIR}/wpt-${WORKERLET_WPT_TEST_ID}-inline.js")
                add_custom_command(OUTPUT "${WORKERLET_WPT_SOURCE}" COMMAND node
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/extract-inline-script.mjs"
                    "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}" "${WORKERLET_WPT_SOURCE}" DEPENDS
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/extract-inline-script.mjs"
                    "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}" VERBATIM)
                list(APPEND WORKERLET_WPT_SOURCE_DEPS
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/extract-inline-script.mjs")
            elseif(WORKERLET_WPT_PATH STREQUAL "encoding/single-byte-decoder.any.js")
                set(WORKERLET_WPT_SOURCE
                    "${WORKERLET_GENERATED_DIR}/wpt-${WORKERLET_WPT_TEST_ID}-combined.js")
                set(WORKERLET_WPT_ENCODINGS "${WORKERLET_WPT_ROOT}/encoding/resources/encodings.js")
                set(WORKERLET_WPT_SINGLE_BYTE_INDEXES
                    "${WORKERLET_WPT_ROOT}/encoding/resources/single-byte-decoder.js")
                add_custom_command(OUTPUT "${WORKERLET_WPT_SOURCE}" COMMAND node
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs" "${WORKERLET_WPT_SOURCE}"
                    "${WORKERLET_WPT_ENCODINGS}" "${WORKERLET_WPT_SINGLE_BYTE_INDEXES}"
                    "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}" DEPENDS
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    "${WORKERLET_WPT_ENCODINGS}" "${WORKERLET_WPT_SINGLE_BYTE_INDEXES}"
                    "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}" VERBATIM)
                list(APPEND WORKERLET_WPT_SOURCE_DEPS
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    "${WORKERLET_WPT_ENCODINGS}" "${WORKERLET_WPT_SINGLE_BYTE_INDEXES}")
            elseif(WORKERLET_WPT_PATH STREQUAL "encoding/legacy-mb-schinese/gb18030/gb18030-decoder.any.js")
                set(WORKERLET_WPT_SOURCE
                    "${WORKERLET_GENERATED_DIR}/wpt-${WORKERLET_WPT_TEST_ID}-combined.js")
                set(WORKERLET_WPT_GB18030_RANGES
                    "${WORKERLET_WPT_ROOT}/encoding/legacy-mb-schinese/gb18030/resources/ranges.js")
                add_custom_command(OUTPUT "${WORKERLET_WPT_SOURCE}" COMMAND node
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs" "${WORKERLET_WPT_SOURCE}"
                    "${WORKERLET_WPT_GB18030_RANGES}" "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}"
                    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    "${WORKERLET_WPT_GB18030_RANGES}" "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}"
                    VERBATIM)
                list(APPEND WORKERLET_WPT_SOURCE_DEPS
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    "${WORKERLET_WPT_GB18030_RANGES}")
            elseif(WORKERLET_WPT_PATH MATCHES
                "^encoding/(api-invalid-label|api-replacement-encodings|encodeInto|textdecoder-copy|textdecoder-labels|textdecoder-streaming|textencoder-constructor-non-utf)\\.any\\.js$")
                set(WORKERLET_WPT_SOURCE
                    "${WORKERLET_GENERATED_DIR}/wpt-${WORKERLET_WPT_TEST_ID}-combined.js")
                set(WORKERLET_WPT_EXTRA_SOURCES)
                if(NOT WORKERLET_WPT_PATH MATCHES "^encoding/(encodeInto|textdecoder-copy)\\.any\\.js$")
                    list(APPEND WORKERLET_WPT_EXTRA_SOURCES
                        "${WORKERLET_WPT_ROOT}/encoding/resources/encodings.js")
                endif()
                if(WORKERLET_WPT_PATH MATCHES
                    "^encoding/(encodeInto|textdecoder-copy|textdecoder-streaming)\\.any\\.js$")
                    list(APPEND WORKERLET_WPT_EXTRA_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/sab.js")
                endif()
                add_custom_command(OUTPUT "${WORKERLET_WPT_SOURCE}" COMMAND node
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs" "${WORKERLET_WPT_SOURCE}"
                    ${WORKERLET_WPT_EXTRA_SOURCES} "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}" DEPENDS
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    ${WORKERLET_WPT_EXTRA_SOURCES} "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}"
                    VERBATIM)
                list(APPEND WORKERLET_WPT_SOURCE_DEPS
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    ${WORKERLET_WPT_EXTRA_SOURCES})
            elseif(WORKERLET_WPT_PATH MATCHES "^encoding/streams/.*\\.any\\.js$")
                set(WORKERLET_WPT_SOURCE
                    "${WORKERLET_GENERATED_DIR}/wpt-${WORKERLET_WPT_TEST_ID}-combined.js")
                set(WORKERLET_WPT_STREAM_SOURCES
                    "${WORKERLET_WPT_ROOT}/encoding/streams/resources/readable-stream-from-array.js"
                    "${WORKERLET_WPT_ROOT}/encoding/streams/resources/readable-stream-to-array.js")
                if(WORKERLET_WPT_PATH STREQUAL "encoding/streams/decode-utf8.any.js")
                    list(APPEND WORKERLET_WPT_STREAM_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/sab.js")
                endif()
                add_custom_command(OUTPUT "${WORKERLET_WPT_SOURCE}" COMMAND node
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs" "${WORKERLET_WPT_SOURCE}"
                    ${WORKERLET_WPT_STREAM_SOURCES} "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}"
                    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    ${WORKERLET_WPT_STREAM_SOURCES} "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}"
                    VERBATIM)
                list(APPEND WORKERLET_WPT_SOURCE_DEPS
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    ${WORKERLET_WPT_STREAM_SOURCES})
            elseif(WORKERLET_WPT_PATH STREQUAL "encoding/idlharness.any.js")
                set(WORKERLET_WPT_SOURCE
                    "${WORKERLET_GENERATED_DIR}/wpt-${WORKERLET_WPT_TEST_ID}-combined.js")
                set(WORKERLET_WPT_IDL_SOURCES
                    "${WORKERLET_GENERATED_DIR}/wpt-${WORKERLET_WPT_TEST_ID}-idl-sources.js")
                set(WORKERLET_WPT_WEBIDL2 "${WORKERLET_WPT_ROOT}/resources/webidl2/lib/webidl2.js")
                set(WORKERLET_WPT_WEBIDL2_NORMALIZED
                    "${WORKERLET_GENERATED_DIR}/wpt-${WORKERLET_WPT_TEST_ID}-webidl2.js")
                set(WORKERLET_WPT_IDLHARNESS "${WORKERLET_WPT_ROOT}/resources/idlharness.js")
                set(WORKERLET_WPT_IDLHARNESS_NORMALIZED
                    "${WORKERLET_GENERATED_DIR}/wpt-${WORKERLET_WPT_TEST_ID}-idlharness.js")
                add_custom_command(OUTPUT "${WORKERLET_WPT_SOURCE}" "${WORKERLET_WPT_IDL_SOURCES}"
                    "${WORKERLET_WPT_WEBIDL2_NORMALIZED}" "${WORKERLET_WPT_IDLHARNESS_NORMALIZED}"
                    COMMAND node "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/generate-idl-sources.mjs"
                    "${WORKERLET_WPT_ROOT}" "${WORKERLET_WPT_IDL_SOURCES}" encoding streams COMMAND node
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/normalize-webidl2.mjs"
                    "${WORKERLET_WPT_WEBIDL2}" "${WORKERLET_WPT_WEBIDL2_NORMALIZED}" COMMAND node
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/normalize-idlharness.mjs"
                    "${WORKERLET_WPT_IDLHARNESS}" "${WORKERLET_WPT_IDLHARNESS_NORMALIZED}" COMMAND node
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs" "${WORKERLET_WPT_SOURCE}"
                    "${WORKERLET_WPT_WEBIDL2_NORMALIZED}" "${WORKERLET_WPT_IDLHARNESS_NORMALIZED}"
                    "${WORKERLET_WPT_IDL_SOURCES}" "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}" DEPENDS
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/generate-idl-sources.mjs"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/normalize-webidl2.mjs"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/normalize-idlharness.mjs"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    "${WORKERLET_WPT_WEBIDL2}" "${WORKERLET_WPT_IDLHARNESS}"
                    "${WORKERLET_WPT_ROOT}/interfaces/encoding.idl"
                    "${WORKERLET_WPT_ROOT}/interfaces/streams.idl"
                    "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}" VERBATIM)
                list(APPEND WORKERLET_WPT_SOURCE_DEPS
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/generate-idl-sources.mjs"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/normalize-webidl2.mjs"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/normalize-idlharness.mjs"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    "${WORKERLET_WPT_WEBIDL2}" "${WORKERLET_WPT_IDLHARNESS}"
                    "${WORKERLET_WPT_ROOT}/interfaces/encoding.idl"
                    "${WORKERLET_WPT_ROOT}/interfaces/streams.idl")
            elseif(WORKERLET_WPT_PATH STREQUAL "url/url-constructor.any.js")
                set(WORKERLET_WPT_SOURCE
                    "${WORKERLET_GENERATED_DIR}/wpt-${WORKERLET_WPT_TEST_ID}-combined.js")
                set(WORKERLET_WPT_RESOURCE_MAP
                    "${WORKERLET_GENERATED_DIR}/wpt-${WORKERLET_WPT_TEST_ID}-resources.js")
                set(WORKERLET_WPT_URL_RESOURCES "url/resources/urltestdata.json"
                    "url/resources/urltestdata-javascript-only.json")
                set(WORKERLET_WPT_URL_RESOURCE_DEPS)
                foreach(WORKERLET_WPT_RESOURCE IN LISTS WORKERLET_WPT_URL_RESOURCES)
                    list(APPEND WORKERLET_WPT_URL_RESOURCE_DEPS
                        "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_RESOURCE}")
                endforeach()
                add_custom_command(OUTPUT "${WORKERLET_WPT_SOURCE}" "${WORKERLET_WPT_RESOURCE_MAP}"
                    COMMAND node "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/generate-resource-map.mjs"
                    "${WORKERLET_WPT_ROOT}" "${WORKERLET_WPT_RESOURCE_MAP}"
                    ${WORKERLET_WPT_URL_RESOURCES} COMMAND node
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs" "${WORKERLET_WPT_SOURCE}"
                    "${WORKERLET_WPT_ROOT}/common/subset-tests-by-key.js"
                    "${WORKERLET_WPT_RESOURCE_MAP}" "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}"
                    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/generate-resource-map.mjs"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    "${WORKERLET_WPT_ROOT}/common/subset-tests-by-key.js"
                    ${WORKERLET_WPT_URL_RESOURCE_DEPS} "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}"
                    VERBATIM)
                list(APPEND WORKERLET_WPT_SOURCE_DEPS
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/generate-resource-map.mjs"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    "${WORKERLET_WPT_ROOT}/common/subset-tests-by-key.js"
                    ${WORKERLET_WPT_URL_RESOURCE_DEPS})
            elseif(WORKERLET_WPT_PATH STREQUAL "url/url-origin.any.js")
                set(WORKERLET_WPT_SOURCE
                    "${WORKERLET_GENERATED_DIR}/wpt-${WORKERLET_WPT_TEST_ID}-combined.js")
                set(WORKERLET_WPT_RESOURCE_MAP
                    "${WORKERLET_GENERATED_DIR}/wpt-${WORKERLET_WPT_TEST_ID}-resources.js")
                set(WORKERLET_WPT_URL_RESOURCES "url/resources/urltestdata.json"
                    "url/resources/urltestdata-javascript-only.json")
                set(WORKERLET_WPT_URL_RESOURCE_DEPS)
                foreach(WORKERLET_WPT_RESOURCE IN LISTS WORKERLET_WPT_URL_RESOURCES)
                    list(APPEND WORKERLET_WPT_URL_RESOURCE_DEPS
                        "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_RESOURCE}")
                endforeach()
                add_custom_command(OUTPUT "${WORKERLET_WPT_SOURCE}" "${WORKERLET_WPT_RESOURCE_MAP}"
                    COMMAND node "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/generate-resource-map.mjs"
                    "${WORKERLET_WPT_ROOT}" "${WORKERLET_WPT_RESOURCE_MAP}"
                    ${WORKERLET_WPT_URL_RESOURCES} COMMAND node
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs" "${WORKERLET_WPT_SOURCE}"
                    "${WORKERLET_WPT_RESOURCE_MAP}" "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}"
                    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/generate-resource-map.mjs"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    ${WORKERLET_WPT_URL_RESOURCE_DEPS} "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}"
                    VERBATIM)
                list(APPEND WORKERLET_WPT_SOURCE_DEPS
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/generate-resource-map.mjs"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    ${WORKERLET_WPT_URL_RESOURCE_DEPS})
            elseif(WORKERLET_WPT_PATH STREQUAL "dom/abort/abort-signal-any.any.js")
                set(WORKERLET_WPT_SOURCE
                    "${WORKERLET_GENERATED_DIR}/wpt-${WORKERLET_WPT_TEST_ID}-combined.js")
                set(WORKERLET_WPT_ABORT_ANY_SUPPORT
                    "${WORKERLET_WPT_ROOT}/dom/abort/resources/abort-signal-any-tests.js")
                add_custom_command(OUTPUT "${WORKERLET_WPT_SOURCE}" COMMAND node
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs" "${WORKERLET_WPT_SOURCE}"
                    "${WORKERLET_WPT_ABORT_ANY_SUPPORT}" "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}"
                    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    "${WORKERLET_WPT_ABORT_ANY_SUPPORT}" "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}"
                    VERBATIM)
                list(APPEND WORKERLET_WPT_SOURCE_DEPS
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    "${WORKERLET_WPT_ABORT_ANY_SUPPORT}")
            elseif(WORKERLET_WPT_PATH MATCHES
                "^user-timing/(mark-entry-constructor|measure-l3)\\.any\\.js$")
                set(WORKERLET_WPT_SOURCE
                    "${WORKERLET_GENERATED_DIR}/wpt-${WORKERLET_WPT_TEST_ID}-combined.js")
                set(WORKERLET_WPT_USER_TIMING_SUPPORT
                    "${WORKERLET_WPT_ROOT}/user-timing/resources/user-timing-helper.js")
                add_custom_command(OUTPUT "${WORKERLET_WPT_SOURCE}" COMMAND node
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs" "${WORKERLET_WPT_SOURCE}"
                    "${WORKERLET_WPT_USER_TIMING_SUPPORT}" "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}"
                    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    "${WORKERLET_WPT_USER_TIMING_SUPPORT}" "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}"
                    VERBATIM)
                list(APPEND WORKERLET_WPT_SOURCE_DEPS
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    "${WORKERLET_WPT_USER_TIMING_SUPPORT}")
            elseif(WORKERLET_WPT_PATH STREQUAL "urlpattern/urlpattern-hasregexpgroups.any.js")
                set(WORKERLET_WPT_SOURCE
                    "${WORKERLET_GENERATED_DIR}/wpt-${WORKERLET_WPT_TEST_ID}-combined.js")
                set(WORKERLET_WPT_URLPATTERN_SUPPORT
                    "${WORKERLET_WPT_ROOT}/urlpattern/resources/urlpattern-hasregexpgroups-tests.js")
                add_custom_command(OUTPUT "${WORKERLET_WPT_SOURCE}" COMMAND node
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs" "${WORKERLET_WPT_SOURCE}"
                    "${WORKERLET_WPT_URLPATTERN_SUPPORT}" "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}"
                    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    "${WORKERLET_WPT_URLPATTERN_SUPPORT}" "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}"
                    VERBATIM)
                list(APPEND WORKERLET_WPT_SOURCE_DEPS
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    "${WORKERLET_WPT_URLPATTERN_SUPPORT}")
            elseif(WORKERLET_WPT_PATH MATCHES
                "^FileAPI/blob/(Blob-constructor|Blob-array-buffer|Blob-bytes|Blob-slice|Blob-text)\\.any\\.js$")
                set(WORKERLET_WPT_SOURCE
                    "${WORKERLET_GENERATED_DIR}/wpt-${WORKERLET_WPT_TEST_ID}-combined.js")
                set(WORKERLET_WPT_BLOB_SUPPORT "${WORKERLET_WPT_ROOT}/FileAPI/support/Blob.js")
                add_custom_command(OUTPUT "${WORKERLET_WPT_SOURCE}" COMMAND node
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs" "${WORKERLET_WPT_SOURCE}"
                    "${WORKERLET_WPT_BLOB_SUPPORT}" "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}"
                    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    "${WORKERLET_WPT_BLOB_SUPPORT}" "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}"
                    VERBATIM)
                list(APPEND WORKERLET_WPT_SOURCE_DEPS
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    "${WORKERLET_WPT_BLOB_SUPPORT}")
            elseif(WORKERLET_WPT_PATH MATCHES
                "^WebCryptoAPI/(digest/digest|encrypt_decrypt/aes_(cbc|ctr|gcm)|sign_verify/(ecdsa|eddsa_curve25519|hmac))\\.https\\.any\\.js$")
                set(WORKERLET_WPT_SOURCE
                    "${WORKERLET_GENERATED_DIR}/wpt-${WORKERLET_WPT_TEST_ID}-combined.js")
                set(WORKERLET_WPT_CRYPTO_SUPPORT "${WORKERLET_WPT_ROOT}/WebCryptoAPI/util/helpers.js")
                if(WORKERLET_WPT_PATH STREQUAL "WebCryptoAPI/encrypt_decrypt/aes_cbc.https.any.js")
                    list(APPEND WORKERLET_WPT_CRYPTO_SUPPORT
                        "${WORKERLET_WPT_ROOT}/WebCryptoAPI/encrypt_decrypt/aes_cbc_vectors.js"
                        "${WORKERLET_WPT_ROOT}/WebCryptoAPI/encrypt_decrypt/aes.js")
                elseif(WORKERLET_WPT_PATH STREQUAL "WebCryptoAPI/encrypt_decrypt/aes_ctr.https.any.js")
                    list(APPEND WORKERLET_WPT_CRYPTO_SUPPORT
                        "${WORKERLET_WPT_ROOT}/WebCryptoAPI/encrypt_decrypt/aes_ctr_vectors.js"
                        "${WORKERLET_WPT_ROOT}/WebCryptoAPI/encrypt_decrypt/aes.js")
                elseif(WORKERLET_WPT_PATH STREQUAL "WebCryptoAPI/encrypt_decrypt/aes_gcm.https.any.js")
                    list(APPEND WORKERLET_WPT_CRYPTO_SUPPORT
                        "${WORKERLET_WPT_ROOT}/WebCryptoAPI/encrypt_decrypt/aes_gcm_96_iv_fixtures.js"
                        "${WORKERLET_WPT_ROOT}/WebCryptoAPI/encrypt_decrypt/aes_gcm_vectors.js"
                        "${WORKERLET_WPT_ROOT}/WebCryptoAPI/encrypt_decrypt/aes.js")
                elseif(WORKERLET_WPT_PATH STREQUAL "WebCryptoAPI/sign_verify/ecdsa.https.any.js")
                    list(APPEND WORKERLET_WPT_CRYPTO_SUPPORT
                        "${WORKERLET_WPT_ROOT}/WebCryptoAPI/sign_verify/ecdsa_vectors.js"
                        "${WORKERLET_WPT_ROOT}/WebCryptoAPI/sign_verify/ecdsa.js")
                elseif(WORKERLET_WPT_PATH STREQUAL "WebCryptoAPI/sign_verify/eddsa_curve25519.https.any.js")
                    list(APPEND WORKERLET_WPT_CRYPTO_SUPPORT
                        "${WORKERLET_WPT_ROOT}/WebCryptoAPI/sign_verify/eddsa_vectors.js"
                        "${WORKERLET_WPT_ROOT}/WebCryptoAPI/sign_verify/eddsa.js")
                elseif(WORKERLET_WPT_PATH STREQUAL "WebCryptoAPI/sign_verify/hmac.https.any.js")
                    list(APPEND WORKERLET_WPT_CRYPTO_SUPPORT
                        "${WORKERLET_WPT_ROOT}/WebCryptoAPI/sign_verify/hmac_vectors.js"
                        "${WORKERLET_WPT_ROOT}/WebCryptoAPI/sign_verify/hmac.js")
                endif()
                add_custom_command(OUTPUT "${WORKERLET_WPT_SOURCE}" COMMAND node
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs" "${WORKERLET_WPT_SOURCE}"
                    ${WORKERLET_WPT_CRYPTO_SUPPORT} "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}"
                    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    ${WORKERLET_WPT_CRYPTO_SUPPORT} "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}"
                    VERBATIM)
                list(APPEND WORKERLET_WPT_SOURCE_DEPS
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    ${WORKERLET_WPT_CRYPTO_SUPPORT})
            elseif(WORKERLET_WPT_PATH STREQUAL "compression/compression-stream.any.js")
                set(WORKERLET_WPT_SOURCE
                    "${WORKERLET_GENERATED_DIR}/wpt-${WORKERLET_WPT_TEST_ID}-combined.js")
                set(WORKERLET_WPT_RESOURCE_MAP
                    "${WORKERLET_GENERATED_DIR}/wpt-${WORKERLET_WPT_TEST_ID}-resources.js")
                set(WORKERLET_WPT_COMPRESSION_RESOURCES "media/foo.vtt"
                    "media/test-av-384k-44100Hz-1ch-320x240-30fps-10kfr.webm")
                set(WORKERLET_WPT_COMPRESSION_RESOURCE_DEPS)
                foreach(WORKERLET_WPT_RESOURCE IN LISTS WORKERLET_WPT_COMPRESSION_RESOURCES)
                    list(APPEND WORKERLET_WPT_COMPRESSION_RESOURCE_DEPS
                        "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_RESOURCE}")
                endforeach()
                add_custom_command(OUTPUT "${WORKERLET_WPT_SOURCE}" "${WORKERLET_WPT_RESOURCE_MAP}"
                    COMMAND node "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/generate-resource-map.mjs"
                    "${WORKERLET_WPT_ROOT}" "${WORKERLET_WPT_RESOURCE_MAP}"
                    ${WORKERLET_WPT_COMPRESSION_RESOURCES} COMMAND node
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs" "${WORKERLET_WPT_SOURCE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/compression-decompress.js"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/compression-formats-profile.js"
                    "${WORKERLET_WPT_RESOURCE_MAP}" "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}"
                    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/generate-resource-map.mjs"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/compression-decompress.js"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/compression-formats-profile.js"
                    ${WORKERLET_WPT_COMPRESSION_RESOURCE_DEPS}
                    "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}" VERBATIM)
                list(APPEND WORKERLET_WPT_SOURCE_DEPS
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/generate-resource-map.mjs"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/compression-decompress.js"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/compression-formats-profile.js"
                    ${WORKERLET_WPT_COMPRESSION_RESOURCE_DEPS})
            elseif(WORKERLET_WPT_PATH MATCHES
                "^wasm/(jsapi/(constructor/(compile|instantiate|instantiate-bad-imports|validate)|memory/(constructor|grow)|table/(constructor|grow)|global/(constructor|value-get-set))|webapi/instantiateStreaming(-bad-imports)?)\\.any\\.js$")
                set(WORKERLET_WPT_SOURCE
                    "${WORKERLET_GENERATED_DIR}/wpt-${WORKERLET_WPT_TEST_ID}-combined.js")
                set(WORKERLET_WPT_WASM_SUPPORT)
                if(WORKERLET_WPT_PATH MATCHES "^wasm/jsapi/constructor/(compile|validate)\\.any\\.js$")
                    list(APPEND WORKERLET_WPT_WASM_SUPPORT
                        "${WORKERLET_WPT_ROOT}/wasm/jsapi/wasm-module-builder.js")
                elseif(WORKERLET_WPT_PATH MATCHES
                    "^wasm/(jsapi/constructor/instantiate-bad-imports|webapi/instantiateStreaming-bad-imports)\\.any\\.js$")
                    list(APPEND WORKERLET_WPT_WASM_SUPPORT
                        "${WORKERLET_WPT_ROOT}/wasm/jsapi/wasm-module-builder.js"
                        "${WORKERLET_WPT_ROOT}/wasm/jsapi/bad-imports.js")
                elseif(WORKERLET_WPT_PATH STREQUAL "wasm/jsapi/constructor/instantiate.any.js")
                    list(APPEND WORKERLET_WPT_WASM_SUPPORT
                        "${WORKERLET_WPT_ROOT}/wasm/jsapi/wasm-module-builder.js"
                        "${WORKERLET_WPT_ROOT}/wasm/jsapi/assertions.js"
                        "${WORKERLET_WPT_ROOT}/wasm/jsapi/instanceTestFactory.js")
                elseif(WORKERLET_WPT_PATH STREQUAL "wasm/jsapi/memory/constructor.any.js")
                    list(APPEND WORKERLET_WPT_WASM_SUPPORT
                        "${WORKERLET_WPT_ROOT}/wasm/jsapi/assertions.js"
                        "${WORKERLET_WPT_ROOT}/wasm/jsapi/memory/assertions.js")
                elseif(WORKERLET_WPT_PATH STREQUAL "wasm/jsapi/table/constructor.any.js")
                    list(APPEND WORKERLET_WPT_WASM_SUPPORT
                        "${WORKERLET_WPT_ROOT}/wasm/jsapi/wasm-module-builder.js"
                        "${WORKERLET_WPT_ROOT}/wasm/jsapi/assertions.js"
                        "${WORKERLET_WPT_ROOT}/wasm/jsapi/table/assertions.js")
                elseif(WORKERLET_WPT_PATH STREQUAL "wasm/jsapi/table/grow.any.js")
                    list(APPEND WORKERLET_WPT_WASM_SUPPORT
                        "${WORKERLET_WPT_ROOT}/wasm/jsapi/wasm-module-builder.js"
                        "${WORKERLET_WPT_ROOT}/wasm/jsapi/table/assertions.js")
                elseif(WORKERLET_WPT_PATH STREQUAL "wasm/jsapi/global/constructor.any.js")
                    list(APPEND WORKERLET_WPT_WASM_SUPPORT "${WORKERLET_WPT_ROOT}/wasm/jsapi/assertions.js")
                elseif(WORKERLET_WPT_PATH STREQUAL "wasm/webapi/instantiateStreaming.any.js")
                    list(APPEND WORKERLET_WPT_WASM_SUPPORT
                        "${WORKERLET_WPT_ROOT}/wasm/jsapi/wasm-module-builder.js"
                        "${WORKERLET_WPT_ROOT}/wasm/jsapi/assertions.js"
                        "${WORKERLET_WPT_ROOT}/wasm/jsapi/instanceTestFactory.js")
                else()
                    list(APPEND WORKERLET_WPT_WASM_SUPPORT
                        "${WORKERLET_WPT_ROOT}/wasm/jsapi/memory/assertions.js")
                endif()
                add_custom_command(OUTPUT "${WORKERLET_WPT_SOURCE}" COMMAND node
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs" "${WORKERLET_WPT_SOURCE}"
                    ${WORKERLET_WPT_WASM_SUPPORT} "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}" DEPENDS
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    ${WORKERLET_WPT_WASM_SUPPORT} "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}" VERBATIM)
                list(APPEND WORKERLET_WPT_SOURCE_DEPS
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/concat-sources.mjs"
                    ${WORKERLET_WPT_WASM_SUPPORT})
            endif()
            if(WORKERLET_WPT_PATH STREQUAL
                "html/webappapis/scripting/processing-model-2/unhandled-promise-rejections/support/promise-rejection-events.js")
                set(WORKERLET_WPT_SOURCE
                    "${WORKERLET_GENERATED_DIR}/wpt-${WORKERLET_WPT_TEST_ID}-guarded.js")
                add_custom_command(OUTPUT "${WORKERLET_WPT_SOURCE}" COMMAND
                    "${WORKERLET_NODE_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/guard-rejection-events.mjs"
                    "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}" "${WORKERLET_WPT_SOURCE}" DEPENDS
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/guard-rejection-events.mjs"
                    "${WORKERLET_WPT_ROOT}/${WORKERLET_WPT_PATH}" VERBATIM)
                list(APPEND WORKERLET_WPT_SOURCE_DEPS
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/guard-rejection-events.mjs")
            endif()
            set(WORKERLET_WPT_ENV "${WORKERLET_GENERATED_DIR}/wpt-${WORKERLET_WPT_TEST_ID}-env.js")
            set(WORKERLET_WPT_ENV_SOURCE
                "Object.defineProperty(globalThis, 'location', { configurable: true, value: Object.freeze({ href: '${WORKERLET_WPT_SOURCE_URL_${WORKERLET_WPT_TEST_ID}}' }) });\n")
            if(WORKERLET_WPT_PATH MATCHES "tchinese/big5")
                string(APPEND WORKERLET_WPT_ENV_SOURCE "globalThis.__wptEncoding = 'big5';\n")
            elseif(WORKERLET_WPT_PATH MATCHES "japanese/euc-jp")
                string(APPEND WORKERLET_WPT_ENV_SOURCE "globalThis.__wptEncoding = 'euc-jp';\n")
            elseif(WORKERLET_WPT_PATH MATCHES "japanese/shift_jis")
                string(APPEND WORKERLET_WPT_ENV_SOURCE "globalThis.__wptEncoding = 'shift_jis';\n")
            elseif(WORKERLET_WPT_PATH MATCHES "korean/euc-kr")
                string(APPEND WORKERLET_WPT_ENV_SOURCE "globalThis.__wptEncoding = 'euc-kr';\n")
            endif()
            if(WORKERLET_WPT_PATH STREQUAL "encoding/idlharness.any.js")
                string(APPEND WORKERLET_WPT_ENV_SOURCE
                    "class DedicatedWorkerGlobalScope { static [Symbol.hasInstance](value) { return value === globalThis; } }\nObject.defineProperty(globalThis, 'DedicatedWorkerGlobalScope', { configurable: true, value: DedicatedWorkerGlobalScope });\n")
            endif()
            if(WORKERLET_WPT_PATH STREQUAL "encoding/single-byte-decoder.any.js")
                set(WORKERLET_WPT_ENV_SOURCE
                    "Object.defineProperty(globalThis, 'location', { configurable: true, value: Object.freeze({ href: '${WORKERLET_WPT_SOURCE_URL_${WORKERLET_WPT_TEST_ID}}?TextDecoder', search: '?TextDecoder' }) });\n")
            endif()
            if(WORKERLET_WPT_PATH STREQUAL "encoding/textdecoder-fatal-single-byte.any.js")
                string(APPEND WORKERLET_WPT_ENV_SOURCE
                    "Object.defineProperty(globalThis, 'subsetTest', { configurable: true, value(harness, callback, name) { return harness(callback, name); } });\n")
            endif()
            if(WORKERLET_WPT_PATH STREQUAL "encoding/api-invalid-label.any.js")
                string(APPEND WORKERLET_WPT_ENV_SOURCE
                    "Object.defineProperty(globalThis, 'subsetTest', { configurable: true, value(harness, callback, name) { return harness(callback, name); } });\n")
            endif()
            set(WORKERLET_EXPECTED_VARIABLE "WORKERLET_WPT_EXPECTED_FAILURES_${WORKERLET_WPT_TEST_ID}")
            if(DEFINED ${WORKERLET_EXPECTED_VARIABLE})
                string(APPEND WORKERLET_WPT_ENV_SOURCE
                    "Object.defineProperty(globalThis, '__wptExpectedFailures', { configurable: true, value: Object.freeze([${${WORKERLET_EXPECTED_VARIABLE}}]) });\n")
            endif()
            if(WORKERLET_WPT_PATH STREQUAL
                "html/webappapis/scripting/processing-model-2/unhandled-promise-rejections/support/promise-rejection-events.js")
                string(APPEND WORKERLET_WPT_ENV_SOURCE
                    "Object.defineProperty(globalThis, 'createImageBitmap', { configurable: true, value() { return Promise.reject(new DOMException('', 'InvalidStateError')); } });\n")
            endif()
            file(GENERATE OUTPUT "${WORKERLET_WPT_ENV}" CONTENT "${WORKERLET_WPT_ENV_SOURCE}")
            set(WORKERLET_WPT_REALM_SOURCE
                "${WORKERLET_GENERATED_DIR}/wpt-${WORKERLET_WPT_TEST_ID}-realm.js")
            add_custom_command(OUTPUT "${WORKERLET_WPT_REALM_SOURCE}" COMMAND
                "${WORKERLET_NODE_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/wrap-realm-source.mjs" "${WORKERLET_WPT_SOURCE}"
                "${WORKERLET_WPT_REALM_SOURCE}" DEPENDS
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/wrap-realm-source.mjs"
                ${WORKERLET_WPT_SOURCE_DEPS} "${WORKERLET_WPT_SOURCE}" VERBATIM)
            set(WORKERLET_WPT_ENTRY "${WORKERLET_GENERATED_DIR}/wpt-${WORKERLET_WPT_TEST_ID}-entry.js")
            string(CONCAT WORKERLET_WPT_ENTRY_SOURCE "import '${WORKERLET_WPT_ENV}';\n"
                "import '${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/adapter.js';\n"
                "import '${WORKERLET_WPT_REALM_SOURCE}';\n"
                "import app from '${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/app.js';\n"
                "export default app;\n")
            file(GENERATE OUTPUT "${WORKERLET_WPT_ENTRY}" CONTENT "${WORKERLET_WPT_ENTRY_SOURCE}")
            set(WORKERLET_WPT_FIXTURE "${WORKERLET_GENERATED_DIR}/test-wpt-${WORKERLET_WPT_TEST_ID}.js")
            add_custom_command(OUTPUT "${WORKERLET_WPT_FIXTURE}" COMMAND "${WORKERLET_ESBUILD}"
                "${WORKERLET_WPT_ENTRY}" --bundle --target=esnext --platform=neutral --format=esm
                "--outfile=${WORKERLET_WPT_FIXTURE}" DEPENDS
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/adapter.js"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/app.js" "${WORKERLET_WPT_ENV}"
                ${WORKERLET_WPT_SOURCE_DEPS} "${WORKERLET_WPT_SOURCE}" "${WORKERLET_WPT_REALM_SOURCE}"
                "${WORKERLET_WPT_ENTRY}" VERBATIM)
            set(WORKERLET_WPT_FIXTURE_TARGET "test-wpt-${WORKERLET_WPT_TEST_ID}-fixture")
            add_custom_target("${WORKERLET_WPT_FIXTURE_TARGET}" DEPENDS "${WORKERLET_WPT_FIXTURE}")
            list(APPEND WORKERLET_WPT_FIXTURE_TARGETS "${WORKERLET_WPT_FIXTURE_TARGET}")
            list(APPEND WORKERLET_WPT_TEST_IDS "${WORKERLET_WPT_TEST_ID}")
            foreach(WORKERLET_WPT_DEP IN LISTS WORKERLET_WPT_SOURCE_DEPS)
                string(FIND "${WORKERLET_WPT_DEP}" "${WORKERLET_WPT_ROOT}/" WORKERLET_WPT_DEP_PREFIX)
                if(WORKERLET_WPT_DEP_PREFIX EQUAL 0)
                    file(RELATIVE_PATH WORKERLET_WPT_RELATIVE_DEP "${WORKERLET_WPT_ROOT}"
                        "${WORKERLET_WPT_DEP}")
                    list(APPEND WORKERLET_WPT_INPUT_PATHS "${WORKERLET_WPT_RELATIVE_DEP}")
                endif()
            endforeach()
            set("WORKERLET_WPT_FIXTURE_${WORKERLET_WPT_TEST_ID}" "${WORKERLET_WPT_FIXTURE}")
        endforeach()
        list(REMOVE_DUPLICATES WORKERLET_WPT_INPUT_PATHS)
        list(SORT WORKERLET_WPT_INPUT_PATHS)
        string(REPLACE ";" "\n" WORKERLET_WPT_INPUT_PATHS_TEXT "${WORKERLET_WPT_INPUT_PATHS}")
        set(WORKERLET_WPT_INPUT_LIST "${WORKERLET_GENERATED_DIR}/wpt-input-paths.txt")
        file(GENERATE OUTPUT "${WORKERLET_WPT_INPUT_LIST}" CONTENT "${WORKERLET_WPT_INPUT_PATHS_TEXT}\n")
        set(WORKERLET_WPT_AUDIT_COMMAND "${WORKERLET_NODE_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/audit-source.mjs" "${WORKERLET_WPT_ROOT}"
            "${WORKERLET_WPT_REVISION}" "${WORKERLET_WPT_INPUT_LIST}")
        add_custom_target(test-wpt-source-integrity COMMAND ${WORKERLET_WPT_AUDIT_COMMAND} VERBATIM)
        foreach(WORKERLET_WPT_FIXTURE_TARGET IN LISTS WORKERLET_WPT_FIXTURE_TARGETS)
            add_dependencies("${WORKERLET_WPT_FIXTURE_TARGET}" test-wpt-source-integrity)
        endforeach()
        workerlet_register_test(wpt_source_integrity TIMEOUT 60 LABELS "conformance" FIXTURES_SETUP
            workerlet_wpt_source COMMAND ${WORKERLET_WPT_AUDIT_COMMAND})
        workerlet_register_test(gb18030_ranges_generated TIMEOUT 30 LABELS "conformance;encoding"
            FIXTURES_REQUIRED workerlet_wpt_source COMMAND "${WORKERLET_NODE_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate-gb18030-ranges.mjs" "${WORKERLET_WPT_ROOT}"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/worker/encoding_data/gb18030_ranges.inc" --check)
        workerlet_register_test(multibyte_indexes_generated TIMEOUT 30 LABELS "conformance;encoding"
            FIXTURES_REQUIRED workerlet_wpt_source COMMAND "${WORKERLET_NODE_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate-multibyte-indexes.mjs" "${WORKERLET_WPT_ROOT}"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/worker/encoding_data/multibyte_indexes.inc" --check)
        workerlet_register_test(single_byte_indexes_generated TIMEOUT 30 LABELS "conformance;encoding"
            FIXTURES_REQUIRED workerlet_wpt_source COMMAND "${WORKERLET_NODE_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate-single-byte-indexes.mjs" "${WORKERLET_WPT_ROOT}"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/worker/encoding_data/single_byte_indexes.inc" --check)
    endif()
    find_package(Threads REQUIRED)
    workerlet_add_cc_test(test-worker-integration SOURCES tests/test_worker_integration.cc
        tests/wpt_report.cc LIBS workerlet_runtime Threads::Threads INCLUDES tests DEPENDS
        test-fetch-fixture test-global-surface-fixture test-p1-platform-fixture test-wasm-fixture
        ${WORKERLET_WASM_EDGE_FIXTURE_TARGETS})
    if(WORKERLET_WPT_ROOT)
        add_dependencies(test-worker-integration ${WORKERLET_WPT_FIXTURE_TARGETS})
    endif()
    workerlet_register_test(worker_global_surface TIMEOUT 20 COMMAND test-worker-integration
        $<TARGET_FILE:workerlet-core> "${WORKERLET_GLOBAL_SURFACE_FIXTURE}")
    workerlet_add_cc_test(test-worker-end-after-response SOURCES tests/test_worker_end_after_response.cc
        LIBS workerlet_runtime INCLUDES tests)
    workerlet_register_test(worker_end_after_response TIMEOUT 20 COMMAND test-worker-end-after-response
        $<TARGET_FILE:workerlet-core> "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/ipc-sync-response.js")
    workerlet_add_cc_test(test-worker-exit-fields SOURCES tests/test_worker_exit_fields.cc LIBS
        workerlet_runtime INCLUDES tests)
    workerlet_register_test(worker_exit_fields TIMEOUT 20 COMMAND test-worker-exit-fields
        $<TARGET_FILE:workerlet-core> "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/ipc-sync-response.js")
    foreach(WORKERLET_EXIT_MODE IN ITEMS cleared-timer retained-timer poisoned-timer gc-cycle
        denied-empty denied-known denied-stream)
        string(REPLACE "-" "_" WORKERLET_EXIT_NAME "${WORKERLET_EXIT_MODE}")
        workerlet_register_test("worker_exit_${WORKERLET_EXIT_NAME}" TIMEOUT 20 LABELS "worker;exit"
            COMMAND test-worker-integration $<TARGET_FILE:workerlet-core>
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/worker-exit-timer.js"
            "exit-${WORKERLET_EXIT_MODE}")
    endforeach()
    workerlet_register_test(worker_bodyless_end_failure TIMEOUT 20 COMMAND test-worker-integration
        $<TARGET_FILE:workerlet-core> "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/ipc-sync-response.js"
        bodyless-end-failure)
    workerlet_register_test(worker_incoming_request_fast_path TIMEOUT 20 COMMAND test-worker-integration
        $<TARGET_FILE:workerlet-core>
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/incoming-request-fast-path.js"
        incoming-request-fast-path)
    workerlet_register_test(worker_incoming_request_invalid_header_name TIMEOUT 20 COMMAND
        test-worker-integration $<TARGET_FILE:workerlet-core>
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/ipc-sync-response.js" invalid-request-header-name)
    workerlet_register_test(worker_incoming_request_invalid_header_value TIMEOUT 20 COMMAND
        test-worker-integration $<TARGET_FILE:workerlet-core>
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/ipc-sync-response.js" invalid-request-header-value)
    workerlet_register_test(worker_response_stream_adversarial TIMEOUT 20 COMMAND
        test-worker-integration $<TARGET_FILE:workerlet-core>
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/stream-response-adversarial.js"
        stream-response-adversarial)
    workerlet_register_test(worker_wasm_minimal TIMEOUT 20 COMMAND test-worker-integration
        $<TARGET_FILE:workerlet-core> "${WORKERLET_WASM_FIXTURE}" wasm)
    foreach(WORKERLET_WASM_EDGE_TEST_ID IN LISTS WORKERLET_WASM_EDGE_TEST_IDS)
        set(WORKERLET_WASM_EDGE_FIXTURE_VAR "WORKERLET_WASM_EDGE_FIXTURE_${WORKERLET_WASM_EDGE_TEST_ID}")
        workerlet_register_test("worker_wasm_${WORKERLET_WASM_EDGE_TEST_ID}" TIMEOUT 20 COMMAND
            test-worker-integration $<TARGET_FILE:workerlet-core>
            "${${WORKERLET_WASM_EDGE_FIXTURE_VAR}}" wasm)
    endforeach()
    workerlet_register_test(wasm_resource_limit_constants TIMEOUT 30 COMMAND "${CMAKE_COMMAND}"
        "-DWORKERLET_WASM_C_SOURCE=${WORKERLET_TXIKI_OVERLAY}/src/wasm.c"
        "-DWORKERLET_WASM_JS_SOURCE=${WORKERLET_TXIKI_OVERLAY}/src/js/polyfills/wasm.js"
        "-DWORKERLET_WASM_FIXTURE_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/wasm-minimal.js" -P
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/AuditWasmLimits.cmake")
    workerlet_register_test(wasm_resource_limit_negative_controls TIMEOUT 30 COMMAND "${CMAKE_COMMAND}"
        "-DWORKERLET_WASM_AUDIT_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/cmake/AuditWasmLimits.cmake"
        "-DWORKERLET_WASM_C_SOURCE=${WORKERLET_TXIKI_OVERLAY}/src/wasm.c"
        "-DWORKERLET_WASM_JS_SOURCE=${WORKERLET_TXIKI_OVERLAY}/src/js/polyfills/wasm.js"
        "-DWORKERLET_WASM_FIXTURE_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/wasm-minimal.js"
        "-DWORKERLET_TEST_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/Testing/wasm-limits-negative" -P
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/TestWasmLimitsNegative.cmake")
    workerlet_register_test(wpt_metadata_manifest COMMAND "${WORKERLET_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/audit-metadata.mjs"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/manifest.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/docs/reference/web-conformance.md")
    workerlet_register_test(wpt_metadata_negative_controls COMMAND "${WORKERLET_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/audit-metadata.test.mjs"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/manifest.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/docs/reference/web-conformance.md")
    workerlet_register_test(wpt_report_contract_controls COMMAND "${WORKERLET_NODE_EXECUTABLE}" --test
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/report-contract.test.mjs")
    workerlet_register_test(wpt_adapter_contract_controls COMMAND "${WORKERLET_NODE_EXECUTABLE}" --test
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/adapter-contract.test.mjs")
    workerlet_register_test(wpt_source_integrity_controls COMMAND "${WORKERLET_NODE_EXECUTABLE}" --test
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/audit-source.test.mjs")
    workerlet_register_test(workerd_wpt_profile_metadata COMMAND "${WORKERLET_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/workerd-wpt-profile.mjs" metadata)
    workerlet_register_test(workerd_wpt_profile_controls COMMAND "${WORKERLET_NODE_EXECUTABLE}" --test
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_wpt_profile.mjs")
    set_tests_properties(workerd_wpt_profile_metadata workerd_wpt_profile_controls PROPERTIES TIMEOUT 30
        LABELS "conformance;workerd-profile")
    workerlet_register_test(workerd_wpt_profile_v2_metadata COMMAND "${WORKERLET_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/workerd-wpt-profile-v2.mjs" metadata)
    workerlet_register_test(workerd_wpt_profile_v2_controls COMMAND "${WORKERLET_NODE_EXECUTABLE}"
        --test "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_wpt_profile_v2.mjs")
    set_tests_properties(workerd_wpt_profile_v2_metadata workerd_wpt_profile_v2_controls PROPERTIES
        TIMEOUT 30 LABELS "conformance;workerd-profile")
    if(WORKERLET_WPT_ROOT)
        workerlet_register_test(wpt_rejection_presence_controls TIMEOUT 30 LABELS "conformance"
            FIXTURES_REQUIRED workerlet_wpt_source ENVIRONMENT
            "WORKERLET_WPT_ROOT=${WORKERLET_WPT_ROOT}" COMMAND "${WORKERLET_NODE_EXECUTABLE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/guard-rejection-events.test.mjs")
        workerlet_register_test(wpt_rejection_presence_runtime_controls TIMEOUT 60 LABELS "conformance"
            FIXTURES_REQUIRED workerlet_wpt_source COMMAND "${WORKERLET_NODE_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/guard-rejection-runtime.mjs" --source
            "${CMAKE_CURRENT_SOURCE_DIR}" --wpt-root "${WORKERLET_WPT_ROOT}" --integration
            $<TARGET_FILE:test-worker-integration> --worker $<TARGET_FILE:workerlet-core> --esbuild
            "${WORKERLET_ESBUILD}")
        set_tests_properties(wpt_adapter_contract_controls PROPERTIES FIXTURES_REQUIRED
            workerlet_wpt_source ENVIRONMENT
            "WORKERLET_WPT_HARNESS=${WORKERLET_WPT_ROOT}/resources/testharness.js")
    endif()
    set_tests_properties(wpt_metadata_manifest wpt_metadata_negative_controls
        wpt_report_contract_controls wpt_adapter_contract_controls wpt_source_integrity_controls
        PROPERTIES TIMEOUT 30 LABELS "conformance")
    workerlet_register_test(txiki_vendor_patch_integrity TIMEOUT 60 COMMAND "${CMAKE_COMMAND}"
        "-DWORKERLET_TXIKI_VENDOR=${CMAKE_CURRENT_SOURCE_DIR}/vendor/txiki.js"
        "-DWORKERLET_TXIKI_PATCH_DIR=${CMAKE_CURRENT_SOURCE_DIR}/patches/txiki"
        "-DWORKERLET_TXIKI_EXPECTED_TAG=v26.11.0"
        "-DWORKERLET_TXIKI_OVERLAY_STAMP=${WORKERLET_OVERLAY_STAMP}"
        "-DWORKERLET_TXIKI_PREPARE_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrepareTxiki.cmake"
        "-DWORKERLET_TXIKI_PROBE_DIR=${CMAKE_CURRENT_BINARY_DIR}/Testing/txiki-patch-probe" -P
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/AuditTxikiVendor.cmake")
    workerlet_register_test(txiki_overlay_audit_negative_controls TIMEOUT 120 COMMAND "${CMAKE_COMMAND}"
        "-DWORKERLET_TXIKI_AUDIT_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/cmake/AuditTxikiVendor.cmake"
        "-DWORKERLET_TXIKI_VENDOR=${CMAKE_CURRENT_SOURCE_DIR}/vendor/txiki.js"
        "-DWORKERLET_TXIKI_PATCH_DIR=${CMAKE_CURRENT_SOURCE_DIR}/patches/txiki"
        "-DWORKERLET_TXIKI_OVERLAY_STAMP=${WORKERLET_OVERLAY_STAMP}"
        "-DWORKERLET_TXIKI_PREPARE_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrepareTxiki.cmake"
        "-DWORKERLET_TEST_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/Testing/txiki-overlay-audit" -P
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/TestTxikiOverlayAudit.cmake")
    workerlet_register_test(txiki_overlay_key_canonicalization TIMEOUT 30 COMMAND "${CMAKE_COMMAND}"
        "-DWORKERLET_TXIKI_KEY_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/cmake/ComputeTxikiOverlayKey.cmake"
        "-DWORKERLET_TXIKI_VENDOR=${CMAKE_CURRENT_SOURCE_DIR}/vendor/txiki.js"
        "-DWORKERLET_TXIKI_PATCH_DIR=${CMAKE_CURRENT_SOURCE_DIR}/patches/txiki"
        "-DWORKERLET_TXIKI_PREPARE_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrepareTxiki.cmake" -P
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/TestTxikiOverlayKey.cmake")
    get_property(WORKERLET_CONFIGURE_DEPENDENCIES DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" PROPERTY
        CMAKE_CONFIGURE_DEPENDS)
    set(WORKERLET_CONFIGURE_DEPENDENCIES_NORMALIZED "")
    foreach(WORKERLET_CONFIGURE_DEPENDENCY IN LISTS WORKERLET_CONFIGURE_DEPENDENCIES)
        get_filename_component(WORKERLET_CONFIGURE_DEPENDENCY_ABSOLUTE
            "${WORKERLET_CONFIGURE_DEPENDENCY}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
        file(TO_CMAKE_PATH "${WORKERLET_CONFIGURE_DEPENDENCY_ABSOLUTE}"
            WORKERLET_CONFIGURE_DEPENDENCY_NORMALIZED)
        list(APPEND WORKERLET_CONFIGURE_DEPENDENCIES_NORMALIZED
            "${WORKERLET_CONFIGURE_DEPENDENCY_NORMALIZED}")
    endforeach()
    list(REMOVE_DUPLICATES WORKERLET_CONFIGURE_DEPENDENCIES_NORMALIZED)
    list(SORT WORKERLET_CONFIGURE_DEPENDENCIES_NORMALIZED)
    list(JOIN WORKERLET_CONFIGURE_DEPENDENCIES_NORMALIZED "\n" WORKERLET_CONFIGURE_DEPENDENCIES_CONTENT)
    set(WORKERLET_CONFIGURE_DEPENDENCIES_FILE
        "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/workerlet-configure-depends.txt")
    file(WRITE "${WORKERLET_CONFIGURE_DEPENDENCIES_FILE}" "${WORKERLET_CONFIGURE_DEPENDENCIES_CONTENT}\n")
    workerlet_register_test(txiki_overlay_configure_dependencies TIMEOUT 30 COMMAND "${CMAKE_COMMAND}"
        "-DWORKERLET_CMAKE_CONFIGURE_DEPENDS=${WORKERLET_CONFIGURE_DEPENDENCIES_FILE}"
        "-DWORKERLET_CMAKE_VERIFY_GLOBS=${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/VerifyGlobs.cmake"
        "-DWORKERLET_TXIKI_VENDOR=${CMAKE_CURRENT_SOURCE_DIR}/vendor/txiki.js"
        "-DWORKERLET_TXIKI_PATCH_DIR=${CMAKE_CURRENT_SOURCE_DIR}/patches/txiki"
        "-DWORKERLET_TXIKI_PREPARE_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrepareTxiki.cmake"
        "-DWORKERLET_TXIKI_KEY_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/cmake/ComputeTxikiOverlayKey.cmake"
        "-DWORKERLET_CAPABILITY_MANIFEST=${WORKERLET_CAPABILITY_MANIFEST}"
        "-DWORKERLET_LOCKED_IDENTITY_MANIFEST=${WORKERLET_LOCKED_IDENTITY_MANIFEST}"
        "-DWORKERLET_WPT_MANIFEST=${WORKERLET_WPT_CONFIGURE_MANIFEST}" -P
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/TestTxikiOverlayConfigureDependencies.cmake")
    workerlet_register_test(worker_fetch_direct_egress TIMEOUT 20 COMMAND test-worker-integration
        $<TARGET_FILE:workerlet-core> "${WORKERLET_FETCH_FIXTURE}" fetch)
    workerlet_register_test(worker_fetch_hostname_authorizes_resolved_loopback TIMEOUT 20 COMMAND
        test-worker-integration $<TARGET_FILE:workerlet-core> "${WORKERLET_FETCH_FIXTURE}"
        fetch-hostname-egress)
    workerlet_register_test(worker_fetch_host_deny_diagnostic TIMEOUT 20 COMMAND test-worker-integration
        $<TARGET_FILE:workerlet-core> "${WORKERLET_FETCH_FIXTURE}" fetch-host-denied)
    workerlet_register_test(worker_fetch_protected_deny_diagnostic TIMEOUT 20 COMMAND
        test-worker-integration $<TARGET_FILE:workerlet-core> "${WORKERLET_FETCH_FIXTURE}"
        fetch-protected-denied)
    workerlet_register_test(worker_fetch_explicit_deny_diagnostic TIMEOUT 20 COMMAND
        test-worker-integration $<TARGET_FILE:workerlet-core> "${WORKERLET_FETCH_FIXTURE}"
        fetch-address-explicit-deny)
    workerlet_register_test(worker_p1_platform_contract TIMEOUT 20 COMMAND test-worker-integration
        $<TARGET_FILE:workerlet-core> "${WORKERLET_P1_PLATFORM_FIXTURE}" platform)
    if(WORKERLET_WPT_ROOT)
        foreach(WORKERLET_WPT_TEST_ID IN LISTS WORKERLET_WPT_TEST_IDS)
            set(WORKERLET_WPT_TEST_NAME "worker_wpt_${WORKERLET_WPT_TEST_ID}")
            workerlet_register_test("${WORKERLET_WPT_TEST_NAME}" TIMEOUT 20 FIXTURES_REQUIRED
                workerlet_wpt_source COMMAND test-worker-integration $<TARGET_FILE:workerlet-core>
                "${WORKERLET_WPT_FIXTURE_${WORKERLET_WPT_TEST_ID}}" wpt
                "${WORKERLET_WPT_SOURCE_URL_${WORKERLET_WPT_TEST_ID}}")
        endforeach()
        list(LENGTH WORKERLET_WPT_TEST_IDS WORKERLET_WPT_REGISTERED_COUNT)
        workerlet_register_test(wpt_coverage_manifest TIMEOUT 60 COMMAND "${CMAKE_COMMAND}"
            "-DWORKERLET_WPT_MANIFEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/manifest.json"
            "-DWORKERLET_WPT_REGISTERED_COUNT=${WORKERLET_WPT_REGISTERED_COUNT}"
            "-DWORKERLET_WPT_REGISTERED_PATHS_FILE=${WORKERLET_WPT_REGISTERED_PATHS_FILE}" -P
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/AuditWptCoverage.cmake")
        workerlet_register_test(wpt_coverage_audit_rejects_equal_count_substitution TIMEOUT 60 COMMAND
            "${CMAKE_COMMAND}"
            "-DWORKERLET_WPT_AUDIT_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/cmake/AuditWptCoverage.cmake"
            "-DWORKERLET_WPT_MANIFEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/manifest.json"
            "-DWORKERLET_TEST_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/Testing/wpt-coverage-audit" -P
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/TestWptCoverageAudit.cmake")
        workerlet_register_test(wpt_coverage_audit_rejects_missing_paths_file TIMEOUT 60 COMMAND
            "${CMAKE_COMMAND}"
            "-DWORKERLET_WPT_AUDIT_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/cmake/AuditWptCoverage.cmake"
            "-DWORKERLET_WPT_MANIFEST=${CMAKE_CURRENT_SOURCE_DIR}/tests/wpt/manifest.json"
            "-DWORKERLET_TEST_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/Testing/wpt-missing-paths-file" -P
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/TestWptCoverageMissingPathsFile.cmake")
    else()
        if(NOT WIN32)
            workerlet_register_test(wpt_conformance_not_configured TIMEOUT 10 LABELS "conformance"
                SKIP_RETURN_CODE 77 COMMAND "${CMAKE_COMMAND}" -E false)
        endif()
    endif()
    workerlet_add_cc_test(test-module-denial SOURCES tests/test_module_denial.cc LIBS workerlet_runtime)
    workerlet_register_test(worker_denies_public_native_module COMMAND test-module-denial
        $<TARGET_FILE:workerlet-core> "unauthorized=workerlet:fs")
    workerlet_register_test(worker_denies_internal_native_module COMMAND test-module-denial
        $<TARGET_FILE:workerlet-core> "tjs:internal/core")
    file(READ "${WORKERLET_CAPABILITY_MANIFEST}" WORKERLET_CAPABILITY_MANIFEST_JSON)
    workerlet_register_test(utility_module_manifest TIMEOUT 20 LABELS "capability;audit" COMMAND
        "${WORKERLET_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/audit-utility-module-manifest.mjs"
        "${CMAKE_CURRENT_SOURCE_DIR}" "${WORKERLET_CAPABILITY_MANIFEST}")
    set(WORKERLET_DENIED_MODULE_ARGUMENTS)
    string(JSON WORKERLET_AVAILABLE_MODULE_COUNT LENGTH "${WORKERLET_CAPABILITY_MANIFEST_JSON}" modules
        built_and_available)
    math(EXPR WORKERLET_AVAILABLE_MODULE_LAST "${WORKERLET_AVAILABLE_MODULE_COUNT} - 1")
    foreach(WORKERLET_MODULE_INDEX RANGE 0 ${WORKERLET_AVAILABLE_MODULE_LAST})
        string(JSON WORKERLET_MODULE GET "${WORKERLET_CAPABILITY_MANIFEST_JSON}" modules
            built_and_available ${WORKERLET_MODULE_INDEX})
        list(APPEND WORKERLET_DENIED_MODULE_ARGUMENTS "unauthorized=${WORKERLET_MODULE}")
    endforeach()
    string(JSON WORKERLET_UNAVAILABLE_MODULE_COUNT LENGTH "${WORKERLET_CAPABILITY_MANIFEST_JSON}"
        modules known_but_not_built)
    math(EXPR WORKERLET_UNAVAILABLE_MODULE_LAST "${WORKERLET_UNAVAILABLE_MODULE_COUNT} - 1")
    foreach(WORKERLET_MODULE_INDEX RANGE 0 ${WORKERLET_UNAVAILABLE_MODULE_LAST})
        string(JSON WORKERLET_MODULE GET "${WORKERLET_CAPABILITY_MANIFEST_JSON}" modules
            known_but_not_built ${WORKERLET_MODULE_INDEX})
        list(APPEND WORKERLET_DENIED_MODULE_ARGUMENTS "unavailable=${WORKERLET_MODULE}")
    endforeach()
    string(JSON WORKERLET_FORBIDDEN_MODULE_COUNT LENGTH "${WORKERLET_CAPABILITY_MANIFEST_JSON}" modules
        permanently_forbidden)
    math(EXPR WORKERLET_FORBIDDEN_MODULE_LAST "${WORKERLET_FORBIDDEN_MODULE_COUNT} - 1")
    foreach(WORKERLET_MODULE_INDEX RANGE 0 ${WORKERLET_FORBIDDEN_MODULE_LAST})
        string(JSON WORKERLET_MODULE GET "${WORKERLET_CAPABILITY_MANIFEST_JSON}" modules
            permanently_forbidden ${WORKERLET_MODULE_INDEX})
        if(WORKERLET_MODULE STREQUAL "data:")
            set(WORKERLET_MODULE "data:text/javascript,export default 1")
        elseif(WORKERLET_MODULE STREQUAL "file:")
            set(WORKERLET_MODULE "file:///tmp/workerlet-denied.mjs")
        elseif(WORKERLET_MODULE STREQUAL "http:")
            set(WORKERLET_MODULE "http://denied.invalid/app.mjs")
        elseif(WORKERLET_MODULE STREQUAL "https:")
            set(WORKERLET_MODULE "https://denied.invalid/app.mjs")
        elseif(WORKERLET_MODULE STREQUAL "node:")
            set(WORKERLET_MODULE "node:fs")
        elseif(WORKERLET_MODULE STREQUAL "relative-or-absolute-path-import")
            set(WORKERLET_MODULE "./workerlet-denied.mjs")
        else()
            string(REPLACE "*" "probe" WORKERLET_MODULE "${WORKERLET_MODULE}")
        endif()
        list(APPEND WORKERLET_DENIED_MODULE_ARGUMENTS "forbidden=${WORKERLET_MODULE}")
    endforeach()
    workerlet_register_test(worker_denies_capability_manifest_modules TIMEOUT 180 LABELS
        "capability;sandbox" COMMAND test-module-denial $<TARGET_FILE:workerlet-core>
        ${WORKERLET_DENIED_MODULE_ARGUMENTS})
    workerlet_register_test(worker_hono_excludes_node_adapter COMMAND test-module-denial
        $<TARGET_FILE:workerlet-core> "@hono/node-server")
    workerlet_register_test(worker_hono_excludes_bun_adapter COMMAND test-module-denial
        $<TARGET_FILE:workerlet-core> "hono/adapter/bun")
    workerlet_register_test(worker_hono_excludes_deno_adapter COMMAND test-module-denial
        $<TARGET_FILE:workerlet-core> "hono/adapter/deno")
    workerlet_register_test(worker_hono_excludes_cloudflare_adapter COMMAND test-module-denial
        $<TARGET_FILE:workerlet-core> "hono/adapter/cloudflare-workers")
    workerlet_register_test(worker_hono_excludes_websocket_adapter COMMAND test-module-denial
        $<TARGET_FILE:workerlet-core> "hono/adapter/bun/websocket")
    workerlet_register_test(worker_hono_excludes_static_file_adapter COMMAND test-module-denial
        $<TARGET_FILE:workerlet-core> "hono/adapter/bun/serve-static")
    workerlet_register_test(worker_framework_excludes_node_http TIMEOUT 20 LABELS
        "framework;hono;hono-excluded;itty-router;itty-router-excluded;h3-v2;h3-v2-excluded" COMMAND
        test-module-denial $<TARGET_FILE:workerlet-core> "node:http")
    workerlet_register_test(worker_hono_excludes_file_module COMMAND test-module-denial
        $<TARGET_FILE:workerlet-core> "file:///tmp/hono-adapter.js")
    workerlet_register_test(worker_hono_excludes_remote_module COMMAND test-module-denial
        $<TARGET_FILE:workerlet-core> "https://example.test/hono-adapter.js")
    workerlet_register_test(worker_framework_excludes_node_fs TIMEOUT 20 LABELS
        "framework;itty-router;itty-router-excluded;h3-v2;h3-v2-excluded" COMMAND test-module-denial
        $<TARGET_FILE:workerlet-core> "node:fs")
    workerlet_register_test(worker_itty_router_excludes_node_adapter COMMAND test-module-denial
        $<TARGET_FILE:workerlet-core> "itty-router/node")
    workerlet_register_test(worker_itty_router_excludes_bun_adapter COMMAND test-module-denial
        $<TARGET_FILE:workerlet-core> "itty-router/bun")
    workerlet_register_test(worker_itty_router_excludes_websocket_adapter COMMAND test-module-denial
        $<TARGET_FILE:workerlet-core> "itty-router/websocket")
    workerlet_register_test(worker_itty_router_excludes_file_module COMMAND test-module-denial
        $<TARGET_FILE:workerlet-core> "file:///tmp/itty-router-adapter.js")
    workerlet_register_test(worker_itty_router_excludes_remote_module COMMAND test-module-denial
        $<TARGET_FILE:workerlet-core> "https://example.test/itty-router-adapter.js")
    workerlet_register_test(worker_h3_v2_excludes_node_entry COMMAND test-module-denial
        $<TARGET_FILE:workerlet-core> "h3/node")
    workerlet_register_test(worker_h3_v2_excludes_srvx_listener COMMAND test-module-denial
        $<TARGET_FILE:workerlet-core> "srvx")
    workerlet_register_test(worker_h3_v2_excludes_crossws_server COMMAND test-module-denial
        $<TARGET_FILE:workerlet-core> "crossws/server")
    workerlet_register_test(worker_h3_v2_excludes_external_module COMMAND test-module-denial
        $<TARGET_FILE:workerlet-core> "unbundled-h3-dependency")
    workerlet_register_test(worker_h3_v2_excludes_file_module COMMAND test-module-denial
        $<TARGET_FILE:workerlet-core> "file:///tmp/h3-listener.js")
    workerlet_register_test(worker_h3_v2_excludes_remote_module COMMAND test-module-denial
        $<TARGET_FILE:workerlet-core> "https://example.test/h3-listener.js")
    set_tests_properties(worker_denies_public_native_module worker_denies_internal_native_module
        PROPERTIES TIMEOUT 20)
    set_tests_properties(worker_hono_excludes_node_adapter worker_hono_excludes_bun_adapter
        worker_hono_excludes_deno_adapter worker_hono_excludes_cloudflare_adapter
        worker_hono_excludes_websocket_adapter worker_hono_excludes_static_file_adapter
        worker_hono_excludes_file_module worker_hono_excludes_remote_module PROPERTIES TIMEOUT 20 LABELS
        "framework;hono;hono-excluded")
    set_tests_properties(worker_itty_router_excludes_node_adapter
        worker_itty_router_excludes_bun_adapter worker_itty_router_excludes_websocket_adapter
        worker_itty_router_excludes_file_module worker_itty_router_excludes_remote_module PROPERTIES
        TIMEOUT 20 LABELS "framework;itty-router;itty-router-excluded")
    set_tests_properties(worker_h3_v2_excludes_node_entry worker_h3_v2_excludes_srvx_listener
        worker_h3_v2_excludes_crossws_server worker_h3_v2_excludes_external_module
        worker_h3_v2_excludes_file_module worker_h3_v2_excludes_remote_module PROPERTIES TIMEOUT 20
        LABELS "framework;h3-v2;h3-v2-excluded")
    workerlet_add_cc_test(test-permissions-integration SOURCES tests/test_permissions_integration.cc
        LIBS workerlet_runtime DEFS "WORKERLET_TEST_RUNTIME_VERSION=\"${PROJECT_VERSION}\"")
    workerlet_register_test(worker_permissions_contract COMMAND test-permissions-integration
        $<TARGET_FILE:workerlet-core>)
    workerlet_register_test(worker_utility_modules_contract COMMAND test-permissions-integration
        $<TARGET_FILE:workerlet-core> --utility-modules)
    workerlet_register_test(worker_environment_module_contract COMMAND test-permissions-integration
        $<TARGET_FILE:workerlet-core> --environment)
    workerlet_register_test(worker_system_module_contract COMMAND test-permissions-integration
        $<TARGET_FILE:workerlet-core> --system)
    workerlet_register_test(worker_storage_module_contract COMMAND test-permissions-integration
        $<TARGET_FILE:workerlet-core> --storage)
    workerlet_register_test(worker_stdio_module_contract COMMAND test-permissions-integration
        $<TARGET_FILE:workerlet-core> --stdio)
    workerlet_register_test(worker_fs_module_contract COMMAND test-permissions-integration
        $<TARGET_FILE:workerlet-core> --fs)
    set_tests_properties(worker_permissions_contract worker_utility_modules_contract
        worker_environment_module_contract worker_system_module_contract worker_storage_module_contract
        worker_stdio_module_contract worker_fs_module_contract PROPERTIES TIMEOUT 45 LABELS
        "capability;sandbox")
    workerlet_register_test(escape_capability_defaults COMMAND "${CMAKE_COMMAND}"
        "-DWORKERLET_CACHE=${CMAKE_BINARY_DIR}/CMakeCache.txt" -P
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/AuditEscapeCapabilityDefaults.cmake")
    workerlet_register_test(escape_capability_configure_negative_controls COMMAND "${CMAKE_COMMAND}"
        "-DWORKERLET_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DWORKERLET_BINARY_ROOT=${CMAKE_CURRENT_BINARY_DIR}/Testing/ec"
        "-DWORKERLET_GENERATOR=${CMAKE_GENERATOR}" "-DWORKERLET_C_COMPILER=${CMAKE_C_COMPILER}"
        "-DWORKERLET_CXX_COMPILER=${CMAKE_CXX_COMPILER}" -P
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/TestEscapeCapabilityConfigure.cmake")
    set_tests_properties(escape_capability_defaults escape_capability_configure_negative_controls
        PROPERTIES TIMEOUT 90 LABELS "capability;sandbox;audit")
    set(WORKERLET_RESTRICTED_AUDIT_EXPECT_LTO OFF)
    if(WORKERLET_ENABLE_LTO AND WORKERLET_IPO_SUPPORTED)
        set(WORKERLET_RESTRICTED_AUDIT_EXPECT_LTO ON)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        workerlet_register_test(worker_binary_audit TIMEOUT 120 COMMAND "${CMAKE_COMMAND}"
            "-DWORKERLET_WORKER=$<TARGET_FILE:workerlet-core>"
            "-DWORKERLET_TJS_ARCHIVE=$<TARGET_FILE:tjs>" "-DWORKERLET_NM=${CMAKE_NM}"
            "-DWORKERLET_AR=${CMAKE_AR}"
            "-DWORKERLET_EXPECT_LTO=${WORKERLET_RESTRICTED_AUDIT_EXPECT_LTO}"
            "-DWORKERLET_EXPECT_RETAINED_TU_MARKERS=${WORKERLET_RESTRICTED_RETAINED_TU_MARKERS}" -P
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/AuditRestrictedWorker.cmake")
    endif()
    set(WORKERLET_RESTRICTED_AUDIT_CAN_INJECT OFF)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_OBJCOPY)
        set(WORKERLET_RESTRICTED_AUDIT_CAN_INJECT ON)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        workerlet_register_test(worker_binary_audit_negative_controls TIMEOUT 120 COMMAND
            "${CMAKE_COMMAND}"
            "-DWORKERLET_AUDIT_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/cmake/AuditRestrictedWorker.cmake"
            "-DWORKERLET_WORKER=$<TARGET_FILE:workerlet-core>"
            "-DWORKERLET_TJS_ARCHIVE=$<TARGET_FILE:tjs>" "-DWORKERLET_NM=${CMAKE_NM}"
            "-DWORKERLET_AR=${CMAKE_AR}" "-DWORKERLET_STRIP=${CMAKE_STRIP}"
            "-DWORKERLET_OBJCOPY=${CMAKE_OBJCOPY}"
            "-DWORKERLET_ENABLE_BINARY_INJECTION=${WORKERLET_RESTRICTED_AUDIT_CAN_INJECT}"
            "-DWORKERLET_EXPECT_LTO=${WORKERLET_RESTRICTED_AUDIT_EXPECT_LTO}"
            "-DWORKERLET_EXPECT_RETAINED_TU_MARKERS=${WORKERLET_RESTRICTED_RETAINED_TU_MARKERS}"
            "-DWORKERLET_TEST_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/Testing/restricted-worker-audit" -P
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/TestRestrictedWorkerAuditNegative.cmake")
    endif()
    workerlet_add_cc_test(test-p0-integration SOURCES tests/test_p0_integration.cc LIBS
        workerlet_runtime DEPENDS test-p0-fixture)
    workerlet_register_test(worker_p0_contract TIMEOUT 20 COMMAND test-p0-integration
        $<TARGET_FILE:workerlet-core> "${WORKERLET_P0_FIXTURE}")
    if(TARGET workerlet_host_core)
        workerlet_add_cc_test(test-nodejs-compat CXX_STD 20 SOURCES tests/test_nodejs_compat.cc LIBS
            workerlet_runtime workerlet_host_core workerlet_jansson DEPENDS workerlet-core)
        if(WIN32)
            target_link_libraries(test-nodejs-compat PRIVATE ws2_32)
        endif()
        workerlet_register_test(worker_nodejs_compat_contract TIMEOUT 150 LABELS "worker;compat;sandbox"
            COMMAND test-nodejs-compat $<TARGET_FILE:workerlet-core>)
    endif()
    if(WORKERLET_NODE_EXECUTABLE)
        workerlet_register_test(node_parallel_runner_contract TIMEOUT 30 LABELS "worker;compat" COMMAND
            "${WORKERLET_NODE_EXECUTABLE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/node-compat/runner-contract.test.mjs")
    endif()
    workerlet_add_cc_test(test-hono-worker-driver SOURCES tests/test_framework_worker_driver.cc LIBS
        workerlet_runtime DEPENDS test-itty-router-AUTOROUTER-fixture test-itty-router-ROUTER-fixture
        test-itty-router-ITTY-fixture test-h3-v2-DEFAULT_APP-fixture test-h3-v2-DEFAULT_OBJECT-fixture
        test-h3-v2-NAMED-fixture test-h3-v2-WRAPPER-fixture test-h3-v2-HANDLER-fixture
        test-h3-v2-MALFORMED-fixture test-h3-v2-DEBUG-fixture test-elysia-DEFAULT-fixture
        test-elysia-NAMED-fixture test-hono-DEFAULT-fixture test-hono-OBJECT-fixture
        test-hono-NAMED-fixture)
    workerlet_register_test(worker_framework_concurrent_diagnostics TIMEOUT 30 LABELS
        "framework;lifecycle;diagnostics" COMMAND "${WORKERLET_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_framework_concurrent_diagnostics.mjs" --driver
        $<TARGET_FILE:test-hono-worker-driver> --worker $<TARGET_FILE:workerlet-core> --bundle
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/framework-concurrent-failure.js")
    workerlet_register_test(worker_quickjs_call_regexp TIMEOUT 45 LABELS "worker;engine;conformance"
        COMMAND "${WORKERLET_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_quickjs_call_regexp.mjs" --driver
        $<TARGET_FILE:test-hono-worker-driver> --worker $<TARGET_FILE:workerlet-core> --bundle
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/quickjs-call-regexp.mjs")
    foreach(stack_mode default 262144)
        workerlet_register_test(worker_js_stack_limits_${stack_mode} TIMEOUT 30 LABELS
            "worker;resource;lifecycle" COMMAND "${WORKERLET_NODE_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_worker_stack_limits.mjs" --driver
            $<TARGET_FILE:test-hono-worker-driver> --worker $<TARGET_FILE:workerlet-core> --bundle
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/js-stack-limits.js" --stack-bytes ${stack_mode})
    endforeach()
    set(WORKERLET_HONO_TEST_STACK_BYTES 1048576)
    workerlet_register_test(worker_hono_compatibility TIMEOUT 120 LABELS "framework;hono" COMMAND
        "${WORKERLET_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/hono/differential.mjs"
        --driver $<TARGET_FILE:test-hono-worker-driver> --worker $<TARGET_FILE:workerlet-core> --bundle
        "${WORKERLET_HONO_DEFAULT_FIXTURE}" --js-stack-bytes ${WORKERLET_HONO_TEST_STACK_BYTES})
    workerlet_register_test(worker_hono_entry_object COMMAND "${WORKERLET_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hono/differential.mjs" --driver
        $<TARGET_FILE:test-hono-worker-driver> --worker $<TARGET_FILE:workerlet-core> --bundle
        "${WORKERLET_HONO_OBJECT_FIXTURE}" --smoke true --js-stack-bytes
        ${WORKERLET_HONO_TEST_STACK_BYTES})
    workerlet_register_test(worker_hono_entry_named COMMAND "${WORKERLET_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/hono/differential.mjs" --driver
        $<TARGET_FILE:test-hono-worker-driver> --worker $<TARGET_FILE:workerlet-core> --bundle
        "${WORKERLET_HONO_NAMED_FIXTURE}" --smoke true --js-stack-bytes
        ${WORKERLET_HONO_TEST_STACK_BYTES})
    workerlet_register_test(worker_hono_lifecycle TIMEOUT 45 LABELS "framework;hono;lifecycle" COMMAND
        "${WORKERLET_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/hono/lifecycle.mjs" --driver
        $<TARGET_FILE:test-hono-worker-driver> --worker $<TARGET_FILE:workerlet-core> --bundle
        "${WORKERLET_HONO_DEFAULT_FIXTURE}" --js-stack-bytes ${WORKERLET_HONO_TEST_STACK_BYTES})
    set_tests_properties(worker_hono_entry_object worker_hono_entry_named PROPERTIES TIMEOUT 30 LABELS
        "framework;hono")
    workerlet_register_test(worker_itty_router_autorouter COMMAND "${WORKERLET_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/itty-router/differential.mjs" --driver
        $<TARGET_FILE:test-hono-worker-driver> --worker $<TARGET_FILE:workerlet-core> --bundle
        "${WORKERLET_ITTY_ROUTER_AUTOROUTER_FIXTURE}" --variant autorouter)
    workerlet_register_test(worker_itty_router_router COMMAND "${WORKERLET_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/itty-router/differential.mjs" --driver
        $<TARGET_FILE:test-hono-worker-driver> --worker $<TARGET_FILE:workerlet-core> --bundle
        "${WORKERLET_ITTY_ROUTER_ROUTER_FIXTURE}" --variant router)
    workerlet_register_test(worker_itty_router_manual COMMAND "${WORKERLET_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/itty-router/differential.mjs" --driver
        $<TARGET_FILE:test-hono-worker-driver> --worker $<TARGET_FILE:workerlet-core> --bundle
        "${WORKERLET_ITTY_ROUTER_ITTY_FIXTURE}" --variant itty-router)
    workerlet_register_test(worker_itty_router_autorouter_lifecycle COMMAND
        "${WORKERLET_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/itty-router/lifecycle.mjs"
        --driver $<TARGET_FILE:test-hono-worker-driver> --worker $<TARGET_FILE:workerlet-core> --bundle
        "${WORKERLET_ITTY_ROUTER_AUTOROUTER_FIXTURE}" --variant autorouter)
    workerlet_register_test(worker_itty_router_router_lifecycle COMMAND "${WORKERLET_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/itty-router/lifecycle.mjs" --driver
        $<TARGET_FILE:test-hono-worker-driver> --worker $<TARGET_FILE:workerlet-core> --bundle
        "${WORKERLET_ITTY_ROUTER_ROUTER_FIXTURE}" --variant router)
    workerlet_register_test(worker_itty_router_manual_lifecycle COMMAND "${WORKERLET_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/itty-router/lifecycle.mjs" --driver
        $<TARGET_FILE:test-hono-worker-driver> --worker $<TARGET_FILE:workerlet-core> --bundle
        "${WORKERLET_ITTY_ROUTER_ITTY_FIXTURE}" --variant itty-router)
    set_tests_properties(worker_itty_router_autorouter worker_itty_router_router
        worker_itty_router_manual PROPERTIES TIMEOUT 120 LABELS "framework;itty-router")
    set_tests_properties(worker_itty_router_autorouter_lifecycle worker_itty_router_router_lifecycle
        worker_itty_router_manual_lifecycle PROPERTIES TIMEOUT 45 LABELS
        "framework;itty-router;lifecycle")
    workerlet_register_test(worker_h3_v2_compatibility TIMEOUT 180 LABELS "framework;h3-v2;differential"
        COMMAND "${WORKERLET_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/h3-v2/differential.mjs" --driver
        $<TARGET_FILE:test-hono-worker-driver> --worker $<TARGET_FILE:workerlet-core> --bundle
        "${WORKERLET_H3_V2_DEFAULT_APP_FIXTURE}")
    workerlet_register_test(worker_h3_v2_entry_default_app COMMAND "${WORKERLET_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/h3-v2/entry.mjs" --driver
        $<TARGET_FILE:test-hono-worker-driver> --worker $<TARGET_FILE:workerlet-core> --bundle
        "${WORKERLET_H3_V2_DEFAULT_APP_FIXTURE}")
    workerlet_register_test(worker_h3_v2_entry_default_object COMMAND "${WORKERLET_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/h3-v2/entry.mjs" --driver
        $<TARGET_FILE:test-hono-worker-driver> --worker $<TARGET_FILE:workerlet-core> --bundle
        "${WORKERLET_H3_V2_DEFAULT_OBJECT_FIXTURE}")
    workerlet_register_test(worker_h3_v2_entry_named COMMAND "${WORKERLET_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/h3-v2/entry.mjs" --driver
        $<TARGET_FILE:test-hono-worker-driver> --worker $<TARGET_FILE:workerlet-core> --bundle
        "${WORKERLET_H3_V2_NAMED_FIXTURE}")
    workerlet_register_test(worker_h3_v2_entry_wrapper COMMAND "${WORKERLET_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/h3-v2/entry.mjs" --driver
        $<TARGET_FILE:test-hono-worker-driver> --worker $<TARGET_FILE:workerlet-core> --bundle
        "${WORKERLET_H3_V2_WRAPPER_FIXTURE}")
    workerlet_register_test(worker_h3_v2_entry_handler COMMAND "${WORKERLET_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/h3-v2/entry.mjs" --driver
        $<TARGET_FILE:test-hono-worker-driver> --worker $<TARGET_FILE:workerlet-core> --bundle
        "${WORKERLET_H3_V2_HANDLER_FIXTURE}" --expected-body h3-handler-ok --path /handler)
    workerlet_register_test(worker_h3_v2_lifecycle TIMEOUT 60 LABELS "framework;h3-v2;lifecycle" COMMAND
        "${WORKERLET_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/h3-v2/lifecycle.mjs" --driver
        $<TARGET_FILE:test-hono-worker-driver> --worker $<TARGET_FILE:workerlet-core> --bundle
        "${WORKERLET_H3_V2_DEFAULT_APP_FIXTURE}")
    workerlet_register_test(worker_h3_v2_modes TIMEOUT 45 LABELS "framework;h3-v2;modes" COMMAND
        "${WORKERLET_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/h3-v2/modes.mjs" --driver
        $<TARGET_FILE:test-hono-worker-driver> --worker $<TARGET_FILE:workerlet-core> --default-bundle
        "${WORKERLET_H3_V2_DEFAULT_APP_FIXTURE}" --malformed-bundle
        "${WORKERLET_H3_V2_MALFORMED_FIXTURE}" --debug-bundle "${WORKERLET_H3_V2_DEBUG_FIXTURE}")
    workerlet_register_test(worker_h3_v2_permissions TIMEOUT 45 LABELS "framework;h3-v2;permissions"
        COMMAND "${WORKERLET_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/h3-v2/permissions.mjs"
        --driver $<TARGET_FILE:test-hono-worker-driver> --worker $<TARGET_FILE:workerlet-core> --bundle
        "${WORKERLET_H3_V2_DEFAULT_APP_FIXTURE}")
    set_tests_properties(worker_h3_v2_entry_default_app worker_h3_v2_entry_default_object
        worker_h3_v2_entry_named worker_h3_v2_entry_wrapper worker_h3_v2_entry_handler PROPERTIES
        TIMEOUT 30 LABELS "framework;h3-v2;entry")
    workerlet_register_test(worker_elysia_compatibility TIMEOUT 180 LABELS
        "framework;elysia;differential" COMMAND "${WORKERLET_NODE_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/elysia/differential.mjs" --driver
        $<TARGET_FILE:test-hono-worker-driver> --worker $<TARGET_FILE:workerlet-core> --bundle
        "${WORKERLET_ELYSIA_DEFAULT_FIXTURE}")
    workerlet_register_test(worker_elysia_entry_named TIMEOUT 30 LABELS "framework;elysia;entry" COMMAND
        "${WORKERLET_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/elysia/differential.mjs"
        --driver $<TARGET_FILE:test-hono-worker-driver> --worker $<TARGET_FILE:workerlet-core> --bundle
        "${WORKERLET_ELYSIA_NAMED_FIXTURE}" --smoke true)
    workerlet_register_test(worker_elysia_lifecycle TIMEOUT 60 LABELS "framework;elysia;lifecycle"
        COMMAND "${WORKERLET_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/elysia/lifecycle.mjs"
        --driver $<TARGET_FILE:test-hono-worker-driver> --worker $<TARGET_FILE:workerlet-core> --bundle
        "${WORKERLET_ELYSIA_DEFAULT_FIXTURE}")
    workerlet_add_cc_test(test-p0-boundaries SOURCES tests/test_p0_boundaries.cc LIBS workerlet_runtime
        DEPENDS test-p0-fixture)
    workerlet_register_test(worker_p0_boundaries TIMEOUT 20 COMMAND test-p0-boundaries
        $<TARGET_FILE:workerlet-core> "${WORKERLET_P0_FIXTURE}")
    workerlet_add_cc_test(test-quickjs-job-context SOURCES tests/test_quickjs_job_context.cc LIBS tjs)
    workerlet_register_test(quickjs_job_context_hooks TIMEOUT 20 COMMAND test-quickjs-job-context)
    workerlet_add_cc_test(test-quickjs-hard-unwind SOURCES tests/test_quickjs_hard_unwind.cc LIBS tjs)
    target_compile_features(test-quickjs-hard-unwind PRIVATE cxx_std_17)
    workerlet_register_test(quickjs_hard_unwind_contracts TIMEOUT 30 LABELS
        "worker;quickjs;lifecycle;debugger;regression" COMMAND test-quickjs-hard-unwind)
    workerlet_add_cc_test(test-quickjs-heap-snapshot-ledger SOURCES
        tests/test_quickjs_heap_snapshot_ledger.cc LIBS tjs)
    target_compile_features(test-quickjs-heap-snapshot-ledger PRIVATE cxx_std_17)
    if(WORKERLET_ENABLE_DEBUGGER)
        workerlet_register_test(quickjs_heap_snapshot_ledger SKIP_RETURN_CODE 77 TIMEOUT 180 LABELS
            "worker;quickjs;debugger;memory;regression" COMMAND test-quickjs-heap-snapshot-ledger)
    endif()
    workerlet_add_cc_test(test-inspector-execution-isolation SOURCES
        tests/test_inspector_execution_isolation.cc LIBS tjs)
    target_compile_features(test-inspector-execution-isolation PRIVATE cxx_std_17)
    workerlet_register_test(inspector_execution_isolation TIMEOUT 30 LABELS
        "worker;quickjs;debugger;isolation;regression" COMMAND test-inspector-execution-isolation)
    workerlet_add_cc_test(test-quickjs-iterator-storage SOURCES tests/test_quickjs_iterator_storage.cc
        LIBS tjs)
    target_compile_features(test-quickjs-iterator-storage PRIVATE cxx_std_17)
    workerlet_register_test(quickjs_iterator_storage TIMEOUT 20 LABELS
        "worker;quickjs;iterators;lifecycle;allocation" COMMAND test-quickjs-iterator-storage)
    workerlet_add_cc_test(test-quickjs-async-gc SOURCES tests/test_quickjs_async_gc.cc LIBS tjs)
    workerlet_register_test(quickjs_async_closure_gc TIMEOUT 20 LABELS "worker;quickjs;lifecycle"
        COMMAND test-quickjs-async-gc)
    workerlet_add_cc_test(test-quickjs-call-dispatch SOURCES tests/test_quickjs_call_dispatch.cc LIBS tjs)
    target_compile_features(test-quickjs-call-dispatch PRIVATE cxx_std_17)
    workerlet_register_test(quickjs_call_dispatch TIMEOUT 10 LABELS "worker;engine;interrupt" COMMAND
        test-quickjs-call-dispatch)
    workerlet_add_cc_test(test-quickjs-bigint-width SOURCES tests/test_quickjs_bigint_width.cc LIBS tjs)
    target_compile_features(test-quickjs-bigint-width PRIVATE cxx_std_17)
    workerlet_register_test(quickjs_bigint_width TIMEOUT 20 LABELS "worker;quickjs;compatibility"
        COMMAND test-quickjs-bigint-width)
    workerlet_add_cc_test(test-quickjs-stream-observers SOURCES tests/test_quickjs_stream_observers.cc
        LIBS tjs)
    target_compile_features(test-quickjs-stream-observers PRIVATE cxx_std_17)
    workerlet_register_test(quickjs_stream_observers TIMEOUT 20 LABELS "worker;streams;lifecycle"
        COMMAND test-quickjs-stream-observers)
    workerlet_add_cc_test(test-quickjs-bytecode-values SOURCES tests/test_quickjs_bytecode_values.cc
        LIBS tjs)
    target_compile_features(test-quickjs-bytecode-values PRIVATE cxx_std_17)
    workerlet_register_test(quickjs_bytecode_values TIMEOUT 20 LABELS
        "worker;quickjs;ownership;exceptions" COMMAND test-quickjs-bytecode-values)
    workerlet_add_cc_test(test-quickjs-arraybuffer-alias SOURCES tests/test_quickjs_arraybuffer_alias.cc
        LIBS tjs)
    target_compile_features(test-quickjs-arraybuffer-alias PRIVATE cxx_std_17)
    workerlet_register_test(quickjs_arraybuffer_alias TIMEOUT 20 LABELS
        "worker;quickjs;streams;lifecycle" COMMAND test-quickjs-arraybuffer-alias)
    workerlet_add_cc_test(test-tjs-shared-loop CXX_C99 SOURCES tests/test_tjs_shared_loop.cc LIBS tjs)
    workerlet_register_test(tjs_shared_loop TIMEOUT 20 COMMAND test-tjs-shared-loop)
    workerlet_add_cc_test(test-http-gzip C_STD 11 SOURCES tests/test_http_gzip.c LIBS tjs)
    workerlet_register_test(http_gzip_parser TIMEOUT 60 LABELS "worker;fetch;compression;reference-gate"
        COMMAND test-http-gzip)
    workerlet_add_cc_test(test-platform-digest C_STD 11 SOURCES tests/test_platform_digest.c LIBS tjs)
    workerlet_register_test(platform_digest_backend TIMEOUT 30 LABELS "worker;crypto;compatibility"
        COMMAND test-platform-digest)
    workerlet_add_cc_test(test-tjs-fetch-abort CXX_C99 SOURCES tests/test_tjs_fetch_abort.cc LIBS tjs
        workerlet_runtime Threads::Threads INCLUDES "${WORKERLET_TXIKI_OVERLAY}/src")
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$")
        workerlet_add_cc_test(test-tjs-http-short-write CXX_C99 SOURCES
            tests/test_tjs_http_short_write.cc LIBS tjs workerlet_runtime Threads::Threads INCLUDES
            "${WORKERLET_TXIKI_OVERLAY}/src" LINK_OPTS "LINKER:--wrap=lws_ssl_capable_write")
        foreach(WORKERLET_SHORT_WRITE_BYTES IN ITEMS 64 8192)
            foreach(WORKERLET_SHORT_WRITE_MODE IN ITEMS normal short)
                workerlet_register_test(tjs_http_${WORKERLET_SHORT_WRITE_MODE}_write_${WORKERLET_SHORT_WRITE_BYTES}
                    TIMEOUT 15 LABELS "worker;fetch;native;short-write" COMMAND
                    test-tjs-http-short-write ${WORKERLET_SHORT_WRITE_MODE}
                    ${WORKERLET_SHORT_WRITE_BYTES})
            endforeach()
        endforeach()
    endif()
    workerlet_register_test(tjs_fetch_abort_pending_handshake TIMEOUT 15 LABELS "worker;fetch;lifecycle"
        COMMAND test-tjs-fetch-abort)
    workerlet_register_test(tjs_fetch_context_cancel_pending_handshake TIMEOUT 15 LABELS
        "worker;fetch;lifecycle" COMMAND test-tjs-fetch-abort --context-cancel)
    workerlet_register_test(tjs_fetch_context_cancel_dns TIMEOUT 15 LABELS "worker;fetch;lifecycle"
        COMMAND test-tjs-fetch-abort --dns-context-cancel)
    foreach(context_kind IN ITEMS async binding unowned)
        workerlet_register_test(tjs_fetch_policy_${context_kind}_context TIMEOUT 15 LABELS
            "worker;fetch;lifecycle" COMMAND test-tjs-fetch-abort --policy-${context_kind}-context)
    endforeach()
    workerlet_add_cc_test(test-binding-rpc CXX_C99 SOURCES tests/test_binding_rpc.cc LIBS
        workerlet_worker_core tjs INCLUDES "${WORKERLET_TXIKI_OVERLAY}/src"
        "${WORKERLET_TXIKI_OVERLAY}/deps/ada" "${WORKERLET_TXIKI_OVERLAY}/deps/quickjs"
        "${WORKERLET_TXIKI_OVERLAY}/deps/libuv/include")
    workerlet_register_test(binding_rpc TIMEOUT 20 COMMAND test-binding-rpc)
    workerlet_add_cc_test(test-binding-rpc-v2-core CXX_C99 CXX_STD 11 SOURCES
        tests/test_binding_rpc_v2_core.cc LIBS workerlet_worker_core tjs INCLUDES
        "${WORKERLET_TXIKI_OVERLAY}/deps/libuv/include")
    workerlet_register_test(binding_rpc_v2_core TIMEOUT 20 LABELS "worker;binding;quota;lifecycle"
        COMMAND test-binding-rpc-v2-core)
    workerlet_add_cc_test(test-binding-stream-table CXX_C99 CXX_STD 11 SOURCES
        tests/test_binding_stream_table.cc LIBS workerlet_worker_core tjs INCLUDES
        "${WORKERLET_TXIKI_OVERLAY}/src" "${WORKERLET_TXIKI_OVERLAY}/deps/quickjs"
        "${WORKERLET_TXIKI_OVERLAY}/deps/libuv/include")
    workerlet_register_test(binding_stream_table TIMEOUT 20 LABELS "worker;binding;stream;quota" COMMAND
        test-binding-stream-table)
    workerlet_add_cc_test(test-binding-handle-table CXX_STD 11 SOURCES
        tests/test_binding_handle_table.cc LIBS workerlet_worker_core)
    workerlet_register_test(binding_handle_table TIMEOUT 20 LABELS "worker;binding;quota;lifecycle"
        COMMAND test-binding-handle-table)
    workerlet_add_cc_test(test-worker-request-id-boundaries SOURCES
        tests/test_worker_request_id_boundaries.cc LIBS workerlet_runtime)
    workerlet_register_test(worker_request_id_boundaries TIMEOUT 20 COMMAND
        test-worker-request-id-boundaries $<TARGET_FILE:workerlet-core>)
    workerlet_add_cc_test(test-worker-async-request-context SOURCES
        tests/test_worker_async_request_context.cc LIBS workerlet_runtime)
    workerlet_register_test(worker_async_request_context TIMEOUT 20 COMMAND
        test-worker-async-request-context $<TARGET_FILE:workerlet-core>)
    workerlet_add_cc_test(test-worker-terminal-continuation SOURCES
        tests/test_worker_terminal_continuation.cc LIBS workerlet_runtime)
    workerlet_register_test(worker_terminal_continuation TIMEOUT 30 COMMAND
        test-worker-terminal-continuation $<TARGET_FILE:workerlet-core>)
    workerlet_add_cc_test(test-sandbox SOURCES tests/test_sandbox.cc LIBS workerlet_worker_core)
    if(WIN32)
        target_link_libraries(test-sandbox PRIVATE ws2_32 advapi32)
    endif()
    workerlet_register_test(worker_sandbox_enforcement TIMEOUT 10 LABELS "sandbox" COMMAND test-sandbox)
    workerlet_add_cc_test(test-embedded-worker-sandbox SOURCES tests/test_embedded_worker_sandbox.cc
        LIBS workerlet::runtime workerlet::worker_core)
    if(MSVC)
        set_property(TARGET test-embedded-worker-sandbox PROPERTY CXX_STANDARD 17)
    endif()
    workerlet_register_test(embedded_worker_strict_sandbox TIMEOUT 30 LABELS "sandbox;worker;embedding"
        COMMAND test-embedded-worker-sandbox $<TARGET_FILE:workerlet-core>)
    set(WORKERLET_BINDING_SANDBOX_DIR "${WORKERLET_SANDBOX_TEST_DATA_DIR}/workerlet-binding-sandbox-dir")
    set(WORKERLET_BINDING_SANDBOX_ALLOWED_FILE "${WORKERLET_BINDING_SANDBOX_DIR}/allowed.db")
    set(WORKERLET_BINDING_SANDBOX_DENIED_FILE
        "${WORKERLET_SANDBOX_TEST_DATA_DIR}/workerlet-binding-denied.db")
    file(MAKE_DIRECTORY "${WORKERLET_BINDING_SANDBOX_DIR}")
    file(WRITE "${WORKERLET_BINDING_SANDBOX_ALLOWED_FILE}" "allowed\n")
    file(WRITE "${WORKERLET_BINDING_SANDBOX_DENIED_FILE}" "denied\n")
    set(_workerlet_binding_sandbox_skip_args)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        set(_workerlet_binding_sandbox_skip_args SKIP_RETURN_CODE 77)
    endif()
    workerlet_register_test(worker_binding_sandbox_write TIMEOUT 15 LABELS "sandbox"
        ${_workerlet_binding_sandbox_skip_args} COMMAND test-sandbox --binding-write
        "${WORKERLET_BINDING_SANDBOX_DIR}")
    workerlet_register_test(worker_binding_sandbox_read TIMEOUT 15 LABELS "sandbox"
        ${_workerlet_binding_sandbox_skip_args} COMMAND test-sandbox --binding-read
        "${WORKERLET_BINDING_SANDBOX_ALLOWED_FILE}" "${WORKERLET_BINDING_SANDBOX_DENIED_FILE}")
    workerlet_register_test(worker_binding_sandbox_watch TIMEOUT 15 LABELS "sandbox"
        ${_workerlet_binding_sandbox_skip_args} COMMAND test-sandbox --binding-watch
        "${WORKERLET_BINDING_SANDBOX_ALLOWED_FILE}")
    workerlet_register_test(worker_binding_sandbox_sqlite TIMEOUT 15 LABELS "sandbox"
        ${_workerlet_binding_sandbox_skip_args} COMMAND test-sandbox --binding-sqlite
        "${WORKERLET_BINDING_SANDBOX_DIR}" "${WORKERLET_BINDING_SANDBOX_ALLOWED_FILE}"
        "${WORKERLET_BINDING_SANDBOX_DENIED_FILE}")
    workerlet_register_test(worker_binding_sandbox_network TIMEOUT 15 LABELS "sandbox"
        ${_workerlet_binding_sandbox_skip_args} COMMAND test-sandbox --binding-network)
    workerlet_register_test(worker_binding_sandbox_wasi TIMEOUT 15 LABELS "sandbox"
        ${_workerlet_binding_sandbox_skip_args} COMMAND test-sandbox --binding-wasi
        "${WORKERLET_BINDING_SANDBOX_ALLOWED_FILE}")
    workerlet_register_test(worker_binding_sandbox_union TIMEOUT 15 LABELS "sandbox"
        ${_workerlet_binding_sandbox_skip_args} COMMAND test-sandbox --binding-union
        "${WORKERLET_BINDING_SANDBOX_DIR}" "${WORKERLET_BINDING_SANDBOX_ALLOWED_FILE}"
        "${WORKERLET_BINDING_SANDBOX_DENIED_FILE}")
    workerlet_register_test(worker_binding_sandbox_setup_error TIMEOUT 15 LABELS "sandbox"
        ${_workerlet_binding_sandbox_skip_args} COMMAND test-sandbox --binding-setup-error)
    unset(_workerlet_binding_sandbox_skip_args)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        workerlet_add_cc_test(test-sandbox-fd-hygiene SOURCES tests/test_sandbox_fd_hygiene.cc LIBS
            workerlet_runtime)
        workerlet_register_test(worker_sandbox_fd_hygiene TIMEOUT 10 LABELS "sandbox" COMMAND
            test-sandbox-fd-hygiene $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(worker_process_environment_hygiene TIMEOUT 10 LABELS "host;process"
            COMMAND test-sandbox-fd-hygiene $<TARGET_FILE:workerlet-core> --non-strict)
        workerlet_register_test(worker_sandbox_namespaces TIMEOUT 10 LABELS "sandbox" SKIP_RETURN_CODE
            77 COMMAND test-sandbox --namespaces)
        workerlet_add_cc_test(test-sandbox-cgroup SOURCES tests/test_sandbox_cgroup.cc LIBS
            workerlet_runtime DEPENDS test-p0-fixture)
        workerlet_register_test(worker_sandbox_cgroup_v2 TIMEOUT 15 LABELS "sandbox" SKIP_RETURN_CODE 77
            COMMAND test-sandbox-cgroup $<TARGET_FILE:workerlet-core> "${WORKERLET_P0_FIXTURE}")
        workerlet_add_cc_test(test-sandbox-network-namespace SOURCES
            tests/test_sandbox_network_namespace.cc LIBS workerlet_runtime DEPENDS test-p0-fixture)
        workerlet_register_test(worker_sandbox_network_namespace TIMEOUT 15 LABELS "sandbox"
            SKIP_RETURN_CODE 77 COMMAND test-sandbox-network-namespace $<TARGET_FILE:workerlet-core>
            "${WORKERLET_P0_FIXTURE}")
    endif()
    workerlet_add_cc_test(test-worker-protocol-violation SOURCES tests/test_worker_protocol_violation.cc
        LIBS workerlet_runtime DEPENDS test-p0-fixture)
    workerlet_register_test(worker_rejects_request_credit_violation TIMEOUT 10 COMMAND
        test-worker-protocol-violation $<TARGET_FILE:workerlet-core> "${WORKERLET_P0_FIXTURE}")
    workerlet_add_cc_test(test-worker-zero-binding SOURCES tests/test_worker_zero_binding.cc LIBS
        workerlet_runtime Threads::Threads DEPENDS workerlet-core test-p0-fixture
        test-binding-import-fixture test-binding-call-fixture test-binding-owner-fixture
        test-binding-lifecycle-fixture)
    if(WIN32)
        target_link_libraries(test-worker-zero-binding PRIVATE ws2_32 advapi32)
    endif()
    workerlet_register_test(worker_zero_binding_regression TIMEOUT 60 COMMAND
        test-worker-zero-binding $<TARGET_FILE:workerlet-core> "${WORKERLET_P0_FIXTURE}"
        "${WORKERLET_BINDING_IMPORT_FIXTURE}" "${WORKERLET_BINDING_CALL_FIXTURE}"
        "${WORKERLET_BINDING_OWNER_FIXTURE}" "${WORKERLET_BINDING_LIFECYCLE_FIXTURE}")
    if(WIN32)
        workerlet_add_cc_test(test-windows-worker-environment SOURCES
            tests/test_windows_worker_environment.cc LIBS workerlet_runtime DEPENDS workerlet-core)
        workerlet_register_test(worker_windows_environment TIMEOUT 30 LABELS
            "worker;platform;environment" COMMAND test-windows-worker-environment
            $<TARGET_FILE:workerlet-core>)
    endif()
    workerlet_add_cc_test(test-fetch-cancel SOURCES tests/test_fetch_cancel.cc LIBS workerlet_runtime
        Threads::Threads DEPENDS test-p0-fixture)
    workerlet_register_test(worker_fetch_cancel_lifecycle TIMEOUT 30 COMMAND test-fetch-cancel
        $<TARGET_FILE:workerlet-core> "${WORKERLET_P0_FIXTURE}")
    set(WORKERLET_QUEUE_SATURATION_FIXTURE "${WORKERLET_GENERATED_DIR}/test-queue-saturation.js")
    add_custom_command(OUTPUT "${WORKERLET_QUEUE_SATURATION_FIXTURE}" COMMAND "${WORKERLET_ESBUILD}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/queue-saturation.js" --bundle --target=esnext
        --platform=neutral --format=esm "--outfile=${WORKERLET_QUEUE_SATURATION_FIXTURE}" DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/queue-saturation.js" VERBATIM)
    add_custom_target(test-queue-saturation-fixture DEPENDS "${WORKERLET_QUEUE_SATURATION_FIXTURE}")
    workerlet_add_cc_test(test-worker-timeout-writer-fixture CXX_STD 20 SOURCES
        tests/worker_timeout_writer_fixture.cc LIBS workerlet_worker_core DEPENDS workerlet-core)
    get_target_property(_workerlet_timeout_worker_ipo workerlet_worker_core INTERPROCEDURAL_OPTIMIZATION)
    if(_workerlet_timeout_worker_ipo)
        set_property(TARGET test-worker-timeout-writer-fixture PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
    endif()
    workerlet_add_cc_test(test-response-queue-saturation SOURCES tests/test_response_queue_saturation.cc
        LIBS workerlet_runtime Threads::Threads DEPENDS test-queue-saturation-fixture
        test-worker-timeout-writer-fixture)
    workerlet_register_test(worker_response_queue_saturation TIMEOUT 90 COMMAND
        test-response-queue-saturation $<TARGET_FILE:workerlet-core>
        "${WORKERLET_QUEUE_SATURATION_FIXTURE}")
    workerlet_register_test(worker_response_timeout_queue_pressure TIMEOUT 30 LABELS
        "worker;backpressure;lifecycle" COMMAND test-response-queue-saturation
        $<TARGET_FILE:test-worker-timeout-writer-fixture> "${WORKERLET_QUEUE_SATURATION_FIXTURE}" 18)
    workerlet_add_cc_test(test-direct-fetch-matrix SOURCES tests/test_direct_fetch_matrix.cc LIBS
        workerlet_runtime Threads::Threads websockets DEPENDS test-direct-fetch-matrix-fixture)
    workerlet_register_test(worker_direct_fetch_http_matrix TIMEOUT 40 COMMAND test-direct-fetch-matrix
        $<TARGET_FILE:workerlet-core> "${WORKERLET_DIRECT_FETCH_MATRIX_FIXTURE}")
    workerlet_register_test(worker_direct_fetch_bodyless TIMEOUT 40 LABELS "worker;fetch;lifecycle"
        COMMAND test-direct-fetch-matrix $<TARGET_FILE:workerlet-core>
        "${WORKERLET_DIRECT_FETCH_MATRIX_FIXTURE}" --bodyless)
    workerlet_register_test(worker_strict_sandbox_direct_fetch TIMEOUT 40 LABELS "sandbox" COMMAND
        test-direct-fetch-matrix $<TARGET_FILE:workerlet-core>
        "${WORKERLET_DIRECT_FETCH_MATRIX_FIXTURE}" --strict)
    set(WORKERLET_MBEDTLS_TEST_DATA
        "${CMAKE_CURRENT_SOURCE_DIR}/vendor/txiki.js/deps/mbedtls/framework/data_files")
    file(MAKE_DIRECTORY "${WORKERLET_SANDBOX_TEST_DATA_DIR}")
    configure_file("${WORKERLET_MBEDTLS_TEST_DATA}/test-ca-sha256.crt"
        "${WORKERLET_SANDBOX_TEST_DATA_DIR}/test-ca-sha256.crt" COPYONLY)
    workerlet_add_cc_test(test-direct-fetch-tls SOURCES tests/test_direct_fetch_tls.cc LIBS
        workerlet_runtime Threads::Threads mbedtls mbedx509 mbedcrypto DEPENDS
        test-direct-fetch-tls-fixture)
    workerlet_register_test(worker_direct_fetch_https_ca TIMEOUT 30 COMMAND test-direct-fetch-tls
        $<TARGET_FILE:workerlet-core> "${WORKERLET_DIRECT_FETCH_TLS_FIXTURE}"
        "${WORKERLET_MBEDTLS_TEST_DATA}/server2-sha256.crt" "${WORKERLET_MBEDTLS_TEST_DATA}/server2.key"
        "${WORKERLET_MBEDTLS_TEST_DATA}/test-ca-sha256.crt")
    if(WORKERLET_TEST_OPENSSL_EXECUTABLE)
        workerlet_register_test(worker_direct_fetch_https_tls12_rsa_pss TIMEOUT 30 LABELS "tls;rsa-pss"
            COMMAND test-direct-fetch-tls $<TARGET_FILE:workerlet-core>
            "${WORKERLET_DIRECT_FETCH_TLS_FIXTURE}" "${WORKERLET_MBEDTLS_TEST_DATA}/server2-sha256.crt"
            "${WORKERLET_MBEDTLS_TEST_DATA}/server2.key"
            "${WORKERLET_MBEDTLS_TEST_DATA}/test-ca-sha256.crt" --openssl
            "${WORKERLET_TEST_OPENSSL_EXECUTABLE}")
        workerlet_register_test(worker_strict_sandbox_https_tls12_rsa_pss TIMEOUT 30 LABELS
            "sandbox;tls;rsa-pss" COMMAND test-direct-fetch-tls $<TARGET_FILE:workerlet-core>
            "${WORKERLET_DIRECT_FETCH_TLS_FIXTURE}" "${WORKERLET_MBEDTLS_TEST_DATA}/server2-sha256.crt"
            "${WORKERLET_MBEDTLS_TEST_DATA}/server2.key"
            "${WORKERLET_SANDBOX_TEST_DATA_DIR}/test-ca-sha256.crt" --strict --openssl
            "${WORKERLET_TEST_OPENSSL_EXECUTABLE}")
    endif()
    workerlet_register_test(worker_strict_sandbox_https_ca TIMEOUT 30 LABELS "sandbox" COMMAND
        test-direct-fetch-tls $<TARGET_FILE:workerlet-core> "${WORKERLET_DIRECT_FETCH_TLS_FIXTURE}"
        "${WORKERLET_MBEDTLS_TEST_DATA}/server2-sha256.crt" "${WORKERLET_MBEDTLS_TEST_DATA}/server2.key"
        "${WORKERLET_SANDBOX_TEST_DATA_DIR}/test-ca-sha256.crt" --strict)
    workerlet_add_cc_test(test-stubborn-worker SOURCES tests/stubborn_worker.cc)
    workerlet_add_cc_test(test-worker-destroy-status CXX_STD 11 SOURCES
        tests/test_worker_destroy_status.cc LIBS workerlet_runtime INCLUDES tests DEPENDS workerlet-core)
    foreach(mode IN ITEMS null clean terminated)
        workerlet_register_test(worker_destroy_status_${mode} TIMEOUT 15 COMMAND
            test-worker-destroy-status ${mode} $<TARGET_FILE:workerlet-core>)
    endforeach()
    if(UNIX)
        workerlet_register_test(worker_destroy_status_reaped TIMEOUT 15 COMMAND
            test-worker-destroy-status reaped $<TARGET_FILE:workerlet-core>)
    endif()
    workerlet_add_cc_test(test-worker-lifecycle SOURCES tests/test_worker_lifecycle.cc LIBS
        workerlet_runtime INCLUDES tests)
    workerlet_register_test(worker_bounded_destroy TIMEOUT 5 COMMAND test-worker-lifecycle
        $<TARGET_FILE:test-stubborn-worker>)
    workerlet_add_cc_test(test-worker-timeout-drain SOURCES tests/test_worker_timeout_drain.cc LIBS
        workerlet_runtime INCLUDES tests)
    workerlet_register_test(worker_timeout_drain TIMEOUT 20 COMMAND test-worker-timeout-drain
        $<TARGET_FILE:test-stubborn-worker>)
    workerlet_add_cc_test(test-worker-watchdog-observation CXX_STD 11 SOURCES
        tests/test_worker_watchdog_observation.cc LIBS workerlet_runtime INCLUDES tests DEPENDS
        test-stubborn-worker)
    workerlet_register_test(worker_watchdog_active_deadline COMMAND test-worker-watchdog-observation
        $<TARGET_FILE:test-stubborn-worker> active)
    workerlet_register_test(worker_watchdog_late_first_observation COMMAND
        test-worker-watchdog-observation $<TARGET_FILE:test-stubborn-worker> late)
    set_tests_properties(worker_watchdog_active_deadline worker_watchdog_late_first_observation
        PROPERTIES TIMEOUT 10 LABELS "worker;abi;timeout;lifecycle")
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND WORKERLET_SANDBOX_PROFILE STREQUAL "sanitizer" AND
    WORKERLET_ENABLE_ASAN)
    find_package(Threads REQUIRED)
    workerlet_add_cc_test(test-sanitizer-leak-control SOURCES tests/test_sanitizer_leak_control.cc
        src/worker/sandbox.cc src/worker/sandbox_darwin.cc $<TARGET_OBJECTS:workerlet_common> LIBS
        Threads::Threads)
    foreach(leak_case IN ITEMS clean leak)
        workerlet_register_test("sanitizer_sandbox_${leak_case}" TIMEOUT 40 LABELS
            "sanitizer;sandbox;memory" ENVIRONMENT
            "ASAN_OPTIONS=detect_leaks=1:abort_on_error=1:strict_string_checks=1;UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1"
            COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_sanitizer_leak_control.py" --binary
            $<TARGET_FILE:test-sanitizer-leak-control> --case "${leak_case}")
    endforeach()
endif()
if(TARGET tjs)
    workerlet_add_cc_test(test-quickjs-turbo-integration CXX_C99 CXX_STD 11 SOURCES
        tests/test_quickjs_turbo_integration.cc LIBS tjs INCLUDES "${WORKERLET_TXIKI_OVERLAY}/src")
    if(WORKERLET_ENABLE_ASAN OR WORKERLET_ENABLE_UBSAN OR WORKERLET_ENABLE_TSAN OR WORKERLET_BUILD_FUZZERS)
        target_compile_definitions(test-quickjs-turbo-integration PRIVATE WORKERLET_SANITIZER_BUILD=1)
    endif()
    workerlet_register_test(quickjs_turbo_integration TIMEOUT 30 LABELS "worker;engine;turbo" COMMAND
        test-quickjs-turbo-integration)
endif()
if(TARGET workerlet-core AND CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin|Windows)$")
    workerlet_add_cc_test(test-long-stream-memory CXX_STD 20 SOURCES tests/test_long_stream_memory.cc
        LIBS workerlet_runtime DEPENDS workerlet-core)
    set(stream_memory_smoke_limits --open-allowance 65536 --idle-allowance 262144)
    workerlet_register_test(worker_long_stream_memory_smoke TIMEOUT 120 LABELS "worker;streams;memory"
        COMMAND test-long-stream-memory --worker $<TARGET_FILE:workerlet-core> --mode all-smoke --chunks
        4000 ${stream_memory_smoke_limits})
    if(TARGET workerlet AND WORKERLET_HOST_TEST_NODE)
        workerlet_register_test(worker_long_stream_sse_smoke TIMEOUT 120 LABELS
            "host;worker;streams;sse;memory" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_long_stream_sse_managed.mjs" --host
            $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --chunks 4000 --paced-chunks
            60 --paced-interval-ms 5)
        workerlet_register_test(worker_long_stream_sse_managed_smoke TIMEOUT 180 LABELS
            "host;worker;managed;streams;sse;memory" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_long_stream_sse_managed.mjs" --host
            $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --managed --mode gated
            --chunks 4000)
        workerlet_register_test(worker_long_stream_ws_managed_smoke TIMEOUT 180 LABELS
            "host;worker;managed;websocket;streams;memory" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_long_stream_ws_managed.mjs" --host
            $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode all --frames 4000
            --concurrent 16 --concurrent-frames 100 --churn-clean 30 --churn-rst 10 --push-frames 4000)
        if(TARGET workerlet-compile)
            workerlet_register_test(host_cli_and_resource_diagnostics COMMAND
                "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_host_cli_and_diagnostics.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --compiler
                $<TARGET_FILE:workerlet-compile> --expected-version "${PROJECT_VERSION}")
        else()
            workerlet_register_test(host_cli_and_resource_diagnostics COMMAND
                "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_host_cli_and_diagnostics.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --expected-version
                "${PROJECT_VERSION}")
        endif()
        set_tests_properties(host_cli_and_resource_diagnostics PROPERTIES TIMEOUT 60 LABELS
            "host;cli;diagnostics")
        workerlet_register_test(host_managed_cross_platform TIMEOUT 120 LABELS
            "host;managed;cross-platform" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_host_managed_cross_platform.mjs" --host
            $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(fetch_seeded_sequences TIMEOUT 60 LABELS "worker;fetch;seeded" COMMAND
            "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_fetch_seeded_sequences.mjs" --host
            $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --seeds 32 --steps 24)
        workerlet_register_test(fetch_and_api_contracts TIMEOUT 90 LABELS
            "worker;fetch;streams;binding;regression" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_fetch_and_api_contracts.mjs" --host
            $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(eventsource_and_core_hardening TIMEOUT 90 LABELS
            "worker;fetch;sse;streams;sandbox;regression" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_eventsource_and_core_hardening.mjs" --host
            $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(engine_permissions_and_top_level_io TIMEOUT 90 LABELS
            "worker;permissions;wasm;regression" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_engine_permissions_and_top_level_io.mjs" --host
            $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(scheduler_abort_and_user_timing TIMEOUT 90 LABELS
            "worker;fetch;streams;regression" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_scheduler_abort_and_user_timing.mjs" --host
            $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(body_bytes_formdata_and_console TIMEOUT 90 LABELS
            "worker;fetch;binding;streams;regression" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_body_bytes_formdata_and_console.mjs" --host
            $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(webcrypto_and_urlencoded_contracts TIMEOUT 90 LABELS
            "worker;fetch;crypto;regression" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_webcrypto_and_urlencoded_contracts.mjs" --host
            $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(wasm_policy_and_intrinsic_hardening TIMEOUT 90 LABELS
            "worker;permissions;wasm;binding;regression" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_wasm_policy_and_intrinsic_hardening.mjs" --host
            $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(structured_clone_unification_contract TIMEOUT 90 LABELS
            "worker;structured-clone;compatibility;regression" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_structured_clone_unification.mjs"
            $<TARGET_FILE:workerlet> $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(decompression_stream_contract TIMEOUT 90 LABELS
            "worker;streams;compression;compatibility;regression" COMMAND
            "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_decompression_stream_contract.mjs" --host
            $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(density_tier1_contracts TIMEOUT 90 LABELS
            "worker;memory;binding;regression" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_density_tier1_contracts.mjs" --host
            $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_local_bytecode_cache_e2e TIMEOUT 90 LABELS
            "worker;memory;bytecode;regression" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_local_bytecode_cache_e2e.mjs" --host
            $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(test262_es2022_es2025_gate TIMEOUT 180 LABELS
            "worker;test262;compatibility;regression" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/run-test262-gate.mjs" --host $<TARGET_FILE:workerlet>
            --worker $<TARGET_FILE:workerlet-core> --verify-differential
            "${CMAKE_CURRENT_SOURCE_DIR}/docs/data/test262-differential-v060.json")
        workerlet_register_test(test262_differential_contract_controls TIMEOUT 90 LABELS
            "worker;test262;compatibility;regression" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_test262_gate.mjs" --host $<TARGET_FILE:workerlet>
            --worker $<TARGET_FILE:workerlet-core>)
        if(WORKERLET_ENABLE_DEBUGGER)
            set(_workerlet_inspector_e2e_cmd "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_inspector_cdp_e2e.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core>)
            if(TARGET workerlet-compile)
                list(APPEND _workerlet_inspector_e2e_cmd --compiler $<TARGET_FILE:workerlet-compile>)
            endif()
            workerlet_register_test(inspector_cdp_e2e TIMEOUT 120 LABELS
                "host;worker;debugger;cdp;integration;regression" COMMAND
                ${_workerlet_inspector_e2e_cmd})
        endif()
        if(EXISTS "${WORKERLET_MBEDTLS_TEST_DATA}/server2-sha256.crt")
            workerlet_add_cc_test(test-tjs-h2-pool-driver CXX_C99 CXX_STD 20 SOURCES
                tests/test_tjs_h2_pool_driver.cc LIBS tjs workerlet_runtime Threads::Threads INCLUDES
                "${WORKERLET_TXIKI_OVERLAY}/src")
            if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$")
                target_compile_definitions(test-tjs-h2-pool-driver PRIVATE
                    WORKERLET_H2_DRIVER_WRAP_GETADDRINFO=1)
                target_link_options(test-tjs-h2-pool-driver PRIVATE "LINKER:--wrap=uv_getaddrinfo")
            endif()
            workerlet_register_test(h2_connection_pool_contracts TIMEOUT 60 LABELS
                "worker;fetch;http2;tls;regression" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_h2_connection_pool_contracts.mjs" --driver
                $<TARGET_FILE:test-tjs-h2-pool-driver> --cert
                "${WORKERLET_MBEDTLS_TEST_DATA}/server2-sha256.crt" --key
                "${WORKERLET_MBEDTLS_TEST_DATA}/server2.key" --ca
                "${WORKERLET_MBEDTLS_TEST_DATA}/test-ca-sha256.crt")
        endif()
        if(WORKERLET_BUILD_HOST AND Boost_FOUND)
            workerlet_register_test(response_content_length_shortcircuit TIMEOUT 30 LABELS
                "worker;host;http;regression" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_response_content_length_shortcircuit.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core>)
        endif()
        workerlet_register_test(host_lifecycle_seeded TIMEOUT 120 LABELS
            "host;managed;lifecycle;seeded" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_host_lifecycle_seeded.mjs" --host
            $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --seeds 4)
    endif()
endif()
