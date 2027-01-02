// Comprehensive v0.7.0 nodejs_compat and service_worker_syntax contract suite.
// Verifies N0..N4 and all 7 security invariants (ENV-ISO-01, ALS-ISO-01,
// BUF-ISO-01, PATH-ISO-01, NEXTTICK-01, ZLIB-QUOTA-01, PROTO-ISO-01) plus
// strict Linux sandbox OpenSSL & miniz execution.

#include "workerlet/runtime.h"
#include "common/win32_compat.h"
#include "host/binding_compile.h"
#include "host/config.h"
#include "host/host_config_model.h"
#include "host/local_dev_host.h"
#include "host/policy_compiler.h"
#include "host/secret_snapshot.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

void fail(const std::string& msg) {
    std::fprintf(stderr, "FAIL: %s\n", msg.c_str());
    std::exit(1);
}

void require(bool cond, const std::string& msg) {
    if (!cond)
        fail(msg);
}

struct WorkerSession {
    workerlet_worker* worker = nullptr;
    bool ready = false;
    bool failed = false;
    std::string error;
    uint32_t effective_caps = 0;

    ~WorkerSession() {
        if (worker)
            workerlet_worker_destroy(worker);
    }

    void pump_until_ready() {
        for (int i = 0; i < 400 && !ready && !failed; ++i) {
            workerlet_result f = workerlet_worker_flush(worker);
            require(f == WORKERLET_OK || f == WORKERLET_WOULD_BLOCK,
                    std::string("flush failed: ") + workerlet_result_string(f));
            workerlet_event ev{};
            ev.struct_size = sizeof(ev);
            workerlet_result r = workerlet_worker_next_event(worker, &ev);
            if (r == WORKERLET_OK) {
                if (ev.type == WORKERLET_EVENT_READY) {
                    ready = true;
                    workerlet_protocol_info info{};
                    info.struct_size = sizeof(info);
                    if (workerlet_worker_get_protocol_info(worker, &info, sizeof(info)) ==
                        WORKERLET_OK) {
                        effective_caps = info.effective_capabilities;
                    }
                    return;
                }
                if (ev.type == WORKERLET_EVENT_ERROR) {
                    failed = true;
                    if (ev.payload.data && ev.payload.size) {
                        error.assign(reinterpret_cast<const char*>(ev.payload.data),
                                     ev.payload.size);
                    }
                    return;
                }
                if (ev.type == WORKERLET_EVENT_EXIT) {
                    failed = true;
                    error = "worker exited before READY";
                    return;
                }
            } else if (r == WORKERLET_WOULD_BLOCK) {
                workerlet_pollfd pfd{};
                pfd.fd = workerlet_worker_fd(worker);
                pfd.events = POLLIN;
                workerlet::win32::workerlet_poll(&pfd, 1, 25);
            } else {
                failed = true;
                error = workerlet_result_string(r);
                return;
            }
        }
        if (!ready && !failed) {
            failed = true;
            error = "READY timeout";
        }
    }

    std::pair<uint16_t, std::string> send_request(uint64_t req_id, const char* method,
                                                  const char* url, const std::string& body = {},
                                                  bool allow_error = false) {
        bool body_sent = body.empty();
        if (body.empty()) {
            require(workerlet_worker_begin_bodyless_request(worker, req_id, method, url, nullptr,
                                                            0) == WORKERLET_OK,
                    "begin_bodyless_request failed");
        } else {
            require(workerlet_worker_begin_request(worker, req_id, method, url, nullptr, 0) ==
                        WORKERLET_OK,
                    "begin_request failed");
        }

        uint16_t status = 0;
        std::string resp_body;
        bool done = false;
        for (int i = 0; i < 600 && !done; ++i) {
            workerlet_result f = workerlet_worker_flush(worker);
            require(f == WORKERLET_OK || f == WORKERLET_WOULD_BLOCK, "flush failed");
            workerlet_event ev{};
            ev.struct_size = sizeof(ev);
            workerlet_result r = workerlet_worker_next_event(worker, &ev);
            if (r == WORKERLET_OK) {
                if (ev.type == WORKERLET_EVENT_LOG && ev.payload.data && ev.payload.size) {
                    std::fprintf(stderr, "[worker log] %.*s\n", static_cast<int>(ev.payload.size),
                                 reinterpret_cast<const char*>(ev.payload.data));
                }
                if (ev.type == WORKERLET_EVENT_REQUEST_TIMEOUT) {
                    fail("request " + std::to_string(req_id) + " timed out in worker");
                }
                if (ev.request_id == req_id) {
                    if (ev.type == WORKERLET_EVENT_REQUEST_CREDIT && !body_sent &&
                        ev.credit >= body.size()) {
                        require(workerlet_worker_write_request(
                                    worker, req_id, reinterpret_cast<const uint8_t*>(body.data()),
                                    body.size()) == WORKERLET_OK,
                                "write_request failed");
                        require(workerlet_worker_end_request(worker, req_id) == WORKERLET_OK,
                                "end_request failed");
                        body_sent = true;
                    } else if (ev.type == WORKERLET_EVENT_RESPONSE_HEAD) {
                        status = static_cast<uint16_t>(ev.status);
                        require(workerlet_worker_grant_response_credit(
                                    worker, req_id, 256u * 1024u) == WORKERLET_OK,
                                "grant_response_credit failed");
                    } else if (ev.type == WORKERLET_EVENT_RESPONSE_BODY && ev.payload.data &&
                               ev.payload.size) {
                        resp_body.append(reinterpret_cast<const char*>(ev.payload.data),
                                         ev.payload.size);
                    } else if (ev.type == WORKERLET_EVENT_RESPONSE_END) {
                        done = true;
                    } else if (ev.type == WORKERLET_EVENT_ERROR) {
                        std::string msg =
                            (ev.payload.data && ev.payload.size)
                                ? std::string(reinterpret_cast<const char*>(ev.payload.data),
                                              ev.payload.size)
                                : "request error";
                        if (allow_error) {
                            return {static_cast<uint16_t>(0), msg};
                        }
                        fail("request " + std::to_string(req_id) + " failed: " + msg);
                    }
                } else if (ev.type == WORKERLET_EVENT_EXIT) {
                    fail("worker exited unexpectedly during request");
                }
            } else if (r == WORKERLET_WOULD_BLOCK) {
                workerlet_pollfd pfd{};
                pfd.fd = workerlet_worker_fd(worker);
                pfd.events = POLLIN;
                workerlet::win32::workerlet_poll(&pfd, 1, 25);
            } else {
                fail(std::string("next_event failed: ") + workerlet_result_string(r));
            }
        }
        require(done, "request timed out");
        return {status, resp_body};
    }
};

void spawn_worker(const char* worker_path, const std::string& bundle, uint32_t compat_caps,
                  bool strict_sandbox, const std::vector<std::pair<std::string, std::string>>& env,
                  WorkerSession* out, uint32_t request_timeout_ms = 10000,
                  size_t js_heap_limit = 0) {
    workerlet_worker_config cfg{};
    workerlet_worker_config_init(&cfg);
    cfg.worker_path = worker_path;
    cfg.strict_sandbox = strict_sandbox ? 1 : 0;
    cfg.request_timeout_ms = request_timeout_ms;
    if (js_heap_limit > 0) {
        cfg.js_heap_limit = js_heap_limit;
    }

    workerlet_capability_policy cap{};
    workerlet_capability_policy_init(&cap);
    std::vector<workerlet_env_entry> env_entries;
    std::vector<workerlet_permission_rule> rules;
    if (!env.empty()) {
        env_entries.reserve(env.size());
        rules.reserve(env.size());
        uint32_t rid = 1;
        for (const auto& kv : env) {
            workerlet_env_entry e{};
            workerlet_env_entry_init(&e);
            e.name = kv.first.c_str();
            e.value = kv.second.c_str();
            env_entries.push_back(e);

            workerlet_permission_rule r{};
            workerlet_permission_rule_init(&r);
            r.action = WORKERLET_PERMISSION_ALLOW;
            r.permission = WORKERLET_PERMISSION_ENV;
            r.resource = kv.first.c_str();
            r.rule_id = rid++;
            rules.push_back(r);
        }
        cap.env_entries = env_entries.data();
        cap.env_entry_count = static_cast<uint32_t>(env_entries.size());
        cap.rules = rules.data();
        cap.rule_count = static_cast<uint32_t>(rules.size());
        cfg.capability_policy = &cap;
    }

    workerlet_protocol_options opts{};
    require(workerlet_protocol_options_init(&opts, sizeof(opts)) == WORKERLET_OK, "init opts");
    opts.descriptor_version = WORKERLET_PROTOCOL_DESCRIPTOR_VERSION_2;
    opts.capabilities = compat_caps;
    workerlet_result spawn_rc = WORKERLET_OK;
    if ((compat_caps & WORKERLET_PROTOCOL_CAP_MODULE_WORKER) != 0) {
        workerlet_module_worker_options mw{};
        mw.struct_size = sizeof(mw);
        mw.version = WORKERLET_MODULE_WORKER_OPTIONS_VERSION;
        mw.tail_timeout_ms = 2000;
        mw.max_active_tails = 8;
        opts.module_worker = &mw;
        spawn_rc = workerlet_worker_spawn_ex(&cfg, &opts, &out->worker);
    } else {
        spawn_rc = workerlet_worker_spawn_ex(&cfg, &opts, &out->worker);
    }
    require(spawn_rc == WORKERLET_OK,
            std::string("spawn_ex failed: ") + workerlet_result_string(spawn_rc));

    require(workerlet_worker_load_bundle_named(out->worker,
                                               reinterpret_cast<const uint8_t*>(bundle.data()),
                                               bundle.size(), "index.js") == WORKERLET_OK,
            "load_bundle failed");
    out->pump_until_ready();
}

void test_config_and_protocol_gating(const char* worker_path) {
    // 1. descriptor_version == 1 must reject NODEJS_COMPAT and SERVICE_WORKER.
    workerlet_worker_config cfg{};
    workerlet_worker_config_init(&cfg);
    cfg.worker_path = worker_path;
    workerlet_protocol_options v1{};
    require(workerlet_protocol_options_init(&v1, sizeof(v1)) == WORKERLET_OK, "init v1");
    v1.descriptor_version = WORKERLET_PROTOCOL_DESCRIPTOR_VERSION;
    v1.capabilities = WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT;
    workerlet_worker* bad = nullptr;
    require(workerlet_worker_spawn_ex(&cfg, &v1, &bad) == WORKERLET_INVALID_ARGUMENT,
            "descriptor v1 must reject NODEJS_COMPAT");
    v1.capabilities = WORKERLET_PROTOCOL_CAP_SERVICE_WORKER;
    require(workerlet_worker_spawn_ex(&cfg, &v1, &bad) == WORKERLET_INVALID_ARGUMENT,
            "descriptor v1 must reject SERVICE_WORKER");

    // 1b. F1: SERVICE_WORKER without MODULE_WORKER must be rejected at C ABI.
    workerlet_protocol_options v2_sw_only{};
    require(workerlet_protocol_options_init(&v2_sw_only, sizeof(v2_sw_only)) == WORKERLET_OK,
            "init v2_sw_only");
    v2_sw_only.descriptor_version = WORKERLET_PROTOCOL_DESCRIPTOR_VERSION_2;
    v2_sw_only.capabilities = WORKERLET_PROTOCOL_CAP_SERVICE_WORKER;
    require(workerlet_worker_spawn_ex(&cfg, &v2_sw_only, &bad) == WORKERLET_INVALID_ARGUMENT,
            "SERVICE_WORKER without MODULE_WORKER must be rejected");

    // 2. workerlet/app-v4 accepts compatibility.{date,flags}; retired app-v2/app-v3 are rejected.
    const std::string v4_ok = R"({
        "apiVersion": "workerlet/app-v4",
        "compatibility": {
            "date": "2026-08-20",
            "flags": ["nodejs_compat", "service_worker_syntax"]
        }
    })";
    require(
        workerlet::host::validate_config_json(workerlet::host::ConfigDocument::kApplication, v4_ok)
            .ok,
        "app-v4 compatibility must validate");

    const std::string v2_retired = R"({
        "apiVersion": "workerlet/app-v2",
        "compatibility": { "flags": ["nodejs_compat"] }
    })";
    require(!workerlet::host::validate_config_json(workerlet::host::ConfigDocument::kApplication,
                                                   v2_retired)
                 .ok,
            "retired app-v2 must be rejected");

    const std::string future_date = R"({
        "apiVersion": "workerlet/app-v4",
        "compatibility": { "date": "2099-01-01" }
    })";
    require(!workerlet::host::validate_config_json(workerlet::host::ConfigDocument::kApplication,
                                                   future_date)
                 .ok,
            "future compatibility.date must be rejected");

    const std::string dup_flag = R"({
        "apiVersion": "workerlet/app-v4",
        "compatibility": { "flags": ["nodejs_compat", "nodejs_compat"] }
    })";
    require(!workerlet::host::validate_config_json(workerlet::host::ConfigDocument::kApplication,
                                                   dup_flag)
                 .ok,
            "duplicate compatibility.flags must be rejected");

    // 3. Policy compiler digest changes when compatibility.flags toggles & respects allowedFlags.
    workerlet::host::AppRequest app_off;
    workerlet::host::AppRequest app_on = app_off;
    app_on.compatibility_date = "2026-08-20";
    app_on.compatibility_flags = {"nodejs_compat"};

    workerlet::host::HostPolicy host_policy;
    host_policy.max_workers = 4;
    const auto res_off = workerlet::host::compile_policy(host_policy, app_off, {});
    const auto res_on = workerlet::host::compile_policy(host_policy, app_on, {});
    require(res_off.ok && res_on.ok, "compile_policy failed");
    require(!res_off.effective.nodejs_compat && res_on.effective.nodejs_compat,
            "effective.nodejs_compat mismatch");
    require(res_off.effective.effective_digest != res_on.effective.effective_digest,
            "toggling nodejs_compat must change effective_digest");
    require(res_off.effective.app_config_digest != res_on.effective.app_config_digest,
            "toggling nodejs_compat must change app_config_digest");

    host_policy.has_allowed_compatibility_flags = true;
    host_policy.allowed_compatibility_flags = {"service_worker_syntax"};
    const auto res_denied = workerlet::host::compile_policy(host_policy, app_on, {});
    require(!res_denied.ok, "Host maximums.compatibility.allowedFlags must deny nodejs_compat");

    // 3b. LocalDevHost rejects retired workerlet/app-v2 at the schema boundary.
    workerlet::host::LocalDevHostOptions local_opts;
    local_opts.worker_path = worker_path;
    local_opts.listen = "127.0.0.1:0";
    local_opts.workers_override = 1;
    local_opts.workerlet_json_text = R"({"apiVersion":"workerlet/app-v2"})";
    local_opts.compat_flags = {"service_worker_syntax"};
    workerlet::host::LocalDevHost local_host(local_opts);
    std::string local_err;
    const std::string sw_stub =
        "addEventListener('fetch', (e) => e.respondWith(new Response('ok')));";
    const std::vector<std::uint8_t> sw_bytes(sw_stub.begin(), sw_stub.end());
    require(!local_host.start(sw_bytes, &local_err) &&
                local_err.find("workerlet/app-v4") != std::string::npos,
            "LocalDevHost must reject retired app-v2: " + local_err);
}

void test_default_pure_web_purity(const char* worker_path) {
    const std::string bundle = R"JS(
        export default {
            async fetch() {
                const ok =
                    typeof globalThis.Buffer === 'undefined' &&
                    typeof globalThis.process === 'undefined' &&
                    typeof globalThis.global === 'undefined' &&
                    typeof globalThis.setImmediate === 'undefined';
                return new Response(ok ? 'PURE_OK' : 'POLLUTED', { status: 200 });
            }
        };
    )JS";
    WorkerSession sess;
    spawn_worker(worker_path, bundle, 0, false, {}, &sess);
    require(sess.ready, "pure web worker failed READY: " + sess.error);
    require((sess.effective_caps & WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT) == 0,
            "pure web worker unexpectedly announced NODEJS_COMPAT");
    auto [status, body] = sess.send_request(1, "GET", "http://local/");
    require(status == 200 && body == "PURE_OK", "pure web globals polluted: " + body);

    // Without nodejs_compat, importing node:crypto must fail closed.
    WorkerSession denied;
    spawn_worker(
        worker_path,
        "import crypto from 'node:crypto'; export default { fetch() { return new Response('x'); } };",
        0, false, {}, &denied);
    require(denied.failed, "node:crypto must fail without nodejs_compat");
}

