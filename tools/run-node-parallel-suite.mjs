#!/usr/bin/env node
// workerlet upstream nodejs/node test/parallel compatibility runner & gate.
//
// Runs unmodified test/parallel suites matching workerlet's supported node:*
// modules inside isolated workerlet + workerlet-core Workers with
// compatibility.flags = ["nodejs_compat"], while cleanly skipping tests for
// unsupported Node.js modules, internal V8/Node CLI flags, or host-OS fixtures.

import assert from 'node:assert/strict';
import { execFileSync, spawn } from 'node:child_process';
import crypto from 'node:crypto';
import fs from 'node:fs';
import http from 'node:http';
import os from 'node:os';
import path from 'node:path';
import { setTimeout as delay } from 'node:timers/promises';
import { fileURLToPath } from 'node:url';
import { parseArgs } from 'node:util';
import * as acorn from 'acorn';
import { build } from 'esbuild';

const HERE = path.dirname(fileURLToPath(import.meta.url));
export const REPO_ROOT = path.resolve(HERE, '..');
export const DEFAULT_MANIFEST_PATH = path.join(REPO_ROOT, 'tests', 'node-compat', 'manifest.json');
export const COMMON_SHIM_PATH = path.join(REPO_ROOT, 'tests', 'node-compat', 'common-shim.mjs');

export const SUPPORTED_MODULES = new Set([
  'assert',
  'assert/strict',
  'async_hooks',
  'buffer',
  'console',
  'constants',
  'crypto',
  'diagnostics_channel',
  'events',
  'module',
  'net',
  'os',
  'path',
  'path/posix',
  'path/win32',
  'perf_hooks',
  'process',
  'querystring',
  'stream',
  'stream/consumers',
  'stream/promises',
  'stream/web',
  'string_decoder',
  'timers',
  'timers/promises',
  'tty',
  'url',
  'util',
  'util/types',
  'zlib',
]);

export const MODULE_PREFIX_RULES = [
  ['assert', /^test-assert/],
  ['async_hooks', /^test-async-local-storage|^test-async-hooks/],
  ['buffer', /^test-buffer/],
  ['console', /^test-console/],
  ['constants', /^test-constants/],
  ['crypto', /^test-crypto/],
  ['diagnostics_channel', /^test-diagnostics-channel/],
  ['events', /^test-event(s|-|emitter|target)/],
  ['module', /^test-module-isbuiltin/],
  ['net', /^test-net-isip/],
  ['os', /^test-os/],
  ['path', /^test-path/],
  ['perf_hooks', /^test-perf-hooks|^test-performance/],
  ['process', /^test-process/],
  ['querystring', /^test-querystring/],
  ['stream', /^test-stream|^test-webstreams|^test-readable|^test-writable/],
  ['string_decoder', /^test-string-decoder/],
  [
    'timers',
    /^test-timers|^test-set-?timeout|^test-set-?interval|^test-set-?immediate|^test-clear-?immediate/,
  ],
  ['tty', /^test-tty/],
  ['url', /^test-url|^test-whatwg-url/],
  ['util', /^test-util/],
  ['zlib', /^test-zlib/],
];

function detectNonIsolateCapability(sourceText) {
  const clean = stripShebang(sourceText);
  let ast;
  try {
    ast = acorn.parse(clean, {
      ecmaVersion: 'latest',
      sourceType: 'script',
      allowReturnOutsideFunction: true,
    });
  } catch {
    try {
      ast = acorn.parse(clean, { ecmaVersion: 'latest', sourceType: 'module' });
    } catch {
      return null;
    }
  }
  let found = null;
  const walk = (node) => {
    if (found || !node || typeof node !== 'object') return;
    if (
      node.type === 'MemberExpression' &&
      !node.computed &&
      node.property &&
      node.property.type === 'Identifier'
    ) {
      const obj = node.object && node.object.type === 'Identifier' ? node.object.name : null;
      const prop = node.property.name;
      if (obj === 'net' && prop === 'createServer') {
        found = 'non-isolate-cap:net.createServer';
        return;
      }
      if (
        obj === 'process' &&
        (prop === 'exit' || prop === 'kill' || prop === 'dlopen' || prop === 'binding')
      ) {
        found = `non-isolate-cap:process.${prop}`;
        return;
      }
      if (obj === 'os' && (prop === 'getPriority' || prop === 'setPriority')) {
        found = `non-isolate-cap:os.${prop}`;
        return;
      }
      if (obj === 'Error' && prop === 'prepareStackTrace') {
        found = 'non-isolate-cap:Error.prepareStackTrace';
        return;
      }
      if (obj === 'util' && prop === 'getCallSites') {
        found = 'non-isolate-cap:util.getCallSites';
        return;
      }
      if (obj === 'common' && prop === 'spawnPromisified') {
        found = 'non-isolate-cap:child_process.spawn';
        return;
      }
    }
    if (
      node.type === 'CallExpression' &&
      node.arguments &&
      node.arguments.length >= 2 &&
      node.arguments[0].type === 'UnaryExpression' &&
      node.arguments[0].operator === 'typeof' &&
      node.arguments[0].argument &&
      node.arguments[0].argument.type === 'Identifier' &&
      node.arguments[0].argument.name === 'EventSource' &&
      node.arguments[1].type === 'Literal' &&
      node.arguments[1].value === 'undefined'
    ) {
      found = 'non-isolate-cap:node-flag.EventSource-disabled';
      return;
    }
    if (
      node.type === 'VariableDeclarator' &&
      node.id &&
      node.id.type === 'ObjectPattern' &&
      node.init &&
      node.init.type === 'CallExpression'
    ) {
      const arg0 = node.init.arguments && node.init.arguments[0];
      if (arg0 && arg0.type === 'Literal' && typeof arg0.value === 'string') {
        const mod = arg0.value.replace(/^node:/, '');
        for (const p of node.id.properties) {
          if (p.type !== 'Property' || !p.key || p.key.type !== 'Identifier') continue;
          if (mod === 'net' && p.key.name === 'createServer') {
            found = 'non-isolate-cap:net.createServer';
            return;
          }
          if (mod === 'os' && (p.key.name === 'getPriority' || p.key.name === 'setPriority')) {
            found = `non-isolate-cap:os.${p.key.name}`;
            return;
          }
          if (mod === 'util' && p.key.name === 'getCallSites') {
            found = 'non-isolate-cap:util.getCallSites';
            return;
          }
        }
      }
    }
    if (node.type === 'ImportDeclaration' && node.source && typeof node.source.value === 'string') {
      const mod = node.source.value.replace(/^node:/, '');
      for (const s of node.specifiers) {
        if (s.type !== 'ImportSpecifier') continue;
        const name = s.imported.type === 'Identifier' ? s.imported.name : s.imported.value;
        if (mod === 'net' && name === 'createServer') {
          found = 'non-isolate-cap:net.createServer';
          return;
        }
        if (mod === 'os' && (name === 'getPriority' || name === 'setPriority')) {
          found = `non-isolate-cap:os.${name}`;
          return;
        }
        if (mod === 'util' && name === 'getCallSites') {
          found = 'non-isolate-cap:util.getCallSites';
          return;
        }
      }
    }
    for (const k of Object.keys(node)) {
      if (k === 'start' || k === 'end' || k === 'type') continue;
      const v = node[k];
      if (Array.isArray(v)) {
        for (const item of v) walk(item);
      } else if (v && typeof v.type === 'string') {
        walk(v);
      }
    }
  };
  walk(ast);
  return found;
}

