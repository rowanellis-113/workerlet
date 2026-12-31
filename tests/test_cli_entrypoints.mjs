import assert from 'node:assert/strict';
import fs from 'node:fs';
import net from 'node:net';
import os from 'node:os';
import path from 'node:path';
import { spawn, spawnSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';
import { test } from 'node:test';

const root = fs.realpathSync(fileURLToPath(new URL('..', import.meta.url)));

function findBuiltBinary(baseName) {
  const exe = process.platform === 'win32' ? `${baseName}.exe` : baseName;
  const envKey = baseName === 'workerlet' ? 'WORKERLET_TEST_HOST' : 'WORKERLET_TEST_WORKER';
  if (process.env[envKey] && fs.existsSync(process.env[envKey])) {
    return path.resolve(process.env[envKey]);
  }
  const candidates = [
    path.join(process.cwd(), exe),
    path.join(process.cwd(), 'Release', exe),
    path.join(process.cwd(), 'Debug', exe),
    path.join(root, 'build', exe),
    path.join(root, 'build', 'Release', exe),
  ];
  for (const candidate of candidates) {
    if (fs.existsSync(candidate)) {
      return candidate;
    }
  }
  return null;
}

function getFreePort() {
  return new Promise((resolve, reject) => {
    const srv = net.createServer();
    srv.listen(0, '127.0.0.1', () => {
      const { port } = srv.address();
      srv.close(() => resolve(port));
    });
    srv.on('error', reject);
  });
}

const scripts = [
  'tests/wpt/audit-metadata.mjs',
  'tests/wpt/audit-source.mjs',
  'tools/workerd-reference.mjs',
  'tools/run-workerd-ws-gate.mjs',
];
for (const script of scripts) {
  for (const alias of [false, true]) {
    test(`${script}: ${alias ? 'symlink' : 'direct'} entry rejects missing arguments`, (t) => {
      const temporary = fs.mkdtempSync(path.join(os.tmpdir(), 'workerlet-cli-entry-'));
      t.after(() => fs.rmSync(temporary, { recursive: true, force: true }));
      let directory = root;
      if (alias) {
        directory = path.join(temporary, 'checkout');
        fs.symlinkSync(root, directory, process.platform === 'win32' ? 'junction' : 'dir');
      }
      const result = spawnSync(process.execPath, [path.join(directory, script)], {
        encoding: 'utf8',
        timeout: 10000,
      });
      assert.equal(result.error, undefined);
      assert.equal(result.signal, null);
      assert.equal(result.status, 1, 'the CLI must execute its argument validation');
      assert.match(result.stderr, /usage:/, 'failure must come from the expected CLI contract');
    });
  }
}

test('workerlet CLI: unknown --compat-flag fails closed at startup', (t) => {
  const hostBin = findBuiltBinary('workerlet');
  const workerBin = findBuiltBinary('workerlet-core');
  if (!hostBin || !workerBin) {
    t.skip('workerlet host/worker binaries not present in build directory');
    return;
  }
  const appDir = fs.mkdtempSync(path.join(os.tmpdir(), 'workerlet-cli-compat-bad-'));
  t.after(() => fs.rmSync(appDir, { recursive: true, force: true }));
  fs.writeFileSync(
    path.join(appDir, 'workerlet.json'),
    JSON.stringify({ apiVersion: 'workerlet/app-v4', entry: 'sw.mjs' }),
  );
  fs.writeFileSync(
    path.join(appDir, 'sw.mjs'),
    "export default { fetch() { return new Response('ok'); } };\n",
  );

  for (const badArgs of [
    ['--compat-flag', 'nodejs_compat', '--compat-flag', 'unknown_future_flag'],
    ['--compat-flag=unknown_future_flag'],
  ]) {
    const res = spawnSync(
      hostBin,
      ['--worker', workerBin, '--app-dir', appDir, '--listen', '127.0.0.1:0', ...badArgs],
      { encoding: 'utf8', timeout: 10000 },
    );
    assert.equal(res.error, undefined);
    assert.equal(res.signal, null);
    assert.equal(res.status, 2, `expected startup fail exit 2, got ${res.status}: ${res.stderr}`);
    const firstLog = JSON.parse(res.stderr.trim().split('\n')[0]);
    assert.match(firstLog.message, /unknown --compat-flag "unknown_future_flag"/);
  }
});

test('workerlet CLI: repeatable --compat-flag enables nodejs_compat and service_worker_syntax end-to-end', async (t) => {
  const hostBin = findBuiltBinary('workerlet');
  const workerBin = findBuiltBinary('workerlet-core');
  if (!hostBin || !workerBin) {
    t.skip('workerlet host/worker binaries not present in build directory');
    return;
  }
  const appDir = fs.mkdtempSync(path.join(os.tmpdir(), 'workerlet-cli-compat-ok-'));
  t.after(() => fs.rmSync(appDir, { recursive: true, force: true }));
  fs.writeFileSync(
    path.join(appDir, 'workerlet.json'),
    JSON.stringify({ apiVersion: 'workerlet/app-v4', entry: 'sw.mjs' }),
  );
  fs.writeFileSync(
    path.join(appDir, 'sw.mjs'),
    `import { Buffer } from 'node:buffer';
addEventListener('fetch', (event) => {
  const b64 = Buffer.from('cli-compat-ok', 'utf8').toString('base64');
  event.respondWith(
    new Response(
      JSON.stringify({
        b64,
        hasGlobalBuffer: typeof globalThis.Buffer === 'function',
        path: new URL(event.request.url).pathname,
      }),
      { headers: { 'content-type': 'application/json' } },
    ),
  );
});
`,
  );

  const port = await getFreePort();
  let stderrText = '';
  const proc = spawn(
    hostBin,
    [
      '--worker',
      workerBin,
      '--app-dir',
      appDir,
      '--listen',
      `127.0.0.1:${port}`,
      '--strict-sandbox',
      'off',
      '--compat-flag',
      'nodejs_compat',
      '--compat-flag',
      'service_worker_syntax',
    ],
    { stdio: ['ignore', 'ignore', 'pipe'] },
  );
  proc.stderr.on('data', (chunk) => {
    stderrText += chunk.toString('utf8');
  });
  try {
    const deadline = Date.now() + 10000;
    let payload = null;
    while (Date.now() < deadline) {
      if (proc.exitCode !== null) {
        throw new Error(`host exited (${proc.exitCode}): ${stderrText}`);
      }
      try {
        const res = await fetch(`http://127.0.0.1:${port}/probe`);
        if (res.ok) {
          payload = await res.json();
          break;
        }
      } catch {
        // retry until listening
      }
      await new Promise((r) => setTimeout(r, 25));
    }
    assert.ok(payload !== null, `timed out waiting for host response; stderr=${stderrText}`);
    assert.deepEqual(payload, {
      b64: Buffer.from('cli-compat-ok', 'utf8').toString('base64'),
      hasGlobalBuffer: true,
      path: '/probe',
    });
  } finally {
    if (proc.exitCode === null && proc.signalCode === null) {
      proc.kill('SIGTERM');
      await new Promise((resolve) => proc.once('exit', resolve));
    }
  }
});
