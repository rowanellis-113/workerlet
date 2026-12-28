// workerlet node:zlib lazy .rodata slice (ZLIB-QUOTA-01, ZLIB-STREAM-01, PROTO-ISO-01).
//
// Backed by hardened vendored miniz in src/worker/node_zlib.cc:
// - Stateful ZlibStreamState JSClassID handle for true incremental streaming
//   (MZ_NO_FLUSH..MZ_FINISH), zero-realloc mz_deflateReset/mz_inflateReset,
//   idempotent close() releasing deflate state before GC, and cumulative
//   maxOutputLength quota enforcement billed to js_heap_limit.
// - Z_BLOCK (5), Brotli, Zstd, and preset dictionaries fail closed with ERR_ZLIB_UNSUPPORTED.

export function initNodeZlibModule(P, native, globalsState) {
  const {
    Uint8Array: Uint8ArrayCtor,
    DataView: DataViewCtor,
    TypeError: TypeErrorCtor,
    RangeError: RangeErrorCtor,
    objectCreate,
    objectDefineProperty,
    objectFreeze,
    objectSetPrototypeOf,
    objectHasOwn,
    numberIsInteger,
    arrayBufferIsView,
    typedArrayBufferGet,
    typedArrayByteOffsetGet,
    typedArrayByteLengthGet,
    dataViewBufferGet,
    dataViewByteOffsetGet,
    dataViewByteLengthGet,
    reflectApply,
    createNodeError,
    invalidArgType,
  } = P;
  const { Buffer } = globalsState.bufferModule;

  // Mode constants matching src/worker/node_zlib.cc
  const MODE_DEFLATE = 0;
  const MODE_INFLATE = 1;
  const MODE_GZIP = 2;
  const MODE_GUNZIP = 3;
  const MODE_DEFLATE_RAW = 4;
  const MODE_INFLATE_RAW = 5;
  const MODE_UNZIP = 6;

  function toBytes(input) {
    if (typeof input === 'string') return Buffer.from(input, 'utf8');
    if (Buffer.isBuffer(input)) return input;
    if (arrayBufferIsView(input)) {
      const ab =
        input instanceof DataViewCtor ? dataViewBufferGet(input) : typedArrayBufferGet(input);
      const bo =
        input instanceof DataViewCtor
          ? dataViewByteOffsetGet(input)
          : typedArrayByteOffsetGet(input);
      const bl =
        input instanceof DataViewCtor
          ? dataViewByteLengthGet(input)
          : typedArrayByteLengthGet(input);
      return new Uint8ArrayCtor(ab, bo, bl);
    }
    throw invalidArgType(
      'buffer',
      'string or an instance of Buffer, TypedArray, or DataView',
      input,
    );
  }

  function wrapArrayBuffer(ab) {
    return Buffer.from(ab);
  }

  function validateFlushArg(val, name) {
    if (typeof val !== 'number' || !numberIsInteger(val) || val < 0 || val > 5) {
      throw createNodeError(
        'ERR_OUT_OF_RANGE',
        `The value of "${name}" is out of range. Received ${val}`,
        RangeErrorCtor,
      );
    }
    if (val === 5) {
      throw createNodeError(
        'ERR_ZLIB_UNSUPPORTED',
        'Z_BLOCK flush mode is not supported in workerlet (miniz backend)',
      );
    }
    return val;
  }

  function validateOptions(options, mode) {
    let level = -1;
    let strategy = 0;
    let maxOutputLength = 32 * 1024 * 1024;
    let flush = 0;
    let finishFlush = 4;
    if (options === undefined || options === null) {
      return { level, strategy, maxOutputLength, flush, finishFlush };
    }
    if (typeof options !== 'object') {
      throw invalidArgType('options', 'Object', options);
    }
    if (objectHasOwn(options, 'dictionary') && options.dictionary !== undefined) {
      throw createNodeError(
        'ERR_ZLIB_UNSUPPORTED',
        'zlib preset dictionaries are not supported in workerlet',
      );
    }
    if (objectHasOwn(options, 'windowBits') && options.windowBits !== undefined) {
      const wb = options.windowBits;
      if (typeof wb !== 'number' || !numberIsInteger(wb)) {
        throw createNodeError(
          'ERR_OUT_OF_RANGE',
          'The value of "options.windowBits" must be an integer.',
          RangeErrorCtor,
        );
      }
      // RA-P2-3: Validate per-mode Node.js windowBits ranges; miniz supports only
      // 15-bit base windows (15 / -15 / 31 / 47 / 0 for inflate/unzip).
      let inRange = false;
      let supported = false;
      if (mode === MODE_DEFLATE_RAW || mode === MODE_INFLATE_RAW) {
        inRange = (wb >= -15 && wb <= -8) || (wb >= 8 && wb <= 15);
        supported = wb === -15 || wb === 15;
      } else if (mode === MODE_GZIP || mode === MODE_GUNZIP) {
        inRange = (wb >= 8 && wb <= 15) || (wb >= 24 && wb <= 31);
        supported = wb === 15 || wb === 31;
      } else if (mode === MODE_UNZIP) {
        inRange =
          wb === 0 || (wb >= 8 && wb <= 15) || (wb >= 24 && wb <= 31) || (wb >= 40 && wb <= 47);
        supported = wb === 0 || wb === 15 || wb === 31 || wb === 47;
      } else if (mode === MODE_INFLATE) {
        inRange = wb === 0 || (wb >= 8 && wb <= 15);
        supported = wb === 0 || wb === 15;
      } else {
        // MODE_DEFLATE
        inRange = wb >= 8 && wb <= 15;
        supported = wb === 15;
      }
      if (!inRange) {
        throw createNodeError(
          'ERR_OUT_OF_RANGE',
          `The value of "options.windowBits" is out of range. Received ${wb}`,
          RangeErrorCtor,
        );
      }
      if (!supported) {
        throw createNodeError(
          'ERR_ZLIB_UNSUPPORTED',
          `Custom zlib windowBits (${wb}) is not supported in workerlet (only 15-bit windows are supported).`,
        );
      }
    }
    if (objectHasOwn(options, 'level') && options.level !== undefined) {
      const lv = options.level;
      if (typeof lv !== 'number' || !numberIsInteger(lv) || lv < -1 || lv > 9) {
        throw createNodeError(
          'ERR_OUT_OF_RANGE',
          'The value of "options.level" is out of range (expected integer -1..9).',
          RangeErrorCtor,
        );
      }
      level = lv;
    }
    if (objectHasOwn(options, 'flush') && options.flush !== undefined) {
      flush = validateFlushArg(options.flush, 'options.flush');
    }
    if (objectHasOwn(options, 'finishFlush') && options.finishFlush !== undefined) {
      finishFlush = validateFlushArg(options.finishFlush, 'options.finishFlush');
    }
    if (objectHasOwn(options, 'chunkSize') && options.chunkSize !== undefined) {
      const cs = options.chunkSize;
      if (typeof cs !== 'number' || !P.numberIsFinite(cs) || cs < 64) {
        throw createNodeError(
          'ERR_OUT_OF_RANGE',
          `The value of "options.chunkSize" is out of range. It must be >= 64. Received ${cs}`,
          RangeErrorCtor,
        );
      }
    }
    if (objectHasOwn(options, 'memLevel') && options.memLevel !== undefined) {
      const ml = options.memLevel;
      if (typeof ml !== 'number' || !numberIsInteger(ml) || ml < 1 || ml > 9) {
        throw createNodeError(
          'ERR_OUT_OF_RANGE',
          `The value of "options.memLevel" is out of range. It must be >= 1 and <= 9. Received ${ml}`,
          RangeErrorCtor,
        );
      }
    }
    if (objectHasOwn(options, 'strategy') && options.strategy !== undefined) {
      const st = options.strategy;
      if (typeof st !== 'number' || !numberIsInteger(st) || st < 0 || st > 4) {
        throw createNodeError(
          'ERR_OUT_OF_RANGE',
          `The value of "options.strategy" is out of range. It must be >= 0 and <= 4. Received ${st}`,
          RangeErrorCtor,
        );
      }
      strategy = st;
    }
    if (objectHasOwn(options, 'maxOutputLength') && options.maxOutputLength !== undefined) {
      const mol = options.maxOutputLength;
      if (typeof mol !== 'number' || !numberIsInteger(mol) || mol < 0) {
        throw createNodeError(
          'ERR_OUT_OF_RANGE',
          'The value of "options.maxOutputLength" must be a non-negative integer.',
          RangeErrorCtor,
        );
      }
      maxOutputLength = mol;
    }
    return { level, strategy, maxOutputLength, flush, finishFlush };
  }

  function runZlibSync(mode, input, options) {
    const { level, strategy, maxOutputLength, finishFlush } = validateOptions(options, mode);
    return wrapArrayBuffer(
      native.zlibProcess(mode, toBytes(input), level, maxOutputLength, finishFlush, strategy),
    );
  }

  function runZlibAsync(mode, input, options, callback) {
    if (typeof options === 'function') {
      callback = options;
      options = undefined;
    }
    if (typeof callback !== 'function') {
      throw invalidArgType('callback', 'function', callback);
    }
    try {
      const out = runZlibSync(mode, input, options);
      native.enqueueNextTick(() => callback(null, out));
    } catch (err) {
      native.enqueueNextTick(() => callback(err));
    }
  }

  // ---- ZLIB-STREAM-01: Stateful incremental Transform hierarchy ----
  let transformBaseLinked = false;
  let cachedTransformCtor = null;

  function ensureTransformCtor() {
    if (!cachedTransformCtor) {
      const streamMod = native.getBuiltinModule('node:stream');
      cachedTransformCtor = streamMod.Transform;
    }
    return cachedTransformCtor;
  }

  function ZlibBase(mode, options) {
    const Transform = ensureTransformCtor();
    if (!transformBaseLinked) {
      objectSetPrototypeOf(ZlibBase.prototype, Transform.prototype);
      objectSetPrototypeOf(ZlibBase, Transform);
      transformBaseLinked = true;
    }
    const opts = options !== undefined && options !== null ? options : undefined;
    const parsed = validateOptions(opts, mode);
    reflectApply(Transform, this, [opts]);
    this._zlibMode = mode;
    this._flushFlag = parsed.flush;
    this._finishFlush = parsed.finishFlush;
    this._pendingFlushes = [];
    this._zlibClosed = false;
    this._zlibHandle = native.zlibStreamCreate(
      mode,
      parsed.level,
      parsed.maxOutputLength,
      parsed.strategy,
    );
  }

  ZlibBase.prototype._transform = function _transform(chunk, _enc, cb) {
    if (this._zlibClosed || !this._zlibHandle || this.destroyed) {
      cb();
      return;
    }
    const bytes = toBytes(chunk);
    const isQueuedFlush = bytes.length === 0 && this._pendingFlushes.length > 0;
    const flag = isQueuedFlush ? P.arrayShift(this._pendingFlushes) : this._flushFlag;
    native.enqueueNextTick(() => {
      if (this._zlibClosed || !this._zlibHandle || this.destroyed) {
        cb();
        return;
      }
      try {
        const out = wrapArrayBuffer(
          native.zlibStreamProcess(this._zlibHandle, isQueuedFlush ? null : bytes, flag),
        );
        if (out.length > 0 && !this.destroyed) this.push(out);
        cb();
      } catch (err) {
        this._releaseZlibHandle();
        cb(err);
      }
    });
  };

  ZlibBase.prototype._flush = function _flush(cb) {
    if (this._zlibClosed || !this._zlibHandle || this.destroyed) {
      cb();
      return;
    }
    native.enqueueNextTick(() => {
      if (this._zlibClosed || !this._zlibHandle || this.destroyed) {
        cb();
        return;
      }
      try {
        const out = wrapArrayBuffer(
          native.zlibStreamProcess(this._zlibHandle, null, this._finishFlush),
        );
        if (out.length > 0 && !this.destroyed) this.push(out);
        this._releaseZlibHandle();
        cb();
      } catch (err) {
        this._releaseZlibHandle();
        cb(err);
      }
    });
  };

  ZlibBase.prototype._releaseZlibHandle = function _releaseZlibHandle() {
    if (!this._zlibClosed) {
      this._zlibClosed = true;
      if (this._zlibHandle) {
        native.zlibStreamClose(this._zlibHandle);
        this._zlibHandle = null;
      }
    }
  };

  ZlibBase.prototype._destroy = function _destroy(err, cb) {
    this._releaseZlibHandle();
    if (typeof cb === 'function') cb(err);
  };

  ZlibBase.prototype.flush = function flush(kind, cb) {
    if (typeof kind === 'function') {
      cb = kind;
      kind = constants.Z_FULL_FLUSH;
    } else if (kind === undefined) {
      kind = constants.Z_FULL_FLUSH;
    }
    const validKind = validateFlushArg(kind, 'kind');
    if (this._zlibClosed || !this._zlibHandle || this.destroyed) {
      if (typeof cb === 'function') native.enqueueNextTick(cb);
      return;
    }
    const ws = this._writableState;
    if (ws && ws.ended) {
      if (typeof cb === 'function') native.enqueueNextTick(cb);
      return;
    }
    if (ws && ws.ending) {
      if (typeof cb === 'function') this.once('end', cb);
      return;
    }
    P.arrayPush(this._pendingFlushes, validKind);
    this.write(Buffer.alloc(0), '', typeof cb === 'function' ? cb : undefined);
  };

  ZlibBase.prototype.reset = function reset() {
    if (this._zlibClosed || !this._zlibHandle) return;
    native.zlibStreamReset(this._zlibHandle);
  };

  ZlibBase.prototype.close = function close(cb) {
    const alreadyClosed = this._zlibClosed && this.destroyed;
    this._releaseZlibHandle();
    if (!this.destroyed) {
      if (typeof cb === 'function') this.once('close', cb);
      this.destroy();
    } else if (typeof cb === 'function') {
      native.enqueueNextTick(cb);
    }
    return alreadyClosed ? undefined : undefined;
  };

  function makeStreamClass(mode, name) {
    function ZlibCodec(options) {
      if (!(this instanceof ZlibCodec)) {
        return new ZlibCodec(options);
      }
      reflectApply(ZlibBase, this, [mode, options]);
    }
    ZlibCodec.prototype = objectCreate(ZlibBase.prototype);
    objectDefineProperty(ZlibCodec.prototype, 'constructor', {
      value: ZlibCodec,
      writable: true,
      enumerable: false,
      configurable: true,
    });
    objectSetPrototypeOf(ZlibCodec, ZlibBase);
    objectDefineProperty(ZlibCodec, 'name', { value: name, configurable: true });
    return ZlibCodec;
  }

  const Gzip = makeStreamClass(MODE_GZIP, 'Gzip');
  const Gunzip = makeStreamClass(MODE_GUNZIP, 'Gunzip');
  const Deflate = makeStreamClass(MODE_DEFLATE, 'Deflate');
  const Inflate = makeStreamClass(MODE_INFLATE, 'Inflate');
  const DeflateRaw = makeStreamClass(MODE_DEFLATE_RAW, 'DeflateRaw');
  const InflateRaw = makeStreamClass(MODE_INFLATE_RAW, 'InflateRaw');
  const Unzip = makeStreamClass(MODE_UNZIP, 'Unzip');

  function unsupportedCodec(name) {
    return function unsupportedZlibCodec() {
      throw createNodeError(
        'ERR_ZLIB_UNSUPPORTED',
        `zlib.${name} is not supported in workerlet (only gzip/deflate/deflateRaw/unzip are supported)`,
      );
    };
  }

  function crc32(data, value) {
    if (value !== undefined && typeof value !== 'number') {
      throw invalidArgType('value', 'number', value);
    }
    if (value !== undefined && (!P.numberIsInteger(value) || value < 0 || value > 0xffffffff)) {
      throw createNodeError(
        'ERR_OUT_OF_RANGE',
        `The value of "value" is out of range. It must be >= 0 and <= 4294967295. Received ${value}`,
        RangeErrorCtor,
      );
    }
    return native.zlibCrc32(toBytes(data), value === undefined ? 0 : value >>> 0);
  }

  const constants = objectFreeze({
    Z_NO_FLUSH: 0,
    Z_PARTIAL_FLUSH: 1,
    Z_SYNC_FLUSH: 2,
    Z_FULL_FLUSH: 3,
    Z_FINISH: 4,
    Z_BLOCK: 5,
    Z_OK: 0,
    Z_STREAM_END: 1,
    Z_NEED_DICT: 2,
    Z_ERRNO: -1,
    Z_STREAM_ERROR: -2,
    Z_DATA_ERROR: -3,
    Z_MEM_ERROR: -4,
    Z_BUF_ERROR: -5,
    Z_VERSION_ERROR: -6,
    Z_NO_COMPRESSION: 0,
    Z_BEST_SPEED: 1,
    Z_BEST_COMPRESSION: 9,
    Z_DEFAULT_COMPRESSION: -1,
    Z_FILTERED: 1,
    Z_HUFFMAN_ONLY: 2,
    Z_RLE: 3,
    Z_FIXED: 4,
    Z_DEFAULT_STRATEGY: 0,
    Z_MIN_WINDOWBITS: 8,
    Z_MAX_WINDOWBITS: 15,
    Z_DEFAULT_WINDOWBITS: 15,
    Z_MIN_CHUNK: 64,
    Z_MAX_CHUNK: Infinity,
    Z_DEFAULT_CHUNK: 16 * 1024,
    Z_MIN_MEMLEVEL: 1,
    Z_MAX_MEMLEVEL: 9,
    Z_DEFAULT_MEMLEVEL: 8,
    Z_MIN_LEVEL: -1,
    Z_MAX_LEVEL: 9,
    Z_DEFAULT_LEVEL: -1,
  });

  const codes = objectFreeze({
    Z_OK: 0,
    Z_STREAM_END: 1,
    Z_NEED_DICT: 2,
    Z_ERRNO: -1,
    Z_STREAM_ERROR: -2,
    Z_DATA_ERROR: -3,
    Z_MEM_ERROR: -4,
    Z_BUF_ERROR: -5,
    Z_VERSION_ERROR: -6,
    0: 'Z_OK',
    1: 'Z_STREAM_END',
    2: 'Z_NEED_DICT',
    '-1': 'Z_ERRNO',
    '-2': 'Z_STREAM_ERROR',
    '-3': 'Z_DATA_ERROR',
    '-4': 'Z_MEM_ERROR',
    '-5': 'Z_BUF_ERROR',
    '-6': 'Z_VERSION_ERROR',
  });

  const zlibModule = {
    crc32,
    deflateSync: (buf, opts) => runZlibSync(MODE_DEFLATE, buf, opts),
    inflateSync: (buf, opts) => runZlibSync(MODE_INFLATE, buf, opts),
    gzipSync: (buf, opts) => runZlibSync(MODE_GZIP, buf, opts),
    gunzipSync: (buf, opts) => runZlibSync(MODE_GUNZIP, buf, opts),
    deflateRawSync: (buf, opts) => runZlibSync(MODE_DEFLATE_RAW, buf, opts),
    inflateRawSync: (buf, opts) => runZlibSync(MODE_INFLATE_RAW, buf, opts),
    unzipSync: (buf, opts) => runZlibSync(MODE_UNZIP, buf, opts),
    deflate: (buf, opts, cb) => runZlibAsync(MODE_DEFLATE, buf, opts, cb),
    inflate: (buf, opts, cb) => runZlibAsync(MODE_INFLATE, buf, opts, cb),
    gzip: (buf, opts, cb) => runZlibAsync(MODE_GZIP, buf, opts, cb),
    gunzip: (buf, opts, cb) => runZlibAsync(MODE_GUNZIP, buf, opts, cb),
    deflateRaw: (buf, opts, cb) => runZlibAsync(MODE_DEFLATE_RAW, buf, opts, cb),
    inflateRaw: (buf, opts, cb) => runZlibAsync(MODE_INFLATE_RAW, buf, opts, cb),
    unzip: (buf, opts, cb) => runZlibAsync(MODE_UNZIP, buf, opts, cb),
    Gzip,
    Gunzip,
    Deflate,
    Inflate,
    DeflateRaw,
    InflateRaw,
    Unzip,
    createGzip: (opts) => new Gzip(opts),
    createGunzip: (opts) => new Gunzip(opts),
    createDeflate: (opts) => new Deflate(opts),
    createInflate: (opts) => new Inflate(opts),
    createDeflateRaw: (opts) => new DeflateRaw(opts),
    createInflateRaw: (opts) => new InflateRaw(opts),
    createUnzip: (opts) => new Unzip(opts),
    // Brotli / Zstd fail closed
    brotliCompress: unsupportedCodec('brotliCompress'),
    brotliCompressSync: unsupportedCodec('brotliCompressSync'),
    brotliDecompress: unsupportedCodec('brotliDecompress'),
    brotliDecompressSync: unsupportedCodec('brotliDecompressSync'),
    createBrotliCompress: unsupportedCodec('createBrotliCompress'),
    createBrotliDecompress: unsupportedCodec('createBrotliDecompress'),
    zstdCompress: unsupportedCodec('zstdCompress'),
    zstdCompressSync: unsupportedCodec('zstdCompressSync'),
    zstdDecompress: unsupportedCodec('zstdDecompress'),
    zstdDecompressSync: unsupportedCodec('zstdDecompressSync'),
    createZstdCompress: unsupportedCodec('createZstdCompress'),
    createZstdDecompress: unsupportedCodec('createZstdDecompress'),
  };
  objectDefineProperty(zlibModule, 'constants', {
    value: constants,
    writable: false,
    enumerable: true,
    configurable: false,
  });
  objectDefineProperty(zlibModule, 'codes', {
    value: codes,
    writable: false,
    enumerable: true,
    configurable: false,
  });
  zlibModule.default = zlibModule;
  return zlibModule;
}
