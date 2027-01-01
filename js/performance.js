// W3C User Timing / Performance API with per-request scope isolation (R-05).

import core from 'tjs:internal/core';
import { runtimeIntrinsics } from './runtime-intrinsics.js';
import { structuredClone as intrinsicStructuredClone } from './structured-clone.js';

const {
  nativePerformance,
  Map: IntrinsicMap,
  Boolean: BooleanCtor,
  Number: NumberCtor,
  String: StringCtor,
  Symbol: SymbolCtor,
  TypeError: TypeErrorCtor,
  DOMException: DOMExceptionCtor,
  numberIsFinite,
  arraySlice: IntrinsicArraySlice,
  arrayPush: IntrinsicArrayPush,
  arrayShift: IntrinsicArrayShift,
  arraySort: IntrinsicArraySort,
  mapGet: timingMapGet,
  mapSet: timingMapSet,
  mapDelete: timingMapDelete,
  mapKeys: timingMapKeys,
  mapSizeGet: timingMapSizeGet,
  setForEach: timingSetForEach,
  objectCreate,
  objectFreeze,
  objectDefineProperty,
  objectDefineProperties,
  objectSetPrototypeOf,
  reflectApply,
  symToStringTag,
  fnCall,
} = runtimeIntrinsics;

const intrinsicCurrentTimingScope = core.workerletCurrentTimingScope;
const timingScopes = new IntrinsicMap();
const MAX_USER_TIMING_ENTRIES = 256;
const MAX_USER_TIMING_SCOPES = 4096;

const kInternalPerformanceEntry = SymbolCtor('kInternalPerformanceEntry');
const kInternalPerformanceMeasure = SymbolCtor('kInternalPerformanceMeasure');

let readEntryFields;

class PerformanceEntry {
  #name;
  #entryType;
  #startTime;
  #duration;

  constructor(token, name, entryType, startTime, duration) {
    if (token !== kInternalPerformanceEntry) {
      throw new TypeErrorCtor('Illegal constructor');
    }
    this.#name = name;
    this.#entryType = entryType;
    this.#startTime = startTime;
    this.#duration = duration;
  }

  get name() {
    return this.#name;
  }

  get entryType() {
    return this.#entryType;
  }

  get startTime() {
    return this.#startTime;
  }

  get duration() {
    return this.#duration;
  }

  toJSON() {
    return {
      name: this.#name,
      entryType: this.#entryType,
      startTime: this.#startTime,
      duration: this.#duration,
    };
  }

  static {
    readEntryFields = (entry) => {
      if (entry !== null && typeof entry === 'object' && #name in entry) {
        return {
          name: entry.#name,
          entryType: entry.#entryType,
          startTime: entry.#startTime,
          duration: entry.#duration,
        };
      }
      return {
        name: entry.name,
        entryType: entry.entryType,
        startTime: entry.startTime,
        duration: entry.duration,
      };
    };
  }
}

objectDefineProperty(PerformanceEntry.prototype, symToStringTag, {
  configurable: true,
  enumerable: false,
  writable: false,
  value: 'PerformanceEntry',
});

class PerformanceMark extends PerformanceEntry {
  #detail;

  constructor(markName, markOptions = undefined) {
    if (arguments.length === 0) {
      throw new TypeErrorCtor(
        "Failed to construct 'PerformanceMark': 1 argument required, but only 0 present.",
      );
    }
    const name = StringCtor(markName);
    if (
      markOptions !== undefined &&
      markOptions !== null &&
      typeof markOptions !== 'object' &&
      typeof markOptions !== 'function'
    ) {
      throw new TypeErrorCtor(
        "Failed to construct 'PerformanceMark': parameter 2 ('markOptions') is not an object.",
      );
    }
    let startTime;
    let rawDetail;
    if (markOptions !== undefined && markOptions !== null) {
      const rawStartTime = markOptions.startTime;
      rawDetail = markOptions.detail;
      if (rawStartTime !== undefined) {
        const num = NumberCtor(rawStartTime);
        if (!numberIsFinite(num) || num < 0) {
          throw new TypeErrorCtor(
            "Failed to construct 'PerformanceMark': Cannot have a negative or non-finite start time.",
          );
        }
        startTime = num;
      } else {
        startTime = nativePerformance.now();
      }
    } else {
      startTime = nativePerformance.now();
    }
    const clonedDetail = rawDetail === undefined ? null : intrinsicStructuredClone(rawDetail);
    super(kInternalPerformanceEntry, name, 'mark', startTime, 0);
    this.#detail = clonedDetail;
  }

  get detail() {
    return this.#detail;
  }
}