export function classifyParallelFile(filename, sourceText) {
  let moduleBucket = null;
  for (const [name, re] of MODULE_PREFIX_RULES) {
    if (re.test(filename)) {
      moduleBucket = name;
      break;
    }
  }
  if (!moduleBucket) {
    return { runnable: false, bucket: null, skipReason: 'unsupported-module' };
  }
  if (/^\/\/\s*Flags:/m.test(sourceText)) {
    return { runnable: false, bucket: moduleBucket, skipReason: 'requires-node-flags' };
  }

  const deps = new Set();
  for (const m of sourceText.matchAll(/\brequire\s*\(\s*['"]([^'"]+)['"]\s*\)/g)) deps.add(m[1]);
  for (const m of sourceText.matchAll(/\bfrom\s+['"]([^'"]+)['"]/g)) deps.add(m[1]);
  for (const m of sourceText.matchAll(/\bimport\s+['"]([^'"]+)['"]/g)) deps.add(m[1]);
  for (const m of sourceText.matchAll(/\bimport\s*\(\s*['"]([^'"]+)['"]\s*\)/g)) deps.add(m[1]);

  for (const dep of deps) {
    if (dep === '../common' || dep === '../common/index.js' || dep === '../common/index.mjs') {
      continue;
    }
    if (dep.startsWith('.') || dep.startsWith('/')) {
      return { runnable: false, bucket: moduleBucket, skipReason: `helper-fixture:${dep}` };
    }
    const norm = dep.startsWith('node:') ? dep.slice(5) : dep;
    if (!SUPPORTED_MODULES.has(norm)) {
      return { runnable: false, bucket: moduleBucket, skipReason: `unsupported-dep:${norm}` };
    }
  }
  const nonIsolate = detectNonIsolateCapability(sourceText);
  if (nonIsolate) {
    return { runnable: false, bucket: moduleBucket, skipReason: nonIsolate };
  }
  // V8 allocates an extra ECMAScript thrownawayCapability Promise inside `await`
  // (yielding a 4-promise asyncIds[0..3] graph); quickjs-turbo explicitly elides
  // thrownawayCapability (vendor/quickjs-turbo/quickjs.c:21566).
  if (
    /\basyncIds\s*\[\s*0\s*\]\s*\[\s*1\s*\]/.test(sourceText) &&
    /\basyncIds\s*\[\s*3\s*\]\s*\[\s*0\s*\]/.test(sourceText) &&
    /\basyncIds\s*\[\s*1\s*\]\s*\[\s*1\s*\]/.test(sourceText) &&
    /\basyncIds\s*\[\s*2\s*\]\s*\[\s*0\s*\]/.test(sourceText)
  ) {
    return {
      runnable: false,
      bucket: moduleBucket,
      skipReason: 'non-isolate-cap:v8-engine.async-await-throwaway-promise-graph',
    };
  }
  return { runnable: true, bucket: moduleBucket, skipReason: null };
}

function stripShebang(src) {
  if (src.startsWith('#!')) {
    const nl = src.indexOf('\n');
    return nl === -1 ? '' : '//' + src.slice(2);
  }
  return src;
}

const COMMON_SHIM_SOURCE = fs.readFileSync(COMMON_SHIM_PATH, 'utf8');

