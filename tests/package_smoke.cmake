cmake_minimum_required(VERSION 3.20)

# Package smoke test (remediation spec §12.4).
#
# The CI consumes the workerlet archive the way a customer would: extract into
# an EMPTY directory, then use ONLY package-internal paths to prove the
# shipped artifact works end to end:
#
#   1. compile a C and a C++ public-header sample against the packaged
#      config and exported workerlet::runtime target;
#   2. probe build-info.txt (version/commit/buildId/compatId shape) and
#      cross-check the packaged bytecode compiler's compatibility id;
#   3. start the packaged worker, load a bundle, complete a request and
#      shut down gracefully (both samples, C and C++);
#   4. start the packaged Host (when the build ships one), wait readiness,
#      send real HTTP requests, SIGTERM graceful exit — driven by the
#      existing node driver with the packaged binaries;
#   5. scan the package: no build-root absolute paths, no secret canaries,
#      no undeclared dynamic dependencies.
#
# Also verifies the shipped FILE-MANIFEST.txt hashes and that the SBOM is
# consistent with the source-pinned component identities and shipped files.
#
# Usage (script mode):
#   cmake -DWORKERLET_BUILD_DIR=... -DWORKERLET_WORK_DIR=<fresh dir>
#        -DWORKERLET_SOURCE_DIR=<repo root> -DWORKERLET_C_COMPILER=...
#        -DWORKERLET_CXX_COMPILER=...
#        -DWORKERLET_HOST_TARGET=ON|OFF -DWORKERLET_BUILD_BYTECODE_COMPILER=ON|OFF
#        -DWORKERLET_NODE_EXECUTABLE=<node> -DWORKERLET_HOST_FIXTURE=<repo file>
#        -DWORKERLET_SMOKE_SAMPLE_C=... -DWORKERLET_SMOKE_SAMPLE_CC=...
#        -P tests/package_smoke.cmake
#
# Depends on worker_package_contents (it must have produced the archive).

foreach(WORKERLET_SMOKE_REQUIRED
        WORKERLET_BUILD_DIR WORKERLET_WORK_DIR WORKERLET_SOURCE_DIR
        WORKERLET_C_COMPILER WORKERLET_CXX_COMPILER WORKERLET_HOST_TARGET WORKERLET_BUILD_BYTECODE_COMPILER
        WORKERLET_SMOKE_SYSTEM_NAME WORKERLET_SMOKE_BUILD_TYPE WORKERLET_SMOKE_GENERATOR
        WORKERLET_SMOKE_SAMPLE_C WORKERLET_SMOKE_SAMPLE_CC)
    if(NOT DEFINED ${WORKERLET_SMOKE_REQUIRED})
        message(FATAL_ERROR "package_smoke requires ${WORKERLET_SMOKE_REQUIRED}")
    endif()
endforeach()

if(NOT WORKERLET_HOST_TARGET)
    set(WORKERLET_SMOKE_HOST "OFF")
else()
    set(WORKERLET_SMOKE_HOST "ON")
endif()

file(REMOVE_RECURSE "${WORKERLET_WORK_DIR}")
file(MAKE_DIRECTORY "${WORKERLET_WORK_DIR}")

# ---- locate the newest workerlet archive ----------------------------------------
set(WORKERLET_SMOKE_ARCHIVE)
set(WORKERLET_SMOKE_NEWEST_MTIME -1)
# The Windows CPack generator produces a ZIP archive; POSIX builds a
# tar.gz. Accept whichever the platform produced.
file(GLOB WORKERLET_SMOKE_ALL_ARCHIVES
    "${WORKERLET_BUILD_DIR}/workerlet-*.tar.gz"
    "${WORKERLET_BUILD_DIR}/workerlet-*.zip")
if(NOT WORKERLET_SMOKE_ALL_ARCHIVES)
    message(FATAL_ERROR "no workerlet archive in ${WORKERLET_BUILD_DIR}")
endif()
foreach(archive IN LISTS WORKERLET_SMOKE_ALL_ARCHIVES)
    file(TIMESTAMP "${archive}" archive_mtime "%s" UTC)
    if(archive_mtime GREATER WORKERLET_SMOKE_NEWEST_MTIME)
        set(WORKERLET_SMOKE_NEWEST_MTIME "${archive_mtime}")
        set(WORKERLET_SMOKE_ARCHIVE "${archive}")
    endif()
endforeach()

set(WORKERLET_SMOKE_ROOT "${WORKERLET_WORK_DIR}/extracted")
file(ARCHIVE_EXTRACT
    INPUT "${WORKERLET_SMOKE_ARCHIVE}"
    DESTINATION "${WORKERLET_SMOKE_ROOT}")
file(GLOB WORKERLET_SMOKE_ENTRIES "${WORKERLET_SMOKE_ROOT}/*")
list(LENGTH WORKERLET_SMOKE_ENTRIES WORKERLET_SMOKE_ENTRY_COUNT)
set(WORKERLET_PACKAGE_ROOT "${WORKERLET_SMOKE_ROOT}")
if(WORKERLET_SMOKE_ENTRY_COUNT EQUAL 1)
    list(GET WORKERLET_SMOKE_ENTRIES 0 WORKERLET_SMOKE_SINGLE_ENTRY)
    if(IS_DIRECTORY "${WORKERLET_SMOKE_SINGLE_ENTRY}")
        set(WORKERLET_PACKAGE_ROOT "${WORKERLET_SMOKE_SINGLE_ENTRY}")
    endif()
endif()

get_filename_component(WORKERLET_SMOKE_ARCHIVE_NAME
    "${WORKERLET_SMOKE_ARCHIVE}" NAME)
message(STATUS "package smoke: ${WORKERLET_SMOKE_ARCHIVE_NAME} -> "
        "${WORKERLET_PACKAGE_ROOT}")

# ---- §12.4 step 2a/2b: complete manifest and SBOM identity ------------------
string(REGEX REPLACE "\\.(tar\\.gz|zip)$" "" WORKERLET_SMOKE_BASENAME
    "${WORKERLET_SMOKE_ARCHIVE_NAME}")
if(NOT DEFINED WORKERLET_PYTHON3_EXECUTABLE OR NOT WORKERLET_PYTHON3_EXECUTABLE)
    if(CMAKE_HOST_WIN32)
        find_program(WORKERLET_PYTHON3_EXECUTABLE NAMES python python3 REQUIRED)
    else()
        find_program(WORKERLET_PYTHON3_EXECUTABLE NAMES python3 python REQUIRED)
    endif()
endif()
execute_process(
    COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
        "${WORKERLET_SOURCE_DIR}/tools/package_sbom.py" validate
        --root "${WORKERLET_PACKAGE_ROOT}"
        --source "${WORKERLET_SOURCE_DIR}"
        --basename "${WORKERLET_SMOKE_BASENAME}"
        --print-asan-runtime
    RESULT_VARIABLE _sbom_val_rc
    OUTPUT_VARIABLE WORKERLET_PACKAGE_ASAN_RUNTIME
    ERROR_VARIABLE _sbom_val_err
    OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT _sbom_val_rc EQUAL 0)
    message(FATAL_ERROR "package metadata validation failed:\n${_sbom_val_err}")
endif()
file(STRINGS "${WORKERLET_PACKAGE_ROOT}/share/workerlet/FILE-MANIFEST.txt" _raw_manifest_lines)
set(WORKERLET_SMOKE_MANIFEST_ENTRIES)
foreach(_mline IN LISTS _raw_manifest_lines)
    if(NOT _mline STREQUAL "")
        string(REGEX REPLACE "\t.*$" "" _mrel "${_mline}")
        list(APPEND WORKERLET_SMOKE_MANIFEST_ENTRIES "${_mrel}")
    endif()
endforeach()
list(LENGTH WORKERLET_SMOKE_MANIFEST_ENTRIES WORKERLET_SMOKE_MANIFEST_COUNT)
if(WORKERLET_SMOKE_MANIFEST_COUNT LESS 10)
    message(FATAL_ERROR "FILE-MANIFEST.txt has only ${WORKERLET_SMOKE_MANIFEST_COUNT} entries")
endif()

# ---- §12.4 step 2c: build-info probe ----------------------------------------
set(WORKERLET_SMOKE_BUILD_INFO
    "${WORKERLET_PACKAGE_ROOT}/share/workerlet/build-info.txt")
if(NOT EXISTS "${WORKERLET_SMOKE_BUILD_INFO}")
    message(FATAL_ERROR "package is missing build-info.txt")