void test_globals_core_als_crypto_zlib_stream(const char* worker_path) {
    const std::string bundle = std::string(R"JS(
        import cryptoA, { createHash, createHmac, randomBytes, randomInt, timingSafeEqual,
                          pbkdf2Sync, scryptSync, hkdfSync, createCipheriv, createDecipheriv,
                          createSecretKey, hash as oneShotHash, generateKeyPairSync } from 'node:crypto';
        import cryptoBare from 'crypto';
        import path, { join, resolve, extname, posix, win32 } from 'path';
        import { EventEmitter } from 'node:events';
        import util, { inspect, format, promisify, isDeepStrictEqual } from 'util';
        import utilTypes from 'node:util/types';
        import { fileURLToPath, pathToFileURL, parse as urlParse } from 'node:url';
        import qs from 'node:querystring';
        import assert from 'node:assert/strict';
        import { StringDecoder } from 'node:string_decoder';
        import { AsyncLocalStorage, AsyncResource } from 'node:async_hooks';
        import dc from 'node:diagnostics_channel';
        import { isIP, isIPv4, isIPv6, connect as netConnect } from 'node:net';
        import mod from 'node:module';
        import os from 'node:os';
        import tty from 'node:tty';
        import zlib from 'node:zlib';
        import stream, { Readable, Writable, Duplex, Transform, PassThrough } from 'node:stream';
        import { pipeline as pipelinePromise } from 'node:stream/promises';
        import { text as consumeText } from 'node:stream/consumers';

        // ALS-ISO-01: top-level enterWith must throw TypeError.
        const als = new AsyncLocalStorage();
        let topLevelEnterThrew = false;
        try {
            als.enterWith({ bad: true });
        } catch (e) {
            topLevelEnterThrew = e instanceof TypeError;
        }
        assert.equal(topLevelEnterThrew, true);

        // ENV-ISO-01: top-level process.env write must throw TypeError.
        let topLevelEnvWriteThrew = false;
        try {
            process.env.MUTATE_TOP = 'nope';
        } catch (e) {
            topLevelEnvWriteThrew = e instanceof TypeError;
        }
        assert.equal(topLevelEnvWriteThrew, true);

        export default {
            async fetch(request) {
                const u = new URL(request.url);

                if (u.pathname === '/env-iso') {
                    const reqTag = u.searchParams.get('tag');
                    const hadPrev = 'REQ_LOCAL_SECRET' in process.env;
                    const baseVal = process.env.BASE_TOKEN;
                    process.env.REQ_LOCAL_SECRET = reqTag;
                    const afterSet = process.env.REQ_LOCAL_SECRET;
                    return new Response(JSON.stringify({ hadPrev, baseVal, afterSet }));
                }

                if (u.pathname === '/als') {
                    const id = u.searchParams.get('id');
                    const payload = await als.run({ reqId: id }, async () => {
                        const beforeBody = als.getStore().reqId;
                        const txt = await request.text(); // passive stream observation!
                        const afterBody = als.getStore().reqId;
                        await new Promise((r) => setTimeout(r, 5));
                        const afterTimer = als.getStore().reqId;
                        const afterTick = await new Promise((r) => process.nextTick(() => r(als.getStore().reqId)));
                        const afterImm = await new Promise((r) => setImmediate(() => r(als.getStore().reqId)));
                        const inExit = als.exit(() => als.getStore());
                        return { beforeBody, txt, afterBody, afterTimer, afterTick, afterImm, inExit };
                    });
                    assert.equal(als.getStore(), undefined);
                    return new Response(JSON.stringify(payload));
                }

                if (u.pathname === '/async-crypto-ctx') {
                    const tag = u.searchParams.get('tag');
                    const out = await als.run({ req: tag }, async () => {
                        process.env.REQ_KDF_MARKER = tag;
                        const timerRes = await new Promise((resolve) =>
                            setTimeout(() => resolve({
                                env: process.env.REQ_KDF_MARKER,
                                als: als.getStore()?.req,
                            }), 5),
                        );
                        const pbkdf2Res = await new Promise((resolve, reject) =>
                            cryptoA.pbkdf2('pw', 'salt', 100, 16, 'sha256', (err, key) => {
                                if (err) return reject(err);
                                resolve({
                                    len: key.length,
                                    env: process.env.REQ_KDF_MARKER,
                                    als: als.getStore()?.req,
                                });
                            }),
                        );
                        const scryptRes = await new Promise((resolve, reject) =>
                            cryptoA.scrypt('pw', 'salt', 16, { N: 1024, r: 8, p: 1 }, (err, key) => {
                                if (err) return reject(err);
                                resolve({
                                    len: key.length,
                                    env: process.env.REQ_KDF_MARKER,
                                    als: als.getStore()?.req,
                                });
                            }),
                        );
                        const hkdfRes = await new Promise((resolve, reject) =>
                            cryptoA.hkdf('sha256', 'ikm', 'salt', 'info', 16, (err, key) => {
                                if (err) return reject(err);
                                resolve({
                                    len: key.byteLength,
                                    env: process.env.REQ_KDF_MARKER,
                                    als: als.getStore()?.req,
                                });
                            }),
                        );
                        return {
                            timer: timerRes,
                            pbkdf2: pbkdf2Res,
                            scrypt: scryptRes,
                            hkdf: hkdfRes,
                            afterAllEnv: process.env.REQ_KDF_MARKER,
                            afterAllAls: als.getStore()?.req,
                        };
                    });
                    return new Response(JSON.stringify(out));
                }

                if (u.pathname === '/suite') {
)JS") + std::string(R"JS(
                    // 1. Singleton identity, F6 getBuiltinModule export shapes & fail-closed probes
                    assert.equal(cryptoA.createHash, cryptoBare.createHash);
                    assert.equal(process.getBuiltinModule('crypto').createHash, createHash);
                    assert.equal(process.getBuiltinModule('fs'), undefined);
                    assert.equal(typeof process.getBuiltinModule('events'), 'function');
                    assert.equal(typeof process.getBuiltinModule('node:events'), 'function');
                    const EvCtor = process.getBuiltinModule('events');
                    assert.equal(new EvCtor() instanceof EventEmitter, true);
                    assert.equal(typeof process.getBuiltinModule('assert'), 'function');
                    process.getBuiltinModule('assert')(true);
                    assert.equal(typeof process.getBuiltinModule('assert/strict'), 'function');
                    assert.equal(typeof process.getBuiltinModule('node:assert/strict'), 'function');
                    assert.equal(typeof process.getBuiltinModule('module'), 'function');
                    assert.equal(typeof process.getBuiltinModule('module').createRequire, 'function');
                    assert.equal(typeof process.getBuiltinModule('stream'), 'function');
                    assert.equal(process.getBuiltinModule('stream').Readable, Readable);
                    assert.equal(process.getBuiltinModule('process'), process);
                    assert.equal(process.getBuiltinModule('node:process'), process);
                    assert.equal(mod.isBuiltin('fs'), true);
                    assert.equal(mod.isBuiltin('node:crypto'), true);
                    const req = mod.createRequire('/');
                    assert.equal(req('path').join, join);
                    assert.equal(typeof req('events'), 'function');
                    assert.equal(typeof req('stream'), 'function');
                    assert.equal(typeof req('module'), 'function');
                    assert.equal(req('process'), process);
                    assert.throws(() => req('fs'), { code: 'ERR_UNSUPPORTED_NODE_MODULE' });

                    // 2. BUF-ISO-01: allocUnsafe zero-filled + independent backing buffers
                    const b1 = Buffer.allocUnsafe(64);
                    const b2 = Buffer.allocUnsafeSlow(64);
                    assert.notEqual(b1.buffer, b2.buffer);
                    assert.equal(b1.byteOffset, 0);
                    for (let i = 0; i < 64; i++) assert.equal(b1[i], 0);
                    assert.equal(Buffer.from('hello world', 'utf8').toString('base64url'), 'aGVsbG8gd29ybGQ');
                    assert.equal(Buffer.from('aGVsbG8gd29ybGQ', 'base64url').toString('utf8'), 'hello world');
                    assert.equal(Buffer.from('deadbeef', 'hex').readUInt32BE(0), 0xdeadbeef);

                    // 3. PATH-ISO-01 + core modules
                    assert.equal(process.cwd(), '/');
                    assert.equal(path.sep, '/');
                    assert.equal(join('/a/b', '../c/file.txt'), '/a/c/file.txt');
                    assert.equal(extname('archive.tar.gz'), '.gz');
                    assert.equal(win32.join('C:\\foo', 'bar'), 'C:\\foo\\bar');
                    assert.equal(utilTypes.isUint8Array(new Uint8Array(2)), true);
                    assert.equal(utilTypes.isDate(new Date()), true);
                    assert.equal(isDeepStrictEqual({ a: [1, 2] }, { a: [1, 2] }), true);
                    assert.equal(format('hi %s %d', 'workerlet', 7), 'hi workerlet 7');
                    assert.equal(qs.stringify({ a: '1', b: 'x y' }), 'a=1&b=x%20y');
                    assert.equal(fileURLToPath('file:///tmp/demo.txt'), '/tmp/demo.txt');
                    assert.equal(isIP('127.0.0.1'), 4);
                    assert.equal(isIP('::1'), 6);
                    assert.equal(isIP('not-an-ip'), 0);
                    assert.throws(() => netConnect(), { code: 'ERR_METHOD_NOT_IMPLEMENTED' });
                    assert.equal(os.platform(), 'linux');
                    assert.equal(tty.isatty(1), false);
                    const sd = new StringDecoder('utf8');
                    const euro = Buffer.from('€');
                    assert.equal(sd.write(euro.subarray(0, 2)) + sd.end(euro.subarray(2)), '€');

                    // 4. diagnostics_channel
                    const tc = dc.tracingChannel('test.op');
                    const traceEvents = [];
                    tc.subscribe({
                        start(ctx) { traceEvents.push('start:' + ctx.op); },
                        end(ctx) { traceEvents.push('end:' + ctx.result); },
                    });
                    const res = tc.traceSync(() => 42, { op: 'calc' });
                    assert.equal(res, 42);
                    assert.deepEqual(traceEvents, ['start:calc', 'end:42']);

                    // 5. OpenSSL node:crypto (in strict sandbox!)
                    assert.equal(
                        createHash('sha256').update('hello').digest('hex'),
                        '2cf24dba5fb0a30e26e83b2ac5b9e29e1b161e5c1fa7425e73043362938b9824',
                    );
                    assert.equal(
                        oneShotHash('sha256', 'hello', 'hex'),
                        '2cf24dba5fb0a30e26e83b2ac5b9e29e1b161e5c1fa7425e73043362938b9824',
                    );
                    const mac = createHmac('sha256', createSecretKey(Buffer.from('secret')))
                        .update('payload')
                        .digest('hex');
                    assert.equal(mac.length, 64);
                    const rbytes = randomBytes(32);
                    assert.equal(rbytes.length, 32);
                    const ri = randomInt(10, 20);
                    assert.equal(ri >= 10 && ri < 20, true);
                    assert.equal(timingSafeEqual(Buffer.from('abcd'), Buffer.from('abcd')), true);
                    assert.equal(timingSafeEqual(Buffer.from('abcd'), Buffer.from('abce')), false);
                    assert.equal(pbkdf2Sync('pass', 'salt', 1000, 32, 'sha256').length, 32);
                    assert.equal(scryptSync('pass', 'salt', 32, { N: 1024, r: 8, p: 1 }).length, 32);
                    assert.equal(hkdfSync('sha256', 'ikm', 'salt', 'info', 32).byteLength, 32);
                    // Async libuv threadpool KDF round-trip (pbkdf2 + scrypt + hkdf)
                    const asyncPbkdf2 = await new Promise((res, rej) =>
                        cryptoA.pbkdf2('pass', 'salt', 1000, 32, 'sha256', (e, k) => (e ? rej(e) : res(k))),
                    );
                    assert.equal(asyncPbkdf2.equals(pbkdf2Sync('pass', 'salt', 1000, 32, 'sha256')), true);
                    const asyncScrypt = await new Promise((res, rej) =>
                        cryptoA.scrypt('pass', 'salt', 32, { N: 1024, r: 8, p: 1 }, (e, k) => (e ? rej(e) : res(k))),
                    );
                    assert.equal(asyncScrypt.equals(scryptSync('pass', 'salt', 32, { N: 1024, r: 8, p: 1 })), true);
                    const asyncHkdf = await new Promise((res, rej) =>
                        cryptoA.hkdf('sha256', 'ikm', 'salt', 'info', 32, (e, k) => (e ? rej(e) : res(k))),
                    );
                    assert.equal(Buffer.from(asyncHkdf).equals(Buffer.from(hkdfSync('sha256', 'ikm', 'salt', 'info', 32))), true);
                    // Ed25519 sign/verify with PEM KeyObjects
                    const edPrivPem =
                        '-----BEGIN PRIVATE KEY-----\n' +
                        'MC4CAQAwBQYDK2VwBCIEIJ+DYvh6SEqVTm50DFtMDoQikTmiCqirVv9mWG9qfSnF\n' +
                        '-----END PRIVATE KEY-----\n';
                    const edPubPem =
                        '-----BEGIN PUBLIC KEY-----\n' +
                        'MCowBQYDK2VwAyEAJrQLj5P/89iXES9+vFgrIy29clF9CC/oPPsw3c5D0bs=\n' +
                        '-----END PUBLIC KEY-----\n';
                    const edPriv = cryptoA.createPrivateKey(edPrivPem);
                    const edPub = cryptoA.createPublicKey(edPubPem);
                    const edPubDerived = cryptoA.createPublicKey(edPriv);
                    const edSig = cryptoA.sign(null, Buffer.from('workerlet-ed25519'), edPriv);
                    assert.equal(edSig.length, 64);
                    assert.equal(cryptoA.verify(null, Buffer.from('workerlet-ed25519'), edPub, edSig), true);
                    assert.equal(cryptoA.verify(null, Buffer.from('workerlet-ed25519'), edPubDerived, edSig), true);
                    assert.equal(cryptoA.verify(null, Buffer.from('tampered'), edPub, edSig), false);
                    // AES-256-GCM round-trip + tamper detection
                    const aesKey = randomBytes(32);
                    const aesIv = randomBytes(12);
                    const cipher = createCipheriv('aes-256-gcm', aesKey, aesIv);
                    cipher.setAAD(Buffer.from('aad'));
                    const ct = Buffer.concat([cipher.update('secret message', 'utf8'), cipher.final()]);
                    const tag = cipher.getAuthTag();
                    const decipher = createDecipheriv('aes-256-gcm', aesKey, aesIv);
                    decipher.setAAD(Buffer.from('aad'));
                    decipher.setAuthTag(tag);
                    const pt = Buffer.concat([decipher.update(ct), decipher.final()]).toString('utf8');
                    assert.equal(pt, 'secret message');
                    const rsaPair = generateKeyPairSync('rsa', { modulusLength: 512 });
                    assert.equal(rsaPair.publicKey.asymmetricKeyType, 'rsa');
                    assert.equal(rsaPair.privateKey.asymmetricKeyType, 'rsa');
                    assert.equal(rsaPair.publicKey.asymmetricKeyDetails.modulusLength, 512);
                    assert.equal(typeof cryptoA.X509Certificate, 'function');
                    assert.throws(() => new cryptoA.X509Certificate(Buffer.alloc(1)), {
                        code: 'ERR_UNSUPPORTED_OPERATION',
                    });

                    // 6. Vendored zlib/brotli/zstd node:zlib + multi-member gzip (F3) + zip bomb cutoff (ZLIB-QUOTA-01)
)JS") + std::string(R"JS(
                    const gz = zlib.gzipSync('workerlet-zlib-roundtrip');
                    assert.equal(zlib.gunzipSync(gz).toString('utf8'), 'workerlet-zlib-roundtrip');
                    assert.equal(zlib.unzipSync(gz).toString('utf8'), 'workerlet-zlib-roundtrip');
                    const gzA = zlib.gzipSync('member-alpha|');
                    const gzB = zlib.gzipSync('member-beta');
                    const gzAA = Buffer.concat([gzA, gzA]);
                    const gzAB = Buffer.concat([gzA, gzB]);
                    assert.equal(zlib.gunzipSync(gzAA).toString('utf8'), 'member-alpha|member-alpha|');
                    assert.equal(zlib.unzipSync(gzAA).toString('utf8'), 'member-alpha|member-alpha|');
                    assert.equal(zlib.gunzipSync(gzAB).toString('utf8'), 'member-alpha|member-beta');
                    assert.equal(zlib.unzipSync(gzAB).toString('utf8'), 'member-alpha|member-beta');
                    const gzMultiBomb = Buffer.concat([
                        zlib.gzipSync(Buffer.alloc(3000, 0x41)),
                        zlib.gzipSync(Buffer.alloc(3000, 0x42)),
                    ]);
                    assert.throws(() => zlib.gunzipSync(gzMultiBomb, { maxOutputLength: 4096 }), {
                        code: 'ERR_BUFFER_TOO_LARGE',
                    });
                    const gzBadTail = Buffer.from(gzAB);
                    gzBadTail[gzBadTail.length - 1] ^= 0xff;
                    assert.throws(() => zlib.gunzipSync(gzBadTail), { code: 'Z_DATA_ERROR' });
                    const df = zlib.deflateSync('workerlet-deflate');
                    assert.equal(zlib.unzipSync(df).toString('utf8'), 'workerlet-deflate');
                    assert.equal(zlib.crc32('hello'), 907060870);
                    // Zip bomb: 1 MiB of zeros compresses to ~1 KiB; maxOutputLength 4096 must reject in C loop.
                    const bomb = zlib.gzipSync(Buffer.alloc(1024 * 1024));
                    assert.throws(() => zlib.gunzipSync(bomb, { maxOutputLength: 4096 }), {
                        code: 'ERR_BUFFER_TOO_LARGE',
                    });
                    const br = zlib.brotliCompressSync('workerlet-brotli');
                    assert.equal(zlib.brotliDecompressSync(br).toString('utf8'), 'workerlet-brotli');
                    const zs = zlib.zstdCompressSync('workerlet-zstd');
                    assert.equal(zlib.zstdDecompressSync(zs).toString('utf8'), 'workerlet-zstd');

                    // 7. Lazy node:stream + F2 async Writable ordering/backpressure + crypto lazy stream
                    const src = Readable.from(['hello ', 'stream!'], { objectMode: false });
                    const upper = new Transform({
                        transform(chunk, _enc, cb) {
                            cb(null, Buffer.from(chunk.toString('utf8').toUpperCase()));
                        },
                    });
                    const chunks = [];
                    const sink = new Writable({
                        write(chunk, _enc, cb) {
                            chunks.push(chunk);
                            cb();
                        },
                    });
                    await pipelinePromise(src, upper, sink);
                    assert.equal(Buffer.concat(chunks).toString('utf8'), 'HELLO STREAM!');

                    // F2a: Serialized async Writable ordering + final + finish deferral
                    const eventsLog = [];
                    const orderedSink = new Writable({
                        highWaterMark: 1,
                        write(chunk, _enc, cb) {
                            const s = chunk.toString('utf8');
                            eventsLog.push('start:' + s);
                            setTimeout(() => {
                                eventsLog.push('done:' + s);
                                cb();
                            }, 12);
                        },
                        final(cb) {
                            eventsLog.push('final');
                            cb();
                        },
                    });
                    let finishCount = 0;
                    const finishPromise = new Promise((resolve) =>
                        orderedSink.once('finish', () => {
                            finishCount += 1;
                            eventsLog.push('finish');
                            resolve();
                        }),
                    );
                    assert.equal(orderedSink.write('a'), false);
                    assert.equal(orderedSink.write('b'), false);
                    orderedSink.end();
                    assert.equal(finishCount, 0);
                    await finishPromise;
                    assert.deepEqual(eventsLog, [
                        'start:a',
                        'done:a',
                        'start:b',
                        'done:b',
                        'final',
                        'finish',
                    ]);

                    // F2b: highWaterMark backpressure + drain event
                    let drainFired = false;
                    const bpSink = new Writable({
                        highWaterMark: 1,
                        write(_chunk, _enc, cb) {
                            setTimeout(cb, 10);
                        },
                    });
                    assert.equal(bpSink.write('x'), false);
                    await new Promise((resolve) => {
                        bpSink.once('drain', () => {
                            drainFired = true;
                            resolve();
                        });
                    });
                    assert.equal(drainFired, true);
                    await new Promise((resolve) => bpSink.end(resolve));

                    // F2c: pipeline waits for async Writable completion before resolving
                    const pipeOut = [];
                    const slowPipeSink = new Writable({
                        highWaterMark: 1,
                        write(chunk, _enc, cb) {
                            setTimeout(() => {
                                pipeOut.push(chunk.toString('utf8'));
                                cb();
                            }, 10);
                        },
                    });
                    await pipelinePromise(
                        Readable.from(['a', 'b'], { objectMode: false }),
                        slowPipeSink,
                    );
                    assert.deepEqual(pipeOut, ['a', 'b']);

                    // R1: Failed write settles queued write + end callbacks, clears length, destroys,
                    // emits error -> close, and never emits finish.
                    const failLog = [];
                    let triggerFail = null;
                    const failSink = new Writable({
                        write(_chunk, _enc, done) {
                            triggerFail = () => done(new Error('write failed'));
                        },
                    });
                    failSink.on('error', () => failLog.push('error'));
                    failSink.on('close', () => failLog.push('close'));
                    failSink.on('finish', () => failLog.push('finish'));
                    failSink.write('a', (err) => failLog.push('a:' + !!err));
                    failSink.write('b', (err) => failLog.push('b:' + !!err));
                    failSink.end((err) => failLog.push('end:' + !!err));
                    assert.equal(typeof triggerFail, 'function');
                    triggerFail();
                    await new Promise((r) => process.nextTick(r));
                    assert.deepEqual(failLog, ['a:true', 'b:true', 'end:true', 'error', 'close']);
                    assert.equal(failSink.destroyed, true);
                    assert.equal(failSink.writableLength, 0);

                    // R2: highWaterMark 0 and 1 both emit drain before write callback and clear needDrain.
                    for (const hwm of [0, 1]) {
                        const drainLog = [];
                        let finishAsyncWrite = null;
                        const hwmSink = new Writable({
                            highWaterMark: hwm,
                            write(_chunk, _enc, done) {
                                finishAsyncWrite = done;
                            },
                        });
                        hwmSink.on('drain', () => drainLog.push('drain'));
                        const accepted = hwmSink.write('a', () => drainLog.push('callback'));
                        assert.equal(accepted, false);
                        assert.equal(hwmSink.writableNeedDrain, true);
                        assert.equal(typeof finishAsyncWrite, 'function');
                        finishAsyncWrite();
                        assert.deepEqual(drainLog, ['drain', 'callback']);
                        assert.equal(hwmSink.writableLength, 0);
                        assert.equal(hwmSink.writableNeedDrain, false);
                        await new Promise((resolve) => hwmSink.end(resolve));
                    }

                    // R3: Synchronous sink defers public write/end callbacks and finish so a listener
                    // installed immediately after end() receives finish in Node.js order.
                    const syncLog = [];
                    const syncSink = new Writable({
                        write(_chunk, _enc, done) {
                            done();
                        },
                    });
                    syncSink.write('a', () => syncLog.push('callback'));
                    syncLog.push('write-return');
                    syncSink.end(() => syncLog.push('end-callback'));
                    syncLog.push('end-return');
                    const syncFinishPromise = new Promise((resolve) =>
                        syncSink.once('finish', () => {
                            syncLog.push('finish');
                            resolve();
                        }),
                    );
                    await syncFinishPromise;
                    assert.deepEqual(syncLog, [
                        'write-return',
                        'end-return',
                        'callback',
                        'end-callback',
                        'finish',
                    ]);
                    assert.equal(syncSink.writableFinished, true);

                    // R1+R3 combo (Writable & Duplex): earlier sync write 'a' preserves its ok
                    // callback ahead of same-turn failure on 'b' or explicit destroy(error), with
                    // no public callback before return and no finish event.
                    for (const SinkCtor of [Writable, Duplex]) {
                        // Variant 1: sync 'a' succeeds, sync 'b' fails in the same turn.
                        const failCombo = [];
                        const failErr = new Error('write failed');
                        const comboFailSink = new SinkCtor({
                            read() {},
                            write(chunk, _enc, done) {
                                done(chunk.toString('utf8') === 'a' ? null : failErr);
                            },
                        });
                        for (const evName of ['error', 'close', 'finish']) {
                            comboFailSink.on(evName, () => failCombo.push(evName));
                        }
                        const failClosed = new Promise((resolve) =>
                            comboFailSink.once('close', resolve),
                        );
                        comboFailSink.write('a', (err) =>
                            failCombo.push('a:' + (err ? 'fail' : 'ok')),
                        );
                        comboFailSink.write('b', (err) =>
                            failCombo.push('b:' + (err ? 'fail' : 'ok')),
                        );
                        assert.deepEqual(failCombo, []);
                        failCombo.push('return');
                        await failClosed;
                        assert.deepEqual(failCombo, ['return', 'a:ok', 'b:fail', 'error', 'close']);

                        // Variant 2: sync 'a' succeeds, explicit destroy(error) in the same turn.
                        const destroyCombo = [];
                        const comboDestroySink = new SinkCtor({
                            read() {},
                            write(_chunk, _enc, done) {
                                done();
                            },
                        });
                        for (const evName of ['error', 'close', 'finish']) {
                            comboDestroySink.on(evName, () => destroyCombo.push(evName));
                        }
                        const destroyClosed = new Promise((resolve) =>
                            comboDestroySink.once('close', resolve),
                        );
                        comboDestroySink.write('a', (err) =>
                            destroyCombo.push('a:' + (err ? 'fail' : 'ok')),
                        );
                        comboDestroySink.destroy(failErr);
                        assert.deepEqual(destroyCombo, []);
                        destroyCombo.push('return');
                        await destroyClosed;
                        assert.deepEqual(destroyCombo, ['return', 'a:ok', 'error', 'close']);
                    }

                    const webRead = Readable.toWeb(Readable.from(['web-bridge'], { objectMode: false }));
                    const roundWeb = await consumeText(Readable.fromWeb(webRead));
                    assert.equal(roundWeb, 'web-bridge');

                    // Lazy stream attachment on Hash
                    const hStream = createHash('sha256');
                    hStream.write('hello');
                    hStream.end();
                    assert.equal(
                        hStream.read().toString('hex'),
                        '2cf24dba5fb0a30e26e83b2ac5b9e29e1b161e5c1fa7425e73043362938b9824',
                    );

                    // 8. PROTO-ISO-01: prototype pollution resistance
                    const origToLower = String.prototype.toLowerCase;
                    const origPush = Array.prototype.push;
                    Object.prototype.pollutedProp = 'EVIL';
                    String.prototype.toLowerCase = () => 'BROKEN';
                    Array.prototype.push = () => { throw new Error('POISONED'); };
                    try {
                        assert.equal(Buffer.from('abc', 'UTF8').toString('HEX'), '616263');
                        assert.equal(join('/x', 'y'), '/x/y');
                        assert.equal(process.env.pollutedProp, undefined);
                        assert.equal(
                            createHash('SHA256').update('hello').digest('hex'),
                            '2cf24dba5fb0a30e26e83b2ac5b9e29e1b161e5c1fa7425e73043362938b9824',
                        );
                    } finally {
                        delete Object.prototype.pollutedProp;
                        String.prototype.toLowerCase = origToLower;
                        Array.prototype.push = origPush;
                    }

                    return new Response('SUITE_ALL_PASS', { status: 200 });
                }

                return new Response('not found', { status: 404 });
            }
        };
    )JS");

    WorkerSession sess;
    // Exercise under strict platform sandbox across Linux, macOS, and Windows.
    const bool strict = true;
    spawn_worker(worker_path, bundle, WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT, strict,
                 {{"BASE_TOKEN", "authorized-value"}}, &sess);
    require(sess.ready, "nodejs_compat worker failed READY: " + sess.error);
    require((sess.effective_caps & WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT) != 0,
            "worker did not confirm NODEJS_COMPAT");

    // Verify full suite.
    auto [st_suite, body_suite] = sess.send_request(1, "GET", "http://local/suite");
    require(st_suite == 200 && body_suite == "SUITE_ALL_PASS",
            "suite failed: status=" + std::to_string(st_suite) + " body=" + body_suite);

    // Verify ENV-ISO-01 across two consecutive requests.
    auto [st_e1, b_e1] = sess.send_request(2, "GET", "http://local/env-iso?tag=req1");
    require(st_e1 == 200 &&
                b_e1 == R"({"hadPrev":false,"baseVal":"authorized-value","afterSet":"req1"})",
            "env-iso req1 mismatch: " + b_e1);
    auto [st_e2, b_e2] = sess.send_request(3, "GET", "http://local/env-iso?tag=req2");
    require(st_e2 == 200 &&
                b_e2 == R"({"hadPrev":false,"baseVal":"authorized-value","afterSet":"req2"})",
            "env-iso req2 leaked prior request mutation: " + b_e2);

    // Verify ALS-ISO-01 across passive stream await + timers + nextTick + setImmediate.
    auto [st_a1, b_a1] = sess.send_request(4, "POST", "http://local/als?id=alpha", "body-alpha");
    require(
        st_a1 == 200 &&
            b_a1 ==
                R"({"beforeBody":"alpha","txt":"body-alpha","afterBody":"alpha","afterTimer":"alpha","afterTick":"alpha","afterImm":"alpha"})",
        "ALS propagation mismatch: " + b_a1);

    // Verify F4: async crypto KDF callbacks preserve BOTH RequestToken (process.env) and ALS.
    auto [st_c1, b_c1] = sess.send_request(5, "GET", "http://local/async-crypto-ctx?tag=req-alpha");
    require(
        st_c1 == 200 &&
            b_c1 ==
                R"({"timer":{"env":"req-alpha","als":"req-alpha"},"pbkdf2":{"len":16,"env":"req-alpha","als":"req-alpha"},"scrypt":{"len":16,"env":"req-alpha","als":"req-alpha"},"hkdf":{"len":16,"env":"req-alpha","als":"req-alpha"},"afterAllEnv":"req-alpha","afterAllAls":"req-alpha"})",
        "async crypto ctx req1 mismatch: " + b_c1);
    auto [st_c2, b_c2] = sess.send_request(6, "GET", "http://local/async-crypto-ctx?tag=req-beta");
    require(
        st_c2 == 200 &&
            b_c2 ==
                R"({"timer":{"env":"req-beta","als":"req-beta"},"pbkdf2":{"len":16,"env":"req-beta","als":"req-beta"},"scrypt":{"len":16,"env":"req-beta","als":"req-beta"},"hkdf":{"len":16,"env":"req-beta","als":"req-beta"},"afterAllEnv":"req-beta","afterAllAls":"req-beta"})",
        "async crypto ctx req2 mismatch: " + b_c2);
}

void test_service_worker_syntax(const char* worker_path) {
    const std::string bundle = R"JS(
        let tailDoneCount = 0;
        let customSeen = 0;
        addEventListener('custom-ping', () => {
            customSeen += 1;
        });

        let dispatchOrder = [];
        function listenerB() {
            dispatchOrder.push('B');
        }
        addEventListener(
            'fetch',
            function listenerA(event) {
                const u = new URL(event.request.url);
                if (u.pathname !== '/dom') return;
                dispatchOrder.push('A');
                if (this !== globalThis) throw new Error('this !== globalThis');
                removeEventListener('fetch', listenerB);
            },
            { once: true },
        );
        addEventListener('fetch', listenerB);
        addEventListener('fetch', function listenerC(event) {
            const u = new URL(event.request.url);
            if (u.pathname === '/dom') {
                dispatchOrder.push('C');
                dispatchEvent(new Event('custom-ping'));
                const res = {
                    order: dispatchOrder.join(''),
                    customSeen,
                    thisOk: this === globalThis,
                    targetOk: event.target === globalThis,
                    currentTargetOk: event.currentTarget === globalThis,
                    phase: event.eventPhase,
                    isEvent: event instanceof Event,
                };
                dispatchOrder = [];
                event.respondWith(new Response(JSON.stringify(res), { status: 200 }));
                return;
            }
            if (u.pathname === '/wait-until') {
                const before = tailDoneCount;
                event.waitUntil(
                    new Promise((resolve) =>
                        setTimeout(() => {
                            tailDoneCount += 1;
                            resolve();
                        }, 30),
                    ),
                );
                event.respondWith(new Response(String(before), { status: 200 }));
                return;
            }
            if (u.pathname === '/ok') {
                // Verify user-constructed FetchEvent throws InvalidStateError.
                const synthetic = new FetchEvent('fetch', { request: event.request });
                let synthErr = '';
                try {
                    synthetic.respondWith(new Response('nope'));
                } catch (e) {
                    synthErr = e.name;
                }
                let passErr = '';
                try {
                    event.passThroughOnException();
                } catch (e) {
                    passErr = e.code;
                }
                event.respondWith(
                    new Response(JSON.stringify({ synthErr, passErr }), { status: 200 }),
                );
                // Duplicate respondWith must throw InvalidStateError.
                let dupErr = '';
                try {
                    event.respondWith(new Response('dup'));
                } catch (e) {
                    dupErr = e.name;
                }
                if (dupErr !== 'InvalidStateError') {
                    throw new Error('duplicate respondWith did not throw InvalidStateError: ' + dupErr);
                }
                return;
            }
            event.respondWith(new Response('sw-default', { status: 200 }));
        });
    )JS";

    WorkerSession sess;
    spawn_worker(worker_path, bundle,
                 WORKERLET_PROTOCOL_CAP_MODULE_WORKER | WORKERLET_PROTOCOL_CAP_SERVICE_WORKER,
                 false, {}, &sess);
    require(sess.ready, "service_worker_syntax worker failed READY: " + sess.error);
    require((sess.effective_caps & WORKERLET_PROTOCOL_CAP_SERVICE_WORKER) != 0,
            "worker did not confirm SERVICE_WORKER");
    require((sess.effective_caps & WORKERLET_PROTOCOL_CAP_MODULE_WORKER) != 0,
            "worker did not confirm MODULE_WORKER");

    // F5: DOM EventTarget semantics (custom events, { once: true }, removal during dispatch,
    // this/target/currentTarget/eventPhase). Run /dom first so { once: true } listenerA fires on
    // req1, removes listenerB mid-dispatch, and is absent on req2.
    auto [st_d1, b_d1] = sess.send_request(1, "GET", "http://local/dom");
    require(
        st_d1 == 200 &&
            b_d1 ==
                R"({"order":"AC","customSeen":1,"thisOk":true,"targetOk":true,"currentTargetOk":true,"phase":2,"isEvent":true})",
        "F5 dom req1 mismatch: " + b_d1);
    auto [st_d2, b_d2] = sess.send_request(2, "GET", "http://local/dom");
    require(
        st_d2 == 200 &&
            b_d2 ==
                R"({"order":"C","customSeen":2,"thisOk":true,"targetOk":true,"currentTargetOk":true,"phase":2,"isEvent":true})",
        "F5 dom req2 mismatch: " + b_d2);

    auto [st, body] = sess.send_request(3, "GET", "http://local/ok");
    require(st == 200 &&
                body == R"({"synthErr":"InvalidStateError","passErr":"ERR_UNSUPPORTED_OPERATION"})",
            "service_worker_syntax response mismatch: " + body);

    // F1: Delayed waitUntil() completes cleanly without poisoning the worker on subsequent
    // requests.
    auto [st_w1, b_w1] = sess.send_request(4, "GET", "http://local/wait-until");
    require(st_w1 == 200 && b_w1 == "0", "F1 waitUntil req1 mismatch: " + b_w1);
    // Allow background waitUntil timer (30ms) to complete before sending req2.
    workerlet_pollfd pfd{};
    pfd.fd = workerlet_worker_fd(sess.worker);
    pfd.events = POLLIN;
    workerlet::win32::workerlet_poll(&pfd, 1, 90);
    auto [st_w2, b_w2] = sess.send_request(5, "GET", "http://local/wait-until");
    require(st_w2 == 200 && b_w2 == "1", "F1 waitUntil req2 mismatch: " + b_w2);
}

