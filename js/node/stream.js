// workerlet node:stream, node:stream/promises, node:stream/web, and
// node:stream/consumers lazy .rodata slice (PROTO-ISO-01).

export function initNodeStreamModules(P, native, globalsState) {
  const {
    Promise: PromiseCtor,
    TypeError: TypeErrorCtor,
    RangeError: RangeErrorCtor,
    objectDefineProperty,
    objectSetPrototypeOf,
    arrayIsArray,
    arrayPush,
    arrayPop,
    arrayShift,
    arrayUnshift,
    arraySlice,
    arraySplice,
    arrayConcat,
    arrayJoin,
    stringSlice,
    stringToLowerCase,
    reflectApply,
    createNodeError,
    invalidArgType,
    getOpt,
    safeViewCopyToArrayBuffer,
    symAsyncIterator,
    symIterator,
    symHasInstance,
    symDispose,
  } = P;
  const { Buffer } = globalsState.bufferModule;
  const { EventEmitter } = native.getBuiltinModule('node:events');

  let defaultHighWaterMarkBytes = 16384;
  let defaultHighWaterMarkObjectMode = 16;

  function getDefaultHighWaterMark(objectMode) {
    const slot = objectMode ? 2 : 1;
    const fallback = objectMode ? defaultHighWaterMarkObjectMode : defaultHighWaterMarkBytes;
    return native && typeof native.getCompatOverride === 'function'
      ? native.getCompatOverride(slot, fallback)
      : fallback;
  }

  function setDefaultHighWaterMark(objectMode, value) {
    if (typeof objectMode !== 'boolean') {
      throw invalidArgType('objectMode', 'boolean', objectMode);
    }
    if (typeof value !== 'number') {
      throw invalidArgType('value', 'number', value);
    }
    if (!P.numberIsInteger(value) || value < 0 || value > 0x7fffffff) {
      throw createNodeError(
        'ERR_OUT_OF_RANGE',
        `The value of "value" is out of range. It must be >= 0 and <= 2147483647. Received ${value}`,
        RangeErrorCtor,
      );
    }
    if (native && typeof native.setCompatOverride === 'function') {
      native.setCompatOverride(objectMode ? 2 : 1, value);
    } else if (objectMode) {
      defaultHighWaterMarkObjectMode = value;
    } else {
      defaultHighWaterMarkBytes = value;
    }
  }

  function viewToBuffer(view) {
    if (Buffer.isBuffer(view)) return view;
    const isDv = view instanceof P.DataView;
    const ab = isDv ? P.dataViewBufferGet(view) : P.typedArrayBufferGet(view);
    const bo = isDv ? P.dataViewByteOffsetGet(view) : P.typedArrayByteOffsetGet(view);
    const bl = isDv ? P.dataViewByteLengthGet(view) : P.typedArrayByteLengthGet(view);
    return Buffer.from(ab, bo, bl);
  }

  function validateHighWaterMark(hwm) {
    if (typeof hwm !== 'number' || P.numberIsNaN(hwm) || hwm < 0) {
      throw createNodeError(
        'ERR_INVALID_ARG_VALUE',
        `The property 'options.highWaterMark' is invalid. Received ${hwm}`,
        RangeErrorCtor,
      );
    }
    return P.mathFloor(hwm);
  }

  let cachedStringDecoderCtor = null;
  function getStringDecoderCtor() {
    if (!cachedStringDecoderCtor) {
      const mod = native.getBuiltinModule('node:string_decoder');
      cachedStringDecoderCtor = mod && mod.StringDecoder ? mod.StringDecoder : null;
    }
    return cachedStringDecoderCtor;
  }

  function createAbortError(signal) {
    const err = createNodeError('ABORT_ERR', 'The operation was aborted');
    err.name = 'AbortError';
    if (signal && signal.reason !== undefined) {
      err.cause = signal.reason;
    }
    return err;
  }

  // ---- Stream base (callable with or without `new`) ----
  function Stream() {
    if (!(this instanceof Stream)) return new Stream();
    reflectApply(EventEmitter, this, []);
  }
  objectSetPrototypeOf(Stream.prototype, EventEmitter.prototype);
  objectSetPrototypeOf(Stream, EventEmitter);

  Stream.prototype.pipe = function pipe(dest, options) {
    const source = this;
    const shouldEnd = getOpt(options, 'end') !== false;
    function ondata(chunk) {
      if (dest.writable !== false && dest.write(chunk) === false && source.pause) {
        source.pause();
      }
    }
    function ondrain() {
      if (source.readable && source.resume) source.resume();
    }
    let didEnd = false;
    function onend() {
      if (didEnd) return;
      didEnd = true;
      if (shouldEnd) {
        if (typeof dest.end === 'function') dest.end();
      }
    }
    let cleaned = false;
    function cleanup() {
      if (cleaned) return;
      cleaned = true;
      source.removeListener('data', ondata);
      dest.removeListener('drain', ondrain);
      source.removeListener('end', onend);
      source.removeListener('close', cleanup);
      dest.removeListener('close', cleanup);
      if (source._readableState && source._readableState.pipes) {
        const pipes = source._readableState.pipes;
        for (let i = pipes.length - 1; i >= 0; i--) {
          if (pipes[i].cleanup === cleanup) {
            arraySplice(pipes, i, 1);
            break;
          }
        }
      }
    }
    if (source._readableState) {
      arrayPush(source._readableState.pipes, { dest, cleanup });
    }
    source.on('data', ondata);
    dest.on('drain', ondrain);
    source.on('end', onend);
    source.on('close', cleanup);
    dest.on('close', cleanup);
    dest.emit('pipe', source);
    return dest;
  };

  // ---- Readable (callable with or without `new`) ----
  function Readable(options) {
    if (!(this instanceof Readable)) return new Readable(options);
    reflectApply(Stream, this, []);
    if (this._readableState) return;
    const isDuplex = this instanceof Duplex;
    const rObjOpt = getOpt(options, 'readableObjectMode');
    const objOpt = getOpt(options, 'objectMode');
    const objectMode = isDuplex && rObjOpt !== undefined ? !!rObjOpt : !!objOpt;

    const rHwmOpt = getOpt(options, 'readableHighWaterMark');
    const hwmOpt = getOpt(options, 'highWaterMark');
    const rawHwm = isDuplex && rHwmOpt !== undefined ? rHwmOpt : hwmOpt;
    const highWaterMark =
      rawHwm !== undefined ? validateHighWaterMark(rawHwm) : getDefaultHighWaterMark(objectMode);

    const encOpt = getOpt(options, 'encoding');
    const readOpt = getOpt(options, 'read');
    const destroyOpt = getOpt(options, 'destroy');
    const signalOpt = getOpt(options, 'signal');
    const autoDestroyOpt = getOpt(options, 'autoDestroy');
    const emitCloseOpt = getOpt(options, 'emitClose');

    this.readable = true;
    this.readableEnded = false;
    this.readableObjectMode = objectMode;
    this.readableHighWaterMark = highWaterMark;
    this.destroyed = false;
    this._readableState = {
      buffer: [],
      pipes: [],
      ended: false,
      endEmitted: false,
      reading: false,
      readingMore: false,
      flowing: null,
      encoding: null,
      decoder: null,
      objectMode,
      highWaterMark,
      errored: null,
      destroyed: false,
      closed: false,
      didRead: false,
      emittedReadable: false,
      needReadable: false,
      resumeScheduled: false,
      readableListening: false,
      autoDestroy: autoDestroyOpt !== undefined ? !!autoDestroyOpt : true,
      emitClose: emitCloseOpt !== undefined ? !!emitCloseOpt : true,
    };
    if (encOpt !== undefined && encOpt !== null) {
      this.setEncoding(encOpt);
    }
    if (typeof readOpt === 'function') this._read = readOpt;
    if (typeof destroyOpt === 'function') this._destroy = destroyOpt;
    // Duplex attaches options.signal AFTER _writableState is initialized.
    if (!isDuplex && signalOpt !== undefined) {
      addAbortSignal(signalOpt, this);
    }
  }
  objectSetPrototypeOf(Readable.prototype, Stream.prototype);
  objectSetPrototypeOf(Readable, Stream);

  objectDefineProperty(Readable.prototype, 'readableLength', {
    configurable: true,
    get() {
      const buf = this._readableState.buffer;
      if (this._readableState.objectMode) return buf.length;
      let total = 0;
      for (let i = 0; i < buf.length; i++) total += buf[i].length;
      return total;
    },
  });

  objectDefineProperty(Readable.prototype, 'readableFlowing', {
    configurable: true,
    get() {
      return this._readableState.flowing;
    },
    set(state) {
      if (this._readableState) this._readableState.flowing = state;
    },
  });

  objectDefineProperty(Readable.prototype, 'readableAborted', {
    configurable: true,
    get() {
      const st = this._readableState;
      return !!(st && st.destroyed && !st.endEmitted);
    },
  });

  objectDefineProperty(Readable.prototype, 'readableDidRead', {
    configurable: true,
    get() {
      return !!(this._readableState && this._readableState.didRead);
    },
  });

  objectDefineProperty(Readable.prototype, 'readableEncoding', {
    configurable: true,
    get() {
      return this._readableState ? this._readableState.encoding : null;
    },
  });

  objectDefineProperty(Readable.prototype, 'closed', {
    configurable: true,
    get() {
      return !!(this._readableState && this._readableState.closed);
    },
  });

  objectDefineProperty(Readable.prototype, 'errored', {
    configurable: true,
    get() {
      return this._readableState ? this._readableState.errored : null;
    },
  });

  Readable.prototype._read = function _read(_size) {};

  Readable.prototype._destroy = function _destroy(err, cb) {
    if (typeof cb === 'function') cb(err);
  };

  Readable.prototype.setEncoding = function setEncoding(encoding) {
    if (encoding !== undefined && encoding !== null && !Buffer.isEncoding(encoding)) {
      throw createNodeError('ERR_UNKNOWN_ENCODING', `Unknown encoding: ${encoding}`, TypeErrorCtor);
    }
    const st = this._readableState;
    const norm = encoding ? stringToLowerCase(P.String(encoding)) : 'utf8';
    st.encoding = norm;
    const SDCtor = getStringDecoderCtor();
    st.decoder = SDCtor ? new SDCtor(norm) : null;
    // PR31-RA-P2-2: transcode and concatenate pre-buffered Buffer chunks into the new encoding.
    if (st.buffer.length > 0 && !st.objectMode) {
      let combined = '';
      for (let i = 0; i < st.buffer.length; i++) {
        const entry = st.buffer[i];
        if (Buffer.isBuffer(entry)) {
          combined += st.decoder ? st.decoder.write(entry) : entry.toString(norm);
        } else {
          combined += P.String(entry);
        }
      }
      st.buffer = combined.length > 0 ? [combined] : [];
    }
    return this;
  };

  Readable.prototype._resumeTransformIfNeeded = function _resumeTransformIfNeeded() {
    const ts = this._transformState;
    const rSt = this._readableState;
    if (
      ts &&
      ts.writecb &&
      !this.destroyed &&
      (this.readableLength === 0 || this.readableLength < rSt.highWaterMark)
    ) {
      const cb = ts.writecb;
      ts.writecb = null;
      cb();
    }
  };

  Readable.prototype.push = function push(chunk, encoding) {
    const st = this._readableState;
    st.reading = false;
    if (chunk === null) {
      if (st.decoder) {
        const tail = st.decoder.end();
        if (tail && tail.length > 0) {
          if (st.flowing && st.buffer.length === 0) {
            st.didRead = true;
            this.emit('data', tail);
          } else {
            arrayPush(st.buffer, tail);
          }
        }
      }
      st.ended = true;
      this.readableEnded = true;
      if (st.flowing && st.buffer.length === 0 && !st.endEmitted) {
        this._emitEnd();
      } else if (this.listenerCount('readable') > 0) {
        st.emittedReadable = true;
        this.emit('readable');
      }
      return false;
    }
    let item = chunk;
    if (!st.objectMode) {
      if (typeof chunk === 'string') {
        if (st.decoder) {
          const b = Buffer.from(chunk, encoding || 'utf8');
          item = st.decoder.write(b);
          if (item.length === 0) return this.readableLength < st.highWaterMark;
        } else {
          item = st.encoding ? chunk : Buffer.from(chunk, encoding || 'utf8');
        }
      } else if (Buffer.isBuffer(chunk) || P.arrayBufferIsView(chunk)) {
        const b = viewToBuffer(chunk);
        if (st.decoder) {
          item = st.decoder.write(b);
          if (item.length === 0) return this.readableLength < st.highWaterMark;
        } else {
          item = st.encoding ? b.toString(st.encoding) : b;
        }
      } else if (chunk !== undefined) {
        this.destroy(
          invalidArgType('chunk', 'string or an instance of Buffer or Uint8Array', chunk),
        );
        return false;
      }
      if (item === undefined || item.length === 0) {
        return this.readableLength < st.highWaterMark;
      }
    }
    // PR31-RA-P1-3: allow direct flowing emission even when highWaterMark === 0
    // (as long as we are not synchronously inside _read() or a scheduled resume),
    // preventing highWaterMark: 0 flowing streams from deadlocking.
    if (st.flowing && st.buffer.length === 0 && !st.sync && !st.resumeScheduled) {
      st.didRead = true;
      this.emit('data', item);
      if (st.flowing && !st.sync && !this.destroyed && !st.ended && !st.resumeScheduled) {
        st.resumeScheduled = true;
        native.enqueueNextTick(() => {
          st.resumeScheduled = false;
          this._flow();
        });
      }
      return this.readableLength < st.highWaterMark || (st.flowing && this.readableLength === 0);
    }
    arrayPush(st.buffer, item);
    if (this.listenerCount('readable') > 0) {
      st.emittedReadable = true;
      this.emit('readable');
    }
    return this.readableLength < st.highWaterMark;
  };

  Readable.prototype.unshift = function unshift(chunk, encoding) {
    if (chunk === null) return;
    const st = this._readableState;
    let item = chunk;
    if (!st.objectMode) {
      if (typeof chunk === 'string') {
        item = st.encoding ? chunk : Buffer.from(chunk, encoding || 'utf8');
      } else if (Buffer.isBuffer(chunk) || P.arrayBufferIsView(chunk)) {
        const b = viewToBuffer(chunk);
        item = st.encoding ? b.toString(st.encoding) : b;
      }
      if (item === undefined || item.length === 0) return;
    }
    arrayUnshift(st.buffer, item);
    if (st.flowing && !st.sync && !st.resumeScheduled && !this.destroyed) {
      st.resumeScheduled = true;
      native.enqueueNextTick(() => {
        st.resumeScheduled = false;
        this._flow();
      });
    }
  };

  Readable.prototype._emitEnd = function _emitEnd() {
    const st = this._readableState;
    if (st.endEmitted) return;
    st.endEmitted = true;
    this.readableEnded = true;
    this.readable = false;
    this.emit('end');
    if (!this.destroyed && st.autoDestroy) {
      if (!this._writableState) {
        this.destroy();
      } else if (this._writableState.finished) {
        this.destroy();
      } else if (this.allowHalfOpen === false && !this._writableState.ending) {
        this.end();
      }
    }
  };

  Readable.prototype._maybeRead = function _maybeRead() {
    const st = this._readableState;
    if (st.reading || st.ended || this.destroyed) return;
    st.reading = true;
    st.sync = true;
    try {
      this._read(st.highWaterMark);
    } finally {
      st.sync = false;
    }
  };

  Readable.prototype.read = function read(n) {
    const st = this._readableState;
    st.didRead = true;
    st.emittedReadable = false;
    if (n === 0) {
      if (st.buffer.length === 0 && !st.ended) {
        this._maybeRead();
      }
      return null;
    }
    if (
      (st.buffer.length === 0 || (n !== undefined && !st.objectMode && this.readableLength < n)) &&
      !st.ended
    ) {
      this._maybeRead();
    }
    if (st.buffer.length === 0) {
      if (st.ended && !st.endEmitted) {
        native.enqueueNextTick(() => this._emitEnd());
      }
      return null;
    }
    let out;
    if (st.objectMode || n === undefined) {
      if (st.objectMode) {
        out = arrayShift(st.buffer);
      } else if (st.buffer.length === 1) {
        out = arrayShift(st.buffer);
      } else {
        const all = st.buffer;
        st.buffer = [];
        out = typeof all[0] === 'string' ? arrayJoin(all, '') : Buffer.concat(all);
      }
    } else {
      if (n < 0 || !P.numberIsFinite(n)) {
        return null;
      }
      const avail = this.readableLength;
      if (avail < n && !st.ended) {
        return null;
      }
      const want = avail < n ? avail : n;
      const first = st.buffer[0];
      if (typeof first === 'string') {
        if (first.length === want) {
          out = arrayShift(st.buffer);
        } else if (first.length > want) {
          out = stringSlice(first, 0, want);
          st.buffer[0] = stringSlice(first, want);
        } else {
          const parts = [];
          let rem = want;
          while (rem > 0 && st.buffer.length > 0) {
            const cur = st.buffer[0];
            if (cur.length <= rem) {
              arrayPush(parts, arrayShift(st.buffer));
              rem -= cur.length;
            } else {
              arrayPush(parts, stringSlice(cur, 0, rem));
              st.buffer[0] = stringSlice(cur, rem);
              rem = 0;
            }
          }
          out = arrayJoin(parts, '');
        }
      } else {
        const sliceBuf = (buf, a, b) => {
          const sub = P.safeUint8Subarray(buf, a, b);
          if (Buffer.isBuffer(buf)) objectSetPrototypeOf(sub, Buffer.prototype);
          return sub;
        };
        if (first.length === want) {
          out = arrayShift(st.buffer);
        } else if (first.length > want) {
          out = sliceBuf(first, 0, want);
          st.buffer[0] = sliceBuf(first, want);
        } else {
          const parts = [];
          let rem = want;
          while (rem > 0 && st.buffer.length > 0) {
            const cur = st.buffer[0];
            if (cur.length <= rem) {
              arrayPush(parts, arrayShift(st.buffer));
              rem -= cur.length;
            } else {
              arrayPush(parts, sliceBuf(cur, 0, rem));
              st.buffer[0] = sliceBuf(cur, rem);
              rem = 0;
            }
          }
          out = Buffer.concat(parts, want);
        }
      }
    }
    this._resumeTransformIfNeeded();
    if (!st.ended && !this.destroyed && this.readableLength < st.highWaterMark) {
      this._maybeRead();
    }
    if (st.buffer.length === 0 && st.ended && !st.endEmitted) {
      native.enqueueNextTick(() => this._emitEnd());
    }
    return out;
  };

  Readable.prototype.isPaused = function isPaused() {
    return this._readableState.flowing === false;
  };

  Readable.prototype.pause = function pause() {
    if (this._readableState.flowing !== false) {
      this._readableState.flowing = false;
      this.emit('pause');
    }
    return this;
  };

  Readable.prototype.resume = function resume() {
    const st = this._readableState;
    if (!st.flowing) {
      st.flowing = true;
      this.emit('resume');
    }
    if (!st.resumeScheduled) {
      st.resumeScheduled = true;
      native.enqueueNextTick(() => {
        st.resumeScheduled = false;
        this._flow();
      });
    }
    return this;
  };

  Readable.prototype.unpipe = function unpipe(dest) {
    const st = this._readableState;
    if (!st || st.pipes.length === 0) return this;
    if (dest === undefined) {
      const list = arraySlice(st.pipes);
      st.pipes.length = 0;
      for (let i = 0; i < list.length; i++) {
        list[i].cleanup();
        list[i].dest.emit('unpipe', this, { hasUnpiped: true });
      }
      if (this.listenerCount('data') === 0) st.flowing = false;
      return this;
    }
    for (let i = st.pipes.length - 1; i >= 0; i--) {
      if (st.pipes[i].dest === dest) {
        const entry = st.pipes[i];
        arraySplice(st.pipes, i, 1);
        entry.cleanup();
        dest.emit('unpipe', this, { hasUnpiped: true });
      }
    }
    if (st.pipes.length === 0 && this.listenerCount('data') === 0) st.flowing = false;
    return this;
  };

  Readable.prototype.wrap = function wrap(stream) {
    let paused = false;
    stream.on('end', () => {
      if (!this._readableState.ended) this.push(null);
    });
    stream.on('data', (chunk) => {
      if (
        !this._readableState.objectMode &&
        chunk != null &&
        typeof chunk.length === 'number' &&
        chunk.length === 0
      ) {
        return;
      }
      if (!this.push(chunk) && typeof stream.pause === 'function') {
        paused = true;
        stream.pause();
      }
    });
    stream.on('error', (err) => {
      if (this._readableState.autoDestroy) this.destroy(err);
      else this.emit('error', err);
    });
    stream.on('close', () => {
      if (!this._readableState.ended && !this.destroyed) this.destroy();
    });
    this._read = () => {
      if (paused && typeof stream.resume === 'function') {
        paused = false;
        stream.resume();
      }
    };
    return this;
  };

  Readable.prototype._flow = function _flow() {
    const st = this._readableState;
    while (st.flowing && !this.destroyed) {
      if (st.buffer.length === 0 && !st.ended) {
        const prevLen = st.buffer.length;
        const prevEnded = st.ended;
        this._maybeRead();
        if (st.buffer.length === prevLen && st.ended === prevEnded) break;
      }
      if (st.buffer.length > 0) {
        const chunk = arrayShift(st.buffer);
        st.didRead = true;
        this.emit('data', chunk);
        this._resumeTransformIfNeeded();
      } else if (st.ended) {
        this._emitEnd();
        break;
      } else {
        break;
      }
    }
  };

  Readable.prototype.on = Readable.prototype.addListener = function on(ev, fn) {
    reflectApply(EventEmitter.prototype.on, this, [ev, fn]);
    if (ev === 'data' && this._readableState.flowing !== false) {
      this.resume();
    } else if (ev === 'readable') {
      const st = this._readableState;
      st.readableListening = true;
      st.needReadable = true;
      if (st.flowing) st.flowing = false;
      native.enqueueNextTick(() => {
        if (this.destroyed || this.listenerCount('readable') === 0) return;
        if (st.buffer.length > 0) {
          if (!st.emittedReadable) {
            st.emittedReadable = true;
            this.emit('readable');
          }
        } else if (st.ended && !st.endEmitted) {
          this._emitEnd();
        } else if (!st.reading && !st.ended) {
          this.read(0);
        }
      });
    }
    return this;
  };

  Readable.prototype.destroy = function destroy(err) {
    if (this.destroyed) return this;
    this.destroyed = true;
    const st = this._readableState;
    st.destroyed = true;
    this.readable = false;
    if (err) st.errored = err;
    native.enqueueNextTick(() => {
      this._destroy(err || null, (dErr) => {
        const finalErr = dErr || err;
        if (finalErr) this.emit('error', finalErr);
        st.closed = true;
        if (st.emitClose) this.emit('close');
      });
    });
    return this;
  };

  if (symDispose) {
    Readable.prototype[symDispose] = function disposeReadable() {
      if (!this.destroyed) this.destroy();
    };
  }

  Readable.prototype[symAsyncIterator] = async function* asyncIterator() {
    const queue = [];
    const waiters = [];
    let ended = this._readableState.endEmitted || this.destroyed;
    let err = this._readableState.errored;

    const onData = (chunk) => {
      if (waiters.length > 0) {
        arrayShift(waiters).resolve({ value: chunk, done: false });
      } else {
        arrayPush(queue, chunk);
        // PR31-P0-4: pause upstream while consumer is busy to prevent unbounded queue OOM.
        this.pause();
      }
    };
    const onEnd = () => {
      ended = true;
      while (waiters.length > 0) arrayShift(waiters).resolve({ value: undefined, done: true });
    };
    const onClose = () => {
      ended = true;
      if (!err && this._readableState.errored) err = this._readableState.errored;
      while (waiters.length > 0) {
        const w = arrayShift(waiters);
        if (err) w.reject(err);
        else w.resolve({ value: undefined, done: true });
      }
    };
    const onError = (e) => {
      err = e;
      ended = true;
      while (waiters.length > 0) arrayShift(waiters).reject(e);
    };
    this.on('data', onData);
    this.once('end', onEnd);
    this.once('close', onClose);
    this.once('error', onError);
    try {
      while (true) {
        if (queue.length > 0) {
          yield arrayShift(queue);
          continue;
        }
        if (err) throw err;
        if (ended) return;
        if (this.isPaused()) this.resume();
        const next = await new PromiseCtor((resolve, reject) =>
          arrayPush(waiters, { resolve, reject }),
        );
        if (next.done) return;
        yield next.value;
      }
    } finally {
      this.removeListener('data', onData);
      this.removeListener('end', onEnd);
      this.removeListener('close', onClose);
      this.removeListener('error', onError);
      if (!this.destroyed && !this._readableState.endEmitted) {
        this.destroy();
      }
    }
  };

  // ---- Readable functional helpers (Node 18+ iterator operators, non-enumerable & non-constructible) ----
  const noop = () => {};

  function parseOperatorOptions(options) {
    if (options === undefined || options === null) return { signal: undefined, concurrency: 1 };
    if (typeof options !== 'object') throw invalidArgType('options', 'Object', options);
    const signal = getOpt(options, 'signal');
    if (signal !== undefined) {
      if (signal === null || typeof signal !== 'object' || !('aborted' in signal)) {
        throw invalidArgType('options.signal', 'an instance of AbortSignal', signal);
      }
    }
    const conc = getOpt(options, 'concurrency');
    let concurrency = 1;
    if (conc !== undefined) {
      if (typeof conc !== 'number') throw invalidArgType('options.concurrency', 'number', conc);
      if (!P.numberIsFinite(conc) || conc < 1) {
        throw createNodeError(
          'ERR_OUT_OF_RANGE',
          `The value of "options.concurrency" is out of range. It must be >= 1. Received ${conc}`,
          RangeErrorCtor,
        );
      }
      concurrency = P.mathFloor(conc);
    }
    return { signal, concurrency };
  }

  function toLimitInt(limit) {
    const num = P.Number(limit);
    if (P.numberIsNaN(num) || num === 0) return 0;
    if (num === Infinity) return Infinity;
    if (num < 0) {
      throw createNodeError(
        'ERR_OUT_OF_RANGE',
        `The value of "limit" is out of range. It must be >= 0. Received ${limit}`,
        RangeErrorCtor,
      );
    }
    return P.mathTrunc(num);
  }

  function createAbortScope(signal, onAbortNotify) {
    const ac = new P.AbortController();
    let abortReject = null;
    let abortedErr = null;
    let hasAborted = false;
    const abortPromise = signal
      ? new PromiseCtor((_, reject) => {
          abortReject = reject;
        })
      : null;
    if (abortPromise) P.promiseThen(abortPromise, noop, noop);

    const onAbort = () => {
      if (hasAborted) return;
      hasAborted = true;
      abortedErr = createAbortError(signal);
      if (!ac.signal.aborted) ac.abort(abortedErr);
      if (abortReject) abortReject(abortedErr);
      if (onAbortNotify) onAbortNotify();
    };
    if (signal) {
      if (signal.aborted) {
        onAbort();
      } else if (typeof signal.addEventListener === 'function') {
        signal.addEventListener('abort', onAbort, { __proto__: null, once: true });
      }
    }
    return {
      signal: ac.signal,
      check() {
        if (hasAborted) throw abortedErr;
        if (signal && signal.aborted) {
          onAbort();
          throw abortedErr;
        }
      },
      race(promise) {
        if (!abortPromise) return promise;
        if (hasAborted) {
          P.promiseThen(promise, noop, noop);
          return P.promiseReject(abortedErr);
        }
        P.promiseThen(promise, noop, noop);
        return new PromiseCtor((resolve, reject) => {
          P.promiseThen(promise, resolve, reject);
          P.promiseThen(abortPromise, noop, reject);
        });
      },
      cleanup() {
        if (signal && typeof signal.removeEventListener === 'function') {
          signal.removeEventListener('abort', onAbort);
        }
        if (!ac.signal.aborted) ac.abort();
      },
    };
  }

  // Bounded FIFO concurrent executor honoring { concurrency, signal }.
  async function* runConcurrentOperator(self, fn, signal, concurrency) {
    let wake = null;
    const notify = () => {
      if (wake) {
        const w = wake;
        wake = null;
        w();
      }
    };
    const scope = createAbortScope(signal, notify);
    let iter = null;
    let stopped = false;
    let sourceDone = false;
    let pulling = false;
    let hasSourceErr = false;
    let sourceErr = null;
    const pending = [];

    function pump() {
      while (!stopped && !sourceDone && !pulling && pending.length < concurrency) {
        pulling = true;
        let nextP;
        try {
          nextP = P.promiseResolve(iter.next());
        } catch (e) {
          pulling = false;
          hasSourceErr = true;
          sourceErr = e;
          sourceDone = true;
          notify();
          return;
        }
        P.promiseThen(
          nextP,
          (step) => {
            pulling = false;
            if (stopped) return;
            if (step.done) {
              sourceDone = true;
              notify();
              return;
            }
            const entry = {
              chunk: step.value,
              done: false,
              rejected: false,
              value: undefined,
              err: undefined,
            };
            arrayPush(pending, entry);
            let p;
            try {
              p = P.promiseResolve(fn(step.value, { signal: scope.signal }));
            } catch (e) {
              p = P.promiseReject(e);
            }
            P.promiseThen(
              p,
              (v) => {
                entry.value = v;
                entry.done = true;
                notify();
              },
              (e) => {
                entry.err = e;
                entry.rejected = true;
                entry.done = true;
                notify();
              },
            );
            pump();
          },
          (e) => {
            pulling = false;
            hasSourceErr = true;
            sourceErr = e;
            sourceDone = true;
            notify();
          },
        );
      }
    }

    try {
      scope.check();
      iter = self[symAsyncIterator]();
      pump();
      while (true) {
        scope.check();
        if (pending.length > 0 && pending[0].done) {
          const item = arrayShift(pending);
          pump();
          if (item.rejected) throw item.err;
          yield item;
          continue;
        }
        if (pending.length === 0 && sourceDone) {
          if (hasSourceErr) throw sourceErr;
          return;
        }
        await new PromiseCtor((resolve) => {
          wake = resolve;
        });
      }
    } finally {
      stopped = true;
      scope.cleanup();
      if (iter && typeof iter.return === 'function') {
        try {
          P.promiseThen(P.promiseResolve(iter.return()), noop, noop);
        } catch {
          // ignore iterator return errors during teardown
        }
      }
      if (!self.destroyed && !self._readableState.endEmitted) self.destroy();
    }
  }

  const readableOperators = {
    async toArray(options) {
      const { signal } = parseOperatorOptions(options);
      const scope = createAbortScope(signal);
      const result = [];
      let iter = null;
      try {
        scope.check();
        iter = this[symAsyncIterator]();
        while (true) {
          const step = await scope.race(iter.next());
          scope.check();
          if (step.done) break;
          arrayPush(result, step.value);
        }
      } finally {
        scope.cleanup();
        if (iter && typeof iter.return === 'function') {
          try {
            P.promiseThen(P.promiseResolve(iter.return()), noop, noop);
          } catch {}
        }
        if (!this.destroyed && !this._readableState.endEmitted) this.destroy();
      }
      return result;
    },
    async forEach(fn, options) {
      if (typeof fn !== 'function') throw invalidArgType('fn', 'function', fn);
      const { signal, concurrency } = parseOperatorOptions(options);
      for await (const _item of runConcurrentOperator(this, fn, signal, concurrency)) {
        // consumed for side effects
      }
    },
    map(fn, options) {
      if (typeof fn !== 'function') throw invalidArgType('fn', 'function', fn);
      const { signal, concurrency } = parseOperatorOptions(options);
      const self = this;
      return Readable.from(
        (async function* () {
          for await (const item of runConcurrentOperator(self, fn, signal, concurrency)) {
            yield item.value;
          }
        })(),
      );
    },
    filter(fn, options) {
      if (typeof fn !== 'function') throw invalidArgType('fn', 'function', fn);
      const { signal, concurrency } = parseOperatorOptions(options);
      const self = this;
      return Readable.from(
        (async function* () {
          for await (const item of runConcurrentOperator(self, fn, signal, concurrency)) {
            if (item.value) yield item.chunk;
          }
        })(),
      );
    },
    take(limit, options) {
      const maxCount = toLimitInt(limit);
      const { signal } = parseOperatorOptions(options);
      const self = this;
      return Readable.from(
        (async function* () {
          const scope = createAbortScope(signal);
          let iter = null;
          try {
            scope.check();
            if (maxCount === 0) return;
            iter = self[symAsyncIterator]();
            let count = 0;
            while (true) {
              const step = await scope.race(iter.next());
              scope.check();
              if (step.done) return;
              yield step.value;
              if (++count >= maxCount) return;
            }
          } finally {
            scope.cleanup();
            if (iter && typeof iter.return === 'function') {
              try {
                P.promiseThen(P.promiseResolve(iter.return()), noop, noop);
              } catch {}
            }
            if (!self.destroyed && !self._readableState.endEmitted) self.destroy();
          }
        })(),
      );
    },
    drop(limit, options) {
      const skipCount = toLimitInt(limit);
      const { signal } = parseOperatorOptions(options);
      const self = this;
      return Readable.from(
        (async function* () {
          const scope = createAbortScope(signal);
          let iter = null;
          try {
            scope.check();
            iter = self[symAsyncIterator]();
            let skipped = 0;
            while (true) {
              const step = await scope.race(iter.next());
              scope.check();
              if (step.done) return;
              if (skipped < skipCount) {
                skipped++;
                continue;
              }
              yield step.value;
            }
          } finally {
            scope.cleanup();
            if (iter && typeof iter.return === 'function') {
              try {
                P.promiseThen(P.promiseResolve(iter.return()), noop, noop);
              } catch {}
            }
            if (!self.destroyed && !self._readableState.endEmitted) self.destroy();
          }
        })(),
      );
    },
    async reduce(fn, initialValue, options) {
      if (typeof fn !== 'function') throw invalidArgType('fn', 'function', fn);
      const hasAccArg = arguments.length >= 2;
      const { signal } = parseOperatorOptions(options);
      const scope = createAbortScope(signal);
      let hasAcc = hasAccArg;
      let acc = initialValue;
      let iter = null;
      try {
        scope.check();
        iter = this[symAsyncIterator]();
        while (true) {
          const step = await scope.race(iter.next());
          scope.check();
          if (step.done) break;
          if (!hasAcc) {
            acc = step.value;
            hasAcc = true;
          } else {
            acc = await scope.race(P.promiseResolve(fn(acc, step.value, { signal: scope.signal })));
            scope.check();
          }
        }
      } finally {
        scope.cleanup();
        if (iter && typeof iter.return === 'function') {
          try {
            P.promiseThen(P.promiseResolve(iter.return()), noop, noop);
          } catch {}
        }
        if (!this.destroyed && !this._readableState.endEmitted) this.destroy();
      }
      if (!hasAcc) {
        throw new TypeErrorCtor('Reduce of empty stream with no initial value');
      }
      return acc;
    },
    async some(fn, options) {
      if (typeof fn !== 'function') throw invalidArgType('fn', 'function', fn);
      const { signal, concurrency } = parseOperatorOptions(options);
      for await (const item of runConcurrentOperator(this, fn, signal, concurrency)) {
        if (item.value) return true;
      }
      return false;
    },
    async find(fn, options) {
      if (typeof fn !== 'function') throw invalidArgType('fn', 'function', fn);
      const { signal, concurrency } = parseOperatorOptions(options);
      for await (const item of runConcurrentOperator(this, fn, signal, concurrency)) {
        if (item.value) return item.chunk;
      }
      return undefined;
    },
    async every(fn, options) {
      if (typeof fn !== 'function') throw invalidArgType('fn', 'function', fn);
      const { signal, concurrency } = parseOperatorOptions(options);
      for await (const item of runConcurrentOperator(this, fn, signal, concurrency)) {
        if (!item.value) return false;
      }
      return true;
    },
  };
  const opNames = P.objectKeys(readableOperators);
  for (let i = 0; i < opNames.length; i++) {
    objectDefineProperty(Readable.prototype, opNames[i], {
      value: readableOperators[opNames[i]],
      writable: true,
      enumerable: false,
      configurable: true,
    });
  }

  Readable.from = function from(iterable, options) {
    const objOpt = getOpt(options, 'objectMode');
    const objectMode = objOpt !== undefined ? !!objOpt : true;
    const merged = { __proto__: null };
    if (options && typeof options === 'object') {
      const keys = P.objectKeys(options);
      for (let i = 0; i < keys.length; i++) merged[keys[i]] = options[keys[i]];
    }
    merged.objectMode = objectMode;
    const r = new Readable(merged);
    const asyncIter =
      iterable && typeof iterable[symAsyncIterator] === 'function'
        ? iterable[symAsyncIterator]()
        : null;
    const syncIter =
      !asyncIter && iterable && typeof iterable[symIterator] === 'function'
        ? iterable[symIterator]()
        : null;
    if (!asyncIter && !syncIter) {
      throw invalidArgType('iterable', 'Iterable', iterable);
    }
    const activeIter = asyncIter || syncIter;
    let iterDone = false;
    let busy = false;
    r._read = function readFromIter() {
      if (busy) return;
      busy = true;
      (async () => {
        try {
          while (!r.destroyed && !r._readableState.ended) {
            let step;
            try {
              step = asyncIter ? await asyncIter.next() : syncIter.next();
            } catch (nextErr) {
              iterDone = true;
              throw nextErr;
            }
            if (step.done) {
              iterDone = true;
              r.push(null);
              break;
            }
            const val =
              !asyncIter &&
              step.value !== null &&
              (typeof step.value === 'object' || typeof step.value === 'function') &&
              typeof step.value.then === 'function'
                ? await step.value
                : step.value;
            if (r.destroyed || r._readableState.ended) break;
            if (!r.push(val)) break;
          }
        } catch (err) {
          r.destroy(err);
        } finally {
          busy = false;
        }
      })();
    };
    r._destroy = function destroyFromIter(err, cb) {
      if (!iterDone && activeIter && typeof activeIter.return === 'function') {
        iterDone = true;
        try {
          const ret = activeIter.return();
          if (ret && typeof ret.then === 'function') {
            P.promiseThen(
              ret,
              () => cb(err),
              (rErr) => cb(err || rErr),
            );
            return;
          }
        } catch (rErr) {
          cb(err || rErr);
          return;
        }
      }
      cb(err);
    };
    return r;
  };

  Readable.toWeb = function toWeb(nodeReadable) {
    const ReadableStreamCtor = P.ReadableStream;
    return new ReadableStreamCtor({
      start(controller) {
        nodeReadable.on('data', (chunk) => {
          controller.enqueue(typeof chunk === 'string' ? Buffer.from(chunk) : chunk);
        });
        nodeReadable.once('end', () => controller.close());
        nodeReadable.once('error', (err) => controller.error(err));
      },
      cancel(reason) {
        if (nodeReadable.listenerCount('error') === 0) {
          nodeReadable.on('error', () => {});
        }
        nodeReadable.destroy(reason);
      },
    });
  };

  Readable.fromWeb = function fromWeb(webReadable, options) {
    const reader = webReadable.getReader();
    const r = new Readable(options);
    let pulling = false;
    r._read = function readWeb() {
      if (pulling) return;
      pulling = true;
      P.promiseThen(
        reader.read(),
        ({ value, done }) => {
          pulling = false;
          if (done) r.push(null);
          else r.push(r.readableObjectMode ? value : Buffer.from(value));
        },
        (err) => {
          pulling = false;
          r.destroy(err);
        },
      );
    };
    r._destroy = function destroyWeb(err, cb) {
      P.promiseThen(
        reader.cancel(err),
        () => cb(err),
        () => cb(err),
      );
    };
    return r;
  };

  function createWritableState(stream, options, isDuplex) {
    const wObjOpt = getOpt(options, 'writableObjectMode');
    const objOpt = getOpt(options, 'objectMode');
    const objectMode = !!(isDuplex && wObjOpt !== undefined ? wObjOpt : objOpt);

    const wHwmOpt = getOpt(options, 'writableHighWaterMark');
    const hwmOpt = getOpt(options, 'highWaterMark');
    const rawHwm = isDuplex && wHwmOpt !== undefined ? wHwmOpt : hwmOpt;
    const highWaterMark =
      rawHwm !== undefined ? validateHighWaterMark(rawHwm) : getDefaultHighWaterMark(objectMode);
    const decodeStringsOpt = getOpt(options, 'decodeStrings');
    const defaultEncodingOpt = getOpt(options, 'defaultEncoding');
    const autoDestroyOpt = getOpt(options, 'autoDestroy');
    const emitCloseOpt = getOpt(options, 'emitClose');

    stream.writable = true;
    stream.writableEnded = false;
    stream.writableFinished = false;
    stream.writableObjectMode = objectMode;
    stream.writableHighWaterMark = highWaterMark;
    return {
      buffer: [],
      length: 0,
      writing: false,
      corked: 0,
      needDrain: false,
      ending: false,
      ended: false,
      finalCalled: false,
      finished: false,
      pendingcb: 0,
      endCallbacks: [],
      pendingDestroyEndCbs: null,
      destroyEmitted: false,
      objectMode,
      highWaterMark,
      decodeStrings: decodeStringsOpt !== undefined ? !!decodeStringsOpt : true,
      defaultEncoding: defaultEncodingOpt !== undefined ? defaultEncodingOpt : 'utf8',
      autoDestroy: autoDestroyOpt !== undefined ? !!autoDestroyOpt : true,
      emitClose: emitCloseOpt !== undefined ? !!emitCloseOpt : true,
      errored: null,
      destroyed: false,
      closed: false,
    };
  }

  function writableChunkLength(st, chunk) {
    if (st.objectMode) return 1;
    if (chunk == null) return 0;
    if (typeof chunk.length === 'number') return chunk.length;
    if (typeof chunk.byteLength === 'number') return chunk.byteLength;
    return 1;
  }

  // ---- Writable (callable with or without `new`) ----
  function Writable(options) {
    if (!(this instanceof Writable)) return new Writable(options);
    reflectApply(Stream, this, []);
    if (this._writableState) return;
    this.destroyed = false;
    this._writableState = createWritableState(this, options, false);
    const writeOpt = getOpt(options, 'write');
    const writevOpt = getOpt(options, 'writev');
    const finalOpt = getOpt(options, 'final');
    const destroyOpt = getOpt(options, 'destroy');
    const signalOpt = getOpt(options, 'signal');
    if (typeof writeOpt === 'function') this._write = writeOpt;
    if (typeof writevOpt === 'function') this._writev = writevOpt;
    if (typeof finalOpt === 'function') this._final = finalOpt;
    if (typeof destroyOpt === 'function') this._destroy = destroyOpt;
    if (signalOpt !== undefined) addAbortSignal(signalOpt, this);
  }
  objectSetPrototypeOf(Writable.prototype, Stream.prototype);
  objectSetPrototypeOf(Writable, Stream);
  objectDefineProperty(Writable, symHasInstance, {
    value(instance) {
      if (P.fnHasInstance(this, instance)) return true;
      if (this !== Writable) return false;
      return instance !== null && typeof instance === 'object' && instance._writableState != null;
    },
    configurable: true,
  });

  objectDefineProperty(Writable.prototype, 'writableLength', {
    configurable: true,
    get() {
      return this._writableState.length;
    },
  });

  objectDefineProperty(Writable.prototype, 'writableNeedDrain', {
    configurable: true,
    get() {
      return this._writableState.needDrain;
    },
  });

  objectDefineProperty(Writable.prototype, 'writableCorked', {
    configurable: true,
    get() {
      return this._writableState.corked;
    },
  });

  objectDefineProperty(Writable.prototype, 'writableAborted', {
    configurable: true,
    get() {
      const st = this._writableState;
      return !!(st && st.destroyed && !st.finished);
    },
  });

  objectDefineProperty(Writable.prototype, 'closed', {
    configurable: true,
    get() {
      return !!(this._writableState && this._writableState.closed);
    },
  });

  objectDefineProperty(Writable.prototype, 'errored', {
    configurable: true,
    get() {
      return this._writableState ? this._writableState.errored : null;
    },
  });

  Writable.prototype.setDefaultEncoding = function setDefaultEncoding(encoding) {
    if (typeof encoding === 'string') encoding = stringToLowerCase(encoding);
    if (!Buffer.isEncoding(encoding)) {
      throw createNodeError('ERR_UNKNOWN_ENCODING', `Unknown encoding: ${encoding}`, TypeErrorCtor);
    }
    this._writableState.defaultEncoding = encoding;
    return this;
  };

  Writable.prototype.cork = function cork() {
    this._writableState.corked++;
  };

  Writable.prototype.uncork = function uncork() {
    const st = this._writableState;
    if (st.corked > 0) {
      st.corked--;
      if (st.corked === 0 && !st.writing && st.buffer.length > 0 && !st.destroyed && !st.errored) {
        this._drainWrites(true);
      }
    }
  };

  Writable.prototype._write = function _write(_chunk, _encoding, cb) {
    cb();
  };
  Writable.prototype._final = function _final(cb) {
    cb();
  };
  Writable.prototype._destroy = function _destroy(err, cb) {
    if (typeof cb === 'function') cb(err);
  };

  Writable.prototype._destroyWritable = function _destroyWritable(err, currentCb, defer, hasErr) {
    if (this.destroyed) return this;
    this.destroyed = true;
    const st = this._writableState;
    const hasError = hasErr === true || (err !== undefined && err !== null);
    st.destroyed = true;
    st.writing = false;
    st.needDrain = false;
    this.writable = false;
    if (hasError && !st.hasErrored) {
      st.hasErrored = true;
      st.errored = err;
    }
    if (this._readableState) {
      this._readableState.destroyed = true;
      this.readable = false;
      if (hasError && !this._readableState.errored) this._readableState.errored = err;
    }
    if (this._transformState && this._transformState.writecb) {
      this._transformState.writecb = null;
    }
    const queued = st.buffer;
    st.buffer = [];
    st.length = 0;
    const endCbs = st.endCallbacks;
    st.endCallbacks = [];
    st.pendingDestroyEndCbs = endCbs;
    const finishDestroy = () => {
      st.destroyEmitted = true;
      const cbsToRun = st.pendingDestroyEndCbs || endCbs;
      st.pendingDestroyEndCbs = null;
      if (hasError) {
        if (typeof currentCb === 'function') currentCb(err);
        for (let i = 0; i < queued.length; i++) {
          if (typeof queued[i].cb === 'function') queued[i].cb(err);
        }
        for (let i = 0; i < cbsToRun.length; i++) {
          cbsToRun[i](err);
        }
      }
      this._destroy(hasError ? err : null, (dErr) => {
        const hasDestroyErr = dErr !== undefined && dErr !== null;
        if (hasDestroyErr) this.emit('error', dErr);
        else if (hasError) this.emit('error', err);
        st.closed = true;
        if (this._readableState) this._readableState.closed = true;
        if (st.emitClose) this.emit('close');
      });
    };
    if (defer) {
      native.enqueueNextTick(finishDestroy);
    } else {
      finishDestroy();
    }
    return this;
  };

  Writable.prototype._failWrite = function _failWrite(currentCb, err, defer, hasErr) {
    const st = this._writableState;
    if (st.hasErrored || st.errored) return;
    st.hasErrored = true;
    st.errored = err;
    this._destroyWritable(err, currentCb, defer || st.pendingcb > 0, hasErr !== false);
  };

  Writable.prototype._drainWrites = function _drainWrites(allowSyncDrain) {
    const st = this._writableState;
    const deferredCbs = [];
    while (
      !st.writing &&
      st.corked === 0 &&
      st.buffer.length > 0 &&
      !st.destroyed &&
      !st.errored &&
      !st.hasErrored
    ) {
      const entry = arrayShift(st.buffer);
      st.writing = true;
      let sync = true;
      let done = false;
      let syncCompleted = false;
      const onDone = (err, threw) => {
        if (done) return;
        done = true;
        st.writing = false;
        st.length -= entry.size;
        if (st.length < 0) st.length = 0;
        const failed = threw === true || (err !== undefined && err !== null);
        if (failed) {
          if (deferredCbs.length > 0) {
            const snap = arraySlice(deferredCbs);
            deferredCbs.length = 0;
            st.pendingcb += snap.length;
            native.enqueueNextTick(() => {
              st.pendingcb -= snap.length;
              for (let i = 0; i < snap.length; i++) snap[i]();
            });
          }
          this._failWrite(entry.cb, err, sync, true);
          return;
        }
        if (sync) {
          syncCompleted = true;
          if (typeof entry.cb === 'function') {
            arrayPush(deferredCbs, entry.cb);
          }
          return;
        }
        // Async completion: match Node.js order (drain before write callback when empty).
        if (
          st.buffer.length === 0 &&
          !st.ending &&
          !st.destroyed &&
          !st.errored &&
          !st.hasErrored &&
          st.needDrain &&
          st.length === 0
        ) {
          st.needDrain = false;
          this.emit('drain');
        }
        if (typeof entry.cb === 'function') entry.cb();
        this._afterWrite();
      };
      try {
        this._write(entry.chunk, entry.encoding, onDone);
      } catch (err) {
        onDone(err, true);
        return;
      }
      sync = false;
      if (!syncCompleted) {
        if (deferredCbs.length > 0) {
          st.pendingcb += deferredCbs.length;
          const snap = deferredCbs;
          native.enqueueNextTick(() => {
            st.pendingcb -= snap.length;
            for (let i = 0; i < snap.length; i++) snap[i]();
            if (!st.destroyed && !st.errored) {
              this._maybeFinish(false);
            }
          });
        }
        return;
      }
    }
    if (st.destroyed || st.errored) {
      if (deferredCbs.length > 0) {
        st.pendingcb += deferredCbs.length;
        const snap = deferredCbs;
        native.enqueueNextTick(() => {
          st.pendingcb -= snap.length;
          for (let i = 0; i < snap.length; i++) snap[i]();
        });
      }
      return;
    }
    // RA-P0-2: When draining an already-needDrain stream (from uncork() or async
    // _afterWrite()), schedule 'drain' before deferred sync write callbacks so
    // cork/uncork and async-then-sync queues never deadlock upstream pipe()/pipeline().
    const shouldEmitDrain =
      !!allowSyncDrain &&
      !st.writing &&
      st.buffer.length === 0 &&
      st.corked === 0 &&
      !st.ending &&
      st.needDrain &&
      st.length === 0;
    if (deferredCbs.length > 0) {
      st.pendingcb += deferredCbs.length;
      native.enqueueNextTick(() => {
        st.pendingcb -= deferredCbs.length;
        if (
          shouldEmitDrain &&
          !st.destroyed &&
          !st.errored &&
          !st.ending &&
          st.needDrain &&
          st.length === 0
        ) {
          st.needDrain = false;
          this.emit('drain');
        }
        // Completed writes ALWAYS deliver their public callback, even if a later
        // write or explicit destroy() failed the stream in the same turn.
        for (let i = 0; i < deferredCbs.length; i++) deferredCbs[i]();
        if (!st.destroyed && !st.errored) {
          if (st.buffer.length > 0 && !st.writing && st.corked === 0) {
            this._drainWrites(true);
          } else {
            this._maybeFinish(false);
          }
        }
      });
    } else if (shouldEmitDrain) {
      native.enqueueNextTick(() => {
        if (
          !st.destroyed &&
          !st.errored &&
          !st.ending &&
          st.needDrain &&
          st.length === 0 &&
          st.corked === 0
        ) {
          st.needDrain = false;
          this.emit('drain');
        }
      });
    } else if (!st.writing && st.buffer.length === 0 && st.ending) {
      this._maybeFinish(false);
    }
  };

  Writable.prototype._afterWrite = function _afterWrite() {
    const st = this._writableState;
    if (st.destroyed || st.errored) return;
    if (st.buffer.length > 0 && st.corked === 0) {
      this._drainWrites(true);
      return;
    }
    if (st.ending) {
      this._maybeFinish(false);
      return;
    }
    if (st.needDrain && st.length === 0) {
      st.needDrain = false;
      this.emit('drain');
    }
  };

  Writable.prototype._maybeFinish = function _maybeFinish(deferSyncFinish) {
    const st = this._writableState;
    if (
      !st.ending ||
      st.writing ||
      st.buffer.length > 0 ||
      st.pendingcb > 0 ||
      st.finalCalled ||
      st.destroyed ||
      st.errored
    ) {
      return;
    }
    st.finalCalled = true;
    let syncFinal = !!deferSyncFinish;
    let finalDone = false;
    const completeFinish = () => {
      if (st.destroyed || st.errored) return;
      const cbs = st.endCallbacks;
      st.endCallbacks = [];
      this.writableFinished = true;
      st.finished = true;
      this.writable = false;
      for (let i = 0; i < cbs.length; i++) cbs[i]();
      this.emit('finish');
      if (
        !this.destroyed &&
        st.autoDestroy &&
        (!this._readableState || this._readableState.endEmitted)
      ) {
        this.destroy();
      }
    };
    const finishCb = (err, threw) => {
      if (finalDone) return;
      finalDone = true;
      const failed = threw === true || (err !== undefined && err !== null);
      if (failed) {
        this._failWrite(null, err, syncFinal, true);
        return;
      }
      if (syncFinal) {
        native.enqueueNextTick(completeFinish);
      } else {
        completeFinish();
      }
    };
    try {
      this._final(finishCb);
    } catch (err) {
      finishCb(err, true);
    }
    syncFinal = false;
  };

  Writable.prototype.write = function write(chunk, encoding, cb) {
    if (typeof encoding === 'function') {
      cb = encoding;
      encoding = undefined;
    }
    const st = this._writableState;
    if (chunk === null) {
      const err = createNodeError(
        'ERR_STREAM_NULL_VALUES',
        'May not write null values to stream',
        TypeErrorCtor,
      );
      if (typeof cb === 'function') cb(err);
      this.emit('error', err);
      return false;
    }
    if (this.writableEnded || st.ending || st.ended) {
      const err = createNodeError('ERR_STREAM_WRITE_AFTER_END', 'write after end');
      if (typeof cb === 'function') cb(err);
      this.emit('error', err);
      return false;
    }
    if (this.destroyed || st.destroyed) {
      const err = createNodeError(
        'ERR_STREAM_DESTROYED',
        'Cannot call write after a stream was destroyed',
      );
      if (typeof cb === 'function') cb(err);
      return false;
    }
    let enc = encoding !== undefined ? encoding : st.defaultEncoding || 'utf8';
    let payload = chunk;
    if (!this.writableObjectMode) {
      if (typeof chunk === 'string') {
        if (!Buffer.isEncoding(enc)) {
          const err = createNodeError(
            'ERR_UNKNOWN_ENCODING',
            `Unknown encoding: ${enc}`,
            TypeErrorCtor,
          );
          if (typeof cb === 'function') cb(err);
          this.emit('error', err);
          return false;
        }
        if (st.decodeStrings) {
          payload = Buffer.from(chunk, enc);
          enc = 'buffer';
        }
      } else if (Buffer.isBuffer(chunk) || P.arrayBufferIsView(chunk)) {
        payload = viewToBuffer(chunk);
        enc = 'buffer';
      } else {
        const err = invalidArgType('chunk', 'string or an instance of Buffer or Uint8Array', chunk);
        if (typeof cb === 'function') cb(err);
        this.emit('error', err);
        return false;
      }
    }
    const size = writableChunkLength(st, payload);
    st.length += size;
    arrayPush(st.buffer, { chunk: payload, encoding: enc, size, cb });
    if (!st.writing && st.corked === 0) {
      this._drainWrites(false);
    }
    // Compute backpressure AFTER synchronous _drainWrites() so sync writes
    // below highWaterMark return true and never emit spurious/duplicate 'drain'.
    const ret = !st.destroyed && !st.errored && st.length < st.highWaterMark;
    if (!ret && !st.destroyed && !st.errored && !st.ending) {
      st.needDrain = true;
      if (!st.writing && st.buffer.length === 0 && st.length === 0) {
        // highWaterMark === 0 edge case: emit drain on nextTick once.
        native.enqueueNextTick(() => {
          if (!st.destroyed && !st.errored && !st.ending && st.needDrain && st.length === 0) {
            st.needDrain = false;
            this.emit('drain');
          }
        });
      }
    }
    return ret;
  };

  Writable.prototype.end = function end(chunk, encoding, cb) {
    if (typeof chunk === 'function') {
      cb = chunk;
      chunk = undefined;
      encoding = undefined;
    } else if (typeof encoding === 'function') {
      cb = encoding;
      encoding = undefined;
    }
    const st = this._writableState;
    if (typeof cb === 'function') {
      if (st.errored) {
        if (st.pendingDestroyEndCbs && !st.destroyEmitted) {
          // Same-turn pending destroy: deliver cb before 'error'/'close'.
          arrayPush(st.pendingDestroyEndCbs, cb);
        } else {
          const err = st.errored;
          native.enqueueNextTick(() => cb(err));
        }
      } else if (st.finished) {
        native.enqueueNextTick(cb);
      } else {
        arrayPush(st.endCallbacks, cb);
      }
    }
    if (chunk !== undefined && chunk !== null) {
      this.write(chunk, encoding);
    }
    if (st.corked > 0) {
      st.corked = 0;
      if (!st.writing && st.buffer.length > 0 && !st.destroyed && !st.errored) {
        this._drainWrites(true);
      }
    }
    if (!st.ending) {
      this.writableEnded = true;
      st.ending = true;
      st.ended = true;
      this._maybeFinish(true);
    }
    return this;
  };

  Writable.prototype.destroy = function destroy(err) {
    return this._destroyWritable(err, null, true);
  };

  if (symDispose) {
    Writable.prototype[symDispose] = function disposeWritable() {
      if (!this.destroyed) this.destroy();
    };
  }

  Writable.toWeb = function toWeb(nodeWritable) {
    const WritableStreamCtor = P.WritableStream;
    return new WritableStreamCtor({
      write(chunk) {
        return new PromiseCtor((resolve, reject) => {
          nodeWritable.write(chunk, (err) => (err ? reject(err) : resolve()));
        });
      },
      close() {
        return new PromiseCtor((resolve, reject) => {
          nodeWritable.end((err) => (err ? reject(err) : resolve()));
        });
      },
      abort(reason) {
        return new PromiseCtor((resolve) => {
          if (nodeWritable.listenerCount('error') === 0) {
            nodeWritable.on('error', () => {});
          }
          if (nodeWritable.destroyed) {
            resolve();
            return;
          }
          nodeWritable.once('close', () => resolve());
          nodeWritable.destroy(reason);
        });
      },
    });
  };

  Writable.fromWeb = function fromWeb(webWritable, options) {
    const writer = webWritable.getWriter();
    const merged = { __proto__: null };
    if (options && typeof options === 'object') {
      const keys = P.objectKeys(options);
      for (let i = 0; i < keys.length; i++) merged[keys[i]] = options[keys[i]];
    }
    merged.write = function writeWeb(chunk, _enc, cb) {
      P.promiseThen(
        writer.write(chunk),
        () => cb(),
        (err) => cb(err),
      );
    };
    merged.final = function finalWeb(cb) {
      P.promiseThen(
        writer.close(),
        () => cb(),
        (err) => cb(err),
      );
    };
    merged.destroy = function destroyWeb(err, cb) {
      P.promiseThen(
        writer.abort(err),
        () => cb(err),
        () => cb(err),
      );
    };
    return new Writable(merged);
  };

  // ---- Duplex (callable with or without `new`) ----
  function Duplex(options) {
    if (!(this instanceof Duplex)) return new Duplex(options);
    reflectApply(Readable, this, [options]);
    if (this._writableState) return;
    const allowHalfOpt = getOpt(options, 'allowHalfOpen');
    this.allowHalfOpen = allowHalfOpt !== undefined ? !!allowHalfOpt : true;
    this._writableState = createWritableState(this, options, true);
    const writeOpt = getOpt(options, 'write');
    const writevOpt = getOpt(options, 'writev');
    const finalOpt = getOpt(options, 'final');
    const signalOpt = getOpt(options, 'signal');
    if (typeof writeOpt === 'function') this._write = writeOpt;
    if (typeof writevOpt === 'function') this._writev = writevOpt;
    if (typeof finalOpt === 'function') this._final = finalOpt;
    if (signalOpt !== undefined) addAbortSignal(signalOpt, this);
  }
  objectSetPrototypeOf(Duplex.prototype, Readable.prototype);
  objectSetPrototypeOf(Duplex, Readable);

  objectDefineProperty(Duplex.prototype, 'writableLength', {
    configurable: true,
    get() {
      return this._writableState.length;
    },
  });
  objectDefineProperty(Duplex.prototype, 'writableNeedDrain', {
    configurable: true,
    get() {
      return this._writableState.needDrain;
    },
  });
  objectDefineProperty(Duplex.prototype, 'writableCorked', {
    configurable: true,
    get() {
      return this._writableState.corked;
    },
  });
  objectDefineProperty(Duplex.prototype, 'writableAborted', {
    configurable: true,
    get() {
      const st = this._writableState;
      return !!(st && st.destroyed && !st.finished);
    },
  });
  objectDefineProperty(Duplex.prototype, 'closed', {
    configurable: true,
    get() {
      return !!(
        (this._writableState && this._writableState.closed) ||
        (this._readableState && this._readableState.closed)
      );
    },
  });
  objectDefineProperty(Duplex.prototype, 'errored', {
    configurable: true,
    get() {
      return (
        (this._writableState && this._writableState.errored) ||
        (this._readableState && this._readableState.errored) ||
        null
      );
    },
  });
  Duplex.prototype.setDefaultEncoding = Writable.prototype.setDefaultEncoding;
  Duplex.prototype.cork = Writable.prototype.cork;
  Duplex.prototype.uncork = Writable.prototype.uncork;
  Duplex.prototype._write = Writable.prototype._write;
  Duplex.prototype._final = Writable.prototype._final;
  Duplex.prototype._destroyWritable = Writable.prototype._destroyWritable;
  Duplex.prototype._failWrite = Writable.prototype._failWrite;
  Duplex.prototype._drainWrites = Writable.prototype._drainWrites;
  Duplex.prototype._afterWrite = Writable.prototype._afterWrite;
  Duplex.prototype._maybeFinish = Writable.prototype._maybeFinish;
  Duplex.prototype.write = Writable.prototype.write;
  Duplex.prototype.end = Writable.prototype.end;
  Duplex.prototype.destroy = Writable.prototype.destroy;
  Duplex.toWeb = function duplexToWeb(d) {
    return { readable: Readable.toWeb(d), writable: Writable.toWeb(d) };
  };
  Duplex.fromWeb = function duplexFromWeb(pair, options) {
    const r = Readable.fromWeb(pair.readable, options);
    const w = Writable.fromWeb(pair.writable, options);
    const merged = { __proto__: null };
    if (options && typeof options === 'object') {
      const keys = P.objectKeys(options);
      for (let i = 0; i < keys.length; i++) merged[keys[i]] = options[keys[i]];
    }
    merged.read = function readPair(n) {
      const chunk = r.read(n);
      if (chunk !== null) this.push(chunk);
    };
    merged.write = function writePair(chunk, enc, cb) {
      w.write(chunk, enc, cb);
    };
    merged.final = function finalPair(cb) {
      w.end(cb);
    };
    const d = new Duplex(merged);
    r.on('data', (c) => d.push(c));
    r.once('end', () => d.push(null));
    r.once('error', (e) => d.destroy(e));
    return d;
  };

  // ---- Transform & PassThrough (callable with or without `new`) ----
  function Transform(options) {
    if (!(this instanceof Transform)) return new Transform(options);
    reflectApply(Duplex, this, [options]);
    if (this._transformState) return;
    this._transformState = {
      writecb: null,
    };
    const transformOpt = getOpt(options, 'transform');
    const flushOpt = getOpt(options, 'flush');
    if (typeof transformOpt === 'function') this._transform = transformOpt;
    if (typeof flushOpt === 'function') this._flush = flushOpt;
  }
  objectSetPrototypeOf(Transform.prototype, Duplex.prototype);
  objectSetPrototypeOf(Transform, Duplex);

  Transform.prototype._read = function _read(_size) {
    this._resumeTransformIfNeeded();
  };
  Transform.prototype._transform = function _transform(chunk, _encoding, cb) {
    cb(null, chunk);
  };
  Transform.prototype._flush = function _flush(cb) {
    cb();
  };
  Transform.prototype._write = function _write(chunk, encoding, cb) {
    this._transform(chunk, encoding, (err, data) => {
      if (err) return cb(err);
      if (data !== undefined && data !== null) {
        this.push(data);
      }
      const rSt = this._readableState;
      // RA-P1-4: Gate backpressure on actual readableLength (including transforms
      // calling this.push(chunk); cb(); directly) and avoid parking when readableLength === 0.
      if (
        !this.destroyed &&
        !rSt.ended &&
        this.readableLength > 0 &&
        this.readableLength >= rSt.highWaterMark
      ) {
        // Hold writable callback until downstream reads drain readable buffer.
        this._transformState.writecb = cb;
      } else {
        cb();
      }
    });
  };
  Transform.prototype._final = function _final(cb) {
    this._flush((err, data) => {
      if (err) return cb(err);
      if (data !== undefined && data !== null) this.push(data);
      this.push(null);
      cb();
    });
  };

  function PassThrough(options) {
    if (!(this instanceof PassThrough)) return new PassThrough(options);
    reflectApply(Transform, this, [options]);
  }
  objectSetPrototypeOf(PassThrough.prototype, Transform.prototype);
  objectSetPrototypeOf(PassThrough, Transform);

  function duplexPair(options) {
    let side0;
    let side1;
    let pendingCb0 = null;
    let pendingCb1 = null;
    const baseOpts = { __proto__: null };
    if (options && typeof options === 'object') {
      const keys = P.objectKeys(options);
      for (let i = 0; i < keys.length; i++) baseOpts[keys[i]] = options[keys[i]];
    }
    side0 = new Duplex({
      ...baseOpts,
      read() {
        if (pendingCb1) {
          const cb = pendingCb1;
          pendingCb1 = null;
          cb();
        }
      },
      write(chunk, _enc, cb) {
        if (side1.destroyed) {
          cb(
            createNodeError(
              'ERR_STREAM_DESTROYED',
              'Cannot call write after a stream was destroyed',
            ),
          );
          return;
        }
        if (side1.push(chunk)) cb();
        else pendingCb0 = cb;
      },
      final(cb) {
        if (!side1.destroyed) side1.push(null);
        cb();
      },
      destroy(err, cb) {
        const destroyErr =
          err ||
          createNodeError('ERR_STREAM_DESTROYED', 'Cannot call write after a stream was destroyed');
        if (pendingCb0) {
          const p0 = pendingCb0;
          pendingCb0 = null;
          p0(destroyErr);
        }
        if (pendingCb1) {
          const p1 = pendingCb1;
          pendingCb1 = null;
          p1(destroyErr);
        }
        cb(err);
      },
    });
    side1 = new Duplex({
      ...baseOpts,
      read() {
        if (pendingCb0) {
          const cb = pendingCb0;
          pendingCb0 = null;
          cb();
        }
      },
      write(chunk, _enc, cb) {
        if (side0.destroyed) {
          cb(
            createNodeError(
              'ERR_STREAM_DESTROYED',
              'Cannot call write after a stream was destroyed',
            ),
          );
          return;
        }
        if (side0.push(chunk)) cb();
        else pendingCb1 = cb;
      },
      final(cb) {
        if (!side0.destroyed) side0.push(null);
        cb();
      },
      destroy(err, cb) {
        const destroyErr =
          err ||
          createNodeError('ERR_STREAM_DESTROYED', 'Cannot call write after a stream was destroyed');
        if (pendingCb1) {
          const p1 = pendingCb1;
          pendingCb1 = null;
          p1(destroyErr);
        }
        if (pendingCb0) {
          const p0 = pendingCb0;
          pendingCb0 = null;
          p0(destroyErr);
        }
        cb(err);
      },
    });
    return [side0, side1];
  }

  // ---- finished / pipeline / addAbortSignal ----
  function finished(stream, opts, callback) {
    if (typeof opts === 'function') {
      callback = opts;
      opts = undefined;
    }
    const rSt = stream._readableState;
    const wSt = stream._writableState;
    const optReadable = getOpt(opts, 'readable');
    const optWritable = getOpt(opts, 'writable');
    const signal = getOpt(opts, 'signal');
    const checkReadable = optReadable !== undefined ? !!optReadable : !!(rSt || stream.readable);
    const checkWritable = optWritable !== undefined ? !!optWritable : !!(wSt || stream.writable);

    let readableEnded = !checkReadable || !!(rSt ? rSt.endEmitted : stream.readableEnded);
    let writableFinished = !checkWritable || !!(wSt ? wSt.finished : stream.writableFinished);

    let done = false;
    const onDone = (err) => {
      if (done) return;
      done = true;
      cleanup();
      if (typeof callback === 'function') callback(err || undefined);
    };
    const onEnd = () => {
      readableEnded = true;
      if (writableFinished) onDone();
    };
    const onFinish = () => {
      writableFinished = true;
      if (readableEnded) onDone();
    };
    const onClose = () => {
      if ((checkReadable && !readableEnded) || (checkWritable && !writableFinished)) {
        const prevErr = (wSt && wSt.errored) || (rSt && rSt.errored);
        onDone(prevErr || createNodeError('ERR_STREAM_PREMATURE_CLOSE', 'Premature close'));
        return;
      }
      onDone();
    };
    const onError = (err) => onDone(err);
    const onAbort = () => onDone(createAbortError(signal));

    function cleanup() {
      stream.removeListener('end', onEnd);
      stream.removeListener('finish', onFinish);
      stream.removeListener('close', onClose);
      stream.removeListener('error', onError);
      if (signal && typeof signal.removeEventListener === 'function') {
        signal.removeEventListener('abort', onAbort);
      }
    }

    if (signal !== undefined) {
      if (!signal || typeof signal !== 'object' || !('aborted' in signal)) {
        throw createNodeError(
          'ERR_INVALID_ARG_TYPE',
          'The "signal" argument must be an instance of AbortSignal.',
          TypeErrorCtor,
        );
      }
      if (signal.aborted) {
        native.enqueueNextTick(() => onDone(createAbortError(signal)));
        return cleanup;
      }
      signal.addEventListener('abort', onAbort, { __proto__: null, once: true });
    }

    stream.once('end', onEnd);
    stream.once('finish', onFinish);
    stream.once('close', onClose);
    stream.once('error', onError);

    const alreadyErrored = (wSt && wSt.errored) || (rSt && rSt.errored);
    if (alreadyErrored) {
      native.enqueueNextTick(() => onDone(alreadyErrored));
    } else if (readableEnded && writableFinished) {
      native.enqueueNextTick(() => onDone());
    } else if (stream.destroyed) {
      native.enqueueNextTick(() =>
        onDone(createNodeError('ERR_STREAM_PREMATURE_CLOSE', 'Premature close')),
      );
    }
    return cleanup;
  }

  function isPipelineOptionsObject(val) {
    if (val === null || typeof val !== 'object') return false;
    if (arrayIsArray(val)) return false;
    if (
      typeof val.pipe === 'function' ||
      typeof val.on === 'function' ||
      typeof val.write === 'function' ||
      typeof val[symAsyncIterator] === 'function'
    ) {
      return false;
    }
    return true;
  }

  function pipeline(...args) {
    let cb;
    if (args.length > 0 && typeof args[args.length - 1] === 'function') {
      cb = arrayPop(args);
    }
    let opts;
    if (args.length > 1 && isPipelineOptionsObject(args[args.length - 1])) {
      opts = arrayPop(args);
    }
    let streams = args;
    if (streams.length === 1 && arrayIsArray(streams[0])) {
      streams = arraySlice(streams[0]);
    }
    if (streams.length < 2) {
      throw createNodeError(
        'ERR_MISSING_ARGS',
        'The "streams" argument must be specified.',
        TypeErrorCtor,
      );
    }
    const signal = getOpt(opts, 'signal');
    const pipeEnd = getOpt(opts, 'end');
    const cleanups = [];
    let settled = false;

    const finishAll = (err) => {
      if (settled) return;
      settled = true;
      for (let i = 0; i < cleanups.length; i++) cleanups[i]();
      if (signal && typeof signal.removeEventListener === 'function') {
        signal.removeEventListener('abort', onAbort);
      }
      if (err) {
        for (let i = 0; i < streams.length; i++) {
          const s = streams[i];
          if (
            s &&
            typeof s.on === 'function' &&
            (typeof s.listenerCount !== 'function' || s.listenerCount('error') === 0)
          ) {
            s.on('error', () => {});
          }
          if (s && typeof s.destroy === 'function' && !s.destroyed) {
            s.destroy();
          }
        }
      }
      if (typeof cb === 'function') cb(err || undefined);
    };

    const onAbort = () => finishAll(createAbortError(signal));
    if (signal !== undefined) {
      if (!signal || typeof signal !== 'object' || !('aborted' in signal)) {
        throw createNodeError(
          'ERR_INVALID_ARG_TYPE',
          'The "signal" argument must be an instance of AbortSignal.',
          TypeErrorCtor,
        );
      }
      if (signal.aborted) {
        native.enqueueNextTick(() => finishAll(createAbortError(signal)));
        return streams[streams.length - 1];
      }
      signal.addEventListener('abort', onAbort, { __proto__: null, once: true });
    }

    const lastIdx = streams.length - 1;
    let remaining = streams.length;
    try {
      for (let i = 0; i < streams.length; i++) {
        const s = streams[i];
        const isFirst = i === 0;
        const isLast = i === lastIdx;
        const checkReadable = !isLast;
        const checkWritable = !isFirst;
        arrayPush(
          cleanups,
          finished(
            s,
            { __proto__: null, readable: checkReadable, writable: checkWritable },
            (err) => {
              if (err) {
                finishAll(err);
                return;
              }
              remaining--;
              if (remaining === 0) {
                finishAll();
              }
            },
          ),
        );
        if (i < lastIdx) {
          const pipeOpts =
            i === lastIdx - 1 && pipeEnd !== undefined
              ? { __proto__: null, end: pipeEnd }
              : undefined;
          s.pipe(streams[i + 1], pipeOpts);
        }
      }
    } catch (err) {
      finishAll(err);
      throw err;
    }
    return streams[lastIdx];
  }

  function addAbortSignal(signal, stream) {
    if (!signal || typeof signal !== 'object' || !('aborted' in signal)) {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        'The "signal" argument must be an instance of AbortSignal.',
        TypeErrorCtor,
      );
    }
    if (!stream || typeof stream !== 'object') {
      throw invalidArgType('stream', 'Stream', stream);
    }
    if (stream.destroyed) return stream;
    const onAbort = () => {
      const err = createAbortError(signal);
      if (typeof stream.destroy === 'function') stream.destroy(err);
    };
    if (signal.aborted) {
      onAbort();
    } else {
      signal.addEventListener('abort', onAbort, { __proto__: null, once: true });
      finished(stream, () => signal.removeEventListener('abort', onAbort));
    }
    return stream;
  }

  const isErrored = (s) =>
    !!(
      s &&
      ((s._readableState && s._readableState.errored) ||
        (s._writableState && s._writableState.errored))
    );
  const isReadable = (s) => !!(s && s.readable && !s.destroyed);
  const isWritable = (s) => !!(s && s.writable && !s.destroyed);
  const isDisturbed = (s) =>
    !!(s && s._readableState && (s._readableState.flowing !== null || s._readableState.ended));

  Stream.Stream = Stream;
  Stream.Readable = Readable;
  Stream.Writable = Writable;
  Stream.Duplex = Duplex;
  Stream.Transform = Transform;
  Stream.PassThrough = PassThrough;
  Stream.pipeline = pipeline;
  Stream.finished = finished;
  Stream.addAbortSignal = addAbortSignal;
  Stream.duplexPair = duplexPair;
  Stream.getDefaultHighWaterMark = getDefaultHighWaterMark;
  Stream.setDefaultHighWaterMark = setDefaultHighWaterMark;
  Stream.isErrored = isErrored;
  Stream.isReadable = isReadable;
  Stream.isWritable = isWritable;
  Stream.isDisturbed = isDisturbed;

  // ---- node:stream/promises ----
  function pipelinePromise(...args) {
    return new PromiseCtor((resolve, reject) => {
      try {
        reflectApply(
          pipeline,
          undefined,
          arrayConcat(args, [(err) => (err ? reject(err) : resolve())]),
        );
      } catch (err) {
        reject(err);
      }
    });
  }
  function finishedPromise(stream, opts) {
    return new PromiseCtor((resolve, reject) => {
      try {
        finished(stream, opts, (err) => (err ? reject(err) : resolve()));
      } catch (err) {
        reject(err);
      }
    });
  }
  const streamPromisesModule = {
    pipeline: pipelinePromise,
    finished: finishedPromise,
  };
  streamPromisesModule.default = streamPromisesModule;
  Stream.promises = streamPromisesModule;

  // ---- node:stream/web (startup-captured Web Streams intrinsics, PROTO-ISO-01) ----
  const streamWebModule = {
    ReadableStream: P.ReadableStream,
    WritableStream: P.WritableStream,
    TransformStream: P.TransformStream,
    ByteLengthQueuingStrategy: P.ByteLengthQueuingStrategy,
    CountQueuingStrategy: P.CountQueuingStrategy,
    TextEncoderStream: P.TextEncoderStream,
    TextDecoderStream: P.TextDecoderStream,
    CompressionStream: P.CompressionStream,
    DecompressionStream: P.DecompressionStream,
  };
  streamWebModule.default = streamWebModule;

  // ---- node:stream/consumers ----
  async function consumeBuffer(stream) {
    const chunks = [];
    for await (const chunk of stream) {
      arrayPush(chunks, typeof chunk === 'string' ? Buffer.from(chunk) : Buffer.from(chunk));
    }
    return Buffer.concat(chunks);
  }
  async function consumeArrayBuffer(stream) {
    const buf = await consumeBuffer(stream);
    return safeViewCopyToArrayBuffer(buf);
  }
  async function consumeText(stream) {
    return (await consumeBuffer(stream)).toString('utf8');
  }
  async function consumeJson(stream) {
    return P.jsonParse(await consumeText(stream));
  }
  async function consumeBlob(stream) {
    return new P.Blob([await consumeBuffer(stream)]);
  }
  const streamConsumersModule = {
    buffer: consumeBuffer,
    arrayBuffer: consumeArrayBuffer,
    text: consumeText,
    json: consumeJson,
    blob: consumeBlob,
  };
  streamConsumersModule.default = streamConsumersModule;

  const streamModule = {
    default: Stream,
    Stream,
    Readable,
    Writable,
    Duplex,
    Transform,
    PassThrough,
    pipeline,
    finished,
    addAbortSignal,
    duplexPair,
    getDefaultHighWaterMark,
    setDefaultHighWaterMark,
    isErrored,
    isReadable,
    isWritable,
    isDisturbed,
    promises: streamPromisesModule,
  };

  return {
    __proto__: null,
    'node:stream': streamModule,
    'node:stream/promises': streamPromisesModule,
    'node:stream/web': streamWebModule,
    'node:stream/consumers': streamConsumersModule,
  };
}
