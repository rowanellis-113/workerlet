#!/usr/bin/env node
// Permanent regression suite for v0.6.1 Day 6 audit repairs:
// 1. D6-SEC-1 (WORKERLET_PERMISSION_ENGINE "wasm" / WebAssembly JS-API §4.1 & §4.3):
//    permissions.engine.deny: ["wasm"] is enforced at the C/WAMR parseModule layer
//    and cannot be bypassed through Object.getPrototypeOf(WebAssembly.Module),
//    Object.getPrototypeOf(WebAssembly).compile/instantiate/compileStreaming/
//    instantiateStreaming, Reflect.construct, or globalThis.WebAssembly.CompileError
//    / WebAssembly.compile tampering, while Trusted Bindings in separate Binding
//    Runtimes retain independent Wasm execution and allowed User Runtimes preserve
//    full WebAssembly JS-API semantics.
// 2. D6-SEC-2 (Binding v1 §5.1 / W3C User Timing Level 3):
//    Binding Runtimes isolate User Timing scopes per RPC call_id, clear startup
//    scope 0 before READY, and immediately reclaim per-call and unscoped (dispose /
//    stream pull) User Timing entries on normal settlement, exception, cancellation,
//    and handle/stream callbacks.
// 3. D6-BUG-1 (WHATWG Console §2.2):
//    formatConsoleObject() and formatConsoleArgs() never throw uncaught exceptions
//    on fake built-in prototypes (Object.create(Date/ArrayBuffer/Map/Set/RegExp.prototype)),
//    throwing Proxy traps (ownKeys, revoked Proxy, function name getter, constructor
//    getter), Symbol-valued Error name/message without stack, or null-prototype objects.
// 4. D6-BUG-2 (WHATWG HTML §8.7 scheduler.wait()):
//    scheduler.wait() uses a null-prototype listener options dictionary immune to
//    Object.prototype.signal pollution (aborted AbortSignal or non-AbortSignal truthy
//    values) and clamps finite delays above Number.MAX_SAFE_INTEGER instead of
//    wrapping modulo 2^64 to 0 ms.
// 5. D6-BUG-3 (WHATWG Fetch Body.prototype.formData() / URL §5.1):
//    application/x-www-form-urlencoded (%XX) and multipart/form-data body parsers
//    use startup-cached Uint8Array.prototype.subarray and .slice intrinsics.

import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import {
  httpGet,
  parseArgs,
  startSingleWorkerHost as startHost,
  stopHost,
} from './helpers/host_harness.mjs';

// Minimal valid Wasm module: (module (func (export "answer") (result i32) i32.const 42))
const VALID_WASM_BYTES = [
  0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x05, 0x01, 0x60, 0x00, 0x01, 0x7f, 0x03,
  0x02, 0x01, 0x00, 0x07, 0x0a, 0x01, 0x06, 0x61, 0x6e, 0x73, 0x77, 0x65, 0x72, 0x00, 0x00, 0x0a,
  0x06, 0x01, 0x04, 0x00, 0x41, 0x2a, 0x0b,
];

