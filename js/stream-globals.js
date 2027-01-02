// Keep constructor identities per realm even when an application changes the globals.
const ObjectCtor = Object;
const FunctionCtor = Function;
const PromiseCtor = Promise;
const Uint8ArrayCtor = Uint8Array;
const ArrayBufferCtor = ArrayBuffer;
const WeakMapCtor = WeakMap;
const WeakSetCtor = WeakSet;
const SetCtor = Set;
const ArrayCtor = Array;
const NumberCtor = Number;
const MathObj = Math;
const SymbolCtor = Symbol;
const RegExpCtor = RegExp;
const TypeErrorCtor = TypeError;
const ReflectObj = Reflect;

const objectCreate = ObjectCtor.create;
const objectDefineProperties = ObjectCtor.defineProperties;
const objectDefineProperty = ObjectCtor.defineProperty;
const objectPrototype = ObjectCtor.prototype;
const objectIsPrototypeOf = objectPrototype.isPrototypeOf;
const reflectApply = ReflectObj.apply;
const reflectDeleteProperty = ReflectObj.deleteProperty;
const reflectGetOwnPropertyDescriptor = ReflectObj.getOwnPropertyDescriptor;
const arrayPush = ArrayCtor.prototype.push;

export const streamGlobals = { __proto__: null, DOMException };

// Pristine stream prototype accessors/methods captured at the exact instant
// stream-module.js finishes defining constructors (before returning them to
// user code) so structuredClone never reads user-mutated stream prototypes.
export const streamAccessors = {
  __proto__: null,
  rsLockedGet: null,
  rsGetReader: null,
  rsPipeTo: null,
  wsLockedGet: null,
  tsReadableGet: null,
  tsWritableGet: null,
};

let cachedRsValues = null;
let streamGlobalLoader;

function cloneNullProtoDesc(desc) {
  if (desc === undefined) return undefined;
  const out = { __proto__: null };
  if ('value' in desc) {
    out.value = desc.value;
    out.writable = desc.writable;
  } else {
    out.get = desc.get;
    out.set = desc.set;
  }
  out.enumerable = desc.enumerable;
  out.configurable = desc.configurable;
  return out;
}

const savedIntrinsics = [];
let lazyIntrinsicsPhase2Captured = false;

function recordIntrinsic(obj, prop) {
  if (obj === undefined || obj === null) return;
  const desc = reflectGetOwnPropertyDescriptor(obj, prop);
  if (desc !== undefined) {
    reflectApply(arrayPush, savedIntrinsics, [
      { __proto__: null, obj, prop, desc: cloneNullProtoDesc(desc) },
    ]);
  }
}

// Phase 1: capture ECMAScript intrinsics immediately at module load before any
// user code can execute.
for (const prop of [
  'Object',
  'Function',
  'Promise',
  'Uint8Array',
  'ArrayBuffer',
  'WeakMap',
  'WeakSet',
  'Set',
  'Array',
  'Number',
  'Math',
  'Symbol',
  'RegExp',
  'TypeError',
  'RangeError',
  'Error',
]) {
  recordIntrinsic(globalThis, prop);
}
for (const prop of ['defineProperty', 'defineProperties', 'create', 'assign']) {
  recordIntrinsic(ObjectCtor, prop);
}
recordIntrinsic(objectPrototype, 'hasOwnProperty');
for (const prop of ['call', 'apply', 'bind']) {
  recordIntrinsic(FunctionCtor.prototype, prop);
}
for (const prop of ['resolve', 'reject']) {
  recordIntrinsic(PromiseCtor, prop);
}
for (const prop of ['then', 'catch']) {
  recordIntrinsic(PromiseCtor.prototype, prop);
}
recordIntrinsic(Uint8ArrayCtor.prototype, 'set');
for (const prop of ['get', 'set', 'delete']) {
  recordIntrinsic(WeakMapCtor.prototype, prop);
}
for (const prop of ['has', 'add']) {
  recordIntrinsic(WeakSetCtor.prototype, prop);
}
recordIntrinsic(ArrayBufferCtor, 'isView');
recordIntrinsic(ArrayCtor, 'isArray');
for (const prop of ['isNaN', 'isFinite', 'isInteger']) {
  recordIntrinsic(NumberCtor, prop);
}
recordIntrinsic(MathObj, 'trunc');
for (const prop of ['asyncIterator', 'iterator', 'toStringTag', 'for']) {
  recordIntrinsic(SymbolCtor, prop);
}

// Phase 2: called from bootstrap.js after Web Platform polyfills (timers, URL,
// structuredClone) are installed and before any user code runs.
export function captureLazyLoadIntrinsics() {
  if (lazyIntrinsicsPhase2Captured) return;
  lazyIntrinsicsPhase2Captured = true;
  for (const prop of ['queueMicrotask', 'URL', 'structuredClone']) {
    recordIntrinsic(globalThis, prop);
  }
}

let activeCleanGuardCount = 0;