objectDefineProperty(PerformanceMark.prototype, symToStringTag, {
  configurable: true,
  enumerable: false,
  writable: false,
  value: 'PerformanceMark',
});

class PerformanceMeasure extends PerformanceEntry {
  #detail;

  constructor(token, name, startTime, duration, detail) {
    if (token !== kInternalPerformanceMeasure) {
      throw new TypeErrorCtor('Illegal constructor');
    }
    super(kInternalPerformanceEntry, name, 'measure', startTime, duration);
    this.#detail = detail;
  }

  get detail() {
    return this.#detail;
  }
}

objectDefineProperty(PerformanceMeasure.prototype, symToStringTag, {
  configurable: true,
  enumerable: false,
  writable: false,
  value: 'PerformanceMeasure',
});

const getTimingScopeState = (createIfMissing) => {
  const create = BooleanCtor(createIfMissing);
  const scopeId =
    typeof intrinsicCurrentTimingScope === 'function' ? intrinsicCurrentTimingScope(create) : 0;
  let state = fnCall.call(timingMapGet, timingScopes, scopeId);
  if (state === undefined && create) {
    if (fnCall.call(timingMapSizeGet, timingScopes) >= MAX_USER_TIMING_SCOPES) {
      const oldestKey = fnCall.call(timingMapKeys, timingScopes).next().value;
      if (oldestKey !== undefined) {
        fnCall.call(timingMapDelete, timingScopes, oldestKey);
      }
    }
    state = {
      __proto__: null,
      entries: [],
      head: 0,
      observers: null,
      counts: null,
      timers: null,
      groupDepth: 0,
    };
    fnCall.call(timingMapSet, timingScopes, scopeId, state);
  }
  return state;
};

let timingObserverDisconnector = null;
const setTimingObserverDisconnector = (fn) => {
  if (typeof fn === 'function' && timingObserverDisconnector === null) {
    timingObserverDisconnector = fn;
  }
};

const clearUserTimingScope = (scopeId) => {
  try {
    const state = reflectApply(timingMapGet, timingScopes, [scopeId]);
    if (state !== undefined && state.observers !== null) {
      const observers = state.observers;
      state.observers = null;
      if (timingObserverDisconnector !== null) {
        reflectApply(timingSetForEach, observers, [timingObserverDisconnector]);
      }
    }
  } finally {
    reflectApply(timingMapDelete, timingScopes, [scopeId]);
  }
};

const recordTimingEntry = (entry) => {
  const state = getTimingScopeState(true);
  if (state.head > 0) {
    state.entries = fnCall.call(IntrinsicArraySlice, state.entries, state.head);
    state.head = 0;
  }
  if (state.entries.length >= MAX_USER_TIMING_ENTRIES) {
    fnCall.call(IntrinsicArrayShift, state.entries);
  }
  fnCall.call(IntrinsicArrayPush, state.entries, entry);
};

const resolveMarkTimestamp = (markName) => {
  const state = getTimingScopeState(false);
  if (state !== undefined) {
    const entries = state.entries;
    for (let i = entries.length - 1; i >= state.head; i -= 1) {
      const entry = entries[i];
      if (entry === undefined) continue;
      const fields = readEntryFields(entry);
      if (fields.entryType === 'mark' && fields.name === markName) {
        return fields.startTime;
      }
    }
  }
  throw new DOMExceptionCtor(
    `Failed to execute 'measure' on 'Performance': The mark '${markName}' does not exist.`,
    'SyntaxError',
  );
};

const convertMarkOrTimestamp = (value, fieldLabel) => {
  if (typeof value === 'number') {
    if (!numberIsFinite(value) || value < 0) {
      throw new TypeErrorCtor(
        `Failed to execute 'measure' on 'Performance': Cannot have a negative or non-finite ${fieldLabel} time stamp.`,
      );
    }
    return value;
  }
  return resolveMarkTimestamp(StringCtor(value));
};

let performanceObject;

class Performance {
  constructor() {
    throw new TypeErrorCtor('Illegal constructor');
  }

  get timeOrigin() {
    if (this !== performanceObject) {
      throw new TypeErrorCtor('Illegal invocation');
    }
    return nativePerformance.timeOrigin;
  }

  now() {
    if (this !== performanceObject) {
      throw new TypeErrorCtor('Illegal invocation');
    }
    return nativePerformance.now();
  }

  mark(markName, markOptions = undefined) {
    if (this !== performanceObject) {
      throw new TypeErrorCtor('Illegal invocation');
    }
    if (arguments.length === 0) {
      throw new TypeErrorCtor(
        "Failed to execute 'mark' on 'Performance': 1 argument required, but only 0 present.",
      );
    }
    const entry = new PerformanceMark(markName, markOptions);
    recordTimingEntry(entry);
    return entry;
  }