void test_service_worker_respond_stops_propagation(const char* worker_path) {
    // R4: Service Workers §4.6.7 step 5 — once respondWith() claims the FetchEvent,
    // subsequent fetch listeners on the same dispatch MUST NOT run.
    const std::string bundle = R"JS(
        let calls = [];
        addEventListener('fetch', (event) => {
            calls = ['first'];
            event.respondWith(Promise.resolve().then(() => new Response(calls.join(','))));
        });
        addEventListener('fetch', () => {
            calls.push('second');
        });
    )JS";

    WorkerSession sess;
    spawn_worker(worker_path, bundle,
                 WORKERLET_PROTOCOL_CAP_MODULE_WORKER | WORKERLET_PROTOCOL_CAP_SERVICE_WORKER,
                 false, {}, &sess);
    require(sess.ready, "R4 sw worker failed READY: " + sess.error);
    auto [st1, b1] = sess.send_request(1, "GET", "http://local/");
    require(st1 == 200 && b1 == "first", "R4 req1 mismatch: " + b1);
    auto [st2, b2] = sess.send_request(2, "GET", "http://local/");
    require(st2 == 200 && b2 == "first", "R4 req2 mismatch: " + b2);
}

void test_host_policy_and_app_v2_isolation(const char* worker_path) {
    // NC-P1-4.1: compile_secret_snapshot allows permissions.env on workerlet/app-v4
    // without requiring "workerlet:env" in permissions.modules, while enforcing
    // Host environment allowlists.
    {
        const std::string_view host_names[] = {"API_KEY"};
        const workerlet::host::EnvironmentRequest env_reqs[] = {
            {"API_KEY", std::optional<std::string_view>("secret-v4"), std::nullopt},
        };
        workerlet::host::SecretSnapshotCompileInput v4_in;
        v4_in.application_id = "app-v4-env";
        v4_in.host_environment_names = host_names;
        v4_in.requests = env_reqs;
        const auto v4_res = workerlet::host::compile_secret_snapshot(v4_in);
        require(v4_res.ok && v4_res.snapshot.entries().size() == 1 &&
                    v4_res.snapshot.entries()[0].name == "API_KEY",
                "NC-P1-4.1: app-v4 secret snapshot must succeed without workerlet:env: " +
                    v4_res.error.message);
    }

    // NC-P1-4.2: app-v4 inherits Host defaults.compatibility.* when omitted,
    // and explicit "flags": [] opts out with a distinct app_config_digest.
    {
        workerlet::host::HostPolicy host;
        host.max_workers = 4;
        host.default_compatibility_date = "2026-12-01";
        host.default_compatibility_flags = {"nodejs_compat", "service_worker_syntax"};

        workerlet::host::AppRequest app_v4_inherit;
        app_v4_inherit.has_compatibility_flags = false;
        const auto res_inherit = workerlet::host::compile_policy(host, app_v4_inherit, {});
        require(res_inherit.ok && res_inherit.effective.nodejs_compat,
                "RA-P3-1: app-v4 omitted flags must inherit Host defaults");

        workerlet::host::AppRequest app_v4_optout;
        app_v4_optout.has_compatibility_flags = true;
        app_v4_optout.compatibility_flags = {};
        const auto res_optout = workerlet::host::compile_policy(host, app_v4_optout, {});
        require(res_optout.ok && !res_optout.effective.nodejs_compat &&
                    !res_optout.effective.service_worker_syntax &&
                    res_optout.effective.compatibility_flags.empty(),
                "NC-P2-3.2: app-v4 explicit flags:[] must opt out of Host defaults");
        require(res_optout.effective.app_config_digest != res_inherit.effective.app_config_digest,
                "RA-P3-1: app-v4 explicit flags:[] must have a distinct app_config_digest");

        // NC-P2-3.3: compatibility.date up to 2030-12-31 is accepted.
        const std::string date_2028 = R"({
            "apiVersion": "workerlet/app-v4",
            "compatibility": { "date": "2028-06-15", "flags": [] }
        })";
        require(workerlet::host::validate_config_json(workerlet::host::ConfigDocument::kApplication,
                                                      date_2028)
                    .ok,
                "NC-P2-3.3: 2028-06-15 compatibility.date must be accepted");
    }

    // NC-P1-4.2: LocalDevHost rejects retired workerlet/app-v2 + --compat-flag nodejs_compat.
    {
        workerlet::host::LocalDevHostOptions local_opts;
        local_opts.worker_path = worker_path;
        local_opts.listen = "127.0.0.1:0";
        local_opts.workers_override = 1;
        local_opts.workerlet_json_text = R"({"apiVersion":"workerlet/app-v2"})";
        local_opts.compat_flags = {"nodejs_compat"};
        workerlet::host::LocalDevHost local_host(local_opts);
        std::string local_err;
        const std::string stub = "export default { fetch() { return new Response('ok'); } };";
        const std::vector<std::uint8_t> stub_bytes(stub.begin(), stub.end());
        require(
            !local_host.start(stub_bytes, &local_err) &&
                local_err.find("workerlet/app-v4") != std::string::npos,
            "NC-P1-4.2: LocalDevHost must reject retired app-v2 + --compat-flag nodejs_compat: " +
                local_err);
    }
}

void test_async_kdf_teardown_safety(const char* worker_path) {
    // NC-P0-2: Teardown with in-flight async pbkdf2 / scrypt work MUST NOT trigger
    // heap-use-after-free under ASan or TOKEN LEAK on clean exit.
    const std::string bundle = R"JS(
        import crypto from 'node:crypto';
        export default {
            async fetch(req) {
                const url = new URL(req.url);
                if (url.pathname === '/inflight') {
                    // Launch multiple heavy async KDF jobs and immediately return 200
                    // so the host tears down the worker while jobs are queued/running.
                    for (let i = 0; i < 4; ++i) {
                        crypto.pbkdf2('pass', 'salt', 120000, 32, 'sha256', () => {});
                    }
                    return new Response('launched');
                }
                return new Response('ok');
            }
        };
    )JS";

    WorkerSession sess;
    spawn_worker(worker_path, bundle,
                 WORKERLET_PROTOCOL_CAP_MODULE_WORKER | WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT, false,
                 {}, &sess);
    require(sess.ready, "NC-P0-2 worker failed READY: " + sess.error);
    auto [st, body] = sess.send_request(1, "GET", "http://local/inflight");
    require(st == 200 && body == "launched", "NC-P0-2 launch response mismatch: " + body);
    // Destroy immediately while async pbkdf2 jobs are still in libuv's threadpool.
    workerlet_worker_shutdown(sess.worker);
    workerlet_worker_flush(sess.worker);
    workerlet_worker_destroy(sess.worker);
    sess.worker = nullptr;
}

void test_audit_security_and_conformance_contracts(const char* worker_path) {
    const std::string bundle = std::string(R"JS(
        import assert from 'node:assert/strict';
        import { AsyncLocalStorage } from 'node:async_hooks';
        import { Buffer } from 'node:buffer';
        import consoleMod from 'node:console';
        import crypto from 'node:crypto';
        import dc from 'node:diagnostics_channel';
        import events, { EventEmitter } from 'node:events';
        import moduleMod from 'node:module';
        import net from 'node:net';
        import path from 'node:path';
        import { Readable, Writable, Duplex, Transform, finished, pipeline } from 'node:stream';
        import streamPromises from 'node:stream/promises';
        import { StringDecoder } from 'node:string_decoder';
        import timersPromises from 'node:timers/promises';
        import urlMod from 'node:url';
        import qs from 'node:querystring';
        import util from 'node:util';
        import zlib from 'node:zlib';

        const als = new AsyncLocalStorage();

        export default {
            async fetch(req) {
                const u = new URL(req.url);
                const p = u.pathname;

                if (p === '/crypto') {
                    // NC-P1-1.1: AES-GCM 1-byte auth-tag forgery MUST fail; valid 16B tag passes.
                    const key = crypto.randomBytes(32);
                    const iv = crypto.randomBytes(12);
                    const cipher = crypto.createCipheriv('aes-256-gcm', key, iv);
                    const ct = Buffer.concat([cipher.update('top-secret'), cipher.final()]);
                    const tag = cipher.getAuthTag();
                    assert.strictEqual(tag.length, 16);

                    const decShort = crypto.createDecipheriv('aes-256-gcm', key, iv);
                    assert.throws(() => decShort.setAuthTag(Buffer.alloc(1)));
                    const decExplicit = crypto.createDecipheriv('aes-256-gcm', key, iv, { authTagLength: 16 });
                    assert.throws(() => decExplicit.setAuthTag(tag.subarray(0, 12)));
                    const decBad = crypto.createDecipheriv('aes-256-gcm', key, iv);
                    decBad.setAuthTag(Buffer.alloc(16, 0xff));
                    decBad.update(ct);
                    assert.throws(() => decBad.final());

                    // ChaCha20-Poly1305 strict 12B IV + 16B tag
                    const cc = crypto.createCipheriv('chacha20-poly1305', key, iv, { authTagLength: 16 });
                    cc.setAAD(Buffer.from('aad'));
                    const cct = Buffer.concat([cc.update('chacha-msg'), cc.final()]);
                    const ctag = cc.getAuthTag();
                    const dc2 = crypto.createDecipheriv('chacha20-poly1305', key, iv, { authTagLength: 16 });
                    dc2.setAAD(Buffer.from('aad'));
                    dc2.setAuthTag(ctag);
                    const cpt = Buffer.concat([dc2.update(cct), dc2.final()]).toString('utf8');
                    assert.strictEqual(cpt, 'chacha-msg');
                    assert.throws(() => crypto.createCipheriv('chacha20-poly1305', key, Buffer.alloc(8)));

                    // NC-P1-1.2 & 1.5: Ed25519 JWK import, createPublicKey strips private, createPrivateKey rejects public
                    const edPrivJwk = {
                        kty: 'OKP', crv: 'Ed25519',
                        d: 'nWGxne_9WmC6hEr0kuwsxERJxWl7MmkZcDusAxyuf2A',
                        x: '11qYAYKxCrfVS_7TyWQHOg7hcvPapiMlrwIaaPcHURo'
                    };
                    const privKey = crypto.createPrivateKey({ key: edPrivJwk, format: 'jwk' });
                    assert.strictEqual(privKey.type, 'private');
                    const pubKey = crypto.createPublicKey(privKey);
                    assert.strictEqual(pubKey.type, 'public');
                    const sig = crypto.sign(null, Buffer.from('hello'), privKey);
                    assert.strictEqual(crypto.verify(null, Buffer.from('hello'), pubKey, sig), true);
                    assert.throws(() => crypto.sign(null, Buffer.from('hello'), pubKey));
                    assert.throws(() => crypto.createPrivateKey(pubKey));

                    // NC-P1-1.3: randomFillSync rejects NaN / negative
                    const rb = Buffer.alloc(8);
                    assert.throws(() => crypto.randomFillSync(rb, 0, NaN));
                    assert.throws(() => crypto.randomFillSync(rb, -1, 4));

                    // NC-P1-1.4: RFC 7914 scrypt vector + quota check
                    const derived = crypto.scryptSync('password', 'NaCl', 64, { N: 1024, r: 8, p: 16 });
                    assert.strictEqual(
                        derived.toString('hex'),
                        'fdbabe1c9d3472007856e7190d01e9fe7c6ad7cbc8237830e77376634b373162' +
                        '2eaf30d92e22a3886ff109279d9830dac727afb94a83ee6d8360cbdfa2cc0640'
                    );
                    assert.throws(() => crypto.scryptSync('p', 's', 32, { N: 1024, r: 8, p: 999999 }));

                    // NC-P1-5: Streaming Decipheriv GCM auth failure emits 'error' in pipeline
                    const badDec = crypto.createDecipheriv('aes-256-gcm', key, iv);
                    badDec.setAuthTag(Buffer.alloc(16, 0xaa));
                    const src = Readable.from([ct], { objectMode: false });
                    const dst = new Writable({ write(_c, _e, cb) { cb(); } });
                    let pipeFailed = false;
                    try {
                        await streamPromises.pipeline(src, badDec, dst);
                    } catch {
                        pipeFailed = true;
                    }
                    assert.strictEqual(pipeFailed, true);

                    return new Response('crypto-ok');
                }

                if (p === '/isolation-throw') {
                    // NC-P1-2: Throwing inside nextTick and async KDF callback must NOT kill worker
                    process.nextTick(() => { throw new Error('tick-boom'); });
                    crypto.pbkdf2('p', 's', 1000, 16, 'sha256', () => { throw new Error('kdf-boom'); });
                    await new Promise((r) => setTimeout(r, 20));
                    return new Response('survived-throws');
                }

                if (p === '/isolation-check') {
                    // NC-P1-2: NUL-safe process.env key + ALS disable scoping + MessageChannel ALS
                    assert.strictEqual(process.env.BASE_TOKEN, 'alpha');
                    assert.strictEqual(process.env['BASE_TOKEN\0evil'], undefined);
                    let disabledInner;
                    let outerAfter;
                    als.run('outer', () => {
                        als.disable();
                        disabledInner = als.getStore();
                    });
                    als.run('concurrent-ok', () => {
                        outerAfter = als.getStore();
                    });
                    assert.strictEqual(disabledInner, undefined);
                    assert.strictEqual(outerAfter, 'concurrent-ok');

                    // MessageChannel concurrent senders preserve distinct ALS stores
                    const mc = new MessageChannel();
                    const seen = [];
                    const done = new Promise((resolve) => {
                        mc.port2.onmessage = (ev) => {
                            seen.push(ev.data + ':' + als.getStore());
                            if (seen.length === 2) resolve();
                        };
                    });
                    als.run('reqA', () => mc.port1.postMessage('mA'));
                    als.run('reqB', () => mc.port1.postMessage('mB'));
                    await done;
                    assert.deepStrictEqual(seen, ['mA:reqA', 'mB:reqB']);
                    return new Response('isolation-ok');
                }

                if (p === '/proto') {
)JS") + std::string(R"JS(
                    // NC-P1-3: PROTO-ISO-01 hardening
                    const savedU8 = globalThis.Uint8Array;
                    const savedArrIter = Array.prototype[Symbol.iterator];
                    try {
                        delete globalThis.Uint8Array;
                        const gz = zlib.gzipSync('hello-proto');
                        assert.strictEqual(zlib.gunzipSync(gz).toString('utf8'), 'hello-proto');

                        Array.prototype[Symbol.iterator] = () => { throw new Error('polluted'); };
                        let nestedVal;
                        als.run('outer', () => {
                            const als2 = new AsyncLocalStorage();
                            als2.run('inner', () => { nestedVal = als.getStore() + ':' + als2.getStore(); });
                        });
                        assert.strictEqual(nestedVal, 'outer:inner');

                        Object.prototype.signal = {};
                        Object.prototype.encoding = 'evil';
                        const r = new Readable({ read() { this.push(null); } });
                        const w = new Writable({ write(_c, _e, cb) { cb(); } });
                        const t = new Transform();
                        assert.ok(r && w && t);
                    } finally {
                        delete Object.prototype.signal;
                        delete Object.prototype.encoding;
                        Array.prototype[Symbol.iterator] = savedArrIter;
                        globalThis.Uint8Array = savedU8;
                    }
                    return new Response('proto-ok');
                }

                if (p === '/stream') {
                    // NC-P1-5.1: finished() & pipeline() premature close + signal option
                    const rPrem = new Readable({ read() {} });
                    const finP = streamPromises.finished(rPrem);
                    rPrem.destroy();
                    let finCode = '';
                    try { await finP; } catch (e) { finCode = e.code; }
                    assert.strictEqual(finCode, 'ERR_STREAM_PREMATURE_CLOSE');

                    const srcPrem = new Readable({ read() {} });
                    const dstPrem = new Writable({ write(_c, _e, cb) { cb(); } });
                    const pipeP = streamPromises.pipeline(srcPrem, dstPrem);
                    srcPrem.destroy();
                    let pipeCode = '';
                    try { await pipeP; } catch (e) { pipeCode = e.code; }
                    assert.strictEqual(pipeCode, 'ERR_STREAM_PREMATURE_CLOSE');
                    assert.strictEqual(dstPrem.destroyed, true);

                    const sigPipe = streamPromises.pipeline(
                        new Readable({ read() {} }),
                        new Writable({ write(_c, _e, cb) { cb(); } }),
                        { signal: AbortSignal.abort() },
                    );
                    let abortCode = '';
                    try { await sigPipe; } catch (e) { abortCode = e.code || e.name; }
                    assert.ok(abortCode.length > 0);

                    // NC-P1-5.2: Transform backpressure
                    const tx = new Transform({
                        readableHighWaterMark: 8,
                        writableHighWaterMark: 8,
                        transform(c, _e, cb) { cb(null, c); },
                    });
                    tx.write(Buffer.alloc(16, 65));
                    const secondRet = tx.write(Buffer.alloc(16, 66));
                    assert.strictEqual(secondRet, false);
                    assert.strictEqual(tx.read(8).length, 8);

                    // NC-P1-5.3: Aborted signal in Duplex/Transform ctor & allowHalfOpen
                    const dAborted = new Duplex({ signal: AbortSignal.abort(), read() {}, write(_c, _e, cb) { cb(); } });
                    dAborted.on('error', () => {});
                    assert.strictEqual(dAborted.destroyed, true);

                    const dHalf = new Duplex({ read() { this.push(null); }, write(_c, _e, cb) { cb(); } });
                    const readEnd = new Promise((r) => dHalf.once('end', r));
                    dHalf.resume();
                    await readEnd;
                    assert.strictEqual(dHalf.writable, true);
                    assert.strictEqual(dHalf.destroyed, false);

                    // NC-P1-5.4: cork/uncork, sync write ret=true, end('bad', cb) ordering, UTF-8 setEncoding
                    let drainCount = 0;
                    const wSync = new Writable({ highWaterMark: 16, write(_c, _e, cb) { cb(); } });
                    wSync.on('drain', () => drainCount++);
                    assert.strictEqual(wSync.write('hello'), true);
                    wSync.cork();
                    assert.strictEqual(wSync.writableCorked, 1);
                    wSync.uncork();
                    assert.strictEqual(wSync.writableCorked, 0);
                    await new Promise((r) => process.nextTick(r));
                    assert.strictEqual(drainCount, 0);

                    const order = [];
                    const wBad = new Writable({ write(_c, _e, cb) { cb(new Error('bad')); } });
                    wBad.on('error', () => order.push('error'));
                    wBad.on('close', () => order.push('close'));
                    wBad.end('x', (err) => order.push('end:' + (err ? err.message : 'ok')));
                    await new Promise((r) => setTimeout(r, 10));
                    assert.deepStrictEqual(order, ['end:bad', 'error', 'close']);

                    const rUtf8 = new Readable({ highWaterMark: 0, read() {} });
                    assert.strictEqual(rUtf8.readableHighWaterMark, 0);
                    rUtf8.setEncoding('utf8');
                    rUtf8.push(Buffer.from([0xe2, 0x82]));
                    rUtf8.push(Buffer.from([0xac]));
                    rUtf8.push(null);
                    let decoded = '';
                    for await (const chunk of rUtf8) decoded += chunk;
                    assert.strictEqual(decoded, '€');

                    return new Response('stream-ok');
                }

                if (p === '/conformance') {
                    // NC-P1-6.1: Buffer (Node.js v24 strict Uint8Array/Buffer validation)
                    assert.throws(() => Buffer.from('secret').equals(new DataView(new ArrayBuffer(0))), {
                        code: 'ERR_INVALID_ARG_TYPE',
                    });
                    assert.throws(() => Buffer.concat([new DataView(Uint8Array.from([65, 66]).buffer)]), {
                        code: 'ERR_INVALID_ARG_TYPE',
                    });
                    assert.strictEqual(Buffer.concat([Uint8Array.from([65, 66])]).toString(), 'AB');
                    assert.strictEqual(Buffer.from(new Uint16Array([1, 258])).toString('hex'), '0102');
                    const small = Buffer.alloc(2);
                    assert.strictEqual(small.write('€', 'utf8'), 0);
                    assert.throws(() => small.writeUInt8(256, 0));
                    assert.throws(() => small.readUIntBE(0, -2));
                    assert.strictEqual(Buffer.from(new ArrayBuffer(4), 0, NaN).length, 0);
                    assert.strictEqual(Buffer.from('hello').toString('utf8', 0, Infinity), 'hello');

                    // NC-P1-6.2: util
                    assert.strictEqual(util.isDeepStrictEqual(Uint8Array.from([1]).buffer, Uint8Array.from([2]).buffer), false);
                    assert.strictEqual(util.isDeepStrictEqual(new Error('a'), new Error('b')), false);
                    assert.strictEqual(util.isDeepStrictEqual(new Number(1), new Number(2)), false);
                    assert.strictEqual(util.isDeepStrictEqual(new Map([['k', 1]]), Object.create(Map.prototype)), false);
                    assert.strictEqual(util.isDeepStrictEqual(new DataView(Uint8Array.from([1, 2]).buffer), new DataView(Uint8Array.from([1, 3]).buffer)), false);
                    assert.strictEqual(util.inspect(new Date(NaN)), 'Invalid Date');
                    assert.strictEqual(await util.promisify(setTimeout)(1, 'ok'), 'ok');
                    const multi = util.promisify((cb) => cb(null, 'first', 'second'));
                    assert.strictEqual(await multi(), 'first');

                    // NC-P1-6.3 & NC-P2-5: url & qs
                    assert.throws(() => urlMod.fileURLToPath('file:///tmp/a%2fb'), { code: 'ERR_INVALID_FILE_URL_PATH' });
                    assert.strictEqual(urlMod.fileURLToPath(urlMod.pathToFileURL('/tmp/a%20b')), '/tmp/a%20b');
                    assert.strictEqual(urlMod.domainToUnicode('xn--bcher-kva.example'), 'bücher.example');
                    assert.deepStrictEqual(Object.keys(qs.parse('a=1&b=2&c=3', '&', '=', { maxKeys: 2 })), ['a', 'b']);

                    // NC-P1-6.4: events.on(EventTarget) & process.once+off
                    const et = new EventTarget();
                    const it = events.on(et, 'ping');
                    const pNext = it.next();
                    et.dispatchEvent(new Event('ping'));
                    const evRes = await pNext;
                    assert.strictEqual(evRes.done, false);
                    assert.strictEqual(evRes.value[0].type, 'ping');
                    const pendingNext = it.next();
                    await it.return();
                    assert.strictEqual((await pendingNext).done, true);

                    const fn = () => {};
                    process.once('auditEv', fn);
                    process.off('auditEv', fn);
                    assert.strictEqual(process.listenerCount('auditEv'), 0);

                    // NC-P2-4: zlib
)JS") + std::string(R"JS(
                    assert.strictEqual(zlib.createGzip() instanceof zlib.Gzip, true);
                    assert.strictEqual(zlib.inflateSync(Buffer.alloc(0)).length, 0);
                    assert.throws(() => zlib.gunzipSync(zlib.gzipSync('hello'), { maxOutputLength: 0 }));
                    const dict = Buffer.from('workerlet-preset-dict');
                    assert.strictEqual(
                        zlib.inflateSync(zlib.deflateSync('workerlet-preset-dict-hi', { dictionary: dict }), { dictionary: dict }).toString('utf8'),
                        'workerlet-preset-dict-hi'
                    );

                    // NC-P2-5 & NC-P3-3: path.win32 UNC, assert.throws ES6 class, StringDecoder utf16le, net, console, createRequire, scheduler
                    assert.strictEqual(path.win32.dirname('\\\\server\\share\\file.txt'), '\\\\server\\share\\');
                    assert.strictEqual(path.win32.basename('\\\\server\\share'), 'share');
                    assert.strictEqual(path.win32.parse('\\\\server\\share').base, '');
                    class CustomErr extends Error {}
                    assert.throws(() => assert.throws(() => { throw new TypeError('x'); }, CustomErr), assert.AssertionError);
                    const sd = new StringDecoder('utf16le');
                    const part1 = sd.write(Buffer.from([0x3d, 0xd8]));
                    const part2 = sd.write(Buffer.from([0x00, 0xde]));
                    assert.strictEqual(part1 + part2 + sd.end(), '😀');
                    assert.strictEqual(net.isIPv6('::1%'), false);
                    assert.strictEqual(typeof consoleMod.Console, 'function');
                    const reqFn = moduleMod.createRequire('/');
                    assert.throws(() => reqFn.resolve('fs'), { code: 'ERR_UNSUPPORTED_NODE_MODULE' });
                    await timersPromises.scheduler.wait(1);

                    // TracingChannel.traceCallback preserves callback `this`
                    const tc = dc.tracingChannel('audit-tc');
                    let seenThis;
                    tc.subscribe({ asyncStart() {} });
                    const ctxObj = { tag: 'cb-this' };
                    tc.traceCallback(function invoke(cb) { cb.call(ctxObj, null, 42); }, -1, {}, null, function onDone() { seenThis = this; });
                    assert.strictEqual(seenThis, ctxObj);

                    // RA-P0-1, RA-P1-2, RA-P1-3, RA-P2-2: RSA-PSS length guard, padding/saltLength,
                    // KeyObject.export(options.type), JWK consistency, strict Ed25519 PKCS#8, Hash outputLength
                    const rsaPrivJwk = {
                        kty: 'RSA',
                        n: 'laMZIcSDpldQ273hIvAHBrK0gbs5TNu4wC2y1mxCMz6MVCchoUY4FbvhTxM8XU4OIkXzrbTdYmJIaVBoNwIbOp3aBYMg4UbFUUUNSokfbmhx-81mPo0p_rUxRmMbybYArjlXk-q_0bUtcKIs1rE1PV-C0iYrQtEQaXt_3kOQCX1RtQBngSXRo77Gcxh6x7GgBNZQtPPDCNp7wd0DJiNN8jYBXZhCkryM5MEI72iO2W8Kfd_zgeRDfcNgUyypP3ST17xOzdOsc14H8TxCnwTFf9w2OPVaUDqGWzfLgwbNtFAcWVP2xjQ0FUrHagpLdBjg3k7hNtami8Y4ajnGYcAgDQ',
                        e: 'AQAB',
                        d: 'IeoIyKf25Iz2pQ8Yhygal5CKK7sIxhwod9oDpeh8aovbFzmVPC2jiX1_F8J21Hjb6DWtgGm1IVbALapNLGZ8UGE1aDlritNU5lH9rK5-YrImX1kSusuYwINFizvsMN_gsJwLdtlmJzvmdBg1jGU2eVX72vBOrsKecyHL_c6XRyb4xeHA3a1hBSTma4du_4Q4BCXMgvlDSyY9zglidpB1jFUxpKOn7ivHAR4cHZT0zxOFOvqeePekNf1UJ9iRi-4JFGsV6bx8BNCaWUVbqowiQ269wMhfMia4seliZhsxa0Pnv7NDxP8Ju95C-MY5JPN8Epg9rQby6R7zXklhlRJO2w',
                        p: 'ywbVThygzxxL9napJyj-7HUVLaNYTKJg2F_GOQpTVhYMWi8M9zRH0fmW6jaKskEQsKvRHyJyotAhhxKf6rLwt9BdovvfsSEwIVhEKEGks7UZNbkXvXPd84bRtJQeWZB_DaS0IgulcBcZJcWW-X97UxEEtsFZs8uTZRKpaMUkWB8',
                        q: 'vK4bilN-7CqSCojZ1G9kkxoK6JyRfMmRMMzUqKgJonJr_a_no2iGuHBG7J3gGqhonh09VJdRV-sgQZb87_hjMvIXIbF-Ig9kP55TXzqSmN7DSq_lv35-HZGweqV-dUCVuclz3XH1ZWIP58D0K5z_xpcAsDt7RwvCV2-B9aAOslM',
                        dp: 'gWlTobyhzCJvUSSF4c5B4BsparPJ3t9J9-HkigtI34CiUwHWs-QBO5hqV9R4R_MtXk_Gtp_QjnM4S87VXFa_FYudg_wks9VBxp9qonZlM59l-FaJCVvHyCjRltcrGU__jITFxUXDKFWw0-DEwTg_Nc2NQaixMue6hhyFG6E972U',
                        dq: 'fbSF1rfgNNn76JbageUhHbxZDjbZ20izuc6N1Dv4B0myVxct_bmzIAh1yEk6uKgA427ZoJUb9bZKDEjbBcn31UZjUOhe_7Q_dv81zplIeB7Z_9WG_Pj6bxrUeDHwOZAo8NmdnyjAdKZLsHzmcHQuGJIcPE20yVW1SemZrRrRD88',
                        qi: 'B6mypO_KTng8cnUo91008VR3Mf30_0_6tsiojGR75MYR2ZW8uHLv2fz2Aw8pCCRQYamgQNX1Hs5b8XXfxd1uBSJQDSbCITG7J7knJ3WuK-w1mHnOecWRiEOLhRf3sMHH_J99EOFlA_EVD69f0bo1iwpwQN7cHG47zyKdK2rjYmg',
                    };
                    const rsaPriv = crypto.createPrivateKey({ key: rsaPrivJwk, format: 'jwk' });
                    const rsaPub = crypto.createPublicKey(rsaPriv);
                    const rsaMsg = Buffer.from('reaudit-rsa-pss');
                    // Default RSA_PSS_SALTLEN_MAX_SIGN (-2) -> 222 bytes for RSA-2048 + SHA-256
                    const pssSig = crypto.sign('sha256', rsaMsg, {
                        key: rsaPriv,
                        padding: crypto.constants.RSA_PKCS1_PSS_PADDING,
                    });
                    assert.strictEqual(pssSig.length, 256);
                    assert.strictEqual(crypto.verify('sha256', rsaMsg, {
                        key: rsaPub,
                        padding: crypto.constants.RSA_PKCS1_PSS_PADDING,
                        saltLength: 222,
                    }, pssSig), true);
                    // RA-P0-1: 0-byte, 1-byte (ASan OOB guard), and trailing-byte signature must return false
                    assert.strictEqual(crypto.verify('sha256', rsaMsg, {
                        key: rsaPub,
                        padding: crypto.constants.RSA_PKCS1_PSS_PADDING,
                    }, Buffer.alloc(0)), false);
                    assert.strictEqual(crypto.verify('sha256', rsaMsg, {
                        key: rsaPub,
                        padding: crypto.constants.RSA_PKCS1_PSS_PADDING,
                    }, Buffer.alloc(1)), false);
                    assert.strictEqual(crypto.verify('sha256', rsaMsg, {
                        key: rsaPub,
                        padding: crypto.constants.RSA_PKCS1_PSS_PADDING,
                    }, Buffer.concat([pssSig, Buffer.from('FORGED')])), false);
                    // RA-P1-3: Invalid padding and negative saltLength < -2 must throw
                    assert.throws(() => crypto.sign('sha256', rsaMsg, { key: rsaPriv, padding: 999 }));
                    assert.throws(() => crypto.verify('sha256', rsaMsg, { key: rsaPub, padding: 999 }, pssSig));
                    assert.throws(() => crypto.sign('sha256', rsaMsg, {
                        key: rsaPriv,
                        padding: crypto.constants.RSA_PKCS1_PSS_PADDING,
                        saltLength: -999,
                    }));

                    // RA-P1-2: KeyObject.export honors options.type
                    const rsaPkcs8Pem = rsaPriv.export({ type: 'pkcs8', format: 'pem' });
                    assert.ok(rsaPkcs8Pem.startsWith('-----BEGIN PRIVATE KEY-----'));
                    const rsaRoundTrip = crypto.createPrivateKey(rsaPkcs8Pem);
                    assert.strictEqual(crypto.verify('sha256', rsaMsg, rsaPub, crypto.sign('sha256', rsaMsg, rsaRoundTrip)), true);
                    const rsaPkcs1PubPem = rsaPub.export({ type: 'pkcs1', format: 'pem' });
                    assert.ok(rsaPkcs1PubPem.startsWith('-----BEGIN RSA PUBLIC KEY-----'));
                    const ecPrivJwk = {
                        kty: 'EC',
                        crv: 'P-256',
                        x: 'waqX38qWD2JwT75XPwmFb7uAXag6We5r2XH6F0bgVz4',
                        y: 'mhSpqnoyQnKxXspyjcN92OrjFZkZC3Weh_XYFTCuhi0',
                        d: '4kdiVq3Voqgih6nSXyBMNEhniuRCsNcGaUbq9C-SnmY',
                    };
                    const ecPriv = crypto.createPrivateKey({ key: ecPrivJwk, format: 'jwk' });
                    const ecPub = crypto.createPublicKey(ecPriv);
                    const ecPkcs8Pem = ecPriv.export({ type: 'pkcs8', format: 'pem' });
                    assert.ok(ecPkcs8Pem.startsWith('-----BEGIN PRIVATE KEY-----'));
                    const ecRt = crypto.createPrivateKey(ecPkcs8Pem);
                    assert.strictEqual(crypto.verify('sha256', rsaMsg, ecPub, crypto.sign('sha256', rsaMsg, ecRt)), true);
                    const edPrivJwk2 = {
                        kty: 'OKP',
                        crv: 'Ed25519',
                        d: 'nWGxne_9WmC6hEr0kuwsxERJxWl7MmkZcDusAxyuf2A',
                        x: '11qYAYKxCrfVS_7TyWQHOg7hcvPapiMlrwIaaPcHURo',
                    };
                    const edPriv2 = crypto.createPrivateKey({ key: edPrivJwk2, format: 'jwk' });
                    const edPub2 = crypto.createPublicKey(edPriv2);
                    assert.throws(() => edPub2.export({ type: 'pkcs1', format: 'pem' }), {
                        code: 'ERR_CRYPTO_INCOMPATIBLE_KEY_OPTIONS',
                    });
                    // RA-P2-2: Mismatched Ed25519/EC JWK, trailing Ed25519 PKCS#8 byte, fixed-digest outputLength
                    const badEdJwk = Object.assign({}, edPriv2.export({ format: 'jwk' }), {
                        x: 'AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA',
                    });
                    assert.throws(() => crypto.createPrivateKey({ key: badEdJwk, format: 'jwk' }));
                    const badEcJwk = Object.assign({}, ecPriv.export({ format: 'jwk' }), {
                        d: 'AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA',
                    });
                    assert.throws(() => crypto.createPrivateKey({ key: badEcJwk, format: 'jwk' }));
                    const edPkcs8Der = edPriv2.export({ type: 'pkcs8', format: 'der' });
                    assert.throws(() => crypto.createPrivateKey({
                        key: Buffer.concat([edPkcs8Der, Buffer.from([0x00])]),
                        format: 'der',
                        type: 'pkcs8',
                    }));
                    assert.throws(() => crypto.createHash('sha256', { outputLength: 16 }));

                    // RA-P1-1: Detached Buffer/ArrayBuffer throws TypeError (not 0-byte hash/gzip)
                    const abDet = new ArrayBuffer(8);
                    const detachedBuf = Buffer.from(abDet);
                    structuredClone(abDet, { transfer: [abDet] });
                    assert.throws(() => crypto.createHash('sha256').update(detachedBuf), TypeError);
                    assert.throws(() => zlib.gzipSync(detachedBuf), TypeError);

                    // RA-P2-3: Zlib per-mode windowBits (Node.js v24: 8..15, 9..15 for gzip)
                    const rawDef = zlib.deflateRawSync('hello-wb', { windowBits: 15 });
                    assert.strictEqual(zlib.inflateRawSync(rawDef, { windowBits: 15 }).toString(), 'hello-wb');
                    const gz15 = zlib.gzipSync('hello-wb', { windowBits: 15 });
                    assert.strictEqual(zlib.unzipSync(gz15, { windowBits: 15 }).toString(), 'hello-wb');
                    const wb10 = zlib.deflateSync('hello-wb10', { windowBits: 10 });
                    assert.strictEqual(zlib.inflateSync(wb10, { windowBits: 10 }).toString(), 'hello-wb10');
                    assert.throws(() => zlib.deflateRawSync('hi', { windowBits: -15 }), { code: 'ERR_OUT_OF_RANGE' });
                    assert.throws(() => zlib.gzipSync('hi', { windowBits: 31 }), { code: 'ERR_OUT_OF_RANGE' });
                    assert.throws(() => zlib.deflateSync('hi', { windowBits: 99 }), { code: 'ERR_OUT_OF_RANGE' });

                    // RA-P1-6 & RA-P2-4: Buffer subarray ToIntegerOrInfinity, fill/copy Infinity & DataView
                    const hb = Buffer.from('hello');
                    assert.strictEqual(hb.subarray(NaN).toString(), 'hello');
                    assert.strictEqual(hb.subarray('-2').toString(), 'lo');
                    assert.strictEqual(hb.subarray(1.6, 3.2).toString(), 'el');
                    const dvTgt = new DataView(new ArrayBuffer(5));
                    assert.strictEqual(hb.copy(dvTgt, 0, 0, Infinity), 5);
                    assert.strictEqual(Buffer.from(dvTgt.buffer).toString(), 'hello');
                    const fillB = Buffer.alloc(4);
                    fillB.fill(65, 0, Infinity);
                    assert.strictEqual(fillB.toString(), 'AAAA');

                    // RA-P0-2: Writable cork/uncork and async+sync drain (no deadlock)
                    const corkW = new Writable({ highWaterMark: 4, write(_c, _e, cb) { cb(); } });
                    let corkDrained = false;
                    corkW.once('drain', () => { corkDrained = true; });
                    corkW.cork();
                    assert.strictEqual(corkW.write('123456'), false);
                    corkW.uncork();
                    await new Promise((r) => setTimeout(r, 10));
                    assert.strictEqual(corkDrained, true);
                    assert.strictEqual(corkW.writableNeedDrain, false);

                    let writeIdx = 0;
                    const mixedW = new Writable({
                        highWaterMark: 4,
                        write(_c, _e, cb) {
                            if (writeIdx++ === 0) setTimeout(cb, 5);
                            else cb();
                        },
                    });
                    let mixedDrained = false;
                    mixedW.once('drain', () => { mixedDrained = true; });
                    assert.strictEqual(mixedW.write('12345'), false);
                    assert.strictEqual(mixedW.write('ab'), false);
                    await new Promise((r) => setTimeout(r, 25));
                    assert.strictEqual(mixedDrained, true);
                    assert.strictEqual(mixedW.writableNeedDrain, false);

                    // RA-P1-4: Transform highWaterMark: 0 + push-and-cb backpressure
                    const pt0 = new Transform({
                        highWaterMark: 0,
                        transform(c, _e, cb) { cb(null, c); },
                    });
                    const pt0Chunks = [];
                    const pt0End = new Promise((r) => pt0.once('end', r));
                    pt0.on('data', (c) => pt0Chunks.push(c.toString()));
                    pt0.write('zero-hwm');
                    pt0.end();
                    await pt0End;
                    assert.deepStrictEqual(pt0Chunks, ['zero-hwm']);

                    const pushTx = new Transform({
                        readableHighWaterMark: 4,
                        writableHighWaterMark: 4,
                        transform(chunk, _enc, cb) {
                            this.push(chunk);
                            cb();
                        },
                    });
                    assert.strictEqual(pushTx.write(Buffer.alloc(8, 65)), false);
                    assert.strictEqual(pushTx.write(Buffer.alloc(8, 66)), false);
                    assert.strictEqual(pushTx.writableLength, 16);

                    // RA-P1-5: Unstarted MessagePort preserves sender's ALS snapshot across port.start()
                    // and maintains strict FIFO order with messages posted synchronously after start().
                    const mc2 = new MessageChannel();
                    als.run('reqA', () => mc2.port1.postMessage('mA'));
                    als.run('reqB', () => mc2.port1.postMessage('mB'));
                    const seenQueued = [];
                    const queuedDone = new Promise((resolve) => {
                        als.run('reqStarter', () => {
                            mc2.port2.onmessage = (ev) => {
                                seenQueued.push(ev.data + ':' + als.getStore());
                                if (seenQueued.length === 3) resolve();
                            };
                        });
                    });
                    als.run('reqC', () => mc2.port1.postMessage('mC'));
                    await queuedDone;
                    assert.deepStrictEqual(seenQueued, ['mA:reqA', 'mB:reqB', 'mC:reqC']);

                    // RA-P2-4: stream.finished on lazy crypto handle + H1 flowing non-retention + prototype pollution guards
)JS") + std::string(R"JS(
                    const hashStream = crypto.createHash('sha256');
                    const hashFin = streamPromises.finished(hashStream);
                    let hashEmitted = 0;
                    hashStream.on('data', (chunk) => { hashEmitted += chunk.length; });
                    hashStream.end('abc');
                    await hashFin;
                    assert.strictEqual(hashEmitted, 32);
                    assert.strictEqual(hashStream.read(), null);

                    // H1: Cipheriv flowing mode does not retain emitted chunks in st.chunks
                    const h1Key = crypto.randomBytes(32);
                    const h1Iv = crypto.randomBytes(12);
                    const h1Cipher = crypto.createCipheriv('aes-256-gcm', h1Key, h1Iv);
                    let h1Emitted = 0;
                    h1Cipher.on('data', (chunk) => { h1Emitted += chunk.length; });
                    for (let i = 0; i < 4; ++i) {
                        h1Cipher.write(Buffer.alloc(16384, i));
                    }
                    h1Cipher.end();
                    assert.strictEqual(h1Emitted, 65536);
                    assert.strictEqual(h1Cipher.read(), null);

                    // H1: Paused writes drain in FIFO order when once('data') then on('data') attach
                    const h1Paused = crypto.createCipheriv('aes-256-gcm', h1Key, h1Iv);
                    h1Paused.write(Buffer.alloc(16384, 1));
                    h1Paused.write(Buffer.alloc(16384, 2));
                    let h1OnceBytes = 0;
                    h1Paused.once('data', (chunk) => { h1OnceBytes += chunk.length; });
                    assert.strictEqual(h1OnceBytes, 16384);
                    let h1DrainBytes = 0;
                    h1Paused.on('data', (chunk) => { h1DrainBytes += chunk.length; });
                    assert.strictEqual(h1DrainBytes, 16384);
                    assert.strictEqual(h1Paused.read(), null);

                    // H1: destroy() releases any buffered chunks
                    const h1Destroyed = crypto.createCipheriv('aes-256-gcm', h1Key, h1Iv);
                    h1Destroyed.write(Buffer.alloc(1024, 3));
                    h1Destroyed.destroy();
                    assert.strictEqual(h1Destroyed.read(), null);

                    const mapA = new Map([['a', 1]]);
                    const mapB = new Map([['a', 1]]);
                    const setA = new Set([1, 2]);
                    const setB = new Set([1, 2]);
                    const savedIter2 = Array.prototype[Symbol.iterator];
                    try {
                        Object.prototype.signal = AbortSignal.abort();
                        Array.prototype[Symbol.iterator] = () => { throw new Error('polluted'); };
                        await timersPromises.setTimeout(1);
                        const evOnceTarget = new EventEmitter();
                        const onceP = events.once(evOnceTarget, 'ok');
                        evOnceTarget.emit('ok', 7);
                        assert.deepStrictEqual(await onceP, [7]);
                        assert.strictEqual(util.isDeepStrictEqual(mapA, mapB), true);
                        assert.strictEqual(util.isDeepStrictEqual(setA, setB), true);
                        assert.ok(util.inspect(mapA).includes('a'));
                    } finally {
                        delete Object.prototype.signal;
                        Array.prototype[Symbol.iterator] = savedIter2;
                    }

                    return new Response('conformance-ok');
                }

                return new Response('not-found', { status: 404 });
            }
        };
    )JS");

    WorkerSession sess;
    spawn_worker(worker_path, bundle,
                 WORKERLET_PROTOCOL_CAP_MODULE_WORKER | WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT, false,
                 {{"BASE_TOKEN", "alpha"}}, &sess);
    require(sess.ready, "audit conformance worker failed READY: " + sess.error);

    auto [s1, b1] = sess.send_request(1, "GET", "http://local/crypto");
    require(s1 == 200 && b1 == "crypto-ok",
            "crypto audit failed: status=" + std::to_string(s1) + " body=" + b1);
    auto [s2, b2] = sess.send_request(2, "GET", "http://local/isolation-throw");
    require(s2 == 200 && b2 == "survived-throws", "isolation-throw failed: " + b2);
    auto [s3, b3] = sess.send_request(3, "GET", "http://local/isolation-check");
    require(s3 == 200 && b3 == "isolation-ok", "isolation-check failed: " + b3);
    auto [s4, b4] = sess.send_request(4, "GET", "http://local/proto");
    require(s4 == 200 && b4 == "proto-ok", "proto audit failed: " + b4);
    auto [s5, b5] = sess.send_request(5, "GET", "http://local/stream");
    require(s5 == 200 && b5 == "stream-ok", "stream audit failed: " + b5);
    auto [s6, b6] = sess.send_request(6, "GET", "http://local/conformance");
    require(s6 == 200 && b6 == "conformance-ok", "conformance audit failed: " + b6);
}

