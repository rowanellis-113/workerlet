// WHATWG Console implementation with per-request timing/count/group isolation (R-05).

import core from 'tjs:internal/core';
import { getTimingScopeState, nativePerformance } from './performance.js';
import { runtimeIntrinsics } from './runtime-intrinsics.js';

const {
  Object: ObjectCtor,
  Error: ErrorCtor,
  TypeError: TypeErrorCtor,
  Date: DateCtor,
  RegExp: RegExpCtor,
  Map: IntrinsicMap,
  Set: IntrinsicSet,
  WeakSet: IntrinsicWeakSet,
  String: StringCtor,
  Number: NumberCtor,
  symbolToString: consoleSymbolToString,
  dateValueOf: consoleDateValueOf,
  dateToISOString: consoleDateToISOString,
  regExpToString: consoleRegExpToString,
  arrayBufferIsView,
  arrayBufferByteLengthGet: consoleArrayBufferByteLengthGet,
  mapGet: timingMapGet,
  mapSet: timingMapSet,
  mapHas: timingMapHas,
  mapDelete: timingMapDelete,
  mapKeys: timingMapKeys,
  mapEntries: consoleMapEntries,
  mapSizeGet: timingMapSizeGet,
  setValues: consoleSetValues,
  setSizeGet: consoleSetSizeGet,
  weakSetHas,
  weakSetAdd,
  weakSetDelete,
  objectCreate,
  objectDefineProperty,
  objectKeys: consoleObjectKeys,
  objectIs: consoleObjectIs,
  arrayIsArray: consoleArrayIsArray,
  arrayPush: consoleArrayPush,
  numberIsNaN,
  numberParseInt: consoleParseInt,
  numberParseFloat: consoleParseFloat,
  mathMin,
  stringRepeat: IntrinsicStringRepeat,
  symToStringTag,
  fnCall,
} = runtimeIntrinsics;

const consoleIsNativeArrayBuffer = core.isArrayBuffer;
const MAX_CONSOLE_GROUP_DEPTH = 64;
const MAX_CONSOLE_SCOPE_KEYS = 1024;
const consoleMaxDepth = 4;
const consoleMaxItems = 64;

const joinConsoleParts = (parts, sep) => {
  let out = '';
  for (let i = 0; i < parts.length; i += 1) {
    if (i > 0) out += sep;
    out += parts[i];
  }
  return out;
};

const safeConsoleToString = (val) => {
  if (typeof val === 'symbol') {
    return fnCall.call(consoleSymbolToString, val);
  }
  try {
    return StringCtor(val);
  } catch {
    return '[Unprintable]';
  }
};

const safeConsoleErrorLabel = (err) => {
  try {
    const name = err?.name;
    return name ? safeConsoleToString(name) : 'Error';
  } catch {
    return 'Error';
  }
};

const consoleErrorField = (error, key, fallback) => {
  try {
    const field = error[key];
    return field === undefined ? fallback : safeConsoleToString(field);
  } catch (err) {
    return `[Thrown: ${safeConsoleErrorLabel(err)}]`;
  }
};

// A throwing getter should only replace its own field in the log.
const formatConsoleProperty = (value, key, seen, depth) => {
  try {
    if (typeof key === 'number' && !(key in value)) return '<empty>';
    return formatConsoleObject(value[key], seen, depth + 1);
  } catch (err) {
    return `[Thrown: ${safeConsoleErrorLabel(err)}]`;
  }
};

