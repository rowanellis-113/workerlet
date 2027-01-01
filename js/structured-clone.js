// Unified 4-phase atomic HTML structuredClone and transfer engine shared by
// globalThis.structuredClone() and MessagePort.prototype.postMessage().

import core from 'tjs:internal/core';
import { cloneDomException } from './dom-exception.js';
import { runtimeIntrinsics } from './runtime-intrinsics.js';
import {
  captureStreamAccessors,
  getStreamGlobal,
  isStreamInstance,
  streamAccessors,
} from './stream-globals.js';

const {
  Array: ArrayCtor,
  ArrayBuffer: ArrayBufferCtor,
  DataView: DataViewCtor,
  DOMException: DOMExceptionCtor,
  Map: MapCtor,
  Set: SetCtor,
  TypeError: TypeErrorCtor,
  Uint8Array: Uint8ArrayCtor,
  WeakMap: WeakMapCtor,
  Int8Array: Int8ArrayCtor,
  Uint8ClampedArray: Uint8ClampedArrayCtor,
  Int16Array: Int16ArrayCtor,
  Uint16Array: Uint16ArrayCtor,
  Int32Array: Int32ArrayCtor,
  Uint32Array: Uint32ArrayCtor,
  Float32Array: Float32ArrayCtor,
  Float64Array: Float64ArrayCtor,
  BigInt64Array: BigInt64ArrayCtor,
  BigUint64Array: BigUint64ArrayCtor,
  Float16Array: Float16ArrayCtor,
  fnCall,
  arrayPush,
  mathMin,
  objectDefineProperty,
  objectKeys,
  objectHasOwn,
  mapGet,
  mapSet,
  mapHas,
  mapForEach,
  setAdd,
  setHas,
  setForEach,
  weakMapGet,
  weakMapSet,
  promiseCatch,
  arrayBufferByteLengthGet: abByteLength,
  arrayBufferDetachedGet: detached,
  typedArrayBufferGet: typedBuffer,
  typedArrayByteOffsetGet: typedOffset,
  typedArrayByteLengthGet: typedByteLength,
  typedArrayLengthGet: typedLength,
  dataViewBufferGet: dataBuffer,
  dataViewByteOffsetGet: dataOffset,
  dataViewByteLengthGet: dataLength,
  uint8ArraySet: u8Set,
  uint8ArraySubarray: u8Subarray,
  uint8ArraySlice: u8Slice,
} = runtimeIntrinsics;

const coreSerialize = core.serialize;
const coreDeserialize = core.deserialize;
const coreIsArrayBuffer = core.isArrayBuffer;
const coreIsImmutableArrayBuffer = core.isImmutableArrayBuffer;
const coreIsNonDetachableArrayBuffer = core.isNonDetachableArrayBuffer;
const coreDetachArrayBuffer = core.detachArrayBuffer;
const classOf = core.objectClass;

const ordinary = classOf({});
const array = classOf([]);
const map = classOf(new MapCtor());
const set = classOf(new SetCtor());
const exception = classOf(new DOMExceptionCtor());
const dataView = classOf(new DataViewCtor(new ArrayBufferCtor(0)));

const viewConstructors = new MapCtor([[dataView, DataViewCtor]]);
for (const ctor of [
  Int8ArrayCtor,
  Uint8ArrayCtor,
  Uint8ClampedArrayCtor,
  Int16ArrayCtor,
  Uint16ArrayCtor,
  Int32ArrayCtor,
  Uint32ArrayCtor,
  Float32ArrayCtor,
  Float64ArrayCtor,
  BigInt64ArrayCtor,
  BigUint64ArrayCtor,
  Float16ArrayCtor,
]) {
  if (ctor) fnCall.call(mapSet, viewConstructors, classOf(new ctor(0)), ctor);
}

const cloneError = (message) => new DOMExceptionCtor(message, 'DataCloneError');

function cloneLeafNative(source) {
  try {
    return coreDeserialize(coreSerialize(source));
  } catch (e) {
    throw cloneError(typeof e?.message === 'string' ? e.message : 'Value cannot be cloned');
  }
}

// PR32-P0-7: unforgeable internal clone registry (never exposed on globalThis or Symbol.for).
const internalCloneHooks = new WeakMapCtor();
core._registerStructuredCloneHook = (obj, fn) => {
  fnCall.call(weakMapSet, internalCloneHooks, obj, fn);
};

// MessagePort transfer adapter registered by js/message-channel.js at module load.
let portAdapter = null;

export function registerMessagePortTransferAdapter(adapter) {
  portAdapter = adapter;
}

// PR32-P1-1 & PR43-P1-4: use streamAccessors captured at the exact instant
// stream-module.js finishes defining constructors (before user code sees them),
// so structuredClone never wakes lazy js/streams.js or reads user-mutated
// stream prototypes.
function ensureStreamAccessors() {
  captureStreamAccessors(false);
}

