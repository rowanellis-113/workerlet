import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import net from 'node:net';
import { pathToFileURL } from 'node:url';
import { setTimeout as delay } from 'node:timers/promises';
import {
  getFreeTcpPort,
  prepareShortRunRoot,
  secureOwnerOnlyDir,
  unixAdminRequest,
  waitForReadyLine,
  waitForUnixAdminReady,
} from './managed_process_tree.mjs';

const parentControls = new WeakMap();
const stopRequests = new WeakMap();
const childClosures = new WeakMap();
const childCleanupDirs = new WeakMap();

// Preserve the scenario failure when cleanup also fails. Both errors remain
// inspectable, and a cleanup failure still fails an otherwise healthy scenario.
export async function withCleanup(operation, cleanup) {
  let result, primary;
  try {
    result = await operation();
  } catch (error) {
    primary = error;
  }
  try {
    await cleanup();
  } catch (error) {
    if (primary)
      throw new AggregateError([primary, error], `${primary.message}; cleanup: ${error.message}`, {
        cause: primary,
      });
    throw error;
  }
  if (primary) throw primary;
  return result;
}

async function admin(socketPath, target, body, method = body ? 'POST' : 'GET') {
  const response = await unixAdminRequest(socketPath, target, body, method);
  return {
    status: response.status,
    text: response.text,
    ...(target === '/metrics' ? {} : { json: response.json }),
  };
}
// bind() publishes the pathname before listen() accepts connections. Probe
// only this startup condition under the original absolute deadline; deployment
// and operation requests below remain one-shot, including ECONNREFUSED.
async function waitForAdminListener(child, socketPath, deadline, stderr) {
  await waitForUnixAdminReady(child, socketPath, deadline, stderr);
}
function processStart(pid) {
  const stat = fs.readFileSync(`/proc/${pid}/stat`, 'utf8');
  const start = stat
    .slice(stat.lastIndexOf(')') + 2)
    .trim()
    .split(/\s+/)[19];
  assert.match(start, /^\d+$/, 'owned host process start identity');
  return start;
}
async function managedListenerPort(child, start, deadline, stderr) {
  if (process.platform === 'linux') {
    assert.equal(processStart(child.pid), start, 'same owned host process');
    const inodes = new Set();
    for (const fd of fs.readdirSync(`/proc/${child.pid}/fd`)) {
      let target;
      try {
        target = fs.readlinkSync(`/proc/${child.pid}/fd/${fd}`);
      } catch (error) {
        if (error.code === 'ENOENT') continue;
        throw error;
      }
      const socket = /^socket:\[(\d+)\]$/.exec(target);
      if (socket) inodes.add(socket[1]);
    }
    const ports = new Set();
    for (const line of fs
      .readFileSync(`/proc/${child.pid}/net/tcp`, 'utf8')
      .trim()
      .split('\n')
      .slice(1)) {
      const fields = line.trim().split(/\s+/),
        local = /^0100007F:([0-9A-F]{4})$/i.exec(fields[1]);
      if (fields[3] === '0A' && local && inodes.has(fields[9]))
        ports.add(Number.parseInt(local[1], 16));
    }
    assert.equal(processStart(child.pid), start, 'host identity unchanged during listener capture');
    assert.ok(child.exitCode === null && child.signalCode === null, 'owned host still running');
    assert.equal(
      ports.size,
      1,
      'one owned IPv4 loopback data listener, not a namespace-wide LISTEN guess',
    );
    const [port] = ports;
    assert.ok(port > 0 && port <= 65535);
    return port;
  }
  // Product managed mode is Linux-only. Non-Linux diagnostic hosts use
  // their existing private ready pipe, never a released port reservation.
  const line = await new Promise((resolve, reject) => {
    let buffer = '';
    const timer = setTimeout(
      () => reject(new Error(`managed ready deadline: ${stderr()}`)),
      Math.max(1, deadline - Date.now()),
    );
    child.stdio[3].setEncoding('utf8');
    child.stdio[3].on('data', (chunk) => {
      buffer += chunk;
      if (buffer.includes('\n')) {
        clearTimeout(timer);
        resolve(buffer.split('\n')[0]);
      }
    });
    child.once('error', reject);
    child.once('exit', () => {
      clearTimeout(timer);
      reject(new Error(`host exited: ${stderr()}`));
    });
  });
  const ready = JSON.parse(line);
  assert.equal(ready.schema, 'workerlet-ready-v1');
  assert.ok(Number.isInteger(ready.port) && ready.port > 0 && ready.port <= 65535);
  return ready.port;
}
function isManagedPortBindConflict(stderrText) {
  return (
    /cannot bind the data plane listener/i.test(stderrText) &&
    /(?:address already in use|eaddrinuse|wsaeaddrinuse|only one usage of each socket address|10048)/i.test(
      stderrText,
    )
  );
}

