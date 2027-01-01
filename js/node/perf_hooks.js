// workerlet node:perf_hooks implementation (PROTO-ISO-01).

export function initNodePerfHooksModule(P, native, _globalsState) {
  let cachedUtil = null;
  const {
    Map: MapCtor,
    Set: SetCtor,
    WeakMap: WeakMapCtor,
    Proxy: ProxyCtor,
    BigInt: BigIntCtor,
    Error: ErrorCtor,
    TypeError: TypeErrorCtor,
    RangeError: RangeErrorCtor,
    Symbol: SymbolCtor,
    objectCreate,
    objectDefineProperty,
    objectFreeze,
    objectKeys,
    arrayPush,
    arraySlice,
    arraySplice,
    arraySort,
    arrayIndexOf,
    mapGet,
    mapSet,
    setAdd,
    setHas,
    setDelete,
    weakMapGet,
    weakMapSet,
    reflectApply,
    reflectConstruct,
    reflectGet,
    mathMax,
    mathMin,
    mathFloor,
    numberIsNaN,
    numberIsInteger,
    numberIsFinite,
    createNodeError,
    invalidArgType,
    performance,
    queueMicrotask,
    symToStringTag,
    symCustomInspect,
    symDispose,
    setTimeout: intrinsicSetTimeout,
    clearTimeout: intrinsicClearTimeout,
  } = P;

  const kInternalCtor = SymbolCtor('workerlet.perf.internal');
  const mathRound = P.Math.round;
  const kInt64MaxBigInt = 9223372036854775807n;
  const kInt64MaxNum = 9223372036854776000;
  const kMaxHistogramSamples = 65536;
  const kMaxTimelineEntries = 4096;
  const histogramStates = new WeakMapCtor();

  const origNow = P.fnBind.call(performance.now, performance);
  const bootstrapNow = origNow();
  const readFields =
    typeof P.readEntryFields === 'function'
      ? P.readEntryFields
      : (e) => ({
          name: e.name,
          entryType: e.entryType,
          startTime: e.startTime,
          duration: e.duration,
        });

  function getPerfState(create) {
    if (typeof P.getTimingScopeState === 'function') {
      const st = P.getTimingScopeState(Boolean(create));
      return st || null;
    }
    const bag = native.getRequestBag(Boolean(create));
    if (!bag) return null;
    if (!bag.perfState) {
      if (!create) return null;
      bag.perfState = {
        entries: [],
        head: 0,
        observers: null,
      };
    }
    return bag.perfState;
  }

  function pushTimelineEntry(st, entry) {
    if (!st) return;
    arrayPush(st.entries, entry);
    if (st.entries.length - st.head > kMaxTimelineEntries) {
      st.entries[st.head++] = undefined;
      if (st.head >= kMaxTimelineEntries) {
        st.entries = arraySlice(st.entries, st.head);
        st.head = 0;
      }
    }
  }

  function compactEntries(st) {
    if (!st) return [];
    if (st.head > 0) {
      st.entries = arraySlice(st.entries, st.head);
      st.head = 0;
    }
    return st.entries;
  }

  function coercePerfName(name) {
    if (typeof name === 'symbol') {
      throw new TypeErrorCtor('Cannot convert a Symbol value to a string');
    }
    return `${name}`;
  }

  // ---- PerformanceEntry hierarchy ----
  class PerformanceEntry {
    constructor(token, name, entryType, startTime, duration) {
      if (token !== kInternalCtor) {
        throw createNodeError('ERR_ILLEGAL_CONSTRUCTOR', 'Illegal constructor', TypeErrorCtor);
      }
      this.name = name;
      this.entryType = entryType;
      this.startTime = startTime;
      this.duration = duration;
    }
    toJSON() {
      return {
        name: this.name,
        entryType: this.entryType,
        startTime: this.startTime,
        duration: this.duration,
      };
    }
  }
  objectDefineProperty(PerformanceEntry.prototype, symToStringTag, {
    value: 'PerformanceEntry',
    writable: false,
    enumerable: false,
    configurable: true,
  });

  class PerformanceMark extends PerformanceEntry {
    constructor(nameOrToken, optionsOrName, startTimeArg, detailArg) {
      if (nameOrToken === kInternalCtor) {
        super(kInternalCtor, optionsOrName, 'mark', startTimeArg, 0);
        this.detail = detailArg;
        return;
      }
      if (arguments.length < 1) {
        throw createNodeError(
          'ERR_MISSING_ARGS',
          'The "name" argument must be specified',
          TypeErrorCtor,
        );
      }
      const markName = coercePerfName(nameOrToken);
      let startTime = origNow() - bootstrapNow;
      let detail = null;
      if (optionsOrName !== undefined) {
        if (optionsOrName === null || typeof optionsOrName !== 'object') {
          throw invalidArgType('options', 'Object', optionsOrName);
        }
        const stOpt = P.getOpt(optionsOrName, 'startTime');
        if (stOpt !== undefined) {
          const n = P.Number(stOpt);
          if (P.numberIsNaN(n) || n < 0) {
            throw createNodeError(
              'ERR_INVALID_ARG_VALUE',
              'options.startTime must be a non-negative number',
              TypeErrorCtor,
            );
          }
          startTime = n;
        }
        const detOpt = P.getOpt(optionsOrName, 'detail');
        if (detOpt !== undefined) {
          detail = cloneDetail(detOpt);
        }
      }
      super(kInternalCtor, markName, 'mark', startTime, 0);
      this.detail = detail;
    }
    toJSON() {
      return {
        name: this.name,
        entryType: this.entryType,
        startTime: this.startTime,
        duration: this.duration,
        detail: this.detail,
      };
    }
  }
  objectDefineProperty(PerformanceMark.prototype, symToStringTag, {
    value: 'PerformanceMark',
    writable: false,
    enumerable: false,
    configurable: true,
  });

  class PerformanceMeasure extends PerformanceEntry {
    constructor(token, name, startTime, duration, detail) {
      if (token !== kInternalCtor) {
        throw createNodeError('ERR_ILLEGAL_CONSTRUCTOR', 'Illegal constructor', TypeErrorCtor);
      }
      super(kInternalCtor, name, 'measure', startTime, duration);
      this.detail = detail;
    }
    toJSON() {
      return {
        name: this.name,
        entryType: this.entryType,
        startTime: this.startTime,
        duration: this.duration,
        detail: this.detail,
      };
    }
  }
  objectDefineProperty(PerformanceMeasure.prototype, symToStringTag, {
    value: 'PerformanceMeasure',
    writable: false,
    enumerable: false,
    configurable: true,
  });

  class PerformanceResourceTiming extends PerformanceEntry {
    constructor(token, fields) {
      if (token !== kInternalCtor) {
        throw createNodeError('ERR_ILLEGAL_CONSTRUCTOR', 'Illegal constructor', TypeErrorCtor);
      }
      super(kInternalCtor, fields.name, 'resource', fields.startTime, fields.duration);
      this.initiatorType = fields.initiatorType;
      this.nextHopProtocol = fields.nextHopProtocol;
      this.workerStart = fields.workerStart;
      this.redirectStart = fields.redirectStart;
      this.redirectEnd = fields.redirectEnd;
      this.fetchStart = fields.fetchStart;
      this.domainLookupStart = fields.domainLookupStart;
      this.domainLookupEnd = fields.domainLookupEnd;
      this.connectStart = fields.connectStart;
      this.connectEnd = fields.connectEnd;
      this.secureConnectionStart = fields.secureConnectionStart;
      this.requestStart = fields.requestStart;
      this.responseStart = fields.responseStart;
      this.responseEnd = fields.responseEnd;
      this.transferSize = fields.transferSize;
      this.encodedBodySize = fields.encodedBodySize;
      this.decodedBodySize = fields.decodedBodySize;
      this.deliveryType = fields.deliveryType;
      this.responseStatus = fields.responseStatus;
    }
    toJSON() {
      return {
        name: this.name,
        entryType: this.entryType,
        startTime: this.startTime,
        duration: this.duration,
        initiatorType: this.initiatorType,
        nextHopProtocol: this.nextHopProtocol,
        workerStart: this.workerStart,
        redirectStart: this.redirectStart,
        redirectEnd: this.redirectEnd,
        fetchStart: this.fetchStart,
        domainLookupStart: this.domainLookupStart,
        domainLookupEnd: this.domainLookupEnd,
        connectStart: this.connectStart,
        connectEnd: this.connectEnd,
        secureConnectionStart: this.secureConnectionStart,
        requestStart: this.requestStart,
        responseStart: this.responseStart,
        responseEnd: this.responseEnd,
        transferSize: this.transferSize,
        encodedBodySize: this.encodedBodySize,
        decodedBodySize: this.decodedBodySize,
        responseStatus: this.responseStatus,
        deliveryType: this.deliveryType,
      };
    }
  }
  objectDefineProperty(PerformanceResourceTiming.prototype, symToStringTag, {
    value: 'PerformanceResourceTiming',
    writable: false,
    enumerable: false,
    configurable: true,
  });

  // ---- PerformanceObserverEntryList & PerformanceObserver ----
  const observerStates = new WeakMapCtor();

  function getObserverState(obs) {
    const obsState =
      obs !== null && typeof obs === 'object' ? weakMapGet(observerStates, obs) : undefined;
    if (!obsState) {
      throw createNodeError(
        'ERR_INVALID_THIS',
        'Value of "this" must be of type PerformanceObserver',
        TypeErrorCtor,
      );
    }
    return obsState;
  }

  function disconnectObserverInternal(obs) {
    const obsState =
      obs !== null && typeof obs === 'object' ? weakMapGet(observerStates, obs) : undefined;
    if (!obsState) return;
    obsState.connected = false;
    obsState.pending = [];
  }

  if (typeof P.setTimingObserverDisconnector === 'function') {
    P.setTimingObserverDisconnector(disconnectObserverInternal);
  }

  function makeEntryList(entries) {
    const snap = arraySlice(entries);
    return {
      getEntries() {
        return arraySlice(snap);
      },
      getEntriesByType(type) {
        const t = `${type}`;
        const out = [];
        for (let i = 0; i < snap.length; i++) {
          if (readFields(snap[i]).entryType === t) arrayPush(out, snap[i]);
        }
        return out;
      },
      getEntriesByName(name, type) {
        const n = `${name}`;
        const hasType = type !== undefined;
        const t = hasType ? `${type}` : '';
        const out = [];
        for (let i = 0; i < snap.length; i++) {
          const e = snap[i];
          const f = readFields(e);
          if (f.name === n && (!hasType || f.entryType === t)) {
            arrayPush(out, e);
          }
        }
        return out;
      },
    };
  }

  function notifyObservers(entry) {
    const st = getPerfState(false);
    if (!st || !st.observers) return;
    const entryType = readFields(entry).entryType;
    P.setForEach(st.observers, (obs) => {
      const obsState = weakMapGet(observerStates, obs);
      if (!obsState || !obsState.connected) return;
      if (!setHas(obsState.types, entryType)) return;
      arrayPush(obsState.pending, entry);
      if (!obsState.scheduled) {
        obsState.scheduled = true;
        queueMicrotask(() => {
          obsState.scheduled = false;
          if (!obsState.connected || obsState.pending.length === 0) {
            obsState.pending = [];
            return;
          }
          const batch = obsState.pending;
          obsState.pending = [];
          const list = makeEntryList(batch);
          obsState.callback(list, obs);
        });
      }
    });
  }

  class PerformanceObserver {
    constructor(callback) {
      if (typeof callback !== 'function') {
        throw invalidArgType('callback', 'function', callback);
      }
      weakMapSet(observerStates, this, {
        __proto__: null,
        callback,
        types: new SetCtor(),
        pending: [],
        connected: false,
        scheduled: false,
      });
    }

    observe(options) {
      const obsState = getObserverState(this);
      if (options === null || typeof options !== 'object') {
        throw invalidArgType('options', 'Object', options);
      }
      const entryTypes = P.getOpt(options, 'entryTypes');
      const type = P.getOpt(options, 'type');
      const buffered = Boolean(P.getOpt(options, 'buffered'));
      if (entryTypes !== undefined && type !== undefined) {
        throw createNodeError(
          'ERR_INVALID_ARG_VALUE',
          'Cannot specify both entryTypes and type',
          TypeErrorCtor,
        );
      }
      if (entryTypes !== undefined) {
        if (!P.arrayIsArray(entryTypes)) {
          throw invalidArgType('options.entryTypes', 'Array', entryTypes);
        }
        obsState.types = new SetCtor();
        for (let i = 0; i < entryTypes.length; i++) {
          setAdd(obsState.types, `${entryTypes[i]}`);
        }
      } else if (type !== undefined) {
        setAdd(obsState.types, `${type}`);
      } else {
        throw createNodeError(
          'ERR_INVALID_ARG_VALUE',
          'Must specify entryTypes or type',
          TypeErrorCtor,
        );
      }
      const st = getPerfState(true);
      obsState.connected = true;
      if (st) {
        if (!st.observers) {
          st.observers = new SetCtor();
        }
        setAdd(st.observers, this);
      }
      if (buffered && st && type !== undefined) {
        const t = `${type}`;
        for (let i = st.head; i < st.entries.length; i++) {
          const entry = st.entries[i];
          if (entry && readFields(entry).entryType === t) {
            arrayPush(obsState.pending, entry);
          }
        }
        if (obsState.pending.length > 0 && !obsState.scheduled) {
          const obs = this;
          obsState.scheduled = true;
          queueMicrotask(() => {
            obsState.scheduled = false;
            if (!obsState.connected || obsState.pending.length === 0) {
              obsState.pending = [];
              return;
            }
            const batch = obsState.pending;
            obsState.pending = [];
            obsState.callback(makeEntryList(batch), obs);
          });
        }
      }
    }

    disconnect() {
      const obsState = getObserverState(this);
      obsState.connected = false;
      obsState.pending = [];
      const st = getPerfState(false);
      if (st && st.observers) setDelete(st.observers, this);
    }

    takeRecords() {
      const obsState = getObserverState(this);
      const out = obsState.pending;
      obsState.pending = [];
      return out;
    }
  }
  PerformanceObserver.supportedEntryTypes = objectFreeze([
    'function',
    'gc',
    'http',
    'http2',
    'mark',
    'measure',
    'net',
    'resource',
  ]);

  // ---- Node timing & user/resource timing methods on global performance ----
  const nodeTiming = {
    name: 'node',
    entryType: 'node',
    startTime: 0,
    get duration() {
      return origNow();
    },
    nodeStart: 0,
    v8Start: 0,
    bootstrapComplete: bootstrapNow > 0 ? bootstrapNow : 0.1,
    environment: 0,
    loopStart: bootstrapNow > 0 ? bootstrapNow : 0.1,
    loopExit: -1,
    idleTime: 0,
  };

  function getSortedEntries() {
    const st = getPerfState(false);
    if (!st || st.entries.length <= st.head) return [];
    const copy = compactEntries(st);
    const indexed = [];
    for (let i = 0; i < copy.length; i++) {
      if (copy[i] !== undefined) {
        arrayPush(indexed, [copy[i], i, readFields(copy[i]).startTime]);
      }
    }
    arraySort(indexed, (a, b) => a[2] - b[2] || a[1] - b[1]);
    const out = [];
    for (let i = 0; i < indexed.length; i++) arrayPush(out, indexed[i][0]);
    return out;
  }

  function cloneDetail(detail) {
    if (detail === undefined || detail === null) return null;
    if (typeof P.structuredClone === 'function') {
      return P.structuredClone(detail);
    }
    return detail;
  }

  function resolveTimestamp(ref) {
    if (typeof ref === 'number') return ref;
    const name = coercePerfName(ref);
    if (P.objectHasOwn(nodeTiming, name) && typeof nodeTiming[name] === 'number') {
      return nodeTiming[name];
    }
    const st = getPerfState(false);
    if (st) {
      for (let i = st.entries.length - 1; i >= st.head; i--) {
        const e = st.entries[i];
        if (e === undefined) continue;
        const f = readFields(e);
        if (f.entryType === 'mark' && f.name === name) {
          return f.startTime;
        }
      }
    }
    throw createNodeError(
      'ERR_INVALID_PERFORMANCE_MARK',
      `The "${name}" performance mark has not been set`,
    );
  }

  function perfMark(name, options) {
    const markName = coercePerfName(name);
    let startTime = origNow();
    let detail = null;
    if (options !== undefined && options !== null) {
      if (typeof options !== 'object') {
        throw invalidArgType('options', 'Object', options);
      }
      const stOpt = P.getOpt(options, 'startTime');
      if (stOpt !== undefined) {
        if (typeof stOpt !== 'number') {
          throw invalidArgType('options.startTime', 'number', stOpt);
        }
        startTime = stOpt;
      }
      detail = cloneDetail(P.getOpt(options, 'detail'));
    }
    const entry = new PerformanceMark(kInternalCtor, markName, startTime, detail);
    pushTimelineEntry(getPerfState(true), entry);
    notifyObservers(entry);
    return entry;
  }

  function perfClearMarks(name) {
    const st = getPerfState(false);
    if (name !== undefined) {
      const target = coercePerfName(name);
      if (!st) return;
      const list = compactEntries(st);
      for (let i = list.length - 1; i >= 0; i--) {
        const f = readFields(list[i]);
        if (f.entryType === 'mark' && f.name === target) {
          arraySplice(list, i, 1);
        }
      }
      return;
    }
    if (!st) return;
    const list = compactEntries(st);
    for (let i = list.length - 1; i >= 0; i--) {
      if (readFields(list[i]).entryType === 'mark') arraySplice(list, i, 1);
    }
  }

  function perfMeasure(name, startOrOptions, endMark) {
    const measureName = coercePerfName(name);
    let startTime = 0;
    let duration = 0;
    let detail = null;

    if (
      startOrOptions !== undefined &&
      startOrOptions !== null &&
      typeof startOrOptions === 'object'
    ) {
      if (endMark !== undefined) {
        throw createNodeError(
          'ERR_INVALID_ARG_VALUE',
          'endMark must not be provided when startOrMeasureOptions is an object',
          TypeErrorCtor,
        );
      }
      detail = cloneDetail(P.getOpt(startOrOptions, 'detail'));
      const optStart = P.getOpt(startOrOptions, 'start');
      const optEnd = P.getOpt(startOrOptions, 'end');
      const optDuration = P.getOpt(startOrOptions, 'duration');

      if (optStart !== undefined && optEnd !== undefined && optDuration !== undefined) {
        throw createNodeError(
          'ERR_INVALID_ARG_VALUE',
          'Cannot specify start, end, and duration together',
          TypeErrorCtor,
        );
      }
      if (optStart !== undefined && optDuration !== undefined) {
        startTime = resolveTimestamp(optStart);
        duration = P.Number(optDuration);
      } else if (optEnd !== undefined && optDuration !== undefined) {
        const endTime = resolveTimestamp(optEnd);
        duration = P.Number(optDuration);
        startTime = endTime - duration;
      } else if (optStart !== undefined && optEnd !== undefined) {
        startTime = resolveTimestamp(optStart);
        duration = resolveTimestamp(optEnd) - startTime;
      } else if (optStart !== undefined) {
        startTime = resolveTimestamp(optStart);
        duration = origNow() - startTime;
      } else if (optEnd !== undefined) {
        startTime = 0;
        duration = resolveTimestamp(optEnd);
      } else {
        startTime = 0;
        duration = origNow();
      }
    } else {
      startTime = startOrOptions !== undefined ? resolveTimestamp(startOrOptions) : 0;
      const endTime = endMark !== undefined ? resolveTimestamp(endMark) : origNow();
      duration = endTime - startTime;
    }

    const entry = new PerformanceMeasure(kInternalCtor, measureName, startTime, duration, detail);
    pushTimelineEntry(getPerfState(true), entry);
    notifyObservers(entry);
    return entry;
  }

  function perfClearMeasures(name) {
    const st = getPerfState(false);
    if (name !== undefined) {
      const target = coercePerfName(name);
      if (!st) return;
      const list = compactEntries(st);
      for (let i = list.length - 1; i >= 0; i--) {
        const f = readFields(list[i]);
        if (f.entryType === 'measure' && f.name === target) {
          arraySplice(list, i, 1);
        }
      }
      return;
    }
    if (!st) return;
    const list = compactEntries(st);
    for (let i = list.length - 1; i >= 0; i--) {
      if (readFields(list[i]).entryType === 'measure') arraySplice(list, i, 1);
    }
  }

  function perfMarkResourceTiming(
    timingInfo,
    requestedUrl,
    initiatorType,
    _global,
    cacheMode,
    _bodyInfo,
    responseStatus,
    deliveryType,
  ) {
    const ti = timingInfo || {};
    const conn = ti.finalConnectionTimingInfo || null;
    const startTime = ti.startTime || 0;
    const endTime = ti.endTime || 0;
    const encodedBodySize = ti.encodedBodySize || 0;
    const transferSize = cacheMode === '' ? encodedBodySize + 300 : 0;
    const entry = new PerformanceResourceTiming(kInternalCtor, {
      name: `${requestedUrl}`,
      startTime,
      duration: endTime - startTime,
      initiatorType: `${initiatorType}`,
      nextHopProtocol:
        conn && conn.ALPNNegotiatedProtocol !== undefined ? conn.ALPNNegotiatedProtocol : '',
      workerStart: ti.finalServiceWorkerStartTime || 0,
      redirectStart: ti.redirectStartTime || 0,
      redirectEnd: ti.redirectEndTime || 0,
      fetchStart: ti.postRedirectStartTime || 0,
      domainLookupStart: conn ? conn.domainLookupStartTime || 0 : 0,
      domainLookupEnd: conn ? conn.domainLookupEndTime || 0 : 0,
      connectStart: conn ? conn.connectionStartTime || 0 : 0,
      connectEnd: conn ? conn.connectionEndTime || 0 : 0,
      secureConnectionStart: conn ? conn.secureConnectionStartTime || 0 : 0,
      requestStart: ti.finalNetworkRequestStartTime || 0,
      responseStart: ti.finalNetworkResponseStartTime || 0,
      responseEnd: endTime,
      transferSize,
      encodedBodySize,
      decodedBodySize: ti.decodedBodySize || 0,
      deliveryType: deliveryType !== undefined ? `${deliveryType}` : '',
      responseStatus: responseStatus !== undefined ? responseStatus : 0,
    });
    pushTimelineEntry(getPerfState(true), entry);
    notifyObservers(entry);
    return entry;
  }

  function perfClearResourceTimings() {
    const st = getPerfState(false);
    if (!st) return;
    const list = compactEntries(st);
    for (let i = list.length - 1; i >= 0; i--) {
      if (readFields(list[i]).entryType === 'resource') arraySplice(list, i, 1);
    }
  }

  function perfGetEntries() {
    return getSortedEntries();
  }

  function perfGetEntriesByType(type) {
    if (arguments.length === 0) {
      throw createNodeError(
        'ERR_MISSING_ARGS',
        'The "type" argument must be specified',
        TypeErrorCtor,
      );
    }
    const t = coercePerfName(type);
    const all = getSortedEntries();
    const out = [];
    for (let i = 0; i < all.length; i++) {
      if (readFields(all[i]).entryType === t) arrayPush(out, all[i]);
    }
    return out;
  }

  function perfGetEntriesByName(name, type) {
    if (arguments.length === 0) {
      throw createNodeError(
        'ERR_MISSING_ARGS',
        'The "name" argument must be specified',
        TypeErrorCtor,
      );
    }
    const n = coercePerfName(name);
    const hasType = type !== undefined;
    const t = hasType ? coercePerfName(type) : '';
    const all = getSortedEntries();
    const out = [];
    for (let i = 0; i < all.length; i++) {
      const e = all[i];
      const f = readFields(e);
      if (f.name === n && (!hasType || f.entryType === t)) arrayPush(out, e);
    }
    return out;
  }

  // ---- Histogram / RecordableHistogram / monitorEventLoopDelay ----
  function makeHistogramState(lowest, highest, figures) {
    return {
      lowest,
      highest,
      figures,
      min: kInt64MaxBigInt,
      max: 0n,
      count: 0n,
      exceeds: 0n,
      sum: 0,
      sumSq: 0,
      samples: [],
      sorted: true,
      prevDeltaNs: null,
    };
  }

  function recordIntoState(state, bigVal) {
    if (bigVal > state.highest) {
      state.exceeds += 1n;
      bigVal = state.highest;
    }
    if (bigVal < state.lowest) {
      bigVal = state.lowest;
    }
    if (bigVal < state.min) state.min = bigVal;
    if (bigVal > state.max) state.max = bigVal;
    state.count += 1n;
    const numVal = P.Number(bigVal);
    state.sum += numVal;
    state.sumSq += numVal * numVal;
    if (state.samples.length < kMaxHistogramSamples) {
      arrayPush(state.samples, bigVal);
      state.sorted = false;
    }
  }

  function ensureSorted(state) {
    if (!state.sorted) {
      arraySort(state.samples, (a, b) => (a < b ? -1 : a > b ? 1 : 0));
      state.sorted = true;
    }
  }

  function percentileBigIntImpl(state, percentile) {
    if (
      typeof percentile !== 'number' ||
      numberIsNaN(percentile) ||
      percentile <= 0 ||
      percentile > 100
    ) {
      throw createNodeError(
        'ERR_OUT_OF_RANGE',
        `The value of "percentile" is out of range. It must be > 0 and <= 100. Received ${percentile}`,
        RangeErrorCtor,
      );
    }
    if (state.samples.length === 0) return 0n;
    ensureSorted(state);
    const idx = mathMin(
      state.samples.length - 1,
      mathMax(0, P.mathCeil((percentile / 100) * state.samples.length) - 1),
    );
    return state.samples[idx];
  }

  function buildPercentilesMap(state, asBigInt) {
    const out = new MapCtor();
    if (state.samples.length === 0) return out;
    ensureSorted(state);
    const first = state.samples[0];
    const last = state.samples[state.samples.length - 1];
    if (first === last) {
      mapSet(out, 0, asBigInt ? first : P.Number(first));
      mapSet(out, 100, asBigInt ? last : P.Number(last));
      return out;
    }
    const n = state.samples.length;
    mapSet(out, 0, asBigInt ? first : P.Number(first));
    for (let i = 0; i < n; i++) {
      const p = ((i + 1) / n) * 100;
      const v = state.samples[i];
      mapSet(out, p, asBigInt ? v : P.Number(v));
    }
    return out;
  }

  class RecordableHistogram {
    constructor(token, state) {
      if (token !== kInternalCtor) {
        throw createNodeError('ERR_ILLEGAL_CONSTRUCTOR', 'Illegal constructor', TypeErrorCtor);
      }
      weakMapSet(histogramStates, this, state);
      if (typeof native.registerStructuredCloneHook === 'function') {
        native.registerStructuredCloneHook(this, () => {
          return new RecordableHistogram(kInternalCtor, weakMapGet(histogramStates, this));
        });
      }
    }

    get count() {
      return P.Number(weakMapGet(histogramStates, this).count);
    }
    get countBigInt() {
      return weakMapGet(histogramStates, this).count;
    }
    get min() {
      const st = weakMapGet(histogramStates, this);
      return st.count === 0n ? kInt64MaxNum : P.Number(st.min);
    }
    get minBigInt() {
      return weakMapGet(histogramStates, this).min;
    }
    get max() {
      return P.Number(weakMapGet(histogramStates, this).max);
    }
    get maxBigInt() {
      return weakMapGet(histogramStates, this).max;
    }
    get exceeds() {
      return P.Number(weakMapGet(histogramStates, this).exceeds);
    }
    get exceedsBigInt() {
      return weakMapGet(histogramStates, this).exceeds;
    }
    get mean() {
      const st = weakMapGet(histogramStates, this);
      if (st.count === 0n) return NaN;
      return st.sum / P.Number(st.count);
    }
    get stddev() {
      const st = weakMapGet(histogramStates, this);
      if (st.count === 0n) return NaN;
      const n = P.Number(st.count);
      const mean = st.sum / n;
      const variance = mathMax(0, st.sumSq / n - mean * mean);
      return P.Math.sqrt(variance);
    }
    get percentiles() {
      return buildPercentilesMap(weakMapGet(histogramStates, this), false);
    }
    get percentilesBigInt() {
      return buildPercentilesMap(weakMapGet(histogramStates, this), true);
    }

    percentile(p) {
      return P.Number(percentileBigIntImpl(weakMapGet(histogramStates, this), p));
    }
    percentileBigInt(p) {
      return percentileBigIntImpl(weakMapGet(histogramStates, this), p);
    }

    record(val) {
      const st = weakMapGet(histogramStates, this);
      if (typeof val === 'number') {
        if (!numberIsInteger(val)) {
          if (numberIsFinite(val)) {
            throw createNodeError(
              'ERR_OUT_OF_RANGE',
              `The value of "val" is out of range. It must be an integer. Received ${val}`,
              RangeErrorCtor,
            );
          }
          throw createNodeError(
            'ERR_OUT_OF_RANGE',
            `The value of "val" is out of range. Received ${val}`,
            RangeErrorCtor,
          );
        }
        if (val < 1 || val > P.Number.MAX_SAFE_INTEGER) {
          throw createNodeError(
            'ERR_OUT_OF_RANGE',
            `The value of "val" is out of range. It must be >= 1 and <= ${P.Number.MAX_SAFE_INTEGER}. Received ${val}`,
            RangeErrorCtor,
          );
        }
        recordIntoState(st, BigIntCtor(val));
        return;
      }
      if (typeof val === 'bigint') {
        if (val < 1n || val > kInt64MaxBigInt) {
          throw createNodeError(
            'ERR_OUT_OF_RANGE',
            `The value of "val" is out of range. Received ${val}`,
            RangeErrorCtor,
          );
        }
        recordIntoState(st, val);
        return;
      }
      throw invalidArgType('val', 'number or bigint', val);
    }

    recordDelta() {
      const st = weakMapGet(histogramStates, this);
      const nowNs = BigIntCtor(mathRound(origNow() * 1e6));
      if (st.prevDeltaNs === null) {
        st.prevDeltaNs = nowNs;
        return 0;
      }
      const delta = nowNs > st.prevDeltaNs ? nowNs - st.prevDeltaNs : 1n;
      st.prevDeltaNs = nowNs;
      recordIntoState(st, delta);
      return P.Number(delta);
    }

    add(other) {
      const otherState =
        other && typeof other === 'object' ? weakMapGet(histogramStates, other) : null;
      if (!otherState) {
        throw invalidArgType('other', 'RecordableHistogram', other);
      }
      const st = weakMapGet(histogramStates, this);
      if (otherState.count === 0n) return;
      if (otherState.min < st.min) st.min = otherState.min;
      if (otherState.max > st.max) st.max = otherState.max;
      st.count += otherState.count;
      st.exceeds += otherState.exceeds;
      st.sum += otherState.sum;
      st.sumSq += otherState.sumSq;
      for (
        let i = 0;
        i < otherState.samples.length && st.samples.length < kMaxHistogramSamples;
        i++
      ) {
        arrayPush(st.samples, otherState.samples[i]);
      }
      st.sorted = false;
    }

    reset() {
      const st = weakMapGet(histogramStates, this);
      st.min = kInt64MaxBigInt;
      st.max = 0n;
      st.count = 0n;
      st.exceeds = 0n;
      st.sum = 0;
      st.sumSq = 0;
      st.samples.length = 0;
      st.sorted = true;
      st.prevDeltaNs = null;
    }

    [symCustomInspect](depth, opts) {
      if (depth < 0) return '[RecordableHistogram]';
      const obj = {
        min: this.min,
        max: this.max,
        mean: this.mean,
        exceeds: this.exceeds,
        stddev: this.stddev,
        count: this.count,
        percentiles: this.percentiles,
      };
      if (!cachedUtil) {
        cachedUtil = native.getBuiltinModule('node:util') || null;
      }
      const body = cachedUtil && cachedUtil.inspect ? cachedUtil.inspect(obj, opts) : '{}';
      return `Histogram ${body}`;
    }
  }

  class IntervalHistogram extends RecordableHistogram {
    constructor(token, state, resolution) {
      super(token, state);
      this._resolution = resolution;
      this._enabled = false;
      this._timerId = 0;
      this._lastTickMs = 0;
    }

    enable() {
      if (this._enabled) return false;
      this._enabled = true;
      const st = weakMapGet(histogramStates, this);
      this._lastTickMs = origNow();
      const resMs = this._resolution;
      const sched =
        typeof native.setTimeoutUnref === 'function' ? native.setTimeoutUnref : intrinsicSetTimeout;
      const step = () => {
        if (!this._enabled) return;
        const now = origNow();
        const elapsedMs = now - this._lastTickMs;
        this._lastTickMs = now;
        const delayNs = BigIntCtor(mathMax(1, mathRound(mathMax(0.001, elapsedMs - resMs) * 1e6)));
        recordIntoState(st, delayNs);
        this._timerId = sched(step, resMs);
      };
      this._timerId = sched(step, resMs);
      return true;
    }

    disable() {
      if (!this._enabled) return false;
      this._enabled = false;
      if (this._timerId > 0) {
        intrinsicClearTimeout(this._timerId);
        this._timerId = 0;
      }
      return true;
    }
  }
  if (symDispose) {
    IntervalHistogram.prototype[symDispose] = function disposeHistogram() {
      this.disable();
    };
  }

  function createHistogram(options) {
    let lowest = 1n;
    let highest = kInt64MaxBigInt;
    let figures = 3;
    if (options !== undefined) {
      if (options === null || typeof options !== 'object') {
        throw invalidArgType('options', 'Object', options);
      }
      const optLowest = P.getOpt(options, 'lowest');
      if (optLowest !== undefined) {
        if (typeof optLowest === 'number') {
          if (!numberIsInteger(optLowest) || optLowest < 1) {
            throw createNodeError(
              'ERR_OUT_OF_RANGE',
              'options.lowest out of range',
              RangeErrorCtor,
            );
          }
          lowest = BigIntCtor(optLowest);
        } else if (typeof optLowest === 'bigint') {
          if (optLowest < 1n) {
            throw createNodeError(
              'ERR_OUT_OF_RANGE',
              'options.lowest out of range',
              RangeErrorCtor,
            );
          }
          lowest = optLowest;
        } else {
          throw invalidArgType('options.lowest', 'number or bigint', optLowest);
        }
      }
      const optHighest = P.getOpt(options, 'highest');
      if (optHighest !== undefined) {
        if (typeof optHighest === 'number') {
          if (!numberIsInteger(optHighest) || optHighest < 2) {
            throw createNodeError(
              'ERR_OUT_OF_RANGE',
              'options.highest out of range',
              RangeErrorCtor,
            );
          }
          highest = BigIntCtor(optHighest);
        } else if (typeof optHighest === 'bigint') {
          if (optHighest < 2n) {
            throw createNodeError(
              'ERR_OUT_OF_RANGE',
              'options.highest out of range',
              RangeErrorCtor,
            );
          }
          highest = optHighest;
        } else {
          throw invalidArgType('options.highest', 'number or bigint', optHighest);
        }
      }
      const optFigures = P.getOpt(options, 'figures');
      if (optFigures !== undefined) {
        if (typeof optFigures !== 'number') {
          throw invalidArgType('options.figures', 'number', optFigures);
        }
        if (!numberIsInteger(optFigures) || optFigures < 1 || optFigures > 5) {
          throw createNodeError(
            'ERR_OUT_OF_RANGE',
            `The value of "options.figures" is out of range. It must be >= 1 and <= 5. Received ${optFigures}`,
            RangeErrorCtor,
          );
        }
        figures = optFigures;
      }
    }
    return new RecordableHistogram(kInternalCtor, makeHistogramState(lowest, highest, figures));
  }

  function monitorEventLoopDelay(options) {
    let resolution = 10;
    if (options !== undefined) {
      if (options === null || typeof options !== 'object') {
        throw invalidArgType('options', 'Object', options);
      }
      const optRes = P.getOpt(options, 'resolution');
      if (optRes !== undefined) {
        if (typeof optRes !== 'number') {
          throw invalidArgType('options.resolution', 'number', optRes);
        }
        if (!numberIsInteger(optRes) || optRes <= 0) {
          throw createNodeError(
            'ERR_OUT_OF_RANGE',
            'options.resolution out of range',
            RangeErrorCtor,
          );
        }
        resolution = optRes;
      }
    }
    return new IntervalHistogram(
      kInternalCtor,
      makeHistogramState(1n, kInt64MaxBigInt, 3),
      resolution,
    );
  }

  // ---- performance.timerify ----
  function emitTimerifyEntry(fnName, startTime, durationMs, args, histogramState) {
    if (histogramState) {
      const ns = BigIntCtor(mathMax(1, mathRound(durationMs * 1e6)));
      recordIntoState(histogramState, ns);
    }
    const entry = new PerformanceEntry(kInternalCtor, fnName, 'function', startTime, durationMs);
    for (let i = 0; i < args.length; i++) {
      entry[i] = args[i];
    }
    notifyObservers(entry);
  }

  function timerifyClean(fn, options) {
    if (typeof fn !== 'function') {
      throw invalidArgType('fn', 'function', fn);
    }
    let histogramState = null;
    if (options !== undefined) {
      if (options === null || typeof options !== 'object') {
        throw invalidArgType('options', 'Object', options);
      }
      const hist = P.getOpt(options, 'histogram');
      if (hist !== undefined) {
        histogramState =
          hist && typeof hist === 'object' ? weakMapGet(histogramStates, hist) : null;
        if (!histogramState) {
          throw invalidArgType('options.histogram', 'RecordableHistogram', hist);
        }
      }
    }
    const baseName = fn.name || '';
    const wrappedName = `timerified ${baseName}`;
    const proxy = new ProxyCtor(fn, {
      get(target, prop, receiver) {
        if (prop === 'name') return wrappedName;
        return reflectGet(target, prop, receiver);
      },
      getOwnPropertyDescriptor(target, prop) {
        const desc = P.objectGetOwnPropertyDescriptor(target, prop);
        if (prop === 'name' && desc) {
          return { ...desc, value: wrappedName };
        }
        return desc;
      },
      apply(target, thisArg, args) {
        const start = origNow();
        const result = reflectApply(target, thisArg, args);
        if (
          result !== null &&
          (typeof result === 'object' || typeof result === 'function') &&
          typeof result.then === 'function'
        ) {
          const finish = () => {
            emitTimerifyEntry(baseName, start, origNow() - start, args, histogramState);
          };
          return P.promiseThen(
            result,
            (val) => {
              finish();
              return val;
            },
            (err) => {
              finish();
              throw err;
            },
          );
        }
        emitTimerifyEntry(baseName, start, origNow() - start, args, histogramState);
        return result;
      },
      construct(target, args, newTarget) {
        const start = origNow();
        const instance = reflectConstruct(target, args, newTarget === proxy ? target : newTarget);
        emitTimerifyEntry(baseName, start, origNow() - start, args, histogramState);
        return instance;
      },
    });
    return proxy;
  }

  // Install Node perf_hooks methods onto Performance.prototype (since the
  // global performance instance is frozen in js/bootstrap.js) so
  // `globalThis.performance === require('perf_hooks').performance` and
  // `performance.timerify === perf_hooks.timerify`.
  const perfProto = P.objectGetPrototypeOf(performance) || performance;
  const perfProps = {
    mark: perfMark,
    clearMarks: perfClearMarks,
    measure: perfMeasure,
    clearMeasures: perfClearMeasures,
    markResourceTiming: perfMarkResourceTiming,
    clearResourceTimings: perfClearResourceTimings,
    getEntries: perfGetEntries,
    getEntriesByType: perfGetEntriesByType,
    getEntriesByName: perfGetEntriesByName,
    timerify: timerifyClean,
    nodeTiming,
  };
  const perfPropKeys = objectKeys(perfProps);
  for (let i = 0; i < perfPropKeys.length; i++) {
    const k = perfPropKeys[i];
    objectDefineProperty(perfProto, k, {
      value: perfProps[k],
      writable: true,
      enumerable: true,
      configurable: true,
    });
  }
  // PR32-R2-P2-3: Align globalThis.Performance{Entry,Mark,Measure} with node:perf_hooks.
  const globalPerfClasses = {
    PerformanceEntry,
    PerformanceMark,
    PerformanceMeasure,
    PerformanceResourceTiming,
    PerformanceObserver,
  };
  const globalPerfKeys = objectKeys(globalPerfClasses);
  for (let i = 0; i < globalPerfKeys.length; i++) {
    const k = globalPerfKeys[i];
    objectDefineProperty(globalThis, k, {
      value: globalPerfClasses[k],
      writable: true,
      enumerable: false,
      configurable: true,
    });
  }

  const constants = objectFreeze({
    NODE_PERFORMANCE_GC_MAJOR: 4,
    NODE_PERFORMANCE_GC_MINOR: 1,
    NODE_PERFORMANCE_GC_INCREMENTAL: 8,
    NODE_PERFORMANCE_GC_WEAKCB: 16,
    NODE_PERFORMANCE_GC_FLAGS_NO: 0,
    NODE_PERFORMANCE_GC_FLAGS_CONSTRUCT_RETAINED: 2,
    NODE_PERFORMANCE_GC_FLAGS_FORCED: 4,
    NODE_PERFORMANCE_GC_FLAGS_SYNCHRONOUS_PHANTOM_PROCESSING: 8,
    NODE_PERFORMANCE_GC_FLAGS_ALL_AVAILABLE_GARBAGE: 16,
    NODE_PERFORMANCE_GC_FLAGS_ALL_EXTERNAL_MEMORY: 32,
    NODE_PERFORMANCE_GC_FLAGS_SCHEDULE_IDLE: 64,
  });

  const perfHooksModule = {
    performance,
    PerformanceEntry,
    PerformanceMark,
    PerformanceMeasure,
    PerformanceResourceTiming,
    PerformanceObserver,
    timerify: timerifyClean,
    createHistogram,
    monitorEventLoopDelay,
    constants,
  };
  perfHooksModule.default = perfHooksModule;
  return perfHooksModule;
}
