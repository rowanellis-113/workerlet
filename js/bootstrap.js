// Import order follows the dependencies between Web Platform APIs.
import { runtimeIntrinsics, captureRuntimeIntrinsics } from './runtime-intrinsics.js';
import 'txiki-polyfills/self.js';
import 'txiki-polyfills/timers.js';
import 'txiki-polyfills/event-target-polyfill.js';
import { QuotaExceededError } from './dom-exception.js';
import { ErrorEvent } from './events.js';
import { dispatchTrustedEvent } from 'txiki-polyfills/event-target.js';
import {
  registerBlobCloner,
  registerCryptoKeyCloner,
  registerNonCloneablePlatformPrototype,
} from './structured-clone.js';
import './message-channel.js';
import {
  clearUserTimingScope,
  getTimingScopeState,
  readEntryFields,
  setTimingObserverDisconnector,
} from './performance.js';
import { consoleObject } from './console.js';
import 'txiki-polyfills/text-encoding.js';
import './text-decoder.js';
import 'txiki-polyfills/url.js';
import './url-search-params.js';
import './url.js';
import { getBlobParts } from 'txiki-polyfills/blob.js';
import 'txiki-polyfills/file.js';
import './file.js';
import 'txiki-polyfills/form-data.js';
import 'txiki-polyfills/abort-controller.js';
import './scheduler.js';
import 'txiki-polyfills/fetch/polyfill.js';
import {
  configureFetchLimits,
  loadStreamGlobal,
  setStreamInstallHook,
  configureRequestSignalResolver,
  createIncomingRequest,
  bridgeResponseHeaders,
  bridgeResponseHeadersFlat,
  bridgeResponseHadContentLength,
  consumeFastResponseBody,
  getFastStreamResponseBody,
  isNullFastResponseBody,
  getBindingHttpTrackingStats,
  applyHttpBodyConsumePlanForBinding,
  createHeadersFromIncomingPairs,
  enableBindingHttpTracking,
  finalizeProxyResponse,
  getPrivateBodyStreamForBinding,
  isGenuineRequest,
  isGenuineResponse,
  markResponseHeadersImmutable,
  prepareHttpBodyConsumePlanForBinding,
  snapshotRequestForBinding,
  snapshotResponseForBinding,
} from './fetch.js';
import {
  captureLazyLoadIntrinsics,
  captureStreamAccessors,
  getStreamGlobal,
  isStreamInstance,
  setStreamGlobalLoader,
  streamGlobals,
  withCleanLazyLoadIntrinsics,
} from './stream-globals.js';
import 'txiki-polyfills/crypto/crypto.js';
import { CryptoKey, getKeyData } from 'txiki-polyfills/crypto/crypto-key.js';
import { SubtleCrypto } from 'txiki-polyfills/crypto/subtle.js';
import 'txiki-polyfills/compression-streams.js';

import core from 'tjs:internal/core';
import { transferWebSocket, isFetchChannelStream, fetchChannelStreamState } from './websocket.js';
import { profileGlobalNames } from './profile-manifest.js';

configureFetchLimits(core.workerletFetchRequestBodyLimit(), core.workerletFetchResponseBodyLimit());
captureRuntimeIntrinsics();
captureLazyLoadIntrinsics();

const IntrinsicProxy = Proxy;
const lazyObjectDefineProperty = runtimeIntrinsics.objectDefineProperty;
const lazyReflectGetOwnPropertyDescriptor = runtimeIntrinsics.reflectGetOwnPropertyDescriptor;
const lazyReflectDeleteProperty = Reflect.deleteProperty;
const lazyReflectApply = runtimeIntrinsics.reflectApply;
const lazyReflectConstruct = runtimeIntrinsics.reflectConstruct;
const intrinsicURL = runtimeIntrinsics.URL;