const formatConsoleObject = (value, seen, depth) => {
  if (typeof value === 'string') {
    return depth === 0 ? value : JSON.stringify(value);
  }
  if (typeof value === 'symbol') {
    return fnCall.call(consoleSymbolToString, value);
  }
  if (typeof value === 'bigint') {
    return `${value}n`;
  }
  if (typeof value === 'undefined') {
    return 'undefined';
  }
  if (typeof value === 'function') {
    let fnName = '';
    try {
      const rawName = value.name;
      fnName = rawName ? safeConsoleToString(rawName) : '';
    } catch {
      fnName = '';
    }
    return `[Function: ${fnName || '(anonymous)'}]`;
  }
  if (typeof value === 'number') {
    return consoleObjectIs(value, -0) ? '-0' : StringCtor(value);
  }
  if (value === null || typeof value !== 'object') {
    return safeConsoleToString(value);
  }
  if (fnCall.call(weakSetHas, seen, value)) {
    return '[Circular]';
  }
  try {
    if (value instanceof ErrorCtor) {
      let stack = '';
      try {
        stack = value.stack;
      } catch {
        stack = '';
      }
      if (stack) {
        return safeConsoleToString(stack);
      }
      const errName = consoleErrorField(value, 'name', 'Error');
      const errMsg = consoleErrorField(value, 'message', '');
      return errMsg ? `${errName}: ${errMsg}` : errName;
    }
  } catch {
    // Fall through to generic object formatting if instanceof trap throws.
  }
  try {
    if (value instanceof DateCtor) {
      const t = fnCall.call(consoleDateValueOf, value);
      return numberIsNaN(t) ? 'Invalid Date' : fnCall.call(consoleDateToISOString, value);
    }
  } catch {
    // Object.create(Date.prototype) lacks [[DateValue]]; format as ordinary object.
  }
  try {
    if (value instanceof RegExpCtor) {
      return fnCall.call(consoleRegExpToString, value);
    }
  } catch {
    // Throwing RegExp subclass/prototype getters fall back to ordinary object formatting.
  }
  if (arrayBufferIsView(value)) {
    try {
      const rawTag = value[symToStringTag] || value.constructor?.name;
      const tag = rawTag ? safeConsoleToString(rawTag) : 'ArrayBufferView';
      if (typeof value.length === 'number') {
        const cap = mathMin(value.length, 32);
        const items = [];
        for (let i = 0; i < cap; i += 1) {
          fnCall.call(consoleArrayPush, items, safeConsoleToString(value[i]));
        }
        if (value.length > cap) {
          fnCall.call(consoleArrayPush, items, `... ${value.length - cap} more`);
        }
        return `${tag}(${value.length}) [${joinConsoleParts(items, ', ')}]`;
      }
      return `${tag}(${value.byteLength})`;
    } catch (err) {
      return `[ArrayBufferView: Thrown ${safeConsoleErrorLabel(err)}]`;
    }
  }
  if (consoleIsNativeArrayBuffer(value)) {
    try {
      return `ArrayBuffer(${fnCall.call(consoleArrayBufferByteLengthGet, value)})`;
    } catch (err) {
      return `[ArrayBuffer: Thrown ${safeConsoleErrorLabel(err)}]`;
    }
  }
  let isArr = false;
  try {
    isArr = consoleArrayIsArray(value);
  } catch (err) {
    return `[Proxy: Thrown ${safeConsoleErrorLabel(err)}]`;
  }
  if (depth >= consoleMaxDepth) {
    return isArr ? '[Array]' : '[Object]';
  }

  fnCall.call(weakSetAdd, seen, value);
  try {
    if (isArr) {
      const len = NumberCtor(value.length) || 0;
      const cap = mathMin(len, consoleMaxItems);
      const parts = [];
      for (let i = 0; i < cap; i += 1) {
        fnCall.call(consoleArrayPush, parts, formatConsoleProperty(value, i, seen, depth));
      }
      if (len > cap) {
        fnCall.call(consoleArrayPush, parts, `... ${len - cap} more`);
      }
      return `[${joinConsoleParts(parts, ', ')}]`;
    }
    try {
      if (value instanceof IntrinsicMap) {
        const iter = fnCall.call(consoleMapEntries, value);
        const size = fnCall.call(timingMapSizeGet, value);
        const parts = [];
        let count = 0;
        for (const [k, v] of iter) {
          if (count >= consoleMaxItems) {
            fnCall.call(consoleArrayPush, parts, `... ${size - count} more`);
            break;
          }
          fnCall.call(
            consoleArrayPush,
            parts,
            `${formatConsoleObject(k, seen, depth + 1)} => ${formatConsoleObject(v, seen, depth + 1)}`,
          );
          count += 1;
        }
        return `Map(${size}) {${parts.length ? ` ${joinConsoleParts(parts, ', ')} ` : ''}}`;
      }
    } catch {
      // Object.create(Map.prototype) lacks [[MapData]]; fall through to ordinary object.
    }
    try {
      if (value instanceof IntrinsicSet) {
        const iter = fnCall.call(consoleSetValues, value);
        const size = fnCall.call(consoleSetSizeGet, value);
        const parts = [];
        let count = 0;
        for (const v of iter) {
          if (count >= consoleMaxItems) {
            fnCall.call(consoleArrayPush, parts, `... ${size - count} more`);
            break;
          }
          fnCall.call(consoleArrayPush, parts, formatConsoleObject(v, seen, depth + 1));
          count += 1;
        }
        return `Set(${size}) {${parts.length ? ` ${joinConsoleParts(parts, ', ')} ` : ''}}`;
      }
    } catch {
      // Object.create(Set.prototype) lacks [[SetData]]; fall through to ordinary object.
    }

    let keys;
    try {
      keys = consoleObjectKeys(value);
    } catch (err) {
      return `{ [Thrown: ${safeConsoleErrorLabel(err)}] }`;
    }
    const cap = mathMin(keys.length, consoleMaxItems);
    const parts = [];
    for (let i = 0; i < cap; i += 1) {
      const key = keys[i];
      const rendered = formatConsoleProperty(value, key, seen, depth);
      fnCall.call(consoleArrayPush, parts, `${JSON.stringify(key)}: ${rendered}`);
    }
    if (keys.length > cap) {
      fnCall.call(consoleArrayPush, parts, `... ${keys.length - cap} more`);
    }
    let ctorName = '';
    try {
      const rawCtorName = value.constructor?.name;
      if (typeof rawCtorName === 'string') {
        ctorName = rawCtorName;
      } else if (rawCtorName) {
        ctorName = safeConsoleToString(rawCtorName);
      }
    } catch {
      ctorName = '';
    }
    const tagPrefix = ctorName && ctorName !== 'Object' ? `${ctorName} ` : '';
    return `${tagPrefix}{${joinConsoleParts(parts, ', ')}}`;
  } finally {
    fnCall.call(weakSetDelete, seen, value);
  }
};

