// workerlet node:assert, node:assert/strict, and node:string_decoder (PROTO-ISO-01).

export function initNodeAssertDecoderModules(P, native, globalsState) {
  const bufferModule = globalsState.bufferModule;
  let cachedUtil = null;
  function getUtil() {
    if (!cachedUtil) {
      cachedUtil = native.getBuiltinModule('node:util');
    }
    return cachedUtil;
  }
  const {
    Error: ErrorCtor,
    TypeError: TypeErrorCtor,
    RangeError: RangeErrorCtor,
    RegExp: RegExpCtor,
    Promise: PromiseCtor,
    Uint8Array: Uint8ArrayCtor,
    objectIs,
    objectDefineProperty,
    objectGetOwnPropertyDescriptor,
    objectSetPrototypeOf,
    objectHasOwn,
    reflectOwnKeys,
    reflectApply,
    typedArraySubarray,
    typedArraySet,
    textDecoderDecode,
    TextDecoder: TextDecoderCtor,
    stringToLowerCase,
    regexpTest,
    numberIsInteger,
    createNodeError,
  } = P;
  const { Buffer } = bufferModule;

  // ---- node:assert ----
  class AssertionError extends ErrorCtor {
    constructor(options = {}) {
      const { message, actual, expected, operator } = options;
      const generated =
        message !== undefined
          ? message instanceof ErrorCtor
            ? message.message
            : P.String(message)
          : `${getUtil().inspect(actual)} ${operator || '=='} ${getUtil().inspect(expected)}`;
      super(generated);
      this.name = 'AssertionError';
      this.code = 'ERR_ASSERTION';
      this.actual = actual;
      this.expected = expected;
      this.operator = operator;
      this.generatedMessage = message === undefined;
    }
  }

  function failAssert(actual, expected, message, operator) {
    if (message instanceof ErrorCtor) throw message;
    throw new AssertionError({ actual, expected, message, operator });
  }

  function ok(value, message) {
    if (!value) {
      failAssert(value, true, message || 'The expression evaluated to a falsy value', '==');
    }
  }

  function equal(actual, expected, message) {
    if (actual != expected) failAssert(actual, expected, message, '==');
  }

  function notEqual(actual, expected, message) {
    if (actual == expected) failAssert(actual, expected, message, '!=');
  }

  function strictEqual(actual, expected, message) {
    if (!objectIs(actual, expected)) failAssert(actual, expected, message, 'strictEqual');
  }

  function notStrictEqual(actual, expected, message) {
    if (objectIs(actual, expected)) failAssert(actual, expected, message, 'notStrictEqual');
  }

  function deepEqual(actual, expected, message) {
    if (!getUtil()._deepEqual(actual, expected, false)) {
      failAssert(actual, expected, message, 'deepEqual');
    }
  }

  function notDeepEqual(actual, expected, message) {
    if (getUtil()._deepEqual(actual, expected, false)) {
      failAssert(actual, expected, message, 'notDeepEqual');
    }
  }

  function deepStrictEqual(actual, expected, message) {
    if (!getUtil().isDeepStrictEqual(actual, expected)) {
      failAssert(actual, expected, message, 'deepStrictEqual');
    }
  }

  function notDeepStrictEqual(actual, expected, message) {
    if (getUtil().isDeepStrictEqual(actual, expected)) {
      failAssert(actual, expected, message, 'notDeepStrictEqual');
    }
  }

  function matchesError(err, error) {
    if (error === undefined) return true;
    if (error instanceof RegExpCtor) return regexpTest(error, P.String(err));
    if (typeof error === 'function') {
      if (error.prototype !== undefined && err instanceof error) return true;
      // Do not invoke Error subclasses (ES6 classes throw TypeError without `new`).
      if (error === ErrorCtor || P.objectIsPrototypeOf(ErrorCtor, error)) return false;
      try {
        return error(err) === true;
      } catch {
        return false;
      }
    }
    if (typeof error === 'object' && error !== null) {
      if (err === null || (typeof err !== 'object' && typeof err !== 'function')) return false;
      if (error instanceof ErrorCtor) {
        if (err.name !== error.name) return false;
        if (err.message !== error.message) return false;
        if (error.code !== undefined && !objectIs(err.code, error.code)) return false;
      }
      const keys = P.objectKeys(error);
      for (let i = 0; i < keys.length; i++) {
        const k = keys[i];
        const exp = error[k];
        if (exp instanceof RegExpCtor) {
          if (!regexpTest(exp, P.String(err[k]))) return false;
        } else if (!getUtil().isDeepStrictEqual(err[k], exp)) {
          return false;
        }
      }
      return true;
    }
    return false;
  }

  function throws(fn, error, message) {
    if (typeof error === 'string') {
      message = error;
      error = undefined;
    }
    let threw = false;
    let caught;
    try {
      fn();
    } catch (e) {
      threw = true;
      caught = e;
    }
    if (!threw) failAssert(undefined, error, message || 'Missing expected exception.', 'throws');
    if (error !== undefined && !matchesError(caught, error)) {
      failAssert(caught, error, message || 'The error did not match expected criteria.', 'throws');
    }
  }

  function doesNotThrow(fn, error, message) {
    if (typeof error === 'string') {
      message = error;
      error = undefined;
    }
    try {
      fn();
    } catch (e) {
      if (error === undefined || matchesError(e, error)) {
        failAssert(e, undefined, message || `Got unwanted exception: ${e}`, 'doesNotThrow');
      }
      throw e;
    }
  }

  function isValidThenable(val) {
    return (
      val !== null &&
      typeof val === 'object' &&
      typeof val.then === 'function' &&
      typeof val.catch === 'function'
    );
  }

  function formatReturnValueActual(val) {
    if (val === undefined) return 'undefined';
    if (val === null) return 'null';
    if (typeof val === 'object' || typeof val === 'function') {
      const ctorName = val.constructor && val.constructor.name;
      if (ctorName) return `an instance of ${ctorName}`;
    }
    return `type ${typeof val}`;
  }

  function validateExpectedError(caught, error, message, operator) {
    if (error === undefined) return;
    if (
      typeof error === 'function' &&
      !(error.prototype !== undefined && caught instanceof error) &&
      error !== ErrorCtor &&
      !P.objectIsPrototypeOf(ErrorCtor, error)
    ) {
      const res = error(caught);
      if (res !== true) {
        if (message !== undefined) {
          failAssert(caught, error, message, operator);
        }
        const fnName = error.name ? `"${error.name}" ` : '';
        const caughtStr =
          caught instanceof ErrorCtor
            ? `${caught.name || 'Error'}: ${caught.message || ''}`
            : getUtil().inspect(caught);
        const msg =
          `The ${fnName}validation function is expected to return "true". ` +
          `Received ${getUtil().inspect(res)}\n\nCaught error:\n\n${caughtStr}`;
        throw new AssertionError({ actual: caught, expected: error, message: msg, operator });
      }
      return;
    }
    if (!matchesError(caught, error)) {
      failAssert(caught, error, message, operator);
    }
  }

  async function rejects(asyncFn, error, message) {
    if (typeof error === 'string') {
      message = error;
      error = undefined;
    }
    let threw = false;
    let caught;
    if (typeof asyncFn === 'function') {
      const ret = asyncFn();
      if (!isValidThenable(ret)) {
        throw createNodeError(
          'ERR_INVALID_RETURN_VALUE',
          `Expected instance of Promise to be returned from the "promiseFn" function but got ${formatReturnValueActual(ret)}.`,
          TypeErrorCtor,
        );
      }
      try {
        await ret;
      } catch (e) {
        threw = true;
        caught = e;
      }
    } else if (isValidThenable(asyncFn)) {
      try {
        await asyncFn;
      } catch (e) {
        threw = true;
        caught = e;
      }
    } else {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        `The "promiseFn" argument must be of type function or an instance of Promise.${P.formatReceived(asyncFn)}`,
        TypeErrorCtor,
      );
    }
    if (!threw) {
      const missingMsg =
        message !== undefined
          ? message
          : typeof error === 'function' && error.name
            ? `Missing expected rejection (${error.name}).`
            : 'Missing expected rejection.';
      throw new AssertionError({
        actual: undefined,
        expected: error,
        message: missingMsg,
        operator: 'rejects',
      });
    }
    validateExpectedError(caught, error, message, 'rejects');
  }

  async function doesNotReject(asyncFn, error, message) {
    if (typeof error === 'string') {
      message = error;
      error = undefined;
    }
    let promise;
    if (typeof asyncFn === 'function') {
      promise = asyncFn();
      if (!isValidThenable(promise)) {
        throw createNodeError(
          'ERR_INVALID_RETURN_VALUE',
          `Expected instance of Promise to be returned from the "promiseFn" function but got ${formatReturnValueActual(promise)}.`,
          TypeErrorCtor,
        );
      }
    } else if (isValidThenable(asyncFn)) {
      promise = asyncFn;
    } else {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        `The "promiseFn" argument must be of type function or an instance of Promise.${P.formatReceived(asyncFn)}`,
        TypeErrorCtor,
      );
    }
    try {
      await promise;
    } catch (e) {
      if (error === undefined || matchesError(e, error)) {
        const unwantedMsg =
          message !== undefined
            ? message
            : e && typeof e === 'object' && typeof e.message === 'string' && e.message.length > 0
              ? `Got unwanted rejection.\nActual message: "${e.message}"`
              : 'Got unwanted rejection.';
        throw new AssertionError({
          actual: e,
          expected: undefined,
          message: unwantedMsg,
          operator: 'doesNotReject',
        });
      }
      throw e;
    }
  }

  function fail(message) {
    if (message instanceof ErrorCtor) throw message;
    throw new AssertionError({
      message: message === undefined ? 'Failed' : message,
      operator: 'fail',
    });
  }

  function ifError(err) {
    if (err !== null && err !== undefined) {
      throw err instanceof ErrorCtor
        ? err
        : new AssertionError({ actual: err, expected: null, operator: 'ifError' });
    }
  }

  function match(string, regexp, message) {
    if (!(regexp instanceof RegExpCtor)) {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        'The "regexp" argument must be an instance of RegExp.',
        TypeErrorCtor,
      );
    }
    if (typeof string !== 'string' || !regexpTest(regexp, string)) {
      failAssert(string, regexp, message, 'match');
    }
  }

  function doesNotMatch(string, regexp, message) {
    if (!(regexp instanceof RegExpCtor)) {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        'The "regexp" argument must be an instance of RegExp.',
        TypeErrorCtor,
      );
    }
    if (typeof string === 'string' && regexpTest(regexp, string)) {
      failAssert(string, regexp, message, 'doesNotMatch');
    }
  }

  // ---- assert.CallTracker ----
  function noop() {}

  class CallTracker {
    constructor() {
      this._callChecks = [];
      this._tracked = new P.Map();
    }

    calls(fn = noop, exact = 1) {
      if (
        globalsState &&
        typeof globalsState.isInProcessExit === 'function' &&
        globalsState.isInProcessExit()
      ) {
        throw createNodeError(
          'ERR_UNAVAILABLE_DURING_EXIT',
          'Cannot call CallTracker.calls() during process exit',
        );
      }
      if (typeof fn === 'number') {
        exact = fn;
        fn = noop;
      } else if (fn === undefined) {
        fn = noop;
      }
      if (typeof fn !== 'function') {
        throw P.invalidArgType('fn', 'Function', fn);
      }
      if (typeof exact !== 'number') {
        throw P.invalidArgType('exact', 'number', exact);
      }
      if (!numberIsInteger(exact) || exact < 1) {
        throw createNodeError(
          'ERR_OUT_OF_RANGE',
          `The value of "exact" is out of range. It must be an integer >= 1. Received ${exact}`,
          RangeErrorCtor,
        );
      }
      const entry = {
        exact,
        actual: 0,
        name: fn.name || 'noop',
        stack: new ErrorCtor(),
        calls: [],
      };
      P.arrayPush(this._callChecks, entry);
      // Wrap in an array literal so esbuild does not inject __name() via
      // Object.defineProperty(fn, "name", { value, configurable }), which
      // would collide with a polluted Object.prototype.get accessor.
      const wrapper = [
        function (...args) {
          entry.actual++;
          P.arrayPush(entry.calls, { thisArg: this, arguments: args });
          return reflectApply(fn, this, args);
        },
      ][0];
      const ownKeys = reflectOwnKeys(fn);
      if (!objectHasOwn(fn, 'length')) {
        delete wrapper.length;
      }
      for (let i = 0; i < ownKeys.length; i++) {
        const key = ownKeys[i];
        if (key === 'prototype') continue;
        const desc = objectGetOwnPropertyDescriptor(fn, key);
        if (desc) {
          const safeDesc = { __proto__: null };
          if (objectHasOwn(desc, 'value')) {
            safeDesc.value = desc.value;
            safeDesc.writable = Boolean(desc.writable);
          } else {
            safeDesc.get = desc.get;
            safeDesc.set = desc.set;
          }
          safeDesc.enumerable = Boolean(desc.enumerable);
          safeDesc.configurable = Boolean(desc.configurable);
          try {
            objectDefineProperty(wrapper, key, safeDesc);
          } catch {
            // ignore non-configurable function properties
          }
        }
      }
      P.mapSet(this._tracked, wrapper, entry);
      return wrapper;
    }

    getCalls(fn) {
      if (typeof fn !== 'function' || !P.mapHas(this._tracked, fn)) {
        throw createNodeError(
          'ERR_INVALID_ARG_VALUE',
          `The argument 'fn' must be a tracked function.`,
          TypeErrorCtor,
        );
      }
      const entry = P.mapGet(this._tracked, fn);
      return P.arraySlice(entry.calls);
    }

    reset(fn) {
      if (fn !== undefined) {
        if (typeof fn !== 'function' || !P.mapHas(this._tracked, fn)) {
          throw createNodeError(
            'ERR_INVALID_ARG_VALUE',
            `The argument 'fn' must be a tracked function.`,
            TypeErrorCtor,
          );
        }
        const entry = P.mapGet(this._tracked, fn);
        entry.actual = 0;
        entry.calls = [];
        return;
      }
      for (let i = 0; i < this._callChecks.length; i++) {
        this._callChecks[i].actual = 0;
        this._callChecks[i].calls = [];
      }
    }

    report() {
      const errors = [];
      for (let i = 0; i < this._callChecks.length; i++) {
        const e = this._callChecks[i];
        if (e.actual !== e.exact) {
          const message = `Expected the ${e.name} function to be executed ${e.exact} time(s) but was executed ${e.actual} time(s).`;
          P.arrayPush(errors, {
            message,
            actual: e.actual,
            expected: e.exact,
            operator: e.name,
            stack: e.stack,
          });
        }
      }
      return errors;
    }

    verify() {
      const errors = this.report();
      if (errors.length === 0) return;
      if (errors.length === 1) {
        const e = errors[0];
        throw new AssertionError({
          message: e.message,
          actual: e.actual,
          expected: e.expected,
          operator: e.operator,
        });
      }
      const err = new AssertionError({
        message: 'Functions were not called the expected number of times',
        operator: 'CallTracker.verify',
      });
      for (let i = 0; i < errors.length; i++) {
        err[`message ${i}`] = errors[i].message;
        err[`actual ${i}`] = errors[i].actual;
        err[`expected ${i}`] = errors[i].expected;
        err[`operator ${i}`] = errors[i].operator;
        err[`stack trace ${i}`] = errors[i].stack;
      }
      throw err;
    }
  }

  const assertFn = function assert(value, message) {
    ok(value, message);
  };
  const strictFn = function strictAssert(value, message) {
    ok(value, message);
  };

  P.objectAssign(strictFn, {
    AssertionError,
    CallTracker,
    ok,
    equal: strictEqual,
    notEqual: notStrictEqual,
    strictEqual,
    notStrictEqual,
    deepEqual: deepStrictEqual,
    notDeepEqual: notDeepStrictEqual,
    deepStrictEqual,
    notDeepStrictEqual,
    throws,
    doesNotThrow,
    rejects,
    doesNotReject,
    fail,
    ifError,
    match,
    doesNotMatch,
  });
  strictFn.strict = strictFn;

  P.objectAssign(assertFn, {
    AssertionError,
    CallTracker,
    ok,
    equal,
    notEqual,
    strictEqual,
    notStrictEqual,
    deepEqual,
    notDeepEqual,
    deepStrictEqual,
    notDeepStrictEqual,
    throws,
    doesNotThrow,
    rejects,
    doesNotReject,
    fail,
    ifError,
    match,
    doesNotMatch,
    strict: strictFn,
  });

  const assertModule = {
    default: assertFn,
    AssertionError,
    CallTracker,
    ok,
    equal,
    notEqual,
    strictEqual,
    notStrictEqual,
    deepEqual,
    notDeepEqual,
    deepStrictEqual,
    notDeepStrictEqual,
    throws,
    doesNotThrow,
    rejects,
    doesNotReject,
    fail,
    ifError,
    match,
    doesNotMatch,
    strict: strictFn,
  };

  const assertStrictModule = {
    default: strictFn,
    AssertionError,
    CallTracker,
    ok,
    equal: strictEqual,
    notEqual: notStrictEqual,
    strictEqual,
    notStrictEqual,
    deepEqual: deepStrictEqual,
    notDeepEqual: notDeepStrictEqual,
    deepStrictEqual,
    notDeepStrictEqual,
    throws,
    doesNotThrow,
    rejects,
    doesNotReject,
    fail,
    ifError,
    match,
    doesNotMatch,
    strict: strictFn,
  };

  // ---- node:string_decoder (Node.js UTF-8 / UTF-16LE / Base64 state machine) ----
  function normalizeDecoderEncoding(enc) {
    if (enc === undefined || enc === null || enc === '') return 'utf8';
    if (typeof enc !== 'string') {
      throw createNodeError('ERR_UNKNOWN_ENCODING', `Unknown encoding: ${enc}`, TypeErrorCtor);
    }
    const low = stringToLowerCase(enc);
    if (low === 'utf8' || low === 'utf-8') return 'utf8';
    if (low === 'utf16le' || low === 'utf-16le' || low === 'ucs2' || low === 'ucs-2')
      return 'utf16le';
    if (low === 'base64') return 'base64';
    if (low === 'base64url') return 'base64url';
    if (low === 'latin1' || low === 'binary') return 'latin1';
    if (low === 'ascii') return 'ascii';
    if (low === 'hex') return 'hex';
    throw createNodeError('ERR_UNKNOWN_ENCODING', `Unknown encoding: ${enc}`, TypeErrorCtor);
  }

  function utf8CheckByte(byte) {
    if (byte <= 0x7f) return 0;
    if (byte >> 5 === 0x06) return 2;
    if (byte >> 4 === 0x0e) return 3;
    if (byte >> 3 === 0x1e) return 4;
    return byte >> 6 === 0x02 ? -1 : 0;
  }

  function StringDecoder(encoding) {
    if (this === undefined || this === null || this === globalThis) {
      return new StringDecoder(encoding);
    }
    this.encoding = normalizeDecoderEncoding(encoding);
    this.lastChar = Buffer.alloc(4);
    this.lastNeed = 0;
    this.lastTotal = 0;
    this._sdInit = true;
  }

  function assertStringDecoderThis(self) {
    if (!self || !self._sdInit) {
      throw createNodeError(
        'ERR_INVALID_THIS',
        'Value of "this" must be of type StringDecoder',
        TypeErrorCtor,
      );
    }
  }

  function coerceDecoderInput(buf) {
    if (typeof buf === 'string') return buf;
    if (Buffer.isBuffer(buf)) return buf;
    if (P.arrayBufferIsView(buf)) {
      const isDv = buf instanceof P.DataView;
      const ab = isDv ? P.dataViewBufferGet(buf) : P.typedArrayBufferGet(buf);
      const bo = isDv ? P.dataViewByteOffsetGet(buf) : P.typedArrayByteOffsetGet(buf);
      const bl = isDv ? P.dataViewByteLengthGet(buf) : P.typedArrayByteLengthGet(buf);
      return Buffer.from(ab, bo, bl);
    }
    throw createNodeError(
      'ERR_INVALID_ARG_TYPE',
      `The "buf" argument must be an instance of Buffer, TypedArray, or DataView.${P.formatReceived(buf)}`,
      TypeErrorCtor,
    );
  }

  function decodeUtf8Write(self, bytes) {
    let offset = 0;
    let prefix = '';
    if (self.lastNeed > 0) {
      while (self.lastNeed > 0 && offset < bytes.length) {
        const b = bytes[offset];
        if ((b & 0xc0) !== 0x80) {
          const filled = self.lastTotal - self.lastNeed;
          prefix += self.lastChar.toString('utf8', 0, filled);
          self.lastNeed = 0;
          self.lastTotal = 0;
          break;
        }
        self.lastChar[self.lastTotal - self.lastNeed] = b;
        self.lastNeed--;
        offset++;
      }
      if (self.lastTotal > 0 && self.lastNeed === 0) {
        prefix += self.lastChar.toString('utf8', 0, self.lastTotal);
        self.lastTotal = 0;
      } else if (self.lastNeed > 0) {
        return prefix;
      }
    }
    if (offset >= bytes.length) return prefix;

    let end = bytes.length;
    const minCheck = end - 3 > offset ? end - 3 : offset;
    for (let i = end - 1; i >= minCheck; i--) {
      const b = bytes[i];
      if ((b & 0xc0) === 0x80) continue;
      const expected = utf8CheckByte(b);
      const avail = end - i;
      if (expected > avail) {
        self.lastTotal = expected;
        self.lastNeed = expected - avail;
        self.lastChar.fill(0);
        for (let k = 0; k < avail; k++) self.lastChar[k] = bytes[i + k];
        end = i;
      }
      break;
    }
    if (end <= offset) return prefix;
    return prefix + bytes.toString('utf8', offset, end);
  }

  StringDecoder.prototype.text = function text(buf, offset) {
    assertStringDecoderThis(this);
    const bytes = coerceDecoderInput(buf);
    if (typeof bytes === 'string') return bytes;
    const start = offset || 0;
    if (start >= bytes.length) return '';
    return this.write(bytes.subarray(start));
  };

  StringDecoder.prototype.write = function write(buf) {
    assertStringDecoderThis(this);
    const bytes = coerceDecoderInput(buf);
    if (typeof bytes === 'string') return bytes;
    if (bytes.length === 0) return '';
    if (this.encoding === 'utf8') {
      return decodeUtf8Write(this, bytes);
    }
    if (this.encoding === 'latin1' || this.encoding === 'ascii' || this.encoding === 'hex') {
      return bytes.toString(this.encoding);
    }
    const pendingLen = this.lastTotal - this.lastNeed;
    let combined;
    if (pendingLen > 0) {
      combined = new Uint8ArrayCtor(pendingLen + bytes.length);
      for (let i = 0; i < pendingLen; i++) combined[i] = this.lastChar[i];
      typedArraySet(combined, bytes, pendingLen);
    } else {
      combined = bytes;
    }
    const mod = this.encoding === 'utf16le' ? 2 : 3;
    const rem = combined.length % mod;
    let usable = combined.length - rem;
    if (this.encoding === 'utf16le' && (rem === 0 || pendingLen > 0) && usable >= 2) {
      const lastUnit = combined[usable - 2] | (combined[usable - 1] << 8);
      if (lastUnit >= 0xd800 && lastUnit <= 0xdbff) {
        usable -= 2;
      }
    }
    const leftover = combined.length - usable;
    this.lastChar.fill(0);
    if (leftover > 0) {
      for (let i = 0; i < leftover; i++) this.lastChar[i] = combined[usable + i];
      const total = this.encoding === 'utf16le' ? (leftover >= 2 ? 4 : 2) : 3;
      this.lastTotal = total;
      this.lastNeed = total - leftover;
    } else {
      this.lastTotal = 0;
      this.lastNeed = 0;
    }
    if (usable === 0) return '';
    return Buffer.from(
      P.typedArrayBufferGet(combined),
      P.typedArrayByteOffsetGet(combined),
      usable,
    ).toString(this.encoding);
  };

  StringDecoder.prototype.end = function end(buf) {
    assertStringDecoderThis(this);
    let out = '';
    if (buf !== undefined) out += this.write(buf);
    const pendingLen = this.lastTotal - this.lastNeed;
    if (pendingLen > 0) {
      const tail = Buffer.from(this.lastChar.subarray(0, pendingLen));
      this.lastTotal = 0;
      this.lastNeed = 0;
      this.lastChar.fill(0);
      if (this.encoding === 'utf8') {
        out += tail.toString('utf8');
      } else if (this.encoding === 'base64' || this.encoding === 'base64url') {
        out += tail.toString(this.encoding);
      } else if (this.encoding === 'utf16le' && tail.length >= 2) {
        out += tail.toString('utf16le', 0, tail.length & ~1);
      }
    }
    return out;
  };

  const stringDecoderModule = {
    StringDecoder,
    default: { StringDecoder },
  };

  return {
    __proto__: null,
    'node:assert': assertModule,
    'node:assert/strict': assertStrictModule,
    'node:string_decoder': stringDecoderModule,
  };
}
