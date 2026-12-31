import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import test from 'node:test';
import { fileURLToPath } from 'node:url';
import { auditWorkflowSources } from './audit-testing-validity-workflow.mjs';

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
  await expectReject(
    {
      ...baseSources,
      'testing-validity.yml': baseSources['testing-validity.yml']
        .replace('build-macos-debugger', 'build-macos-disabled')
        .replace(
          '- name: Verify WORKERLET_ENABLE_DEBUGGER=ON inspector contracts on macOS\n',
          '- name: Removed macOS inspector sub-build\n',
        )
        .replace(
          '            -DWORKERLET_ENABLE_DEBUGGER=ON \\\n            -DWORKERLET_ENABLE_LTO=OFF \\\n            -DWORKERLET_HOST_TEST_NODE="${node_binary}"',
          '            -DWORKERLET_ENABLE_DEBUGGER=OFF \\\n            -DWORKERLET_ENABLE_LTO=OFF \\\n            -DWORKERLET_HOST_TEST_NODE="${node_binary}"',
        ),
    },
    /posix-host-library missing required test-what-we-ship invariant: -DWORKERLET_ENABLE_DEBUGGER=ON/,
  );
  await expectReject(
    {
      ...baseSources,
      'testing-validity.yml': baseSources['testing-validity.yml'].replace(
        '            -DWORKERLET_ENABLE_DEBUGGER=ON `\n            -DWORKERLET_ENABLE_LTO=OFF `',
        '            -DWORKERLET_ENABLE_DEBUGGER=OFF `\n            -DWORKERLET_ENABLE_LTO=OFF `',
      ),
    },
    /windows-host-library missing required test-what-we-ship invariant: -DWORKERLET_ENABLE_DEBUGGER=ON/,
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
