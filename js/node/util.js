// workerlet node:util and node:util/types implementation (PROTO-ISO-01).
// Concise ~180-line circular-safe inspect + native JS_GetClassID util/types.

export function initNodeUtilModules(P, native, globalsState) {
  const bufferModule = globalsState.bufferModule;
  const processObj = globalsState.processModule.default;
  const {
    Object: ObjectCtor,
    Error: ErrorCtor,
    TypeError: TypeErrorCtor,
    Promise: PromiseCtor,
    Set: SetCtor,
    Map: MapCtor,
    RegExp: RegExpCtor,
    Date: DateCtor,
    objectCreate,
    objectDefineProperty,
    objectKeys,
    objectGetOwnPropertySymbols,
    objectGetPrototypeOf,
    objectSetPrototypeOf,
    objectIs,
    objectHasOwn,
    objectToString,
    arrayIsArray,
    arrayPush,
    arrayJoin,
    stringCharCodeAt,
    stringSlice,
    stringReplace,
    stringToUpperCase,
    jsonStringify,
    setAdd,
    setHas,
    setDelete,
    mapSizeGet,
    mapEntries,
    setSizeGet,
    setValues,
    reflectApply,
    createNodeError,
    symCustomInspect,
    symPromisifyCustom,
  } = P;

  const { Buffer } = bufferModule;

  // ---- util/types backed by native C JS_GetClassID ----
  const types = {
    isAnyArrayBuffer: (v) => native.utilTypeCheck(v, 0),
    isArrayBuffer: (v) => native.utilTypeCheck(v, 1),
    isSharedArrayBuffer: (v) => native.utilTypeCheck(v, 2),
    isArrayBufferView: (v) => P.arrayBufferIsView(v),
    isTypedArray: (v) => native.utilTypeCheck(v, 3),
    isDataView: (v) => native.utilTypeCheck(v, 4),
    isUint8Array: (v) => native.utilTypeCheck(v, 5),
    isUint8ClampedArray: (v) => native.utilTypeCheck(v, 6),
    isInt8Array: (v) => native.utilTypeCheck(v, 7),
    isUint16Array: (v) => native.utilTypeCheck(v, 8),
    isInt16Array: (v) => native.utilTypeCheck(v, 9),
    isUint32Array: (v) => native.utilTypeCheck(v, 10),
    isInt32Array: (v) => native.utilTypeCheck(v, 11),
    isFloat32Array: (v) => native.utilTypeCheck(v, 12),
    isFloat64Array: (v) => native.utilTypeCheck(v, 13),
    isBigInt64Array: (v) => native.utilTypeCheck(v, 14),
    isBigUint64Array: (v) => native.utilTypeCheck(v, 15),
    isDate: (v) => native.utilTypeCheck(v, 16),
    isRegExp: (v) => native.utilTypeCheck(v, 17),
    isPromise: (v) => native.utilTypeCheck(v, 18),
    isMap: (v) => native.utilTypeCheck(v, 19),
    isSet: (v) => native.utilTypeCheck(v, 20),
    isWeakMap: (v) => native.utilTypeCheck(v, 21),
    isWeakSet: (v) => native.utilTypeCheck(v, 22),
    isProxy: (v) => native.utilTypeCheck(v, 23),
    isNativeError: (v) => native.utilTypeCheck(v, 24),
    isBoxedPrimitive: (v) => native.utilTypeCheck(v, 25),
    isNumberObject: (v) => native.utilTypeCheck(v, 26),
    isStringObject: (v) => native.utilTypeCheck(v, 27),
    isBooleanObject: (v) => native.utilTypeCheck(v, 28),
    isSymbolObject: (v) => native.utilTypeCheck(v, 29),
    isBigIntObject: (v) => native.utilTypeCheck(v, 30),
    isAsyncFunction: (v) =>
      typeof v === 'function' && objectToString(v) === '[object AsyncFunction]',
    isGeneratorFunction: (v) =>
      typeof v === 'function' && objectToString(v) === '[object GeneratorFunction]',
    isGeneratorObject: (v) =>
      v != null && typeof v === 'object' && objectToString(v) === '[object Generator]',
    isMapIterator: (v) =>
      v != null && typeof v === 'object' && objectToString(v) === '[object Map Iterator]',
    isSetIterator: (v) =>
      v != null && typeof v === 'object' && objectToString(v) === '[object Set Iterator]',
    isArgumentsObject: (v) =>
      v != null && typeof v === 'object' && objectToString(v) === '[object Arguments]',
    isExternal: () => false,
    isModuleNamespaceObject: (v) =>
      v != null && typeof v === 'object' && objectToString(v) === '[object Module]',
  };

  // ---- util.inspect with getters, showHidden, numericSeparator, colors, circular refs ----
  // PR32-P1-8: Per-request util.inspect.defaultOptions so mutations never leak across requests.
  const canonicalDefaultInspectOptions = {
    showHidden: false,
    depth: 2,
    colors: false,
    customInspect: true,
    showProxy: false,
    maxArrayLength: 100,
    maxStringLength: 10000,
    breakLength: 80,
    compact: 3,
    sorted: false,
    getters: false,
    numericSeparator: false,
  };
  function getDefaultInspectOptions(create) {
    const bag = native.getRequestBag(create);
    if (!bag) return canonicalDefaultInspectOptions;
    if (!bag.inspectDefaultOptions) {
      if (!create) return canonicalDefaultInspectOptions;
      bag.inspectDefaultOptions = { ...canonicalDefaultInspectOptions };
    }
    return bag.inspectDefaultOptions;
  }

  function addNumericSeparator(str) {
    if (
      str.length <= 3 ||
      P.stringIncludes(str, 'e') ||
      P.stringIncludes(str, 'E') ||
      str === 'NaN' ||
      str === 'Infinity' ||
      str === '-Infinity'
    ) {
      return str;
    }
    let sign = '';
    let body = str;
    if (body[0] === '-') {
      sign = '-';
      body = stringSlice(body, 1);
    }
    let suffix = '';
    if (body[body.length - 1] === 'n') {
      suffix = 'n';
      body = stringSlice(body, 0, -1);
    }
    const dotIdx = P.stringIndexOf(body, '.');
    const intPart = dotIdx === -1 ? body : stringSlice(body, 0, dotIdx);
    const fracPart = dotIdx === -1 ? '' : stringSlice(body, dotIdx + 1);
    let intOut = '';
    for (let i = 0; i < intPart.length; i++) {
      if (i > 0 && (intPart.length - i) % 3 === 0) intOut += '_';
      intOut += intPart[i];
    }
    let fracOut = '';
    if (fracPart.length > 0) {
      for (let i = 0; i < fracPart.length; i++) {
        if (i > 0 && i % 3 === 0) fracOut += '_';
        fracOut += fracPart[i];
      }
      return `${sign}${intOut}.${fracOut}${suffix}`;
    }
    return `${sign}${intOut}${suffix}`;
  }

  function colorize(str, style, useColors) {
    if (!useColors) return str;
    switch (style) {
      case 'boolean':
      case 'number':
      case 'bigint':
        return `\u001b[33m${str}\u001b[39m`;
      case 'undefined':
        return `\u001b[90m${str}\u001b[39m`;
      case 'symbol':
      case 'string':
        return `\u001b[32m${str}\u001b[39m`;
      case 'null':
        return `\u001b[1m${str}\u001b[22m`;
      default:
        return str;
    }
  }

  function formatNumberValue(val, opts) {
    let s = objectIs(val, -0) ? '-0' : P.String(val);
    if (opts.numericSeparator) s = addNumericSeparator(s);
    return colorize(s, 'number', opts.colors);
  }

  function formatBigIntValue(val, opts) {
    let s = `${val}n`;
    if (opts.numericSeparator) s = addNumericSeparator(s);
    return colorize(s, 'bigint', opts.colors);
  }

  // Track original constructor name for objects whose prototype is later set to null
  // (matching V8 Object::GetConstructorName() in util.inspect/util.format) without
  // invoking user getters or Proxy traps (PR32-P1-10).
  const nullProtoCtorNames = new P.WeakMap();
  const origSetPrototypeOf = ObjectCtor.setPrototypeOf;
  objectDefineProperty(ObjectCtor, 'setPrototypeOf', {
    value: function setPrototypeOf(target, proto) {
      let capturedName = null;
      if (
        proto === null &&
        target !== null &&
        typeof target === 'object' &&
        !types.isProxy(target)
      ) {
        const prevProto = objectGetPrototypeOf(target);
        if (prevProto !== null && !types.isProxy(prevProto)) {
          const ctorDesc = P.objectGetOwnPropertyDescriptor(prevProto, 'constructor');
          if (ctorDesc && 'value' in ctorDesc && typeof ctorDesc.value === 'function') {
            const nameDesc = P.objectGetOwnPropertyDescriptor(ctorDesc.value, 'name');
            if (
              nameDesc &&
              'value' in nameDesc &&
              typeof nameDesc.value === 'string' &&
              nameDesc.value.length > 0 &&
              nameDesc.value !== 'Object'
            ) {
              capturedName = nameDesc.value;
            }
          }
        }
      }
      const res = origSetPrototypeOf(target, proto);
      if (capturedName !== null) {
        P.weakMapSet(nullProtoCtorNames, target, capturedName);
      }
      return res;
    },
    writable: true,
    enumerable: false,
    configurable: true,
  });

  function getConstructorName(val) {
    const proto = objectGetPrototypeOf(val);
    if (proto === null) return null;
    try {
      const ctor = objectHasOwn(val, 'constructor') ? proto.constructor : val.constructor;
      if (typeof ctor === 'function' && ctor.name) return ctor.name;
    } catch {
      // ignore throwing constructor getter
    }
    return '';
  }

  function formatBytesHex(u8, limit) {
    const parts = [];
    const n = u8.length < limit ? u8.length : limit;
    for (let i = 0; i < n; i++) {
      const b = u8[i];
      arrayPush(parts, (b < 16 ? '0' : '') + P.numberToString(b, 16));
    }
    if (u8.length > limit) {
      const rem = u8.length - limit;
      arrayPush(parts, `... ${rem} more byte${rem === 1 ? '' : 's'}`);
    }
    return arrayJoin(parts, ' ');
  }

  function inspectValue(val, depth, opts, ctx) {
    if (val === null) return colorize('null', 'null', opts.colors);
    if (val === undefined) return colorize('undefined', 'undefined', opts.colors);
    const t = typeof val;
    if (t === 'boolean') return colorize(val ? 'true' : 'false', 'boolean', opts.colors);
    if (t === 'number') return formatNumberValue(val, opts);
    if (t === 'bigint') return formatBigIntValue(val, opts);
    if (t === 'symbol') return colorize(P.String(val), 'symbol', opts.colors);
    if (t === 'string') {
      const json = jsonStringify(val);
      const inner = P.stringSlice(json, 1, -1);
      let quoted;
      if (!P.stringIncludes(val, "'")) {
        quoted = `'${P.stringReplace(inner, /\\"/g, '"')}'`;
      } else if (!P.stringIncludes(val, '"')) {
        quoted = json;
      } else {
        quoted = `'${P.stringReplace(P.stringReplace(inner, /\\"/g, '"'), /'/g, "\\'")}'`;
      }
      return colorize(quoted, 'string', opts.colors);
    }
    if (types.isProxy(val)) {
      try {
        objectGetPrototypeOf(val);
      } catch {
        return '<Revoked Proxy>';
      }
    }
    if (t === 'function') {
      let fnName = '';
      try {
        fnName = val.name ? `: ${val.name}` : ' (anonymous)';
      } catch {
        fnName = ' (anonymous)';
      }
      const header = `[Function${fnName}]`;
      if (!opts.showHidden && objectKeys(val).length === 0) {
        return header;
      }
      if (setHas(ctx.seen, val)) {
        let id = P.mapGet(ctx.circularIds, val);
        if (id === undefined) {
          id = ++ctx.nextCircularId;
          P.mapSet(ctx.circularIds, val, id);
        }
        return `[Circular *${id}]`;
      }
      const ownNames = opts.showHidden ? P.objectGetOwnPropertyNames(val) : objectKeys(val);
      if (ownNames.length === 0) return header;
      setAdd(ctx.seen, val);
      let fnBody;
      try {
        const parts = [];
        const indent = P.stringRepeat('  ', depth + 1);
        const closeIndent = P.stringRepeat('  ', depth);
        for (let i = 0; i < ownNames.length && parts.length < 100; i++) {
          const k = ownNames[i];
          const desc = P.objectGetOwnPropertyDescriptor(val, k);
          const label = desc && !desc.enumerable ? `[${k}]` : k;
          arrayPush(parts, `${label}: ${inspectValue(val[k], depth + 1, opts, ctx)}`);
        }
        const single = `${header} { ${arrayJoin(parts, ', ')} }`;
        if (single.length > opts.breakLength || parts.length > 2) {
          fnBody = `${header} {\n${indent}${arrayJoin(parts, `,\n${indent}`)}\n${closeIndent}}`;
        } else {
          fnBody = single;
        }
      } finally {
        setDelete(ctx.seen, val);
      }
      const circId = P.mapGet(ctx.circularIds, val);
      return circId !== undefined ? `<ref *${circId}> ${fnBody}` : fnBody;
    }
    if (setHas(ctx.seen, val)) {
      let id = P.mapGet(ctx.circularIds, val);
      if (id === undefined) {
        id = ++ctx.nextCircularId;
        P.mapSet(ctx.circularIds, val, id);
      }
      return `[Circular *${id}]`;
    }
    if (
      opts.customInspect &&
      typeof val[symCustomInspect] === 'function' &&
      !(Buffer.isBuffer(val) && val[symCustomInspect] === Buffer.prototype[symCustomInspect])
    ) {
      const res = reflectApply(val[symCustomInspect], val, [opts.depth - depth, opts, inspect]);
      if (res !== val) return typeof res === 'string' ? res : inspectValue(res, depth, opts, ctx);
    }
    if (types.isDate(val)) {
      const ts = P.dateGetTime(val);
      return P.numberIsNaN(ts) ? 'Invalid Date' : P.dateToISOString(val);
    }
    if (types.isRegExp(val)) return P.regexpToString(val);
    if (val instanceof ErrorCtor || types.isNativeError(val)) {
      if (typeof val.stack === 'string' && val.stack.length > 0) return val.stack;
      const eName = val.name || 'Error';
      const eMsg = val.message ? `: ${val.message}` : '';
      return `[${eName}${eMsg}]`;
    }
    if (types.isAnyArrayBuffer(val)) {
      const tag = types.isSharedArrayBuffer(val) ? 'SharedArrayBuffer' : 'ArrayBuffer';
      const u8 = new P.Uint8Array(val);
      const hex = formatBytesHex(u8, bufferModule.INSPECT_MAX_BYTES);
      return `${tag} { [Uint8Contents]: <${hex}>, [byteLength]: ${u8.length} }`;
    }
    if (Buffer.isBuffer(val)) {
      const maxBytes = bufferModule.INSPECT_MAX_BYTES;
      const cappedMax = maxBytes > 65536 ? 65536 : maxBytes;
      const bytesStr = formatBytesHex(val, cappedMax);
      const extras = [];
      if (depth <= opts.depth) {
        setAdd(ctx.seen, val);
        try {
          const extraKeys = native.getNonIndexOwnKeys(val);
          for (let i = 0; i < extraKeys.length && i < 100; i++) {
            const k = extraKeys[i];
            arrayPush(extras, `${k}: ${inspectValue(val[k], depth + 1, opts, ctx)}`);
          }
        } finally {
          setDelete(ctx.seen, val);
        }
      }
      const extraStr = arrayJoin(extras, ', ');
      if (bytesStr && extraStr) return `<Buffer ${bytesStr}, ${extraStr}>`;
      if (bytesStr) return `<Buffer ${bytesStr}>`;
      if (extraStr) return `<Buffer ${extraStr}>`;
      return '<Buffer >';
    }
    if (types.isTypedArray(val)) {
      const ctorName = getConstructorName(val) || 'TypedArray';
      const len = val.length;
      if (len === 0) return `${ctorName}(0) []`;
      const items = [];
      const limit = len > opts.maxArrayLength ? opts.maxArrayLength : len;
      for (let i = 0; i < limit; i++) {
        arrayPush(items, inspectValue(val[i], depth + 1, opts, ctx));
      }
      if (len > limit) arrayPush(items, `... ${len - limit} more items`);
      return `${ctorName}(${len}) [ ${arrayJoin(items, ', ')} ]`;
    }
    if (depth > opts.depth || depth >= 100 || ctx.budget <= 0) {
      return arrayIsArray(val) ? '[Array]' : '[Object]';
    }
    ctx.budget--;
    setAdd(ctx.seen, val);
    let body;
    try {
      if (arrayIsArray(val)) {
        const ctorName = getConstructorName(val);
        const prefix = ctorName && ctorName !== 'Array' ? `${ctorName}(${val.length}) ` : '';
        const items = [];
        const limit = val.length > opts.maxArrayLength ? opts.maxArrayLength : val.length;
        let i = 0;
        while (i < limit) {
          if (!(i in val)) {
            let emptyCount = 0;
            while (i < limit && !(i in val)) {
              emptyCount++;
              i++;
            }
            arrayPush(items, `<${emptyCount} empty item${emptyCount === 1 ? '' : 's'}>`);
          } else {
            arrayPush(items, inspectValue(val[i], depth + 1, opts, ctx));
            i++;
          }
        }
        if (val.length > limit) arrayPush(items, `... ${val.length - limit} more items`);
        const extraKeys = objectKeys(val);
        for (let k = 0; k < extraKeys.length && k < 100; k++) {
          const key = extraKeys[k];
          const num = P.Number(key);
          if (P.numberIsInteger(num) && num >= 0 && num < val.length && P.String(num) === key) {
            continue;
          }
          arrayPush(items, `${key}: ${inspectValue(val[key], depth + 1, opts, ctx)}`);
        }
        if (opts.showHidden) {
          arrayPush(items, `[length]: ${val.length}`);
        }
        if (items.length === 0) {
          body = `${prefix}[]`;
        } else {
          const singleArr = `${prefix}[ ${arrayJoin(items, ', ')} ]`;
          if (P.stringIncludes(singleArr, '\n')) {
            const indent = P.stringRepeat('  ', depth + 1);
            const closeIndent = P.stringRepeat('  ', depth);
            body = `${prefix}[\n${indent}${arrayJoin(items, `,\n${indent}`)}\n${closeIndent}]`;
          } else {
            body = singleArr;
          }
        }
      } else if (types.isMap(val)) {
        const sz = mapSizeGet(val);
        if (sz === 0) {
          body = 'Map(0) {}';
        } else {
          const items = [];
          P.mapForEach(val, (v, k) => {
            if (items.length < 100) {
              arrayPush(
                items,
                `${inspectValue(k, depth + 1, opts, ctx)} => ${inspectValue(v, depth + 1, opts, ctx)}`,
              );
            }
          });
          body = `Map(${sz}) { ${arrayJoin(items, ', ')} }`;
        }
      } else if (types.isSet(val)) {
        const sz = setSizeGet(val);
        if (sz === 0) {
          body = 'Set(0) {}';
        } else {
          const items = [];
          P.setForEach(val, (v) => {
            if (items.length < 100) {
              arrayPush(items, inspectValue(v, depth + 1, opts, ctx));
            }
          });
          body = `Set(${sz}) { ${arrayJoin(items, ', ')} }`;
        }
      } else {
        const proto = objectGetPrototypeOf(val);
        let prefix = '';
        if (proto === null) {
          const origCtor = P.weakMapGet(nullProtoCtorNames, val);
          prefix = `[${origCtor || 'Object'}: null prototype] `;
        } else {
          const ctorName = getConstructorName(val);
          if (ctorName && ctorName !== 'Object') prefix = `${ctorName} `;
        }
        const ownNames = opts.showHidden ? P.objectGetOwnPropertyNames(val) : objectKeys(val);
        const syms = objectGetOwnPropertySymbols(val);
        const parts = [];
        const seenKeys = new SetCtor();
        for (let i = 0; i < ownNames.length && parts.length < 100; i++) {
          const k = ownNames[i];
          setAdd(seenKeys, k);
          const desc = P.objectGetOwnPropertyDescriptor(val, k);
          const label = desc && !desc.enumerable ? `[${k}]` : k;
          if (desc && (desc.get || desc.set)) {
            if (opts.getters && desc.get) {
              let gVal;
              try {
                gVal = reflectApply(desc.get, val, []);
                const gStr = inspectValue(gVal, depth + 1, opts, ctx);
                const isObjLike =
                  gVal !== null && (typeof gVal === 'object' || typeof gVal === 'function');
                arrayPush(
                  parts,
                  isObjLike ? `${label}: [Getter] ${gStr}` : `${label}: [Getter: ${gStr}]`,
                );
              } catch (gErr) {
                arrayPush(parts, `${label}: [Getter: <Inspection threw (${gErr})>]`);
              }
            } else {
              const gs =
                desc.get && desc.set ? '[Getter/Setter]' : desc.get ? '[Getter]' : '[Setter]';
              arrayPush(parts, `${label}: ${gs}`);
            }
          } else {
            arrayPush(parts, `${label}: ${inspectValue(val[k], depth + 1, opts, ctx)}`);
          }
        }
        // Include non-enumerable prototype getters when showHidden && getters are enabled.
        if (opts.showHidden && opts.getters && proto !== null && proto !== ObjectCtor.prototype) {
          let cur = proto;
          while (cur !== null && cur !== ObjectCtor.prototype) {
            const pNames = P.objectGetOwnPropertyNames(cur);
            for (let i = 0; i < pNames.length && parts.length < 100; i++) {
              const k = pNames[i];
              if (k === 'constructor' || setHas(seenKeys, k)) continue;
              const desc = P.objectGetOwnPropertyDescriptor(cur, k);
              if (desc && (desc.get || desc.set)) {
                setAdd(seenKeys, k);
                const label = desc.enumerable ? k : `[${k}]`;
                if (desc.get && (opts.getters === true || opts.getters === 'get')) {
                  try {
                    const gVal = reflectApply(desc.get, val, []);
                    const gStr = inspectValue(gVal, depth + 1, opts, ctx);
                    const isObjLike =
                      gVal !== null && (typeof gVal === 'object' || typeof gVal === 'function');
                    arrayPush(
                      parts,
                      isObjLike ? `${label}: [Getter] ${gStr}` : `${label}: [Getter: ${gStr}]`,
                    );
                  } catch (gErr) {
                    arrayPush(parts, `${label}: [Getter: <Inspection threw (${gErr})>]`);
                  }
                } else {
                  const gs =
                    desc.get && desc.set ? '[Getter/Setter]' : desc.get ? '[Getter]' : '[Setter]';
                  arrayPush(parts, `${label}: ${gs}`);
                }
              }
            }
            cur = objectGetPrototypeOf(cur);
          }
        }
        for (let i = 0; i < syms.length && parts.length < 100; i++) {
          const s = syms[i];
          const desc = P.objectGetOwnPropertyDescriptor(val, s);
          if (!opts.showHidden && desc && !desc.enumerable) continue;
          arrayPush(parts, `[${P.String(s)}]: ${inspectValue(val[s], depth + 1, opts, ctx)}`);
        }
        if (parts.length === 0) {
          body = `${prefix}{}`;
        } else {
          const singleLine = `${prefix}{ ${arrayJoin(parts, ', ')} }`;
          const hasNewline = P.stringIncludes(singleLine, '\n');
          if ((singleLine.length > opts.breakLength && parts.length > 1) || hasNewline) {
            const indent = P.stringRepeat('  ', depth + 1);
            const closeIndent = P.stringRepeat('  ', depth);
            body = `${prefix}{\n${indent}${arrayJoin(parts, `,\n${indent}`)}\n${closeIndent}}`;
          } else {
            body = singleLine;
          }
        }
      }
    } finally {
      setDelete(ctx.seen, val);
    }
    const circId = P.mapGet(ctx.circularIds, val);
    if (circId !== undefined) {
      return `<ref *${circId}> ${body}`;
    }
    return body;
  }

  function resolveInspectOptions(options) {
    const base = getDefaultInspectOptions(false);
    if (options === undefined || options === null || typeof options !== 'object') {
      return {
        showHidden: Boolean(base.showHidden),
        depth: typeof base.depth === 'number' ? base.depth : 2,
        colors: Boolean(base.colors),
        customInspect: base.customInspect !== false,
        maxArrayLength: typeof base.maxArrayLength === 'number' ? base.maxArrayLength : 100,
        breakLength: typeof base.breakLength === 'number' ? base.breakLength : 80,
        compact: base.compact !== undefined ? base.compact : 3,
        getters: base.getters || false,
        numericSeparator: Boolean(base.numericSeparator),
      };
    }
    return {
      showHidden:
        P.getOpt(options, 'showHidden') !== undefined
          ? Boolean(P.getOpt(options, 'showHidden'))
          : Boolean(base.showHidden),
      depth:
        typeof P.getOpt(options, 'depth') === 'number'
          ? P.getOpt(options, 'depth')
          : typeof base.depth === 'number'
            ? base.depth
            : 2,
      colors:
        P.getOpt(options, 'colors') !== undefined
          ? Boolean(P.getOpt(options, 'colors'))
          : Boolean(base.colors),
      customInspect:
        P.getOpt(options, 'customInspect') !== undefined
          ? Boolean(P.getOpt(options, 'customInspect'))
          : base.customInspect !== false,
      maxArrayLength:
        typeof P.getOpt(options, 'maxArrayLength') === 'number'
          ? P.getOpt(options, 'maxArrayLength')
          : typeof base.maxArrayLength === 'number'
            ? base.maxArrayLength
            : 100,
      breakLength:
        typeof P.getOpt(options, 'breakLength') === 'number'
          ? P.getOpt(options, 'breakLength')
          : typeof base.breakLength === 'number'
            ? base.breakLength
            : 80,
      compact:
        P.getOpt(options, 'compact') !== undefined
          ? P.getOpt(options, 'compact')
          : base.compact !== undefined
            ? base.compact
            : 3,
      getters:
        P.getOpt(options, 'getters') !== undefined
          ? P.getOpt(options, 'getters')
          : base.getters || false,
      numericSeparator:
        P.getOpt(options, 'numericSeparator') !== undefined
          ? Boolean(P.getOpt(options, 'numericSeparator'))
          : Boolean(base.numericSeparator),
    };
  }

  function inspect(value, options) {
    const opts = resolveInspectOptions(options);
    const ctx = {
      seen: new SetCtor(),
      circularIds: new MapCtor(),
      nextCircularId: 0,
      budget: 2000,
    };
    return inspectValue(value, 0, opts, ctx);
  }
  inspect.custom = symCustomInspect;
  objectDefineProperty(inspect, 'defaultOptions', {
    configurable: true,
    enumerable: true,
    get() {
      return getDefaultInspectOptions(true);
    },
    set(val) {
      if (val === null || typeof val !== 'object') {
        throw createNodeError(
          'ERR_INVALID_ARG_TYPE',
          `The "options" argument must be of type object.${P.formatReceived(val)}`,
          TypeErrorCtor,
        );
      }
      const bag = native.getRequestBag(true);
      if (bag) bag.inspectDefaultOptions = val;
    },
  });

  if (P.EventTarget && P.EventTarget.prototype && !P.EventTarget.prototype[symCustomInspect]) {
    objectDefineProperty(P.EventTarget.prototype, symCustomInspect, {
      value: function inspectEventTarget(depth, options) {
        if (depth < 0) return '[Object]';
        return inspect(this, { ...options, customInspect: false });
      },
      writable: true,
      enumerable: false,
      configurable: true,
    });
  }

  const objProtoToString = ObjectCtor.prototype.toString;
  const arrProtoToString = P.Array.prototype.toString;

  function formatStringSpecifier(v, opts) {
    if (typeof v === 'string') return v;
    if (typeof v === 'number') {
      const s = objectIs(v, -0) ? '-0' : P.String(v);
      return opts.numericSeparator ? addNumericSeparator(s) : s;
    }
    if (typeof v === 'bigint') {
      const s = `${v}n`;
      return opts.numericSeparator ? addNumericSeparator(s) : s;
    }
    if (typeof v === 'symbol') return P.String(v);
    if (v === null || v === undefined || typeof v !== 'object') return P.String(v);
    if (types.isDate(v)) return inspect(v, { ...opts, colors: false });
    try {
      const toPrim = v[P.Symbol.toPrimitive];
      if (typeof toPrim === 'function') {
        return P.String(reflectApply(toPrim, v, ['string']));
      }
      const ts = v.toString;
      if (
        typeof ts === 'function' &&
        ts !== objProtoToString &&
        !(arrayIsArray(v) && ts === arrProtoToString)
      ) {
        return P.String(reflectApply(ts, v, []));
      }
    } catch {
      // fall through to inspect
    }
    return inspect(v, { ...opts, depth: 0, colors: false });
  }

  function formatWithOptions(inspectOptions, first, ...rest) {
    if (inspectOptions === null || typeof inspectOptions !== 'object') {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        `The "inspectOptions" argument must be of type object.${P.formatReceived(inspectOptions)}`,
        TypeErrorCtor,
      );
    }
    const opts = resolveInspectOptions(inspectOptions);
    if (first === undefined && rest.length === 0) return '';
    if (typeof first !== 'string') {
      const parts = [inspect(first, opts)];
      for (let i = 0; i < rest.length; i++) {
        const v = rest[i];
        arrayPush(parts, typeof v === 'string' ? v : inspect(v, opts));
      }
      return arrayJoin(parts, ' ');
    }
    let out = '';
    let argIdx = 0;
    for (let i = 0; i < first.length; i++) {
      if (stringCharCodeAt(first, i) === 37 && i + 1 < first.length) {
        const next = stringCharCodeAt(first, i + 1);
        if (next === 37) {
          out += '%';
          i++;
          continue;
        }
        if (argIdx < rest.length) {
          const v = rest[argIdx];
          if (next === 115) {
            out += formatStringSpecifier(v, opts);
            argIdx++;
            i++;
            continue;
          }
          if (next === 100 || next === 105) {
            if (typeof v === 'bigint') {
              const s = `${v}n`;
              out += opts.numericSeparator ? addNumericSeparator(s) : s;
            } else if (typeof v === 'symbol') {
              out += 'NaN';
            } else {
              const n = next === 105 ? P.numberParseInt(v, 10) : P.Number(v);
              const s = objectIs(n, -0) ? '-0' : P.String(n);
              out += opts.numericSeparator ? addNumericSeparator(s) : s;
            }
            argIdx++;
            i++;
            continue;
          }
          if (next === 102) {
            if (typeof v === 'symbol') {
              out += 'NaN';
            } else {
              const n = P.numberParseFloat(v);
              out += objectIs(n, -0) ? '-0' : P.String(n);
            }
            argIdx++;
            i++;
            continue;
          }
          if (next === 106) {
            try {
              out += jsonStringify(v);
            } catch (e) {
              if (
                e instanceof TypeErrorCtor &&
                P.stringIncludes(P.String(e.message || ''), 'circular')
              ) {
                out += '[Circular]';
              } else {
                throw e;
              }
            }
            argIdx++;
            i++;
            continue;
          }
          if (next === 99) {
            // %c CSS style directive from WHATWG Console spec: consume arg, emit nothing
            argIdx++;
            i++;
            continue;
          }
          if (next === 111) {
            out += inspect(v, { ...opts, showHidden: true, showProxy: true, depth: 4 });
            argIdx++;
            i++;
            continue;
          }
          if (next === 79) {
            out += inspect(v, opts);
            argIdx++;
            i++;
            continue;
          }
        }
      }
      out += first[i];
    }
    while (argIdx < rest.length) {
      const v = rest[argIdx++];
      out += ' ' + (typeof v === 'string' ? v : inspect(v, opts));
    }
    return out;
  }

  function format(...args) {
    return args.length === 0
      ? ''
      : reflectApply(formatWithOptions, undefined, P.arrayConcat([{}], args));
  }

  function inherits(ctor, superCtor) {
    if (ctor === undefined || ctor === null) {
      throw P.invalidArgType('ctor', 'function', ctor);
    }
    if (superCtor === undefined || superCtor === null) {
      throw P.invalidArgType('superCtor', 'function', superCtor);
    }
    if (superCtor.prototype === undefined) {
      throw P.invalidArgType('superCtor.prototype', 'object', superCtor.prototype);
    }
    objectDefineProperty(ctor, 'super_', {
      value: superCtor,
      writable: true,
      configurable: true,
    });
    objectSetPrototypeOf(ctor.prototype, superCtor.prototype);
  }

  function promisify(original) {
    if (typeof original !== 'function') {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        'The "original" argument must be of type function.',
        TypeErrorCtor,
      );
    }
    if (original[symPromisifyCustom]) {
      const fn = original[symPromisifyCustom];
      if (typeof fn !== 'function') {
        throw createNodeError(
          'ERR_INVALID_ARG_TYPE',
          'The [util.promisify.custom] property must be of type function.',
          TypeErrorCtor,
        );
      }
      return fn;
    }
    function fn(...args) {
      return new PromiseCtor((resolve, reject) => {
        arrayPush(args, (err, value) => {
          if (err) return reject(err);
          resolve(value);
        });
        try {
          reflectApply(original, this, args);
        } catch (err) {
          reject(err);
        }
      });
    }
    objectSetPrototypeOf(fn, objectGetPrototypeOf(original));
    return fn;
  }
  promisify.custom = symPromisifyCustom;

  function callbackify(original) {
    if (typeof original !== 'function') {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        'The "original" argument must be of type function.',
        TypeErrorCtor,
      );
    }
    return function callbackified(...args) {
      const cb = P.arrayPop(args);
      if (typeof cb !== 'function') {
        throw createNodeError(
          'ERR_INVALID_ARG_TYPE',
          'The last argument must be of type function.',
          TypeErrorCtor,
        );
      }
      P.promiseThen(
        P.promiseResolve(reflectApply(original, this, args)),
        (val) => cb(null, val),
        (err) => cb(err || new ErrorCtor('Promise was rejected with a falsy value')),
      );
    };
  }

  function deprecate(fn, msg, code) {
    if (code !== undefined && typeof code !== 'string') {
      throw P.invalidArgType('code', 'string', code);
    }
    let warned = false;
    return function deprecated(...args) {
      if (!warned) {
        warned = true;
        if (processObj && typeof processObj.emitWarning === 'function') {
          processObj.emitWarning(msg, 'DeprecationWarning', code);
        }
      }
      return reflectApply(fn, this, args);
    };
  }

  function debuglog(section) {
    const key = stringToUpperCase(P.String(section));
    const fn = function debug(...args) {
      const envVal = processObj && processObj.env ? processObj.env.NODE_DEBUG : '';
      if (envVal && P.stringIncludes(stringToUpperCase(envVal), key)) {
        if (P.console && typeof P.console.error === 'function') {
          P.console.error(`${key}: ${reflectApply(format, undefined, args)}`);
        }
      }
    };
    fn.enabled = false;
    return fn;
  }

  function viewBytes(v) {
    if (types.isDataView(v)) {
      return new P.Uint8Array(
        P.dataViewBufferGet(v),
        P.dataViewByteOffsetGet(v),
        P.dataViewByteLengthGet(v),
      );
    }
    return new P.Uint8Array(
      P.typedArrayBufferGet(v),
      P.typedArrayByteOffsetGet(v),
      P.typedArrayByteLengthGet(v),
    );
  }

  function unboxPrimitive(v) {
    if (types.isNumberObject(v)) return P.numberValueOf(v);
    if (types.isStringObject(v)) return P.stringValueOf(v);
    if (types.isBooleanObject(v)) return P.booleanValueOf(v);
    if (types.isSymbolObject(v)) return P.symbolValueOf(v);
    if (types.isBigIntObject(v)) return P.bigIntValueOf(v);
    return undefined;
  }

  function deepEqualImpl(a, b, strict, seen) {
    if (strict ? objectIs(a, b) : a == b) return true;
    if (a === null || b === null || typeof a !== 'object' || typeof b !== 'object') return false;
    if (strict && objectGetPrototypeOf(a) !== objectGetPrototypeOf(b)) return false;

    const aDate = types.isDate(a);
    const bDate = types.isDate(b);
    if (aDate || bDate) {
      if (!aDate || !bDate) return false;
      return objectIs(P.dateGetTime(a), P.dateGetTime(b));
    }

    const aRe = types.isRegExp(a);
    const bRe = types.isRegExp(b);
    if (aRe || bRe) {
      if (!aRe || !bRe) return false;
      return a.source === b.source && a.flags === b.flags;
    }

    const aBoxed = types.isBoxedPrimitive(a);
    const bBoxed = types.isBoxedPrimitive(b);
    if (aBoxed || bBoxed) {
      if (!aBoxed || !bBoxed) return false;
      const ua = unboxPrimitive(a);
      const ub = unboxPrimitive(b);
      if (strict ? !objectIs(ua, ub) : ua != ub) return false;
    }

    const aAb = types.isAnyArrayBuffer(a);
    const bAb = types.isAnyArrayBuffer(b);
    if (aAb || bAb) {
      if (
        !aAb ||
        !bAb ||
        types.isArrayBuffer(a) !== types.isArrayBuffer(b) ||
        types.isSharedArrayBuffer(a) !== types.isSharedArrayBuffer(b)
      ) {
        return false;
      }
      const ua = new P.Uint8Array(a);
      const ub = new P.Uint8Array(b);
      if (ua.length !== ub.length) return false;
      for (let i = 0; i < ua.length; i++) if (ua[i] !== ub[i]) return false;
      return true;
    }

    const aView = P.arrayBufferIsView(a);
    const bView = P.arrayBufferIsView(b);
    if (aView || bView) {
      if (!aView || !bView) return false;
      const ua = viewBytes(a);
      const ub = viewBytes(b);
      if (ua.length !== ub.length) return false;
      for (let i = 0; i < ua.length; i++) if (ua[i] !== ub[i]) return false;
      return true;
    }

    const aErr = types.isNativeError(a) || a instanceof ErrorCtor;
    const bErr = types.isNativeError(b) || b instanceof ErrorCtor;
    if (aErr || bErr) {
      if (!aErr || !bErr) return false;
      if (a.name !== b.name || a.message !== b.message) return false;
      if (objectHasOwn(a, 'cause') !== objectHasOwn(b, 'cause')) return false;
      if (objectHasOwn(a, 'cause') && !deepEqualImpl(a.cause, b.cause, strict, seen)) return false;
    }

    const prev = P.mapGet(seen, a);
    if (prev === b) return true;
    P.mapSet(seen, a, b);

    if (arrayIsArray(a) || arrayIsArray(b)) {
      if (!arrayIsArray(a) || !arrayIsArray(b) || a.length !== b.length) return false;
      for (let i = 0; i < a.length; i++) {
        if (!deepEqualImpl(a[i], b[i], strict, seen)) return false;
      }
      return true;
    }

    const aSet = types.isSet(a);
    const bSet = types.isSet(b);
    if (aSet || bSet) {
      if (!aSet || !bSet || setSizeGet(a) !== setSizeGet(b)) return false;
      const unmatchedA = [];
      const bItems = [];
      P.setForEach(b, (v) => arrayPush(bItems, v));
      const bUsed = [];
      for (let i = 0; i < bItems.length; i++) arrayPush(bUsed, false);
      let ok = true;
      P.setForEach(a, (v) => {
        if (!ok) return;
        if (setHas(b, v)) {
          for (let i = 0; i < bItems.length; i++) {
            if (!bUsed[i] && objectIs(bItems[i], v)) {
              bUsed[i] = true;
              break;
            }
          }
          return;
        }
        if (v !== null && (typeof v === 'object' || typeof v === 'function')) {
          arrayPush(unmatchedA, v);
        } else {
          ok = false;
        }
      });
      if (!ok) return false;
      for (let i = 0; i < unmatchedA.length; i++) {
        let found = false;
        for (let j = 0; j < bItems.length; j++) {
          if (bUsed[j]) continue;
          const bv = bItems[j];
          if (bv !== null && (typeof bv === 'object' || typeof bv === 'function')) {
            if (deepEqualImpl(unmatchedA[i], bv, strict, new MapCtor(seen))) {
              bUsed[j] = true;
              found = true;
              break;
            }
          }
        }
        if (!found) return false;
      }
      return true;
    }

    const aMap = types.isMap(a);
    const bMap = types.isMap(b);
    if (aMap || bMap) {
      if (!aMap || !bMap || mapSizeGet(a) !== mapSizeGet(b)) return false;
      let match = true;
      P.mapForEach(a, (v, k) => {
        if (match && (!P.mapHas(b, k) || !deepEqualImpl(v, P.mapGet(b, k), strict, seen))) {
          match = false;
        }
      });
      return match;
    }

    const ka = objectKeys(a);
    const kb = objectKeys(b);
    if (ka.length !== kb.length) return false;
    for (let i = 0; i < ka.length; i++) {
      const k = ka[i];
      if (!objectHasOwn(b, k) || !deepEqualImpl(a[k], b[k], strict, seen)) return false;
    }
    return true;
  }

  function isDeepStrictEqual(a, b) {
    return deepEqualImpl(a, b, true, new MapCtor());
  }

  function stripVTControlCharacters(str) {
    if (typeof str !== 'string') {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        'The "str" argument must be of type string.',
        TypeErrorCtor,
      );
    }
    return stringReplace(str, /\x1b\[[0-9;]*[a-zA-Z]/g, '');
  }

  // ---- util.styleText (Node v22+ ANSI styling) ----
  const STYLE_CODES = {
    __proto__: null,
    reset: [0, 0],
    bold: [1, 22],
    dim: [2, 22],
    italic: [3, 23],
    underline: [4, 24],
    blink: [5, 25],
    inverse: [7, 27],
    hidden: [8, 28],
    strikethrough: [9, 29],
    doubleunderline: [21, 24],
    framed: [51, 54],
    overlined: [53, 55],
    black: [30, 39],
    red: [31, 39],
    green: [32, 39],
    yellow: [33, 39],
    blue: [34, 39],
    magenta: [35, 39],
    cyan: [36, 39],
    white: [37, 39],
    bgBlack: [40, 49],
    bgRed: [41, 49],
    bgGreen: [42, 49],
    bgYellow: [43, 49],
    bgBlue: [44, 49],
    bgMagenta: [45, 49],
    bgCyan: [46, 49],
    bgWhite: [47, 49],
    gray: [90, 39],
    grey: [90, 39],
    blackBright: [90, 39],
    redBright: [91, 39],
    greenBright: [92, 39],
    yellowBright: [93, 39],
    blueBright: [94, 39],
    magentaBright: [95, 39],
    cyanBright: [96, 39],
    whiteBright: [97, 39],
    bgGray: [100, 49],
    bgGrey: [100, 49],
    bgBlackBright: [100, 49],
    bgRedBright: [101, 49],
    bgGreenBright: [102, 49],
    bgYellowBright: [103, 49],
    bgBlueBright: [104, 49],
    bgMagentaBright: [105, 49],
    bgCyanBright: [106, 49],
    bgWhiteBright: [107, 49],
    none: null,
  };

  function applyOneStyle(fmt, text) {
    if (typeof fmt !== 'string' || !(fmt in STYLE_CODES)) {
      throw createNodeError(
        'ERR_INVALID_ARG_VALUE',
        `The argument 'format' must be one of the supported style names. Received ${P.formatReceived(fmt)}`,
        TypeErrorCtor,
      );
    }
    const pair = STYLE_CODES[fmt];
    if (pair === null) return text;
    const open = `\u001b[${pair[0]}m`;
    const close = `\u001b[${pair[1]}m`;
    let body = text;
    let idx = P.stringIndexOf(body, close);
    if (idx !== -1) {
      let out = '';
      let pos = 0;
      const reOpen = pair[1] === 22 ? `${close}${open}` : open;
      while (idx !== -1) {
        out += stringSlice(body, pos, idx);
        if (idx + close.length < body.length) {
          out += reOpen;
        } else {
          out += close;
        }
        pos = idx + close.length;
        idx = P.stringIndexOf(body, close, pos);
      }
      out += stringSlice(body, pos);
      body = out;
    }
    return `${open}${body}${close}`;
  }

  function shouldStyleForStream(stream) {
    const env = processObj && processObj.env ? processObj.env : {};
    if (env.FORCE_COLOR !== undefined && env.FORCE_COLOR !== '' && env.FORCE_COLOR !== '0') {
      return true;
    }
    if (env.NO_COLOR !== undefined && env.NO_COLOR !== '') return false;
    if (env.NODE_DISABLE_COLORS !== undefined && env.NODE_DISABLE_COLORS !== '') return false;
    if (stream && typeof stream.hasColors === 'function') return Boolean(stream.hasColors());
    return Boolean(stream && stream.isTTY);
  }

  function styleText(formatArg, text, options) {
    if (typeof text !== 'string') {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        `The "text" argument must be of type string.${P.formatReceived(text)}`,
        TypeErrorCtor,
      );
    }
    if (options !== undefined && (options === null || typeof options !== 'object')) {
      throw P.invalidArgType('options', 'Object', options);
    }
    const validateStream = options ? P.getOpt(options, 'validateStream') !== false : true;
    const stream =
      options && P.getOpt(options, 'stream') !== undefined
        ? P.getOpt(options, 'stream')
        : processObj
          ? processObj.stdout
          : undefined;
    if (validateStream) {
      if (!stream || typeof stream !== 'object' || typeof stream.write !== 'function') {
        throw P.invalidArgType('options.stream', 'WritableStream', stream);
      }
    }
    const formats = arrayIsArray(formatArg) ? formatArg : [formatArg];
    for (let i = 0; i < formats.length; i++) {
      if (typeof formats[i] !== 'string' || !(formats[i] in STYLE_CODES)) {
        throw createNodeError(
          'ERR_INVALID_ARG_VALUE',
          `The argument 'format' must be a valid style name. Received ${P.formatReceived(formats[i])}`,
          TypeErrorCtor,
        );
      }
    }
    if (validateStream && !shouldStyleForStream(stream)) {
      return text;
    }
    let result = text;
    for (let i = formats.length - 1; i >= 0; i--) {
      result = applyOneStyle(formats[i], result);
    }
    return result;
  }

  const utilTypesModule = { ...types, default: types };
  const utilModule = {
    format,
    formatWithOptions,
    inspect,
    inherits,
    promisify,
    callbackify,
    deprecate,
    debuglog,
    debug: debuglog,
    isDeepStrictEqual,
    stripVTControlCharacters,
    styleText,
    types,
    TextEncoder: P.TextEncoder,
    TextDecoder: P.TextDecoder,
    // Legacy predicates still touched by older npm packages
    isArray: arrayIsArray,
    isBuffer: Buffer.isBuffer,
    isDate: types.isDate,
    isRegExp: types.isRegExp,
    isError: (v) => v instanceof ErrorCtor || types.isNativeError(v),
    isObject: (v) => v !== null && typeof v === 'object',
    isString: (v) => typeof v === 'string',
    isNumber: (v) => typeof v === 'number',
    isBoolean: (v) => typeof v === 'boolean',
    isFunction: (v) => typeof v === 'function',
    isNull: (v) => v === null,
    isUndefined: (v) => v === undefined,
    isNullOrUndefined: (v) => v == null,
    _deepEqual: (a, b, strict) => deepEqualImpl(a, b, strict, new MapCtor()),
  };
  utilModule.default = utilModule;

  return {
    __proto__: null,
    'node:util': utilModule,
    'node:util/types': utilTypesModule,
  };
}
