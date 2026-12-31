// Node.js-mode WHATWG URL, URLSearchParams, and URLPattern helpers (PROTO-ISO-01).
// Installed only when nodejs_compat is active; leaves Web WPT runtime untouched.

export function installNodeWhatwgUrlSupport(P, getUtil) {
  let cachedUtil = null;
  function inspectValue(val, opts) {
    if (!cachedUtil) cachedUtil = getUtil();
    return cachedUtil.inspect(val, opts);
  }
  const {
    URL: URLCtor,
    URLSearchParams: URLSearchParamsCtor,
    Symbol: SymbolCtor,
    TypeError: TypeErrorCtor,
    Proxy: ProxyCtor,
    objectDefineProperty,
    objectGetOwnPropertyDescriptor,
    objectCreate,
    reflectApply,
    reflectConstruct,
    reflectOwnKeys,
    arrayPush,
    arrayJoin,
    stringSlice,
    stringReplace,
    createNodeError,
    symCustomInspect,
  } = P;

  const symIterator = SymbolCtor.iterator;
  const symToStringTag = SymbolCtor.toStringTag;

  function toWebIdlString(v) {
    if (typeof v === 'symbol') {
      throw new TypeErrorCtor('Cannot convert a Symbol value to a string');
    }
    return `${v}`;
  }

  function invalidThisError(typeName) {
    return createNodeError(
      'ERR_INVALID_THIS',
      `Value of "this" must be of type ${typeName}`,
      TypeErrorCtor,
    );
  }

  function missingArgsError(names) {
    if (names.length === 1) {
      return createNodeError(
        'ERR_MISSING_ARGS',
        `The "${names[0]}" argument must be specified`,
        TypeErrorCtor,
      );
    }
    return createNodeError(
      'ERR_MISSING_ARGS',
      `The "${names[0]}" and "${names[1]}" arguments must be specified`,
      TypeErrorCtor,
    );
  }

  function setFuncName(fn, name) {
    objectDefineProperty(fn, 'name', {
      value: name,
      writable: false,
      enumerable: false,
      configurable: true,
    });
    return fn;
  }

  // ---- URL.createObjectURL / URL.revokeObjectURL (only wrap if platform provides them) ----
  const origCreateObjUrl = URLCtor.createObjectURL;
  const origRevokeObjUrl = URLCtor.revokeObjectURL;

  if (typeof origCreateObjUrl === 'function') {
    const createObjectURL = {
      createObjectURL(obj) {
        if (arguments.length < 1) throw missingArgsError(['obj']);
        return origCreateObjUrl(obj);
      },
    }.createObjectURL;
    objectDefineProperty(URLCtor, 'createObjectURL', {
      value: createObjectURL,
      writable: true,
      enumerable: true,
      configurable: true,
    });
  }
  if (typeof origRevokeObjUrl === 'function') {
    const revokeObjectURL = {
      revokeObjectURL(id) {
        if (arguments.length < 1) throw missingArgsError(['id']);
        if (typeof id !== 'string') {
          throw createNodeError(
            'ERR_INVALID_ARG_TYPE',
            `The "id" argument must be of type string.${P.formatReceived(id)}`,
            TypeErrorCtor,
          );
        }
        return origRevokeObjUrl(id);
      },
    }.revokeObjectURL;
    objectDefineProperty(URLCtor, 'revokeObjectURL', {
      value: revokeObjectURL,
      writable: true,
      enumerable: true,
      configurable: true,
    });
  }

  // ---- URL.prototype Node-mode descriptors & invalid-this messages ----
  function assertUrlReceiver(self, kind) {
    if (!(self instanceof URLCtor)) {
      if (kind === 'class') {
        throw new TypeErrorCtor('Receiver must be an instance of class URL');
      }
      throw new TypeErrorCtor(
        'Cannot read private member #context from an object whose class did not declare it',
      );
    }
  }

  for (const methodName of ['toString', 'toJSON']) {
    const orig = URLCtor.prototype[methodName];
    const wrapped = {
      m() {
        assertUrlReceiver(this, 'class');
        return reflectApply(orig, this, []);
      },
    }.m;
    setFuncName(wrapped, methodName);
    objectDefineProperty(URLCtor.prototype, methodName, {
      value: wrapped,
      writable: true,
      enumerable: true,
      configurable: true,
    });
  }

  const urlInspect = {
    m(depth, options) {
      assertUrlReceiver(this, 'class');
      if (depth < 0) return '[Object]';
      return `URL {\n  href: ${inspectValue(this.href, options)},\n  origin: ${inspectValue(this.origin, options)},\n  protocol: ${inspectValue(this.protocol, options)},\n  username: ${inspectValue(this.username, options)},\n  password: ${inspectValue(this.password, options)},\n  host: ${inspectValue(this.host, options)},\n  hostname: ${inspectValue(this.hostname, options)},\n  port: ${inspectValue(this.port, options)},\n  pathname: ${inspectValue(this.pathname, options)},\n  search: ${inspectValue(this.search, options)},\n  searchParams: ${inspectValue(this.searchParams, options)},\n  hash: ${inspectValue(this.hash, options)}\n}`;
    },
  }.m;
  setFuncName(urlInspect, `[${symCustomInspect.description}]`);
  objectDefineProperty(URLCtor.prototype, symCustomInspect, {
    value: urlInspect,
    writable: true,
    enumerable: false,
    configurable: true,
  });

  const urlProps = [
    ['href', 'class', false],
    ['search', 'class', false],
    ['protocol', 'private', false],
    ['username', 'private', false],
    ['password', 'private', false],
    ['host', 'private', false],
    ['hostname', 'private', false],
    ['port', 'private', false],
    ['pathname', 'private', false],
    ['hash', 'private', false],
    ['origin', 'private', true],
    ['searchParams', 'private', true],
  ];

  for (let i = 0; i < urlProps.length; i++) {
    const [prop, getKind, readonly] = urlProps[i];
    const origDesc = objectGetOwnPropertyDescriptor(URLCtor.prototype, prop);
    if (!origDesc || !origDesc.get) continue;
    const origGet = origDesc.get;
    const origSet = origDesc.set;
    const getter = {
      g() {
        assertUrlReceiver(this, getKind);
        return reflectApply(origGet, this, []);
      },
    }.g;
    setFuncName(getter, `get ${prop}`);
    let setter;
    if (!readonly && origSet) {
      setter = {
        s(v) {
          assertUrlReceiver(this, 'private');
          return reflectApply(origSet, this, [v]);
        },
      }.s;
      setFuncName(setter, `set ${prop}`);
    }
    objectDefineProperty(URLCtor.prototype, prop, {
      get: getter,
      set: setter,
      enumerable: true,
      configurable: true,
    });
  }

  // ---- URLSearchParamsIterator (O(1) per next() via native iterator) ----
  const kIterTarget = SymbolCtor('kIterTarget');
  const kIterKind = SymbolCtor('kIterKind');
  const kIterIndex = SymbolCtor('kIterIndex');
  const kIterNative = SymbolCtor('kIterNative');

  const iterProto = objectCreate(objectGetOwnPropertyDescriptor(Object, 'prototype').value);

  const iterNext = {
    next() {
      if (!this || !this[kIterTarget]) {
        throw invalidThisError('URLSearchParamsIterator');
      }
      const step = this[kIterNative].next();
      if (step.done) {
        return { value: undefined, done: true };
      }
      this[kIterIndex] += 1;
      const pair = step.value;
      const kind = this[kIterKind];
      const val = kind === 'key' ? pair[0] : kind === 'value' ? pair[1] : pair;
      return { value: val, done: false };
    },
  }.next;

  const iterSelf = {
    m() {
      return this;
    },
  }.m;
  setFuncName(iterSelf, '[Symbol.iterator]');

  const iterInspect = {
    m(depth, options) {
      if (!this || !this[kIterTarget]) {
        throw invalidThisError('URLSearchParamsIterator');
      }
      if (depth < 0) return '[Object]';
      const entries = collectSearchEntries(this[kIterTarget]);
      const idx = this[kIterIndex];
      const kind = this[kIterKind];
      const items = [];
      for (let i = idx; i < entries.length; i++) {
        const pair = entries[i];
        const v = kind === 'key' ? pair[0] : kind === 'value' ? pair[1] : pair;
        arrayPush(items, inspectValue(v, options));
      }
      if (items.length === 0) return 'URLSearchParams Iterator {  }';
      const single = `URLSearchParams Iterator { ${arrayJoin(items, ', ')} }`;
      const bl = options && typeof options.breakLength === 'number' ? options.breakLength : 80;
      if (single.length > bl && items.length > 1) {
        return `URLSearchParams Iterator {\n  ${arrayJoin(items, ',\n  ')} }`;
      }
      return single;
    },
  }.m;
  setFuncName(iterInspect, `[${symCustomInspect.description}]`);

  objectDefineProperty(iterProto, 'next', {
    value: iterNext,
    writable: true,
    enumerable: false,
    configurable: true,
  });
  objectDefineProperty(iterProto, symIterator, {
    value: iterSelf,
    writable: true,
    enumerable: false,
    configurable: true,
  });
  objectDefineProperty(iterProto, symCustomInspect, {
    value: iterInspect,
    writable: true,
    enumerable: false,
    configurable: true,
  });
  objectDefineProperty(iterProto, symToStringTag, {
    value: 'URLSearchParams Iterator',
    writable: false,
    enumerable: false,
    configurable: true,
  });

  // Capture original URLSearchParams methods before wrapping.
  const origSpProto = URLSearchParamsCtor.prototype;
  const origSpEntries = origSpProto.entries;
  const origSpAppend = origSpProto.append;
  const origSpDelete = origSpProto.delete;
  const origSpGet = origSpProto.get;
  const origSpGetAll = origSpProto.getAll;
  const origSpHas = origSpProto.has;
  const origSpSet = origSpProto.set;
  const origSpSort = origSpProto.sort;
  const origSpForEach = origSpProto.forEach;
  const origSpToString = origSpProto.toString;

  function collectSearchEntries(sp) {
    const list = [];
    const it = reflectApply(origSpEntries, sp, []);
    while (true) {
      const step = it.next();
      if (step.done) break;
      arrayPush(list, step.value);
    }
    return list;
  }

  function makeSpIterator(sp, kind) {
    const it = objectCreate(iterProto);
    it[kIterTarget] = sp;
    it[kIterKind] = kind;
    it[kIterIndex] = 0;
    it[kIterNative] = reflectApply(origSpEntries, sp, []);
    return it;
  }

  function assertSpThis(self) {
    if (!(self instanceof URLSearchParamsCtor)) {
      throw invalidThisError('URLSearchParams');
    }
  }

  const spMethods = {
    append: {
      append(name, value) {
        assertSpThis(this);
        if (arguments.length < 2) throw missingArgsError(['name', 'value']);
        return reflectApply(origSpAppend, this, [toWebIdlString(name), toWebIdlString(value)]);
      },
    }.append,
    delete: {
      delete(name, value) {
        assertSpThis(this);
        if (arguments.length < 1) throw missingArgsError(['name']);
        if (arguments.length >= 2 && value !== undefined) {
          return reflectApply(origSpDelete, this, [toWebIdlString(name), toWebIdlString(value)]);
        }
        return reflectApply(origSpDelete, this, [toWebIdlString(name)]);
      },
    }.delete,
    get: {
      get(name) {
        assertSpThis(this);
        if (arguments.length < 1) throw missingArgsError(['name']);
        return reflectApply(origSpGet, this, [toWebIdlString(name)]);
      },
    }.get,
    getAll: {
      getAll(name) {
        assertSpThis(this);
        if (arguments.length < 1) throw missingArgsError(['name']);
        return reflectApply(origSpGetAll, this, [toWebIdlString(name)]);
      },
    }.getAll,
    has: {
      has(name, value) {
        assertSpThis(this);
        if (arguments.length < 1) throw missingArgsError(['name']);
        if (arguments.length >= 2 && value !== undefined) {
          return reflectApply(origSpHas, this, [toWebIdlString(name), toWebIdlString(value)]);
        }
        return reflectApply(origSpHas, this, [toWebIdlString(name)]);
      },
    }.has,
    set: {
      set(name, value) {
        assertSpThis(this);
        if (arguments.length < 2) throw missingArgsError(['name', 'value']);
        return reflectApply(origSpSet, this, [toWebIdlString(name), toWebIdlString(value)]);
      },
    }.set,
    sort: {
      sort() {
        assertSpThis(this);
        return reflectApply(origSpSort, this, []);
      },
    }.sort,
    entries: {
      entries() {
        assertSpThis(this);
        return makeSpIterator(this, 'key+value');
      },
    }.entries,
    keys: {
      keys() {
        assertSpThis(this);
        return makeSpIterator(this, 'key');
      },
    }.keys,
    values: {
      values() {
        assertSpThis(this);
        return makeSpIterator(this, 'value');
      },
    }.values,
    forEach: {
      forEach(fn, thisArg) {
        assertSpThis(this);
        return reflectApply(origSpForEach, this, arguments.length > 1 ? [fn, thisArg] : [fn]);
      },
    }.forEach,
    toString: {
      toString() {
        assertSpThis(this);
        return reflectApply(origSpToString, this, []);
      },
    }.toString,
  };

  for (const key of P.objectKeys(spMethods)) {
    objectDefineProperty(origSpProto, key, {
      value: spMethods[key],
      writable: true,
      enumerable: true,
      configurable: true,
    });
  }
  objectDefineProperty(origSpProto, symIterator, {
    value: spMethods.entries,
    writable: true,
    enumerable: false,
    configurable: true,
  });

  const spInspect = {
    m(depth, options) {
      assertSpThis(this);
      if (depth < 0) return '[Object]';
      const entries = collectSearchEntries(this);
      if (entries.length === 0) return 'URLSearchParams {}';
      const parts = [];
      for (let i = 0; i < entries.length; i++) {
        const k = inspectValue(entries[i][0], options);
        const v = inspectValue(entries[i][1], options);
        arrayPush(parts, `${k} => ${v}`);
      }
      const single = `URLSearchParams { ${arrayJoin(parts, ', ')} }`;
      const bl = options && typeof options.breakLength === 'number' ? options.breakLength : 80;
      if (single.length > bl && parts.length > 1) {
        return `URLSearchParams {\n  ${arrayJoin(parts, ',\n  ')} }`;
      }
      return single;
    },
  }.m;
  setFuncName(spInspect, `[${symCustomInspect.description}]`);
  objectDefineProperty(origSpProto, symCustomInspect, {
    value: spInspect,
    writable: true,
    enumerable: false,
    configurable: true,
  });

  // Wrap URLSearchParams constructor to enforce Node error codes on init.
  const WrappedURLSearchParams = new ProxyCtor(URLSearchParamsCtor, {
    construct(target, args, newTarget) {
      if (args.length === 0 || args[0] === undefined || args[0] === null) {
        return reflectConstruct(target, [''], newTarget);
      }
      const init = args[0];
      if (typeof init === 'object' || typeof init === 'function') {
        const iterProp = init[symIterator];
        if (iterProp !== undefined && iterProp !== null) {
          if (typeof iterProp !== 'function') {
            throw createNodeError(
              'ERR_ARG_NOT_ITERABLE',
              'Query pairs must be iterable',
              TypeErrorCtor,
            );
          }
          const pairs = [];
          const it = reflectApply(iterProp, init, []);
          while (true) {
            const step = it.next();
            if (step.done) break;
            const item = step.value;
            if (
              item === null ||
              (typeof item !== 'object' && typeof item !== 'function') ||
              typeof item[symIterator] !== 'function'
            ) {
              throw createNodeError(
                'ERR_INVALID_TUPLE',
                'Each query pair must be an iterable [name, value] tuple',
                TypeErrorCtor,
              );
            }
            const pair = [];
            const pairIt = reflectApply(item[symIterator], item, []);
            while (true) {
              const pStep = pairIt.next();
              if (pStep.done) break;
              arrayPush(pair, pStep.value);
            }
            if (pair.length !== 2) {
              throw createNodeError(
                'ERR_INVALID_TUPLE',
                'Each query pair must be an iterable [name, value] tuple',
                TypeErrorCtor,
              );
            }
            arrayPush(pairs, [toWebIdlString(pair[0]), toWebIdlString(pair[1])]);
          }
          return reflectConstruct(target, [pairs], newTarget);
        }
        // Plain record: own enumerable keys (including symbols -> throws TypeError on coercion).
        const keys = reflectOwnKeys(init);
        const pairs = [];
        for (let i = 0; i < keys.length; i++) {
          const k = keys[i];
          const desc = objectGetOwnPropertyDescriptor(init, k);
          if (!desc || !desc.enumerable) continue;
          arrayPush(pairs, [toWebIdlString(k), toWebIdlString(init[k])]);
        }
        return reflectConstruct(target, [pairs], newTarget);
      }
      return reflectConstruct(target, [toWebIdlString(init)], newTarget);
    },
  });

  objectDefineProperty(globalThis, 'URLSearchParams', {
    value: WrappedURLSearchParams,
    writable: true,
    enumerable: false,
    configurable: true,
  });

  objectDefineProperty(origSpProto, 'constructor', {
    value: WrappedURLSearchParams,
    writable: true,
    enumerable: false,
    configurable: true,
  });

  // ---- URLPattern (PR32-P0-2 & R-07: lazily resolves intrinsic URLPattern on first use) ----
  let RealURLPattern = null;
  const kPatternBrand = SymbolCtor('kURLPatternBrand');

  function assertPatternThis(self) {
    if (!self || typeof self !== 'object' || !self[kPatternBrand]) {
      throw new TypeErrorCtor('Illegal invocation');
    }
  }

  function validatePatternInput(input, argName) {
    if (typeof input === 'string') return;
    if (input !== null && typeof input === 'object') return;
    throw createNodeError(
      'ERR_INVALID_ARG_TYPE',
      `The "${argName}" argument must be of type string or an instance of Object.${P.formatReceived(input)}`,
      TypeErrorCtor,
    );
  }

  function validatePatternOptions(options) {
    if (options === undefined) return undefined;
    if (options === null || typeof options !== 'object') {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        `The "options" argument must be an instance of Object.${P.formatReceived(options)}`,
        TypeErrorCtor,
      );
    }
    const ic = options.ignoreCase;
    if (ic !== undefined && typeof ic !== 'boolean') {
      throw createNodeError(
        'ERR_INVALID_ARG_TYPE',
        `The "options.ignoreCase" property must be of type boolean.${P.formatReceived(ic)}`,
        TypeErrorCtor,
      );
    }
    return ic !== undefined ? { ignoreCase: ic } : {};
  }

  function URLPattern(input, baseURL, options) {
    if (!new.target) {
      throw createNodeError(
        'ERR_CONSTRUCT_CALL_REQUIRED',
        'Class constructor URLPattern cannot be invoked without "new"',
        TypeErrorCtor,
      );
    }
    let realArgs;
    if (input === undefined) {
      realArgs = [];
    } else {
      validatePatternInput(input, 'input');
      if (typeof input === 'object') {
        if (arguments.length >= 3) {
          throw createNodeError(
            'ERR_INVALID_ARG_TYPE',
            'When input is an object, baseURL cannot be specified alongside options.',
            TypeErrorCtor,
          );
        }
        const parsedOpts = validatePatternOptions(baseURL);
        // Copy URLPatternInit fields before delegating so getter throws propagate verbatim.
        const initCopy = {};
        const initFields = [
          'protocol',
          'username',
          'password',
          'hostname',
          'port',
          'pathname',
          'search',
          'hash',
          'baseURL',
        ];
        for (let i = 0; i < initFields.length; i++) {
          const f = initFields[i];
          const v = input[f];
          if (v !== undefined) initCopy[f] = v;
        }
        realArgs = parsedOpts !== undefined ? [initCopy, parsedOpts] : [initCopy];
      } else {
        if (baseURL !== undefined && typeof baseURL !== 'string') {
          throw createNodeError(
            'ERR_INVALID_ARG_TYPE',
            `The "baseURL" argument must be of type string.${P.formatReceived(baseURL)}`,
            TypeErrorCtor,
          );
        }
        const parsedOpts = validatePatternOptions(options);
        if (parsedOpts !== undefined) {
          realArgs = [input, baseURL, parsedOpts];
        } else if (baseURL !== undefined) {
          realArgs = [input, baseURL];
        } else {
          realArgs = [input];
        }
      }
    }
    const Ctor =
      RealURLPattern ||
      (RealURLPattern =
        typeof P.getIntrinsicURLPattern === 'function' ? P.getIntrinsicURLPattern() : P.URLPattern);
    const realInst = reflectConstruct(Ctor, realArgs, Ctor);
    this[kPatternBrand] = realInst;
  }

  for (const prop of [
    'protocol',
    'username',
    'password',
    'hostname',
    'port',
    'pathname',
    'search',
    'hash',
    'hasRegExpGroups',
  ]) {
    const getter = {
      g() {
        assertPatternThis(this);
        return this[kPatternBrand][prop];
      },
    }.g;
    setFuncName(getter, `get ${prop}`);
    objectDefineProperty(URLPattern.prototype, prop, {
      get: getter,
      enumerable: true,
      configurable: true,
    });
  }

  const patternExec = {
    exec(input, baseURL) {
      assertPatternThis(this);
      if (input !== undefined) validatePatternInput(input, 'input');
      if (baseURL !== undefined && typeof baseURL !== 'string') {
        throw createNodeError(
          'ERR_INVALID_ARG_TYPE',
          `The "baseURL" argument must be of type string.${P.formatReceived(baseURL)}`,
          TypeErrorCtor,
        );
      }
      if (arguments.length === 0) return this[kPatternBrand].exec();
      if (baseURL !== undefined) return this[kPatternBrand].exec(input, baseURL);
      return this[kPatternBrand].exec(input);
    },
  }.exec;

  const patternTest = {
    test(input, baseURL) {
      assertPatternThis(this);
      if (input !== undefined) validatePatternInput(input, 'input');
      if (baseURL !== undefined && typeof baseURL !== 'string') {
        throw createNodeError(
          'ERR_INVALID_ARG_TYPE',
          `The "baseURL" argument must be of type string.${P.formatReceived(baseURL)}`,
          TypeErrorCtor,
        );
      }
      if (arguments.length === 0) return this[kPatternBrand].test();
      if (baseURL !== undefined) return this[kPatternBrand].test(input, baseURL);
      return this[kPatternBrand].test(input);
    },
  }.test;

  objectDefineProperty(URLPattern.prototype, 'exec', {
    value: patternExec,
    writable: true,
    enumerable: true,
    configurable: true,
  });
  objectDefineProperty(URLPattern.prototype, 'test', {
    value: patternTest,
    writable: true,
    enumerable: true,
    configurable: true,
  });
  objectDefineProperty(URLPattern.prototype, symToStringTag, {
    value: 'URLPattern',
    writable: false,
    enumerable: false,
    configurable: true,
  });

  // Delete the uninitialized JS_PROP_AUTOINIT slot before defining the wrapper so
  // QuickJS JS_DefineProperty does not trigger JS_AutoInitProperty on cold start.
  delete globalThis.URLPattern;
  objectDefineProperty(globalThis, 'URLPattern', {
    value: URLPattern,
    writable: true,
    enumerable: false,
    configurable: true,
  });

  return { URL: URLCtor, URLSearchParams: WrappedURLSearchParams, URLPattern };
}
