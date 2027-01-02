#!/usr/bin/env node
// Real-runtime end-to-end contract suite for:
// - WL-FN-P1-2 / WL-TC-P1-1: unified structuredClone() & MessagePort.postMessage()
//   against the real workerlet + workerlet-core binaries (no v8.serialize mock)
// - WL-FN-P1-3: Request/Response.prototype.formData() multipart parser
// - WL-FN-P2-2: nodejs_compat gaps (node:url fileURLToPath options,
//   node:stream/web controller/reader/writer exports, node:buffer File export)
//
// Invocation:
//   node tests/test_structured_clone_unification.mjs <workerlet> <workerlet-core>
//   node tests/test_structured_clone_unification.mjs --host <workerlet> --worker <workerlet-core>

import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { createInterface } from 'node:readline';
import { httpGet } from './helpers/host_harness.mjs';

// Minimal valid Wasm module: (module (func (export "answer") (result i32) i32.const 42))
const VALID_WASM_BYTES = [
  0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x05, 0x01, 0x60, 0x00, 0x01, 0x7f, 0x03,
  0x02, 0x01, 0x00, 0x07, 0x0a, 0x01, 0x06, 0x61, 0x6e, 0x73, 0x77, 0x65, 0x72, 0x00, 0x00, 0x0a,
  0x06, 0x01, 0x04, 0x00, 0x41, 0x2a, 0x0b,
];

function parseBinaries(argv = process.argv) {
  const args = argv.slice(2);
  if (args.length === 2 && !args[0].startsWith('--') && !args[1].startsWith('--')) {
    return { host: args[0], worker: args[1] };
  }
  const out = { host: '', worker: '' };
  for (let i = 0; i + 1 < args.length; i += 2) {
    if (args[i] === '--host') out.host = args[i + 1];
    else if (args[i] === '--worker') out.worker = args[i + 1];
    else throw new Error(`Unknown argument: ${args[i]}`);
  }
  if (!out.host || !out.worker) {
    throw new Error(
      'Usage: node tests/test_structured_clone_unification.mjs <workerlet> <workerlet-core>',
    );
  }
  return out;
}

async function startSingleWorkerWithStopFd(hostBin, workerBin, appDir, extraArgs = []) {
  const child = spawn(
    hostBin,
    [
      '--app-dir',
      appDir,
      '--worker',
      workerBin,
      '--workers',
      '1',
      '--strict-sandbox',
      'on',
      '--listen',
      '127.0.0.1:0',
      '--ready-fd',
      '3',
      '--stop-fd',
      '4',
      ...extraArgs,
    ],
    { stdio: ['ignore', 'ignore', 'pipe', 'pipe', 'pipe'] },
  );
  child.stdio[4].on('error', () => {});
  let stderr = '';
  child.stderr.on('data', (chunk) => {
    stderr += chunk.toString('utf8');
  });

  const closed = once(child, 'close');
  const lines = createInterface({ input: child.stdio[3] });
  let port = 0;
  const readyTimer = setTimeout(() => {
    try {
      child.kill('SIGKILL');
    } catch {}
  }, 15000);
  try {
    const [line] = await Promise.race([
      once(lines, 'line'),
      closed.then(([code, signal]) => {
        throw new Error(`workerlet exited before readiness (${code ?? signal}): ${stderr}`);
      }),
    ]);
    const ready = JSON.parse(line);
    assert.equal(ready.schema, 'workerlet-ready-v1');
    port = ready.port;
  } finally {
    clearTimeout(readyTimer);
    lines.close();
  }

  async function stop() {
    const killTimer = setTimeout(() => {
      if (child.exitCode === null && child.signalCode === null) {
        try {
          child.kill('SIGKILL');
        } catch {}
      }
    }, 10000);
    try {
      if (child.exitCode === null && child.signalCode === null) {
        child.stdio[4].end(Buffer.from([1]));
      }
      await closed;
    } finally {
      clearTimeout(killTimer);
    }
    assert.equal(child.exitCode, 0, `expected clean exitCode 0, got ${child.exitCode}: ${stderr}`);
  }

  return { child, port, getStderr: () => stderr, stop };
}

