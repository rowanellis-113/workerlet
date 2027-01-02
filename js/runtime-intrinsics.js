// Startup-captured realm intrinsics shared across bootstrap and lazy-loaded
// modules (EventSource, WebAssembly) so user mutations or deletions of
// globalThis cannot corrupt or poison built-in runtime APIs (PROTO-ISO-01).
//
// Two-phase capture:
//   Phase 1 (immediate at module evaluation, imported first in bootstrap.js):
//     Captures ECMAScript and QuickJS-native primordials available before any
//     Web Platform polyfill runs.
//   Phase 2 (captureRuntimeIntrinsics(), called after Web Platform polyfills
//     and before defineLazyGlobal):
//     Captures polyfill-installed Web Platform constructors and methods.
//
// R-07 invariant: never read lazy global getters (ReadableStream..TransformStream,
// URLPattern, EventSource, or WebAssembly).

const ObjectCtor = Object;
const FunctionCtor = Function;
const ArrayCtor = Array;
const StringCtor = String;
const NumberCtor = Number;
const BooleanCtor = Boolean;
const SymbolCtor = Symbol;
const RegExpCtor = RegExp;
const DateCtor = Date;
const ErrorCtor = Error;
const EvalErrorCtor = EvalError;
const TypeErrorCtor = TypeError;
const RangeErrorCtor = RangeError;
const ReferenceErrorCtor = ReferenceError;
const SyntaxErrorCtor = SyntaxError;
const URIErrorCtor = URIError;
const AggregateErrorCtor = AggregateError;
const MapCtor = Map;
const SetCtor = Set;
const WeakMapCtor = WeakMap;
const WeakSetCtor = WeakSet;
const PromiseCtor = Promise;
const ReflectObj = Reflect;
const ArrayBufferCtor = ArrayBuffer;
const DataViewCtor = DataView;
const Uint8ArrayCtor = Uint8Array;
const DOMExceptionCtor = globalThis.DOMException;

const getOwnPropertyDescriptor = ObjectCtor.getOwnPropertyDescriptor;
const getPrototypeOf = ObjectCtor.getPrototypeOf;
const TypedArrayPrototype = getPrototypeOf(Uint8ArrayCtor.prototype);
const symIterator = SymbolCtor.iterator;
const symToStringTag = SymbolCtor.toStringTag;

