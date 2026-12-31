#!/usr/bin/env node
// Permanent regression suite for v0.6.0 Stage W1:
// 1. Default workerlet/app-v4 keeps dynamic eval/Function and interpreted Wasm enabled,
//    reports Unix Epoch performance.timeOrigin aligned with Date.now(), and clamps
//    negative setTimeout delays to 0 ms.
// 2. permissions.engine.deny: ["eval", "wasm"] enforces ECMA-262 PerformEval
//    non-string passthrough (eval(42) === 42), CreateDynamicFunction pre-ToString
//    EvalError across Function/GeneratorFunction/AsyncFunction/AsyncGeneratorFunction,
//    WebAssembly.CompileError across Module/compile/instantiate/compileStreaming/instantiateStreaming,
//    and workerlet:permissions query reporting ("denied" vs "unavailable").
// 3. Top-level module evaluation denies setTimeout, setInterval, and AbortSignal.timeout
//    with TypeError("WORKERLET_TOP_LEVEL_IO_DENIED: ..."), while request-scoped timers succeed.

import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { httpGet, parseArgs, startHost, stopHost } from './helpers/host_harness.mjs';

// Minimal valid Wasm module: (module (func (export "answer") (result i32) i32.const 42))
const VALID_WASM_BYTES = [
  0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x05, 0x01, 0x60, 0x00, 0x01, 0x7f, 0x03,
  0x02, 0x01, 0x00, 0x07, 0x0a, 0x01, 0x06, 0x61, 0x6e, 0x73, 0x77, 0x65, 0x72, 0x00, 0x00, 0x0a,
  0x06, 0x01, 0x04, 0x00, 0x41, 0x2a, 0x0b,
];

async function testDefaultAppV3AndTopLevelTimerGate(hostBin, workerBin, tmpRoot) {
  const appDir = path.join(tmpRoot, 'default-app-v3');
  fs.mkdirSync(appDir, { recursive: true });
  fs.writeFileSync(
    path.join(appDir, 'workerlet.json'),
    JSON.stringify({
      apiVersion: 'workerlet/app-v4',
      entry: 'worker.mjs',
      permissions: {
        modules: ['workerlet:permissions'],
      },
    }),
  );
  fs.writeFileSync(
    path.join(appDir, 'worker.mjs'),
    `
import { permissions } from 'workerlet:permissions';

const topLevelTimers = {};
for (const [label, fn] of [
  ['setTimeout', () => setTimeout(() => {}, 0)],
  ['setInterval', () => setInterval(() => {}, 10)],
  ['abortTimeout', () => AbortSignal.timeout(50)],
]) {
  try {
    fn();
    topLevelTimers[label] = { threw: false };
  } catch (err) {
    topLevelTimers[label] = { threw: true, name: err?.name, message: String(err?.message ?? '') };
  }
}

const WASM = new Uint8Array(${JSON.stringify(VALID_WASM_BYTES)});

export default {
  async fetch() {
    const evalSum = eval('40 + 2');
    const fnSum = new Function('a', 'b', 'return a + b;')(20, 22);
    const mod = new WebAssembly.Module(WASM);
    const inst = await WebAssembly.instantiate(WASM);
    const modInst = await WebAssembly.instantiate(mod);
    const negTimerElapsed = await new Promise((resolve) => {
      const t0 = performance.now();
      setTimeout(() => resolve(performance.now() - t0), -100);
    });
    const origin = performance.timeOrigin;
    const now = performance.now();
    const wall = Date.now();
    return Response.json({
      topLevelTimers,
      evalSum,
      fnSum,
      wasmAnswer: inst.instance.exports.answer(),
      wasmModAnswer: modInst.exports.answer(),
      negTimerFiredQuickly: negTimerElapsed < 2000,
      originEpochValid: origin > 1_700_000_000_000,
      originDriftMs: Math.abs(wall - (origin + now)),
      queryEval: permissions.query({ name: 'engine', operation: 'eval' }),
      queryWasm: permissions.query({ name: 'engine', operation: 'wasm' }),
      queryGc: permissions.query({ name: 'engine', operation: 'gc' }),
    });
  },
};
`,
  );

  const { child, port } = await startHost(hostBin, workerBin, appDir);
  try {
    const res = await httpGet(port, '/');
    assert.equal(res.status, 200, `expected 200, got ${res.status}: ${res.body}`);
    const body = JSON.parse(res.body);
    for (const key of ['setTimeout', 'setInterval', 'abortTimeout']) {
      assert.equal(body.topLevelTimers[key].threw, true, `${key} must throw at top level`);
      assert.equal(body.topLevelTimers[key].name, 'TypeError');
      assert.match(body.topLevelTimers[key].message, /WORKERLET_TOP_LEVEL_IO_DENIED/);
    }
    assert.equal(body.evalSum, 42);
    assert.equal(body.fnSum, 42);
    assert.equal(body.wasmAnswer, 42);
    assert.equal(body.wasmModAnswer, 42);
    assert.equal(body.negTimerFiredQuickly, true);
    assert.equal(body.originEpochValid, true);
    assert.ok(body.originDriftMs < 5000, `unexpected timeOrigin drift: ${body.originDriftMs}ms`);
    assert.equal(body.queryEval, 'granted');
    assert.equal(body.queryWasm, 'granted');
    assert.equal(body.queryGc, 'unavailable');
  } finally {
    await stopHost(child);
  }
}

