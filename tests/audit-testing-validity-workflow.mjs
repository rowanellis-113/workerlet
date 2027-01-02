import assert from 'node:assert/strict';
import fs from 'node:fs';
import { readFile } from 'node:fs/promises';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { auditReleasePackageDoc, parseWorkflowYaml } from './release_package_workflow.mjs';

export const ALLOWED_ACTIONS = new Map([
  ['actions/checkout', new Set(['11d5960a326750d5838078e36cf38b85af677262'])],
  ['actions/setup-node', new Set(['49933ea5288caeca8642d1e84afbd3f7d6820020'])],
  ['actions/setup-python', new Set(['e797f83bcb11b83ae66e0230d6156d7c80228e7c'])],
  ['actions/setup-go', new Set(['40f1582b2485089dde7abd97c1529aa768e1baff'])],
  ['denoland/setup-deno', new Set(['22d081ff2d3a40755e97629de92e3bcbfa7cf2ed'])],
  ['ilammy/msvc-dev-cmd', new Set(['0b201ec74fa43914dc39ae48a89fd1d8cb592756'])],
  ['actions/cache', new Set(['caa296126883cff596d87d8935842f9db880ef25'])],
  ['actions/upload-artifact', new Set(['b7c566a772e6b6bfb58ed0dc250532a479d7789f'])],
  ['actions/download-artifact', new Set(['018cc2cf5baa6db3ef3c5f8a56943fffe632ef53'])],
  ['actions/upload-pages-artifact', new Set(['56afc609e74202658d3ffba0e8f6dda462b719fa'])],
  ['actions/configure-pages', new Set(['983d7736d9b0ae728b81ab479565c72886d7745b'])],
  ['actions/deploy-pages', new Set(['d6db90164ac5ed86f2b6aed7e0febac5b3c0c03e'])],
]);

const ALLOWED_CONTINUE_ON_ERROR = new Set([
  'release-wpt-and-delegated-sandbox:ordinary_host',
  'sanitizers:asan_rss_raw',
  'sanitizers:tsan_rss_raw',
  'hosted-evidence-index:Download all hosted evidence',
]);

function checkActionPins(workflowName, doc) {
  let count = 0;
  for (const [jobName, job] of Object.entries(doc.jobs ?? {})) {
    if (job.uses) {
      assert.ok(
        job.uses.startsWith('./.github/workflows/'),
        `${workflowName}.${jobName} reusable workflow must be repo-local: ${job.uses}`,
      );
    }
    for (const step of job.steps ?? []) {
      if (!step.uses) continue;
      count++;
      const at = step.uses.indexOf('@');
      assert.ok(at > 0, `${workflowName}.${jobName} unpinned action: ${step.uses}`);
      const action = step.uses.slice(0, at);
      const rev = step.uses.slice(at + 1);
      assert.match(
        rev,
        /^[0-9a-f]{40}$/,
        `${workflowName}.${jobName} ${action} must be pinned to a 40-char commit SHA`,
      );
      const allowed = ALLOWED_ACTIONS.get(action);
      assert.ok(
        allowed && allowed.has(rev),
        `${workflowName}.${jobName} ${action}@${rev} is not in the reviewed allowlist`,
      );
    }
  }
  return count;
}