export const runtimeIntrinsics = {
  __proto__: null,

  // Phase 1: ECMAScript & engine-native constructors
  Object: ObjectCtor,
  Function: FunctionCtor,
  Array: ArrayCtor,
  String: StringCtor,
  Number: NumberCtor,
  Boolean: BooleanCtor,
  Symbol: SymbolCtor,
  RegExp: RegExpCtor,
  Date: DateCtor,
  Error: ErrorCtor,
  EvalError: EvalErrorCtor,
  TypeError: TypeErrorCtor,
  RangeError: RangeErrorCtor,
  ReferenceError: ReferenceErrorCtor,
  SyntaxError: SyntaxErrorCtor,
  URIError: URIErrorCtor,
  AggregateError: AggregateErrorCtor,
  Map: MapCtor,
  Set: SetCtor,
  WeakMap: WeakMapCtor,
  WeakSet: WeakSetCtor,
  Promise: PromiseCtor,
  Reflect: ReflectObj,
  ArrayBuffer: ArrayBufferCtor,
  SharedArrayBuffer: globalThis.SharedArrayBuffer,
  DataView: DataViewCtor,
  Int8Array,
  Uint8Array: Uint8ArrayCtor,
  Uint8ClampedArray,
  Int16Array,
  Uint16Array,
  Int32Array,
  Uint32Array,
  Float32Array,
  Float64Array,
  BigInt64Array,
  BigUint64Array,
  Float16Array: globalThis.Float16Array,
  DOMException: DOMExceptionCtor,

  // Function / Object / Reflect
  fnCall: FunctionCtor.prototype.call,
  fnApply: FunctionCtor.prototype.apply,
  fnBind: FunctionCtor.prototype.bind,
  objectCreate: ObjectCtor.create,
  objectAssign: ObjectCtor.assign,
  objectFreeze: ObjectCtor.freeze,
  objectKeys: ObjectCtor.keys,
  objectIs: ObjectCtor.is,
  objectHasOwn: ObjectCtor.hasOwn,
  objectDefineProperty: ObjectCtor.defineProperty,
  objectDefineProperties: ObjectCtor.defineProperties,
  objectGetOwnPropertyDescriptor: getOwnPropertyDescriptor,
  objectGetOwnPropertyDescriptors: ObjectCtor.getOwnPropertyDescriptors,
  objectGetOwnPropertyNames: ObjectCtor.getOwnPropertyNames,
  objectGetPrototypeOf: getPrototypeOf,
  objectSetPrototypeOf: ObjectCtor.setPrototypeOf,
  objectIsPrototypeOf: ObjectCtor.prototype.isPrototypeOf,
  objectHasOwnProperty: ObjectCtor.prototype.hasOwnProperty,
  reflectApply: ReflectObj.apply,
  reflectConstruct: ReflectObj.construct,
  reflectOwnKeys: ReflectObj.ownKeys,
  reflectGetOwnPropertyDescriptor: ReflectObj.getOwnPropertyDescriptor,

  // Collections
  mapGet: MapCtor.prototype.get,
  mapSet: MapCtor.prototype.set,
  mapHas: MapCtor.prototype.has,
  mapDelete: MapCtor.prototype.delete,
  mapKeys: MapCtor.prototype.keys,
  mapValues: MapCtor.prototype.values,
  mapEntries: MapCtor.prototype.entries,
  mapForEach: MapCtor.prototype.forEach,
  mapSizeGet: getOwnPropertyDescriptor(MapCtor.prototype, 'size').get,
  setAdd: SetCtor.prototype.add,
  setHas: SetCtor.prototype.has,
  setDelete: SetCtor.prototype.delete,
  setValues: SetCtor.prototype.values,
  setForEach: SetCtor.prototype.forEach,
  setSizeGet: getOwnPropertyDescriptor(SetCtor.prototype, 'size').get,
  weakMapGet: WeakMapCtor.prototype.get,
  weakMapSet: WeakMapCtor.prototype.set,
  weakMapHas: WeakMapCtor.prototype.has,
  weakMapDelete: WeakMapCtor.prototype.delete,
  weakSetAdd: WeakSetCtor.prototype.add,
  weakSetHas: WeakSetCtor.prototype.has,
  weakSetDelete: WeakSetCtor.prototype.delete,

  // Primitives / Built-ins
  arrayIsArray: ArrayCtor.isArray,
  arrayFrom: ArrayCtor.from,
  arrayPush: ArrayCtor.prototype.push,
  arrayShift: ArrayCtor.prototype.shift,
  arraySlice: ArrayCtor.prototype.slice,
  arraySplice: ArrayCtor.prototype.splice,
  arraySort: ArrayCtor.prototype.sort,
  arrayIteratorPrototype: getPrototypeOf(getPrototypeOf([][symIterator]())),
  stringTrim: StringCtor.prototype.trim,
  stringToLowerCase: StringCtor.prototype.toLowerCase,
  stringRepeat: StringCtor.prototype.repeat,
  stringToWellFormed:
    typeof StringCtor.prototype.toWellFormed === 'function'
      ? StringCtor.prototype.toWellFormed
      : null,
  numberIsFinite: NumberCtor.isFinite,
  numberIsNaN: NumberCtor.isNaN,
  numberParseInt: NumberCtor.parseInt,
  numberParseFloat: NumberCtor.parseFloat,
  mathTrunc: Math.trunc,
  mathMin: Math.min,
  mathMax: Math.max,
  dateValueOf: DateCtor.prototype.valueOf,
  dateToISOString: DateCtor.prototype.toISOString,
  regExpToString: RegExpCtor.prototype.toString,
  symbolToString: SymbolCtor.prototype.toString,
  symIterator,
  symToStringTag,

  // Promise
  promiseResolve: PromiseCtor.resolve.bind(PromiseCtor),
  promiseResolveRaw: PromiseCtor.resolve,
  promiseReject: PromiseCtor.reject.bind(PromiseCtor),
  promiseThen: PromiseCtor.prototype.then,
  promiseCatch: PromiseCtor.prototype.catch,

  // Binary views
  arrayBufferIsView: ArrayBufferCtor.isView,
  arrayBufferSlice: ArrayBufferCtor.prototype.slice,
  arrayBufferByteLengthGet: getOwnPropertyDescriptor(ArrayBufferCtor.prototype, 'byteLength').get,
  arrayBufferDetachedGet: getOwnPropertyDescriptor(ArrayBufferCtor.prototype, 'detached').get,
  TypedArrayPrototype,
  typedArrayToStringTagGet: getOwnPropertyDescriptor(TypedArrayPrototype, symToStringTag).get,
  typedArrayBufferGet: getOwnPropertyDescriptor(TypedArrayPrototype, 'buffer').get,
  typedArrayByteOffsetGet: getOwnPropertyDescriptor(TypedArrayPrototype, 'byteOffset').get,
  typedArrayByteLengthGet: getOwnPropertyDescriptor(TypedArrayPrototype, 'byteLength').get,
  typedArrayLengthGet: getOwnPropertyDescriptor(TypedArrayPrototype, 'length').get,
  typedArrayAt: TypedArrayPrototype.at,
  uint8ArraySet: Uint8ArrayCtor.prototype.set,
  uint8ArraySlice: TypedArrayPrototype.slice,
  uint8ArraySubarray: TypedArrayPrototype.subarray,
  dataViewBufferGet: getOwnPropertyDescriptor(DataViewCtor.prototype, 'buffer').get,
  dataViewByteOffsetGet: getOwnPropertyDescriptor(DataViewCtor.prototype, 'byteOffset').get,
  dataViewByteLengthGet: getOwnPropertyDescriptor(DataViewCtor.prototype, 'byteLength').get,

  // Engine-installed globals
  domExceptionNameGet: DOMExceptionCtor
    ? getOwnPropertyDescriptor(DOMExceptionCtor.prototype, 'name')?.get
    : undefined,
  domExceptionMessageGet: DOMExceptionCtor
    ? getOwnPropertyDescriptor(DOMExceptionCtor.prototype, 'message')?.get
    : undefined,
  nativePerformance: globalThis.performance,
};

