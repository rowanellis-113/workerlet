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
import { createConsoleFactory } from './console.js';
import { installNodeWhatwgUrlSupport } from './url_whatwg_node.js';

export function initNodeCompatGlobals(native, bootBridge) {
  const P = captureNodePrimordials(bootBridge);
  const bufferModule = createBufferModule(P, native);
  const { Buffer } = bufferModule;

  const {
    Object: ObjectCtor,
    Proxy: ProxyCtor,
    BigInt: BigIntCtor,
    Error: ErrorCtor,
    TypeError: TypeErrorCtor,
    RangeError: RangeErrorCtor,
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
      if (typeof prop === 'symbol') {
        throw new TypeErrorCtor('Cannot convert a Symbol value to a string');
      }
      if (typeof value === 'symbol') {
        throw new TypeErrorCtor('Cannot convert a Symbol value to a string');
      }
      native.envSet(P.String(prop), P.String(value));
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
      if (typeof prop === 'symbol') {
        throw new TypeErrorCtor('Cannot convert a Symbol value to a string');
      }
      if (descriptor && ('get' in descriptor || 'set' in descriptor)) {
        throw createNodeError(
          'ERR_INVALID_OBJECT_DEFINE_PROPERTY',
          "'process.env' does not accept an accessor(getter/setter) descriptor",
          TypeErrorCtor,
        );
      }
      if (
        !descriptor ||
        !descriptor.configurable ||
        !descriptor.writable ||
        !descriptor.enumerable
      ) {
        throw createNodeError(
          'ERR_INVALID_OBJECT_DEFINE_PROPERTY',
          "'process.env' only accepts a configurable, writable, and enumerable data descriptor",
          TypeErrorCtor,
        );
      }
      if (typeof descriptor.value === 'symbol') {
        throw new TypeErrorCtor('Cannot convert a Symbol value to a string');
      }
      native.envSet(P.String(prop), P.String(descriptor.value));
      return true;
    },
  });

  let asyncHookNotifier = null;
  // PR33-P1-2: Zero-allocation active timer/nextTick stack pointer so
  // dynamically lazy-loaded async_hooks.executionAsyncResource() resolves
  // the enclosing Timeout / Immediate / TickObject handle.
  let currentTimerResource = null;
  let currentTickCb = null;
  let currentTickArgs = null;

  function reportUncaughtCompatError(err) {
    const bag = native.getRequestBag(false);
    if (bag && typeof bag.uncaughtExceptionCaptureCb === 'function') {
      bag.uncaughtExceptionCaptureCb(err);
      return;
    }
    if (processObj.emit('uncaughtException', err)) return;
    if (P.reportError) P.reportError(err);
    else throw err;
  }

  // ---- NEXTTICK-01: Budgeted process.nextTick via QuickJS JS_EnqueueJob ----
  function nextTick(callback, ...args) {
    if (typeof callback !== 'function') {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        'The "callback" argument must be of type function.',
        TypeErrorCtor,
      );
    }
    const tickResource = asyncHookNotifier ? { callback, args } : null;
    const initInfo = asyncHookNotifier ? asyncHookNotifier.init('TickObject', tickResource) : null;
    const asyncId = initInfo ? initInfo.id : 0;
    const triggerId = initInfo ? initInfo.triggerId : 0;
    native.enqueueNextTick(() => {
      const notifier = asyncHookNotifier;
      const prevTimer = currentTimerResource;
      const prevTickCb = currentTickCb;
      const prevTickArgs = currentTickArgs;
      currentTimerResource = tickResource;
      currentTickCb = tickResource ? null : callback;
      currentTickArgs = tickResource ? null : args;
      if (notifier) {
        notifier.before(asyncId, triggerId, tickResource);
      }
      try {
        reflectApply(callback, undefined, args);
      } catch (err) {
        reportUncaughtCompatError(err);
      } finally {
        currentTimerResource = prevTimer;
        currentTickCb = prevTickCb;
        currentTickArgs = prevTickArgs;
        if (notifier) {
          notifier.after(asyncId);
        }
      }
    });
  }

  // ---- Node.js Timeout / Immediate wrappers (nodejs_compat mode only) ----
  function getActiveResourcesBag(create) {
    const bag = native.getRequestBag(create);
    if (!bag) return null;
    if (!bag.activeResources) {
      if (!create) return null;
      bag.activeResources = {
        timeouts: new P.Set(),
        immediates: new P.Set(),
      };
    }
    return bag.activeResources;
  }

  function trackTimeoutActive(t, active) {
    const ar = getActiveResourcesBag(active);
    if (!ar) return;
    if (active) P.setAdd(ar.timeouts, t);
    else P.setDelete(ar.timeouts, t);
  }

  function trackImmediateActive(imm, active) {
    const ar = getActiveResourcesBag(active);
    if (!ar) return;
    if (active) P.setAdd(ar.immediates, imm);
    else P.setDelete(ar.immediates, imm);
  }

  function normalizeTimerDelay(delay) {
    if (delay === undefined) return 1;
    let after = delay * 1;
    if (!(after >= 1 && after <= 2147483647)) {
      if (after > 2147483647) {
        processObj.emitWarning(
          `${after} does not fit into a 32-bit signed integer.\nTimeout duration was set to 1.`,
          'TimeoutOverflowWarning',
        );
      } else if (after < 0) {
        const bag = native.getRequestBag(true);
        if (!bag || !bag.warnedTimeoutNegative) {
          if (bag) bag.warnedTimeoutNegative = true;
          processObj.emitWarning(
            `${after} is a negative number.\nTimeout duration was set to 1.`,
            'TimeoutNegativeWarning',
          );
        }
      } else if (P.numberIsNaN(after)) {
        const bag = native.getRequestBag(true);
        if (!bag || !bag.warnedTimeoutNaN) {
          if (bag) bag.warnedTimeoutNaN = true;
          processObj.emitWarning(
            `${delay} is not a number.\nTimeout duration was set to 1.`,
            'TimeoutNaNWarning',
          );
        }
      }
      after = 1;
    }
    return P.mathTrunc(after);
  }

  const intrinsicSetTimeoutUnref =
    typeof native.setTimeoutUnref === 'function' ? native.setTimeoutUnref : intrinsicSetTimeout;

  function Timeout(callback, delay, args, isRepeat) {
    this._onTimeout = callback;
    this._callback = callback;
    this._delay = normalizeTimerDelay(delay);
    this._idleTimeout = this._delay;
    this._args = args;
    this._repeat = isRepeat ? this._delay : null;
    this._destroyed = false;
    this._refed = true;
    this._id = 0;
    this._deadline = performance.now() + this._delay;
    this._originGen = native.currentRequestGeneration();
    this._als = native.alsGetSnapshot();
    const initInfo = asyncHookNotifier ? asyncHookNotifier.init('Timeout', this) : null;
    this._asyncId = initInfo ? initInfo.id : 0;
    this._triggerAsyncId = initInfo ? initInfo.triggerId : 0;
    trackTimeoutActive(this, true);
    this._schedule(this._delay);
  }

  Timeout.prototype._cancelNative = function _cancelNative() {
    if (this._id > 0) {
      intrinsicClearTimeout(this._id);
      intrinsicClearInterval(this._id);
      this._id = 0;
    }
  };

  Timeout.prototype._invoke = function _invoke() {
    if (this._destroyed || this._idleTimeout === -1 || typeof this._onTimeout !== 'function') {
      this._destroyed = true;
      this._cancelNative();
      trackTimeoutActive(this, false);
      return;
    }
    const aid = this._asyncId;
    const tid = this._triggerAsyncId;
    const notifier = asyncHookNotifier;
    const prevTimer = currentTimerResource;
    const prevTickCb = currentTickCb;
    const prevTickArgs = currentTickArgs;
    currentTimerResource = this;
    currentTickCb = null;
    currentTickArgs = null;
    if (notifier) notifier.before(aid, tid, this);
    try {
      reflectApply(this._onTimeout, this, this._args);
    } catch (err) {
      reportUncaughtCompatError(err);
    } finally {
      currentTimerResource = prevTimer;
      currentTickCb = prevTickCb;
      currentTickArgs = prevTickArgs;
      if (notifier) notifier.after(aid);
      if (this._destroyed || this._idleTimeout === -1 || typeof this._onTimeout !== 'function') {
        this._destroyed = true;
        this._cancelNative();
        trackTimeoutActive(this, false);
      } else if (this._repeat) {
        if (this._id === 0) {
          const nextDelay =
            typeof this._repeat === 'number' && this._repeat > 0 ? this._repeat : this._delay;
          this._schedule(nextDelay);
        }
      } else if (this._id === 0) {
        this._destroyed = true;
        trackTimeoutActive(this, false);
      }
    }
  };

  Timeout.prototype._schedule = function _schedule(delayOverride) {
    const self = this;
    const d = delayOverride !== undefined ? delayOverride : this._delay;
    this._deadline = performance.now() + d;
    const sched = this._refed ? intrinsicSetTimeout : intrinsicSetTimeoutUnref;
    this._id = sched(() => {
      self._id = 0;
      self._invoke();
    }, d);
  };

  Timeout.prototype._rescheduleWithRef = function _rescheduleWithRef(nextRefed) {
    if (this._refed === nextRefed) return;
    if (this._destroyed || this._id <= 0) {
      this._refed = nextRefed;
      trackTimeoutActive(this, false);
      return;
    }
    if (native.currentRequestGeneration() !== this._originGen || !native.isRequestActive()) {
      this._refed = nextRefed;
      return;
    }
    const rem = P.mathMax(0, P.mathFloor(this._deadline - performance.now()));
    this._cancelNative();
    this._refed = nextRefed;
    trackTimeoutActive(this, nextRefed);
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
    trackTimeoutActive(this, this._refed);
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
      // PR32-R2-P2-2: Only touch activeResources when clearing a timer from the same request.
      if (timer._originGen === native.currentRequestGeneration()) {
        trackTimeoutActive(timer, false);
      }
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

  // ---- Dedicated per-turn FIFO Immediate check queue ----
  function getImmediateState(create) {
    const bag = native.getRequestBag(create);
    if (!bag) return null;
    if (!bag.immState) {
      if (!create) return null;
      bag.immState = {
        queue: [],
        flushId: 0,
        flushRefed: false,
        refedCount: 0,
        flushing: false,
      };
    }
    return bag.immState;
  }

  function scheduleImmediateFlush(st, useDelay) {
    if (st.flushing && useDelay === undefined) return;
    if (st.queue.length === 0) {
      if (st.flushId > 0) {
        intrinsicClearTimeout(st.flushId);
        st.flushId = 0;
      }
      return;
    }
    const wantRefed = st.refedCount > 0;
    if (st.flushId > 0 && st.flushRefed === wantRefed) return;
    if (st.flushId > 0) {
      intrinsicClearTimeout(st.flushId);
      st.flushId = 0;
    }
    st.flushRefed = wantRefed;
    const sched = wantRefed ? intrinsicSetTimeout : intrinsicSetTimeoutUnref;
    st.flushId = sched(
      () => {
        st.flushId = 0;
        st.flushing = true;
        // Process ONLY immediates queued prior to this turn; newly queued ones wait
        // for the next event loop turn (after elapsed timers).
        const batch = st.queue;
        st.queue = [];
        try {
          for (let i = 0; i < batch.length; i++) {
            const imm = batch[i];
            if (imm._destroyed) continue;
            imm._destroyed = true;
            if (imm._refed) {
              if (st.refedCount > 0) st.refedCount--;
              trackImmediateActive(imm, false);
            }
            const prevAls = native.alsSwapSnapshot(imm._als);
            const aid = imm._asyncId;
            const tid = imm._triggerAsyncId;
            const notifier = asyncHookNotifier;
            const prevTimer = currentTimerResource;
            const prevTickCb = currentTickCb;
            const prevTickArgs = currentTickArgs;
            currentTimerResource = imm;
            currentTickCb = null;
            currentTickArgs = null;
            if (notifier) notifier.before(aid, tid, imm);
            try {
              reflectApply(imm._callback, imm, imm._args);
            } catch (err) {
              reportUncaughtCompatError(err);
            } finally {
              currentTimerResource = prevTimer;
              currentTickCb = prevTickCb;
              currentTickArgs = prevTickArgs;
              if (notifier) notifier.after(aid);
              native.alsSwapSnapshot(prevAls);
            }
          }
        } finally {
          st.flushing = false;
        }
        if (st.queue.length > 0) {
          // Chained setImmediate callbacks must yield to elapsed 1ms timers on the
          // next libuv turn (matches uv_check_t running after uv__run_timers, even
          // when Windows timer granularity makes batch duration < 1ms).
          scheduleImmediateFlush(st, 1);
        }
      },
      useDelay ? 1 : 0,
    );
  }

  function Immediate(callback, args) {
    this._callback = callback;
    this._args = args;
    this._destroyed = false;
    this._refed = true;
    this._originGen = native.currentRequestGeneration();
    this._als = native.alsGetSnapshot();
    const initInfo = asyncHookNotifier ? asyncHookNotifier.init('Immediate', this) : null;
    this._asyncId = initInfo ? initInfo.id : 0;
    this._triggerAsyncId = initInfo ? initInfo.triggerId : 0;
    const st = getImmediateState(true);
    if (st) {
      P.arrayPush(st.queue, this);
      st.refedCount++;
      trackImmediateActive(this, true);
      scheduleImmediateFlush(st);
    }
  }

  Immediate.prototype.hasRef = function hasRef() {
    return this._refed;
  };

  Immediate.prototype._setRef = function _setRef(nextRefed) {
    if (this._refed === nextRefed) return;
    this._refed = nextRefed;
    if (this._destroyed) return;
    if (native.currentRequestGeneration() !== this._originGen || !native.isRequestActive()) {
      return;
    }
    const st = getImmediateState(false);
    if (st) {
      if (nextRefed) st.refedCount++;
      else if (st.refedCount > 0) st.refedCount--;
      trackImmediateActive(this, nextRefed);
      scheduleImmediateFlush(st);
    }
  };

  Immediate.prototype.ref = function ref() {
    this._setRef(true);
    return this;
  };

  Immediate.prototype.unref = function unref() {
    this._setRef(false);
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
    if (immediate._destroyed) return;
    // PR32-P1-8: ignore cross-request clearImmediate so Request B's refedCount cannot drift.
    if (native.currentRequestGeneration() !== immediate._originGen) return;
    immediate._destroyed = true;
    const st = getImmediateState(false);
    if (st) {
      const idx = P.arrayIndexOf(st.queue, immediate);
      if (idx !== -1) {
        P.arraySplice(st.queue, idx, 1);
        if (immediate._refed && st.refedCount > 0) st.refedCount--;
      }
      trackImmediateActive(immediate, false);
      scheduleImmediateFlush(st);
    }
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
  function makeStdioShim(bagKey, isErr) {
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
  const stdoutShim = makeStdioShim('stdoutListeners', false);
  const stderrShim = makeStdioShim('stderrListeners', true);
  const stdinShim = makeStdioShim('stdinListeners', false);
  stdinShim.fd = 0;
  stdinShim.writable = false;
  stdinShim.readable = true;
  objectDefineProperty(stdinShim, 'isRaw', {
    configurable: true,
    enumerable: true,
    get() {
      const bag = native.getRequestBag(false);
      return bag ? Boolean(bag.stdinIsRaw) : false;
    },
    set(v) {
      const bag = native.getRequestBag(true);
      if (bag) bag.stdinIsRaw = Boolean(v);
    },
  });
  objectDefineProperty(stdinShim, 'destroyed', {
    configurable: true,
    enumerable: true,
    get() {
      const bag = native.getRequestBag(false);
      return bag ? Boolean(bag.stdinDestroyed) : false;
    },
    set(v) {
      const bag = native.getRequestBag(true);
      if (bag) bag.stdinDestroyed = Boolean(v);
    },
  });
  stdinShim.setRawMode = function setRawMode(flag) {
    this.isRaw = Boolean(flag);
    return this;
  };
  stdinShim.pause = function pause() {
    return this;
  };
  stdinShim.resume = function resume() {
    return this;
  };
  stdinShim.setEncoding = function setEncoding() {
    return this;
  };
  stdinShim.destroy = function destroy() {
    this.destroyed = true;
    return this;
  };
  stdinShim.end = function end() {
    return this;
  };

  function selectPublicBuiltinExport(id, mod) {
    if (mod === undefined) return undefined;
    const bare = P.stringStartsWith(id, 'node:') ? P.stringSlice(id, 5) : id;
    if (
      bare === 'assert' ||
      bare === 'assert/strict' ||
      bare === 'console' ||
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
    workerlet: native.workerletVersion || '0.7.3',
  });

  const processFeatures = objectFreeze({
    inspector: false,
    debug: false,
    uv: true,
    ipv6: true,
    openssl_is_boringssl: false,
    tls_alpn: true,
    tls_sni: true,
    tls_ocsp: false,
    tls: true,
    cached_builtins: true,
    require_module: true,
    typescript: false,
  });

  // Frozen immutable Set-like for process.allowedNodeEnvironmentFlags.
  const ALLOWED_FLAGS_LIST = [
    '-r',
    '-C',
    '--conditions',
    '--cpu-prof',
    '--disable-proto',
    '--dns-result-order',
    '--enable-fips',
    '--enable-source-maps',
    '--experimental-default-type',
    '--experimental-import-meta-resolve',
    '--experimental-loader',
    '--experimental-network-imports',
    '--experimental-permission',
    '--experimental-policy',
    '--experimental-strip-types',
    '--experimental-vm-modules',
    '--force-context-aware',
    '--force-fips',
    '--frozen-intrinsics',
    '--heap-prof',
    '--icu-data-dir',
    '--import',
    '--input-type',
    '--insecure-http-parser',
    '--max-http-header-size',
    '--max-old-space-size',
    '--no-addons',
    '--no-deprecation',
    '--no-experimental-fetch',
    '--no-warnings',
    '--openssl-config',
    '--pending-deprecation',
    '--perf-basic-prof',
    '--perf-basic-prof-only-functions',
    '--preserve-symlinks',
    '--preserve-symlinks-main',
    '--redirect-warnings',
    '--report-compact',
    '--report-directory',
    '--report-filename',
    '--report-on-fatalerror',
    '--report-on-signal',
    '--report-signal',
    '--report-uncaught-exception',
    '--require',
    '--stack-trace-limit',
    '--throw-deprecation',
    '--title',
    '--tls-cipher-list',
    '--tls-max-v1.2',
    '--tls-max-v1.3',
    '--tls-min-v1.0',
    '--tls-min-v1.1',
    '--tls-min-v1.2',
    '--tls-min-v1.3',
    '--trace-deprecation',
    '--trace-event-categories',
    '--trace-event-file-pattern',
    '--trace-sigint',
    '--trace-sync-io',
    '--trace-tls',
    '--trace-uncaught',
    '--trace-warnings',
    '--track-heap-objects',
    '--unhandled-rejections',
    '--use-bundled-ca',
    '--use-largepages',
    '--use-openssl-ca',
    '--v8-pool-size',
    '--zero-fill-buffers',
  ];
  const allowedFlagsBacking = new P.Set(ALLOWED_FLAGS_LIST);
  const allowedFlagsNormalized = new P.Set();
  for (let i = 0; i < ALLOWED_FLAGS_LIST.length; i++) {
    const f = ALLOWED_FLAGS_LIST[i];
    P.setAdd(allowedFlagsNormalized, f);
    if (P.stringStartsWith(f, '--')) {
      P.setAdd(allowedFlagsNormalized, P.stringSlice(f, 2));
    } else if (P.stringStartsWith(f, '-') && f.length === 2) {
      P.setAdd(allowedFlagsNormalized, P.stringSlice(f, 1));
    }
  }

  class NodeEnvironmentFlagsSet extends P.Set {
    constructor() {
      super();
    }
    get size() {
      return P.setSizeGet(allowedFlagsBacking);
    }
    has(value) {
      if (typeof value !== 'string' || value.length === 0) return false;
      const eq = P.stringIndexOf(value, '=');
      let key = eq !== -1 ? P.stringSlice(value, 0, eq) : value;
      if (P.stringStartsWith(key, '---')) return false;
      if (P.stringStartsWith(key, '--')) {
        const body = P.stringSlice(key, 2);
        if (body.length <= 1) return false;
        key = `--${P.stringReplace(body, /_/g, '-')}`;
        return P.setHas(allowedFlagsBacking, key);
      }
      if (P.stringStartsWith(key, '-')) {
        return key.length === 2 && P.setHas(allowedFlagsBacking, key);
      }
      const norm = P.stringReplace(key, /_/g, '-');
      return P.setHas(allowedFlagsNormalized, norm);
    }
    add() {
      return this;
    }
    delete() {
      return false;
    }
    clear() {}
    keys() {
      return P.setValues(allowedFlagsBacking);
    }
    values() {
      return P.setValues(allowedFlagsBacking);
    }
    entries() {
      const out = [];
      P.setForEach(allowedFlagsBacking, (v) => P.arrayPush(out, [v, v]));
      return out[P.symIterator]();
    }
    forEach(cb, thisArg) {
      P.setForEach(allowedFlagsBacking, (v) => {
        reflectApply(cb, thisArg, [v, v, this]);
      });
    }
    [P.symIterator]() {
      return P.setValues(allowedFlagsBacking);
    }
  }
  const allowedNodeEnvironmentFlags = objectFreeze(new NodeEnvironmentFlagsSet());

  function validateCpuUsagePrev(prevValue) {
    if (prevValue === undefined) return null;
    if (prevValue === null || typeof prevValue !== 'object' || P.arrayIsArray(prevValue)) {
      throw invalidArgType('prevValue', 'object', prevValue);
    }
    const u = prevValue.user;
    if (typeof u !== 'number') {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        `The "prevValue.user" property must be of type number.${P.formatReceived(u)}`,
        TypeErrorCtor,
      );
    }
    if (!P.numberIsFinite(u) || u < 0) {
      throw createNodeError(
        'ERR_INVALID_ARG_VALUE',
        `The property 'prevValue.user' is invalid. Received ${u}`,
        P.RangeError,
      );
    }
    const s = prevValue.system;
    if (s !== undefined) {
      if (typeof s !== 'number') {
        throw createNodeError(
          'ERR_INVALID_ARG_TYPE',
          `The "prevValue.system" property must be of type number.${P.formatReceived(s)}`,
          TypeErrorCtor,
        );
      }
      if (!P.numberIsFinite(s) || s < 0) {
        throw createNodeError(
          'ERR_INVALID_ARG_VALUE',
          `The property 'prevValue.system' is invalid. Received ${s}`,
          P.RangeError,
        );
      }
    }
    return { user: u, system: s === undefined ? 0 : s };
  }

  function sampleCpuUsage(prevValue) {
    const prev = validateCpuUsagePrev(prevValue);
    const nowUs = mathFloor(performance.now() * 1000);
    const user = nowUs;
    const system = 0;
    if (!prev) return { user, system };
    return {
      user: P.mathMax(0, user - prev.user),
      system: P.mathMax(0, system - prev.system),
    };
  }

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

  function process() {}
  const processObj = P.objectCreate(process.prototype);
  P.objectAssign(processObj, {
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
    release: objectFreeze({ name: 'node', lts: 'Jod' }),
    features: processFeatures,
    allowedNodeEnvironmentFlags,
    stdin: stdinShim,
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
    availableMemory() {
      return typeof native.jsHeapLimit === 'number' ? native.jsHeapLimit : 67108864;
    },
    constrainedMemory() {
      return typeof native.jsHeapLimit === 'number' ? native.jsHeapLimit : 67108864;
    },
    cpuUsage(prevValue) {
      return sampleCpuUsage(prevValue);
    },
    threadCpuUsage(prevValue) {
      return sampleCpuUsage(prevValue);
    },
    setSourceMapsEnabled(val) {
      if (typeof val !== 'boolean') {
        throw invalidArgType('val', 'boolean', val);
      }
      const bag = native.getRequestBag(true);
      if (bag) bag.sourceMapsEnabled = val;
    },
    setUncaughtExceptionCaptureCallback(fn) {
      if (fn !== null && typeof fn !== 'function') {
        throw createNodeError(
          'ERR_INVALID_ARG_TYPE',
          `The "fn" argument must be of type function or null.${P.formatReceived(fn)}`,
          TypeErrorCtor,
        );
      }
      const bag = native.getRequestBag(true);
      if (fn !== null && bag && bag.uncaughtExceptionCaptureCb != null) {
        throw createNodeError(
          'ERR_UNCAUGHT_EXCEPTION_CAPTURE_ALREADY_SET',
          '`process.setupUncaughtExceptionCapture()` was called while a capture callback was already active',
          ErrorCtor,
        );
      }
      if (bag) bag.uncaughtExceptionCaptureCb = fn;
    },
    hasUncaughtExceptionCaptureCallback() {
      const bag = native.getRequestBag(false);
      return Boolean(bag && bag.uncaughtExceptionCaptureCb != null);
    },
    getActiveResourcesInfo() {
      const ar = getActiveResourcesBag(false);
      const out = [];
      if (!ar) return out;
      const tCount = P.setSizeGet(ar.timeouts);
      for (let i = 0; i < tCount; i++) P.arrayPush(out, 'Timeout');
      const iCount = P.setSizeGet(ar.immediates);
      for (let i = 0; i < iCount; i++) P.arrayPush(out, 'Immediate');
      return out;
    },
    emitWarning(warning, type, code) {
      let warnObj;
      if (warning instanceof ErrorCtor) {
        warnObj = warning;
      } else {
        let name = 'Warning';
        let warnCode = code;
        if (type && typeof type === 'object') {
          if (typeof type.type === 'string') name = type.type;
          if (typeof type.code === 'string') warnCode = type.code;
        } else if (typeof type === 'string') {
          name = type;
        }
        warnObj = new ErrorCtor(typeof warning === 'string' ? warning : P.String(warning));
        warnObj.name = name;
        if (warnCode !== undefined) warnObj.code = warnCode;
      }
      native.enqueueNextTick(() => {
        if (processObj.emit('warning', warnObj)) return;
        const prefix = warnObj.code ? `[${warnObj.code}] ` : '';
        if (globalConsole && typeof globalConsole.warn === 'function') {
          globalConsole.warn(`${prefix}${warnObj.name}: ${warnObj.message}`);
        }
      });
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
    prependListener(event, fn) {
      if (typeof fn !== 'function') return this;
      const map = getProcessListenersMap(true);
      const list = map[event] || (map[event] = []);
      P.arrayUnshift(list, fn);
      return this;
    },
    prependOnceListener(event, fn) {
      if (typeof fn !== 'function') return this;
      const wrapped = (...args) => {
        this.off(event, wrapped);
        return reflectApply(fn, this, args);
      };
      wrapped.listener = fn;
      return this.prependListener(event, wrapped);
    },
    rawListeners(event) {
      const map = getProcessListenersMap(false);
      if (!map) return [];
      const list = map[event];
      return list ? arraySlice(list) : [];
    },
    eventNames() {
      const map = getProcessListenersMap(false);
      return map ? P.objectKeys(map) : [];
    },
    setMaxListeners(n) {
      if (typeof n !== 'number' || n < 0 || P.numberIsNaN(n)) {
        throw createNodeError(
          'ERR_OUT_OF_RANGE',
          `The value of "n" is out of range. It must be a non-negative number. Received ${n}`,
          RangeErrorCtor,
        );
      }
      const bag = native.getRequestBag(true);
      if (bag) bag.processMaxListeners = n;
      return this;
    },
    getMaxListeners() {
      const bag = native.getRequestBag(false);
      return bag && bag.processMaxListeners !== undefined ? bag.processMaxListeners : 10;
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
  });
  // PR32-P1-8: Keep process.env non-writable so Request A cannot clobber ENV-ISO-01 globally.
  objectDefineProperty(processObj, 'env', {
    value: processEnv,
    writable: false,
    enumerable: true,
    configurable: false,
  });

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
    allowedNodeEnvironmentFlags: processObj.allowedNodeEnvironmentFlags,
    stdin: processObj.stdin,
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
    availableMemory: processObj.availableMemory,
    constrainedMemory: processObj.constrainedMemory,
    cpuUsage: processObj.cpuUsage,
    threadCpuUsage: processObj.threadCpuUsage,
    setSourceMapsEnabled: processObj.setSourceMapsEnabled,
    setUncaughtExceptionCaptureCallback: processObj.setUncaughtExceptionCaptureCallback,
    hasUncaughtExceptionCaptureCallback: processObj.hasUncaughtExceptionCaptureCallback,
    getActiveResourcesInfo: processObj.getActiveResourcesInfo,
    emitWarning: processObj.emitWarning,
    getBuiltinModule: processObj.getBuiltinModule,
    on: processObj.on.bind(processObj),
    addListener: processObj.addListener.bind(processObj),
    prependListener: processObj.prependListener.bind(processObj),
    prependOnceListener: processObj.prependOnceListener.bind(processObj),
    once: processObj.once.bind(processObj),
    off: processObj.off.bind(processObj),
    removeListener: processObj.removeListener.bind(processObj),
    removeAllListeners: processObj.removeAllListeners.bind(processObj),
    listeners: processObj.listeners.bind(processObj),
    rawListeners: processObj.rawListeners.bind(processObj),
    listenerCount: processObj.listenerCount.bind(processObj),
    eventNames: processObj.eventNames.bind(processObj),
    setMaxListeners: processObj.setMaxListeners.bind(processObj),
    getMaxListeners: processObj.getMaxListeners.bind(processObj),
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
  if (typeof P.queueMicrotask === 'function' && typeof native.withNonPromiseJob === 'function') {
    const wrappedQueueMicrotask = function queueMicrotask(cb) {
      return native.withNonPromiseJob(P.queueMicrotask, cb);
    };
    objectDefineProperty(globalThis, 'queueMicrotask', globalDesc(wrappedQueueMicrotask));
  }

  // Install Event phase constants on global Event (WHATWG DOM / Node Event).
  if (P.Event) {
    const phases = [
      ['NONE', 0],
      ['CAPTURING_PHASE', 1],
      ['AT_TARGET', 2],
      ['BUBBLING_PHASE', 3],
    ];
    for (let i = 0; i < phases.length; i++) {
      const [k, v] = phases[i];
      if (!P.objectHasOwn(P.Event, k)) {
        objectDefineProperty(P.Event, k, {
          value: v,
          writable: false,
          enumerable: true,
          configurable: false,
        });
      }
    }
  }

  // Align WebCrypto AES-GCM short-ciphertext OperationError message with Node.js.
  if (P.crypto && P.crypto.subtle && typeof P.crypto.subtle.decrypt === 'function') {
    const subtleProto = P.objectGetPrototypeOf(P.crypto.subtle);
    const origDecrypt = subtleProto && subtleProto.decrypt;
    if (typeof origDecrypt === 'function') {
      subtleProto.decrypt = function decrypt(algorithm, key, data) {
        const res = reflectApply(origDecrypt, this, [algorithm, key, data]);
        const algoName =
          typeof algorithm === 'string'
            ? algorithm
            : algorithm && typeof algorithm === 'object'
              ? algorithm.name
              : undefined;
        if (typeof algoName === 'string' && P.stringToUpperCase(algoName) === 'AES-GCM') {
          const tagBits =
            algorithm && typeof algorithm === 'object' && algorithm.tagLength !== undefined
              ? algorithm.tagLength
              : 128;
          const dataLen = data && typeof data.byteLength === 'number' ? data.byteLength : -1;
          if (dataLen >= 0 && dataLen < tagBits / 8) {
            return P.promiseThen(res, undefined, (err) => {
              if (err && err.name === 'OperationError') {
                throw new globalThis.DOMException(
                  'The provided data is too small.',
                  'OperationError',
                );
              }
              throw err;
            });
          }
        }
        return res;
      };
    }
  }

  // Install Node Console instance on globalThis.console so globalThis.console === require('console')
  // and globalThis.console instanceof Console.
  const { Console: NodeConsole, globalConsoleInst } = createConsoleFactory(
    P,
    native,
    processObj,
    globalConsole,
  );
  objectDefineProperty(globalThis, 'console', globalDesc(globalConsoleInst));

  // Install Node-mode WHATWG URL / URLSearchParams / URLPattern global support
  // once at nodejs_compat startup (fetching node:util lazily on inspect only).
  const whatwgUrl = installNodeWhatwgUrlSupport(P, () => native.getBuiltinModule('node:util'));

  return {
    primordials: P,
    bufferModule,
    processModule,
    ProcessCtor: process,
    NodeConsole,
    consoleInstance: globalConsoleInst,
    whatwgUrl,
    selectPublicBuiltinExport,
    normalizeTimerDelay,
    setTimeout,
    clearTimeout,
    setInterval,
    clearInterval,
    setImmediate,
    clearImmediate,
    reportUncaughtCompatError,
    isInProcessExit() {
      const bag = native.getRequestBag(false);
      return Boolean(bag && bag.inProcessExit);
    },
    setAsyncHookNotifier(notifier) {
      asyncHookNotifier = notifier;
    },
    getCurrentTimerResource() {
      if (currentTimerResource !== null) return currentTimerResource;
      if (currentTickCb !== null) {
        return { callback: currentTickCb, args: currentTickArgs };
      }
      return null;
    },
  };
}
