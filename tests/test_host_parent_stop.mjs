import assert from 'node:assert/strict';
import { spawn, execFileSync } from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
import net from 'node:net';
import os from 'node:os';
import path from 'node:path';
import { setTimeout as delay } from 'node:timers/promises';
import { pathToFileURL } from 'node:url';
import { randomUUID, randomBytes, createHash } from 'node:crypto';
import { loadNodeWS } from './helpers/ws_interop_node_sdk.mjs';
import { posixWorkerChildren } from './helpers/posix_worker_processes.mjs';
import {
  WIN_SYSTEM32,
  getFreeTcpPort,
  prepareShortRunRoot,
  secureOwnerOnlyDir,
  unixAdminRequest,
  waitForUnixAdminReady,
} from './helpers/managed_process_tree.mjs';

const options = new Map();
for (let i = 2; i < process.argv.length; i += 2) options.set(process.argv[i], process.argv[i + 1]);
const host = options.get('--host'),
  worker = options.get('--worker'),
  mode = options.get('--mode');
const scenario = options.get('--case') ?? 'idle';
assert.ok(host && worker && ['single-worker', 'static-pool', 'managed'].includes(mode));
assert.ok(
  [
    'idle',
    'parent-eof',
    'repeat-stop',
    'active-ws',
    'no-close-reply',
    'pending-dial',
    'startup-fail',
    'invalid-fd',
    'ready-alias',
    'stdio-fd',
    'malformed-fd',
    'file-fd',
    'signal',
    'ctrl-break',
  ].includes(scenario),
);
if (scenario === 'ctrl-break') {
  assert.equal(process.platform, 'win32', 'ctrl-break scenario is Windows-only');
}
const invalid = ['invalid-fd', 'ready-alias', 'stdio-fd', 'malformed-fd', 'file-fd'].includes(
  scenario,
);
const dir = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'wl-pstop-')));
let externalRunRoot = null;
const bundle = path.join(dir, 'main.mjs');
const ownedSockets = new Set();
let child,
  ctrlHelper,
  peer,
  websocket,
  response,
  fileFd,
  primaryError,
  forced = false;
