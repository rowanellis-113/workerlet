// Thin Node.js internal/* shims for ported Node.js v24.14.0 streams
// (PROTO-ISO-01). No internalBinding() or host-OS APIs are exposed.

export function createStreamInternalShims(P, native, globalsState, primordials) {
  const {
    Error: ErrorCtor,
    TypeError: TypeErrorCtor,
    RangeError: RangeErrorCtor,
    Symbol: SymbolCtor,
    Array: ArrayCtor,
    objectFreeze,
    objectDefineProperty,
    objectSetPrototypeOf,
    arrayIsArray,
    arrayJoin,
    reflectApply,
    mathFloor,
    numberIsInteger,
    numberIsNaN,
    formatReceived,
  } = P;

  const { Buffer } = globalsState.bufferModule;
  const kEmptyObject = objectFreeze({ __proto__: null });
  const symDispose = primordials.SymbolDispose;
  const symPromisifyCustom = SymbolCtor.for('nodejs.util.promisify.custom');

  // ---- internal/errors ----
  function formatErrorValue(v) {
    if (v === null) return 'null';
    if (v === undefined) return 'undefined';
    const t = typeof v;
    if (t === 'string') return `'${v}'`;
    if (t === 'number') return P.objectIs(v, -0) ? '-0' : P.String(v);
    if (t === 'boolean' || t === 'symbol') return P.String(v);
    if (t === 'bigint') return `${v}n`;
    if (t === 'function') return `[Function: ${v.name || '(anonymous)'}]`;
    if (arrayIsArray(v)) return v.length === 0 ? '[]' : `[ ${arrayJoin(v, ', ')} ]`;
    const keys = P.objectKeys(v);
    if (keys.length === 0) return '{}';
    return formatReceived(v);
  }

  function makeCodedErrorClass(code, BaseCtor, formatMsg) {
    class NodeStreamError extends BaseCtor {
      constructor(...args) {
        super(formatMsg(...args));
        this.code = code;
      }
      get name() {
        return BaseCtor.name;
      }
      toString() {
        return `${this.name} [${this.code}]: ${this.message}`;
      }
    }
    return NodeStreamError;
  }

  class AbortError extends ErrorCtor {
    constructor(message = 'The operation was aborted', options = undefined) {
      if (options !== undefined && (options === null || typeof options !== 'object')) {
        throw new ERR_INVALID_ARG_TYPE('options', 'Object', options);
      }
      super(message, options);
      this.code = 'ABORT_ERR';
      this.name = 'AbortError';
    }
  }

  function formatExpected(expected) {
    if (arrayIsArray(expected)) {
      if (expected.length === 1) return expected[0];
      if (expected.length === 2) return `${expected[0]} or ${expected[1]}`;
      return `${arrayJoin(P.arraySlice(expected, 0, -1), ', ')}, or ${expected[expected.length - 1]}`;
    }
    return P.String(expected);
  }

  const ERR_ILLEGAL_CONSTRUCTOR = makeCodedErrorClass(
    'ERR_ILLEGAL_CONSTRUCTOR',
    TypeErrorCtor,
    () => 'Illegal constructor',
  );
  const ERR_INVALID_ARG_TYPE = makeCodedErrorClass(
    'ERR_INVALID_ARG_TYPE',
    TypeErrorCtor,
    (name, expected, actual) =>
      `The "${name}" argument must be of type ${formatExpected(expected)}. Received ${formatReceived(actual)}`,
  );
  const ERR_INVALID_ARG_VALUE = makeCodedErrorClass(
    'ERR_INVALID_ARG_VALUE',
    TypeErrorCtor,
    (name, value, reason = 'is invalid') => {
      const kind = P.stringIncludes(P.String(name), '.') ? 'property' : 'argument';
      return `The ${kind} '${name}' ${reason}. Received ${formatErrorValue(value)}`;
    },
  );
  const ERR_INVALID_RETURN_VALUE = makeCodedErrorClass(
    'ERR_INVALID_RETURN_VALUE',
    TypeErrorCtor,
    (expected, name, value) =>
      `Expected ${expected} to be returned from the "${name}" function but got ${formatReceived(value)}.`,
  );
  const ERR_INVALID_STATE = makeCodedErrorClass(
    'ERR_INVALID_STATE',
    ErrorCtor,
    (msg) => `Invalid state: ${msg}`,
  );
  const ERR_METHOD_NOT_IMPLEMENTED = makeCodedErrorClass(
    'ERR_METHOD_NOT_IMPLEMENTED',
    ErrorCtor,
    (name) => `The ${name} method is not implemented`,
  );
  const ERR_MISSING_ARGS = makeCodedErrorClass('ERR_MISSING_ARGS', TypeErrorCtor, (...args) => {
    const names = [];
    for (let i = 0; i < args.length; i++) {
      const a = args[i];
      P.arrayPush(names, arrayIsArray(a) ? arrayJoin(a, ' or ') : `"${a}"`);
    }
    return `The ${arrayJoin(names, ', ')} argument must be specified`;
  });
  const ERR_MULTIPLE_CALLBACK = makeCodedErrorClass(
    'ERR_MULTIPLE_CALLBACK',
    ErrorCtor,
    () => 'Callback called multiple times',
  );
  const ERR_OUT_OF_RANGE = makeCodedErrorClass(
    'ERR_OUT_OF_RANGE',
    RangeErrorCtor,
    (str, range, input) =>
      `The value of "${str}" is out of range. It must be ${range}. Received ${formatErrorValue(input)}`,
  );
  const ERR_STREAM_ALREADY_FINISHED = makeCodedErrorClass(
    'ERR_STREAM_ALREADY_FINISHED',
    ErrorCtor,
    (name) => `Cannot call ${name} after a stream was finished`,
  );
  const ERR_STREAM_CANNOT_PIPE = makeCodedErrorClass(
    'ERR_STREAM_CANNOT_PIPE',
    ErrorCtor,
    () => 'Cannot pipe, not readable',
  );
  const ERR_STREAM_DESTROYED = makeCodedErrorClass(
    'ERR_STREAM_DESTROYED',
    ErrorCtor,
    (name) => `Cannot call ${name} after a stream was destroyed`,
  );
  const ERR_STREAM_NULL_VALUES = makeCodedErrorClass(
    'ERR_STREAM_NULL_VALUES',
    TypeErrorCtor,
    () => 'May not write null values to stream',
  );
  const ERR_STREAM_PREMATURE_CLOSE = makeCodedErrorClass(
    'ERR_STREAM_PREMATURE_CLOSE',
    ErrorCtor,
    () => 'Premature close',
  );
  const ERR_STREAM_PUSH_AFTER_EOF = makeCodedErrorClass(
    'ERR_STREAM_PUSH_AFTER_EOF',
    ErrorCtor,
    () => 'stream.push() after EOF',
  );
  const ERR_STREAM_UNABLE_TO_PIPE = makeCodedErrorClass(
    'ERR_STREAM_UNABLE_TO_PIPE',
    ErrorCtor,
    () => 'Cannot pipe to a closed or destroyed stream',
  );
  const ERR_STREAM_UNSHIFT_AFTER_END_EVENT = makeCodedErrorClass(
    'ERR_STREAM_UNSHIFT_AFTER_END_EVENT',
    ErrorCtor,
    () => 'stream.unshift() after end event',
  );
  const ERR_STREAM_WRITE_AFTER_END = makeCodedErrorClass(
    'ERR_STREAM_WRITE_AFTER_END',
    ErrorCtor,
    () => 'write after end',
  );
  const ERR_UNKNOWN_ENCODING = makeCodedErrorClass(
    'ERR_UNKNOWN_ENCODING',
    TypeErrorCtor,
    (enc) => `Unknown encoding: ${typeof enc === 'string' ? enc : formatErrorValue(enc)}`,
  );

  function aggregateTwoErrors(err, originalError) {
    if (err && originalError && err !== originalError) {
      if (originalError.multiple) {
        originalError.errors.push(err);
        return originalError;
      }
      const agg = new ErrorCtor(
        `Multiple errors: ${originalError.message || originalError}, ${err.message || err}`,
      );
      agg.errors = [originalError, err];
      agg.code = originalError.code || err.code;
      agg.multiple = true;
      return agg;
    }
    return err || originalError;
  }

  const errorsModule = {
    AbortError,
    aggregateTwoErrors,
    codes: {
      ERR_ILLEGAL_CONSTRUCTOR,
      ERR_INVALID_ARG_TYPE,
      ERR_INVALID_ARG_VALUE,
      ERR_INVALID_RETURN_VALUE,
      ERR_INVALID_STATE,
      ERR_METHOD_NOT_IMPLEMENTED,
      ERR_MISSING_ARGS,
      ERR_MULTIPLE_CALLBACK,
      ERR_OUT_OF_RANGE,
      ERR_STREAM_ALREADY_FINISHED,
      ERR_STREAM_CANNOT_PIPE,
      ERR_STREAM_DESTROYED,
      ERR_STREAM_NULL_VALUES,
      ERR_STREAM_PREMATURE_CLOSE,
      ERR_STREAM_PUSH_AFTER_EOF,
      ERR_STREAM_UNABLE_TO_PIPE,
      ERR_STREAM_UNSHIFT_AFTER_END_EVENT,
      ERR_STREAM_WRITE_AFTER_END,
      ERR_UNKNOWN_ENCODING,
    },
  };

  // ---- internal/validators ----
  const kValidateObjectNone = 0;
  const kValidateObjectAllowNullable = 1 << 0;
  const kValidateObjectAllowArray = 1 << 1;
  const kValidateObjectAllowFunction = 1 << 2;

  function validateObject(value, name, options = kValidateObjectNone) {
    if (options === kValidateObjectNone) {
      if (value === null || arrayIsArray(value)) {
        throw new ERR_INVALID_ARG_TYPE(name, 'Object', value);
      }
      if (typeof value !== 'object') {
        throw new ERR_INVALID_ARG_TYPE(name, 'Object', value);
      }
      return;
    }
    const throwOnNullable = (options & kValidateObjectAllowNullable) === 0;
    if (throwOnNullable && value === null) {
      throw new ERR_INVALID_ARG_TYPE(name, 'Object', value);
    }
    const throwOnArray = (options & kValidateObjectAllowArray) === 0;
    if (throwOnArray && arrayIsArray(value)) {
      throw new ERR_INVALID_ARG_TYPE(name, 'Object', value);
    }
    const throwOnFunction = (options & kValidateObjectAllowFunction) === 0;
    const typeofValue = typeof value;
    if (typeofValue !== 'object' && (throwOnFunction || typeofValue !== 'function')) {
      throw new ERR_INVALID_ARG_TYPE(name, 'Object', value);
    }
  }

  function validateFunction(value, name) {
    if (typeof value !== 'function') {
      throw new ERR_INVALID_ARG_TYPE(name, 'Function', value);
    }
  }

  function validateBoolean(value, name) {
    if (typeof value !== 'boolean') {
      throw new ERR_INVALID_ARG_TYPE(name, 'boolean', value);
    }
  }

  function validateInteger(value, name, min = -9007199254740991, max = 9007199254740991) {
    if (typeof value !== 'number') {
      throw new ERR_INVALID_ARG_TYPE(name, 'number', value);
    }
    if (!numberIsInteger(value)) {
      throw new ERR_OUT_OF_RANGE(name, 'an integer', value);
    }
    if (value < min || value > max) {
      throw new ERR_OUT_OF_RANGE(name, `>= ${min} && <= ${max}`, value);
    }
  }

  function validateAbortSignal(signal, name) {
    if (
      signal !== undefined &&
      (signal === null || typeof signal !== 'object' || !('aborted' in signal))
    ) {
      throw new ERR_INVALID_ARG_TYPE(name, 'AbortSignal', signal);
    }
  }

  function validateOneOf(value, name, oneOf) {
    for (let i = 0; i < oneOf.length; i++) {
      if (value === oneOf[i]) return;
    }
    throw new ERR_INVALID_ARG_VALUE(name, value, `must be one of: ${arrayJoin(oneOf, ', ')}`);
  }

  const validatorsModule = {
    kValidateObjectNone,
    kValidateObjectAllowNullable,
    kValidateObjectAllowArray,
    kValidateObjectAllowFunction,
    validateAbortSignal,
    validateBoolean,
    validateFunction,
    validateInteger,
    validateObject,
    validateOneOf,
  };

  // ---- internal/util ----
  function once(callback, options = kEmptyObject) {
    let called = false;
    return function (...args) {
      if (called) return;
      called = true;
      return reflectApply(callback, this, args);
    };
  }

  function promisifyPlaceholder() {}
  promisifyPlaceholder.custom = symPromisifyCustom;

  const utilShim = {
    kEmptyObject,
    once,
    promisify: promisifyPlaceholder,
  };

  // ---- internal/events/abort_listener ----
  function addAbortListener(signal, listener) {
    if (signal === undefined) {
      throw new ERR_INVALID_ARG_TYPE('signal', 'AbortSignal', signal);
    }
    validateAbortSignal(signal, 'signal');
    validateFunction(listener, 'listener');
    let removeEventListener;
    if (signal.aborted) {
      P.queueMicrotask(() => listener());
    } else {
      signal.addEventListener('abort', listener, { __proto__: null, once: true });
      removeEventListener = () => {
        signal.removeEventListener('abort', listener);
      };
    }
    return {
      __proto__: null,
      [symDispose]() {
        if (removeEventListener) removeEventListener();
      },
    };
  }

  // ---- internal/buffer ----
  class FastBuffer extends P.Uint8Array {
    constructor(bufferOrLength, byteOffset, length) {
      super(bufferOrLength, byteOffset, length);
    }
  }
  objectSetPrototypeOf(FastBuffer.prototype, Buffer.prototype);
  objectSetPrototypeOf(FastBuffer, Buffer);
  objectDefineProperty(Buffer, SymbolCtor.species, {
    __proto__: null,
    value: FastBuffer,
    configurable: true,
    enumerable: false,
    writable: true,
  });

  // ---- internal/streams/state (per-RequestToken CompatOverrides slots 1..2) ----
  const SLOT_HWM_BYTES = 1;
  const SLOT_HWM_OBJECT = 2;
  const DEFAULT_HWM_BYTES = 64 * 1024;
  const DEFAULT_HWM_OBJECT = 16;

  function highWaterMarkFrom(options, isDuplex, duplexKey) {
    return options.highWaterMark != null
      ? options.highWaterMark
      : isDuplex
        ? options[duplexKey]
        : null;
  }

  function getDefaultHighWaterMark(objectMode) {
    return objectMode
      ? native.getCompatOverride(SLOT_HWM_OBJECT, DEFAULT_HWM_OBJECT)
      : native.getCompatOverride(SLOT_HWM_BYTES, DEFAULT_HWM_BYTES);
  }

  function setDefaultHighWaterMark(objectMode, value) {
    validateInteger(value, 'value', 0);
    if (objectMode) {
      native.setCompatOverride(SLOT_HWM_OBJECT, value);
    } else {
      native.setCompatOverride(SLOT_HWM_BYTES, value);
    }
  }

  function getHighWaterMark(state, options, duplexKey, isDuplex) {
    const hwm = highWaterMarkFrom(options, isDuplex, duplexKey);
    if (hwm != null) {
      if (!numberIsInteger(hwm) || hwm < 0) {
        const name = isDuplex ? `options.${duplexKey}` : 'options.highWaterMark';
        throw new ERR_INVALID_ARG_VALUE(name, hwm);
      }
      return mathFloor(hwm);
    }
    return getDefaultHighWaterMark(state.objectMode);
  }

  const stateModule = {
    getHighWaterMark,
    getDefaultHighWaterMark,
    setDefaultHighWaterMark,
  };

  // ---- internal/assert ----
  function internalAssert(value, message) {
    if (!value) {
      throw new ErrorCtor(message || 'Internal assertion failed');
    }
  }

  const kResistStopPropagation = SymbolCtor('kResistStopPropagation');
  const kWeakHandler = SymbolCtor('kWeakHandler');

  return {
    __proto__: null,
    'internal/errors': errorsModule,
    'internal/validators': validatorsModule,
    'internal/util': utilShim,
    'internal/util/debuglog': {
      debuglog: () => () => {},
    },
    'internal/util/types': {
      isArrayBufferView: P.arrayBufferIsView,
      isUint8Array: (v) => v instanceof P.Uint8Array,
    },
    'internal/events/abort_listener': { addAbortListener },
    'internal/abort_controller': {
      AbortController: P.AbortController,
      AbortSignal: P.AbortSignal,
    },
    'internal/event_target': {
      kResistStopPropagation,
      kWeakHandler,
    },
    'internal/assert': internalAssert,
    'internal/blob': {
      Blob: P.Blob,
      isBlob: (v) => Boolean(P.Blob && v instanceof P.Blob),
    },
    'internal/buffer': { FastBuffer },
    'internal/encoding': { TextDecoder: P.TextDecoder },
    'internal/streams/state': stateModule,
  };
}