async function startWorkerletOnce(host, worker, bundle, dir, mode = 'single-worker', options = {}) {
  let socketPath, port;
  const workers = options.workers ?? 1;
  const capacity = options.channelCapacity ?? {};
  const permissions = options.permissions ?? { modules: [] };
  const fetchTargets = Array.from(
    new Set([...(options.fetchTargets ?? []), ...(permissions.fetch?.allow ?? [])]),
  );
  const hostPermissions = {
    modules: [...(permissions.modules ?? [])],
    environmentNames: Object.keys(permissions.env ?? {}),
    fsReadRoots: [...(permissions.fs?.read?.allow ?? [])],
    fetchTargets,
    storageNamespaces: [...(permissions.storage?.namespaces ?? [])],
    stdioStreams: [...(permissions.stdio ?? [])],
  };
  const buildV2Capacity = () => {
    const out = {
      workersTotal: options.hostCapacity?.workersTotal ?? workers,
    };
    if (capacity.channelsTotal !== undefined) out.channelsTotal = capacity.channelsTotal;
    if (capacity.maxChannelMessageSize !== undefined)
      out.maxChannelMessageSize = capacity.maxChannelMessageSize;
    if (capacity.channelIdleTimeout !== undefined)
      out.channelIdleTimeout = capacity.channelIdleTimeout;
    return out;
  };
  const buildV2Recovery = () => {
    if (!options.recovery) return undefined;
    const out = {};
    if (options.recovery.crashBudget) out.crashBudget = options.recovery.crashBudget;
    if (options.recovery.healthCheck) out.healthCheck = options.recovery.healthCheck;
    return Object.keys(out).length ? out : undefined;
  };
  const v2Recovery = buildV2Recovery();
  const isDiagnosticFakeHost =
    worker === 'unused-worker' || path.basename(host).startsWith('fake-');
  const useManagedPipeControl =
    mode === 'managed' && !isDiagnosticFakeHost && process.platform !== 'linux';
  let externalRunRoot = null;
  let args;
  if (mode !== 'managed') {
    const localDir = fs.mkdtempSync(path.join(dir, 'local-'));
    fs.copyFileSync(bundle, path.join(localDir, 'bundle.mjs'));
    fs.writeFileSync(
      path.join(localDir, 'workerlet.json'),
      JSON.stringify({
        apiVersion: 'workerlet/app-v4',
        entry: 'bundle.mjs',
        permissions,
        pool: { workers },
        ...(options.worker ? { worker: options.worker } : {}),
        ...(options.requestTimeoutMs
          ? { request: { timeout: `${options.requestTimeoutMs}ms` } }
          : {}),
      }),
    );
    const hostConfig = path.join(localDir, 'host.json');
    fs.writeFileSync(
      hostConfig,
      JSON.stringify({
        apiVersion: 'workerlet/host-v3',
        paths: {
          applications: '/var/lib/workerlet/apps',
          state: '/var/lib/workerlet/state',
          secrets: '/run/workerlet/secrets/{application}',
        },
        admin: { unix: '/run/workerlet/admin.sock' },
        permissions: hostPermissions,
        isolation: { mode: 'strict', required: [] },
        capacity: buildV2Capacity(),
        ...(v2Recovery ? { recovery: v2Recovery } : {}),
        listeners: [
          {
            name: 'public',
            tcp: '127.0.0.1:0',
            publicOrigin: 'http://public.example',
            trusted: false,
            routing: { mode: 'path' },
            limits: {
              ...(options.listenerChannels === undefined
                ? {}
                : { channels: options.listenerChannels }),
            },
          },
        ],
      }),
    );
    args = [
      '--app-dir',
      localDir,
      '--app',
      'orders',
      '--host-config',
      hostConfig,
      '--listen',
      '127.0.0.1:0',
      '--worker',
      worker,
      '--workers',
      String(workers),
      '--strict-sandbox',
      'off',
      '--ready-fd',
      '3',
    ];
  } else {
    // On Linux and diagnostic fake hosts, keep port 0 so Linux discovers the
    // kernel-bound port from /proc/<pid>/net/tcp and fake diagnostic hosts emit
    // workerlet-ready-v1 on fd 3. On macOS and Windows with real workerlet,
    // bind an ephemeral loopback port (with EADDRINUSE startup retry in
    // startWorkerlet) and use --ready-fd 3 --stop-fd 4.
    port = useManagedPipeControl ? await getFreeTcpPort() : 0;
    const realDir = isDiagnosticFakeHost ? dir : fs.realpathSync(dir);
    const applicationsRoot = path.join(realDir, 'apps'),
      stateRoot = path.join(realDir, 'state'),
      secrets = path.join(realDir, 'secrets');
    if (isDiagnosticFakeHost) {
      socketPath = path.join(realDir, 'run', 'admin.sock');
      secureOwnerOnlyDir(path.dirname(socketPath));
    } else {
      const shortRun = prepareShortRunRoot(realDir, 'wl-ws-');
      externalRunRoot = shortRun.externalRunRoot;
      socketPath = shortRun.socketPath;
    }
    for (const root of [
      realDir,
      applicationsRoot,
      path.join(applicationsRoot, 'orders'),
      stateRoot,
      secrets,
      path.join(secrets, 'orders'),
    ]) {
      secureOwnerOnlyDir(root);
    }
    if (options.bindingsRoot) {
      secureOwnerOnlyDir(options.bindingsRoot);
    }
    const version = path.join(applicationsRoot, 'orders', 'v1');
    secureOwnerOnlyDir(version);
    fs.copyFileSync(bundle, path.join(version, 'bundle.mjs'));
    fs.writeFileSync(
      path.join(version, 'workerlet.json'),
      JSON.stringify({
        apiVersion: 'workerlet/app-v4',
        entry: 'bundle.mjs',
        permissions,
        pool: { workers },
        ...(options.worker ? { worker: options.worker } : {}),
        ...(options.requestTimeoutMs
          ? { request: { timeout: `${options.requestTimeoutMs}ms` } }
          : {}),
      }),
    );
    const config = path.join(realDir, 'host.json');
    fs.writeFileSync(
      config,
      JSON.stringify({
        apiVersion: 'workerlet/host-v3',
        paths: {
          applications: applicationsRoot,
          state: stateRoot,
          secrets: path.join(secrets, '{application}'),
          ...(options.bindingsRoot ? { bindings: fs.realpathSync(options.bindingsRoot) } : {}),
        },
        admin: { unix: socketPath },
        permissions: hostPermissions,
        isolation: { mode: 'strict', required: [] },
        capacity: buildV2Capacity(),
        ...(v2Recovery ? { recovery: v2Recovery } : {}),
        listeners: [
          {
            name: 'public',
            tcp: `127.0.0.1:${port}`,
            publicOrigin: 'http://public.example',
            trusted: false,
            routing: { mode: 'path' },
            limits: {
              ...(options.listenerChannels === undefined
                ? {}
                : { channels: options.listenerChannels }),
            },
          },
        ],
      }),
    );
    args = ['--mode', 'managed', '--host-config', config, '--worker', worker];
    if (useManagedPipeControl) args.push('--ready-fd', '3', '--stop-fd', '4');
  }
  if (mode !== 'managed') args.push('--stop-fd', '4');
  const usesStopFd = mode !== 'managed' || useManagedPipeControl;
  const child = spawn(host, args, {
    stdio: usesStopFd
      ? ['ignore', 'pipe', 'pipe', 'pipe', 'pipe']
      : ['ignore', 'pipe', 'pipe', 'pipe'],
    env:
      mode !== 'managed'
        ? {
            ...process.env,
            WORKERLET_LOCAL_SOURCE_NAME: pathToFileURL(bundle).href,
            ...options.env,
          }
        : { ...process.env, ...options.env },
  });
  childClosures.set(child, new Promise((resolve) => child.once('close', resolve)));
  if (externalRunRoot) childCleanupDirs.set(child, externalRunRoot);
  if (usesStopFd) {
    const control = { stream: child.stdio[4], error: null };
    control.stream.on('error', (error) => {
      control.error = error;
    });
    parentControls.set(child, control);
  }
  let stderr = '';
  child.stderr.setEncoding('utf8');
  child.stderr.on('data', (c) => (stderr += c));
  try {
    if (mode === 'managed') {
      const deadline = Date.now() + 20000;
      const start = process.platform === 'linux' ? processStart(child.pid) : null;
      if (useManagedPipeControl) {
        const readySignal = await waitForReadyLine(child, deadline, () => stderr);
        assert.equal(readySignal, '1', `unexpected managed ready signal: ${readySignal}`);
      }
      await waitForAdminListener(child, socketPath, deadline, () => stderr);
      const deploy = await admin(socketPath, '/v1/deploy', { app: 'orders', version: 'v1' });
      assert.equal(deploy.status, 202, JSON.stringify(deploy.json));
      for (;;) {
        const operation = await admin(socketPath, `/v1/operations/${deploy.json.operationId}`);
        assert.notEqual(
          operation.json.state,
          'failed',
          `${JSON.stringify(operation.json)} ${stderr}`,
        );
        if (operation.json.state === 'active') break;
        assert.ok(Date.now() < deadline, `deploy deadline: ${stderr}`);
        await delay(25);
      }
      if (!useManagedPipeControl) {
        port = await managedListenerPort(child, start, deadline, () => stderr);
      }
    } else {
      const line = await new Promise((resolve, reject) => {
        let buffer = '';
        const timer = setTimeout(() => reject(new Error(`ready timeout: ${stderr}`)), 15000);
        child.stdio[3].setEncoding('utf8');
        child.stdio[3].on('data', (chunk) => {
          buffer += chunk;
          if (buffer.includes('\n')) {
            clearTimeout(timer);
            resolve(buffer.split('\n')[0]);
          }
        });
        child.once('error', reject);
        child.once('exit', () => {
          clearTimeout(timer);
          reject(new Error(`host exited: ${stderr}`));
        });
      });
      const ready = JSON.parse(line);
      assert.equal(ready.schema, 'workerlet-ready-v1');
      port = ready.port;
    }
    return {
      child,
      port,
      stderr: () => stderr,
      socketPath,
      admin: (target, body, method) => admin(socketPath, target, body, method),
    };
  } catch (error) {
    let shutdown, cleanupFailure;
    try {
      shutdown = await stopWorkerlet(child);
    } catch (cleanupError) {
      cleanupFailure = cleanupError;
    }
    const message = `host startup (${mode}): ${error.message}\n${stderr}`;
    const failure = cleanupFailure
      ? new AggregateError(
          [error, cleanupFailure],
          `${message}; cleanup: ${cleanupFailure.message}`,
          { cause: error },
        )
      : new Error(message, { cause: error });
    if (error.code !== undefined) failure.code = error.code;
    // Callers have no backend on this path. Attach the evidence here, after
    // cleanup, so their existing failureObservation capture can retain it.
    failure.observation = {
      phase: 'workerlet-startup',
      mode,
      pid: child.pid ?? null,
      adminRequest: error.adminRequest ?? null,
      stderr,
      shutdown: shutdown ?? null,
      failure: {
        name: error.name,
        message: error.message,
        code: error.code ?? null,
        stack: error.stack ?? null,
        causeStack: error.cause?.stack ?? null,
      },
      cleanupFailure: cleanupFailure?.stack ?? null,
    };
    throw failure;
  }
}