endif()
file(STRINGS "${WORKERLET_SMOKE_BUILD_INFO}" _raw_info_lines)
list(POP_FRONT _raw_info_lines _info_schema)
set(WORKERLET_SMOKE_INFO_LINES)
foreach(_iline IN LISTS _raw_info_lines)
    if(_iline MATCHES "^--- ")
        break()
    endif()
    list(APPEND WORKERLET_SMOKE_INFO_LINES "${_iline}")
endforeach()
set(WORKERLET_SMOKE_VERSION)
set(WORKERLET_SMOKE_COMMIT)
set(WORKERLET_SMOKE_BUILD_ID)
set(WORKERLET_SMOKE_COMPAT_ID)
foreach(info_line IN LISTS WORKERLET_SMOKE_INFO_LINES)
    if(info_line MATCHES "^version=(.+)$")
        set(WORKERLET_SMOKE_VERSION "${CMAKE_MATCH_1}")
    elseif(info_line MATCHES "^commit=([0-9a-f]+)$")
        set(WORKERLET_SMOKE_COMMIT "${CMAKE_MATCH_1}")
    elseif(info_line MATCHES "^buildId=sha256:([0-9a-f]+)$")
        set(WORKERLET_SMOKE_BUILD_ID "${CMAKE_MATCH_1}")
    elseif(info_line MATCHES "^compatibilityId=sha256:([0-9a-f]+)$")
        set(WORKERLET_SMOKE_COMPAT_ID "${CMAKE_MATCH_1}")
    endif()
endforeach()
# CMake's regex engine has no {n} quantifier, so the fixed widths are checked
# with explicit lengths (40-hex commit, 64-hex sha256 digests).
if(NOT WORKERLET_SMOKE_VERSION)
    message(FATAL_ERROR "build-info version=${WORKERLET_SMOKE_VERSION}")
endif()
string(LENGTH "${WORKERLET_SMOKE_COMMIT}" commit_len)
if(NOT commit_len EQUAL 40)
    message(FATAL_ERROR "build-info commit missing or not 40-hex: "
        "${WORKERLET_SMOKE_COMMIT}")
endif()
string(LENGTH "${WORKERLET_SMOKE_BUILD_ID}" build_id_len)
string(LENGTH "${WORKERLET_SMOKE_COMPAT_ID}" compat_id_len)
if(NOT build_id_len EQUAL 64 OR NOT compat_id_len EQUAL 64)
    message(FATAL_ERROR "build-info buildId/compatibilityId missing or "
        "malformed: buildId=${WORKERLET_SMOKE_BUILD_ID} "
        "compatId=${WORKERLET_SMOKE_COMPAT_ID}")
endif()

# Runtime checks use the relocated package with no compiler/runtime DLLs
# inherited from a Visual Studio developer PATH. Build subprocesses retain
# the selected toolchain environment; only executions below use this prefix.
set(WORKERLET_SMOKE_RUNTIME_ENV)
if(WIN32)
    file(TO_CMAKE_PATH "$ENV{SystemRoot}/System32" WORKERLET_SMOKE_SYSTEM32)
    set(WORKERLET_SMOKE_RUNTIME_ENV "${CMAKE_COMMAND}" -E env "PATH=${WORKERLET_SMOKE_SYSTEM32}")
endif()

# ---- §12.4 step 1+3: C and C++ samples --------------------------------------
set(WORKERLET_SMOKE_BUNDLE "${WORKERLET_WORK_DIR}/smoke-bundle.mjs")
file(WRITE "${WORKERLET_SMOKE_BUNDLE}"
    "export default {\n"
    "    async fetch(request) {\n"
    "        return new Response('package smoke ok', {\n"
    "            status: 200,\n"
    "            headers: { 'content-type': 'text/plain' },\n"
    "        });\n"
    "    },\n"
    "};\n")

if(WORKERLET_BUILD_BYTECODE_COMPILER)
    # The packaged bytecode compiler must agree with the packaged runtime's
    # compatibility identity: a mismatched compiler/runtime pair would emit
    # bytecode the shipped worker cannot load.
    execute_process(
        COMMAND ${WORKERLET_SMOKE_RUNTIME_ENV} "${WORKERLET_PACKAGE_ROOT}/bin/workerlet-compile"
            --print-compatibility-id
        RESULT_VARIABLE compat_probe_result
        OUTPUT_VARIABLE compat_probe_out
        ERROR_VARIABLE compat_probe_err)
    if(NOT compat_probe_result EQUAL 0)
        message(FATAL_ERROR "workerlet-compile --print-compatibility-id "
            "failed:\n${compat_probe_err}")
    endif()
    string(STRIP "${compat_probe_out}" compat_probe_id)
    if(NOT compat_probe_id STREQUAL "sha256:${WORKERLET_SMOKE_COMPAT_ID}")
        message(FATAL_ERROR "packaged compiler compatibility id ${compat_probe_id}"
            " != build-info compatibilityId sha256:${WORKERLET_SMOKE_COMPAT_ID}")
    endif()

    # Also prove the shipped bytecode compiler produces real, non-empty outputs
    # for the source bundle used by the worker round trips.
    execute_process(
        COMMAND ${WORKERLET_SMOKE_RUNTIME_ENV} "${WORKERLET_PACKAGE_ROOT}/bin/workerlet-compile"
            --source "${WORKERLET_SMOKE_BUNDLE}"
            --source-name "smoke.mjs"
            --application "package-smoke"
            --version "${WORKERLET_SMOKE_VERSION}"
            --key-id "smoke-key"
            --bytecode-out "${WORKERLET_WORK_DIR}/smoke.qjsb"
            --attestation-out "${WORKERLET_WORK_DIR}/smoke-bytecode.json"
            --signing-message-out "${WORKERLET_WORK_DIR}/smoke-message.bin"
        RESULT_VARIABLE compile_result
        OUTPUT_VARIABLE compile_out
        ERROR_VARIABLE compile_err)
    if(NOT compile_result EQUAL 0)
        message(FATAL_ERROR "packaged bytecode compiler failed:\n"
            "${compile_err}")
    endif()
    foreach(compiled_output
            "${WORKERLET_WORK_DIR}/smoke.qjsb"
            "${WORKERLET_WORK_DIR}/smoke-bytecode.json"
            "${WORKERLET_WORK_DIR}/smoke-message.bin")
        file(SIZE "${compiled_output}" compiled_size)
        if(compiled_size EQUAL 0)
            message(FATAL_ERROR "bytecode compiler produced an empty output: "
                "${compiled_output}")
        endif()
    endforeach()
endif()

set(WORKERLET_SMOKE_C_SAMPLE "${WORKERLET_WORK_DIR}/package_smoke_sample.c")
set(WORKERLET_SMOKE_CC_SAMPLE "${WORKERLET_WORK_DIR}/package_smoke_sample.cc")
file(COPY "${WORKERLET_SMOKE_SAMPLE_C}" DESTINATION "${WORKERLET_WORK_DIR}")
file(COPY "${WORKERLET_SMOKE_SAMPLE_CC}" DESTINATION "${WORKERLET_WORK_DIR}")
get_filename_component(WORKERLET_SMOKE_SAMPLE_C_NAME
    "${WORKERLET_SMOKE_SAMPLE_C}" NAME)
get_filename_component(WORKERLET_SMOKE_SAMPLE_CC_NAME
    "${WORKERLET_SMOKE_SAMPLE_CC}" NAME)

if(WIN32)
    set(WORKERLET_SMOKE_WORKER "${WORKERLET_PACKAGE_ROOT}/bin/workerlet-core.exe")
    set(WORKERLET_SMOKE_SAMPLES sample_c.exe sample_cpp.exe)
else()
    set(WORKERLET_SMOKE_WORKER "${WORKERLET_PACKAGE_ROOT}/bin/workerlet-core")
    set(WORKERLET_SMOKE_SAMPLES sample_c sample_cpp)
endif()

set(WORKERLET_CONSUMER_SOURCE "${WORKERLET_WORK_DIR}/consumer-source")
set(WORKERLET_CONSUMER_BUILD "${WORKERLET_WORK_DIR}/consumer-build")
file(MAKE_DIRECTORY "${WORKERLET_CONSUMER_SOURCE}")
file(COPY "${WORKERLET_SMOKE_SAMPLE_C}" "${WORKERLET_SMOKE_SAMPLE_CC}"
    DESTINATION "${WORKERLET_CONSUMER_SOURCE}")
file(COPY "${WORKERLET_SOURCE_DIR}/tests/package_consumer/"
    DESTINATION "${WORKERLET_CONSUMER_SOURCE}")