function buildHarnessHeader() {
  return `${COMMON_SHIM_SOURCE}

import * as _wlModuleMod from 'node:module';

function createRunnerHarness(testFilename, settleTimeoutMs = 3500) {
  const _origSetTimeout = globalThis.setTimeout;
  const _proc = process;
  const _origClearTimeout = globalThis.clearTimeout;
  const _origSetInterval = globalThis.setInterval;
  const _origClearInterval = globalThis.clearInterval;
  const _origSetImmediate = globalThis.setImmediate;
  const _origClearImmediate = globalThis.clearImmediate;
  const _origNextTick = _proc.nextTick ? _proc.nextTick.bind(_proc) : null;

  const activeTimers = new Set();
  const allTimers = new Set();
  const activeImmediates = new Set();
  const allImmediates = new Set();
  let pendingNextTicks = 0;
  let activePromiseTimers = 0;
  let lastActivityMs = Date.now();
  let hasUnhandledError = false;
  let unhandledError = undefined;

  let onIdlePoke = null;
  const markActivity = () => {
    lastActivityMs = Date.now();
    if (onIdlePoke) onIdlePoke();
  };

  const recordUnhandledError = (err) => {
    if (!hasUnhandledError) {
      hasUnhandledError = true;
      unhandledError = err;
      if (onIdlePoke) onIdlePoke();
    }
  };

  const _wlImportNs = (mod) => {
    if (mod === null || (typeof mod !== 'object' && typeof mod !== 'function')) {
      return { default: mod };
    }
    if (typeof mod === 'function') {
      const ns = Object.create(null);
      for (const k of Object.keys(mod)) ns[k] = mod[k];
      if (!('default' in ns)) ns.default = mod;
      return ns;
    }
    if ('default' in mod) return mod;
    return Object.assign(Object.create(null), mod, { default: mod });
  };

  const trackHandle = (handle, activeSet, allSet, isImmediate) => {
    if (handle == null) return handle;
    activeSet.add(handle);
    allSet.add(handle);
    if (typeof handle === 'object') {
      const origUnref = typeof handle.unref === 'function' ? handle.unref.bind(handle) : null;
      const origRef = typeof handle.ref === 'function' ? handle.ref.bind(handle) : null;
      const origRefresh = typeof handle.refresh === 'function' ? handle.refresh.bind(handle) : null;
      const origClose = typeof handle.close === 'function' ? handle.close.bind(handle) : null;
      handle.unref = function () {
        activeSet.delete(handle);
        if (origUnref) origUnref();
        markActivity();
        return this;
      };
      handle.ref = function () {
        if (!handle._destroyed && (isImmediate || handle._id > 0)) activeSet.add(handle);
        if (origRef) origRef();
        return this;
      };
      if (origRefresh) {
        handle.refresh = function () {
          if (handle.hasRef && handle.hasRef()) activeSet.add(handle);
          allSet.add(handle);
          origRefresh();
          markActivity();
          return this;
        };
      }
      if (origClose) {
        handle.close = function () {
          activeSet.delete(handle);
          allSet.delete(handle);
          origClose();
          markActivity();
          return this;
        };
      }
      if (typeof Symbol.dispose === 'symbol' && typeof handle[Symbol.dispose] === 'function') {
        const origDispose = handle[Symbol.dispose].bind(handle);
        handle[Symbol.dispose] = function () {
          activeSet.delete(handle);
          allSet.delete(handle);
          const r = origDispose();
          markActivity();
          return r;
        };
      }
    }
    return handle;
  };

  const removeTimerByIdOrHandle = (handle, activeSet, allSet) => {
    activeSet.delete(handle);
    allSet.delete(handle);
    if (typeof handle === 'number' || typeof handle === 'string') {
      const id = Number(handle);
      if (Number.isFinite(id)) {
        for (const h of allSet) {
          if (h && typeof h === 'object' && Number(h) === id) {
            activeSet.delete(h);
            allSet.delete(h);
          }
        }
      }
    }
  };

  const trackedSetTimeout = function setTimeout(fn, ms, ...args) {
    if (typeof fn !== 'function') {
      return _origSetTimeout(fn, ms, ...args);
    }
    markActivity();
    let handle;
    const wrapped = function () {
      activeTimers.delete(handle);
      allTimers.delete(handle);
      try {
        return Reflect.apply(fn, this, args);
      } catch (err) {
        if (!_proc.emit('uncaughtException', err)) recordUnhandledError(err);
      } finally {
        if (handle && handle._repeat && !handle._destroyed) {
          if (handle.hasRef && handle.hasRef()) activeTimers.add(handle);
          allTimers.add(handle);
        }
        markActivity();
      }
    };
    handle = _origSetTimeout(wrapped, ms);
    return trackHandle(handle, activeTimers, allTimers, false);
  };
  const trackedClearTimeout = function clearTimeout(handle) {
    removeTimerByIdOrHandle(handle, activeTimers, allTimers);
    const r = _origClearTimeout(handle);
    markActivity();
    return r;
  };

  const trackedSetInterval = function setInterval(fn, ms, ...args) {
    if (typeof fn !== 'function') {
      return _origSetInterval(fn, ms, ...args);
    }
    markActivity();
    let handle;
    const wrapped = function () {
      if (activeTimers.has(handle)) markActivity();
      try {
        return Reflect.apply(fn, this, args);
      } catch (err) {
        if (!_proc.emit('uncaughtException', err)) {
          activeTimers.delete(handle);
          allTimers.delete(handle);
          _origClearInterval(handle);
          recordUnhandledError(err);
        }
      } finally {
        if (handle && (handle._destroyed || handle._idleTimeout === -1 || handle._onTimeout === null)) {
          activeTimers.delete(handle);
          allTimers.delete(handle);
          markActivity();
        }
      }
    };
    handle = _origSetInterval(wrapped, ms);
    return trackHandle(handle, activeTimers, allTimers, false);
  };
  const trackedClearInterval = function clearInterval(handle) {
    removeTimerByIdOrHandle(handle, activeTimers, allTimers);
    return _origClearInterval(handle);
  };

  const trackedSetImmediate =
    typeof _origSetImmediate === 'function'
      ? function setImmediate(fn, ...args) {
          if (typeof fn !== 'function') {
            return _origSetImmediate(fn, ...args);
          }
          markActivity();
          let handle;
          const wrapped = function () {
            activeImmediates.delete(handle);
            allImmediates.delete(handle);
            markActivity();
            try {
              return Reflect.apply(fn, this, args);
            } catch (err) {
              if (!_proc.emit('uncaughtException', err)) recordUnhandledError(err);
            }
          };
          handle = _origSetImmediate(wrapped);
          return trackHandle(handle, activeImmediates, allImmediates, true);
        }
      : undefined;
  const trackedClearImmediate =
    typeof _origClearImmediate === 'function'
      ? function clearImmediate(handle) {
          activeImmediates.delete(handle);
          allImmediates.delete(handle);
          const r = _origClearImmediate(handle);
          markActivity();
          return r;
        }
      : undefined;

  const trackPromiseFn = (origFn) => {
    return function (...args) {
      activePromiseTimers++;
      markActivity();
      let p;
      try {
        p = origFn.apply(this, args);
      } catch (err) {
        activePromiseTimers--;
        markActivity();
        throw err;
      }
      if (p && typeof p.then === 'function') {
        const done = () => {
          activePromiseTimers--;
          markActivity();
        };
        p.then(done, done);
      } else {
        activePromiseTimers--;
        markActivity();
      }
      return p;
    };
  };

  // Preserve and track [util.promisify.custom] from the original timer functions.
  const promisifySym = Symbol.for('nodejs.util.promisify.custom');
  if (_origSetTimeout && typeof _origSetTimeout[promisifySym] === 'function') {
    Object.defineProperty(trackedSetTimeout, promisifySym, {
      value: trackPromiseFn(_origSetTimeout[promisifySym]),
      writable: true,
      enumerable: false,
      configurable: true,
    });
  }
  if (_origSetImmediate && typeof _origSetImmediate[promisifySym] === 'function' && trackedSetImmediate) {
    Object.defineProperty(trackedSetImmediate, promisifySym, {
      value: trackPromiseFn(_origSetImmediate[promisifySym]),
      writable: true,
      enumerable: false,
      configurable: true,
    });
  }

  globalThis.setTimeout = trackedSetTimeout;
  globalThis.clearTimeout = trackedClearTimeout;
  globalThis.setInterval = trackedSetInterval;
  globalThis.clearInterval = trackedClearInterval;
  if (trackedSetImmediate) {
    globalThis.setImmediate = trackedSetImmediate;
    globalThis.clearImmediate = trackedClearImmediate;
  }

  if (_origNextTick) {
    _proc.nextTick = function nextTick(fn, ...args) {
      if (typeof fn !== 'function') {
        return _origNextTick(fn, ...args);
      }
      pendingNextTicks++;
      markActivity();
      return _origNextTick(() => {
        pendingNextTicks--;
        markActivity();
        try {
          fn(...args);
        } catch (err) {
          if (!_proc.emit('uncaughtException', err)) recordUnhandledError(err);
        }
      });
    };
  }

  // PR31-P0-1 / PR31-RA-P1-7: capture ALL uncaught errors (including falsy values)
  // routed to globalThis ErrorEvent('error') / unhandledrejection.
  if (typeof globalThis.addEventListener === 'function') {
    globalThis.addEventListener('error', (event) => {
      event.preventDefault();
      if ('error' in event && event.error !== undefined) {
        recordUnhandledError(event.error);
      } else {
        recordUnhandledError(new Error(String(event.message || 'Uncaught error')));
      }
    });
    globalThis.addEventListener('unhandledrejection', (event) => {
      event.preventDefault();
      if (_proc.emit('unhandledRejection', event.reason, event.promise)) {
        return;
      }
      recordUnhandledError(event.reason);
    });
  }

  const baseRequire = _wlModuleMod.createRequire('file:///test/parallel/' + testFilename);
  // Patch node:timers and node:timers/promises exports to use tracked wrappers.
  const trackedTimersModule = {
    setTimeout: trackedSetTimeout,
    clearTimeout: trackedClearTimeout,
    setInterval: trackedSetInterval,
    clearInterval: trackedClearInterval,
    setImmediate: trackedSetImmediate,
    clearImmediate: trackedClearImmediate,
  };
  trackedTimersModule.default = trackedTimersModule;

  let trackedTimersPromisesModule = null;
  const getTrackedTimersPromises = () => {
    if (trackedTimersPromisesModule) return trackedTimersPromisesModule;
    const baseTp = baseRequire('node:timers/promises');
    const wrapAsyncIterInterval = (origSetInterval) => {
      return function setInterval(...args) {
        const iter = origSetInterval.apply(this, args);
        if (!iter || typeof iter[Symbol.asyncIterator] !== 'function') return iter;
        const origGetIter = iter[Symbol.asyncIterator].bind(iter);
        return {
          [Symbol.asyncIterator]() {
            const inner = origGetIter();
            const origNext = inner.next.bind(inner);
            return {
              next: trackPromiseFn(origNext),
              return: typeof inner.return === 'function' ? inner.return.bind(inner) : undefined,
              throw: typeof inner.throw === 'function' ? inner.throw.bind(inner) : undefined,
              [Symbol.asyncIterator]() {
                return this;
              },
            };
          },
        };
      };
    };
    const trackedScheduler = baseTp.scheduler
      ? Object.assign(Object.create(Object.getPrototypeOf(baseTp.scheduler)), {
          wait:
            typeof baseTp.scheduler.wait === 'function'
              ? trackPromiseFn(baseTp.scheduler.wait.bind(baseTp.scheduler))
              : undefined,
          yield:
            typeof baseTp.scheduler.yield === 'function'
              ? trackPromiseFn(baseTp.scheduler.yield.bind(baseTp.scheduler))
              : undefined,
        })
      : undefined;
    trackedTimersPromisesModule = {
      setTimeout: trackPromiseFn(baseTp.setTimeout),
      setImmediate: trackPromiseFn(baseTp.setImmediate),
      setInterval: wrapAsyncIterInterval(baseTp.setInterval),
      scheduler: trackedScheduler,
    };
    trackedTimersPromisesModule.default = trackedTimersPromisesModule;
    return trackedTimersPromisesModule;
  };
  trackedTimersModule.promises = getTrackedTimersPromises();

  let commonShim = null;
  const testRequire = function require(id) {
    if (id === '../common' || id === '../common/index.js' || id === '../common/index.mjs') {
      return commonShim;
    }
    if (id === 'timers' || id === 'node:timers') {
      return trackedTimersModule;
    }
    if (id === 'timers/promises' || id === 'node:timers/promises') {
      return getTrackedTimersPromises();
    }
    return baseRequire(id);
  };
  testRequire.resolve = baseRequire.resolve;
  commonShim = createCommonShim(testRequire, { onActivity: markActivity });

  const loopEmpty = () =>
    activeTimers.size === 0 &&
    activeImmediates.size === 0 &&
    pendingNextTicks === 0 &&
    activePromiseTimers === 0;

  const drainMicrotasksCb = (cb) => {
    let rem = 12;
    const step = () => {
      if (--rem <= 0) cb();
      else queueMicrotask(step);
    };
    queueMicrotask(step);
  };

  // Pre-allocate hard timeout BEFORE user code runs so it never triggers user
  // async_hooks (Timeout init/before/after) during normal test settlement.
  let hardTimeoutHandle = null;
  let hardTimeoutCb = null;
  const armHardTimeout = (timeoutMs = 3500) => {
    if (hardTimeoutHandle !== null) _origClearTimeout(hardTimeoutHandle);
    hardTimeoutHandle = _origSetTimeout(() => {
      hardTimeoutHandle = null;
      if (hardTimeoutCb) hardTimeoutCb();
    }, timeoutMs);
    if (hardTimeoutHandle && typeof hardTimeoutHandle.unref === 'function') {
      hardTimeoutHandle.unref();
    }
  };
  const disarmHardTimeout = () => {
    if (hardTimeoutHandle !== null) {
      _origClearTimeout(hardTimeoutHandle);
      hardTimeoutHandle = null;
    }
    hardTimeoutCb = null;
  };
  armHardTimeout(settleTimeoutMs);

  const settleCallback = (done) => {
    let finished = false;
    let checkQueued = false;
    let inBeforeExit = false;
    let beforeExitCount = 0;
    const finish = (err) => {
      if (finished) return;
      finished = true;
      onIdlePoke = null;
      disarmHardTimeout();
      done(err);
    };

    hardTimeoutCb = () => {
      if (hasUnhandledError) {
        finish(unhandledError);
        return;
      }
      finish(
        new Error(
          'Test timed out waiting for async settlement (activeTimers=' +
            activeTimers.size +
            ', activeImmediates=' +
            activeImmediates.size +
            ', pendingNextTicks=' +
            pendingNextTicks +
            ', activePromiseTimers=' +
            activePromiseTimers +
            ')',
        ),
      );
    };

    const scheduleCheck = () => {
      if (finished || checkQueued || inBeforeExit) return;
      checkQueued = true;
      drainMicrotasksCb(() => {
        checkQueued = false;
        if (finished || inBeforeExit) return;
        if (hasUnhandledError) {
          finish(unhandledError);
          return;
        }
        if (!loopEmpty()) return;
        if (
          !commonShim.__allMustCallsSatisfied() &&
          _proc.listenerCount('beforeExit') === 0 &&
          _proc.listenerCount('exit') === 0
        ) {
          return;
        }
        if (_proc.listenerCount('beforeExit') > 0 && beforeExitCount < 32) {
          beforeExitCount++;
          inBeforeExit = true;
          try {
            _proc.emit('beforeExit', 0);
          } catch (err) {
            inBeforeExit = false;
            finish(err);
            return;
          }
          drainMicrotasksCb(() => {
            inBeforeExit = false;
            if (finished) return;
            if (hasUnhandledError) {
              finish(unhandledError);
              return;
            }
            if (!loopEmpty()) return;
            finalizeExit();
          });
          return;
        }
        finalizeExit();
      });
    };

    const finalizeExit = () => {
      if (finished) return;
      if (hasUnhandledError) {
        finish(unhandledError);
        return;
      }
      if (_proc.listenerCount('exit') > 0) {
        try {
          _proc.emit('exit', 0);
        } catch (err) {
          finish(err);
          return;
        }
      }
      if (hasUnhandledError) {
        finish(unhandledError);
        return;
      }
      try {
        commonShim.__verifyMustCalls();
      } catch (err) {
        finish(err);
        return;
      }
      finish(null);
    };

    onIdlePoke = () => {
      if (!finished && (hasUnhandledError || loopEmpty())) {
        scheduleCheck();
      }
    };
    scheduleCheck();
  };

  const settleAsync = () =>
    new Promise((resolve, reject) => {
      settleCallback((err) => {
        if (err) reject(err);
        else resolve();
      });
    });

  const cleanupTimers = () => {
    disarmHardTimeout();
    onIdlePoke = null;
    for (const h of allTimers) _origClearTimeout(h);
    allTimers.clear();
    activeTimers.clear();
    for (const h of allImmediates) {
      if (_origClearImmediate) _origClearImmediate(h);
    }
    allImmediates.clear();
    activeImmediates.clear();
  };

  return {
    require: testRequire,
    common: commonShim,
    settleAsync,
    settleCallback,
    cleanupTimers,
    importNs: _wlImportNs,
    getUnhandledError: () => unhandledError,
  };
}
`;
}