  measure(measureName, startOrMeasureOptions = undefined, endMark = undefined) {
    if (this !== performanceObject) {
      throw new TypeErrorCtor('Illegal invocation');
    }
    if (arguments.length === 0) {
      throw new TypeErrorCtor(
        "Failed to execute 'measure' on 'Performance': 1 argument required, but only 0 present.",
      );
    }
    const name = StringCtor(measureName);
    const isOptionsObject =
      startOrMeasureOptions !== null &&
      (typeof startOrMeasureOptions === 'object' || typeof startOrMeasureOptions === 'function');

    let hasMeasureOptions = false;
    let optDetail;
    let optStart;
    let optDuration;
    let optEnd;
    if (isOptionsObject) {
      optDetail = startOrMeasureOptions.detail;
      optStart = startOrMeasureOptions.start;
      optDuration = startOrMeasureOptions.duration;
      optEnd = startOrMeasureOptions.end;
      hasMeasureOptions =
        optDetail !== undefined ||
        optStart !== undefined ||
        optDuration !== undefined ||
        optEnd !== undefined;
    }

    let startTime;
    let endTime;
    let clonedDetail = null;

    if (hasMeasureOptions) {
      if (endMark !== undefined) {
        throw new TypeErrorCtor(
          "Failed to execute 'measure' on 'Performance': Cannot pass both a PerformanceMeasureOptions object and an endMark.",
        );
      }
      if (optStart === undefined && optEnd === undefined) {
        throw new TypeErrorCtor(
          "Failed to execute 'measure' on 'Performance': If a non-empty PerformanceMeasureOptions object is passed, at least one of 'start' or 'end' must be specified.",
        );
      }
      if (optStart !== undefined && optDuration !== undefined && optEnd !== undefined) {
        throw new TypeErrorCtor(
          "Failed to execute 'measure' on 'Performance': Cannot specify all three of 'start', 'duration', and 'end'.",
        );
      }
      let numericDuration;
      if (optDuration !== undefined) {
        numericDuration = NumberCtor(optDuration);
        if (!numberIsFinite(numericDuration)) {
          throw new TypeErrorCtor(
            "Failed to execute 'measure' on 'Performance': 'duration' must be a finite number.",
          );
        }
      }
      if (optDetail !== undefined) {
        clonedDetail = intrinsicStructuredClone(optDetail);
      }
      const resolvedStart =
        optStart !== undefined ? convertMarkOrTimestamp(optStart, 'start') : undefined;
      if (optEnd !== undefined) {
        endTime = convertMarkOrTimestamp(optEnd, 'end');
      } else if (resolvedStart !== undefined && numericDuration !== undefined) {
        endTime = resolvedStart + numericDuration;
      } else {
        endTime = nativePerformance.now();
      }
      if (resolvedStart !== undefined) {
        startTime = resolvedStart;
      } else if (numericDuration !== undefined && optEnd !== undefined) {
        startTime = endTime - numericDuration;
      } else {
        startTime = 0;
      }
    } else {
      if (endMark !== undefined) {
        endTime = resolveMarkTimestamp(StringCtor(endMark));
      } else {
        endTime = nativePerformance.now();
      }
      if (
        startOrMeasureOptions !== undefined &&
        startOrMeasureOptions !== null &&
        !isOptionsObject
      ) {
        startTime = resolveMarkTimestamp(StringCtor(startOrMeasureOptions));
      } else {
        startTime = 0;
      }
    }

    const entry = new PerformanceMeasure(
      kInternalPerformanceMeasure,
      name,
      startTime,
      endTime - startTime,
      clonedDetail,
    );
    recordTimingEntry(entry);
    return entry;
  }

  clearMarks(markName = undefined) {
    if (this !== performanceObject) {
      throw new TypeErrorCtor('Illegal invocation');
    }
    const state = getTimingScopeState(false);
    if (state === undefined || state.entries.length <= state.head) {
      return;
    }
    const entries = state.entries;
    const targetName = markName === undefined ? undefined : StringCtor(markName);
    let writeIdx = 0;
    for (let i = state.head; i < entries.length; i += 1) {
      const entry = entries[i];
      if (entry === undefined) continue;
      const fields = readEntryFields(entry);
      const remove =
        fields.entryType === 'mark' && (targetName === undefined || fields.name === targetName);
      if (!remove) {
        entries[writeIdx] = entry;
        writeIdx += 1;
      }
    }
    entries.length = writeIdx;
    state.head = 0;
  }