async function testEngineDenyEvalAndWasm(hostBin, workerBin, tmpRoot) {
  const appDir = path.join(tmpRoot, 'denied-engine-app');
  fs.mkdirSync(appDir, { recursive: true });
  fs.writeFileSync(
    path.join(appDir, 'workerlet.json'),
    JSON.stringify({
      apiVersion: 'workerlet/app-v4',
      entry: 'worker.mjs',
      permissions: {
        modules: ['workerlet:permissions'],
        engine: {
          deny: ['eval', 'wasm'],
        },
      },
    }),
  );
  fs.writeFileSync(
    path.join(appDir, 'worker.mjs'),
    `
import { permissions } from 'workerlet:permissions';

const WASM = new Uint8Array(${JSON.stringify(VALID_WASM_BYTES)});
const GeneratorFunction = Object.getPrototypeOf(function* () {}).constructor;
const AsyncFunction = Object.getPrototypeOf(async function () {}).constructor;
const AsyncGeneratorFunction = Object.getPrototypeOf(async function* () {}).constructor;

function captureSync(fn) {
  try {
    fn();
    return 'ok';
  } catch (err) {
    return err?.name + ':' + err?.message;
  }
}

async function captureAsync(fn) {
  try {
    await fn();
    return 'ok';
  } catch (err) {
    return err?.name + ':' + err?.message;
  }
}

export default {
  async fetch() {
    const marker = { ok: 1 };
    const nonStringNumber = eval(42);
    const nonStringObj = eval(marker) === marker;

    const directEval = captureSync(() => eval('1 + 1'));
    const indirectEval = captureSync(() => (0, eval)('1 + 1'));

    let sideEffects = 0;
    const poisonArg = {
      toString() {
        sideEffects += 1;
        throw new Error('side-effect-ran');
      },
    };
    const fnCtors = [
      captureSync(() => new Function(poisonArg, poisonArg)),
      captureSync(() => Function(poisonArg)),
      captureSync(() => new GeneratorFunction(poisonArg)),
      captureSync(() => new AsyncFunction(poisonArg)),
      captureSync(() => new AsyncGeneratorFunction(poisonArg)),
    ];

    const wasmBadArg = captureSync(() => new WebAssembly.Module(123));
    const wasmModule = captureSync(() => new WebAssembly.Module(WASM));
    const wasmCompile = await captureAsync(() => WebAssembly.compile(WASM));
    const wasmInstantiate = await captureAsync(() => WebAssembly.instantiate(WASM));
    const makeResp = () =>
      new Response(WASM, { status: 200, headers: { 'content-type': 'application/wasm' } });
    const wasmCompileStreaming = await captureAsync(() => WebAssembly.compileStreaming(makeResp()));
    const wasmInstantiateStreaming = await captureAsync(() =>
      WebAssembly.instantiateStreaming(makeResp()),
    );
    const wasmValidate = WebAssembly.validate(WASM);

    return Response.json({
      nonStringNumber,
      nonStringObj,
      directEval,
      indirectEval,
      sideEffects,
      fnCtors,
      wasmBadArg,
      wasmModule,
      wasmCompile,
      wasmInstantiate,
      wasmCompileStreaming,
      wasmInstantiateStreaming,
      wasmValidate,
      queryEval: permissions.query({ name: 'engine', operation: 'eval' }),
      queryWasm: permissions.query({ name: 'engine', operation: 'wasm' }),
    });
  },
};
`,
  );

  const { child, port } = await startHost(hostBin, workerBin, appDir);
  try {
    const res = await httpGet(port, '/');
    assert.equal(res.status, 200, `expected 200, got ${res.status}: ${res.body}`);
    const body = JSON.parse(res.body);
    assert.equal(body.nonStringNumber, 42);
    assert.equal(body.nonStringObj, true);
    assert.match(body.directEval, /^EvalError:Code generation from strings disallowed/);
    assert.match(body.indirectEval, /^EvalError:Code generation from strings disallowed/);
    assert.equal(body.sideEffects, 0, 'CreateDynamicFunction must fail before parameter ToString');
    for (const outcome of body.fnCtors) {
      assert.match(outcome, /^EvalError:Code generation from strings disallowed/);
    }
    assert.match(body.wasmBadArg, /^TypeError:/);
    for (const outcome of [
      body.wasmModule,
      body.wasmCompile,
      body.wasmInstantiate,
      body.wasmCompileStreaming,
      body.wasmInstantiateStreaming,
    ]) {
      assert.match(outcome, /^CompileError:Wasm code generation disallowed by embedder/);
    }
    assert.equal(
      body.wasmValidate,
      false,
      'WebAssembly.validate() must return false when permissions.engine.deny includes wasm',
    );
    assert.equal(body.queryEval, 'denied');
    assert.equal(body.queryWasm, 'denied');
  } finally {
    await stopHost(child);
  }
}