set(WORKERLET_CONSUMER_CONFIGURE
    "${CMAKE_COMMAND}" -S "${WORKERLET_CONSUMER_SOURCE}" -B "${WORKERLET_CONSUMER_BUILD}"
    -G "${WORKERLET_SMOKE_GENERATOR}"
    "-DCMAKE_C_COMPILER=${WORKERLET_C_COMPILER}"
    "-DCMAKE_CXX_COMPILER=${WORKERLET_CXX_COMPILER}"
    "-DCMAKE_PREFIX_PATH=${WORKERLET_PACKAGE_ROOT}"
    "-DCMAKE_BUILD_TYPE=${WORKERLET_SMOKE_BUILD_TYPE}"
    "-DCMAKE_RUNTIME_OUTPUT_DIRECTORY=${WORKERLET_WORK_DIR}"
    "-DWORKERLET_EXPECTED_VERSION=${WORKERLET_SMOKE_VERSION}"
    -DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF
    -DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF)
if(WORKERLET_SMOKE_MAKE_PROGRAM)
    list(APPEND WORKERLET_CONSUMER_CONFIGURE
        "-DCMAKE_MAKE_PROGRAM=${WORKERLET_SMOKE_MAKE_PROGRAM}")
endif()
if(WIN32)
    # Match the documented package CRT ABI; sanitizer options still come
    # exclusively from workerlet::runtime's exported requirements.
    list(APPEND WORKERLET_CONSUMER_CONFIGURE
        "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
execute_process(COMMAND ${WORKERLET_CONSUMER_CONFIGURE}
    RESULT_VARIABLE consumer_configure_result
    OUTPUT_VARIABLE consumer_configure_out ERROR_VARIABLE consumer_configure_err)
file(WRITE "${WORKERLET_WORK_DIR}/consumer-configure.log"
    "${consumer_configure_out}${consumer_configure_err}")
if(NOT consumer_configure_result EQUAL 0)
    message(FATAL_ERROR "CMake package consumer configure failed:\n"
        "${consumer_configure_out}\n${consumer_configure_err}")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" --build "${WORKERLET_CONSUMER_BUILD}"
        --config "${WORKERLET_SMOKE_BUILD_TYPE}" --parallel 2 --verbose
    RESULT_VARIABLE consumer_build_result
    OUTPUT_VARIABLE consumer_build_out ERROR_VARIABLE consumer_build_err)
file(WRITE "${WORKERLET_WORK_DIR}/consumer-build.log"
    "${consumer_build_out}${consumer_build_err}")
if(NOT consumer_build_result EQUAL 0)
    message(FATAL_ERROR "CMake package consumer build failed:\n"
        "${consumer_build_out}\n${consumer_build_err}")
endif()
if(WORKERLET_SMOKE_GENERATOR MATCHES "Visual Studio|Xcode|Multi-Config")
    set(WORKERLET_SMOKE_CONSUMER_BIN "${WORKERLET_WORK_DIR}/${WORKERLET_SMOKE_BUILD_TYPE}")
else()
    set(WORKERLET_SMOKE_CONSUMER_BIN "${WORKERLET_WORK_DIR}")
endif()

foreach(sample_binary IN LISTS WORKERLET_SMOKE_SAMPLES)
    execute_process(
        COMMAND ${WORKERLET_SMOKE_RUNTIME_ENV} "${WORKERLET_SMOKE_CONSUMER_BIN}/${sample_binary}"
            "${WORKERLET_SMOKE_WORKER}" "${WORKERLET_SMOKE_BUNDLE}"
        RESULT_VARIABLE sample_result
        OUTPUT_VARIABLE sample_out
        ERROR_VARIABLE sample_err
        TIMEOUT 60)
    if(NOT sample_result EQUAL 0)
        message(FATAL_ERROR "${sample_binary} failed (exit=${sample_result}):\n"
            "${sample_out}\n${sample_err}")
    endif()
    string(FIND "${sample_out}" "PASS:" pass_at)
    if(pass_at EQUAL -1)
        message(FATAL_ERROR "${sample_binary} did not report PASS:\n"
            "${sample_out}\n${sample_err}")
    endif()
endforeach()

# ---- §12.4 step 4: packaged Host (only when the build ships one) ------------
if(WIN32 AND WORKERLET_PACKAGE_ASAN_RUNTIME)
    execute_process(
        COMMAND ${WORKERLET_SMOKE_RUNTIME_ENV} "${WORKERLET_SMOKE_CONSUMER_BIN}/runtime_origin.exe"
            "${WORKERLET_PACKAGE_ASAN_RUNTIME}" vcruntime140.dll vcruntime140_1.dll
        RESULT_VARIABLE runtime_origin_result
        OUTPUT_VARIABLE runtime_origin_out ERROR_VARIABLE runtime_origin_err)
    if(NOT runtime_origin_result EQUAL 0)
        message(FATAL_ERROR "Packaged consumer runtime origin check failed:\n"
            "${runtime_origin_out}\n${runtime_origin_err}")
    endif()
    message(STATUS "${runtime_origin_out}")
endif()

