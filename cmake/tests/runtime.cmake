# workerlet runtime test suite (Stage 7.4.1 S-01).
workerlet_add_cc_test(test-benchmark-cold-measurement CXX_STD 20 SOURCES
    tests/test_benchmark_cold_measurement.cc INCLUDES bench)
workerlet_register_test(benchmark_cold_measurement TIMEOUT 10 LABELS "benchmark;measurement" COMMAND
    test-benchmark-cold-measurement)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND WORKERLET_BUILD_WORKER)
    workerlet_add_cc_test(test-cold-worker-descendant CXX_STD 20 SOURCES
        tests/helpers/cold_worker_descendant.cc)
endif()
workerlet_add_cc_test(test-protocol SOURCES tests/test_protocol.cc LIBS workerlet_runtime)
workerlet_register_test(protocol COMMAND test-protocol)
workerlet_add_cc_test(test-flat-u64-map CXX_STD 20 SOURCES tests/test_flat_u64_map.cc)
workerlet_register_test(flat_u64_map COMMAND test-flat-u64-map)
workerlet_add_cc_test(test-fetch-upgrade-metadata SOURCES tests/test_fetch_upgrade_metadata.cc LIBS
    workerlet_runtime)
workerlet_register_test(fetch_upgrade_metadata TIMEOUT 10 LABELS "protocol;fetch;websocket" COMMAND
    test-fetch-upgrade-metadata)
workerlet_add_cc_test(test-fetch-upgrade-abi SOURCES tests/test_fetch_upgrade_abi.cc LIBS workerlet_runtime)
workerlet_register_test(fetch_upgrade_abi TIMEOUT 30 LABELS "protocol;fetch;websocket;abi" COMMAND
    test-fetch-upgrade-abi)
workerlet_add_cc_test(test-fetchrpc-v4 SOURCES tests/test_fetchrpc_v4.cc LIBS workerlet_runtime
    workerlet_jansson DEFS FETCHRPC_V4_SURFACE)