async function testUncaughtTopLevelTimerFailsStartup(hostBin, workerBin, tmpRoot) {
  const appDir = path.join(tmpRoot, 'uncaught-top-level-timer');
  fs.mkdirSync(appDir, { recursive: true });
  fs.writeFileSync(
    path.join(appDir, 'workerlet.json'),
    JSON.stringify({ apiVersion: 'workerlet/app-v4', entry: 'worker.mjs' }),
  );
  fs.writeFileSync(
    path.join(appDir, 'worker.mjs'),
    `
setTimeout(() => {}, 10);
export default {
  fetch() {
    return new Response('unreachable');
  },
};
`,
  );

  await assert.rejects(
    () => startHost(hostBin, workerBin, appDir),
    /WORKERLET_TOP_LEVEL_IO_DENIED/,
  );
}

async function main() {
  const args = parseArgs(process.argv);
  const tmpRoot = fs.mkdtempSync(
    path.join(os.tmpdir(), 'workerlet-engine-permissions-top-level-io-'),
  );
  try {
    await testDefaultAppV3AndTopLevelTimerGate(args.host, args.worker, tmpRoot);
    await testEngineDenyEvalAndWasm(args.host, args.worker, tmpRoot);
    await testUncaughtTopLevelTimerFailsStartup(args.host, args.worker, tmpRoot);
    console.log('PASS: engine_permissions_and_top_level_io');
  } finally {
    fs.rmSync(tmpRoot, { recursive: true, force: true });
  }
}

await main();