if(WORKERLET_SMOKE_HOST)
    if(NOT DEFINED WORKERLET_NODE_EXECUTABLE OR NOT WORKERLET_NODE_EXECUTABLE)
        message(FATAL_ERROR
            "package ships workerlet but no node executable was passed; "
            "the shipped Host must be smoke tested")
    endif()
    if(NOT WORKERLET_HOST_FIXTURE OR NOT EXISTS "${WORKERLET_HOST_FIXTURE}")
        message(FATAL_ERROR "WORKERLET_HOST_FIXTURE is required when the "
            "package ships workerlet: ${WORKERLET_HOST_FIXTURE}")
    endif()
    file(COPY "${WORKERLET_HOST_FIXTURE}"
        DESTINATION "${WORKERLET_WORK_DIR}")
    get_filename_component(WORKERLET_SMOKE_HOST_FIXTURE_NAME
        "${WORKERLET_HOST_FIXTURE}" NAME)
    execute_process(
        COMMAND ${WORKERLET_SMOKE_RUNTIME_ENV} "${WORKERLET_NODE_EXECUTABLE}"
            "${WORKERLET_SOURCE_DIR}/tests/test_host_single_worker.mjs"
            --host "${WORKERLET_PACKAGE_ROOT}/bin/workerlet"
            --worker "${WORKERLET_SMOKE_WORKER}"
            --bundle "${WORKERLET_WORK_DIR}/${WORKERLET_SMOKE_HOST_FIXTURE_NAME}"
        RESULT_VARIABLE host_result
        OUTPUT_VARIABLE host_out
        ERROR_VARIABLE host_err
        TIMEOUT 300)
    if(NOT host_result EQUAL 0)
        message(FATAL_ERROR "packaged Host smoke failed (exit=${host_result}):\n"
            "${host_out}\n${host_err}")
    endif()
    file(WRITE "${WORKERLET_WORK_DIR}/smoke_tls_probe.mjs" [==[
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import crypto from 'node:crypto';
import fs from 'node:fs';
import net from 'node:net';
import path from 'node:path';
import tls from 'node:tls';

function derLen(n) {
  if (n < 0x80) return Buffer.from([n]);
  const octets = [];
  let v = n;
  while (v > 0) {
    octets.unshift(v & 0xff);
    v >>= 8;
  }
  return Buffer.from([0x80 | octets.length, ...octets]);
}

function derTlv(tag, body) {
  return Buffer.concat([Buffer.from([tag]), derLen(body.length), body]);
}

function derSeq(items) {
  return derTlv(0x30, Buffer.concat(items));
}

function derSet(items) {
  return derTlv(0x31, Buffer.concat(items));
}

function derOid(bytes) {
  return derTlv(0x06, Buffer.from(bytes));
}

function derInt(buf) {
  let b = Buffer.isBuffer(buf) ? buf : Buffer.from(buf);
  let i = 0;
  while (i < b.length - 1 && b[i] === 0) {
    i += 1;
  }
  b = b.subarray(i);
  return derTlv(0x02, (b[0] & 0x80) !== 0 ? Buffer.concat([Buffer.from([0x00]), b]) : b);
}

function derBitString(body, unusedBits = 0) {
  return derTlv(0x03, Buffer.concat([Buffer.from([unusedBits]), body]));
}

function derUtcTime(date) {
  const pad = (x) => String(x).padStart(2, '0');
  const yy = pad(date.getUTCFullYear() % 100);
  const mm = pad(date.getUTCMonth() + 1);
  const dd = pad(date.getUTCDate());
  const hh = pad(date.getUTCHours());
  const mi = pad(date.getUTCMinutes());
  const ss = pad(date.getUTCSeconds());
  return derTlv(0x17, Buffer.from(`${yy}${mm}${dd}${hh}${mi}${ss}Z`, 'ascii'));
}

function derCn(commonName) {
  return derSeq([
    derSet([derSeq([derOid([0x55, 0x04, 0x03]), derTlv(0x0c, Buffer.from(commonName, 'utf8'))])]),
  ]);
}

function derToPem(certDer) {
  const b64 = certDer.toString('base64').replace(/(.{64})/g, '$1\n').trim();
  return `-----BEGIN CERTIFICATE-----\n${b64}\n-----END CERTIFICATE-----\n`;
}

function generateTestCaAndLoopbackLeaf() {
  // sha256WithRSAEncryption (1.2.840.113549.1.1.11) + NULL
  const sigAlg = derSeq([
    derOid([0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x0b]),
    Buffer.from([0x05, 0x00]),
  ]);
  const now = Date.now();
  const validity = derSeq([
    derUtcTime(new Date(now - 60_000)),
    derUtcTime(new Date(now + 3600_000)),
  ]);

  // Root CA certificate (CA:TRUE, keyCertSign | cRLSign)
  const caPair = crypto.generateKeyPairSync('rsa', { modulusLength: 2048 });
  const caName = derCn('Workerlet Package Smoke CA');
  const caBasicConstraints = derSeq([
    derOid([0x55, 0x1d, 0x13]),
    derTlv(0x01, Buffer.from([0xff])), // critical: TRUE
    derTlv(0x04, derSeq([derTlv(0x01, Buffer.from([0xff]))])), // cA: TRUE
  ]);
  const caKeyUsage = derSeq([
    derOid([0x55, 0x1d, 0x0f]),
    derTlv(0x01, Buffer.from([0xff])), // critical: TRUE
    derTlv(0x04, derBitString(Buffer.from([0x06]), 1)), // keyCertSign | cRLSign
  ]);
  const caTbs = derSeq([
    derTlv(0xa0, derInt([0x02])), // v3
    derInt(crypto.randomBytes(8)),
    sigAlg,
    caName,
    validity,
    caName,
    caPair.publicKey.export({ type: 'spki', format: 'der' }),
    derTlv(0xa3, derSeq([caBasicConstraints, caKeyUsage])),
  ]);
  const caSig = crypto.sign('sha256', caTbs, caPair.privateKey);
  const caCertPem = derToPem(derSeq([caTbs, sigAlg, derBitString(caSig)]));

  // Leaf server certificate signed by CA (CN=127.0.0.1, SAN IP:127.0.0.1, serverAuth)
  const leafPair = crypto.generateKeyPairSync('rsa', { modulusLength: 2048 });
  const leafName = derCn('127.0.0.1');
  const leafBasicConstraints = derSeq([
    derOid([0x55, 0x1d, 0x13]),
    derTlv(0x04, derSeq([])), // cA: FALSE
  ]);
  const leafKeyUsage = derSeq([
    derOid([0x55, 0x1d, 0x0f]),
    derTlv(0x01, Buffer.from([0xff])),
    derTlv(0x04, derBitString(Buffer.from([0xa0]), 5)), // digitalSignature | keyEncipherment
  ]);
  const leafEku = derSeq([
    derOid([0x55, 0x1d, 0x25]),
    derTlv(0x04, derSeq([derOid([0x2b, 0x06, 0x01, 0x05, 0x05, 0x07, 0x03, 0x01])])), // serverAuth
  ]);
  const leafSan = derSeq([
    derOid([0x55, 0x1d, 0x11]),
    derTlv(0x04, derSeq([derTlv(0x87, Buffer.from([127, 0, 0, 1]))])),
  ]);
  const leafTbs = derSeq([
    derTlv(0xa0, derInt([0x02])), // v3
    derInt(crypto.randomBytes(8)),
    sigAlg,
    caName,
    validity,
    leafName,
    leafPair.publicKey.export({ type: 'spki', format: 'der' }),
    derTlv(0xa3, derSeq([leafBasicConstraints, leafKeyUsage, leafEku, leafSan])),
  ]);
  const leafSig = crypto.sign('sha256', leafTbs, caPair.privateKey);
  const leafCertPem = derToPem(derSeq([leafTbs, sigAlg, derBitString(leafSig)]));
  const leafKeyPem = leafPair.privateKey.export({ type: 'pkcs8', format: 'pem' });
  return { caCert: caCertPem, key: leafKeyPem, cert: leafCertPem };
}

function waitForReadyPort(proc, getStderr, timeoutMs = 20_000) {
  return new Promise((resolve, reject) => {
    let buffer = '';
    const timer = setTimeout(
      () => reject(new Error(`timed out waiting for packaged Host --ready-fd; stderr=${getStderr()}`)),
      timeoutMs,
    );
    proc.stdio[3].setEncoding('utf8');
    proc.stdio[3].on('data', (chunk) => {
      buffer += chunk;
      if (buffer.includes('\n')) {
        clearTimeout(timer);
        try {
          const ready = JSON.parse(buffer.split('\n')[0]);
          assert.equal(ready.schema, 'workerlet-ready-v1');
          assert.ok(Number.isInteger(ready.port) && ready.port > 0 && ready.port <= 65535);
          resolve(ready.port);
        } catch (err) {
          reject(err);
        }
      }
    });
    proc.once('error', (err) => {
      clearTimeout(timer);
      reject(err);
    });
    proc.once('exit', (code, signal) => {
      clearTimeout(timer);
      reject(new Error(`packaged Host exited before ready (code=${code}, signal=${signal}); stderr=${getStderr()}`));
    });
  });
}

async function stopHostGracefully(proc, getStderr) {
  const closed = new Promise((resolve) => {
    if (proc.exitCode !== null || proc.signalCode !== null) resolve();
    else proc.once('close', resolve);
  });
  if (proc.exitCode === null && proc.signalCode === null) {
    proc.stdio[4].end(Buffer.from([1]));
  }
  await Promise.race([closed, new Promise((resolve) => setTimeout(resolve, 15_000))]);
  if (proc.exitCode === null && proc.signalCode === null) {
    proc.kill('SIGKILL');
    await closed;
    throw new Error(`packaged Host did not exit cleanly on --stop-fd; stderr=${getStderr()}`);
  }
  assert.equal(
    proc.exitCode,
    0,
    `packaged Host exited with non-zero status ${proc.exitCode} (signal=${proc.signalCode}) on --stop-fd; stderr=${getStderr()}`,
  );
}

const args = new Map();
for (let i = 2; i < process.argv.length; i += 2) {
  args.set(process.argv[i], process.argv[i + 1]);
}
let hostBin = args.get('--host');
const workerBin = args.get('--worker');
const workDir = args.get('--work-dir');
assert.ok(hostBin && workerBin && workDir, 'missing --host/--worker/--work-dir');
if (process.platform === 'win32' && !hostBin.endsWith('.exe') && fs.existsSync(`${hostBin}.exe`)) {
  hostBin = `${hostBin}.exe`;
}

const { caCert, key, cert } = generateTestCaAndLoopbackLeaf();
let tcpConnections = 0;
let sawClientHello = false;
let secureConnections = 0;
let tlsClientErrors = 0;

const tlsBackend = tls.createServer({ key, cert }, (tlsSock) => {
  secureConnections += 1;
  let reqBuf = '';
  tlsSock.on('data', (chunk) => {
    reqBuf += chunk.toString('latin1');
    const hdrEnd = reqBuf.indexOf('\r\n\r\n');
    if (hdrEnd === -1) return;
    const headerText = reqBuf.slice(0, hdrEnd);
    const firstLine = headerText.split('\r\n')[0] ?? '';
    if (firstLine.startsWith('GET /ws ')) {
      const keyMatch = /^sec-websocket-key:\s*([^\r\n]+)$/im.exec(headerText);
      if (keyMatch) {
        const accept = crypto
          .createHash('sha1')
          .update(`${keyMatch[1].trim()}258EAFA5-E914-47DA-95CA-C5AB0DC85B11`)
          .digest('base64');
        tlsSock.write(
          'HTTP/1.1 101 Switching Protocols\r\n' +
            'Upgrade: websocket\r\n' +
            'Connection: Upgrade\r\n' +
            `Sec-WebSocket-Accept: ${accept}\r\n\r\n`,
        );
        return;
      }
    }
    if (firstLine.startsWith('GET /https-ping ')) {
      const body = 'tls-fetch-ok';
      tlsSock.end(
        'HTTP/1.1 200 OK\r\n' +
          'Content-Type: text/plain\r\n' +
          `Content-Length: ${body.length}\r\n` +
          'Connection: close\r\n\r\n' +
          body,
      );
      return;
    }
    tlsSock.end('HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n');
  });
  tlsSock.on('error', () => {});
});
tlsBackend.on('tlsClientError', () => {
  tlsClientErrors += 1;
});
await new Promise((resolve, reject) => {
  tlsBackend.listen(0, '127.0.0.1', resolve);
  tlsBackend.once('error', reject);
});
const backendPort = tlsBackend.address().port;

const tlsServer = net.createServer((clientSock) => {
  tcpConnections += 1;
  clientSock.once('data', (chunk) => {
    if (chunk.length > 0 && chunk[0] === 0x16) {
      sawClientHello = true;
    }
  });
  const upstream = net.connect(backendPort, '127.0.0.1');
  clientSock.pipe(upstream);
  upstream.pipe(clientSock);
  clientSock.on('error', () => upstream.destroy());
  upstream.on('error', () => clientSock.destroy());
});
await new Promise((resolve, reject) => {
  tlsServer.listen(0, '127.0.0.1', resolve);
  tlsServer.once('error', reject);
});
const tlsPort = tlsServer.address().port;

const appDir = path.join(workDir, 'app');
fs.mkdirSync(appDir, { recursive: true });
const caPath = path.join(workDir, 'smoke-ca.pem');
fs.writeFileSync(caPath, caCert, 'utf8');
fs.writeFileSync(
  path.join(appDir, 'workerlet.json'),
  JSON.stringify({
    apiVersion: 'workerlet/app-v4',
    entry: 'bundle.mjs',
    permissions: {
      fetch: {
        allow: [`127.0.0.1:${tlsPort}`],
      },
    },
  }),
);
fs.writeFileSync(
  path.join(appDir, 'bundle.mjs'),
  `export default {
  async fetch(request) {
    const pathname = new URL(request.url).pathname;
    if (pathname === '/fetch-probe') {
      try {
        const res = await fetch('https://127.0.0.1:${tlsPort}/https-ping');
        const text = await res.text();
        return new Response(JSON.stringify({ ok: res.ok, status: res.status, text }), {
          status: 200,
          headers: { 'content-type': 'application/json' },
        });
      } catch (err) {
        return new Response(JSON.stringify({ ok: false, error: String(err) }), {
          status: 200,
          headers: { 'content-type': 'application/json' },
        });
      }
    }
    const outcome = await new Promise((resolve) => {
      const ws = new WebSocket('wss://127.0.0.1:${tlsPort}/ws');
      let errored = false;
      ws.addEventListener('open', () => {
        ws.close();
        resolve({ opened: true, errored, code: 0 });
      });
      ws.addEventListener('error', () => {
        errored = true;
      });
      ws.addEventListener('close', (ev) => {
        resolve({ opened: false, errored, code: ev.code });
      });
    });
    return new Response(JSON.stringify(outcome), {
      status: 200,
      headers: { 'content-type': 'application/json' },
    });
  },
};
`,
);

function startProbeHost(env) {
  let stderrText = '';
  const proc = spawn(
    hostBin,
    [
      '--worker',
      workerBin,
      '--app-dir',
      appDir,
      '--strict-sandbox',
      'on',
      '--listen',
      '127.0.0.1:0',
      '--ready-fd',
      '3',
      '--stop-fd',
      '4',
    ],
    { env, stdio: ['ignore', 'ignore', 'pipe', 'pipe', 'pipe'] },
  );
  proc.stdio[4].on('error', () => {});
  proc.stderr.on('data', (chunk) => {
    stderrText += chunk.toString('utf8');
  });
  return { proc, getStderr: () => stderrText };
}

try {
  // Phase 1: Untrusted CA must be rejected by OS TLS trust store (negative check).
  const untrustedEnv = { ...process.env };
  delete untrustedEnv.SSL_CERT_FILE;
  delete untrustedEnv.SSL_CERT_DIR;
  const neg = startProbeHost(untrustedEnv);
  try {
    const httpPort = await waitForReadyPort(neg.proc, neg.getStderr);
    const res = await fetch(`http://127.0.0.1:${httpPort}/ws-probe`);
    assert.equal(res.status, 200, `negative ws-probe HTTP failed: ${res.status}`);
    const outcome = await res.json();
    assert.equal(outcome.opened, false, 'untrusted TLS server must not open WebSocket');
    assert.equal(outcome.errored, true, 'untrusted TLS dial must report WebSocket error');
    assert.ok(
      tcpConnections >= 1 && sawClientHello,
      `Host did not send TLS ClientHello with SSL_CERT_FILE/DIR unset: tcp=${tcpConnections}, clientHello=${sawClientHello}, tlsErrors=${tlsClientErrors}, stderr=${neg.getStderr()}`,
    );
    assert.equal(
      secureConnections,
      0,
      'Host OS TLS trust store accepted an untrusted certificate',
    );
  } finally {
    await stopHostGracefully(neg.proc, neg.getStderr);
  }

  // Phase 2: Trusted CA via SSL_CERT_FILE must succeed for BOTH Host wss:// AND Worker fetch('https://...').
  const trustedEnv = { ...process.env, SSL_CERT_FILE: caPath };
  delete trustedEnv.SSL_CERT_DIR;
  const pos = startProbeHost(trustedEnv);
  try {
    const httpPort = await waitForReadyPort(pos.proc, pos.getStderr);
    const wsRes = await fetch(`http://127.0.0.1:${httpPort}/ws-probe`);
    assert.equal(wsRes.status, 200, `positive ws-probe HTTP failed: ${wsRes.status}`);
    const wsOutcome = await wsRes.json();
    assert.equal(
      wsOutcome.opened,
      true,
      `trusted CA via SSL_CERT_FILE failed wss:// handshake: ${JSON.stringify(wsOutcome)}, stderr=${pos.getStderr()}`,
    );
    assert.equal(wsOutcome.errored, false, `unexpected wss:// error: ${JSON.stringify(wsOutcome)}`);
    assert.ok(secureConnections >= 1, 'TLS server did not record completed positive wss:// handshake');

    const fetchRes = await fetch(`http://127.0.0.1:${httpPort}/fetch-probe`);
    assert.equal(fetchRes.status, 200, `positive fetch-probe HTTP failed: ${fetchRes.status}`);
    const fetchOutcome = await fetchRes.json();
    assert.equal(
      fetchOutcome.ok,
      true,
      `trusted CA via SSL_CERT_FILE failed Worker fetch('https://...'): ${JSON.stringify(fetchOutcome)}, stderr=${pos.getStderr()}`,
    );
    assert.equal(fetchOutcome.status, 200);
    assert.equal(fetchOutcome.text, 'tls-fetch-ok');
  } finally {
    await stopHostGracefully(pos.proc, pos.getStderr);
  }
} finally {
  tlsServer.close();
  tlsBackend.close();
}
]==])
    execute_process(
        COMMAND ${WORKERLET_SMOKE_RUNTIME_ENV} "${WORKERLET_NODE_EXECUTABLE}"
            "${WORKERLET_WORK_DIR}/smoke_tls_probe.mjs"
            --host "${WORKERLET_PACKAGE_ROOT}/bin/workerlet"
            --worker "${WORKERLET_SMOKE_WORKER}"
            --work-dir "${WORKERLET_WORK_DIR}/tls-probe"
        RESULT_VARIABLE tls_probe_result
        OUTPUT_VARIABLE tls_probe_out
        ERROR_VARIABLE tls_probe_err
        TIMEOUT 120)
    if(NOT tls_probe_result EQUAL 0)
        message(FATAL_ERROR "packaged Host OS TLS trust store smoke failed "
            "(exit=${tls_probe_result}):\n${tls_probe_out}\n${tls_probe_err}")
    endif()
    file(WRITE "${WORKERLET_WORK_DIR}/smoke_managed_probe.mjs" [==[
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { pathToFileURL } from 'node:url';

const args = new Map();
for (let i = 2; i < process.argv.length; i += 2) {
  args.set(process.argv[i], process.argv[i + 1]);
}
let hostBin = args.get('--host');
const workerBin = args.get('--worker');
const helperPath = args.get('--helper');
assert.ok(hostBin && workerBin && helperPath, 'missing --host/--worker/--helper');
if (process.platform === 'win32' && !hostBin.endsWith('.exe') && fs.existsSync(`${hostBin}.exe`)) {
  hostBin = `${hostBin}.exe`;
}

const {
  getFreeTcpPort,
  prepareShortRunRoot,
  secureOwnerOnlyDir,
  unixAdminRequest,
  waitForReadyLine,
} = await import(pathToFileURL(helperPath).href);

const tmpRoot = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'wl-pkg-m-')));
let externalRunRoot = null;
try {
  const appsRoot = path.join(tmpRoot, 'apps');
  const appDir = path.join(appsRoot, 'smoke');
  const verDir = path.join(appDir, 'v1');
  const stateRoot = path.join(tmpRoot, 'state');
  const secretsRoot = path.join(tmpRoot, 'secrets');
  const shortRun = prepareShortRunRoot(tmpRoot, 'wl-pm-');
  externalRunRoot = shortRun.externalRunRoot;
  const adminSock = shortRun.socketPath;
  for (const d of [
    tmpRoot,
    appsRoot,
    appDir,
    verDir,
    stateRoot,
    secretsRoot,
    path.join(secretsRoot, 'smoke'),
  ]) {
    secureOwnerOnlyDir(d);
  }
  fs.writeFileSync(
    path.join(verDir, 'index.mjs'),
    `let healthHits = 0;
export default {
  fetch(req) {
    const url = new URL(req.url);
    if (url.pathname === '/health') {
      healthHits += 1;
      return new Response(JSON.stringify({ ok: true, hits: healthHits }), {
        status: 200,
        headers: { 'content-type': 'application/json' },
      });
    }
    if (url.pathname === '/stats') {
      return new Response(JSON.stringify({ ok: true, healthHits }), {
        status: 200,
        headers: { 'content-type': 'application/json' },
      });
    }
    return new Response('ok', { status: 200 });
  },
};
`,
    'utf8',
  );
  fs.writeFileSync(
    path.join(verDir, 'workerlet.json'),
    JSON.stringify({
      apiVersion: 'workerlet/app-v4',
      entry: 'index.mjs',
      healthCheck: { path: '/health', timeout: '5s' },
      pool: {
        minReady: 1,
        maxWorkers: 2,
        idleTimeout: '60s',
        queueRequests: 16,
        queueTimeout: '5s',
      },
      request: { timeout: '10s', maxInflight: 16 },
    }),
    'utf8',
  );
  const port = await getFreeTcpPort();
  const hostConfig = path.join(tmpRoot, 'host.json');
  fs.writeFileSync(
    hostConfig,
    JSON.stringify({
      apiVersion: 'workerlet/host-v3',
      paths: {
        applications: appsRoot,
        state: stateRoot,
        secrets: path.join(secretsRoot, '{application}'),
      },
      admin: { unix: adminSock },
      isolation: { mode: 'strict', required: [] },
      recovery: {
        healthCheck: { interval: '250ms', failures: 2 },
      },
      capacity: {
        workersTotal: 4,
        channelsTotal: 64,
        maxChannelMessageSize: '1MiB',
        channelIdleTimeout: '30s',
      },
      maximums: {
        pool: {
          minReady: 2,
          maxWorkers: 2,
          idleTimeout: '10m',
          queueRequests: 16,
          queueTimeout: '10s',
        },
        request: { timeout: '10s', maxInflight: 16 },
      },
      listeners: [
        {
          name: 'public',
          tcp: `127.0.0.1:${port}`,
          publicOrigin: `http://127.0.0.1:${port}`,
          routing: { mode: 'path' },
          limits: { channels: 32, streamIdleTimeout: '30s', writeTimeout: '10s' },
        },
      ],
    }),
    'utf8',
  );

  const stderrRef = { text: '' };
  const proc = spawn(
    hostBin,
    [
      '--mode',
      'managed',
      '--host-config',
      hostConfig,
      '--worker',
      workerBin,
      '--ready-fd',
      '3',
      '--stop-fd',
      '4',
    ],
    { stdio: ['ignore', 'pipe', 'pipe', 'pipe', 'pipe'] },
  );
  proc.stdio[4].on('error', () => {});
  proc.stdout.on('data', (d) => {
    stderrRef.text += d.toString('utf8');
  });
  proc.stderr.on('data', (d) => {
    stderrRef.text += d.toString('utf8');
  });
  try {
    const readyLine = await waitForReadyLine(proc, Date.now() + 20000, () => stderrRef.text);
    assert.equal(readyLine, '1', `unexpected managed ready signal: ${readyLine}`);

    const dep = await unixAdminRequest(adminSock, '/v1/deploy', { app: 'smoke', version: 'v1' }, 'POST');
    assert.equal(dep.status, 202, `managed deploy failed: ${JSON.stringify(dep)}; stderr=${stderrRef.text}`);
    const opDeadline = Date.now() + 20000;
    let state = '';
    while (Date.now() < opDeadline) {
      const st = await unixAdminRequest(adminSock, `/v1/operations/${dep.body.operationId}`, undefined, 'GET');
      state = st.body?.state ?? '';
      if (state === 'active') break;
      assert.notEqual(state, 'failed', `managed deploy failed: ${JSON.stringify(st.body)}; stderr=${stderrRef.text}`);
      await new Promise((r) => setTimeout(r, 40));
    }
    assert.equal(state, 'active', `managed deploy did not become active (state=${state}); stderr=${stderrRef.text}`);

    // Wait for the managed WorkerSupervisor active healthCheck probe (250ms
    // interval) to hit /health without incrementing healthHits from this client.
    let healthHits = 0;
    const probeDeadline = Date.now() + 10000;
    while (Date.now() < probeDeadline) {
      const res = await fetch(`http://127.0.0.1:${port}/@workerlet/smoke/stats`);
      assert.equal(res.status, 200, `managed /stats returned ${res.status}`);
      const body = await res.json();
      assert.equal(body.ok, true);
      healthHits = body.healthHits ?? 0;
      if (healthHits >= 1) break;
      await new Promise((r) => setTimeout(r, 50));
    }
    assert.ok(
      healthHits >= 1,
      `expected managed WorkerSupervisor active healthCheck probe to hit /health (healthHits=${healthHits}); stderr=${stderrRef.text}`,
    );
  } finally {
    const closed = new Promise((resolve) => {
      if (proc.exitCode !== null || proc.signalCode !== null) resolve();
      else proc.once('close', resolve);
    });
    if (proc.exitCode === null && proc.signalCode === null) {
      proc.stdio[4].end(Buffer.from([1]));
    }
    await Promise.race([closed, new Promise((resolve) => setTimeout(resolve, 15000))]);
    if (proc.exitCode === null && proc.signalCode === null) {
      proc.kill('SIGKILL');
      await closed;
    }
  }
} finally {
  const removeRetry = async (target) => {
    for (let attempt = 1; attempt <= 20; ++attempt) {
      try {
        fs.rmSync(target, { recursive: true, force: true });
        return;
      } catch (err) {
        const transient =
          err?.code === 'EPERM' || err?.code === 'EBUSY' || err?.code === 'ENOTEMPTY';
        if (!transient || attempt === 20) throw err;
        await new Promise((r) => setTimeout(r, 25 * attempt));
      }
    }
  };
  await removeRetry(tmpRoot);
  if (externalRunRoot) {
    await removeRetry(externalRunRoot);
  }
}
]==])
    execute_process(
        COMMAND ${WORKERLET_SMOKE_RUNTIME_ENV} "${WORKERLET_NODE_EXECUTABLE}"
            "${WORKERLET_WORK_DIR}/smoke_managed_probe.mjs"
            --host "${WORKERLET_PACKAGE_ROOT}/bin/workerlet"
            --worker "${WORKERLET_SMOKE_WORKER}"
            --helper "${WORKERLET_SOURCE_DIR}/tests/helpers/managed_process_tree.mjs"
        RESULT_VARIABLE managed_probe_result
        OUTPUT_VARIABLE managed_probe_out
        ERROR_VARIABLE managed_probe_err
        TIMEOUT 120)
    if(NOT managed_probe_result EQUAL 0)
        message(FATAL_ERROR "packaged Host --mode managed strict-sandbox healthCheck smoke failed "
            "(exit=${managed_probe_result}):\n${managed_probe_out}\n${managed_probe_err}")
    endif()
