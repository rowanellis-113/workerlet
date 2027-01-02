#!/usr/bin/env node
// Permanent regression suite for WL-FN-P1-1 (WHATWG Compression Streams §4 DecompressionStream):
// 1. Empty stream (0 bytes written then closed) MUST reject with TypeError across
//    gzip, deflate, and deflate-raw.
// 2. Truncated header, truncated compressed body, and truncated gzip trailer MUST
//    reject with TypeError on flush().
// 3. Gzip 8-byte trailer arriving across arbitrary chunk boundaries (including
//    split CRC32/ISIZE and 1-byte streaming) MUST validate CRC32 and ISIZE:
//    valid trailer succeeds; corrupted CRC32 or ISIZE in a subsequent chunk MUST
//    reject with TypeError.
// 4. Non-empty trailing junk bytes (both in the same chunk and in a follow-up
//    chunk) MUST reject with TypeError across gzip, deflate, and deflate-raw,
//    while an empty Uint8Array(0) chunk after stream end remains harmless.
// 5. All decompression failures MUST throw TypeError (not plain Error).

import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import {
  httpGet,
  parseArgs,
  startSingleWorkerHost as startHost,
  stopHost,
} from './helpers/host_harness.mjs';

async function main() {
  const { host: hostBin, worker: workerBin } = parseArgs(process.argv);
  const tmpRoot = fs.mkdtempSync(path.join(os.tmpdir(), 'workerlet-decompression-stream-'));
  const appDir = path.join(tmpRoot, 'app');
  fs.mkdirSync(appDir, { recursive: true });

  fs.writeFileSync(
    path.join(appDir, 'workerlet.json'),
    JSON.stringify({ apiVersion: 'workerlet/app-v4', entry: 'worker.mjs' }),
  );

  fs.writeFileSync(
    path.join(appDir, 'worker.mjs'),
    `
const FORMATS = ['gzip', 'deflate', 'deflate-raw'];
const enc = new TextEncoder();
const dec = new TextDecoder();

async function compress(format, bytes) {
  const cs = new CompressionStream(format);
  const writer = cs.writable.getWriter();
  const writeDone = (async () => {
    if (bytes.byteLength > 0) {
      await writer.write(bytes);
    }
    await writer.close();
  })();
  const reader = cs.readable.getReader();
  const chunks = [];
  let total = 0;
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    chunks.push(value);
    total += value.byteLength;
  }
  await writeDone;
  const out = new Uint8Array(total);
  let offset = 0;
  for (const c of chunks) {
    out.set(c, offset);
    offset += c.byteLength;
  }
  return out;
}

async function decompressChunks(format, chunks) {
  const ds = new DecompressionStream(format);
  const writer = ds.writable.getWriter();
  const reader = ds.readable.getReader();

  const writePromise = (async () => {
    for (const chunk of chunks) {
      await writer.write(chunk);
    }
    await writer.close();
  })();

  const readPromise = (async () => {
    const outChunks = [];
    let total = 0;
    for (;;) {
      const { done, value } = await reader.read();
      if (done) break;
      outChunks.push(value);
      total += value.byteLength;
    }
    const out = new Uint8Array(total);
    let offset = 0;
    for (const c of outChunks) {
      out.set(c, offset);
      offset += c.byteLength;
    }
    return out;
  })();

  const [writeRes, readRes] = await Promise.allSettled([writePromise, readPromise]);
  if (readRes.status === 'rejected') {
    throw readRes.reason;
  }
  if (writeRes.status === 'rejected') {
    throw writeRes.reason;
  }
  return readRes.value;
}

async function expectTypeError(fn) {
  try {
    await fn();
    return { rejected: false, name: 'none', isTypeError: false };
  } catch (err) {
    return {
      rejected: true,
      name: err?.name ?? String(err),
      isTypeError: err instanceof TypeError,
    };
  }
}

export default {
  async fetch() {
    const payload = enc.encode('workerlet-decompression-stream-conformance-payload-' + 'ABCD'.repeat(64));
    const largePayload = enc.encode('large-stream-block-0123456789abcdef-'.repeat(700));
    const results = {};

    for (const fmt of FORMATS) {
      const compressed = await compress(fmt, payload);
      const compressedEmpty = await compress(fmt, new Uint8Array(0));
      const compressedLarge = await compress(fmt, largePayload);

      // 1. Valid round-trips (normal, empty payload, >16 KiB payload, empty trailing chunk, 1-byte chunks)
      const rtNormal = dec.decode(await decompressChunks(fmt, [compressed])) === dec.decode(payload);
      const rtEmptyPayload = (await decompressChunks(fmt, [compressedEmpty])).byteLength === 0;
      const rtLarge = dec.decode(await decompressChunks(fmt, [compressedLarge])) === dec.decode(largePayload);
      const rtTrailingEmptyChunk =
        dec.decode(await decompressChunks(fmt, [compressed, new Uint8Array(0)])) === dec.decode(payload);
      const oneByteChunks = Array.from(compressed, (b) => new Uint8Array([b]));
      const rtByteByByte = dec.decode(await decompressChunks(fmt, oneByteChunks)) === dec.decode(payload);

      // 2. Empty stream (0 bytes written) MUST reject with TypeError
      const emptyStream = await expectTypeError(() => decompressChunks(fmt, []));

      // 3. Truncated header / body MUST reject with TypeError
      const truncHeaderLen = fmt === 'gzip' ? 5 : 1;
      const truncHeader = await expectTypeError(() =>
        decompressChunks(fmt, [compressed.slice(0, truncHeaderLen)]),
      );
      const truncBody = await expectTypeError(() =>
        decompressChunks(fmt, [compressed.slice(0, Math.max(truncHeaderLen, compressed.byteLength - 4))]),
      );

      // 4. Trailing junk (same chunk AND separate follow-up chunk) MUST reject with TypeError
      const withJunkSame = new Uint8Array(compressed.byteLength + 2);
      withJunkSame.set(compressed, 0);
      withJunkSame[compressed.byteLength] = 0xde;
      withJunkSame[compressed.byteLength + 1] = 0xad;
      const trailingSameChunk = await expectTypeError(() => decompressChunks(fmt, [withJunkSame]));
      const trailingNextChunk = await expectTypeError(() =>
        decompressChunks(fmt, [compressed, new Uint8Array([0x01])]),
      );

      results[fmt] = {
        rtNormal,
        rtEmptyPayload,
        rtLarge,
        rtTrailingEmptyChunk,
        rtByteByByte,
        emptyStream,
        truncHeader,
        truncBody,
        trailingSameChunk,
        trailingNextChunk,
      };
    }

    // 5. Gzip-specific split-chunk trailer verification & header validation
    const gz = await compress('gzip', payload);
    const bodyEnd = gz.byteLength - 8;

    // Split exactly between deflate body and 8-byte trailer, and split 3 + 5 inside trailer
    const gzSplitExactOk =
      dec.decode(await decompressChunks('gzip', [gz.slice(0, bodyEnd), gz.slice(bodyEnd)])) ===
      dec.decode(payload);
    const gzSplitMidOk =
      dec.decode(
        await decompressChunks('gzip', [
          gz.slice(0, bodyEnd + 3),
          gz.slice(bodyEnd + 3),
        ]),
      ) === dec.decode(payload);

    // Truncated trailer (only 4 of 8 trailer bytes)
    const gzTruncTrailer = await expectTypeError(() =>
      decompressChunks('gzip', [gz.slice(0, bodyEnd), gz.slice(bodyEnd, bodyEnd + 4)]),
    );

    // Corrupted CRC32 arriving in 2nd chunk
    const gzBadCrc = gz.slice();
    gzBadCrc[bodyEnd + 2] ^= 0xff;
    const gzSplitBadCrc = await expectTypeError(() =>
      decompressChunks('gzip', [gzBadCrc.slice(0, bodyEnd), gzBadCrc.slice(bodyEnd)]),
    );

    // Corrupted ISIZE arriving in 2nd chunk (split mid-trailer)
    const gzBadIsize = gz.slice();
    gzBadIsize[gzBadIsize.byteLength - 1] ^= 0x01;
    const gzSplitBadIsize = await expectTypeError(() =>
      decompressChunks('gzip', [gzBadIsize.slice(0, bodyEnd + 4), gzBadIsize.slice(bodyEnd + 4)]),
    );

    // Extra trailing byte after split trailer
    const gzSplitExtra = new Uint8Array(9);
    gzSplitExtra.set(gz.slice(bodyEnd), 0);
    gzSplitExtra[8] = 0x42;
    const gzSplitTrailingJunk = await expectTypeError(() =>
      decompressChunks('gzip', [gz.slice(0, bodyEnd), gzSplitExtra]),
    );

    // Reserved FLG bits set in gzip header (RFC 1952 §2.3.1)
    const gzBadFlg = gz.slice();
    gzBadFlg[3] |= 0x20;
    const gzReservedFlg = await expectTypeError(() => decompressChunks('gzip', [gzBadFlg]));

    return Response.json({
      formats: results,
      gzipSpecific: {
        gzSplitExactOk,
        gzSplitMidOk,
        gzTruncTrailer,
        gzSplitBadCrc,
        gzSplitBadIsize,
        gzSplitTrailingJunk,
        gzReservedFlg,
      },
    });
  },
};
`,
  );

  const { child, port, getStderr } = await startHost(hostBin, workerBin, appDir, [
    '--strict-sandbox',
    'on',
  ]);
  try {
    const res = await httpGet(port, '/');
    assert.equal(res.status, 200, `status=${res.status}: ${res.body}\n${getStderr()}`);
    const body = JSON.parse(res.body);
    const expectedTypeError = { rejected: true, name: 'TypeError', isTypeError: true };

    for (const fmt of ['gzip', 'deflate', 'deflate-raw']) {
      assert.deepEqual(
        body.formats[fmt],
        {
          rtNormal: true,
          rtEmptyPayload: true,
          rtLarge: true,
          rtTrailingEmptyChunk: true,
          rtByteByByte: true,
          emptyStream: expectedTypeError,
          truncHeader: expectedTypeError,
          truncBody: expectedTypeError,
          trailingSameChunk: expectedTypeError,
          trailingNextChunk: expectedTypeError,
        },
        `DecompressionStream contract mismatch for format=${fmt}`,
      );
    }

    assert.deepEqual(body.gzipSpecific, {
      gzSplitExactOk: true,
      gzSplitMidOk: true,
      gzTruncTrailer: expectedTypeError,
      gzSplitBadCrc: expectedTypeError,
      gzSplitBadIsize: expectedTypeError,
      gzSplitTrailingJunk: expectedTypeError,
      gzReservedFlg: expectedTypeError,
    });

    console.log('PASS: decompression_stream_contract');
  } finally {
    await stopHost(child);
    fs.rmSync(tmpRoot, { recursive: true, force: true });
  }
}

main().catch((err) => {
  console.error(err);
  process.exit(1);
});
