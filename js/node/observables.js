// workerlet node:async_hooks, node:diagnostics_channel, node:timers (+ /promises),
// and node:perf_hooks implementations (ALS-ISO-01 & PROTO-ISO-01).

export function initNodeObservablesModules(P, native, globalTimers) {
  const {
    Map: MapCtor,
    Promise: PromiseCtor,
    TypeError: TypeErrorCtor,
    objectCreate,
    objectFreeze,
    arrayPush,
    arraySlice,
    arraySplice,
    arrayIndexOf,
    mapGet,
    mapSet,
    mapHas,
    mapDelete,
    mapEntries,
    reflectApply,
    createNodeError,
    invalidArgType,
    setTimeout: intrinsicSetTimeout,
    clearTimeout: intrinsicClearTimeout,
    setInterval: intrinsicSetInterval,
    clearInterval: intrinsicClearInterval,
    performance,
  } = P;
  const processObj = globalTimers.processModule ? globalTimers.processModule.default : null;

  function deferChannelError(err) {
    // PR31-P0-3 & PR32-R2-P1-7: use native.enqueueNextTick directly (PROTO-ISO-01) and
    // delegate to globals.js reportUncaughtCompatError so process.setUncaughtExceptionCaptureCallback
    // and same-request 'uncaughtException' listeners both fire without killing the Worker.
    native.enqueueNextTick(() => {
      if (typeof globalTimers.reportUncaughtCompatError === 'function') {
        globalTimers.reportUncaughtCompatError(err);
        return;
      }
      if (processObj && processObj.emit('uncaughtException', err)) {
        return;
      }
      if (P.reportError) {
        P.reportError(err);
      } else {
        throw err;
      }
    });
  }

  // ---- node:async_hooks (ALS-ISO-01 & HOOK-ISO-01) ----
  // Snapshot is an immutable Map stored in QuickJS JSContext::current_als_snapshot.
  // AsyncHooks (createHook / AsyncResource) are strictly request-scoped via
  // native.getRequestBag() + native.acquirePromiseHook() (JS_SetPromiseHook).
  let nextAlsId = 1;

  function getHookState(create) {
    const bag = native.getRequestBag(create);
    if (!bag) return null;
    if (!bag.asyncHooks) {
      if (!create) return null;
      bag.asyncHooks = {
        nextAsyncId: 2,
        idStack: [1],
        triggerStack: [0],
        resourceStack: [{}],
        hooks: [],
        promiseIds: new P.WeakMap(),
        promiseTriggers: new P.WeakMap(),
        asyncTriggerById: new MapCtor(),
        destroyQueue: [],
        destroyScheduled: false,
      };
    }
    return bag.asyncHooks;
  }

  function currentExecutionAsyncId() {
    const st = getHookState(false);
    if (!st || st.idStack.length === 0) return 1;
    return st.idStack[st.idStack.length - 1];
  }

  function currentTriggerAsyncId() {
    const st = getHookState(false);
    if (!st || st.triggerStack.length === 0) return 0;
    return st.triggerStack[st.triggerStack.length - 1];
  }

  function currentExecutionAsyncResource() {
    const st = getHookState(false);
    if (!st || st.resourceStack.length <= 1) {
      const activeTimer =
        typeof globalTimers.getCurrentTimerResource === 'function'
          ? globalTimers.getCurrentTimerResource()
          : null;
      if (activeTimer !== null) return activeTimer;
      if (!st || st.resourceStack.length === 0) return {};
    }
    return st.resourceStack[st.resourceStack.length - 1];
  }

  function emitHookInit(st, id, type, triggerId, resource) {
    const list = st.hooks;
    if (list.length === 0) return;
    const snap = arraySlice(list);
    for (let i = 0; i < snap.length; i++) {
      const h = snap[i];
      if (h.enabled && h.init) h.init(id, type, triggerId, resource);
    }
  }

  function emitHookBefore(st, id) {
    const list = st.hooks;
    if (list.length === 0) return;
    const snap = arraySlice(list);
    for (let i = 0; i < snap.length; i++) {
      const h = snap[i];
      if (h.enabled && h.before) h.before(id);
    }
  }

  function emitHookAfter(st, id) {
    const list = st.hooks;
    if (list.length === 0) return;
    const snap = arraySlice(list);
    for (let i = 0; i < snap.length; i++) {
      const h = snap[i];
      if (h.enabled && h.after) h.after(id);
    }
  }

  function emitHookPromiseResolve(st, id) {
    const list = st.hooks;
    if (list.length === 0) return;
    const snap = arraySlice(list);
    for (let i = 0; i < snap.length; i++) {
      const h = snap[i];
      if (h.enabled && h.promiseResolve) h.promiseResolve(id);
    }
  }

  function flushDestroyQueue(st) {
    st.destroyScheduled = false;
    while (st.destroyQueue.length > 0) {
      const id = P.arrayShift(st.destroyQueue);
      const list = st.hooks;
      if (list.length === 0) continue;
      const snap = arraySlice(list);
      for (let i = 0; i < snap.length; i++) {
        const h = snap[i];
        if (h.enabled && h.destroy) h.destroy(id);
      }
    }
  }

  function enqueueDestroy(st, id) {
    arrayPush(st.destroyQueue, id);
    if (!st.destroyScheduled) {
      st.destroyScheduled = true;
      native.enqueueNextTick(() => flushDestroyQueue(st));
    }
  }

  // Register single JS_SetPromiseHook dispatcher (only invoked when C++ has active hooks).
  if (typeof native.setPromiseHookHandler === 'function') {
    native.setPromiseHookHandler((type, promise, parentPromise) => {
      const st = getHookState(false);
      if (!st || st.hooks.length === 0) return;
      if (type === 0) {
        // JS_PROMISE_HOOK_INIT
        const id = st.nextAsyncId++;
        const triggerId =
          parentPromise !== undefined && parentPromise !== null
            ? P.weakMapGet(st.promiseIds, parentPromise) || currentExecutionAsyncId()
            : currentExecutionAsyncId();
        P.weakMapSet(st.promiseIds, promise, id);
        P.weakMapSet(st.promiseTriggers, promise, triggerId);
        mapSet(st.asyncTriggerById, id, triggerId);
        emitHookInit(st, id, 'PROMISE', triggerId, promise);
        return id;
      } else if (type === 1) {
        // JS_PROMISE_HOOK_BEFORE
        let id = P.weakMapGet(st.promiseIds, promise);
        let triggerId = P.weakMapGet(st.promiseTriggers, promise);
        if (id === undefined) {
          id = st.nextAsyncId++;
          triggerId = currentExecutionAsyncId();
          P.weakMapSet(st.promiseIds, promise, id);
          P.weakMapSet(st.promiseTriggers, promise, triggerId);
          mapSet(st.asyncTriggerById, id, triggerId);
        }
        arrayPush(st.idStack, id);
        arrayPush(st.triggerStack, triggerId || 0);
        arrayPush(st.resourceStack, promise);
        emitHookBefore(st, id);
      } else if (type === 2) {
        // JS_PROMISE_HOOK_AFTER
        let id = P.weakMapGet(st.promiseIds, promise);
        if (id === undefined) {
          id = st.nextAsyncId++;
          P.weakMapSet(st.promiseIds, promise, id);
        }
        if (st.idStack.length > 1 && st.idStack[st.idStack.length - 1] === id) {
          P.arrayPop(st.idStack);
          P.arrayPop(st.triggerStack);
          P.arrayPop(st.resourceStack);
        }
        emitHookAfter(st, id);
      } else if (type === 3) {
        // JS_PROMISE_HOOK_RESOLVE
        let id = P.weakMapGet(st.promiseIds, promise);
        if (id === undefined) {
          id = st.nextAsyncId++;
          P.weakMapSet(st.promiseIds, promise, id);
        }
        emitHookPromiseResolve(st, id);
        return id;
      } else if (type === 4 || type === 6) {
        // PROMISE_JOB_BEFORE (4 = emit callbacks, 6 = idStack only; `promise` arg is POD asyncId)
        const id = typeof promise === 'number' && promise > 0 ? promise : st.nextAsyncId++;
        const triggerId = mapGet(st.asyncTriggerById, id) || currentExecutionAsyncId();
        arrayPush(st.idStack, id);
        arrayPush(st.triggerStack, triggerId);
        arrayPush(st.resourceStack, {});
        if (type === 4) emitHookBefore(st, id);
      } else if (type === 5 || type === 7) {
        // PROMISE_JOB_AFTER (5 = emit callbacks, 7 = idStack only; `promise` arg is POD asyncId)
        let id = typeof promise === 'number' && promise > 0 ? promise : undefined;
        if (st.idStack.length > 1) {
          const topId = P.arrayPop(st.idStack);
          P.arrayPop(st.triggerStack);
          P.arrayPop(st.resourceStack);
          if (id === undefined) id = topId;
        }
        if (id === undefined) id = st.nextAsyncId++;
        if (type === 5) emitHookAfter(st, id);
      }
    });
  }

  // Wire TickObject / Immediate / Timeout notifications to globals.js (0-cost when no hooks active).
  if (typeof globalTimers.setAsyncHookNotifier === 'function') {
    globalTimers.setAsyncHookNotifier({
      init(type, resource) {
        const st = getHookState(false);
        const triggerId = currentExecutionAsyncId();
        if (!st) return { id: 0, triggerId };
        const id = st.nextAsyncId++;
        if (st.hooks.length > 0) {
          emitHookInit(st, id, type, triggerId, resource);
        }
        return { id, triggerId };
      },
      before(id, triggerId, resource) {
        // PR32-R2-P1-7: Lazily allocate request hook state so executionAsyncResource()
        // observes the active Timeout/Immediate even without createHook().enable().
        const st = getHookState(true);
        if (!st) return;
        const effectiveId = id > 0 ? id : st.nextAsyncId++;
        arrayPush(st.idStack, effectiveId);
        arrayPush(st.triggerStack, triggerId !== undefined ? triggerId : currentExecutionAsyncId());
        arrayPush(st.resourceStack, resource || {});
        if (id > 0 && st.hooks.length > 0) emitHookBefore(st, id);
      },
      after(id) {
        const st = getHookState(false);
        if (!st) return;
        if (st.idStack.length > 1) {
          P.arrayPop(st.idStack);
          P.arrayPop(st.triggerStack);
          P.arrayPop(st.resourceStack);
        }
        if (id > 0 && st.hooks.length > 0) emitHookAfter(st, id);
      },
    });
  }

  function createHook(callbacks) {
    if (callbacks === null || typeof callbacks !== 'object') {
      throw invalidArgType('callbacks', 'Object', callbacks);
    }
    const names = ['init', 'before', 'after', 'destroy', 'promiseResolve'];
    const rec = {
      init: undefined,
      before: undefined,
      after: undefined,
      destroy: undefined,
      promiseResolve: undefined,
      enabled: false,
      enabledGen: -1,
    };
    for (let i = 0; i < names.length; i++) {
      const k = names[i];
      const fn = P.getOpt(callbacks, k);
      if (fn !== undefined) {
        if (typeof fn !== 'function') {
          throw createNodeError(
            'ERR_ASYNC_CALLBACK',
            `hook.${k} must be a function`,
            TypeErrorCtor,
          );
        }
        rec[k] = fn;
      }
    }
    const hook = {
      enable() {
        if (native.alsIsTopLevel() || !native.isRequestActive()) {
          throw new TypeErrorCtor(
            'async_hooks.createHook().enable() is not allowed during top-level module evaluation',
          );
        }
        const curGen = native.currentRequestGeneration();
        if (rec.enabled && rec.enabledGen === curGen) return hook;
        // PR32-R2-P2-1: Allocate JS hook state before acquiring native promise hook refcount.
        const st = getHookState(true);
        native.acquirePromiseHook();
        rec.enabled = true;
        rec.enabledGen = curGen;
        arrayPush(st.hooks, rec);
        return hook;
      },
      disable() {
        const curGen = native.currentRequestGeneration();
        if (!rec.enabled || rec.enabledGen !== curGen) return hook;
        rec.enabled = false;
        rec.enabledGen = -1;
        const st = getHookState(false);
        if (st) {
          const idx = arrayIndexOf(st.hooks, rec);
          if (idx !== -1) arraySplice(st.hooks, idx, 1);
        }
        native.releasePromiseHook();
        return hook;
      },
    };
    return hook;
  }

  function cloneSnapshotWith(prev, key, value, hasValue) {
    const next = prev !== undefined && prev !== null ? new MapCtor(prev) : new MapCtor();
    if (hasValue) {
      mapSet(next, key, value);
    } else {
      mapDelete(next, key);
    }
    return P.mapSizeGet(next) === 0 ? undefined : next;
  }

  function restoreAlsAfterRun(id, prev, next) {
    const cur = native.alsGetSnapshot();
    if (cur === next) {
      native.alsSwapSnapshot(prev);
      return;
    }
    const hadPrev = prev !== undefined && prev !== null && mapHas(prev, id);
    const prevVal = hadPrev ? mapGet(prev, id) : undefined;
    native.alsSwapSnapshot(cloneSnapshotWith(cur, id, prevVal, hadPrev));
  }

  function enterAlsRunObj(self, store) {
    const prev = native.alsGetSnapshot();
    const next = prev !== undefined && prev !== null ? new MapCtor(prev) : new MapCtor();
    mapSet(next, self._id, store);
    native.alsSwapSnapshot(next);
    return [prev, next];
  }

  function enterAlsExitObj(self) {
    const prev = native.alsGetSnapshot();
    let next = undefined;
    if (prev !== undefined && prev !== null) {
      const m = new MapCtor(prev);
      mapDelete(m, self._id);
      if (P.mapSizeGet(m) > 0) next = m;
    }
    native.alsSwapSnapshot(next);
    return [prev, next];
  }

  function leaveAlsPair(self, pair) {
    restoreAlsAfterRun(self._id, pair[0], pair[1]);
  }

  function enterAsyncScope(res) {
    const sameOrigin =
      native.isRequestActive() && native.currentRequestGeneration() === res._originGen;
    if (!sameOrigin) {
      return undefined;
    }
    const st = getHookState(true);
    const prevSnap = native.alsSwapSnapshot(res._snapshot);
    if (st) {
      arrayPush(st.idStack, res._asyncId);
      arrayPush(st.triggerStack, res._triggerAsyncId);
      arrayPush(st.resourceStack, res);
      if (st.hooks.length > 0) emitHookBefore(st, res._asyncId);
    }
    return [prevSnap];
  }

  function leaveAsyncScope(res, token) {
    if (token === undefined) return;
    const st = getHookState(false);
    if (st) {
      if (st.hooks.length > 0) emitHookAfter(st, res._asyncId);
      if (st.idStack.length > 1) {
        P.arrayPop(st.idStack);
        P.arrayPop(st.triggerStack);
        P.arrayPop(st.resourceStack);
      }
    }
    native.alsSwapSnapshot(token[0]);
  }

  class AsyncLocalStorage {
    constructor() {
      this._id = nextAlsId++;
    }

    static bind(fn) {
      if (typeof fn !== 'function') {
        throw createNodeError(
          'ERR_INVALID_ARG_TYPE',
          'The "fn" argument must be of type function.',
          TypeErrorCtor,
        );
      }
      const snapshot = native.alsGetSnapshot();
      return function boundAls(...args) {
        const prev = native.alsSwapSnapshot(snapshot);
        try {
          return reflectApply(fn, this, args);
        } finally {
          native.alsSwapSnapshot(prev);
        }
      };
    }

    static snapshot() {
      const snapshot = native.alsGetSnapshot();
      return function runInSnapshot(fn, ...args) {
        if (typeof fn !== 'function') {
          throw createNodeError(
            'ERR_INVALID_ARG_TYPE',
            'The "fn" argument must be of type function.',
            TypeErrorCtor,
          );
        }
        const prev = native.alsSwapSnapshot(snapshot);
        try {
          return reflectApply(fn, undefined, args);
        } finally {
          native.alsSwapSnapshot(prev);
        }
      };
    }

    disable() {
      const snap = native.alsGetSnapshot();
      if (snap !== undefined && snap !== null && mapHas(snap, this._id)) {
        native.alsSwapSnapshot(cloneSnapshotWith(snap, this._id, undefined, false));
      }
    }

    getStore() {
      const snap = native.alsGetSnapshot();
      if (snap === undefined || snap === null) return undefined;
      return mapGet(snap, this._id);
    }

    enterWith(store) {
      if (native.alsIsTopLevel()) {
        throw new TypeErrorCtor(
          'AsyncLocalStorage.prototype.enterWith() is not allowed during top-level module evaluation',
        );
      }
      const next = cloneSnapshotWith(native.alsGetSnapshot(), this._id, store, true);
      native.alsSwapSnapshot(next);
    }
  }
  AsyncLocalStorage.prototype.run = native.makeScopedRunner(0, enterAlsRunObj, leaveAlsPair);
  AsyncLocalStorage.prototype.exit = native.makeScopedRunner(1, enterAlsExitObj, leaveAlsPair);

  class AsyncResource {
    constructor(type, options) {
      if (typeof type !== 'string') {
        throw invalidArgType('type', 'string', type);
      }
      if (type.length === 0) {
        throw createNodeError(
          'ERR_ASYNC_TYPE',
          'The "type" argument must be a non-empty string.',
          TypeErrorCtor,
        );
      }
      let triggerId;
      if (typeof options === 'number') {
        triggerId = options;
      } else if (options !== undefined && options !== null && typeof options === 'object') {
        triggerId = P.getOpt(options, 'triggerAsyncId');
      }
      const st = getHookState(true);
      if (triggerId === undefined) {
        triggerId = currentExecutionAsyncId();
      } else {
        if (typeof triggerId !== 'number' || !P.numberIsInteger(triggerId) || triggerId < -1) {
          throw createNodeError(
            'ERR_INVALID_ASYNC_ID',
            `Invalid triggerAsyncId value: ${triggerId}`,
            P.RangeError,
          );
        }
        if (triggerId === -1) triggerId = currentExecutionAsyncId();
      }
      this.type = type;
      this._asyncId = st ? st.nextAsyncId++ : 2;
      this._triggerAsyncId = triggerId;
      this._originGen = native.currentRequestGeneration();
      this._snapshot = native.alsGetSnapshot();
      this._destroyed = false;
      if (st && st.hooks.length > 0) {
        emitHookInit(st, this._asyncId, type, this._triggerAsyncId, this);
      }
    }

    static bind(fn, type = 'bound-anonymous-fn', thisArg) {
      if (typeof fn !== 'function') {
        throw createNodeError(
          'ERR_INVALID_ARG_TYPE',
          'The "fn" argument must be of type function.',
          TypeErrorCtor,
        );
      }
      const resource = new AsyncResource(type);
      return resource.bind(fn, thisArg);
    }

    asyncId() {
      return this._asyncId;
    }

    triggerAsyncId() {
      return this._triggerAsyncId;
    }

    emitDestroy() {
      if (this._destroyed) return this;
      this._destroyed = true;
      const st = getHookState(false);
      if (st && st.hooks.length > 0) {
        enqueueDestroy(st, this._asyncId);
      }
      return this;
    }

    bind(fn, thisArg) {
      if (typeof fn !== 'function') {
        throw createNodeError(
          'ERR_INVALID_ARG_TYPE',
          'The "fn" argument must be of type function.',
          TypeErrorCtor,
        );
      }
      const resource = this;
      const bound = function boundAsyncResource(...args) {
        return resource.runInAsyncScope(fn, thisArg === undefined ? this : thisArg, ...args);
      };
      bound.asyncResource = resource;
      return bound;
    }
  }
  AsyncResource.prototype.runInAsyncScope = native.makeScopedRunner(
    2,
    enterAsyncScope,
    leaveAsyncScope,
  );

  const asyncHooksModule = {
    AsyncLocalStorage,
    AsyncResource,
    executionAsyncId: currentExecutionAsyncId,
    triggerAsyncId: currentTriggerAsyncId,
    executionAsyncResource: currentExecutionAsyncResource,
    createHook,
  };
  asyncHooksModule.default = asyncHooksModule;

  // ---- node:diagnostics_channel (PR32-R2-P1-3: canonical Channel + per-RequestToken isolation) ----
  // Top-level module evaluation registers base subscribers/stores on the canonical Channel so
  // APM/logger hooks remain visible across all requests; in-request subscriptions live in
  // native.getRequestBag().dcState (keyed by Channel) so cached Channel handles NEVER leak
  // subscribers or stores across requests.
  const kMaxDiagnosticsChannels = 4096;
  const canonicalChannels = new MapCtor();

  function getRequestDcEntry(ch, create) {
    if (!native.isRequestActive()) return null;
    const bag = native.getRequestBag(create);
    if (!bag) return null;
    if (!bag.dcState) {
      if (!create) return null;
      bag.dcState = new MapCtor();
    }
    let entry = mapGet(bag.dcState, ch);
    if (!entry) {
      if (!create) return null;
      entry = { subscribers: [], stores: [] };
      mapSet(bag.dcState, ch, entry);
    }
    return entry;
  }

  function evictInactiveChannelsIfFull() {
    if (P.mapSizeGet(canonicalChannels) < kMaxDiagnosticsChannels) return;
    P.mapForEach(canonicalChannels, (ch, key) => {
      if (!ch.hasSubscribers) mapDelete(canonicalChannels, key);
    });
  }

  function ensureChannelRegistered(ch) {
    if (!mapHas(canonicalChannels, ch.name)) {
      evictInactiveChannelsIfFull();
      if (P.mapSizeGet(canonicalChannels) >= kMaxDiagnosticsChannels) {
        throw createNodeError(
          'ERR_OUT_OF_RANGE',
          'diagnostics_channel registry capacity exceeded',
          P.RangeError,
        );
      }
      mapSet(canonicalChannels, ch.name, ch);
    }
  }

  class Channel {
    constructor(name) {
      this.name = name;
      this._baseSubscribers = [];
      this._baseStores = [];
    }

    get hasSubscribers() {
      if (this._baseSubscribers.length > 0 || this._baseStores.length > 0) return true;
      const req = getRequestDcEntry(this, false);
      return Boolean(req && (req.subscribers.length > 0 || req.stores.length > 0));
    }

    subscribe(subscription) {
      if (typeof subscription !== 'function') {
        throw createNodeError(
          'ERR_INVALID_ARG_TYPE',
          'The "subscription" argument must be of type function.',
          TypeErrorCtor,
        );
      }
      ensureChannelRegistered(this);
      if (native.isRequestActive()) {
        arrayPush(getRequestDcEntry(this, true).subscribers, subscription);
      } else {
        arrayPush(this._baseSubscribers, subscription);
      }
    }

    unsubscribe(subscription) {
      if (native.isRequestActive()) {
        const req = getRequestDcEntry(this, false);
        if (!req) return false;
        const idx = arrayIndexOf(req.subscribers, subscription);
        if (idx === -1) return false;
        arraySplice(req.subscribers, idx, 1);
        return true;
      }
      const idx = arrayIndexOf(this._baseSubscribers, subscription);
      if (idx === -1) return false;
      arraySplice(this._baseSubscribers, idx, 1);
      if (!this.hasSubscribers && mapGet(canonicalChannels, this.name) === this) {
        mapDelete(canonicalChannels, this.name);
      }
      return true;
    }

    publish(message) {
      const req = getRequestDcEntry(this, false);
      const baseSubs = this._baseSubscribers;
      const reqSubs = req ? req.subscribers : null;
      if (baseSubs.length === 0 && (!reqSubs || reqSubs.length === 0)) return;
      const subs = [];
      for (let i = 0; i < baseSubs.length; i++) arrayPush(subs, baseSubs[i]);
      if (reqSubs) {
        for (let i = 0; i < reqSubs.length; i++) arrayPush(subs, reqSubs[i]);
      }
      for (let i = 0; i < subs.length; i++) {
        try {
          subs[i](message, this.name);
        } catch (err) {
          deferChannelError(err);
        }
      }
    }

    bindStore(store, transform) {
      ensureChannelRegistered(this);
      if (native.isRequestActive()) {
        arrayPush(getRequestDcEntry(this, true).stores, { store, transform });
      } else {
        arrayPush(this._baseStores, { store, transform });
      }
    }

    unbindStore(store) {
      if (native.isRequestActive()) {
        const req = getRequestDcEntry(this, false);
        if (!req) return false;
        for (let i = 0; i < req.stores.length; i++) {
          if (req.stores[i].store === store) {
            arraySplice(req.stores, i, 1);
            return true;
          }
        }
        return false;
      }
      for (let i = 0; i < this._baseStores.length; i++) {
        if (this._baseStores[i].store === store) {
          arraySplice(this._baseStores, i, 1);
          if (!this.hasSubscribers && mapGet(canonicalChannels, this.name) === this) {
            mapDelete(canonicalChannels, this.name);
          }
          return true;
        }
      }
      return false;
    }

    runStores(context, fn, thisArg, ...args) {
      const req = getRequestDcEntry(this, false);
      const stores = [];
      for (let i = 0; i < this._baseStores.length; i++) arrayPush(stores, this._baseStores[i]);
      if (req) {
        for (let i = 0; i < req.stores.length; i++) arrayPush(stores, req.stores[i]);
      }
      let idx = 0;
      const next = () => {
        if (idx >= stores.length) {
          this.publish(context);
          return reflectApply(fn, thisArg, args);
        }
        const entry = stores[idx++];
        let val = context;
        if (typeof entry.transform === 'function') {
          try {
            val = entry.transform(context);
          } catch (err) {
            deferChannelError(err);
            return next();
          }
        }
        return entry.store.run(val, next);
      };
      return next();
    }
  }

  function channel(name) {
    if (typeof name !== 'string' && typeof name !== 'symbol') {
      throw invalidArgType('name', 'string or symbol', name);
    }
    let ch = mapGet(canonicalChannels, name);
    if (!ch) {
      evictInactiveChannelsIfFull();
      if (P.mapSizeGet(canonicalChannels) >= kMaxDiagnosticsChannels) {
        throw createNodeError(
          'ERR_OUT_OF_RANGE',
          'diagnostics_channel registry capacity exceeded',
          P.RangeError,
        );
      }
      ch = new Channel(name);
      mapSet(canonicalChannels, name, ch);
    }
    return ch;
  }

  function hasSubscribers(name) {
    const ch = mapGet(canonicalChannels, name);
    return ch ? ch.hasSubscribers : false;
  }

  function subscribe(name, onMessage) {
    channel(name).subscribe(onMessage);
  }

  function unsubscribe(name, onMessage) {
    const ch = mapGet(canonicalChannels, name);
    return ch ? ch.unsubscribe(onMessage) : false;
  }

  const TRACING_EVENTS = ['start', 'end', 'asyncStart', 'asyncEnd', 'error'];

  class TracingChannel {
    constructor(nameOrChannels) {
      if (typeof nameOrChannels === 'string') {
        this.start = channel(`tracing:${nameOrChannels}:start`);
        this.end = channel(`tracing:${nameOrChannels}:end`);
        this.asyncStart = channel(`tracing:${nameOrChannels}:asyncStart`);
        this.asyncEnd = channel(`tracing:${nameOrChannels}:asyncEnd`);
        this.error = channel(`tracing:${nameOrChannels}:error`);
      } else if (nameOrChannels && typeof nameOrChannels === 'object') {
        for (let i = 0; i < TRACING_EVENTS.length; i++) {
          const ev = TRACING_EVENTS[i];
          const ch = nameOrChannels[ev];
          if (ch === undefined || ch === null) {
            throw new TypeErrorCtor('Cannot convert undefined or null to object');
          }
          if (!(ch instanceof Channel)) {
            throw createNodeError(
              'ERR_INVALID_ARG_TYPE',
              `The "nameOrChannels.${ev}" property must be an instance of Channel.${P.formatReceived(ch)}`,
              TypeErrorCtor,
            );
          }
          this[ev] = ch;
        }
      } else {
        throw createNodeError(
          'ERR_INVALID_ARG_TYPE',
          `The "nameOrChannels" argument must be of type string or an instance of TracingChannel or Object.${P.formatReceived(nameOrChannels)}`,
          TypeErrorCtor,
        );
      }
    }

    get hasSubscribers() {
      return (
        this.start.hasSubscribers ||
        this.end.hasSubscribers ||
        this.asyncStart.hasSubscribers ||
        this.asyncEnd.hasSubscribers ||
        this.error.hasSubscribers
      );
    }

    subscribe(subscribers) {
      if (!subscribers || typeof subscribers !== 'object') return;
      for (let i = 0; i < TRACING_EVENTS.length; i++) {
        const ev = TRACING_EVENTS[i];
        const fn = P.getOpt(subscribers, ev);
        if (typeof fn === 'function') {
          this[ev].subscribe(fn);
        }
      }
    }

    unsubscribe(subscribers) {
      if (!subscribers || typeof subscribers !== 'object') return false;
      let ok = true;
      for (let i = 0; i < TRACING_EVENTS.length; i++) {
        const ev = TRACING_EVENTS[i];
        const fn = P.getOpt(subscribers, ev);
        if (typeof fn === 'function') {
          if (!this[ev].unsubscribe(fn)) ok = false;
        }
      }
      return ok;
    }

    traceSync(fn, context = {}, thisArg, ...args) {
      if (!this.hasSubscribers) return reflectApply(fn, thisArg, args);
      return this.start.runStores(context, () => {
        try {
          const result = reflectApply(fn, thisArg, args);
          context.result = result;
          return result;
        } catch (err) {
          context.error = err;
          this.error.publish(context);
          throw err;
        } finally {
          this.end.publish(context);
        }
      });
    }

    tracePromise(fn, context = {}, thisArg, ...args) {
      if (!this.hasSubscribers) return reflectApply(fn, thisArg, args);
      return this.start.runStores(context, () => {
        let promise;
        try {
          promise = reflectApply(fn, thisArg, args);
        } catch (err) {
          context.error = err;
          this.error.publish(context);
          this.end.publish(context);
          throw err;
        }
        this.end.publish(context);
        return P.promiseThen(
          P.promiseResolve(promise),
          (result) => {
            context.result = result;
            this.asyncStart.publish(context);
            this.asyncEnd.publish(context);
            return result;
          },
          (err) => {
            context.error = err;
            this.error.publish(context);
            this.asyncStart.publish(context);
            this.asyncEnd.publish(context);
            throw err;
          },
        );
      });
    }

    traceCallback(fn, position = -1, context = {}, thisArg, ...args) {
      // PR31-P2-1: fast-path when no subscribers are active, and avoid overwriting
      // context.result set by synchronous callbacks via traceSync().
      if (!this.hasSubscribers) return reflectApply(fn, thisArg, args);
      const cbIdx = position < 0 ? args.length + position : position;
      const origCb = args[cbIdx];
      if (typeof origCb !== 'function') {
        throw invalidArgType('callback', 'function', origCb);
      }
      const self = this;
      args[cbIdx] = function tracedCallback(...cbArgs) {
        if (cbArgs[0]) {
          context.error = cbArgs[0];
          self.error.publish(context);
        } else {
          context.result = cbArgs[1];
        }
        return self.asyncStart.runStores(context, () => {
          try {
            return reflectApply(origCb, this, cbArgs);
          } finally {
            self.asyncEnd.publish(context);
          }
        });
      };
      return this.start.runStores(context, () => {
        try {
          return reflectApply(fn, thisArg, args);
        } catch (err) {
          context.error = err;
          this.error.publish(context);
          throw err;
        } finally {
          this.end.publish(context);
        }
      });
    }
  }

  function tracingChannel(nameOrChannels) {
    return new TracingChannel(nameOrChannels);
  }

  const diagnosticsChannelModule = {
    Channel,
    TracingChannel,
    channel,
    hasSubscribers,
    subscribe,
    unsubscribe,
    tracingChannel,
  };
  diagnosticsChannelModule.default = diagnosticsChannelModule;

  // ---- node:timers & node:timers/promises ----
  const timersModule = {
    setTimeout: globalTimers.setTimeout || intrinsicSetTimeout,
    clearTimeout: globalTimers.clearTimeout || intrinsicClearTimeout,
    setInterval: globalTimers.setInterval || intrinsicSetInterval,
    clearInterval: globalTimers.clearInterval || intrinsicClearInterval,
    setImmediate: globalTimers.setImmediate,
    clearImmediate: globalTimers.clearImmediate,
  };
  timersModule.default = timersModule;

  function makeAbortError(signal) {
    const err = createNodeError('ABORT_ERR', 'The operation was aborted');
    if (signal && signal.reason !== undefined) {
      err.cause = signal.reason;
    }
    return err;
  }

  function validatePromiseTimerSignal(signal) {
    if (signal === undefined) return;
    if (signal === null || typeof signal !== 'object' || !('aborted' in signal)) {
      throw invalidArgType('options.signal', 'an instance of AbortSignal', signal);
    }
  }

  function setTimeoutPromise(delay = 1, value, options) {
    const signal = P.getOpt(options, 'signal');
    const refOpt = P.getOpt(options, 'ref');
    const normalized =
      typeof globalTimers.normalizeTimerDelay === 'function'
        ? globalTimers.normalizeTimerDelay(delay)
        : delay;
    return new PromiseCtor((resolve, reject) => {
      try {
        validatePromiseTimerSignal(signal);
      } catch (err) {
        return reject(err);
      }
      if (signal && signal.aborted) return reject(makeAbortError(signal));
      const onAbort = () => {
        intrinsicClearTimeout(id);
        reject(makeAbortError(signal));
      };
      const sched =
        refOpt === false && typeof native.setTimeoutUnref === 'function'
          ? native.setTimeoutUnref
          : intrinsicSetTimeout;
      const id = sched(() => {
        if (signal) signal.removeEventListener('abort', onAbort);
        resolve(value);
      }, normalized);
      if (signal) signal.addEventListener('abort', onAbort, { once: true });
    });
  }

  function setImmediatePromise(value, options) {
    const signal = P.getOpt(options, 'signal');
    const refOpt = P.getOpt(options, 'ref');
    return new PromiseCtor((resolve, reject) => {
      try {
        validatePromiseTimerSignal(signal);
      } catch (err) {
        return reject(err);
      }
      if (signal && signal.aborted) return reject(makeAbortError(signal));
      const onAbort = () => {
        globalTimers.clearImmediate(imm);
        reject(makeAbortError(signal));
      };
      const imm = globalTimers.setImmediate(() => {
        if (signal) signal.removeEventListener('abort', onAbort);
        resolve(value);
      });
      if (refOpt === false) imm.unref();
      if (signal) signal.addEventListener('abort', onAbort, { once: true });
    });
  }

  async function* setIntervalPromise(delay = 1, value, options) {
    const signal = P.getOpt(options, 'signal');
    validatePromiseTimerSignal(signal);
    while (true) {
      if (signal && signal.aborted) throw makeAbortError(signal);
      await setTimeoutPromise(delay, value, options);
      yield value;
    }
  }

  const kInternalScheduler = P.Symbol('workerlet.scheduler');
  class Scheduler {
    constructor(token) {
      if (token !== kInternalScheduler) {
        throw createNodeError('ERR_ILLEGAL_CONSTRUCTOR', 'Illegal constructor', TypeErrorCtor);
      }
    }
    wait(delay = 0, options) {
      if (typeof delay !== 'number') {
        return P.promiseReject(invalidArgType('delay', 'number', delay));
      }
      if (options !== undefined && (typeof options !== 'object' || options === null)) {
        return P.promiseReject(invalidArgType('options', 'Object', options));
      }
      return setTimeoutPromise(delay, undefined, options);
    }
    yield() {
      return setImmediatePromise(undefined);
    }
  }
  const timersScheduler = new Scheduler(kInternalScheduler);

  const timersPromisesModule = {
    setTimeout: setTimeoutPromise,
    setImmediate: setImmediatePromise,
    setInterval: setIntervalPromise,
    scheduler: timersScheduler,
  };
  timersPromisesModule.default = timersPromisesModule;

  return {
    __proto__: null,
    'node:async_hooks': asyncHooksModule,
    'node:diagnostics_channel': diagnosticsChannelModule,
    'node:timers': timersModule,
    'node:timers/promises': timersPromisesModule,
  };
}
