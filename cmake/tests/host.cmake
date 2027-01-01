# workerlet host test suite (Stage 7.4.1 S-01).
find_package(Threads REQUIRED)
workerlet_add_cc_test(test-host-thread CXX_STD 20 SOURCES tests/test_host_thread.cc LIBS
    Threads::Threads)
workerlet_register_test(host_thread_contract TIMEOUT 15 LABELS "host" COMMAND test-host-thread)
workerlet_register_test(managed_soak_driver_controls TIMEOUT 30 LABELS "soak;negative-controls" COMMAND
    "${WORKERLET_PYTHON3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_managed_soak_driver.py")
workerlet_register_test(asan_memory_acceptance_controls TIMEOUT 30 LABELS
    "build;sanitizer;negative-controls" COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_asan_memory_acceptance.py")
if(TARGET workerlet_host_core)
    workerlet_add_cc_test(test-host-parent-stop-monitor CXX_STD 20 SOURCES
        tests/test_host_parent_stop_monitor.cc LIBS workerlet_host_core)
    workerlet_register_test(host_parent_stop_monitor TIMEOUT 10 LABELS "host;lifecycle;descriptor"
        COMMAND test-host-parent-stop-monitor)
endif()
if(WORKERLET_BUILD_HOST)
    find_package(OpenSSL 3.0 REQUIRED COMPONENTS Crypto)
    workerlet_add_cc_test(test-host-config CXX_STD 20 SOURCES tests/test_host_config.cc LIBS
        workerlet_host_core)
    workerlet_register_test(host_config COMMAND test-host-config)
    if(UNIX)
        workerlet_register_test(release_install_script TIMEOUT 30 LABELS "release;install" COMMAND bash
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_install_script.sh"
            "${CMAKE_CURRENT_SOURCE_DIR}/install.sh")
    endif()
    workerlet_add_cc_test(test-host-config-model CXX_STD 20 SOURCES tests/test_host_config_model.cc LIBS
        workerlet_host_core Boost::system)
    workerlet_register_test(host_config_model COMMAND test-host-config-model)
    workerlet_register_test(host_config_model_min_ready_ceiling COMMAND test-host-config-model
        min_ready_ceiling)
    foreach(memory_case IN ITEMS memory_inheritance_compatible memory_inheritance_conflict)
        workerlet_register_test(host_config_model_${memory_case} COMMAND test-host-config-model
            ${memory_case})
    endforeach()
    if(Boost_FOUND)
        workerlet_add_cc_test(test-host-client-disconnect CXX_STD 20 SOURCES
            tests/test_host_client_disconnect.cc LIBS Boost::system Threads::Threads)
        workerlet_register_test(host_client_disconnect_probe TIMEOUT 10 LABELS "host;http;lifecycle"
            COMMAND test-host-client-disconnect)
    endif()
    workerlet_add_binding_test(test-host-binding-config tests/test_host_binding_config.cc)
    workerlet_register_test(host_binding_config COMMAND test-host-binding-config)
    workerlet_add_binding_test(test-host-binding-manifest tests/test_host_binding_manifest.cc)
    workerlet_register_test(host_binding_manifest COMMAND test-host-binding-manifest)
    if(NOT WIN32)
        workerlet_add_binding_test(test-host-binding-registry tests/test_host_binding_registry.cc)
        workerlet_register_test(host_binding_registry COMMAND test-host-binding-registry)
    else()
        workerlet_add_binding_test(test-host-binding-registry-win tests/test_host_binding_registry_win.cc)
        workerlet_register_test(host_binding_registry_win COMMAND test-host-binding-registry-win)
    endif()
    workerlet_add_binding_test(test-host-binding-compile tests/test_host_binding_compile.cc)
    workerlet_register_test(host_binding_compile COMMAND test-host-binding-compile)
    workerlet_add_cc_test(test-host-trusted-key-store CXX_STD 20 SOURCES
        tests/test_host_trusted_key_store.cc LIBS workerlet_host_core)
    workerlet_register_test(host_trusted_key_store COMMAND test-host-trusted-key-store)
    workerlet_add_cc_test(test-host-safe-fd-read CXX_STD 20 SOURCES tests/test_host_safe_fd_read.cc LIBS
        workerlet_host_core)
    workerlet_register_test(host_safe_fd_read COMMAND test-host-safe-fd-read)
    workerlet_add_cc_test(test-ws-codec CXX_STD 20 SOURCES tests/test_ws_codec.cc LIBS
        workerlet_host_core)
    workerlet_register_test(ws_codec COMMAND test-ws-codec)
    workerlet_add_cc_test(test-host-bytecode-attestation CXX_STD 20 SOURCES
        tests/test_host_bytecode_attestation.cc LIBS workerlet_host_core OpenSSL::Crypto)
    workerlet_register_test(host_bytecode_attestation COMMAND test-host-bytecode-attestation)
    if(WORKERLET_BUILD_WORKER)
        workerlet_add_cc_test(test-runtime-bytecode-compiler-round-trip CXX_STD 20 SOURCES
            tests/test_runtime_bytecode_compiler_round_trip.cc LIBS workerlet_runtime
            workerlet_host_core workerlet_jansson OpenSSL::Crypto DEPENDS workerlet-compile
            workerlet-core)
        workerlet_register_test(runtime_bytecode_compiler_round_trip TIMEOUT 60 COMMAND
            test-runtime-bytecode-compiler-round-trip $<TARGET_FILE:workerlet-compile>
            $<TARGET_FILE:workerlet-core>
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/ipc-sync-response.js")
        workerlet_add_cc_test(test-host-local-bytecode-cache CXX_STD 20 SOURCES
            tests/test_host_local_bytecode_cache.cc LIBS workerlet_runtime workerlet_host_core
            OpenSSL::Crypto DEPENDS workerlet-core)
        workerlet_register_test(host_local_bytecode_cache TIMEOUT 60 COMMAND
            test-host-local-bytecode-cache --worker $<TARGET_FILE:workerlet-core>)
    endif()
    workerlet_add_cc_test(test-host-artifact-safe-read CXX_STD 20 SOURCES
        tests/test_host_artifact_safe_read.cc LIBS workerlet_host_core)
    if(WIN32)
        target_link_libraries(test-host-artifact-safe-read PRIVATE ws2_32 advapi32)
    endif()
    workerlet_register_test(host_artifact_safe_read COMMAND test-host-artifact-safe-read)
    workerlet_add_cc_test(test-host-secret-file-provider CXX_STD 20 SOURCES
        tests/test_host_secret_file_provider.cc LIBS workerlet_host_core)
    if(WIN32)
        target_link_libraries(test-host-secret-file-provider PRIVATE ws2_32 advapi32)
    endif()
    workerlet_register_test(host_secret_file_provider COMMAND test-host-secret-file-provider)
    workerlet_add_cc_test(test-host-admin-api CXX_STD 20 SOURCES tests/test_host_admin_api.cc LIBS
        workerlet_host_core)
    if(WIN32)
        target_link_libraries(test-host-admin-api PRIVATE ws2_32 advapi32)
    endif()
    foreach(WORKERLET_ADMIN_API_TEST_ID host_admin_peer_credentials host_admin_socket_mode
        host_admin_global_authorization host_admin_four_endpoints host_admin_request_limits
        host_admin_strict_requests_and_redaction host_admin_identifier_grammar
        host_admin_bodyless_routes_and_safe_status host_admin_backend_exception_redacted
        host_admin_backend_output_validation host_admin_submission_status
        host_admin_stale_socket_recovery host_admin_socket_path_fail_closed)
        workerlet_register_test("${WORKERLET_ADMIN_API_TEST_ID}" TIMEOUT 10 COMMAND
            test-host-admin-api "${WORKERLET_ADMIN_API_TEST_ID}")
    endforeach()
    if(UNIX)
        workerlet_register_test(host_admin_socket_group TIMEOUT 10 COMMAND test-host-admin-api
            host_admin_socket_group)
    endif()
    workerlet_add_cc_test(test-host-poll-limits CXX_STD 20 SOURCES tests/test_host_poll_limits.cc LIBS
        workerlet_host_core Boost::system Threads::Threads)
    workerlet_register_test(host_poll_limits_saturation TIMEOUT 10 COMMAND test-host-poll-limits)
    workerlet_add_cc_test(test-host-credit-limits CXX_STD 20 SOURCES tests/test_host_credit_limits.cc
        LIBS workerlet_host_core Boost::system Threads::Threads)
    workerlet_register_test(host_credit_limits_clamp TIMEOUT 10 COMMAND test-host-credit-limits)
    if(Boost_FOUND)
        find_package(Threads REQUIRED)
        workerlet_add_cc_test(test-host-admin-http CXX_STD 20 SOURCES tests/test_host_admin_http.cc LIBS
            workerlet_host_core Boost::system Threads::Threads)
        if(WIN32)
            target_link_libraries(test-host-admin-http PRIVATE ws2_32 advapi32)
        endif()
        foreach(WORKERLET_ADMIN_HTTP_TEST_ID host_admin_http_authorized_round_trip
            host_admin_http_fragmented_headers host_admin_http_chunked_requests
            host_admin_http_chunked_errors host_admin_http_fragmented_limits
            host_admin_http_buffer_boundaries host_admin_http_peer_rejected_before_read
            host_admin_http_framing_limits host_admin_http_smuggling_rejected
            host_admin_http_slow_header_timeout host_admin_http_slow_drip_deadlines
            host_admin_http_accepted_fd_remains_caller_owned
            host_admin_http_closed_peer_does_not_raise_sigpipe)
            workerlet_register_test("${WORKERLET_ADMIN_HTTP_TEST_ID}" TIMEOUT 10 COMMAND
                test-host-admin-http "${WORKERLET_ADMIN_HTTP_TEST_ID}")
        endforeach()
        workerlet_add_cc_test(test-host-admin-service CXX_STD 20 SOURCES
            tests/test_host_admin_service.cc LIBS workerlet_host_core Boost::system Threads::Threads)
        if(WIN32)
            target_link_libraries(test-host-admin-service PRIVATE ws2_32 advapi32)
        endif()
        foreach(WORKERLET_ADMIN_SERVICE_TEST_ID host_admin_service_multiple_connections
            host_admin_service_idle_stop host_admin_service_slow_client_stop
            host_admin_service_preserves_replaced_path host_admin_service_stop_burst_is_nonblocking
            host_admin_service_double_start_rejected host_admin_service_stop_before_start_rejected
            host_admin_service_start_stop_race)
            workerlet_register_test("${WORKERLET_ADMIN_SERVICE_TEST_ID}" TIMEOUT 10 COMMAND
                test-host-admin-service "${WORKERLET_ADMIN_SERVICE_TEST_ID}")
        endforeach()
    endif()
    if(WORKERLET_BUILD_WORKER)
        find_package(Threads REQUIRED)
        workerlet_add_cc_test(test-managed-worker-gate CXX_STD 20 SOURCES
            tests/managed_worker_gate_helper.cc LIBS workerlet_worker_core)
        get_target_property(_workerlet_gate_worker_ipo workerlet_worker_core
            INTERPROCEDURAL_OPTIMIZATION)
        if(_workerlet_gate_worker_ipo)
            set_property(TARGET test-managed-worker-gate PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
        endif()
        workerlet_add_cc_test(test-host-managed-admin-backend CXX_STD 20 SOURCES
            tests/test_host_managed_admin_backend.cc LIBS workerlet_runtime workerlet_host_core
            workerlet_jansson OpenSSL::Crypto Threads::Threads)
        if(WIN32)
            target_link_libraries(test-host-managed-admin-backend PRIVATE ws2_32 advapi32)
        endif()
        foreach(WORKERLET_MANAGED_ADMIN_TEST_ID host_admin_async_deploy_progress
            host_admin_async_failure_and_capacity host_managed_admin_routes_real_coordinator
            host_admin_managed_status_dispatch_round_trip host_admin_async_rejects_submission_after_stop)
            workerlet_register_test("${WORKERLET_MANAGED_ADMIN_TEST_ID}" TIMEOUT 10 COMMAND
                test-host-managed-admin-backend "${WORKERLET_MANAGED_ADMIN_TEST_ID}")
        endforeach()
        if(Boost_FOUND AND TARGET workerlet)
            workerlet_add_cc_test(test-host-managed-executable CXX_STD 20 SOURCES
                tests/test_host_managed_executable.cc LIBS workerlet_jansson Threads::Threads DEPENDS
                workerlet workerlet-core test-managed-worker-gate)
            if(WIN32)
                target_link_libraries(test-host-managed-executable PRIVATE ws2_32 advapi32)
            endif()
            foreach(WORKERLET_MANAGED_EXECUTABLE_TEST_ID host_managed_executable_deploy_and_shutdown
                host_managed_executable_stops_during_deploy host_managed_executable_recovers_on_restart
                host_managed_executable_rejects_host_config_fifo
                host_managed_executable_rejects_host_config_symlink
                host_managed_executable_rejects_embedded_nul_path
                host_managed_executable_rejects_ambiguous_secret_template
                host_managed_executable_rejects_unsafe_admin_mode
                host_managed_executable_rejects_negative_workers_total
                host_managed_executable_rejects_oversized_workers_total
                host_managed_executable_rejects_negative_max_inflight
                host_managed_executable_rejects_zero_or_negative_pool_bounds
                host_managed_executable_active_state_directory
                host_managed_executable_active_state_oversized
                host_managed_executable_active_state_foreign_owner
                host_managed_executable_enforces_global_worker_capacity
                host_managed_executable_enforces_queue_maximums host_managed_executable_binding_deploy
                host_managed_executable_binding_v2_blue_green_drain
                host_managed_executable_binding_v2_silent_stream_drain
                host_managed_executable_enforces_streaming_maximums
                host_managed_executable_enforces_write_timeout_maximum
                host_managed_executable_redeploys_with_capacity_one
                host_managed_executable_recovery_consumes_capacity
                host_managed_executable_secret_canary_no_leak
                host_managed_executable_structured_logs_json host_managed_executable_metrics_endpoint
                host_managed_executable_crash_mid_deploy_keeps_old
                host_managed_executable_crash_staging_remnants
                host_managed_executable_crash_orphan_generation
                host_managed_executable_crash_quarantined_not_resurrected
                host_managed_executable_crash_replaced
                host_managed_executable_deploy_overlaps_quarantine
                host_managed_executable_crash_loop_quarantines
                host_managed_executable_quarantine_releases_capacity
                host_managed_executable_quarantine_cleared_by_deploy
                host_managed_executable_boot_recovery_bounded
                host_managed_executable_crash_loop_does_not_starve_other_app
                host_managed_executable_active_health_recycles_unhealthy
                host_managed_executable_active_health_healthy_stays
                host_managed_retired_stream_tenant_memory host_managed_http_e2e_multi_app
                host_managed_http_restart_recovers_route host_managed_http_rejects_multiple_listeners)
                workerlet_register_test("${WORKERLET_MANAGED_EXECUTABLE_TEST_ID}" TIMEOUT 40 COMMAND
                    test-host-managed-executable "${WORKERLET_MANAGED_EXECUTABLE_TEST_ID}"
                    $<TARGET_FILE:workerlet> $<TARGET_FILE:workerlet-core>)
            endforeach()
            set_tests_properties(host_managed_executable_active_state_foreign_owner PROPERTIES
                SKIP_RETURN_CODE 77 LABELS "host;managed;sandbox")
            if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
                workerlet_register_test(host_managed_tenant_hard_memory_cgroup TIMEOUT 90 LABELS
                    "host;managed;sandbox" SKIP_RETURN_CODE 77 COMMAND sh
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/sandbox/run-tenant-memory-cgroup.sh"
                    $<TARGET_FILE:test-host-managed-executable> $<TARGET_FILE:workerlet>
                    $<TARGET_FILE:workerlet-core>)
            endif()
            set_tests_properties(host_managed_executable_crash_replaced
                host_managed_executable_crash_loop_quarantines
                host_managed_executable_quarantine_cleared_by_deploy
                host_managed_executable_boot_recovery_bounded
                host_managed_executable_crash_loop_does_not_starve_other_app
                host_managed_executable_active_health_recycles_unhealthy
                host_managed_executable_active_health_healthy_stays PROPERTIES TIMEOUT 60)
            if(WORKERLET_ENABLE_TSAN)
                set_tests_properties(host_managed_executable_binding_v2_silent_stream_drain PROPERTIES
                    TIMEOUT 90)
            endif()
        endif()
        workerlet_add_cc_test(test-host-managed CXX_STD 20 SOURCES tests/test_host_managed.cc LIBS
            workerlet_runtime workerlet_host_core workerlet_jansson OpenSSL::Crypto DEPENDS
            workerlet-compile workerlet-core test-managed-worker-gate)
        if(WIN32)
            target_link_libraries(test-host-managed PRIVATE ws2_32 advapi32)
        endif()
        if(Boost_FOUND)
            target_link_libraries(test-host-managed PRIVATE Boost::system)
            if(WORKERLET_STRICT_WARNINGS AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
                target_compile_options(test-host-managed PRIVATE -Wno-maybe-uninitialized)
            endif()
        endif()
        foreach(WORKERLET_MANAGED_TEST_ID host_managed_deploy_integration
            host_managed_queue_config_deploy host_managed_sse_permit_config_deploy
            host_managed_write_timeout_config_deploy host_managed_fixed_pool_deploy_and_recover
            host_managed_generation_factory_replacement
            host_managed_admin_generation_replacement_exit_status
            host_managed_admin_fixed_generation_replacement_exit_status
            host_managed_request_cancel_exit_status host_managed_fixed_request_cancel_exit_status
            host_managed_health_recycle_quarantine_exit_status
            host_managed_quarantine_stale_generation
            host_managed_quarantine_same_generation_reactivation
            host_managed_quarantine_aborted_generation
            host_managed_quarantine_prepared_generation_commits host_managed_quarantine_retire_stale
            host_managed_quarantine_persist_failure host_managed_quarantine_pending_shutdown
            host_managed_quarantine_expired_notifications host_managed_quarantine_stale_handles
            host_managed_prepare_failure_capacity host_managed_misconfigured_activation_capacity
            host_managed_fixed_pool_warm_failure_is_atomic host_managed_admin_fixed_pool_handoff
            host_managed_admin_worker_lifecycle host_managed_admin_requires_activation_transaction
            host_managed_trusted_bytecode host_managed_compatibility_fallback
            host_managed_fallback_identity_retains_attestation host_managed_fallback_records_reason
            host_managed_bytecode_key_rotation_deploys host_managed_revoked_key_deploy_rejected
            host_managed_revoked_key_recovery_fail_closed host_managed_restart_identity_stable
            host_managed_secret_snapshot host_managed_secret_snapshot_limit_precedes_staging
            host_managed_secret_app_symlink_rejected host_managed_secret_value_not_persisted
            host_managed_secret_rotation_generates_new_pool
            host_managed_recovery_accepts_large_valid_env_metadata host_managed_deploy_fail_closed
            host_managed_deploy_persist_failure_aborts host_managed_retire_and_recovery
            host_managed_retire_is_idempotent host_managed_recovery_warms_worker
            host_managed_version_immutability host_managed_version_mapping_canonical_path
            host_managed_resource_config_affects_identity host_managed_applies_worker_memory_limit
            host_managed_rejects_request_limit_over_host host_managed_host_policy_affects_identity
            host_managed_fetch_policy_warms_worker host_managed_multiple_rules_stable
            host_managed_multiple_env_entries_stable host_managed_rejects_unknown_config
            host_managed_literal_env_without_secret_root host_managed_runtime_identity_fail_closed
            host_managed_state_root_symlink_rejected host_managed_staging_symlink_rejected
            host_managed_generations_symlink_rejected host_managed_complete_symlink_rejected
            host_managed_concurrent_operation_ids host_managed_recovery_uses_committed_generation
            host_managed_recovery_cleans_stale_temp host_managed_recovery_rejects_generation_tamper
            host_managed_recovery_rejects_snapshot_fifo_promptly
            host_managed_recovery_rejects_optional_snapshot_fifo
            host_managed_recovery_rejects_oversized_snapshot
            host_managed_recovery_revalidates_host_policy
            host_managed_recovery_never_reuses_stale_secret
            host_managed_recovery_rejects_trusted_bundle_swap
            host_managed_recovery_rejects_trusted_attestation_drift
            host_managed_recovery_rejects_source_name_tamper
            host_managed_recovery_rejects_source_name_separator_tamper
            host_managed_recovery_rejects_source_name_segment_tamper
            host_managed_idempotent_rejects_corrupt_generation
            host_managed_shared_generation_cleans_staging host_managed_shared_generation_redeploys
            host_managed_shared_generation_recovers host_managed_storage_namespace_reaches_worker
            host_managed_stdio_stream_reaches_worker
            host_managed_rejects_storage_namespace_over_host
            host_managed_rejects_stdio_stream_over_host host_managed_resource_fields_affect_identity
            host_managed_resource_limits_reach_worker
            host_managed_process_address_space_reaches_release_runtime
            host_managed_process_address_space_skipped_under_tsan
            host_managed_failed_deploy_cleans_staging host_managed_staging_mode_rejected
            host_managed_generations_mode_rejected host_managed_rejects_corrupt_version_mapping
            host_managed_failed_operation_status)
            workerlet_register_test("${WORKERLET_MANAGED_TEST_ID}" TIMEOUT 120 COMMAND
                test-host-managed "${WORKERLET_MANAGED_TEST_ID}" $<TARGET_FILE:workerlet-core>
                $<TARGET_FILE:workerlet-compile>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/ipc-sync-response.js")
        endforeach()
        if(WORKERLET_ENABLE_ASAN OR WORKERLET_ENABLE_TSAN)
            set_tests_properties(host_managed_recovery_rejects_oversized_snapshot PROPERTIES
                SKIP_RETURN_CODE 77)
        endif()
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            workerlet_add_cc_test(test-host-managed-activation-fd CXX_STD 20 SOURCES
                tests/test_host_managed_activation_fd.cc LIBS workerlet_runtime workerlet_host_core
                workerlet_jansson OpenSSL::Crypto LINK_OPTS "-Wl,--wrap=close" DEPENDS workerlet-core)
            if(Boost_FOUND)
                target_link_libraries(test-host-managed-activation-fd PRIVATE Boost::system)
                if(WORKERLET_STRICT_WARNINGS AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
                    target_compile_options(test-host-managed-activation-fd PRIVATE -Wno-maybe-uninitialized)
                endif()
            endif()
            foreach(WORKERLET_ACTIVATION_FD_TEST_ID host_managed_activation_fd_fresh
                host_managed_activation_fd_replay host_managed_activation_fd_persist_failure
                host_managed_activation_fd_replay_persist_failure)
                workerlet_register_test("${WORKERLET_ACTIVATION_FD_TEST_ID}" TIMEOUT 30 COMMAND
                    test-host-managed-activation-fd "${WORKERLET_ACTIVATION_FD_TEST_ID}"
                    $<TARGET_FILE:workerlet-core>)
            endforeach()
        endif()
    endif()
    workerlet_add_cc_test(test-host-structured-log CXX_STD 20 SOURCES tests/test_host_structured_log.cc
        LIBS workerlet_host_core)
    foreach(WORKERLET_STRUCTURED_LOG_TEST_ID structured_log_emits_single_line_json
        structured_log_app_lane_drops_and_counts structured_log_control_lane_never_drops
        structured_log_control_precedes_app_backlog structured_log_app_lane_is_fifo
        structured_log_flush_idle_writer structured_log_flush_after_final_event
        structured_log_concurrent_flush_joins_writer)
        workerlet_register_test("${WORKERLET_STRUCTURED_LOG_TEST_ID}" TIMEOUT 30 COMMAND
            test-host-structured-log "${WORKERLET_STRUCTURED_LOG_TEST_ID}")
    endforeach()
    workerlet_add_cc_test(test-host-policy-compiler CXX_STD 20 SOURCES
        tests/test_host_policy_compiler.cc LIBS workerlet_host_core)
    workerlet_register_test(host_policy_compiler COMMAND test-host-policy-compiler)
    workerlet_add_cc_test(test-host-secret-snapshot CXX_STD 20 SOURCES
        tests/test_host_secret_snapshot.cc LIBS workerlet_host_core OpenSSL::Crypto)
    workerlet_register_test(host_secret_snapshot COMMAND test-host-secret-snapshot)
    workerlet_add_cc_test(test-host-active-state CXX_STD 20 SOURCES tests/test_host_active_state.cc LIBS
        workerlet_host_core)
    workerlet_register_test(host_active_state COMMAND test-host-active-state)
    workerlet_add_cc_test(test-host-worker-capacity-ledger CXX_STD 20 SOURCES
        tests/test_worker_capacity_ledger.cc LIBS workerlet_host_core)
    foreach(WORKERLET_LEDGER_TEST_ID ledger_fresh_budget ledger_replace_surge_gate
        ledger_retire_drain_release ledger_no_surge_refuses ledger_retired_headroom
        ledger_overflow_limits ledger_fresh_after_elastic ledger_replace_after_elastic
        ledger_elastic_during_replace ledger_concurrent_shrink_surge ledger_mixed_resize_abort_and_drain
        ledger_elastic_two_tier ledger_reaping_budget)
        workerlet_register_test("host_worker_capacity_ledger_${WORKERLET_LEDGER_TEST_ID}" TIMEOUT 10
            COMMAND test-host-worker-capacity-ledger "${WORKERLET_LEDGER_TEST_ID}")
    endforeach()
    workerlet_add_cc_test(test-host-worker-capacity-lease CXX_STD 20 SOURCES
        tests/test_worker_capacity_lease.cc LIBS workerlet_host_core)
    foreach(WORKERLET_LEASE_CASE IN ITEMS lifecycle reaped-before-activation aborted-warm commit-reap-race)
        string(REPLACE "-" "_" WORKERLET_LEASE_ID "${WORKERLET_LEASE_CASE}")
        workerlet_register_test("host_worker_capacity_lease_${WORKERLET_LEASE_ID}" TIMEOUT 20 COMMAND
            test-host-worker-capacity-lease "${WORKERLET_LEASE_CASE}")
    endforeach()
    workerlet_add_cc_test(test-host-managed-registry CXX_STD 20 SOURCES tests/test_managed_registry.cc
        LIBS workerlet_host_core)
    foreach(WORKERLET_REGISTRY_TEST_ID registry_bounded registry_status_roundtrip
        slots_bounded_reclaimed slots_serialize_same_app slots_pinned_survive)
        workerlet_register_test("host_managed_registry_${WORKERLET_REGISTRY_TEST_ID}" TIMEOUT 30 COMMAND
            test-host-managed-registry "${WORKERLET_REGISTRY_TEST_ID}")
    endforeach()
    if(Boost_FOUND)
        find_package(Threads REQUIRED)
        workerlet_add_cc_test(test-host-managed-fs CXX_STD 20 SOURCES tests/test_host_managed_fs.cc LIBS
            workerlet_host_core Boost::system Threads::Threads)
        workerlet_register_test(host_managed_fs TIMEOUT 30 LABELS "host;managed;filesystem" COMMAND
            test-host-managed-fs)
    endif()
    workerlet_add_cc_test(soak-memory-waves CXX_STD 20 SOURCES tests/soak/soak_memory_waves.cc LIBS
        workerlet_runtime)
    if(TARGET workerlet-core)
        workerlet_register_test(soak_memory_waves_smoke TIMEOUT 120 COMMAND soak-memory-waves
            $<TARGET_FILE:workerlet-core> "${CMAKE_CURRENT_SOURCE_DIR}/tests/soak/fixtures/soak-app.js"
            4 50)
        workerlet_add_cc_test(test-memory-metrics-reclaim CXX_STD 20 SOURCES
            tests/test_memory_metrics_reclaim.cc LIBS workerlet_runtime INCLUDES tests DEPENDS
            workerlet-core)
        foreach(mode reclaimed retained)
            workerlet_register_test(worker_memory_metrics_${mode} TIMEOUT 120 LABELS
                "worker;memory;lifecycle" COMMAND test-memory-metrics-reclaim
                $<TARGET_FILE:workerlet-core>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/soak/fixtures/soak-app.js" "${mode}")
        endforeach()
    endif()
    workerlet_add_cc_test(test-host-request-normalization CXX_STD 20 SOURCES
        tests/test_host_request_normalization.cc LIBS workerlet_host_core)
    workerlet_register_test(host_request_normalization COMMAND test-host-request-normalization)
    workerlet_add_cc_test(test-host-worker-recovery CXX_STD 20 SOURCES
        tests/test_host_worker_recovery.cc LIBS workerlet_host_core)
    workerlet_register_test(host_worker_recovery COMMAND test-host-worker-recovery)
    if(TARGET workerlet AND TARGET workerlet-core)
        workerlet_add_cc_test(test-host-single-worker-lifecycle NO_MAYBE_UNINIT CXX_STD 20 SOURCES
            tests/test_host_single_worker_lifecycle.cc LIBS workerlet_runtime workerlet_host_core
            Boost::system workerlet_jansson OpenSSL::Crypto)
        workerlet_register_test(host_single_worker_controllable_lifecycle TIMEOUT 30 LABELS
            "host;integration;m2" COMMAND test-host-single-worker-lifecycle
            $<TARGET_FILE:workerlet-core>)
        workerlet_add_cc_test(test-host-local-workerlet-policy NO_MAYBE_UNINIT CXX_STD 20 SOURCES
            tests/test_host_local_workerlet_policy.cc LIBS workerlet_runtime workerlet_host_core
            Boost::system workerlet_jansson OpenSSL::Crypto)
        workerlet_register_test(host_local_workerlet_policy TIMEOUT 30 LABELS "host;integration;m2"
            COMMAND test-host-local-workerlet-policy $<TARGET_FILE:workerlet-core>)
        workerlet_add_binding_test(test-worker-binding-ready tests/test_worker_binding_ready.cc)
        target_link_libraries(test-worker-binding-ready PRIVATE workerlet_runtime)
        workerlet_register_test(worker_binding_ready_zero TIMEOUT 40 LABELS
            "host;worker;binding;integration" COMMAND test-worker-binding-ready
            $<TARGET_FILE:workerlet-core> zero)
        if(WIN32 OR ( NOT WORKERLET_ENABLE_ASAN AND NOT WORKERLET_ENABLE_TSAN ))
            workerlet_register_test(worker_binding_ready_finite TIMEOUT 40 LABELS
                "host;worker;binding;integration" COMMAND test-worker-binding-ready
                $<TARGET_FILE:workerlet-core> finite)
        endif()
        workerlet_add_cc_test(test-host-static-pool-server NO_MAYBE_UNINIT CXX_STD 20 SOURCES
            tests/test_host_static_pool_server.cc LIBS workerlet_runtime workerlet_host_core
            Boost::system workerlet_jansson OpenSSL::Crypto)
        workerlet_register_test(host_static_pool_server_shared_port_lifecycle TIMEOUT 30 LABELS
            "host;integration;m2" COMMAND test-host-static-pool-server lifecycle
            $<TARGET_FILE:workerlet-core>)
        foreach(WORKERLET_WS_POOL_WORKERS IN ITEMS 1 4)
            workerlet_register_test(host_static_pool_websocket_io_${WORKERLET_WS_POOL_WORKERS} TIMEOUT
                45 LABELS "host;integration;websocket;platform" COMMAND test-host-static-pool-server
                websocket-io-${WORKERLET_WS_POOL_WORKERS} $<TARGET_FILE:workerlet-core>)
        endforeach()
        workerlet_register_test(host_static_pool_server_binding_local_policy TIMEOUT 30 LABELS
            "host;integration;binding" COMMAND test-host-static-pool-server binding-local-policy
            $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_static_pool_server_drain_inflight_completes COMMAND
            test-host-static-pool-server drain-inflight-completes $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_static_pool_server_drain_deadline_forces COMMAND
            test-host-static-pool-server drain-deadline-forces $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_static_pool_server_drain_idle_exits COMMAND
            test-host-static-pool-server drain-idle-exits $<TARGET_FILE:workerlet-core>)
        set_tests_properties(host_static_pool_server_drain_inflight_completes
            host_static_pool_server_drain_deadline_forces host_static_pool_server_drain_idle_exits
            PROPERTIES LABELS "host;integration;m2" TIMEOUT 30)
        workerlet_register_test(host_static_pool_server_atomic_start_failure COMMAND
            test-host-static-pool-server atomic-failure $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_static_pool_server_rejects_oversized_pool COMMAND
            test-host-static-pool-server oversized-pool $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_static_pool_server_stop_before_start COMMAND
            test-host-static-pool-server stop-before-start $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_static_pool_server_start_stop_race COMMAND
            test-host-static-pool-server start-stop-race $<TARGET_FILE:workerlet-core>)
        set_tests_properties(host_static_pool_server_atomic_start_failure
            host_static_pool_server_rejects_oversized_pool host_static_pool_server_stop_before_start
            host_static_pool_server_start_stop_race PROPERTIES LABELS "host;integration;m2" TIMEOUT 30)
        workerlet_add_cc_test(test-host-admission NO_MAYBE_UNINIT CXX_STD 20 SOURCES
            tests/test_host_admission.cc LIBS workerlet_runtime workerlet_host_core Boost::system
            workerlet_jansson OpenSSL::Crypto)
        workerlet_register_test(host_admission_inflight_full_rejects COMMAND test-host-admission
            inflight-full-rejects $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_admission_queue_full_rejects COMMAND test-host-admission
            queue-full-rejects $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_admission_queue_timeout_returns_504 COMMAND test-host-admission
            queue-timeout-504 $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_admission_keepalive_streamed TIMEOUT 30 LABELS
            "host;integration;m2" COMMAND test-host-admission keepalive-streamed
            $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_admission_keepalive_streamed_drain COMMAND test-host-admission
            keepalive-streamed-drain $<TARGET_FILE:workerlet-core>)
        set_tests_properties(host_admission_keepalive_streamed host_admission_keepalive_streamed_drain
            PROPERTIES TIMEOUT 20)
        foreach(mode IN ITEMS idle-drain keepalive-streamed-drain-deadline
            keepalive-streamed-drain-no-signals)
            string(REPLACE "-" "_" case_suffix "${mode}")
            workerlet_register_test(host_admission_${case_suffix} TIMEOUT 8 COMMAND test-host-admission
                ${mode} $<TARGET_FILE:workerlet-core>)
        endforeach()
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            workerlet_register_test(host_admission_worker_death_returns_503 TIMEOUT 30 LABELS
                "host;integration;m2" COMMAND test-host-admission worker-death-503
                $<TARGET_FILE:workerlet-core>)
        endif()
        workerlet_register_test(host_admission_pool_forwards_options TIMEOUT 30 LABELS
            "host;integration;m2" COMMAND test-host-admission pool-forwards-admission
            $<TARGET_FILE:workerlet-core>)
        set_tests_properties(host_admission_inflight_full_rejects host_admission_queue_full_rejects
            host_admission_queue_timeout_returns_504 PROPERTIES LABELS "host;integration;m2" TIMEOUT 30)
        workerlet_add_cc_test(test-host-sse-permit NO_MAYBE_UNINIT CXX_STD 20 SOURCES
            tests/test_host_sse_permit.cc LIBS workerlet_runtime workerlet_host_core Boost::system
            workerlet_jansson OpenSSL::Crypto)
        workerlet_register_test(host_sse_permit_full_rejects_503 COMMAND test-host-sse-permit
            permit-full-rejects-503 $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_sse_permit_released_on_completion COMMAND test-host-sse-permit
            permit-released-on-completion $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_sse_idle_timeout_cancels_and_releases COMMAND test-host-sse-permit
            idle-timeout-cancels-and-releases $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_sse_plain_chunked_no_permit COMMAND test-host-sse-permit
            plain-chunked-does-not-hold-permit $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_sse_max_inflight_one_boundary COMMAND test-host-sse-permit
            max-inflight-one-boundary $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_sse_uppercase_content_type_holds_permit COMMAND
            test-host-sse-permit uppercase-content-type-holds-permit $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_sse_parameterized_content_type_holds_permit COMMAND
            test-host-sse-permit parameterized-content-type-holds-permit $<TARGET_FILE:workerlet-core>)
        set_tests_properties(host_sse_permit_full_rejects_503 host_sse_permit_released_on_completion
            host_sse_idle_timeout_cancels_and_releases host_sse_plain_chunked_no_permit
            host_sse_max_inflight_one_boundary host_sse_uppercase_content_type_holds_permit
            host_sse_parameterized_content_type_holds_permit PROPERTIES LABELS "host;integration;m2"
            TIMEOUT 30)
        workerlet_add_cc_test(test-host-write-timeout NO_MAYBE_UNINIT CXX_STD 20 SOURCES
            tests/test_host_write_timeout.cc LIBS workerlet_runtime workerlet_host_core Boost::system
            workerlet_jansson OpenSSL::Crypto)
        workerlet_register_test(host_write_timeout_cancels COMMAND test-host-write-timeout
            write-timeout-cancels $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_worker_deadline_independent COMMAND test-host-write-timeout
            worker-deadline-independent $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_worker_deadline_cooperative COMMAND test-host-write-timeout
            worker-deadline-cooperative $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_fast_response_untouched COMMAND test-host-write-timeout
            fast-response-untouched $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_write_timeout_disabled COMMAND test-host-write-timeout
            write-timeout-disabled $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_pool_write_timeout_cancels COMMAND test-host-write-timeout
            pool-write-timeout-cancels $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_pool_drain_write_deadline COMMAND test-host-write-timeout
            pool-drain-write-deadline $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_pool_stop_pending_write COMMAND test-host-write-timeout
            pool-stop-pending-write $<TARGET_FILE:workerlet-core>)
        set_tests_properties(host_write_timeout_cancels host_worker_deadline_independent
            host_worker_deadline_cooperative host_fast_response_untouched host_write_timeout_disabled
            host_pool_write_timeout_cancels host_pool_drain_write_deadline host_pool_stop_pending_write
            PROPERTIES LABELS "host;integration;m2" TIMEOUT 30)
        workerlet_add_cc_test(test-host-static-pool-integration NO_MAYBE_UNINIT CXX_STD 20 SOURCES
            tests/test_host_static_pool_integration.cc LIBS workerlet_runtime workerlet_host_core
            Boost::system workerlet_jansson OpenSSL::Crypto)
        if(NOT WIN32)
            workerlet_register_test(host_static_pool_activation_barrier COMMAND
                test-host-static-pool-integration activation-barrier $<TARGET_FILE:workerlet-core>)
            workerlet_register_test(host_static_pool_worker_exit_isolation COMMAND
                test-host-static-pool-integration worker-exit $<TARGET_FILE:workerlet-core>)
        endif()
        if(NOT WIN32)
            set_tests_properties(host_static_pool_activation_barrier
                host_static_pool_worker_exit_isolation PROPERTIES LABELS "host;integration;m2" TIMEOUT
                30)
            set_tests_properties(host_static_pool_worker_exit_isolation PROPERTIES SKIP_RETURN_CODE 77)
        endif()
        set(WORKERLET_WS_SECONDARY_MODES static-pool)
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            list(APPEND WORKERLET_WS_SECONDARY_MODES managed)
        endif()
        set(WORKERLET_WS_BACKEND_MODES single-worker ${WORKERLET_WS_SECONDARY_MODES})
        set(WORKERLET_CORE_MANAGED_SECONDARY_MODES static-pool managed)
        set(WORKERLET_CORE_MANAGED_MODES single-worker ${WORKERLET_CORE_MANAGED_SECONDARY_MODES})
        workerlet_add_cc_test(test-protocol-options SOURCES tests/test_protocol_options.cc LIBS
            workerlet_runtime)
        workerlet_register_test(protocol_options_size_negotiation TIMEOUT 30 LABELS "abi;protocol"
            COMMAND test-protocol-options $<TARGET_FILE:workerlet-core>)
        workerlet_add_cc_test(test-module-worker-wire-abi CXX_STD 20 SOURCES
            tests/test_module_worker_wire_abi.cc LIBS workerlet_runtime)
        workerlet_register_test(module_worker_wire_abi TIMEOUT 30 LABELS "abi;protocol;module-worker"
            COMMAND test-module-worker-wire-abi $<TARGET_FILE:workerlet-core>)
        workerlet_add_cc_test(test-module-worker-tail-lifecycle CXX_STD 20 SOURCES
            tests/test_module_worker_tail_lifecycle.cc LIBS workerlet_runtime)
        workerlet_register_test(module_worker_tail_lifecycle TIMEOUT 60 LABELS
            "worker;protocol;module-worker;lifecycle;regression" COMMAND
            test-module-worker-tail-lifecycle $<TARGET_FILE:workerlet-core>)
        workerlet_add_cc_test(test-spawn-failure-recovery SOURCES tests/test_spawn_failure_recovery.cc
            LIBS workerlet_runtime)
        if(APPLE)
            target_link_libraries(test-spawn-failure-recovery PRIVATE proc)
        endif()
        workerlet_register_test(spawn_failure_recovery TIMEOUT 60 LABELS "worker;abi" COMMAND
            test-spawn-failure-recovery $<TARGET_FILE:workerlet-core>)
        if(NOT CMAKE_SYSTEM_NAME MATCHES "^(Linux|Windows|Darwin)$")
            set_tests_properties(spawn_failure_recovery PROPERTIES SKIP_RETURN_CODE 77)
        endif()
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            workerlet_add_cc_test(test-worker-forced-reap SOURCES tests/test_worker_forced_reap.cc LIBS
                workerlet_runtime LINK_OPTS "-Wl,--wrap=waitpid" "-Wl,--wrap=kill")
            workerlet_register_test(worker_forced_reap TIMEOUT 15 LABELS "worker;abi;lifecycle" COMMAND
                test-worker-forced-reap $<TARGET_FILE:workerlet-core>)
        endif()
        workerlet_add_cc_test(test-worker-v4-negotiation SOURCES tests/test_worker_v4_negotiation.cc
            LIBS workerlet_runtime)
        workerlet_register_test(worker_v4_negotiation TIMEOUT 30 LABELS "worker;protocol" COMMAND
            test-worker-v4-negotiation $<TARGET_FILE:workerlet-core>)
        workerlet_add_cc_test(test-worker-websocket SOURCES tests/test_worker_websocket.cc LIBS
            workerlet_runtime DEPENDS workerlet-core)
        workerlet_register_test(worker_websocket TIMEOUT 30 LABELS "worker;protocol;websocket" COMMAND
            test-worker-websocket $<TARGET_FILE:workerlet-core>)
        workerlet_add_cc_test(test-worker-channel-discard SOURCES tests/test_worker_channel_discard.cc
            LIBS workerlet_runtime DEPENDS workerlet-core)
        workerlet_register_test(worker_channel_cancel_inflight_data TIMEOUT 30 LABELS
            "worker;protocol;fetch;backpressure" COMMAND test-worker-channel-discard
            $<TARGET_FILE:workerlet-core>)
        workerlet_add_cc_test(test-fetch-response-limits SOURCES tests/test_fetch_response_limits.cc
            LIBS workerlet_runtime DEPENDS workerlet-core)
        workerlet_register_test(fetch_response_limits_native_abi TIMEOUT 60 LABELS
            "worker;protocol;fetch;backpressure" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_fetch_response_limits.mjs"
            $<TARGET_FILE:test-fetch-response-limits> $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(fetch_response_limit_contract_controls TIMEOUT 30 LABELS
            "worker;fetch;compatibility" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_fetch_response_limit_contract.mjs")
        workerlet_register_test(fetch_response_limits_encoded_upgrade_abi TIMEOUT 60 LABELS
            "worker;protocol;fetch;backpressure" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_fetch_response_limits.mjs"
            $<TARGET_FILE:test-fetch-response-limits> $<TARGET_FILE:workerlet-core> --encoded-headers)
        if(TARGET workerlet)
            foreach(WORKERLET_DEFAULT_READER_TRANSPORT ordinary upgrade)
                workerlet_register_test(native_fetch_default_reader_gates_${WORKERLET_DEFAULT_READER_TRANSPORT}
                    TIMEOUT 120 LABELS "worker;fetch;compatibility;backpressure;lifecycle" COMMAND
                    "${WORKERLET_HOST_TEST_NODE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_default_reader_gates.mjs"
                    --host $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --transport
                    ${WORKERLET_DEFAULT_READER_TRANSPORT})
            endforeach()
        endif()
        workerlet_register_test(native_fetch_default_reader_gates_contract_controls TIMEOUT 30 LABELS
            "worker;fetch;compatibility;backpressure;lifecycle" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            --test --test-reporter=tap
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_default_reader_gates_contract.mjs")
        workerlet_add_cc_test(test-native-fetch-response-limits SOURCES
            tests/test_native_fetch_response_limits.cc LIBS workerlet_runtime DEPENDS workerlet-core)
        workerlet_register_test(native_fetch_request_targets TIMEOUT 120 LABELS
            "worker;fetch;compatibility;uri" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_request_targets.mjs" --helper
            $<TARGET_FILE:test-native-fetch-response-limits> --worker $<TARGET_FILE:workerlet-core>)
        foreach(WORKERLET_NATIVE_ARGUMENT_KIND raw gzip)
            foreach(WORKERLET_NATIVE_ARGUMENT_ROUTE getReader direct prototype subclass reflect)
                workerlet_register_test(native_fetch_arguments_${WORKERLET_NATIVE_ARGUMENT_KIND}_${WORKERLET_NATIVE_ARGUMENT_ROUTE}
                    TIMEOUT 120 LABELS "worker;fetch;compatibility;lifecycle" COMMAND
                    "${WORKERLET_HOST_TEST_NODE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_arguments.mjs" --helper
                    $<TARGET_FILE:test-native-fetch-response-limits> --worker
                    $<TARGET_FILE:workerlet-core> --kind ${WORKERLET_NATIVE_ARGUMENT_KIND} --route
                    ${WORKERLET_NATIVE_ARGUMENT_ROUTE})
            endforeach()
        endforeach()
        workerlet_register_test(native_fetch_arguments_contract_controls TIMEOUT 120 LABELS
            "worker;fetch;compatibility;lifecycle" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_arguments_contract.mjs")
        workerlet_add_cc_test(test-native-reader-context SOURCES tests/test_native_reader_context.cc
            LIBS workerlet_runtime INCLUDES tests DEPENDS workerlet-core)
        foreach(WORKERLET_NATIVE_READER_CONTEXT_SHARD released retained)
            workerlet_register_test(native_reader_context_${WORKERLET_NATIVE_READER_CONTEXT_SHARD}
                TIMEOUT 60 LABELS "worker;fetch;compatibility;lifecycle;context" COMMAND
                "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_reader_context.mjs" --helper
                $<TARGET_FILE:test-native-reader-context> --worker $<TARGET_FILE:workerlet-core> --shard
                ${WORKERLET_NATIVE_READER_CONTEXT_SHARD})
        endforeach()
        workerlet_register_test(native_reader_context_contract_controls TIMEOUT 30 LABELS
            "worker;fetch;compatibility;lifecycle;context" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_reader_context_contract.mjs")
        foreach(WORKERLET_READER_MATRIX_BODY raw gzip)
            foreach(WORKERLET_READER_MATRIX_OWNER none pending)
                foreach(WORKERLET_READER_MATRIX_ROUTE getReader direct prototype subclass reflect)
                    set(WORKERLET_READER_MATRIX_NAME
                        native_reader_context_matrix_${WORKERLET_READER_MATRIX_BODY}_${WORKERLET_READER_MATRIX_OWNER}_${WORKERLET_READER_MATRIX_ROUTE})
                    workerlet_register_test(${WORKERLET_READER_MATRIX_NAME} TIMEOUT 60 LABELS
                        "worker;fetch;compatibility;lifecycle;context" COMMAND
                        "${WORKERLET_HOST_TEST_NODE}"
                        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_reader_context_matrix.mjs"
                        --helper $<TARGET_FILE:test-native-reader-context> --worker
                        $<TARGET_FILE:workerlet-core> --body-kind ${WORKERLET_READER_MATRIX_BODY}
                        --owner-mode ${WORKERLET_READER_MATRIX_OWNER} --route
                        ${WORKERLET_READER_MATRIX_ROUTE})
                endforeach()
            endforeach()
        endforeach()
        workerlet_register_test(native_reader_context_matrix_contract_controls TIMEOUT 30 LABELS
            "worker;fetch;compatibility;lifecycle;context" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            --test-reporter=tap
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_reader_context_matrix_contract.mjs")
        foreach(WORKERLET_NATIVE_BRANCH_GRAPH_GROUP held_raw held_gzip checkpoints cancel controls_raw
            controls_gzip priority_raw priority_gzip)
            workerlet_register_test(native_fetch_branch_graph_${WORKERLET_NATIVE_BRANCH_GRAPH_GROUP}
                TIMEOUT 60 LABELS "worker;fetch;compatibility;lifecycle;ownership" COMMAND
                "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_branch_graph.mjs" --helper
                $<TARGET_FILE:test-native-reader-context> --worker $<TARGET_FILE:workerlet-core> --group
                ${WORKERLET_NATIVE_BRANCH_GRAPH_GROUP})
        endforeach()
        workerlet_register_test(native_branch_graph_contract_controls TIMEOUT 30 LABELS
            "worker;fetch;compatibility;lifecycle;ownership" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            --test --test-reporter=tap
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_branch_graph_contract.mjs")
        workerlet_add_cc_test(test-native-retired-ownership SOURCES
            tests/test_native_retired_ownership.cc LIBS workerlet_runtime INCLUDES tests DEPENDS
            workerlet-core)
        foreach(WORKERLET_RETIRED_OWNERSHIP_GROUP promise_direct promise_await promise_await-then
            promise_await-prelude promise_await-nested promise_new-promise-adopt promise_resolve-adopt
            promise_all-one promise_all-resolved promise_race-one promise_any-one promise_all-settled
            promise_finally promise_catch promise_then-adopt promise_async-return branches iterator_next
            iterator_prevent iterator_loop iterator_prelude controls)
            workerlet_register_test(native_retired_ownership_${WORKERLET_RETIRED_OWNERSHIP_GROUP}
                TIMEOUT 60 LABELS "worker;fetch;compatibility;lifecycle;ownership" COMMAND
                "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_retired_ownership.mjs" --helper
                $<TARGET_FILE:test-native-retired-ownership> --worker $<TARGET_FILE:workerlet-core>
                --group ${WORKERLET_RETIRED_OWNERSHIP_GROUP})
        endforeach()
        workerlet_register_test(native_retired_ownership_contract_controls TIMEOUT 30 LABELS
            "worker;fetch;compatibility;lifecycle;ownership" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            --test --test-reporter=tap
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_retired_ownership_contract.mjs")
        foreach(WORKERLET_RUNTIME_EVENT_KIND api mutations)
            workerlet_register_test(native_runtime_event_${WORKERLET_RUNTIME_EVENT_KIND} COMMAND
                "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_runtime_events.mjs" --helper
                $<TARGET_FILE:test-native-fetch-response-limits> --worker $<TARGET_FILE:workerlet-core>
                --kind ${WORKERLET_RUNTIME_EVENT_KIND})
        endforeach()
        set_tests_properties(native_runtime_event_api PROPERTIES TIMEOUT 30 LABELS
            "worker;events;compatibility;lifecycle")
        set_tests_properties(native_runtime_event_mutations PROPERTIES TIMEOUT 60 LABELS
            "worker;events;compatibility;lifecycle")
        workerlet_register_test(native_runtime_event_primary_contract_controls TIMEOUT 30 LABELS
            "worker;events;compatibility;lifecycle" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_runtime_events_contract.mjs")
        workerlet_add_cc_test(test-native-fetch-response-limits-10s SOURCES
            tests/test_native_fetch_response_limits.cc LIBS workerlet_runtime DEFS
            WORKERLET_TEST_FETCH_EVENT_SECONDS=10 DEPENDS workerlet-core)
        foreach(WORKERLET_ENCODED_KIND IN ITEMS finished held owner)
            set(WORKERLET_ENCODED_HELPER test-native-fetch-response-limits)
            set(WORKERLET_ENCODED_TIMEOUT 420)
            if(WORKERLET_ENCODED_KIND STREQUAL "held")
                set(WORKERLET_ENCODED_TIMEOUT 180)
            elseif(WORKERLET_ENCODED_KIND STREQUAL "owner")
                set(WORKERLET_ENCODED_HELPER test-native-fetch-response-limits-10s)
                set(WORKERLET_ENCODED_TIMEOUT 90)
            endif()
            workerlet_register_test(native_fetch_encoded_${WORKERLET_ENCODED_KIND} TIMEOUT
                ${WORKERLET_ENCODED_TIMEOUT} LABELS "worker;fetch;compression;compatibility;lifecycle"
                COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_encoded_branches.mjs" --helper
                $<TARGET_FILE:${WORKERLET_ENCODED_HELPER}> --worker $<TARGET_FILE:workerlet-core> --kind
                "${WORKERLET_ENCODED_KIND}")
        endforeach()
        workerlet_register_test(native_fetch_encoded_contract_controls TIMEOUT 30 LABELS
            "worker;fetch;compression;compatibility;lifecycle" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            --test "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_encoded_contract.mjs")
        workerlet_register_test(native_fetch_response_credit TIMEOUT 30 LABELS
            "worker;protocol;fetch;backpressure" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_response_credit.mjs" --helper
            $<TARGET_FILE:test-native-fetch-response-limits> --worker $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(native_fetch_response_credit_contract_controls TIMEOUT 30 LABELS
            "worker;protocol;fetch;backpressure" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            --test-reporter=tap
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_response_credit_contract.mjs")
        foreach(WORKERLET_NATIVE_LIMIT_SHARD IN ITEMS boundaries geometry)
            workerlet_register_test(native_fetch_limits_${WORKERLET_NATIVE_LIMIT_SHARD} TIMEOUT 60
                LABELS "worker;protocol;fetch;backpressure;compatibility" COMMAND
                "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_response_limits.mjs" --helper
                $<TARGET_FILE:test-native-fetch-response-limits> --worker $<TARGET_FILE:workerlet-core>
                --shard ${WORKERLET_NATIVE_LIMIT_SHARD})
        endforeach()
        workerlet_register_test(native_fetch_limit_contract_controls TIMEOUT 30 LABELS
            "worker;fetch;compatibility" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            --test-reporter=tap "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_limit_contract.mjs")
        workerlet_register_test(native_fetch_gzip_members TIMEOUT 60 LABELS
            "worker;fetch;compression;compatibility" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_gzip_members.mjs" --helper
            $<TARGET_FILE:test-native-fetch-response-limits> --worker $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(native_fetch_gzip_member_contract_controls TIMEOUT 30 LABELS
            "worker;fetch;compression;compatibility" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_gzip_member_contract.mjs")
        set(WORKERLET_LARGE_GZIP_HELPER test-native-fetch-response-limits)
        if(WORKERLET_ENABLE_TSAN)
            set(WORKERLET_LARGE_GZIP_HELPER test-native-fetch-response-limits-10s)
        endif()
        workerlet_register_test(native_fetch_large_gzip TIMEOUT 60 LABELS
            "worker;fetch;compression;compatibility" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_large_gzip.mjs" --helper
            $<TARGET_FILE:${WORKERLET_LARGE_GZIP_HELPER}> --worker $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(native_fetch_large_gzip_contract_controls TIMEOUT 30 LABELS
            "worker;fetch;compression;compatibility" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_large_gzip_contract.mjs")
        workerlet_register_test(native_fetch_abort_prefix TIMEOUT 60 LABELS
            "worker;fetch;compression;compatibility;lifecycle" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_abort_prefix.mjs" --helper
            $<TARGET_FILE:test-native-fetch-response-limits> --worker $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(native_fetch_abort_prefix_contract_controls TIMEOUT 30 LABELS
            "worker;fetch;compression;compatibility;lifecycle" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            --test "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_abort_prefix_contract.mjs")
        foreach(WORKERLET_NATIVE_PENDING_SHARD IN ITEMS raw_overlap raw_cancel raw_abort gzip_overlap
            gzip_cancel gzip_abort)
            workerlet_register_test(native_fetch_pending_${WORKERLET_NATIVE_PENDING_SHARD} TIMEOUT 60
                LABELS "worker;fetch;lifecycle;compatibility" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_pending.mjs" --helper
                $<TARGET_FILE:test-native-fetch-response-limits> --worker $<TARGET_FILE:workerlet-core>
                --shard ${WORKERLET_NATIVE_PENDING_SHARD})
        endforeach()
        workerlet_register_test(native_fetch_pending_contract_controls TIMEOUT 30 LABELS
            "worker;fetch;compatibility" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            --test-reporter=tap
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_pending_contract.mjs")
        workerlet_add_cc_test(test-native-fetch-deadline SOURCES tests/test_native_fetch_deadline.cc
            LIBS workerlet_runtime DEPENDS workerlet-core)
        foreach(WORKERLET_NATIVE_DEADLINE_SHARD IN ITEMS raw_signal gzip_signal raw_host gzip_host)
            workerlet_register_test(native_fetch_deadline_${WORKERLET_NATIVE_DEADLINE_SHARD} TIMEOUT 60
                LABELS "worker;fetch;lifecycle;compatibility" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_deadline.mjs" --helper
                $<TARGET_FILE:test-native-fetch-deadline> --worker $<TARGET_FILE:workerlet-core> --shard
                ${WORKERLET_NATIVE_DEADLINE_SHARD})
        endforeach()
        workerlet_register_test(native_fetch_deadline_contract_controls TIMEOUT 30 LABELS
            "worker;fetch;compatibility" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            --test-reporter=tap
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_deadline_contract.mjs")
        workerlet_add_cc_test(test-worker-response-retirement SOURCES
            tests/test_worker_response_retirement.cc LIBS workerlet_runtime DEPENDS workerlet-core)
        if(WORKERLET_ENABLE_ASAN OR WORKERLET_ENABLE_TSAN)
            set(WORKERLET_RETIREMENT_PROCESS_MEMORY 0)
        else()
            set(WORKERLET_RETIREMENT_PROCESS_MEMORY 268435456)
        endif()
        foreach(WORKERLET_RETIREMENT_ACTION IN ITEMS timeout cancel grant shutdown)
            workerlet_register_test(worker_response_retirement_${WORKERLET_RETIREMENT_ACTION} TIMEOUT 30
                LABELS "worker;fetch;lifecycle;backpressure" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_worker_response_retirement.mjs" --helper
                $<TARGET_FILE:test-worker-response-retirement> --worker $<TARGET_FILE:workerlet-core>
                --action ${WORKERLET_RETIREMENT_ACTION} --process-memory
                ${WORKERLET_RETIREMENT_PROCESS_MEMORY} --identity-header
                "${WORKERLET_GENERATED_DIR}/build_identity.h")
        endforeach()
        workerlet_register_test(worker_response_retirement_contract_controls TIMEOUT 30 LABELS
            "worker;fetch;lifecycle;backpressure" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            --test-reporter=tap
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_worker_response_retirement_contract.mjs")
        workerlet_add_cc_test(test-worker-poll-shutdown SOURCES tests/test_worker_poll_shutdown.cc LIBS
            workerlet_runtime DEPENDS workerlet-core)
        foreach(WORKERLET_POLL_SHUTDOWN_ORDER IN ITEMS before after)
            workerlet_register_test(worker_poll_shutdown_${WORKERLET_POLL_SHUTDOWN_ORDER} TIMEOUT 10
                LABELS "worker;protocol;lifecycle" COMMAND test-worker-poll-shutdown
                $<TARGET_FILE:workerlet-core>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/response-retirement.mjs"
                ${WORKERLET_POLL_SHUTDOWN_ORDER})
        endforeach()
        foreach(WORKERLET_HELPER_CREDIT_KIND IN ITEMS deadline limits limits_encoded discard negotiation)
            if(WORKERLET_HELPER_CREDIT_KIND STREQUAL "deadline")
                set(WORKERLET_HELPER_CREDIT_TARGET test-native-fetch-deadline)
            elseif(WORKERLET_HELPER_CREDIT_KIND MATCHES "^limits")
                set(WORKERLET_HELPER_CREDIT_TARGET test-fetch-response-limits)
            elseif(WORKERLET_HELPER_CREDIT_KIND STREQUAL "discard")
                set(WORKERLET_HELPER_CREDIT_TARGET test-worker-channel-discard)
            else()
                set(WORKERLET_HELPER_CREDIT_TARGET test-worker-v4-negotiation)
            endif()
            if(WORKERLET_HELPER_CREDIT_KIND MATCHES "^limits")
                set(WORKERLET_HELPER_CREDIT_TIMEOUT 60)
            else()
                set(WORKERLET_HELPER_CREDIT_TIMEOUT 30)
            endif()
            workerlet_register_test(helper_response_credit_${WORKERLET_HELPER_CREDIT_KIND} TIMEOUT
                ${WORKERLET_HELPER_CREDIT_TIMEOUT} LABELS "worker;protocol;fetch;backpressure" COMMAND
                "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_helper_response_credit.mjs" --helper
                $<TARGET_FILE:${WORKERLET_HELPER_CREDIT_TARGET}> --worker $<TARGET_FILE:workerlet-core>
                --kind ${WORKERLET_HELPER_CREDIT_KIND})
        endforeach()
        workerlet_register_test(helper_response_credit_contract_controls TIMEOUT 30 LABELS
            "worker;protocol;fetch;backpressure" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            --test-reporter=tap
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_helper_response_credit_contract.mjs")
        workerlet_add_binding_test(test-binding-fetch-body tests/test_binding_fetch_body.cc)
        target_link_libraries(test-binding-fetch-body PRIVATE workerlet_runtime)
        add_dependencies(test-binding-fetch-body workerlet-core)
        foreach(WORKERLET_BINDING_FETCH_KIND raw gzip)
            workerlet_register_test(binding_fetch_body_${WORKERLET_BINDING_FETCH_KIND} TIMEOUT 60 LABELS
                "worker;binding;fetch;compatibility;lifecycle" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_binding_fetch_body.mjs" --helper
                $<TARGET_FILE:test-binding-fetch-body> --worker $<TARGET_FILE:workerlet-core> --kind
                ${WORKERLET_BINDING_FETCH_KIND})
        endforeach()
        workerlet_register_test(binding_fetch_body_contract_controls TIMEOUT 30 LABELS
            "worker;binding;fetch;compatibility;lifecycle" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_binding_fetch_body_contract.mjs")
        foreach(WORKERLET_BINDING_ARGUMENT_KIND raw gzip)
            foreach(WORKERLET_BINDING_ARGUMENT_ROUTE getReader direct prototype subclass reflect)
                workerlet_register_test(binding_fetch_arguments_${WORKERLET_BINDING_ARGUMENT_KIND}_${WORKERLET_BINDING_ARGUMENT_ROUTE}
                    TIMEOUT 120 LABELS "worker;binding;fetch;compatibility;lifecycle" COMMAND
                    "${WORKERLET_HOST_TEST_NODE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_binding_fetch_arguments.mjs" --helper
                    $<TARGET_FILE:test-binding-fetch-body> --worker $<TARGET_FILE:workerlet-core> --kind
                    ${WORKERLET_BINDING_ARGUMENT_KIND} --route ${WORKERLET_BINDING_ARGUMENT_ROUTE})
            endforeach()
        endforeach()
        workerlet_register_test(binding_fetch_arguments_contract_controls RUN_SERIAL TIMEOUT 120 LABELS
            "worker;binding;fetch;compatibility;lifecycle" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_binding_fetch_arguments_contract.mjs")
        workerlet_add_binding_test(test-binding-fetch-retained tests/test_binding_fetch_retained.cc)
        target_link_libraries(test-binding-fetch-retained PRIVATE workerlet_runtime)
        add_dependencies(test-binding-fetch-retained workerlet-core)
        foreach(WORKERLET_RETAINED_BINDING_KIND raw gzip)
            foreach(WORKERLET_RETAINED_BINDING_ROUTE getReader direct prototype subclass reflect)
                workerlet_register_test(binding_fetch_retained_${WORKERLET_RETAINED_BINDING_KIND}_${WORKERLET_RETAINED_BINDING_ROUTE}
                    TIMEOUT 60 LABELS "worker;binding;fetch;compatibility;lifecycle" COMMAND
                    "${WORKERLET_HOST_TEST_NODE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_binding_fetch_retained.mjs" --helper
                    $<TARGET_FILE:test-binding-fetch-retained> --worker $<TARGET_FILE:workerlet-core>
                    --kind ${WORKERLET_RETAINED_BINDING_KIND} --route
                    ${WORKERLET_RETAINED_BINDING_ROUTE})
            endforeach()
        endforeach()
        workerlet_register_test(binding_fetch_retained_contract_controls TIMEOUT 30 LABELS
            "worker;binding;fetch;compatibility;lifecycle" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_binding_fetch_retained_contract.mjs")
        foreach(WORKERLET_UNREAD_BINDING_KIND raw gzip)
            workerlet_register_test(binding_fetch_unread_${WORKERLET_UNREAD_BINDING_KIND} TIMEOUT 60
                LABELS "worker;binding;fetch;lifecycle;compatibility" COMMAND
                "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_binding_fetch_unread.mjs" --helper
                $<TARGET_FILE:test-binding-fetch-retained> --worker $<TARGET_FILE:workerlet-core> --kind
                ${WORKERLET_UNREAD_BINDING_KIND})
        endforeach()
        workerlet_register_test(binding_fetch_unread_contract_controls TIMEOUT 30 LABELS
            "worker;binding;fetch;lifecycle;compatibility" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            --test-reporter=tap
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_binding_fetch_unread_contract.mjs")
        foreach(WORKERLET_INTRINSIC_FETCH_KIND raw gzip)
            workerlet_register_test(native_fetch_intrinsic_${WORKERLET_INTRINSIC_FETCH_KIND} TIMEOUT 60
                LABELS "worker;binding;fetch;compatibility;lifecycle" COMMAND
                "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_intrinsic.mjs" --helper
                $<TARGET_FILE:test-binding-fetch-retained> --worker $<TARGET_FILE:workerlet-core> --kind
                ${WORKERLET_INTRINSIC_FETCH_KIND})
        endforeach()
        workerlet_register_test(native_fetch_intrinsic_contract_controls TIMEOUT 30 LABELS
            "worker;binding;fetch;compatibility;lifecycle" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            --test-reporter=tap
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_intrinsic_contract.mjs")
        foreach(WORKERLET_BRANCH_PREFIX_METHOD IN ITEMS wide full)
            workerlet_register_test(native_fetch_branch_prefix_${WORKERLET_BRANCH_PREFIX_METHOD} TIMEOUT
                60 LABELS "worker;binding;fetch;compatibility;lifecycle" COMMAND
                "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_branch_prefix.mjs" --helper
                $<TARGET_FILE:test-binding-fetch-retained> --worker $<TARGET_FILE:workerlet-core>
                --method ${WORKERLET_BRANCH_PREFIX_METHOD})
        endforeach()
        workerlet_register_test(native_fetch_branch_prefix_contract_controls TIMEOUT 30 LABELS
            "worker;binding;fetch;compatibility;lifecycle" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            --test-reporter=tap
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_branch_prefix_contract.mjs")
        foreach(WORKERLET_CANCEL_BINDING_KIND raw gzip)
            foreach(WORKERLET_CANCEL_BINDING_ROUTE getReader direct prototype subclass reflect)
                workerlet_register_test(binding_fetch_cancel_${WORKERLET_CANCEL_BINDING_KIND}_${WORKERLET_CANCEL_BINDING_ROUTE}
                    TIMEOUT 60 LABELS "worker;binding;fetch;compatibility;lifecycle" COMMAND
                    "${WORKERLET_HOST_TEST_NODE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_binding_fetch_cancel.mjs" --helper
                    $<TARGET_FILE:test-binding-fetch-retained> --worker $<TARGET_FILE:workerlet-core>
                    --kind ${WORKERLET_CANCEL_BINDING_KIND} --route ${WORKERLET_CANCEL_BINDING_ROUTE})
            endforeach()
        endforeach()
        workerlet_register_test(binding_fetch_cancel_contract_controls TIMEOUT 30 LABELS
            "worker;binding;fetch;compatibility;lifecycle" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_binding_fetch_cancel_contract.mjs")
        workerlet_register_test(headers_compatibility_actual_vms TIMEOUT 60 LABELS
            "worker;binding;fetch;compatibility" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_headers_compatibility.mjs" --helper
            $<TARGET_FILE:test-binding-fetch-body> --worker $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(headers_fastpath_boundaries_actual_vm TIMEOUT 60 LABELS
            "worker;fetch;compatibility;regression" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_headers_fastpaths.mjs" --helper
            $<TARGET_FILE:test-binding-fetch-body> --worker $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(headers_contract_controls TIMEOUT 30 LABELS
            "worker;binding;fetch;compatibility;negative-controls" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            --test "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_headers_contract.mjs")
        workerlet_register_test(headers_expected_model_source TIMEOUT 30 LABELS
            "worker;binding;fetch;compatibility;provenance" COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/headers-input-model.py" --check)
        workerlet_add_binding_test(test-binding-quota-worker tests/test_binding_quota_worker.cc)
        target_link_libraries(test-binding-quota-worker PRIVATE workerlet_runtime)
        add_dependencies(test-binding-quota-worker workerlet-core)
        workerlet_register_test(binding_rpc_request_quota COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_binding_quota.mjs" --helper
            $<TARGET_FILE:test-binding-fetch-retained> --worker $<TARGET_FILE:workerlet-core> --kind
            request)
        workerlet_register_test(binding_rpc_worker_quota COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_binding_quota.mjs" --helper
            $<TARGET_FILE:test-binding-quota-worker> --worker $<TARGET_FILE:workerlet-core> --kind
            worker)
        set_tests_properties(binding_rpc_request_quota binding_rpc_worker_quota PROPERTIES TIMEOUT 60
            LABELS "worker;binding;quota;lifecycle")
        workerlet_add_binding_test(test-worker-binding-v2 tests/test_worker_binding_v2.cc)
        target_link_libraries(test-worker-binding-v2 PRIVATE workerlet_runtime)
        add_dependencies(test-worker-binding-v2 workerlet-core)
        workerlet_register_test(worker_binding_heap_budget TIMEOUT 45 LABELS "binding;worker;quota"
            COMMAND test-worker-binding-v2 $<TARGET_FILE:workerlet-core> --heap-budget)
        workerlet_register_test(worker_binding_sqlite TIMEOUT 45 LABELS "binding;worker;quota;sqlite"
            COMMAND test-worker-binding-v2 $<TARGET_FILE:workerlet-core> --sqlite)
        workerlet_register_test(worker_binding_v2 TIMEOUT 60 LABELS "worker;binding;quota;lifecycle"
            COMMAND "${CMAKE_COMMAND}" "-DDRIVER=$<TARGET_FILE:test-worker-binding-v2>"
            "-DWORKER=$<TARGET_FILE:workerlet-core>" -P
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_binding_shutdown_diagnostics.cmake")
        workerlet_register_test(binding_rpc_quota_contract_controls TIMEOUT 30 LABELS
            "worker;binding;quota;lifecycle;negative-controls" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            --test "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_binding_quota_contract.mjs")
        workerlet_add_cc_test(test-native-fetch-owner SOURCES tests/test_native_fetch_owner.cc LIBS
            workerlet_runtime DEPENDS workerlet-core)
        foreach(WORKERLET_NATIVE_OWNER_SHARD IN ITEMS cancel retirement)
            workerlet_register_test(native_fetch_owner_${WORKERLET_NATIVE_OWNER_SHARD} TIMEOUT 60 LABELS
                "worker;protocol;fetch;lifecycle;compatibility" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_owner.mjs" --helper
                $<TARGET_FILE:test-native-fetch-owner> --worker $<TARGET_FILE:workerlet-core> --shard
                ${WORKERLET_NATIVE_OWNER_SHARD})
        endforeach()
        workerlet_register_test(native_fetch_owner_contract_controls TIMEOUT 30 LABELS
            "worker;fetch;compatibility" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            --test-reporter=tap "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_fetch_owner_contract.mjs")
        workerlet_add_cc_test(test-worker-outbound SOURCES tests/test_worker_outbound.cc LIBS
            workerlet_runtime DEPENDS workerlet-core test-worker-writer-fixture)
        workerlet_add_cc_test(test-worker-writer-gate SOURCES tests/test_worker_writer_gate.cc LIBS
            workerlet_runtime)
        target_compile_features(test-worker-writer-gate PRIVATE cxx_std_11)
        workerlet_register_test(worker_writer_gate_contract_controls TIMEOUT 10 LABELS
            "worker;protocol;backpressure;contract" COMMAND test-worker-writer-gate)
        workerlet_add_cc_test(test-worker-writer-fixture CXX_STD 20 SOURCES
            tests/worker_writer_fixture.cc LIBS workerlet_worker_core DEPENDS workerlet-core)
        get_target_property(_workerlet_worker_ipo workerlet_worker_core INTERPROCEDURAL_OPTIMIZATION)
        if(_workerlet_worker_ipo)
            set_property(TARGET test-worker-writer-fixture PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
        endif()
        workerlet_register_test(worker_outbound_websocket TIMEOUT 30 LABELS "worker;protocol;websocket"
            COMMAND test-worker-outbound $<TARGET_FILE:workerlet-core>
            $<TARGET_FILE:test-worker-writer-fixture>)
        workerlet_register_test(worker_outbound_result_ack_pressure TIMEOUT 30 LABELS
            "worker;protocol;backpressure" COMMAND test-worker-outbound
            $<TARGET_FILE:test-worker-writer-fixture> ack-pressure)
        workerlet_register_test(worker_response_head_pressure_v4 TIMEOUT 30 LABELS
            "worker;protocol;backpressure" COMMAND test-worker-outbound $<TARGET_FILE:workerlet-core>
            head-pressure-v4)
        workerlet_add_cc_test(test-host-outbound-policy CXX_STD 20 SOURCES
            tests/test_host_outbound_policy.cc LIBS workerlet_host_core Boost::system DEPENDS
            workerlet-core)
        workerlet_register_test(host_outbound_policy TIMEOUT 30 LABELS "host;protocol;websocket" COMMAND
            test-host-outbound-policy $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_ws_upgrade_gates TIMEOUT 30 LABELS "host;integration" COMMAND
            "${WORKERLET_HOST_TEST_NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_host_ws_upgrade.mjs"
            --host "$<TARGET_FILE:workerlet>" --worker "$<TARGET_FILE:workerlet-core>")
        foreach(ws_mode IN LISTS WORKERLET_CORE_MANAGED_SECONDARY_MODES)
            workerlet_register_test(host_ws_upgrade_gates_${ws_mode} TIMEOUT 45 LABELS
                "host;integration" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_host_ws_upgrade.mjs" --host
                "$<TARGET_FILE:workerlet>" --worker "$<TARGET_FILE:workerlet-core>" --mode ${ws_mode})
        endforeach()
        workerlet_register_test(host_cli_unknown_arguments TIMEOUT 60 LABELS "host;integration;cli"
            COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_host_cli_unknown_arguments.mjs" --host
            "$<TARGET_FILE:workerlet>" --worker "$<TARGET_FILE:workerlet-core>")
        workerlet_register_test(host_single_worker_integration TIMEOUT 30 LABELS "host;integration;m1"
            COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_host_single_worker.mjs" --host
            "$<TARGET_FILE:workerlet>" --worker "$<TARGET_FILE:workerlet-core>" --bundle
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/host-single-worker.js")
        set(WORKERLET_WS_INTEROP_PYTHON "$ENV{WORKERLET_WS_INTEROP_PYTHON}" CACHE FILEPATH
            "Python interpreter with the locked WebSocket interop client")
        set(WORKERLET_WS_INTEROP_NODE_PACKAGE "$ENV{WORKERLET_WS_INTEROP_NODE_PACKAGE}" CACHE PATH
            "Installed source of the locked Node ws test package")
        workerlet_register_test(posix_worker_process_observation_controls TIMEOUT 20 LABELS
            "host;lifecycle;test-driver" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_posix_worker_processes.mjs")
        set(WORKERLET_PARENT_STOP_CASES idle parent-eof repeat-stop active-ws no-close-reply
            pending-dial startup-fail invalid-fd ready-alias stdio-fd malformed-fd file-fd)
        if(NOT WIN32)
            list(APPEND WORKERLET_PARENT_STOP_CASES signal)
        endif()
        foreach(stop_mode IN ITEMS single-worker static-pool managed)
            foreach(stop_case IN LISTS WORKERLET_PARENT_STOP_CASES)
                workerlet_register_test("host_parent_stop_${stop_mode}_${stop_case}" TIMEOUT 40 LABELS
                    "host;integration;websocket;lifecycle" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_host_parent_stop.mjs" --host
                    $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                    "${stop_mode}" --case "${stop_case}")
                if(stop_case STREQUAL "active-ws")
                    set_tests_properties("host_parent_stop_${stop_mode}_${stop_case}" PROPERTIES
                        ENVIRONMENT
                        "WORKERLET_WS_INTEROP_NODE_PACKAGE=${WORKERLET_WS_INTEROP_NODE_PACKAGE}")
                endif()
            endforeach()
        endforeach()
        if(WIN32)
            workerlet_register_test(host_parent_stop_managed_ctrl-break TIMEOUT 40 LABELS
                "host;integration;websocket;lifecycle" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_host_parent_stop.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode managed --case
                ctrl-break)
        endif()
        workerlet_add_cc_test(test-host-static-pool-faults NO_MAYBE_UNINIT CXX_STD 20 SOURCES
            tests/test_host_static_pool_faults.cc LIBS workerlet_runtime workerlet_host_core
            Boost::system workerlet_jansson OpenSSL::Crypto)
        set(WORKERLET_POOL_FAULT_CLIENT_ARGS)
        if(WORKERLET_WS_INTEROP_NODE_PACKAGE)
            list(APPEND WORKERLET_POOL_FAULT_CLIENT_ARGS --node-package
                "${WORKERLET_WS_INTEROP_NODE_PACKAGE}")
        endif()
        foreach(pool_fault IN ITEMS first-worker-exit last-worker-exit first-worker-exit-websocket
            all-workers-exit last-ready-worker-exit all-workers-exit-websocket)
            workerlet_register_test("host_static_pool_fault_${pool_fault}" TIMEOUT 45 LABELS
                "host;integration;lifecycle;websocket" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_host_static_pool_faults.mjs" --fixture
                $<TARGET_FILE:test-host-static-pool-faults> --worker $<TARGET_FILE:workerlet-core>
                --case "${pool_fault}" ${WORKERLET_POOL_FAULT_CLIENT_ARGS})
        endforeach()
        workerlet_add_cc_test(test-host-static-pool-local-shutdown NO_MAYBE_UNINIT CXX_STD 20 SOURCES
            tests/test_host_static_pool_local_shutdown.cc LIBS workerlet_runtime workerlet_host_core
            Boost::system workerlet_jansson OpenSSL::Crypto)
        foreach(local_case IN ITEMS stop drain)
            workerlet_register_test("host_static_pool_local_shutdown_${local_case}" TIMEOUT 45 LABELS
                "host;integration;lifecycle;websocket" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_host_static_pool_local_shutdown.mjs" --fixture
                $<TARGET_FILE:test-host-static-pool-local-shutdown> --worker
                $<TARGET_FILE:workerlet-core> --case "${local_case}" ${WORKERLET_POOL_FAULT_CLIENT_ARGS})
        endforeach()
        workerlet_register_test(websocket_host_cleanup_contract TIMEOUT 30 LABELS
            "host;websocket;lifecycle" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ws_host_cleanup.mjs")
        workerlet_add_cc_test(test-host-concurrent-wait NO_MAYBE_UNINIT CXX_STD 20 SOURCES
            tests/test_host_concurrent_wait.cc LIBS workerlet_runtime workerlet_host_core Boost::system
            workerlet_jansson OpenSSL::Crypto)
        workerlet_register_test(host_concurrent_shard_wait TIMEOUT 30 LABELS "host;integration;m2"
            COMMAND test-host-concurrent-wait shard $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_concurrent_pool_wait TIMEOUT 30 LABELS "host;integration;m2"
            COMMAND test-host-concurrent-wait pool $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_single_worker_integration_metrics TIMEOUT 30 LABELS
            "host;integration;m1" ENVIRONMENT "WORKERLET_HOST_IPC_METRICS=1" COMMAND
            "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_host_single_worker.mjs" --host
            "$<TARGET_FILE:workerlet>" --worker "$<TARGET_FILE:workerlet-core>" --bundle
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/host-single-worker.js")
        workerlet_register_test(host_single_worker_ab_emits_complete_evidence TIMEOUT 600 LABELS
            "host;benchmark;m1" SKIP_RETURN_CODE 77 COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_host_single_worker_ab_evidence.mjs" --runner
            "${CMAKE_CURRENT_SOURCE_DIR}/bench/run-ab.sh" --fake-dir
            "${CMAKE_CURRENT_SOURCE_DIR}/bench/fake" --bundle
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/host-single-worker.js" --build-dir
            "${CMAKE_BINARY_DIR}")
        workerlet_register_test(benchmark_tool_boundaries TIMEOUT 30 LABELS "host;benchmark" COMMAND
            "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_benchmark_tool_boundaries.mjs" --collector
            "${CMAKE_CURRENT_SOURCE_DIR}/bench/collect-perf-point.py" --qps-lane
            "${CMAKE_CURRENT_SOURCE_DIR}/bench/qps-lane.sh" --python "${WORKERLET_PYTHON3_EXECUTABLE}")
        workerlet_register_test(benchmark_evidence_contract TIMEOUT 90 LABELS "host;benchmark;evidence"
            COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_perf_evidence.py" --collector
            "${CMAKE_CURRENT_SOURCE_DIR}/bench/collect-perf-point.py")
        workerlet_register_test(benchmark_measurement_runtime TIMEOUT 30 LABELS
            "host;benchmark;lifecycle" COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_benchmark_measurement_runtime.py" --runtime
            "${CMAKE_CURRENT_SOURCE_DIR}/bench/measurement_runtime.py")
        workerlet_register_test(benchmark_density_control TIMEOUT 30 LABELS "host;benchmark;evidence"
            COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_benchmark_density_control.py" --module
            "${CMAKE_CURRENT_SOURCE_DIR}/bench/density_control.py" --node "${WORKERLET_HOST_TEST_NODE}")
        workerlet_register_test(benchmark_density_conditioning RUN_SERIAL TIMEOUT 30 LABELS
            "host;benchmark;evidence;lifecycle" COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_benchmark_density_conditioning.py" --module
            "${CMAKE_CURRENT_SOURCE_DIR}/bench/density_conditioning.py")
        workerlet_register_test(benchmark_density_producer TIMEOUT 30 LABELS "host;benchmark;evidence"
            COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_benchmark_density_lane.py" --lane
            "${CMAKE_CURRENT_SOURCE_DIR}/bench/density-lane.py")
        workerlet_register_test(benchmark_app_density TIMEOUT 30 LABELS "host;benchmark;measurement"
            COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_benchmark_app_density.py")
        workerlet_register_test(benchmark_qps_control TIMEOUT 30 LABELS "host;benchmark;measurement"
            COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_benchmark_qps_control.py" --module
            "${CMAKE_CURRENT_SOURCE_DIR}/bench/qps_control.py")
        workerlet_register_test(benchmark_local_cli TIMEOUT 30 LABELS "host;benchmark;measurement"
            COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_bench_cli.py")
        workerlet_register_test(benchmark_qps_producer TIMEOUT 60 LABELS "host;benchmark;evidence"
            COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_benchmark_qps_lane.py" --lane
            "${CMAKE_CURRENT_SOURCE_DIR}/bench/qps-lane.py")
        workerlet_register_test(benchmark_cold_control RUN_SERIAL TIMEOUT 60 LABELS
            "host;benchmark;measurement" COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_benchmark_cold_control.py" --module
            "${CMAKE_CURRENT_SOURCE_DIR}/bench/cold_control.py")
        workerlet_register_test(benchmark_cold_producer RUN_SERIAL TIMEOUT 60 LABELS
            "host;benchmark;measurement;lifecycle;evidence" COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_benchmark_cold_lane.py" --lane
            "${CMAKE_CURRENT_SOURCE_DIR}/bench/cold-start.py")
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            if(TARGET benchmark-loadgen AND WORKERLET_BENCH_LOADGEN)
                workerlet_register_test(benchmark_loadgen_correctness RUN_SERIAL TIMEOUT 90 LABELS
                    "host;benchmark;correctness" COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_benchmark_loadgen.py" --loadgen
                    "${WORKERLET_BENCH_LOADGEN}")
                workerlet_register_test(benchmark_qps_probe RUN_SERIAL TIMEOUT 90 LABELS
                    "host;benchmark;measurement;lifecycle" COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_benchmark_qps_probe.py" --loadgen
                    "${WORKERLET_BENCH_LOADGEN}" --probe
                    "${CMAKE_CURRENT_SOURCE_DIR}/bench/qps_probe.py")
            endif()
            if(TARGET benchmark-cold-start)
                set(WORKERLET_COLD_TEST_SETTLE_ARGS)
                if(WORKERLET_ENABLE_ASAN AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
                    list(APPEND WORKERLET_COLD_TEST_SETTLE_ARGS --settle-ms 20000)
                endif()
                workerlet_register_test(benchmark_cold_tool RUN_SERIAL TIMEOUT 100 LABELS
                    "host;benchmark;measurement;lifecycle" COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_benchmark_cold_tool.py" --tool
                    "$<TARGET_FILE:benchmark-cold-start>" --worker "$<TARGET_FILE:workerlet-core>"
                    ${WORKERLET_COLD_TEST_SETTLE_ARGS})
                workerlet_register_test(benchmark_cold_descendants RUN_SERIAL TIMEOUT 30 LABELS
                    "host;benchmark;measurement;lifecycle" COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_benchmark_cold_descendants.py" --tool
                    "$<TARGET_FILE:benchmark-cold-start>" --worker "$<TARGET_FILE:workerlet-core>"
                    --descendant-helper "$<TARGET_FILE:test-cold-worker-descendant>"
                    ${WORKERLET_COLD_TEST_SETTLE_ARGS}
                    DescendantTests.test_cancel_reaps_both_kinds_of_real_descendant
                    DescendantTests.test_wrong_response_reaps_descendant_without_sample
                    DescendantTests.test_timeout_reaps_descendant_without_sample)
                foreach(WORKERLET_COLD_DESCENDANT_MODE fork clone)
                    workerlet_register_test("benchmark_cold_descendant_sample_${WORKERLET_COLD_DESCENDANT_MODE}"
                        RUN_SERIAL TIMEOUT 30 LABELS "host;benchmark;measurement;lifecycle" COMMAND
                        "${WORKERLET_PYTHON3_EXECUTABLE}" -B
                        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_benchmark_cold_descendants.py" --tool
                        "$<TARGET_FILE:benchmark-cold-start>" --worker "$<TARGET_FILE:workerlet-core>"
                        --descendant-helper "$<TARGET_FILE:test-cold-worker-descendant>"
                        --descendant-mode "${WORKERLET_COLD_DESCENDANT_MODE}"
                        ${WORKERLET_COLD_TEST_SETTLE_ARGS}
                        DescendantTests.test_normal_sample_includes_descendant_and_reaps_it_before_output)
                endforeach()
            endif()
            workerlet_register_test(benchmark_fake_worker_lifecycle TIMEOUT 10 LABELS
                "host;benchmark;lifecycle" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_benchmark_fake_worker_lifecycle.mjs")
        endif()
        workerlet_register_test(workerd_ws_fixtures TIMEOUT 240 LABELS "host" COMMAND
            "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_ws_fixtures.mjs" --host
            $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode single-worker)
        foreach(WORKERLET_WS_MODE IN LISTS WORKERLET_WS_SECONDARY_MODES)
            workerlet_register_test("workerd_ws_fixtures_${WORKERLET_WS_MODE}" TIMEOUT 240 LABELS
                "host;websocket" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_ws_fixtures.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                "${WORKERLET_WS_MODE}")
        endforeach()
        foreach(WORKERLET_MESSAGE_PORT_MODE IN LISTS WORKERLET_CORE_MANAGED_MODES)
            workerlet_register_test("native_message_port_order_${WORKERLET_MESSAGE_PORT_MODE}"
                TIMEOUT 60 LABELS "host;events;messagechannel;reference-gate" COMMAND
                "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_message_port_order.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                "${WORKERLET_MESSAGE_PORT_MODE}")
        endforeach()
        workerlet_register_test(workerd_ws_mutation_controls TIMEOUT 120 LABELS
            "host;websocket;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_ws_mutations.mjs" --host
            $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(workerd_throw_contract_controls TIMEOUT 10 LABELS
            "host;websocket;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_throw_contract.mjs")
        workerlet_register_test(workerd_handler_error_contract_controls TIMEOUT 10 LABELS
            "host;websocket;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_handler_error_contract.mjs")
        workerlet_register_test(workerd_owner_contract_controls TIMEOUT 10 LABELS
            "host;websocket;lifecycle;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_owner_contract.mjs")
        workerlet_register_test(workerd_async_callback_contract_controls TIMEOUT 10 LABELS
            "host;websocket;lifecycle;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_async_callback_contract.mjs")
        workerlet_register_test(workerd_cross_context_contract_controls TIMEOUT 10 LABELS
            "host;websocket;lifecycle;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_cross_context_contract.mjs")
        workerlet_register_test(workerd_fetch_resource_contract_controls TIMEOUT 10 LABELS
            "host;websocket;lifecycle;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_fetch_resource_contract.mjs")
        workerlet_register_test(workerd_ordinary_fetch_contract_controls TIMEOUT 120 LABELS
            "host;websocket;fetch;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_ordinary_fetch_contract.mjs")
        workerlet_register_test(workerd_http_codec_contract_controls TIMEOUT 120 LABELS
            "host;websocket;fetch;compression;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            --test "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_http_codec_contract.mjs")
        workerlet_register_test(workerd_fetch_upgrade_contract_controls TIMEOUT 30 LABELS
            "host;websocket;fetch;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_fetch_upgrade_contract.mjs")
        workerlet_register_test(workerd_fetch_upgrade_lifetime_contract_controls TIMEOUT 15 LABELS
            "host;websocket;lifecycle;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_fetch_upgrade_lifetime_contract.mjs")
        workerlet_register_test(workerd_fetch_proxy_contract_controls TIMEOUT 30 LABELS
            "host;websocket;fetch;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_fetch_proxy_contract.mjs")
        workerlet_register_test(workerd_fetch_boundary_contract_controls TIMEOUT 30 LABELS
            "host;websocket;fetch;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_fetch_boundary_contract.mjs")
        workerlet_register_test(workerd_fetch_transition_contract_controls TIMEOUT 30 LABELS
            "host;websocket;fetch;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_fetch_transition_contract.mjs")
        workerlet_register_test(workerd_fetch_byob_contract_controls TIMEOUT 60 LABELS
            "host;websocket;fetch;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_fetch_byob_contract.mjs")
        workerlet_register_test(workerd_fetch_arguments_contract_controls TIMEOUT 60 LABELS
            "host;websocket;fetch;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_fetch_arguments_contract.mjs")
        workerlet_register_test(workerd_fetch_reader_contract_controls TIMEOUT 60 LABELS
            "host;websocket;fetch;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_fetch_reader_contract.mjs")
        workerlet_register_test(workerd_reader_intrinsic_contract_controls TIMEOUT 30 LABELS
            "host;websocket;streams;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_reader_intrinsic_contract.mjs")
        workerlet_register_test(workerd_native_reader_lifecycle_contract_controls TIMEOUT 30 LABELS
            "host;websocket;fetch;lifecycle;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_native_reader_lifecycle_contract.mjs")
        if(UNIX)
            workerlet_register_test(websocket_host_backend_startup_diagnostics TIMEOUT 30 LABELS
                "host;websocket;lifecycle;test-control" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ws_host_backend_diagnostics.mjs")
        endif()
        workerlet_register_test(workerd_reader_scope_contract_controls TIMEOUT 180 LABELS
            "host;websocket;fetch;lifecycle;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_reader_scope_contract.mjs")
        workerlet_register_test(workerd_standard_reader_contract_controls TIMEOUT 30 LABELS
            "host;websocket;fetch;lifecycle;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_standard_reader_contract.mjs")
        workerlet_register_test(web_streams_source_contract TIMEOUT 10 LABELS
            "worker;streams;compatibility" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            --experimental-vm-modules --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_web_streams_source.mjs")
        workerlet_register_test(workerd_crypto_contract_controls TIMEOUT 10 LABELS
            "host;websocket;crypto;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_crypto_contract.mjs")
        foreach(WORKERLET_OUTBOUND_MODE IN LISTS WORKERLET_WS_BACKEND_MODES)
            workerlet_register_test("websocket_crypto_${WORKERLET_OUTBOUND_MODE}" TIMEOUT 120 LABELS
                "host;websocket;crypto;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_crypto.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                "${WORKERLET_OUTBOUND_MODE}")
            workerlet_register_test("websocket_cross_context_${WORKERLET_OUTBOUND_MODE}" TIMEOUT 120
                LABELS "host;websocket;lifecycle;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_cross_context.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                "${WORKERLET_OUTBOUND_MODE}")
            workerlet_register_test("websocket_fetch_resources_${WORKERLET_OUTBOUND_MODE}" TIMEOUT 120
                LABELS "host;websocket;lifecycle;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_fetch_resources.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                "${WORKERLET_OUTBOUND_MODE}")
            foreach(WORKERLET_ORDINARY_FETCH_SHARD core pipelines gated views bodies)
                workerlet_register_test("websocket_ordinary_fetch_${WORKERLET_ORDINARY_FETCH_SHARD}_${WORKERLET_OUTBOUND_MODE}"
                    TIMEOUT 120 LABELS "host;websocket;fetch;reference-gate" COMMAND
                    "${WORKERLET_HOST_TEST_NODE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_ordinary_fetch.mjs" --host
                    $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                    "${WORKERLET_OUTBOUND_MODE}" --shard "${WORKERLET_ORDINARY_FETCH_SHARD}")
            endforeach()
            foreach(WORKERLET_HTTP_CODEC_SHARD decode metadata)
                workerlet_register_test("websocket_http_codec_${WORKERLET_HTTP_CODEC_SHARD}_${WORKERLET_OUTBOUND_MODE}"
                    TIMEOUT 120 LABELS "host;websocket;fetch;compression;reference-gate" COMMAND
                    "${WORKERLET_HOST_TEST_NODE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_http_codec.mjs" --host
                    $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                    "${WORKERLET_OUTBOUND_MODE}" --shard "${WORKERLET_HTTP_CODEC_SHARD}")
            endforeach()
            workerlet_register_test("websocket_fetch_upgrade_${WORKERLET_OUTBOUND_MODE}" TIMEOUT 120
                LABELS "host;websocket;fetch;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_fetch_upgrade.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                "${WORKERLET_OUTBOUND_MODE}")
            workerlet_register_test("websocket_fetch_upgrade_lifetime_${WORKERLET_OUTBOUND_MODE}"
                TIMEOUT 120 LABELS "host;websocket;lifecycle;reference-gate" COMMAND
                "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_fetch_upgrade_lifetime.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                "${WORKERLET_OUTBOUND_MODE}")
            workerlet_register_test("websocket_fetch_proxy_${WORKERLET_OUTBOUND_MODE}" TIMEOUT 180
                LABELS "host;websocket;fetch;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_fetch_proxy.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                "${WORKERLET_OUTBOUND_MODE}")
            workerlet_register_test("websocket_fetch_boundaries_${WORKERLET_OUTBOUND_MODE}" TIMEOUT 120
                LABELS "host;websocket;fetch;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_fetch_boundaries.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                "${WORKERLET_OUTBOUND_MODE}" --openssl "${WORKERLET_TEST_OPENSSL_EXECUTABLE}")
            workerlet_register_test("websocket_fetch_transitions_${WORKERLET_OUTBOUND_MODE}" TIMEOUT 120
                LABELS "host;websocket;fetch;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_fetch_transitions.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                "${WORKERLET_OUTBOUND_MODE}" --openssl "${WORKERLET_TEST_OPENSSL_EXECUTABLE}")
            foreach(WORKERLET_BYOB_SHARD readers constructors reflect-standard views-brands bodies
                standard-edges standard-close)
                workerlet_register_test("websocket_fetch_byob_${WORKERLET_BYOB_SHARD}_${WORKERLET_OUTBOUND_MODE}"
                    TIMEOUT 120 LABELS "host;websocket;fetch;reference-gate" COMMAND
                    "${WORKERLET_HOST_TEST_NODE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_fetch_byob.mjs" --host
                    $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                    "${WORKERLET_OUTBOUND_MODE}" --shard "${WORKERLET_BYOB_SHARD}" --openssl
                    "${WORKERLET_TEST_OPENSSL_EXECUTABLE}")
            endforeach()
            foreach(WORKERLET_ARGUMENT_ROUTE getReader direct prototype subclass reflect)
                workerlet_register_test("websocket_fetch_arguments_${WORKERLET_ARGUMENT_ROUTE}_${WORKERLET_OUTBOUND_MODE}"
                    TIMEOUT 120 LABELS "host;websocket;fetch;reference-gate" COMMAND
                    "${WORKERLET_HOST_TEST_NODE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_fetch_arguments.mjs" --host
                    $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                    "${WORKERLET_OUTBOUND_MODE}" --shard "${WORKERLET_ARGUMENT_ROUTE}" --openssl
                    "${WORKERLET_TEST_OPENSSL_EXECUTABLE}")
            endforeach()
            workerlet_register_test("websocket_fetch_readers_${WORKERLET_OUTBOUND_MODE}" TIMEOUT 120
                LABELS "host;websocket;fetch;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_fetch_readers.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                "${WORKERLET_OUTBOUND_MODE}" --openssl "${WORKERLET_TEST_OPENSSL_EXECUTABLE}")
            workerlet_register_test("websocket_async_callbacks_${WORKERLET_OUTBOUND_MODE}" TIMEOUT 120
                LABELS "host;websocket;lifecycle;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_async_callbacks.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                "${WORKERLET_OUTBOUND_MODE}")
            workerlet_register_test("websocket_reader_intrinsics_${WORKERLET_OUTBOUND_MODE}" TIMEOUT 60
                LABELS "host;websocket;streams;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_reader_intrinsics.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                "${WORKERLET_OUTBOUND_MODE}")
            workerlet_register_test("websocket_native_reader_lifecycle_${WORKERLET_OUTBOUND_MODE}"
                TIMEOUT 120 LABELS "host;websocket;fetch;lifecycle;reference-gate" COMMAND
                "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_native_reader_lifecycle.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                "${WORKERLET_OUTBOUND_MODE}" --openssl "${WORKERLET_TEST_OPENSSL_EXECUTABLE}")
            workerlet_register_test("websocket_reader_scope_${WORKERLET_OUTBOUND_MODE}" TIMEOUT 120
                LABELS "host;websocket;fetch;lifecycle;reference-gate" COMMAND
                "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_reader_scope.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                "${WORKERLET_OUTBOUND_MODE}" --openssl "${WORKERLET_TEST_OPENSSL_EXECUTABLE}")
            foreach(WORKERLET_STANDARD_READER_SHARD IN ITEMS shapes ownership transfers)
                workerlet_register_test("websocket_standard_readers_${WORKERLET_STANDARD_READER_SHARD}_${WORKERLET_OUTBOUND_MODE}"
                    TIMEOUT 120 LABELS "host;websocket;fetch;lifecycle;reference-gate" COMMAND
                    "${WORKERLET_HOST_TEST_NODE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_standard_readers.mjs" --host
                    $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --shard
                    "${WORKERLET_STANDARD_READER_SHARD}" --mode "${WORKERLET_OUTBOUND_MODE}" --openssl
                    "${WORKERLET_TEST_OPENSSL_EXECUTABLE}")
            endforeach()
            workerlet_register_test("websocket_async_budget_${WORKERLET_OUTBOUND_MODE}" TIMEOUT 120
                LABELS "host;websocket;lifecycle;budget;reference-gate" COMMAND
                "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_async_callbacks.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                "${WORKERLET_OUTBOUND_MODE}" --budgets 1)
            workerlet_register_test("websocket_owner_lifecycle_${WORKERLET_OUTBOUND_MODE}" TIMEOUT 120
                LABELS "host;websocket;lifecycle;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_owner_lifecycle.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                "${WORKERLET_OUTBOUND_MODE}")
        endforeach()
        foreach(WORKERLET_CORE_MODE IN LISTS WORKERLET_CORE_MANAGED_MODES)
            workerlet_register_test("websocket_throw_wire_${WORKERLET_CORE_MODE}" TIMEOUT 45 LABELS
                "host;websocket;framing;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_throw_wire.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                "${WORKERLET_CORE_MODE}")
            workerlet_register_test("websocket_frame_boundaries_${WORKERLET_CORE_MODE}" TIMEOUT 120
                LABELS "host;websocket;framing" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_frame_boundaries.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                "${WORKERLET_CORE_MODE}")
            workerlet_register_test("host_session_tracking_${WORKERLET_CORE_MODE}" TIMEOUT 45 LABELS
                "host;http;lifecycle" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_host_session_tracking.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                "${WORKERLET_CORE_MODE}")
            workerlet_register_test("websocket_outbound_${WORKERLET_CORE_MODE}" TIMEOUT 120 LABELS
                "host;websocket" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_outbound.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                "${WORKERLET_CORE_MODE}" --openssl "${WORKERLET_TEST_OPENSSL_EXECUTABLE}")
            workerlet_register_test("websocket_budget_${WORKERLET_CORE_MODE}" TIMEOUT 120 LABELS
                "host;websocket;capacity;metrics" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_budget.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode
                "${WORKERLET_CORE_MODE}")
        endforeach()
        set(WORKERLET_MANAGED_SOAK_MEMORY_MODE production)
        if(WORKERLET_ENABLE_ASAN OR WORKERLET_ENABLE_UBSAN OR WORKERLET_ENABLE_TSAN)
            set(WORKERLET_MANAGED_SOAK_MEMORY_MODE sanitizer)
        endif()
        workerlet_register_test(websocket_managed_soak_controls TIMEOUT 90 LABELS
            "host;websocket;managed;lifecycle;soak" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_managed_websocket_soak.mjs" --host
            $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --memory-mode
            "${WORKERLET_MANAGED_SOAK_MEMORY_MODE}")
        workerlet_register_test(websocket_managed_local_owner TIMEOUT 45 LABELS
            "host;websocket;managed;lifecycle" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_managed_local_owner.mjs" --host
            $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --mode managed)
        foreach(WORKERLET_MANAGED_WS_CASE IN ITEMS deploy retire-deadline replacement
            replacement-recursion deploy-persist-failure reclamation-idle)
            workerlet_register_test("websocket_managed_${WORKERLET_MANAGED_WS_CASE}" TIMEOUT 120 LABELS
                "host;websocket;managed;lifecycle" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_managed_lifecycle.mjs" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --case
                "${WORKERLET_MANAGED_WS_CASE}")
        endforeach()
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            if(WORKERLET_ENABLE_ASAN)
                foreach(WORKERLET_ASAN_RESOURCE_CASE IN ITEMS replacement-recursion reclamation-idle)
                    workerlet_register_test("websocket_managed_asan_resources_${WORKERLET_ASAN_RESOURCE_CASE}"
                        TIMEOUT 120 LABELS "host;websocket;managed;lifecycle;asan-resources" ENVIRONMENT
                        "ASAN_OPTIONS=detect_leaks=1:abort_on_error=1:strict_string_checks=1;LSAN_OPTIONS="
                        COMMAND "${WORKERLET_HOST_TEST_NODE}"
                        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_managed_lifecycle.mjs" --host
                        $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --case
                        "${WORKERLET_ASAN_RESOURCE_CASE}" --memory-acceptance asan-resources --report
                        "${CMAKE_CURRENT_BINARY_DIR}/asan-memory-${WORKERLET_ASAN_RESOURCE_CASE}.json")
                endforeach()
            endif()
            if(WORKERLET_ENABLE_TSAN)
                foreach(WORKERLET_TSAN_RESOURCE_CASE IN ITEMS replacement-recursion reclamation-idle)
                    workerlet_register_test("websocket_managed_tsan_resources_${WORKERLET_TSAN_RESOURCE_CASE}"
                        TIMEOUT 120 LABELS "host;websocket;managed;lifecycle;tsan-resources" ENVIRONMENT
                        "TSAN_OPTIONS=halt_on_error=1:exitcode=66" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_managed_lifecycle.mjs" --host
                        $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --case
                        "${WORKERLET_TSAN_RESOURCE_CASE}" --memory-acceptance tsan-resources --report
                        "${CMAKE_CURRENT_BINARY_DIR}/tsan-memory-${WORKERLET_TSAN_RESOURCE_CASE}.json")
                endforeach()
            endif()
        endif()
        workerlet_register_test(websocket_outbound_reference TIMEOUT 120 LABELS
            "host;websocket;reference" SKIP_RETURN_CODE 77 COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_outbound.mjs" --reference-from-env
            --openssl "${WORKERLET_TEST_OPENSSL_EXECUTABLE}")
        workerlet_register_test(workerd_ws_reference TIMEOUT 180 LABELS "host;workerd-reference"
            SKIP_RETURN_CODE 77 ENVIRONMENT "WORKERLET_WDREF_UNSET_GUARD=1" COMMAND
            "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_ws_fixtures.mjs" --reference-from-env)
        set(WORKERLET_WS_INTEROP_PYTHON_ARGS --openssl "${WORKERLET_TEST_OPENSSL_EXECUTABLE}")
        if(WORKERLET_WS_INTEROP_PYTHON)
            list(APPEND WORKERLET_WS_INTEROP_PYTHON_ARGS --python "${WORKERLET_WS_INTEROP_PYTHON}")
        endif()
        if(WORKERLET_WS_INTEROP_NODE_PACKAGE)
            list(APPEND WORKERLET_WS_INTEROP_PYTHON_ARGS --node-package
                "${WORKERLET_WS_INTEROP_NODE_PACKAGE}")
        endif()
        foreach(WORKERLET_PYTHON_PEER_CASE idle exchange tls-reset reset-session close-reset)
            workerlet_register_test("websocket_python_peer_${WORKERLET_PYTHON_PEER_CASE}" TIMEOUT 45
                LABELS "host;websocket;independent-client;peer-lifecycle" COMMAND
                "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_python_peer_lifecycle.mjs" --case
                "${WORKERLET_PYTHON_PEER_CASE}" ${WORKERLET_WS_INTEROP_PYTHON_ARGS})
        endforeach()
        set(WORKERLET_WS_COMPAT_MODES ${WORKERLET_WS_BACKEND_MODES})
        if(CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin|Windows)$")
            list(PREPEND WORKERLET_WS_COMPAT_MODES reference)
            workerlet_register_test(websocket_async_callbacks_reference TIMEOUT 120 LABELS
                "host;websocket;lifecycle;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_async_callbacks.mjs"
                --reference-from-env 1)
            workerlet_register_test(websocket_cross_context_reference TIMEOUT 120 LABELS
                "host;websocket;lifecycle;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_cross_context.mjs"
                --reference-from-env 1)
            workerlet_register_test(websocket_fetch_resources_reference TIMEOUT 120 LABELS
                "host;websocket;lifecycle;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_fetch_resources.mjs"
                --reference-from-env 1)
            foreach(WORKERLET_ORDINARY_FETCH_SHARD core pipelines gated views bodies)
                workerlet_register_test("websocket_ordinary_fetch_${WORKERLET_ORDINARY_FETCH_SHARD}_reference"
                    TIMEOUT 120 LABELS "host;websocket;fetch;reference-gate" COMMAND
                    "${WORKERLET_HOST_TEST_NODE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_ordinary_fetch.mjs"
                    --reference-from-env 1 --shard "${WORKERLET_ORDINARY_FETCH_SHARD}")
            endforeach()
            foreach(WORKERLET_HTTP_CODEC_SHARD decode metadata)
                workerlet_register_test("websocket_http_codec_${WORKERLET_HTTP_CODEC_SHARD}_reference"
                    TIMEOUT 120 LABELS "host;websocket;fetch;compression;reference-gate" COMMAND
                    "${WORKERLET_HOST_TEST_NODE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_http_codec.mjs"
                    --reference-from-env 1 --shard "${WORKERLET_HTTP_CODEC_SHARD}")
            endforeach()
            workerlet_register_test(websocket_fetch_upgrade_reference TIMEOUT 120 LABELS
                "host;websocket;fetch;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_fetch_upgrade.mjs"
                --reference-from-env 1)
            workerlet_register_test(websocket_fetch_upgrade_lifetime_reference TIMEOUT 120 LABELS
                "host;websocket;lifecycle;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_fetch_upgrade_lifetime.mjs"
                --reference-from-env 1)
            workerlet_register_test(websocket_fetch_proxy_reference TIMEOUT 120 LABELS
                "host;websocket;fetch;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_fetch_proxy.mjs" --reference-from-env
                1)
            workerlet_register_test(websocket_fetch_boundaries_reference TIMEOUT 120 LABELS
                "host;websocket;fetch;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_fetch_boundaries.mjs"
                --reference-from-env 1 --openssl "${WORKERLET_TEST_OPENSSL_EXECUTABLE}")
            workerlet_register_test(websocket_fetch_transitions_reference TIMEOUT 120 LABELS
                "host;websocket;fetch;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_fetch_transitions.mjs"
                --reference-from-env 1 --openssl "${WORKERLET_TEST_OPENSSL_EXECUTABLE}")
            foreach(WORKERLET_BYOB_SHARD readers constructors reflect-standard views-brands bodies
                standard-edges standard-close)
                workerlet_register_test("websocket_fetch_byob_${WORKERLET_BYOB_SHARD}_reference" TIMEOUT
                    120 LABELS "host;websocket;fetch;reference-gate" COMMAND
                    "${WORKERLET_HOST_TEST_NODE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_fetch_byob.mjs"
                    --reference-from-env 1 --shard "${WORKERLET_BYOB_SHARD}" --openssl
                    "${WORKERLET_TEST_OPENSSL_EXECUTABLE}")
            endforeach()
            foreach(WORKERLET_ARGUMENT_ROUTE getReader direct prototype subclass reflect)
                workerlet_register_test("websocket_fetch_arguments_${WORKERLET_ARGUMENT_ROUTE}_reference"
                    TIMEOUT 120 LABELS "host;websocket;fetch;reference-gate" COMMAND
                    "${WORKERLET_HOST_TEST_NODE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_fetch_arguments.mjs"
                    --reference-from-env 1 --shard "${WORKERLET_ARGUMENT_ROUTE}" --openssl
                    "${WORKERLET_TEST_OPENSSL_EXECUTABLE}")
            endforeach()
            workerlet_register_test(websocket_fetch_readers_reference TIMEOUT 120 LABELS
                "host;websocket;fetch;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_fetch_readers.mjs"
                --reference-from-env 1 --openssl "${WORKERLET_TEST_OPENSSL_EXECUTABLE}")
            workerlet_register_test(websocket_reader_intrinsics_reference TIMEOUT 60 LABELS
                "host;websocket;streams;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_reader_intrinsics.mjs"
                --reference-from-env 1)
            workerlet_register_test(websocket_native_reader_lifecycle_reference TIMEOUT 120 LABELS
                "host;websocket;fetch;lifecycle;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_native_reader_lifecycle.mjs"
                --reference-from-env 1 --openssl "${WORKERLET_TEST_OPENSSL_EXECUTABLE}")
            workerlet_register_test(websocket_reader_scope_reference TIMEOUT 120 LABELS
                "host;websocket;fetch;lifecycle;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_reader_scope.mjs" --reference-from-env
                1 --openssl "${WORKERLET_TEST_OPENSSL_EXECUTABLE}")
            foreach(WORKERLET_STANDARD_READER_SHARD IN ITEMS shapes ownership transfers)
                workerlet_register_test("websocket_standard_readers_${WORKERLET_STANDARD_READER_SHARD}_reference"
                    TIMEOUT 120 LABELS "host;websocket;fetch;lifecycle;reference-gate" COMMAND
                    "${WORKERLET_HOST_TEST_NODE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_standard_readers.mjs" --shard
                    "${WORKERLET_STANDARD_READER_SHARD}" --reference-from-env 1 --openssl
                    "${WORKERLET_TEST_OPENSSL_EXECUTABLE}")
            endforeach()
            workerlet_register_test(websocket_crypto_reference TIMEOUT 120 LABELS
                "host;websocket;crypto;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_crypto.mjs" --reference-from-env 1)
            workerlet_register_test(websocket_owner_lifecycle_reference TIMEOUT 120 LABELS
                "host;websocket;lifecycle;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_owner_lifecycle.mjs"
                --reference-from-env 1)
            workerlet_register_test(websocket_frame_boundaries_reference TIMEOUT 120 LABELS
                "host;websocket;framing;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_frame_boundaries.mjs"
                --reference-from-env 1)
        endif()
        workerlet_register_test(websocket_frame_contract_controls TIMEOUT 30 LABELS
            "host;websocket;framing;contract" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_frame_contract.mjs")
        foreach(WORKERLET_INTEROP_MODE IN LISTS WORKERLET_WS_COMPAT_MODES)
            if(WORKERLET_INTEROP_MODE STREQUAL "reference")
                set(WORKERLET_INTEROP_BACKEND_ARGS --reference-from-env 1)
            else()
                set(WORKERLET_INTEROP_BACKEND_ARGS --host $<TARGET_FILE:workerlet> --worker
                    $<TARGET_FILE:workerlet-core> --mode "${WORKERLET_INTEROP_MODE}")
            endif()
            workerlet_register_test("websocket_interop_${WORKERLET_INTEROP_MODE}" TIMEOUT 120 LABELS
                "host;websocket;independent-client;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_interop.mjs"
                ${WORKERLET_INTEROP_BACKEND_ARGS} ${WORKERLET_WS_INTEROP_PYTHON_ARGS})
        endforeach()
        set(WORKERLET_FANOUT_NODE_ARGS)
        if(WORKERLET_WS_INTEROP_NODE_PACKAGE)
            list(APPEND WORKERLET_FANOUT_NODE_ARGS --node-package "${WORKERLET_WS_INTEROP_NODE_PACKAGE}")
        endif()
        foreach(WORKERLET_FANOUT_MODE IN LISTS WORKERLET_WS_COMPAT_MODES)
            if(WORKERLET_FANOUT_MODE STREQUAL "reference")
                set(WORKERLET_FANOUT_BACKEND_ARGS --reference-from-env 1)
            else()
                set(WORKERLET_FANOUT_BACKEND_ARGS --host $<TARGET_FILE:workerlet> --worker
                    $<TARGET_FILE:workerlet-core> --mode "${WORKERLET_FANOUT_MODE}")
            endif()
            workerlet_register_test("workerd_fanout_${WORKERLET_FANOUT_MODE}" TIMEOUT 120 LABELS
                "host;websocket;multiworker;reference-gate" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_fanout.mjs"
                ${WORKERLET_FANOUT_BACKEND_ARGS} ${WORKERLET_FANOUT_NODE_ARGS})
        endforeach()
        foreach(WORKERLET_ENCODING_MODE IN LISTS WORKERLET_CORE_MANAGED_MODES)
            workerlet_register_test("gb18030_compatibility_${WORKERLET_ENCODING_MODE}" TIMEOUT 60 LABELS
                "host;encoding;compatibility" COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gb18030_compatibility.mjs"
                $<TARGET_FILE:workerlet> $<TARGET_FILE:workerlet-core> "${WORKERLET_ENCODING_MODE}")
        endforeach()
        workerlet_register_test(websocket_platform_matrix TIMEOUT 40 LABELS
            "host;websocket;platform;registration" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_platform_matrix.mjs" --ctest
            "${CMAKE_CTEST_COMMAND}" --build-dir "${CMAKE_BINARY_DIR}" --system "${CMAKE_SYSTEM_NAME}")
        workerlet_register_test(websocket_platform_matrix_controls TIMEOUT 60 LABELS
            "host;websocket;platform;registration" ENVIRONMENT
            "WORKERLET_PLATFORM_TEST_CTEST=${CMAKE_CTEST_COMMAND}" COMMAND "${WORKERLET_HOST_TEST_NODE}"
            --test "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_platform_matrix_contract.mjs")
        if(CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin|Windows)$")
            workerlet_register_test(workerd_ws_gate_controls COMMAND "${WORKERLET_HOST_TEST_NODE}"
                --test "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_reference_gate.mjs")
            workerlet_register_test(workerd_ws_gate_archive_controls COMMAND
                "${WORKERLET_HOST_TEST_NODE}" --test
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_reference_gate.mjs")
            workerlet_register_test(workerd_ws_gate_extension_controls COMMAND
                "${WORKERLET_HOST_TEST_NODE}" --test
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_reference_gate.mjs")
            workerlet_register_test(workerd_ws_gate_support_controls COMMAND
                "${WORKERLET_HOST_TEST_NODE}" --test
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_outbound_contract.mjs"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_response_contract.mjs"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_websocket_interop_contract.mjs"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_fanout_contract.mjs"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_workerd_frame_contract.mjs")
            set(WORKERLET_WORKERD_CONTROL_TESTS workerd_ws_gate_controls
                workerd_ws_gate_archive_controls workerd_ws_gate_extension_controls
                workerd_ws_gate_support_controls)
            set_tests_properties(${WORKERLET_WORKERD_CONTROL_TESTS} PROPERTIES TIMEOUT 120 LABELS
                "host;websocket;reference-gate" RESOURCE_LOCK workerd_ws_gate_controls ENVIRONMENT
                "WORKERLET_FANOUT_TEST_HOST=$<TARGET_FILE:workerlet>;WORKERLET_FANOUT_TEST_WORKER=$<TARGET_FILE:workerlet-core>")
            if(WORKERLET_WS_INTEROP_PYTHON AND WORKERLET_WS_INTEROP_NODE_PACKAGE)
                set_tests_properties(${WORKERLET_WORKERD_CONTROL_TESTS} PROPERTIES ENVIRONMENT
                    "WORKERLET_WS_INTEROP_PYTHON=${WORKERLET_WS_INTEROP_PYTHON};WORKERLET_WS_INTEROP_NODE_PACKAGE=${WORKERLET_WS_INTEROP_NODE_PACKAGE};WORKERLET_FANOUT_TEST_HOST=$<TARGET_FILE:workerlet>;WORKERLET_FANOUT_TEST_WORKER=$<TARGET_FILE:workerlet-core>")
            endif()
            set_property(TEST workerd_ws_gate_controls APPEND PROPERTY ENVIRONMENT
                "WORKERLET_WS_GATE_CONTROL_SHARD=primary")
            set_property(TEST workerd_ws_gate_archive_controls APPEND PROPERTY ENVIRONMENT
                "WORKERLET_WS_GATE_CONTROL_SHARD=archives")
            set_property(TEST workerd_ws_gate_extension_controls APPEND PROPERTY ENVIRONMENT
                "WORKERLET_WS_GATE_CONTROL_SHARD=extensions")
        endif()
    endif()
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/docs/data/txiki-upgrade-baseline.json"
        WORKERLET_TEST_BUILD_IDENTITY_JSON)
    string(JSON WORKERLET_TEST_EXPECTED_QUICKJS_COMMIT ERROR_VARIABLE
        WORKERLET_TEST_BUILD_IDENTITY_JSON_ERROR GET "${WORKERLET_TEST_BUILD_IDENTITY_JSON}" quickjs
        commit)
    if(NOT WORKERLET_TEST_BUILD_IDENTITY_JSON_ERROR STREQUAL "NOTFOUND" OR NOT
        WORKERLET_TEST_EXPECTED_QUICKJS_COMMIT MATCHES "^[0-9a-f]+$")
        message(FATAL_ERROR "test build-identity manifest has no valid quickjs.commit")
    endif()
    string(LENGTH "${WORKERLET_TEST_EXPECTED_QUICKJS_COMMIT}" WORKERLET_TEST_EXPECTED_QUICKJS_COMMIT_LENGTH)
    if(NOT WORKERLET_TEST_EXPECTED_QUICKJS_COMMIT_LENGTH EQUAL 40)
        message(FATAL_ERROR "test build-identity quickjs.commit must be 40 lowercase hex")
    endif()
    workerlet_add_cc_test(test-build-identity CXX_STD 20 SOURCES tests/test_build_identity.cc LIBS
        workerlet_runtime OpenSSL::Crypto DEFS
        "WORKERLET_TEST_EXPECTED_QUICKJS_COMMIT=\"${WORKERLET_TEST_EXPECTED_QUICKJS_COMMIT}\"")
    workerlet_register_test(runtime_build_identity COMMAND test-build-identity)
    if(WORKERLET_BUILD_WORKER)
        if(NOT TARGET workerlet-compile)
            message(FATAL_ERROR "M0.2 requires the first-party workerlet-compile "
                "target when WORKERLET_BUILD_WORKER=ON")
        endif()
        workerlet_register_test(runtime_worker_compiler_identity_matches COMMAND test-build-identity
            "$<TARGET_FILE:workerlet-core>" "$<TARGET_FILE:workerlet-compile>")
    endif()
    if(WORKERLET_ENABLE_ASAN OR WORKERLET_ENABLE_UBSAN OR WORKERLET_ENABLE_TSAN)
        workerlet_register_test(host_sanitizer_instrumentation LABELS "host;security;sanitizer" COMMAND
            "${CMAKE_COMMAND}" "-DWORKERLET_COMPILE_COMMANDS=${CMAKE_BINARY_DIR}/compile_commands.json"
            "-DWORKERLET_NODE_EXECUTABLE=${WORKERLET_HOST_TEST_NODE}"
            "-DWORKERLET_VENDOR_ROOT=${WORKERLET_TXIKI_OVERLAY}"
            "-DWORKERLET_WORKER_WRITER_FIXTURE=$<TARGET_EXISTS:test-worker-writer-fixture>"
            "-DWORKERLET_WORKER_TIMEOUT_WRITER_FIXTURE=$<TARGET_EXISTS:test-worker-timeout-writer-fixture>"
            "-DWORKERLET_EXPECT_ASAN=${WORKERLET_ENABLE_ASAN}"
            "-DWORKERLET_EXPECT_UBSAN=${WORKERLET_ENABLE_UBSAN}"
            "-DWORKERLET_EXPECT_TSAN=${WORKERLET_ENABLE_TSAN}"
            "-DWORKERLET_EXPECT_FUZZERS=${WORKERLET_BUILD_FUZZERS}" -P
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/TestHostSanitizerInstrumentation.cmake")
    endif()
    workerlet_register_test(host_sanitizer_audit_controls TIMEOUT 30 ENVIRONMENT
        "WORKERLET_SANITIZER_AUDIT_CMAKE=${CMAKE_COMMAND}" COMMAND "${WORKERLET_HOST_TEST_NODE}" --test
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_host_sanitizers.mjs")
endif()
if(TARGET workerlet_host_core)
    workerlet_add_cc_test(test-host-channel-ledger CXX_STD 20 SOURCES tests/test_host_channel_ledger.cc
        LIBS workerlet_host_core OpenSSL::Crypto workerlet_jansson INCLUDES src/host)
    workerlet_register_test(host_channel_ledger COMMAND test-host-channel-ledger)
    workerlet_add_cc_test(test-host-channel-budget CXX_STD 20 SOURCES tests/test_host_channel_budget.cc
        LIBS workerlet_host_core)
    workerlet_register_test(host_channel_budget TIMEOUT 30 LABELS "host;websocket;capacity;metrics"
        COMMAND test-host-channel-budget)
endif()
if(TARGET workerlet_host_core AND Boost_FOUND)
    workerlet_add_cc_test(test-host-websocket-session CXX_STD 20 SOURCES
        tests/test_host_websocket_session.cc LIBS workerlet_host_core Boost::system)
    workerlet_register_test(host_websocket_session_lifecycle TIMEOUT 15 LABELS
        "host;websocket;lifecycle" COMMAND test-host-websocket-session)
    workerlet_add_cc_test(test-host-dns-dialer CXX_STD 20 SOURCES tests/test_host_dns_dialer.cc LIBS
        workerlet_host_core Boost::system OpenSSL::SSL OpenSSL::Crypto)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_definitions(test-host-dns-dialer PRIVATE WORKERLET_TEST_WRAP_CONNECT=1)
        target_link_options(test-host-dns-dialer PRIVATE "LINKER:--wrap=connect")
    endif()
    workerlet_register_test(host_dns_dialer_lifecycle TIMEOUT 30 LABELS "host;websocket;lifecycle"
        COMMAND test-host-dns-dialer)
    workerlet_register_test(host_dns_reserved_invalid TIMEOUT 30 LABELS "host;websocket;lifecycle"
        COMMAND test-host-dns-dialer --reserved-invalid)
    set_tests_properties(host_dns_dialer_lifecycle host_dns_reserved_invalid PROPERTIES ENVIRONMENT
        "LOCALDOMAIN=search.workerlet.test;RES_OPTIONS=ndots:5")
    if(TARGET workerlet-core)
        workerlet_add_cc_test(test-host-channel-lifecycle CXX_STD 20 SOURCES
            tests/test_host_channel_lifecycle.cc LIBS workerlet_host_core Boost::system DEPENDS
            workerlet-core)
        workerlet_register_test(host_channel_generation_lifecycle TIMEOUT 45 LABELS
            "host;websocket;lifecycle" COMMAND test-host-channel-lifecycle $<TARGET_FILE:workerlet-core>)
    endif()
endif()
if(WORKERLET_BUILD_WORKER)
    if(TARGET workerlet_host_core)
        workerlet_add_cc_test(test-host-worker-executor NO_MAYBE_UNINIT CXX_STD 20 SOURCES
            tests/test_host_worker_executor.cc LIBS workerlet_runtime workerlet_host_core Boost::system
            workerlet_jansson OpenSSL::Crypto DEPENDS workerlet-core)
        workerlet_register_test(host_worker_executor_contract TIMEOUT 40 COMMAND
            test-host-worker-executor $<TARGET_FILE:workerlet-core>)
        workerlet_add_cc_test(test-inspector-preflush-shutdown NO_MAYBE_UNINIT CXX_STD 20 SOURCES
            tests/test_inspector_preflush_shutdown.cc LIBS workerlet_runtime workerlet_host_core
            Boost::system workerlet_jansson OpenSSL::Crypto)
        if(WORKERLET_ENABLE_DEBUGGER)
            workerlet_register_test(inspector_preflush_shutdown COMMAND test-inspector-preflush-shutdown
                --worker $<TARGET_FILE:workerlet-core>)
        else()
            workerlet_register_test(inspector_preflush_shutdown COMMAND test-inspector-preflush-shutdown)
        endif()
        set_tests_properties(inspector_preflush_shutdown PROPERTIES TIMEOUT 60 LABELS
            "host;debugger;protocol;lifecycle;regression")
        workerlet_add_cc_test(test-module-worker-entry-ctx NO_MAYBE_UNINIT CXX_STD 20 SOURCES
            tests/test_module_worker_entry_ctx.cc LIBS workerlet_runtime workerlet_host_core
            Boost::system workerlet_jansson OpenSSL::Crypto)
        workerlet_register_test(module_worker_entry_ctx TIMEOUT 60 LABELS
            "host;worker;module-worker;contract" COMMAND test-module-worker-entry-ctx
            $<TARGET_FILE:workerlet-core>)
        workerlet_add_cc_test(test-module-worker-host-lifecycle NO_MAYBE_UNINIT CXX_STD 20 SOURCES
            tests/test_module_worker_host_lifecycle.cc LIBS workerlet_runtime workerlet_host_core
            Boost::system workerlet_jansson OpenSSL::Crypto)
        if(WORKERLET_ENABLE_DEBUGGER)
            workerlet_register_test(module_worker_host_lifecycle COMMAND
                test-module-worker-host-lifecycle $<TARGET_FILE:workerlet-core> --with-inspector)
        else()
            workerlet_register_test(module_worker_host_lifecycle COMMAND
                test-module-worker-host-lifecycle $<TARGET_FILE:workerlet-core>)
        endif()
        set_tests_properties(module_worker_host_lifecycle PROPERTIES TIMEOUT 60 LABELS
            "host;worker;module-worker;lifecycle;regression")
        workerlet_add_cc_test(test-inspector-service-security CXX_STD 20 SOURCES
            tests/test_inspector_service_security.cc LIBS workerlet_host_core workerlet_runtime
            Boost::system workerlet_jansson OpenSSL::Crypto)
        workerlet_register_test(inspector_service_security TIMEOUT 15 LABELS
            "host;debugger;security;unit;regression" COMMAND test-inspector-service-security)
        if(WORKERLET_HOST_TEST_NODE)
            set(WORKERLET_HOST_QUALIFICATION_WPT_ARGS)
            if(WORKERLET_WPT_ROOT)
                list(APPEND WORKERLET_HOST_QUALIFICATION_WPT_ARGS --wpt-root "${WORKERLET_WPT_ROOT}")
            endif()
            workerlet_register_test(host_qualification_matrix TIMEOUT 60 LABELS "host;registration"
                COMMAND "${WORKERLET_HOST_TEST_NODE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_host_qualification_matrix.mjs" --ctest
                "${CMAKE_CTEST_COMMAND}" --build "${CMAKE_BINARY_DIR}" --source
                "${CMAKE_CURRENT_SOURCE_DIR}" --system "${CMAKE_SYSTEM_NAME}" --host
                $<TARGET_FILE:workerlet> --worker $<TARGET_FILE:workerlet-core> --node
                "${WORKERLET_HOST_TEST_NODE}" --build-node "${WORKERLET_NODE_EXECUTABLE}" --tsan
                "$<BOOL:${WORKERLET_ENABLE_TSAN}>" ${WORKERLET_HOST_QUALIFICATION_WPT_ARGS})
            workerlet_register_test(host_qualification_matrix_controls TIMEOUT 90 LABELS
                "host;registration;contract" ENVIRONMENT
                "WORKERLET_HOST_QUALIFICATION_CTEST=${CMAKE_CTEST_COMMAND}" COMMAND
                "${WORKERLET_HOST_TEST_NODE}" --test
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_host_qualification_contract.mjs")
        endif()
        workerlet_add_cc_test(test-host-worker-supervisor CXX_STD 20 SOURCES
            tests/test_host_worker_supervisor.cc LIBS workerlet_runtime workerlet_host_core
            workerlet_jansson OpenSSL::Crypto)
        foreach(WORKERLET_SUPERVISOR_CASE IN ITEMS local local-no-external external destructor)
            string(REPLACE "-" "_" WORKERLET_SUPERVISOR_SUFFIX "${WORKERLET_SUPERVISOR_CASE}")
            workerlet_register_test("host_worker_supervisor_${WORKERLET_SUPERVISOR_SUFFIX}" TIMEOUT 10
                LABELS "host;lifecycle" COMMAND test-host-worker-supervisor
                "${WORKERLET_SUPERVISOR_CASE}")
        endforeach()
        workerlet_add_cc_test(test-host-worker-supervisor-ownership CXX_STD 20 SOURCES
            tests/test_host_worker_supervisor_ownership.cc LIBS workerlet_runtime workerlet_host_core
            workerlet_jansson OpenSSL::Crypto DEPENDS workerlet-core)
        if(Boost_FOUND AND NOT WIN32)
            target_link_libraries(test-host-worker-supervisor-ownership PRIVATE Boost::system)
            if(WORKERLET_STRICT_WARNINGS AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
                target_compile_options(test-host-worker-supervisor-ownership PRIVATE
                    -Wno-maybe-uninitialized)
            endif()
        endif()
        foreach(WORKERLET_SUPERVISOR_CASE IN ITEMS pool-lease executor-lease stale-pool stop-local
            stop-external active-probe exit-notifier)
            string(REPLACE "-" "_" WORKERLET_SUPERVISOR_SUFFIX "${WORKERLET_SUPERVISOR_CASE}")
            workerlet_register_test("host_worker_supervisor_${WORKERLET_SUPERVISOR_SUFFIX}" TIMEOUT 40
                LABELS "host;lifecycle" COMMAND test-host-worker-supervisor-ownership
                $<TARGET_FILE:workerlet-core> "${WORKERLET_SUPERVISOR_CASE}")
        endforeach()
        workerlet_add_cc_test(test-host-generation-pool CXX_STD 20 SOURCES
            tests/test_host_generation_pool.cc LIBS workerlet_runtime workerlet_host_core
            workerlet_jansson OpenSSL::Crypto DEPENDS workerlet-core)
        workerlet_register_test(host_generation_pool_contract TIMEOUT 90 COMMAND
            test-host-generation-pool $<TARGET_FILE:workerlet-core>)
        workerlet_register_test(host_generation_pool_portable_contract TIMEOUT 40 LABELS
            "host;managed;lifecycle" COMMAND test-host-generation-pool $<TARGET_FILE:workerlet-core>
            --portable)
        if(NOT CMAKE_SYSTEM_NAME MATCHES "^(Linux|Windows)$")
            set_tests_properties(host_generation_pool_contract PROPERTIES SKIP_RETURN_CODE 77)
        endif()
        workerlet_register_test(host_generation_reclamation_idle TIMEOUT 20 LABELS "host;lifecycle"
            COMMAND test-host-generation-pool $<TARGET_FILE:workerlet-core> --reclamation)
        workerlet_register_test(host_generation_replacement_observer_drain TIMEOUT 30 LABELS
            "host;lifecycle" COMMAND test-host-generation-pool $<TARGET_FILE:workerlet-core>
            --observer-drain)
        workerlet_register_test(host_generation_quarantine_callback_lock COMMAND
            test-host-generation-pool $<TARGET_FILE:workerlet-core> --quarantine-lock)
        workerlet_register_test(host_generation_retired_exit_barrier COMMAND test-host-generation-pool
            $<TARGET_FILE:workerlet-core> --retired-exit)
        set_tests_properties(host_generation_quarantine_callback_lock
            host_generation_retired_exit_barrier PROPERTIES TIMEOUT 40 LABELS "host;lifecycle")
        if(Boost_FOUND)
            target_link_libraries(test-host-generation-pool PRIVATE Boost::system)
            if(WORKERLET_STRICT_WARNINGS AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
                target_compile_options(test-host-generation-pool PRIVATE -Wno-maybe-uninitialized)
            endif()
            workerlet_add_cc_test(test-host-process-observation NO_MAYBE_UNINIT CXX_STD 20 SOURCES
                tests/test_host_process_observation.cc LIBS workerlet_runtime workerlet_host_core
                Boost::system workerlet_jansson OpenSSL::Crypto DEPENDS workerlet-core)
            foreach(WORKERLET_PROCESS_CASE IN ITEMS publication replacement)
                workerlet_register_test("host_process_observation_${WORKERLET_PROCESS_CASE}" TIMEOUT 45
                    LABELS "host;lifecycle" COMMAND test-host-process-observation
                    "${WORKERLET_PROCESS_CASE}" $<TARGET_FILE:workerlet-core>)
            endforeach()
        endif()
        workerlet_add_cc_test(test-host-generation-adoption NO_MAYBE_UNINIT CXX_STD 20 SOURCES
            tests/test_host_generation_adoption.cc LIBS workerlet_runtime workerlet_host_core
            Boost::system workerlet_jansson OpenSSL::Crypto DEPENDS workerlet-core)
        foreach(WORKERLET_ADOPTION_CASE IN ITEMS null-first null-middle null-last count zero identity
            policy factory success)
            string(REPLACE "-" "_" WORKERLET_ADOPTION_TEST "${WORKERLET_ADOPTION_CASE}")
            workerlet_register_test("host_generation_adoption_${WORKERLET_ADOPTION_TEST}" TIMEOUT 20
                LABELS "host;lifecycle" COMMAND test-host-generation-adoption
                "${WORKERLET_ADOPTION_CASE}" $<TARGET_FILE:workerlet-core>)
        endforeach()
    endif()
    if(Boost_FOUND)
        workerlet_add_cc_test(test-host-routing-snapshot CXX_STD 20 SOURCES
            tests/test_host_routing_snapshot.cc LIBS workerlet_runtime workerlet_host_core Boost::system
            workerlet_jansson OpenSSL::Crypto DEPENDS workerlet-core)
        workerlet_register_test(host_routing_snapshot_contract TIMEOUT 90 COMMAND
            test-host-routing-snapshot $<TARGET_FILE:workerlet-core>)
        workerlet_add_cc_test(test-host-managed-listener CXX_STD 20 SOURCES
            tests/test_host_managed_listener.cc LIBS workerlet_runtime workerlet_host_core Boost::system
            workerlet_jansson OpenSSL::Crypto DEPENDS workerlet-core)
        if(WIN32)
            target_link_libraries(test-host-managed-listener PRIVATE ws2_32)
        endif()
        if(CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin|Windows)$")
            workerlet_register_test(host_managed_listener_contract TIMEOUT 90 COMMAND
                test-host-managed-listener $<TARGET_FILE:workerlet-core>)
            workerlet_register_test(host_managed_listener_ipv6 TIMEOUT 30 SKIP_RETURN_CODE 77 COMMAND
                test-host-managed-listener $<TARGET_FILE:workerlet-core> ipv6)
        endif()
        workerlet_add_cc_test(test-host-elastic-pool CXX_STD 20 SOURCES tests/test_host_elastic_pool.cc
            LIBS workerlet_runtime workerlet_host_core Boost::system workerlet_jansson OpenSSL::Crypto
            DEPENDS workerlet-core)
        if(WIN32)
            target_link_libraries(test-host-elastic-pool PRIVATE ws2_32)
        endif()
        if(CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin|Windows)$")
            foreach(WORKERLET_ELASTIC_CASE IN ITEMS scale_to_zero_burst_and_reclaim
                active_stream_and_ws_protected cold_start_permit_refusal
                cold_start_retry_after_spawn_failure drain_during_worker_start
                drain_during_slot_admission ws_upgrade_pumps_parked_queue two_tier_reaping_slot_transfer
                dispatch_lease_blocks_eviction floor_recovery_after_scale_out_failure
                floor_recovery_after_admission_refusal floor_recovery_stops_at_quarantine
                exit_observer_during_floor_replacement leased_begin_after_exit direct_begin_after_exit
                health_recycle_returns_elastic_slot http_selection_skips_full_worker
                dispatch_handoff_blocks_eviction health_replacement_reaping_budget
                reaping_budget_bounds_async_handoff recovery_jitter_and_permit_refusal_backoff)
                workerlet_register_test("host_elastic_pool_${WORKERLET_ELASTIC_CASE}" TIMEOUT 90 LABELS
                    "host;managed;lifecycle" COMMAND test-host-elastic-pool
                    $<TARGET_FILE:workerlet-core> "${WORKERLET_ELASTIC_CASE}")
            endforeach()
            if(NOT WIN32)
                workerlet_register_test(host_elastic_pool_cold_cycles_release_descriptors TIMEOUT 30
                    LABELS "host;managed;lifecycle" COMMAND test-host-elastic-pool
                    $<TARGET_FILE:workerlet-core> cold_cycles_release_descriptors)
                workerlet_register_test(host_elastic_pool_disk_backed_generation_tamper_fails TIMEOUT 90
                    LABELS "host;managed;lifecycle" COMMAND test-host-elastic-pool
                    $<TARGET_FILE:workerlet-core> disk_backed_generation_tamper_fails)
            endif()
        endif()
        workerlet_add_cc_test(test-host-eviction-coordinator CXX_STD 20 SOURCES
            tests/test_host_eviction_coordinator.cc LIBS workerlet_runtime workerlet_host_core
            Boost::system workerlet_jansson OpenSSL::Crypto DEPENDS workerlet-core)
        if(WIN32)
            target_link_libraries(test-host-eviction-coordinator PRIVATE ws2_32 advapi32)
        endif()
        if(CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin|Windows)$")
            foreach(WORKERLET_EVICTION_CASE IN ITEMS phase1_overshare_protects_small_tenant
                phase2_global_lru_and_min_residency watermark_protected_overshare watermark_within_share
                slot_protected_overshare slot_within_share deploy_with_protected_sibling
                deploy_at_tenant_memory_limit tenant_memory_recovers_without_global_budget
                shrink_to_floor_returns_elastic_slot overlapping_tenant_warmups
                draining_generation_counted_in_memory active_retiring_worker_counted_in_soft_watermark
                on_demand_watermark_counts_previous_victim tenant_quota_swap_and_rejections
                three_surface_reason_parity admin_deploy_tenant_and_persistence)
                workerlet_register_test("host_eviction_${WORKERLET_EVICTION_CASE}" TIMEOUT 90 LABELS
                    "host;managed;lifecycle" COMMAND test-host-eviction-coordinator
                    $<TARGET_FILE:workerlet-core> "${WORKERLET_EVICTION_CASE}")
            endforeach()
            workerlet_register_test(host_eviction_real_strict_sandbox_memory_sampler TIMEOUT 60 LABELS
                "host;managed;lifecycle;sandbox" COMMAND test-host-eviction-coordinator
                $<TARGET_FILE:workerlet-core> real_strict_sandbox_memory_sampler)
            if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
                workerlet_register_test(host_eviction_real_cgroup_memory_current TIMEOUT 90 LABELS
                    "host;managed;lifecycle;sandbox" SKIP_RETURN_CODE 77 COMMAND
                    test-host-eviction-coordinator $<TARGET_FILE:workerlet-core>
                    real_cgroup_memory_current)
            endif()
        endif()
    endif()
endif()
