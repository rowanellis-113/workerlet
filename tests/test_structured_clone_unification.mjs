import assert from 'node:assert/strict';
import { registerHooks } from 'node:module';
import test from 'node:test';
import v8 from 'node:v8';

// Mock tjs:internal/core and txiki-polyfills/event-target.js in-process so we can
// execute the real bootstrap JS modules (runtime-intrinsics, dom-exception,
// structured-clone, message-channel, performance, console, timers_global) directly
// under Node.js without needing a compiled worker binary.
const immutableBuffers = new WeakSet();
const detachedBuffers = new WeakSet();
const loggedMessages = [];
let currentTimingScope = 1;

const CLASS_ORDINARY = 1;
const CLASS_ARRAY = 2;
const CLASS_MAP = 3;
const CLASS_SET = 4;
const CLASS_DOM_EXCEPTION = 5;
const CLASS_DATA_VIEW = 6;
const CLASS_INT8 = 7;
const CLASS_UINT8 = 8;
const CLASS_UINT8_CLAMPED = 9;
const CLASS_INT16 = 10;
const CLASS_UINT16 = 11;
const CLASS_INT32 = 12;
const CLASS_UINT32 = 13;
const CLASS_FLOAT32 = 14;
const CLASS_FLOAT64 = 15;
const CLASS_BIGINT64 = 16;
const CLASS_BIGUINT64 = 17;
const CLASS_FLOAT16 = 18;
const CLASS_OTHER = 99;

function mockObjectClass(val) {
  if (val === null || typeof val !== 'object') return CLASS_OTHER;
  if (Array.isArray(val)) return CLASS_ARRAY;
  if (val instanceof Map) return CLASS_MAP;
  if (val instanceof Set) return CLASS_SET;
  if (val instanceof DOMException) return CLASS_DOM_EXCEPTION;
  if (val instanceof DataView) return CLASS_DATA_VIEW;
  if (val instanceof Int8Array) return CLASS_INT8;
  if (val instanceof Uint8Array) return CLASS_UINT8;
  if (val instanceof Uint8ClampedArray) return CLASS_UINT8_CLAMPED;
  if (val instanceof Int16Array) return CLASS_INT16;
  if (val instanceof Uint16Array) return CLASS_UINT16;
  if (val instanceof Int32Array) return CLASS_INT32;
  if (val instanceof Uint32Array) return CLASS_UINT32;
  if (val instanceof Float32Array) return CLASS_FLOAT32;
  if (val instanceof Float64Array) return CLASS_FLOAT64;
  if (val instanceof BigInt64Array) return CLASS_BIGINT64;
  if (val instanceof BigUint64Array) return CLASS_BIGUINT64;
  if (typeof globalThis.Float16Array === 'function' && val instanceof globalThis.Float16Array) {
    return CLASS_FLOAT16;
  }
  const proto = Object.getPrototypeOf(val);
  if (proto === Object.prototype || proto === null) return CLASS_ORDINARY;
  return CLASS_OTHER;
}

const mockCore = {
  serialize(value) {
    return v8.serialize(value);
  },
  deserialize(bytes) {
    return v8.deserialize(bytes);
  },
  objectClass: mockObjectClass,
  isArrayBuffer(value) {
    return value instanceof ArrayBuffer;
  },
  isImmutableArrayBuffer(value) {
    return value instanceof ArrayBuffer && immutableBuffers.has(value);
  },
  detachArrayBuffer(value) {
    if (immutableBuffers.has(value)) {
      throw new TypeError('Cannot transfer an immutable ArrayBuffer');
    }
    detachedBuffers.add(value);
    try {
      value.transfer();
    } catch {
      // Already detached.
    }
  },
  workerletCurrentTimingScope() {
    return currentTimingScope;
  },
  workerletLog(level, message) {
    loggedMessages.push({ level, message });
  },
};

globalThis.__WORKERLET_TEST_MOCK_CORE__ = mockCore;

// Provide txiki-style EventTarget.prototype.__init if absent (used by js/performance.js).
if (typeof EventTarget.prototype.__init !== 'function') {
  EventTarget.prototype.__init = function __init() {};
}