function rewriteEsmImportsWithAcorn(code) {
  // PR31-P2-6: AST-based rewriting of static ImportDeclaration and dynamic
  // ImportExpression nodes via acorn (replaces brittle single-line regexes).
  const ast = acorn.parse(code, { ecmaVersion: 'latest', sourceType: 'module' });
  const replacements = [];
  let idx = 0;

  for (const node of ast.body) {
    if (node.type !== 'ImportDeclaration') continue;
    const spec = node.source.value;
    const tmpVar = `_wlImp${idx++}`;
    const stmts = [`const ${tmpVar} = require(${JSON.stringify(spec)});`];
    const namedParts = [];
    for (const s of node.specifiers) {
      if (s.type === 'ImportNamespaceSpecifier') {
        stmts.push(`const ${s.local.name} = ${tmpVar};`);
      } else if (s.type === 'ImportDefaultSpecifier') {
        stmts.push(
          `const ${s.local.name} = (${tmpVar} && ${tmpVar}.default !== undefined && typeof ${tmpVar} !== 'function') ? ${tmpVar}.default : ${tmpVar};`,
        );
      } else if (s.type === 'ImportSpecifier') {
        const importedName = s.imported.type === 'Identifier' ? s.imported.name : s.imported.value;
        namedParts.push(`${JSON.stringify(importedName)}: ${s.local.name}`);
      }
    }
    if (namedParts.length > 0) {
      stmts.push(`const { ${namedParts.join(', ')} } = ${tmpVar};`);
    }
    replacements.push({ start: node.start, end: node.end, text: stmts.join('\n') });
  }

  const visitDynamic = (node) => {
    if (!node || typeof node !== 'object') return;
    if (node.type === 'ImportExpression') {
      const argCode = code.slice(node.source.start, node.source.end);
      replacements.push({
        start: node.start,
        end: node.end,
        text: `Promise.resolve().then(() => _wlImportNs(require(${argCode})))`,
      });
      return;
    }
    for (const key of Object.keys(node)) {
      if (key === 'start' || key === 'end' || key === 'type') continue;
      const child = node[key];
      if (Array.isArray(child)) {
        for (const item of child) visitDynamic(item);
      } else if (child && typeof child.type === 'string') {
        visitDynamic(child);
      }
    }
  };
  visitDynamic(ast);

  replacements.sort((a, b) => b.start - a.start);
  let out = code;
  for (const r of replacements) {
    out = out.slice(0, r.start) + r.text + out.slice(r.end);
  }
  return out;
}