void test_service_worker_is_trusted(const char* worker_path) {
    // NC-P2-2: Host-dispatched FetchEvent has isTrusted === true; user-constructed has false.
    const std::string bundle = R"JS(
        addEventListener('fetch', (event) => {
            const userEv = new FetchEvent('fetch', { request: event.request });
            event.respondWith(new Response(String(event.isTrusted) + ':' + String(userEv.isTrusted)));
        });
    )JS";

    WorkerSession sess;
    spawn_worker(worker_path, bundle,
                 WORKERLET_PROTOCOL_CAP_MODULE_WORKER | WORKERLET_PROTOCOL_CAP_SERVICE_WORKER,
                 false, {}, &sess);
    require(sess.ready, "NC-P2-2 sw worker failed READY: " + sess.error);
    auto [st, body] = sess.send_request(1, "GET", "http://local/");
    require(st == 200 && body == "true:false", "NC-P2-2 isTrusted mismatch: " + body);
}

void spawn_worker_with_binding(const char* worker_path, const std::string& binding_id,
                               const std::string& env_name, const std::string& binding_src,
                               const std::string& user_src, uint32_t compat_caps,
                               WorkerSession* out) {
    workerlet_worker_config cfg{};
    workerlet_worker_config_init(&cfg);
    cfg.worker_path = worker_path;
    cfg.strict_sandbox = 0;
    cfg.request_timeout_ms = 10000;

    workerlet_protocol_options opts{};
    require(workerlet_protocol_options_init(&opts, sizeof(opts)) == WORKERLET_OK, "init opts");
    opts.descriptor_version = WORKERLET_PROTOCOL_DESCRIPTOR_VERSION_2;
    opts.capabilities = compat_caps;

    workerlet_binding_env_entry env_entry{};
    env_entry.binding_id = binding_id.c_str();
    env_entry.env_name = env_name.c_str();

    workerlet_module_worker_options mw{};
    mw.struct_size = sizeof(mw);
    mw.version = WORKERLET_MODULE_WORKER_OPTIONS_VERSION;
    mw.tail_timeout_ms = 2000;
    mw.max_active_tails = 8;
    mw.binding_env_entries = &env_entry;
    mw.binding_env_count = 1;
    opts.module_worker = &mw;

    require(workerlet_worker_spawn_ex(&cfg, &opts, &out->worker) == WORKERLET_OK,
            "spawn_worker_with_binding failed");

    workerlet::host::EffectiveBinding b;
    b.id = binding_id;
    b.package.source = binding_src;
    b.request.config_json = "{}";
    b.profiles = {"network-client"};
    std::vector<workerlet::host::EffectiveBinding> bindings;
    bindings.push_back(std::move(b));
    std::string b_err;
    require(workerlet::host::load_effective_bindings_into_worker(out->worker, bindings, &b_err),
            "load_effective_bindings_into_worker failed: " + b_err);

    require(workerlet_worker_load_bundle_named(
                out->worker, reinterpret_cast<const uint8_t*>(user_src.data()), user_src.size(),
                "file:///binding-compat-test.js") == WORKERLET_OK,
            "load_bundle_named failed");
    out->pump_until_ready();
}

void test_service_worker_global_bindings_and_collisions(const char* worker_path) {
    // RA-P2-1 & RA-P2-5(1): Valid Binding mounts on globalThis.KV; colliding envName
    // ("fetch" own property AND "addEventListener" inherited from EventTarget.prototype)
    // must fail closed before READY.
    const std::string binding_src = R"JS(
        export default function createBinding() {
            return {
                async ping(arg) { return 'pong:' + String(arg); }
            };
        }
    )JS";
    const std::string sw_user_src = R"JS(
        addEventListener('fetch', (event) => {
            event.respondWith((async () => {
                const desc = Object.getOwnPropertyDescriptor(globalThis, 'KV');
                const reply = await globalThis.KV.ping('sw');
                return new Response(JSON.stringify({
                    reply,
                    enumerable: desc.enumerable,
                    writable: desc.writable,
                    configurable: desc.configurable,
                }));
            })());
        });
    )JS";

    {
        WorkerSession ok_sess;
        spawn_worker_with_binding(
            worker_path, "kv", "KV", binding_src, sw_user_src,
            WORKERLET_PROTOCOL_CAP_MODULE_WORKER | WORKERLET_PROTOCOL_CAP_SERVICE_WORKER, &ok_sess);
        require(ok_sess.ready, "RA-P2-5 valid SW global binding failed READY: " + ok_sess.error);
        auto [st, body] = ok_sess.send_request(1, "GET", "http://local/");
        require(
            st == 200 &&
                body ==
                    R"({"reply":"pong:sw","enumerable":false,"writable":false,"configurable":false})",
            "RA-P2-5 valid SW global binding mismatch: " + body);
    }

    // Collision with own global property ("fetch") must fail closed before READY.
    {
        WorkerSession col_own;
        spawn_worker_with_binding(
            worker_path, "kv", "fetch", binding_src, sw_user_src,
            WORKERLET_PROTOCOL_CAP_MODULE_WORKER | WORKERLET_PROTOCOL_CAP_SERVICE_WORKER, &col_own);
        require(!col_own.ready && col_own.failed &&
                    col_own.error.find("collides") != std::string::npos,
                "RA-P2-5 own global collision 'fetch' must fail closed: " + col_own.error);
    }

    // RA-P2-1: Collision with inherited EventTarget.prototype property ("addEventListener")
    // must fail closed before READY.
    {
        WorkerSession col_proto;
        spawn_worker_with_binding(worker_path, "kv", "addEventListener", binding_src, sw_user_src,
                                  WORKERLET_PROTOCOL_CAP_MODULE_WORKER |
                                      WORKERLET_PROTOCOL_CAP_SERVICE_WORKER,
                                  &col_proto);
        require(!col_proto.ready && col_proto.failed &&
                    col_proto.error.find("collides") != std::string::npos,
                "RA-P2-1 prototype collision 'addEventListener' must fail closed: " +
                    col_proto.error);
    }
}

void test_binding_runtime_nodejs_compat_isolation(const char* worker_path) {
    // RA-P2-5(3): Trusted Binding Runtime (workerlet/binding-v2) must NOT see nodejs_compat
    // globals or node:* modules even when the User Runtime enables nodejs_compat.
    const std::string binding_src = R"JS(
        export default function createBinding() {
            return {
                async probe() {
                    let importErr = '';
                    try {
                        await import('node:crypto');
                    } catch (e) {
                        importErr = String(e && e.message ? e.message : e);
                    }
                    return JSON.stringify({
                        hasProcess: typeof globalThis.process !== 'undefined',
                        hasBuffer: typeof globalThis.Buffer !== 'undefined',
                        hasGlobal: typeof globalThis.global !== 'undefined',
                        hasSetImmediate: typeof globalThis.setImmediate !== 'undefined',
                        importDenied: importErr.length > 0,
                    });
                }
            };
        }
    )JS";
    const std::string user_src = R"JS(
        import crypto from 'node:crypto';
        export default {
            async fetch(_req, env) {
                const bindingState = JSON.parse(await env.PROBE.probe());
                return new Response(JSON.stringify({
                    userHasNode: typeof process === 'object' && typeof Buffer === 'function' &&
                                 typeof crypto.createHash === 'function',
                    bindingState,
                }));
            }
        };
    )JS";

    WorkerSession sess;
    spawn_worker_with_binding(
        worker_path, "probe", "PROBE", binding_src, user_src,
        WORKERLET_PROTOCOL_CAP_MODULE_WORKER | WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT, &sess);
    require(sess.ready, "RA-P2-5 binding isolation worker failed READY: " + sess.error);
    auto [st, body] = sess.send_request(1, "GET", "http://local/");
    require(
        st == 200 &&
            body ==
                R"({"userHasNode":true,"bindingState":{"hasProcess":false,"hasBuffer":false,"hasGlobal":false,"hasSetImmediate":false,"importDenied":true}})",
        "RA-P2-5 binding isolation mismatch: " + body);
}

