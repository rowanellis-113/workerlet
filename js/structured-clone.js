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
  streamGlobals,
} from './stream-globals.js';

const {
  Object: ObjectCtor,
  Array: ArrayCtor,
  ArrayBuffer: ArrayBufferCtor,
  DataView: DataViewCtor,
  DOMException: DOMExceptionCtor,
  Error: ErrorCtor,
  EvalError: EvalErrorCtor,
  RangeError: RangeErrorCtor,
  ReferenceError: ReferenceErrorCtor,
  SyntaxError: SyntaxErrorCtor,
  TypeError: TypeErrorCtor,
  URIError: URIErrorCtor,
  AggregateError: AggregateErrorCtor,
  String: StringCtor,
  Map: MapCtor,
  Set: SetCtor,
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
  objectGetOwnPropertyDescriptor,
  objectGetPrototypeOf,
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
  symIterator,
  arrayBufferIsView,
  arrayBufferByteLengthGet: abByteLength,
  arrayBufferDetachedGet: detached,
  typedArrayBufferGet: typedBuffer,
  typedArrayByteOffsetGet: typedOffset,
  typedArrayByteLengthGet: typedByteLength,
  typedArrayLengthGet: typedLength,
  typedArrayAt,
  dataViewBufferGet: dataBuffer,
  dataViewByteOffsetGet: dataOffset,
  dataViewByteLengthGet: dataLength,
  uint8ArraySet: u8Set,
  uint8ArraySubarray: u8Subarray,
  uint8ArraySlice: u8Slice,
} = runtimeIntrinsics;

const objectPrototype = ObjectCtor.prototype;

const coreSerialize = core.serialize;
const coreDeserialize = core.deserialize;
const coreIsArrayBuffer = core.isArrayBuffer;
const coreIsImmutableArrayBuffer = core.isImmutableArrayBuffer;
const coreIsNonDetachableArrayBuffer = core.isNonDetachableArrayBuffer;
const coreIsLengthTrackingView = core.isLengthTrackingArrayBufferView;
const coreDetachArrayBuffer = core.detachArrayBuffer;
const classOf = core.objectClass;

const ordinary = classOf({});
const array = classOf([]);
const map = classOf(new MapCtor());
const set = classOf(new SetCtor());
const exception = classOf(new DOMExceptionCtor());
const errorClass = classOf(new ErrorCtor());
const dataView = classOf(new DataViewCtor(new ArrayBufferCtor(0)));

const errorConstructors = new MapCtor([
  ['Error', ErrorCtor],
  ['EvalError', EvalErrorCtor],
  ['RangeError', RangeErrorCtor],
  ['ReferenceError', ReferenceErrorCtor],
  ['SyntaxError', SyntaxErrorCtor],
  ['TypeError', TypeErrorCtor],
  ['URIError', URIErrorCtor],
  ['AggregateError', AggregateErrorCtor],
]);

// Primordial set of non-cloneable Web IDL platform prototypes registered at
// startup and on lazy global materialization. Plain user ES6 class instances
// are NOT in this set and continue to clone as plain objects per HTML spec.
const nonCloneablePlatformPrototypes = new SetCtor();
const streamPlatformNames = [
  'ReadableStream',
  'ReadableStreamDefaultController',
  'ReadableByteStreamController',
  'ReadableStreamBYOBRequest',
  'ReadableStreamDefaultReader',
  'ReadableStreamBYOBReader',
  'WritableStream',
  'WritableStreamDefaultController',
  'WritableStreamDefaultWriter',
  'ByteLengthQueuingStrategy',
  'CountQueuingStrategy',
  'TransformStream',
  'TransformStreamDefaultController',
];
let streamProtosRegistered = false;

export function registerNonCloneablePlatformPrototype(proto) {
  if (proto !== null && proto !== undefined && typeof proto === 'object') {
    fnCall.call(setAdd, nonCloneablePlatformPrototypes, proto);
  }
}

function isNonCloneablePlatformObject(source) {
  let proto = objectGetPrototypeOf(source);
  if (proto === objectPrototype || proto === null) {
    return false;
  }
  if (!streamProtosRegistered && streamGlobals.ReadableStream !== undefined) {
    streamProtosRegistered = true;
    for (let i = 0; i < streamPlatformNames.length; ++i) {
      registerNonCloneablePlatformPrototype(streamGlobals[streamPlatformNames[i]]?.prototype);
    }
  }
  while (proto !== null && proto !== objectPrototype) {
    if (fnCall.call(setHas, nonCloneablePlatformPrototypes, proto)) {
      return true;
    }
    proto = objectGetPrototypeOf(proto);
  }
  return false;
}