async function generateWorkerBundle(testPath, filename, outPath, timeoutMs = 6000) {
  const rawSource = stripShebang(fs.readFileSync(testPath, 'utf8'));
  const header = buildHarnessHeader();
  const settleTimeoutMs = Math.max(3500, timeoutMs - 2000);

  if (filename.endsWith('.mjs')) {
    const tmpEntry = outPath + '.entry.mjs';
    fs.writeFileSync(tmpEntry, rawSource, 'utf8');
    const built = await build({
      entryPoints: [tmpEntry],
      bundle: false,
      write: false,
      format: 'esm',
      platform: 'neutral',
      target: 'es2022',
      logLevel: 'silent',
    });
    fs.unlinkSync(tmpEntry);
    const transformed = built.outputFiles[0].text;
    const rewrittenBody = rewriteEsmImportsWithAcorn(transformed);
    const workerSrc = `${header}
async function _runUpstreamEsmTest(require, _wlImportNs) {
${rewrittenBody}
}

export default {
  async fetch() {
    const h = createRunnerHarness(${JSON.stringify(filename)}, ${settleTimeoutMs});
    try {
      await _runUpstreamEsmTest(h.require, h.importNs);
      await h.settleAsync();
      return Response.json({ status: 'pass' });
    } catch (err) {
      if (err instanceof NodeTestSkip) {
        return Response.json({ status: 'skip', reason: err.message });
      }
      return Response.json({
        status: 'fail',
        name: err && err.name ? String(err.name) : 'Error',
        code: err && err.code ? String(err.code) : null,
        message: err && err.message ? String(err.message) : String(err),
        stack: err && err.stack ? String(err.stack).slice(0, 600) : '',
      });
    } finally {
      h.cleanupTimers();
    }
  },
};
`;
    fs.writeFileSync(outPath, workerSrc, 'utf8');
    return;
  }

  // Standard CommonJS .js test file: execute verbatim inside CJS wrapper.
  const workerSrc = `${header}
function _runUpstreamCjsTest(exports, require, module, __filename, __dirname) {
${rawSource}
}

export default {
  fetch() {
    let resolveFetch;
    const resultPromise = new Promise((r) => {
      resolveFetch = r;
    });
    const h = createRunnerHarness(${JSON.stringify(filename)}, ${settleTimeoutMs});
    const mod = { exports: {} };
    h.require.main = mod;
    const filename = '/test/parallel/' + ${JSON.stringify(filename)};
    const dirname = '/test/parallel';
    const done = (err) => {
      h.cleanupTimers();
      if (!err) {
        resolveFetch(Response.json({ status: 'pass' }));
        return;
      }
      if (err instanceof NodeTestSkip) {
        resolveFetch(Response.json({ status: 'skip', reason: err.message }));
        return;
      }
      resolveFetch(
        Response.json({
          status: 'fail',
          name: err && err.name ? String(err.name) : 'Error',
          code: err && err.code ? String(err.code) : null,
          message: err && err.message ? String(err.message) : String(err),
          stack: err && err.stack ? String(err.stack).slice(0, 600) : '',
        }),
      );
    };
    try {
      _runUpstreamCjsTest(mod.exports, h.require, mod, filename, dirname);
    } catch (err) {
      if (err instanceof NodeTestSkip) {
        done(err);
        return resultPromise;
      }
      try {
        if (!process.emit('uncaughtException', err)) {
          done(err);
          return resultPromise;
        }
      } catch (err2) {
        done(err2);
        return resultPromise;
      }
    }
    h.settleCallback(done);
    return resultPromise;
  },
};
`;
  fs.writeFileSync(outPath, workerSrc, 'utf8');
}

function readReadyLine(stream, child, timeoutMs, getStderr) {
  return new Promise((resolve, reject) => {
    let buf = '';
    const timer = setTimeout(() => {
      cleanup();
      reject(new Error(`host READY timeout (${timeoutMs}ms): ${getStderr().slice(0, 400)}`));
    }, timeoutMs);
    const cleanup = () => {
      clearTimeout(timer);
      stream.off('data', onData);
      child.off('exit', onExit);
    };
    const onData = (chunk) => {
      buf += chunk;
      const nl = buf.indexOf('\n');
      if (nl !== -1) {
        cleanup();
        resolve(buf.slice(0, nl));
      }
    };
    const onExit = (code, signal) => {
      cleanup();
      reject(
        new Error(
          `host exited before READY (code=${code}, signal=${signal}): ${getStderr().slice(0, 400)}`,
        ),
      );
    };
    stream.setEncoding('utf8');
    stream.on('data', onData);
    child.on('exit', onExit);
  });
}

function httpGetJson(port, timeoutMs) {
  return new Promise((resolve, reject) => {
    const req = http.request(
      {
        host: '127.0.0.1',
        port,
        method: 'GET',
        path: '/run',
        headers: { connection: 'close' },
      },
      (res) => {
        const chunks = [];
        res.on('data', (c) => chunks.push(c));
        res.on('end', () => {
          const text = Buffer.concat(chunks).toString('utf8');
          if (res.statusCode !== 200) {
            reject(new Error(`HTTP ${res.statusCode}: ${text.slice(0, 400)}`));
            return;
          }
          try {
            resolve(JSON.parse(text));
          } catch (e) {
            reject(new Error(`Invalid JSON (${e.message}): ${text.slice(0, 300)}`));
          }
        });
      },
    );
    req.setTimeout(timeoutMs, () => req.destroy(new Error(`HTTP timeout (${timeoutMs}ms)`)));
    req.on('error', reject);
    req.end();
  });
}

