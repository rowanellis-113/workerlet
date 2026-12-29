import assert from 'node:assert/strict';
import fs from 'node:fs';
import { createRequire } from 'node:module';
import test from 'node:test';
import {
  DEFAULT_MANIFEST_PATH,
  MODULE_PREFIX_RULES,
  SUPPORTED_MODULES,
  classifyParallelFile,
} from '../../tools/run-node-parallel-suite.mjs';
import { NodeTestSkip, createCommonShim } from './common-shim.mjs';

test('manifest.json schema and disjoint classification sets', () => {
  const manifest = JSON.parse(fs.readFileSync(DEFAULT_MANIFEST_PATH, 'utf8'));
  assert.equal(manifest.schema, 'workerlet-node-parallel-manifest-v1');
  assert.equal(manifest.repository, 'https://github.com/nodejs/node.git');
  assert.match(manifest.commit, /^[0-9a-f]{40}$/);
  assert.ok(Array.isArray(manifest.sparseCheckoutPaths) && manifest.sparseCheckoutPaths.length > 0);
  assert.ok(Array.isArray(manifest.expectedPass) && manifest.expectedPass.length > 0);
  assert.ok(Array.isArray(manifest.expectedRuntimeSkip));
  assert.equal(typeof manifest.expectedFail, 'object');
  assert.deepEqual(manifest.expectedFail, {}, 'expectedFail must remain empty (100% parity lock)');
  assert.deepEqual(
    manifest.excludedVacuous || {},
    {},
    'excludedVacuous must remain empty (100% parity lock)',
  );

  const passSorted = [...manifest.expectedPass].sort();
  assert.deepEqual(manifest.expectedPass, passSorted, 'expectedPass must be sorted');
  const skipSorted = [...manifest.expectedRuntimeSkip].sort();
  assert.deepEqual(manifest.expectedRuntimeSkip, skipSorted, 'expectedRuntimeSkip must be sorted');

  const seen = new Set();
  for (const file of manifest.expectedPass) {
    assert.ok(!seen.has(file), `duplicate file in expectedPass: ${file}`);
    seen.add(file);
  }
  for (const file of manifest.expectedRuntimeSkip) {
    assert.ok(!seen.has(file), `overlap with expectedRuntimeSkip: ${file}`);
    seen.add(file);
  }
  for (const [file, reason] of Object.entries(manifest.expectedFail)) {
    assert.ok(!seen.has(file), `overlap with expectedFail: ${file}`);
    assert.ok(typeof reason === 'string' && reason.length > 0, `empty reason for ${file}`);
    assert.doesNotMatch(
      reason,
      /file:\/\/\/[A-Za-z]:|AppData\/Local\/Temp|\/Users\/|C:\\Users\\/i,
      `expectedFail reason must not contain local temp/user path for ${file}`,
    );
    seen.add(file);
  }
  if (manifest.excludedVacuous !== undefined) {
    assert.equal(typeof manifest.excludedVacuous, 'object');
    for (const [file, reason] of Object.entries(manifest.excludedVacuous)) {
      assert.ok(!seen.has(file), `overlap with excludedVacuous: ${file}`);
      assert.ok(typeof reason === 'string' && reason.length > 0, `empty reason for ${file}`);
      seen.add(file);
    }
  }
  if (manifest.expectedSandboxLimitSkip !== undefined) {
    assert.equal(typeof manifest.expectedSandboxLimitSkip, 'object');
    for (const [file, reason] of Object.entries(manifest.expectedSandboxLimitSkip)) {
      assert.ok(!seen.has(file), `overlap with expectedSandboxLimitSkip: ${file}`);
      assert.ok(typeof reason === 'string' && reason.length > 0, `empty reason for ${file}`);
      seen.add(file);
    }
  }

  assert.equal(typeof manifest.corpusFileDigests, 'object');
  assert.match(manifest.corpusFileDigests.LICENSE, /^[0-9a-f]{64}$/);
  const expectedDigestKeys = new Set(['LICENSE']);
  for (const file of seen) {
    assert.ok(
      MODULE_PREFIX_RULES.some(([, re]) => re.test(file)),
      `classified file does not match any supported module prefix: ${file}`,
    );
    const key = `test/parallel/${file}`;
    expectedDigestKeys.add(key);
    assert.match(
      manifest.corpusFileDigests[key] || '',
      /^[0-9a-f]{64}$/,
      `missing or invalid SHA-256 digest in corpusFileDigests for ${key}`,
    );
  }
  const extraDigestKeys = Object.keys(manifest.corpusFileDigests).filter(
    (k) => !expectedDigestKeys.has(k),
  );
  assert.deepEqual(
    extraDigestKeys,
    [],
    `orphaned entries in manifest.corpusFileDigests: ${extraDigestKeys.join(', ')}`,
  );
  assert.deepEqual(
    [...manifest.supportedModules].sort(),
    [...SUPPORTED_MODULES].sort(),
    'manifest.supportedModules must match SUPPORTED_MODULES',
  );
});