async function runDefaultProfileSuite(hostBin, workerBin, tmpRoot) {
  const appDir = path.join(tmpRoot, 'default-profile-app');
  fs.mkdirSync(appDir, { recursive: true });
  fs.writeFileSync(
    path.join(appDir, 'workerlet.json'),
    JSON.stringify({
      apiVersion: 'workerlet/app-v4',
      entry: 'worker.mjs',
    }),
  );

  fs.writeFileSync(
    path.join(appDir, 'worker.mjs'),
    `
const WASM = new Uint8Array(${JSON.stringify(VALID_WASM_BYTES)});

function assertDataCloneError(fn, label) {
  let caught = null;
  try {
    fn();
  } catch (err) {
    caught = err;
  }
  if (!(caught instanceof DOMException) || caught.name !== 'DataCloneError') {
    throw new Error(
      label + ': expected DOMException(DataCloneError), got ' +
        (caught ? caught.constructor?.name + '(' + caught.name + ': ' + caught.message + ')' : 'no throw'),
    );
  }
}

function assertEq(actual, expected, label) {
  if (!Object.is(actual, expected)) {
    throw new Error(label + ': expected ' + String(expected) + ', got ' + String(actual));
  }
}

function assertTrue(cond, label) {
  if (!cond) throw new Error('assertion failed: ' + label);
}

export default {
  async fetch(request) {
    const url = new URL(request.url);

    if (url.pathname === '/structured-clone-core') {
      // 1. Primitives, cycles, Map, Set, RegExp, Date, DOMException, QuotaExceededError
      const qErr = new QuotaExceededError('disk full', { quota: 100, requested: 200 });
      const dErr = new DOMException('aborted', 'AbortError');
      const m = new Map([['k1', 1], [{ nested: true }, 'v2']]);
      const s = new Set(['a', 42]);
      const re = /abc\\d+/gi;
      const dt = new Date(1700000000000);
      const graph = {
        prim: [null, undefined, true, false, 0, -0, 42, 123n, 'hello'],
        qErr,
        qErrAlias: qErr,
        dErr,
        m,
        s,
        re,
        dt,
      };
      graph.self = graph;
      const cg = structuredClone(graph);
      assertTrue(cg.self === cg, 'cyclic object');
      assertEq(cg.prim[0], null, 'null');
      assertEq(cg.prim[1], undefined, 'undefined');
      assertTrue(Object.is(cg.prim[5], -0), '-0');
      assertEq(cg.prim[7], 123n, 'bigint');
      assertTrue(cg.qErr instanceof QuotaExceededError && cg.qErr === cg.qErrAlias && cg.qErr !== qErr, 'QuotaExceededError shared ref');
      assertEq(cg.qErr.quota, 100, 'quota');
      assertEq(cg.qErr.requested, 200, 'requested');
      assertTrue(cg.dErr instanceof DOMException && cg.dErr.name === 'AbortError' && cg.dErr.message === 'aborted', 'DOMException');
      assertEq(cg.m.get('k1'), 1, 'Map');
      assertTrue(cg.s.has('a') && cg.s.has(42), 'Set');
      assertTrue(cg.re instanceof RegExp && cg.re.source === re.source && cg.re.flags === re.flags, 'RegExp');
      assertTrue(cg.dt instanceof Date && cg.dt.getTime() === 1700000000000, 'Date');

      // 2. All built-in Error subclasses + AggregateError + cause + cycles
      const errorCtors = [
        ['Error', Error],
        ['EvalError', EvalError],
        ['RangeError', RangeError],
        ['ReferenceError', ReferenceError],
        ['SyntaxError', SyntaxError],
        ['TypeError', TypeError],
        ['URIError', URIError],
      ];
      for (const [name, Ctor] of errorCtors) {
        const causeObj = { detail: name };
        const orig = new Ctor('msg-' + name, { cause: causeObj });
        const copy = structuredClone(orig);
        assertTrue(copy instanceof Ctor && copy !== orig, name + ' instanceof');
        assertEq(copy.name, name, name + ' name');
        assertEq(copy.message, 'msg-' + name, name + ' message');
        assertTrue(typeof copy.stack === 'string' && copy.stack === orig.stack, name + ' stack');
        assertTrue(copy.cause !== causeObj && copy.cause.detail === name, name + ' cause');
        assertEq(Object.getOwnPropertyDescriptor(copy, 'message').enumerable, false, name + ' message non-enum');
        assertEq(Object.getOwnPropertyDescriptor(copy, 'cause').enumerable, false, name + ' cause non-enum');
      }
      // Empty Error preserves absence of own message
      const emptyErr = structuredClone(new Error());
      assertTrue(emptyErr instanceof Error && !Object.hasOwn(emptyErr, 'message'), 'empty Error own message');

      // Cyclic cause
      const cyclicErr = new TypeError('self-cause');
      cyclicErr.cause = cyclicErr;
      const clonedCyclicErr = structuredClone(cyclicErr);
      assertTrue(clonedCyclicErr instanceof TypeError && clonedCyclicErr.cause === clonedCyclicErr, 'cyclic Error cause');

      // AggregateError with errors array + cause + cycle
      const innerRange = new RangeError('bad-range');
      const agg = new AggregateError([innerRange, 'plain-reason'], 'multi-fail', { cause: new URIError('bad-uri') });
      agg.errors.push(agg);
      const clonedAgg = structuredClone(agg);
      assertTrue(clonedAgg instanceof AggregateError && clonedAgg !== agg, 'AggregateError instanceof');
      assertEq(clonedAgg.name, 'AggregateError', 'AggregateError name');
      assertEq(clonedAgg.message, 'multi-fail', 'AggregateError message');
      assertTrue(typeof clonedAgg.stack === 'string' && clonedAgg.stack === agg.stack, 'AggregateError stack');
      assertTrue(Array.isArray(clonedAgg.errors) && clonedAgg.errors.length === 3, 'AggregateError errors len');
      assertTrue(clonedAgg.errors[0] instanceof RangeError && clonedAgg.errors[0].message === 'bad-range', 'AggregateError errors[0]');
      assertEq(clonedAgg.errors[1], 'plain-reason', 'AggregateError errors[1]');
      assertTrue(clonedAgg.errors[2] === clonedAgg, 'AggregateError cyclic errors[2]');
      assertTrue(clonedAgg.cause instanceof URIError && clonedAgg.cause.message === 'bad-uri', 'AggregateError cause');

      // 3. Blob & File (including empty, sliced, nested, shared references)
      const baseBlob = new Blob(['hello ', new Uint8Array([0x77, 0x6f, 0x72, 0x6c, 0x64])], {
        type: 'text/plain',
      });
      const slicedBlob = baseBlob.slice(2, 9, 'TEXT/CSV');
      const nestedBlob = new Blob([baseBlob, '!', slicedBlob], { type: 'application/octet-stream' });
      const clonedBlob = structuredClone(nestedBlob);
      assertTrue(clonedBlob instanceof Blob && !(clonedBlob instanceof File) && clonedBlob !== nestedBlob, 'Blob instanceof');
      assertEq(clonedBlob.type, 'application/octet-stream', 'Blob type');
      assertEq(clonedBlob.size, nestedBlob.size, 'Blob size');
      assertEq(await clonedBlob.text(), 'hello world!llo wor', 'Blob text');

      const emptyBlob = structuredClone(new Blob([], { type: 'text/plain' }));
      assertTrue(emptyBlob instanceof Blob && emptyBlob.size === 0 && emptyBlob.type === 'text/plain', 'empty Blob');

      const origFile = new File(['file-bytes-123'], 'report.txt', {
        type: 'text/plain',
        lastModified: 1700001234567,
      });
      const clonedFile = structuredClone(origFile);
      assertTrue(clonedFile instanceof File && clonedFile instanceof Blob && clonedFile !== origFile, 'File instanceof');
      assertEq(clonedFile.name, 'report.txt', 'File name');
      assertEq(clonedFile.type, 'text/plain', 'File type');
      assertEq(clonedFile.lastModified, 1700001234567, 'File lastModified');
      assertEq(clonedFile.size, 14, 'File size');
      assertEq(await clonedFile.text(), 'file-bytes-123', 'File text');

      // 4. CryptoKey (AES-GCM extractable=false & HMAC with nested algorithm.hash)
      const aesKey = await crypto.subtle.generateKey(
        { name: 'AES-GCM', length: 128 },
        false,
        ['encrypt', 'decrypt'],
      );
      const clonedAesKey = structuredClone(aesKey);
      assertTrue(clonedAesKey instanceof CryptoKey && clonedAesKey !== aesKey, 'CryptoKey AES instanceof');
      assertEq(clonedAesKey.type, 'secret', 'CryptoKey AES type');
      assertEq(clonedAesKey.extractable, false, 'CryptoKey AES extractable');
      assertEq(clonedAesKey.algorithm.name, 'AES-GCM', 'CryptoKey AES algo name');
      assertEq(clonedAesKey.algorithm.length, 128, 'CryptoKey AES algo length');
      assertEq(clonedAesKey.usages.join(','), 'encrypt,decrypt', 'CryptoKey AES usages');
      const iv = new Uint8Array(12);
      const plaintext = new TextEncoder().encode('secret-clone-payload');
      const ciphertext = await crypto.subtle.encrypt({ name: 'AES-GCM', iv }, aesKey, plaintext);
      const decrypted = new Uint8Array(
        await crypto.subtle.decrypt({ name: 'AES-GCM', iv }, clonedAesKey, ciphertext),
      );
      assertEq(new TextDecoder().decode(decrypted), 'secret-clone-payload', 'CryptoKey AES decrypt');

      const hmacKey = await crypto.subtle.generateKey(
        { name: 'HMAC', hash: 'SHA-256' },
        true,
        ['sign', 'verify'],
      );
      const clonedHmacKey = structuredClone(hmacKey);
      assertTrue(clonedHmacKey instanceof CryptoKey && clonedHmacKey !== hmacKey, 'CryptoKey HMAC instanceof');
      assertEq(clonedHmacKey.algorithm.hash.name, 'SHA-256', 'CryptoKey HMAC hash');
      const sig = await crypto.subtle.sign('HMAC', hmacKey, plaintext);
      const verified = await crypto.subtle.verify('HMAC', clonedHmacKey, sig, plaintext);
      assertEq(verified, true, 'CryptoKey HMAC verify');

      // 5. User ES6 class instances still clone as plain objects per HTML spec
      class UserBox {
        constructor() {
          this.a = 1;
          this.blob = new Blob(['in-box']);
        }
        method() {
          return 99;
        }
      }
      const clonedBox = structuredClone(new UserBox());
      assertTrue(Object.getPrototypeOf(clonedBox) === Object.prototype, 'UserBox plain proto');
      assertEq(clonedBox.a, 1, 'UserBox prop');
      assertTrue(clonedBox.blob instanceof Blob && (await clonedBox.blob.text()) === 'in-box', 'UserBox nested Blob');
      assertTrue(!('method' in clonedBox), 'UserBox methods not copied');

      // 6. Non-cloneable Web IDL platform objects throw DataCloneError (never {})
      const wasmMod = new WebAssembly.Module(WASM);
      const wasmInst = new WebAssembly.Instance(wasmMod);
      const wasmMem = new WebAssembly.Memory({ initial: 1 });
      const wasmTable = new WebAssembly.Table({ initial: 0, element: 'anyfunc' });
      const wasmGlobal = new WebAssembly.Global({ value: 'i32', mutable: true }, 7);
      const ac = new AbortController();
      const rsForReader = new ReadableStream();
      const wsForWriter = new WritableStream();
      const reader = rsForReader.getReader();
      const writer = wsForWriter.getWriter();
      const mark = performance.mark('non-cloneable-mark');

      const nonCloneables = [
        ['Request', new Request('https://example.com')],
        ['Response', new Response('body')],
        ['Headers', new Headers({ 'x-test': '1' })],
        ['FormData', new FormData()],
        ['AbortController', ac],
        ['AbortSignal', ac.signal],
        ['URL', new URL('https://example.com/p')],
        ['URLSearchParams', new URLSearchParams('a=1')],
        ['URLPattern', new URLPattern({ pathname: '/items/:id' })],
        ['Event', new Event('ping')],
        ['CustomEvent', new CustomEvent('custom', { detail: 1 })],
        ['EventTarget', new EventTarget()],
        ['TextEncoder', new TextEncoder()],
        ['TextDecoder', new TextDecoder()],
        ['CompressionStream', new CompressionStream('gzip')],
        ['DecompressionStream', new DecompressionStream('gzip')],
        ['SubtleCrypto', crypto.subtle],
        ['Crypto', crypto],
        ['MessageChannel', new MessageChannel()],
        ['Performance', performance],
        ['PerformanceMark', mark],
        ['Scheduler', scheduler],
        ['WebAssembly.Module', wasmMod],
        ['WebAssembly.Instance', wasmInst],
        ['WebAssembly.Memory', wasmMem],
        ['WebAssembly.Table', wasmTable],
        ['WebAssembly.Global', wasmGlobal],
        ['ReadableStreamDefaultReader', reader],
        ['WritableStreamDefaultWriter', writer],
        ['ReadableStream (untransferred)', new ReadableStream()],
        ['WritableStream (untransferred)', new WritableStream()],
        ['TransformStream (untransferred)', new TransformStream()],
      ];
      for (const [label, obj] of nonCloneables) {
        assertDataCloneError(() => structuredClone(obj), 'structuredClone(' + label + ')');
      }
      reader.releaseLock();
      writer.releaseLock();

      // 7. Resizable ArrayBuffer: fixed-length vs length-tracking views, OOB, shrink rollback
      const rab = new ArrayBuffer(8, { maxByteLength: 16 });
      new Uint8Array(rab).set([1, 2, 3, 4, 5, 6, 7, 8]);
      const fixedView = new Uint8Array(rab, 2, 4);
      const track0 = new Uint8Array(rab);
      const trackOff = new Uint8Array(rab, 2);
      const dvTrack = new DataView(rab, 2);
      const dvFixed = new DataView(rab, 2, 4);

      const clonedRabViews = structuredClone({ fixedView, track0, trackOff, dvTrack, dvFixed });
      const clonedRab = clonedRabViews.track0.buffer;
      assertTrue(clonedRab.resizable === true && clonedRab.maxByteLength === 16, 'cloned RAB resizable/maxByteLength');
      assertTrue(clonedRabViews.fixedView.buffer === clonedRab, 'shared RAB backing');
      assertEq(clonedRabViews.fixedView.byteLength, 4, 'initial fixedView len');
      assertEq(clonedRabViews.track0.byteLength, 8, 'initial track0 len');
      assertEq(clonedRabViews.trackOff.byteLength, 6, 'initial trackOff len');
      assertEq(clonedRabViews.dvTrack.byteLength, 6, 'initial dvTrack len');
      assertEq(clonedRabViews.dvFixed.byteLength, 4, 'initial dvFixed len');

      clonedRab.resize(12);
      assertEq(clonedRabViews.fixedView.byteLength, 4, 'fixedView stays fixed after grow');
      assertEq(clonedRabViews.dvFixed.byteLength, 4, 'dvFixed stays fixed after grow');
      assertEq(clonedRabViews.track0.byteLength, 12, 'track0 grows with RAB');
      assertEq(clonedRabViews.trackOff.byteLength, 10, 'trackOff grows with RAB');
      assertEq(clonedRabViews.dvTrack.byteLength, 10, 'dvTrack grows with RAB');

      clonedRab.resize(4);
      assertEq(clonedRabViews.track0.byteLength, 4, 'track0 shrinks with RAB');
      assertEq(clonedRabViews.trackOff.byteLength, 2, 'trackOff shrinks with RAB');
      assertEq(clonedRabViews.dvTrack.byteLength, 2, 'dvTrack shrinks with RAB');

      // Out-of-bounds view on shrunk RAB must throw DataCloneError
      const oobRab = new ArrayBuffer(8, { maxByteLength: 16 });
      const oobView = new Uint8Array(oobRab, 4, 4);
      oobRab.resize(2);
      assertDataCloneError(() => structuredClone(oobView), 'OOB fixed TypedArray on shrunk RAB');

      // Phase C shrink rollback: getter shrinks RAB mid-clone -> sibling transfer stays live
      const shrinkRab = new ArrayBuffer(8, { maxByteLength: 16 });
      const shrinkView = new Uint8Array(shrinkRab, 2, 4);
      const siblingBuf = new ArrayBuffer(4);
      new Uint8Array(siblingBuf).set([9, 8, 7, 6]);
      const hostileShrink = {
        view: shrinkView,
        sibling: siblingBuf,
        get shrinkIt() {
          shrinkRab.resize(2);
          return 1;
        },
      };
      assertDataCloneError(
        () => structuredClone(hostileShrink, { transfer: [siblingBuf] }),
        'Phase C RAB shrink rollback',
      );
      assertEq(siblingBuf.detached, false, 'siblingBuf stays attached after Phase C shrink rollback');
      assertEq(new Uint8Array(siblingBuf)[0], 9, 'siblingBuf data intact');

      // 8. Phase C MessagePort close rollback
      const chRollback = new MessageChannel();
      const sib2 = new ArrayBuffer(4);
      const hostileClose = {
        buf: sib2,
        get closePort() {
          chRollback.port1.close();
          return chRollback.port1;
        },
      };
      assertDataCloneError(
        () => structuredClone(hostileClose, { transfer: [sib2, chRollback.port1] }),
        'Phase C MessagePort close rollback',
      );
      assertEq(sib2.detached, false, 'sib2 stays attached after Phase C port close');
      chRollback.port2.close();

      return Response.json({ ok: true });
    }

    if (url.pathname === '/message-port-parity') {
      const ch = new MessageChannel();
      const key = await crypto.subtle.generateKey({ name: 'AES-GCM', length: 128 }, false, [
        'encrypt',
        'decrypt',
      ]);
      const iv = new Uint8Array(12);
      const ct = await crypto.subtle.encrypt(
        { name: 'AES-GCM', iv },
        key,
        new TextEncoder().encode('via-port'),
      );

      // Non-cloneable Web IDL objects must throw DataCloneError in MessagePort.postMessage too
      assertDataCloneError(() => ch.port1.postMessage(new Request('https://example.com')), 'postMessage(Request)');
      assertDataCloneError(() => ch.port1.postMessage(new Headers()), 'postMessage(Headers)');
      assertDataCloneError(() => ch.port1.postMessage(new URL('https://example.com')), 'postMessage(URL)');
      assertDataCloneError(() => ch.port1.postMessage(crypto.subtle), 'postMessage(SubtleCrypto)');

      const agg = new AggregateError([new SyntaxError('bad-syntax')], 'port-agg', {
        cause: new RangeError('port-cause'),
      });
      agg.cause.cause = agg;

      const rab = new ArrayBuffer(6, { maxByteLength: 12 });
      new Uint8Array(rab).set([10, 20, 30, 40, 50, 60]);
      const rabView = new Uint8Array(rab, 2);

      const xferBuf = new ArrayBuffer(4);
      new Uint8Array(xferBuf).set([1, 2, 3, 4]);
      const rs = new ReadableStream({
        start(c) {
          c.enqueue('port-chunk');
          c.close();
        },
      });
      const written = [];
      const ws = new WritableStream({
        write(chunk) {
          written.push(chunk);
        },
      });
      const subCh = new MessageChannel();

      class PlainUser {
        constructor() {
          this.x = 7;
        }
      }

      const payload = {
        agg,
        blob: new Blob(['port-blob'], { type: 'text/plain' }),
        file: new File(['port-file'], 'p.txt', { type: 'text/plain', lastModified: 42 }),
        key,
        rabView,
        xferBuf,
        rs,
        ws,
        subPort: subCh.port1,
        user: new PlainUser(),
      };

      const delivered = await new Promise((resolve) => {
        ch.port2.onmessage = (ev) => resolve({ data: ev.data, ports: ev.ports });
        ch.port1.postMessage(payload, [xferBuf, rs, ws, subCh.port1]);
      });

      assertEq(xferBuf.detached, true, 'postMessage detached xferBuf');
      assertEq(rs.locked, true, 'postMessage locked rs');
      assertEq(ws.locked, true, 'postMessage locked ws');
      assertEq(delivered.ports.length, 1, 'delivered ports count');
      assertTrue(delivered.data.subPort === delivered.ports[0], 'transferred port identity');

      const d = delivered.data;
      assertTrue(d.agg instanceof AggregateError && d.agg.errors[0] instanceof SyntaxError, 'postMessage AggregateError');
      assertTrue(d.agg.cause instanceof RangeError && d.agg.cause.cause === d.agg, 'postMessage cyclic Error cause');
      assertTrue(d.blob instanceof Blob && (await d.blob.text()) === 'port-blob', 'postMessage Blob');
      assertTrue(d.file instanceof File && d.file.name === 'p.txt' && d.file.lastModified === 42 && (await d.file.text()) === 'port-file', 'postMessage File');
      const dec = new TextDecoder().decode(
        new Uint8Array(await crypto.subtle.decrypt({ name: 'AES-GCM', iv }, d.key, ct)),
      );
      assertEq(dec, 'via-port', 'postMessage CryptoKey decrypt');
      assertEq(d.rabView.byteLength, 4, 'postMessage RAB view initial');
      d.rabView.buffer.resize(10);
      assertEq(d.rabView.byteLength, 8, 'postMessage RAB view tracks resize');
      assertEq([...new Uint8Array(d.xferBuf)].join(','), '1,2,3,4', 'postMessage xferBuf bytes');
      assertEq((await d.rs.getReader().read()).value, 'port-chunk', 'postMessage ReadableStream');
      const w = d.ws.getWriter();
      await w.write('ws-msg');
      await w.close();
      assertEq(written.join(','), 'ws-msg', 'postMessage WritableStream');
      assertTrue(Object.getPrototypeOf(d.user) === Object.prototype && d.user.x === 7, 'postMessage user class');

      ch.port1.close();
      ch.port2.close();
      subCh.port2.close();
      delivered.ports[0].close();

      return Response.json({ ok: true });
    }

    if (url.pathname === '/formdata-multipart') {
      const boundary = 'abc123';
      const body = [
        '--' + boundary,
        'Content-Disposition: form-data; filename="report.pdf"; name="doc"',
        'Content-Type: application/pdf',
        '',
        'pdf-payload',
        '--' + boundary,
        'Content-Disposition: form-data; name=field1',
        '',
        'unquoted-value',
        '--' + boundary,
        'Content-Disposition: form-data; name="semi;key"; filename="a;\\\\"b\\\\".txt"',
        'Content-Type: text/plain',
        '',
        'quoted-special',
        '--' + boundary,
        'Content-Disposition: form-data; name="emptyfn"; filename=""',
        '',
        'empty-name-bytes',
        '--' + boundary + '--',
        '',
      ].join('\\r\\n');

      const ct = 'multipart/form-data; boundary=abc123 ; charset=utf-8';
      for (const [label, carrier] of [
        ['Request', new Request('https://example.com/upload', { method: 'POST', headers: { 'content-type': ct }, body })],
        ['Response', new Response(body, { headers: { 'content-type': ct } })],
      ]) {
        const fd = await carrier.formData();
        const doc = fd.get('doc');
        assertTrue(doc instanceof File, label + ': doc must be File when filename precedes name');
        assertEq(doc.name, 'report.pdf', label + ': doc filename');
        assertEq(doc.type, 'application/pdf', label + ': doc content-type');
        assertEq(await doc.text(), 'pdf-payload', label + ': doc body');
        assertEq(fd.get('report.pdf'), null, label + ': filename must not be misparsed as field name');

        assertEq(fd.get('field1'), 'unquoted-value', label + ': unquoted RFC 7578 token name');

        const special = fd.get('semi;key');
        assertTrue(special instanceof File, label + ': quoted semicolon key');
        assertEq(special.name, 'a;"b".txt', label + ': escaped quotes and semicolon in filename');
        assertEq(await special.text(), 'quoted-special', label + ': special body');

        const emptyFn = fd.get('emptyfn');
        assertTrue(emptyFn instanceof File && emptyFn.name === '', label + ': empty filename produces File');
        assertEq(await emptyFn.text(), 'empty-name-bytes', label + ': emptyfn body');
      }

      return Response.json({ ok: true });
    }

    if (url.pathname === '/scope-mark') {
      const prevCount = performance.getEntries().length;
      performance.mark('req-scoped-mark');
      const afterCount = performance.getEntries().length;
      return Response.json({ prevCount, afterCount });
    }

    return new Response('not found', { status: 404 });
  },
};
`,
  );

  const server = await startSingleWorkerWithStopFd(hostBin, workerBin, appDir);
  try {
    for (const ep of ['/structured-clone-core', '/message-port-parity', '/formdata-multipart']) {
      const res = await httpGet(server.port, ep);
      assert.equal(
        res.status,
        200,
        `${ep} failed (${res.status}): ${res.body}\n${server.getStderr()}`,
      );
      assert.deepEqual(JSON.parse(res.body), { ok: true }, ep);
    }

    // R-05: sequential requests on the same single worker must not leak performance entries
    const s1 = await httpGet(server.port, '/scope-mark');
    assert.equal(s1.status, 200, s1.body);
    assert.deepEqual(JSON.parse(s1.body), { prevCount: 0, afterCount: 1 });
    const s2 = await httpGet(server.port, '/scope-mark');
    assert.equal(s2.status, 200, s2.body);
    assert.deepEqual(JSON.parse(s2.body), { prevCount: 0, afterCount: 1 });
  } finally {
    await server.stop();
  }
}