void test_bytecode_bare_and_node_prefix_singleton(const char* worker_path) {
    // RA-P2-5(2): Precompiled bytecode importing both 'crypto' and 'node:crypto' loads cleanly
    // and resolves to the exact same singleton module instance (c1 === c2).
    const std::string src = R"JS(
        import c1 from 'crypto';
        import c2 from 'node:crypto';
        export default {
            fetch() {
                return new Response(String(c1 === c2) + ':' + c1.createHash('sha256').update('ok').digest('hex').slice(0, 8));
            }
        };
    )JS";
    const char* src_name = "file:///bytecode-singleton.mjs";

    workerlet_compile_options copts{};
    require(workerlet_compile_options_init(&copts, sizeof(copts)) == WORKERLET_OK,
            "compile_options_init");
    copts.worker_path = worker_path;
    copts.source_name = src_name;
    copts.strict_sandbox = 0;

    workerlet_compile_result compiled{};
    require(workerlet_compile_module_bytecode(&copts, reinterpret_cast<const uint8_t*>(src.data()),
                                              src.size(), &compiled) == WORKERLET_OK,
            "RA-P2-5 workerlet_compile_module_bytecode failed");
    require(compiled.data != nullptr && compiled.size > 0, "empty compiled bytecode");

    int64_t source_handle = -1;
    require(workerlet_immutable_source_create(reinterpret_cast<const uint8_t*>(src.data()),
                                              src.size(), &source_handle) == WORKERLET_OK,
            "workerlet_immutable_source_create failed");

    WorkerSession sess;
    workerlet_worker_config cfg{};
    workerlet_worker_config_init(&cfg);
    cfg.worker_path = worker_path;
    cfg.strict_sandbox = 0;
    cfg.request_timeout_ms = 10000;

    workerlet_protocol_options opts{};
    require(workerlet_protocol_options_init(&opts, sizeof(opts)) == WORKERLET_OK, "init opts");
    opts.descriptor_version = WORKERLET_PROTOCOL_DESCRIPTOR_VERSION_3;
    opts.capabilities = WORKERLET_PROTOCOL_CAP_MODULE_WORKER | WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT;
    opts.borrowed_source_handle = source_handle;
    opts.borrowed_source_size = src.size();
    workerlet_module_worker_options mw{};
    mw.struct_size = sizeof(mw);
    mw.version = WORKERLET_MODULE_WORKER_OPTIONS_VERSION;
    mw.tail_timeout_ms = 2000;
    mw.max_active_tails = 8;
    opts.module_worker = &mw;

    const workerlet_result spawn_rc = workerlet_worker_spawn_ex(&cfg, &opts, &sess.worker);
    workerlet_immutable_source_close(source_handle);
    require(spawn_rc == WORKERLET_OK, "spawn bytecode worker failed");
    require(workerlet_worker_load_trusted_bytecode_named(sess.worker, compiled.data, compiled.size,
                                                         src_name) == WORKERLET_OK,
            "load_trusted_bytecode_named failed");
    workerlet_compile_result_free(&compiled);

    sess.pump_until_ready();
    require(sess.ready, "RA-P2-5 bytecode worker failed READY: " + sess.error);
    auto [st, body] = sess.send_request(1, "GET", "http://local/");
    require(st == 200 && body == "true:2689367b", "RA-P2-5 bytecode singleton mismatch: " + body);
}

void test_pr31_zlib_stream_timers_and_isolation_contracts(const char* worker_path) {
    // Permanent cross-platform assertions for ZLIB-STREAM-01, TIMER-ISO-01,
    // diagnostics_channel settled-scope safety, Readable.push non-infinite loop,
    // util.inspect(Buffer) circular/large-buffer safety, and per-request default isolation.
    const std::string src = R"JS(
        import assert from 'node:assert';
        import async_hooks from 'node:async_hooks';
        import bufferMod, { Buffer } from 'node:buffer';
        import dc from 'node:diagnostics_channel';
        import eventsMod from 'node:events';
        import stream, { Readable, Writable, Duplex } from 'node:stream';
        import util from 'node:util';
        import zlib from 'node:zlib';

        // HOOK-ISO-01: top-level createHook().enable() must fail closed.
        let topLevelHookBlocked = false;
        try {
            async_hooks.createHook({ init() {} }).enable();
        } catch (err) {
            topLevelHookBlocked = err instanceof TypeError;
        }

        let sharedTimer = null;
        let sharedTimerHits = 0;
        let req1HookInitCount = 0;

        export default {
            async fetch(request) {
                const url = new URL(request.url);
                if (url.pathname === '/req1') {
                    assert.strictEqual(topLevelHookBlocked, true);
                    // HOOK-ISO-01: enable a hook in /req1 without disabling it;
                    // clear_request_env must auto-unload it before /req2 runs.
                    async_hooks.createHook({
                        init() { req1HookInitCount++; },
                    }).enable();
                    await Promise.resolve(1);
                    assert.ok(req1HookInitCount > 0);
                    // 1. ZLIB-STREAM-01: incremental flush, reset, close, subclassing, Z_BLOCK fail-closed
                    class SubGzip extends zlib.Gzip {}
                    const gz = new SubGzip();
                    const chunks = [];
                    gz.on('data', (c) => chunks.push(c));
                    gz.write('hello ');
                    await new Promise((r) => gz.flush(zlib.constants.Z_SYNC_FLUSH, r));
                    assert.ok(chunks.length >= 1, 'Z_SYNC_FLUSH must emit bytes before end()');
                    const flushedLen = Buffer.concat(chunks).length;
                    assert.ok(flushedLen > 10);
                    const ended = new Promise((r) => gz.once('end', r));
                    gz.end('world');
                    await ended;
                    assert.strictEqual(zlib.gunzipSync(Buffer.concat(chunks)).toString('utf8'), 'hello world');
                    const zBlock = zlib.createGzip();
                    zBlock.write('block-flush');
                    await new Promise((r) => zBlock.flush(zlib.constants.Z_BLOCK, r));
                    zBlock.end();
                    // One-shot finishFlush Z_SYNC_FLUSH on truncated payload
                    const full = zlib.deflateSync('truncated-prefix-test');
                    const partial = zlib.inflateSync(full.subarray(0, full.length - 4), {
                        finishFlush: zlib.constants.Z_SYNC_FLUSH,
                    });
                    assert.ok(partial.length > 0);
                    // Idempotent close(cb) + reset()
                    const z2 = zlib.createDeflate();
                    z2.write('abc');
                    z2.reset();
                    let closedCount = 0;
                    await new Promise((r) => z2.close(() => { closedCount++; r(); }));
                    await new Promise((r) => z2.close(() => { closedCount++; r(); }));
                    assert.strictEqual(closedCount, 2);
                    // 1-byte Unzip EOF must fail with Z_DATA_ERROR (PR31-RA-P2-1)
                    const uz = zlib.createUnzip();
                    const uzErr = await new Promise((resolve) => {
                        uz.once('error', resolve);
                        uz.once('end', () => resolve(null));
                        uz.write(Buffer.from([0x1f]));
                        uz.end();
                    });
                    assert.ok(uzErr && uzErr.code === 'Z_BUF_ERROR', '1-byte Unzip EOF must emit Z_BUF_ERROR');

                    // 2. Readable.push() inside _read() must not spin infinitely
                    let produced = 0;
                    const r = new Readable({
                        highWaterMark: 4,
                        read() {
                            while (produced < 100 && this.push(Buffer.from('abcd'))) {
                                produced++;
                            }
                            if (produced >= 100) this.push(null);
                        },
                    });
                    const firstOne = await r.take(1).toArray();
                    assert.strictEqual(firstOne.length, 1);
                    assert.ok(produced < 50, 'push() backpressure must stop _read() early');

                    // 3. duplexPair backpressure + destroy wakeup
                    const [d0, d1] = stream.duplexPair({ highWaterMark: 4 });
                    let writeResolved = false;
                    d0.write(Buffer.alloc(16, 65), () => { writeResolved = true; });
                    assert.strictEqual(d1.read(16).length, 16);
                    await new Promise((r2) => setTimeout(r2, 5));
                    assert.strictEqual(writeResolved, true);
                    d0.destroy();
                    d1.destroy();

                    // 4. util.inspect(Buffer) circular + large buffer + revoked Proxy safety
                    const cb = Buffer.from('ab');
                    cb.self = cb;
                    assert.ok(util.inspect(cb).includes('[Circular'));
                    const big = Buffer.alloc(1024 * 1024);
                    big.extraTag = 'kept';
                    const bigStr = util.inspect(big);
                    assert.ok(bigStr.includes('more bytes'));
                    assert.ok(bigStr.includes('extraTag'));
                    const rev = Proxy.revocable({}, {});
                    rev.revoke();
                    assert.strictEqual(util.inspect(rev.proxy), '<Revoked Proxy>');

                    // 5. Writable[Symbol.hasInstance] receiver check + Buffer.lastIndexOf edge cases
                    class SubW1 extends Writable {}
                    class SubW2 extends Writable {}
                    assert.strictEqual(new Duplex() instanceof Writable, true);
                    assert.strictEqual(new SubW1() instanceof Writable, true);
                    assert.strictEqual(new SubW1() instanceof SubW2, false);
                    assert.strictEqual(new Duplex() instanceof SubW2, false);
                    assert.strictEqual(Buffer.from('abc').lastIndexOf('c', -Infinity), -1);
                    assert.strictEqual(Buffer.from('abc').lastIndexOf(''), 3);
                    assert.strictEqual(Buffer.alloc(0).lastIndexOf(''), 0);

                    // 6. Per-request mutable overrides + process listener isolation + unref timer
                    bufferMod.INSPECT_MAX_BYTES = 2;
                    stream.setDefaultHighWaterMark(false, 4096);
                    eventsMod.EventEmitter.defaultMaxListeners = 42;
                    eventsMod.EventEmitter.captureRejections = true;
                    assert.strictEqual(bufferMod.INSPECT_MAX_BYTES, 2);
                    assert.strictEqual(stream.getDefaultHighWaterMark(false), 4096);
                    assert.strictEqual(eventsMod.EventEmitter.defaultMaxListeners, 42);
                    assert.strictEqual(eventsMod.EventEmitter.captureRejections, true);
                    process.on('uncaughtException', () => {});
                    assert.strictEqual(process.listenerCount('uncaughtException'), 1);
                    const unrefT = setTimeout(() => {}, 60000);
                    unrefT.unref();
                    assert.strictEqual(unrefT.hasRef(), false);
                    sharedTimer = setTimeout(() => { sharedTimerHits++; }, 20);
                    sharedTimer.unref();

                    // 7. diagnostics_channel subscriber error stays request-scoped
                    const ch = dc.channel('pr31-iso');
                    let req1SawErr = false;
                    process.once('uncaughtException', () => { req1SawErr = true; });
                    const badSub = () => { throw new Error('sub-boom'); };
                    ch.subscribe(badSub);
                    ch.publish({});
                    ch.unsubscribe(badSub);
                    await new Promise((r2) => process.nextTick(r2));
                    assert.strictEqual(req1SawErr, true);

                    return new Response('ok1');
                }
                if (url.pathname === '/req2') {
                    // Per-request overrides and process listeners from /req1 must NOT leak into /req2
                    assert.strictEqual(bufferMod.INSPECT_MAX_BYTES, 50);
                    assert.strictEqual(stream.getDefaultHighWaterMark(false), 65536);
                    assert.strictEqual(eventsMod.EventEmitter.defaultMaxListeners, 10);
                    assert.strictEqual(eventsMod.EventEmitter.captureRejections, false);
                    assert.strictEqual(process.listenerCount('uncaughtException'), 0);
                    // Cross-request refresh() on /req1's timer must be a safe no-op
                    if (sharedTimer) sharedTimer.refresh();
                    await new Promise((r2) => setTimeout(r2, 30));
                    assert.strictEqual(sharedTimerHits, 0);
                    // HOOK-ISO-01: /req1's un-disabled async_hook must NOT fire in /req2.
                    const beforeHookCount = req1HookInitCount;
                    await Promise.resolve(2);
                    await new Promise((r2) => setTimeout(r2, 1));
                    assert.strictEqual(req1HookInitCount, beforeHookCount);
                    return new Response('ok2');
                }
                return new Response('not-found', { status: 404 });
            },
        };
    )JS";

    WorkerSession sess;
    spawn_worker(worker_path, src,
                 WORKERLET_PROTOCOL_CAP_MODULE_WORKER | WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT, false,
                 {}, &sess);
    require(sess.ready, "PR31 worker failed READY: " + sess.error);
    auto [st1, body1] = sess.send_request(1, "GET", "http://local/req1");
    require(st1 == 200 && body1 == "ok1", "PR31 /req1 failed: " + body1);
    auto [st2, body2] = sess.send_request(2, "GET", "http://local/req2");
    require(st2 == 200 && body2 == "ok2", "PR31 /req2 isolation failed: " + body2);

    // Non-Module-Worker (classic globalThis.fetch handler) C-level .unref() check (PR31-RA-P2-6):
    // sleep 40 ms past the 20 ms terminal-continuation poison window and verify the Worker
    // remains healthy for a follow-up request.
    const char* non_module_src = R"JS(
        export async function fetch(request) {
            const url = new URL(request.url);
            if (url.pathname === '/unref') {
                const t = setTimeout(() => {}, 60000);
                t.unref();
                if (t.hasRef() !== false) {
                    return new Response('still-ref', { status: 500 });
                }
                return new Response('unref-ok');
            }
            return new Response('alive-ok');
        }
    )JS";
    WorkerSession classic_sess;
    spawn_worker(worker_path, non_module_src, WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT, false, {},
                 &classic_sess);
    require(classic_sess.ready, "PR31 non-module worker failed READY: " + classic_sess.error);
    auto [cst1, cbody1] = classic_sess.send_request(1, "GET", "http://local/unref");
    require(cst1 == 200 && cbody1 == "unref-ok", "PR31 non-module /unref failed: " + cbody1);
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    auto [cst2, cbody2] = classic_sess.send_request(2, "GET", "http://local/alive");
    require(cst2 == 200 && cbody2 == "alive-ok",
            "PR31 non-module worker poisoned after unref(): " + cbody2);
}

void test_pr32_adversarial_security_and_parity_contracts(const char* worker_path) {
    // 1. PR32-P0-2/4/5/7/8/10 + P1-1/2/3/6/8/9/12 regression suite
    const std::string src = std::string(R"JS(
        import assert from 'node:assert/strict';
        import async_hooks, { AsyncLocalStorage, AsyncResource } from 'node:async_hooks';
        import crypto from 'node:crypto';
        import dc from 'node:diagnostics_channel';
        import path from 'node:path';
        import stream, { Readable } from 'node:stream';
        import 'node:url';
        import util from 'node:util';
        import zlib from 'node:zlib';

        let sharedRes = null;
        let sharedHook = null;
        const als = new AsyncLocalStorage();

        export default {
            async fetch(request) {
                const url = new URL(request.url);
                if (url.pathname === '/req1') {
                    // PR32-P0-2: globalThis.URLPattern must perform real matching even after console.log & node:url
                    console.log('trigger-node-util');
                    const pat = new URLPattern({ pathname: '/public/*' });
                    assert.strictEqual(pat.test('https://app.internal/admin/delete-all'), false);
                    assert.strictEqual(pat.test('https://app.internal/public/ok'), true);
                    const matched = pat.exec('https://app.internal/public/hello');
                    assert.strictEqual(matched.pathname.groups[0], 'hello');

                    // PR32-P0-7 & P1-1: structuredClone Symbol.for backdoor removed & stream transfer hardened
                    const sym = Symbol.for('workerlet.internal.structuredClone');
                    const cloned = structuredClone({ a: 1, [sym]() { return { hijacked: true }; } });
                    assert.strictEqual(cloned.a, 1);
                    assert.strictEqual(cloned.hijacked, undefined);
                    let fakeErr = null;
                    try {
                        const fakeRs = Object.create(ReadableStream.prototype);
                        structuredClone(fakeRs, { transfer: [fakeRs] });
                    } catch (e) { fakeErr = e; }
                    assert.ok(fakeErr instanceof DOMException && fakeErr.name === 'DataCloneError');
                    const tsDup = new TransformStream();
                    let dupErr = null;
                    try {
                        structuredClone([tsDup, tsDup.readable], { transfer: [tsDup, tsDup.readable] });
                    } catch (e) { dupErr = e; }
                    assert.ok(dupErr instanceof DOMException && dupErr.name === 'DataCloneError');
                    assert.strictEqual(tsDup.readable.locked, false);
                    const tsOk = new TransformStream();
                    const tsXfer = structuredClone(tsOk, { transfer: [tsOk] });
                    const getter = Object.getOwnPropertyDescriptor(TransformStream.prototype, 'readable').get;
                    assert.ok(getter.call(tsXfer) instanceof ReadableStream);

                    // PR32-P0-4: pending thenable throw preserved across async_hooks after()
                    const errHook = async_hooks.createHook({
                        after() { try { throw new Error('inner'); } catch {} },
                    }).enable();
                    let caught = null;
                    try {
                        await Promise.resolve({ then() { throw new Error('boom-thenable'); } });
                    } catch (e) { caught = e; }
                    errHook.disable();
                    assert.ok(caught instanceof Error && caught.message === 'boom-thenable');

                    // PR32-P0-5: origin-bound AsyncResource & hook.disable() isolation setup
                    als.run('secret-req1', () => {
                        sharedRes = new AsyncResource('CrossReqTest');
                    });
                    sharedHook = async_hooks.createHook({ init() {} }).enable();

                    // PR32-P0-8 & P1-6: DH Infinity rejected, aes256 alias, AES-KW, DH/OKP export/import
                    assert.throws(() => crypto.createDiffieHellman(512, Infinity), { code: 'ERR_OUT_OF_RANGE' });
                    assert.ok(crypto.getCiphers().includes('aes256'));
                    const kwKey = Buffer.alloc(16, 0x11);
                    const kwPlain = Buffer.alloc(24, 0x22);
                    const kwC = crypto.createCipheriv('id-aes128-wrap', kwKey, Buffer.alloc(8, 0xa6));
                    const kwCt = Buffer.concat([kwC.update(kwPlain), kwC.final()]);
                    const kwD = crypto.createDecipheriv('id-aes128-wrap', kwKey, Buffer.alloc(8, 0xa6));
                    const kwPt = Buffer.concat([kwD.update(kwCt), kwD.final()]);
                    assert.deepStrictEqual(kwPt, kwPlain);
                    const dhPair = crypto.generateKeyPairSync('dh', { group: 'modp14' });
                    assert.ok(dhPair.publicKey.export({ format: 'pem', type: 'spki' }).includes('BEGIN PUBLIC KEY'));
                    const xPair = crypto.generateKeyPairSync('x25519');
                    const xPubPem = xPair.publicKey.export({ format: 'pem', type: 'spki' });
                    assert.strictEqual(crypto.createPublicKey(xPubPem).asymmetricKeyType, 'x25519');
)JS") + std::string(R"JS(
                    // PR32-P0-10 & P1-12: CVE-2025-27210 win32 device names & matchesGlob braces
                    assert.strictEqual(path.win32.normalize('CON:..\\..\\windows\\system32'), '.\\CON:..\\..\\windows\\system32');
                    assert.strictEqual(path.win32.normalize('COM\u00b9:.\\..\\..\\foo'), '.\\COM\u00b9:..\\..\\foo');
                    assert.strictEqual(path.win32.normalize('LPT\u00b3:'), '.\\LPT\u00b3:.');
                    assert.strictEqual(path.matchesGlob('a.js', '{*.js,*.ts}'), true);
                    assert.strictEqual(path.matchesGlob('axtxt', '{a.txt,c}'), false);

                    // PR32-P1-2 & P1-3: Zstd truncated stream fails + windowLogMax / LARGE_WINDOW rejected
                    const zFull = zlib.zstdCompressSync('hello zstd truncation check');
                    const zDec = zlib.createZstdDecompress();
                    const zErr = await new Promise((resolve) => {
                        zDec.once('error', resolve);
                        zDec.once('end', () => resolve(null));
                        zDec.write(zFull.subarray(0, 6));
                        zDec.end();
                    });
                    assert.ok(zErr !== null, 'truncated Zstd stream must emit error on end()');
                    assert.throws(
                        () => zlib.createZstdDecompress({ params: { [zlib.constants.ZSTD_d_windowLogMax]: 30 } }),
                        { code: 'ERR_ZLIB_INITIALIZATION_FAILED' },
                    );
                    assert.throws(
                        () => zlib.createBrotliDecompress({ params: { [zlib.constants.BROTLI_DECODER_PARAM_LARGE_WINDOW]: 1 } }),
                        { code: 'ERR_ZLIB_INITIALIZATION_FAILED' },
                    );

                    // PR32-P1-8: Per-request isolation mutations in /req1
                    assert.throws(() => { process.env = {}; }, TypeError);
                    process.prependListener('customEvt', () => {});
                    dc.channel('req1-ch').subscribe(() => {});
                    util.inspect.defaultOptions.depth = 9;
                    console.group('indent-req1');

                    // PR32-P1-9: Readable.toWeb(..., { type: 'bytes' }) autoDestroy:false BYOB no double-close
                    const rBytes = new Readable({
                        autoDestroy: false,
                        read() { this.push(Buffer.from('abcd')); this.push(null); },
                    });
                    const webBytes = Readable.toWeb(rBytes, { type: 'bytes' });
                    const byobReader = webBytes.getReader({ mode: 'byob' });
                    const r1 = await byobReader.read(new Uint8Array(4));
                    assert.strictEqual(r1.done, false);
                    assert.strictEqual(Buffer.from(r1.value).toString(), 'abcd');
                    const r2 = await byobReader.read(new Uint8Array(4));
                    assert.strictEqual(r2.done, true);

                    return new Response('pr32-req1-ok');
                }
                if (url.pathname === '/req2') {
                    // PR32-P0-5 & P1-8: Verify zero cross-request leakage into /req2
                    let leakedStore = 'unset';
                    sharedRes.runInAsyncScope(() => { leakedStore = als.getStore(); });
                    assert.strictEqual(leakedStore, undefined);
                    sharedHook.disable();
                    assert.strictEqual(process.listenerCount('customEvt'), 0);
                    assert.strictEqual(dc.hasSubscribers('req1-ch'), false);
                    assert.strictEqual(util.inspect.defaultOptions.depth, 2);
                    return new Response('pr32-req2-ok');
                }
                return new Response('not-found', { status: 404 });
            },
        };
    )JS");

    WorkerSession sess;
    spawn_worker(worker_path, src,
                 WORKERLET_PROTOCOL_CAP_MODULE_WORKER | WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT, false,
                 {}, &sess);
    require(sess.ready, "PR32 worker failed READY: " + sess.error);
    auto [st1, body1] = sess.send_request(1, "GET", "http://local/req1");
    require(st1 == 200 && body1 == "pr32-req1-ok", "PR32 /req1 failed: " + body1);
    auto [st2, body2] = sess.send_request(2, "GET", "http://local/req2");
    require(st2 == 200 && body2 == "pr32-req2-ok", "PR32 /req2 failed: " + body2);

    // 2. PR32-P0-3: CPU-timeout hard unwind MUST NOT be escapable via async_hooks or ALS.run!
    const char* cpu_escape_src = R"JS(
        import async_hooks, { AsyncLocalStorage } from 'node:async_hooks';
        const als = new AsyncLocalStorage();
        export default {
            fetch(request) {
                const u = new URL(request.url);
                if (u.pathname === '/hook-spin') {
                    async_hooks.createHook({
                        init() { while (true) {} },
                    }).enable();
                    while (true) { new Promise(() => {}); }
                }
                if (u.pathname === '/als-spin') {
                    als.run('x', () => { while (true) {} });
                }
                return new Response('never');
            },
        };
    )JS";
    for (const char* spin_path : {"/hook-spin", "/als-spin"}) {
        WorkerSession spin_sess;
        spawn_worker(worker_path, cpu_escape_src,
                     WORKERLET_PROTOCOL_CAP_MODULE_WORKER | WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT,
                     false, {}, &spin_sess, 80);
        require(spin_sess.ready, "PR32 CPU escape worker failed READY: " + spin_sess.error);
        const std::string target = std::string("http://local") + spin_path;
        require(workerlet_worker_begin_bodyless_request(spin_sess.worker, 1, "GET", target.c_str(),
                                                        nullptr, 0) == WORKERLET_OK,
                "begin_bodyless_request failed");
        bool timed_out = false;
        const auto t0 = std::chrono::steady_clock::now();
        while (!timed_out && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(4)) {
            workerlet_result f = workerlet_worker_flush(spin_sess.worker);
            if (f != WORKERLET_OK && f != WORKERLET_WOULD_BLOCK) {
                timed_out = true;
                break;
            }
            workerlet_event ev{};
            ev.struct_size = sizeof(ev);
            const workerlet_result r = workerlet_worker_next_event(spin_sess.worker, &ev);
            if (r == WORKERLET_OK) {
                if (ev.type == WORKERLET_EVENT_REQUEST_TIMEOUT ||
                    ev.type == WORKERLET_EVENT_ERROR || ev.type == WORKERLET_EVENT_EXIT) {
                    timed_out = true;
                }
            } else if (r == WORKERLET_WOULD_BLOCK) {
                workerlet_pollfd pfd{};
                pfd.fd = workerlet_worker_fd(spin_sess.worker);
                pfd.events = POLLIN;
                workerlet::win32::workerlet_poll(&pfd, 1, 20);
            } else {
                break;
            }
        }
        require(timed_out, std::string("PR32-P0-3 CPU timeout escaped on ") + spin_path);
    }

    // 3. PR32-P0-6: Tight js_heap_limit OOM in Brotli/Zstd must NOT exit(1) or SIGSEGV!
    const char* oom_src = R"JS(
        import zlib from 'node:zlib';
        export default {
            fetch() {
                const payload = Buffer.alloc(256 * 1024, 0x41);
                let brCaught = false;
                try {
                    zlib.brotliCompressSync(payload, {
                        params: { [zlib.constants.BROTLI_PARAM_QUALITY]: 11 },
                    });
                } catch { brCaught = true; }
                let zstdCaught = false;
                try {
                    zlib.zstdCompressSync(payload, {
                        params: { [zlib.constants.ZSTD_c_compressionLevel]: 19 },
                    });
                } catch { zstdCaught = true; }
                return new Response(JSON.stringify({ alive: true, brCaught, zstdCaught }));
            },
        };
    )JS";
    WorkerSession oom_sess;
    spawn_worker(worker_path, oom_src,
                 WORKERLET_PROTOCOL_CAP_MODULE_WORKER | WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT, false,
                 {}, &oom_sess, 10000, 8u * 1024u * 1024u);
    require(oom_sess.ready, "PR32 OOM worker failed READY: " + oom_sess.error);
    auto [ost, obody] = oom_sess.send_request(1, "GET", "http://local/oom");
    require(ost == 200 && obody.find("\"alive\":true") != std::string::npos,
            "PR32-P0-6 worker crashed/exited on Brotli/Zstd OOM: " + obody);
}