test('classifyParallelFile skips unsupported modules, flags, unsupported deps, and fixtures', () => {
  assert.deepEqual(classifyParallelFile('test-fs-read.js', "require('fs');"), {
    runnable: false,
    bucket: null,
    skipReason: 'unsupported-module',
  });
  assert.deepEqual(
    classifyParallelFile(
      'test-buffer-flags.js',
      "// Flags: --expose-internals\nrequire('buffer');",
    ),
    {
      runnable: false,
      bucket: 'buffer',
      skipReason: 'requires-node-flags',
    },
  );
  assert.deepEqual(
    classifyParallelFile('test-buffer-spawn.js', "require('../common'); require('child_process');"),
    {
      runnable: false,
      bucket: 'buffer',
      skipReason: 'unsupported-dep:child_process',
    },
  );
  assert.deepEqual(
    classifyParallelFile('test-crypto-fixtures.js', "require('../common/fixtures');"),
    {
      runnable: false,
      bucket: 'crypto',
      skipReason: 'helper-fixture:../common/fixtures',
    },
  );
  assert.deepEqual(
    classifyParallelFile('test-process-exit.js', "require('../common'); process.exit(0);"),
    {
      runnable: false,
      bucket: 'process',
      skipReason: 'non-isolate-cap:process.exit',
    },
  );
  assert.deepEqual(
    classifyParallelFile(
      'test-stream-base-typechecking.js',
      "const net = require('net'); net.createServer();",
    ),
    {
      runnable: false,
      bucket: 'stream',
      skipReason: 'non-isolate-cap:net.createServer',
    },
  );
  assert.deepEqual(
    classifyParallelFile(
      'test-async-hooks-async-await.js',
      'assert.strictEqual(asyncIds[0][1], asyncIds[1][0]); assert.strictEqual(asyncIds[0][1], asyncIds[3][0]); assert.strictEqual(asyncIds[1][1], asyncIds[2][0]);',
    ),
    {
      runnable: false,
      bucket: 'async_hooks',
      skipReason: 'non-isolate-cap:v8-engine.async-await-throwaway-promise-graph',
    },
  );
  assert.deepEqual(
    classifyParallelFile(
      'test-buffer-alloc.js',
      "const common = require('../common'); const assert = require('node:assert');",
    ),
    {
      runnable: true,
      bucket: 'buffer',
      skipReason: null,
    },
  );
});

test('common-shim tracks mustCall, mustCallAtLeast, mustNotCall, expectsError, and skip', () => {
  const req = createRequire(import.meta.url);
  const common = createCommonShim(req);

  const once = common.mustCall((x) => x + 1, 1);
  assert.equal(common.__allMustCallsSatisfied(), false);
  assert.equal(once(41), 42);
  assert.equal(common.__allMustCallsSatisfied(), true);

  const atLeast = common.mustCallAtLeast(() => {}, 2);
  atLeast();
  assert.throws(() => common.__verifyMustCalls(), /Expected at least 2, actual 1/);
  atLeast();
  common.__verifyMustCalls();

  const forbidden = common.mustNotCall('should not fire');
  assert.throws(() => forbidden(), /should not fire/);
  assert.throws(() => common.__verifyMustCalls(), /should not fire/);

  const common2 = createCommonShim(req);
  const checkErr = common2.expectsError({ code: 'ERR_TEST' }, 1);
  const err = new Error('boom');
  err.code = 'ERR_TEST';
  checkErr(err);
  common2.__verifyMustCalls();

  assert.throws(() => common2.skip('not supported'), NodeTestSkip);
  common2.expectWarning('DeprecationWarning', 'expected test warning', 'DEP9999');
  assert.equal(common2.__allMustCallsSatisfied(), false);
  const w = new Error('expected test warning');
  w.name = 'DeprecationWarning';
  w.code = 'DEP9999';
  process.emit('warning', w);
  assert.equal(common2.__allMustCallsSatisfied(), true);
  common2.__verifyMustCalls();
  assert.ok(common2.getBufferSources(Buffer.from('abcd')).length >= 5);
  assert.equal(common2.invalidArgTypeHelper(null), ' Received null');
});