function pushCleanIntrinsics() {
  const restores = [];
  for (let i = 0; i < savedIntrinsics.length; i += 1) {
    const entry = savedIntrinsics[i];
    const obj = entry.obj;
    const prop = entry.prop;
    const saved = entry.desc;
    const cur = reflectGetOwnPropertyDescriptor(obj, prop);
    if (
      cur !== undefined &&
      cur.value === saved.value &&
      cur.get === saved.get &&
      cur.set === saved.set &&
      cur.writable === saved.writable &&
      cur.enumerable === saved.enumerable &&
      cur.configurable === saved.configurable
    ) {
      continue;
    }
    if (cur === undefined || cur.configurable) {
      objectDefineProperty(obj, prop, saved);
      reflectApply(arrayPush, restores, [
        { __proto__: null, obj, prop, cur: cloneNullProtoDesc(cur), mode: 0 },
      ]);
    } else if ('value' in cur && cur.writable && 'value' in saved) {
      obj[prop] = saved.value;
      reflectApply(arrayPush, restores, [
        { __proto__: null, obj, prop, cur: cloneNullProtoDesc(cur), mode: 1 },
      ]);
    }
  }
  return restores;
}

function popCleanIntrinsics(restores) {
  if (restores === null) return;
  for (let i = restores.length - 1; i >= 0; i -= 1) {
    const item = restores[i];
    if (item.mode === 1) {
      item.obj[item.prop] = item.cur.value;
    } else if (item.cur === undefined) {
      reflectDeleteProperty(item.obj, item.prop);
    } else {
      objectDefineProperty(item.obj, item.prop, item.cur);
    }
  }
}

export function withCleanLazyLoadIntrinsics(fn) {
  activeCleanGuardCount += 1;
  const restores = pushCleanIntrinsics();
  try {
    return fn();
  } finally {
    popCleanIntrinsics(restores);
    activeCleanGuardCount -= 1;
  }
}

export function captureStreamAccessors(refreshGetReader = false) {
  if (streamGlobals.ReadableStream) {
    const proto = streamGlobals.ReadableStream.prototype;
    if (streamAccessors.rsLockedGet === null) {
      streamAccessors.rsLockedGet = reflectGetOwnPropertyDescriptor(proto, 'locked')?.get ?? null;
      streamAccessors.rsGetReader = proto.getReader ?? null;
      streamAccessors.rsPipeTo = proto.pipeTo ?? null;
      cachedRsValues = proto.values ?? null;
    } else if (refreshGetReader && typeof proto.getReader === 'function') {
      streamAccessors.rsGetReader = proto.getReader;
    }
  }
  if (streamAccessors.wsLockedGet === null && streamGlobals.WritableStream) {
    const proto = streamGlobals.WritableStream.prototype;
    streamAccessors.wsLockedGet = reflectGetOwnPropertyDescriptor(proto, 'locked')?.get ?? null;
  }
  if (streamAccessors.tsReadableGet === null && streamGlobals.TransformStream) {
    const proto = streamGlobals.TransformStream.prototype;
    streamAccessors.tsReadableGet = reflectGetOwnPropertyDescriptor(proto, 'readable')?.get ?? null;
    streamAccessors.tsWritableGet = reflectGetOwnPropertyDescriptor(proto, 'writable')?.get ?? null;
  }
}

let queueMicrotaskWarmed = false;
function warmStreamQueueMicrotask() {
  if (queueMicrotaskWarmed || !streamGlobals.ReadableStream || !cachedRsValues) return;
  queueMicrotaskWarmed = true;
  try {
    const probe = new streamGlobals.ReadableStream({
      start(c) {
        c.enqueue(0);
        c.close();
      },
    });
    const iter = reflectApply(cachedRsValues, probe, []);
    reflectApply(iter.next, iter, []);
  } catch {
    // Best-effort latch of js/streams.js internal _queueMicrotask under clean intrinsics.
  }
}

export function setStreamGlobalLoader(loader) {
  streamGlobalLoader = loader;
}

export function getStreamGlobal(name) {
  if (streamGlobals[name] === undefined) {
    if (typeof streamGlobalLoader !== 'function') {
      throw new TypeErrorCtor(`stream global loader is not initialized: ${name}`);
    }
    streamGlobalLoader(name);
  }
  return streamGlobals[name];
}

// Check realm stream membership without waking lazy Streams when none have been
// constructed yet, and without reading user-mutable globalThis or Symbol.hasInstance.
export function isStreamInstance(value, name = 'ReadableStream') {
  const ctor = streamGlobals[name];
  return (
    ctor !== undefined &&
    value !== null &&
    typeof value === 'object' &&
    reflectApply(objectIsPrototypeOf, ctor.prototype, [value])
  );
}

let streamModuleLoaded = false;
let streamModuleRestores = null;

function streamDefineProperty(target, prop, descriptor) {
  const res = objectDefineProperty(target, prop, descriptor);
  if (target === streamGlobals) {
    if (prop === 'ReadableStream' || prop === 'WritableStream' || prop === 'TransformStream') {
      captureStreamAccessors(false);
    } else if (prop === 'TransformStreamDefaultController') {
      streamModuleLoaded = true;
      warmStreamQueueMicrotask();
      if (streamModuleRestores !== null) {
        const restores = streamModuleRestores;
        streamModuleRestores = null;
        popCleanIntrinsics(restores);
      }
    }
  }
  return res;
}

// The generated polyfill runs after application code. Bind the operations
// it uses to install its prototypes before application code can replace them,
// and guard lazy module evaluation against polluted globals/prototypes (PROTO-ISO-01).
export const streamObject = {
  __proto__: null,
  create: objectCreate,
  defineProperties: objectDefineProperties,
  get defineProperty() {
    if (!streamModuleLoaded && streamModuleRestores === null && activeCleanGuardCount === 0) {
      streamModuleRestores = pushCleanIntrinsics();
    }
    return streamDefineProperty;
  },
  prototype: objectPrototype,
};
export const streamPromise = PromiseCtor;