registerHooks({
  resolve(specifier, context, nextResolve) {
    if (specifier === 'tjs:internal/core') {
      return { shortCircuit: true, url: 'mock:tjs-internal-core' };
    }
    if (specifier === 'txiki-polyfills/event-target.js') {
      return { shortCircuit: true, url: 'mock:txiki-event-target' };
    }
    return nextResolve(specifier, context);
  },
  load(url, context, nextLoad) {
    if (url === 'mock:tjs-internal-core') {
      return {
        shortCircuit: true,
        format: 'module',
        source: 'export default globalThis.__WORKERLET_TEST_MOCK_CORE__;',
      };
    }
    if (url === 'mock:txiki-event-target') {
      return {
        shortCircuit: true,
        format: 'module',
        source: `
          export const Event = globalThis.Event;
          export function toEventString(v) { return String(v); }
          const handlers = new WeakMap();
          export function defineEventAttribute(proto, type) {
            Object.defineProperty(proto, 'on' + type, {
              configurable: true,
              enumerable: true,
              get() {
                const map = handlers.get(this);
                return map ? map.get(type) ?? null : null;
              },
              set(fn) {
                let map = handlers.get(this);
                if (!map) { map = new Map(); handlers.set(this, map); }
                const prev = map.get(type);
                if (prev) this.removeEventListener(type, prev);
                if (typeof fn === 'function') {
                  map.set(type, fn);
                  this.addEventListener(type, fn);
                } else {
                  map.delete(type);
                }
              },
            });
          }
          export function dispatchTrustedEvent(target, event) {
            return target.dispatchEvent(event);
          }
        `,
      };
    }
    return nextLoad(url, context);
  },
});

function expectDomException(fn, expectedName) {
  let caught = null;
  try {
    fn();
  } catch (err) {
    caught = err;
  }
  assert.ok(caught instanceof DOMException, `expected DOMException, got ${caught}`);
  assert.equal(caught.name, expectedName);
}

test('two-phase runtime-intrinsics captures primordials without triggering R-07 lazy globals', async () => {
  // Materialize Node's lazy undici globals (Response/Headers) before installing traps,
  // since workerlet installs Response/Headers eagerly before captureRuntimeIntrinsics().
  void globalThis.Response;
  void globalThis.Headers;
  const savedDescriptors = new Map();
  const lazyGlobals = [
    'ReadableStream',
    'WritableStream',
    'TransformStream',
    'URLPattern',
    'EventSource',
    'WebAssembly',
  ];
  const touched = [];
  for (const name of lazyGlobals) {
    savedDescriptors.set(name, Object.getOwnPropertyDescriptor(globalThis, name));
    Object.defineProperty(globalThis, name, {
      configurable: true,
      get() {
        touched.push(name);
        throw new Error(`R-07 violation: touched lazy global ${name}`);
      },
    });
  }
  try {
    const { runtimeIntrinsics, captureRuntimeIntrinsics } =
      await import('../js/runtime-intrinsics.js');
    // Phase 1 must already populate ECMAScript + native primordials at import time.
    assert.equal(runtimeIntrinsics.Object, Object);
    assert.equal(runtimeIntrinsics.Map, Map);
    assert.equal(runtimeIntrinsics.DOMException, DOMException);
    assert.equal(typeof runtimeIntrinsics.arrayBufferDetachedGet, 'function');
    assert.equal(typeof runtimeIntrinsics.domExceptionNameGet, 'function');
    assert.equal(runtimeIntrinsics.nativePerformance, globalThis.performance);
    assert.deepEqual(touched, []);

    captureRuntimeIntrinsics();
    assert.equal(runtimeIntrinsics.AbortController, globalThis.AbortController);
    assert.equal(runtimeIntrinsics.EventTarget, globalThis.EventTarget);
    assert.equal(runtimeIntrinsics.Response, globalThis.Response);
    assert.deepEqual(touched, []);
  } finally {
    for (const [name, desc] of savedDescriptors) {
      if (desc) Object.defineProperty(globalThis, name, desc);
      else delete globalThis[name];
    }
  }
});

