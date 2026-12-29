// workerlet node:console and global Console implementation (PROTO-ISO-01).

export function createConsoleFactory(P, native, processObj, fallbackConsole) {
  const {
    Map: MapCtor,
    Set: SetCtor,
    WeakMap: WeakMapCtor,
    Error: ErrorCtor,
    TypeError: TypeErrorCtor,
    RangeError: RangeErrorCtor,
    Symbol: SymbolCtor,
    objectCreate,
    objectDefineProperty,
    objectGetPrototypeOf,
    objectKeys,
    objectHasOwn,
    arrayIsArray,
    arrayPush,
    arrayJoin,
    arraySlice,
    stringSlice,
    stringSplit,
    stringRepeat,
    stringReplace,
    stringCharCodeAt,
    stringCodePointAt,
    stringIndexOf,
    reflectApply,
    mapGet,
    mapSet,
    mapHas,
    mapDelete,
    weakMapGet,
    weakMapSet,
    createNodeError,
    invalidArgType,
    performance,
  } = P;

  let cachedUtil = null;
  function getUtil() {
    if (!cachedUtil) {
      cachedUtil = native.getBuiltinModule('node:util') || null;
    }
    return cachedUtil;
  }

  function isStackOverflowError(err) {
    return (
      err instanceof RangeErrorCtor &&
      typeof err.message === 'string' &&
      (stringIndexOf(err.message, 'stack') !== -1 || stringIndexOf(err.message, 'recursion') !== -1)
    );
  }

  const consoleErrorState = new WeakMapCtor();

  function writeConsoleStream(stream, data, ignoreErrors) {
    if (!ignoreErrors) {
      stream.write(data);
      return;
    }
    const hasEmitter = typeof stream.on === 'function' && typeof stream.off === 'function';
    if (!hasEmitter) {
      try {
        stream.write(data);
      } catch (err) {
        if (isStackOverflowError(err)) throw err;
      }
      return;
    }
    let entry = weakMapGet(consoleErrorState, stream);
    if (!entry) {
      entry = { pending: 0, listener: () => {}, attached: false, cleanupQueued: false, done: null };
      entry.done = () => {
        if (entry.pending > 0) entry.pending--;
        if (entry.pending === 0 && !entry.cleanupQueued) {
          entry.cleanupQueued = true;
          native.enqueueNextTick(() => {
            native.enqueueNextTick(() => {
              entry.cleanupQueued = false;
              if (entry.pending === 0 && entry.attached) {
                entry.attached = false;
                try {
                  stream.off('error', entry.listener);
                } catch {
                  // ignore cleanup failures
                }
              }
            });
          });
        }
      };
      weakMapSet(consoleErrorState, stream, entry);
    }
    if (!entry.attached) {
      entry.attached = true;
      stream.on('error', entry.listener);
    }
    entry.pending++;
    const isNodeWritable = Boolean(stream._writableState);
    try {
      if (isNodeWritable) {
        // Reuse the same callback function identity per stream so Writable's
        // afterWriteTickInfo coalesces synchronous writes into a single TickObject.
        stream.write(data, entry.done);
      } else {
        stream.write(data);
        entry.done();
      }
    } catch (err) {
      entry.done();
      if (isStackOverflowError(err)) throw err;
    }
  }

  function isFullWidthCodePoint(cp) {
    if (cp < 0x1100) return false;
    return (
      (cp >= 0x1100 && cp <= 0x115f) ||
      cp === 0x2329 ||
      cp === 0x232a ||
      (cp >= 0x2e80 && cp <= 0x3247 && cp !== 0x303f) ||
      (cp >= 0x3250 && cp <= 0x4dbf) ||
      (cp >= 0x4e00 && cp <= 0xa4c6) ||
      (cp >= 0xa960 && cp <= 0xa97c) ||
      (cp >= 0xac00 && cp <= 0xd7a3) ||
      (cp >= 0xf900 && cp <= 0xfaff) ||
      (cp >= 0xfe10 && cp <= 0xfe19) ||
      (cp >= 0xfe30 && cp <= 0xfe6b) ||
      (cp >= 0xff01 && cp <= 0xff60) ||
      (cp >= 0xffe0 && cp <= 0xffe6) ||
      (cp >= 0x1b000 && cp <= 0x1b001) ||
      (cp >= 0x1f200 && cp <= 0x1f251) ||
      (cp >= 0x20000 && cp <= 0x3fffd)
    );
  }

  const ANSI_STRIP_RE = /\u001b\[[0-9;]*m/g;
  function getStringDisplayWidth(str) {
    const clean = stringReplace(str, ANSI_STRIP_RE, '');
    let width = 0;
    for (let i = 0; i < clean.length; i++) {
      const cp = stringCodePointAt(clean, i);
      if (cp > 0xffff) i++;
      width += isFullWidthCodePoint(cp) ? 2 : 1;
    }
    return width;
  }

  function renderCliTable(head, columns) {
    const rows = [];
    const columnWidths = [];
    for (let i = 0; i < head.length; i++) {
      let w = getStringDisplayWidth(head[i]);
      const col = columns[i];
      for (let r = 0; r < col.length; r++) {
        const cw = getStringDisplayWidth(col[r]);
        if (cw > w) w = cw;
      }
      arrayPush(columnWidths, w);
    }

    const topParts = [];
    const midParts = [];
    const botParts = [];
    const headParts = [];
    for (let i = 0; i < head.length; i++) {
      const w = columnWidths[i];
      const bar = stringRepeat('─', w + 2);
      arrayPush(topParts, bar);
      arrayPush(midParts, bar);
      arrayPush(botParts, bar);
      const pad = w - getStringDisplayWidth(head[i]);
      arrayPush(headParts, ` ${head[i]}${stringRepeat(' ', pad)} `);
    }
    arrayPush(rows, `┌${arrayJoin(topParts, '┬')}┐`);
    arrayPush(rows, `│${arrayJoin(headParts, '│')}│`);
    arrayPush(rows, `├${arrayJoin(midParts, '┼')}┤`);

    const numRows = columns.length > 0 ? columns[0].length : 0;
    for (let r = 0; r < numRows; r++) {
      const cellParts = [];
      for (let c = 0; c < head.length; c++) {
        const cell = columns[c][r];
        const pad = columnWidths[c] - getStringDisplayWidth(cell);
        arrayPush(cellParts, ` ${cell}${stringRepeat(' ', pad)} `);
      }
      arrayPush(rows, `│${arrayJoin(cellParts, '│')}│`);
    }
    arrayPush(rows, `└${arrayJoin(botParts, '┴')}┘`);
    return `${arrayJoin(rows, '\n')}\n`;
  }

  function resolveStreamInspectOptions(consoleInst, stream, extraOpts) {
    const colorMode = consoleInst._colorMode;
    let base = consoleInst._inspectOptions;
    if (base instanceof MapCtor) {
      base = mapGet(base, stream);
    }
    const merged = objectCreate(null);
    if (base && typeof base === 'object') {
      const keys = objectKeys(base);
      for (let i = 0; i < keys.length; i++) {
        merged[keys[i]] = base[keys[i]];
      }
    }
    if (merged.colors === undefined) {
      if (colorMode === true) merged.colors = true;
      else if (colorMode === false) merged.colors = false;
      else merged.colors = Boolean(stream && stream.isTTY);
    }
    if (extraOpts && typeof extraOpts === 'object') {
      const keys = objectKeys(extraOpts);
      for (let i = 0; i < keys.length; i++) {
        merged[keys[i]] = extraOpts[keys[i]];
      }
    }
    return merged;
  }

  function formatWithConsoleOpts(consoleInst, stream, args) {
    const util = getUtil();
    const opts = resolveStreamInspectOptions(consoleInst, stream, null);
    let str;
    if (util && typeof util.formatWithOptions === 'function') {
      str = reflectApply(util.formatWithOptions, undefined, P.arrayConcat([opts], args));
    } else if (util && typeof util.format === 'function') {
      str = reflectApply(util.format, undefined, args);
    } else {
      const parts = [];
      for (let i = 0; i < args.length; i++) {
        const a = args[i];
        arrayPush(parts, typeof a === 'string' ? a : P.String(a));
      }
      str = arrayJoin(parts, ' ');
    }
    if (consoleInst._groupIndent.length > 0) {
      const indent = consoleInst._groupIndent;
      str = `${indent}${stringReplace(str, /\n/g, `\n${indent}`)}`;
    }
    return `${str}\n`;
  }

  function inspectForTable(val, consoleInst, stream) {
    const util = getUtil();
    const opts = resolveStreamInspectOptions(consoleInst, stream, {
      depth: 1,
      maxArrayLength: 3,
      breakLength: Infinity,
    });
    if (util && typeof util.inspect === 'function') {
      return util.inspect(val, opts);
    }
    return P.String(val);
  }

  function inspectPropertyValue(val, consoleInst, stream, depth) {
    const util = getUtil();
    const opts = resolveStreamInspectOptions(consoleInst, stream, {
      depth: depth !== undefined ? depth : 0,
      maxArrayLength: 3,
      breakLength: Infinity,
    });
    if (util && typeof util.inspect === 'function') {
      return util.inspect(val, opts);
    }
    return P.String(val);
  }

  function coerceLabel(label) {
    if (label === undefined) return 'default';
    if (typeof label === 'symbol') {
      throw new TypeErrorCtor('Cannot convert a Symbol value to a string');
    }
    return `${label}`;
  }

  const METHOD_NAMES = [
    'log',
    'warn',
    'dir',
    'time',
    'timeEnd',
    'timeLog',
    'trace',
    'assert',
    'clear',
    'count',
    'countReset',
    'group',
    'groupEnd',
    'table',
    'debug',
    'info',
    'dirxml',
    'error',
    'groupCollapsed',
  ];

  function Console(options, stderr, ignoreErrors = true) {
    if (!(this instanceof Console)) {
      return new Console(options, stderr, ignoreErrors);
    }
    let stdout;
    let colorMode = 'auto';
    let inspectOptions;
    let groupIndentation = 2;

    if (options && typeof options === 'object' && typeof options.write !== 'function') {
      stdout = P.getOpt(options, 'stdout');
      stderr = P.getOpt(options, 'stderr');
      const optIgnore = P.getOpt(options, 'ignoreErrors');
      ignoreErrors = optIgnore === undefined ? true : optIgnore;
      const optColor = P.getOpt(options, 'colorMode');
      colorMode = optColor === undefined ? 'auto' : optColor;
      inspectOptions = P.getOpt(options, 'inspectOptions');
      const optGroup = P.getOpt(options, 'groupIndentation');
      if (optGroup !== undefined) groupIndentation = optGroup;

      if (colorMode !== 'auto' && colorMode !== true && colorMode !== false) {
        const util = getUtil();
        const rec = util && util.inspect ? util.inspect(colorMode) : P.String(colorMode);
        throw createNodeError(
          'ERR_INVALID_ARG_VALUE',
          `The argument 'colorMode' must be one of: 'auto', true, false. Received ${rec}`,
          TypeErrorCtor,
        );
      }
      if (inspectOptions !== undefined) {
        if (inspectOptions === null || typeof inspectOptions !== 'object') {
          throw createNodeError(
            'ERR_INVALID_ARG_TYPE',
            `The "options.inspectOptions" property must be of type object.${P.formatReceived(inspectOptions)}`,
            TypeErrorCtor,
          );
        }
        if (optColor !== undefined && !(inspectOptions instanceof MapCtor)) {
          if (P.getOpt(inspectOptions, 'colors') !== undefined) {
            throw createNodeError(
              'ERR_INCOMPATIBLE_OPTION_PAIR',
              'Option "options.inspectOptions.color" cannot be used in combination with option "colorMode"',
              TypeErrorCtor,
            );
          }
        }
      }
    } else {
      stdout = options;
    }

    if (!stdout || typeof stdout.write !== 'function') {
      throw createNodeError(
        'ERR_CONSOLE_WRITABLE_STREAM',
        'Console expects a writable stream instance for stdout',
        TypeErrorCtor,
      );
    }
    if (stderr !== undefined && (!stderr || typeof stderr.write !== 'function')) {
      throw createNodeError(
        'ERR_CONSOLE_WRITABLE_STREAM',
        'Console expects a writable stream instance for stderr',
        TypeErrorCtor,
      );
    }

    this._stdout = stdout;
    this._stderr = stderr || stdout;
    this._ignoreErrors = Boolean(ignoreErrors);
    this._colorMode = colorMode;
    this._inspectOptions = inspectOptions;
    this._groupIndentation = groupIndentation;
    this._groupIndent = '';
    this._times = new MapCtor();
    this._counts = new MapCtor();

    // Bind every prototype method onto this instance as a non-constructable
    // function preserving subclass overrides and exact .name.
    for (let i = 0; i < METHOD_NAMES.length; i++) {
      const name = METHOD_NAMES[i];
      const impl = this[name];
      if (typeof impl === 'function') {
        const bound = (...args) => reflectApply(impl, this, args);
        objectDefineProperty(bound, 'name', {
          value: name,
          writable: false,
          enumerable: false,
          configurable: true,
        });
        this[name] = bound;
      }
    }
  }

  function defineProtoMethod(name, fn) {
    objectDefineProperty(fn, 'name', {
      value: name,
      writable: false,
      enumerable: false,
      configurable: true,
    });
    Console.prototype[name] = fn;
  }

  defineProtoMethod('log', function log(...args) {
    writeConsoleStream(
      this._stdout,
      formatWithConsoleOpts(this, this._stdout, args),
      this._ignoreErrors,
    );
  });
  defineProtoMethod('info', Console.prototype.log);
  defineProtoMethod('debug', Console.prototype.log);
  defineProtoMethod('dirxml', Console.prototype.log);

  defineProtoMethod('warn', function warn(...args) {
    writeConsoleStream(
      this._stderr,
      formatWithConsoleOpts(this, this._stderr, args),
      this._ignoreErrors,
    );
  });
  defineProtoMethod('error', Console.prototype.warn);

  defineProtoMethod('dir', function dir(object, options) {
    const util = getUtil();
    const opts = resolveStreamInspectOptions(this, this._stdout, {
      customInspect: false,
      ...(options && typeof options === 'object' ? options : null),
    });
    const out = util && util.inspect ? util.inspect(object, opts) : P.String(object);
    writeConsoleStream(this._stdout, `${out}\n`, this._ignoreErrors);
  });

  defineProtoMethod('trace', function trace(...args) {
    const err = { name: 'Trace', message: '' };
    const util = getUtil();
    if (args.length > 0 && util && util.formatWithOptions) {
      err.message = reflectApply(
        util.formatWithOptions,
        undefined,
        P.arrayConcat([resolveStreamInspectOptions(this, this._stderr, null)], args),
      );
    }
    const raw = new ErrorCtor().stack || '';
    const line = err.message ? `Trace: ${err.message}\n${raw}` : `Trace\n${raw}`;
    writeConsoleStream(this._stderr, `${line}\n`, this._ignoreErrors);
  });

  defineProtoMethod('assert', function assert(expression, ...args) {
    if (!expression) {
      const msg =
        args.length > 0
          ? `Assertion failed: ${formatWithConsoleOpts(this, this._stderr, args)}`
          : 'Assertion failed\n';
      writeConsoleStream(this._stderr, msg, this._ignoreErrors);
    }
  });

  defineProtoMethod('clear', function clear() {
    if (this._stdout && this._stdout.isTTY && processObj.env.TERM !== 'dumb') {
      writeConsoleStream(this._stdout, '\u001b[1;1H\u001b[0J', this._ignoreErrors);
    }
  });

  defineProtoMethod('count', function count(label) {
    const key = coerceLabel(label);
    const next = (mapGet(this._counts, key) || 0) + 1;
    mapSet(this._counts, key, next);
    this.log(`${key}: ${next}`);
  });

  defineProtoMethod('countReset', function countReset(label) {
    const key = coerceLabel(label);
    if (!mapHas(this._counts, key)) {
      this.warn(`Count for '${key}' does not exist`);
      return;
    }
    mapDelete(this._counts, key);
  });

  defineProtoMethod('group', function group(...args) {
    if (args.length > 0) this.log(...args);
    this._groupIndent += stringRepeat(' ', this._groupIndentation);
  });
  defineProtoMethod('groupCollapsed', Console.prototype.group);

  defineProtoMethod('groupEnd', function groupEnd() {
    this._groupIndent = stringSlice(
      this._groupIndent,
      0,
      P.mathMax(0, this._groupIndent.length - this._groupIndentation),
    );
  });

  defineProtoMethod('time', function time(label) {
    const key = coerceLabel(label);
    if (mapHas(this._times, key)) {
      processObj.emitWarning(`Label '${key}' already exists for console.time()`);
      return;
    }
    mapSet(this._times, key, performance.now());
  });

  defineProtoMethod('timeLog', function timeLog(label, ...args) {
    const key = coerceLabel(label);
    const start = mapGet(this._times, key);
    if (start === undefined) {
      processObj.emitWarning(`No such label '${key}' for console.timeLog()`);
      return;
    }
    const elapsed = (performance.now() - start).toFixed(3);
    if (args.length > 0) this.log(`${key}: ${elapsed}ms`, ...args);
    else this.log(`${key}: ${elapsed}ms`);
  });

  defineProtoMethod('timeEnd', function timeEnd(label) {
    const key = coerceLabel(label);
    const start = mapGet(this._times, key);
    if (start === undefined) {
      processObj.emitWarning(`No such label '${key}' for console.timeEnd()`);
      return;
    }
    mapDelete(this._times, key);
    const elapsed = (performance.now() - start).toFixed(3);
    this.log(`${key}: ${elapsed}ms`);
  });

  defineProtoMethod('table', function table(tabularData, properties) {
    if (properties !== undefined && !arrayIsArray(properties)) {
      throw invalidArgType('properties', 'Array', properties);
    }
    if (typeof tabularData === 'string') {
      this.log(tabularData);
      return;
    }
    if (tabularData === null || typeof tabularData !== 'object') {
      const text = inspectForTable(tabularData, this, this._stdout);
      writeConsoleStream(this._stdout, `${text}\n`, this._ignoreErrors);
      return;
    }

    const util = getUtil();
    const types = util && util.types;
    const final = (k, v) =>
      writeConsoleStream(this._stdout, renderCliTable(k, v), this._ignoreErrors);

    const inspectKey = (v) => inspectPropertyValue(v, this, this._stdout);
    const inspectVal = (v) => inspectPropertyValue(v, this, this._stdout);

    if (types && types.isMap(tabularData)) {
      const indices = [];
      const keys = [];
      const values = [];
      let i = 0;
      for (const [k, v] of tabularData) {
        arrayPush(indices, P.String(i++));
        arrayPush(keys, inspectKey(k));
        arrayPush(values, inspectVal(v));
      }
      return final(['(iteration index)', 'Key', 'Values'], [indices, keys, values]);
    }
    if (types && types.isSet(tabularData)) {
      const indices = [];
      const values = [];
      let i = 0;
      for (const v of tabularData) {
        arrayPush(indices, P.String(i++));
        arrayPush(values, inspectVal(v));
      }
      return final(['(iteration index)', 'Values'], [indices, values]);
    }

    // Check Map Iterator / Set Iterator
    const tag = P.objectToString(tabularData);
    if (tag === '[object Map Iterator]' || tag === '[object Set Iterator]') {
      const items = [];
      for (const item of tabularData) arrayPush(items, item);
      const isMapEntries =
        tag === '[object Map Iterator]' &&
        items.length > 0 &&
        arrayIsArray(items[0]) &&
        items[0].length === 2;
      if (isMapEntries) {
        const indices = [];
        const keys = [];
        const values = [];
        for (let i = 0; i < items.length; i++) {
          arrayPush(indices, P.String(i));
          arrayPush(keys, inspectKey(items[i][0]));
          arrayPush(values, inspectVal(items[i][1]));
        }
        return final(['(iteration index)', 'Key', 'Values'], [indices, keys, values]);
      }
      const indices = [];
      const values = [];
      for (let i = 0; i < items.length; i++) {
        arrayPush(indices, P.String(i));
        arrayPush(values, inspectVal(items[i]));
      }
      return final(['(iteration index)', 'Values'], [indices, values]);
    }

    const keys = [];
    const values = [];
    const map = objectCreate(null);
    let hasPrimitives = false;

    const isTyped = types && types.isTypedArray(tabularData);
    const isArr = arrayIsArray(tabularData) || isTyped;
    const rowKeys = isArr ? null : objectKeys(tabularData);
    const rowCount = isArr ? tabularData.length : rowKeys.length;

    for (let i = 0; i < rowCount; i++) {
      const key = isArr ? P.String(i) : rowKeys[i];
      const item = tabularData[isArr ? i : key];
      arrayPush(keys, key);
      const primitive =
        item === null ||
        (typeof item !== 'function' && typeof item !== 'object') ||
        (properties === undefined && types && (types.isDate(item) || types.isRegExp(item)));
      if (properties === undefined && primitive) {
        hasPrimitives = true;
        values[i] = inspectVal(item);
      } else {
        const itemKeys =
          properties !== undefined
            ? properties
            : item !== null && typeof item === 'object'
              ? objectKeys(item)
              : [];
        for (let j = 0; j < itemKeys.length; j++) {
          const propKey = P.String(itemKeys[j]);
          if (map[propKey] === undefined) map[propKey] = [];
          if (item !== null && typeof item === 'object' && objectHasOwn(item, propKey)) {
            map[propKey][i] = inspectPropertyValue(item[propKey], this, this._stdout, -1);
          }
        }
      }
    }

    const header = ['(index)'];
    const cols = [keys];
    const mapKeys = objectKeys(map);
    for (let i = 0; i < mapKeys.length; i++) {
      const k = mapKeys[i];
      const col = map[k];
      const normalized = [];
      for (let r = 0; r < rowCount; r++) {
        arrayPush(normalized, col[r] === undefined ? '' : col[r]);
      }
      arrayPush(header, k);
      arrayPush(cols, normalized);
    }
    if (hasPrimitives) {
      const primCol = [];
      for (let r = 0; r < rowCount; r++) {
        arrayPush(primCol, values[r] === undefined ? '' : values[r]);
      }
      arrayPush(header, 'Values');
      arrayPush(cols, primCol);
    }
    return final(header, cols);
  });

  const globalConsoleInst = new Console({
    stdout: processObj.stdout,
    stderr: processObj.stderr,
    ignoreErrors: true,
  });
  // PR32-P1-8: Isolate globalThis.console mutable state per RequestToken generation.
  function getConsoleBag(create) {
    const bag = native.getRequestBag(create);
    if (!bag) return null;
    if (!bag.consoleState) {
      if (!create) return null;
      bag.consoleState = {
        groupIndent: '',
        times: new MapCtor(),
        counts: new MapCtor(),
      };
    }
    return bag.consoleState;
  }
  const fallbackConsoleTimes = new MapCtor();
  const fallbackConsoleCounts = new MapCtor();
  objectDefineProperty(globalConsoleInst, '_groupIndent', {
    configurable: true,
    enumerable: false,
    get() {
      const cs = getConsoleBag(false);
      return cs ? cs.groupIndent : '';
    },
    set(v) {
      const cs = getConsoleBag(true);
      if (cs) cs.groupIndent = P.String(v);
    },
  });
  objectDefineProperty(globalConsoleInst, '_times', {
    configurable: true,
    enumerable: false,
    get() {
      const cs = getConsoleBag(true);
      return cs ? cs.times : fallbackConsoleTimes;
    },
  });
  objectDefineProperty(globalConsoleInst, '_counts', {
    configurable: true,
    enumerable: false,
    get() {
      const cs = getConsoleBag(true);
      return cs ? cs.counts : fallbackConsoleCounts;
    },
  });
  globalConsoleInst.Console = Console;

  return { Console, globalConsoleInst };
}
