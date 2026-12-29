// workerlet node:zlib lazy .rodata slice (ZLIB-QUOTA-01, ZLIB-STREAM-01, PROTO-ISO-01).
//
// Backed by vendored C zlib 1.3.1 + brotli 1.1.0 + zstd 1.5.7 in src/worker/node_zlib.cc:
// - 100% of codec allocations route through QuickJS js_malloc_rt / js_free_rt billed to
//   js_heap_limit (ZLIB-QUOTA-01).
// - Cumulative maxOutputLength quota enforced on every iteration (RangeError ERR_BUFFER_TOO_LARGE).
// - Full Node.js v24.14.0 streaming, preset dictionaries, params(), flush(), reset(), close(),
//   { info: true }, Brotli, and Zstd parity.

export function initNodeZlibModule(P, native, globalsState) {
  const {
    Uint8Array: Uint8ArrayCtor,
    ArrayBuffer: ArrayBufferCtor,
    DataView: DataViewCtor,
    TypeError: TypeErrorCtor,
    RangeError: RangeErrorCtor,
    objectCreate,
    objectDefineProperty,
    objectFreeze,
    objectSetPrototypeOf,
    objectKeys,
    numberIsInteger,
    numberIsFinite,
    numberIsNaN,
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

  // Capture buffer.kMaxLength at module load time (matches Node.js lib/zlib.js).
  const kMaxLength =
    typeof globalsState.bufferModule.kMaxLength === 'number'
      ? globalsState.bufferModule.kMaxLength
      : 32 * 1024 * 1024;
  const DEFAULT_MAX_OUTPUT = kMaxLength < 32 * 1024 * 1024 ? kMaxLength : 32 * 1024 * 1024;

  // Mode constants matching src/worker/node_zlib.cc
  const MODE_DEFLATE = 0;
  const MODE_INFLATE = 1;
  const MODE_GZIP = 2;
  const MODE_GUNZIP = 3;
  const MODE_DEFLATE_RAW = 4;
  const MODE_INFLATE_RAW = 5;
  const MODE_UNZIP = 6;
  const MODE_BROTLI_COMPRESS = 7;
  const MODE_BROTLI_DECOMPRESS = 8;
  const MODE_ZSTD_COMPRESS = 9;
  const MODE_ZSTD_DECOMPRESS = 10;

  const isBrotliMode = (m) => m === MODE_BROTLI_COMPRESS || m === MODE_BROTLI_DECOMPRESS;
  const isZstdMode = (m) => m === MODE_ZSTD_COMPRESS || m === MODE_ZSTD_DECOMPRESS;
  const isZlibMode = (m) => m <= MODE_UNZIP;

  const constants = objectFreeze({
    // zlib flush values
    Z_NO_FLUSH: 0,
    Z_PARTIAL_FLUSH: 1,
    Z_SYNC_FLUSH: 2,
    Z_FULL_FLUSH: 3,
    Z_FINISH: 4,
    Z_BLOCK: 5,
    Z_TREES: 6,
    // zlib return codes
    Z_OK: 0,
    Z_STREAM_END: 1,
    Z_NEED_DICT: 2,
    Z_ERRNO: -1,
    Z_STREAM_ERROR: -2,
    Z_DATA_ERROR: -3,
    Z_MEM_ERROR: -4,
    Z_BUF_ERROR: -5,
    Z_VERSION_ERROR: -6,
    // zlib compression levels & strategies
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
    // Brotli operations & parameters
    BROTLI_OPERATION_PROCESS: 0,
    BROTLI_OPERATION_FLUSH: 1,
    BROTLI_OPERATION_FINISH: 2,
    BROTLI_OPERATION_EMIT_METADATA: 3,
    BROTLI_PARAM_MODE: 0,
    BROTLI_MODE_GENERIC: 0,
    BROTLI_MODE_TEXT: 1,
    BROTLI_MODE_FONT: 2,
    BROTLI_DEFAULT_MODE: 0,
    BROTLI_PARAM_QUALITY: 1,
    BROTLI_MIN_QUALITY: 0,
    BROTLI_MAX_QUALITY: 11,
    BROTLI_DEFAULT_QUALITY: 11,
    BROTLI_PARAM_LGWIN: 2,
    BROTLI_MIN_WINDOW_BITS: 10,
    BROTLI_MAX_WINDOW_BITS: 24,
    BROTLI_LARGE_MAX_WINDOW_BITS: 30,
    BROTLI_DEFAULT_WINDOW: 22,
    BROTLI_PARAM_LGBLOCK: 3,
    BROTLI_MIN_INPUT_BLOCK_BITS: 16,
    BROTLI_MAX_INPUT_BLOCK_BITS: 24,
    BROTLI_PARAM_DISABLE_LITERAL_CONTEXT_MODELING: 4,
    BROTLI_PARAM_SIZE_HINT: 5,
    BROTLI_PARAM_LARGE_WINDOW: 6,
    BROTLI_PARAM_NPOSTFIX: 7,
    BROTLI_PARAM_NDIRECT: 8,
    BROTLI_DECODER_PARAM_DISABLE_RING_BUFFER_REALLOCATION: 0,
    BROTLI_DECODER_PARAM_LARGE_WINDOW: 1,
    // Zstd end directives & parameters
    ZSTD_e_continue: 0,
    ZSTD_e_flush: 1,
    ZSTD_e_end: 2,
    ZSTD_c_compressionLevel: 100,
    ZSTD_c_windowLog: 101,
    ZSTD_c_hashLog: 102,
    ZSTD_c_chainLog: 103,
    ZSTD_c_searchLog: 104,
    ZSTD_c_minMatch: 105,
    ZSTD_c_targetLength: 106,
    ZSTD_c_strategy: 107,
    ZSTD_c_enableLongDistanceMatching: 160,
    ZSTD_c_ldmHashLog: 161,
    ZSTD_c_ldmMinMatch: 162,
    ZSTD_c_ldmBucketSizeLog: 163,
    ZSTD_c_ldmHashRateLog: 164,
    ZSTD_c_contentSizeFlag: 200,
    ZSTD_c_checksumFlag: 201,
    ZSTD_c_dictIDFlag: 202,
    ZSTD_c_nbWorkers: 400,
    ZSTD_c_jobSize: 401,
    ZSTD_c_overlapLog: 402,
    ZSTD_d_windowLogMax: 100,
    ZSTD_fast: 1,
    ZSTD_dfast: 2,
    ZSTD_greedy: 3,
    ZSTD_lazy: 4,
    ZSTD_lazy2: 5,
    ZSTD_btlazy2: 6,
    ZSTD_btopt: 7,
    ZSTD_btultra: 8,
    ZSTD_btultra2: 9,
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

  function formatReceived(val) {
    if (val === null) return 'Received null';
    if (val === undefined) return 'Received undefined';
    if (typeof val === 'string') return `Received type string ('${val}')`;
    if (typeof val === 'boolean') return `Received type boolean (${val})`;
    if (typeof val === 'number') return `Received type number (${val})`;
    if (typeof val === 'function') return `Received function ${val.name}`;
    if (P.arrayIsArray(val)) return 'Received an instance of Array';
    if (typeof val === 'object') {
      const ctor = val.constructor && val.constructor.name;
      if (ctor && ctor !== 'Object') return `Received an instance of ${ctor}`;
      return 'Received an instance of Object';
    }
    return `Received type ${typeof val}`;
  }

  function invalidPropType(name, expected, val) {
    const kind = P.stringIncludes(name, '.') ? 'property' : 'argument';
    return createNodeError(
      'ERR_INVALID_ARG_TYPE',
      `The "${name}" ${kind} must be of type ${expected}. ${formatReceived(val)}`,
      TypeErrorCtor,
    );
  }

  function toBufferSource(input, name, allowString) {
    if (allowString && typeof input === 'string') return Buffer.from(input, 'utf8');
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
    if (input instanceof ArrayBufferCtor) {
      return new Uint8ArrayCtor(input);
    }
    const kind = P.stringIncludes(name, '.') ? 'property' : 'argument';
    const expected = allowString
      ? 'of type string or an instance of Buffer, TypedArray, DataView, or ArrayBuffer'
      : 'an instance of Buffer, TypedArray, DataView, or ArrayBuffer';
    throw createNodeError(
      'ERR_INVALID_ARG_TYPE',
      `The "${name}" ${kind} must be ${expected}. ${formatReceived(input)}`,
      TypeErrorCtor,
    );
  }

  function wrapArrayBuffer(ab) {
    return Buffer.from(ab);
  }

  function invokeAsyncCallback(fn, a, b, argc) {
    const invoke = () => {
      if (argc === 1) fn(a);
      else fn(a, b);
    };
    native.enqueueNextTick(invoke);
  }

  function checkFiniteRange(val, name, min, max, allowNaNDefault) {
    if (val === undefined) return undefined;
    if (typeof val !== 'number') {
      throw invalidPropType(name, 'number', val);
    }
    if (numberIsNaN(val)) {
      if (allowNaNDefault !== undefined) return allowNaNDefault;
      throw createNodeError(
        'ERR_OUT_OF_RANGE',
        `The value of "${name}" is out of range. It must be a finite number. Received NaN`,
        RangeErrorCtor,
      );
    }
    if (!numberIsFinite(val)) {
      throw createNodeError(
        'ERR_OUT_OF_RANGE',
        `The value of "${name}" is out of range. It must be a finite number. Received ${val}`,
        RangeErrorCtor,
      );
    }
    if (val < min || (max !== undefined && val > max)) {
      const bound = max !== undefined ? `>= ${min} and <= ${max}` : `>= ${min}`;
      throw createNodeError(
        'ERR_OUT_OF_RANGE',
        `The value of "${name}" is out of range. It must be ${bound}. Received ${val}`,
        RangeErrorCtor,
      );
    }
    return val;
  }

  function defaultFlushForMode(mode) {
    if (isBrotliMode(mode)) return constants.BROTLI_OPERATION_PROCESS;
    if (isZstdMode(mode)) return constants.ZSTD_e_continue;
    return constants.Z_NO_FLUSH;
  }

  function defaultFinishFlushForMode(mode) {
    if (isBrotliMode(mode)) return constants.BROTLI_OPERATION_FINISH;
    if (isZstdMode(mode)) return constants.ZSTD_e_end;
    return constants.Z_FINISH;
  }

  function defaultUserFlushForMode(mode) {
    if (isBrotliMode(mode)) return constants.BROTLI_OPERATION_FLUSH;
    if (isZstdMode(mode)) return constants.ZSTD_e_flush;
    return constants.Z_FULL_FLUSH;
  }

  function maxFlushForMode(mode) {
    if (isBrotliMode(mode)) return constants.BROTLI_OPERATION_EMIT_METADATA;
    if (isZstdMode(mode)) return constants.ZSTD_e_end;
    return constants.Z_BLOCK;
  }

  function validateFlushArg(val, name, mode) {
    const maxF = maxFlushForMode(mode);
    return checkFiniteRange(val, name, 0, maxF);
  }

  function parseCodecOptions(options, mode) {
    const opts = options && typeof options === 'object' ? options : null;
    const own = (k) => (opts !== null && P.objectHasOwn(opts, k) ? opts[k] : undefined);
    let level = constants.Z_DEFAULT_COMPRESSION;
    let windowBits = constants.Z_DEFAULT_WINDOWBITS;
    let memLevel = constants.Z_DEFAULT_MEMLEVEL;
    let strategy = constants.Z_DEFAULT_STRATEGY;
    let chunkSize = constants.Z_DEFAULT_CHUNK;
    let maxOutputLength = DEFAULT_MAX_OUTPUT;
    let flush = defaultFlushForMode(mode);
    let finishFlush = defaultFinishFlushForMode(mode);
    let dictionary = null;
    let pledgedSrcSize = -1;
    let info = false;
    const paramsPairs = [];

    const chunkSizeOpt = own('chunkSize');
    if (chunkSizeOpt !== undefined) {
      chunkSize = checkFiniteRange(chunkSizeOpt, 'options.chunkSize', 64, undefined);
    }
    for (const hwmKey of ['highWaterMark', 'readableHighWaterMark', 'writableHighWaterMark']) {
      const hwm = own(hwmKey);
      if (hwm !== undefined && hwm !== null) {
        if (!numberIsInteger(hwm) || hwm < 0) {
          throw createNodeError(
            'ERR_INVALID_ARG_VALUE',
            `The argument 'options.${hwmKey}' is invalid. Received ${hwm}`,
            TypeErrorCtor,
          );
        }
      }
    }
    const flushOpt = own('flush');
    if (flushOpt !== undefined) {
      flush = validateFlushArg(flushOpt, 'options.flush', mode);
    }
    const finishFlushOpt = own('finishFlush');
    if (finishFlushOpt !== undefined) {
      finishFlush = validateFlushArg(finishFlushOpt, 'options.finishFlush', mode);
    }
    const maxOutputOpt = own('maxOutputLength');
    if (maxOutputOpt !== undefined) {
      maxOutputLength = checkFiniteRange(maxOutputOpt, 'options.maxOutputLength', 0, kMaxLength);
    }
    const infoOpt = own('info');
    if (infoOpt !== undefined) {
      info = !!infoOpt;
    }

    if (isZlibMode(mode)) {
      const wb = own('windowBits');
      if (wb !== undefined) {
        if (typeof wb !== 'number') {
          throw invalidPropType('options.windowBits', 'number', wb);
        }
        const allowZero = mode === MODE_INFLATE || mode === MODE_UNZIP;
        if (!(allowZero && wb === 0)) {
          const minWb = mode === MODE_GZIP || mode === MODE_GUNZIP ? 9 : 8;
          checkFiniteRange(wb, 'options.windowBits', minWb, 15);
        }
        windowBits = wb;
      }
      const levelOpt = own('level');
      if (levelOpt !== undefined) {
        level = checkFiniteRange(levelOpt, 'options.level', -1, 9, constants.Z_DEFAULT_COMPRESSION);
      }
      const memLevelOpt = own('memLevel');
      if (memLevelOpt !== undefined) {
        memLevel = checkFiniteRange(memLevelOpt, 'options.memLevel', 1, 9);
      }
      const strategyOpt = own('strategy');
      if (strategyOpt !== undefined) {
        strategy = checkFiniteRange(
          strategyOpt,
          'options.strategy',
          0,
          4,
          constants.Z_DEFAULT_STRATEGY,
        );
      }
      const dictOpt = own('dictionary');
      if (dictOpt !== undefined) {
        dictionary = toBufferSource(dictOpt, 'options.dictionary', false);
      }
    } else if (isBrotliMode(mode)) {
      const paramsOpt = own('params');
      if (paramsOpt !== undefined) {
        if (paramsOpt === null || typeof paramsOpt !== 'object') {
          throw invalidPropType('options.params', 'Object', paramsOpt);
        }
        const keys = objectKeys(paramsOpt);
        for (let i = 0; i < keys.length; i++) {
          const k = keys[i];
          const v = paramsOpt[k];
          if (typeof v !== 'number' && typeof v !== 'boolean') {
            throw createNodeError(
              'ERR_INVALID_ARG_TYPE',
              `The "options.params[${k}]" property must be of type number or boolean. ${formatReceived(v)}`,
              TypeErrorCtor,
            );
          }
          const ki = P.Number(k);
          if (numberIsInteger(ki)) {
            P.arrayPush(paramsPairs, ki, typeof v === 'boolean' ? (v ? 1 : 0) : v);
          }
        }
      }
    } else if (isZstdMode(mode)) {
      const dictOpt = own('dictionary');
      if (dictOpt !== undefined) {
        dictionary = toBufferSource(dictOpt, 'options.dictionary', false);
      }
      const pledgedOpt = own('pledgedSrcSize');
      if (pledgedOpt !== undefined) {
        pledgedSrcSize = checkFiniteRange(
          pledgedOpt,
          'options.pledgedSrcSize',
          0,
          P.Number.MAX_SAFE_INTEGER,
        );
      }
      const paramsOpt = own('params');
      if (paramsOpt !== undefined) {
        if (paramsOpt === null || typeof paramsOpt !== 'object') {
          throw invalidPropType('options.params', 'Object', paramsOpt);
        }
        const keys = objectKeys(paramsOpt);
        for (let i = 0; i < keys.length; i++) {
          const k = keys[i];
          const v = paramsOpt[k];
          if (typeof v !== 'number' && typeof v !== 'boolean') {
            throw createNodeError(
              'ERR_INVALID_ARG_TYPE',
              `The "options.params[${k}]" property must be of type number or boolean. ${formatReceived(v)}`,
              TypeErrorCtor,
            );
          }
          const ki = P.Number(k);
          if (numberIsInteger(ki)) {
            P.arrayPush(paramsPairs, ki, typeof v === 'boolean' ? (v ? 1 : 0) : v);
          }
        }
      }
    }

    return {
      level,
      windowBits,
      memLevel,
      strategy,
      chunkSize,
      maxOutputLength,
      flush,
      finishFlush,
      dictionary,
      pledgedSrcSize,
      info,
      paramsPairs,
    };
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
    const parsed = parseCodecOptions(options, mode);
    const streamOpts = options && typeof options === 'object' ? options : undefined;
    reflectApply(Transform, this, [streamOpts]);
    this._zlibMode = mode;
    this._level = parsed.level;
    this._strategy = parsed.strategy;
    this._chunkSize = parsed.chunkSize;
    this._flushFlag = parsed.flush;
    this._finishFlush = parsed.finishFlush;
    this._pendingFlushes = [];
    this._closed = false;
    this._zlibClosed = false;
    this._bytesWritten = 0;
    this._endedDecompress = false;
    this._resumeStep = null;
    this._resumeCb = null;
    this._handle = native.zlibStreamCreate(mode, parsed);
    this._zlibHandle = this._handle;
  }

  ZlibBase.prototype._read = function _read(n) {
    if (this._resumeStep) {
      const step = this._resumeStep;
      this._resumeStep = null;
      this._resumeCb = null;
      step();
      return;
    }
    const Transform = ensureTransformCtor();
    Transform.prototype._read.call(this, n);
  };

  objectDefineProperty(ZlibBase.prototype, 'bytesWritten', {
    configurable: true,
    enumerable: true,
    get() {
      return this._bytesWritten;
    },
  });
  objectDefineProperty(ZlibBase.prototype, 'bytesRead', {
    configurable: true,
    enumerable: true,
    get() {
      return this._bytesWritten;
    },
  });

  ZlibBase.prototype._pushChunked = function _pushChunked(buf) {
    if (!buf || buf.length === 0 || this.destroyed) return;
    const cs = this._chunkSize || 16384;
    if (buf.length <= cs) {
      this.push(buf);
      return;
    }
    for (let off = 0; off < buf.length && !this.destroyed; off += cs) {
      const end = off + cs < buf.length ? off + cs : buf.length;
      this.push(buf.subarray(off, end));
    }
  };

  ZlibBase.prototype._processChunk = function _processChunk(chunk, flushFlag) {
    const bytes =
      chunk === null || chunk === undefined ? null : toBufferSource(chunk, 'buffer', true);
    const flag = flushFlag !== undefined ? flushFlag : this._finishFlush;
    if (this._closed || !this._handle) return Buffer.alloc(0);
    const res = native.zlibStreamProcess(this._handle, bytes, flag);
    this._bytesWritten = res.bytesWritten;
    return wrapArrayBuffer(res.buf);
  };

  const isSingleMemberDecomp = (m) =>
    m === MODE_INFLATE || m === MODE_INFLATE_RAW || m === MODE_BROTLI_DECOMPRESS;

  ZlibBase.prototype._stepProcess = function _stepProcess(bytes, flag, cb, isFinalFlush) {
    let offset = 0;
    const cs = this._chunkSize || 16384;
    const step = () => {
      if (this._closed || !this._handle || this.destroyed || this._endedDecompress) {
        if (isFinalFlush) this._releaseZlibHandle();
        cb();
        return;
      }
      try {
        while (true) {
          if (this._closed || !this._handle || this.destroyed) {
            if (isFinalFlush) this._releaseZlibHandle();
            cb();
            return;
          }
          const slice =
            bytes === null
              ? null
              : offset === 0
                ? bytes
                : offset < bytes.length
                  ? bytes.subarray(offset)
                  : null;
          const res = native.zlibStreamProcess(this._handle, slice, flag, cs);
          this._bytesWritten = res.bytesWritten;
          if (bytes !== null && res.consumed > 0) {
            offset += res.consumed;
          }
          let wantMore = true;
          const out = wrapArrayBuffer(res.buf);
          if (out.length > 0 && !this.destroyed) {
            wantMore = this.push(out);
          }
          if (!isFinalFlush && res.ended && isSingleMemberDecomp(this._zlibMode)) {
            this._endedDecompress = true;
            this.push(null);
            cb();
            return;
          }
          if (!res.hasMore) {
            if (isFinalFlush) this._releaseZlibHandle();
            cb();
            return;
          }
          if (!wantMore) {
            // Backpressure pause: resume only when downstream calls _read().
            this._resumeStep = step;
            this._resumeCb = cb;
            return;
          }
        }
      } catch (err) {
        this._resumeStep = null;
        this._resumeCb = null;
        this._releaseZlibHandle();
        cb(err);
      }
    };
    step();
  };

  ZlibBase.prototype._transform = function _transform(chunk, _enc, cb) {
    if (this._closed || !this._handle || this.destroyed) {
      cb();
      return;
    }
    const bytes = toBufferSource(chunk, 'chunk', true);
    const queuedOp =
      bytes.length === 0 && this._pendingFlushes.length > 0
        ? P.arrayShift(this._pendingFlushes)
        : undefined;
    const isQueuedParams = queuedOp !== undefined && typeof queuedOp === 'object';
    const isQueuedFlush = queuedOp !== undefined && !isQueuedParams;
    let flag = isQueuedFlush ? queuedOp : this._flushFlag;
    native.enqueueNextTick(() => {
      if (this._closed || !this._handle || this.destroyed) {
        cb();
        return;
      }
      if (isQueuedParams) {
        try {
          const res = native.zlibStreamParams(this._handle, queuedOp.level, queuedOp.strategy);
          if (res) {
            this._bytesWritten = res.bytesWritten;
            const out = wrapArrayBuffer(res.buf);
            if (out.length > 0 && !this.destroyed) {
              this._pushChunked(out);
            }
          }
          cb();
        } catch (err) {
          this._releaseZlibHandle();
          cb(err);
        }
        return;
      }
      if (this._endedDecompress) {
        cb();
        return;
      }
      const ws = this._writableState;
      const isCompressor =
        this._zlibMode === MODE_GZIP ||
        this._zlibMode === MODE_DEFLATE ||
        this._zlibMode === MODE_DEFLATE_RAW ||
        this._zlibMode === MODE_BROTLI_COMPRESS ||
        this._zlibMode === MODE_ZSTD_COMPRESS;
      if (
        isQueuedFlush &&
        isCompressor &&
        ws &&
        ws.ending &&
        ws.length === 0 &&
        ws.bufferedIndex >= ws.buffered.length
      ) {
        flag = this._finishFlush;
      }
      this._stepProcess(isQueuedFlush ? null : bytes, flag, cb, false);
    });
  };

  ZlibBase.prototype._flush = function _flush(cb) {
    if (this._closed || !this._handle || this.destroyed || this._endedDecompress) {
      this._releaseZlibHandle();
      cb();
      return;
    }
    native.enqueueNextTick(() => {
      if (this._closed || !this._handle || this.destroyed || this._endedDecompress) {
        this._releaseZlibHandle();
        cb();
        return;
      }
      this._stepProcess(null, this._finishFlush, cb, true);
    });
  };

  ZlibBase.prototype._releaseZlibHandle = function _releaseZlibHandle() {
    this._resumeStep = null;
    this._resumeCb = null;
    if (!this._closed) {
      this._closed = true;
      this._zlibClosed = true;
      if (this._handle) {
        native.zlibStreamClose(this._handle);
        this._handle = null;
        this._zlibHandle = null;
      }
    }
  };

  ZlibBase.prototype._destroy = function _destroy(err, cb) {
    this._releaseZlibHandle();
    if (typeof cb === 'function') cb(err);
  };

  ZlibBase.prototype.params = function params(level, strategy, callback) {
    checkFiniteRange(level, 'level', -1, 9);
    checkFiniteRange(strategy, 'strategy', 0, 4);
    this._level = level;
    this._strategy = strategy;
    if (this._closed || !this._handle || this.destroyed) {
      if (typeof callback === 'function') invokeAsyncCallback(callback, undefined, undefined, 1);
      return;
    }
    const ws = this._writableState;
    if (ws && (ws.ended || ws.ending)) {
      if (typeof callback === 'function') invokeAsyncCallback(callback, undefined, undefined, 1);
      return;
    }
    P.arrayPush(this._pendingFlushes, { level, strategy });
    this.write(Buffer.alloc(0), '', typeof callback === 'function' ? callback : undefined);
  };

  ZlibBase.prototype.flush = function flush(kind, cb) {
    if (typeof kind === 'function') {
      cb = kind;
      kind = defaultUserFlushForMode(this._zlibMode);
    } else if (kind === undefined) {
      kind = defaultUserFlushForMode(this._zlibMode);
    }
    const validKind = validateFlushArg(kind, 'kind', this._zlibMode);
    if (this._closed || !this._handle || this.destroyed) {
      if (typeof cb === 'function') invokeAsyncCallback(cb, undefined, undefined, 1);
      return;
    }
    const ws = this._writableState;
    if (ws && ws.ended) {
      if (typeof cb === 'function') invokeAsyncCallback(cb, undefined, undefined, 1);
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
    if (this._closed || !this._handle) return;
    // PR32-R2-P1-2: Discard any paused pre-reset backpressure continuation cleanly.
    const pendingCb = this._resumeCb;
    this._resumeStep = null;
    this._resumeCb = null;
    this._endedDecompress = false;
    this._bytesWritten = 0;
    native.zlibStreamReset(this._handle);
    if (typeof pendingCb === 'function') {
      pendingCb();
    }
  };

  ZlibBase.prototype.close = function close(cb) {
    this._releaseZlibHandle();
    if (!this.destroyed) {
      if (typeof cb === 'function') this.once('close', cb);
      this.destroy();
    } else if (typeof cb === 'function') {
      invokeAsyncCallback(cb, undefined, undefined, 1);
    }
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
  const BrotliCompress = makeStreamClass(MODE_BROTLI_COMPRESS, 'BrotliCompress');
  const BrotliDecompress = makeStreamClass(MODE_BROTLI_DECOMPRESS, 'BrotliDecompress');
  const ZstdCompress = makeStreamClass(MODE_ZSTD_COMPRESS, 'ZstdCompress');
  const ZstdDecompress = makeStreamClass(MODE_ZSTD_DECOMPRESS, 'ZstdDecompress');

  const modeToClass = [
    Deflate,
    Inflate,
    Gzip,
    Gunzip,
    DeflateRaw,
    InflateRaw,
    Unzip,
    BrotliCompress,
    BrotliDecompress,
    ZstdCompress,
    ZstdDecompress,
  ];

  function runOneShotSync(mode, input, options) {
    const bytes = toBufferSource(input, 'buffer', true);
    const parsed = parseCodecOptions(options, mode);
    if (!parsed.info) {
      // Fast path: execute one-shot compression/decompression directly through
      // the native handle without instantiating ZlibBase / loading node:stream.
      const handle = native.zlibStreamCreate(mode, parsed);
      try {
        const res = native.zlibStreamProcess(handle, bytes, parsed.finishFlush);
        return wrapArrayBuffer(res.buf);
      } finally {
        native.zlibStreamClose(handle);
      }
    }
    const Ctor = modeToClass[mode];
    const engine = new Ctor(options);
    try {
      const res = native.zlibStreamProcess(engine._handle, bytes, parsed.finishFlush);
      engine._bytesWritten = res.bytesWritten;
      engine._releaseZlibHandle();
      const buffer = wrapArrayBuffer(res.buf);
      return { buffer, engine };
    } catch (err) {
      engine._releaseZlibHandle();
      throw err;
    }
  }

  function runOneShotAsync(mode, input, options, callback) {
    if (typeof options === 'function') {
      callback = options;
      options = undefined;
    }
    if (typeof callback !== 'function') {
      throw invalidArgType('callback', 'function', callback);
    }
    const bytes = toBufferSource(input, 'buffer', true);
    const parsed = parseCodecOptions(options, mode);
    if (!parsed.info) {
      const handle = native.zlibStreamCreate(mode, parsed);
      invokeAsyncCallback(
        () => {
          let buf;
          try {
            const res = native.zlibStreamProcess(handle, bytes, parsed.finishFlush);
            native.zlibStreamClose(handle);
            buf = wrapArrayBuffer(res.buf);
          } catch (err) {
            native.zlibStreamClose(handle);
            callback(err);
            return;
          }
          callback(null, buf);
        },
        undefined,
        undefined,
        1,
      );
      return;
    }
    const Ctor = modeToClass[mode];
    const engine = new Ctor(options);
    invokeAsyncCallback(
      () => {
        let out;
        try {
          const res = native.zlibStreamProcess(engine._handle, bytes, parsed.finishFlush);
          engine._bytesWritten = res.bytesWritten;
          engine._releaseZlibHandle();
          out = { buffer: wrapArrayBuffer(res.buf), engine };
        } catch (err) {
          engine._releaseZlibHandle();
          callback(err);
          return;
        }
        callback(null, out);
      },
      undefined,
      undefined,
      1,
    );
  }

  function crc32(data, value) {
    if (value !== undefined && typeof value !== 'number') {
      throw invalidArgType('value', 'number', value);
    }
    if (value !== undefined && (!numberIsInteger(value) || value < 0 || value > 0xffffffff)) {
      throw createNodeError(
        'ERR_OUT_OF_RANGE',
        `The value of "value" is out of range. It must be >= 0 and <= 4294967295. Received ${value}`,
        RangeErrorCtor,
      );
    }
    return native.zlibCrc32(
      toBufferSource(data, 'data', true),
      value === undefined ? 0 : value >>> 0,
    );
  }

  const zlibModule = {
    crc32,
    deflateSync: (buf, opts) => runOneShotSync(MODE_DEFLATE, buf, opts),
    inflateSync: (buf, opts) => runOneShotSync(MODE_INFLATE, buf, opts),
    gzipSync: (buf, opts) => runOneShotSync(MODE_GZIP, buf, opts),
    gunzipSync: (buf, opts) => runOneShotSync(MODE_GUNZIP, buf, opts),
    deflateRawSync: (buf, opts) => runOneShotSync(MODE_DEFLATE_RAW, buf, opts),
    inflateRawSync: (buf, opts) => runOneShotSync(MODE_INFLATE_RAW, buf, opts),
    unzipSync: (buf, opts) => runOneShotSync(MODE_UNZIP, buf, opts),
    brotliCompressSync: (buf, opts) => runOneShotSync(MODE_BROTLI_COMPRESS, buf, opts),
    brotliDecompressSync: (buf, opts) => runOneShotSync(MODE_BROTLI_DECOMPRESS, buf, opts),
    zstdCompressSync: (buf, opts) => runOneShotSync(MODE_ZSTD_COMPRESS, buf, opts),
    zstdDecompressSync: (buf, opts) => runOneShotSync(MODE_ZSTD_DECOMPRESS, buf, opts),
    deflate: (buf, opts, cb) => runOneShotAsync(MODE_DEFLATE, buf, opts, cb),
    inflate: (buf, opts, cb) => runOneShotAsync(MODE_INFLATE, buf, opts, cb),
    gzip: (buf, opts, cb) => runOneShotAsync(MODE_GZIP, buf, opts, cb),
    gunzip: (buf, opts, cb) => runOneShotAsync(MODE_GUNZIP, buf, opts, cb),
    deflateRaw: (buf, opts, cb) => runOneShotAsync(MODE_DEFLATE_RAW, buf, opts, cb),
    inflateRaw: (buf, opts, cb) => runOneShotAsync(MODE_INFLATE_RAW, buf, opts, cb),
    unzip: (buf, opts, cb) => runOneShotAsync(MODE_UNZIP, buf, opts, cb),
    brotliCompress: (buf, opts, cb) => runOneShotAsync(MODE_BROTLI_COMPRESS, buf, opts, cb),
    brotliDecompress: (buf, opts, cb) => runOneShotAsync(MODE_BROTLI_DECOMPRESS, buf, opts, cb),
    zstdCompress: (buf, opts, cb) => runOneShotAsync(MODE_ZSTD_COMPRESS, buf, opts, cb),
    zstdDecompress: (buf, opts, cb) => runOneShotAsync(MODE_ZSTD_DECOMPRESS, buf, opts, cb),
    Gzip,
    Gunzip,
    Deflate,
    Inflate,
    DeflateRaw,
    InflateRaw,
    Unzip,
    BrotliCompress,
    BrotliDecompress,
    ZstdCompress,
    ZstdDecompress,
    createGzip: (opts) => new Gzip(opts),
    createGunzip: (opts) => new Gunzip(opts),
    createDeflate: (opts) => new Deflate(opts),
    createInflate: (opts) => new Inflate(opts),
    createDeflateRaw: (opts) => new DeflateRaw(opts),
    createInflateRaw: (opts) => new InflateRaw(opts),
    createUnzip: (opts) => new Unzip(opts),
    createBrotliCompress: (opts) => new BrotliCompress(opts),
    createBrotliDecompress: (opts) => new BrotliDecompress(opts),
    createZstdCompress: (opts) => new ZstdCompress(opts),
    createZstdDecompress: (opts) => new ZstdDecompress(opts),
    // Legacy top-level Z_* constants (still exported in Node.js v24)
    Z_NO_FLUSH: constants.Z_NO_FLUSH,
    Z_PARTIAL_FLUSH: constants.Z_PARTIAL_FLUSH,
    Z_SYNC_FLUSH: constants.Z_SYNC_FLUSH,
    Z_FULL_FLUSH: constants.Z_FULL_FLUSH,
    Z_FINISH: constants.Z_FINISH,
    Z_BLOCK: constants.Z_BLOCK,
    Z_TREES: constants.Z_TREES,
    Z_OK: constants.Z_OK,
    Z_STREAM_END: constants.Z_STREAM_END,
    Z_NEED_DICT: constants.Z_NEED_DICT,
    Z_ERRNO: constants.Z_ERRNO,
    Z_STREAM_ERROR: constants.Z_STREAM_ERROR,
    Z_DATA_ERROR: constants.Z_DATA_ERROR,
    Z_MEM_ERROR: constants.Z_MEM_ERROR,
    Z_BUF_ERROR: constants.Z_BUF_ERROR,
    Z_VERSION_ERROR: constants.Z_VERSION_ERROR,
    Z_NO_COMPRESSION: constants.Z_NO_COMPRESSION,
    Z_BEST_SPEED: constants.Z_BEST_SPEED,
    Z_BEST_COMPRESSION: constants.Z_BEST_COMPRESSION,
    Z_DEFAULT_COMPRESSION: constants.Z_DEFAULT_COMPRESSION,
    Z_FILTERED: constants.Z_FILTERED,
    Z_HUFFMAN_ONLY: constants.Z_HUFFMAN_ONLY,
    Z_RLE: constants.Z_RLE,
    Z_FIXED: constants.Z_FIXED,
    Z_DEFAULT_STRATEGY: constants.Z_DEFAULT_STRATEGY,
    Z_MIN_WINDOWBITS: constants.Z_MIN_WINDOWBITS,
    Z_MAX_WINDOWBITS: constants.Z_MAX_WINDOWBITS,
    Z_DEFAULT_WINDOWBITS: constants.Z_DEFAULT_WINDOWBITS,
    Z_MIN_CHUNK: constants.Z_MIN_CHUNK,
    Z_MAX_CHUNK: constants.Z_MAX_CHUNK,
    Z_DEFAULT_CHUNK: constants.Z_DEFAULT_CHUNK,
    Z_MIN_MEMLEVEL: constants.Z_MIN_MEMLEVEL,
    Z_MAX_MEMLEVEL: constants.Z_MAX_MEMLEVEL,
    Z_DEFAULT_MEMLEVEL: constants.Z_DEFAULT_MEMLEVEL,
    Z_MIN_LEVEL: constants.Z_MIN_LEVEL,
    Z_MAX_LEVEL: constants.Z_MAX_LEVEL,
    Z_DEFAULT_LEVEL: constants.Z_DEFAULT_LEVEL,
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