else()
    message(STATUS "package smoke: no workerlet in this build; host step "
        "skipped")
endif()

# ---- §12.4 step 5a: no build-root absolute paths -----------------------------
# Raw-byte binary + text scan across every shipped file in FILE-MANIFEST.txt
# (plus LICENSE if present), checking UTF-8 and UTF-16LE variants of RUNNER_TEMP,
# WORKERLET_BUILD_DIR, WORKERLET_SOURCE_DIR, and WORKERLET_PACKAGE_ROOT without
# invoking CMake file(READ) on binary artifacts.
file(WRITE "${WORKERLET_WORK_DIR}/package_leak_scan.py" [==[
import os
import re
import sys

package_root = sys.argv[1]
manifest_path = sys.argv[2]
raw_needles = sys.argv[3:]

rel_entries = []
seen_entries = set()
with open(manifest_path, "r", encoding="utf-8") as mf:
    for line in mf:
        stripped = line.rstrip("\r\n")
        if not stripped:
            continue
        rel = stripped.split("\t", 1)[0]
        if rel not in seen_entries:
            seen_entries.add(rel)
            rel_entries.append(rel)

license_rel = "share/licenses/workerlet/LICENSE"
if license_rel not in seen_entries and os.path.isfile(os.path.join(package_root, license_rel)):
    rel_entries.append(license_rel)

def expand_needle_variants(raw):
    out = []
    if not raw:
        return out
    candidates = [raw, os.path.normpath(raw)]
    try:
        candidates.append(os.path.realpath(raw))
    except OSError:
        pass
    for c in candidates:
        c_clean = c.rstrip("/\\")
        if len(c_clean) < 4:
            continue
        for variant in (c_clean, c_clean.replace("\\", "/"), c_clean.replace("/", "\\")):
            if len(variant) >= 4 and variant not in out:
                out.append(variant)
    return out

needles = []
for raw in raw_needles:
    for v in expand_needle_variants(raw):
        if v not in needles:
            needles.append(v)

utf8_patterns = [
    (
        n,
        re.compile(
            rb"(?:^|[^a-zA-Z0-9_.\-/\\])"
            + re.escape(n.encode("utf-8"))
            + rb"(?:[/\\]|[^a-zA-Z0-9_\-]|$)"
        ),
    )
    for n in needles
]
utf16_needles = [(n, n.encode("utf-16le")) for n in needles]

def is_ascii_path_prev(u16_unit):
    if u16_unit >= 128:
        return False
    ch = chr(u16_unit)
    return ch.isalnum() or ch in "_.-/\\"

def is_ascii_ident_cont(u16_unit):
    if u16_unit >= 128:
        return False
    ch = chr(u16_unit)
    return ch.isalnum() or ch in "_-"

text_secret_markers = [
    b"BEGIN PRIVATE KEY",
    b"BEGIN RSA PRIVATE KEY",
    "BEGIN PRIVATE KEY".encode("utf-16le"),
    "BEGIN RSA PRIVATE KEY".encode("utf-16le"),
]
# Compiled binaries legitimately embed bare PEM parser/writer label constants
# (e.g. mbedtls/OpenSSL/node:crypto "-----BEGIN PRIVATE KEY-----"). Detect
# actual private key material in binaries by requiring a PEM header followed
# by base64 key body bytes (UTF-8 or UTF-16LE).
pem_body_utf8_re = re.compile(
    rb"-----BEGIN (?:[A-Z0-9 ]+ )?PRIVATE KEY-----\r?\n[A-Za-z0-9+/=\r\n]{32,}"
)
pem_body_utf16_re = re.compile(
    rb"(?:-\x00){5}B\x00E\x00G\x00I\x00N\x00 \x00"
    rb"(?:[A-Z0-9 ]\x00)*P\x00R\x00I\x00V\x00A\x00T\x00E\x00 \x00"
    rb"K\x00E\x00Y\x00(?:-\x00){5}(?:\r\x00)?\n\x00"
    rb"(?:[A-Za-z0-9+/=\r\n]\x00){32,}"
)

for rel in rel_entries:
    full_path = os.path.join(package_root, rel)
    with open(full_path, "rb") as f:
        data = f.read()

    for needle_text, pat in utf8_patterns:
        m = pat.search(data)
        if m is not None:
            sys.stderr.write(
                f"build/packaging UTF-8 path leaked into {rel}: {needle_text}\n"
            )
            sys.exit(1)

    for needle_text, u16_bytes in utf16_needles:
        start = 0
        while True:
            idx = data.find(u16_bytes, start)
            if idx == -1:
                break
            prev_ok = True
            if idx >= 2:
                prev_unit = data[idx - 2] | (data[idx - 1] << 8)
                if is_ascii_path_prev(prev_unit):
                    prev_ok = False
            next_ok = True
            end = idx + len(u16_bytes)
            if end + 2 <= len(data):
                next_unit = data[end] | (data[end + 1] << 8)
                if next_unit not in (ord("/"), ord("\\")) and is_ascii_ident_cont(next_unit):
                    next_ok = False
            if prev_ok and next_ok:
                sys.stderr.write(
                    f"build/packaging UTF-16LE path leaked into {rel}: {needle_text}\n"
                )
                sys.exit(1)
            start = idx + 2

    if pem_body_utf8_re.search(data) is not None or pem_body_utf16_re.search(data) is not None:
        sys.stderr.write(f"secret material leaked into {rel}\n")
        sys.exit(1)
    if not rel.startswith(("bin/", "lib/")):
        for secret in text_secret_markers:
            if secret in data:
                sys.stderr.write(f"secret material leaked into {rel}\n")
                sys.exit(1)
]==])
set(WORKERLET_SMOKE_RUNNER_TEMP "$ENV{RUNNER_TEMP}")
set(WORKERLET_SMOKE_LEAK_ARGS
    "${WORKERLET_PACKAGE_ROOT}"
    "${WORKERLET_PACKAGE_ROOT}/share/workerlet/FILE-MANIFEST.txt"
    "${WORKERLET_BUILD_DIR}"
    "${WORKERLET_SOURCE_DIR}"
    "${WORKERLET_PACKAGE_ROOT}")