function isGenuineReadableStream(v) {
  if (!isStreamInstance(v, 'ReadableStream')) return false;
  ensureStreamAccessors();
  try {
    fnCall.call(streamAccessors.rsLockedGet, v);
    return true;
  } catch {
    return false;
  }
}

function isGenuineWritableStream(v) {
  if (!isStreamInstance(v, 'WritableStream')) return false;
  ensureStreamAccessors();
  try {
    fnCall.call(streamAccessors.wsLockedGet, v);
    return true;
  } catch {
    return false;
  }
}

function isGenuineTransformStream(v) {
  if (!isStreamInstance(v, 'TransformStream')) return false;
  ensureStreamAccessors();
  try {
    fnCall.call(streamAccessors.tsReadableGet, v);
    fnCall.call(streamAccessors.tsWritableGet, v);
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
      const reader = fnCall.call(streamAccessors.rsGetReader, stream);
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
            value instanceof Uint8ArrayCtor
              ? value
              : new Uint8ArrayCtor(value.buffer, value.byteOffset, value.byteLength);
          if (c.byobRequest && c.byobRequest.view) {
            const view = c.byobRequest.view;
            const dst = new Uint8ArrayCtor(view.buffer, view.byteOffset, view.byteLength);
            const n = mathMin(dst.byteLength, bytes.byteLength);
            fnCall.call(u8Set, dst, fnCall.call(u8Subarray, bytes, 0, n));
            c.byobRequest.respond(n);
            if (n < bytes.byteLength) {
              c.enqueue(fnCall.call(u8Slice, bytes, n));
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
    fnCall.call(
      promiseCatch,
      fnCall.call(streamAccessors.rsPipeTo, stream, fnCall.call(streamAccessors.tsWritableGet, ts)),
      () => {},
    );
    return fnCall.call(streamAccessors.tsReadableGet, ts);
  }
  if (isGenuineWritableStream(stream)) {
    const ts = new TS();
    fnCall.call(
      promiseCatch,
      fnCall.call(streamAccessors.rsPipeTo, fnCall.call(streamAccessors.tsReadableGet, ts), stream),
      () => {},
    );
    return fnCall.call(streamAccessors.tsWritableGet, ts);
  }
  const readable = transferStreamObject(fnCall.call(streamAccessors.tsReadableGet, stream));
  const writable = transferStreamObject(fnCall.call(streamAccessors.tsWritableGet, stream));
  // Construct a genuinely branded TransformStream instance (passes Web IDL getter brand checks).
  const out = new TS();
  out._readable = readable;
  out._writable = writable;
  return out;
}

function validateTransferStreamItem(item, seenEndpoints) {
  ensureStreamAccessors();
  if (isGenuineTransformStream(item)) {
    const r = fnCall.call(streamAccessors.tsReadableGet, item);
    const w = fnCall.call(streamAccessors.tsWritableGet, item);
    if (
      fnCall.call(streamAccessors.rsLockedGet, r) ||
      fnCall.call(streamAccessors.wsLockedGet, w)
    ) {
      throw cloneError('Cannot transfer a locked stream');
    }
    if (fnCall.call(setHas, seenEndpoints, r) || fnCall.call(setHas, seenEndpoints, w)) {
      throw cloneError('Duplicate stream endpoint in transfer list');
    }
    fnCall.call(setAdd, seenEndpoints, r);
    fnCall.call(setAdd, seenEndpoints, w);
    return true;
  }
  if (isGenuineReadableStream(item)) {
    if (fnCall.call(streamAccessors.rsLockedGet, item)) {
      throw cloneError('Cannot transfer a locked stream');
    }
    if (fnCall.call(setHas, seenEndpoints, item)) {
      throw cloneError('Duplicate stream endpoint in transfer list');
    }
    fnCall.call(setAdd, seenEndpoints, item);
    return true;
  }
  if (isGenuineWritableStream(item)) {
    if (fnCall.call(streamAccessors.wsLockedGet, item)) {
      throw cloneError('Cannot transfer a locked stream');
    }
    if (fnCall.call(setHas, seenEndpoints, item)) {
      throw cloneError('Duplicate stream endpoint in transfer list');
    }
    fnCall.call(setAdd, seenEndpoints, item);
    return true;
  }
  return false;
}

export function structuredCloneWithTransfer(value, transferItems, portContext) {
  const transfers = new SetCtor();
  const transferPorts = [];
  const portPlaceholders = new MapCtor();

  // Phase A: Pre-capture transfer list validation (no mutation or detachment).
  const preEndpoints = new SetCtor();
  for (let i = 0; i < transferItems.length; ++i) {
    const item = transferItems[i];
    if (fnCall.call(setHas, transfers, item)) {
      throw cloneError('Duplicate value in transfer list');
    }
    if (isFakeStreamProto(item)) {
      throw cloneError('Expected distinct transferable objects in transfer list');
    }
    if (portAdapter !== null && portAdapter.isMessagePort(item)) {
      portAdapter.validateTransferablePort(item, portContext);
      fnCall.call(setAdd, transfers, item);
      fnCall.call(arrayPush, transferPorts, item);
      fnCall.call(mapSet, portPlaceholders, item, { copy: undefined });
    } else if (coreIsArrayBuffer(item)) {
      if (fnCall.call(detached, item)) {
        throw cloneError('Cannot transfer a detached ArrayBuffer');
      }
      if (
        coreIsImmutableArrayBuffer(item) ||
        (coreIsNonDetachableArrayBuffer && coreIsNonDetachableArrayBuffer(item))
      ) {
        throw cloneError('ArrayBuffer is not detachable');
      }
      fnCall.call(setAdd, transfers, item);
    } else if (validateTransferStreamItem(item, preEndpoints)) {
      fnCall.call(setAdd, transfers, item);
    } else {
      throw cloneError('Value in transfer list is not transferable');
    }
  }

  // Phase B: Graph capture without mutating or detaching anything.
  // Records carry clone identity across cycles; views and container links are
  // installed after transferred buffers, streams, and ports exist.
  const seen = new MapCtor();
  const views = [];
  const links = [];

  function capture(source) {
    if (source === null || typeof source !== 'object') {
      if (typeof source === 'symbol' || typeof source === 'function') {
        throw cloneError('Value cannot be cloned');
      }
      return { copy: source };
    }
    if (fnCall.call(mapHas, seen, source)) return fnCall.call(mapGet, seen, source);
    if (portAdapter !== null && portAdapter.isMessagePort(source)) {
      if (!fnCall.call(mapHas, portPlaceholders, source)) {
        throw cloneError('MessagePort must be listed in the transfer list');
      }
      const placeholder = fnCall.call(mapGet, portPlaceholders, source);
      fnCall.call(mapSet, seen, source, placeholder);
      return placeholder;
    }
    const record = { copy: undefined };
    fnCall.call(mapSet, seen, source, record);
    if (fnCall.call(setHas, transfers, source)) return record;
    if (isTransferableStream(source)) {
      throw cloneError('Stream must be listed in the transfer list');
    }
    const internalHook = fnCall.call(weakMapGet, internalCloneHooks, source);
    if (typeof internalHook === 'function') {
      record.copy = internalHook();
      return record;
    }
    const kind = classOf(source);
    if (kind === ordinary || kind === array) {
      const copy = kind === array ? new ArrayCtor(source.length) : {};
      record.copy = copy;
      const keys = objectKeys(source);
      for (let i = 0; i < keys.length; ++i) {
        const key = keys[i];
        if (!objectHasOwn(source, key)) continue;
        const child = capture(source[key]);
        fnCall.call(arrayPush, links, () =>
          objectDefineProperty(copy, key, {
            value: child.copy,
            writable: true,
            enumerable: true,
            configurable: true,
          }),
        );
      }
    } else if (kind === map) {
      const copy = new MapCtor();
      record.copy = copy;
      const snapshot = [];
      fnCall.call(mapForEach, source, (v, k) => {
        fnCall.call(arrayPush, snapshot, [k, v]);
      });
      for (let i = 0; i < snapshot.length; ++i) {
        const pair = snapshot[i];
        const key = capture(pair[0]);
        const entry = capture(pair[1]);
        fnCall.call(arrayPush, links, () => fnCall.call(mapSet, copy, key.copy, entry.copy));
      }
    } else if (kind === set) {
      const copy = new SetCtor();
      record.copy = copy;
      const snapshot = [];
      fnCall.call(setForEach, source, (v) => {
        fnCall.call(arrayPush, snapshot, v);
      });
      for (let i = 0; i < snapshot.length; ++i) {
        const entry = capture(snapshot[i]);
        fnCall.call(arrayPush, links, () => fnCall.call(setAdd, copy, entry.copy));
      }
    } else if (kind === exception) {
      record.copy = cloneDomException(source);
    } else if (fnCall.call(mapHas, viewConstructors, kind)) {
      const isData = kind === dataView;
      const buffer = fnCall.call(isData ? dataBuffer : typedBuffer, source);
      if (coreIsArrayBuffer(buffer) && fnCall.call(detached, buffer)) {
        throw cloneError('Cannot clone a detached view');
      }
      let offset;
      let length;
      let byteLength;
      try {
        offset = fnCall.call(isData ? dataOffset : typedOffset, source);
        length = fnCall.call(isData ? dataLength : typedLength, source);
        byteLength = isData ? length : fnCall.call(typedByteLength, source);
      } catch {
        throw cloneError('Cannot clone an out-of-bounds view');
      }
      if (coreIsArrayBuffer(buffer) && offset + byteLength > fnCall.call(abByteLength, buffer)) {
        throw cloneError('Cannot clone an out-of-bounds view');
      }
      const backing = capture(buffer);
      const ctor = fnCall.call(mapGet, viewConstructors, kind);
      fnCall.call(arrayPush, views, {
        source,
        buffer,
        isData,
        backing,
        offset,
        length,
        byteLength,
        ctor,
        record,
      });
    } else {
      record.copy = cloneLeafNative(source);
    }
    return record;
  }

  const root = capture(value);

  // Phase C: Post-capture re-validation before any side effect (getters during
  // Phase B may have detached/frozen/shrunk a buffer, locked a stream, or closed a port).
  const seenEndpoints = new SetCtor();
  for (let i = 0; i < transferItems.length; ++i) {
    const item = transferItems[i];
    if (portAdapter !== null && portAdapter.isMessagePort(item)) {
      portAdapter.validateTransferablePort(item, portContext);
    } else if (coreIsArrayBuffer(item)) {
      if (fnCall.call(detached, item)) {
        throw cloneError('Transfer buffer was detached during clone');
      }
      if (
        coreIsImmutableArrayBuffer(item) ||
        (coreIsNonDetachableArrayBuffer && coreIsNonDetachableArrayBuffer(item))
      ) {
        throw cloneError('ArrayBuffer is not detachable');
      }
    } else {
      validateTransferStreamItem(item, seenEndpoints);
    }
  }
  for (let i = 0; i < views.length; ++i) {
    const v = views[i];
    if (coreIsArrayBuffer(v.buffer)) {
      if (fnCall.call(detached, v.buffer)) {
        throw cloneError('View backing ArrayBuffer was detached during clone');
      }
      const curBufLen = fnCall.call(abByteLength, v.buffer);
      if (v.offset + v.byteLength > curBufLen) {
        throw cloneError('View backing ArrayBuffer was shrunk out of bounds during clone');
      }
      let curOffset;
      let curByteLength;
      try {
        curOffset = fnCall.call(v.isData ? dataOffset : typedOffset, v.source);
        curByteLength = fnCall.call(v.isData ? dataLength : typedByteLength, v.source);
      } catch {
        throw cloneError('View backing ArrayBuffer was shrunk out of bounds during clone');
      }
      if (curOffset !== v.offset || curByteLength < v.byteLength) {
        throw cloneError('View backing ArrayBuffer was shrunk out of bounds during clone');
      }
    }
  }

  // Phase D: Atomic commit & link.
  for (let i = 0; i < transferItems.length; ++i) {
    const item = transferItems[i];
    if (coreIsArrayBuffer(item)) {
      if (fnCall.call(mapHas, seen, item)) {
        fnCall.call(mapGet, seen, item).copy = cloneLeafNative(item);
      }
      coreDetachArrayBuffer(item);
    } else if (isTransferableStream(item)) {
      const transferred = transferStreamObject(item);
      if (fnCall.call(mapHas, seen, item)) {
        fnCall.call(mapGet, seen, item).copy = transferred;
      }
    }
  }

  const ports =
    transferPorts.length > 0
      ? portAdapter.mintTransferredPorts(transferPorts, portPlaceholders)
      : [];

  for (let i = 0; i < views.length; ++i) {
    const v = views[i];
    v.record.copy = new v.ctor(v.backing.copy, v.offset, v.length);
  }
  for (let i = 0; i < links.length; ++i) links[i]();

  return { data: root.copy, ports };
}

export function structuredClone(value, options = {}) {
  if (arguments.length === 0) throw new TypeErrorCtor('structuredClone requires a value');
  if (options != null && typeof options !== 'object' && typeof options !== 'function') {
    throw new TypeErrorCtor('structuredClone options must be a dictionary');
  }
  const items = [];
  const list = options?.transfer;
  if (list !== undefined) {
    if (list === null || (typeof list !== 'object' && typeof list !== 'function')) {
      throw new TypeErrorCtor('transfer must be a sequence of objects');
    }
    for (const item of list) {
      if (item === null || (typeof item !== 'object' && typeof item !== 'function')) {
        throw new TypeErrorCtor('transfer entries must be objects');
      }
      fnCall.call(arrayPush, items, item);
    }
  }
  return structuredCloneWithTransfer(value, items, null).data;
}

objectDefineProperty(globalThis, 'structuredClone', {
  configurable: true,
  enumerable: true,
  writable: true,
  value: structuredClone,
});
