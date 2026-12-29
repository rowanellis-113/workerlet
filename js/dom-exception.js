import core from 'tjs:internal/core';
import { getStreamGlobal, isStreamInstance, streamGlobals } from './stream-globals.js';

// QuickJS-ng provides the DOMException implementation and brand checks, but
// its Web IDL attributes are not enumerable. Web IDL requires interface
// prototype attributes to be enumerable.
for (const name of ['name', 'message', 'code']) {
  const descriptor = Object.getOwnPropertyDescriptor(DOMException.prototype, name);

  if (descriptor) {
    Object.defineProperty(DOMException.prototype, name, {
      ...descriptor,
      enumerable: true,
    });
  }
}

function toWebIdlDouble(value, label) {
  const number = +value;
  if (!Number.isFinite(number)) {
    throw new TypeError(`${label} must be a finite number`);
  }
  return number;
}

const domExceptionNameGetter = Object.getOwnPropertyDescriptor(DOMException.prototype, 'name')?.get;
const domExceptionMessageGetter = Object.getOwnPropertyDescriptor(
  DOMException.prototype,
  'message',
)?.get;

export class QuotaExceededError extends DOMException {
  #quota;
  #requested;

  static #hasBrand(value) {
    return value !== null && typeof value === 'object' && #quota in value;
  }

  static _capture(value) {
    if (!QuotaExceededError.#hasBrand(value)) {
      return null;
    }
    return {
      message: domExceptionMessageGetter ? domExceptionMessageGetter.call(value) : value.message,
      quota: value.#quota,
      requested: value.#requested,
    };
  }

  constructor(message = '', options = {}) {
    const text = message === undefined ? '' : `${message}`;
    let quota = null;
    let requested = null;
    if (options !== undefined && options !== null) {
      if (typeof options !== 'object' && typeof options !== 'function') {
        throw new TypeError('QuotaExceededError options must be an object');
      }
      const rawQuota = options.quota;
      if (rawQuota !== undefined) {
        quota = toWebIdlDouble(rawQuota, 'QuotaExceededError quota');
      }
      const rawRequested = options.requested;
      if (rawRequested !== undefined) {
        requested = toWebIdlDouble(rawRequested, 'QuotaExceededError requested');
      }
    }
    if (quota !== null && quota < 0) {
      throw new RangeError('QuotaExceededError quota must not be negative');
    }
    if (requested !== null && requested < 0) {
      throw new RangeError('QuotaExceededError requested must not be negative');
    }
    if (quota !== null && requested !== null && requested < quota) {
      throw new RangeError('QuotaExceededError requested must not be less than quota');
    }
    super(text, 'QuotaExceededError');
    this.#quota = quota;
    this.#requested = requested;
  }

  get quota() {
    return this.#quota;
  }

  get requested() {
    return this.#requested;
  }
}

for (const name of ['quota', 'requested']) {
  const descriptor = Object.getOwnPropertyDescriptor(QuotaExceededError.prototype, name);
  if (descriptor) {
    Object.defineProperty(QuotaExceededError.prototype, name, {
      ...descriptor,
      enumerable: true,
    });
  }
}

Object.defineProperty(QuotaExceededError.prototype, Symbol.toStringTag, {
  configurable: true,
  value: 'QuotaExceededError',
});

Object.defineProperty(globalThis, 'QuotaExceededError', {
  configurable: true,
  enumerable: false,
  writable: true,
  value: QuotaExceededError,
});

const captureQuota = QuotaExceededError._capture;
function cloneDomException(source) {
  const record = captureQuota(source);
  if (record === null) {
    return new DOMException(
      domExceptionMessageGetter.call(source),
      domExceptionNameGetter.call(source),
    );
  }
  const options = {};
  if (record.quota !== null) options.quota = record.quota;
  if (record.requested !== null) options.requested = record.requested;
  return new QuotaExceededError(record.message, options);
}

let cloneForMessagePortImpl = null;

export function cloneForMessagePort(value, transferBuffers, portPlaceholders, isMessagePort) {
  if (cloneForMessagePortImpl === null) {
    throw new TypeError('structuredClone support not initialized');
  }
  return cloneForMessagePortImpl(value, transferBuffers, portPlaceholders, isMessagePort);
}