async function testWasmDenyPrototypeAndBindingIsolation(hostBin, workerBin, tmpRoot) {
  const appDir = path.join(tmpRoot, 'wasm-deny-app');
  const bindingsDir = path.join(tmpRoot, 'bindings');
  const auditBindingDir = path.join(bindingsDir, 'audit-helper');
  fs.mkdirSync(appDir, { recursive: true });
  fs.mkdirSync(auditBindingDir, { recursive: true });

  fs.writeFileSync(
    path.join(auditBindingDir, 'manifest.json'),
    JSON.stringify({
      apiVersion: 'workerlet/binding-v2',
      permissions: {
        modules: [],
        net: { allow: [] },
        fs: { read: [], write: [] },
        env: [],
        stdio: [],
      },
    }),
  );

  // Trusted Binding exercises:
  // - Top-level & factory User Timing marks/measures (must be cleared before first RPC)
  // - Independent Wasm compilation while User App has permissions.engine.deny: ["wasm"]
  // - Per-call User Timing isolation across async await, throwing calls, canceled calls,
  //   RpcTarget [Symbol.dispose], ReadableStream pull(), and 200x 64 KiB detail allocations.
  fs.writeFileSync(
    path.join(auditBindingDir, 'index.js'),
    `
const WASM = new Uint8Array(${JSON.stringify(VALID_WASM_BYTES)});
performance.mark('binding-module-top', { detail: { pad: 'x'.repeat(2048) } });
performance.measure('binding-module-measure', 'binding-module-top');

let disposedObservePrevCount = -1;
let pullObservePrevCount = -1;

class AuditSession extends RpcTarget {
  ping() {
    return performance.getEntries().length;
  }
  [Symbol.dispose]() {
    disposedObservePrevCount = performance.getEntries().length;
    performance.mark('binding-dispose-mark', { detail: { pad: 'd'.repeat(1024) } });
  }
}

export default () => {
  performance.mark('binding-factory-init', { detail: { pad: 'y'.repeat(2048) } });
  return {
    hostWasmPolicy() {
      const valid = WebAssembly.validate(WASM);
      try {
        new WebAssembly.Module(WASM);
        return { valid, outcome: 'compiled' };
      } catch (error) {
        return { valid, outcome: error.name };
      }
    },
    async runWasmInBinding() {
      const { instance } = await WebAssembly.instantiate(WASM);
      return instance.exports.answer();
    },
    validateWasmInBinding() {
      return WebAssembly.validate(WASM);
    },
    async inspectAndMark(opts) {
      const { tag, delayMs = 0, shouldThrow = false } = opts;
      const initialCount = performance.getEntries().length;
      performance.mark('start-' + tag, { detail: { blob: new Uint8Array(65536) } });
      if (delayMs > 0) {
        await scheduler.wait(delayMs);
      }
      performance.measure('dur-' + tag, 'start-' + tag);
      const names = performance.getEntries().map((e) => e.name);
      if (shouldThrow) {
        throw new Error('intentional-binding-throw:' + names.join(','));
      }
      return { initialCount, names };
    },
    waitUntilAborted(_arg, ctx) {
      const initialCount = performance.getEntries().length;
      performance.mark('cancel-call-start', { detail: { initialCount } });
      return new Promise((_resolve, reject) => {
        ctx.signal.addEventListener('abort', () => {
          performance.mark('cancel-call-aborted');
          reject(ctx.signal.reason ?? new Error('aborted'));
        });
      });
    },
    openSession() {
      return new AuditSession();
    },
    getDisposePrevCount() {
      return disposedObservePrevCount;
    },
    makeTimedStream() {
      let step = 0;
      return new ReadableStream({
        pull(controller) {
          pullObservePrevCount = performance.getEntries().length;
          performance.mark('stream-pull-' + step);
          step += 1;
          if (step === 1) {
            controller.enqueue(new Uint8Array([7, 8, 9]));
          } else {
            controller.close();
          }
        },
      });
    },
    getPullPrevCount() {
      return pullObservePrevCount;
    },
  };
};
`,
  );

  fs.writeFileSync(
    path.join(appDir, 'workerlet.json'),
    JSON.stringify({
      apiVersion: 'workerlet/app-v4',
      entry: 'worker.mjs',
      permissions: {
        stdio: ['stderr'],
        engine: { deny: ['wasm'] },
      },
      bindings: {
        'audit-helper': {
          envName: 'HELPER',
          config: {},
        },
      },
    }),
  );

  fs.writeFileSync(
    path.join(appDir, 'worker.mjs'),
    `
const WASM = new Uint8Array(${JSON.stringify(VALID_WASM_BYTES)});
const OriginalCompileError = WebAssembly.CompileError;

export default {
  async fetch(req, env) {
    const url = new URL(req.url);

    if (url.pathname === '/host-wasm') {
      return Response.json(await env.HELPER.hostWasmPolicy());
    }

    if (url.pathname === '/d6-sec-1') {
      const moduleProtoIsFnProto = Object.getPrototypeOf(WebAssembly.Module) === Function.prototype;
      const moduleCtorProp = WebAssembly.Module.prototype.constructor === WebAssembly.Module;
      const wasmProtoIsObjProto = Object.getPrototypeOf(WebAssembly) === Object.prototype;
      const wasmTag = Object.prototype.toString.call(WebAssembly);

      let protoCtorOutcome = 'none';
      try {
        const ProtoCtor = Object.getPrototypeOf(WebAssembly.Module);
        new ProtoCtor(WASM);
        protoCtorOutcome = 'bypassed';
      } catch (err) {
        protoCtorOutcome = err.name;
      }

      const wasmProto = Object.getPrototypeOf(WebAssembly);
      const protoHasCompile = 'compile' in wasmProto || 'instantiate' in wasmProto ||
        'compileStreaming' in wasmProto || 'instantiateStreaming' in wasmProto;

      // Tamper with WebAssembly.CompileError and WebAssembly.compile to verify
      // intrinsic CompileError caching and C-layer defense in depth.
      WebAssembly.CompileError = class FakeCompileError extends Error {};
      WebAssembly.compile = async () => 'hijacked-compile';

      let reflectOutcome = 'none';
      try {
        Reflect.construct(WebAssembly.Module, [WASM]);
      } catch (err) {
        reflectOutcome = (err instanceof OriginalCompileError) + ':' + err.message;
      }

      let instOutcome = 'none';
      try {
        await WebAssembly.instantiate(WASM);
      } catch (err) {
        instOutcome = (err instanceof OriginalCompileError) + ':' + err.message;
      }

      const makeResp = () =>
        new Response(WASM, { status: 200, headers: { 'content-type': 'application/wasm' } });

      let streamCompileOutcome = 'none';
      try {
        await WebAssembly.compileStreaming(makeResp());
      } catch (err) {
        streamCompileOutcome = (err instanceof OriginalCompileError) + ':' + err.message;
      }

      let streamInstOutcome = 'none';
      try {
        await WebAssembly.instantiateStreaming(makeResp());
      } catch (err) {
        streamInstOutcome = (err instanceof OriginalCompileError) + ':' + err.message;
      }

      const bindingWasmAnswer = await env.HELPER.runWasmInBinding();
      const bindingWasmValidate = await env.HELPER.validateWasmInBinding();
      const userWasmValidate = WebAssembly.validate(WASM);
      let userValidateBadArg = 'none';
      try {
        WebAssembly.validate('not-a-buffer');
      } catch (err) {
        userValidateBadArg = err.name;
      }

      return Response.json({
        moduleProtoIsFnProto,
        moduleCtorProp,
        wasmProtoIsObjProto,
        wasmTag,
        protoCtorOutcome,
        protoHasCompile,
        reflectOutcome,
        instOutcome,
        streamCompileOutcome,
        streamInstOutcome,
        bindingWasmAnswer,
        bindingWasmValidate,
        userWasmValidate,
        userValidateBadArg,
      });
    }

    if (url.pathname === '/d6-sec-2') {
      // 1. First RPC call must not see top-level or factory marks (scope 0 cleaned).
      const first = await env.HELPER.inspectAndMark({
        tag: 'first',
        delayMs: 0,
        shouldThrow: false,
      });

      // 2. Concurrent interleaved Binding RPC calls must see only their own marks.
      const [concA, concB] = await Promise.all([
        env.HELPER.inspectAndMark({ tag: 'concA', delayMs: 8, shouldThrow: false }),
        env.HELPER.inspectAndMark({ tag: 'concB', delayMs: 4, shouldThrow: false }),
      ]);

      // 3. Throwing RPC call must still clean its timing scope.
      let threwMsg = '';
      try {
        await env.HELPER.inspectAndMark({ tag: 'throwing', delayMs: 1, shouldThrow: true });
      } catch (err) {
        threwMsg = String(err.message);
      }

      // 4. Aborted RPC call must clean its timing scope (including abort listener marks).
      const ac = new AbortController();
      const pendingCancel = env.HELPER.waitUntilAborted(null, { signal: ac.signal });
      await scheduler.wait(5);
      ac.abort(new Error('caller-cancel'));
      let cancelCaught = false;
      try {
        await pendingCancel;
      } catch {
        cancelCaught = true;
      }

      // 5. RpcTarget handle [Symbol.dispose]() unscoped marks must not leak across disposals.
      const s1 = await env.HELPER.openSession();
      const s1Entries = await s1.ping();
      s1[Symbol.dispose]();
      await scheduler.wait(5);
      const disposePrev1 = await env.HELPER.getDisposePrevCount();
      const s2 = await env.HELPER.openSession();
      s2[Symbol.dispose]();
      await scheduler.wait(5);
      const disposePrev2 = await env.HELPER.getDisposePrevCount();

      // 6. ReadableStream pull() unscoped marks must not leak across pulls.
      const stream = await env.HELPER.makeTimedStream();
      const bytes = await new Response(stream).bytes();
      const pullPrev = await env.HELPER.getPullPrevCount();

      // 7. 120 rapid Binding calls with 64 KiB details must reclaim immediately.
      for (let i = 0; i < 120; i += 1) {
        const res = await env.HELPER.inspectAndMark({
          tag: 'loop-' + i,
          delayMs: 0,
          shouldThrow: false,
        });
        if (res.initialCount !== 0 || res.names.length !== 2) {
          return Response.json({ leakAt: i, res }, { status: 500 });
        }
      }

      const afterAll = await env.HELPER.inspectAndMark({
        tag: 'final',
        delayMs: 0,
        shouldThrow: false,
      });

      return Response.json({
        first,
        concA,
        concB,
        threwMsg,
        cancelCaught,
        s1Entries,
        disposePrev1,
        disposePrev2,
        streamBytes: Array.from(bytes),
        pullPrev,
        afterAll,
      });
    }

    if (url.pathname === '/d6-bugs') {
      // --- D6-BUG-1: Console resilience on fake prototypes, Proxies, Symbols, null-proto ---
      const fakeDate = Object.create(Date.prototype);
      fakeDate.label = 'fake-date';
      const fakeAb = Object.create(ArrayBuffer.prototype);
      const fakeMap = Object.create(Map.prototype);
      const fakeSet = Object.create(Set.prototype);
      const fakeRx = Object.create(RegExp.prototype, {
        source: {
          get() {
            throw new RangeError('rx-source-trap');
          },
        },
      });
      const throwingOwnKeysProxy = new Proxy(
        {},
        {
          ownKeys() {
            throw new TypeError('ownKeys-exploded');
          },
        },
      );
      const throwingCtorObj = Object.defineProperty(
        { ok: 1 },
        'constructor',
        {
          get() {
            throw new Error('ctor-exploded');
          },
        },
      );
      const revocable = Proxy.revocable([1, 2, 3], {});
      revocable.revoke();
      const fnProxy = new Proxy(function sample() {}, {
        get() {
          throw new Error('fn-name-exploded');
        },
      });
      const symErr = new Error();
      Object.defineProperty(symErr, 'stack', { value: '' });
      Object.defineProperty(symErr, 'name', { value: Symbol('SymErrName') });
      Object.defineProperty(symErr, 'message', { value: Symbol('SymErrMsg') });
      const nullProto = Object.assign(Object.create(null), { bare: 42 });

      console.log('CONSOLE-FAKE-PROTOS', fakeDate, fakeAb, fakeMap, fakeSet, fakeRx);
      console.log('CONSOLE-PROXIES', throwingOwnKeysProxy, throwingCtorObj, revocable.proxy, fnProxy);
      console.error('CONSOLE-SYM-ERR', symErr);
      const partial = new Error('still readable');
      Object.defineProperty(partial, 'stack', { value: '' });
      const badField = { get() { throw new TypeError('field'); }, enumerable: true };
      Object.defineProperty(partial, 'name', badField);
      const sparse = [, 1, 2];
      Object.defineProperty(sparse, 1, badField);
      console.log('CONSOLE-PARTIAL', partial, sparse, Object.defineProperty({ ok: 3 }, 'bad', badField));
      console.log('CONSOLE-NULL-SPECS %s %d %f %o', nullProto, nullProto, nullProto, nullProto);

      // --- D6-BUG-2 & P2-RES-1: scheduler.wait() Object.prototype.signal pollution & huge delay ---
      const waitLengthIsZero = Scheduler.prototype.wait.length === 0;
      let cancelWithAbortedProtoOk = false;
      let singleArgWithAbortedProtoOk = false;
      let waitWithTruthyProtoOk = false;
      let singleArgWithTruthyProtoOk = false;
      try {
        Object.prototype.signal = AbortSignal.abort(new Error('proto-polluted'));
        const singleRes1 = await scheduler.wait(2);
        const undefRes1 = await scheduler.wait(2, undefined);
        const nullRes1 = await scheduler.wait(2, null);
        singleArgWithAbortedProtoOk =
          singleRes1 === undefined && undefRes1 === undefined && nullRes1 === undefined;

        const ctrl = new AbortController();
        const p = scheduler.wait(10000, { signal: ctrl.signal });
        setTimeout(() => ctrl.abort('explicit-abort-won'), 5);
        try {
          await p;
        } catch (reason) {
          cancelWithAbortedProtoOk = reason === 'explicit-abort-won';
        }

        Object.prototype.signal = 'non-signal-truthy-string';
        const singleRes2 = await scheduler.wait(2);
        const undefRes2 = await scheduler.wait(2, undefined);
        const nullRes2 = await scheduler.wait(2, null);
        singleArgWithTruthyProtoOk =
          singleRes2 === undefined && undefRes2 === undefined && nullRes2 === undefined;

        const ctrl2 = new AbortController();
        const res = await scheduler.wait(2, { signal: ctrl2.signal });
        waitWithTruthyProtoOk = res === undefined;
      } finally {
        delete Object.prototype.signal;
      }

      const hugeCtrl = new AbortController();
      const hugeWait1 = scheduler.wait(Number.MAX_VALUE, { signal: hugeCtrl.signal });
      const hugeWait2 = scheduler.wait(1e20, { signal: hugeCtrl.signal });
      const hugeWait3 = scheduler.wait(1e40, { signal: hugeCtrl.signal });
      const raceWinner = await Promise.race([
        hugeWait1.then(() => 'max-value-fired-early'),
        hugeWait2.then(() => '1e20-fired-early'),
        hugeWait3.then(() => '1e40-fired-early'),
        scheduler.wait(25).then(() => 'stayed-pending'),
      ]);
      hugeCtrl.abort('cleanup-huge');
      await Promise.allSettled([hugeWait1, hugeWait2, hugeWait3]);

      // --- D6-BUG-3: Body.prototype.formData() Uint8Array.prototype.subarray/.slice immunity ---
      const origSubarray = Uint8Array.prototype.subarray;
      const origSlice = Uint8Array.prototype.slice;
      let urlEncodedGreeting = '';
      let urlEncodedKey = '';
      let multipartField = '';
      let multipartFileText = '';
      try {
        Uint8Array.prototype.subarray = () => {
          throw new Error('subarray-tampered');
        };
        Uint8Array.prototype.slice = () => {
          throw new Error('slice-tampered');
        };
        const formReq = new Request('http://example.com/submit', {
          method: 'POST',
          headers: { 'content-type': 'application/x-www-form-urlencoded;charset=UTF-8' },
          body: 'greeting=hello%20world%21&k%3D1=a+b%2Bc',
        });
        const fd1 = await formReq.formData();
        urlEncodedGreeting = fd1.get('greeting');
        urlEncodedKey = fd1.get('k=1');

        const boundary = '----workerletAuditBoundary7MA4YWxkTrZu0gW';
        const mpBody = [
          '--' + boundary,
          'Content-Disposition: form-data; name="note"',
          '',
          'alpha-beta',
          '--' + boundary,
          'Content-Disposition: form-data; name="upload"; filename="hello.txt"',
          'Content-Type: text/plain',
          '',
          'file-payload-ok',
          '--' + boundary + '--',
          '',
        ].join('\\r\\n');
        const mpReq = new Request('http://example.com/upload', {
          method: 'POST',
          headers: { 'content-type': 'multipart/form-data; boundary=' + boundary },
          body: mpBody,
        });
        const fd2 = await mpReq.formData();
        multipartField = fd2.get('note');
        multipartFileText = await fd2.get('upload').text();
      } finally {
        Uint8Array.prototype.subarray = origSubarray;
        Uint8Array.prototype.slice = origSlice;
      }

      return Response.json({
        consoleSurvived: true,
        waitLengthIsZero,
        cancelWithAbortedProtoOk,
        singleArgWithAbortedProtoOk,
        waitWithTruthyProtoOk,
        singleArgWithTruthyProtoOk,
        raceWinner,
        urlEncodedGreeting,
        urlEncodedKey,
        multipartField,
        multipartFileText,
      });
    }

    return new Response('not found', { status: 404 });
  },
};
`,
  );

  const { child, port, getStderr } = await startHost(hostBin, workerBin, appDir, [
    '--strict-sandbox',
    'on',
    '--bindings-dir',
    bindingsDir,
  ]);
  try {
    const rSec1 = await httpGet(port, '/d6-sec-1');
    assert.equal(
      rSec1.status,
      200,
      `D6-SEC-1 status ${rSec1.status}: ${rSec1.body}\n${getStderr()}`,
    );
    const sec1 = JSON.parse(rSec1.body);
    assert.equal(
      sec1.moduleProtoIsFnProto,
      true,
      'WebAssembly.Module [[Prototype]] must be Function.prototype',
    );
    assert.equal(sec1.moduleCtorProp, true);
    assert.equal(
      sec1.wasmProtoIsObjProto,
      true,
      'WebAssembly [[Prototype]] must be Object.prototype',
    );
    assert.equal(sec1.wasmTag, '[object WebAssembly]');
    assert.equal(
      sec1.protoCtorOutcome,
      'TypeError',
      'Function.prototype must not construct a Wasm Module',
    );
    assert.equal(
      sec1.protoHasCompile,
      false,
      'Object.getPrototypeOf(WebAssembly) must not expose compile/instantiate',
    );
    for (const outcome of [
      sec1.reflectOutcome,
      sec1.instOutcome,
      sec1.streamCompileOutcome,
      sec1.streamInstOutcome,
    ]) {
      assert.equal(outcome, 'true:Wasm code generation disallowed by embedder');
    }
    assert.equal(
      sec1.bindingWasmAnswer,
      42,
      'Trusted Binding Wasm must remain independent of User deny',
    );
    assert.equal(
      sec1.bindingWasmValidate,
      true,
      'Trusted Binding WebAssembly.validate() must remain allowed when User denies wasm',
    );
    assert.equal(
      sec1.userWasmValidate,
      false,
      'User WebAssembly.validate() must return false when permissions.engine.deny includes wasm',
    );
    assert.equal(
      sec1.userValidateBadArg,
      'TypeError',
      'WebAssembly.validate() must still reject non-BufferSource arguments with TypeError',
    );

    const rSec2 = await httpGet(port, '/d6-sec-2');
    assert.equal(
      rSec2.status,
      200,
      `D6-SEC-2 status ${rSec2.status}: ${rSec2.body}\n${getStderr()}`,
    );
    const sec2 = JSON.parse(rSec2.body);
    assert.deepEqual(sec2.first, { initialCount: 0, names: ['start-first', 'dur-first'] });
    assert.deepEqual(sec2.concA, { initialCount: 0, names: ['start-concA', 'dur-concA'] });
    assert.deepEqual(sec2.concB, { initialCount: 0, names: ['start-concB', 'dur-concB'] });
    assert.match(sec2.threwMsg, /intentional-binding-throw:start-throwing,dur-throwing/);
    assert.equal(sec2.cancelCaught, true);
    assert.equal(sec2.s1Entries, 0);
    assert.equal(sec2.disposePrev1, 0);
    assert.equal(sec2.disposePrev2, 0);
    assert.deepEqual(sec2.streamBytes, [7, 8, 9]);
    assert.equal(sec2.pullPrev, 0);
    assert.deepEqual(sec2.afterAll, { initialCount: 0, names: ['start-final', 'dur-final'] });

    const rBugs = await httpGet(port, '/d6-bugs');
    assert.equal(
      rBugs.status,
      200,
      `D6-BUGS status ${rBugs.status}: ${rBugs.body}\n${getStderr()}`,
    );
    const bugs = JSON.parse(rBugs.body);
    assert.deepEqual(bugs, {
      consoleSurvived: true,
      waitLengthIsZero: true,
      cancelWithAbortedProtoOk: true,
      singleArgWithAbortedProtoOk: true,
      waitWithTruthyProtoOk: true,
      singleArgWithTruthyProtoOk: true,
      raceWinner: 'stayed-pending',
      urlEncodedGreeting: 'hello world!',
      urlEncodedKey: 'a b+c',
      multipartField: 'alpha-beta',
      multipartFileText: 'file-payload-ok',
    });

    const stderr = getStderr();
    assert.match(stderr, /CONSOLE-FAKE-PROTOS/);
    assert.match(stderr, /CONSOLE-PROXIES.*\[Thrown: TypeError\]/);
    assert.match(stderr, /CONSOLE-SYM-ERR Symbol\(SymErrName\): Symbol\(SymErrMsg\)/);
    const partialLog = stderr.split('\n').find((line) => line.includes('CONSOLE-PARTIAL'));
    assert.ok(partialLog);
    assert.ok(
      JSON.parse(partialLog).message.endsWith(
        'CONSOLE-PARTIAL [Thrown: TypeError]: still readable [<empty>, [Thrown: TypeError], 2] {"ok": 3, "bad": [Thrown: TypeError]}',
      ),
    );
    assert.match(stderr, /CONSOLE-NULL-SPECS \[Unprintable\] NaN NaN/);
  } finally {
    await stopHost(child);
  }

  // Exercise the Host policy separately, with an application that permits Wasm.
  // This fixture uses Linux strict isolation and a Unix admin socket.
  if (process.platform === 'linux') {
    const hostConfig = path.join(tmpRoot, 'host.json');
    fs.writeFileSync(
      hostConfig,
      JSON.stringify({
        apiVersion: 'workerlet/host-v3',
        paths: {
          applications: tmpRoot,
          bindings: bindingsDir,
          state: path.join(tmpRoot, 'state'),
          secrets: path.join(tmpRoot, 'secrets', '{application}'),
        },
        admin: { unix: path.join(tmpRoot, 'admin.sock') },
        listeners: [{ name: 'public', tcp: '127.0.0.1:8080', routing: { mode: 'path' } }],
        isolation: { mode: 'strict' },
        permissions: { engine: { deny: ['wasm'] } },
        maximums: { pool: { maxWorkers: 1 } },
      }),
    );
    const appConfig = path.join(appDir, 'workerlet.json');
    const config = JSON.parse(fs.readFileSync(appConfig, 'utf8'));
    config.permissions = {};
    fs.writeFileSync(appConfig, JSON.stringify(config));
    const restricted = await startHost(hostBin, workerBin, appDir, [
      '--bindings-dir',
      bindingsDir,
      '--host-config',
      hostConfig,
    ]);
    try {
      const result = await httpGet(restricted.port, '/@workerlet/local/host-wasm');
      assert.equal(result.status, 200, restricted.getStderr());
      assert.deepEqual(JSON.parse(result.body), { valid: false, outcome: 'CompileError' });
    } finally {
      await stopHost(restricted.child);
    }
  }
}