void test_pr32_r2_adversarial_regressions(const char* worker_path) {
    // Covers PR32-R2-P0-2..P0-4, P1-1..P1-7, P2-1..P2-4.
    const char* src = R"JS(
        import async_hooks from 'node:async_hooks';
        import crypto from 'node:crypto';
        import dc from 'node:diagnostics_channel';
        import { EventEmitter } from 'node:events';
        import os from 'node:os';
        import path from 'node:path';
        import perfHooks from 'node:perf_hooks';
        import url from 'node:url';
        import zlib from 'node:zlib';

        // PR32-R2-P1-3: top-level subscription & cached top-level Channel handle.
        let topDcHits = 0;
        dc.subscribe('r2-top', () => { topDcHits++; });
        const cachedCh = dc.channel('r2-cached');

        export default {
            async fetch(request) {
                const u = new URL(request.url);
                const out = {};

                if (u.pathname === '/reqA') {
                    // PR32-R2-P0-2 & P0-3: Cyclic unsettled Promise while async_hooks is enabled
                    // must NOT poison the Worker or SIGABRT on JS_FreeRuntime teardown.
                    const h = async_hooks.createHook({ init() {}, before() {}, after() {} });
                    h.enable();
                    let cyc;
                    cyc = new Promise(() => {});
                    cyc.then(() => cyc);
                    // Also settle an intra-request Promise to exercise promise_scope_matches.
                    const resolved = await new Promise((r) => setTimeout(() => r(42), 5));
                    out.hookPromiseResolved = resolved === 42;
                    h.disable();

                    // PR32-R2-P0-4: deflateParams after write must NOT write to dangling stack pointer.
                    out.deflateParams = await new Promise((resolve, reject) => {
                        const d = zlib.createDeflate({ level: 6 });
                        const chunks = [];
                        d.on('data', (c) => chunks.push(c));
                        d.on('error', reject);
                        d.on('end', () => {
                            const inflated = zlib.inflateSync(Buffer.concat(chunks)).toString('utf8');
                            resolve(inflated === 'hello world more data');
                        });
                        d.write(Buffer.from('hello world'));
                        d.params(1, zlib.constants.Z_DEFAULT_STRATEGY, () => {
                            d.write(Buffer.from(' more data'));
                            d.end();
                        });
                    });

                    // PR32-R2-P1-1: Zstd level 20 self-round-trip within heap quota.
                    const z20 = zlib.zstdCompressSync(Buffer.from('hello zstd level 20'), {
                        params: { [zlib.constants.ZSTD_c_compressionLevel]: 20 },
                    });
                    out.zstdL20 = zlib.zstdDecompressSync(z20).toString('utf8') === 'hello zstd level 20';

                    // PR32-R2-P1-3: Top-level dc.subscribe works; cached Channel in-request sub stays isolated.
                    dc.channel('r2-top').publish({ from: 'A' });
                    out.topDcHitsA = topDcHits;
                    let reqAHits = 0;
                    cachedCh.subscribe(() => { reqAHits++; });
                    cachedCh.publish({ from: 'A' });
                    out.cachedHitsA = reqAHits;

                    // PR32-R2-P1-5: Unclamped RFC 7748 X25519 PKCS#8 import + KeyObject clone + RSA-PSS/DH round-trip.
                    // Unclamped 32-byte scalar (0xff...ff has low/high bits unclamped).
                    const x25519Pkcs8 = Buffer.concat([
                        Buffer.from('302e020100300506032b656e04220420', 'hex'),
                        Buffer.alloc(32, 0xff),
                    ]);
                    const xPriv = crypto.createPrivateKey({ key: x25519Pkcs8, format: 'der', type: 'pkcs8' });
                    const xPub = crypto.createPublicKey(xPriv);
                    const xPriv2 = crypto.createPrivateKey(xPriv);
                    out.x25519Unclamped =
                        xPriv.asymmetricKeyType === 'x25519' &&
                        xPub.asymmetricKeyType === 'x25519' &&
                        xPriv2.asymmetricKeyType === 'x25519';

                    const pssPair = crypto.generateKeyPairSync('rsa-pss', {
                        modulusLength: 1024,
                        hashAlgorithm: 'sha256',
                        mgf1HashAlgorithm: 'sha256',
                        saltLength: 32,
                    });
                    const pssPubRe = crypto.createPublicKey(
                        pssPair.publicKey.export({ type: 'spki', format: 'pem' }),
                    );
                    const pssPrivRe = crypto.createPrivateKey(
                        pssPair.privateKey.export({ type: 'pkcs8', format: 'pem' }),
                    );
                    out.rsaPssRoundTrip =
                        pssPubRe.asymmetricKeyType === 'rsa-pss' &&
                        pssPrivRe.asymmetricKeyType === 'rsa-pss' &&
                        pssPubRe.asymmetricKeyDetails.hashAlgorithm === 'sha256';

                    const dhPair = crypto.generateKeyPairSync('dh', { group: 'modp1' });
                    const dhPubRe = crypto.createPublicKey(
                        dhPair.publicKey.export({ type: 'spki', format: 'pem' }),
                    );
                    const dhPrivRe = crypto.createPrivateKey(
                        dhPair.privateKey.export({ type: 'pkcs8', format: 'pem' }),
                    );
                    const dhPubFromPriv = crypto.createPublicKey(dhPrivRe);
                    out.dhRoundTrip =
                        dhPubRe.asymmetricKeyType === 'dh' &&
                        dhPrivRe.asymmetricKeyType === 'dh' &&
                        dhPubFromPriv.asymmetricKeyType === 'dh';

                    // PR32-R2-P1-6: CVE-2025-27210 vector #71 (\\?\COM1:) + CON.: + UNC + NTFS ADS.
                    out.pathWin32Vec71 =
                        path.win32.normalize('\\\\?\\COM1:.\\..\\..\\foo2.js') === '\\\\?\\COM1:\\foo2.js' &&
                        path.win32.normalize('CON.:..\\bar') === '.\\CON.:..\\bar' &&
                        path.win32.normalize('COM\u00b9:.\\..\\..\\foo') === '.\\COM\u00b9:..\\..\\foo' &&
                        path.win32.normalize('file:stream') === 'file:stream';

                    // PR32-R2-P1-7: os + url.parse + captureCallback + hookless executionAsyncResource.
                    out.osOk =
                        typeof os.machine() === 'string' &&
                        os.version() === 'workerlet' &&
                        os.release() === '0.0.0' &&
                        os.availableParallelism() === 1 &&
                        os.tmpdir() === '/tmp' &&
                        os.endianness() === 'LE' &&
                        os.EOL === '\n';

                    let urlTypeErr = false;
                    try { url.parse(123); } catch (e) { urlTypeErr = e.code === 'ERR_INVALID_ARG_TYPE'; }
                    let urlUriErr = false;
                    try { url.parse('http://%E0%A4%A@fail'); } catch (e) {
                        urlUriErr = e instanceof URIError && e.code === undefined;
                    }
                    let urlNulErr = false;
                    try { url.parse('http://[127.0.0.1\x00c8763]:8000/'); } catch (e) {
                        urlNulErr = e.code === 'ERR_INVALID_URL';
                    }
                    out.urlParseOk = urlTypeErr && urlUriErr && urlNulErr;

                    const captured = [];
                    process.setUncaughtExceptionCaptureCallback((e) => captured.push(e.message));
                    const errCh = dc.channel('r2-err');
                    errCh.subscribe(() => { throw new Error('dc-boom'); });
                    errCh.publish({});
                    const ee = new EventEmitter({ captureRejections: true });
                    ee.on('go', async () => { throw new Error('ee-boom'); });
                    ee[Symbol.for('nodejs.rejection')] = () => { throw new Error('ee-cap-boom'); };
                    ee.emit('go');
                    await new Promise((r) => setTimeout(r, 10));
                    process.setUncaughtExceptionCaptureCallback(null);
                    out.captureCbOk =
                        captured.includes('dc-boom') && captured.includes('ee-cap-boom');

                    out.hooklessRes = await new Promise((resolve) => {
                        let t;
                        t = setTimeout(() => {
                            resolve(async_hooks.executionAsyncResource() === t);
                        }, 1);
                    });

                    // PR32-R2-P2-2 & P2-3: setMaxListeners validation + PerformanceMark detail clone & global sync.
                    let maxLRangeErr = false;
                    try { process.setMaxListeners(-1); } catch (e) { maxLRangeErr = e.code === 'ERR_OUT_OF_RANGE'; }
                    const det = { nested: 1 };
                    const pm = new perfHooks.PerformanceMark('m1', { detail: det });
                    det.nested = 2;
                    out.p2Ok =
                        maxLRangeErr &&
                        globalThis.PerformanceMark === perfHooks.PerformanceMark &&
                        pm.detail.nested === 1;

                    return new Response(JSON.stringify(out));
                }

                // Request B: verify top-level dc subscriber still fires AND Request A cachedCh subscriber did NOT leak!
                dc.channel('r2-top').publish({ from: 'B' });
                out.topDcHitsB = topDcHits;
                out.cachedHasSubsB = cachedCh.hasSubscribers;
                return new Response(JSON.stringify(out));
            },
        };
    )JS";
    WorkerSession sess;
    spawn_worker(worker_path, src,
                 WORKERLET_PROTOCOL_CAP_MODULE_WORKER | WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT, false,
                 {}, &sess);
    require(sess.ready, "PR32 R2 worker failed READY: " + sess.error);
    auto [stA, bodyA] = sess.send_request(1, "GET", "http://local/reqA");
    require(stA == 200, "PR32 R2 reqA failed: " + bodyA);
    for (const char* key :
         {"\"hookPromiseResolved\":true", "\"deflateParams\":true", "\"zstdL20\":true",
          "\"topDcHitsA\":1", "\"cachedHitsA\":1", "\"x25519Unclamped\":true",
          "\"rsaPssRoundTrip\":true", "\"dhRoundTrip\":true", "\"pathWin32Vec71\":true",
          "\"osOk\":true", "\"urlParseOk\":true", "\"captureCbOk\":true", "\"hooklessRes\":true",
          "\"p2Ok\":true"}) {
        require(bodyA.find(key) != std::string::npos,
                std::string("PR32 R2 reqA missing ") + key + " in " + bodyA);
    }
    auto [stB, bodyB] = sess.send_request(2, "GET", "http://local/reqB");
    require(stB == 200 && bodyB.find("\"topDcHitsB\":2") != std::string::npos &&
                bodyB.find("\"cachedHasSubsB\":false") != std::string::npos,
            "PR32 R2 reqB diagnostics_channel isolation failed: " + bodyB);
}

void test_lazy_slice_isolation_and_zlib_oneshot_fast_path(const char* worker_path) {
    // Worker 1: One-shot zlib sync/async fast path + { info: true } Transform path.
    {
        const std::string src = R"JS(
            import zlib from 'node:zlib';
            export default {
                async fetch() {
                    const sample = Buffer.from('workerlet-lazy-slice-zlib-oneshot-'.repeat(64));
                    const gz = zlib.gzipSync(sample);
                    const gunz = zlib.gunzipSync(gz);
                    const br = zlib.brotliCompressSync(sample);
                    const unbr = zlib.brotliDecompressSync(br);
                    const zs = zlib.zstdCompressSync(sample);
                    const unzs = zlib.zstdDecompressSync(zs);

                    const asyncGz = await new Promise((resolve, reject) => {
                        zlib.gzip(sample, (err, buf) => (err ? reject(err) : resolve(buf)));
                    });
                    const asyncErr = await new Promise((resolve) => {
                        zlib.gunzip(Buffer.from([1, 2, 3, 4]), (err) => resolve(Boolean(err)));
                    });

                    // { info: true } still returns a real Transform-backed engine instance.
                    const withInfo = zlib.gzipSync(sample, { info: true });
                    const streamMod = process.getBuiltinModule('node:stream');
                    const infoOk =
                        Buffer.isBuffer(withInfo.buffer) &&
                        withInfo.engine instanceof zlib.Gzip &&
                        withInfo.engine instanceof streamMod.Transform &&
                        zlib.gunzipSync(withInfo.buffer).equals(sample);

                    // PR33-P2-1: one-shot fast path still validates highWaterMark.
                    let hwmErrOk = false;
                    try {
                        zlib.gzipSync(sample, { highWaterMark: -1 });
                    } catch (e) {
                        hwmErrOk = e && e.code === 'ERR_INVALID_ARG_VALUE';
                    }

                    return new Response(JSON.stringify({
                        gzOk: gunz.equals(sample),
                        brOk: unbr.equals(sample),
                        zsOk: unzs.equals(sample),
                        asyncOk: zlib.gunzipSync(asyncGz).equals(sample) && asyncErr,
                        infoOk,
                        hwmErrOk,
                    }));
                },
            };
        )JS";
        WorkerSession sess;
        spawn_worker(worker_path, src,
                     WORKERLET_PROTOCOL_CAP_MODULE_WORKER | WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT,
                     false, {}, &sess);
        require(sess.ready, "zlib oneshot worker failed READY: " + sess.error);
        auto [st, body] = sess.send_request(1, "GET", "http://local/");
        require(
            st == 200 &&
                body ==
                    R"({"gzOk":true,"brOk":true,"zsOk":true,"asyncOk":true,"infoOk":true,"hwmErrOk":true})",
            "zlib oneshot fast path mismatch: " + body);
    }

    // Worker 2: Node-mode WHATWG URL / URLSearchParams / URLPattern globals work
    // without importing node:url.
    {
        const std::string src = R"JS(
            export default {
                async fetch() {
                    const spNull = new URLSearchParams(null).toString() === '';
                    let invalidThisOk = false;
                    try { URL.prototype.toString.call({}); } catch (e) {
                        invalidThisOk = e instanceof TypeError;
                    }
                    let missingArgsOk = false;
                    try { new URLSearchParams().get(); } catch (e) {
                        missingArgsOk = e.code === 'ERR_MISSING_ARGS';
                    }
                    const pat = new URLPattern({ pathname: '/items/:id' });
                    const patOk = pat.exec('https://example.com/items/99').pathname.groups.id === '99';
                    return new Response(JSON.stringify({ spNull, invalidThisOk, missingArgsOk, patOk }));
                },
            };
        )JS";
        WorkerSession sess;
        spawn_worker(worker_path, src,
                     WORKERLET_PROTOCOL_CAP_MODULE_WORKER | WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT,
                     false, {}, &sess);
        require(sess.ready, "standalone whatwg url worker failed READY: " + sess.error);
        auto [st, body] = sess.send_request(1, "GET", "http://local/");
        require(st == 200 &&
                    body ==
                        R"({"spNull":true,"invalidThisOk":true,"missingArgsOk":true,"patOk":true})",
                "standalone whatwg url mismatch: " + body);
    }

    // Worker 3: Split slices load independently and preserve EventEmitter / process / lazy deps.
    {
        const std::string src = R"JS(
            import EventEmitter, { EventEmitterAsyncResource } from 'node:events';
            import path from 'node:path';
            import { StringDecoder } from 'node:string_decoder';
            import qs from 'node:querystring';
            import os from 'node:os';
            export default {
                async fetch() {
                    const procIsEE = process instanceof EventEmitter;
                    const ar = new EventEmitterAsyncResource('lazy-test');
                    let fired = false;
                    ar.on('ping', () => { fired = true; });
                    ar.emit('ping');
                    const sd = new StringDecoder('utf8');
                    const dec = sd.write(Buffer.from([0xe2, 0x82])) + sd.end(Buffer.from([0xac]));
                    return new Response(JSON.stringify({
                        procIsEE,
                        arOk: fired && typeof ar.asyncId === 'number' && ar.asyncId > 0,
                        pathOk: path.join('/a', 'b', '..', 'c') === '/a/c',
                        sdOk: dec === '\u20ac',
                        qsOk: qs.parse('x=1&y=2').y === '2',
                        osOk: os.EOL === '\n',
                    }));
                },
            };
        )JS";
        WorkerSession sess;
        spawn_worker(worker_path, src,
                     WORKERLET_PROTOCOL_CAP_MODULE_WORKER | WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT,
                     false, {}, &sess);
        require(sess.ready, "split slices worker failed READY: " + sess.error);
        auto [st, body] = sess.send_request(1, "GET", "http://local/");
        require(
            st == 200 &&
                body ==
                    R"({"procIsEE":true,"arOk":true,"pathOk":true,"sdOk":true,"qsOk":true,"osOk":true})",
            "split slices mismatch: " + body);
    }

    // Worker 4 (PR33-P0-1): OOM during first lazy slice load MUST propagate an error
    // (never silently return undefined / 200 OK) and MUST NOT poison subsequent requests
    // on the same Worker.
    {
        const std::string src = R"JS(
            export default {
                async fetch(req) {
                    const url = new URL(req.url);
                    if (url.pathname === '/oom') {
                        // Reserve most of the 8 MiB JS heap so node:stream deserialization OOMs
                        // while leaving enough headroom for the ArrayBuffer allocation itself.
                        const hog = new Uint8Array(6 * 1024 * 1024 + 512 * 1024);
                        const streamMod = process.getBuiltinModule('node:stream');
                        return new Response(
                            JSON.stringify({ hogLen: hog.length, sType: typeof streamMod }),
                        );
                    }
                    const streamMod = process.getBuiltinModule('node:stream');
                    const chunks = [];
                    for await (const c of streamMod.Readable.from(['recovered'])) {
                        chunks.push(c);
                    }
                    return new Response(JSON.stringify({ ok: chunks.join('') === 'recovered' }));
                },
            };
        )JS";
        WorkerSession sess;
        spawn_worker(worker_path, src,
                     WORKERLET_PROTOCOL_CAP_MODULE_WORKER | WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT,
                     false, {}, &sess, 10000, 8u * 1024u * 1024u);
        require(sess.ready, "PR33-P0-1 oom worker failed READY: " + sess.error);
        auto [stA, bodyA] = sess.send_request(1, "GET", "http://local/oom", {}, true);
        require(stA == 0 && (bodyA.find("out of memory") != std::string::npos || bodyA == "null"),
                "PR33-P0-1 OOM must propagate error instead of returning 200/undefined: status=" +
                    std::to_string(stA) + " body=" + bodyA);
        auto [stB, bodyB] = sess.send_request(2, "GET", "http://local/recover");
        require(stB == 200 && bodyB == R"({"ok":true})",
                "PR33-P0-1 subsequent request must load node:stream cleanly: " + bodyB);
    }

    // Worker 5 (PR33-P1-1): Synchronous lazy slice loads inside an active async_hooks
    // hook MUST NOT emit spurious PROMISE init / promiseResolve callbacks.
    {
        const std::string src = R"JS(
            import async_hooks from 'node:async_hooks';
            export default {
                async fetch() {
                    const events = [];
                    const hook = async_hooks.createHook({
                        init(id, type) { events.push({ kind: 'init', type }); },
                        promiseResolve() { events.push({ kind: 'promiseResolve' }); },
                    });
                    hook.enable();
                    const z = process.getBuiltinModule('node:zlib');
                    const crc = z.crc32(Buffer.from('abc'));
                    const p = process.getBuiltinModule('node:path');
                    const joined = p.join('/a', 'b');
                    const a = process.getBuiltinModule('node:assert');
                    a.strictEqual(joined, '/a/b');
                    console.log('%s', 'lazy-util');
                    hook.disable();
                    return new Response(JSON.stringify({ crc, eventCount: events.length }));
                },
            };
        )JS";
        WorkerSession sess;
        spawn_worker(worker_path, src,
                     WORKERLET_PROTOCOL_CAP_MODULE_WORKER | WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT,
                     false, {}, &sess);
        require(sess.ready, "PR33-P1-1 worker failed READY: " + sess.error);
        auto [st, body] = sess.send_request(1, "GET", "http://local/");
        require(st == 200 && body == R"({"crc":891568578,"eventCount":0})",
                "PR33-P1-1 leaked internal module promise events: " + body);
    }

    // Worker 6 (PR33-P1-2): Lazy-loading node:async_hooks inside Timeout / Immediate
    // callbacks MUST preserve executionAsyncResource() and MUST NOT emit unmatched after().
    {
        const std::string src = R"JS(
            export default {
                async fetch() {
                    let unmatchedAfter = 0;
                    let timeoutResOk = false;
                    let immResOk = false;

                    await new Promise((resolve) => {
                        let t;
                        t = setTimeout(() => {
                            const ah = process.getBuiltinModule('node:async_hooks');
                            timeoutResOk = ah.executionAsyncResource() === t;
                            let beforeSeen = 0;
                            const h = ah.createHook({
                                before() { beforeSeen++; },
                                after() {
                                    if (beforeSeen === 0) unmatchedAfter++;
                                    else beforeSeen--;
                                },
                            });
                            h.enable();
                            resolve();
                        }, 1);
                    });

                    await new Promise((resolve) => {
                        let imm;
                        imm = setImmediate(() => {
                            const ah = process.getBuiltinModule('node:async_hooks');
                            immResOk = ah.executionAsyncResource() === imm;
                            resolve();
                        });
                    });

                    return new Response(JSON.stringify({
                        timeoutResOk,
                        immResOk,
                        unmatchedAfter,
                        patternTag: Object.prototype.toString.call(new URLPattern()),
                    }));
                },
            };
        )JS";
        WorkerSession sess;
        spawn_worker(worker_path, src,
                     WORKERLET_PROTOCOL_CAP_MODULE_WORKER | WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT,
                     false, {}, &sess);
        require(sess.ready, "PR33-P1-2 worker failed READY: " + sess.error);
        auto [st, body] = sess.send_request(1, "GET", "http://local/");
        require(
            st == 200 &&
                body ==
                    R"({"timeoutResOk":true,"immResOk":true,"unmatchedAfter":0,"patternTag":"[object URLPattern]"})",
            "PR33-P1-2 timer lazy async_hooks / URLPattern toStringTag regression: " + body);
    }
}

workerlet_memory_metrics request_worker_memory_metrics(workerlet_worker* worker) {
    require(workerlet_worker_request_memory_metrics(worker) == WORKERLET_OK,
            "workerlet_worker_request_memory_metrics failed");
    for (int i = 0; i < 400; ++i) {
        workerlet_result f = workerlet_worker_flush(worker);
        require(f == WORKERLET_OK || f == WORKERLET_WOULD_BLOCK, "flush failed in memory_metrics");
        workerlet_event ev{};
        ev.struct_size = sizeof(ev);
        workerlet_result r = workerlet_worker_next_event(worker, &ev);
        if (r == WORKERLET_OK) {
            if (ev.type == WORKERLET_EVENT_MEMORY_METRICS) {
                workerlet_memory_metrics m{};
                workerlet_memory_metrics_init(&m);
                require(workerlet_memory_metrics_decode(&ev, &m) == WORKERLET_OK,
                        "workerlet_memory_metrics_decode failed");
                return m;
            }
            if (ev.type == WORKERLET_EVENT_EXIT || ev.type == WORKERLET_EVENT_ERROR) {
                fail("unexpected worker exit/error waiting for MEMORY_METRICS");
            }
        } else if (r == WORKERLET_WOULD_BLOCK) {
            workerlet_pollfd pfd{};
            pfd.fd = workerlet_worker_fd(worker);
            pfd.events = POLLIN;
            workerlet::win32::workerlet_poll(&pfd, 1, 20);
        } else {
            fail("next_event failed waiting for MEMORY_METRICS");
        }
    }
    fail("timed out waiting for WORKERLET_EVENT_MEMORY_METRICS");
    return {};
}

void graceful_shutdown_and_verify_clean_exit(WorkerSession* sess, const char* label) {
    require(sess && sess->worker != nullptr, std::string(label) + ": null worker");
    require(workerlet_worker_shutdown(sess->worker) == WORKERLET_OK,
            std::string(label) + ": workerlet_worker_shutdown failed");
    bool saw_exit = false;
    for (int i = 0; i < 400 && !saw_exit; ++i) {
        workerlet_result f = workerlet_worker_flush(sess->worker);
        require(f == WORKERLET_OK || f == WORKERLET_WOULD_BLOCK || f == WORKERLET_CLOSED,
                std::string(label) + ": flush failed during shutdown");
        workerlet_event ev{};
        ev.struct_size = sizeof(ev);
        workerlet_result r = workerlet_worker_next_event(sess->worker, &ev);
        if (r == WORKERLET_OK) {
            if (ev.type == WORKERLET_EVENT_EXIT) {
                saw_exit = true;
                break;
            }
            if (ev.type == WORKERLET_EVENT_ERROR) {
                std::string msg = (ev.payload.data && ev.payload.size)
                                      ? std::string(reinterpret_cast<const char*>(ev.payload.data),
                                                    ev.payload.size)
                                      : "shutdown error";
                fail(std::string(label) + ": unexpected error during graceful shutdown: " + msg);
            }
        } else if (r == WORKERLET_CLOSED) {
            saw_exit = true;
            break;
        } else if (r == WORKERLET_WOULD_BLOCK) {
            workerlet_pollfd pfd{};
            pfd.fd = workerlet_worker_fd(sess->worker);
            pfd.events = POLLIN;
            workerlet::win32::workerlet_poll(&pfd, 1, 20);
        } else {
            fail(std::string(label) +
                 ": next_event failed during shutdown: " + workerlet_result_string(r));
        }
    }
    require(saw_exit, std::string(label) + ": timed out waiting for WORKERLET_EVENT_EXIT");
    workerlet_worker_destroy(sess->worker);
    sess->worker = nullptr;
}

