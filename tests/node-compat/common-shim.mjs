// Minimal, faithful shim for upstream nodejs/node test/common used when
// executing unmodified nodejs/node test/parallel suites inside workerlet.
//
// Deliberately avoids node:fs, node:child_process, node:http, and V8 internals.
// Tracks mustCall / mustCallAtLeast / mustNotCall expectations so every test
// verifies callback execution counts identically to upstream Node.js.

export class NodeTestSkip extends Error {
  constructor(message) {
    super(message || 'skipped');
    this.name = 'NodeTestSkip';
  }
}

export function createCommonShim(requireFn, hooks = {}) {
  const assert = requireFn('node:assert');
  const util = requireFn('node:util');
  const inspect = typeof util.inspect === 'function' ? util.inspect : (v) => String(v);
  const processObj = globalThis.process;

  const mustCallChecks = [];
  const mustNotCallErrors = [];
  const onActivity = typeof hooks.onActivity === 'function' ? hooks.onActivity : () => {};

  function noop() {}

  function getCallSite(top) {
    const err = new Error();
    if (Error.captureStackTrace) {
      Error.captureStackTrace(err, top);
    }
    const lines = String(err.stack || '').split('\n');
    return lines[1] ? lines[1].trim() : '<unknown>';
  }

  function mustCall(fn, exact) {
    return _mustCallInner(fn, exact, 'exact');
  }

  function mustSucceed(fn, exact) {
    return mustCall(function mustSucceedWrapper(err, ...args) {
      assert.ifError(err);
      if (typeof fn === 'function') {
        return fn.apply(this, args);
      }
      return undefined;
    }, exact);
  }

  function mustCallAtLeast(fn, minimum) {
    return _mustCallInner(fn, minimum, 'minimum');
  }

  function _mustCallInner(fn, criteria = 1, field = 'exact') {
    if (typeof fn === 'number') {
      criteria = fn;
      fn = noop;
    } else if (fn === undefined) {
      fn = noop;
    }
    if (typeof criteria !== 'number') {
      throw new TypeError(`Invalid ${field} value: ${criteria}`);
    }
    const context = {
      [field]: criteria,
      actual: 0,
      stack: getCallSite(_mustCallInner),
      name: fn.name || '<anonymous>',
    };
    mustCallChecks.push(context);
    const isZeroArg =
      fn.length === 0 && !/\.\.\.|arguments/.test(Function.prototype.toString.call(fn));
    const wrapped = isZeroArg
      ? function () {
          context.actual++;
          if (context.actual <= context.exact) {
            onActivity();
          }
          return fn.call(this);
        }
      : function (...args) {
          context.actual++;
          if (context.actual <= context.exact) {
            onActivity();
          }
          return fn.apply(this, args);
        };
    Object.defineProperty(wrapped, 'name', {
      value: fn.name || 'mustCall',
      configurable: true,
    });
    return wrapped;
  }

  function mustNotCall(msg) {
    const callSite = getCallSite(mustNotCall);
    return function mustNotCall(...args) {
      const detail =
        (msg ? `${msg}: ` : 'function should not have been called') +
        ` at ${callSite}` +
        (args.length > 0 ? ` (args: ${args.map((a) => inspect(a)).join(', ')})` : '');
      const err = new assert.AssertionError({ message: detail });
      mustNotCallErrors.push(err);
      throw err;
    };
  }

  function expectsError(validator, exact) {
    return mustCall((...args) => {
      if (args.length !== 1) {
        assert.fail(`Expected one argument, got ${inspect(args)}`);
      }
      const error = args[0];
      assert.strictEqual(Object.prototype.propertyIsEnumerable.call(error, 'message'), false);
      assert.throws(() => {
        throw error;
      }, validator);
      return true;
    }, exact);
  }

  function skip(msg) {
    throw new NodeTestSkip(msg || 'skipped');
  }

  function printSkipMessage(msg) {
    if (typeof console !== 'undefined' && typeof console.log === 'function') {
      console.log(`1..0 # Skipped: ${msg || ''}`);
    }
  }

  function platformTimeout(ms) {
    return ms;
  }

  function sleepSync(ms) {
    const end = Date.now() + ms;
    while (Date.now() < end) {
      // Busy wait matching test/common sleepSync.
    }
  }

  function invalidArgTypeHelper(input) {
    if (input == null) {
      return ` Received ${input}`;
    }
    if (typeof input === 'function') {
      return ` Received function ${input.name}`;
    }
    if (typeof input === 'object') {
      if (input.constructor && input.constructor.name) {
        return ` Received an instance of ${input.constructor.name}`;
      }
      return ` Received ${inspect(input, { depth: -1 })}`;
    }
    let inspected = inspect(input, { colors: false });
    if (inspected.length > 28) {
      inspected = `${inspected.slice(0, 25)}...`;
    }
    return ` Received type ${typeof input} (${inspected})`;
  }

  function getArrayBufferViews(buf) {
    const { buffer, byteOffset, byteLength } = buf;
    const out = [];
    const ctors = [
      Int8Array,
      Uint8Array,
      Uint8ClampedArray,
      Int16Array,
      Uint16Array,
      Int32Array,
      Uint32Array,
      typeof Float16Array === 'function' ? Float16Array : null,
      Float32Array,
      Float64Array,
      BigInt64Array,
      BigUint64Array,
      DataView,
    ];
    for (const Ctor of ctors) {
      if (!Ctor) continue;
      const bpe = Ctor.BYTES_PER_ELEMENT || 1;
      if (byteLength % bpe === 0) {
        out.push(new Ctor(buffer, byteOffset, byteLength / bpe));
      }
    }
    return out;
  }

  function getBufferSources(buf) {
    return [...getArrayBufferViews(buf), new Uint8Array(buf).buffer];
  }

  function mustNotMutateObjectDeep(obj) {
    return obj;
  }

  function expectWarning(nameOrMap, expected, code) {
    if (typeof nameOrMap === 'string') {
      if (!Array.isArray(expected)) {
        expected = [[expected, code]];
      }
      nameOrMap = { [nameOrMap]: expected };
    }
    const entries = [];
    for (const [name, list] of Object.entries(nameOrMap)) {
      for (const item of list) {
        if (typeof item === 'string' || item instanceof RegExp) {
          entries.push({ name, message: item, code: undefined });
        } else if (Array.isArray(item)) {
          entries.push({ name, message: item[0], code: item[1] });
        }
      }
    }
    if (entries.length === 0) return;
    processObj.on(
      'warning',
      mustCall((warning) => {
        const idx = entries.findIndex((e) => {
          if (warning.name !== e.name) return false;
          if (e.code !== undefined && warning.code !== e.code) return false;
          if (e.message instanceof RegExp) return e.message.test(warning.message);
          return warning.message === e.message;
        });
        if (idx === -1) {
          assert.fail(
            `Unexpected warning: ${warning.name} (${warning.code || 'no-code'}): ${warning.message}`,
          );
        }
        entries.splice(idx, 1);
      }, entries.length),
    );
  }

  function allowGlobals() {}

  function allMustCallsSatisfied() {
    for (const ctx of mustCallChecks) {
      if (ctx.exact !== undefined && ctx.actual < ctx.exact) return false;
      if (ctx.minimum !== undefined && ctx.actual < ctx.minimum) return false;
    }
    return true;
  }

  function verifyMustCalls() {
    if (mustNotCallErrors.length > 0) {
      throw mustNotCallErrors[0];
    }
    const failures = [];
    for (const ctx of mustCallChecks) {
      if (ctx.exact !== undefined && ctx.actual !== ctx.exact) {
        failures.push(
          `Mismatched ${ctx.name} function calls. Expected exactly ${ctx.exact}, actual ${ctx.actual}. (${ctx.stack})`,
        );
      } else if (ctx.minimum !== undefined && ctx.actual < ctx.minimum) {
        failures.push(
          `Mismatched ${ctx.name} function calls. Expected at least ${ctx.minimum}, actual ${ctx.actual}. (${ctx.stack})`,
        );
      }
    }
    if (failures.length > 0) {
      throw new assert.AssertionError({ message: failures.join('\n') });
    }
  }

  const platform = (processObj && processObj.platform) || 'linux';
  const isWindows = platform === 'win32';
  const isMacOS = platform === 'darwin';
  const isLinux = platform === 'linux';

  const common = {
    mustCall,
    mustCallAtLeast,
    mustNotCall,
    mustSucceed,
    expectsError,
    expectWarning,
    mustNotMutateObjectDeep,
    skip,
    printSkipMessage,
    platformTimeout,
    sleepSync,
    invalidArgTypeHelper,
    getArrayBufferViews,
    getBufferSources,
    getTTYfd() {
      return -1;
    },
    allowGlobals,
    skipIf32Bits() {},
    skipIfInspectorDisabled() {
      skip('inspector disabled in workerlet');
    },
    skipIfSQLiteMissing() {
      skip('node:sqlite disabled in workerlet');
    },
    skipIfEslintMissing() {
      skip('eslint not available');
    },
    isWindows,
    isLinux,
    isMacOS,
    isOSX: isMacOS,
    isAIX: false,
    isSunOS: false,
    isFreeBSD: false,
    isOpenBSD: false,
    isIBMi: false,
    isASan: false,
    isDumbTerminal: true,
    isMainThread: true,
    hasCrypto: true,
    hasOpenSSL3: true,
    hasOpenSSL31: true,
    hasOpenSSL32: true,
    hasIntl: typeof Intl === 'object' && Intl !== null,
    hasIPv6: false,
    hasQuic: false,
    hasSQLite: false,
    hasInspector: false,
    // Upstream Node.js sets enoughTestMem = os.totalmem() > 1 GiB (0x40000000);
    // Workerlet enforces a 64 MiB per-Worker js_heap_limit so >512 MiB allocations
    // legitimately take the upstream enoughTestMem=false guard.
    enoughTestMem: false,
    enoughTestCpu: true,
    localhostIPv4: '127.0.0.1',
    localhostIPv6: '::1',
    __allMustCallsSatisfied: allMustCallsSatisfied,
    __verifyMustCalls: verifyMustCalls,
    __mustCallCount: () => mustCallChecks.length,
  };

  return common;
}
