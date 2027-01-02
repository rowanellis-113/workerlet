import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import test from 'node:test';
import { fileURLToPath } from 'node:url';
import {
  auditRegisteredTestFiles,
  auditWorkflowSources,
} from './audit-testing-validity-workflow.mjs';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const workflowNames = [
  'testing-validity.yml',
  'release.yml',
  'perf-pages.yml',
  'bench-image.yml',
  'workerlet-image.yml',
  'format.yml',
];
const baseSources = Object.fromEntries(
  workflowNames.map((file) => [
    file,
    fs.readFileSync(path.join(root, '.github/workflows', file), 'utf8').replace(/\r\n/g, '\n'),
  ]),
);
const providerManifest = JSON.parse(
  fs.readFileSync(path.join(root, 'patches/native-providers/manifest.json'), 'utf8'),
);

async function expectReject(mutated, pattern) {
  await assert.rejects(() => auditWorkflowSources(mutated, providerManifest), pattern);
}

test('healthy workflows pass in-process YAML AST security audit under LF and CRLF', async () => {
  const lfResult = await auditWorkflowSources(baseSources, providerManifest);
  assert.ok(lfResult.totalActions >= 20);
  assert.ok(lfResult.ctestCount >= 8);

  const crlfSources = Object.fromEntries(
    Object.entries(baseSources).map(([k, v]) => [k, v.replace(/\n/g, '\r\n')]),
  );
  const crlfResult = await auditWorkflowSources(crlfSources, providerManifest);
  assert.deepEqual(crlfResult, lfResult);
});

test('rejects unreviewed push.branches on any branch-triggered workflow', async () => {
  for (const wf of [
    'testing-validity.yml',
    'perf-pages.yml',
    'bench-image.yml',
    'workerlet-image.yml',
    'format.yml',
  ]) {
    const mutated = {
      ...baseSources,
      [wf]: baseSources[wf].replace(
        /branches:\s*(?:\[main\]|\n\s*-\s*main)/,
        'branches: [main, dev/v9.9.9]',
      ),
    };
    assert.notEqual(mutated[wf], baseSources[wf], `mutation must modify ${wf}`);
    await expectReject(mutated, /push\.branches must be converged to \[main\]/);
  }
});

test('rejects movable tag or unreviewed SHA on GitHub Actions uses:', async () => {
  await expectReject(
    {
      ...baseSources,
      'testing-validity.yml': baseSources['testing-validity.yml'].replace(
        'actions/checkout@11d5960a326750d5838078e36cf38b85af677262',
        'actions/checkout@v4',
      ),
    },
    /40-char commit SHA/,
  );
  await expectReject(
    {
      ...baseSources,
      'release.yml': baseSources['release.yml'].replace(
        'actions/checkout@11d5960a326750d5838078e36cf38b85af677262',
        'actions/checkout@0000000000000000000000000000000000000000',
      ),
    },
    /not in the reviewed allowlist/,
  );
});

test('rejects missing github.sha pin or recursive submodules on checkouts', async () => {
  await expectReject(
    {
      ...baseSources,
      'testing-validity.yml': baseSources['testing-validity.yml'].replace(
        'ref: ${{ github.sha }}',
        'ref: ${{ github.ref }}',
      ),
    },
    /must pin ref: github\.sha/,
  );
  await expectReject(
    {
      ...baseSources,
      'release.yml': baseSources['release.yml'].replace(
        'submodules: recursive',
        'submodules: false',
      ),
    },
    /must fetch submodules/,
  );
});

test('rejects CTest commands without --no-tests=error or with build-prefixed --output-junit', async () => {
  await expectReject(
    {
      ...baseSources,
      'testing-validity.yml': baseSources['testing-validity.yml'].replace('--no-tests=error', ''),
    },
    /ctest must pass --no-tests=error/,
  );
  await expectReject(
    {
      ...baseSources,
      'testing-validity.yml': baseSources['testing-validity.yml'].replace(
        '--output-junit fuzz-junit.xml',
        '--output-junit build-fuzz/fuzz-junit.xml',
      ),
    },
    /--output-junit must be relative to --test-dir/,
  );
});

test('rejects unapproved continue-on-error, detect_leaks=0, or DEBUGGER=ON primary matrices', async () => {
  await expectReject(
    {
      ...baseSources,
      'testing-validity.yml': baseSources['testing-validity.yml'].replace(
        '- name: Run bounded corpus gates\n',
        '- name: Run bounded corpus gates\n        continue-on-error: true\n',
      ),
    },
    /unreviewed continue-on-error/,
  );
  await expectReject(
    {
      ...baseSources,
      'testing-validity.yml': baseSources['testing-validity.yml'].replace(
        'detect_leaks=1',
        'detect_leaks=0',
      ),
    },
    /never set detect_leaks=0/,
  );
  await expectReject(
    {
      ...baseSources,
      'testing-validity.yml': baseSources['testing-validity.yml'].replaceAll(
        '-DWORKERLET_ENABLE_DEBUGGER=OFF',
        '-DWORKERLET_ENABLE_DEBUGGER=ON',
      ),
    },
    /missing required test-what-we-ship invariant: -DWORKERLET_ENABLE_DEBUGGER=OFF/,
  );
});

