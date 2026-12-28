#!/usr/bin/env node
// workerlet upstream nodejs/node test/parallel compatibility runner & gate.
//
// Runs unmodified test/parallel suites matching workerlet's supported node:*
// modules inside isolated workerlet + workerlet-core Workers with
// compatibility.flags = ["nodejs_compat"], while cleanly skipping tests for
// unsupported Node.js modules, internal V8/Node CLI flags, or host-OS fixtures.

import assert from 'node:assert/strict';
import { execFileSync, spawn } from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
import os from 'node:os';
import path from 'node:path';
import { setTimeout as delay } from 'node:timers/promises';
import { fileURLToPath } from 'node:url';
import { parseArgs } from 'node:util';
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

function createRunnerHarness(testFilename) {
  const _origSetTimeout = globalThis.setTimeout;
  const _origClearTimeout = globalThis.clearTimeout;
  const _origSetInterval = globalThis.setInterval;
  const _origClearInterval = globalThis.clearInterval;
  const _origSetImmediate = globalThis.setImmediate;
  const _origClearImmediate = globalThis.clearImmediate;
  const _origNextTick = process.nextTick ? process.nextTick.bind(process) : null;

  const activeTimers = new Set();
  const activeImmediates = new Set();
  let pendingNextTicks = 0;
  let lastActivityMs = Date.now();
  let unhandledError = null;

  const markActivity = () => {
    lastActivityMs = Date.now();
  };

  const trackHandle = (handle, set) => {
    if (handle == null) return handle;
    set.add(handle);
    if (typeof handle === 'object') {
      const origUnref = typeof handle.unref === 'function' ? handle.unref.bind(handle) : null;
      const origRef = typeof handle.ref === 'function' ? handle.ref.bind(handle) : null;
      handle.unref = function () {
        set.delete(handle);
        if (origUnref) origUnref();
        return this;
      };
      handle.ref = function () {
        set.add(handle);
        if (origRef) origRef();
        return this;
      };
    }
    return handle;
  };

  globalThis.setTimeout = function (fn, ms, ...args) {
    markActivity();
    let handle;
    const wrapped = () => {
      activeTimers.delete(handle);
      markActivity();
      try {
        if (typeof fn === 'function') fn(...args);
      } catch (err) {
        if (!unhandledError) unhandledError = err;
      }
    };
    handle = _origSetTimeout(wrapped, ms);
    return trackHandle(handle, activeTimers);
  };
  globalThis.clearTimeout = function (handle) {
    activeTimers.delete(handle);
    return _origClearTimeout(handle);
  };

  globalThis.setInterval = function (fn, ms, ...args) {
    markActivity();
    let handle;
    const wrapped = () => {
      markActivity();
      try {
        if (typeof fn === 'function') fn(...args);
      } catch (err) {
        activeTimers.delete(handle);
        _origClearInterval(handle);
        if (!unhandledError) unhandledError = err;
      }
    };
    handle = _origSetInterval(wrapped, ms);
    return trackHandle(handle, activeTimers);
  };
  globalThis.clearInterval = function (handle) {
    activeTimers.delete(handle);
    return _origClearInterval(handle);
  };

  if (typeof _origSetImmediate === 'function') {
    globalThis.setImmediate = function (fn, ...args) {
      markActivity();
      let handle;
      const wrapped = () => {
        activeImmediates.delete(handle);
        markActivity();
        try {
          if (typeof fn === 'function') fn(...args);
        } catch (err) {
          if (!unhandledError) unhandledError = err;
        }
      };
      handle = _origSetImmediate(wrapped);
      return trackHandle(handle, activeImmediates);
    };
    globalThis.clearImmediate = function (handle) {
      activeImmediates.delete(handle);
      return _origClearImmediate(handle);
    };
  }

  if (_origNextTick) {
    process.nextTick = function (fn, ...args) {
      pendingNextTicks++;
      markActivity();
      return _origNextTick(() => {
        pendingNextTicks--;
        markActivity();
        try {
          fn(...args);
        } catch (err) {
          if (!unhandledError) unhandledError = err;
        }
      });
    };
  }

  const exitListeners = [];
  const beforeExitListeners = [];
  const origOn = typeof process.on === 'function' ? process.on.bind(process) : null;
  const origOnce = typeof process.once === 'function' ? process.once.bind(process) : null;
  if (origOn) {
    process.on = function (ev, fn) {
      if (ev === 'exit' && typeof fn === 'function') {
        exitListeners.push(fn);
        return process;
      }
      if (ev === 'beforeExit' && typeof fn === 'function') {
        beforeExitListeners.push(fn);
        return process;
      }
      return origOn(ev, fn);
    };
    process.addListener = process.on;
  }
  if (origOnce) {
    process.once = function (ev, fn) {
      if (ev === 'exit' && typeof fn === 'function') {
        let called = false;
        exitListeners.push((...a) => {
          if (!called) {
            called = true;
            fn(...a);
          }
        });
        return process;
      }
      if (ev === 'beforeExit' && typeof fn === 'function') {
        let called = false;
        beforeExitListeners.push((...a) => {
          if (!called) {
            called = true;
            fn(...a);
          }
        });
        return process;
      }
      return origOnce(ev, fn);
    };
  }

  if (typeof globalThis.addEventListener === 'function') {
    globalThis.addEventListener('unhandledrejection', (event) => {
      event.preventDefault();
      if (!unhandledError) {
        unhandledError = event.reason instanceof Error ? event.reason : new Error(String(event.reason));
      }
    });
  }

  const baseRequire = _wlModuleMod.createRequire('file:///test/parallel/' + testFilename);
  let commonShim = null;
  const testRequire = function require(id) {
    if (id === '../common' || id === '../common/index.js' || id === '../common/index.mjs') {
      return commonShim;
    }
    return baseRequire(id);
  };
  testRequire.resolve = baseRequire.resolve;
  commonShim = createCommonShim(testRequire, { onActivity: markActivity });

  const drainMicrotasks = async () => {
    for (let i = 0; i < 16; i++) {
      await Promise.resolve();
    }
  };

  const settleAsync = async (timeoutMs = 3500) => {
    const deadline = Date.now() + timeoutMs;
    await drainMicrotasks();
    // Fast path for synchronous tests with no timers/immediates/nextTicks and all
    // mustCall expectations already satisfied.
    if (
      activeTimers.size === 0 &&
      activeImmediates.size === 0 &&
      pendingNextTicks === 0 &&
      commonShim.__allMustCallsSatisfied()
    ) {
      // Give one short tick in case an async promise chain (crypto/zlib) was kicked off.
      await new Promise((r) => _origSetTimeout(r, 5));
      await drainMicrotasks();
    }
    while (Date.now() < deadline) {
      if (unhandledError) break;
      const idle =
        activeTimers.size === 0 &&
        activeImmediates.size === 0 &&
        pendingNextTicks === 0 &&
        commonShim.__allMustCallsSatisfied();
      if (idle && Date.now() - lastActivityMs >= 20) {
        break;
      }
      await new Promise((r) => _origSetTimeout(r, 10));
      await drainMicrotasks();
    }
    // Emit beforeExit once if no error occurred.
    if (!unhandledError && beforeExitListeners.length > 0) {
      for (const fn of beforeExitListeners.slice()) {
        fn(0);
      }
      await drainMicrotasks();
    }
    if (!unhandledError && exitListeners.length > 0) {
      for (const fn of exitListeners.slice()) {
        fn(0);
      }
    }
    if (unhandledError) {
      throw unhandledError;
    }
    commonShim.__verifyMustCalls();
  };

  const cleanupTimers = () => {
    for (const h of activeTimers) _origClearTimeout(h);
    activeTimers.clear();
    for (const h of activeImmediates) {
      if (_origClearImmediate) _origClearImmediate(h);
    }
    activeImmediates.clear();
  };

  return {
    require: testRequire,
    common: commonShim,
    settleAsync,
    cleanupTimers,
    getUnhandledError: () => unhandledError,
  };
}
`;
}

async function generateWorkerBundle(testPath, filename, outPath) {
  const rawSource = stripShebang(fs.readFileSync(testPath, 'utf8'));
  const header = buildHarnessHeader();

  if (filename.endsWith('.mjs')) {
    // Transform ESM test file using esbuild (format: 'esm' preserves top-level
    // await). Rewrite static imports into our harness require() so module load
    // errors and top-level await execute cleanly inside the Worker fetch() scope.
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
    const importLines = [];
    const bodyLines = [];
    // esbuild normalizes each static import statement cleanly; convert static
    // imports to local bindings backed by h.require() so the entire module body
    // (including top-level await) runs inside fetch() with full error capture.
    const importRe =
      /^import\s+(?:(\*\s+as\s+[A-Za-z0-9_$]+)|(\{[^}]*\})|([A-Za-z0-9_$]+)(?:\s*,\s*(\{[^}]*\}|\*\s+as\s+[A-Za-z0-9_$]+))?)?\s*(?:from\s+)?["']([^"']+)["'];?$/;
    let idx = 0;
    for (const line of transformed.split(/\r?\n/)) {
      const trimmed = line.trim();
      const m = importRe.exec(trimmed);
      if (m) {
        const [, nsOnly, namedOnly, defIdent, extraClause, spec] = m;
        const tmpVar = `_wlImp${idx++}`;
        importLines.push(`const ${tmpVar} = require(${JSON.stringify(spec)});`);
        if (nsOnly) {
          const alias = nsOnly.replace(/^\*\s+as\s+/, '').trim();
          importLines.push(`const ${alias} = ${tmpVar};`);
        } else if (namedOnly) {
          const destruct = namedOnly.replace(/\bas\b/g, ':');
          importLines.push(`const ${destruct} = ${tmpVar};`);
        } else if (defIdent) {
          importLines.push(
            `const ${defIdent} = (${tmpVar} && ${tmpVar}.default !== undefined && typeof ${tmpVar} !== 'function') ? ${tmpVar}.default : ${tmpVar};`,
          );
          if (extraClause) {
            if (extraClause.startsWith('*')) {
              const alias = extraClause.replace(/^\*\s+as\s+/, '').trim();
              importLines.push(`const ${alias} = ${tmpVar};`);
            } else {
              const destruct = extraClause.replace(/\bas\b/g, ':');
              importLines.push(`const ${destruct} = ${tmpVar};`);
            }
          }
        }
      } else {
        bodyLines.push(line);
      }
    }
    const workerSrc = `${header}