export function installStructuredCloneDomExceptionSupport() {
  const cloneNative = globalThis.structuredClone;
  const classOf = core.objectClass;
  const ordinary = classOf({});
  const array = classOf([]);
  const map = classOf(new Map());
  const set = classOf(new Set());
  const exception = classOf(new DOMException());
  const dataView = classOf(new DataView(new ArrayBuffer(0)));
  const getter = (proto, key) => Object.getOwnPropertyDescriptor(proto, key).get;
  const detached = getter(ArrayBuffer.prototype, 'detached');
  const typed = Object.getPrototypeOf(Uint8Array.prototype);
  const typedBuffer = getter(typed, 'buffer');
  const typedOffset = getter(typed, 'byteOffset');
  const typedLength = getter(typed, 'length');
  const dataBuffer = getter(DataView.prototype, 'buffer');
  const dataOffset = getter(DataView.prototype, 'byteOffset');
  const dataLength = getter(DataView.prototype, 'byteLength');
  const viewConstructors = new Map([[dataView, DataView]]);
  for (const ctor of [
    Int8Array,
    Uint8Array,
    Uint8ClampedArray,
    Int16Array,
    Uint16Array,
    Int32Array,
    Uint32Array,
    Float32Array,
    Float64Array,
    BigInt64Array,
    BigUint64Array,
    globalThis.Float16Array,
  ]) {
    if (ctor) viewConstructors.set(classOf(new ctor(0)), ctor);
  }

  const cloneError = (message) => new DOMException(message, 'DataCloneError');
  const defineProperty = Object.defineProperty;
  const ownKeys = Object.keys;
  const hasOwn = Object.hasOwn;
  const mapEntries = Map.prototype.entries;
  const setValues = Set.prototype.values;
  const mapSet = Map.prototype.set;
  const setAdd = Set.prototype.add;
  const weakMapGet = WeakMap.prototype.get;
  const weakMapSet = WeakMap.prototype.set;
  const promiseCatch = Promise.prototype.catch;
  const u8Set = Uint8Array.prototype.set;
  const u8Subarray = Uint8Array.prototype.subarray;
  const u8Slice = Uint8Array.prototype.slice;

  // PR32-P0-7: unforgeable internal clone registry (never exposed on globalThis or Symbol.for).
  const internalCloneHooks = new WeakMap();
  core._registerStructuredCloneHook = (obj, fn) => {
    weakMapSet.call(internalCloneHooks, obj, fn);
  };

  // PR32-P1-1: use startup-captured streamGlobals/isStreamInstance so structuredClone
  // never wakes lazy js/streams.js or reads mutable globalThis.*Stream / Symbol.hasInstance.
  let cachedRsLockedGet = null;
  let cachedWsLockedGet = null;
  let cachedTsReadableGet = null;
  let cachedTsWritableGet = null;
  let cachedRsPipeTo = null;
  let cachedRsGetReader = null;
  let cachedRsCancel = null;

  function ensureStreamAccessors() {
    if (cachedRsLockedGet === null && streamGlobals.ReadableStream) {
      cachedRsLockedGet = Object.getOwnPropertyDescriptor(
        streamGlobals.ReadableStream.prototype,
        'locked',
      )?.get;
      cachedRsPipeTo = streamGlobals.ReadableStream.prototype.pipeTo;
      cachedRsGetReader = streamGlobals.ReadableStream.prototype.getReader;
      cachedRsCancel = streamGlobals.ReadableStream.prototype.cancel;
    }
    if (cachedWsLockedGet === null && streamGlobals.WritableStream) {
      cachedWsLockedGet = Object.getOwnPropertyDescriptor(
        streamGlobals.WritableStream.prototype,
        'locked',
      )?.get;
    }
    if (cachedTsReadableGet === null && streamGlobals.TransformStream) {
      cachedTsReadableGet = Object.getOwnPropertyDescriptor(
        streamGlobals.TransformStream.prototype,
        'readable',
      )?.get;
      cachedTsWritableGet = Object.getOwnPropertyDescriptor(
        streamGlobals.TransformStream.prototype,
        'writable',
      )?.get;
    }
  }

  function isGenuineReadableStream(v) {
    if (!isStreamInstance(v, 'ReadableStream')) return false;
    ensureStreamAccessors();
    try {
      cachedRsLockedGet.call(v);
      return true;
    } catch {
      return false;
    }
  }
  function isGenuineWritableStream(v) {
    if (!isStreamInstance(v, 'WritableStream')) return false;
    ensureStreamAccessors();
    try {
      cachedWsLockedGet.call(v);
      return true;
    } catch {
      return false;
    }
  }
  function isGenuineTransformStream(v) {
    if (!isStreamInstance(v, 'TransformStream')) return false;
    ensureStreamAccessors();
    try {
      cachedTsReadableGet.call(v);
      cachedTsWritableGet.call(v);
      return true;
    } catch {
      return false;
    }
  }
  function isTransferableStream(v) {
    return isGenuineReadableStream(v) || isGenuineWritableStream(v) || isGenuineTransformStream(v);
  }
  function isFakeStreamProto(v) {
    return (
      (isStreamInstance(v, 'ReadableStream') && !isGenuineReadableStream(v)) ||
      (isStreamInstance(v, 'WritableStream') && !isGenuineWritableStream(v)) ||
      (isStreamInstance(v, 'TransformStream') && !isGenuineTransformStream(v))
    );
  }
  function transferStreamObject(stream) {
    ensureStreamAccessors();
    const RS = getStreamGlobal('ReadableStream');
    const TS = getStreamGlobal('TransformStream');
    if (isGenuineReadableStream(stream)) {
      // Preserve byte ReadableStream (type: 'bytes') BYOB capability.
      const ctrl = stream._readableStreamController;
      if (ctrl && typeof ctrl === 'object' && '_byobRequest' in ctrl) {
        const reader = cachedRsGetReader.call(stream);
        return new RS({
          type: 'bytes',
          async pull(c) {
            const { done, value } = await reader.read();
            if (done) {
              c.close();
              if (c.byobRequest) c.byobRequest.respond(0);
              return;
            }
            const bytes =
              value instanceof Uint8Array
                ? value
                : new Uint8Array(value.buffer, value.byteOffset, value.byteLength);
            if (c.byobRequest && c.byobRequest.view) {
              const view = c.byobRequest.view;
              const dst = new Uint8Array(view.buffer, view.byteOffset, view.byteLength);
              const n = Math.min(dst.byteLength, bytes.byteLength);
              u8Set.call(dst, u8Subarray.call(bytes, 0, n));
              c.byobRequest.respond(n);
              if (n < bytes.byteLength) {
                c.enqueue(u8Slice.call(bytes, n));
              }
            } else {
              c.enqueue(bytes);
            }
          },
          cancel(reason) {
            return reader.cancel(reason);
          },
        });
      }
      const ts = new TS();
      promiseCatch.call(cachedRsPipeTo.call(stream, cachedTsWritableGet.call(ts)), () => {});
      return cachedTsReadableGet.call(ts);
    }
    if (isGenuineWritableStream(stream)) {
      const ts = new TS();
      promiseCatch.call(cachedRsPipeTo.call(cachedTsReadableGet.call(ts), stream), () => {});
      return cachedTsWritableGet.call(ts);
    }
    const readable = transferStreamObject(cachedTsReadableGet.call(stream));
    const writable = transferStreamObject(cachedTsWritableGet.call(stream));
    // Construct a genuinely branded TransformStream instance (passes Web IDL getter brand checks).
    const out = new TS();
    out._readable = readable;
    out._writable = writable;
    return out;
  }

  function cloneGraph(value, transfers, portPlaceholders, isMessagePort) {
    // Capture the graph before detaching anything. Records carry clone identity across
    // cycles. Container links are installed after transferred buffers and ports exist.
    const seen = new Map();
    const views = [];
    const links = [];
    function capture(source) {
      if (source === null || typeof source !== 'object') {
        if (typeof source === 'symbol' || typeof source === 'function') {
          throw cloneError('Value cannot be cloned');
        }
        return { copy: source };
      }
      if (seen.has(source)) return seen.get(source);
      if (isMessagePort && isMessagePort(source)) {
        if (!portPlaceholders || !portPlaceholders.has(source)) {
          throw cloneError('MessagePort must be listed in the transfer list');
        }
        const placeholder = portPlaceholders.get(source);
        seen.set(source, placeholder);
        return placeholder;
      }
      const record = { copy: undefined };
      seen.set(source, record);
      if (transfers.has(source)) return record;
      if (isTransferableStream(source)) {
        throw cloneError('Stream must be listed in the transfer list');
      }
      const internalHook = weakMapGet.call(internalCloneHooks, source);
      if (typeof internalHook === 'function') {
        record.copy = internalHook();
        return record;
      }
      const kind = classOf(source);
      if (kind === ordinary || kind === array) {
        const copy = kind === array ? new Array(source.length) : {};
        record.copy = copy;
        for (const key of ownKeys(source)) {
          if (!hasOwn(source, key)) continue;
          const child = capture(source[key]);
          links.push(() =>
            defineProperty(copy, key, {
              value: child.copy,
              writable: true,
              enumerable: true,
              configurable: true,
            }),
          );
        }
      } else if (kind === map) {
        const copy = new Map();
        record.copy = copy;
        for (const [k, v] of [...mapEntries.call(source)]) {
          const key = capture(k);
          const entry = capture(v);
          links.push(() => mapSet.call(copy, key.copy, entry.copy));
        }
      } else if (kind === set) {
        const copy = new Set();
        record.copy = copy;
        for (const v of [...setValues.call(source)]) {
          const entry = capture(v);
          links.push(() => setAdd.call(copy, entry.copy));
        }
      } else if (kind === exception) {
        record.copy = cloneDomException(source);
      } else if (viewConstructors.has(kind)) {
        const isData = kind === dataView;
        const buffer = (isData ? dataBuffer : typedBuffer).call(source);
        if (core.isArrayBuffer(buffer) && detached.call(buffer)) {
          throw cloneError('Cannot clone a detached view');
        }
        const backing = capture(buffer);
        const offset = (isData ? dataOffset : typedOffset).call(source);
        const length = (isData ? dataLength : typedLength).call(source);
        const ctor = viewConstructors.get(kind);
        views.push(() => {
          record.copy = new ctor(backing.copy, offset, length);
        });
      } else {
        record.copy = cloneNative(source);
      }
      return record;
    }

    const root = capture(value);
    // Validate all listed buffers/streams are still live and non-overlapping before detaching any.
    const seenEndpoints = new Set();
    for (const item of transfers) {
      if (core.isArrayBuffer(item)) {
        if (detached.call(item)) throw cloneError('Transfer buffer was detached during clone');
      } else if (isGenuineTransformStream(item)) {
        ensureStreamAccessors();
        const r = cachedTsReadableGet.call(item);
        const w = cachedTsWritableGet.call(item);
        if (cachedRsLockedGet.call(r) || cachedWsLockedGet.call(w)) {
          throw cloneError('Cannot transfer a locked stream');
        }
        if (seenEndpoints.has(r) || seenEndpoints.has(w)) {
          throw cloneError('Duplicate stream endpoint in transfer list');
        }
        seenEndpoints.add(r);
        seenEndpoints.add(w);
      } else if (isGenuineReadableStream(item)) {
        ensureStreamAccessors();
        if (cachedRsLockedGet.call(item)) throw cloneError('Cannot transfer a locked stream');
        if (seenEndpoints.has(item)) throw cloneError('Duplicate stream endpoint in transfer list');
        seenEndpoints.add(item);
      } else if (isGenuineWritableStream(item)) {
        ensureStreamAccessors();
        if (cachedWsLockedGet.call(item)) throw cloneError('Cannot transfer a locked stream');
        if (seenEndpoints.has(item)) throw cloneError('Duplicate stream endpoint in transfer list');
        seenEndpoints.add(item);
      }
    }
    for (const item of transfers) {
      if (core.isArrayBuffer(item)) {
        if (seen.has(item)) seen.get(item).copy = cloneNative(item);
        core.detachArrayBuffer(item);
      } else if (isTransferableStream(item)) {
        const transferred = transferStreamObject(item);
        if (seen.has(item)) seen.get(item).copy = transferred;
      }
    }
    return () => {
      for (const createView of views) createView();
      for (const link of links) link();
      return root.copy;
    };
  }

  function structuredClone(value, options = {}) {
    if (arguments.length === 0) throw new TypeError('structuredClone requires a value');
    const transfers = new Set();
    if (options != null && typeof options !== 'object' && typeof options !== 'function') {
      throw new TypeError('structuredClone options must be a dictionary');
    }
    const list = options?.transfer;
    if (list !== undefined) {
      if (list === null || (typeof list !== 'object' && typeof list !== 'function')) {
        throw new TypeError('transfer must be a sequence of objects');
      }
      const items = [];
      for (const item of list) {
        if (item === null || (typeof item !== 'object' && typeof item !== 'function')) {
          throw new TypeError('transfer entries must be objects');
        }
        items.push(item);
      }
      for (const item of items) {
        if (
          isFakeStreamProto(item) ||
          (!core.isArrayBuffer(item) && !isTransferableStream(item)) ||
          transfers.has(item)
        ) {
          throw cloneError('Expected distinct transferable objects in transfer list');
        }
        transfers.add(item);
      }
    }

    const finalize = cloneGraph(value, transfers, null, null);
    return finalize();
  }

  cloneForMessagePortImpl = (value, transferBuffers, portPlaceholders, isMessagePort) => {
    const transfers = new Set(transferBuffers);
    return cloneGraph(value, transfers, portPlaceholders, isMessagePort);
  };

  Object.defineProperty(globalThis, 'structuredClone', {
    configurable: true,
    enumerable: true,
    writable: true,
    value: structuredClone,
  });
}
