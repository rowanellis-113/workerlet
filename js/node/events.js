// workerlet node:events implementation (PROTO-ISO-01).

export function initNodeEventsModule(P, native, globalsState) {
  const processObj = globalsState.processModule.default;
  const reportUncaughtCompatError = globalsState.reportUncaughtCompatError;
  let cachedUtil = null;
  let cachedAsyncResourceCtor = null;
  const {
    Symbol: SymbolCtor,
    Promise: PromiseCtor,
    WeakMap: WeakMapCtor,
    TypeError: TypeErrorCtor,
    RangeError: RangeErrorCtor,
    Error: ErrorCtor,
    AbortSignal: AbortSignalCtor,
    objectCreate,
    objectDefineProperty,
    objectKeys,
    objectGetOwnPropertySymbols,
    arrayPush,
    arrayUnshift,
    arraySlice,
    arraySplice,
    arrayConcat,
    reflectApply,
    weakMapGet,
    weakMapSet,
    weakMapHas,
    createNodeError,
    invalidArgType,
  } = P;

  const errorMonitor = SymbolCtor.for('events.errorMonitor');
  const captureRejectionSymbol = SymbolCtor.for('nodejs.rejection');
  const eventTargetMaxListeners = new WeakMapCtor();
  const SLOT_DEFAULT_MAX_LISTENERS = 3;
  const SLOT_CAPTURE_REJECTIONS = 4;

  function checkListener(listener) {
    if (typeof listener !== 'function') {
      throw invalidArgType('listener', 'function', listener);
    }
  }

  function validateMaxListeners(n, name) {
    if (typeof n !== 'number') {
      throw invalidArgType(name, 'number', n);
    }
    if (P.numberIsNaN(n) || n < 0) {
      throw createNodeError(
        'ERR_OUT_OF_RANGE',
        `The value of "${name}" is out of range. It must be a non-negative number. Received ${n}`,
        RangeErrorCtor,
      );
    }
  }

  function formatUnhandledErrorContext(er) {
    if (typeof er === 'string') return `'${er}'`;
    if (!cachedUtil) {
      cachedUtil = native.getBuiltinModule('node:util') || null;
    }
    if (cachedUtil && typeof cachedUtil.inspect === 'function') {
      try {
        return cachedUtil.inspect(er);
      } catch {
        // Fall back to Object.prototype.toString when custom inspect throws.
      }
    }
    return P.objectToString(er);
  }

  function EventEmitter(opts) {
    reflectApply(EventEmitter.init, this, [opts]);
  }

  EventEmitter.EventEmitter = EventEmitter;
  objectDefineProperty(EventEmitter, 'defaultMaxListeners', {
    enumerable: true,
    configurable: true,
    get() {
      return native.getCompatOverride(SLOT_DEFAULT_MAX_LISTENERS, 10);
    },
    set(v) {
      validateMaxListeners(v, 'defaultMaxListeners');
      native.setCompatOverride(SLOT_DEFAULT_MAX_LISTENERS, v);
    },
  });
  EventEmitter.errorMonitor = errorMonitor;
  EventEmitter.captureRejectionSymbol = captureRejectionSymbol;
  objectDefineProperty(EventEmitter, 'captureRejections', {
    enumerable: true,
    configurable: true,
    get() {
      return native.getCompatOverride(SLOT_CAPTURE_REJECTIONS, 0) !== 0;
    },
    set(v) {
      if (typeof v !== 'boolean') {
        throw createNodeError(
          'ERR_INVALID_ARG_TYPE',
          `The "EventEmitter.captureRejections" property must be of type boolean.${P.formatReceived(v)}`,
          TypeErrorCtor,
        );
      }
      native.setCompatOverride(SLOT_CAPTURE_REJECTIONS, v ? 1 : 0);
    },
  });

  EventEmitter.init = function init(opts) {
    if (this._events === undefined || this._events === P.objectGetPrototypeOf(this)._events) {
      this._events = objectCreate(null);
      this._eventsCount = 0;
    }
    this._maxListeners = this._maxListeners || undefined;
    const captureOpt = P.getOpt(opts, 'captureRejections');
    if (captureOpt !== undefined) {
      if (typeof captureOpt !== 'boolean') {
        throw createNodeError(
          'ERR_INVALID_ARG_TYPE',
          `The "options.captureRejections" property must be of type boolean.${P.formatReceived(captureOpt)}`,
          TypeErrorCtor,
        );
      }
      this._captureRejections = captureOpt;
    }
  };

  EventEmitter.prototype._events = undefined;
  EventEmitter.prototype._eventsCount = 0;
  EventEmitter.prototype._maxListeners = undefined;

  EventEmitter.prototype.setMaxListeners = function setMaxListeners(n) {
    validateMaxListeners(n, 'n');
    this._maxListeners = n;
    return this;
  };

  EventEmitter.prototype.getMaxListeners = function getMaxListeners() {
    if (this._maxListeners === undefined) return EventEmitter.defaultMaxListeners;
    return this._maxListeners;
  };

  function dispatchCapturedRejection(that, err, type, args) {
    P.queueMicrotask(() => {
      that._inCaptureRejection = true;
      try {
        if (typeof that[captureRejectionSymbol] === 'function') {
          reflectApply(that[captureRejectionSymbol], that, arrayConcat([err, type], args));
        } else {
          that.emit('error', err);
        }
      } catch (e) {
        if (typeof reportUncaughtCompatError === 'function') {
          reportUncaughtCompatError(e);
          return;
        }
        if (processObj && processObj.emit('uncaughtException', e)) return;
        if (P.reportError) P.reportError(e);
        else throw e;
      } finally {
        that._inCaptureRejection = false;
      }
    });
  }

  function addCatch(that, promise, type, args) {
    // PR31-P1-2: honor explicit per-instance { captureRejections: false } opt-out
    // and never re-enter on 'error' emissions (prevents infinite microtask loops).
    if (type === 'error' || that._inCaptureRejection) return;
    const capture =
      typeof that._captureRejections === 'boolean'
        ? that._captureRejections
        : native.getCompatOverride(SLOT_CAPTURE_REJECTIONS, 0) !== 0;
    if (!capture) return;
    if (promise !== null && (typeof promise === 'object' || typeof promise === 'function')) {
      let then;
      try {
        then = promise.then;
      } catch (err) {
        dispatchCapturedRejection(that, err, type, args);
        return;
      }
      if (typeof then === 'function') {
        try {
          reflectApply(then, promise, [
            undefined,
            (err) => dispatchCapturedRejection(that, err, type, args),
          ]);
        } catch (err) {
          dispatchCapturedRejection(that, err, type, args);
        }
      }
    }
  }

  EventEmitter.prototype.emit = function emit(type, ...args) {
    let doError = type === 'error';
    const events = this._events;
    if (events !== undefined) {
      if (doError && events[errorMonitor] !== undefined) {
        reflectApply(this.emit, this, arrayConcat([errorMonitor], args));
      }
      doError = doError && events.error === undefined;
    } else if (!doError) {
      return false;
    }
    if (doError) {
      const er = args.length > 0 ? args[0] : undefined;
      if (er instanceof ErrorCtor) {
        if (typeof er.stack === 'string' && P.stringStartsWith(er.stack, '    at')) {
          const header = er.message ? `${er.name || 'Error'}: ${er.message}` : er.name || 'Error';
          const body = P.stringReplace(er.stack, /\n+$/, '');
          er.stack = `${header}\n${body}`;
        }
        throw er;
      }
      const err = createNodeError(
        'ERR_UNHANDLED_ERROR',
        `Unhandled error.${er !== undefined ? ` (${formatUnhandledErrorContext(er)})` : ''}`,
        ErrorCtor,
      );
      err.context = er;
      throw err;
    }
    const handler = events[type];
    if (handler === undefined) return false;
    if (typeof handler === 'function') {
      const res = reflectApply(handler, this, args);
      if (res !== undefined && res !== null) addCatch(this, res, type, args);
    } else {
      const listeners = arraySlice(handler);
      for (let i = 0; i < listeners.length; ++i) {
        const res = reflectApply(listeners[i], this, args);
        if (res !== undefined && res !== null) addCatch(this, res, type, args);
      }
    }
    return true;
  };

  function addListenerImpl(target, type, listener, prepend) {
    checkListener(listener);
    let events = target._events;
    if (events === undefined) {
      events = target._events = objectCreate(null);
      target._eventsCount = 0;
    } else {
      if (events.newListener !== undefined) {
        target.emit('newListener', type, listener.listener ? listener.listener : listener);
        events = target._events;
      }
    }
    const existing = events[type];
    if (existing === undefined) {
      events[type] = listener;
      ++target._eventsCount;
    } else {
      if (typeof existing === 'function') {
        events[type] = prepend ? [listener, existing] : [existing, listener];
      } else if (prepend) {
        arrayUnshift(existing, listener);
      } else {
        arrayPush(existing, listener);
      }
      const cur = events[type];
      const m =
        typeof target.getMaxListeners === 'function'
          ? target.getMaxListeners()
          : EventEmitter.defaultMaxListeners;
      if (m > 0 && cur.length > m && !cur.warned) {
        cur.warned = true;
        if (processObj && typeof processObj.emitWarning === 'function') {
          processObj.emitWarning(
            `Possible EventEmitter memory leak detected. ${cur.length} ${P.String(type)} listeners added. MaxListeners is ${m}.`,
            'MaxListenersExceededWarning',
          );
        }
      }
    }
    return target;
  }

  EventEmitter.prototype.addListener = function addListener(type, listener) {
    return addListenerImpl(this, type, listener, false);
  };
  EventEmitter.prototype.on = EventEmitter.prototype.addListener;

  EventEmitter.prototype.prependListener = function prependListener(type, listener) {
    return addListenerImpl(this, type, listener, true);
  };

  function onceWrap(target, type, listener) {
    let fired = false;
    function wrapper(...args) {
      if (!fired) {
        target.removeListener(type, wrapper);
        fired = true;
        return reflectApply(listener, target, args);
      }
    }
    wrapper.listener = listener;
    return wrapper;
  }

  EventEmitter.prototype.once = function once(type, listener) {
    checkListener(listener);
    this.on(type, onceWrap(this, type, listener));
    return this;
  };

  EventEmitter.prototype.prependOnceListener = function prependOnceListener(type, listener) {
    checkListener(listener);
    this.prependListener(type, onceWrap(this, type, listener));
    return this;
  };

  EventEmitter.prototype.removeListener = function removeListener(type, listener) {
    checkListener(listener);
    const events = this._events;
    if (events === undefined) return this;
    const list = events[type];
    if (list === undefined) return this;
    if (list === listener || list.listener === listener) {
      if (--this._eventsCount === 0) {
        this._events = objectCreate(null);
      } else {
        delete events[type];
        if (events.removeListener) {
          this.emit('removeListener', type, list.listener || listener);
        }
      }
    } else if (typeof list !== 'function') {
      let position = -1;
      for (let i = list.length - 1; i >= 0; i--) {
        if (list[i] === listener || list[i].listener === listener) {
          position = i;
          break;
        }
      }
      if (position < 0) return this;
      const originalListener = list[position].listener || listener;
      if (list.length === 1) {
        delete events[type];
        --this._eventsCount;
      } else {
        arraySplice(list, position, 1);
        if (list.length === 1) events[type] = list[0];
      }
      if (events.removeListener !== undefined) {
        this.emit('removeListener', type, originalListener);
      }
    }
    return this;
  };
  EventEmitter.prototype.off = EventEmitter.prototype.removeListener;

  EventEmitter.prototype.removeAllListeners = function removeAllListeners(type) {
    const events = this._events;
    if (events === undefined) return this;
    // Fast path when no removeListener listeners are registered.
    if (events.removeListener === undefined) {
      if (arguments.length === 0) {
        this._events = objectCreate(null);
        this._eventsCount = 0;
      } else if (events[type] !== undefined) {
        if (--this._eventsCount === 0) this._events = objectCreate(null);
        else delete events[type];
      }
      return this;
    }
    // Slow path: emit 'removeListener' in LIFO order.
    if (arguments.length === 0) {
      const keys = arrayConcat(objectKeys(events), objectGetOwnPropertySymbols(events));
      for (let i = 0; i < keys.length; i++) {
        if (keys[i] === 'removeListener') continue;
        this.removeAllListeners(keys[i]);
      }
      this.removeAllListeners('removeListener');
      this._events = objectCreate(null);
      this._eventsCount = 0;
      return this;
    }
    const listeners = events[type];
    if (typeof listeners === 'function') {
      this.removeListener(type, listeners);
    } else if (listeners !== undefined) {
      for (let i = listeners.length - 1; i >= 0; i--) {
        this.removeListener(type, listeners[i]);
      }
    }
    return this;
  };

  EventEmitter.prototype.listeners = function listeners(type) {
    const events = this._events;
    if (events === undefined) return [];
    const evlistener = events[type];
    if (evlistener === undefined) return [];
    if (typeof evlistener === 'function') return [evlistener.listener || evlistener];
    const out = [];
    for (let i = 0; i < evlistener.length; i++) {
      arrayPush(out, evlistener[i].listener || evlistener[i]);
    }
    return out;
  };

  EventEmitter.prototype.rawListeners = function rawListeners(type) {
    const events = this._events;
    if (events === undefined) return [];
    const evlistener = events[type];
    if (evlistener === undefined) return [];
    if (typeof evlistener === 'function') return [evlistener];
    return arraySlice(evlistener);
  };

  EventEmitter.prototype.listenerCount = function listenerCount(type, listener) {
    const events = this._events;
    if (events !== undefined) {
      const evlistener = events[type];
      if (typeof evlistener === 'function') {
        if (listener !== undefined) {
          return evlistener === listener || evlistener.listener === listener ? 1 : 0;
        }
        return 1;
      }
      if (evlistener !== undefined) {
        if (listener !== undefined) {
          let count = 0;
          for (let i = 0; i < evlistener.length; i++) {
            if (evlistener[i] === listener || evlistener[i].listener === listener) count++;
          }
          return count;
        }
        return evlistener.length;
      }
    }
    return 0;
  };

  EventEmitter.prototype.eventNames = function eventNames() {
    if (this._eventsCount <= 0 || this._events === undefined) return [];
    return arrayConcat(objectKeys(this._events), objectGetOwnPropertySymbols(this._events));
  };

  EventEmitter.listenerCount = function listenerCount(emitter, type) {
    return typeof emitter.listenerCount === 'function'
      ? emitter.listenerCount(type)
      : reflectApply(EventEmitter.prototype.listenerCount, emitter, [type]);
  };

  EventEmitter.getEventListeners = function getEventListeners(emitter, name) {
    if (typeof emitter.listeners === 'function') return emitter.listeners(name);
    return [];
  };

  EventEmitter.getMaxListeners = function getMaxListeners(emitterOrTarget) {
    if (emitterOrTarget && typeof emitterOrTarget.getMaxListeners === 'function') {
      return emitterOrTarget.getMaxListeners();
    }
    if (P.EventTarget && emitterOrTarget instanceof P.EventTarget) {
      if (weakMapHas(eventTargetMaxListeners, emitterOrTarget)) {
        return weakMapGet(eventTargetMaxListeners, emitterOrTarget);
      }
      if (AbortSignalCtor && emitterOrTarget instanceof AbortSignalCtor) {
        return 0;
      }
      return EventEmitter.defaultMaxListeners;
    }
    throw invalidArgType('emitterOrTarget', 'EventEmitter or EventTarget', emitterOrTarget);
  };

  EventEmitter.setMaxListeners = function setMaxListeners(
    n = EventEmitter.defaultMaxListeners,
    ...targets
  ) {
    validateMaxListeners(n, 'n');
    if (targets.length === 0) {
      EventEmitter.defaultMaxListeners = n;
      return;
    }
    for (let i = 0; i < targets.length; i++) {
      const target = targets[i];
      if (target && typeof target.setMaxListeners === 'function') {
        target.setMaxListeners(n);
      } else if (P.EventTarget && target instanceof P.EventTarget) {
        weakMapSet(eventTargetMaxListeners, target, n);
      } else {
        throw invalidArgType('eventTarget', 'EventEmitter or EventTarget', target);
      }
    }
  };

  EventEmitter.once = function once(emitter, name, options) {
    const signal = P.getOpt(options, 'signal');
    return new PromiseCtor((resolve, reject) => {
      if (signal && signal.aborted) {
        reject(
          signal.reason !== undefined
            ? signal.reason
            : createNodeError('ABORT_ERR', 'The operation was aborted'),
        );
        return;
      }
      const onEvent = (...args) => {
        cleanup();
        resolve(args);
      };
      const onError = (err) => {
        cleanup();
        reject(err);
      };
      const onAbort = () => {
        cleanup();
        reject(
          signal.reason !== undefined
            ? signal.reason
            : createNodeError('ABORT_ERR', 'The operation was aborted'),
        );
      };
      function cleanup() {
        if (typeof emitter.removeListener === 'function') {
          emitter.removeListener(name, onEvent);
          if (name !== 'error') emitter.removeListener('error', onError);
        } else if (typeof emitter.removeEventListener === 'function') {
          emitter.removeEventListener(name, onEvent);
        }
        if (signal) signal.removeEventListener('abort', onAbort);
      }
      if (typeof emitter.once === 'function') {
        emitter.once(name, onEvent);
        if (name !== 'error') emitter.once('error', onError);
      } else if (typeof emitter.addEventListener === 'function') {
        emitter.addEventListener(name, onEvent, { __proto__: null, once: true });
      }
      if (signal) signal.addEventListener('abort', onAbort, { __proto__: null, once: true });
    });
  };

  EventEmitter.on = function on(emitter, event, options) {
    const signal = P.getOpt(options, 'signal');
    const queue = [];
    const waiters = [];
    let done = false;
    let error = null;
    let hasError = false;
    const isEventTarget =
      typeof emitter.on !== 'function' && typeof emitter.addEventListener === 'function';

    const handler = (...args) => {
      if (done) return;
      if (waiters.length > 0) {
        const w = P.arrayShift(waiters);
        w.resolve({ value: args, done: false });
      } else {
        arrayPush(queue, args);
      }
    };
    const errorHandler = (err) => {
      if (done) return;
      hasError = true;
      error = err;
      done = true;
      cleanup();
      while (waiters.length > 0) {
        const w = P.arrayShift(waiters);
        hasError = false;
        w.reject(err);
      }
    };
    const abortHandler = () => {
      errorHandler(
        signal.reason !== undefined
          ? signal.reason
          : createNodeError('ABORT_ERR', 'The operation was aborted'),
      );
    };
    function cleanup() {
      if (typeof emitter.removeListener === 'function') {
        emitter.removeListener(event, handler);
        if (event !== 'error') emitter.removeListener('error', errorHandler);
      } else if (isEventTarget && typeof emitter.removeEventListener === 'function') {
        emitter.removeEventListener(event, handler);
      }
      if (signal) signal.removeEventListener('abort', abortHandler);
    }

    if (signal && signal.aborted) {
      errorHandler(
        signal.reason !== undefined
          ? signal.reason
          : createNodeError('ABORT_ERR', 'The operation was aborted'),
      );
    } else {
      if (typeof emitter.on === 'function') {
        emitter.on(event, handler);
        if (event !== 'error') emitter.on('error', errorHandler);
      } else if (isEventTarget) {
        emitter.addEventListener(event, handler);
      }
      if (signal) signal.addEventListener('abort', abortHandler, { __proto__: null, once: true });
    }

    return {
      next() {
        if (queue.length > 0) {
          return P.promiseResolve({ value: P.arrayShift(queue), done: false });
        }
        if (hasError) {
          hasError = false;
          const e = error;
          error = null;
          return P.promiseReject(e);
        }
        if (done) return P.promiseResolve({ value: undefined, done: true });
        return new PromiseCtor((resolve, reject) => arrayPush(waiters, { resolve, reject }));
      },
      return() {
        done = true;
        hasError = false;
        error = null;
        queue.length = 0;
        cleanup();
        while (waiters.length > 0) {
          P.arrayShift(waiters).resolve({ value: undefined, done: true });
        }
        return P.promiseResolve({ value: undefined, done: true });
      },
      throw(err) {
        done = true;
        hasError = false;
        error = null;
        queue.length = 0;
        cleanup();
        while (waiters.length > 0) {
          P.arrayShift(waiters).resolve({ value: undefined, done: true });
        }
        return P.promiseReject(err);
      },
      [P.symAsyncIterator]() {
        return this;
      },
    };
  };

  const eeAsyncResourceMap = new WeakMapCtor();
  function requireAsyncResource(inst, getterName) {
    const res = weakMapGet(eeAsyncResourceMap, inst);
    if (!res) {
      const err = new TypeErrorCtor(
        'Cannot read private member #asyncResource from an object whose class did not declare it',
      );
      if (getterName && typeof err.stack === 'string') {
        err.stack = `TypeError: ${err.message}\n    at get ${getterName} (node:events)\n${err.stack}`;
      }
      throw err;
    }
    return res;
  }

  class EventEmitterAsyncResource extends EventEmitter {
    constructor(options) {
      let name;
      let opts = options;
      if (typeof options === 'string') {
        name = options;
        opts = undefined;
      } else if (options && typeof options === 'object') {
        name = P.getOpt(options, 'name');
      }
      super(opts);
      const typeName = name || (new.target && new.target.name) || 'EventEmitterAsyncResource';
      if (!cachedAsyncResourceCtor) {
        cachedAsyncResourceCtor = native.getBuiltinModule('node:async_hooks').AsyncResource;
      }
      const res = new cachedAsyncResourceCtor(typeName, opts);
      res.eventEmitter = this;
      weakMapSet(eeAsyncResourceMap, this, res);
    }

    emit(...args) {
      const res = requireAsyncResource(this, null);
      return res.runInAsyncScope(() => reflectApply(EventEmitter.prototype.emit, this, args));
    }

    emitDestroy() {
      const res = requireAsyncResource(this, null);
      res.emitDestroy();
      return this;
    }

    get asyncId() {
      return requireAsyncResource(this, 'asyncId').asyncId();
    }

    get triggerAsyncId() {
      return requireAsyncResource(this, 'triggerAsyncId').triggerAsyncId();
    }

    get asyncResource() {
      return requireAsyncResource(this, 'asyncResource');
    }
  }
  EventEmitter.EventEmitterAsyncResource = EventEmitterAsyncResource;

  if (globalsState.ProcessCtor && EventEmitter) {
    P.objectSetPrototypeOf(globalsState.ProcessCtor.prototype, EventEmitter.prototype);
  }

  return {
    __proto__: null,
    'node:events': {
      default: EventEmitter,
      EventEmitter,
      EventEmitterAsyncResource,
      once: EventEmitter.once,
      on: EventEmitter.on,
      errorMonitor,
      captureRejectionSymbol,
      listenerCount: EventEmitter.listenerCount,
      getEventListeners: EventEmitter.getEventListeners,
      getMaxListeners: EventEmitter.getMaxListeners,
      setMaxListeners: EventEmitter.setMaxListeners,
      get defaultMaxListeners() {
        return EventEmitter.defaultMaxListeners;
      },
      set defaultMaxListeners(v) {
        EventEmitter.defaultMaxListeners = v;
      },
    },
  };
}