  clearMeasures(measureName = undefined) {
    if (this !== performanceObject) {
      throw new TypeErrorCtor('Illegal invocation');
    }
    const state = getTimingScopeState(false);
    if (state === undefined || state.entries.length <= state.head) {
      return;
    }
    const entries = state.entries;
    const targetName = measureName === undefined ? undefined : StringCtor(measureName);
    let writeIdx = 0;
    for (let i = state.head; i < entries.length; i += 1) {
      const entry = entries[i];
      if (entry === undefined) continue;
      const fields = readEntryFields(entry);
      const remove =
        fields.entryType === 'measure' && (targetName === undefined || fields.name === targetName);
      if (!remove) {
        entries[writeIdx] = entry;
        writeIdx += 1;
      }
    }
    entries.length = writeIdx;
    state.head = 0;
  }

  getEntries() {
    if (this !== performanceObject) {
      throw new TypeErrorCtor('Illegal invocation');
    }
    const state = getTimingScopeState(false);
    if (state === undefined || state.entries.length <= state.head) {
      return [];
    }
    const out = [];
    const entries = state.entries;
    for (let i = state.head; i < entries.length; i += 1) {
      if (entries[i] !== undefined) {
        fnCall.call(IntrinsicArrayPush, out, entries[i]);
      }
    }
    return fnCall.call(
      IntrinsicArraySort,
      out,
      (a, b) => readEntryFields(a).startTime - readEntryFields(b).startTime,
    );
  }

  getEntriesByType(type) {
    if (this !== performanceObject) {
      throw new TypeErrorCtor('Illegal invocation');
    }
    if (arguments.length === 0) {
      throw new TypeErrorCtor(
        "Failed to execute 'getEntriesByType' on 'Performance': 1 argument required, but only 0 present.",
      );
    }
    const targetType = StringCtor(type);
    const state = getTimingScopeState(false);
    if (state === undefined || state.entries.length <= state.head) {
      return [];
    }
    const filtered = [];
    const entries = state.entries;
    for (let i = state.head; i < entries.length; i += 1) {
      const entry = entries[i];
      if (entry !== undefined && readEntryFields(entry).entryType === targetType) {
        fnCall.call(IntrinsicArrayPush, filtered, entry);
      }
    }
    return fnCall.call(
      IntrinsicArraySort,
      filtered,
      (a, b) => readEntryFields(a).startTime - readEntryFields(b).startTime,
    );
  }

  getEntriesByName(name, type = undefined) {
    if (this !== performanceObject) {
      throw new TypeErrorCtor('Illegal invocation');
    }
    if (arguments.length === 0) {
      throw new TypeErrorCtor(
        "Failed to execute 'getEntriesByName' on 'Performance': 1 argument required, but only 0 present.",
      );
    }
    const targetName = StringCtor(name);
    const targetType = type === undefined ? undefined : StringCtor(type);
    const state = getTimingScopeState(false);
    if (state === undefined || state.entries.length <= state.head) {
      return [];
    }
    const filtered = [];
    const entries = state.entries;
    for (let i = state.head; i < entries.length; i += 1) {
      const entry = entries[i];
      if (entry === undefined) continue;
      const fields = readEntryFields(entry);
      if (
        fields.name === targetName &&
        (targetType === undefined || fields.entryType === targetType)
      ) {
        fnCall.call(IntrinsicArrayPush, filtered, entry);
      }
    }
    return fnCall.call(
      IntrinsicArraySort,
      filtered,
      (a, b) => readEntryFields(a).startTime - readEntryFields(b).startTime,
    );
  }

  toJSON() {
    return {
      timeOrigin: this.timeOrigin,
    };
  }
}

objectDefineProperty(Performance.prototype, symToStringTag, {
  configurable: true,
  enumerable: false,
  writable: false,
  value: 'Performance',
});
objectSetPrototypeOf(Performance.prototype, EventTarget.prototype);
performanceObject = objectFreeze(objectCreate(Performance.prototype));
EventTarget.prototype.__init.call(performanceObject);
objectDefineProperties(globalThis, {
  Performance: {
    configurable: true,
    writable: true,
    value: Performance,
  },
  PerformanceEntry: {
    configurable: true,
    writable: true,
    value: PerformanceEntry,
  },
  PerformanceMark: {
    configurable: true,
    writable: true,
    value: PerformanceMark,
  },
  PerformanceMeasure: {
    configurable: true,
    writable: true,
    value: PerformanceMeasure,
  },
  performance: {
    configurable: true,
    enumerable: true,
    writable: true,
    value: performanceObject,
  },
});

export {
  getTimingScopeState,
  clearUserTimingScope,
  setTimingObserverDisconnector,
  readEntryFields,
  nativePerformance,
};