void test_r07_cold_start_laziness_and_private_bridge(const char* worker_path) {
    // 1. Prove a nodejs_compat Worker handling HTTP + Buffer + node:crypto + node:zlib +
    // classic node:stream does NOT evaluate js/streams.js or urlpattern-polyfill until
    // Web Streams / URLPattern are actually instantiated.
    {
        const std::string src = R"JS(
            import crypto from 'node:crypto';
            import zlib from 'node:zlib';
            import stream from 'node:stream';

            export default {
                async fetch(req) {
                    const u = new URL(req.url);
                    if (u.pathname === '/node-only') {
                        const urlPatDesc = Object.getOwnPropertyDescriptor(globalThis, 'URLPattern');
                        const raw = Buffer.from('r07-cold-start-node-only-payload');
                        const digest = crypto.createHash('sha256').update(raw).digest('hex');
                        const gz = zlib.gzipSync(raw);
                        const pt = new stream.PassThrough();
                        const chunks = [];
                        pt.on('data', (c) => chunks.push(c));
                        pt.end(zlib.gunzipSync(gz));
                        await new Promise((r) => pt.once('end', r));
                        return new Response(JSON.stringify({
                            ok: Buffer.concat(chunks).equals(raw) && digest.length === 64,
                            urlPatIsWrapper:
                                Boolean(urlPatDesc) &&
                                typeof urlPatDesc.value === 'function' &&
                                urlPatDesc.enumerable === false,
                        }));
                    }
                    if (u.pathname === '/materialize-web') {
                        const sw = process.getBuiltinModule('node:stream/web');
                        const rs = new sw.ReadableStream({
                            start(c) { c.enqueue('lazy-ok'); c.close(); },
                        });
                        const reader = rs.getReader();
                        const step = await reader.read();
                        const pat = new URLPattern({ pathname: '/items/:id' });
                        const m = pat.exec('https://example.com/items/42');
                        return new Response(JSON.stringify({
                            val: step.value,
                            id: m && m.pathname.groups.id,
                        }));
                    }
                    return new Response('not-found', { status: 404 });
                },
            };
        )JS";
        WorkerSession sess;
        spawn_worker(worker_path, src,
                     WORKERLET_PROTOCOL_CAP_MODULE_WORKER | WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT,
                     true, {}, &sess);
        require(sess.ready, "R-07 worker 1 failed READY: " + sess.error);

        auto [st1, b1] = sess.send_request(1, "GET", "http://local/node-only");
        require(st1 == 200 && b1 == R"({"ok":true,"urlPatIsWrapper":true})",
                "R-07 /node-only mismatch: " + b1);
        const workerlet_memory_metrics before_web = request_worker_memory_metrics(sess.worker);

        auto [st2, b2] = sess.send_request(2, "GET", "http://local/materialize-web");
        require(st2 == 200 && b2 == R"({"val":"lazy-ok","id":"42"})",
                "R-07 /materialize-web mismatch: " + b2);
        const workerlet_memory_metrics after_web = request_worker_memory_metrics(sess.worker);

        // Evaluating js/streams.js + urlpattern-polyfill on demand materializes dozens of JS
        // functions that were strictly uninitialized during cold start and /node-only.
        require(after_web.js_function_count > before_web.js_function_count + 25,
                "R-07 expected js/streams.js + urlpattern-polyfill to stay lazy until first use "
                "(before=" +
                    std::to_string(before_web.js_function_count) +
                    ", after=" + std::to_string(after_web.js_function_count) + ")");
        graceful_shutdown_and_verify_clean_exit(&sess, "R-07-worker1");
    }

    // 2. PROTO-ISO-01 + R-07: Deleting globalThis.ReadableStream..CountQueuingStrategy and
    // globalThis.URLPattern BEFORE first access does NOT break node:stream/web or node:url
    // URLPattern because the one-time private bootBridge bypasses globalThis[name].
    {
        const std::string src = R"JS(
            // Delete uninitialized JS_PROP_AUTOINIT globals at module top level before any read.
            delete globalThis.ReadableStream;
            delete globalThis.WritableStream;
            delete globalThis.TransformStream;
            delete globalThis.ByteLengthQueuingStrategy;
            delete globalThis.CountQueuingStrategy;
            delete globalThis.URLPattern;

            import crypto from 'node:crypto';
            import zlib from 'node:zlib';

            export default {
                async fetch(req) {
                    const u = new URL(req.url);
                    if (u.pathname === '/after-delete') {
                        const crc = zlib.crc32(Buffer.from('abc'));
                        const h = crypto.createHash('sha256').update('abc').digest('hex').slice(0, 8);
                        const streamWeb = process.getBuiltinModule('node:stream/web');
                        const urlMod = process.getBuiltinModule('node:url');

                        const ts = new streamWeb.TransformStream();
                        const writer = ts.writable.getWriter();
                        const reader = ts.readable.getReader();
                        writer.write('via-boot-bridge');
                        writer.close();
                        const r = await reader.read();

                        const pat = new urlMod.URLPattern({ pathname: '/orgs/:org' });
                        const execRes = pat.exec('https://example.com/orgs/capsid');

                        return new Response(JSON.stringify({
                            globalsDeleted:
                                typeof globalThis.ReadableStream === 'undefined' &&
                                typeof globalThis.URLPattern === 'undefined',
                            crc,
                            h,
                            streamVal: r.value,
                            org: execRes && execRes.pathname.groups.org,
                        }));
                    }
                    return new Response('not-found', { status: 404 });
                },
            };
        )JS";
        WorkerSession sess;
        spawn_worker(worker_path, src,
                     WORKERLET_PROTOCOL_CAP_MODULE_WORKER | WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT,
                     true, {}, &sess);
        require(sess.ready, "R-07 worker 2 failed READY: " + sess.error);
        auto [st, body] = sess.send_request(1, "GET", "http://local/after-delete");
        require(
            st == 200 &&
                body ==
                    R"({"globalsDeleted":true,"crc":891568578,"h":"ba7816bf","streamVal":"via-boot-bridge","org":"capsid"})",
            "R-07 PROTO-ISO-01 post-delete lazy bridge failed: " + body);
        graceful_shutdown_and_verify_clean_exit(&sess, "R-07-worker2");
    }
}

void test_r05_unified_timing_scopes_and_console_isolation(const char* worker_path) {
    auto send_and_collect_logs = [](WorkerSession& sess, uint64_t req_id, const char* url,
                                    std::vector<std::string>* out_logs) -> std::string {
        require(workerlet_worker_begin_bodyless_request(sess.worker, req_id, "GET", url, nullptr,
                                                        0) == WORKERLET_OK,
                "begin_bodyless_request failed");
        uint16_t status = 0;
        std::string body;
        bool done = false;
        for (int i = 0; i < 400 && !done; ++i) {
            workerlet_result f = workerlet_worker_flush(sess.worker);
            require(f == WORKERLET_OK || f == WORKERLET_WOULD_BLOCK, "flush failed");
            workerlet_event ev{};
            ev.struct_size = sizeof(ev);
            workerlet_result r = workerlet_worker_next_event(sess.worker, &ev);
            if (r == WORKERLET_OK) {
                if (ev.type == WORKERLET_EVENT_LOG && ev.payload.data && ev.payload.size) {
                    out_logs->emplace_back(reinterpret_cast<const char*>(ev.payload.data),
                                           ev.payload.size);
                } else if (ev.request_id == req_id) {
                    if (ev.type == WORKERLET_EVENT_RESPONSE_HEAD) {
                        status = static_cast<uint16_t>(ev.status);
                        require(workerlet_worker_grant_response_credit(sess.worker, req_id,
                                                                       65536u) == WORKERLET_OK,
                                "grant_response_credit failed");
                    } else if (ev.type == WORKERLET_EVENT_RESPONSE_BODY && ev.payload.data &&
                               ev.payload.size) {
                        body.append(reinterpret_cast<const char*>(ev.payload.data),
                                    ev.payload.size);
                    } else if (ev.type == WORKERLET_EVENT_RESPONSE_END) {
                        done = true;
                    } else if (ev.type == WORKERLET_EVENT_ERROR) {
                        fail("R-05 request failed");
                    }
                }
            } else if (r == WORKERLET_WOULD_BLOCK) {
                workerlet_pollfd pfd{};
                pfd.fd = workerlet_worker_fd(sess.worker);
                pfd.events = POLLIN;
                workerlet::win32::workerlet_poll(&pfd, 1, 20);
            } else {
                fail("R-05 next_event failed");
            }
        }
        require(done && status == 200, "R-05 request did not complete 200");
        return body;
    };

    // 1. Pure-Web bootstrap console (count / time / group) per-request isolation &
    // nativePerformance.now() tamper immunity.
    {
        const std::string web_src = R"JS(
            export default {
                async fetch(req) {
                    const u = new URL(req.url);
                    if (u.pathname === '/req1') {
                        console.log('plain1');
                        console.count('hit');
                        console.count('hit');
                        console.group('grp1');
                        console.log('indented1');
                        const origNow = Performance.prototype.now;
                        Performance.prototype.now = () => { throw new Error('tampered-now'); };
                        try {
                            console.time('t1');
                            console.timeLog('t1', 'step');
                        } finally {
                            Performance.prototype.now = origNow;
                        }
                        // Intentionally leave grp1 open, hit=2, and t1 un-ended!
                        return new Response('web-req1-ok');
                    }
                    if (u.pathname === '/req2') {
                        console.log('plain2');
                        console.count('hit');
                        console.timeEnd('t1');
                        return new Response('web-req2-ok');
                    }
                    return new Response('not-found', { status: 404 });
                },
            };
        )JS";
        WorkerSession web_sess;
        spawn_worker(worker_path, web_src, WORKERLET_PROTOCOL_CAP_MODULE_WORKER, true, {},
                     &web_sess);
        require(web_sess.ready, "R-05 pure-web worker failed READY: " + web_sess.error);

        std::vector<std::string> logs1;
        require(send_and_collect_logs(web_sess, 1, "http://local/req1", &logs1) == "web-req1-ok",
                "R-05 web req1 body mismatch");
        bool saw_hit2 = false;
        bool saw_indented = false;
        bool saw_timelog = false;
        for (const std::string& l : logs1) {
            if (l.find("hit: 2") != std::string::npos)
                saw_hit2 = true;
            if (l.find("  indented1") != std::string::npos)
                saw_indented = true;
            if (l.find("  t1: ") != std::string::npos && l.find("ms step") != std::string::npos)
                saw_timelog = true;
        }
        require(saw_hit2 && saw_indented && saw_timelog, "R-05 web req1 expected console logs");

        std::vector<std::string> logs2;
        require(send_and_collect_logs(web_sess, 2, "http://local/req2", &logs2) == "web-req2-ok",
                "R-05 web req2 body mismatch");
        bool saw_unindented_plain2 = false;
        bool saw_reset_hit1 = false;
        bool saw_missing_timer = false;
        for (const std::string& l : logs2) {
            if (l.find("plain2") != std::string::npos && l.find("  plain2") == std::string::npos)
                saw_unindented_plain2 = true;
            if (l.find("hit: 1") != std::string::npos)
                saw_reset_hit1 = true;
            if (l.find("timeEnd: No such timer: t1") != std::string::npos)
                saw_missing_timer = true;
        }
        require(saw_unindented_plain2 && saw_reset_hit1 && saw_missing_timer,
                "R-05 pure-web console state leaked across requests");
        graceful_shutdown_and_verify_clean_exit(&web_sess, "R-05-web");
    }

    // 2. Unified timingScopes container sharing between globalThis.performance.mark (before
    // node:perf_hooks loads) and node:perf_hooks, plus deterministic clearUserTimingScope purge.
    {
        const std::string node_src = R"JS(
            let leakedObserverHits = 0;
            export default {
                async fetch(req) {
                    const u = new URL(req.url);
                    if (u.pathname === '/req1') {
                        // Mark via bootstrap.js Performance BEFORE node:perf_hooks is ever loaded!
                        globalThis.performance.mark('boot-mark', { startTime: 12.5 });
                        const ph = process.getBuiltinModule('node:perf_hooks');
                        const seenByNode = ph.performance.getEntriesByName('boot-mark', 'mark');

                        let hostileSetterCalls = 0;
                        let hostileSetIterCalls = 0;
                        const origSetIter = Set.prototype[Symbol.iterator];
                        const bufferedSeen = [];
                        const obs = new ph.PerformanceObserver((list) => {
                            for (const e of list.getEntries()) {
                                bufferedSeen.push(e.name);
                                if (e.name === 'req2-mark') leakedObserverHits++;
                            }
                        });
                        obs.observe({ type: 'mark', buffered: true });
                        Object.defineProperty(obs, '_connected', {
                            configurable: true,
                            set() {
                                hostileSetterCalls++;
                                throw new Error('hostile-_connected-setter');
                            },
                        });
                        ph.performance.mark('node-mark', { startTime: 25.0 });
                        ph.performance.measure('boot-to-node', 'boot-mark', 'node-mark');
                        await Promise.resolve();
                        const measures = ph.performance.getEntriesByName('boot-to-node', 'measure');
                        Set.prototype[Symbol.iterator] = function() {
                            hostileSetIterCalls++;
                            throw new Error('hostile-set-iterator');
                        };
                        globalThis.__r05Audit = {
                            restore() {
                                Set.prototype[Symbol.iterator] = origSetIter;
                                return { hostileSetterCalls, hostileSetIterCalls };
                            },
                        };
                        return new Response(JSON.stringify({
                            seenPreLoad: seenByNode.length === 1 && seenByNode[0].startTime === 12.5,
                            bufferedHasBoth:
                                bufferedSeen.includes('boot-mark') &&
                                bufferedSeen.includes('node-mark'),
                            measureDuration: measures.length === 1 ? measures[0].duration : -1,
                        }));
                    }
                    if (u.pathname === '/req2') {
                        const audit = globalThis.__r05Audit.restore();
                        const entriesAtStart = performance.getEntries().length;
                        performance.mark('req2-mark');
                        await Promise.resolve();
                        return new Response(JSON.stringify({
                            entriesAtStart,
                            afterMark: performance.getEntriesByType('mark').length,
                            leakedObserverHits,
                            hostileSetterCalls: audit.hostileSetterCalls,
                            hostileSetIterCalls: audit.hostileSetIterCalls,
                        }));
                    }
                    return new Response('not-found', { status: 404 });
                },
            };
        )JS";
        WorkerSession node_sess;
        spawn_worker(worker_path, node_src,
                     WORKERLET_PROTOCOL_CAP_MODULE_WORKER | WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT,
                     true, {}, &node_sess);
        require(node_sess.ready, "R-05 node worker failed READY: " + node_sess.error);
        auto [st1, b1] = node_sess.send_request(1, "GET", "http://local/req1");
        require(st1 == 200 &&
                    b1 == R"({"seenPreLoad":true,"bufferedHasBoth":true,"measureDuration":12.5})",
                "R-05 req1 perf_hooks sharing failed: " + b1);
        auto [st2, b2] = node_sess.send_request(2, "GET", "http://local/req2");
        require(
            st2 == 200 &&
                b2 ==
                    R"({"entriesAtStart":0,"afterMark":1,"leakedObserverHits":0,"hostileSetterCalls":0,"hostileSetIterCalls":0})",
            "R-05 req2 perf_hooks purge failed: " + b2);
        graceful_shutdown_and_verify_clean_exit(&node_sess, "R-05-node");
    }
}

void test_r06_typedarray_detachment_boundary_hardening(const char* worker_path) {
    const std::string src = R"JS(
        import assert from 'node:assert/strict';
        import crypto from 'node:crypto';
        import zlib from 'node:zlib';

        const rsaPair = crypto.generateKeyPairSync('rsa', { modulusLength: 1024 });
        const ecdh = crypto.createECDH('prime256v1');
        const ecdhPub = ecdh.generateKeys();

        function makeVictim(len = 64) {
            const ab = new ArrayBuffer(len);
            const u8 = new Uint8Array(ab);
            u8.fill(0x5a);
            return {
                ab,
                u8,
                detach() {
                    try {
                        structuredClone(ab, { transfer: [ab] });
                    } catch {}
                },
            };
        }

        function expectCleanThrow(fn, label) {
            let caught = false;
            try {
                fn();
            } catch (e) {
                caught = e instanceof Error;
            }
            assert.strictEqual(caught, true, 'expected clean throw for ' + label);
        }

        export default {
            async fetch(req) {
                const u = new URL(req.url);
                if (u.pathname === '/detach') {
                    // 1. zlib.crc32 malicious init valueOf()
                    {
                        const v = makeVictim(128);
                        expectCleanThrow(
                            () => zlib.crc32(v.u8, { valueOf() { v.detach(); return 0; } }),
                            'zlib.crc32',
                        );
                    }
                    // 2. zlib stream _processChunk malicious flushFlag valueOf()
                    {
                        const v = makeVictim(128);
                        const gz = zlib.createGzip();
                        expectCleanThrow(
                            () => gz._processChunk(v.u8, {
                                valueOf() { v.detach(); return zlib.constants.Z_FINISH; },
                            }),
                            'zlib._processChunk',
                        );
                    }
                    // 3. crypto.pbkdf2Sync malicious iterations / digest
                    {
                        const v1 = makeVictim(32);
                        const v2 = makeVictim(16);
                        expectCleanThrow(
                            () => crypto.pbkdf2Sync(
                                v1.u8,
                                v2.u8,
                                { valueOf() { v1.detach(); v2.detach(); return 1; } },
                                32,
                                'sha256',
                            ),
                            'crypto.pbkdf2Sync-iterations',
                        );
                    }
                    // 4. crypto.scryptSync malicious keylen & options.N
                    {
                        const v1 = makeVictim(32);
                        const v2 = makeVictim(16);
                        expectCleanThrow(
                            () => crypto.scryptSync(
                                v1.u8,
                                v2.u8,
                                { valueOf() { v1.detach(); v2.detach(); return 32; } },
                            ),
                            'crypto.scryptSync-keylen',
                        );
                        const v3 = makeVictim(32);
                        const v4 = makeVictim(16);
                        expectCleanThrow(
                            () => crypto.scryptSync(v3.u8, v4.u8, 32, {
                                N: { valueOf() { v3.detach(); v4.detach(); return 16; } },
                            }),
                            'crypto.scryptSync-N',
                        );
                    }
                    // 5. crypto.hkdfSync malicious keylen
                    {
                        const v1 = makeVictim(32);
                        const v2 = makeVictim(16);
                        const v3 = makeVictim(16);
                        expectCleanThrow(
                            () => crypto.hkdfSync(
                                'sha256',
                                v1.u8,
                                v2.u8,
                                v3.u8,
                                { valueOf() { v1.detach(); v2.detach(); v3.detach(); return 32; } },
                            ),
                            'crypto.hkdfSync',
                        );
                    }
                    // 6. crypto.sign malicious padding valueOf() AND JWK getter
                    {
                        const v = makeVictim(64);
                        expectCleanThrow(
                            () => crypto.sign('sha256', v.u8, {
                                key: rsaPair.privateKey,
                                padding: {
                                    valueOf() {
                                        v.detach();
                                        return crypto.constants.RSA_PKCS1_PSS_PADDING;
                                    },
                                },
                                saltLength: 32,
                            }),
                            'crypto.sign-padding',
                        );
                        const vJwk = makeVictim(64);
                        expectCleanThrow(
                            () => crypto.sign('sha256', vJwk.u8, {
                                format: 'jwk',
                                key: { get kty() { vJwk.detach(); return 'RSA'; } },
                            }),
                            'crypto.sign-jwk',
                        );
                    }
                    // 7. crypto.verify malicious padding valueOf() detaching BOTH data and signature
                    {
                        const vData = makeVictim(64);
                        const vSig = makeVictim(128);
                        expectCleanThrow(
                            () => crypto.verify(
                                'sha256',
                                vData.u8,
                                {
                                    key: rsaPair.publicKey,
                                    padding: {
                                        valueOf() {
                                            vData.detach();
                                            vSig.detach();
                                            return crypto.constants.RSA_PKCS1_PSS_PADDING;
                                        },
                                    },
                                },
                                vSig.u8,
                            ),
                            'crypto.verify-padding',
                        );
                    }
                    // 8. crypto.ECDH.convertKey malicious curve toString()
                    {
                        const ab = ecdhPub.buffer.slice(
                            ecdhPub.byteOffset,
                            ecdhPub.byteOffset + ecdhPub.byteLength,
                        );
                        const u8 = new Uint8Array(ab);
                        expectCleanThrow(
                            () => crypto.ECDH.convertKey(
                                u8,
                                {
                                    toString() {
                                        structuredClone(ab, { transfer: [ab] });
                                        return 'prime256v1';
                                    },
                                },
                                undefined,
                                'compressed',
                            ),
                            'ECDH.convertKey',
                        );
                    }
                    return new Response('detach-all-clean');
                }
                if (u.pathname === '/healthy') {
                    const crc = zlib.crc32(Buffer.from('hello'));
                    const dk = crypto.scryptSync('p', 's', 16, { N: 16, r: 1, p: 1 });
                    const sig = crypto.sign('sha256', Buffer.from('msg'), rsaPair.privateKey);
                    const ok = crypto.verify('sha256', Buffer.from('msg'), rsaPair.publicKey, sig);
                    return new Response(JSON.stringify({
                        crcOk: crc === 907060870,
                        dkLen: dk.length,
                        sigOk: ok,
                    }));
                }
                return new Response('not-found', { status: 404 });
            },
        };
    )JS";

    WorkerSession sess;
    spawn_worker(worker_path, src,
                 WORKERLET_PROTOCOL_CAP_MODULE_WORKER | WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT, true,
                 {}, &sess);
    require(sess.ready, "R-06 worker failed READY: " + sess.error);
    auto [st1, b1] = sess.send_request(1, "GET", "http://local/detach");
    require(st1 == 200 && b1 == "detach-all-clean", "R-06 /detach failed: " + b1);
    auto [st2, b2] = sess.send_request(2, "GET", "http://local/healthy");
    require(st2 == 200 && b2 == R"({"crcOk":true,"dkLen":16,"sigOk":true})",
            "R-06 /healthy follow-up failed: " + b2);
    graceful_shutdown_and_verify_clean_exit(&sess, "R-06");
}

