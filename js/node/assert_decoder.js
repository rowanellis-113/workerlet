// workerlet node:assert, node:assert/strict, and node:string_decoder (PROTO-ISO-01).

export function createAssertAndDecoderModules(P, utilModule, bufferModule) {
  const {
    Error: ErrorCtor,
    TypeError: TypeErrorCtor,
    RegExp: RegExpCtor,
    Promise: PromiseCtor,
    Uint8Array: Uint8ArrayCtor,
    objectIs,
    objectSetPrototypeOf,
    typedArraySubarray,
    typedArraySet,
    textDecoderDecode,
    TextDecoder: TextDecoderCtor,
    stringToLowerCase,
    regexpTest,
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
          : `${utilModule.inspect(actual)} ${operator || '=='} ${utilModule.inspect(expected)}`;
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
    if (!utilModule._deepEqual(actual, expected, false)) {
      failAssert(actual, expected, message, 'deepEqual');
    }
  }

  function notDeepEqual(actual, expected, message) {
    if (utilModule._deepEqual(actual, expected, false)) {
      failAssert(actual, expected, message, 'notDeepEqual');
    }
  }

  function deepStrictEqual(actual, expected, message) {
    if (!utilModule.isDeepStrictEqual(actual, expected)) {
      failAssert(actual, expected, message, 'deepStrictEqual');
    }
  }

  function notDeepStrictEqual(actual, expected, message) {
    if (utilModule.isDeepStrictEqual(actual, expected)) {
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
        } else if (!utilModule.isDeepStrictEqual(err[k], exp)) {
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

  async function rejects(asyncFn, error, message) {
    if (typeof error === 'string') {
      message = error;
      error = undefined;
    }
    let threw = false;
    let caught;
    if (typeof asyncFn === 'function') {
      let ret;
      try {
        ret = asyncFn();
      } catch (e) {
        threw = true;
        caught = e;
      }
      if (!threw) {
        if (!isValidThenable(ret)) {
          throw createNodeError(
            'ERR_INVALID_RETURN_VALUE',
            `Expected instance of Promise to be returned from the "promiseFn" function but got ${ret === null ? 'null' : typeof ret === 'undefined' ? 'undefined' : typeof ret}.`,
            TypeErrorCtor,
          );
        }
        try {
          await ret;
        } catch (e) {
          threw = true;
          caught = e;
        }
      }
    } else if (isValidThenable(asyncFn)) {
      try {
        await asyncFn;
      } catch (e) {
        threw = true;
        caught = e;
      }
    } else {
      throw P.invalidArgType('asyncFn', 'Function or Promise', asyncFn);
    }
    if (!threw) failAssert(undefined, error, message || 'Missing expected rejection.', 'rejects');
    if (error !== undefined && !matchesError(caught, error)) {
      failAssert(
        caught,
        error,
        message || 'The rejection did not match expected criteria.',
        'rejects',
      );
    }
  }

  async function doesNotReject(asyncFn, error, message) {
    if (typeof error === 'string') {
      message = error;
      error = undefined;
    }
    let promise;
    if (typeof asyncFn === 'function') {
      try {
        promise = asyncFn();
      } catch (e) {
        if (error === undefined || matchesError(e, error)) {
          failAssert(e, undefined, message || `Got unwanted rejection: ${e}`, 'doesNotReject');
        }
        throw e;
      }
      if (!isValidThenable(promise)) {
        throw createNodeError(
          'ERR_INVALID_RETURN_VALUE',
          `Expected instance of Promise to be returned from the "promiseFn" function but got ${promise === null ? 'null' : typeof promise === 'undefined' ? 'undefined' : typeof promise}.`,
          TypeErrorCtor,
        );
      }
    } else if (isValidThenable(asyncFn)) {
      promise = asyncFn;
    } else {
      throw P.invalidArgType('asyncFn', 'Function or Promise', asyncFn);
    }
    try {
      await promise;
    } catch (e) {
      if (error === undefined || matchesError(e, error)) {
        failAssert(e, undefined, message || `Got unwanted rejection: ${e}`, 'doesNotReject');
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

  const assertFn = function assert(value, message) {
    ok(value, message);
  };
  const strictFn = function strictAssert(value, message) {
    ok(value, message);
  };

  P.objectAssign(strictFn, {
    AssertionError,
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

  // ---- node:string_decoder ----
  function normalizeDecoderEncoding(enc) {
    if (!enc) return 'utf8';
    const low = stringToLowerCase(P.String(enc));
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

  function StringDecoder(encoding = 'utf8') {
    if (!(this instanceof StringDecoder)) {
      return new StringDecoder(encoding);
    }
    this.encoding = normalizeDecoderEncoding(encoding);
    this._pending = new Uint8ArrayCtor(0);
    this._td = this.encoding === 'utf8' ? new TextDecoderCtor('utf-8') : null;
  }

  StringDecoder.prototype.write = function write(buf) {
    if (typeof buf === 'string') return buf;
    let bytes;
    if (Buffer.isBuffer(buf)) {
      bytes = buf;
    } else if (P.arrayBufferIsView(buf)) {
      const isDv = buf instanceof P.DataView;
      const ab = isDv ? P.dataViewBufferGet(buf) : P.typedArrayBufferGet(buf);
      const bo = isDv ? P.dataViewByteOffsetGet(buf) : P.typedArrayByteOffsetGet(buf);
      const bl = isDv ? P.dataViewByteLengthGet(buf) : P.typedArrayByteLengthGet(buf);
      bytes = Buffer.from(ab, bo, bl);
    } else {
      bytes = Buffer.from(buf);
    }
    if (bytes.length === 0) return '';
    if (this.encoding === 'utf8') {
      return textDecoderDecode(this._td, bytes, { stream: true });
    }
    if (this.encoding === 'latin1' || this.encoding === 'ascii' || this.encoding === 'hex') {
      return bytes.toString(this.encoding);
    }
    let combined;
    if (this._pending.length > 0) {
      combined = new Uint8ArrayCtor(this._pending.length + bytes.length);
      typedArraySet(combined, this._pending, 0);
      typedArraySet(combined, bytes, this._pending.length);
    } else {
      combined = bytes;
    }
    const mod = this.encoding === 'utf16le' ? 2 : 3;
    const rem = combined.length % mod;
    let usable = combined.length - rem;
    // For UTF-16LE, hold back a trailing high surrogate (0xD800..0xDBFF) so
    // astral characters split across chunks assemble without torn surrogates.
    if (this.encoding === 'utf16le' && usable >= 2) {
      const lastUnit = combined[usable - 2] | (combined[usable - 1] << 8);
      if (lastUnit >= 0xd800 && lastUnit <= 0xdbff) {
        usable -= 2;
      }
    }
    const leftover = combined.length - usable;
    this._pending =
      leftover > 0
        ? new Uint8ArrayCtor(P.safeUint8Subarray(combined, usable))
        : new Uint8ArrayCtor(0);
    if (usable === 0) return '';
    return Buffer.from(
      P.typedArrayBufferGet(combined),
      P.typedArrayByteOffsetGet(combined),
      usable,
    ).toString(this.encoding);
  };

  StringDecoder.prototype.end = function end(buf) {
    let out = '';
    if (buf !== undefined) out += this.write(buf);
    if (this.encoding === 'utf8') {
      out += textDecoderDecode(this._td, new Uint8ArrayCtor(0), { stream: false });
    } else if (this._pending.length > 0) {
      const tail = this._pending;
      this._pending = new Uint8ArrayCtor(0);
      if (this.encoding === 'base64' || this.encoding === 'base64url') {
        out += Buffer.from(
          P.typedArrayBufferGet(tail),
          P.typedArrayByteOffsetGet(tail),
          tail.byteLength,
        ).toString(this.encoding);
      } else if (this.encoding === 'utf16le' && tail.length >= 2) {
        out += Buffer.from(
          P.typedArrayBufferGet(tail),
          P.typedArrayByteOffsetGet(tail),
          tail.length & ~1,
        ).toString('utf16le');
      }
    }
    return out;
  };

  const stringDecoderModule = {
    StringDecoder,
    default: { StringDecoder },
  };

  return { assertModule, assertStrictModule, stringDecoderModule };
}