string(LENGTH "${WORKERLET_SMOKE_RUNNER_TEMP}" _smoke_runner_temp_len)
if(_smoke_runner_temp_len GREATER_EQUAL 4)
    list(APPEND WORKERLET_SMOKE_LEAK_ARGS "${WORKERLET_SMOKE_RUNNER_TEMP}")
endif()
execute_process(
    COMMAND "${WORKERLET_PYTHON3_EXECUTABLE}" -B
        "${WORKERLET_WORK_DIR}/package_leak_scan.py"
        ${WORKERLET_SMOKE_LEAK_ARGS}
    RESULT_VARIABLE leak_scan_rc
    OUTPUT_VARIABLE leak_scan_out
    ERROR_VARIABLE leak_scan_err)
if(NOT leak_scan_rc EQUAL 0)
    message(FATAL_ERROR "package raw-byte leak scan failed:\n"
        "${leak_scan_out}\n${leak_scan_err}")
endif()
# Secret canaries by filename.
file(GLOB_RECURSE WORKERLET_SMOKE_SECRET_FILES
    "${WORKERLET_PACKAGE_ROOT}/*.pem"
    "${WORKERLET_PACKAGE_ROOT}/*.key"
    "${WORKERLET_PACKAGE_ROOT}/*.p12")
if(WORKERLET_SMOKE_SECRET_FILES)
    message(FATAL_ERROR "secret files shipped in the package: "
        "${WORKERLET_SMOKE_SECRET_FILES}")