test('unified 4-phase structuredClone and MessagePort transfer', async () => {
  const { streamGlobals } = await import('../js/stream-globals.js');
  streamGlobals.ReadableStream = globalThis.ReadableStream;
  streamGlobals.WritableStream = globalThis.WritableStream;
  streamGlobals.TransformStream = globalThis.TransformStream;

  const { QuotaExceededError } = await import('../js/dom-exception.js');
  const { structuredClone } = await import('../js/structured-clone.js');
  await import('../js/message-channel.js');

  // 1. QuotaExceededError + cycles + TypedArray over transferred ArrayBuffer
  const qErr = new QuotaExceededError('disk full', { quota: 100, requested: 200 });
  const ab = new ArrayBuffer(4);
  new Uint8Array(ab).set([10, 20, 30, 40]);
  const view = new Uint8Array(ab, 1, 2);
  const cyclic = { err: qErr, view };
  cyclic.self = cyclic;

  const cloned = structuredClone(cyclic, { transfer: [ab] });
  assert.equal(ab.detached, true);
  assert.equal(cloned.self, cloned);
  assert.ok(cloned.err instanceof QuotaExceededError);
  assert.equal(cloned.err.quota, 100);
  assert.equal(cloned.err.requested, 200);
  assert.deepEqual([...cloned.view], [20, 30]);

  // 2. Immutable ArrayBuffer rejection is atomic (sibling buffer stays live)
  const liveBuf = new ArrayBuffer(8);
  const immBuf = new ArrayBuffer(8);
  immutableBuffers.add(immBuf);
  expectDomException(
    () => structuredClone([liveBuf, immBuf], { transfer: [liveBuf, immBuf] }),
    'DataCloneError',
  );
  assert.equal(liveBuf.detached, false);

  // 3. Phase C post-capture re-validation: getter mutates buffer to immutable mid-clone
  const abA = new ArrayBuffer(8);
  const abB = new ArrayBuffer(8);
  const hostile = {
    a: abA,
    get poison() {
      immutableBuffers.add(abB);
      return abB;
    },
  };
  expectDomException(() => structuredClone(hostile, { transfer: [abA, abB] }), 'DataCloneError');
  assert.equal(abA.detached, false, 'Phase C failure must not detach sibling buffers');

  // 4. structuredClone transfers entangled MessagePort & neuters original
  const ch1 = new globalThis.MessageChannel();
  expectDomException(() => structuredClone(ch1.port1), 'DataCloneError');
  const transferredPort = structuredClone(ch1.port1, { transfer: [ch1.port1] });
  assert.notEqual(transferredPort, ch1.port1);
  // Original port is now closed, so transferring it again fails.
  expectDomException(() => structuredClone(ch1.port1, { transfer: [ch1.port1] }), 'DataCloneError');
  const received = await new Promise((resolve) => {
    ch1.port2.onmessage = (ev) => resolve(ev.data);
    transferredPort.postMessage({ ok: 42 });
  });
  assert.deepEqual(received, { ok: 42 });

  // 5. Phase C re-validation when getter closes a MessagePort mid-clone
  const chClose = new globalThis.MessageChannel();
  const abWithPort = new ArrayBuffer(4);
  const hostilePort = {
    buf: abWithPort,
    get closeIt() {
      chClose.port1.close();
      return chClose.port1;
    },
  };
  expectDomException(
    () => structuredClone(hostilePort, { transfer: [abWithPort, chClose.port1] }),
    'DataCloneError',
  );
  assert.equal(abWithPort.detached, false);

  // 6. MessagePort.postMessage transfers ReadableStream (default), WritableStream, TransformStream
  //    and rejects immutable ArrayBuffer & overlapping TransformStream endpoints.
  const ch2 = new globalThis.MessageChannel();
  const immMsgBuf = new ArrayBuffer(4);
  immutableBuffers.add(immMsgBuf);
  expectDomException(() => ch2.port1.postMessage(immMsgBuf, [immMsgBuf]), 'DataCloneError');

  const tsDup = new TransformStream();
  expectDomException(() => ch2.port1.postMessage(tsDup, [tsDup, tsDup.readable]), 'DataCloneError');

  const rs = new ReadableStream({
    start(c) {
      c.enqueue('stream-chunk');
      c.close();
    },
  });
  const written = [];
  const ws = new WritableStream({
    write(chunk) {
      written.push(chunk);
    },
  });
  const delivered = await new Promise((resolve) => {
    ch2.port2.onmessage = (ev) => resolve(ev.data);
    ch2.port1.postMessage({ rs, ws }, [rs, ws]);
  });
  assert.equal(rs.locked, true);
  assert.equal(ws.locked, true);
  const readVal = (await delivered.rs.getReader().read()).value;
  assert.equal(readVal, 'stream-chunk');
  const writer = delivered.ws.getWriter();
  await writer.write('hello-ws');
  await writer.close();
  assert.deepEqual(written, ['hello-ws']);

  // 7. PR32-P0-7 internal clone hook
  const hooked = { secret: 1 };
  mockCore._registerStructuredCloneHook(hooked, () => ({ clonedByHook: 99 }));
  assert.deepEqual(structuredClone(hooked), { clonedByHook: 99 });
  ch1.port2.close();
  transferredPort.close();
  ch2.port1.close();
  ch2.port2.close();
});

test('extracted performance.js and console.js preserve R-05 per-request scope isolation', async () => {
  const { getTimingScopeState, clearUserTimingScope, readEntryFields } =
    await import('../js/performance.js');
  const { consoleObject } = await import('../js/console.js');

  currentTimingScope = 101;
  const m1 = globalThis.performance.mark('start-a', { detail: { req: 101 } });
  assert.equal(readEntryFields(m1).name, 'start-a');
  consoleObject.count('hits');

  currentTimingScope = 202;
  assert.equal(globalThis.performance.getEntriesByName('start-a').length, 0);
  consoleObject.count('hits');
  assert.equal(loggedMessages.at(-1).message, 'hits: 1');

  currentTimingScope = 101;
  assert.equal(globalThis.performance.getEntriesByName('start-a').length, 1);
  consoleObject.count('hits');
  assert.equal(loggedMessages.at(-1).message, 'hits: 2');

  clearUserTimingScope(101);
  assert.equal(getTimingScopeState(false), undefined);
  clearUserTimingScope(202);
});