export function captureRuntimeIntrinsics() {
  const AbortSignalCtor = globalThis.AbortSignal;
  const EventTargetCtor = globalThis.EventTarget;
  const ResponseCtor = globalThis.Response;
  const HeadersCtor = globalThis.Headers;
  const TextEncoderCtor = globalThis.TextEncoder;
  const TextDecoderCtor = globalThis.TextDecoder;

  runtimeIntrinsics.AbortController = globalThis.AbortController;
  runtimeIntrinsics.AbortSignal = AbortSignalCtor;
  runtimeIntrinsics.abortSignalAbortedGet = AbortSignalCtor
    ? getOwnPropertyDescriptor(AbortSignalCtor.prototype, 'aborted')?.get
    : undefined;
  runtimeIntrinsics.abortSignalReasonGet = AbortSignalCtor
    ? getOwnPropertyDescriptor(AbortSignalCtor.prototype, 'reason')?.get
    : undefined;

  runtimeIntrinsics.Event = globalThis.Event;
  runtimeIntrinsics.EventTarget = EventTargetCtor;
  runtimeIntrinsics.eventTargetAddListener = EventTargetCtor?.prototype?.addEventListener;
  runtimeIntrinsics.eventTargetRemoveListener = EventTargetCtor?.prototype?.removeEventListener;

  runtimeIntrinsics.TextDecoder = TextDecoderCtor;
  runtimeIntrinsics.textDecoderDecode = TextDecoderCtor?.prototype?.decode;
  runtimeIntrinsics.TextEncoder = TextEncoderCtor;
  runtimeIntrinsics.textEncoderEncode = TextEncoderCtor?.prototype?.encode;

  runtimeIntrinsics.URL = globalThis.URL;
  runtimeIntrinsics.URLSearchParams = globalThis.URLSearchParams;

  runtimeIntrinsics.Response = ResponseCtor;
  runtimeIntrinsics.responsePrototype = ResponseCtor?.prototype;
  runtimeIntrinsics.responseOkGet = ResponseCtor
    ? getOwnPropertyDescriptor(ResponseCtor.prototype, 'ok')?.get
    : undefined;
  runtimeIntrinsics.responseStatusGet = ResponseCtor
    ? getOwnPropertyDescriptor(ResponseCtor.prototype, 'status')?.get
    : undefined;
  runtimeIntrinsics.responseHeadersGet = ResponseCtor
    ? getOwnPropertyDescriptor(ResponseCtor.prototype, 'headers')?.get
    : undefined;
  runtimeIntrinsics.responseArrayBuffer = ResponseCtor?.prototype?.arrayBuffer;
  runtimeIntrinsics.Headers = HeadersCtor;
  runtimeIntrinsics.headersGet = HeadersCtor?.prototype?.get;

  runtimeIntrinsics.structuredClone = globalThis.structuredClone;
  runtimeIntrinsics.setTimeout = globalThis.setTimeout;
  runtimeIntrinsics.clearTimeout = globalThis.clearTimeout;
  runtimeIntrinsics.queueMicrotask = globalThis.queueMicrotask;
}