export async function startWorkerlet(
  host,
  worker,
  bundle,
  dir,
  mode = 'single-worker',
  options = {},
) {
  const isDiagnosticFakeHost =
    worker === 'unused-worker' || path.basename(host).startsWith('fake-');
  const maxAttempts =
    mode === 'managed' && !isDiagnosticFakeHost && process.platform !== 'linux' ? 6 : 1;
  let lastError;
  for (let attempt = 1; attempt <= maxAttempts; attempt += 1) {
    try {
      return await startWorkerletOnce(host, worker, bundle, dir, mode, options);
    } catch (error) {
      lastError = error;
      const stderrText = String(error?.observation?.stderr ?? error?.message ?? '');
      if (attempt < maxAttempts && isManagedPortBindConflict(stderrText)) {
        await delay(25 * attempt);
        continue;
      }
      throw error;
    }
  }
  throw lastError;
}
export function stopWorkerlet(child) {
  if (!stopRequests.has(child)) stopRequests.set(child, stopOnce(child));
  return stopRequests.get(child);
}
function cleanupExternalRunRoot(child) {
  const externalRunRoot = childCleanupDirs.get(child);
  if (externalRunRoot) {
    childCleanupDirs.delete(child);
    try {
      fs.rmSync(externalRunRoot, { recursive: true, force: true });
    } catch {
      // Best-effort cleanup of short run directory.
    }
  }
}
async function stopOnce(child) {
  if (child.exitCode !== null || child.signalCode !== null) {
    await childClosures.get(child);
    cleanupExternalRunRoot(child);
    return { code: child.exitCode, signal: child.signalCode, forced: false };
  }
  // ChildProcess exit precedes closure of its stdio. Returning only after
  // close also makes it safe for the driver itself to finish on Windows.
  const exited = childClosures.get(child) ?? new Promise((resolve) => child.once('close', resolve));
  const control = parentControls.get(child);
  if (control) control.stream.end(Buffer.from([1]));
  else child.kill('SIGTERM');
  let timer,
    forced = false;
  await Promise.race([
    exited,
    new Promise((resolve) => {
      timer = setTimeout(() => {
        forced = true;
        child.kill('SIGKILL');
        resolve();
      }, 15000);
    }),
  ]);
  clearTimeout(timer);
  await exited;
  cleanupExternalRunRoot(child);
  if (control?.error && child.exitCode !== 0)
    throw new Error('parent stop control failed', { cause: control.error });
  return { code: child.exitCode, signal: child.signalCode, forced };
}