async function testWasmAllowedDetachedAndSubclassSemantics(hostBin, workerBin, tmpRoot) {
  const appDir = path.join(tmpRoot, 'wasm-allowed-app');
  fs.mkdirSync(appDir, { recursive: true });
  fs.writeFileSync(
    path.join(appDir, 'workerlet.json'),
    JSON.stringify({ apiVersion: 'workerlet/app-v4', entry: 'worker.mjs' }),
  );
  fs.writeFileSync(
    path.join(appDir, 'worker.mjs'),
    `
const WASM = new Uint8Array(${JSON.stringify(VALID_WASM_BYTES)});

export default {
  async fetch() {
    class SubModule extends WebAssembly.Module {}
    const sub = new SubModule(WASM);
    const isSub = sub instanceof SubModule && sub instanceof WebAssembly.Module;
    const exportsList = WebAssembly.Module.exports(sub);

    const { compile, instantiate, compileStreaming, instantiateStreaming } = WebAssembly;
    // Mutate WebAssembly.compile to ensure detached instantiate / compileStreaming
    // do not dispatch through mutable this.compile.
    const savedCompile = WebAssembly.compile;
    WebAssembly.compile = async () => {
      throw new Error('mutable-compile-called');
    };
    try {
      const mod = await compile(WASM);
      const instFromMod = await instantiate(mod);
      const pairFromBytes = await instantiate(WASM);
      const makeResp = (ct = 'application/wasm') =>
        new Response(WASM, { status: 200, headers: { 'content-type': ct } });
      const streamMod = await compileStreaming(makeResp());
      const streamPair = await instantiateStreaming(makeResp());

      // W3C WebAssembly Web API: compileStreaming requires exact 'application/wasm'
      // (ASCII case-insensitive, NO MIME parameters such as '; charset=utf-8'), and
      // must not depend on mutable String.prototype.trim / toLowerCase.
      const savedTrim = String.prototype.trim;
      const savedLower = String.prototype.toLowerCase;
      String.prototype.trim = () => 'application/wasm';
      String.prototype.toLowerCase = () => {
        throw new Error('mutable-toLowerCase-called');
      };
      let upperCaseStreamingOk = false;
      let paramMimeRejected = 'none';
      let wrongMimeRejected = 'none';
      try {
        const upperMod = await compileStreaming(makeResp('APPLICATION/WASM'));
        upperCaseStreamingOk = (await instantiate(upperMod)).exports.answer() === 42;
        try {
          await compileStreaming(makeResp('application/wasm; charset=utf-8'));
        } catch (err) {
          paramMimeRejected = err.name;
        }
        try {
          await compileStreaming(makeResp('text/plain'));
        } catch (err) {
          wrongMimeRejected = err.name;
        }
      } finally {
        String.prototype.trim = savedTrim;
        String.prototype.toLowerCase = savedLower;
      }

      // Verify Memory.prototype.grow() detaches the previous ArrayBuffer via core
      // without depending on mutable globalThis.structuredClone.
      const savedClone = globalThis.structuredClone;
      globalThis.structuredClone = () => {
        throw new Error('mutable-structuredClone-called');
      };
      let oldDetached = false;
      let grownBytes = 0;
      try {
        const mem = new WebAssembly.Memory({ initial: 1, maximum: 2 });
        const oldBuf = mem.buffer;
        mem.grow(1);
        oldDetached = oldBuf.byteLength === 0;
        grownBytes = mem.buffer.byteLength;
      } finally {
        globalThis.structuredClone = savedClone;
      }

      // Verify WebAssembly.instantiate(Module, importObject) reads importObject
      // getters synchronously before returning the Promise (WebAssembly JS-API).
      const IMPORT_WASM = new Uint8Array([
        0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x02, 0x08, 0x01, 0x01, 0x6d, 0x01, 0x67,
        0x03, 0x7f, 0x00,
      ]);
      const importMod = new WebAssembly.Module(IMPORT_WASM);
      const getterOrder = [];
      const importObj = {
        get m() {
          getterOrder.push('module');
          return {
            get g() {
              getterOrder.push('global');
              return 7;
            },
          };
        },
      };
      const instPromise = instantiate(importMod, importObj);
      const syncGetters = getterOrder.slice();
      await instPromise;

      // PR43-P0-1: WebAssembly.Memory.prototype.buffer (both standalone and
      // WAMR-backed) must reject ArrayBuffer.prototype.transfer*() with
      // TypeError and structuredClone/MessagePort transfer with DataCloneError.
      const MEM_WASM = new Uint8Array([
        0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,
        0x05, 0x04, 0x01, 0x01, 0x01, 0x02,
        0x07, 0x0a, 0x01, 0x06, 0x6d, 0x65, 0x6d, 0x6f, 0x72, 0x79, 0x02, 0x00,
      ]);
      const checkNonDetachable = (buf) => {
        const catchName = (fn) => {
          try {
            fn();
            return 'none';
          } catch (err) {
            return err?.name ?? String(err);
          }
        };
        const ch = new MessageChannel();
        try {
          return {
            tSame: catchName(() => buf.transfer()),
            tZero: catchName(() => buf.transfer(0)),
            tFixed: catchName(() => buf.transferToFixedLength()),
            tImm: catchName(() => buf.transferToImmutable()),
            sc: catchName(() => structuredClone(buf, { transfer: [buf] })),
            mp: catchName(() => ch.port1.postMessage(buf, [buf])),
            intact: buf.byteLength === 65536,
          };
        } finally {
          ch.port1.close();
          ch.port2.close();
        }
      };
      const standaloneMem = new WebAssembly.Memory({ initial: 1, maximum: 2 });
      const standaloneNonDetachable = checkNonDetachable(standaloneMem.buffer);
      const wamrMemInst = new WebAssembly.Instance(new WebAssembly.Module(MEM_WASM));
      const wamrBuf = wamrMemInst.exports.memory.buffer;
      const wamrNonDetachable = checkNonDetachable(wamrBuf);
      wamrMemInst.exports.memory.grow(1);
      const wamrGrownBytes = wamrMemInst.exports.memory.buffer.byteLength;

      // WL-FN-P0-1 (part 1): Dropping all refs to a Wasm Instance & Memory while
      // retaining a TypedArray view over its linear memory must detach the
      // ArrayBuffer before WAMR frees linear memory (no heap UAF under ASan).
      let survivingView;
      let survivingBuf;
      (() => {
        const ephemeral = new WebAssembly.Instance(new WebAssembly.Module(MEM_WASM));
        survivingBuf = ephemeral.exports.memory.buffer;
        survivingView = new Uint8Array(survivingBuf);
        survivingView[0] = 0x41;
        survivingView[1] = 0x42;
        survivingView[2] = 0x43;
      })();
      for (let round = 0; round < 32 && !survivingBuf.detached; round += 1) {
        // Allocate unreachable cyclic garbage so QuickJS refcounting cannot
        // reclaim it immediately and malloc_size crosses rt->gc_threshold,
        // triggering cycle GC to collect ephemeral (instance <-> WeakMap[mem]).
        for (let j = 0; j < 256; j += 1) {
          const cyc = { idx: j, pad: new Uint8Array(4096) };
          cyc.self = cyc;
        }
      }
      const gcDetached = survivingBuf.detached === true && survivingBuf.byteLength === 0;
      const gcViewLen = survivingView.byteLength;
      const gcViewRead = survivingView[0];
      survivingView[0] = 0x5a;
      const gcViewDecoded = new TextDecoder().decode(survivingView);

      // WL-FN-P0-1 (part 2): Binding a WebAssembly.Memory({ initial: 0 }) to an
      // Instance must unconditionally detach its prior 0-byte standalone buffer.
      const IMPORT_ZERO_MEM = new Uint8Array([
        0, 97, 115, 109, 1, 0, 0, 0, 2, 13, 1, 3, 101, 110, 118, 3, 109, 101, 109, 2, 1, 0, 2,
      ]);
      const zeroMem = new WebAssembly.Memory({ initial: 0, maximum: 2 });
      const oldZeroBuf = zeroMem.buffer;
      const zeroOldWasAttached = oldZeroBuf.byteLength === 0 && oldZeroBuf.detached === false;
      new WebAssembly.Instance(new WebAssembly.Module(IMPORT_ZERO_MEM), {
        env: { mem: zeroMem },
      });
      const zeroOldDetachedAfterBind =
        oldZeroBuf.detached === true &&
        zeroMem.buffer !== oldZeroBuf &&
        zeroMem.buffer.detached === false;

      // R3-P2-1: 0-page WAMR-backed WebAssembly.Memory.prototype.buffer must
      // also reject .transfer() (TypeError) and structuredClone transfer (DataCloneError).
      const zeroWamrBuf = zeroMem.buffer;
      let zeroWamrTransferErr = 'none';
      try {
        zeroWamrBuf.transfer();
      } catch (err) {
        zeroWamrTransferErr = err?.name ?? String(err);
      }
      let zeroWamrCloneErr = 'none';
      try {
        structuredClone(zeroWamrBuf, { transfer: [zeroWamrBuf] });
      } catch (err) {
        zeroWamrCloneErr = err?.name ?? String(err);
      }
      const zeroWamrNonDetachable =
        zeroWamrTransferErr === 'TypeError' &&
        zeroWamrCloneErr === 'DataCloneError' &&
        zeroWamrBuf.detached === false;

      // WL-FN-P0-2 (part 1): Imported Memory preserves pre-existing non-zero bytes,
      // applies active (data) segments on top (disjoint + overlapping), and exposes
      // both to (start) before instantiation completes.
      const IMPORT_MEM_ACTIVE_DATA = new Uint8Array([
        0, 97, 115, 109, 1, 0, 0, 0, 1, 9, 2, 96, 0, 0, 96, 1, 127, 1, 127, 2, 13, 1, 3, 101, 110,
        118, 3, 109, 101, 109, 2, 1, 1, 2, 3, 3, 2, 0, 1, 7, 12, 1, 8, 114, 101, 97, 100, 66, 121,
        116, 101, 0, 1, 8, 1, 0, 10, 35, 2, 25, 0, 65, 192, 0, 65, 0, 45, 0, 0, 65, 8, 45, 0, 0,
        115, 65, 32, 45, 0, 0, 115, 58, 0, 0, 11, 7, 0, 32, 0, 45, 0, 0, 11, 11, 18, 2, 0, 65, 8,
        11, 2, 170, 187, 0, 65, 32, 11, 5, 104, 101, 108, 108, 111,
      ]);
      const dataMem = new WebAssembly.Memory({ initial: 1, maximum: 2 });
      new Uint8Array(dataMem.buffer).set([0x11, 0x22, 0x33, 0x44], 0);
      new Uint8Array(dataMem.buffer).set([0x55, 0x66], 8);
      const dataInst = new WebAssembly.Instance(new WebAssembly.Module(IMPORT_MEM_ACTIVE_DATA), {
        env: { mem: dataMem },
      });
      const dataBytes = new Uint8Array(dataMem.buffer);
      const importedMemActiveData = {
        pre0: Array.from(dataBytes.slice(0, 4)),
        overlap8: Array.from(dataBytes.slice(8, 10)),
        active32: new TextDecoder().decode(dataBytes.slice(32, 37)),
        start64: dataBytes[64],
        wasmRead64: dataInst.exports.readByte(64),
      };

      // WL-FN-P0-2 (part 2): Imported funcref Table preserves pre-existing funcref
      // at index 0, applies active (elem) at index 1 & overlapping index 2, and
      // exposes active (elem) (and seeded imported funcrefs) to (start).
      const HELPER_FUNCS_A = new Uint8Array([
        0, 97, 115, 109, 1, 0, 0, 0, 1, 5, 1, 96, 0, 1, 127, 3, 3, 2, 0, 0, 7, 15, 2, 4, 102, 110,
        65, 49, 0, 0, 4, 102, 110, 65, 50, 0, 1, 10, 13, 2, 5, 0, 65, 239, 0, 11, 5, 0, 65, 222,
        1, 11,
      ]);
      const IMPORT_TABLE_ACTIVE_ELEM = new Uint8Array([
        0, 97, 115, 109, 1, 0, 0, 0, 1, 13, 3, 96, 0, 1, 127, 96, 1, 127, 1, 127, 96, 0, 0, 2, 13,
        1, 3, 101, 110, 118, 3, 116, 98, 108, 1, 112, 0, 4, 3, 5, 4, 0, 0, 1, 2, 6, 6, 1, 127, 1,
        65, 0, 11, 7, 41, 4, 4, 102, 110, 66, 49, 0, 0, 4, 102, 110, 66, 50, 0, 1, 7, 99, 97, 108,
        108, 73, 100, 120, 0, 2, 13, 115, 116, 97, 114, 116, 79, 98, 115, 101, 114, 118, 101, 100,
        3, 0, 8, 1, 3, 9, 8, 1, 0, 65, 1, 11, 2, 0, 1, 10, 37, 4, 5, 0, 65, 205, 2, 11, 5, 0, 65,
        188, 3, 11, 7, 0, 32, 0, 17, 0, 0, 11, 15, 0, 65, 1, 17, 0, 0, 65, 2, 17, 0, 0, 106, 36,
        0, 11,
      ]);
      const IMPORT_TABLE_SEEDED_START = new Uint8Array([
        0, 97, 115, 109, 1, 0, 0, 0, 1, 8, 2, 96, 0, 1, 127, 96, 0, 0, 2, 24, 2, 3, 101, 110, 118,
        4, 102, 110, 65, 49, 0, 0, 3, 101, 110, 118, 3, 116, 98, 108, 1, 112, 0, 4, 3, 3, 2, 0, 1,
        6, 6, 1, 127, 1, 65, 0, 11, 7, 23, 2, 3, 102, 110, 67, 0, 1, 13, 115, 116, 97, 114, 116,
        79, 98, 115, 101, 114, 118, 101, 100, 3, 0, 8, 1, 2, 9, 7, 1, 0, 65, 1, 11, 1, 1, 10, 23,
        2, 5, 0, 65, 244, 3, 11, 15, 0, 65, 0, 17, 0, 0, 65, 1, 17, 0, 0, 106, 36, 0, 11,
      ]);
      const IMPORT_EXTERNREF_TABLE_START = new Uint8Array([
        0, 97, 115, 109, 1, 0, 0, 0, 1, 4, 1, 96, 0, 0, 2, 13, 1, 3, 101, 110, 118, 3, 116, 98,
        108, 1, 111, 0, 3, 3, 2, 1, 0, 8, 1, 0, 10, 12, 1, 10, 0, 65, 1, 65, 0, 37, 0, 38, 0, 11,
      ]);
      const helperA = new WebAssembly.Instance(new WebAssembly.Module(HELPER_FUNCS_A));
      const funcTbl = new WebAssembly.Table({ element: 'funcref', initial: 4 });
      funcTbl.set(0, helperA.exports.fnA1);
      funcTbl.set(2, helperA.exports.fnA2);
      const elemInst = new WebAssembly.Instance(new WebAssembly.Module(IMPORT_TABLE_ACTIVE_ELEM), {
        env: { tbl: funcTbl },
      });
      const call1 = elemInst.exports.callIdx(1);
      const call2 = elemInst.exports.callIdx(2);
      const importedTableActiveElem = {
        slot0Identity: funcTbl.get(0) === helperA.exports.fnA1,
        slot0Val: funcTbl.get(0)(),
        slot1Identity: funcTbl.get(1) === elemInst.exports.fnB1,
        slot1Val: funcTbl.get(1)(),
        slot2Identity: funcTbl.get(2) === elemInst.exports.fnB2,
        slot2Val: funcTbl.get(2)(),
        slot3Null: funcTbl.get(3) === null,
        startObserved: elemInst.exports.startObserved.value,
        call1,
        call2,
      };

      const seededTbl = new WebAssembly.Table({ element: 'funcref', initial: 4 });
      seededTbl.set(0, helperA.exports.fnA1);
      const seededInst = new WebAssembly.Instance(
        new WebAssembly.Module(IMPORT_TABLE_SEEDED_START),
        { env: { fnA1: helperA.exports.fnA1, tbl: seededTbl } },
      );
      const importedTableSeededStart = {
        slot0Identity: seededTbl.get(0) === helperA.exports.fnA1,
        slot1Identity: seededTbl.get(1) === seededInst.exports.fnC,
        startObserved: seededInst.exports.startObserved.value,
      };

      const extTbl = new WebAssembly.Table({ element: 'externref', initial: 3 });
      const extMarker = { tag: 'pre-existing-externref' };
      extTbl.set(0, extMarker);
      new WebAssembly.Instance(new WebAssembly.Module(IMPORT_EXTERNREF_TABLE_START), {
        env: { tbl: extTbl },
      });
      const importedExternrefTableStart = {
        slot0Same: extTbl.get(0) === extMarker,
        slot1CopiedByStart: extTbl.get(1) === extMarker,
        slot2Null: extTbl.get(2) === null,
      };

      return Response.json({
        isSub,
        exportName: exportsList[0]?.name,
        a1: instFromMod.exports.answer(),
        a2: pairFromBytes.instance.exports.answer(),
        a3: (await instantiate(streamMod)).exports.answer(),
        a4: streamPair.instance.exports.answer(),
        oldDetached,
        grownBytes,
        syncGetters,
        upperCaseStreamingOk,
        paramMimeRejected,
        wrongMimeRejected,
        standaloneNonDetachable,
        wamrNonDetachable,
        wamrGrownBytes,
        gcDetached,
        gcViewLen,
        gcViewReadIsUndef: gcViewRead === undefined,
        gcViewDecoded,
        zeroOldWasAttached,
        zeroOldDetachedAfterBind,
        zeroWamrNonDetachable,
        importedMemActiveData,
        importedTableActiveElem,
        importedTableSeededStart,
        importedExternrefTableStart,
      });
    } finally {
      WebAssembly.compile = savedCompile;
    }
  },
};
`,
  );

  const { child, port, getStderr } = await startHost(hostBin, workerBin, appDir, [
    '--strict-sandbox',
    'on',
  ]);
  try {
    const res = await httpGet(port, '/');
    assert.equal(res.status, 200, `${res.body}\n${getStderr()}`);
    assert.deepEqual(JSON.parse(res.body), {
      isSub: true,
      exportName: 'answer',
      a1: 42,
      a2: 42,
      a3: 42,
      a4: 42,
      oldDetached: true,
      grownBytes: 131072,
      syncGetters: ['module', 'global'],
      upperCaseStreamingOk: true,
      paramMimeRejected: 'TypeError',
      wrongMimeRejected: 'TypeError',
      standaloneNonDetachable: {
        tSame: 'TypeError',
        tZero: 'TypeError',
        tFixed: 'TypeError',
        tImm: 'TypeError',
        sc: 'DataCloneError',
        mp: 'DataCloneError',
        intact: true,
      },
      wamrNonDetachable: {
        tSame: 'TypeError',
        tZero: 'TypeError',
        tFixed: 'TypeError',
        tImm: 'TypeError',
        sc: 'DataCloneError',
        mp: 'DataCloneError',
        intact: true,
      },
      wamrGrownBytes: 131072,
      gcDetached: true,
      gcViewLen: 0,
      gcViewReadIsUndef: true,
      gcViewDecoded: '',
      zeroOldWasAttached: true,
      zeroOldDetachedAfterBind: true,
      zeroWamrNonDetachable: true,
      importedMemActiveData: {
        pre0: [0x11, 0x22, 0x33, 0x44],
        overlap8: [0xaa, 0xbb],
        active32: 'hello',
        start64: 0x11 ^ 0xaa ^ 0x68,
        wasmRead64: 0x11 ^ 0xaa ^ 0x68,
      },
      importedTableActiveElem: {
        slot0Identity: true,
        slot0Val: 111,
        slot1Identity: true,
        slot1Val: 333,
        slot2Identity: true,
        slot2Val: 444,
        slot3Null: true,
        startObserved: 777,
        call1: 333,
        call2: 444,
      },
      importedTableSeededStart: {
        slot0Identity: true,
        slot1Identity: true,
        startObserved: 611,
      },
      importedExternrefTableStart: {
        slot0Same: true,
        slot1CopiedByStart: true,
        slot2Null: true,
      },
    });
  } finally {
    await stopHost(child);
  }
}

async function main() {
  const { host: hostBin, worker: workerBin } = parseArgs(process.argv);
  const tmpRoot = fs.mkdtempSync(path.join(os.tmpdir(), 'workerlet-wasm-policy-intrinsic-'));
  try {
    await testWasmDenyPrototypeAndBindingIsolation(hostBin, workerBin, tmpRoot);
    await testWasmAllowedDetachedAndSubclassSemantics(hostBin, workerBin, tmpRoot);
    console.log('PASS: wasm_policy_and_intrinsic_hardening');
  } finally {
    fs.rmSync(tmpRoot, { recursive: true, force: true });
  }
}

main().catch((err) => {
  console.error(err);
  process.exit(1);
});
