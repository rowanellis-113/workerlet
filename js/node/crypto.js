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

  function toBytes(data, encoding, argName = 'data') {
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
      `The "${argName}" argument must be of type string or an instance of Buffer, TypedArray, or DataView.`,
      TypeErrorCtor,
    );
  }

  function emitDeprecationOnce(key, message, code) {
    const bag = native.getRequestBag(true);
    if (bag && bag[key]) return;
    if (bag) bag[key] = true;
    const proc = globalsState.processModule;
    if (proc && typeof proc.emitWarning === 'function') {
      proc.emitWarning(message, 'DeprecationWarning', code);
    }
  }

  function invokeAsyncCallback(fn, a, b, c, argc) {
    const invoke = () => {
      if (argc === 1) fn(a);
      else if (argc === 2) fn(a, b);
      else fn(a, b, c);
    };
    native.enqueueNextTick(invoke);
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
    get asymmetricKeyDetails() {
      return native.cryptoKeyAsymmetricDetails(this._handle);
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
    if (this._streamDigest !== undefined) {
      const cached = this._streamDigest;
      if (encoding === undefined || encoding === 'buffer') return Buffer.from(cached);
      const enc = typeof encoding === 'string' ? encoding : P.String(encoding);
      return cached.toString(enc);
    }
    const ab = native.cryptoHashDigest(this._handle);
    if (encoding !== undefined && encoding !== 'buffer' && typeof encoding !== 'string') {
      encoding = P.String(encoding);
    }
    return formatOutput(ab, encoding);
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
    (self) => {
      const buf = self.digest();
      self._streamDigest = buf;
      return buf;
    },
  );

  function createHash(algorithm, options) {
    return new Hash(algorithm, options);
  }

  function hash(algorithm, data, outputEncoding = 'hex') {
    let enc = 'hex';
    let opts;
    if (typeof outputEncoding === 'string') {
      enc = outputEncoding;
    } else if (outputEncoding !== undefined) {
      if (outputEncoding === null || typeof outputEncoding !== 'object') {
        throw P.invalidArgType('options', 'Object', outputEncoding);
      }
      const oe = P.getOpt(outputEncoding, 'outputEncoding');
      if (oe !== undefined) enc = oe;
      const ol = P.getOpt(outputEncoding, 'outputLength');
      if (ol !== undefined) opts = { outputLength: ol };
    }
    const h = new Hash(algorithm, opts);
    h.update(data);
    return h.digest(enc);
  }

  // ---- Hmac (stream-free fast path, callable with or without `new`) ----
  let internalHmacCtor = false;
  function Hmac(algorithm, key) {
    if (!internalHmacCtor) {
      emitDeprecationOnce('warnedDep0181', 'crypto.Hmac constructor is deprecated.', 'DEP0181');
    }
    if (!(this instanceof Hmac)) {
      const prev = internalHmacCtor;
      internalHmacCtor = true;
      try {
        return new Hmac(algorithm, key);
      } finally {
        internalHmacCtor = prev;
      }
    }
    if (typeof algorithm !== 'string') {
      throw P.invalidArgType('hmac', 'string', algorithm);
    }
    const keyBytes = key instanceof KeyObject ? key.export() : toBytes(key, undefined, 'key');
    this._handle = native.cryptoHmacCreate(algorithm, keyBytes);
  }
  Hmac.prototype.update = function update(data, inputEncoding) {
    native.cryptoHmacUpdate(this._handle, toBytes(data, inputEncoding));
    return this;
  };
  Hmac.prototype.digest = function digest(encoding) {
    if (encoding !== undefined && encoding !== 'buffer' && typeof encoding !== 'string') {
      encoding = P.String(encoding);
    }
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
    const prev = internalHmacCtor;
    internalHmacCtor = true;
    try {
      return new Hmac(algorithm, key);
    } finally {
      internalHmacCtor = prev;
    }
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
    this._isGcm =
      typeof algorithm === 'string' && P.stringEndsWith(P.stringToLowerCase(algorithm), '-gcm');
    this._explicitAuthTagLength = authTagLength > 0;
  }
  Decipheriv.prototype.setAAD = function setAAD(buffer, options) {
    const optLen = P.getOpt(options, 'plaintextLength');
    const plaintextLen = typeof optLen === 'number' ? optLen : -1;
    native.cryptoCipherSetAAD(this._handle, toBytes(buffer), plaintextLen);
    return this;
  };
  Decipheriv.prototype.setAuthTag = function setAuthTag(buffer, encoding) {
    const tagBytes = toBytes(buffer, encoding);
    if (this._isGcm && !this._explicitAuthTagLength && tagBytes.byteLength < 16) {
      emitDeprecationOnce(
        'warnedDep0182',
        'Using AES-GCM authentication tags of less than 128 bits without ' +
          'specifying the authTagLength option when initializing decryption is ' +
          'deprecated.',
        'DEP0182',
      );
    }
    native.cryptoCipherSetAuthTag(this._handle, tagBytes);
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
        if (err) return invokeAsyncCallback(callback, err, undefined, undefined, 1);
        invokeAsyncCallback(callback, null, wrapArrayBuffer(out), undefined, 2);
      },
    );
  }

  function validateScryptNumOpt(val, name, max = 0x7fffffff) {
    if (typeof val !== 'number') {
      throw P.invalidArgType(`options.${name}`, 'number', val);
    }
    if (!P.numberIsSafeInteger(val) || val < 0 || val > max) {
      throw createNodeError(
        'ERR_OUT_OF_RANGE',
        `The value of "options.${name}" is out of range.`,
        RangeErrorCtor,
      );
    }
    return val;
  }

  function validateKeylenArg(keylen) {
    if (typeof keylen !== 'number') {
      throw P.invalidArgType('keylen', 'number', keylen);
    }
    if (!numberIsInteger(keylen) || keylen < 0 || keylen > 0x7fffffff) {
      throw createNodeError(
        'ERR_OUT_OF_RANGE',
        'The value of "keylen" is out of range.',
        RangeErrorCtor,
      );
    }
    return keylen;
  }

  function parseScryptOpts(options) {
    if (options === undefined) {
      return { N: 16384, r: 8, p: 1, maxmem: 32 * 1024 * 1024 };
    }
    if (options === null || typeof options !== 'object') {
      throw P.invalidArgType('options', 'Object', options);
    }
    const optN = P.getOpt(options, 'N');
    const optCost = P.getOpt(options, 'cost');
    if (optN !== undefined && optCost !== undefined) {
      throw createNodeError(
        'ERR_INCOMPATIBLE_OPTION_PAIR',
        'Option "N" cannot be used in combination with option "cost"',
        TypeErrorCtor,
      );
    }
    const optR = P.getOpt(options, 'r');
    const optBlockSize = P.getOpt(options, 'blockSize');
    if (optR !== undefined && optBlockSize !== undefined) {
      throw createNodeError(
        'ERR_INCOMPATIBLE_OPTION_PAIR',
        'Option "r" cannot be used in combination with option "blockSize"',
        TypeErrorCtor,
      );
    }
    const optP = P.getOpt(options, 'p');
    const optParallel = P.getOpt(options, 'parallelization');
    if (optP !== undefined && optParallel !== undefined) {
      throw createNodeError(
        'ERR_INCOMPATIBLE_OPTION_PAIR',
        'Option "p" cannot be used in combination with option "parallelization"',
        TypeErrorCtor,
      );
    }
    const optMaxmem = P.getOpt(options, 'maxmem');
    const N =
      optN !== undefined
        ? validateScryptNumOpt(optN, 'N')
        : optCost !== undefined
          ? validateScryptNumOpt(optCost, 'cost')
          : 16384;
    const r =
      optR !== undefined
        ? validateScryptNumOpt(optR, 'r')
        : optBlockSize !== undefined
          ? validateScryptNumOpt(optBlockSize, 'blockSize')
          : 8;
    const p =
      optP !== undefined
        ? validateScryptNumOpt(optP, 'p')
        : optParallel !== undefined
          ? validateScryptNumOpt(optParallel, 'parallelization')
          : 1;
    const maxmem =
      optMaxmem !== undefined
        ? validateScryptNumOpt(optMaxmem, 'maxmem', P.Number.MAX_SAFE_INTEGER)
        : 32 * 1024 * 1024;
    return { N, r, p, maxmem };
  }

  function scryptSync(password, salt, keylen, options) {
    const passBytes = toBytes(password, undefined, 'password');
    const saltBytes = toBytes(salt, undefined, 'salt');
    const klen = validateKeylenArg(keylen);
    const opts = parseScryptOpts(options);
    return wrapArrayBuffer(
      native.cryptoScryptSync(passBytes, saltBytes, klen, opts.N, opts.r, opts.p, opts.maxmem),
    );
  }

  function scrypt(password, salt, keylen, options, callback) {
    if (typeof options === 'function') {
      callback = options;
      options = undefined;
    }
    const passBytes = toBytes(password, undefined, 'password');
    const saltBytes = toBytes(salt, undefined, 'salt');
    const klen = validateKeylenArg(keylen);
    const opts = parseScryptOpts(options);
    if (typeof callback !== 'function') {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        'The "callback" argument must be of type function.',
        TypeErrorCtor,
      );
    }
    native.cryptoScryptAsync(
      passBytes,
      saltBytes,
      klen,
      opts.N,
      opts.r,
      opts.p,
      opts.maxmem,
      (err, out) => {
        if (err) return invokeAsyncCallback(callback, err, undefined, undefined, 1);
        invokeAsyncCallback(callback, null, wrapArrayBuffer(out), undefined, 2);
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
        if (err) return invokeAsyncCallback(callback, err, undefined, undefined, 1);
        invokeAsyncCallback(callback, null, out, undefined, 2);
      },
    );
  }

  // ---- getCipherInfo ----
  const CIPHER_INFO_LIST = [
    { name: 'aes-128-cbc', nid: 419, blockSize: 16, ivLength: 16, keyLength: 16, mode: 'cbc' },
    { name: 'aes-192-cbc', nid: 423, blockSize: 16, ivLength: 16, keyLength: 24, mode: 'cbc' },
    { name: 'aes-256-cbc', nid: 427, blockSize: 16, ivLength: 16, keyLength: 32, mode: 'cbc' },
    { name: 'aes-128-ctr', nid: 904, ivLength: 16, keyLength: 16, mode: 'ctr' },
    { name: 'aes-192-ctr', nid: 905, ivLength: 16, keyLength: 24, mode: 'ctr' },
    { name: 'aes-256-ctr', nid: 906, ivLength: 16, keyLength: 32, mode: 'ctr' },
    { name: 'aes-128-ecb', nid: 418, blockSize: 16, keyLength: 16, mode: 'ecb' },
    { name: 'aes-192-ecb', nid: 422, blockSize: 16, keyLength: 24, mode: 'ecb' },
    { name: 'aes-256-ecb', nid: 426, blockSize: 16, keyLength: 32, mode: 'ecb' },
    { name: 'aes-128-gcm', nid: 895, ivLength: 12, keyLength: 16, mode: 'gcm' },
    { name: 'aes-192-gcm', nid: 898, ivLength: 12, keyLength: 24, mode: 'gcm' },
    { name: 'aes-256-gcm', nid: 901, ivLength: 12, keyLength: 32, mode: 'gcm' },
    { name: 'chacha20-poly1305', nid: 1018, ivLength: 12, keyLength: 32, mode: 'poly1305' },
    { name: 'aes-128-ccm', nid: 896, ivLength: 12, keyLength: 16, mode: 'ccm' },
    { name: 'aes-192-ccm', nid: 899, ivLength: 12, keyLength: 24, mode: 'ccm' },
    { name: 'aes-256-ccm', nid: 902, ivLength: 12, keyLength: 32, mode: 'ccm' },
    { name: 'aes-128-ocb', nid: 958, blockSize: 16, ivLength: 12, keyLength: 16, mode: 'ocb' },
    { name: 'aes-192-ocb', nid: 959, blockSize: 16, ivLength: 12, keyLength: 24, mode: 'ocb' },
    { name: 'aes-256-ocb', nid: 960, blockSize: 16, ivLength: 12, keyLength: 32, mode: 'ocb' },
    { name: 'id-aes128-wrap', nid: 788, blockSize: 8, ivLength: 8, keyLength: 16, mode: 'wrap' },
    { name: 'id-aes192-wrap', nid: 789, blockSize: 8, ivLength: 8, keyLength: 24, mode: 'wrap' },
    { name: 'id-aes256-wrap', nid: 790, blockSize: 8, ivLength: 8, keyLength: 32, mode: 'wrap' },
    {
      name: 'id-aes128-wrap-pad',
      nid: 897,
      blockSize: 8,
      ivLength: 4,
      keyLength: 16,
      mode: 'wrap',
    },
    {
      name: 'id-aes192-wrap-pad',
      nid: 900,
      blockSize: 8,
      ivLength: 4,
      keyLength: 24,
      mode: 'wrap',
    },
    {
      name: 'id-aes256-wrap-pad',
      nid: 903,
      blockSize: 8,
      ivLength: 4,
      keyLength: 32,
      mode: 'wrap',
    },
  ];
  const CIPHER_INFO_ALIASES = {
    __proto__: null,
    aes128: 'aes-128-cbc',
    aes192: 'aes-192-cbc',
    aes256: 'aes-256-cbc',
    'aes128-wrap': 'id-aes128-wrap',
    'aes192-wrap': 'id-aes192-wrap',
    'aes256-wrap': 'id-aes256-wrap',
    'aes128-wrap-pad': 'id-aes128-wrap-pad',
    'aes192-wrap-pad': 'id-aes192-wrap-pad',
    'aes256-wrap-pad': 'id-aes256-wrap-pad',
  };

  function getCipherInfo(nameOrNid, options) {
    if (typeof nameOrNid !== 'string' && typeof nameOrNid !== 'number') {
      throw P.invalidArgType('nameOrNid', ['string', 'number'], nameOrNid);
    }
    let testKeyLen;
    let testIvLen;
    if (options !== undefined) {
      if (options === null || typeof options !== 'object' || P.arrayIsArray(options)) {
        throw P.invalidArgType('options', 'Object', options);
      }
      const kl = P.getOpt(options, 'keyLength');
      if (kl !== undefined) {
        if (typeof kl !== 'number') throw P.invalidArgType('options.keyLength', 'number', kl);
        testKeyLen = kl;
      }
      const il = P.getOpt(options, 'ivLength');
      if (il !== undefined) {
        if (typeof il !== 'number') throw P.invalidArgType('options.ivLength', 'number', il);
        testIvLen = il;
      }
    }
    let found = null;
    if (typeof nameOrNid === 'number') {
      for (let i = 0; i < CIPHER_INFO_LIST.length; i++) {
        if (CIPHER_INFO_LIST[i].nid === nameOrNid) {
          found = CIPHER_INFO_LIST[i];
          break;
        }
      }
    } else {
      const rawLow = P.stringToLowerCase(nameOrNid);
      const low = CIPHER_INFO_ALIASES[rawLow] || rawLow;
      for (let i = 0; i < CIPHER_INFO_LIST.length; i++) {
        if (CIPHER_INFO_LIST[i].name === low) {
          found = CIPHER_INFO_LIST[i];
          break;
        }
      }
    }
    if (!found) return undefined;
    if (testKeyLen !== undefined && testKeyLen !== found.keyLength) return undefined;
    if (testIvLen !== undefined) {
      if (found.mode === 'ccm') {
        if (testIvLen < 7 || testIvLen > 13) return undefined;
      } else if (found.mode === 'ocb') {
        if (testIvLen < 1 || testIvLen > 15) return undefined;
      } else if (found.mode === 'gcm') {
        if (testIvLen < 1 || testIvLen > 0x7fffffff) return undefined;
      } else if (found.mode === 'ecb') {
        if (testIvLen !== 0) return undefined;
      } else if (testIvLen !== found.ivLength) {
        return undefined;
      }
    }
    const res = {
      name: found.name,
      nid: found.nid,
      keyLength: found.keyLength,
      mode: found.mode,
    };
    if (found.blockSize !== undefined) res.blockSize = found.blockSize;
    if (found.ivLength !== undefined) res.ivLength = found.ivLength;
    return res;
  }

  // ---- generateKey / generateKeySync ----
  function validateSecretKeyGen(type, options) {
    if (typeof type !== 'string') {
      throw P.invalidArgType('type', 'string', type);
    }
    if (options === null || typeof options !== 'object' || P.arrayIsArray(options)) {
      throw P.invalidArgType('options', 'Object', options);
    }
    if (type !== 'aes' && type !== 'hmac') {
      throw createNodeError(
        'ERR_INVALID_ARG_VALUE',
        "The argument 'type' must be a supported key type.",
        TypeErrorCtor,
      );
    }
    const length = P.getOpt(options, 'length');
    if (typeof length !== 'number') {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        'The "options.length" property must be of type number.',
        TypeErrorCtor,
      );
    }
    if (type === 'aes') {
      if (length !== 128 && length !== 192 && length !== 256) {
        throw createNodeError(
          'ERR_INVALID_ARG_VALUE',
          "The property 'options.length' must be one of: 128, 192, 256.",
          TypeErrorCtor,
        );
      }
      return length / 8;
    }
    if (!numberIsInteger(length) || length < 8 || length > 2147483647) {
      throw createNodeError(
        'ERR_OUT_OF_RANGE',
        'The value of "options.length" is out of range.',
        RangeErrorCtor,
      );
    }
    return P.mathFloor(length / 8);
  }

  function generateKeySync(type, options) {
    const byteLen = validateSecretKeyGen(type, options);
    return createSecretKey(wrapArrayBuffer(native.cryptoRandomBytes(byteLen)));
  }

  function generateKey(type, options, callback) {
    const byteLen = validateSecretKeyGen(type, options);
    if (typeof callback !== 'function') {
      throw P.invalidArgType('callback', 'function', callback);
    }
    const key = createSecretKey(wrapArrayBuffer(native.cryptoRandomBytes(byteLen)));
    invokeAsyncCallback(callback, null, key, undefined, 2);
  }

  // ---- generateKeyPair / generateKeyPairSync ----
  const PSS_HASH_LENS = {
    __proto__: null,
    sha1: 20,
    'sha-1': 20,
    sha224: 28,
    'sha-224': 28,
    sha256: 32,
    'sha-256': 32,
    sha384: 48,
    'sha-384': 48,
    sha512: 64,
    'sha-512': 64,
  };

  function parseKeyPairArgs(type, options) {
    if (typeof type !== 'string') {
      throw P.invalidArgType('type', 'string', type);
    }
    const opts = options === undefined ? {} : options;
    if (opts === null || typeof opts !== 'object' || P.arrayIsArray(opts)) {
      throw P.invalidArgType('options', 'Object', opts);
    }
    const pubEnc = P.getOpt(opts, 'publicKeyEncoding');
    const privEnc = P.getOpt(opts, 'privateKeyEncoding');
    if (type === 'dsa') {
      if ((pubEnc && pubEnc.format === 'jwk') || (privEnc && privEnc.format === 'jwk')) {
        throw createNodeError(
          'ERR_CRYPTO_JWK_UNSUPPORTED_KEY_TYPE',
          'Unsupported JWK Key Type.',
          P.Error,
        );
      }
      throw createNodeError(
        'ERR_UNSUPPORTED_OPERATION',
        'DSA key generation is not supported in workerlet',
      );
    }
    const nativeOpts = {};
    if (type === 'rsa' || type === 'rsa-pss') {
      const modLen = P.getOpt(opts, 'modulusLength');
      if (typeof modLen !== 'number' || !numberIsInteger(modLen) || modLen < 256 || modLen > 8192) {
        throw createNodeError(
          'ERR_OUT_OF_RANGE',
          'The value of "options.modulusLength" is out of range.',
          RangeErrorCtor,
        );
      }
      nativeOpts.modulusLength = modLen;
      const pubExp = P.getOpt(opts, 'publicExponent');
      nativeOpts.publicExponent = pubExp !== undefined ? pubExp : 65537;
      if (type === 'rsa-pss') {
        const depHash = P.getOpt(opts, 'hash');
        const newHash = P.getOpt(opts, 'hashAlgorithm');
        const depMgf1 = P.getOpt(opts, 'mgf1Hash');
        const newMgf1 = P.getOpt(opts, 'mgf1HashAlgorithm');
        const saltLen = P.getOpt(opts, 'saltLength');
        if (depHash !== undefined) {
          emitDeprecationOnce(
            'warnedDep0154Hash',
            '"options.hash" is deprecated, use "options.hashAlgorithm" instead.',
            'DEP0154',
          );
          if (newHash !== undefined && depHash !== newHash) {
            throw createNodeError(
              'ERR_INCOMPATIBLE_OPTION_PAIR',
              'Option "hash" cannot be used in combination with option "hashAlgorithm"',
              TypeErrorCtor,
            );
          }
        }
        if (depMgf1 !== undefined) {
          emitDeprecationOnce(
            'warnedDep0154Mgf1',
            '"options.mgf1Hash" is deprecated, use "options.mgf1HashAlgorithm" instead.',
            'DEP0154',
          );
          if (newMgf1 !== undefined && depMgf1 !== newMgf1) {
            throw createNodeError(
              'ERR_INCOMPATIBLE_OPTION_PAIR',
              'Option "mgf1Hash" cannot be used in combination with option "mgf1HashAlgorithm"',
              TypeErrorCtor,
            );
          }
        }
        const effHash = newHash !== undefined ? newHash : depHash;
        const effMgf1 = newMgf1 !== undefined ? newMgf1 : depMgf1;
        if (effHash !== undefined || effMgf1 !== undefined || saltLen !== undefined) {
          nativeOpts._hasPssParams = true;
          const hNorm = effHash !== undefined ? P.stringToLowerCase(P.String(effHash)) : undefined;
          const mNorm =
            effMgf1 !== undefined
              ? P.stringToLowerCase(P.String(effMgf1))
              : hNorm !== undefined
                ? hNorm
                : undefined;
          if (hNorm !== undefined) nativeOpts.hashAlgorithm = hNorm;
          if (mNorm !== undefined) nativeOpts.mgf1HashAlgorithm = mNorm;
          if (saltLen !== undefined) {
            nativeOpts.saltLength = saltLen;
          } else if (hNorm !== undefined && PSS_HASH_LENS[hNorm] !== undefined) {
            nativeOpts.saltLength = PSS_HASH_LENS[hNorm];
          }
        }
      }
    } else if (type === 'ec') {
      const namedCurve = P.getOpt(opts, 'namedCurve');
      if (typeof namedCurve !== 'string') {
        throw P.invalidArgType('options.namedCurve', 'string', namedCurve);
      }
      if (
        ((pubEnc && pubEnc.format === 'jwk') || (privEnc && privEnc.format === 'jwk')) &&
        (P.stringToLowerCase(namedCurve) === 'secp224r1' ||
          P.stringToLowerCase(namedCurve) === 'p-224')
      ) {
        throw createNodeError(
          'ERR_CRYPTO_JWK_UNSUPPORTED_CURVE',
          `Unsupported JWK EC curve: ${namedCurve}.`,
          P.Error,
        );
      }
      nativeOpts.namedCurve = namedCurve;
    } else if (type === 'dh') {
      const group = P.getOpt(opts, 'group');
      const prime = P.getOpt(opts, 'prime');
      const primeLength = P.getOpt(opts, 'primeLength');
      const generator = P.getOpt(opts, 'generator');
      if (group !== undefined) nativeOpts.group = P.String(group);
      if (prime !== undefined) nativeOpts.prime = toBytes(prime, undefined, 'options.prime');
      if (primeLength !== undefined) nativeOpts.primeLength = primeLength;
      if (generator !== undefined) nativeOpts.generator = generator;
    } else if (type !== 'ed25519' && type !== 'ed448' && type !== 'x25519' && type !== 'x448') {
      throw createNodeError(
        'ERR_INVALID_ARG_VALUE',
        "The argument 'type' must be a supported key type.",
        TypeErrorCtor,
      );
    }
    return { nativeOpts, pubEnc, privEnc };
  }

  function formatGeneratedPair(pubHandle, privHandle, pubEnc, privEnc) {
    const pubKeyObj = new KeyObject(pubHandle);
    const privKeyObj = new KeyObject(privHandle);
    const publicKey = pubEnc ? pubKeyObj.export(pubEnc) : pubKeyObj;
    const privateKey = privEnc ? privKeyObj.export(privEnc) : privKeyObj;
    return { publicKey, privateKey };
  }

  function generateKeyPairSync(type, options) {
    const { nativeOpts, pubEnc, privEnc } = parseKeyPairArgs(type, options);
    const pair = native.cryptoGenerateKeyPairSync(type, nativeOpts);
    return formatGeneratedPair(pair[0], pair[1], pubEnc, privEnc);
  }

  function generateKeyPair(type, options, callback) {
    if (typeof options === 'function') {
      callback = options;
      options = undefined;
    }
    if (typeof callback !== 'function') {
      throw P.invalidArgType('callback', 'function', callback);
    }
    const { nativeOpts, pubEnc, privEnc } = parseKeyPairArgs(type, options);
    native.cryptoGenerateKeyPairAsync(type, nativeOpts, (err, pubHandle, privHandle) => {
      if (err) return invokeAsyncCallback(callback, err, undefined, undefined, 1);
      try {
        const res = formatGeneratedPair(pubHandle, privHandle, pubEnc, privEnc);
        invokeAsyncCallback(callback, null, res.publicKey, res.privateKey, 3);
      } catch (e) {
        invokeAsyncCallback(callback, e, undefined, undefined, 1);
      }
    });
  }

  // ---- DiffieHellman & DiffieHellmanGroup ----
  function intToBigEndianBytes(n) {
    if (typeof n !== 'number' || !P.numberIsFinite(n) || !P.numberIsInteger(n)) {
      if (P.numberIsNaN(n)) {
        throw createNodeError('ERR_INVALID_ARG_VALUE', 'Invalid DH generator', TypeErrorCtor);
      }
      throw createNodeError(
        'ERR_OUT_OF_RANGE',
        `The value of "generator" is out of range. It must be an integer. Received ${n}`,
        RangeErrorCtor,
      );
    }
    if (n <= 0 || n > 2147483647) {
      throw createNodeError(
        'ERR_OUT_OF_RANGE',
        `The value of "generator" is out of range. It must be >= 1 and <= 2147483647. Received ${n}`,
        RangeErrorCtor,
      );
    }
    const len = n > 0xffffff ? 4 : n > 0xffff ? 3 : n > 0xff ? 2 : 1;
    const out = new Uint8ArrayCtor(len);
    for (let i = len - 1, v = n; i >= 0; i--) {
      out[i] = v & 0xff;
      v = v >>> 8;
    }
    return out;
  }

  function encodeDhOutput(ab, encoding) {
    return formatOutput(ab, encoding);
  }

  function DiffieHellmanGroup(name) {
    if (!(this instanceof DiffieHellmanGroup)) return new DiffieHellmanGroup(name);
    if (typeof name !== 'string') throw P.invalidArgType('name', 'string', name);
    this._handle = native.cryptoDhCreateGroup(name);
  }
  DiffieHellmanGroup.prototype.generateKeys = function generateKeys(encoding) {
    return encodeDhOutput(native.cryptoDhGenerateKeys(this._handle), encoding);
  };
  DiffieHellmanGroup.prototype.computeSecret = function computeSecret(key, inEnc, outEnc) {
    const bytes = toBytes(key, inEnc, 'otherPublicKey');
    return encodeDhOutput(native.cryptoDhComputeSecret(this._handle, bytes), outEnc);
  };
  DiffieHellmanGroup.prototype.getPrime = function getPrime(encoding) {
    return encodeDhOutput(native.cryptoDhGetPrime(this._handle), encoding);
  };
  DiffieHellmanGroup.prototype.getGenerator = function getGenerator(encoding) {
    return encodeDhOutput(native.cryptoDhGetGenerator(this._handle), encoding);
  };
  DiffieHellmanGroup.prototype.getPublicKey = function getPublicKey(encoding) {
    return encodeDhOutput(native.cryptoDhGetPublicKey(this._handle), encoding);
  };
  DiffieHellmanGroup.prototype.getPrivateKey = function getPrivateKey(encoding) {
    return encodeDhOutput(native.cryptoDhGetPrivateKey(this._handle), encoding);
  };
  P.objectDefineProperty(DiffieHellmanGroup.prototype, 'verifyError', {
    configurable: true,
    enumerable: true,
    get() {
      return native.cryptoDhGetVerifyError(this._handle);
    },
  });

  function DiffieHellman(sizeOrKey, keyEncoding, generator, genEncoding) {
    if (!(this instanceof DiffieHellman)) {
      return new DiffieHellman(sizeOrKey, keyEncoding, generator, genEncoding);
    }
    if (
      typeof sizeOrKey !== 'number' &&
      typeof sizeOrKey !== 'string' &&
      !arrayBufferIsView(sizeOrKey) &&
      !(sizeOrKey instanceof ArrayBufferCtor)
    ) {
      throw P.invalidArgType('sizeOrKey', ['number', 'string', 'Buffer', 'TypedArray'], sizeOrKey);
    }
    if (typeof sizeOrKey === 'number') {
      genEncoding = generator;
      generator = keyEncoding;
      keyEncoding = undefined;
    } else if (typeof keyEncoding !== 'string') {
      genEncoding = generator;
      generator = keyEncoding;
      keyEncoding = undefined;
    }
    let genBytes;
    if (generator === undefined) {
      genBytes = new Uint8ArrayCtor([2]);
    } else if (typeof generator === 'number') {
      genBytes = intToBigEndianBytes(generator);
    } else {
      genBytes = toBytes(generator, genEncoding, 'generator');
    }
    if (typeof sizeOrKey === 'number') {
      this._handle = native.cryptoDhCreateLength(sizeOrKey, genBytes);
    } else {
      const primeBytes = toBytes(sizeOrKey, keyEncoding, 'prime');
      this._handle = native.cryptoDhCreatePrime(primeBytes, genBytes);
    }
  }
  DiffieHellman.prototype.generateKeys = DiffieHellmanGroup.prototype.generateKeys;
  DiffieHellman.prototype.computeSecret = DiffieHellmanGroup.prototype.computeSecret;
  DiffieHellman.prototype.getPrime = DiffieHellmanGroup.prototype.getPrime;
  DiffieHellman.prototype.getGenerator = DiffieHellmanGroup.prototype.getGenerator;
  DiffieHellman.prototype.getPublicKey = DiffieHellmanGroup.prototype.getPublicKey;
  DiffieHellman.prototype.getPrivateKey = DiffieHellmanGroup.prototype.getPrivateKey;
  DiffieHellman.prototype.setPublicKey = function setPublicKey(key, encoding) {
    native.cryptoDhSetPublicKey(this._handle, toBytes(key, encoding, 'publicKey'));
    return this;
  };
  DiffieHellman.prototype.setPrivateKey = function setPrivateKey(key, encoding) {
    native.cryptoDhSetPrivateKey(this._handle, toBytes(key, encoding, 'privateKey'));
    return this;
  };
  P.objectDefineProperty(DiffieHellman.prototype, 'verifyError', {
    configurable: true,
    enumerable: true,
    get() {
      return native.cryptoDhGetVerifyError(this._handle);
    },
  });

  function createDiffieHellman(sizeOrKey, keyEncoding, generator, genEncoding) {
    return new DiffieHellman(sizeOrKey, keyEncoding, generator, genEncoding);
  }
  function createDiffieHellmanGroup(name) {
    return new DiffieHellmanGroup(name);
  }
  function getDiffieHellman(name) {
    return new DiffieHellmanGroup(name);
  }

  // ---- ECDH & getCurves ----
  function parseEcdhFormat(format) {
    if (format === undefined || format === 'uncompressed') return 0;
    if (format === 'compressed') return 1;
    if (format === 'hybrid') return 2;
    throw createNodeError(
      'ERR_CRYPTO_ECDH_INVALID_FORMAT',
      `Invalid ECDH format: ${format}`,
      TypeErrorCtor,
    );
  }

  function ECDH(curve) {
    if (!(this instanceof ECDH)) return new ECDH(curve);
    if (typeof curve !== 'string') throw P.invalidArgType('curve', 'string', curve);
    this._handle = native.cryptoEcdhCreate(curve);
  }
  ECDH.convertKey = function convertKey(key, curve, inputEncoding, outputEncoding, format) {
    if (typeof key !== 'string' && !arrayBufferIsView(key) && !(key instanceof ArrayBufferCtor)) {
      throw P.invalidArgType('key', ['string', 'Buffer', 'TypedArray', 'DataView'], key);
    }
    if (typeof curve !== 'string') {
      throw P.invalidArgType('curve', 'string', curve);
    }
    const fmtCode = parseEcdhFormat(format);
    const keyBytes = toBytes(key, inputEncoding, 'key');
    const ab = native.cryptoEcdhConvertKey(keyBytes, curve, fmtCode);
    return formatOutput(ab, outputEncoding);
  };
  ECDH.prototype.generateKeys = function generateKeys(encoding, format) {
    const fmtCode = parseEcdhFormat(format);
    return formatOutput(native.cryptoEcdhGenerateKeys(this._handle, fmtCode), encoding);
  };
  ECDH.prototype.getPublicKey = function getPublicKey(encoding, format) {
    const fmtCode = parseEcdhFormat(format);
    return formatOutput(native.cryptoEcdhGetPublicKey(this._handle, fmtCode), encoding);
  };
  ECDH.prototype.getPrivateKey = function getPrivateKey(encoding) {
    return formatOutput(native.cryptoEcdhGetPrivateKey(this._handle), encoding);
  };
  ECDH.prototype.setPrivateKey = function setPrivateKey(key, encoding) {
    native.cryptoEcdhSetPrivateKey(this._handle, toBytes(key, encoding, 'privateKey'));
    return this;
  };
  ECDH.prototype.setPublicKey = function setPublicKey(key, encoding) {
    native.cryptoEcdhSetPublicKey(this._handle, toBytes(key, encoding, 'publicKey'));
    return this;
  };
  ECDH.prototype.computeSecret = function computeSecret(otherPub, inEnc, outEnc) {
    const bytes = toBytes(otherPub, inEnc, 'otherPublicKey');
    return formatOutput(native.cryptoEcdhComputeSecret(this._handle, bytes), outEnc);
  };

  function createECDH(curve) {
    return new ECDH(curve);
  }

  function getCurves() {
    return native.cryptoGetCurves();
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
    POINT_CONVERSION_HYBRID: 6,
    DH_CHECK_P_NOT_PRIME: 1,
    DH_CHECK_P_NOT_SAFE_PRIME: 2,
    DH_UNABLE_TO_CHECK_GENERATOR: 4,
    DH_NOT_SUITABLE_GENERATOR: 8,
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
    DiffieHellman,
    DiffieHellmanGroup,
    ECDH,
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
    getCipherInfo,
    getCurves,
    generateKey,
    generateKeySync,
    generateKeyPair,
    generateKeyPairSync,
    createDiffieHellman,
    createDiffieHellmanGroup,
    getDiffieHellman,
    createECDH,
    publicEncrypt: unsupportedCrypto('publicEncrypt'),
    privateDecrypt: unsupportedCrypto('privateDecrypt'),
    privateEncrypt: unsupportedCrypto('privateEncrypt'),
    publicDecrypt: unsupportedCrypto('publicDecrypt'),
    Certificate: unsupportedCrypto('Certificate'),
    X509Certificate: unsupportedCrypto('X509Certificate'),
    getFips: () => 0,
    setFips: unsupportedCrypto('setFips'),
  };
  cryptoModule.default = cryptoModule;
  return cryptoModule;
}