function cloneNullProtoDescriptor(desc) {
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

function withCleanUrl(fn) {
  const desc = lazyReflectGetOwnPropertyDescriptor(globalThis, 'URL');
  if (desc !== undefined && 'value' in desc && desc.value === intrinsicURL) {
    return fn();
  }
  let restoreMode = 0;
  if (desc === undefined || desc.configurable) {
    lazyObjectDefineProperty(globalThis, 'URL', {
      __proto__: null,
      value: intrinsicURL,
      writable: true,
      enumerable: false,
      configurable: true,
    });
    restoreMode = 1;
  } else if ('value' in desc && desc.writable) {
    globalThis.URL = intrinsicURL;
    restoreMode = 2;
  }
  try {
    return fn();
  } finally {
    if (restoreMode === 1) {
      if (desc === undefined) {
        lazyReflectDeleteProperty(globalThis, 'URL');
      } else {
        lazyObjectDefineProperty(globalThis, 'URL', cloneNullProtoDescriptor(desc));
      }
    } else if (restoreMode === 2) {
      globalThis.URL = desc.value;
    }
  }
}

const loadStreamGlobalSafe = (name) => {
  if (streamGlobals[name] !== undefined) {
    return streamGlobals[name];
  }
  const wasLoaded = streamGlobals.ReadableStream !== undefined;
  return withCleanLazyLoadIntrinsics(() => {
    const ctor = loadStreamGlobal(name);
    if (!wasLoaded) {
      captureStreamAccessors(true);
      for (const streamName of [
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
      ]) {
        registerNonCloneablePlatformPrototype(streamGlobals[streamName]?.prototype);
      }
    }
    return ctor;
  });
};
setStreamGlobalLoader(loadStreamGlobalSafe);

// esbuild keeps these synchronous module initializers inside the bootstrap
// QBC image. Looking up a value or descriptor initializes it in this realm.
const defineLazyGlobal = core.workerletDefineLazyGlobal;
delete core.workerletDefineLazyGlobal;
delete core.workerletInstallStreamBridge;
let eventSourceModule;
defineLazyGlobal(
  'EventSource',
  () => {
    eventSourceModule = require('./eventsource.js');
    registerNonCloneablePlatformPrototype(eventSourceModule.EventSource?.prototype);
    return eventSourceModule.EventSource;
  },
  false,
);
let intrinsicURLPattern;
const getIntrinsicURLPattern = () => {
  if (intrinsicURLPattern === undefined) {
    const RawURLPattern = withCleanLazyLoadIntrinsics(
      () => require('urlpattern-polyfill').URLPattern,
    );
    const rawProto = RawURLPattern.prototype;
    const rawExec = rawProto.exec;
    const rawTest = rawProto.test;
    const execDesc = cloneNullProtoDescriptor(
      lazyReflectGetOwnPropertyDescriptor(rawProto, 'exec'),
    );
    const testDesc = cloneNullProtoDescriptor(
      lazyReflectGetOwnPropertyDescriptor(rawProto, 'test'),
    );
    const ctorDesc = cloneNullProtoDescriptor(
      lazyReflectGetOwnPropertyDescriptor(rawProto, 'constructor'),
    );
    lazyObjectDefineProperty(rawProto, 'exec', {
      __proto__: null,
      writable: execDesc ? execDesc.writable : true,
      enumerable: execDesc ? execDesc.enumerable : false,
      configurable: execDesc ? execDesc.configurable : true,
      value: {
        exec() {
          const args = arguments;
          return withCleanUrl(() => lazyReflectApply(rawExec, this, args));
        },
      }.exec,
    });
    lazyObjectDefineProperty(rawProto, 'test', {
      __proto__: null,
      writable: testDesc ? testDesc.writable : true,
      enumerable: testDesc ? testDesc.enumerable : false,
      configurable: testDesc ? testDesc.configurable : true,
      value: {
        test() {
          const args = arguments;
          return withCleanUrl(() => lazyReflectApply(rawTest, this, args));
        },
      }.test,
    });
    const WrappedURLPattern = new IntrinsicProxy(RawURLPattern, {
      construct(target, args, newTarget) {
        const nt = newTarget === WrappedURLPattern ? target : newTarget;
        return withCleanUrl(() => lazyReflectConstruct(target, args, nt));
      },
    });
    lazyObjectDefineProperty(rawProto, 'constructor', {
      __proto__: null,
      writable: ctorDesc ? ctorDesc.writable : true,
      enumerable: ctorDesc ? ctorDesc.enumerable : false,
      configurable: ctorDesc ? ctorDesc.configurable : true,
      value: WrappedURLPattern,
    });
    intrinsicURLPattern = WrappedURLPattern;
    registerNonCloneablePlatformPrototype(rawProto);
  }
  return intrinsicURLPattern;
};
defineLazyGlobal('URLPattern', getIntrinsicURLPattern, true);
defineLazyGlobal('WebAssembly', () => require('./wasm.js').WebAssembly, true);
for (const name of [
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
]) {
  defineLazyGlobal(name, loadStreamGlobalSafe, false);
}
const fixedResponseBodyLimit = Number(core.workerletFixedResponseBodyLimit());

const nativeCrypto = globalThis.crypto;
const typedArrayToStringTag = runtimeIntrinsics.typedArrayToStringTagGet;
const typedArrayBuffer = runtimeIntrinsics.typedArrayBufferGet;
const dataViewBuffer = runtimeIntrinsics.dataViewBufferGet;
const typedArrayByteOffset = runtimeIntrinsics.typedArrayByteOffsetGet;
const typedArrayByteLength = runtimeIntrinsics.typedArrayByteLengthGet;
const arrayBufferIsView = runtimeIntrinsics.arrayBufferIsView;
const integerTypedArrayTags = new runtimeIntrinsics.Set([
  'Int8Array',
  'Uint8Array',
  'Uint8ClampedArray',
  'Int16Array',
  'Uint16Array',
  'Int32Array',
  'Uint32Array',
  'BigInt64Array',
  'BigUint64Array',
]);
let cryptoObject;
class Crypto {
  constructor() {
    throw new TypeError('Illegal constructor');
  }

  get subtle() {
    if (this !== cryptoObject) {
      throw new TypeError('Illegal invocation');
    }
    return nativeCrypto.subtle;
  }

  getRandomValues(value) {
    if (this !== cryptoObject) {
      throw new TypeError('Illegal invocation');
    }
    if (!arrayBufferIsView(value)) {
      throw new TypeError(
        "Failed to execute 'getRandomValues' on 'Crypto': parameter 1 is not of type 'ArrayBufferView'.",
      );
    }
    const tag = typedArrayToStringTag.call(value);
    const buffer = tag === undefined ? dataViewBuffer.call(value) : typedArrayBuffer.call(value);
    if (!core.isArrayBuffer(buffer)) {
      throw new TypeError('getRandomValues requires a non-shared buffer');
    }
    if (!integerTypedArrayTags.has(tag)) {
      throw new DOMException(
        'The provided ArrayBufferView is not an integer typed array',
        'TypeMismatchError',
      );
    }
    const byteLength = typedArrayByteLength.call(value);
    if (byteLength > 65536) {
      throw new QuotaExceededError('The requested length exceeds 65536 bytes');
    }
    if (byteLength !== 0) {
      core.random(buffer, typedArrayByteOffset.call(value), byteLength);
    }
    return value;
  }

  randomUUID() {
    if (this !== cryptoObject) {
      throw new TypeError('Illegal invocation');
    }
    return nativeCrypto.randomUUID();
  }
}
cryptoObject = Object.freeze(Object.create(Crypto.prototype));
Object.defineProperties(globalThis, {
  Crypto: {
    configurable: true,
    writable: true,
    value: Crypto,
  },
  CryptoKey: {
    configurable: true,
    writable: true,
    value: CryptoKey,
  },
  SubtleCrypto: {
    configurable: true,
    writable: true,
    value: SubtleCrypto,
  },
  crypto: {
    configurable: true,
    enumerable: true,
    writable: true,
    value: cryptoObject,
  },
});

registerBlobCloner({
  Blob: globalThis.Blob,
  File: globalThis.File,
  NativeFile: Object.getPrototypeOf(globalThis.File),
  getBlobParts,
});
registerCryptoKeyCloner({
  CryptoKey,
  getKeyData,
});
for (const ctor of [
  globalThis.AbortController,
  globalThis.AbortSignal,
  globalThis.CompressionStream,
  Crypto,
  globalThis.DecompressionStream,
  globalThis.Event,
  globalThis.EventTarget,
  globalThis.FormData,
  globalThis.Headers,
  globalThis.MessageChannel,
  globalThis.Performance,
  globalThis.PerformanceEntry,
  globalThis.Request,
  globalThis.Response,
  globalThis.Scheduler,
  SubtleCrypto,
  globalThis.TextDecoder,
  globalThis.TextDecoderStream,
  globalThis.TextEncoder,
  globalThis.TextEncoderStream,
  globalThis.URL,
  globalThis.URLSearchParams,
  globalThis.WebSocket,
  globalThis.WebSocketPair,
]) {
  registerNonCloneablePlatformPrototype(ctor?.prototype);
}

Object.defineProperty(globalThis, 'navigator', {
  enumerable: true,
  configurable: false,
  writable: false,
  value: Object.freeze({ userAgent: 'workerlet-runtime' }),
});

// Runtime microtask and reportError helpers use captured intrinsics so user
// code cannot tamper with Error/Object/String during error reporting.
const microtaskErrorCtor = runtimeIntrinsics.Error;
const microtaskString = runtimeIntrinsics.String;
const microtaskOwnDescriptor = runtimeIntrinsics.objectGetOwnPropertyDescriptor;
const microtaskPrototype = runtimeIntrinsics.objectGetPrototypeOf;

function formatUncaughtMessage(error) {
  if (error instanceof microtaskErrorCtor) {
    const ownMessage = microtaskOwnDescriptor(error, 'message')?.value;
    const constructor = microtaskOwnDescriptor(microtaskPrototype(error), 'constructor')?.value;
    const errorName = microtaskOwnDescriptor(constructor ?? {}, 'name')?.value || 'Error';
    return (
      `Uncaught ${errorName}` +
      (typeof ownMessage === 'string' && ownMessage ? `: ${ownMessage}` : '')
    );
  }
  return `Uncaught ${microtaskString(error)}`;
}

Object.defineProperty(globalThis, 'reportError', {
  enumerable: true,
  configurable: true,
  writable: true,
  value(error) {
    if (arguments.length === 0) {
      throw new TypeError('reportError requires an argument');
    }
    const stack = new Error().stack ?? '';
    let filename = '';
    let lineno = 0;
    let colno = 0;
    for (const line of stack.split('\n')) {
      if (line.includes('tjs:internal/workerlet-bootstrap')) {
        continue;
      }
      const match = /\((.+):(\d+):(\d+)\)$/.exec(line) ?? /^\s*at (.+):(\d+):(\d+)$/.exec(line);
      // Stripped bootstrap frames have no source location.
      if (match && Number(match[2]) > 0) {
        filename = match[1];
        lineno = Number(match[2]);
        colno = Number(match[3]);
        break;
      }
    }

    const message = formatUncaughtMessage(error);
    const event = new ErrorEvent('error', {
      cancelable: true,
      error,
      message,
      filename,
      lineno,
      colno,
    });
    if (dispatchTrustedEvent(globalThis, event)) {
      consoleObject.error(message);
    }
  },
});

core.defineEventAttribute(Object.getPrototypeOf(globalThis), 'error');

core.workerletInstallMicrotaskReporter((error, location) => {
  try {
    const message = formatUncaughtMessage(error);
    const event = new ErrorEvent('error', {
      error,
      message,
      filename: location[0] === undefined ? 'undefined' : location[0],
      lineno: location[1],
      colno: location[2],
    });
    if (dispatchTrustedEvent(globalThis, event)) consoleObject.error(message);
  } catch (secondary) {
    consoleObject.error(secondary);
  }
});

for (const name of ['ProgressEvent']) {
  delete globalThis[name];
}

const requests = new runtimeIntrinsics.Map();
const mapGet = runtimeIntrinsics.mapGet;
const mapSet = runtimeIntrinsics.mapSet;
const mapDelete = runtimeIntrinsics.mapDelete;
const mapSizeGet = runtimeIntrinsics.mapSizeGet;
const IntrinsicDOMException = runtimeIntrinsics.DOMException;

function ensureRequestState(id) {
  let state = mapGet.call(requests, id);
  if (state === undefined) {
    // 0 = active, 1 = cancelled/timed out, 2 = already settled/unknown
    const status = core.workerletAttachJsRequestState(id);
    const active = status === 0;
    const cancelled = status === 1;
    state = {
      id,
      active,
      abortController: null,
      chunks: null,
      controller: null,
      ended: true,
      waiting: false,
      cancelled,
      cancelReason: cancelled ? new IntrinsicDOMException('Request canceled', 'AbortError') : null,
      responseReader: null,
    };
    if (active) {
      mapSet.call(requests, id, state);
    }
  }
  return state;
}

configureRequestSignalResolver(ensureRequestState);

const formatRuntimeError = (error) => {
  let summary = '';
  let stack = '';
  try {
    summary = String(error);
  } catch {
    summary = 'Error';
  }
  try {
    stack = typeof error?.stack === 'string' ? error.stack : '';
  } catch {
    // A hostile stack getter must not hide the original failure.
  }
  if (!stack) {
    return summary;
  }
  return summary && !stack.includes(summary) ? `${summary}\n${stack}` : stack;
};

function pullRequestBody(state) {
  if (state.chunks.length > 0) {
    const chunk = state.chunks.shift();
    const byteLength = chunk.byteLength;
    state.waiting = false;
    state.controller.enqueue(chunk);
    core.workerletRequestCredit(state.id, byteLength);
  } else if (state.ended) {
    state.waiting = false;
    state.controller.close();
  } else {
    state.waiting = true;
  }
}

const IntrinsicPromise = runtimeIntrinsics.Promise;
const intrinsicPromiseThen = runtimeIntrinsics.promiseThen;
const intrinsicPromiseResolve = runtimeIntrinsics.promiseResolveRaw;
const enqueueMicrotask = runtimeIntrinsics.queueMicrotask;
const intrinsicApply = runtimeIntrinsics.reflectApply;
const funcProto = runtimeIntrinsics.Function.prototype;
const funcCall = runtimeIntrinsics.fnCall;
const responsePrototype = runtimeIntrinsics.responsePrototype;
const getObjectPrototype = runtimeIntrinsics.objectGetPrototypeOf;

function promiseThen(promise, onFulfilled, onRejected) {
  if (funcProto.call === funcCall) {
    return intrinsicPromiseThen.call(promise, onFulfilled, onRejected);
  }
  return intrinsicApply(intrinsicPromiseThen, promise, [onFulfilled, onRejected]);
}

function markRequestSettledJS(state) {
  if (state.active) {
    state.active = false;
    requests.delete(state.id);
  }
}

function settleRequest(state) {
  if (state.active) {
    state.active = false;
    requests.delete(state.id);
    // WP-02 §6.4: settled signal — the last lifecycle bridge.
    // Native marks the token terminal; the post-drain reclaim
    // drops it (or poisons the worker on surviving refs).
    core.workerletRequestSettled(state.id);
  }
}

function failRequest(state, error) {
  if (state.active && !state.cancelled) {
    core.workerletResponseError(state.id, formatRuntimeError(error));
  }
  settleRequest(state);
}

function sendFixedOrFinalResponse(id, response, headers, bytes, hasContentLength, fastSettle) {
  if (
    !hasContentLength &&
    (typeof bytes === 'string' ? bytes.length : bytes.byteLength) <= fixedResponseBodyLimit
  ) {
    if (fastSettle) {
      core.workerletResponseFixed(id, response.status, response.statusText, headers, bytes, true);
    } else {
      core.workerletResponseFixed(id, response.status, response.statusText, headers, bytes);
    }
  } else if (fastSettle) {
    core.workerletResponseFinal(id, response.status, response.statusText, headers, bytes, true);
  } else {
    core.workerletResponseFinal(id, response.status, response.statusText, headers, bytes);
  }
}

async function finishResponseAsync(state, response) {
  const id = state.id;
  if (state.cancelled) {
    if (response instanceof Response && response.body) {
      try {
        await response.body.cancel(state.cancelReason);
      } catch {
        // Cancellation cleanup must not revive the request.
      }
    }
    return;
  }
  if (!(response instanceof Response)) {
    throw new TypeError('application fetch handler must return a Response');
  }

  if (response.status === 101) {
    const upgradeHeaders = bridgeResponseHeaders(response);
    try {
      await transferWebSocket(id, response, upgradeHeaders);
    } catch (error) {
      // Origin/negotiation failures precede 101. The transfer
      // path owns post-commit coupling errors and aborts their
      // transport; it must never append another HTTP response.
      core.workerletResponseFinal(
        id,
        500,
        'WebSocket transfer failed',
        [],
        String(error?.message ?? error),
      );
    }
    return;
  }

  const headers = bridgeResponseHeadersFlat(response);
  const hasContentLength = bridgeResponseHadContentLength();
  const body = response.body;
  if (body && !isStreamInstance(body)) {
    let bytes = null;
    if (body instanceof Uint8Array) {
      bytes = body;
    } else if (typeof body === 'string') {
      bytes = body;
    } else if (body instanceof ArrayBuffer) {
      bytes = new Uint8Array(body);
    } else if (body instanceof Blob) {
      bytes = new Uint8Array(await body.arrayBuffer());
    } else {
      bytes = null;
    }
    if (bytes !== null) {
      sendFixedOrFinalResponse(id, response, headers, bytes, hasContentLength, false);
      return;
    }
  }

  core.workerletResponseHead(id, response.status, response.statusText, headers);

  if (body) {
    const reader = body.getReader();
    state.responseReader = reader;
    try {
      while (true) {
        const result = await reader.read();
        if (result.done || state.cancelled) {
          break;
        }
        // E13a: unblocked writes complete synchronously and
        // return undefined; only credit-blocked writes
        // return a promise to await.
        const pending = core.workerletResponseWrite(id, result.value);
        if (pending !== undefined) {
          await pending;
        }
      }
    } finally {
      if (state.responseReader === reader) {
        state.responseReader = null;
      }
    }
  }
  if (!state.cancelled) {
    core.workerletResponseEnd(id);
  }
}

function pumpStreamResponse(state, response, body) {
  const id = state.id;
  const headers = bridgeResponseHeadersFlat(response);
  core.workerletResponseHead(id, response.status, response.statusText, headers);
  core.workerletPumpStreamResponse(id, state, body);
}

function completeResponseFast(state, response) {
  if (
    response === null ||
    typeof response !== 'object' ||
    (getObjectPrototype(response) !== responsePrototype && !(response instanceof Response))
  ) {
    failRequest(state, new TypeError('application fetch handler must return a Response'));
    return true;
  }
  const fastResult = core.workerletCompleteResponseFast(state.id, response, state);
  if (fastResult !== 0) {
    if (fastResult === 1) {
      markRequestSettledJS(state);
    }
    return true;
  }
  if (response.status !== 101) {
    const fastBody = consumeFastResponseBody(response);
    if (fastBody !== null) {
      const headers = bridgeResponseHeadersFlat(response);
      sendFixedOrFinalResponse(
        state.id,
        response,
        headers,
        fastBody,
        bridgeResponseHadContentLength(),
        true,
      );
      markRequestSettledJS(state);
      return true;
    }
    const streamBody = getFastStreamResponseBody(response);
    if (streamBody !== null) {
      pumpStreamResponse(state, response, streamBody);
      return true;
    }
    if (isNullFastResponseBody(response)) {
      const headers = bridgeResponseHeadersFlat(response);
      core.workerletResponseHead(state.id, response.status, response.statusText, headers);
      core.workerletResponseEnd(state.id, true);
      markRequestSettledJS(state);
      return true;
    }
  }
  return false;
}

function completeResponse(state, response) {
  if (!state.active && !state.cancelled) {
    return;
  }
  if (!state.cancelled) {
    try {
      if (completeResponseFast(state, response)) {
        return;
      }
    } catch (error) {
      failRequest(state, error);
      return;
    }
  }

  const pending = finishResponseAsync(state, response);
  promiseThen(
    pending,
    () => settleRequest(state),
    (error) => failRequest(state, error),
  );
}

function resolveThenableResult(state, result) {
  promiseThen(
    intrinsicApply(intrinsicPromiseResolve, IntrinsicPromise, [result]),
    (response) => completeResponse(state, response),
    (error) => failRequest(state, error),
  );
}

function handleRequestInvocationResult(state, result) {
  if (result !== null && (typeof result === 'object' || typeof result === 'function')) {
    if (result instanceof IntrinsicPromise) {
      const suppressed = core.workerletSuppressPromiseHooks(true, result);
      try {
        promiseThen(
          result,
          (response) => completeResponse(state, response),
          (error) => failRequest(state, error),
        );
      } finally {
        if (suppressed) core.workerletSuppressPromiseHooks(false);
      }
      return;
    }
    const thenMethod = result.then;
    if (typeof thenMethod === 'function') {
      core.workerletSuppressPromiseHooks(true);
      try {
        resolveThenableResult(state, result);
      } finally {
        core.workerletSuppressPromiseHooks(false);
      }
      return;
    }
  }
  completeResponse(state, result);
}

const beginRequest = (
  handler,
  handlerThis,
  id,
  method,
  url,
  headerEntries,
  flags = 0,
  env,
  executionCtx,
) => {
  if (requests.size !== 0 && requests.has(id)) {
    throw new TypeError(`duplicate request id ${id}`);
  }

  const hasBody = method !== 'GET' && method !== 'HEAD';
  const bodyless = (flags & 1) !== 0;
  const canonicalHeaders = (flags & 2) !== 0;
  const state = {
    id,
    active: true,
    abortController: null,
    chunks: hasBody ? [] : null,
    controller: null,
    ended: !hasBody || bodyless,
    waiting: false,
    cancelled: false,
    cancelReason: null,
    responseReader: null,
  };
  requests.set(id, state);

  let body = null;
  if (hasBody) {
    const StreamCtor = getStreamGlobal('ReadableStream');
    body = new StreamCtor({
      type: 'bytes',
      start(controller) {
        state.controller = controller;
      },
      pull() {
        pullRequestBody(state);
      },
      cancel() {
        state.ended = true;
        state.chunks.length = 0;
      },
    });
  }

  const request = createIncomingRequest(
    url,
    method,
    headerEntries,
    body,
    hasBody,
    state,
    canonicalHeaders,
  );

  // WP-02 §6.2: request identity rides the job-context token captured at
  // enqueue; no JS-side enter/leave is needed (or trusted) anymore.
  enqueueMicrotask(() => {
    try {
      const result =
        executionCtx !== undefined
          ? handler.call(handlerThis, request, env, executionCtx)
          : handler.call(handlerThis, request);
      handleRequestInvocationResult(state, result);
    } catch (error) {
      failRequest(state, error);
    }
  });
};

const requestChunk = (id, chunk) => {
  const state = requests.get(id);
  if (!state || state.ended || !state.controller) {
    throw new TypeError(`request ${id} does not accept body data`);
  }
  if (state.waiting) {
    const byteLength = chunk.byteLength;
    state.waiting = false;
    state.controller.enqueue(chunk);
    core.workerletRequestCredit(id, byteLength);
  } else {
    state.chunks.push(chunk);
  }
};

const requestEnd = (id) => {
  const state = requests.get(id);
  if (!state || state.ended) {
    return;
  }
  state.ended = true;
  if (state.waiting && state.chunks.length === 0) {
    state.waiting = false;
    state.controller.close();
  }
};

const cancelRequest = (id) => {
  const state = requests.get(id);
  if (!state) {
    return;
  }
  state.active = false;
  requests.delete(id);
  state.cancelled = true;
  state.ended = true;
  if (state.chunks !== null) {
    state.chunks.length = 0;
  }
  const reason = new IntrinsicDOMException('Request canceled', 'AbortError');
  state.cancelReason = reason;
  if (state.abortController !== null) {
    state.abortController.abort(reason);
  }
  if (state.responseReader) {
    const reader = state.responseReader;
    state.responseReader = null;
    intrinsicApply(
      intrinsicPromiseThen,
      intrinsicApply(intrinsicPromiseResolve, IntrinsicPromise, [reader.cancel(reason)]),
      [undefined, () => {}],
    );
  }
  if (state.controller) {
    try {
      state.controller.error(reason);
    } catch {
      // The stream may already be closed by the application.
    }
  }
};

// mode: 0 = full invocation result, 1 = resolved/non-thenable value, 2 = already-verified thenable
const handleSlowResult = (id, value, mode) => {
  const state = ensureRequestState(id);
  try {
    if (mode === 1) {
      completeResponse(state, value);
    } else if (mode === 2) {
      resolveThenableResult(state, value);
    } else {
      handleRequestInvocationResult(state, value);
    }
  } catch (error) {
    failRequest(state, error);
  }
};

const failFastRequest = (id, error) => {
  failRequest(ensureRequestState(id), error);
};

const settleJsRequest = (id) => {
  const state = mapGet.call(requests, id);
  if (state !== undefined) {
    state.active = false;
    mapDelete.call(requests, id);
  }
};

const attachStreamReader = (id, reader) => {
  const state = ensureRequestState(id);
  state.responseReader = reader;
  return state;
};

core.workerletInstallBridge(
  beginRequest,
  requestChunk,
  requestEnd,
  cancelRequest,
  handleSlowResult,
  failFastRequest,
  settleJsRequest,
  intrinsicPromiseThen,
  {
    attachStreamReader,
    isFetchChannelStream,
    fetchChannelStreamState,
    closeEventSources(id) {
      eventSourceModule?.closeEventSourcesForRequest(id);
    },
    clearUserTimingScope,
    nodeBootstrapBridge: {
      __proto__: null,
      getStreamGlobal,
      getIntrinsicURLPattern,
      getTimingScopeState,
      setTimingObserverDisconnector,
      readEntryFields,
    },
  },
);
let bridgeInstallCount = 0;
if (typeof core.workerletInstallBindingBridge === 'function') {
  core.workerletBindingHttp = {
    applyHttpBodyConsumePlanForBinding,
    createHeadersFromIncomingPairs,
    enableBindingHttpTracking,
    finalizeProxyResponse,
    getPrivateBodyStreamForBinding,
    isGenuineRequest,
    isGenuineResponse,
    markResponseHeadersImmutable,
    prepareHttpBodyConsumePlanForBinding,
    snapshotRequestForBinding,
    snapshotResponseForBinding,
    getStreamGlobal,
    setStreamInstallHook,
    installed() {
      bridgeInstallCount++;
    },
  };
}
if (typeof core.workerletRegisterBindingInitStats === 'function') {
  core.workerletRegisterBindingInitStats(() => {
    const http = getBindingHttpTrackingStats();
    return [
      bridgeInstallCount,
      http.enabled ? 1 : 0,
      http.requestsRegistered,
      http.responsesRegistered,
      mapSizeGet.call(requests),
    ];
  });
}

const allowedGlobals = new Set(profileGlobalNames);
for (const name of Object.getOwnPropertyNames(globalThis)) {
  if (allowedGlobals.has(name)) {
    continue;
  }
  const descriptor = Object.getOwnPropertyDescriptor(globalThis, name);
  if (!descriptor?.configurable || !delete globalThis[name]) {
    throw new TypeError(`unexpected non-removable global: ${name}`);
  }
}
for (const name of profileGlobalNames) {
  if (!Object.prototype.hasOwnProperty.call(globalThis, name)) {
    throw new TypeError(`required profile global is missing: ${name}`);
  }
}