const formatLogValue = (value) => {
  try {
    return formatConsoleObject(value, new IntrinsicWeakSet(), 0);
  } catch (err) {
    return `[Thrown: ${safeConsoleErrorLabel(err)}]`;
  }
};

const formatLogValues = (values, startIndex = 0) => {
  let out = '';
  for (let i = startIndex; i < values.length; i += 1) {
    if (i > startIndex) out += ' ';
    out += formatLogValue(values[i]);
  }
  return out;
};

// WHATWG Console §2.2 Formatter(args) supporting %s, %d, %i, %f, %o, %O, and %%.
const formatConsoleArgs = (args) => {
  if (args.length === 0) {
    return '';
  }
  if (args.length === 1 || typeof args[0] !== 'string') {
    return formatLogValues(args, 0);
  }
  const template = args[0];
  let argIndex = 1;
  let formatted = '';
  for (let i = 0; i < template.length; i += 1) {
    const ch = template[i];
    if (ch !== '%' || i + 1 >= template.length) {
      formatted += ch;
      continue;
    }
    const spec = template[i + 1];
    if (spec === '%') {
      formatted += '%';
      i += 1;
      continue;
    }
    if (argIndex >= args.length) {
      formatted += ch;
      continue;
    }
    if (spec === 's') {
      const current = args[argIndex++];
      formatted += safeConsoleToString(current);
      i += 1;
    } else if (spec === 'd' || spec === 'i') {
      const current = args[argIndex++];
      if (typeof current === 'symbol') {
        formatted += 'NaN';
      } else if (typeof current === 'bigint') {
        formatted += `${current}`;
      } else {
        formatted += StringCtor(consoleParseInt(safeConsoleToString(current), 10));
      }
      i += 1;
    } else if (spec === 'f') {
      const current = args[argIndex++];
      formatted +=
        typeof current === 'symbol'
          ? 'NaN'
          : StringCtor(consoleParseFloat(safeConsoleToString(current)));
      i += 1;
    } else if (spec === 'o' || spec === 'O') {
      const current = args[argIndex++];
      formatted += formatLogValue(current);
      i += 1;
    } else {
      formatted += ch;
    }
  }
  if (argIndex < args.length) {
    const rest = formatLogValues(args, argIndex);
    return formatted.length > 0 ? `${formatted} ${rest}` : rest;
  }
  return formatted;
};

const consolePrototype = objectCreate(ObjectCtor.prototype);
const consoleObject = objectCreate(consolePrototype);

const getConsoleIndent = () => {
  const state = getTimingScopeState(false);
  const depth = state !== undefined ? state.groupDepth : 0;
  return depth > 0 ? fnCall.call(IntrinsicStringRepeat, '  ', depth) : '';
};

const setBoundedScopeMapEntry = (map, key, value) => {
  if (
    !fnCall.call(timingMapHas, map, key) &&
    fnCall.call(timingMapSizeGet, map) >= MAX_CONSOLE_SCOPE_KEYS
  ) {
    const oldestKey = fnCall.call(timingMapKeys, map).next().value;
    if (oldestKey !== undefined) {
      fnCall.call(timingMapDelete, map, oldestKey);
    }
  }
  fnCall.call(timingMapSet, map, key, value);
};

const emitConsole = (level, values) => {
  const prefix = getConsoleIndent();
  core.workerletLog(level, prefix + formatConsoleArgs(values));
};

const defineConsoleMethod = (name, implementation) => {
  objectDefineProperty(consoleObject, name, {
    enumerable: true,
    configurable: true,
    writable: true,
    value: implementation,
  });
};

for (const level of ['debug', 'error', 'info', 'log', 'warn']) {
  defineConsoleMethod(level, (...values) => {
    emitConsole(level, values);
  });
}