async function runSingleTest({
  hostBin,
  workerBin,
  testPath,
  filename,
  workRoot,
  timeoutMs,
  strictSandbox,
}) {
  const dir = fs.mkdtempSync(path.join(workRoot, 't-'));
  const bundlePath = path.join(dir, 'bundle.mjs');
  const configPath = path.join(dir, 'workerlet.json');
  fs.writeFileSync(
    configPath,
    JSON.stringify({
      apiVersion: 'workerlet/app-v4',
      entry: 'bundle.mjs',
      compatibility: { flags: ['nodejs_compat'] },
      pool: { workers: 1 },
      worker: { jsHeap: '160MiB', memoryMax: '384MiB' },
      request: { timeout: `${Math.ceil(timeoutMs / 1000)}s` },
    }) + '\n',
    'utf8',
  );

  try {
    await generateWorkerBundle(testPath, filename, bundlePath, timeoutMs);
  } catch (err) {
    fs.rmSync(dir, { recursive: true, force: true });
    return {
      status: 'fail',
      name: 'BundleError',
      code: null,
      message: err.message,
      stack: '',
    };
  }

  const child = spawn(
    hostBin,
    [
      '--app-dir',
      dir,
      '--worker',
      workerBin,
      '--listen',
      '127.0.0.1:0',
      '--ready-fd',
      '1',
      '--stop-fd',
      '3',
      '--strict-sandbox',
      strictSandbox ? 'on' : 'off',
    ],
    { stdio: ['ignore', 'pipe', 'pipe', 'pipe'] },
  );
  child.stdio[3]?.on('error', () => {});
  const STDERR_TAIL_MAX = 32768;
  const FATAL_STDERR_RE =
    /WORKER POISONED|TOKEN LEAK|terminal continuation leak|AddressSanitizer|LeakSanitizer|UndefinedBehaviorSanitizer|ThreadSanitizer|runtime error:|Assertion failed/;
  let stderrTail = '';
  let fatalStderrSnippet = null;
  child.stderr.setEncoding('utf8');
  child.stderr.on('data', (c) => {
    stderrTail += c;
    if (!fatalStderrSnippet && FATAL_STDERR_RE.test(stderrTail)) {
      fatalStderrSnippet = stderrTail.slice(-1200);
    }
    if (stderrTail.length > STDERR_TAIL_MAX) {
      stderrTail = stderrTail.slice(-STDERR_TAIL_MAX);
    }
  });

  const stopChildGracefully = async () => {
    try {
      const stopPipe = child.stdio[3];
      if (stopPipe && !stopPipe.destroyed) {
        stopPipe.end(Buffer.from([1]));
        stopPipe.destroy();
      }
    } catch {}
    await Promise.race([new Promise((resolve) => child.once('close', resolve)), delay(1500)]);
    if (child.exitCode === null && child.signalCode === null) {
      try {
        child.kill('SIGTERM');
      } catch {}
      await Promise.race([new Promise((resolve) => child.once('close', resolve)), delay(1000)]);
    }
    if (child.exitCode === null && child.signalCode === null) {
      try {
        child.kill('SIGKILL');
      } catch {}
    }
    // Give stderr pipe one short tick to flush buffered chunks from exiting worker.
    await delay(10);
    child.stdout.destroy();
    child.stderr.destroy();
  };

  let outcome;
  try {
    const readyTimeoutMs = Math.max(6000, timeoutMs);
    const readyLine = await readReadyLine(child.stdout, child, readyTimeoutMs, () => stderrTail);
    const ready = JSON.parse(readyLine);
    outcome = await httpGetJson(ready.port, timeoutMs);
    // Allow post-response terminal-continuation poison checks (>20 ms) to fire before teardown.
    await delay(30);
  } catch (err) {
    outcome = {
      status: 'fail',
      name: 'HostError',
      code: null,
      message: err.message,
      stack: stderrTail.slice(-400),
    };
  } finally {
    await stopChildGracefully();
    for (let attempt = 0; attempt < 10; attempt++) {
      try {
        fs.rmSync(dir, { recursive: true, force: true });
        break;
      } catch {
        await delay(80);
      }
    }
  }

  if (fatalStderrSnippet || FATAL_STDERR_RE.test(stderrTail)) {
    return {
      status: 'fail',
      name: 'WorkerRuntimeError',
      code: null,
      message: 'Worker stderr reported poisoning, token leak, assertion, or sanitizer error',
      stack: (fatalStderrSnippet || stderrTail).slice(-600),
      stderrTail: stderrTail.slice(-1200),
    };
  }
  outcome.stderrTail = stderrTail.slice(-1200);
  return outcome;
}

function checkoutPinnedNode(manifest, targetDir) {
  fs.mkdirSync(targetDir, { recursive: true });
  if (fs.existsSync(path.join(targetDir, '.git'))) {
    try {
      const current = execFileSync('git', ['-C', targetDir, 'rev-parse', 'HEAD'], {
        encoding: 'utf8',
      }).trim();
      const porcelain = execFileSync('git', ['-C', targetDir, 'status', '--porcelain'], {
        encoding: 'utf8',
      }).trim();
      const licPath = path.join(targetDir, 'LICENSE');
      const expectedLic = manifest.corpusFileDigests && manifest.corpusFileDigests['LICENSE'];
      const licOk = !expectedLic || (fs.existsSync(licPath) && sha256File(licPath) === expectedLic);
      if (current === manifest.commit && porcelain === '' && licOk) {
        console.log(`Already checked out ${manifest.commit} at ${targetDir}`);
        return;
      }
    } catch {
      // Fall through to clean checkout.
    }
  }
  fs.rmSync(targetDir, { recursive: true, force: true });
  execFileSync('git', ['init', targetDir], { stdio: 'inherit' });
  execFileSync('git', ['-C', targetDir, 'remote', 'add', 'origin', manifest.repository], {
    stdio: 'inherit',
  });
  execFileSync('git', ['-C', targetDir, 'config', 'core.autocrlf', 'false'], {
    stdio: 'inherit',
  });
  execFileSync('git', ['-C', targetDir, 'config', 'core.eol', 'lf'], {
    stdio: 'inherit',
  });
  execFileSync('git', ['-C', targetDir, 'config', 'core.sparseCheckout', 'true'], {
    stdio: 'inherit',
  });
  execFileSync(
    'git',
    ['-C', targetDir, 'sparse-checkout', 'set', '--no-cone', ...manifest.sparseCheckoutPaths],
    { stdio: 'inherit' },
  );
  execFileSync(
    'git',
    ['-C', targetDir, 'fetch', '--depth=1', '--filter=blob:none', 'origin', manifest.commit],
    { stdio: 'inherit' },
  );
  execFileSync('git', ['-C', targetDir, 'checkout', '--detach', 'FETCH_HEAD'], {
    stdio: 'inherit',
  });
  const head = execFileSync('git', ['-C', targetDir, 'rev-parse', 'HEAD'], {
    encoding: 'utf8',
  }).trim();
  assert.equal(head, manifest.commit, `Expected ${manifest.commit}, got ${head}`);
}

async function runPool(items, concurrency, fn) {
  const results = new Array(items.length);
  let next = 0;
  const workers = Array.from({ length: Math.min(concurrency, items.length) }, async () => {
    while (true) {
      const idx = next++;
      if (idx >= items.length) break;
      results[idx] = await fn(items[idx], idx);
    }
  });
  await Promise.all(workers);
  return results;
}

function sha256File(filePath) {
  return crypto.createHash('sha256').update(fs.readFileSync(filePath)).digest('hex');
}