void test_r09_websocket_101_nodejs_compat_lifecycle(const char* worker_path) {
    const std::string src = R"JS(
        import async_hooks, { AsyncLocalStorage, AsyncResource } from 'node:async_hooks';

        const als = new AsyncLocalStorage();
        let wsAsyncRes = null;
        let wsHookInits = 0;
        let wsHookBefores = 0;
        let wsHookAfters = 0;
        let wsClosedCount = 0;
        let wsKeepTimer = null;
        let wsTimerHits = 0;

        export default {
            async fetch(request) {
                const url = new URL(request.url);
                if (url.pathname === '/ws') {
                    process.env.WS_SESSION = 'ws-session-1';
                    const hook = async_hooks.createHook({
                        init() { wsHookInits++; },
                        before() { wsHookBefores++; },
                        after() { wsHookAfters++; },
                    });
                    hook.enable();

                    const unrefTimer = setTimeout(() => {}, 60000);
                    unrefTimer.unref();

                    wsKeepTimer = setTimeout(() => { wsTimerHits++; }, 5);

                    const [client, server] = Object.values(new WebSocketPair());
                    server.accept();

                    als.run('ws-als-origin', () => {
                        wsAsyncRes = new AsyncResource('WsSessionResource');
                        server.addEventListener('message', async (ev) => {
                            const frameNo = String(ev.data);
                            const prevFrame = process.env.WS_FRAME || 'none';
                            process.env.WS_FRAME = frameNo;
                            wsKeepTimer.refresh();

                            const immStore = await als.run('frame-als-' + frameNo, () =>
                                new Promise((resolve) => {
                                    setImmediate(() => resolve(als.getStore()));
                                }),
                            );
                            await new Promise((resolve) => setTimeout(resolve, 8));
                            let resourceStore = 'unset';
                            wsAsyncRes.runInAsyncScope(() => {
                                resourceStore = als.getStore();
                            });

                            server.send(JSON.stringify({
                                frameNo,
                                prevFrame,
                                wsSession: process.env.WS_SESSION,
                                baseEnv: process.env.BASE_TOKEN,
                                httpLeak: process.env.HTTP_CONCURRENT || null,
                                immStore,
                                resourceStore,
                                timerHits: wsTimerHits,
                                hookActive: wsHookInits > 0 && wsHookBefores > 0 && wsHookAfters > 0,
                                unrefOk: unrefTimer.hasRef() === false,
                            }));
                        });
                        server.addEventListener('close', () => {
                            wsClosedCount++;
                            clearTimeout(wsKeepTimer);
                        });
                    });

                    return new Response(null, { status: 101, webSocket: client });
                }

                if (url.pathname === '/http-concurrent') {
                    const savedInits = wsHookInits;
                    process.env.HTTP_CONCURRENT = 'isolated-http';
                    await Promise.resolve();
                    await new Promise((r) => setImmediate(r));
                    return new Response(JSON.stringify({
                        wsSessionInHttp: process.env.WS_SESSION || null,
                        wsFrameInHttp: process.env.WS_FRAME || null,
                        baseEnv: process.env.BASE_TOKEN,
                        hookDeltaInHttp: wsHookInits - savedInits,
                    }));
                }

                if (url.pathname === '/after-close') {
                    const savedInits = wsHookInits;
                    await Promise.resolve();
                    let postCloseStore = 'unset';
                    if (wsAsyncRes) {
                        wsAsyncRes.runInAsyncScope(() => {
                            postCloseStore = als.getStore();
                        });
                    }
                    return new Response(JSON.stringify({
                        wsClosedCount,
                        postCloseStore: postCloseStore === undefined ? 'reclaimed' : String(postCloseStore),
                        hookDeltaAfterClose: wsHookInits - savedInits,
                        wsSessionAfterClose: process.env.WS_SESSION || null,
                    }));
                }

                return new Response('not-found', { status: 404 });
            },
        };
    )JS";

    const uint32_t ws_caps =
        WORKERLET_PROTOCOL_CAP_DUPLEX_CHANNEL | WORKERLET_PROTOCOL_CAP_UPGRADE |
        WORKERLET_PROTOCOL_CAP_CHANNEL_LAYOUT_A2 | WORKERLET_PROTOCOL_CAP_CHANNEL_CONFIRM |
        WORKERLET_PROTOCOL_CAP_CHANNEL_CLOSE_FINAL | WORKERLET_PROTOCOL_CAP_MODULE_WORKER |
        WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT;

    WorkerSession sess;
    spawn_worker(worker_path, src, ws_caps, true, {{"BASE_TOKEN", "base-ok"}}, &sess);
    require(sess.ready, "R-09 WS worker failed READY: " + sess.error);

    // Begin WebSocket 101 upgrade on request_id=1, channel_id=1.
    const uint32_t kChannelId = 1;
    require(workerlet_worker_upgrade_begin(sess.worker, 1, kChannelId, 65536) == WORKERLET_OK,
            "R-09 workerlet_worker_upgrade_begin failed");
    workerlet_header ws_headers[2] = {
        {{reinterpret_cast<const uint8_t*>("Upgrade"), 7},
         {reinterpret_cast<const uint8_t*>("websocket"), 9}},
        {{reinterpret_cast<const uint8_t*>("Connection"), 10},
         {reinterpret_cast<const uint8_t*>("Upgrade"), 7}},
    };
    require(workerlet_worker_begin_bodyless_request(sess.worker, 1, "GET", "http://local/ws",
                                                    ws_headers, 2) == WORKERLET_OK,
            "R-09 begin_bodyless_request upgrade failed");

    bool upgraded = false;
    for (int i = 0; i < 400 && !upgraded; ++i) {
        workerlet_result f = workerlet_worker_flush(sess.worker);
        require(f == WORKERLET_OK || f == WORKERLET_WOULD_BLOCK, "R-09 flush failed");
        workerlet_event ev{};
        ev.struct_size = sizeof(ev);
        workerlet_result r = workerlet_worker_next_event(sess.worker, &ev);
        if (r == WORKERLET_OK) {
            if (ev.type == WORKERLET_EVENT_RESPONSE_HEAD && ev.request_id == 1) {
                require(ev.status == 101 &&
                            (ev.flags & WORKERLET_RESPONSE_HEAD_FLAG_UPGRADE) != 0 &&
                            ev.credit == kChannelId,
                        "R-09 expected 101 upgrade response head");
                upgraded = true;
                require(workerlet_worker_channel_grant(sess.worker, kChannelId, 256u * 1024u) ==
                            WORKERLET_OK,
                        "R-09 channel_grant failed");
            } else if (ev.type == WORKERLET_EVENT_ERROR || ev.type == WORKERLET_EVENT_EXIT) {
                fail("R-09 unexpected error/exit during upgrade");
            }
        } else if (r == WORKERLET_WOULD_BLOCK) {
            workerlet_pollfd pfd{};
            pfd.fd = workerlet_worker_fd(sess.worker);
            pfd.events = POLLIN;
            workerlet::win32::workerlet_poll(&pfd, 1, 20);
        } else {
            fail("R-09 next_event failed during upgrade");
        }
    }
    require(upgraded, "R-09 WebSocket upgrade did not commit");

    auto exchange_ws_text_frame = [&](const std::string& msg) -> std::string {
        require(workerlet_worker_channel_send(
                    sess.worker, kChannelId, reinterpret_cast<const uint8_t*>(msg.data()),
                    msg.size(),
                    WORKERLET_CHANNEL_FLAG_START | WORKERLET_CHANNEL_FLAG_END |
                        WORKERLET_CHANNEL_FLAG_TEXT) == WORKERLET_OK,
                "R-09 channel_send failed");
        std::string reply;
        bool complete = false;
        for (int i = 0; i < 400 && !complete; ++i) {
            workerlet_result f = workerlet_worker_flush(sess.worker);
            require(f == WORKERLET_OK || f == WORKERLET_WOULD_BLOCK, "R-09 flush failed");
            workerlet_event ev{};
            ev.struct_size = sizeof(ev);
            workerlet_result r = workerlet_worker_next_event(sess.worker, &ev);
            if (r == WORKERLET_OK) {
                if (ev.type == WORKERLET_EVENT_CHANNEL_DATA) {
                    workerlet_channel_event cev{};
                    workerlet_channel_event_init(&cev);
                    require(workerlet_channel_event_decode(&ev, &cev, sizeof(cev)) == WORKERLET_OK,
                            "R-09 decode data failed");
                    if (cev.channel_id == kChannelId && cev.message.data && cev.message.size) {
                        reply.append(reinterpret_cast<const char*>(cev.message.data),
                                     cev.message.size);
                    }
                    if ((ev.flags & WORKERLET_CHANNEL_FLAG_END) != 0) {
                        complete = true;
                    }
                } else if (ev.type == WORKERLET_EVENT_ERROR || ev.type == WORKERLET_EVENT_EXIT) {
                    fail("R-09 unexpected error/exit during WS frame");
                }
            } else if (r == WORKERLET_WOULD_BLOCK) {
                workerlet_pollfd pfd{};
                pfd.fd = workerlet_worker_fd(sess.worker);
                pfd.events = POLLIN;
                workerlet::win32::workerlet_poll(&pfd, 1, 20);
            } else {
                fail("R-09 next_event failed during WS frame");
            }
        }
        require(complete, "R-09 timed out waiting for WS reply frame");
        return reply;
    };

    // Frame 1
    const std::string f1 = exchange_ws_text_frame("f1");
    for (const char* k :
         {"\"frameNo\":\"f1\"", "\"prevFrame\":\"none\"", "\"wsSession\":\"ws-session-1\"",
          "\"baseEnv\":\"base-ok\"", "\"httpLeak\":null", "\"immStore\":\"frame-als-f1\"",
          "\"resourceStore\":\"ws-als-origin\"", "\"hookActive\":true", "\"unrefOk\":true"}) {
        require(f1.find(k) != std::string::npos,
                std::string("R-09 frame 1 missing ") + k + " in " + f1);
    }

    // Concurrent HTTP request while WS 1 is open!
    auto [st_http, b_http] = sess.send_request(2, "GET", "http://local/http-concurrent");
    require(
        st_http == 200 &&
            b_http ==
                R"({"wsSessionInHttp":null,"wsFrameInHttp":null,"baseEnv":"base-ok","hookDeltaInHttp":0})",
        "R-09 concurrent HTTP request saw WS state: " + b_http);

    // Frames 2 and 3 (3+ WS frames total!)
    const std::string f2 = exchange_ws_text_frame("f2");
    for (const char* k :
         {"\"frameNo\":\"f2\"", "\"prevFrame\":\"f1\"", "\"wsSession\":\"ws-session-1\"",
          "\"httpLeak\":null", "\"immStore\":\"frame-als-f2\"",
          "\"resourceStore\":\"ws-als-origin\"", "\"hookActive\":true"}) {
        require(f2.find(k) != std::string::npos,
                std::string("R-09 frame 2 missing ") + k + " in " + f2);
    }
    const std::string f3 = exchange_ws_text_frame("f3");
    for (const char* k :
         {"\"frameNo\":\"f3\"", "\"prevFrame\":\"f2\"", "\"wsSession\":\"ws-session-1\"",
          "\"httpLeak\":null", "\"immStore\":\"frame-als-f3\"",
          "\"resourceStore\":\"ws-als-origin\"", "\"timerHits\":3", "\"hookActive\":true"}) {
        require(f3.find(k) != std::string::npos,
                std::string("R-09 frame 3 missing ") + k + " in " + f3);
    }

    // Close WebSocket cleanly and wait for worker's matching CHANNEL_CLOSE frame.
    require(workerlet_worker_channel_close(sess.worker, kChannelId, 1000, "done") == WORKERLET_OK,
            "R-09 channel_close failed");
    bool saw_ws_close = false;
    for (int i = 0; i < 400 && !saw_ws_close; ++i) {
        workerlet_result f = workerlet_worker_flush(sess.worker);
        require(f == WORKERLET_OK || f == WORKERLET_WOULD_BLOCK, "R-09 flush failed on close");
        workerlet_event ev{};
        ev.struct_size = sizeof(ev);
        workerlet_result r = workerlet_worker_next_event(sess.worker, &ev);
        if (r == WORKERLET_OK) {
            if (ev.type == WORKERLET_EVENT_CHANNEL_CLOSE) {
                saw_ws_close = true;
            } else if (ev.type == WORKERLET_EVENT_ERROR || ev.type == WORKERLET_EVENT_EXIT) {
                fail("R-09 unexpected error/exit on WS close");
            }
        } else if (r == WORKERLET_WOULD_BLOCK) {
            workerlet_pollfd pfd{};
            pfd.fd = workerlet_worker_fd(sess.worker);
            pfd.events = POLLIN;
            workerlet::win32::workerlet_poll(&pfd, 1, 20);
        } else {
            fail("R-09 next_event failed on WS close");
        }
    }
    require(saw_ws_close, "R-09 timed out waiting for worker CHANNEL_CLOSE");

    // Allow close event microtask turn to settle, then verify I/O origin state was reclaimed.
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    auto [st_after, b_after] = sess.send_request(3, "GET", "http://local/after-close");
    require(
        st_after == 200 &&
            b_after ==
                R"({"wsClosedCount":1,"postCloseStore":"reclaimed","hookDeltaAfterClose":0,"wsSessionAfterClose":null})",
        "R-09 WS origin state was not reclaimed on close: " + b_after);

    graceful_shutdown_and_verify_clean_exit(&sess, "R-09");
}

void test_tc05_cross_feature_contracts(const char* worker_path) {
    // ---- TC-05.1: nodejs_compat + service_worker_syntax combined ----
    {
        const uint32_t combined_caps = WORKERLET_PROTOCOL_CAP_MODULE_WORKER |
                                       WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT |
                                       WORKERLET_PROTOCOL_CAP_SERVICE_WORKER;
        const std::string binding_src = R"JS(
            export default function createBinding() {
                return {
                    async echo(v) { return 'kv:' + String(v); },
                };
            }
        )JS";
        const std::string noop_sw =
            "addEventListener('fetch', (e) => e.respondWith(new Response('x')));";

        // Global collision with nodejs_compat globals ("Buffer" and "process") MUST fail closed.
        for (const char* bad_name : {"Buffer", "process"}) {
            WorkerSession col_sess;
            spawn_worker_with_binding(worker_path, "kv", bad_name, binding_src, noop_sw,
                                      combined_caps, &col_sess);
            require(!col_sess.ready && col_sess.failed &&
                        col_sess.error.find("collides") != std::string::npos,
                    std::string("TC-05.1 collision with ") + bad_name +
                        " must fail closed: " + col_sess.error);
        }

        // Valid Binding facade + FetchEvent.waitUntil + ALS + process.env isolation +
        // PROTO-ISO-01 delete globalThis.DOMException immunity.
        const std::string combined_user_src = R"JS(
            import { AsyncLocalStorage } from 'node:async_hooks';
            const als = new AsyncLocalStorage();
            let tailCompletedTag = 'none';

            addEventListener('fetch', (event) => {
                const u = new URL(event.request.url);
                const tag = u.searchParams.get('tag') || 'default';

                // PROTO-ISO-01: Delete globalThis.DOMException and verify duplicate respondWith
                // still throws an instance of the startup-captured DOMException!
                const SavedDOMException = globalThis.DOMException;
                delete globalThis.DOMException;

                const hadPrevEnv = process.env.SW_REQ_TAG || null;
                process.env.SW_REQ_TAG = tag;

                event.respondWith(
                    als.run('als-' + tag, async () => {
                        await new Promise((r) => setImmediate(r));
                        const kvReply = await globalThis.KV.echo(Buffer.from(tag).toString('utf8'));
                        const storeAfterRpc = als.getStore();
                        event.waitUntil(
                            new Promise((resolve) => {
                                setTimeout(() => {
                                    tailCompletedTag = tag + ':' + als.getStore();
                                    resolve();
                                }, 15);
                            }),
                        );
                        return new Response(JSON.stringify({
                            hadPrevEnv,
                            curEnv: process.env.SW_REQ_TAG,
                            kvReply,
                            storeAfterRpc,
                            prevTail: tailCompletedTag,
                        }));
                    }),
                );

                let dupName = '';
                let dupIsIntrinsic = false;
                try {
                    event.respondWith(new Response('dup'));
                } catch (e) {
                    dupName = e && e.name;
                    dupIsIntrinsic = SavedDOMException ? (e instanceof SavedDOMException) : true;
                } finally {
                    if (SavedDOMException) globalThis.DOMException = SavedDOMException;
                }
                if (dupName !== 'InvalidStateError' || !dupIsIntrinsic) {
                    throw new Error('PROTO-ISO-01 FetchEvent DOMException mismatch: ' + dupName);
                }
            });
        )JS";

        WorkerSession ok_sess;
        spawn_worker_with_binding(worker_path, "kv", "KV", binding_src, combined_user_src,
                                  combined_caps, &ok_sess);
        require(ok_sess.ready, "TC-05.1 combined worker failed READY: " + ok_sess.error);

        auto [st1, b1] = ok_sess.send_request(1, "GET", "http://local/sw?tag=r1");
        require(
            st1 == 200 &&
                b1 ==
                    R"({"hadPrevEnv":null,"curEnv":"r1","kvReply":"kv:r1","storeAfterRpc":"als-r1","prevTail":"none"})",
            "TC-05.1 req1 mismatch: " + b1);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));

        auto [st2, b2] = ok_sess.send_request(2, "GET", "http://local/sw?tag=r2");
        require(
            st2 == 200 &&
                b2 ==
                    R"({"hadPrevEnv":null,"curEnv":"r2","kvReply":"kv:r2","storeAfterRpc":"als-r2","prevTail":"r1:als-r1"})",
            "TC-05.1 req2 mismatch: " + b2);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        graceful_shutdown_and_verify_clean_exit(&ok_sess, "TC-05.1");
    }

    // ---- TC-05.2: nodejs_compat (ALS + createHook + node:zlib stream + async crypto.scrypt)
    //               + mid-flight workerlet_worker_cancel + subsequent healthy request ----
    {
        const std::string cancel_src = R"JS(
            import async_hooks, { AsyncLocalStorage } from 'node:async_hooks';
            import crypto from 'node:crypto';
            import zlib from 'node:zlib';

            const als = new AsyncLocalStorage();
            let req1HookEvents = 0;

            export default {
                async fetch(req) {
                    const u = new URL(req.url);
                    if (u.pathname === '/cancel-me') {
                        process.env.CANCELLED_ENV = 'must-not-leak';
                        const hook = async_hooks.createHook({
                            init() { req1HookEvents++; },
                            before() { req1HookEvents++; },
                            after() { req1HookEvents++; },
                        });
                        hook.enable();

                        return als.run('cancelled-store', async () => {
                            const gz = zlib.createGzip();
                            const gzChunks = [];
                            gz.on('data', (c) => gzChunks.push(c));
                            gz.write(Buffer.from('streaming-before-cancel'));

                            // Launch async KDF in libuv threadpool + signal host via log that
                            // mid-flight work is active, then park on a timer until cancelled.
                            crypto.scrypt('password', 'salt', 32, { N: 1024, r: 8, p: 1 }, () => {});
                            console.log('READY_FOR_MIDFLIGHT_CANCEL');
                            await new Promise((resolve) => setTimeout(resolve, 5000));
                            return new Response('should-be-cancelled');
                        });
                    }

                    if (u.pathname === '/healthy-after-cancel') {
                        const savedHooks = req1HookEvents;
                        const res = await als.run('healthy-store', async () => {
                            const dk = await new Promise((resolve, reject) => {
                                crypto.scrypt('p2', 's2', 16, { N: 16, r: 1, p: 1 }, (err, key) =>
                                    err ? reject(err) : resolve(key),
                                );
                            });
                            const gz = zlib.gzipSync(dk);
                            return {
                                store: als.getStore(),
                                roundTrip: zlib.gunzipSync(gz).equals(dk),
                                leakedEnv: process.env.CANCELLED_ENV || null,
                            };
                        });
                        return new Response(JSON.stringify({
                            ...res,
                            hookDelta: req1HookEvents - savedHooks,
                        }));
                    }
                    return new Response('not-found', { status: 404 });
                },
            };
        )JS";

        WorkerSession sess;
        spawn_worker(worker_path, cancel_src,
                     WORKERLET_PROTOCOL_CAP_MODULE_WORKER | WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT,
                     true, {}, &sess);
        require(sess.ready, "TC-05.2 worker failed READY: " + sess.error);

        require(workerlet_worker_begin_bodyless_request(
                    sess.worker, 1, "GET", "http://local/cancel-me", nullptr, 0) == WORKERLET_OK,
                "TC-05.2 begin req1 failed");
        bool saw_midflight = false;
        for (int i = 0; i < 400 && !saw_midflight; ++i) {
            workerlet_result f = workerlet_worker_flush(sess.worker);
            require(f == WORKERLET_OK || f == WORKERLET_WOULD_BLOCK, "TC-05.2 flush failed");
            workerlet_event ev{};
            ev.struct_size = sizeof(ev);
            workerlet_result r = workerlet_worker_next_event(sess.worker, &ev);
            if (r == WORKERLET_OK) {
                if (ev.type == WORKERLET_EVENT_LOG && ev.payload.data && ev.payload.size) {
                    std::string log_msg(reinterpret_cast<const char*>(ev.payload.data),
                                        ev.payload.size);
                    if (log_msg.find("READY_FOR_MIDFLIGHT_CANCEL") != std::string::npos) {
                        saw_midflight = true;
                    }
                } else if (ev.type == WORKERLET_EVENT_EXIT || ev.type == WORKERLET_EVENT_ERROR) {
                    fail("TC-05.2 unexpected exit/error before cancel");
                }
            } else if (r == WORKERLET_WOULD_BLOCK) {
                workerlet_pollfd pfd{};
                pfd.fd = workerlet_worker_fd(sess.worker);
                pfd.events = POLLIN;
                workerlet::win32::workerlet_poll(&pfd, 1, 20);
            }
        }
        require(saw_midflight, "TC-05.2 did not reach mid-flight marker");

        require(workerlet_worker_cancel(sess.worker, 1) == WORKERLET_OK,
                "TC-05.2 workerlet_worker_cancel failed");
        require(workerlet_worker_flush(sess.worker) == WORKERLET_OK ||
                    workerlet_worker_flush(sess.worker) == WORKERLET_WOULD_BLOCK,
                "TC-05.2 flush cancel failed");
        std::this_thread::sleep_for(std::chrono::milliseconds(40));

        auto [st2, b2] = sess.send_request(2, "GET", "http://local/healthy-after-cancel");
        require(
            st2 == 200 &&
                b2 ==
                    R"({"store":"healthy-store","roundTrip":true,"leakedEnv":null,"hookDelta":0})",
            "TC-05.2 post-cancel request failed: " + b2);
        graceful_shutdown_and_verify_clean_exit(&sess, "TC-05.2");
    }

    // ---- TC-05.3: WAMR WebAssembly.Memory.grow(1) + Buffer.from(memory.buffer) detach safety ----
    {
        const std::string wasm_src = R"JS(
            export default {
                async fetch() {
                    // 1. Direct WebAssembly.Memory.prototype.grow(1)
                    const mem = new WebAssembly.Memory({ initial: 1, maximum: 3 });
                    const oldBuf = Buffer.from(mem.buffer);
                    const oldSlice = oldBuf.subarray(0, 16);
                    oldBuf[0] = 0xde;
                    oldBuf[1] = 0xad;
                    oldBuf[2] = 0xbe;
                    oldBuf[3] = 0xef;
                    const prevPages = mem.grow(1);

                    const jsGrowDetached =
                        prevPages === 1 &&
                        oldBuf.length === 0 &&
                        oldBuf.byteLength === 0 &&
                        oldBuf.buffer.byteLength === 0 &&
                        oldSlice.length === 0 &&
                        oldBuf[0] === undefined &&
                        oldBuf.toString('hex') === '';

                    const newBuf = Buffer.from(mem.buffer);
                    const jsGrowDataPreserved =
                        newBuf.byteLength === 131072 &&
                        newBuf.subarray(0, 4).toString('hex') === 'deadbeef';

                    // 2. WAMR-instantiated Wasm module executing (memory.grow (i32.const 1))
                    //    (module
                    //      (memory (export "mem") 1 3)
                    //      (func (export "growOne") (result i32) (memory.grow (i32.const 1))))
                    const wasmBytes = new Uint8Array([
                        0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,
                        0x01, 0x05, 0x01, 0x60, 0x00, 0x01, 0x7f,
                        0x03, 0x02, 0x01, 0x00,
                        0x05, 0x04, 0x01, 0x01, 0x01, 0x03,
                        0x07, 0x11, 0x02,
                        0x03, 0x6d, 0x65, 0x6d, 0x02, 0x00,
                        0x07, 0x67, 0x72, 0x6f, 0x77, 0x4f, 0x6e, 0x65, 0x00, 0x00,
                        0x0a, 0x08, 0x01, 0x06, 0x00, 0x41, 0x01, 0x40, 0x00, 0x0b,
                    ]);
                    const { instance } = await WebAssembly.instantiate(wasmBytes);
                    const wMem = instance.exports.mem;
                    const wOldBuf = Buffer.from(wMem.buffer);
                    wOldBuf[0] = 0xca;
                    wOldBuf[1] = 0xfe;
                    const wPrevPages = instance.exports.growOne();
                    // Access wMem.buffer after Wasm memory.grow so wrapper observes new backing store.
                    const wNewAb = wMem.buffer;
                    const wNewBuf = Buffer.from(wNewAb);
                    const wasmGrowOk =
                        wPrevPages === 1 &&
                        wNewBuf.byteLength === 131072 &&
                        wNewBuf.subarray(0, 2).toString('hex') === 'cafe' &&
                        wOldBuf.length === 0 &&
                        wOldBuf.byteLength === 0 &&
                        wOldBuf[0] === undefined;

                    return new Response(JSON.stringify({
                        jsGrowDetached,
                        jsGrowDataPreserved,
                        wasmGrowOk,
                    }));
                },
            };
        )JS";

        workerlet_worker_config cfg{};
        workerlet_worker_config_init(&cfg);
        cfg.worker_path = worker_path;
        cfg.strict_sandbox = 1;
        cfg.request_timeout_ms = 10000;

        workerlet_permission_rule wasm_rule{};
        workerlet_permission_rule_init(&wasm_rule);
        wasm_rule.action = WORKERLET_PERMISSION_ALLOW;
        wasm_rule.permission = WORKERLET_PERMISSION_ENGINE;
        wasm_rule.resource = "wasm";
        wasm_rule.rule_id = 1;

        workerlet_capability_policy cap{};
        workerlet_capability_policy_init(&cap);
        cap.rules = &wasm_rule;
        cap.rule_count = 1;
        cfg.capability_policy = &cap;

        workerlet_protocol_options opts{};
        require(workerlet_protocol_options_init(&opts, sizeof(opts)) == WORKERLET_OK, "init opts");
        opts.descriptor_version = WORKERLET_PROTOCOL_DESCRIPTOR_VERSION_2;
        opts.capabilities =
            WORKERLET_PROTOCOL_CAP_MODULE_WORKER | WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT;
        workerlet_module_worker_options mw{};
        mw.struct_size = sizeof(mw);
        mw.version = WORKERLET_MODULE_WORKER_OPTIONS_VERSION;
        mw.tail_timeout_ms = 2000;
        mw.max_active_tails = 8;
        opts.module_worker = &mw;

        WorkerSession sess;
        require(workerlet_worker_spawn_ex(&cfg, &opts, &sess.worker) == WORKERLET_OK,
                "TC-05.3 spawn failed");
        require(workerlet_worker_load_bundle_named(
                    sess.worker, reinterpret_cast<const uint8_t*>(wasm_src.data()), wasm_src.size(),
                    "wasm-buffer-detach.js") == WORKERLET_OK,
                "TC-05.3 load_bundle failed");
        sess.pump_until_ready();
        require(sess.ready, "TC-05.3 wasm worker failed READY: " + sess.error);

        auto [st, body] = sess.send_request(1, "GET", "http://local/");
        require(st == 200 &&
                    body ==
                        R"({"jsGrowDetached":true,"jsGrowDataPreserved":true,"wasmGrowOk":true})",
                "TC-05.3 WAMR memory.grow Buffer detach safety mismatch: " + body);
        graceful_shutdown_and_verify_clean_exit(&sess, "TC-05.3");
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "Usage: %s <workerlet-core>\n", argv[0]);
        return 2;
    }
    const char* worker_path = argv[1];
    test_config_and_protocol_gating(worker_path);
    test_default_pure_web_purity(worker_path);
    test_globals_core_als_crypto_zlib_stream(worker_path);
    test_service_worker_syntax(worker_path);
    test_service_worker_respond_stops_propagation(worker_path);
    test_host_policy_and_app_v2_isolation(worker_path);
    test_async_kdf_teardown_safety(worker_path);
    test_audit_security_and_conformance_contracts(worker_path);
    test_service_worker_is_trusted(worker_path);
    test_service_worker_global_bindings_and_collisions(worker_path);
    test_binding_runtime_nodejs_compat_isolation(worker_path);
    test_bytecode_bare_and_node_prefix_singleton(worker_path);
    test_pr31_zlib_stream_timers_and_isolation_contracts(worker_path);
    test_pr32_adversarial_security_and_parity_contracts(worker_path);
    test_pr32_r2_adversarial_regressions(worker_path);
    test_lazy_slice_isolation_and_zlib_oneshot_fast_path(worker_path);
    test_r07_cold_start_laziness_and_private_bridge(worker_path);
    test_r05_unified_timing_scopes_and_console_isolation(worker_path);
    test_r06_typedarray_detachment_boundary_hardening(worker_path);
    test_r09_websocket_101_nodejs_compat_lifecycle(worker_path);
    test_tc05_cross_feature_contracts(worker_path);
    std::cout << "PASS" << std::endl;
    return 0;
}
