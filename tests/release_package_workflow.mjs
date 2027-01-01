import assert from 'node:assert/strict';
import * as yamlPlugin from 'prettier/plugins/yaml';

export async function parseWorkflowYaml(source) {
  const ast = await yamlPlugin.parsers.yaml.parse(source, {});
  assert.equal(ast.type, 'root');
  assert.equal(ast.children.length, 1, 'workflow must contain a single YAML document');
  const anchors = new Map();

  function toJs(node) {
    if (!node) return null;
    let result;
    switch (node.type) {
      case 'document': {
        const body = node.children.find((child) => child.type === 'documentBody');
        result = body && body.children.length > 0 ? toJs(body.children[0]) : null;
        break;
      }
      case 'mapping':
      case 'flowMapping': {
        const obj = {};
        for (const item of node.children) {
          const keyNode = item.children.find((child) => child.type === 'mappingKey');
          const valNode = item.children.find((child) => child.type === 'mappingValue');
          const key =
            keyNode && keyNode.children.length > 0 ? String(toJs(keyNode.children[0])) : '';
          assert.ok(!(key in obj), `duplicate YAML mapping key: ${key}`);
          obj[key] = valNode && valNode.children.length > 0 ? toJs(valNode.children[0]) : null;
        }
        result = obj;
        break;
      }
      case 'sequence':
      case 'flowSequence':
        result = node.children.map((item) =>
          item.children && item.children.length > 0 ? toJs(item.children[0]) : null,
        );
        break;
      case 'plain':
      case 'quoteSingle':
      case 'quoteDouble':
      case 'blockLiteral':
      case 'blockFolded':
        result = node.value;
        break;
      case 'alias':
        assert.ok(anchors.has(node.value), `unresolved YAML alias *${node.value}`);
        return anchors.get(node.value);
      default:
        assert.fail(`unsupported YAML AST node type: ${node.type}`);
    }
    if (node.anchor?.value) {
      anchors.set(node.anchor.value, result);
    }
    return result;
  }

  return toJs(ast.children[0]);
}

const EXPECTED_PACKAGE_MATRIX = [
  {
    os: 'ubuntu-24.04',
    package_platform: 'linux-musl-x86_64',
    native_machine: 'x86_64',
    docker_platform: 'linux/amd64',
  },
  {
    os: 'ubuntu-24.04-arm',
    package_platform: 'linux-musl-arm64',
    native_machine: 'aarch64',
    docker_platform: 'linux/arm64',
  },
  {
    os: 'ubuntu-24.04',
    package_platform: 'linux-gnu-x86_64',
    native_machine: 'x86_64',
    docker_platform: 'linux/amd64',
    manylinux_image: 'quay.io/pypa/manylinux_2_28_x86_64',
  },
  {
    os: 'ubuntu-24.04-arm',
    package_platform: 'linux-gnu-arm64',
    native_machine: 'aarch64',
    docker_platform: 'linux/arm64',
    manylinux_image: 'quay.io/pypa/manylinux_2_28_aarch64',
  },
  {
    os: 'macos-15',
    package_platform: 'darwin-arm64',
    native_machine: 'arm64',
    macos_arch: 'arm64',
  },
  {
    os: 'macos-15-intel',
    package_platform: 'darwin-x86_64',
    native_machine: 'x86_64',
    macos_arch: 'x86_64',
  },
  { os: 'windows-latest', package_platform: 'windows-x86_64' },
];