function verifyCorpusDigests(manifest, nodeRoot, candidates) {
  const digests = manifest.corpusFileDigests;
  assert.ok(
    digests && typeof digests === 'object',
    'manifest.corpusFileDigests is required for fail-closed corpus integrity verification',
  );
  const digestEntries = Object.entries(digests);
  assert.ok(digestEntries.length > 0, 'manifest.corpusFileDigests must not be empty');
  assert.ok('LICENSE' in digests, 'Missing LICENSE entry in manifest.corpusFileDigests');
  // Verify EVERY pinned file in corpusFileDigests up front so missing or altered
  // corpus files can never be silently skipped.
  for (const [rel, expected] of digestEntries) {
    const fullPath = path.join(nodeRoot, rel);
    assert.ok(fs.existsSync(fullPath), `Missing pinned upstream corpus file: ${rel}`);
    const actual = sha256File(fullPath);
    assert.equal(
      actual,
      expected,
      `Upstream corpus SHA-256 mismatch for ${rel}: expected ${expected}, got ${actual}`,
    );
  }
  for (const item of candidates) {
    const rel = `test/parallel/${item.filename}`;
    assert.ok(rel in digests, `Missing corpusFileDigests entry for ${rel}`);
  }
}

async function main() {
  const { values } = parseArgs({
    options: {
      mode: { type: 'string', default: 'gate' }, // gate | survey | checkout
      'node-root': { type: 'string' },
      'build-dir': { type: 'string', default: 'build-release' },
      manifest: { type: 'string', default: DEFAULT_MANIFEST_PATH },
      module: { type: 'string' },
      filter: { type: 'string' },
      concurrency: { type: 'string', default: String(Math.min(6, os.cpus().length || 4)) },
      timeout: { type: 'string', default: '6000' },
      'strict-sandbox': { type: 'string', default: process.platform === 'linux' ? 'on' : 'off' },
      all: { type: 'boolean', default: false },
      output: { type: 'string' },
    },
  });

  const strictSandbox = values['strict-sandbox'] === 'on';
  const manifest = fs.existsSync(values.manifest)
    ? JSON.parse(fs.readFileSync(values.manifest, 'utf8'))
    : null;

  if (values.mode === 'checkout') {
    assert.ok(manifest, `Manifest required for checkout: ${values.manifest}`);
    assert.ok(values['node-root'], '--node-root is required');
    checkoutPinnedNode(manifest, path.resolve(values['node-root']));
    return;
  }

  if (values.mode === 'gate') {
    assert.ok(manifest, `Manifest is required in gate mode: ${values.manifest}`);
  }

  assert.ok(values['node-root'], '--node-root is required');
  const nodeRoot = path.resolve(values['node-root']);
  const parallelDir = path.join(nodeRoot, 'test', 'parallel');
  assert.ok(fs.existsSync(parallelDir), `Missing test/parallel in ${nodeRoot}`);

  if (manifest && fs.existsSync(path.join(nodeRoot, '.git'))) {
    const head = execFileSync('git', ['-C', nodeRoot, 'rev-parse', 'HEAD'], {
      encoding: 'utf8',
    }).trim();
    assert.equal(
      head,
      manifest.commit,
      `nodejs/node checkout commit mismatch: expected ${manifest.commit}, got ${head}`,
    );
  }

  const exe = process.platform === 'win32' ? '.exe' : '';
  const hostBin = path.resolve(values['build-dir'], 'workerlet' + exe);
  const workerBin = path.resolve(values['build-dir'], 'workerlet-core' + exe);
  assert.ok(fs.existsSync(hostBin), `Missing host binary: ${hostBin}`);
  assert.ok(fs.existsSync(workerBin), `Missing worker binary: ${workerBin}`);

  const allFiles = fs
    .readdirSync(parallelDir)
    .filter((f) => f.startsWith('test-') && (f.endsWith('.js') || f.endsWith('.mjs')))
    .sort();

  const filterRe = values.filter ? new RegExp(values.filter) : null;
  const skippedSummary = {
    unsupportedModule: 0,
    requiresFlags: 0,
    unsupportedDep: 0,
    helperFixture: 0,
    nonIsolateCap: 0,
  };
  const candidates = [];

  for (const filename of allFiles) {
    const fullPath = path.join(parallelDir, filename);
    const src = fs.readFileSync(fullPath, 'utf8');
    const info = classifyParallelFile(filename, src);
    if (!info.runnable) {
      if (info.skipReason === 'unsupported-module') skippedSummary.unsupportedModule++;
      else if (info.skipReason === 'requires-node-flags') skippedSummary.requiresFlags++;
      else if (info.skipReason.startsWith('unsupported-dep:')) skippedSummary.unsupportedDep++;
      else if (info.skipReason.startsWith('non-isolate-cap:')) skippedSummary.nonIsolateCap++;
      else skippedSummary.helperFixture++;
      continue;
    }
    if (values.module && info.bucket !== values.module) continue;
    if (filterRe && !filterRe.test(filename)) continue;
    candidates.push({ filename, fullPath, bucket: info.bucket });
  }

  if (values.mode === 'gate') {
    verifyCorpusDigests(manifest, nodeRoot, candidates);
  }

  let toRun = candidates;
  if (values.mode === 'gate' && !values.all) {
    const expectedPassSet = new Set(manifest.expectedPass || []);
    const expectedSkipSet = new Set(manifest.expectedRuntimeSkip || []);
    const expectedSandboxLimitMap = manifest.expectedSandboxLimitSkip || {};
    // Verify manifest covers all candidates and every expectedPass/expectedRuntimeSkip/
    // expectedSandboxLimitSkip entry is actually classified and scheduled (when unfiltered).
    if (!values.module && !filterRe) {
      const candidateNames = new Set(candidates.map((c) => c.filename));
      const expectedFailMap = manifest.expectedFail || {};
      const excludedVacuousMap = manifest.excludedVacuous || {};
      assert.equal(
        Object.keys(expectedFailMap).length,
        0,
        `expectedFail must remain empty in CI gate (${Object.keys(expectedFailMap).length}): ${Object.keys(expectedFailMap).slice(0, 10).join(', ')}`,
      );
      assert.equal(
        Object.keys(excludedVacuousMap).length,
        0,
        `excludedVacuous must remain empty in CI gate (${Object.keys(excludedVacuousMap).length}): ${Object.keys(excludedVacuousMap).slice(0, 10).join(', ')}`,
      );
      const missing = candidates
        .map((c) => c.filename)
        .filter(
          (f) =>
            !expectedPassSet.has(f) &&
            !(f in expectedFailMap) &&
            !(f in excludedVacuousMap) &&
            !(f in expectedSandboxLimitMap) &&
            !expectedSkipSet.has(f),
        );
      assert.equal(
        missing.length,
        0,
        `Unclassified test/parallel candidates (${missing.length}): ${missing.slice(0, 10).join(', ')}`,
      );
      const missingExpected = [
        ...manifest.expectedPass.filter((f) => !candidateNames.has(f)),
        ...manifest.expectedRuntimeSkip.filter((f) => !candidateNames.has(f)),
        ...Object.keys(expectedSandboxLimitMap).filter((f) => !candidateNames.has(f)),
      ];
      assert.equal(
        missingExpected.length,
        0,
        `Missing expectedPass/expectedRuntimeSkip/expectedSandboxLimitSkip files in corpus (${missingExpected.length}): ${missingExpected.slice(0, 10).join(', ')}`,
      );
    }
    toRun = candidates.filter(
      (c) =>
        expectedPassSet.has(c.filename) ||
        expectedSkipSet.has(c.filename) ||
        c.filename in expectedSandboxLimitMap,
    );
  } else if (values.mode === 'gate' && values.all) {
    const excludedVacuousMap = manifest.excludedVacuous || {};
    toRun = candidates.filter((c) => !(c.filename in excludedVacuousMap));
  }

  const concurrency = Math.max(1, Number(values.concurrency) || 4);
  const timeoutMs = Math.max(1000, Number(values.timeout) || 6000);
  const workRoot = fs.mkdtempSync(path.join(os.tmpdir(), 'workerlet-node-parallel-'));
  const t0 = Date.now();

  let results;
  try {
    results = await runPool(toRun, concurrency, async (item) => {
      const outcome = await runSingleTest({
        hostBin,
        workerBin,
        testPath: item.fullPath,
        filename: item.filename,
        workRoot,
        timeoutMs,
        strictSandbox,
      });
      return { ...item, ...outcome };
    });
  } finally {
    fs.rmSync(workRoot, { recursive: true, force: true });
  }

  const elapsedMs = Date.now() - t0;
  const byModule = {};
  let passCount = 0;
  let skipCount = 0;
  let failCount = 0;
  for (const r of results) {
    const m = (byModule[r.bucket] ||= { pass: 0, skip: 0, fail: 0, total: 0 });
    m.total++;
    if (r.status === 'pass') {
      m.pass++;
      passCount++;
    } else if (r.status === 'skip') {
      m.skip++;
      skipCount++;
    } else {
      m.fail++;
      failCount++;
    }
  }

  console.log(
    `\nnode/test/parallel (${values.mode}): executed=${results.length} pass=${passCount} runtimeSkip=${skipCount} fail=${failCount} in ${(elapsedMs / 1000).toFixed(1)}s`,
  );
  console.log(
    `skipped upstream files: unsupportedModule=${skippedSummary.unsupportedModule} requiresFlags=${skippedSummary.requiresFlags} unsupportedDep=${skippedSummary.unsupportedDep} helperFixture=${skippedSummary.helperFixture} nonIsolateCap=${skippedSummary.nonIsolateCap}`,
  );
  console.log('\nPer-module results:');
  for (const [mod, s] of Object.entries(byModule).sort()) {
    console.log(
      `  ${mod.padEnd(22)} pass=${String(s.pass).padStart(3)}  skip=${String(s.skip).padStart(3)}  fail=${String(s.fail).padStart(3)}  total=${String(s.total).padStart(3)}`,
    );
  }

  if (values.output) {
    fs.mkdirSync(path.dirname(path.resolve(values.output)), { recursive: true });
    fs.writeFileSync(
      values.output,
      JSON.stringify(
        {
          mode: values.mode,
          elapsedMs,
          totalUpstreamFiles: allFiles.length,
          skippedSummary,
          executed: results.length,
          pass: passCount,
          runtimeSkip: skipCount,
          fail: failCount,
          byModule,
          results: results.map((r) => ({
            file: r.filename,
            module: r.bucket,
            status: r.status,
            reason: r.reason || null,
            name: r.name || null,
            code: r.code || null,
            message: r.message || null,
          })),
        },
        null,
        2,
      ) + '\n',
      'utf8',
    );
  }

  if (values.mode === 'gate') {
    const expectedPassSet = new Set(manifest.expectedPass || []);
    const expectedSkipSet = new Set(manifest.expectedRuntimeSkip || []);
    const expectedSandboxLimitMap = manifest.expectedSandboxLimitSkip || {};
    const regressions = results.filter(
      (r) => expectedPassSet.has(r.filename) && r.status !== 'pass',
    );
    const skipFailures = results.filter(
      (r) => expectedSkipSet.has(r.filename) && r.status !== 'skip',
    );
    // Multi-GiB / deep-stack tests under expectedSandboxLimitSkip must fail closed cleanly
    // under js_heap_limit / js_stack_size / range / quota checks without poisoning, crashing,
    // or unexpectedly passing/skipping.
    const sandboxLimitFailures = results.filter((r) => {
      if (!(r.filename in expectedSandboxLimitMap)) return false;
      if (r.name === 'WorkerRuntimeError') return true;
      if (r.status === 'pass' || r.status === 'skip') return true;
      const msg = `${r.name || ''} ${r.code || ''} ${r.message || ''} ${r.stderrTail || ''}`;
      return !/ERR_OUT_OF_RANGE|RangeError|out of memory|Maximum call stack|ERR_MEMORY_ALLOCATION_FAILED|ERR_BUFFER_TOO_LARGE/i.test(
        msg,
      );
    });
    if (regressions.length > 0 || skipFailures.length > 0 || sandboxLimitFailures.length > 0) {
      if (regressions.length > 0) {
        console.error(`\nREGRESSIONS in expectedPass (${regressions.length}):`);
        for (const r of regressions) {
          console.error(
            `  FAIL ${r.filename}: ${r.name || ''} ${r.code || ''} ${r.message || r.reason || ''}`,
          );
        }
      }
      if (skipFailures.length > 0) {
        console.error(`\nUNEXPECTED outcomes in expectedRuntimeSkip (${skipFailures.length}):`);
        for (const r of skipFailures) {
          console.error(
            `  ${r.status.toUpperCase()} ${r.filename}: ${r.name || ''} ${r.message || r.reason || ''}`,
          );
        }
      }
      if (sandboxLimitFailures.length > 0) {
        console.error(
          `\nUNEXPECTED outcomes in expectedSandboxLimitSkip (${sandboxLimitFailures.length}):`,
        );
        for (const r of sandboxLimitFailures) {
          console.error(
            `  ${r.status.toUpperCase()} ${r.filename}: ${r.name || ''} ${r.code || ''} ${r.message || r.reason || ''}`,
          );
        }
      }
      process.exitCode = 1;
      return;
    }
    if (!values.module && !filterRe && !values.all) {
      const expectedSandboxLimitCount = Object.keys(expectedSandboxLimitMap).length;
      assert.equal(
        results.length,
        toRun.length,
        `Executed test count mismatch: expected ${toRun.length}, got ${results.length}`,
      );
      assert.equal(
        passCount,
        expectedPassSet.size,
        `expectedPass count mismatch: expected ${expectedPassSet.size}, got ${passCount}`,
      );
      assert.equal(
        skipCount,
        expectedSkipSet.size,
        `expectedRuntimeSkip count mismatch: expected ${expectedSkipSet.size}, got ${skipCount}`,
      );
      assert.equal(
        failCount,
        expectedSandboxLimitCount,
        `Unexpected gate failures: expected ${expectedSandboxLimitCount} sandbox-limit fail-closed cases, got ${failCount}`,
      );
    }
    if (values.all) {
      const expectedFailMap = manifest.expectedFail || {};
      const unexpectedPasses = results.filter(
        (r) => r.filename in expectedFailMap && r.status === 'pass',
      );
      if (unexpectedPasses.length > 0) {
        console.error(
          `\nUNEXPECTED PASSES in expectedFail (${unexpectedPasses.length}) — promote to expectedPass:`,
        );
        for (const r of unexpectedPasses) console.error(`  PASS ${r.filename}`);
        process.exitCode = 1;
        return;
      }
    }
    console.log(
      '\nPASS: all expectedPass, expectedRuntimeSkip, and expectedSandboxLimitSkip nodejs/node test/parallel cases verified',
    );
  }
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  main().catch((err) => {
    console.error(err);
    process.exitCode = 1;
  });
}