workerlet_register_test(fetchrpc_v4_boundary COMMAND test-fetchrpc-v4
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/fetchrpc-v4/vectors.json")
workerlet_add_cc_test(c11-channel-probe SOURCES examples/c11-embed/channel_probe.c LIBS workerlet_runtime)
if(TARGET workerlet-core)
    workerlet_register_test(c11_channel_probe COMMAND c11-channel-probe "$<TARGET_FILE:workerlet-core>")
endif()
# Spawned across workerlet_worker_spawn_ex under production seccomp, where ASan init would trip seccomp.
workerlet_add_cc_test(fake-worker-peer UNINSTRUMENTED SOURCES tests/fake_worker_peer.cc
    src/common/protocol.cc)
if(WIN32)
    target_link_libraries(fake-worker-peer PRIVATE ws2_32 shell32)
endif()
workerlet_add_cc_test(test-channel-abi SOURCES tests/test_channel_abi.cc LIBS workerlet_runtime
    DEPENDS fake-worker-peer)
workerlet_register_test(channel_abi TIMEOUT 60 COMMAND test-channel-abi "$<TARGET_FILE:fake-worker-peer>")
workerlet_add_cc_test(test-channel-registry CXX_STD 14 SOURCES tests/test_channel_registry.cc LIBS
    workerlet_runtime workerlet_jansson)
workerlet_register_test(channel_registry COMMAND test-channel-registry
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/fetchrpc-v4/vectors.json")
workerlet_add_cc_test(test-channel-races CXX_STD 11 SOURCES tests/test_channel_races.cc LIBS
    workerlet_runtime)
workerlet_register_test(channel_two_peer_races TIMEOUT 15 COMMAND test-channel-races)
workerlet_add_cc_test(test-channel-io CXX_STD 11 SOURCES tests/test_channel_io.cc
    src/common/channel_io.cc src/common/channel_registry.cc src/common/protocol.cc)
if(MSVC)
    target_compile_definitions(test-channel-io PRIVATE _ITERATOR_DEBUG_LEVEL=0)
    workerlet_add_cc_test(test-channel-io-debug CXX_STD 11 SOURCES tests/test_channel_io.cc
        src/common/channel_io.cc src/common/channel_registry.cc src/common/protocol.cc DEFS
        _ITERATOR_DEBUG_LEVEL=2 WORKERLET_CHANNEL_IO_NO_FAULT_SWEEP=1)
    set_target_properties(test-channel-io-debug PROPERTIES MSVC_RUNTIME_LIBRARY MultiThreadedDebug)
    workerlet_register_test(channel_owned_io_debug TIMEOUT 15 LABELS "windows;protocol;debug" COMMAND
        test-channel-io-debug)
endif()
workerlet_register_test(channel_owned_io TIMEOUT 15 COMMAND test-channel-io)
workerlet_add_cc_test(test-ws-stream SOURCES tests/test_ws_stream.cc src/host/ws_stream.cc
    src/common/protocol.cc)
workerlet_register_test(ws_incremental_stream TIMEOUT 15 LABELS "host;websocket" COMMAND test-ws-stream)
workerlet_add_cc_test(test-outbound-buffer SOURCES tests/test_outbound_buffer.cc LIBS workerlet_runtime)
workerlet_register_test(outbound_buffer COMMAND test-outbound-buffer)
workerlet_add_cc_test(test-density-tier1-primitives SOURCES tests/test_density_tier1_primitives.cc LIBS
    workerlet_runtime)
workerlet_register_test(density_tier1_primitives COMMAND test-density-tier1-primitives)
workerlet_add_cc_test(test-cpu-topology SOURCES tests/test_cpu_topology.cc LIBS workerlet_runtime)
workerlet_register_test(cpu_topology COMMAND test-cpu-topology)
workerlet_add_cc_test(test-ipc-validation SOURCES tests/test_ipc_validation.cc LIBS workerlet_runtime)
workerlet_register_test(ipc_validation COMMAND test-ipc-validation)
workerlet_add_cc_test(test-egress-policy SOURCES tests/test_egress_policy.cc LIBS workerlet_runtime)
workerlet_register_test(egress_policy COMMAND test-egress-policy)
workerlet_add_cc_test(test-capability-policy SOURCES tests/test_capability_policy.cc LIBS
    workerlet_runtime DEFS WORKERLET_CAPABILITY_MANIFEST_PATH="${WORKERLET_CAPABILITY_MANIFEST}")
workerlet_register_test(capability_policy COMMAND test-capability-policy)
workerlet_add_cc_test(test-public-header SOURCES tests/test_public_header.c LIBS workerlet_runtime)
workerlet_register_test(public_header COMMAND test-public-header)
workerlet_add_cc_test(test-cpp-header SOURCES tests/test_cpp_header.cc LIBS workerlet_runtime)
workerlet_register_test(cpp_header COMMAND test-cpp-header)
if(TARGET workerlet-core)
    set(_workerlet_cpp_wrapper_std 11)
    if(MSVC)
        set(_workerlet_cpp_wrapper_std 17)
    endif()
    workerlet_add_cc_test(test-cpp-runtime-wrapper CXX_STD ${_workerlet_cpp_wrapper_std} SOURCES
        tests/test_cpp_runtime_wrapper.cc LIBS workerlet::runtime workerlet::worker_core
        DEPENDS workerlet-core)
    workerlet_register_test(cpp_runtime_wrapper TIMEOUT 30 LABELS "abi;cpp;runtime" COMMAND
        test-cpp-runtime-wrapper "$<TARGET_FILE:workerlet-core>")
    unset(_workerlet_cpp_wrapper_std)
endif()
if(NOT WORKERLET_ENABLE_TSAN)
    workerlet_add_cc_test(test-abi-guard SOURCES tests/test_abi_guard.cc LIBS workerlet_runtime)
    if(WORKERLET_BUILD_HOST)
        target_link_libraries(test-abi-guard PRIVATE workerlet_host_core)
        target_include_directories(test-abi-guard PRIVATE src "${WORKERLET_GENERATED_DIR}")
        target_compile_features(test-abi-guard PRIVATE cxx_std_20)
        target_compile_definitions(test-abi-guard PRIVATE WORKERLET_TEST_HOST_REHASH=1)
    endif()
    if(TARGET workerlet-core)
        workerlet_register_test(abi_guard_oom_countdown COMMAND test-abi-guard
            $<TARGET_FILE:workerlet-core>)
        foreach(WORKERLET_ABI_OOM_MODE IN ITEMS egress-empty egress-rules capability-empty
            permission-rule capability-snapshot v4-carriage v4-channels snapshot-v4-channels)
            string(REPLACE "-" "_" WORKERLET_ABI_OOM_CASE "${WORKERLET_ABI_OOM_MODE}")
            set(WORKERLET_ABI_OOM_TEST "abi_guard_oom_${WORKERLET_ABI_OOM_CASE}")
            workerlet_register_test("${WORKERLET_ABI_OOM_TEST}" TIMEOUT 60 LABELS "abi;memory" COMMAND
                test-abi-guard $<TARGET_FILE:workerlet-core> "${WORKERLET_ABI_OOM_MODE}")
        endforeach()
    else()
        workerlet_register_test(abi_guard_oom_countdown COMMAND test-abi-guard)
    endif()
    workerlet_register_test(abi_guard_without_worker COMMAND test-abi-guard)
    set_tests_properties(abi_guard_oom_countdown abi_guard_without_worker PROPERTIES TIMEOUT 60 LABELS
        "abi;memory")
endif()
workerlet_add_cc_test(test-abi-guard-c SOURCES tests/test_abi_guard_c.c LIBS workerlet_runtime)
if(TARGET workerlet-core)
    workerlet_register_test(abi_guard_c_caller COMMAND test-abi-guard-c $<TARGET_FILE:workerlet-core>)
else()
    workerlet_register_test(abi_guard_c_caller COMMAND test-abi-guard-c)
endif()
workerlet_add_cc_test(test-wpt-report SOURCES tests/test_wpt_report.cc tests/wpt_report.cc INCLUDES tests)
workerlet_register_test(wpt_report_nonzero_gate COMMAND test-wpt-report)
if(WORKERLET_BUILD_WORKER)
    workerlet_add_cc_test(test-cpu-affinity SOURCES tests/test_cpu_affinity.cc LIBS workerlet_runtime)
    workerlet_register_test(worker_cpu_affinity TIMEOUT 15 SKIP_RETURN_CODE 77 COMMAND test-cpu-affinity
        "$<TARGET_FILE:workerlet-core>")
endif()
workerlet_add_cc_test(test-audit SOURCES tests/test_audit.cc LIBS workerlet_runtime)
workerlet_register_test(audit COMMAND test-audit)
if(WORKERLET_BUILD_FUZZERS)
    add_custom_target(verify-fetchrpc-fuzz-corpus COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate-fetchrpc-fuzz-corpus.py" --check VERBATIM)
    workerlet_register_test(fetchrpc_fuzz_corpus_generated TIMEOUT 10 LABELS "fuzz;source" COMMAND
        "${WORKERLET_PYTHON3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate-fetchrpc-fuzz-corpus.py" --check)
    file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/tests/fuzz/corpus" DESTINATION
        "${CMAKE_CURRENT_BINARY_DIR}/fuzz")
    workerlet_add_fuzzer(fuzz-protocol-parser tests/fuzz/fuzz_protocol_parser.cc protocol
        src/common/protocol.cc)
    workerlet_add_fuzzer(fuzz-response-headers tests/fuzz/fuzz_response_headers.cc response_headers
        src/common/protocol.cc src/common/response_headers.cc)
    workerlet_add_fuzzer(fuzz-worker-protocol tests/fuzz/fuzz_worker_protocol.cc worker_protocol
        src/common/egress_policy.cc src/common/capability_policy.cc src/common/ipc_validation.cc
        src/common/protocol.cc)
    workerlet_add_fuzzer(fuzz-audit-decode tests/fuzz/fuzz_audit_decode.cc audit src/runtime/audit.cc
        src/common/protocol.cc)
    workerlet_add_fuzzer(fuzz-channel-registry tests/fuzz/fuzz_channel_registry.cc channel_registry
        src/common/channel_registry.cc src/common/protocol.cc)
    find_package(OpenSSL 3.0 REQUIRED COMPONENTS Crypto)
    workerlet_add_fuzzer(fuzz-websocket-frames tests/fuzz/fuzz_websocket_frames.cc websocket_frames
        src/host/ws_codec.cc src/host/ws_stream.cc src/common/protocol.cc)
    target_link_libraries(fuzz-websocket-frames PRIVATE OpenSSL::Crypto)
    target_compile_options(fuzz-websocket-frames PRIVATE -O2)
    set_tests_properties(fuzz-websocket-frames_smoke PROPERTIES TIMEOUT 120)
    find_package(Boost 1.74 REQUIRED)
    workerlet_add_fuzzer(fuzz-websocket-handshake tests/fuzz/fuzz_websocket_handshake.cc
        websocket_handshake src/host/ws_codec.cc src/host/request_normalization.cc
        src/host/net_target.cc src/host/websocket_session.cc src/host/ws_stream.cc
        src/host/channel_ledger.cc src/common/protocol.cc)
    set_target_properties(fuzz-websocket-handshake PROPERTIES CXX_STANDARD 20)
    target_link_libraries(fuzz-websocket-handshake PRIVATE OpenSSL::Crypto)
    if(TARGET Boost::headers)
        target_link_libraries(fuzz-websocket-handshake PRIVATE Boost::headers)
    else()
        target_include_directories(fuzz-websocket-handshake SYSTEM PRIVATE ${Boost_INCLUDE_DIRS})
    endif()
    add_custom_target(verify-channel-websocket-fuzz-corpus COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate-channel-websocket-fuzz-corpus.py" --check VERBATIM)
    workerlet_register_test(channel_websocket_fuzz_corpus_generated TIMEOUT 10 LABELS "fuzz;source"
        COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate-channel-websocket-fuzz-corpus.py" --check)
    add_dependencies(fuzz-channel-registry verify-channel-websocket-fuzz-corpus)
    add_dependencies(fuzz-websocket-frames verify-channel-websocket-fuzz-corpus)
    add_dependencies(fuzz-websocket-handshake verify-channel-websocket-fuzz-corpus)
    add_dependencies(fuzz-protocol-parser verify-fetchrpc-fuzz-corpus)
    add_dependencies(fuzz-worker-protocol verify-fetchrpc-fuzz-corpus)
    workerlet_add_fuzzer(fuzz-binding-stream-table tests/fuzz/fuzz_binding_stream_table.cc
        binding_stream_table src/worker/binding_stream_table.cc src/worker/binding_rpc_ledger.cc)
    target_include_directories(fuzz-binding-stream-table PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/vendor/txiki.js/deps/quickjs")
    workerlet_add_fuzzer(fuzz-binding-handle-table tests/fuzz/fuzz_binding_handle_table.cc
        binding_handle_table src/worker/binding_handle_table.cc src/worker/binding_rpc_ledger.cc)
    add_custom_target(verify-binding-v2-fuzz-corpus COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate-binding-v2-fuzz-corpus.py" --check VERBATIM)
    workerlet_register_test(binding_v2_fuzz_corpus_generated TIMEOUT 10 LABELS "fuzz;source" COMMAND
        "${WORKERLET_PYTHON3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate-binding-v2-fuzz-corpus.py" --check)
    add_dependencies(fuzz-binding-stream-table verify-binding-v2-fuzz-corpus)
    add_dependencies(fuzz-binding-handle-table verify-binding-v2-fuzz-corpus)
endif()
if(TARGET workerlet-core AND CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin|Windows)$")
    add_library(test-worker-spawn-rollback-client OBJECT src/runtime/client_spawn.cc)
    target_include_directories(test-worker-spawn-rollback-client PRIVATE include src tests
        "${WORKERLET_GENERATED_DIR}")
    target_link_libraries(test-worker-spawn-rollback-client PRIVATE workerlet_sanitizers)
    target_compile_definitions(test-worker-spawn-rollback-client PRIVATE
        WORKERLET_TEST_SPAWN_ROLLBACK_RENAME=1)
    if(WORKERLET_ENABLE_ASAN)
        target_compile_definitions(test-worker-spawn-rollback-client PRIVATE WORKERLET_ASAN_BUILD=1)
    endif()
    if(WORKERLET_ENABLE_TSAN)
        target_compile_definitions(test-worker-spawn-rollback-client PRIVATE WORKERLET_TSAN_BUILD=1)
    endif()
    if(MSVC)
        target_compile_options(test-worker-spawn-rollback-client PRIVATE
            "/FI${CMAKE_CURRENT_SOURCE_DIR}/tests/worker_spawn_rollback_hooks.h")
    else()
        target_compile_options(test-worker-spawn-rollback-client PRIVATE -include
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/worker_spawn_rollback_hooks.h")
    endif()
    workerlet_add_cc_test(test-worker-spawn-rollback SOURCES tests/test_worker_spawn_rollback.cc
        $<TARGET_OBJECTS:test-worker-spawn-rollback-client> LIBS workerlet_runtime Threads::Threads
        INCLUDES tests DEPENDS workerlet-core test-stubborn-worker)
    foreach(rollback_target IN ITEMS test-worker-spawn-rollback-client test-worker-spawn-rollback)
        set_target_properties(${rollback_target} PROPERTIES CXX_STANDARD 11 CXX_STANDARD_REQUIRED ON
            CXX_EXTENSIONS OFF)
        if(WORKERLET_ENABLE_ASAN)
            target_compile_definitions(${rollback_target} PRIVATE WORKERLET_ASAN_BUILD=1)
        endif()
        target_link_libraries(${rollback_target} PRIVATE workerlet_warnings
            workerlet_warnings_no_maybe_uninit)
    endforeach()
    workerlet_register_test(worker_spawn_rollback TIMEOUT 15 LABELS "worker;abi;lifecycle;allocation"
        COMMAND test-worker-spawn-rollback $<TARGET_FILE:workerlet-core>
        $<TARGET_FILE:test-stubborn-worker>)
endif()