// Primordial Blob / File cloner registered by js/bootstrap.js before user code runs.
let blobCtor = null;
let fileCtor = null;
let blobGetParts = null;
let blobSizeGet = null;
let blobTypeGet = null;
let fileNameGet = null;
let fileLastModifiedGet = null;

export function registerBlobCloner({ Blob, File, NativeFile, getBlobParts }) {
  blobCtor = Blob ?? null;
  fileCtor = File ?? null;
  blobGetParts = typeof getBlobParts === 'function' ? getBlobParts : null;
  blobSizeGet = Blob ? (objectGetOwnPropertyDescriptor(Blob.prototype, 'size')?.get ?? null) : null;
  blobTypeGet = Blob ? (objectGetOwnPropertyDescriptor(Blob.prototype, 'type')?.get ?? null) : null;
  const fileProto = NativeFile ? NativeFile.prototype : File ? File.prototype : null;
  fileNameGet = fileProto ? (objectGetOwnPropertyDescriptor(fileProto, 'name')?.get ?? null) : null;
  fileLastModifiedGet = fileProto
    ? (objectGetOwnPropertyDescriptor(fileProto, 'lastModified')?.get ?? null)
    : null;
}

function singleItemIterable(item) {
  return {
    __proto__: null,
    [symIterator]() {
      let done = false;
      return {
        __proto__: null,
        next() {
          if (done) {
            return { __proto__: null, value: undefined, done: true };
          }
          done = true;
          return { __proto__: null, value: item, done: false };
        },
      };
    },
  };
}

function copyBlobParts(parts, out, offset) {
  for (let i = 0; i < parts.length; ++i) {
    const part = parts[i];
    if (arrayBufferIsView(part)) {
      fnCall.call(u8Set, out, part, offset);
      offset += fnCall.call(typedByteLength, part);
    } else {
      offset = copyBlobParts(blobGetParts(part), out, offset);
    }
  }
  return offset;
}

function tryCloneBlobOrFile(source) {
  if (blobCtor === null || blobGetParts === null) {
    return undefined;
  }
  let parts;
  try {
    parts = blobGetParts(source);
  } catch {
    return undefined;
  }
  const size = blobSizeGet !== null ? fnCall.call(blobSizeGet, source) : 0;
  const type = blobTypeGet !== null ? fnCall.call(blobTypeGet, source) : '';
  const bytes = new Uint8ArrayCtor(size);
  if (size > 0) {
    copyBlobParts(parts, bytes, 0);
  }
  if (fileCtor !== null && fileNameGet !== null) {
    let isFile = false;
    let name = '';
    let lastModified = 0;
    try {
      name = fnCall.call(fileNameGet, source);
      lastModified = fileLastModifiedGet !== null ? fnCall.call(fileLastModifiedGet, source) : 0;
      isFile = true;
    } catch {
      isFile = false;
    }
    if (isFile) {
      return new fileCtor(singleItemIterable(bytes), name, {
        __proto__: null,
        type,
        lastModified,
      });
    }
  }
  return new blobCtor(singleItemIterable(bytes), { __proto__: null, type });
}

// Primordial CryptoKey cloner registered by js/bootstrap.js before user code runs.
let cryptoKeyCtor = null;
let cryptoKeyGetData = null;
let cryptoKeyTypeGet = null;
let cryptoKeyExtractableGet = null;
let cryptoKeyAlgorithmGet = null;
let cryptoKeyUsagesGet = null;

export function registerCryptoKeyCloner({ CryptoKey, getKeyData }) {
  cryptoKeyCtor = CryptoKey ?? null;
  cryptoKeyGetData = typeof getKeyData === 'function' ? getKeyData : null;
  if (CryptoKey) {
    const proto = CryptoKey.prototype;
    cryptoKeyTypeGet = objectGetOwnPropertyDescriptor(proto, 'type')?.get ?? null;
    cryptoKeyExtractableGet = objectGetOwnPropertyDescriptor(proto, 'extractable')?.get ?? null;
    cryptoKeyAlgorithmGet = objectGetOwnPropertyDescriptor(proto, 'algorithm')?.get ?? null;
    cryptoKeyUsagesGet = objectGetOwnPropertyDescriptor(proto, 'usages')?.get ?? null;
  }
}

function cloneCryptoAlgorithm(val) {
  if (val === null || typeof val !== 'object') {
    return val;
  }
  if (val instanceof Uint8ArrayCtor) {
    return fnCall.call(u8Slice, val, 0);
  }
  const out = {};
  const keys = objectKeys(val);
  for (let i = 0; i < keys.length; ++i) {
    const k = keys[i];
    objectDefineProperty(out, k, {
      value: cloneCryptoAlgorithm(val[k]),
      writable: true,
      enumerable: true,
      configurable: true,
    });
  }
  return out;
}