endif()

# Exported CMake package files must remain relocatable across machines:
# forbid Xcode/macOS SDK absolute paths, framework paths, and CI runner paths.
foreach(_cmake_export_rel IN ITEMS
        "lib/cmake/workerlet/workerlet-targets.cmake"
        "lib/cmake/workerlet/workerlet-config.cmake")
    set(_cmake_export_file "${WORKERLET_PACKAGE_ROOT}/${_cmake_export_rel}")
    if(NOT EXISTS "${_cmake_export_file}")
        message(FATAL_ERROR "package is missing ${_cmake_export_rel}")
    endif()
    file(READ "${_cmake_export_file}" _cmake_export_text)
    foreach(_bad_export_pattern IN ITEMS
            "/Applications/Xcode"
            "\\.sdk/"
            "/Library/Developer/"
            "/System/Library/Frameworks/"
            "/Users/runner/"
            "/home/runner/"
            "[A-Za-z]:[/\\\\]Users[/\\\\]runneradmin"
            "[A-Za-z]:[/\\\\]a[/\\\\]")
        if(_cmake_export_text MATCHES "${_bad_export_pattern}")
            message(FATAL_ERROR
                "${_cmake_export_rel} leaked non-relocatable host/SDK path matching '${_bad_export_pattern}'")
        endif()
    endforeach()
endforeach()

