// workerlet node:crypto lazy .rodata slice (PROTO-ISO-01 & V070-DELTA-P2-1).
//
// Stream-free fast path (V070-DELTA-P2-1): Hash, Hmac, Sign, Verify, Cipheriv,
// and Decipheriv execute directly against lightweight native mbedcrypto/ed25519
// handles without eagerly loading node:stream. Native bindings return ArrayBuffers
// directly (immune to globalThis.Uint8Array mutation).

export function initNodeCryptoModule(P, native, globalsState) {
  const {
    Uint8Array: Uint8ArrayCtor,
    ArrayBuffer: ArrayBufferCtor,
    DataView: DataViewCtor,
    TypeError: TypeErrorCtor,
    RangeError: RangeErrorCtor,
    objectFreeze,
    numberIsInteger,
    arrayBufferIsView,
    typedArrayBufferGet,
    typedArrayByteOffsetGet,
    typedArrayByteLengthGet,
    dataViewBufferGet,
    dataViewByteOffsetGet,
    dataViewByteLengthGet,
    createNodeError,
    crypto: webcrypto,
  } = P;
  const { Buffer } = globalsState.bufferModule;

  function toBytes(data, encoding) {
    if (typeof data === 'string') return Buffer.from(data, encoding || 'utf8');
    if (Buffer.isBuffer(data)) return data;
    if (arrayBufferIsView(data)) {
      const ab = data instanceof DataViewCtor ? dataViewBufferGet(data) : typedArrayBufferGet(data);
      const bo =
        data instanceof DataViewCtor ? dataViewByteOffsetGet(data) : typedArrayByteOffsetGet(data);
      const bl =
        data instanceof DataViewCtor ? dataViewByteLengthGet(data) : typedArrayByteLengthGet(data);
      return new Uint8ArrayCtor(ab, bo, bl);
    }
    if (data instanceof ArrayBufferCtor) return new Uint8ArrayCtor(data);
    throw createNodeError(
      'ERR_INVALID_ARG_TYPE',
      'The "data" argument must be of type string or an instance of Buffer, TypedArray, or DataView.',
      TypeErrorCtor,
    );
  }

  function wrapArrayBuffer(ab) {
    return Buffer.from(ab);
  }

  function formatOutput(ab, encoding) {
    const buf = wrapArrayBuffer(ab);
    if (encoding === undefined || encoding === 'buffer') return buf;
    return buf.toString(encoding);
  }

  function validateNonNegInt(val, name, max = 0x7fffffff) {
    if (typeof val !== 'number' || !numberIsInteger(val) || val < 0 || val > max) {
      throw createNodeError(
        'ERR_OUT_OF_RANGE',
        `The value of "${name}" is out of range.`,
        RangeErrorCtor,
      );
    }
    return val;
  }

  // ---- Lazy stream mixin attached only if caller touches stream methods ----
  // NC-P1-5: Streaming .write()/.end() catch native errors and route them through
  // the callback and 'error' event instead of throwing synchronously out of pipeline().
  function ensureStreamMixin(obj, flushFn, writeFn) {
    if (obj._streamMixin) return obj._streamMixin;
    const { EventEmitter } = native.getBuiltinModule('node:events');
    const em = new EventEmitter();
    obj._streamMixin = {
      em,
      ended: false,
      errored: null,
      destroyed: false,
      draining: false,
      chunks: [],
      encoding: null,
      writeFn,
      flushFn,
    };
    return obj._streamMixin;
  }

  function drainBufferedChunks(st) {
    if (st.draining) return;
    st.draining = true;
    try {
      while (st.chunks.length > 0 && st.em.listenerCount('data') > 0) {
        const chunk = P.arrayShift(st.chunks);
        st.em.emit('data', chunk);
      }
    } finally {
      st.draining = false;
    }
  }

  function emitOrBuffer(st, payload) {
    if (st.chunks.length === 0 && !st.draining && st.em.listenerCount('data') > 0) {
      st.em.emit('data', payload);
    } else {
      P.arrayPush(st.chunks, payload);
      if (st.em.listenerCount('data') > 0) {
        drainBufferedChunks(st);
      }
    }
  }

  function installLazyStreamMethods(proto, writeFn, flushFn) {
    proto.on = proto.addListener = function on(ev, fn) {
      const st = ensureStreamMixin(this, flushFn, writeFn);
      st.em.on(ev, fn);
      if (ev === 'data' && st.chunks.length > 0) {
        drainBufferedChunks(st);
      }
      return this;
    };
    proto.once = function once(ev, fn) {
      const st = ensureStreamMixin(this, flushFn, writeFn);
      st.em.once(ev, fn);
      if (ev === 'data' && st.chunks.length > 0) {
        drainBufferedChunks(st);
      }
      return this;
    };
    proto.off = proto.removeListener = function removeListener(ev, fn) {
      if (this._streamMixin) this._streamMixin.em.removeListener(ev, fn);
      return this;
    };
    proto.listenerCount = function listenerCount(ev) {
      return this._streamMixin ? this._streamMixin.em.listenerCount(ev) : 0;
    };
    proto.emit = function emit(ev) {
      const em = ensureStreamMixin(this, flushFn, writeFn).em;
      return P.reflectApply(em.emit, em, arguments);
    };
    P.objectDefineProperty(proto, 'destroyed', {
      configurable: true,
      enumerable: false,
      get() {
        return !!(this._streamMixin && this._streamMixin.destroyed);
      },
    });
    P.objectDefineProperty(proto, 'readable', {
      configurable: true,
      enumerable: false,
      get() {
        return !(this._streamMixin && (this._streamMixin.destroyed || this._streamMixin.ended));
      },
    });
    P.objectDefineProperty(proto, 'writable', {
      configurable: true,
      enumerable: false,
      get() {
        return !(this._streamMixin && (this._streamMixin.destroyed || this._streamMixin.ended));
      },
    });
    proto.setEncoding = function setEncoding(enc) {
      ensureStreamMixin(this, flushFn, writeFn).encoding = enc;
      return this;
    };
    proto.destroy = function destroy(err) {
      const st = ensureStreamMixin(this, flushFn, writeFn);
      if (st.destroyed) return this;
      st.destroyed = true;
      st.chunks.length = 0;
      if (err && !st.errored) st.errored = err;
      native.enqueueNextTick(() => {
        if (err) st.em.emit('error', err);
        st.em.emit('close');
      });
      return this;
    };
    proto.write = function write(chunk, encoding, cb) {
      if (typeof encoding === 'function') {
        cb = encoding;
        encoding = undefined;
      }
      const st = ensureStreamMixin(this, flushFn, writeFn);
      if (st.destroyed) {
        const err = createNodeError(
          'ERR_STREAM_DESTROYED',
          'Cannot call write after a stream was destroyed',
        );
        if (typeof cb === 'function') cb(err);
        st.em.emit('error', err);
        return false;
      }
      if (st.ended) {
        const err = createNodeError('ERR_STREAM_WRITE_AFTER_END', 'write after end');
        if (typeof cb === 'function') cb(err);
        st.em.emit('error', err);
        return false;
      }
      try {
        const out = writeFn(this, chunk, encoding);
        if (out && out.length > 0) {
          const payload = st.encoding ? out.toString(st.encoding) : out;
          emitOrBuffer(st, payload);
        }
        if (typeof cb === 'function') cb(null);
      } catch (err) {
        st.errored = err;
        if (typeof cb === 'function') cb(err);
        st.em.emit('error', err);
        return false;
      }
      return true;
    };
    proto.end = function end(chunk, encoding, cb) {
      if (typeof chunk === 'function') {
        cb = chunk;
        chunk = undefined;
        encoding = undefined;
      } else if (typeof encoding === 'function') {
        cb = encoding;
        encoding = undefined;
      }
      const st = ensureStreamMixin(this, flushFn, writeFn);
      if (st.destroyed) {
        if (typeof cb === 'function') cb();
        return this;
      }
      if (chunk !== undefined) {
        if (!this.write(chunk, encoding) && st.errored) {
          if (typeof cb === 'function') cb(st.errored);
          return this;
        }
      }
      if (!st.ended && !st.errored) {
        st.ended = true;
        try {
          const finalOut = flushFn(this);
          if (finalOut && finalOut.length > 0) {
            const payload = st.encoding ? finalOut.toString(st.encoding) : finalOut;
            emitOrBuffer(st, payload);
          }
          st.em.emit('readable');
          st.em.emit('end');
          st.em.emit('finish');
        } catch (err) {
          st.errored = err;
          if (typeof cb === 'function') cb(err);
          st.em.emit('error', err);
          return this;
        }
      }
      if (typeof cb === 'function') cb();
      return this;
    };
    proto.read = function read() {
      const st = ensureStreamMixin(this, flushFn, writeFn);
      if (st.chunks.length === 0) return null;
      if (st.chunks.length === 1) return P.arrayShift(st.chunks);
      const all = st.chunks;
      st.chunks = [];
      return typeof all[0] === 'string' ? P.arrayJoin(all, '') : Buffer.concat(all);
    };
    proto.pipe = function pipe(dest, options) {
      const st = ensureStreamMixin(this, flushFn, writeFn);
      const shouldEnd = P.getOpt(options, 'end') !== false;
      this.on('data', (chunk) => dest.write(chunk));
      if (shouldEnd) {
        this.on('end', () => dest.end());
        if (st.ended && st.chunks.length === 0) {
          native.enqueueNextTick(() => dest.end());
        }
      }
      return dest;
    };
  }

  // ---- KeyObject ----
  class KeyObject {
    constructor(handle) {
      this._handle = handle;
    }
    get type() {
      return native.cryptoKeyType(this._handle);
    }
    get asymmetricKeyType() {
      return native.cryptoKeyAsymmetricType(this._handle);
    }
    get symmetricKeySize() {
      return native.cryptoKeySymmetricSize(this._handle);
    }
    export(options) {
      const out = native.cryptoKeyExport(this._handle, options || {});
      return out instanceof ArrayBufferCtor ? wrapArrayBuffer(out) : out;
    }
  }

  function normalizeKeyInput(key) {
    if (key instanceof KeyObject) return { handle: key._handle };
    if (typeof key === 'string') return { key: toBytes(key, 'utf8'), format: 'pem' };
    if (arrayBufferIsView(key) || key instanceof ArrayBufferCtor) {
      return { key: toBytes(key), format: 'pem' };
    }
    if (key && typeof key === 'object') {
      if (key.key instanceof KeyObject) {
        return {
          handle: key.key._handle,
          padding: key.padding,
          saltLength: key.saltLength,
          dsaEncoding: key.dsaEncoding,
        };
      }
      if (key.format === 'jwk' && key.key && typeof key.key === 'object') {
        return {
          jwkObj: key.key,
          format: 'jwk',
          type: key.type,
          padding: key.padding,
          saltLength: key.saltLength,
          dsaEncoding: key.dsaEncoding,
        };
      }
      return {
        key: toBytes(key.key, key.encoding),
        format: key.format || 'pem',
        type: key.type || '',
        passphrase: key.passphrase !== undefined ? toBytes(key.passphrase) : undefined,
        padding: key.padding,
        saltLength: key.saltLength,
        dsaEncoding: key.dsaEncoding,
      };
    }
    throw createNodeError('ERR_INVALID_ARG_TYPE', 'Invalid key argument', TypeErrorCtor);
  }

  function createSecretKey(key, encoding) {
    const bytes = toBytes(key, encoding);
    return new KeyObject(native.cryptoCreateSecretKey(bytes));
  }

  function createPublicKey(key) {
    if (key instanceof KeyObject) {
      return new KeyObject(native.cryptoCreatePublicKey({ handle: key._handle }));
    }
    return new KeyObject(native.cryptoCreatePublicKey(normalizeKeyInput(key)));
  }

  function createPrivateKey(key) {
    // NC-P1-1.2: Reject public or secret KeyObjects instead of returning them unchanged!
    if (key instanceof KeyObject) {
      if (key.type !== 'private') {
        throw createNodeError(
          'ERR_INVALID_ARG_TYPE',
          'KeyObject must be a private key',
          TypeErrorCtor,
        );
      }
      return key;
    }
    return new KeyObject(native.cryptoCreatePrivateKey(normalizeKeyInput(key)));
  }

  function validateCipherEncoding(enc) {
    if (enc === undefined || enc === 'buffer') return undefined;
    if (typeof enc !== 'string' || !Buffer.isEncoding(enc)) {
      throw createNodeError('ERR_UNKNOWN_ENCODING', `Unknown encoding: ${enc}`, TypeErrorCtor);
    }
    const low = P.stringToLowerCase(enc);
    if (low === 'utf-8') return 'utf8';
    if (low === 'utf-16le' || low === 'ucs2' || low === 'ucs-2') return 'utf16le';
    if (low === 'binary') return 'latin1';
    return low;
  }

  // ---- Hash (stream-free fast path, callable with or without `new`) ----
  function Hash(algorithm, options) {
    if (!(this instanceof Hash)) return new Hash(algorithm, options);
    if (typeof algorithm !== 'string') {
      throw P.invalidArgType('algorithm', 'string', algorithm);
    }
    const optLen = P.getOpt(options, 'outputLength');
    const outLen = optLen !== undefined ? validateNonNegInt(optLen, 'options.outputLength') : -1;
    this._handle = native.cryptoHashCreate(algorithm, outLen);
  }
  Hash.prototype.update = function update(data, inputEncoding) {
    native.cryptoHashUpdate(this._handle, toBytes(data, inputEncoding));
    return this;
  };
  Hash.prototype.digest = function digest(encoding) {
    return formatOutput(native.cryptoHashDigest(this._handle), encoding);
  };
  Hash.prototype.copy = function copy(options) {
    const optLen = P.getOpt(options, 'outputLength');
    const outLen = optLen !== undefined ? validateNonNegInt(optLen, 'options.outputLength') : -1;
    const clone = P.objectCreate(Hash.prototype);
    clone._handle = native.cryptoHashCopy(this._handle, outLen);
    return clone;
  };
  installLazyStreamMethods(
    Hash.prototype,
    (self, chunk, enc) => {
      self.update(chunk, enc);
      return null;
    },
    (self) => self.digest(),
  );

  function createHash(algorithm, options) {
    return new Hash(algorithm, options);
  }

  function hash(algorithm, data, outputEncoding = 'hex') {
    const h = new Hash(algorithm);
    h.update(data);
    return h.digest(outputEncoding);
  }

  // ---- Hmac (stream-free fast path, callable with or without `new`) ----
  function Hmac(algorithm, key) {
    if (!(this instanceof Hmac)) return new Hmac(algorithm, key);
    if (typeof algorithm !== 'string') {
      throw P.invalidArgType('algorithm', 'string', algorithm);
    }
    const keyBytes = key instanceof KeyObject ? key.export() : toBytes(key);
    this._handle = native.cryptoHmacCreate(algorithm, keyBytes);
  }
  Hmac.prototype.update = function update(data, inputEncoding) {
    native.cryptoHmacUpdate(this._handle, toBytes(data, inputEncoding));
    return this;
  };
  Hmac.prototype.digest = function digest(encoding) {
    return formatOutput(native.cryptoHmacDigest(this._handle), encoding);
  };
  installLazyStreamMethods(
    Hmac.prototype,
    (self, chunk, enc) => {
      self.update(chunk, enc);
      return null;
    },
    (self) => self.digest(),
  );

  function createHmac(algorithm, key) {
    return new Hmac(algorithm, key);
  }

  // ---- Cipheriv / Decipheriv ----
  function parseAuthTagLengthOpt(options) {
    const tl = P.getOpt(options, 'authTagLength');
    if (tl === undefined) return 0;
    if (typeof tl !== 'number' || !numberIsInteger(tl) || tl <= 0) {
      throw createNodeError(
        'ERR_CRYPTO_INVALID_AUTH_TAG',
        'Invalid authentication tag length',
        RangeErrorCtor,
      );
    }
    return tl;
  }

  function Cipheriv(algorithm, key, iv, options) {
    if (!(this instanceof Cipheriv)) return new Cipheriv(algorithm, key, iv, options);
    const keyBytes = key instanceof KeyObject ? key.export() : toBytes(key);
    const ivBytes = iv === null || iv === undefined ? new Uint8ArrayCtor(0) : toBytes(iv);
    const authTagLength = parseAuthTagLengthOpt(options);
    this._handle = native.cryptoCipherCreate(algorithm, keyBytes, ivBytes, true, authTagLength);
    this._outEncoding = undefined;
  }
  Cipheriv.prototype.setAAD = function setAAD(buffer, options) {
    const optLen = P.getOpt(options, 'plaintextLength');
    const plaintextLen = typeof optLen === 'number' ? optLen : -1;
    native.cryptoCipherSetAAD(this._handle, toBytes(buffer), plaintextLen);
    return this;
  };
  Cipheriv.prototype.setAutoPadding = function setAutoPadding(autoPadding = true) {
    native.cryptoCipherSetAutoPadding(this._handle, !!autoPadding);
    return this;
  };
  Cipheriv.prototype.update = function update(data, inputEncoding, outputEncoding) {
    const normOut = validateCipherEncoding(outputEncoding);
    if (normOut !== undefined) {
      if (this._outEncoding !== undefined && this._outEncoding !== normOut) {
        throw createNodeError('ERR_CRYPTO_INVALID_STATE', 'Cannot change encoding', P.Error);
      }
      this._outEncoding = normOut;
    }
    const out = native.cryptoCipherUpdate(this._handle, toBytes(data, inputEncoding));
    return formatOutput(out, outputEncoding);
  };
  Cipheriv.prototype.final = function final(outputEncoding) {
    const normOut = validateCipherEncoding(outputEncoding);
    if (normOut !== undefined && this._outEncoding !== undefined && this._outEncoding !== normOut) {
      throw createNodeError('ERR_CRYPTO_INVALID_STATE', 'Cannot change encoding', P.Error);
    }
    const out = native.cryptoCipherFinal(this._handle);
    return formatOutput(out, outputEncoding);
  };
  Cipheriv.prototype.getAuthTag = function getAuthTag() {
    return wrapArrayBuffer(native.cryptoCipherGetAuthTag(this._handle));
  };
  installLazyStreamMethods(
    Cipheriv.prototype,
    (self, chunk, enc) => self.update(chunk, enc),
    (self) => self.final(),
  );

  function Decipheriv(algorithm, key, iv, options) {
    if (!(this instanceof Decipheriv)) return new Decipheriv(algorithm, key, iv, options);
    const keyBytes = key instanceof KeyObject ? key.export() : toBytes(key);
    const ivBytes = iv === null || iv === undefined ? new Uint8ArrayCtor(0) : toBytes(iv);
    const authTagLength = parseAuthTagLengthOpt(options);
    this._handle = native.cryptoCipherCreate(algorithm, keyBytes, ivBytes, false, authTagLength);
    this._outEncoding = undefined;
  }
  Decipheriv.prototype.setAAD = function setAAD(buffer, options) {
    const optLen = P.getOpt(options, 'plaintextLength');
    const plaintextLen = typeof optLen === 'number' ? optLen : -1;
    native.cryptoCipherSetAAD(this._handle, toBytes(buffer), plaintextLen);
    return this;
  };
  Decipheriv.prototype.setAuthTag = function setAuthTag(buffer, encoding) {
    native.cryptoCipherSetAuthTag(this._handle, toBytes(buffer, encoding));
    return this;
  };
  Decipheriv.prototype.setAutoPadding = function setAutoPadding(autoPadding = true) {
    native.cryptoCipherSetAutoPadding(this._handle, !!autoPadding);
    return this;
  };
  Decipheriv.prototype.update = function update(data, inputEncoding, outputEncoding) {
    const normOut = validateCipherEncoding(outputEncoding);
    if (normOut !== undefined) {
      if (this._outEncoding !== undefined && this._outEncoding !== normOut) {
        throw createNodeError('ERR_CRYPTO_INVALID_STATE', 'Cannot change encoding', P.Error);
      }
      this._outEncoding = normOut;
    }
    const out = native.cryptoCipherUpdate(this._handle, toBytes(data, inputEncoding));
    return formatOutput(out, outputEncoding);
  };
  Decipheriv.prototype.final = function final(outputEncoding) {
    const normOut = validateCipherEncoding(outputEncoding);
    if (normOut !== undefined && this._outEncoding !== undefined && this._outEncoding !== normOut) {
      throw createNodeError('ERR_CRYPTO_INVALID_STATE', 'Cannot change encoding', P.Error);
    }
    const out = native.cryptoCipherFinal(this._handle);
    return formatOutput(out, outputEncoding);
  };
  installLazyStreamMethods(
    Decipheriv.prototype,
    (self, chunk, enc) => self.update(chunk, enc),
    (self) => self.final(),
  );

  function createCipheriv(algorithm, key, iv, options) {
    return new Cipheriv(algorithm, key, iv, options);
  }

  function createDecipheriv(algorithm, key, iv, options) {
    return new Decipheriv(algorithm, key, iv, options);
  }

  // ---- Sign / Verify (stream-free fast path + one-shot) ----
  class Sign {
    constructor(algorithm) {
      this._algorithm = algorithm;
      this._chunks = [];
    }
    update(data, inputEncoding) {
      P.arrayPush(this._chunks, toBytes(data, inputEncoding));
      return this;
    }
    sign(privateKey, outputEncoding) {
      const data = this._chunks.length === 1 ? this._chunks[0] : Buffer.concat(this._chunks);
      const sig = native.cryptoSign(this._algorithm, data, normalizeKeyInput(privateKey));
      return formatOutput(sig, outputEncoding);
    }
  }
  installLazyStreamMethods(
    Sign.prototype,
    (self, chunk, enc) => {
      self.update(chunk, enc);
      return null;
    },
    () => null,
  );

  class Verify {
    constructor(algorithm) {
      this._algorithm = algorithm;
      this._chunks = [];
    }
    update(data, inputEncoding) {
      P.arrayPush(this._chunks, toBytes(data, inputEncoding));
      return this;
    }
    verify(publicKey, signature, signatureEncoding) {
      const data = this._chunks.length === 1 ? this._chunks[0] : Buffer.concat(this._chunks);
      const sigBytes = toBytes(signature, signatureEncoding);
      return native.cryptoVerify(this._algorithm, data, normalizeKeyInput(publicKey), sigBytes);
    }
  }
  installLazyStreamMethods(
    Verify.prototype,
    (self, chunk, enc) => {
      self.update(chunk, enc);
      return null;
    },
    () => null,
  );

  function createSign(algorithm) {
    return new Sign(algorithm);
  }

  function createVerify(algorithm) {
    return new Verify(algorithm);
  }

  function sign(algorithm, data, key, callback) {
    const out = wrapArrayBuffer(
      native.cryptoSign(algorithm || '', toBytes(data), normalizeKeyInput(key)),
    );
    if (typeof callback === 'function') {
      native.enqueueNextTick(() => callback(null, out));
      return;
    }
    return out;
  }

  function verify(algorithm, data, key, signature, callback) {
    const ok = native.cryptoVerify(
      algorithm || '',
      toBytes(data),
      normalizeKeyInput(key),
      toBytes(signature),
    );
    if (typeof callback === 'function') {
      native.enqueueNextTick(() => callback(null, ok));
      return;
    }
    return ok;
  }

  // ---- Random & timingSafeEqual (NC-P1-1.3: strict NaN/non-integer checks) ----
  function randomBytes(size, callback) {
    validateNonNegInt(size, 'size');
    const buf = wrapArrayBuffer(native.cryptoRandomBytes(size));
    if (typeof callback === 'function') {
      native.enqueueNextTick(() => callback(null, buf));
      return;
    }
    return buf;
  }

  function randomFillSync(buffer, offset = 0, size) {
    if (!arrayBufferIsView(buffer)) {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        'The "buffer" argument must be an instance of Buffer or TypedArray.',
        TypeErrorCtor,
      );
    }
    const total =
      buffer instanceof DataViewCtor
        ? dataViewByteLengthGet(buffer)
        : typedArrayByteLengthGet(buffer);
    const bpe = buffer.BYTES_PER_ELEMENT || 1;
    const maxElems = total / bpe;
    if (typeof offset !== 'number' || !numberIsInteger(offset) || offset < 0 || offset > maxElems) {
      throw createNodeError(
        'ERR_OUT_OF_RANGE',
        'The value of "offset" is out of range.',
        RangeErrorCtor,
      );
    }
    const byteOff = offset * bpe;
    let byteLen;
    if (size === undefined) {
      byteLen = total - byteOff;
    } else {
      if (
        typeof size !== 'number' ||
        !numberIsInteger(size) ||
        size < 0 ||
        offset + size > maxElems
      ) {
        throw createNodeError(
          'ERR_OUT_OF_RANGE',
          'The value of "size" is out of range.',
          RangeErrorCtor,
        );
      }
      byteLen = size * bpe;
    }
    const ab = native.cryptoRandomBytes(byteLen);
    const bytes = new Uint8ArrayCtor(ab);
    const dst = new Uint8ArrayCtor(
      buffer instanceof DataViewCtor ? dataViewBufferGet(buffer) : typedArrayBufferGet(buffer),
      (buffer instanceof DataViewCtor
        ? dataViewByteOffsetGet(buffer)
        : typedArrayByteOffsetGet(buffer)) + byteOff,
      byteLen,
    );
    P.typedArraySet(dst, bytes, 0);
    return buffer;
  }

  function randomFill(buffer, offset, size, callback) {
    if (typeof offset === 'function') {
      callback = offset;
      offset = 0;
      size = undefined;
    } else if (typeof size === 'function') {
      callback = size;
      size = undefined;
    }
    if (typeof callback !== 'function') {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        'The "callback" argument must be of type function.',
        TypeErrorCtor,
      );
    }
    try {
      const res = randomFillSync(buffer, offset, size);
      native.enqueueNextTick(() => callback(null, res));
    } catch (err) {
      native.enqueueNextTick(() => callback(err));
    }
  }

  function randomInt(min, max, callback) {
    if (typeof max === 'function') {
      callback = max;
      max = min;
      min = 0;
    } else if (max === undefined) {
      max = min;
      min = 0;
    }
    if (
      !P.numberIsSafeInteger(min) ||
      !P.numberIsSafeInteger(max) ||
      max <= min ||
      max - min > 281474976710655
    ) {
      throw createNodeError('ERR_OUT_OF_RANGE', 'Invalid randomInt range', RangeErrorCtor);
    }
    const val = native.cryptoRandomInt(min, max);
    if (typeof callback === 'function') {
      native.enqueueNextTick(() => callback(null, val));
      return;
    }
    return val;
  }

  function randomUUID(options) {
    if (options !== undefined) {
      if (options === null || typeof options !== 'object') {
        throw P.invalidArgType('options', 'Object', options);
      }
      const disableCache = P.getOpt(options, 'disableEntropyCache');
      if (disableCache !== undefined && typeof disableCache !== 'boolean') {
        throw P.invalidArgType('options.disableEntropyCache', 'boolean', disableCache);
      }
    }
    return webcrypto.randomUUID();
  }

  function getRandomValues(typedArray) {
    return webcrypto.getRandomValues(typedArray);
  }

  function timingSafeEqual(a, b) {
    if (!arrayBufferIsView(a) || !arrayBufferIsView(b)) {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        'Arguments must be Buffer, TypedArray, or DataView.',
        TypeErrorCtor,
      );
    }
    const ba = toBytes(a);
    const bb = toBytes(b);
    if (ba.byteLength !== bb.byteLength) {
      throw createNodeError(
        'ERR_CRYPTO_TIMING_SAFE_EQUAL_LENGTH',
        'Input buffers must have the same byte length',
        RangeErrorCtor,
      );
    }
    return native.cryptoTimingSafeEqual(ba, bb);
  }

  // ---- KDFs (CRYPTO-QUOTA-01 + NC-P1-1.3 strict integer checks) ----
  function pbkdf2Sync(password, salt, iterations, keylen, digest) {
    const iter = validateNonNegInt(iterations, 'iterations');
    const klen = validateNonNegInt(keylen, 'keylen');
    return wrapArrayBuffer(
      native.cryptoPbkdf2Sync(toBytes(password), toBytes(salt), iter, klen, P.String(digest)),
    );
  }

  function pbkdf2(password, salt, iterations, keylen, digest, callback) {
    if (typeof callback !== 'function') {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        'The "callback" argument must be of type function.',
        TypeErrorCtor,
      );
    }
    const iter = validateNonNegInt(iterations, 'iterations');
    const klen = validateNonNegInt(keylen, 'keylen');
    native.cryptoPbkdf2Async(
      toBytes(password),
      toBytes(salt),
      iter,
      klen,
      P.String(digest),
      (err, out) => {
        if (err) return callback(err);
        callback(null, wrapArrayBuffer(out));
      },
    );
  }

  function parseScryptOpts(options) {
    const optN = P.getOpt(options, 'N');
    const optCost = P.getOpt(options, 'cost');
    const optR = P.getOpt(options, 'r');
    const optBlockSize = P.getOpt(options, 'blockSize');
    const optP = P.getOpt(options, 'p');
    const optParallel = P.getOpt(options, 'parallelization');
    const optMaxmem = P.getOpt(options, 'maxmem');
    const N = optN !== undefined ? optN : optCost !== undefined ? optCost : 16384;
    const r = optR !== undefined ? optR : optBlockSize !== undefined ? optBlockSize : 8;
    const p = optP !== undefined ? optP : optParallel !== undefined ? optParallel : 1;
    const maxmem = optMaxmem !== undefined ? optMaxmem : 32 * 1024 * 1024;
    validateNonNegInt(N, 'N', 0x7fffffff);
    validateNonNegInt(r, 'r', 0x7fffffff);
    validateNonNegInt(p, 'p', 0x7fffffff);
    validateNonNegInt(maxmem, 'maxmem', 0x7fffffff);
    return { N, r, p, maxmem };
  }

  function scryptSync(password, salt, keylen, options) {
    const klen = validateNonNegInt(keylen, 'keylen');
    const opts = parseScryptOpts(options);
    return wrapArrayBuffer(
      native.cryptoScryptSync(
        toBytes(password),
        toBytes(salt),
        klen,
        opts.N,
        opts.r,
        opts.p,
        opts.maxmem,
      ),
    );
  }

  function scrypt(password, salt, keylen, options, callback) {
    if (typeof options === 'function') {
      callback = options;
      options = undefined;
    }
    if (typeof callback !== 'function') {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        'The "callback" argument must be of type function.',
        TypeErrorCtor,
      );
    }
    const klen = validateNonNegInt(keylen, 'keylen');
    const opts = parseScryptOpts(options);
    native.cryptoScryptAsync(
      toBytes(password),
      toBytes(salt),
      klen,
      opts.N,
      opts.r,
      opts.p,
      opts.maxmem,
      (err, out) => {
        if (err) return callback(err);
        callback(null, wrapArrayBuffer(out));
      },
    );
  }

  function hkdfSync(digest, ikm, salt, info, keylen) {
    const klen = validateNonNegInt(keylen, 'keylen');
    const ikmBytes = ikm instanceof KeyObject ? ikm.export() : toBytes(ikm);
    // Native already returns a fresh ArrayBuffer directly (immune to TypedArray.prototype.buffer / ArrayBuffer.prototype.slice)
    return native.cryptoHkdfSync(P.String(digest), ikmBytes, toBytes(salt), toBytes(info), klen);
  }

  function hkdf(digest, ikm, salt, info, keylen, callback) {
    if (typeof callback !== 'function') {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        'The "callback" argument must be of type function.',
        TypeErrorCtor,
      );
    }
    const klen = validateNonNegInt(keylen, 'keylen');
    const ikmBytes = ikm instanceof KeyObject ? ikm.export() : toBytes(ikm);
    native.cryptoHkdfAsync(
      P.String(digest),
      ikmBytes,
      toBytes(salt),
      toBytes(info),
      klen,
      (err, out) => {
        if (err) return callback(err);
        callback(null, out);
      },
    );
  }

  // ---- Explicitly pruned operations (fail-closed) ----
  function unsupportedCrypto(name) {
    return function unsupportedCryptoFn() {
      throw createNodeError(
        'ERR_UNSUPPORTED_OPERATION',
        `crypto.${name} is not supported in workerlet`,
      );
    };
  }

  const constants = objectFreeze({
    RSA_PKCS1_PADDING: 1,
    RSA_NO_PADDING: 3,
    RSA_PKCS1_OAEP_PADDING: 4,
    RSA_PKCS1_PSS_PADDING: 6,
    RSA_PSS_SALTLEN_DIGEST: -1,
    RSA_PSS_SALTLEN_MAX_SIGN: -2,
    RSA_PSS_SALTLEN_AUTO: -2,
    POINT_CONVERSION_COMPRESSED: 2,
    POINT_CONVERSION_UNCOMPRESSED: 4,
  });

  const cryptoModule = {
    constants,
    webcrypto,
    subtle: webcrypto ? webcrypto.subtle : undefined,
    Hash,
    Hmac,
    Cipheriv,
    Decipheriv,
    Sign,
    Verify,
    KeyObject,
    createHash,
    hash,
    createHmac,
    createCipheriv,
    createDecipheriv,
    createSecretKey,
    createPublicKey,
    createPrivateKey,
    createSign,
    createVerify,
    sign,
    verify,
    randomBytes,
    randomFillSync,
    randomFill,
    randomInt,
    randomUUID,
    getRandomValues,
    timingSafeEqual,
    pbkdf2Sync,
    pbkdf2,
    scryptSync,
    scrypt,
    hkdfSync,
    hkdf,
    getHashes: () => native.cryptoGetHashes(),
    getCiphers: () => native.cryptoGetCiphers(),
    generateKeyPair: unsupportedCrypto('generateKeyPair'),
    generateKeyPairSync: unsupportedCrypto('generateKeyPairSync'),
    createDiffieHellman: unsupportedCrypto('createDiffieHellman'),
    createDiffieHellmanGroup: unsupportedCrypto('createDiffieHellmanGroup'),
    getDiffieHellman: unsupportedCrypto('getDiffieHellman'),
    createECDH: unsupportedCrypto('createECDH'),
    publicEncrypt: unsupportedCrypto('publicEncrypt'),
    privateDecrypt: unsupportedCrypto('privateDecrypt'),
    privateEncrypt: unsupportedCrypto('privateEncrypt'),
    publicDecrypt: unsupportedCrypto('publicDecrypt'),
    Certificate: unsupportedCrypto('Certificate'),
    X509Certificate: unsupportedCrypto('X509Certificate'),
    getFips: unsupportedCrypto('getFips'),
    setFips: unsupportedCrypto('setFips'),
  };
  cryptoModule.default = cryptoModule;
  return cryptoModule;
}
