// workerlet node:module, node:net (pure IP), node:os, node:tty, node:console,
// and node:constants implementations (PROTO-ISO-01).

export function createMiscModules(P, native, globalsState, utilModule) {
  const {
    TypeError: TypeErrorCtor,
    objectFreeze,
    arraySlice,
    stringSplit,
    stringIndexOf,
    stringStartsWith,
    stringCharCodeAt,
    regexpTest,
    createNodeError,
    console: globalConsole,
  } = P;

  // ---- node:module ----
  const builtinModules = objectFreeze(native.listBuiltinModules());

  function isBuiltin(moduleName) {
    if (typeof moduleName !== 'string') return false;
    return native.isBuiltinModule(moduleName);
  }

  function createRequire(_filename) {
    function require(id) {
      if (typeof id !== 'string' || id.length === 0) {
        throw createNodeError(
          'ERR_INVALID_ARG_TYPE',
          'The "id" argument must be a non-empty string.',
          TypeErrorCtor,
        );
      }
      const mod = native.getBuiltinModule(id);
      if (mod !== undefined) {
        return globalsState.selectPublicBuiltinExport(id, mod);
      }
      if (native.isBuiltinModule(id) || stringStartsWith(id, 'node:')) {
        const canonical = stringStartsWith(id, 'node:') ? id : `node:${id}`;
        throw createNodeError(
          'ERR_UNSUPPORTED_NODE_MODULE',
          `Node.js built-in module is not supported in workerlet: ${canonical}`,
        );
      }
      throw createNodeError(
        'ERR_MODULE_NOT_FOUND',
        `Cannot find module '${id}' (filesystem require is unavailable in workerlet)`,
      );
    }
    require.resolve = function resolve(id) {
      if (typeof id === 'string') {
        if (native.getBuiltinModule(id) !== undefined) return id;
        if (native.isBuiltinModule(id) || stringStartsWith(id, 'node:')) {
          const canonical = stringStartsWith(id, 'node:') ? id : `node:${id}`;
          throw createNodeError(
            'ERR_UNSUPPORTED_NODE_MODULE',
            `Node.js built-in module is not supported in workerlet: ${canonical}`,
          );
        }
      }
      throw createNodeError('ERR_MODULE_NOT_FOUND', `Cannot resolve module '${id}'`);
    };
    require.cache = { __proto__: null };
    require.extensions = { __proto__: null };
    require.main = undefined;
    return require;
  }

  function Module(id = '', parent = null) {
    this.id = id;
    this.path = '/';
    this.exports = {};
    this.parent = parent;
    this.filename = null;
    this.loaded = false;
    this.children = [];
    this.paths = [];
  }
  Module.Module = Module;
  Module.builtinModules = builtinModules;
  Module.isBuiltin = isBuiltin;
  Module.createRequire = createRequire;
  const moduleModule = {
    default: Module,
    Module,
    builtinModules,
    isBuiltin,
    createRequire,
  };

  // ---- node:net (pure IP validators; sockets fail-closed) ----
  function coerceIpInput(input) {
    if (typeof input === 'string') return input;
    if (input === null || input === undefined) return '';
    if (typeof input === 'symbol') {
      throw new TypeErrorCtor('Cannot convert a Symbol value to a string');
    }
    return P.String(input);
  }

  function isIPv4(input) {
    const str = coerceIpInput(input);
    if (str.length < 7 || str.length > 15) return false;
    const parts = stringSplit(str, '.');
    if (parts.length !== 4) return false;
    for (let i = 0; i < 4; i++) {
      const part = parts[i];
      if (part.length === 0 || part.length > 3) return false;
      if (part.length > 1 && stringCharCodeAt(part, 0) === 48) return false;
      let val = 0;
      for (let j = 0; j < part.length; j++) {
        const cc = stringCharCodeAt(part, j);
        if (cc < 48 || cc > 57) return false;
        val = val * 10 + (cc - 48);
      }
      if (val > 255) return false;
    }
    return true;
  }

  function isHexGroup(s) {
    if (s.length < 1 || s.length > 4) return false;
    for (let i = 0; i < s.length; i++) {
      const cc = stringCharCodeAt(s, i);
      const ok = (cc >= 48 && cc <= 57) || (cc >= 65 && cc <= 70) || (cc >= 97 && cc <= 102);
      if (!ok) return false;
    }
    return true;
  }

  function isValidZoneId(zone) {
    if (zone.length === 0) return false;
    for (let i = 0; i < zone.length; i++) {
      const cc = stringCharCodeAt(zone, i);
      const ok =
        (cc >= 48 && cc <= 57) ||
        (cc >= 65 && cc <= 90) ||
        (cc >= 97 && cc <= 122) ||
        cc === 45 ||
        cc === 46 ||
        cc === 58 ||
        cc === 95;
      if (!ok) return false;
    }
    return true;
  }

  function isIPv6(input) {
    const str = coerceIpInput(input);
    if (str.length < 2) return false;
    const zoneIdx = stringIndexOf(str, '%');
    if (zoneIdx >= 0) {
      const zone = P.stringSlice(str, zoneIdx + 1);
      if (!isValidZoneId(zone)) return false;
    }
    const addr = zoneIdx >= 0 ? P.stringSlice(str, 0, zoneIdx) : str;
    if (addr.length < 2) return false;
    const doubleColon = stringIndexOf(addr, '::');
    if (doubleColon !== -1) {
      if (stringIndexOf(addr, '::', doubleColon + 2) !== -1) return false;
      if (doubleColon > 0 && stringCharCodeAt(addr, doubleColon - 1) === 58) return false;
      if (doubleColon + 2 < addr.length && stringCharCodeAt(addr, doubleColon + 2) === 58) {
        return false;
      }
    }
    const halves = doubleColon !== -1 ? stringSplit(addr, '::') : [addr];
    const left = halves[0].length > 0 ? stringSplit(halves[0], ':') : [];
    const right = halves.length === 2 && halves[1].length > 0 ? stringSplit(halves[1], ':') : [];
    let groups = 0;
    for (let i = 0; i < left.length; i++) {
      if (doubleColon === -1 && i === left.length - 1 && stringIndexOf(left[i], '.') !== -1) {
        if (!isIPv4(left[i])) return false;
        groups += 2;
      } else {
        if (!isHexGroup(left[i])) return false;
        groups += 1;
      }
    }
    for (let i = 0; i < right.length; i++) {
      if (i === right.length - 1 && stringIndexOf(right[i], '.') !== -1) {
        if (!isIPv4(right[i])) return false;
        groups += 2;
      } else {
        if (!isHexGroup(right[i])) return false;
        groups += 1;
      }
    }
    return doubleColon !== -1 ? groups < 8 : groups === 8;
  }

  function isIP(input) {
    if (isIPv4(input)) return 4;
    if (isIPv6(input)) return 6;
    return 0;
  }

  function notImplementedNet(name) {
    return function unsupportedNet() {
      throw createNodeError(
        'ERR_METHOD_NOT_IMPLEMENTED',
        `net.${name} is not implemented in workerlet`,
      );
    };
  }

  const netModule = {
    isIP,
    isIPv4,
    isIPv6,
    Socket: notImplementedNet('Socket'),
    Server: notImplementedNet('Server'),
    connect: notImplementedNet('connect'),
    createConnection: notImplementedNet('createConnection'),
    createServer: notImplementedNet('createServer'),
    BlockList: notImplementedNet('BlockList'),
    SocketAddress: notImplementedNet('SocketAddress'),
  };
  netModule.default = netModule;

  // ---- node:os (deterministic virtual constants; host introspection fail-closed) ----
  function unsupportedOs(name) {
    return function unsupportedOsFn() {
      throw createNodeError(
        'ERR_UNSUPPORTED_OPERATION',
        `os.${name}() is not supported in workerlet`,
      );
    };
  }

  const osConstants = objectFreeze({
    signals: objectFreeze({ SIGINT: 2, SIGTERM: 15, SIGKILL: 9 }),
    errno: objectFreeze({
      EACCES: 13,
      EADDRINUSE: 98,
      ECONNREFUSED: 111,
      ECONNRESET: 104,
      ENOENT: 2,
      ETIMEDOUT: 110,
    }),
  });

  const osModule = {
    EOL: '\n',
    devNull: '/dev/null',
    platform: () => 'linux',
    type: () => 'Linux',
    arch: () => native.arch || 'x64',
    endianness: () => 'LE',
    tmpdir: () => '/tmp',
    cpus: () => [],
    uptime: () => P.performance.now() / 1000,
    constants: osConstants,
    homedir: unsupportedOs('homedir'),
    userInfo: unsupportedOs('userInfo'),
    networkInterfaces: unsupportedOs('networkInterfaces'),
    hostname: unsupportedOs('hostname'),
    totalmem: unsupportedOs('totalmem'),
    freemem: unsupportedOs('freemem'),
    loadavg: unsupportedOs('loadavg'),
  };
  osModule.default = osModule;

  // ---- node:tty ----
  const ttyModule = {
    isatty: () => false,
    ReadStream: function ReadStream() {
      throw createNodeError(
        'ERR_UNSUPPORTED_OPERATION',
        'tty.ReadStream is not supported in workerlet',
      );
    },
    WriteStream: function WriteStream() {
      throw createNodeError(
        'ERR_UNSUPPORTED_OPERATION',
        'tty.WriteStream is not supported in workerlet',
      );
    },
  };
  ttyModule.default = ttyModule;

  // ---- node:console ----
  function formatConsoleLine(args) {
    if (utilModule && typeof utilModule.format === 'function') {
      return `${P.reflectApply(utilModule.format, undefined, args)}\n`;
    }
    const parts = [];
    for (let i = 0; i < args.length; i++) {
      const a = args[i];
      P.arrayPush(parts, typeof a === 'string' ? a : P.String(a));
    }
    return `${P.arrayJoin(parts, ' ')}\n`;
  }

  const consoleErrorState = new P.WeakMap();

  function writeConsoleStream(stream, data, ignoreErrors) {
    if (!ignoreErrors) {
      stream.write(data);
      return;
    }
    const hasEmitter = typeof stream.on === 'function' && typeof stream.off === 'function';
    if (!hasEmitter) {
      try {
        stream.write(data);
      } catch {
        // ignoreErrors: true suppresses synchronous write errors per Node Console semantics.
      }
      return;
    }
    let entry = P.weakMapGet(consoleErrorState, stream);
    if (!entry) {
      entry = { pending: 0, listener: () => {}, attached: false, cleanupQueued: false };
      P.weakMapSet(consoleErrorState, stream, entry);
    }
    if (!entry.attached) {
      entry.attached = true;
      stream.on('error', entry.listener);
    }
    const finishOne = () => {
      if (entry.pending > 0) entry.pending--;
      if (entry.pending === 0 && !entry.cleanupQueued) {
        entry.cleanupQueued = true;
        // Defer removal by two nextTicks because Writable.onwriteError invokes
        // the write callback before calling errorOrDestroy() (which queues the
        // 'error' event onto the next tick).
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
    entry.pending++;
    const isNodeWritable = Boolean(stream._writableState);
    try {
      if (isNodeWritable) {
        let settled = false;
        const done = () => {
          if (settled) return;
          settled = true;
          finishOne();
        };
        stream.write(data, done);
      } else {
        stream.write(data);
        finishOne();
      }
    } catch {
      finishOne();
    }
  }

  class Console {
    constructor(stdout, stderr, ignoreErrors = true) {
      if (
        stdout &&
        typeof stdout === 'object' &&
        typeof stdout.write !== 'function' &&
        'stdout' in stdout
      ) {
        const opts = stdout;
        stdout = P.getOpt(opts, 'stdout');
        stderr = P.getOpt(opts, 'stderr');
        const optIgnore = P.getOpt(opts, 'ignoreErrors');
        ignoreErrors = optIgnore === undefined ? true : optIgnore;
      }
      if (!stdout || typeof stdout.write !== 'function') {
        throw P.invalidArgType('stdout', 'WritableStream', stdout);
      }
      if (stderr !== undefined && (!stderr || typeof stderr.write !== 'function')) {
        throw P.invalidArgType('stderr', 'WritableStream', stderr);
      }
      this._stdout = stdout;
      this._stderr = stderr || stdout;
      this._ignoreErrors = Boolean(ignoreErrors);
    }
    log(...args) {
      writeConsoleStream(this._stdout, formatConsoleLine(args), this._ignoreErrors);
    }
    info(...args) {
      writeConsoleStream(this._stdout, formatConsoleLine(args), this._ignoreErrors);
    }
    debug(...args) {
      writeConsoleStream(this._stdout, formatConsoleLine(args), this._ignoreErrors);
    }
    warn(...args) {
      writeConsoleStream(this._stderr, formatConsoleLine(args), this._ignoreErrors);
    }
    error(...args) {
      writeConsoleStream(this._stderr, formatConsoleLine(args), this._ignoreErrors);
    }
    trace(...args) {
      writeConsoleStream(this._stderr, `Trace: ${formatConsoleLine(args)}`, this._ignoreErrors);
    }
    assert(cond, ...args) {
      if (!cond) {
        writeConsoleStream(
          this._stderr,
          `Assertion failed: ${formatConsoleLine(args)}`,
          this._ignoreErrors,
        );
      }
    }
  }
  const consoleModule = {
    Console,
    log: (...a) => P.reflectApply(globalConsole.log, globalConsole, a),
    info: (...a) => P.reflectApply(globalConsole.info, globalConsole, a),
    warn: (...a) => P.reflectApply(globalConsole.warn, globalConsole, a),
    error: (...a) => P.reflectApply(globalConsole.error, globalConsole, a),
    debug: (...a) => P.reflectApply(globalConsole.debug, globalConsole, a),
    trace: (...a) => P.reflectApply(globalConsole.trace, globalConsole, a),
    assert: (c, ...a) => P.reflectApply(globalConsole.assert, globalConsole, P.arrayConcat([c], a)),
    dir: (...a) => P.reflectApply(globalConsole.dir, globalConsole, a),
    time: (...a) => P.reflectApply(globalConsole.time, globalConsole, a),
    timeEnd: (...a) => P.reflectApply(globalConsole.timeEnd, globalConsole, a),
  };
  consoleModule.default = consoleModule;

  // ---- node:constants ----
  const constantsModule = objectFreeze({
    ...osConstants.errno,
    ...osConstants.signals,
    RSA_PKCS1_PADDING: 1,
    RSA_NO_PADDING: 3,
    RSA_PKCS1_OAEP_PADDING: 4,
    RSA_PKCS1_PSS_PADDING: 6,
    RSA_PSS_SALTLEN_DIGEST: -1,
    RSA_PSS_SALTLEN_MAX_SIGN: -2,
    RSA_PSS_SALTLEN_AUTO: -2,
    default: undefined,
  });
  const constantsExport = { ...constantsModule, default: constantsModule };

  return {
    moduleModule,
    netModule,
    osModule,
    ttyModule,
    consoleModule,
    constantsModule: constantsExport,
  };
}