defineConsoleMethod('assert', (condition = false, ...values) => {
  if (!condition) {
    if (values.length === 0) {
      emitConsole('error', ['Assertion failed']);
    } else if (typeof values[0] === 'string') {
      values[0] = `Assertion failed: ${values[0]}`;
      emitConsole('error', values);
    } else {
      emitConsole('error', ['Assertion failed', ...values]);
    }
  }
});
defineConsoleMethod('clear', () => {
  const state = getTimingScopeState(false);
  if (state !== undefined) {
    state.groupDepth = 0;
  }
  emitConsole('clear', []);
});
defineConsoleMethod('count', (label = 'default') => {
  label = StringCtor(label);
  const state = getTimingScopeState(true);
  let counts = state.counts;
  if (counts === null) {
    counts = new IntrinsicMap();
    state.counts = counts;
  }
  const count = (fnCall.call(timingMapGet, counts, label) ?? 0) + 1;
  setBoundedScopeMapEntry(counts, label, count);
  emitConsole('log', [`${label}: ${count}`]);
});
defineConsoleMethod('countReset', (label = 'default') => {
  label = StringCtor(label);
  const state = getTimingScopeState(false);
  const counts = state !== undefined ? state.counts : null;
  if (counts === null || !fnCall.call(timingMapDelete, counts, label)) {
    emitConsole('warn', [`countReset: No counter named ${label}`]);
  }
});
defineConsoleMethod('dir', (item, _options) => {
  const prefix = getConsoleIndent();
  core.workerletLog('log', prefix + formatLogValue(item));
});
defineConsoleMethod('dirxml', (...values) => {
  emitConsole('log', values);
});
const enterConsoleGroup = (values) => {
  if (values.length > 0) {
    emitConsole('log', values);
  }
  const state = getTimingScopeState(true);
  if (state.groupDepth < MAX_CONSOLE_GROUP_DEPTH) {
    state.groupDepth += 1;
  }
};
defineConsoleMethod('group', (...values) => {
  enterConsoleGroup(values);
});
defineConsoleMethod('groupCollapsed', (...values) => {
  enterConsoleGroup(values);
});
defineConsoleMethod('groupEnd', () => {
  const state = getTimingScopeState(false);
  if (state !== undefined && state.groupDepth > 0) {
    state.groupDepth -= 1;
  }
});
defineConsoleMethod('table', (data, properties) => {
  if (properties !== undefined && !consoleArrayIsArray(properties)) {
    throw new TypeErrorCtor('console.table properties must be an array');
  }
  const prefix = getConsoleIndent();
  core.workerletLog('log', prefix + formatLogValue(data));
});
defineConsoleMethod('time', (label = 'default') => {
  label = StringCtor(label);
  const state = getTimingScopeState(true);
  let timers = state.timers;
  if (timers === null) {
    timers = new IntrinsicMap();
    state.timers = timers;
  }
  if (fnCall.call(timingMapHas, timers, label)) {
    emitConsole('warn', [`Timer ${label} already exists`]);
    return;
  }
  setBoundedScopeMapEntry(timers, label, nativePerformance.now());
});
defineConsoleMethod('timeLog', (label = 'default', ...values) => {
  label = StringCtor(label);
  const state = getTimingScopeState(false);
  const timers = state !== undefined ? state.timers : null;
  const start = timers !== null ? fnCall.call(timingMapGet, timers, label) : undefined;
  if (start === undefined) {
    emitConsole('warn', [`timeLog: No such timer: ${label}`]);
    return;
  }
  const prefix = getConsoleIndent();
  const suffix = values.length > 0 ? ` ${formatLogValues(values, 0)}` : '';
  core.workerletLog('log', `${prefix}${label}: ${nativePerformance.now() - start}ms${suffix}`);
});
defineConsoleMethod('timeEnd', (label = 'default') => {
  label = StringCtor(label);
  const state = getTimingScopeState(false);
  const timers = state !== undefined ? state.timers : null;
  const start = timers !== null ? fnCall.call(timingMapGet, timers, label) : undefined;
  if (start === undefined) {
    emitConsole('warn', [`timeEnd: No such timer: ${label}`]);
    return;
  }
  fnCall.call(timingMapDelete, timers, label);
  emitConsole('log', [`${label}: ${nativePerformance.now() - start}ms`]);
});
defineConsoleMethod('trace', (...values) => {
  const stack = new ErrorCtor().stack;
  const formatted = formatConsoleArgs(values);
  const prefix = getConsoleIndent();
  const header = formatted.length > 0 ? `Trace: ${formatted}` : 'Trace';
  core.workerletLog('error', `${prefix}${header}\n${stack}`);
});

objectDefineProperty(consoleObject, symToStringTag, {
  configurable: true,
  enumerable: false,
  writable: false,
  value: 'console',
});

objectDefineProperty(globalThis, 'console', {
  enumerable: false,
  configurable: true,
  writable: true,
  value: consoleObject,
});

export { consoleObject };