function tryCloneCryptoKey(source) {
  if (cryptoKeyCtor === null || cryptoKeyGetData === null || cryptoKeyTypeGet === null) {
    return undefined;
  }
  let type;
  try {
    type = fnCall.call(cryptoKeyTypeGet, source);
  } catch {
    return undefined;
  }
  const keyData = cryptoKeyGetData(source);
  if (keyData === undefined) {
    return undefined;
  }
  const keyDataCopy =
    keyData instanceof Uint8ArrayCtor ? fnCall.call(u8Slice, keyData, 0) : keyData;
  const extractable = fnCall.call(cryptoKeyExtractableGet, source);
  const algorithm = cloneCryptoAlgorithm(fnCall.call(cryptoKeyAlgorithmGet, source));
  const rawUsages = fnCall.call(cryptoKeyUsagesGet, source);
  const usages = [];
  for (let i = 0; i < rawUsages.length; ++i) {
    fnCall.call(arrayPush, usages, rawUsages[i]);
  }
  return new cryptoKeyCtor(type, extractable, algorithm, usages, keyDataCopy);
}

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
    if (kind === ordinary) {
      const clonedBlob = tryCloneBlobOrFile(source);
      if (clonedBlob !== undefined) {
        record.copy = clonedBlob;
        return record;
      }
      const clonedKey = tryCloneCryptoKey(source);
      if (clonedKey !== undefined) {
        record.copy = clonedKey;
        return record;
      }
      if (isNonCloneablePlatformObject(source)) {
        throw cloneError('Value cannot be cloned');
      }
      const copy = {};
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
    } else if (kind === array) {
      const copy = new ArrayCtor(source.length);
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
    } else if (kind === errorClass) {
      const rawName = source.name;
      const ErrorSubCtor =
        typeof rawName === 'string' && fnCall.call(mapHas, errorConstructors, rawName)
          ? fnCall.call(mapGet, errorConstructors, rawName)
          : ErrorCtor;
      const hasMessage = objectHasOwn(source, 'message');
      const message = hasMessage ? StringCtor(source.message) : undefined;
      const stack = source.stack;
      const copy =
        ErrorSubCtor === AggregateErrorCtor
          ? hasMessage
            ? new AggregateErrorCtor([], message)
            : new AggregateErrorCtor([])
          : hasMessage
            ? new ErrorSubCtor(message)
            : new ErrorSubCtor();
      if (typeof stack === 'string') {
        objectDefineProperty(copy, 'stack', {
          value: stack,
          writable: true,
          enumerable: false,
          configurable: true,
        });
      }
      record.copy = copy;
      if (objectHasOwn(source, 'cause')) {
        const causeRecord = capture(source.cause);
        fnCall.call(arrayPush, links, () =>
          objectDefineProperty(copy, 'cause', {
            value: causeRecord.copy,
            writable: true,
            enumerable: false,
            configurable: true,
          }),
        );
      }
      if (ErrorSubCtor === AggregateErrorCtor && objectHasOwn(source, 'errors')) {
        const errorsRecord = capture(source.errors);
        fnCall.call(arrayPush, links, () =>
          objectDefineProperty(copy, 'errors', {
            value: errorsRecord.copy,
            writable: true,
            enumerable: false,
            configurable: true,
          }),
        );
      }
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
        if (!isData && typedArrayAt) {
          fnCall.call(typedArrayAt, source, 0);
        }
        offset = fnCall.call(isData ? dataOffset : typedOffset, source);
        length = fnCall.call(isData ? dataLength : typedLength, source);
        byteLength = isData ? length : fnCall.call(typedByteLength, source);
      } catch {
        throw cloneError('Cannot clone an out-of-bounds view');
      }
      if (coreIsArrayBuffer(buffer) && offset + byteLength > fnCall.call(abByteLength, buffer)) {
        throw cloneError('Cannot clone an out-of-bounds view');
      }
      const isLengthTracking =
        typeof coreIsLengthTrackingView === 'function'
          ? Boolean(coreIsLengthTrackingView(source))
          : false;
      const backing = capture(buffer);
      const ctor = fnCall.call(mapGet, viewConstructors, kind);
      fnCall.call(arrayPush, views, {
        source,
        buffer,
        isData,
        isLengthTracking,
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
        if (!v.isData && typedArrayAt) {
          fnCall.call(typedArrayAt, v.source, 0);
        }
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
    v.record.copy = v.isLengthTracking
      ? v.offset === 0
        ? new v.ctor(v.backing.copy)
        : new v.ctor(v.backing.copy, v.offset)
      : new v.ctor(v.backing.copy, v.offset, v.length);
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