test('extracted js/node/timers_global.js preserves R-09 generation isolation and active resources', async () => {
  const { createNodeGlobalTimers } = await import('../js/node/timers_global.js');

  const bags = new Map();
  let currentGen = 1;
  let requestActive = true;
  let alsSnap = { id: 'req-1' };
  const warnings = [];
  const nextTicks = [];
  let nextTimerId = 1;
  const scheduledTimers = new Map();

  const P = {
    TypeError,
    Number,
    Set,
    Promise,
    objectDefineProperty: Object.defineProperty,
    performance: globalThis.performance,
    setTimeout(fn, delay) {
      const id = nextTimerId++;
      scheduledTimers.set(id, { fn, delay, refed: true });
      return id;
    },
    clearTimeout(id) {
      scheduledTimers.delete(id);
    },
    clearInterval(id) {
      scheduledTimers.delete(id);
    },
    setAdd: (s, v) => s.add(v),
    setDelete: (s, v) => s.delete(v),
    setSizeGet: (s) => s.size,
    arrayPush: (a, v) => a.push(v),
    arrayIndexOf: (a, v) => a.indexOf(v),
    arraySplice: (a, i, n) => a.splice(i, n),
    numberIsNaN: Number.isNaN,
    numberIsFinite: Number.isFinite,
    mathTrunc: Math.trunc,
    mathMax: Math.max,
    mathFloor: Math.floor,
    symToPrimitive: Symbol.toPrimitive,
    symDispose: Symbol.dispose,
    symPromisifyCustom: Symbol('nodejs.util.promisify.custom'),
    getOpt: (opts, key) => (opts && typeof opts === 'object' ? opts[key] : undefined),
    createNodeError(code, msg, Ctor = Error) {
      const err = new Ctor(msg);
      err.code = code;
      return err;
    },
    invalidArgType(name, expected) {
      return new TypeError(`${name} must be ${expected}`);
    },
    reflectApply: Reflect.apply,
  };

  const native = {
    enqueueNextTick(fn) {
      nextTicks.push(fn);
    },
    getRequestBag(create) {
      if (!bags.has(currentGen) && create) bags.set(currentGen, {});
      return bags.get(currentGen) ?? null;
    },
    currentRequestGeneration: () => currentGen,
    isRequestActive: () => requestActive,
    alsGetSnapshot: () => alsSnap,
    alsSwapSnapshot(next) {
      const prev = alsSnap;
      alsSnap = next;
      return prev;
    },
    setTimeoutUnref(fn, delay) {
      const id = nextTimerId++;
      scheduledTimers.set(id, { fn, delay, refed: false });
      return id;
    },
  };

  const timers = createNodeGlobalTimers(P, native, {
    reportUncaughtCompatError(err) {
      throw err;
    },
    emitWarning(msg, type) {
      warnings.push({ msg, type });
    },
  });

  // Negative delay triggers TimeoutNegativeWarning once per request and clamps to 1
  assert.equal(timers.normalizeTimerDelay(-5), 1);
  assert.equal(warnings.length, 1);
  assert.equal(warnings[0].type, 'TimeoutNegativeWarning');

  // Schedule a timer in generation 1
  let fired = 0;
  const t1 = timers.setTimeout(() => {
    fired += 1;
    assert.equal(timers.getCurrentTimerResource(), t1);
  }, 10);
  assert.deepEqual(timers.getActiveResourcesInfo(), ['Timeout']);

  // Cross-generation refresh/unref in generation 2 must be a no-op (R-09)
  currentGen = 2;
  const idBefore = Number(t1);
  t1.refresh();
  assert.equal(Number(t1), idBefore);

  // Return to generation 1 and fire timer
  currentGen = 1;
  scheduledTimers.get(idBefore).fn();
  assert.equal(fired, 1);
  assert.deepEqual(timers.getActiveResourcesInfo(), []);

  // nextTick + getCurrentTimerResource
  let tickSeen = null;
  timers.nextTick(
    (a, b) => {
      tickSeen = { sum: a + b, res: timers.getCurrentTimerResource() };
    },
    3,
    4,
  );
  nextTicks.shift()();
  assert.equal(tickSeen.sum, 7);
  assert.deepEqual(tickSeen.res.args, [3, 4]);
});