# ---- §12.4 step 5b: no undeclared dynamic dependencies -----------------------
string(TOUPPER "${WORKERLET_PACKAGE_ASAN_RUNTIME}" WORKERLET_PACKAGE_ASAN_RUNTIME_UPPER)
# The static worker must depend only on the platform libc family. A NEEDED
# entry outside the allowlist (or an @rpath that does not resolve inside the
# package) is an undeclared dynamic dependency.
# Entries are regex prefixes (matched as "^${allowed}"), so regex
# metacharacters are escaped with char classes: "libstdc++.so" would
# otherwise fail to compile ("c+" followed by "+") and the dots would
# match any character.
set(WORKERLET_SMOKE_DYNAMIC_ALLOWLIST_LINUX
    "libc[.]so" "libc[.]musl-.*[.]so[.]1" "ld-musl"
    "libm[.]so" "libpthread[.]so" "libdl[.]so" "librt[.]so"
    "libgcc_s[.]so" "libstdc[+][+][.]so" "ld-linux" "libresolv[.]so"
    "libutil[.]so" "libmbedtls[.]so" "libmbedcrypto[.]so" "libmbedx509[.]so")
file(GLOB WORKERLET_SMOKE_BINARIES "${WORKERLET_PACKAGE_ROOT}/bin/*")
foreach(binary IN LISTS WORKERLET_SMOKE_BINARIES)
    get_filename_component(binary_name "${binary}" NAME)
    if(WORKERLET_SMOKE_SYSTEM_NAME STREQUAL "Darwin")
        execute_process(
            COMMAND otool -L "${binary}"
            RESULT_VARIABLE otool_result
            OUTPUT_VARIABLE otool_out
            ERROR_VARIABLE otool_err)
        if(NOT otool_result EQUAL 0)
            message(FATAL_ERROR "otool -L failed for ${binary_name}:\n"
                "${otool_err}")
        endif()
        string(REPLACE "\n" ";" otool_lines "${otool_out}")
        set(otool_lineno 0)
        foreach(line IN LISTS otool_lines)
            string(STRIP "${line}" stripped)
            if(NOT stripped)
                continue()
            endif()
            # First line is the header "<binary>:". Everything after it is a
            # dependency entry.
            math(EXPR otool_lineno "${otool_lineno} + 1")
            if(otool_lineno EQUAL 1)
                continue()
            endif()
            if(stripped MATCHES "^/usr/lib/|^/System/Library/" OR
               stripped MATCHES "^@rpath/")
                continue()
            endif()
            message(FATAL_ERROR "${binary_name} has an undeclared dynamic "
                "dependency: ${stripped}")
        endforeach()
        execute_process(
            COMMAND otool -l "${binary}"
            RESULT_VARIABLE otool_load_result
            OUTPUT_VARIABLE otool_load_out
            ERROR_VARIABLE otool_load_err)
        if(NOT otool_load_result EQUAL 0)
            message(FATAL_ERROR "otool -l failed for ${binary_name}:\n${otool_load_err}")
        endif()
        if(otool_load_out MATCHES "\\$ORIGIN")
            message(FATAL_ERROR
                "${binary_name} Mach-O LC_RPATH contains ELF '$ORIGIN' instead of '@loader_path/../lib'")
        endif()
    elseif(WORKERLET_SMOKE_SYSTEM_NAME STREQUAL "Windows")
        # The scan is required. Ordinary binaries must retain static /MT;
        # only the verified ASan runtime closure has explicit VC DLL edges.
        find_program(WORKERLET_SMOKE_DUMPBIN NAMES dumpbin)
        if(NOT WORKERLET_SMOKE_DUMPBIN)
            message(FATAL_ERROR "dumpbin not found; cannot perform the Windows "
                "dynamic-dependency scan for ${binary_name}")
        endif()
        set(WORKERLET_SMOKE_DYNAMIC_ALLOWLIST_WINDOWS
            "KERNEL32[.]dll" "ntdll[.]dll" "WS2_32[.]dll" "bcrypt[.]dll"
            "CRYPT32[.]dll" "ADVAPI32[.]dll" "USER32[.]dll"
            "USERENV[.]dll"
            "IPHLPAPI[.]DLL" "PSAPI[.]DLL" "SHELL32[.]dll" "OLE32[.]dll"
            "OLEAUT32[.]dll" "dbghelp[.]dll" "api-ms-win-"
            # Boost.Asio imports AcceptEx/ConnectEx from the Winsock
            # extension provider.
            "MSWSOCK[.]dll")
        execute_process(
            COMMAND "${WORKERLET_SMOKE_DUMPBIN}" /dependents "${binary}"
            RESULT_VARIABLE dumpbin_result
            OUTPUT_VARIABLE dumpbin_out
            ERROR_VARIABLE dumpbin_err)
        if(NOT dumpbin_result EQUAL 0)
            message(FATAL_ERROR "dumpbin /dependents failed for "
                "${binary_name}:\n${dumpbin_err}")
        endif()
        string(REPLACE "\n" ";" dumpbin_lines "${dumpbin_out}")
        set(in_dependencies "OFF")
        set(dependency_count 0)
        foreach(line IN LISTS dumpbin_lines)
            string(STRIP "${line}" stripped)
            if(stripped STREQUAL "Image has the following dependencies:")
                set(in_dependencies "ON")
                continue()
            endif()
            if(NOT in_dependencies)
                continue()
            endif()
            if(NOT stripped MATCHES "^([A-Za-z0-9_.-]+[.]dll)$")
                continue()
            endif()
            set(needed_name "${CMAKE_MATCH_1}")
            math(EXPR dependency_count "${dependency_count} + 1")
            string(TOUPPER "${needed_name}" needed_name_upper)
            set(needed_allowed "OFF")
            if(WORKERLET_PACKAGE_ASAN_RUNTIME AND
                    needed_name_upper STREQUAL WORKERLET_PACKAGE_ASAN_RUNTIME_UPPER)
                set(needed_allowed "ON")
            elseif(binary_name STREQUAL WORKERLET_PACKAGE_ASAN_RUNTIME AND
                    needed_name_upper MATCHES "^VCRUNTIME140(_1)?[.]DLL$")
                set(needed_allowed "ON")
            elseif(WORKERLET_PACKAGE_ASAN_RUNTIME AND binary_name STREQUAL "vcruntime140_1.dll" AND
                    needed_name_upper STREQUAL "VCRUNTIME140.DLL")
                set(needed_allowed "ON")
            endif()
            foreach(allowed IN LISTS
                    WORKERLET_SMOKE_DYNAMIC_ALLOWLIST_WINDOWS)
                string(TOUPPER "${allowed}" allowed_upper)
                if(needed_name_upper MATCHES "^${allowed_upper}")
                    set(needed_allowed "ON")
                    break()
                endif()
            endforeach()
            if(NOT needed_allowed)
                message(FATAL_ERROR "${binary_name} has an undeclared "
                    "dynamic dependency: ${needed_name}")
            endif()
        endforeach()
        if(NOT in_dependencies OR dependency_count EQUAL 0)
            message(FATAL_ERROR "dumpbin did not report dependencies for ${binary_name}")
        endif()
    elseif(WORKERLET_SMOKE_SYSTEM_NAME STREQUAL "Linux")
        execute_process(
            COMMAND readelf -W -l -d "${binary}"
            RESULT_VARIABLE readelf_result
            OUTPUT_VARIABLE readelf_out
            ERROR_VARIABLE readelf_err)
        if(NOT readelf_result EQUAL 0)
            message(FATAL_ERROR "readelf -W -l -d failed for ${binary_name}:\n"
                "${readelf_err}")
        endif()
        string(REGEX MATCH "\n[ \t]*GNU_STACK[ \t]+[^\n]*" stack_header "${readelf_out}")
        if(NOT stack_header MATCHES "[ \t]RW[ \t]+0x[0-9A-Fa-f]+[ \t]*$")
            message(FATAL_ERROR "${binary_name} requires a read-write, non-executable "
                "GNU_STACK program header. Found: '${stack_header}'")
        endif()
        string(REPLACE "\n" ";" readelf_lines "${readelf_out}")
        foreach(line IN LISTS readelf_lines)
            if(NOT line MATCHES "NEEDED.*\\[(.+)\\]$")
                continue()
            endif()
            set(needed_name "${CMAKE_MATCH_1}")
            set(needed_allowed "OFF")
            foreach(allowed IN LISTS WORKERLET_SMOKE_DYNAMIC_ALLOWLIST_LINUX)
                if(needed_name MATCHES "^${allowed}")
                    set(needed_allowed "ON")
                    break()
                endif()
            endforeach()
            if(NOT needed_allowed)
                message(FATAL_ERROR "${binary_name} has an undeclared "
                    "dynamic dependency: ${needed_name}")
            endif()
        endforeach()
    else()
        message(FATAL_ERROR "package smoke: unsupported platform "
            "${WORKERLET_SMOKE_SYSTEM_NAME} for the dynamic-dependency scan")
    endif()
endforeach()

message(STATUS "PASS: package ${WORKERLET_SMOKE_ARCHIVE_NAME} smoke — samples, "
        "probe, worker round trips, host driver, scans")