async function runNodeCompatGapsSuite(hostBin, workerBin, tmpRoot) {
  const appDir = path.join(tmpRoot, 'node-compat-gaps-app');
  fs.mkdirSync(appDir, { recursive: true });
  fs.writeFileSync(
    path.join(appDir, 'workerlet.json'),
    JSON.stringify({
      apiVersion: 'workerlet/app-v4',
      entry: 'worker.mjs',
      compatibility: { flags: ['nodejs_compat'] },
    }),
  );

  fs.writeFileSync(
    path.join(appDir, 'worker.mjs'),
    `
import { fileURLToPath, pathToFileURL } from 'node:url';
import * as streamWeb from 'node:stream/web';
import { File as NodeBufferFile, Blob as NodeBufferBlob } from 'node:buffer';

function assertEq(actual, expected, label) {
  if (!Object.is(actual, expected)) {
    throw new Error(label + ': expected ' + String(expected) + ', got ' + String(actual));
  }
}

function assertErrorCode(fn, expectedCode, label) {
  let caught = null;
  try {
    fn();
  } catch (err) {
    caught = err;
  }
  if (!caught || caught.code !== expectedCode) {
    throw new Error(
      label + ': expected ' + expectedCode + ', got ' + (caught ? caught.code + ':' + caught.message : 'no throw'),
    );
  }
}

export default {
  async fetch() {
    // 1. node:url fileURLToPath(url, { windows: true | false }) + pathToFileURL roundtrip
    assertEq(fileURLToPath('file:///foo/bar%20baz'), '/foo/bar baz', 'default posix');
    assertEq(
      fileURLToPath('file:///foo/bar%20baz', { windows: false }),
      '/foo/bar baz',
      'explicit posix',
    );
    assertEq(
      fileURLToPath('file:///C:/foo/bar%20baz', { windows: true }),
      'C:\\\\foo\\\\bar baz',
      'windows drive',
    );
    assertEq(
      fileURLToPath('file://localhost/C:/dir/sub', { windows: true }),
      'C:\\\\dir\\\\sub',
      'windows localhost drive',
    );
    assertEq(
      fileURLToPath('file://server/share/dir/file.txt', { windows: true }),
      '\\\\\\\\server\\\\share\\\\dir\\\\file.txt',
      'windows UNC',
    );
    assertEq(
      fileURLToPath(pathToFileURL('C:\\\\a\\\\b c', { windows: true }), { windows: true }),
      'C:\\\\a\\\\b c',
      'windows drive roundtrip',
    );
    assertEq(
      fileURLToPath(pathToFileURL('\\\\\\\\srv\\\\share\\\\f.txt', { windows: true }), {
        windows: true,
      }),
      '\\\\\\\\srv\\\\share\\\\f.txt',
      'windows UNC roundtrip',
    );
    assertErrorCode(
      () => fileURLToPath('file:///foo/bar', { windows: true }),
      'ERR_INVALID_FILE_URL_PATH',
      'windows relative path rejected',
    );
    assertErrorCode(
      () => fileURLToPath('file:///C:/a%5Cb', { windows: true }),
      'ERR_INVALID_FILE_URL_PATH',
      'windows %5C rejected',
    );
    assertErrorCode(
      () => fileURLToPath('file:///C:/a%2Fb', { windows: true }),
      'ERR_INVALID_FILE_URL_PATH',
      'windows %2F rejected',
    );
    assertErrorCode(
      () => fileURLToPath('file://server/share', { windows: false }),
      'ERR_INVALID_FILE_URL_HOST',
      'posix remote host rejected',
    );

    // 2. node:stream/web exports all 13 Web Streams classes (including the 8 controllers/readers/writers)
    const builtinStreamWeb = process.getBuiltinModule('node:stream/web');
    const expectedStreamWebClasses = [
      'ReadableStream',
      'ReadableStreamDefaultReader',
      'ReadableStreamBYOBReader',
      'ReadableStreamBYOBRequest',
      'ReadableByteStreamController',
      'ReadableStreamDefaultController',
      'WritableStream',
      'WritableStreamDefaultWriter',
      'WritableStreamDefaultController',
      'TransformStream',
      'TransformStreamDefaultController',
      'ByteLengthQueuingStrategy',
      'CountQueuingStrategy',
    ];
    for (const name of expectedStreamWebClasses) {
      assertEq(typeof streamWeb[name], 'function', 'ESM node:stream/web.' + name);
      assertEq(streamWeb[name], globalThis[name], 'ESM node:stream/web.' + name + ' === globalThis');
      assertEq(builtinStreamWeb[name], globalThis[name], 'getBuiltinModule node:stream/web.' + name);
    }

    // 3. node:buffer re-exports File & Blob matching globalThis
    const builtinBuffer = process.getBuiltinModule('node:buffer');
    assertEq(NodeBufferFile, globalThis.File, 'ESM node:buffer File');
    assertEq(NodeBufferBlob, globalThis.Blob, 'ESM node:buffer Blob');
    assertEq(builtinBuffer.File, globalThis.File, 'getBuiltinModule node:buffer File');
    const f = new NodeBufferFile(['hello'], 'hi.txt', { type: 'text/plain' });
    assertEq(f instanceof globalThis.File, true, 'node:buffer File instanceof globalThis.File');
    assertEq(await f.text(), 'hello', 'node:buffer File text');

    return Response.json({ ok: true });
  },
};
`,
  );

  const server = await startSingleWorkerWithStopFd(hostBin, workerBin, appDir);
  try {
    const res = await httpGet(server.port, '/');
    assert.equal(
      res.status,
      200,
      `node-compat-gaps failed (${res.status}): ${res.body}\n${server.getStderr()}`,
    );
    assert.deepEqual(JSON.parse(res.body), { ok: true });
  } finally {
    await server.stop();
  }
}

async function main() {
  const { host, worker } = parseBinaries(process.argv);
  const tmpRoot = fs.mkdtempSync(path.join(os.tmpdir(), 'workerlet-structured-clone-'));
  try {
    await runDefaultProfileSuite(host, worker, tmpRoot);
    await runNodeCompatGapsSuite(host, worker, tmpRoot);
    console.log('PASS: structuredClone unification, formData multipart, and nodejs_compat gaps');
  } finally {
    fs.rmSync(tmpRoot, { recursive: true, force: true, maxRetries: 10, retryDelay: 100 });
  }
}

await main();