const within = async (promise, stage, milliseconds = 6000) => {
  let timer;
  try {
    return await Promise.race([
      promise,
      new Promise((_, reject) => {
        timer = setTimeout(() => reject(new Error(`${stage} deadline`)), milliseconds);
      }),
    ]);
  } finally {
    clearTimeout(timer);
  }
};
function getChildren(pid) {
  if (process.platform === 'win32') {
    const command = `ConvertTo-Json -Compress -InputObject @(Get-CimInstance Win32_Process -Filter 'ParentProcessId=${pid}' | Where-Object Name -eq 'workerlet-core.exe' | Select-Object ProcessId)`;
    const data = execFileSync(
      'powershell.exe',
      ['-NoProfile', '-NonInteractive', '-Command', command],
      { encoding: 'utf8', windowsHide: true, timeout: 6000 },
    );
    return JSON.parse(data.trim() || '[]').map((item) => item.ProcessId);
  }
  if (process.platform === 'linux') {
    return fs
      .readdirSync('/proc')
      .filter((name) => /^\d+$/.test(name))
      .flatMap((name) => {
        try {
          const text = fs.readFileSync(`/proc/${name}/stat`, 'utf8');
          const tail = text.slice(text.lastIndexOf(') ') + 2).split(' ');
          return Number(tail[1]) === pid && text.includes('(workerlet-core)') ? [Number(name)] : [];
        } catch (error) {
          if (error.code === 'ENOENT' || error.code === 'ESRCH') return [];
          throw error;
        }
      });
  }
  return posixWorkerChildren(pid, worker);
}
function exists(pid) {
  try {
    process.kill(pid, 0);
    return true;
  } catch (error) {
    if (error.code === 'ESRCH') return false;
    throw error;
  }
}
async function reaped(pids) {
  const deadline = performance.now() + 3000;
  while (pids.some(exists) && performance.now() < deadline) await delay(20);
  assert.deepEqual(pids.filter(exists), [], 'all actual Worker processes were reaped');
}
function request(port, target) {
  return new Promise((resolve, reject) => {
    const req = http.get({ hostname: '127.0.0.1', port, path: target, agent: false }, resolve);
    req.once('error', reject);
  });
}
try {
  const bundleSource =
    scenario === 'startup-fail'
      ? 'this is not valid javascript @@'
      : `
export default {fetch(request) {
  const url = new URL(request.url);
  if (url.pathname.endsWith('/ws')) {
    const pair = new WebSocketPair(); pair[1].accept(); pair[1].onmessage = e => pair[1].send(e.data);
    return new Response(null, {status: 101, webSocket: pair[0]});
  }
  if (url.pathname.endsWith('/dial')) {
    const ws = new WebSocket(url.searchParams.get('target'));
    return new Response(new ReadableStream({start(c) {
      c.enqueue(new TextEncoder().encode('constructed\\n'));
      ws.onclose = () => c.close();
    }}));
  }
  return new Response('parent-stop-healthy');
}};`;
  const workers = mode === 'static-pool' ? 2 : 1;
  const appConfigObject = {
    apiVersion: 'workerlet/app-v4',
    entry: 'main.mjs',
    permissions: { modules: [], fetch: { allow: ['127.0.0.1'] } },
    pool: { workers },
    request: { timeout: '20s' },
  };
  let managedAdminSock = null;
  let managedPort = 0;
  let args;
  const stopFdValue =
    { 'invalid-fd': '99', 'ready-alias': '3', 'stdio-fd': '2', 'malformed-fd': 'four' }[scenario] ??
    '4';
  if (mode === 'managed') {
    const appsRoot = path.join(dir, 'apps');
    const appDir = path.join(appsRoot, 'orders');
    const versionDir = path.join(appDir, 'v1');
    const stateRoot = path.join(dir, 'state');
    const secretsRoot = path.join(dir, 'secrets');
    const shortRun = prepareShortRunRoot(dir, 'wl-ps-');
    externalRunRoot = shortRun.externalRunRoot;
    managedAdminSock = shortRun.socketPath;
    for (const d of [
      dir,
      appsRoot,
      appDir,
      versionDir,
      stateRoot,
      secretsRoot,
      path.join(secretsRoot, 'orders'),
    ]) {
      secureOwnerOnlyDir(d);
    }
    fs.writeFileSync(path.join(versionDir, 'main.mjs'), bundleSource);
    fs.writeFileSync(path.join(versionDir, 'workerlet.json'), JSON.stringify(appConfigObject));
    managedPort = await getFreeTcpPort();
    const hostConfig = path.join(dir, 'host.json');
    if (scenario === 'startup-fail') {
      fs.writeFileSync(hostConfig, '{"apiVersion": "broken-json"');
    } else {
      fs.writeFileSync(
        hostConfig,
        JSON.stringify({
          apiVersion: 'workerlet/host-v3',
          paths: {
            applications: appsRoot,
            state: stateRoot,
            secrets: path.join(secretsRoot, '{application}'),
          },
          admin: { unix: managedAdminSock },
          permissions: {
            modules: [],
            environmentNames: [],
            fsReadRoots: [],
            fetchTargets: ['127.0.0.1'],
            storageNamespaces: [],
            stdioStreams: [],
          },
          isolation: { mode: 'strict', required: [] },
          capacity: { workersTotal: workers },
          listeners: [
            {
              name: 'public',
              tcp: `127.0.0.1:${managedPort}`,
              publicOrigin: 'http://public.example',
              trusted: false,
              routing: { mode: 'path' },
            },
          ],
        }),
      );
    }
    args = ['--mode', 'managed', '--host-config', hostConfig, '--worker', worker];
    if (scenario !== 'ctrl-break') {
      args.push('--ready-fd', '3', '--stop-fd', stopFdValue);
    }
  } else {
    fs.writeFileSync(bundle, bundleSource);
    const config = path.join(dir, 'workerlet.json');
    fs.writeFileSync(config, JSON.stringify(appConfigObject));
    const hostConfig = path.join(dir, 'host.json');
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
        permissions: {
          modules: [],
          environmentNames: [],
          fsReadRoots: [],
          fetchTargets: ['127.0.0.1'],
          storageNamespaces: [],
          stdioStreams: [],
        },
        isolation: { mode: 'strict', required: [] },
        capacity: { workersTotal: workers },
        listeners: [
          {
            name: 'public',
            tcp: '127.0.0.1:0',
            publicOrigin: 'http://public.example',
            trusted: false,
            routing: { mode: 'path' },
          },
        ],
      }),
    );
    args = [
      '--app-dir',
      dir,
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
      '--stop-fd',
      stopFdValue,
    ];
  }
  const deployManagedApp = async (deadline, stderrRef) => {
    await waitForUnixAdminReady(
      { exitCode: null, signalCode: null, once() {}, removeListener() {} },
      managedAdminSock,
      deadline,
      stderrRef,
    );
    const deploy = await unixAdminRequest(managedAdminSock, '/v1/deploy', {
      app: 'orders',
      version: 'v1',
    });
    assert.equal(deploy.status, 202, JSON.stringify(deploy));
    while (Date.now() < deadline) {
      const op = await unixAdminRequest(
        managedAdminSock,
        `/v1/operations/${deploy.json.operationId}`,
      );
      assert.notEqual(op.json.state, 'failed', `${JSON.stringify(op.json)} ${stderrRef()}`);
      if (op.json.state === 'active') return;
      await delay(25);
    }
    throw new Error(`managed deploy deadline: ${stderrRef()}`);
  };
  if (scenario === 'ctrl-break') {
    const stderrPath = path.join(dir, 'ctrl-break.stderr.log');
    const psScriptPath = path.join(dir, 'ctrl-break-driver.ps1');
    const commandLine = [host, ...args]
      .map((a) => '"' + a.replace(/(\\*)"/g, '$1$1\\"').replace(/(\\+)$/, '$1$1') + '"')
      .join(' ');
    fs.writeFileSync(
      psScriptPath,
      `$ErrorActionPreference = 'Stop'
Add-Type -TypeDefinition @"
using System;
using System.IO;
using System.Runtime.InteropServices;

public static class CtrlBreakLauncher {
  [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
  public struct STARTUPINFO {
    public uint cb;
    public string lpReserved;
    public string lpDesktop;
    public string lpTitle;
    public uint dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute, dwFlags;
    public short wShowWindow, cbReserved2;
    public IntPtr lpReserved2, hStdInput, hStdOutput, hStdError;
  }
  [StructLayout(LayoutKind.Sequential)]
  public struct PROCESS_INFORMATION {
    public IntPtr hProcess, hThread;
    public uint dwProcessId, dwThreadId;
  }
  [StructLayout(LayoutKind.Sequential)]
  public struct SECURITY_ATTRIBUTES {
    public int nLength;
    public IntPtr lpSecurityDescriptor;
    public bool bInheritHandle;
  }
  [DllImport("kernel32.dll", SetLastError=true)] public static extern bool FreeConsole();
  [DllImport("kernel32.dll", SetLastError=true)] public static extern bool AllocConsole();
  [DllImport("kernel32.dll")] public static extern IntPtr GetConsoleWindow();
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);
  [DllImport("kernel32.dll", SetLastError=true, CharSet=CharSet.Unicode)]
  public static extern IntPtr CreateFileW(string lpFileName, uint dwDesiredAccess, uint dwShareMode, ref SECURITY_ATTRIBUTES sa, uint dwCreationDisposition, uint dwFlagsAndAttributes, IntPtr hTemplateFile);
  [DllImport("kernel32.dll", SetLastError=true, CharSet=CharSet.Unicode)]
  public static extern bool CreateProcessW(string lpApplicationName, string lpCommandLine, IntPtr lpProcessAttributes, IntPtr lpThreadAttributes, bool bInheritHandles, uint dwCreationFlags, IntPtr lpEnvironment, string lpCurrentDirectory, ref STARTUPINFO lpStartupInfo, out PROCESS_INFORMATION lpProcessInformation);
  [DllImport("kernel32.dll", SetLastError=true)] public static extern bool GenerateConsoleCtrlEvent(uint dwCtrlEvent, uint dwProcessGroupId);
  [DllImport("kernel32.dll", SetLastError=true)] public static extern uint WaitForSingleObject(IntPtr hHandle, uint dwMilliseconds);
  [DllImport("kernel32.dll", SetLastError=true)] public static extern bool GetExitCodeProcess(IntPtr hProcess, out uint lpExitCode);
  [DllImport("kernel32.dll", SetLastError=true)] public static extern bool TerminateProcess(IntPtr hProcess, uint uExitCode);
  [DllImport("kernel32.dll", SetLastError=true)] public static extern bool CloseHandle(IntPtr hObject);

  public static int Run(string cmdLine, string stderrPath) {
    FreeConsole();
    AllocConsole();
    IntPtr hwnd = GetConsoleWindow();
    if (hwnd != IntPtr.Zero) ShowWindow(hwnd, 0);
    var sa = new SECURITY_ATTRIBUTES { nLength = Marshal.SizeOf(typeof(SECURITY_ATTRIBUTES)), bInheritHandle = true };
    IntPtr hErr = CreateFileW(stderrPath, 0x40000000u, 3u, ref sa, 2u, 0x80u, IntPtr.Zero);
    var si = new STARTUPINFO();
    si.cb = (uint)Marshal.SizeOf(typeof(STARTUPINFO));
    si.dwFlags = 0x100u; // STARTF_USESTDHANDLES
    si.hStdError = hErr;
    si.hStdOutput = hErr;
    si.hStdInput = IntPtr.Zero;
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(null, cmdLine, IntPtr.Zero, IntPtr.Zero, true, 0x00000200u, IntPtr.Zero, null, ref si, out pi)) {
      int err = Marshal.GetLastWin32Error();
      CloseHandle(hErr);
      throw new Exception("CreateProcessW failed: " + err);
    }
    CloseHandle(hErr);
    CloseHandle(pi.hThread);
    Console.Out.WriteLine("PID:" + pi.dwProcessId);
    Console.Out.Flush();
    string cmd = Console.In.ReadLine();
    if (cmd == "BREAK") {
      if (!GenerateConsoleCtrlEvent(1u, pi.dwProcessId)) {
        int err = Marshal.GetLastWin32Error();
        TerminateProcess(pi.hProcess, 99u);
        CloseHandle(pi.hProcess);
        throw new Exception("GenerateConsoleCtrlEvent failed: " + err);
      }
      uint waited = WaitForSingleObject(pi.hProcess, 15000u);
      if (waited != 0u) {
        TerminateProcess(pi.hProcess, 98u);
        CloseHandle(pi.hProcess);
        throw new Exception("WaitForSingleObject timed out");
      }
      uint code;
      GetExitCodeProcess(pi.hProcess, out code);
      CloseHandle(pi.hProcess);
      Console.Out.WriteLine("EXIT:" + code);
      Console.Out.Flush();
      return 0;
    }
    TerminateProcess(pi.hProcess, 97u);
    CloseHandle(pi.hProcess);
    return 1;
  }
}
"@
[CtrlBreakLauncher]::Run($args[0], $args[1]) | Out-Null
`,
      'utf8',
    );
    const psExe = path.join(WIN_SYSTEM32, 'WindowsPowerShell', 'v1.0', 'powershell.exe');
    ctrlHelper = spawn(
      psExe,
      ['-NoProfile', '-NonInteractive', '-File', psScriptPath, commandLine, stderrPath],
      { stdio: ['pipe', 'pipe', 'pipe'], windowsHide: true },
    );
    let helperStdout = '';
    let helperStderr = '';
    ctrlHelper.stdout.setEncoding('utf8');
    ctrlHelper.stderr.setEncoding('utf8');
    ctrlHelper.stderr.on('data', (chunk) => {
      helperStderr += chunk;
    });
    const waitHelperLine = (prefix, timeoutMs = 20000) =>
      within(
        new Promise((resolve, reject) => {
          const check = () => {
            for (const line of helperStdout.split(/\r?\n/)) {
              if (line.startsWith(prefix)) {
                resolve(line.slice(prefix.length).trim());
                return true;
              }
            }
            return false;
          };
          if (check()) return;
          const onData = (chunk) => {
            helperStdout += chunk;
            if (check()) ctrlHelper.stdout.removeListener('data', onData);
          };
          ctrlHelper.stdout.on('data', onData);
          ctrlHelper.once('exit', (code) => {
            if (!check()) {
              reject(new Error(`ctrl-break helper exited ${code}: ${helperStderr}`));
            }
          });
        }),
        `ctrl-break ${prefix}`,
        timeoutMs,
      );
    const hostPid = Number(await waitHelperLine('PID:'));
    assert.ok(Number.isInteger(hostPid) && hostPid > 0, `valid host PID: ${hostPid}`);
    const readHostStderr = () =>
      fs.existsSync(stderrPath) ? fs.readFileSync(stderrPath, 'utf8') : '';
    const deadline = Date.now() + 20000;
    await deployManagedApp(deadline, readHostStderr);
    const children = getChildren(hostPid);
    assert.equal(children.length, 1, 'actual Worker process after managed deploy');
    const health = await request(managedPort, '/@workerlet/orders/healthy');
    let healthText = '';
    for await (const chunk of health) healthText += chunk;
    assert.equal(health.statusCode, 200);
    assert.equal(healthText, 'parent-stop-healthy');
    ctrlHelper.stdin.end('BREAK\n');
    const exitCode = Number(await waitHelperLine('EXIT:', 20000));
    assert.equal(exitCode, 0, `CTRL_BREAK_EVENT clean exit: ${readHostStderr()}`);
    await reaped(children);
    console.log(
      JSON.stringify({
        complete: true,
        mode,
        scenario,
        result: { code: exitCode, signal: null },
        workerPIDs: children,
        workersReaped: true,
      }),
    );
  } else {
    if (scenario === 'file-fd') {
      fs.writeFileSync(bundle, bundleSource);
      fileFd = fs.openSync(bundle, 'r');
    }
    child = spawn(host, args, {
      stdio: ['ignore', 'pipe', 'pipe', 'pipe', fileFd ?? 'pipe'],
      env: { ...process.env, WORKERLET_HOST_IPC_METRICS: '1' },
    });
    let stderr = '',
      readyText = '';
    child.stderr.setEncoding('utf8');
    child.stderr.on('data', (bytes) => {
      stderr += bytes;
    });
    child.stdio[4]?.on('error', (error) => {
      if (error.code !== 'EPIPE' && error.code !== 'ECONNRESET') primaryError ??= error;
    });
    const exited = new Promise((resolve, reject) => {
      child.once('error', reject);
      child.once('close', (code, signal) => resolve({ code, signal }));
    });
    const ready = new Promise((resolve, reject) => {
      child.stdio[3].setEncoding('utf8');
      child.stdio[3].on('data', (bytes) => {
        readyText += bytes;
        if (readyText.includes('\n')) {
          try {
            const firstLine = readyText.split('\n')[0].trim();
            if (mode === 'managed') {
              assert.equal(firstLine, '1', `managed ready signal: ${firstLine}`);
              resolve({ schema: 'workerlet-ready-v1', port: managedPort });
            } else {
              resolve(JSON.parse(firstLine));
            }
          } catch (error) {
            reject(error);
          }
        }
      });
      child.once('exit', (code, signal) =>
        reject(new Error(`Host before READY ${code}/${signal}: ${stderr}`)),
      );
    });
    // Startup-failure cases consume the exit, and retain READY rejection as an
    // observation rather than an unhandled promise that masks their verdict.
    ready.catch(() => {});
    if (scenario === 'startup-fail' || invalid) {
      const result = await within(exited, 'startup failure with parent control still open');
      assert.notEqual(result.code, 0);
      assert.equal(result.signal, null);
      assert.equal(readyText, '');
      assert.match(
        stderr,
        invalid
          ? /stop-fd.*(?:descriptor|pipe|integer)/
          : /bundle|worker|syntax|Syntax|config|host|parse|JSON/i,
      );
      console.log(JSON.stringify({ complete: true, mode, scenario, result }));
    } else {
      const record = await within(ready, 'Host READY', 15000);
      assert.equal(record.schema, 'workerlet-ready-v1');
      if (mode === 'managed') {
        await deployManagedApp(Date.now() + 20000, () => stderr);
      }
      const children = getChildren(child.pid);
      assert.equal(
        children.length,
        mode === 'static-pool' ? 2 : 1,
        'actual Worker processes after READY',
      );
      const health = await request(record.port, '/@workerlet/orders/healthy');
      let text = '';
      for await (const chunk of health) text += chunk;
      assert.equal(health.statusCode, 200);
      assert.equal(text, 'parent-stop-healthy');
      let terminal;
      if (scenario === 'active-ws') {
        const { WebSocket } = loadNodeWS();
        websocket = new WebSocket(`ws://127.0.0.1:${record.port}/@workerlet/orders/ws`, {
          perMessageDeflate: false,
        });
        await within(
          new Promise((resolve, reject) => {
            websocket.once('open', resolve);
            websocket.once('error', reject);
          }),
          'WebSocket open',
        );
        const challenge = randomUUID();
        const echo = new Promise((resolve, reject) => {
          websocket.once('message', (data, binary) => {
            try {
              assert.equal(binary, false);
              assert.equal(data.toString(), challenge);
              resolve();
            } catch (e) {
              reject(e);
            }
          });
        });
        websocket.send(challenge);
        await within(echo, 'WebSocket progress barrier');
        terminal = new Promise((resolve) =>
          websocket.once('close', (code, reason) => resolve({ code, reason: reason.toString() })),
        );
      } else if (scenario === 'no-close-reply') {
        // Independent raw client reads Close but deliberately never replies.
        const socket = net.connect(record.port, '127.0.0.1');
        ownedSockets.add(socket);
        socket.on('error', (error) => {
          primaryError ??= error;
        });
        const key = randomBytes(16).toString('base64');
        let bytes = Buffer.alloc(0),
          opened;
        const upgraded = new Promise((resolve) => {
          opened = resolve;
        });
        let headerDone = false;
        socket.on('data', (chunk) => {
          bytes = Buffer.concat([bytes, chunk]);
          const end = bytes.indexOf('\r\n\r\n');
          if (!headerDone && end >= 0) {
            try {
              const head = bytes.subarray(0, end).toString();
              assert.match(head, /^HTTP\/1\.1 101 /);
              assert.ok(
                head.includes(
                  createHash('sha1')
                    .update(key + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11')
                    .digest('base64'),
                ),
              );
              bytes = bytes.subarray(end + 4);
              headerDone = true;
              opened();
            } catch (error) {
              primaryError ??= error;
              opened();
            }
          }
        });
        socket.once('connect', () =>
          socket.write(
            `GET /@workerlet/orders/ws HTTP/1.1\r\nHost: public.example\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: ${key}\r\n\r\n`,
          ),
        );
        terminal = new Promise((resolve) =>
          socket.once('close', () => {
            ownedSockets.delete(socket);
            resolve();
          }),
        );
        await within(upgraded, 'raw WebSocket Upgrade');
        if (primaryError) throw primaryError;
        terminal = terminal.then(() =>
          assert.deepEqual(
            bytes,
            Buffer.from([0x88, 2, 3, 0xe9]),
            'exactly one Going Away Close before bounded teardown',
          ),
        );
      } else if (scenario === 'pending-dial') {
        let accepted;
        const connected = new Promise((resolve) => {
          accepted = resolve;
        });
        peer = net.createServer((socket) => {
          ownedSockets.add(socket);
          socket.once('close', () => ownedSockets.delete(socket));
          socket.on('error', (error) => {
            if (error.code !== 'ECONNRESET') primaryError ??= error;
          });
          let head = '';
          socket.on('data', (bytes) => {
            head += bytes.toString();
            if (head.includes('\r\n\r\n')) accepted(socket);
          });
        });
        await new Promise((resolve) => peer.listen(0, '127.0.0.1', resolve));
        response = await request(
          record.port,
          '/@workerlet/orders/dial?' +
            new URLSearchParams({ target: `ws://127.0.0.1:${peer.address().port}/pending` }),
        );
        response.on('error', (error) => {
          if (error.code !== 'ECONNRESET') primaryError ??= error;
        });
        const first = await within(
          new Promise((resolve) => response.once('data', resolve)),
          'constructor response body',
        );
        assert.equal(first.toString(), 'constructed\n');
        const socket = await within(connected, 'actual pending Upgrade request');
        terminal = new Promise((resolve) => socket.once('close', resolve));
      }
      terminal?.catch(() => {});
      console.log(
        JSON.stringify({
          stage: 'stop-request',
          mode,
          scenario,
          hostPID: child.pid,
          workerPIDs: children,
        }),
      );
      if (scenario === 'parent-eof') child.stdio[4].destroy();
      else if (scenario === 'signal') child.kill('SIGTERM');
      else child.stdio[4].write(Buffer.alloc(scenario === 'repeat-stop' ? 3 : 1, 1));
      const result = await within(exited, 'normal Host exit');
      assert.deepEqual(result, { code: 0, signal: null }, stderr);
      if (terminal) {
        const state = await within(terminal, 'active transport terminal');
        if (scenario === 'active-ws')
          assert.equal(state.code, 1001, 'Host shutdown sends Going Away Close');
      }
      await reaped(children);
      assert.doesNotMatch(stderr, /ERROR: (?:AddressSanitizer|LeakSanitizer)|runtime error:/);
      if (primaryError) throw primaryError;
      console.log(
        JSON.stringify({
          complete: true,
          mode,
          scenario,
          result,
          workerPIDs: children,
          workersReaped: true,
        }),
      );
    }
  }
} catch (error) {
  primaryError = error;
} finally {
  if (ctrlHelper && ctrlHelper.exitCode === null && ctrlHelper.signalCode === null) {
    ctrlHelper.kill('SIGKILL');
    await new Promise((resolve) => ctrlHelper.once('close', resolve));
  }
  if (child && child.exitCode === null && child.signalCode === null) {
    forced = true;
    child.kill('SIGKILL');
    await new Promise((resolve) => child.once('close', resolve));
  }
  response?.destroy();
  websocket?.terminate();
  if (fileFd !== undefined) fs.closeSync(fileFd);
  for (const socket of ownedSockets) socket.destroy();
  if (peer?.listening) await new Promise((resolve) => peer.close(resolve));
  assert.equal(path.dirname(dir), fs.realpathSync(os.tmpdir()));
  assert.ok(path.basename(dir).startsWith('wl-pstop-'));
  if (externalRunRoot) fs.rmSync(externalRunRoot, { recursive: true, force: true });
  fs.rmSync(dir, { recursive: true, force: true });
}
if (primaryError) {
  console.error(primaryError, { forcedCleanup: forced });
  process.exitCode = 1;
}