async function _runUpstreamEsmTest(require) {
${importLines.join('\n')}
${bodyLines.join('\n')}
}

export default {
  async fetch() {
    const h = createRunnerHarness(${JSON.stringify(filename)});
    try {
      await _runUpstreamEsmTest(h.require);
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
  async fetch() {
    const h = createRunnerHarness(${JSON.stringify(filename)});
    const mod = { exports: {} };
    h.require.main = mod;
    const filename = '/test/parallel/' + ${JSON.stringify(filename)};
    const dirname = '/test/parallel';
    try {
      _runUpstreamCjsTest(mod.exports, h.require, mod, filename, dirname);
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

async function runSingleTest({ hostBin, workerBin, testPath, filename, workRoot, timeoutMs }) {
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
      request: { timeout: `${Math.ceil(timeoutMs / 1000)}s` },
    }) + '\n',
    'utf8',
  );

  try {
    await generateWorkerBundle(testPath, filename, bundlePath);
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
      '--strict-sandbox',
      'off',
    ],
    { stdio: ['ignore', 'pipe', 'pipe'] },
  );
  let stderr = '';
  child.stderr.setEncoding('utf8');
  child.stderr.on('data', (c) => {
    if (stderr.length < 4096) stderr += c;
  });

  try {
    const readyLine = await readReadyLine(child.stdout, child, 6000, () => stderr);
    const ready = JSON.parse(readyLine);
    const result = await httpGetJson(ready.port, timeoutMs);
    return result;
  } catch (err) {
    return {
      status: 'fail',
      name: 'HostError',
      code: null,
      message: err.message,
      stack: stderr.slice(0, 400),
    };
  } finally {
    child.kill('SIGTERM');
    await Promise.race([new Promise((resolve) => child.once('exit', resolve)), delay(1500)]);
    if (child.exitCode === null) {
      try {
        child.kill('SIGKILL');
      } catch {}
    }
    child.stdout.destroy();
    child.stderr.destroy();
    for (let attempt = 0; attempt < 5; attempt++) {
      try {
        fs.rmSync(dir, { recursive: true, force: true });
        break;
      } catch {
        await delay(50);
      }
    }
  }
}

function checkoutPinnedNode(manifest, targetDir) {
  fs.mkdirSync(targetDir, { recursive: true });
  if (fs.existsSync(path.join(targetDir, '.git'))) {
    const current = execFileSync('git', ['-C', targetDir, 'rev-parse', 'HEAD'], {
      encoding: 'utf8',
    }).trim();
    if (current === manifest.commit) {
      console.log(`Already checked out ${manifest.commit} at ${targetDir}`);
      return;
    }
  }
  fs.rmSync(targetDir, { recursive: true, force: true });
  execFileSync('git', ['init', targetDir], { stdio: 'inherit' });
  execFileSync('git', ['-C', targetDir, 'remote', 'add', 'origin', manifest.repository], {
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

async function main() {
  const { values } = parseArgs({
    options: {
      mode: { type: 'string', default: 'gate' }, // gate | survey | checkout | update-manifest
      'node-root': { type: 'string' },
      'build-dir': { type: 'string', default: 'build-release' },
      manifest: { type: 'string', default: DEFAULT_MANIFEST_PATH },
      module: { type: 'string' },
      filter: { type: 'string' },
      concurrency: { type: 'string', default: String(Math.min(6, os.cpus().length || 4)) },
      timeout: { type: 'string', default: '6000' },
      all: { type: 'boolean', default: false },
      output: { type: 'string' },
    },
  });

  const manifest = fs.existsSync(values.manifest)
    ? JSON.parse(fs.readFileSync(values.manifest, 'utf8'))
    : null;

  if (values.mode === 'checkout') {
    assert.ok(manifest, `Manifest required for checkout: ${values.manifest}`);
    assert.ok(values['node-root'], '--node-root is required');
    checkoutPinnedNode(manifest, path.resolve(values['node-root']));
    return;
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
      else skippedSummary.helperFixture++;
      continue;
    }
    if (values.module && info.bucket !== values.module) continue;
    if (filterRe && !filterRe.test(filename)) continue;
    candidates.push({ filename, fullPath, bucket: info.bucket });
  }

  let toRun = candidates;
  if (values.mode === 'gate' && manifest && !values.all) {
    const expectedPassSet = new Set(manifest.expectedPass || []);
    // Verify manifest covers all candidates (when unfiltered).
    if (!values.module && !filterRe) {
      const expectedFailMap = manifest.expectedFail || {};
      const expectedSkipSet = new Set(manifest.expectedRuntimeSkip || []);
      const missing = candidates
        .map((c) => c.filename)
        .filter(
          (f) => !expectedPassSet.has(f) && !(f in expectedFailMap) && !expectedSkipSet.has(f),
        );
      assert.equal(
        missing.length,
        0,
        `Unclassified test/parallel candidates (${missing.length}): ${missing.slice(0, 10).join(', ')}`,
      );
    }
    toRun = candidates.filter((c) => expectedPassSet.has(c.filename));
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
    `skipped upstream files: unsupportedModule=${skippedSummary.unsupportedModule} requiresFlags=${skippedSummary.requiresFlags} unsupportedDep=${skippedSummary.unsupportedDep} helperFixture=${skippedSummary.helperFixture}`,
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
    const expectedPassSet = new Set((manifest && manifest.expectedPass) || []);
    const regressions = results.filter(
      (r) => expectedPassSet.has(r.filename) && r.status !== 'pass',
    );
    if (regressions.length > 0) {
      console.error(`\nREGRESSIONS in expectedPass (${regressions.length}):`);
      for (const r of regressions) {
        console.error(
          `  FAIL ${r.filename}: ${r.name || ''} ${r.code || ''} ${r.message || r.reason || ''}`,
        );
      }
      process.exitCode = 1;
      return;
    }
    if (values.all && manifest) {
      const expectedFailMap = manifest.expectedFail || {};
      const unexpectedPasses = results.filter(
        (r) => r.filename in expectedFailMap && r.status === 'pass',
      );
      if (unexpectedPasses.length > 0) {
        console.log(
          `\nNOTE: ${unexpectedPasses.length} expectedFail tests now PASS (promote to expectedPass):`,
        );
        for (const r of unexpectedPasses) console.log(`  PASS ${r.filename}`);
      }
    }
    console.log('\nPASS: all expectedPass nodejs/node test/parallel cases passed');
  }
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  main().catch((err) => {
    console.error(err);
    process.exitCode = 1;
  });
}
