// Node.js global timers (nextTick, Timeout, Immediate, promisify.custom)
// extracted from js/node/globals.js. Preserves:
//   - NEXTTICK-01 budgeted process.nextTick via QuickJS JS_EnqueueJob
//   - PR33-P1-2 zero-allocation active timer/nextTick stack pointers
//   - R-09 WebSocket origin_generation isolation and ALS snapshot swaps

export function createNodeGlobalTimers(P, native, hooks) {
  const {
    TypeError: TypeErrorCtor,
    objectDefineProperty,
    performance,
    setTimeout: intrinsicSetTimeout,
    clearTimeout: intrinsicClearTimeout,
    clearInterval: intrinsicClearInterval,
    createNodeError,
    invalidArgType,
    reflectApply,
  } = P;
  const { reportUncaughtCompatError, emitWarning } = hooks;

  let asyncHookNotifier = null;
  // PR33-P1-2: Zero-allocation active timer/nextTick stack pointer so
  // dynamically lazy-loaded async_hooks.executionAsyncResource() resolves
  // the enclosing Timeout / Immediate / TickObject handle.
  let currentTimerResource = null;
  let currentTickCb = null;
  let currentTickArgs = null;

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

  function getActiveResourcesInfo() {
    const ar = getActiveResourcesBag(false);
    const out = [];
    if (!ar) return out;
    const tCount = P.setSizeGet(ar.timeouts);
    for (let i = 0; i < tCount; i++) P.arrayPush(out, 'Timeout');
    const iCount = P.setSizeGet(ar.immediates);
    for (let i = 0; i < iCount; i++) P.arrayPush(out, 'Immediate');
    return out;
  }

  function normalizeTimerDelay(delay) {
    if (delay === undefined) return 1;
    let after = delay * 1;
    if (!(after >= 1 && after <= 2147483647)) {
      if (after > 2147483647) {
        emitWarning(
          `${after} does not fit into a 32-bit signed integer.\nTimeout duration was set to 1.`,
          'TimeoutOverflowWarning',
        );
      } else if (after < 0) {
        const bag = native.getRequestBag(true);
        if (!bag || !bag.warnedTimeoutNegative) {
          if (bag) bag.warnedTimeoutNegative = true;
          emitWarning(
            `${after} is a negative number.\nTimeout duration was set to 1.`,
            'TimeoutNegativeWarning',
          );
        }
      } else if (P.numberIsNaN(after)) {
        const bag = native.getRequestBag(true);
        if (!bag || !bag.warnedTimeoutNaN) {
          if (bag) bag.warnedTimeoutNaN = true;
          emitWarning(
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
        flushDelay: 0,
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
      st.flushDelay = 0;
      return;
    }
    const wantDelay = useDelay !== undefined ? (useDelay ? 1 : 0) : st.flushDelay;
    const wantRefed = st.refedCount > 0;
    if (st.flushId > 0 && st.flushRefed === wantRefed && st.flushDelay === wantDelay) return;
    if (st.flushId > 0) {
      intrinsicClearTimeout(st.flushId);
      st.flushId = 0;
    }
    st.flushRefed = wantRefed;
    st.flushDelay = wantDelay;
    const sched = wantRefed ? intrinsicSetTimeout : intrinsicSetTimeoutUnref;
    st.flushId = sched(
      () => {
        st.flushId = 0;
        st.flushDelay = 0;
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
      wantDelay,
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

  function setAsyncHookNotifier(notifier) {
    asyncHookNotifier = notifier;
  }

  function getCurrentTimerResource() {
    if (currentTimerResource !== null) return currentTimerResource;
    if (currentTickCb !== null) {
      return { callback: currentTickCb, args: currentTickArgs };
    }
    return null;
  }

  return {
    nextTick,
    normalizeTimerDelay,
    setTimeout,
    clearTimeout,
    setInterval,
    clearInterval,
    setImmediate,
    clearImmediate,
    getActiveResourcesInfo,
    setAsyncHookNotifier,
    getCurrentTimerResource,
  };
}
