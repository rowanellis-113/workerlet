# Shared CMake test helpers for workerlet (Stage 7.4.1 S-01).
# Centralizes compiler warning/sanitizer enforcement and CTest registration.

find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(WORKERLET_PYTHON3_EXECUTABLE "${Python3_EXECUTABLE}")
find_program(WORKERLET_NODE_EXECUTABLE NAMES node REQUIRED)
set(WORKERLET_HOST_TEST_NODE "${WORKERLET_NODE_EXECUTABLE}")
find_program(WORKERLET_TEST_OPENSSL_EXECUTABLE NAMES openssl)

if(WORKERLET_WPT_ROOT)
    file(TO_CMAKE_PATH "${WORKERLET_WPT_ROOT}" WORKERLET_WPT_ROOT)
    string(REGEX REPLACE "/+$" "" WORKERLET_WPT_ROOT "${WORKERLET_WPT_ROOT}")
endif()

if(NOT TARGET workerlet_jansson)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/vendor/jansson")
    target_link_libraries(workerlet_jansson PRIVATE workerlet_sanitizers)
endif()

include_directories("${CMAKE_CURRENT_SOURCE_DIR}/src")

function(workerlet_add_cc_test target)
    cmake_parse_arguments(ARG
        "UNINSTRUMENTED;CXX_C99;NO_MAYBE_UNINIT"
        "CXX_STD;C_STD"
        "SOURCES;LIBS;INCLUDES;DEFS;COMPILE_OPTS;LINK_OPTS;DEPENDS"
        ${ARGN})
    if(NOT ARG_SOURCES)
        message(FATAL_ERROR "workerlet_add_cc_test(${target}): SOURCES required")
    endif()
    add_executable("${target}" ${ARG_SOURCES})
    set(_first_party_includes
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${WORKERLET_GENERATED_DIR}")
    set(_system_includes "")
    foreach(_inc IN LISTS ARG_INCLUDES)
        if(_inc MATCHES "(^|/)vendor(-overlay)?(/|$)|txiki-build")
            list(APPEND _system_includes "${_inc}")
        else()
            list(APPEND _first_party_includes "${_inc}")
        endif()
    endforeach()
    target_include_directories("${target}" PRIVATE ${_first_party_includes})
    if(_system_includes)
        target_include_directories("${target}" SYSTEM PRIVATE ${_system_includes})
    endif()
    if(ARG_CXX_STD)
        set_target_properties("${target}" PROPERTIES
            CXX_STANDARD "${ARG_CXX_STD}"
            CXX_STANDARD_REQUIRED ON
            CXX_EXTENSIONS OFF)
    endif()
    if(ARG_C_STD)
        set_target_properties("${target}" PROPERTIES
            C_STANDARD "${ARG_C_STD}"
            C_STANDARD_REQUIRED ON
            C_EXTENSIONS OFF)
    endif()
    if(ARG_DEFS)
        target_compile_definitions("${target}" PRIVATE ${ARG_DEFS})
    endif()
    if(ARG_COMPILE_OPTS)
        target_compile_options("${target}" PRIVATE ${ARG_COMPILE_OPTS})
    endif()
    if(ARG_LINK_OPTS)
        target_link_options("${target}" PRIVATE ${ARG_LINK_OPTS})
    endif()
    if(ARG_LIBS)
        target_link_libraries("${target}" PRIVATE ${ARG_LIBS})
        foreach(_lib IN LISTS ARG_LIBS)
            if(TARGET "${_lib}" AND _lib MATCHES "^(tjs|websockets|miniz|qjs|uv_a)$")
                set_property(TARGET "${_lib}" PROPERTY SYSTEM TRUE)
            endif()
        endforeach()
    endif()
    target_link_libraries("${target}" PRIVATE workerlet_warnings)
    if(ARG_CXX_C99)
        target_link_libraries("${target}" PRIVATE workerlet_warnings_cxx_c99)
    endif()
    if(ARG_NO_MAYBE_UNINIT)
        target_link_libraries("${target}" PRIVATE workerlet_warnings_no_maybe_uninit)
    endif()
    if(NOT ARG_UNINSTRUMENTED)
        target_link_libraries("${target}" PRIVATE workerlet_sanitizers)
    endif()
    if(ARG_DEPENDS)
        add_dependencies("${target}" ${ARG_DEPENDS})
    endif()
endfunction()

function(workerlet_add_binding_test name source)
    workerlet_add_cc_test("${name}"
        CXX_STD 20
        SOURCES "${source}"
        LIBS workerlet_host_core)
endfunction()

function(workerlet_register_test name)
    cmake_parse_arguments(ARG
        "RUN_SERIAL"
        "TIMEOUT;SKIP_RETURN_CODE;FIXTURES_SETUP;FIXTURES_REQUIRED"
        "LABELS;ENVIRONMENT;DEPENDS;COMMAND"
        ${ARGN})
    if(NOT ARG_COMMAND)
        message(FATAL_ERROR "workerlet_register_test(${name}): COMMAND required")
    endif()
    add_test(NAME "${name}" COMMAND ${ARG_COMMAND})
    if(DEFINED ARG_TIMEOUT)
        if(NOT ARG_TIMEOUT MATCHES "^[0-9]+$")
            message(FATAL_ERROR "workerlet_register_test(${name}): TIMEOUT must be a non-negative integer, got '${ARG_TIMEOUT}'")
        endif()
        set_tests_properties("${name}" PROPERTIES TIMEOUT "${ARG_TIMEOUT}")
    endif()
    if(ARG_LABELS)
        set_tests_properties("${name}" PROPERTIES LABELS "${ARG_LABELS}")
    endif()
    if(DEFINED ARG_SKIP_RETURN_CODE)
        if(NOT ARG_SKIP_RETURN_CODE MATCHES "^[0-9]+$")
            message(FATAL_ERROR "workerlet_register_test(${name}): SKIP_RETURN_CODE must be a non-negative integer, got '${ARG_SKIP_RETURN_CODE}'")
        endif()
        set_tests_properties("${name}" PROPERTIES SKIP_RETURN_CODE "${ARG_SKIP_RETURN_CODE}")
    endif()
    if(ARG_RUN_SERIAL)
        set_tests_properties("${name}" PROPERTIES RUN_SERIAL TRUE)
    endif()
    if(DEFINED ARG_FIXTURES_SETUP)
        set_tests_properties("${name}" PROPERTIES FIXTURES_SETUP "${ARG_FIXTURES_SETUP}")
    endif()
    if(DEFINED ARG_FIXTURES_REQUIRED)
        set_tests_properties("${name}" PROPERTIES FIXTURES_REQUIRED "${ARG_FIXTURES_REQUIRED}")
    endif()
    if(ARG_DEPENDS)
        set_tests_properties("${name}" PROPERTIES DEPENDS "${ARG_DEPENDS}")
    endif()
    if(ARG_ENVIRONMENT)
        set_tests_properties("${name}" PROPERTIES ENVIRONMENT "${ARG_ENVIRONMENT}")
    endif()
endfunction()

function(workerlet_add_fuzzer TARGET_NAME SOURCE_FILE CORPUS_NAME)
    add_executable("${TARGET_NAME}" "${SOURCE_FILE}" ${ARGN})
    target_include_directories("${TARGET_NAME}" PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${WORKERLET_GENERATED_DIR}")
    target_compile_options("${TARGET_NAME}" PRIVATE
        -O1
        -fsanitize=fuzzer,address,undefined
        -fno-omit-frame-pointer
        -fno-sanitize-recover=all)
    target_link_options("${TARGET_NAME}" PRIVATE
        -O1
        -fsanitize=fuzzer,address,undefined)
    target_link_libraries("${TARGET_NAME}" PRIVATE workerlet_warnings)
    set_target_properties("${TARGET_NAME}" PROPERTIES
        CXX_STANDARD 11
        CXX_STANDARD_REQUIRED ON)
    workerlet_register_test("${TARGET_NAME}_smoke"
        TIMEOUT 60
        LABELS "fuzz"
        COMMAND "${TARGET_NAME}"
            "${CMAKE_CURRENT_BINARY_DIR}/fuzz/corpus/${CORPUS_NAME}"
            -runs=10000
            -max_len=65536
            -timeout=2
            -rss_limit_mb=512
            -print_final_stats=1)
endfunction()