// A localhost authority includes both loopback families. Reserving only IPv4
// leaves its IPv6 endpoint available to an unrelated service, and a refused
// IPv6 connect can consume most of a fixture's unchanged observation budget.
// Return only after both exact loopback addresses belong to this fixture.
export async function listenLoopbackTcp(onConnection, { port = 0 } = {}) {
  assert.equal(typeof onConnection, 'function');
  assert.ok(Number.isInteger(port) && port >= 0 && port <= 65535, 'valid loopback port');
  const sockets = new Set(),
    started = [];
  const create = () =>
    net.createServer({ allowHalfOpen: true }, (socket) => {
      sockets.add(socket);
      socket.once('close', () => sockets.delete(socket));
      onConnection(socket);
    });
  const ipv4 = create(),
    ipv6 = create();
  const listen = (server, options) =>
    new Promise((resolve, reject) => {
      const failed = (error) => {
        server.removeListener('listening', ready);
        reject(error);
      };
      const ready = () => {
        server.removeListener('error', failed);
        started.push(server);
        resolve();
      };
      server.once('error', failed);
      server.once('listening', ready);
      server.listen(options);
    });
  const closeListeners = () =>
    Promise.all(
      started.map(
        (server) =>
          new Promise((resolve, reject) => {
            server.close((error) => (error ? reject(error) : resolve()));
          }),
      ),
    );
  try {
    await listen(ipv4, { host: '127.0.0.1', port, exclusive: true });
    await listen(ipv6, { host: '::1', port: ipv4.address().port, ipv6Only: true, exclusive: true });
  } catch (error) {
    for (const socket of sockets) socket.destroy();
    try {
      await closeListeners();
    } catch (cleanupError) {
      throw new AggregateError([error, cleanupError], 'loopback bind and cleanup failed', {
        cause: error,
      });
    }
    throw error;
  }
  const addresses = Object.freeze(
    [ipv4.address(), ipv6.address()].map((value) => Object.freeze(value)),
  );
  let closing;
  return Object.freeze({
    port: addresses[0].port,
    addresses,
    close() {
      if (!closing) closing = closeListeners();
      return closing;
    },
  });
}