export function auditReleasePackageDoc(doc) {
  assert.ok(doc && typeof doc === 'object', 'parsed release workflow object required');
  assert.ok('workflow_dispatch' in (doc.on ?? {}), 'manual package preflight must remain enabled');
  assert.equal(
    doc.jobs?.validation?.uses,
    './.github/workflows/testing-validity.yml',
    'release must gate on testing-validity.yml from the same commit',
  );
  const pkg = doc.jobs?.package;
  assert.ok(pkg, 'release workflow requires a package job');
  assert.equal(pkg.needs, 'validation', 'package job must depend on validation');

  const rows = (pkg.strategy?.matrix?.include ?? []).map((row) => {
    const picked = { os: row.os, package_platform: row.package_platform };
    for (const k of ['native_machine', 'docker_platform', 'manylinux_image', 'macos_arch']) {
      if (row[k] !== undefined) picked[k] = row[k];
    }
    return picked;
  });
  assert.deepEqual(
    rows,
    EXPECTED_PACKAGE_MATRIX,
    'release 7-platform native package matrix drifted',
  );

  const steps = pkg.steps ?? [];
  const checkout = steps.find((s) => String(s.uses ?? '').startsWith('actions/checkout@'));
  assert.ok(checkout, 'release package job must check out sources');
  assert.equal(checkout.with?.ref, '${{ github.sha }}', 'release checkout must pin github.sha');
  assert.equal(checkout.with?.submodules, 'recursive', 'release checkout must fetch submodules');

  const stepByName = (name) => {
    const matches = steps.filter((s) => s.name === name);
    assert.equal(matches.length, 1, `release package job requires step: ${name}`);
    return matches[0];
  };

  const muslStep = stepByName('Build and package in native Alpine (musl, fully static)');
  const gnuStep = stepByName(
    'Build and package in native manylinux_2_28 (glibc <= 2.28, static C++/providers)',
  );
  const macSslStep = stepByName('Build OpenSSL 3.5.10 for macOS Release');
  const macCaresStep = stepByName('Build c-ares 1.34.9 for macOS Release');
  const macBuildStep = stepByName('Configure and build macOS Release/LTO');
  const winProvStep = stepByName(
    'Build locked OpenSSL 3.5.10 and c-ares 1.34.9 for Windows Release',
  );
  const winBuildStep = stepByName('Configure and build Windows Release');

  const requiredNativeGateTests = [
    'package_platform_naming',
    'release_package_architecture_controls',
    'release_package_provider_controls',
    'worker_package_contents',
    'worker_package_metadata_controls',
    'worker_package_smoke',
    'quickjs_turbo_integration',
    'test262_es2022_es2025_gate',
    'worker_sandbox_enforcement',
    'embedded_worker_strict_sandbox',
    'worker_nodejs_compat_contract',
  ];
  for (const [label, step] of [
    ['Alpine musl', muslStep],
    ['manylinux_2_28', gnuStep],
    ['macOS Release', macBuildStep],
    ['Windows Release', winBuildStep],
  ]) {
    for (const testName of requiredNativeGateTests) {
      assert.ok(
        step.run.includes(testName),
        `${label} must execute native release verification test: ${testName}`,
      );
    }
  }

  for (const [label, step] of [
    ['Alpine musl', muslStep],
    ['manylinux_2_28', gnuStep],
    ['Windows providers', winProvStep],
  ]) {
    assert.ok(
      step.run.includes('apply-native-provider-patches.py') &&
        step.run.includes('record-native-provider-install.py'),
      `${label} must apply and record both qualified native provider patches`,
    );
  }
  assert.ok(
    macSslStep.run.includes('apply-native-provider-patches.py') &&
      macCaresStep.run.includes('apply-native-provider-patches.py'),
    'macOS Release must apply qualified native provider patches to OpenSSL and c-ares',
  );
  assert.doesNotMatch(
    muslStep.run,
    /\bc-ares-dev\b/,
    'Alpine must not use unpinned apk c-ares-dev',
  );
  assert.doesNotMatch(
    JSON.stringify(pkg.strategy?.matrix),
    /brew install[^\n]*\bc-ares\b/,
    'macOS must not use unpinned Homebrew c-ares',
  );
  const vcpkgCmd =
    winBuildStep.run.match(/vcpkg\.exe" install[\s\S]*?--triplet x64-windows-static/)?.[0] ?? '';
  assert.ok(vcpkgCmd, 'Windows Release must install Boost headers via vcpkg');
  assert.doesNotMatch(
    vcpkgCmd,
    /\b(?:openssl|c-ares)\b/,
    'Windows Release must not install unpinned OpenSSL or c-ares from vcpkg',
  );

  const verifyStep = stepByName('Verify native package before upload');
  assert.equal(
    verifyStep.if,
    undefined,
    'Verify native package before upload cannot be conditional',
  );
  assert.equal(
    verifyStep['continue-on-error'],
    undefined,
    'Verify native package before upload cannot ignore errors',
  );
  assert.ok(
    verifyStep.run.includes('verify-release-package.py'),
    'Verify native package step must run tools/verify-release-package.py',
  );

  const stableTagGuard =
    "github.event_name == 'push' && startsWith(github.ref, 'refs/tags/v') && !contains(github.ref_name, '-')";
  const publishJob = doc.jobs?.publish_release;
  assert.ok(publishJob, 'release workflow requires atomic publish_release job');
  assert.deepEqual(
    publishJob.needs,
    ['validation', 'package'],
    'publish_release must wait for validation and all 7 package jobs',
  );
  assert.ok(
    String(publishJob.if ?? '').includes(stableTagGuard),
    'publish_release job must restrict publication to stable tag pushes',
  );
  const publishStep = (publishJob.steps ?? []).find(
    (s) => s.name === 'Publish package to GitHub Release',
  );
  assert.ok(publishStep, 'publish_release job requires Publish package to GitHub Release step');
  assert.ok(
    String(publishStep.if ?? '').includes(stableTagGuard),
    'workflow_dispatch preflight must never publish or edit a GitHub Release',
  );
  for (const imageJobName of ['bench_image', 'workerlet_image']) {
    const imageJob = doc.jobs?.[imageJobName];
    assert.ok(imageJob, `release workflow requires ${imageJobName} job`);
    assert.deepEqual(
      imageJob.needs,
      ['package', 'publish_release'],
      `${imageJobName} must wait for atomic release publication`,
    );
    assert.ok(
      String(imageJob.if ?? '').includes(stableTagGuard),
      `${imageJobName} must only publish on stable tag pushes`,
    );
  }
}

export async function auditReleasePackages(releaseWorkflow) {
  const doc = await parseWorkflowYaml(releaseWorkflow);
  auditReleasePackageDoc(doc);
}