function checkCtestCommands(workflowName, doc) {
  let count = 0;
  for (const [jobName, job] of Object.entries(doc.jobs ?? {})) {
    for (const step of job.steps ?? []) {
      if (typeof step.run !== 'string') continue;
      const lines = step.run.split(/\r?\n/);
      for (let i = 0; i < lines.length; i++) {
        if (!/(?:^|\s)(?:sudo\s+)?ctest\s/.test(lines[i])) continue;
        let cmd = lines[i];
        while (/[\\`]\s*$/.test(lines[i]) && i + 1 < lines.length) {
          cmd += '\n' + lines[++i];
        }
        count++;
        assert.match(
          cmd,
          /(?:^|\s)--no-tests=error(?=\s|$)/,
          `${workflowName}.${jobName} (${step.name ?? 'unnamed'}) ctest must pass --no-tests=error`,
        );
        assert.doesNotMatch(
          cmd,
          /--output-junit\s+(?:"?)build-/,
          `${workflowName}.${jobName} (${step.name ?? 'unnamed'}) --output-junit must be relative to --test-dir`,
        );
      }
    }
  }
  return count;
}

function extractOpenSslNoFlagsFromSteps(steps, label) {
  const matchedCommands = [];
  for (const step of steps ?? []) {
    if (typeof step.run !== 'string') continue;
    const lines = step.run.split(/\r?\n/);
    for (let i = 0; i < lines.length; i++) {
      if (!/(?:\.\/config\b|\bConfigure\s+VC-WIN64A\b)/.test(lines[i])) continue;
      let cmd = lines[i];
      while (/[\\`]\s*$/.test(lines[i]) && i + 1 < lines.length) {
        cmd += ' ' + lines[++i];
      }
      matchedCommands.push(cmd);
    }
  }
  assert.ok(matchedCommands.length > 0, `${label}: missing OpenSSL configure command`);
  const parsedSets = matchedCommands.map((cmd) => {
    const flags = new Set();
    for (const raw of cmd.split(/\s+/)) {
      const tok = raw.replace(/[\\`]+$/, '');
      if (/^no-[a-z0-9_-]+$/.test(tok)) {
        flags.add(tok);
      }
    }
    return [...flags].sort();
  });
  return parsedSets;
}

function checkNativeProviderCacheKey(jobName, job) {
  const cacheSteps = (job.steps ?? []).filter((s) =>
    String(s.uses ?? '').startsWith('actions/cache@'),
  );
  assert.ok(cacheSteps.length >= 1, `${jobName}: missing native provider actions/cache step`);
  const key = String(cacheSteps[0].with?.key ?? '');
  assert.ok(
    key.includes('${{ env.OPENSSL_SHA256 }}') && key.includes('${{ env.CARES_COMMIT }}'),
    `${jobName}: native provider cache key must include env.OPENSSL_SHA256 and env.CARES_COMMIT`,
  );
  const hashFilesMatch = key.match(/hashFiles\(([^)]+)\)/);
  assert.ok(hashFilesMatch, `${jobName}: native provider cache key must call hashFiles(...)`);
  assert.ok(
    hashFilesMatch[1].includes("'.github/workflows/release.yml'") ||
      hashFilesMatch[1].includes('".github/workflows/release.yml"'),
    `${jobName}: native provider cache key hashFiles() must include .github/workflows/release.yml`,
  );
}

export async function auditWorkflowSources(sources, providerManifest) {
  const docs = {};
  for (const [name, content] of Object.entries(sources)) {
    docs[name] = await parseWorkflowYaml(content);
  }

  for (const wf of [
    'testing-validity.yml',
    'perf-pages.yml',
    'bench-image.yml',
    'workerlet-image.yml',
    'format.yml',
  ]) {
    assert.deepEqual(
      docs[wf]?.on?.push?.branches,
      ['main'],
      `${wf} push.branches must be converged to [main]`,
    );
  }

  let totalActions = 0;
  for (const [wf, doc] of Object.entries(docs)) {
    totalActions += checkActionPins(wf, doc);
  }

  const pages = docs['perf-pages.yml'];
  const pagesValidate = pages.jobs?.validate;
  const pagesDeploy = pages.jobs?.deploy;
  assert.ok(pagesValidate && pagesDeploy, 'perf-pages.yml requires validate and deploy jobs');
  assert.equal(
    pagesValidate.outputs?.artifact_name,
    '${{ steps.wait_artifact.outputs.artifact_name }}',
    'Pages validate job must export verified artifact_name output',
  );
  const pagesCheckout = pagesValidate.steps.find((s) =>
    String(s.uses ?? '').startsWith('actions/checkout@'),
  );
  assert.equal(
    String(pagesCheckout?.with?.['fetch-tags']),
    'true',
    'Pages checkout must fetch tags for git diff documentation baseline checks',
  );
  assert.equal(pagesDeploy.needs, 'validate', 'Pages deploy must depend on validate');
  const deployStep = pagesDeploy.steps.find((s) =>
    String(s.uses ?? '').startsWith('actions/deploy-pages@'),
  );
  assert.equal(
    deployStep?.with?.artifact_name,
    '${{ needs.validate.outputs.artifact_name }}',
    'Pages deploy must consume needs.validate.outputs.artifact_name',
  );

  auditReleasePackageDoc(docs['release.yml']);

  const validity = docs['testing-validity.yml'];
  assert.ok(
    'workflow_call' in (validity.on ?? {}),
    'testing-validity.yml must support workflow_call',
  );
  assert.equal(
    validity.env?.OPENSSL_SHA256,
    providerManifest.providers.openssl.source.sha256,
    'testing-validity.yml OPENSSL_SHA256 must match native-providers/manifest.json',
  );
  assert.equal(
    validity.env?.CARES_SHA256,
    providerManifest.providers.cares.source.sha256,
    'testing-validity.yml CARES_SHA256 must match native-providers/manifest.json',
  );

  const ctestCount =
    checkCtestCommands('testing-validity.yml', validity) +
    checkCtestCommands('release.yml', docs['release.yml']);
  assert.ok(ctestCount > 0, 'workflows must execute CTest');

  for (const jobName of [
    'release-wpt-and-delegated-sandbox',
    'sanitizers',
    'fuzz',
    'posix-host-library',
    'windows-host-library',
  ]) {
    const job = validity.jobs?.[jobName];
    assert.ok(job, `testing-validity.yml requires job ${jobName}`);
    const checkout = job.steps.find((s) => String(s.uses ?? '').startsWith('actions/checkout@'));
    assert.ok(checkout, `${jobName} must check out sources`);
    assert.equal(checkout.with?.ref, '${{ github.sha }}', `${jobName} must pin ref: github.sha`);
    assert.equal(
      checkout.with?.submodules,
      'recursive',
      `${jobName} must fetch recursive submodules`,
    );
    assert.equal(String(checkout.with?.['fetch-tags']), 'true', `${jobName} must fetch tags`);
  }

  for (const [jobName, job] of Object.entries(validity.jobs ?? {})) {
    for (const step of job.steps ?? []) {
      if (String(step['continue-on-error']) === 'true') {
        const key = `${jobName}:${step.id ?? step.name}`;
        assert.ok(ALLOWED_CONTINUE_ON_ERROR.has(key), `unreviewed continue-on-error in ${key}`);
      }
      if (String(step.uses ?? '').startsWith('actions/upload-artifact@')) {
        assert.equal(
          step.with?.['if-no-files-found'],
          'error',
          `${jobName} (${step.name}) artifact upload must fail on missing files`,
        );
        if (jobName !== 'windows-host-library') {
          assert.doesNotMatch(
            String(step.with?.path ?? ''),
            /matrix-case-reports\/\s*$/m,
            `${jobName} must archive POSIX matrix-case-reports before upload-artifact`,
          );
        }
      }
    }
  }

  const releaseFlagSets = extractOpenSslNoFlagsFromSteps(
    docs['release.yml'].jobs?.package?.steps,
    'release.yml.package',
  );
  assert.equal(
    releaseFlagSets.length,
    4,
    'release.yml.package must configure OpenSSL for musl, manylinux, macOS, and Windows',
  );
  const [releaseMuslFlags, releaseGnuFlags, releaseMacFlags, releaseWinFlags] = releaseFlagSets;
  assert.ok(
    releaseMuslFlags.length >= 30,
    `release.yml must declare OpenSSL pruning flags, got ${releaseMuslFlags.length}`,
  );
  assert.deepEqual(
    releaseGnuFlags,
    releaseMuslFlags,
    'release.yml manylinux OpenSSL no-* flags must match Alpine musl',
  );
  assert.deepEqual(
    releaseMacFlags,
    releaseMuslFlags,
    'release.yml macOS OpenSSL no-* flags must match Alpine musl',
  );
  const releasePosixWithNoAsm = [...new Set([...releaseMuslFlags, 'no-asm'])].sort();
  assert.deepEqual(
    releaseWinFlags,
    releasePosixWithNoAsm,
    'release.yml Windows OpenSSL no-* flags must equal POSIX release flags plus no-asm',
  );

  for (const [jobName, expectedFlags] of [
    ['release-wpt-and-delegated-sandbox', releaseMuslFlags],
    ['sanitizers', releasePosixWithNoAsm],
    ['posix-host-library', releaseMuslFlags],
    ['windows-host-library', releaseWinFlags],
  ]) {
    const job = validity.jobs[jobName];
    checkNativeProviderCacheKey(jobName, job);
    const jobFlagSets = extractOpenSslNoFlagsFromSteps(
      job.steps,
      `testing-validity.yml.${jobName}`,
    );
    assert.equal(
      jobFlagSets.length,
      1,
      `testing-validity.yml.${jobName} must have exactly one OpenSSL configure command`,
    );
    assert.deepEqual(
      jobFlagSets[0],
      expectedFlags,
      `testing-validity.yml.${jobName} OpenSSL no-* pruning flags drifted from release.yml`,
    );
  }

  for (const jobName of [
    'release-wpt-and-delegated-sandbox',
    'posix-host-library',
    'windows-host-library',
  ]) {
    const jobText = JSON.stringify(validity.jobs[jobName].steps);
    for (const required of [
      '-DWORKERLET_ENABLE_DEBUGGER=OFF',
      '-DWORKERLET_ENABLE_DEBUGGER=ON',
      'WORKERLET_WPT_ROOT',
      'apply-native-provider-patches.py',
      'record-native-provider-install.py',
      'no-legacy',
      'run-node-parallel-suite.mjs',
      '--strict-sandbox',
      'run-workerd-ws-gate.mjs',
      '--verify-only',
      'WORKERLET_WS_REPORT_DIR',
    ]) {
      assert.ok(
        jobText.includes(required),
        `${jobName} missing required test-what-we-ship invariant: ${required}`,
      );
    }
  }

  for (const jobName of ['posix-host-library', 'windows-host-library']) {
    const jobText = JSON.stringify(validity.jobs[jobName].steps);
    for (const required of [
      'worker_sandbox_enforcement',
      'embedded_worker_strict_sandbox',
      'worker_binding_sandbox_write',
      'worker_binding_sandbox_setup_error',
      '0-skip gate',
    ]) {
      assert.ok(
        jobText.includes(required),
        `${jobName} missing mandatory sandbox 0-skip JUnit gate token: ${required}`,
      );
    }
  }

  const linuxSteps = validity.jobs['release-wpt-and-delegated-sandbox'].steps;
  const linuxText = JSON.stringify(linuxSteps);
  for (const required of [
    '--inspect 127.0.0.1:0',
    '-DWORKERLET_ENABLE_DEBUGGER=ON',
    'inspector_cdp_e2e',
    'quickjs_heap_snapshot_ledger',
    'workerd-wpt-acceptance.mjs',
    'run-delegated-sandbox-tests.sh',
  ]) {
    assert.ok(linuxText.includes(required), `Linux Release job missing invariant: ${required}`);
  }

  const sanitizerJob = validity.jobs.sanitizers;
  const sanitizerNames = (sanitizerJob.strategy?.matrix?.include ?? []).map((row) => row.name);
  assert.deepEqual(
    sanitizerNames,
    ['asan', 'ubsan', 'tsan'],
    'sanitizer matrix must run asan/ubsan/tsan',
  );
  const sanitizerText = JSON.stringify(sanitizerJob.steps);
  assert.ok(sanitizerText.includes('detect_leaks=1'), 'ASan must keep detect_leaks=1 enabled');
  assert.ok(!sanitizerText.includes('detect_leaks=0'), 'sanitizers must never set detect_leaks=0');
  assert.ok(
    sanitizerText.includes('asan-memory-acceptance.py'),
    'sanitizers must verify separate ASan/TSan RSS acceptance',
  );

  const indexJob = validity.jobs['hosted-evidence-index'];
  assert.deepEqual(
    indexJob?.needs,
    [
      'release-wpt-and-delegated-sandbox',
      'sanitizers',
      'fuzz',
      'posix-host-library',
      'windows-host-library',
    ],
    'hosted-evidence-index must aggregate all 5 validation jobs',
  );
  const requireStep = indexJob?.steps?.find((s) => s.name === 'Require every hosted job to pass');
  assert.ok(requireStep, 'hosted-evidence-index requires final pass assertion step');
  for (const v of [
    'RELEASE_RESULT',
    'SANITIZER_RESULT',
    'FUZZ_RESULT',
    'MACOS_RESULT',
    'WINDOWS_RESULT',
  ]) {
    assert.ok(
      requireStep.run.includes(`test "\${${v}}" = success`),
      `hosted-evidence-index must require ${v} = success`,
    );
  }

  return { totalActions, ctestCount };
}

export function auditRegisteredTestFiles(rootDir) {
  const testsDir = path.join(rootDir, 'tests');
  const testFiles = fs
    .readdirSync(testsDir, { withFileTypes: true })
    .filter((entry) => entry.isFile() && /^test_.*\.(?:cc|c|mjs|py)$/.test(entry.name))
    .map((entry) => entry.name)
    .sort();
  assert.ok(testFiles.length > 0, 'tests/ must contain test_* files');

  const referenceDocs = [];
  const collectFiles = (dir, extRe, { excludeTestPrefixed = false } = {}) => {
    if (!fs.existsSync(dir)) return;
    for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
      const full = path.join(dir, entry.name);
      if (
        entry.isFile() &&
        extRe.test(entry.name) &&
        !(excludeTestPrefixed && /^test_/.test(entry.name))
      ) {
        referenceDocs.push({
          rel: path.relative(rootDir, full).replaceAll('\\', '/'),
          content: fs.readFileSync(full, 'utf8'),
        });
      }
    }
  };
  collectFiles(path.join(rootDir, 'cmake'), /\.cmake$/);
  collectFiles(path.join(rootDir, 'cmake', 'tests'), /\.cmake$/);
  collectFiles(path.join(rootDir, '.github', 'workflows'), /\.ya?ml$/);
  collectFiles(path.join(rootDir, 'tools'), /\.(?:mjs|py|sh)$/);
  collectFiles(testsDir, /\.(?:cmake|mjs|py|sh|json)$/, { excludeTestPrefixed: true });
  for (const topFile of ['CMakeLists.txt', 'package.json']) {
    const full = path.join(rootDir, topFile);
    if (fs.existsSync(full)) {
      referenceDocs.push({ rel: topFile, content: fs.readFileSync(full, 'utf8') });
    }
  }

  const orphans = [];
  for (const fileName of testFiles) {
    const selfRel = `tests/${fileName}`;
    const referenced = referenceDocs.some(
      (doc) => doc.rel !== selfRel && doc.content.includes(fileName),
    );
    if (!referenced) {
      orphans.push(selfRel);
    }
  }
  assert.deepEqual(
    orphans,
    [],
    `unregistered orphan test files found (wire them into CTest or CI): ${orphans.join(', ')}`,
  );
  return testFiles.length;
}

export async function auditWorkflowDirectory(rootDir) {
  const workflowFiles = [
    'testing-validity.yml',
    'release.yml',
    'perf-pages.yml',
    'bench-image.yml',
    'workerlet-image.yml',
    'format.yml',
  ];
  const sources = {};
  for (const file of workflowFiles) {
    sources[file] = await readFile(path.join(rootDir, '.github/workflows', file), 'utf8');
  }
  const providerManifest = JSON.parse(
    await readFile(path.join(rootDir, 'patches/native-providers/manifest.json'), 'utf8'),
  );
  const workflowResult = await auditWorkflowSources(sources, providerManifest);
  const verifiedTestFiles = auditRegisteredTestFiles(rootDir);
  return { ...workflowResult, verifiedTestFiles };
}

if (
  process.argv[1] &&
  path.resolve(process.argv[1]) === path.resolve(fileURLToPath(import.meta.url))
) {
  const rootDir = path.resolve(process.argv[2] ?? '.');
  const { totalActions, ctestCount, verifiedTestFiles } = await auditWorkflowDirectory(rootDir);
  console.log(
    `workflow security audit passed: ${totalActions} pinned actions, ${ctestCount} CTest commands, and ${verifiedTestFiles} registered test files verified`,
  );
}