test('rejects release workflow_dispatch publishing bypass or unpinned providers', async () => {
  await expectReject(
    {
      ...baseSources,
      'release.yml': baseSources['release.yml'].replace(
        "- name: Publish package to GitHub Release\n        if: ${{ github.event_name == 'push' && startsWith(github.ref, 'refs/tags/v') && !contains(github.ref_name, '-') }}",
        '- name: Publish package to GitHub Release\n        if: ${{ always() }}',
      ),
    },
    /workflow_dispatch preflight must never publish/,
  );
  await expectReject(
    {
      ...baseSources,
      'release.yml': baseSources['release.yml'].replace(
        '- name: Verify native package before upload\n',
        "- name: Verify native package before upload\n        if: matrix.os == 'ubuntu-24.04'\n",
      ),
    },
    /Verify native package before upload cannot be conditional/,
  );
});

test('rejects OpenSSL no-* pruning flag drift or unkeyed provider cache in testing-validity.yml', async () => {
  await expectReject(
    {
      ...baseSources,
      'testing-validity.yml': baseSources['testing-validity.yml'].replace(
        'no-ocb no-rc2 no-rc4 no-rc5',
        'no-ocb no-rc2 no-rc5',
      ),
    },
    /OpenSSL no-\* pruning flags drifted from release\.yml/,
  );
  await expectReject(
    {
      ...baseSources,
      'testing-validity.yml': baseSources['testing-validity.yml'].replace(
        'no-psk no-ssl3 no-tls1 no-tls1_1',
        'no-psk no-ssl3 no-tls1',
      ),
    },
    /OpenSSL no-\* pruning flags drifted from release\.yml/,
  );
  await expectReject(
    {
      ...baseSources,
      'testing-validity.yml': baseSources['testing-validity.yml'].replace(
        ", '.github/workflows/release.yml'",
        '',
      ),
    },
    /hashFiles\(\) must include \.github\/workflows\/release\.yml/,
  );
  await expectReject(
    {
      ...baseSources,
      'testing-validity.yml': baseSources['testing-validity.yml'].replace(
        '-${{ env.OPENSSL_SHA256 }}-${{ env.CARES_COMMIT }}',
        '',
      ),
    },
    /native provider cache key must include env\.OPENSSL_SHA256 and env\.CARES_COMMIT/,
  );
});

test('rejects removal of macOS or Windows sandbox 0-skip JUnit gate', async () => {
  await expectReject(
    {
      ...baseSources,
      'testing-validity.yml': baseSources['testing-validity.yml'].replace(
        'macOS sandbox 0-skip gate',
        'macOS sandbox check',
      ),
    },
    /posix-host-library missing mandatory sandbox 0-skip JUnit gate token/,
  );
  await expectReject(
    {
      ...baseSources,
      'testing-validity.yml': baseSources['testing-validity.yml'].replace(
        'Windows sandbox 0-skip gate',
        'Windows sandbox check',
      ),
    },
    /windows-host-library missing mandatory sandbox 0-skip JUnit gate token/,
  );
});

test('registered test file audit passes on repo and rejects unregistered orphan test files', () => {
  const count = auditRegisteredTestFiles(root);
  assert.ok(count >= 300, `expected >= 300 registered test files, got ${count}`);

  const scratch = fs.mkdtempSync(path.join(os.tmpdir(), 'workerlet-orphan-audit-'));
  try {
    fs.mkdirSync(path.join(scratch, 'tests'), { recursive: true });
    fs.mkdirSync(path.join(scratch, 'cmake', 'tests'), { recursive: true });
    fs.writeFileSync(path.join(scratch, 'tests', 'test_registered_ok.mjs'), '// ok\n');
    fs.writeFileSync(path.join(scratch, 'tests', 'test_orphan_unregistered.mjs'), '// orphan\n');
    fs.writeFileSync(
      path.join(scratch, 'cmake', 'tests', 'worker.cmake'),
      'add_test(NAME registered_ok COMMAND node tests/test_registered_ok.mjs)\n',
    );
    assert.throws(
      () => auditRegisteredTestFiles(scratch),
      /unregistered orphan test files found.*tests\/test_orphan_unregistered\.mjs/,
    );
    fs.unlinkSync(path.join(scratch, 'tests', 'test_orphan_unregistered.mjs'));
    assert.equal(auditRegisteredTestFiles(scratch), 1);
  } finally {
    fs.rmSync(scratch, { recursive: true, force: true });
  }
});
