// workerlet node:async_hooks, node:diagnostics_channel, node:timers (+ /promises),
// and node:perf_hooks implementations (ALS-ISO-01 & PROTO-ISO-01).

export function createObservableModules(P, native, globalTimers) {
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
    // PR31-P0-3: use native.enqueueNextTick directly (PROTO-ISO-01), only deliver
    // to same-request 'uncaughtException' listeners, and route unhandled errors to
    // reportError() so settled/top-level scopes never kill the Worker via TJS_Stop.
    native.enqueueNextTick(() => {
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
  const NO_ARG = P.Symbol('workerlet.noArg');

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
    if (!st || st.resourceStack.length === 0) return {};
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
        emitHookInit(st, id, 'PROMISE', triggerId, promise);
      } else if (type === 1) {
        // JS_PROMISE_HOOK_BEFORE
        let id = P.weakMapGet(st.promiseIds, promise);
        let triggerId = P.weakMapGet(st.promiseTriggers, promise);
        if (id === undefined) {
          id = st.nextAsyncId++;
          triggerId = currentExecutionAsyncId();
          P.weakMapSet(st.promiseIds, promise, id);
          P.weakMapSet(st.promiseTriggers, promise, triggerId);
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
      } else if (type === 4 || type === 6) {
        // PROMISE_JOB_BEFORE (4 = emit callbacks, 6 = idStack only)
        let id;
        let triggerId = 0;
        if (promise !== undefined && promise !== null) {
          id = P.weakMapGet(st.promiseIds, promise);
          triggerId = P.weakMapGet(st.promiseTriggers, promise) || 0;
          if (id === undefined) {
            id = st.nextAsyncId++;
            triggerId = currentExecutionAsyncId();
            P.weakMapSet(st.promiseIds, promise, id);
            P.weakMapSet(st.promiseTriggers, promise, triggerId);
          }
        } else {
          id = st.nextAsyncId++;
          triggerId = currentExecutionAsyncId();
        }
        arrayPush(st.idStack, id);
        arrayPush(st.triggerStack, triggerId);
        arrayPush(st.resourceStack, promise !== undefined ? promise : {});
        if (type === 4) emitHookBefore(st, id);
      } else if (type === 5 || type === 7) {
        // PROMISE_JOB_AFTER (5 = emit callbacks, 7 = idStack only)
        let id;
        if (promise !== undefined && promise !== null) {
          id = P.weakMapGet(st.promiseIds, promise);
        }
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
        if (!st || st.hooks.length === 0) return 0;
        const id = st.nextAsyncId++;
        const triggerId = currentExecutionAsyncId();
        emitHookInit(st, id, type, triggerId, resource);
        return id;
      },
      before(id, resource) {
        const st = getHookState(false);
        if (!st) return;
        arrayPush(st.idStack, id);
        arrayPush(st.triggerStack, currentExecutionAsyncId());
        arrayPush(st.resourceStack, resource || {});
        if (st.hooks.length > 0) emitHookBefore(st, id);
      },
      after(id) {
        const st = getHookState(false);
        if (!st) return;
        if (st.idStack.length > 1) {
          P.arrayPop(st.idStack);
          P.arrayPop(st.triggerStack);
          P.arrayPop(st.resourceStack);
        }
        if (st.hooks.length > 0) emitHookAfter(st, id);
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
        if (native.alsIsTopLevel()) {
          throw new TypeErrorCtor(
            'async_hooks.createHook().enable() is not allowed during top-level module evaluation',
          );
        }
        if (rec.enabled) return hook;
        native.acquirePromiseHook();
        const st = getHookState(true);
        rec.enabled = true;
        arrayPush(st.hooks, rec);
        return hook;
      },
      disable() {
        if (!rec.enabled) return hook;
        rec.enabled = false;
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

  function enterAlsRun(id, store) {
    const prev = native.alsGetSnapshot();
    const next = prev !== undefined && prev !== null ? new MapCtor(prev) : new MapCtor();
    mapSet(next, id, store);
    native.alsSwapSnapshot(next);
    return prev;
  }

  function enterAlsExit(id) {
    const prev = native.alsGetSnapshot();
    let next = undefined;
    if (prev !== undefined && prev !== null) {
      const m = new MapCtor(prev);
      mapDelete(m, id);
      if (P.mapSizeGet(m) > 0) next = m;
    }
    native.alsSwapSnapshot(next);
    return prev;
  }

  function enterAsyncScope(res) {
    const st = getHookState(true);
    const prevSnap = native.alsSwapSnapshot(res._snapshot);
    if (st) {
      arrayPush(st.idStack, res._asyncId);
      arrayPush(st.triggerStack, res._triggerAsyncId);
      arrayPush(st.resourceStack, res);
      if (st.hooks.length > 0) emitHookBefore(st, res._asyncId);
    }
    return prevSnap;
  }

  function leaveAsyncScope(res, prevSnap) {
    const st = getHookState(false);
    if (st) {
      if (st.hooks.length > 0) emitHookAfter(st, res._asyncId);
      if (st.idStack.length > 1) {
        P.arrayPop(st.idStack);
        P.arrayPop(st.triggerStack);
        P.arrayPop(st.resourceStack);
      }
    }
    native.alsSwapSnapshot(prevSnap);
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

    run(store, callback, a1 = NO_ARG, a2 = NO_ARG) {
      if (typeof callback !== 'function') {
        throw invalidArgType('callback', 'function', callback);
      }
      const prev = enterAlsRun(this._id, store);
      const next = native.alsGetSnapshot();
      try {
        if (a1 === NO_ARG) return callback();
        if (a2 === NO_ARG) return callback(a1);
        return callback(a1, a2);
      } finally {
        restoreAlsAfterRun(this._id, prev, next);
      }
    }

    exit(callback, a1 = NO_ARG, a2 = NO_ARG) {
      if (typeof callback !== 'function') {
        throw invalidArgType('callback', 'function', callback);
      }
      const prev = enterAlsExit(this._id);
      const next = native.alsGetSnapshot();
      try {
        if (a1 === NO_ARG) return callback();
        if (a2 === NO_ARG) return callback(a1);
        return callback(a1, a2);
      } finally {
        restoreAlsAfterRun(this._id, prev, next);
      }
    }
  }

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

    runInAsyncScope(fn, thisArg = undefined, a1 = NO_ARG, a2 = NO_ARG) {
      if (typeof fn !== 'function') {
        throw createNodeError(
          'ERR_INVALID_ARG_TYPE',
          'The "fn" argument must be of type function.',
          TypeErrorCtor,
        );
      }
      const prevSnap = enterAsyncScope(this);
      try {
        if (thisArg === undefined) {
          if (a1 === NO_ARG) return fn();
          if (a2 === NO_ARG) return fn(a1);
          return fn(a1, a2);
        }
        return reflectApply(fn, thisArg, a1 === NO_ARG ? [] : a2 === NO_ARG ? [a1] : [a1, a2]);
      } finally {
        leaveAsyncScope(this, prevSnap);
      }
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

  const asyncHooksModule = {
    AsyncLocalStorage,
    AsyncResource,
    executionAsyncId: currentExecutionAsyncId,
    triggerAsyncId: currentTriggerAsyncId,
    executionAsyncResource: currentExecutionAsyncResource,
    createHook,
  };
  asyncHooksModule.default = asyncHooksModule;

  // ---- node:diagnostics_channel ----
  const kMaxDiagnosticsChannels = 4096;
  const channelsRegistry = new MapCtor();

  function evictInactiveChannelsIfFull() {
    if (P.mapSizeGet(channelsRegistry) < kMaxDiagnosticsChannels) return;
    P.mapForEach(channelsRegistry, (ch, key) => {
      if (!ch.hasSubscribers) mapDelete(channelsRegistry, key);
    });
  }

  class Channel {
    constructor(name) {
      this.name = name;
      this._subscribers = [];
      this._stores = [];
    }

    get hasSubscribers() {
      return this._subscribers.length > 0 || this._stores.length > 0;
    }

    subscribe(subscription) {
      if (typeof subscription !== 'function') {
        throw createNodeError(
          'ERR_INVALID_ARG_TYPE',
          'The "subscription" argument must be of type function.',
          TypeErrorCtor,
        );
      }
      if (!mapHas(channelsRegistry, this.name)) {
        evictInactiveChannelsIfFull();
        if (P.mapSizeGet(channelsRegistry) >= kMaxDiagnosticsChannels) {
          throw createNodeError(
            'ERR_OUT_OF_RANGE',
            'diagnostics_channel registry capacity exceeded',
            P.RangeError,
          );
        }
        mapSet(channelsRegistry, this.name, this);
      }
      arrayPush(this._subscribers, subscription);
    }

    unsubscribe(subscription) {
      const idx = arrayIndexOf(this._subscribers, subscription);
      if (idx === -1) return false;
      arraySplice(this._subscribers, idx, 1);
      if (!this.hasSubscribers && mapGet(channelsRegistry, this.name) === this) {
        mapDelete(channelsRegistry, this.name);
      }
      return true;
    }

    publish(message) {
      const subs = arraySlice(this._subscribers);
      for (let i = 0; i < subs.length; i++) {
        try {
          subs[i](message, this.name);
        } catch (err) {
          deferChannelError(err);
        }
      }
    }

    bindStore(store, transform) {
      if (!mapHas(channelsRegistry, this.name)) {
        evictInactiveChannelsIfFull();
        if (P.mapSizeGet(channelsRegistry) >= kMaxDiagnosticsChannels) {
          throw createNodeError(
            'ERR_OUT_OF_RANGE',
            'diagnostics_channel registry capacity exceeded',
            P.RangeError,
          );
        }
        mapSet(channelsRegistry, this.name, this);
      }
      arrayPush(this._stores, { store, transform });
    }

    unbindStore(store) {
      for (let i = 0; i < this._stores.length; i++) {
        if (this._stores[i].store === store) {
          arraySplice(this._stores, i, 1);
          if (!this.hasSubscribers && mapGet(channelsRegistry, this.name) === this) {
            mapDelete(channelsRegistry, this.name);
          }
          return true;
        }
      }
      return false;
    }

    runStores(context, fn, thisArg, ...args) {
      const stores = arraySlice(this._stores);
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
    let ch = mapGet(channelsRegistry, name);
    if (!ch) {
      evictInactiveChannelsIfFull();
      if (P.mapSizeGet(channelsRegistry) >= kMaxDiagnosticsChannels) {
        throw createNodeError(
          'ERR_OUT_OF_RANGE',
          'diagnostics_channel registry capacity exceeded',
          P.RangeError,
        );
      }
      ch = new Channel(name);
      mapSet(channelsRegistry, name, ch);
    }
    return ch;
  }

  function hasSubscribers(name) {
    const ch = mapGet(channelsRegistry, name);
    return ch ? ch.hasSubscribers : false;
  }

  function subscribe(name, onMessage) {
    channel(name).subscribe(onMessage);
  }

  function unsubscribe(name, onMessage) {
    const ch = mapGet(channelsRegistry, name);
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

  // ---- node:perf_hooks ----
  class PerformanceObserver {
    constructor(callback) {
      this._callback = callback;
    }
    observe() {}
    disconnect() {}
    takeRecords() {
      return [];
    }
  }

  const perfHooksModule = {
    performance,
    PerformanceObserver,
    constants: objectFreeze({}),
  };
  perfHooksModule.default = perfHooksModule;

  return {
    asyncHooksModule,
    diagnosticsChannelModule,
    timersModule,
    timersPromisesModule,
    perfHooksModule,
  };
}
