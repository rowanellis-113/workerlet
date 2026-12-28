// workerlet nodejs_compat startup globals slice (compiled into separate .rodata
// bytecode and evaluated ONLY when WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT is active).
//
// Installs:
//   - global (alias for globalThis)
//   - Buffer (BUF-ISO-01 zero-filled, no shared slab)
//   - process (ENV-ISO-01 request-local COW env, NEXTTICK-01 budgeted nextTick,
//     Node 22.3+ getBuiltinModule returning undefined for unsupported modules)
//   - setImmediate / clearImmediate
//
// Returns { primordials, bufferModule, processModule } to C++ WorkerRuntime so
// every lazy node:* slice shares the startup-frozen primordials table without
// exposing it on globalThis (PROTO-ISO-01).

import { captureNodePrimordials } from './primordials.js';
import { createBufferModule } from './buffer.js';

export function initNodeCompatGlobals(native) {
  const P = captureNodePrimordials();
  const bufferModule = createBufferModule(P, native);
  const { Buffer } = bufferModule;

  const {
    Object: ObjectCtor,
    Proxy: ProxyCtor,
    BigInt: BigIntCtor,
    Error: ErrorCtor,
    TypeError: TypeErrorCtor,
    objectDefineProperty,
    objectFreeze,
    arraySlice,
    mathFloor,
    performance,
    console: globalConsole,
    setTimeout: intrinsicSetTimeout,
    clearTimeout: intrinsicClearTimeout,
    setInterval: intrinsicSetInterval,
    clearInterval: intrinsicClearInterval,
    createNodeError,
    invalidArgType,
    reflectApply,
  } = P;

  // ---- ENV-ISO-01: Request-local COW process.env Proxy backed by C++ ----
  const envTarget = { __proto__: null };
  const processEnv = new ProxyCtor(envTarget, {
    get(_target, prop) {
      if (typeof prop !== 'string') return undefined;
      return native.envGet(prop);
    },
    set(_target, prop, value) {
      if (typeof prop !== 'string') return true;
      native.envSet(prop, P.String(value));
      return true;
    },
    has(_target, prop) {
      if (typeof prop !== 'string') return false;
      return native.envHas(prop);
    },
    deleteProperty(_target, prop) {
      if (typeof prop !== 'string') return true;
      return native.envDelete(prop);
    },
    ownKeys() {
      return native.envKeys();
    },
    getOwnPropertyDescriptor(_target, prop) {
      if (typeof prop !== 'string') return undefined;
      const val = native.envGet(prop);
      if (val === undefined) return undefined;
      return {
        value: val,
        writable: true,
        enumerable: true,
        configurable: true,
      };
    },
    defineProperty(_target, prop, descriptor) {
      if (typeof prop !== 'string') return false;
      if (descriptor && P.objectHasOwn(descriptor, 'value')) {
        native.envSet(prop, P.String(descriptor.value));
        return true;
      }
      return false;
    },
  });

  // ---- NEXTTICK-01: Budgeted process.nextTick via QuickJS JS_EnqueueJob ----
  function nextTick(callback, ...args) {
    if (typeof callback !== 'function') {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        'The "callback" argument must be of type function.',
        TypeErrorCtor,
      );
    }
    native.enqueueNextTick(() => {
      try {
        reflectApply(callback, undefined, args);
      } catch (err) {
        if (processObj.emit('uncaughtException', err)) return;
        if (P.reportError) P.reportError(err);
        else throw err;
      }
    });
  }

  // ---- Node.js Timeout / Immediate wrappers (nodejs_compat mode only) ----
  function normalizeTimerDelay(delay) {
    const n = P.Number(delay);
    if (!P.numberIsFinite(n) || n < 0 || n > 2147483647) return 0;
    return P.mathTrunc(n);
  }

  const intrinsicSetTimeoutUnref =
    typeof native.setTimeoutUnref === 'function' ? native.setTimeoutUnref : intrinsicSetTimeout;

  function Timeout(callback, delay, args, isRepeat) {
    this._callback = callback;
    this._delay = normalizeTimerDelay(delay);
    this._args = args;
    this._repeat = isRepeat ? this._delay : null;
    this._destroyed = false;
    this._refed = true;
    this._id = 0;
    this._deadline = performance.now() + this._delay;
    this._originGen = native.currentRequestGeneration();
    this._als = native.alsGetSnapshot();
    this._schedule(this._delay);
  }

  Timeout.prototype._cancelNative = function _cancelNative() {
    if (this._id > 0) {
      if (this._repeat !== null && this._refed) {
        intrinsicClearInterval(this._id);
      } else {
        intrinsicClearTimeout(this._id);
      }
      this._id = 0;
    }
  };

  Timeout.prototype._schedule = function _schedule(delayOverride) {
    const self = this;
    const d = delayOverride !== undefined ? delayOverride : this._delay;
    this._deadline = performance.now() + d;
    if (this._repeat !== null) {
      if (this._refed) {
        this._id = intrinsicSetInterval(() => {
          if (self._destroyed) return;
          self._deadline = performance.now() + self._delay;
          reflectApply(self._callback, self, self._args);
        }, d);
      } else {
        // Real C-level unreffed repeating timer via setTimeoutUnref chaining so
        // tjs_cancel_unreffed_context_timers cancels it cleanly on terminal settlement.
        const step = () => {
          if (self._destroyed || self._refed) return;
          self._deadline = performance.now() + self._delay;
          self._id = intrinsicSetTimeoutUnref(step, self._delay);
          reflectApply(self._callback, self, self._args);
        };
        this._id = intrinsicSetTimeoutUnref(step, d);
      }
    } else if (this._refed) {
      this._id = intrinsicSetTimeout(() => {
        if (self._destroyed) return;
        self._destroyed = true;
        self._id = 0;
        reflectApply(self._callback, self, self._args);
      }, d);
    } else {
      this._id = intrinsicSetTimeoutUnref(() => {
        if (self._destroyed) return;
        self._destroyed = true;
        self._id = 0;
        reflectApply(self._callback, self, self._args);
      }, d);
    }
  };

  Timeout.prototype._rescheduleWithRef = function _rescheduleWithRef(nextRefed) {
    if (this._refed === nextRefed) return;
    if (this._destroyed || this._id <= 0) {
      this._refed = nextRefed;
      return;
    }
    if (native.currentRequestGeneration() !== this._originGen || !native.isRequestActive()) {
      this._refed = nextRefed;
      return;
    }
    const rem = P.mathMax(0, P.mathFloor(this._deadline - performance.now()));
    this._cancelNative();
    this._refed = nextRefed;
    const prevAls = native.alsSwapSnapshot(this._als);
    try {
      this._schedule(rem);
    } finally {
      native.alsSwapSnapshot(prevAls);
    }
  };

  Timeout.prototype.hasRef = function hasRef() {
    return this._refed;
  };

  Timeout.prototype.ref = function ref() {
    this._rescheduleWithRef(true);
    return this;
  };

  Timeout.prototype.unref = function unref() {
    this._rescheduleWithRef(false);
    return this;
  };

  Timeout.prototype.refresh = function refresh() {
    // PR31-P0-2: never hijack another request's RequestToken / ALS / env or orphan
    // an in-flight cross-origin timer.
    if (native.currentRequestGeneration() !== this._originGen || !native.isRequestActive()) {
      return this;
    }
    this._cancelNative();
    this._destroyed = false;
    const prevAls = native.alsSwapSnapshot(this._als);
    try {
      this._schedule(this._delay);
    } finally {
      native.alsSwapSnapshot(prevAls);
    }
    return this;
  };

  Timeout.prototype.close = function close() {
    const ct = globalThis.clearTimeout;
    if (typeof ct === 'function') ct(this);
    else clearTimeout(this);
    return this;
  };

  Timeout.prototype[P.symToPrimitive] = function toPrimitive() {
    return this._id;
  };

  if (P.symDispose) {
    Timeout.prototype[P.symDispose] = function disposeTimeout() {
      const ct = globalThis.clearTimeout;
      if (typeof ct === 'function') ct(this);
      else clearTimeout(this);
    };
  }

  function setTimeout(callback, delay, ...args) {
    if (typeof callback !== 'function') {
      throw invalidArgType('callback', 'function', callback);
    }
    return new Timeout(callback, delay, args, false);
  }

  function setInterval(callback, delay, ...args) {
    if (typeof callback !== 'function') {
      throw invalidArgType('callback', 'function', callback);
    }
    return new Timeout(callback, delay, args, true);
  }

  function clearTimeout(timer) {
    if (timer == null) return;
    if (timer instanceof Timeout) {
      timer._destroyed = true;
      timer._cancelNative();
      return;
    }
    // PR31-P1-5: only accept numeric or string timer IDs (never Symbol/BigInt/plain objects/Immediate).
    if (typeof timer === 'number' || typeof timer === 'string') {
      const id = P.Number(timer);
      if (P.numberIsFinite(id)) {
        intrinsicClearTimeout(id);
        intrinsicClearInterval(id);
      }
    }
  }

  function clearInterval(timer) {
    clearTimeout(timer);
  }

  function Immediate(callback, args) {
    this._callback = callback;
    this._args = args;
    this._destroyed = false;
    this._refed = true;
    this._originGen = native.currentRequestGeneration();
    this._als = native.alsGetSnapshot();
    this._id = 0;
    this._schedule();
  }

  Immediate.prototype._schedule = function _schedule() {
    const self = this;
    const sched = this._refed ? intrinsicSetTimeout : intrinsicSetTimeoutUnref;
    this._id = sched(() => {
      if (self._destroyed) return;
      self._destroyed = true;
      self._id = 0;
      reflectApply(self._callback, self, self._args);
    }, 0);
  };

  Immediate.prototype.hasRef = function hasRef() {
    return this._refed;
  };

  Immediate.prototype._rescheduleWithRef = function _rescheduleWithRef(nextRefed) {
    if (this._refed === nextRefed) return;
    if (this._destroyed || this._id <= 0) {
      this._refed = nextRefed;
      return;
    }
    if (native.currentRequestGeneration() !== this._originGen || !native.isRequestActive()) {
      this._refed = nextRefed;
      return;
    }
    intrinsicClearTimeout(this._id);
    this._id = 0;
    this._refed = nextRefed;
    const prevAls = native.alsSwapSnapshot(this._als);
    try {
      this._schedule();
    } finally {
      native.alsSwapSnapshot(prevAls);
    }
  };

  Immediate.prototype.ref = function ref() {
    this._rescheduleWithRef(true);
    return this;
  };

  Immediate.prototype.unref = function unref() {
    this._rescheduleWithRef(false);
    return this;
  };

  if (P.symDispose) {
    Immediate.prototype[P.symDispose] = function disposeImmediate() {
      const ci = globalThis.clearImmediate;
      if (typeof ci === 'function') ci(this);
      else clearImmediate(this);
    };
  }

  function setImmediate(callback, ...args) {
    if (typeof callback !== 'function') {
      throw invalidArgType('callback', 'function', callback);
    }
    return new Immediate(callback, args);
  }

  function clearImmediate(immediate) {
    if (!(immediate instanceof Immediate)) return;
    immediate._destroyed = true;
    intrinsicClearTimeout(immediate._id);
  }

  function validateTimerSignal(signal) {
    if (signal === undefined) return;
    if (signal === null || typeof signal !== 'object' || !('aborted' in signal)) {
      throw invalidArgType('options.signal', 'an instance of AbortSignal', signal);
    }
  }

  // Attach [util.promisify.custom] onto setTimeout & setImmediate so
  // util.promisify(setTimeout) / util.promisify(setImmediate) match Node.js.
  function promisifiedSetTimeout(delay, value, options) {
    const signal = P.getOpt(options, 'signal');
    const refOpt = P.getOpt(options, 'ref');
    return new P.Promise((resolve, reject) => {
      try {
        validateTimerSignal(signal);
      } catch (err) {
        return reject(err);
      }
      if (signal && signal.aborted) {
        return reject(
          signal.reason !== undefined
            ? signal.reason
            : createNodeError('ABORT_ERR', 'The operation was aborted'),
        );
      }
      const onAbort = () => {
        intrinsicClearTimeout(id);
        reject(
          signal.reason !== undefined
            ? signal.reason
            : createNodeError('ABORT_ERR', 'The operation was aborted'),
        );
      };
      const sched = refOpt === false ? intrinsicSetTimeoutUnref : intrinsicSetTimeout;
      const id = sched(() => {
        if (signal) signal.removeEventListener('abort', onAbort);
        resolve(value);
      }, normalizeTimerDelay(delay));
      if (signal) signal.addEventListener('abort', onAbort, { once: true });
    });
  }
  function promisifiedSetImmediate(value, options) {
    const signal = P.getOpt(options, 'signal');
    const refOpt = P.getOpt(options, 'ref');
    return new P.Promise((resolve, reject) => {
      try {
        validateTimerSignal(signal);
      } catch (err) {
        return reject(err);
      }
      if (signal && signal.aborted) {
        return reject(
          signal.reason !== undefined
            ? signal.reason
            : createNodeError('ABORT_ERR', 'The operation was aborted'),
        );
      }
      const onAbort = () => {
        clearImmediate(imm);
        reject(
          signal.reason !== undefined
            ? signal.reason
            : createNodeError('ABORT_ERR', 'The operation was aborted'),
        );
      };
      const imm = setImmediate(() => {
        if (signal) signal.removeEventListener('abort', onAbort);
        resolve(value);
      });
      if (refOpt === false) imm.unref();
      if (signal) signal.addEventListener('abort', onAbort, { once: true });
    });
  }
  objectDefineProperty(setTimeout, P.symPromisifyCustom, {
    value: promisifiedSetTimeout,
    writable: true,
    enumerable: false,
    configurable: true,
  });
  objectDefineProperty(setImmediate, P.symPromisifyCustom, {
    value: promisifiedSetImmediate,
    writable: true,
    enumerable: false,
    configurable: true,
  });

  // ---- process.hrtime & process.hrtime.bigint ----
  function hrtimeBigInt() {
    const ms = performance.now();
    return BigIntCtor(mathFloor(ms * 1e6));
  }

  function hrtime(prev) {
    const nowNs = hrtimeBigInt();
    let diff = nowNs;
    if (prev !== undefined) {
      if (!P.arrayIsArray(prev) || prev.length !== 2) {
        throw createNodeError(
          'ERR_INVALID_ARG_TYPE',
          'The "time" argument must be an instance of Array of length 2.',
          TypeErrorCtor,
        );
      }
      const prevNs = BigIntCtor(prev[0]) * 1000000000n + BigIntCtor(prev[1]);
      diff = nowNs - prevNs;
    }
    const secs = P.Number(diff / 1000000000n);
    const nanos = P.Number(diff % 1000000000n);
    return [secs, nanos];
  }
  hrtime.bigint = hrtimeBigInt;

  // ---- Minimal stdio stream shims (no ambient OS access; request-scoped listeners) ----
  function makeStdioShim(isErr) {
    const bagKey = isErr ? 'stderrListeners' : 'stdoutListeners';
    function getListeners(create) {
      const bag = native.getRequestBag(create);
      if (!bag) return null;
      if (!bag[bagKey]) {
        if (!create) return null;
        bag[bagKey] = { __proto__: null };
      }
      return bag[bagKey];
    }
    const shim = {
      isTTY: false,
      writable: true,
      write(chunk, encoding, cb) {
        if (typeof encoding === 'function') cb = encoding;
        const fn = isErr
          ? globalConsole && globalConsole.error
          : globalConsole && globalConsole.log;
        if (typeof fn === 'function') {
          const text =
            typeof chunk === 'string'
              ? chunk
              : Buffer.isBuffer(chunk)
                ? chunk.toString('utf8')
                : P.String(chunk);
          reflectApply(fn, globalConsole, [text]);
        }
        if (typeof cb === 'function') cb();
        return true;
      },
      end(chunk, encoding, cb) {
        if (typeof chunk === 'function') {
          cb = chunk;
          chunk = undefined;
        } else if (typeof encoding === 'function') {
          cb = encoding;
        }
        if (chunk !== undefined) this.write(chunk);
        if (typeof cb === 'function') cb();
        return this;
      },
      on(ev, fn) {
        if (typeof fn !== 'function') return this;
        const listeners = getListeners(true);
        if (!listeners) return this;
        const list = listeners[ev] || (listeners[ev] = []);
        P.arrayPush(list, fn);
        return this;
      },
      addListener(ev, fn) {
        return this.on(ev, fn);
      },
      once(ev, fn) {
        if (typeof fn !== 'function') return this;
        const wrap = (...a) => {
          this.off(ev, wrap);
          return reflectApply(fn, this, a);
        };
        wrap.listener = fn;
        return this.on(ev, wrap);
      },
      off(ev, fn) {
        const listeners = getListeners(false);
        const list = listeners && listeners[ev];
        if (!list) return this;
        for (let i = list.length - 1; i >= 0; i--) {
          if (list[i] === fn || list[i].listener === fn) {
            P.arraySplice(list, i, 1);
            if (list.length === 0) delete listeners[ev];
            break;
          }
        }
        return this;
      },
      removeListener(ev, fn) {
        return this.off(ev, fn);
      },
      listenerCount(ev) {
        const listeners = getListeners(false);
        return listeners && listeners[ev] ? listeners[ev].length : 0;
      },
      emit(ev, ...args) {
        const listeners = getListeners(false);
        const list = listeners && listeners[ev];
        if (!list || list.length === 0) return false;
        const snap = arraySlice(list);
        for (let i = 0; i < snap.length; i++) reflectApply(snap[i], this, args);
        return true;
      },
    };
    return shim;
  }
  const stdoutShim = makeStdioShim(false);
  const stderrShim = makeStdioShim(true);

  function selectPublicBuiltinExport(id, mod) {
    if (mod === undefined) return undefined;
    const bare = P.stringStartsWith(id, 'node:') ? P.stringSlice(id, 5) : id;
    if (
      bare === 'assert' ||
      bare === 'assert/strict' ||
      bare === 'events' ||
      bare === 'module' ||
      bare === 'path' ||
      bare === 'path/posix' ||
      bare === 'path/win32' ||
      bare === 'process' ||
      bare === 'stream' ||
      bare === 'util/types'
    ) {
      return mod.default;
    }
    return mod;
  }

  // ---- process object ----
  const versions = objectFreeze({
    node: '22.14.0',
    workerlet: native.workerletVersion || '0.7.2',
  });

  // PR31-RA-P0-2: store all process event listeners inside the C++-owned
  // per-RequestToken bag (native.getRequestBag) so retired request generations
  // are reclaimed O(1) in WorkerNodeCompatState::clear_request_env with zero
  // cross-request leakage or closure retention.
  function getProcessListenersMap(create) {
    const bag = native.getRequestBag(create);
    if (!bag) return null;
    if (!bag.listeners) {
      if (!create) return null;
      bag.listeners = { __proto__: null };
    }
    return bag.listeners;
  }

  const processObj = {
    env: processEnv,
    argv: [],
    argv0: 'workerlet',
    execArgv: [],
    execPath: '/workerlet',
    pid: 1,
    ppid: 0,
    title: 'workerlet',
    platform: 'linux',
    arch: native.arch || 'x64',
    version: 'v22.14.0',
    versions,
    release: objectFreeze({ name: 'node' }),
    features: objectFreeze({}),
    stdout: stdoutShim,
    stderr: stderrShim,
    nextTick,
    hrtime,
    cwd() {
      // PATH-ISO-01: deterministic virtual root across all OS platforms.
      return '/';
    },
    chdir() {
      throw createNodeError(
        'ERR_UNSUPPORTED_OPERATION',
        'process.chdir() is not supported in workerlet',
      );
    },
    exit() {
      throw createNodeError(
        'ERR_UNSUPPORTED_OPERATION',
        'process.exit() is not supported in workerlet',
      );
    },
    abort() {
      throw createNodeError(
        'ERR_UNSUPPORTED_OPERATION',
        'process.abort() is not supported in workerlet',
      );
    },
    uptime() {
      return performance.now() / 1000;
    },
    memoryUsage() {
      return {
        rss: 0,
        heapTotal: 0,
        heapUsed: 0,
        external: 0,
        arrayBuffers: 0,
      };
    },
    emitWarning(warning, type, code) {
      const msg =
        warning instanceof ErrorCtor
          ? warning.message
          : typeof warning === 'string'
            ? warning
            : P.String(warning);
      const label = typeof type === 'string' ? type : 'Warning';
      const prefix = typeof code === 'string' ? `[${code}] ` : '';
      if (globalConsole && typeof globalConsole.warn === 'function') {
        globalConsole.warn(`${prefix}${label}: ${msg}`);
      }
    },
    // Node 22.3+ contract: MUST return undefined (NEVER throw) for unsupported
    // or unknown built-in names so third-party feature detection stays clean.
    // Returns the public CommonJS/builtin export shape matching Node.js.
    getBuiltinModule(id) {
      if (typeof id !== 'string') return undefined;
      return selectPublicBuiltinExport(id, native.getBuiltinModule(id));
    },
    on(event, fn) {
      if (typeof fn !== 'function') return this;
      const map = getProcessListenersMap(true);
      const list = map[event] || (map[event] = []);
      P.arrayPush(list, fn);
      return this;
    },
    addListener(event, fn) {
      return this.on(event, fn);
    },
    once(event, fn) {
      if (typeof fn !== 'function') return this;
      const wrapped = (...args) => {
        this.off(event, wrapped);
        return reflectApply(fn, this, args);
      };
      wrapped.listener = fn;
      return this.on(event, wrapped);
    },
    off(event, fn) {
      const map = getProcessListenersMap(false);
      if (!map) return this;
      const list = map[event];
      if (!list) return this;
      for (let i = list.length - 1; i >= 0; i--) {
        const lfn = list[i];
        if (lfn === fn || lfn.listener === fn) {
          P.arraySplice(list, i, 1);
          if (list.length === 0) delete map[event];
          break;
        }
      }
      return this;
    },
    removeListener(event, fn) {
      return this.off(event, fn);
    },
    removeAllListeners(event) {
      const map = getProcessListenersMap(false);
      if (!map) return this;
      if (event === undefined) {
        const keys = P.objectKeys(map);
        for (let i = 0; i < keys.length; i++) {
          delete map[keys[i]];
        }
      } else {
        delete map[event];
      }
      return this;
    },
    listeners(event) {
      const map = getProcessListenersMap(false);
      if (!map) return [];
      const list = map[event];
      return list ? arraySlice(list) : [];
    },
    listenerCount(event) {
      const map = getProcessListenersMap(false);
      if (!map) return 0;
      const list = map[event];
      return list ? list.length : 0;
    },
    emit(event, ...args) {
      const map = getProcessListenersMap(false);
      if (!map) return false;
      const list = map[event];
      if (!list || list.length === 0) return false;
      const snap = arraySlice(list);
      const bag = event === 'exit' ? native.getRequestBag(true) : null;
      const prevExit = bag ? bag.inProcessExit : false;
      if (bag) bag.inProcessExit = true;
      try {
        for (let i = 0; i < snap.length; i++) {
          reflectApply(snap[i], this, args);
        }
      } finally {
        if (bag) bag.inProcessExit = prevExit;
      }
      return true;
    },
  };

  const processModule = {
    default: processObj,
    env: processEnv,
    argv: processObj.argv,
    argv0: processObj.argv0,
    execArgv: processObj.execArgv,
    execPath: processObj.execPath,
    pid: processObj.pid,
    ppid: processObj.ppid,
    title: processObj.title,
    platform: processObj.platform,
    arch: processObj.arch,
    version: processObj.version,
    versions: processObj.versions,
    release: processObj.release,
    features: processObj.features,
    stdout: processObj.stdout,
    stderr: processObj.stderr,
    nextTick,
    hrtime,
    cwd: processObj.cwd,
    chdir: processObj.chdir,
    exit: processObj.exit,
    abort: processObj.abort,
    uptime: processObj.uptime,
    memoryUsage: processObj.memoryUsage,
    emitWarning: processObj.emitWarning,
    getBuiltinModule: processObj.getBuiltinModule,
    on: processObj.on.bind(processObj),
    addListener: processObj.addListener.bind(processObj),
    once: processObj.once.bind(processObj),
    off: processObj.off.bind(processObj),
    removeListener: processObj.removeListener.bind(processObj),
    removeAllListeners: processObj.removeAllListeners.bind(processObj),
    listeners: processObj.listeners.bind(processObj),
    listenerCount: processObj.listenerCount.bind(processObj),
    emit: processObj.emit.bind(processObj),
  };

  // Install globals cleanly (configurable/writable like Node.js).
  const globalDesc = (value) => ({
    value,
    writable: true,
    enumerable: false,
    configurable: true,
  });
  objectDefineProperty(globalThis, 'global', globalDesc(globalThis));
  objectDefineProperty(globalThis, 'Buffer', globalDesc(Buffer));
  objectDefineProperty(globalThis, 'process', {
    value: processObj,
    writable: true,
    enumerable: true,
    configurable: true,
  });
  objectDefineProperty(globalThis, 'setTimeout', globalDesc(setTimeout));
  objectDefineProperty(globalThis, 'clearTimeout', globalDesc(clearTimeout));
  objectDefineProperty(globalThis, 'setInterval', globalDesc(setInterval));
  objectDefineProperty(globalThis, 'clearInterval', globalDesc(clearInterval));
  objectDefineProperty(globalThis, 'setImmediate', globalDesc(setImmediate));
  objectDefineProperty(globalThis, 'clearImmediate', globalDesc(clearImmediate));

  return {
    primordials: P,
    bufferModule,
    processModule,
    selectPublicBuiltinExport,
    setTimeout,
    clearTimeout,
    setInterval,
    clearInterval,
    setImmediate,
    clearImmediate,
    isInProcessExit() {
      const bag = native.getRequestBag(false);
      return Boolean(bag && bag.inProcessExit);
    },
  };
}
