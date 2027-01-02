import assert from 'node:assert/strict';
import { execFile, execFileSync } from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
import net from 'node:net';
import os from 'node:os';
import path from 'node:path';
import { setTimeout as delay } from 'node:timers/promises';

export const WIN_SYSTEM32 = path.join(process.env.SystemRoot || 'C:\\Windows', 'System32');
const WIN_WHOAMI = path.join(WIN_SYSTEM32, 'whoami.exe');
const WIN_ICACLS = path.join(WIN_SYSTEM32, 'icacls.exe');
const WIN_CURL = path.join(WIN_SYSTEM32, 'curl.exe');
const WIN_POWERSHELL = path.join(WIN_SYSTEM32, 'WindowsPowerShell', 'v1.0', 'powershell.exe');

let cachedWindowsSid = null;

export function getCurrentWindowsUserSid() {
  if (process.platform !== 'win32') return null;
  if (cachedWindowsSid !== null) return cachedWindowsSid;
  const output = execFileSync(WIN_WHOAMI, ['/user', '/fo', 'csv', '/nh'], {
    encoding: 'utf8',
    windowsHide: true,
  }).trim();
  const match = /"(S-1-[^"]+)"/.exec(output);
  assert.ok(match, `cannot parse Windows user SID from whoami output: ${output}`);
  cachedWindowsSid = match[1];
  return cachedWindowsSid;
}

export function secureOwnerOnlyDir(dirPath) {
  fs.mkdirSync(dirPath, { recursive: true, mode: 0o700 });
  if (process.platform === 'win32') {
    const sid = getCurrentWindowsUserSid();
    execFileSync(
      WIN_ICACLS,
      [dirPath, '/inheritance:r', '/remove:d', `*${sid}`, '/grant:r', `*${sid}:(OI)(CI)F`],
      {
        stdio: 'ignore',
        windowsHide: true,
      },
    );
  } else {
    fs.chmodSync(dirPath, 0o700);
  }
}

export function denyWriteDirWin32(dirPath) {
  assert.equal(process.platform, 'win32');
  const sid = getCurrentWindowsUserSid();
  execFileSync(WIN_ICACLS, [dirPath, '/deny', `*${sid}:(WD,AD)`], {
    stdio: 'ignore',
    windowsHide: true,
  });
}

export function prepareShortRunRoot(baseDir, prefix = 'wl-') {
  const realBase = fs.realpathSync(baseDir);
  const candidate = path.join(realBase, 'run');
  const candidateSocket = path.join(candidate, 'admin.sock');
  if (candidateSocket.length < 96) {
    secureOwnerOnlyDir(candidate);
    return { runRoot: candidate, socketPath: candidateSocket, externalRunRoot: null };
  }
  const shortParent = fs.realpathSync(process.platform === 'darwin' ? '/tmp' : os.tmpdir());
  const externalRunRoot = fs.mkdtempSync(path.join(shortParent, prefix));
  secureOwnerOnlyDir(externalRunRoot);
  return {
    runRoot: externalRunRoot,
    socketPath: path.join(externalRunRoot, 'admin.sock'),
    externalRunRoot,
  };
}

export function getFreeTcpPort() {
  return new Promise((resolve, reject) => {
    const server = net.createServer();
    server.once('error', reject);
    server.listen(0, '127.0.0.1', () => {
      const { port } = server.address();
      server.close((error) => (error ? reject(error) : resolve(port)));
    });
  });
}

export async function waitForReadyLine(child, deadline, stderr) {
  return new Promise((resolve, reject) => {
    let buffer = '';
    const finish = (error, value) => {
      clearTimeout(timer);
      child.stdio[3].removeListener('data', onData);
      child.removeListener('error', onError);
      child.removeListener('exit', onExit);
      if (error) reject(error);
      else resolve(value);
    };
    const onData = (chunk) => {
      buffer += chunk;
      if (buffer.includes('\n')) finish(null, buffer.split('\n')[0].trim());
    };
    const onError = (error) => finish(error);
    const onExit = (code, signal) =>
      finish(new Error(`host exited before READY (${code}/${signal}): ${stderr()}`));
    const timer = setTimeout(
      () => finish(new Error(`managed ready deadline: ${stderr()}`)),
      Math.max(1, deadline - Date.now()),
    );
    child.stdio[3].setEncoding('utf8');
    child.stdio[3].on('data', onData);
    child.once('error', onError);
    child.once('exit', onExit);
    if (child.exitCode !== null || child.signalCode !== null) {
      onExit(child.exitCode, child.signalCode);
    }
  });
}

export async function unixAdminRequest(socketPath, target, body = undefined, method = undefined) {
  const actualMethod = method ?? (body !== undefined ? 'POST' : 'GET');
  const payload =
    body === undefined ? null : typeof body === 'string' ? body : JSON.stringify(body);
  const parseResponse = (status, text) => {
    let json;
    if (target !== '/metrics' && text.length > 0) {
      json = JSON.parse(text);
    }
    return {
      status,
      text,
      ...(json === undefined ? {} : { json }),
      body: json ?? null,
    };
  };
  const wrapError = (error) => {
    const failure = new Error(`admin ${actualMethod} ${target}: ${error.message}`, {
      cause: error,
    });
    if (error.code !== undefined) failure.code = error.code;
    failure.adminRequest = { method: actualMethod, target };
    return failure;
  };
  if (process.platform === 'win32') {
    // Do not pre-check fs.existsSync(socketPath): on Windows, Node's
    // fs.existsSync returns false for AF_UNIX reparse points
    // (IO_REPARSE_TAG_AF_UNIX). Let curl.exe --unix-socket connect directly.
    const args = [
      '--silent',
      '--show-error',
      '--max-time',
      '5',
      '--unix-socket',
      socketPath,
      '-X',
      actualMethod,
      '-w',
      '\n%{http_code}',
    ];
    if (payload !== null) {
      args.push('-H', 'Content-Type: application/json', '--data-binary', '@-');
    } else if (actualMethod === 'POST' || actualMethod === 'PUT' || actualMethod === 'PATCH') {
      args.push('-H', 'Content-Length: 0');
    }
    args.push(`http://localhost${target}`);
    return new Promise((resolve, reject) => {
      const child = execFile(
        WIN_CURL,
        args,
        { encoding: 'utf8', maxBuffer: 16 * 1024 * 1024, windowsHide: true },
        (error, stdout, stderr) => {
          if (error) {
            const detail = (stderr || error.message || '').trim();
            const wrapped = new Error(detail || 'curl --unix-socket failed', { cause: error });
            if (error.code === 7 || /connect|refused|socket/i.test(detail)) {
              wrapped.code = 'ECONNREFUSED';
            }
            reject(wrapError(wrapped));
            return;
          }
          const splitAt = stdout.lastIndexOf('\n');
          if (splitAt < 0) {
            reject(wrapError(new Error(`malformed curl response: ${stdout}`)));
            return;
          }
          const text = stdout.slice(0, splitAt);
          const status = Number(stdout.slice(splitAt + 1).trim());
          if (!Number.isInteger(status) || status <= 0) {
            reject(wrapError(new Error(`invalid HTTP status from curl: ${stdout}`)));
            return;
          }
          try {
            resolve(parseResponse(status, text));
          } catch (parseError) {
            reject(wrapError(parseError));
          }
        },
      );
      if (payload !== null) {
        child.stdin.end(payload);
      } else {
        child.stdin.end();
      }
    });
  }
  return new Promise((resolve, reject) => {
    const fail = (error) => reject(wrapError(error));
    const headers =
      payload !== null
        ? {
            'content-type': 'application/json',
            'content-length': Buffer.byteLength(payload),
          }
        : actualMethod === 'POST' || actualMethod === 'PUT' || actualMethod === 'PATCH'
          ? { 'content-length': 0 }
          : {};
    const request = http.request(
      {
        socketPath,
        path: target,
        method: actualMethod,
        headers,
      },
      (response) => {
        const chunks = [];
        response.on('data', (chunk) => chunks.push(chunk));
        response.once('error', fail);
        response.on('end', () => {
          try {
            const text = Buffer.concat(chunks).toString('utf8');
            resolve(parseResponse(response.statusCode, text));
          } catch (error) {
            fail(error);
          }
        });
      },
    );
    request.on('error', fail);
    request.end(payload ?? undefined);
    request.setTimeout(5000, () => request.destroy(new Error(`admin request deadline: ${target}`)));
  });
}

export async function waitForUnixAdminReady(child, socketPath, deadline, stderr) {
  for (;;) {
    assert.ok(
      Date.now() < deadline && child.exitCode === null && child.signalCode === null,
      `admin startup: ${stderr()}`,
    );
    if (process.platform === 'win32') {
      try {
        const response = await unixAdminRequest(socketPath, '/metrics');
        if (response.status >= 200 && response.status < 500) return;
      } catch (error) {
        if (!['ENOENT', 'ECONNREFUSED'].includes(error.code)) throw error;
      }
      await delay(Math.min(50, Math.max(0, deadline - Date.now())));
      continue;
    }
    try {
      await new Promise((resolve, reject) => {
        const socket = net.createConnection({ path: socketPath });
        let settled = false;
        const finish = (error) => {
          if (settled) return;
          settled = true;
          clearTimeout(timer);
          child.removeListener('exit', exited);
          child.removeListener('error', failed);
          socket.destroy();
          if (error) reject(error);
          else resolve();
        };
        const exited = () => finish(new Error(`admin startup: host exited: ${stderr()}`));
        const failed = (error) =>
          finish(new Error('admin startup: host spawn failed', { cause: error }));
        const timer = setTimeout(
          () => finish(new Error('admin listener startup deadline')),
          Math.max(1, deadline - Date.now()),
        );
        socket.once('connect', () => finish());
        socket.once('error', finish);
        child.once('exit', exited);
        child.once('error', failed);
        if (child.exitCode !== null || child.signalCode !== null) exited();
      });
      return;
    } catch (error) {
      if (!['ENOENT', 'ECONNREFUSED'].includes(error.code)) throw error;
      await delay(Math.min(25, Math.max(0, deadline - Date.now())));
    }
  }
}

export function listChildPids(parentPid) {
  assert.ok(Number.isInteger(parentPid) && parentPid > 0, `invalid parent PID: ${parentPid}`);
  if (process.platform === 'linux') {
    const pids = new Set();
    let tasks;
    try {
      tasks = fs.readdirSync(`/proc/${parentPid}/task`);
    } catch (error) {
      if (['ENOENT', 'ESRCH'].includes(error.code)) return [];
      throw error;
    }
    for (const task of tasks) {
      try {
        for (const value of fs
          .readFileSync(`/proc/${parentPid}/task/${task}/children`, 'utf8')
          .trim()
          .split(/\s+/)) {
          if (value) pids.add(Number(value));
        }
      } catch (error) {
        if (error.code !== 'ENOENT') throw error;
      }
    }
    return [...pids].filter((pid) => {
      try {
        const stat = fs.readFileSync(`/proc/${pid}/stat`, 'utf8');
        return Number(stat.slice(stat.lastIndexOf(')') + 2).split(' ')[1]) === parentPid;
      } catch (error) {
        if (['ENOENT', 'ESRCH'].includes(error.code)) return false;
        throw error;
      }
    });
  }
  if (process.platform === 'darwin') {
    const out = execFileSync('ps', ['-axo', 'pid=,ppid='], {
      encoding: 'utf8',
      stdio: ['ignore', 'pipe', 'ignore'],
    });
    const result = [];
    for (const line of out.split('\n')) {
      const match = /^\s*(\d+)\s+(\d+)\s*$/.exec(line);
      if (match && Number(match[2]) === parentPid) {
        result.push(Number(match[1]));
      }
    }
    return result;
  }
  if (process.platform === 'win32') {
    // Windows reuses PIDs aggressively without clearing ParentProcessId on
    // still-running processes spawned by an earlier process that held the same
    // PID, and may attach an OS conhost.exe helper as a child. Filter by
    // CreationDate >= parent.CreationDate (matching the kernel's unique
    // (PID, start-time) process identity) and exclude conhost.exe.
    const command =
      `$p = Get-CimInstance Win32_Process -Filter "ProcessId=${parentPid}"; ` +
      `if ($p -and $p.CreationDate -ne $null) { ` +
      `Get-CimInstance Win32_Process -Filter "ParentProcessId=${parentPid}" | ` +
      `Where-Object { $_.CreationDate -ne $null -and $_.CreationDate -ge $p.CreationDate -and $_.Name -ne 'conhost.exe' } | ` +
      `ForEach-Object { $_.ProcessId } ` +
      `}`;
    const out = execFileSync(
      WIN_POWERSHELL,
      ['-NoProfile', '-NonInteractive', '-Command', command],
      { encoding: 'utf8', windowsHide: true, stdio: ['ignore', 'pipe', 'ignore'] },
    );
    return out
      .split(/\r?\n/)
      .map((line) => Number(line.trim()))
      .filter((pid) => Number.isInteger(pid) && pid > 0);
  }
  return [];
}

export function killOwnedChild(parentPid, childPid) {
  assert.ok(
    childPid > 1 && listChildPids(parentPid).includes(childPid),
    `only a direct child of host ${parentPid} may be killed (got ${childPid})`,
  );
  if (process.platform === 'linux') {
    const text = fs.readFileSync(`/proc/${childPid}/stat`, 'utf8');
    const stat = text.slice(text.lastIndexOf(')') + 2).split(' ');
    assert.equal(Number(stat[1]), parentPid, 'worker parent belongs to this host');
  }
  process.kill(childPid, 'SIGKILL');
}

export function isProcessAlive(pid) {
  try {
    process.kill(pid, 0);
    return true;
  } catch (error) {
    if (error.code === 'EPERM') return true;
    if (error.code === 'ESRCH') return false;
    throw error;
  }
}

export function snapshotHostProcess(hostPid) {
  assert.ok(Number.isInteger(hostPid) && hostPid > 0, `invalid host PID: ${hostPid}`);
  if (process.platform === 'linux') {
    const base = `/proc/${hostPid}`;
    const status = fs.readFileSync(`${base}/status`, 'utf8');
    const rssKiB = Number(/^VmRSS:\s+(\d+) kB$/m.exec(status)?.[1]);
    const vmKiB = Number(/^VmSize:\s+(\d+) kB$/m.exec(status)?.[1]);
    assert.ok(rssKiB > 0 && vmKiB > 0, 'host /proc status parses');
    return {
      rssKiB,
      vmKiB,
      threads: fs.readdirSync(`${base}/task`).length,
      descriptors: fs.readdirSync(`${base}/fd`).length,
    };
  }
  if (process.platform === 'darwin') {
    const memOut = execFileSync('ps', ['-o', 'rss=,vsz=', '-p', String(hostPid)], {
      encoding: 'utf8',
      stdio: ['ignore', 'pipe', 'ignore'],
    }).trim();
    const parts = memOut.split(/\s+/);
    const rssKiB = Number(parts[0]);
    const vmKiB = Number(parts[1]);
    assert.ok(rssKiB > 0 && vmKiB > 0, `macOS ps status parses: ${memOut}`);
    const threadOut = execFileSync('ps', ['-M', '-p', String(hostPid)], {
      encoding: 'utf8',
      stdio: ['ignore', 'pipe', 'ignore'],
    });
    const threads = Math.max(1, threadOut.trim().split('\n').length - 1);
    let descriptors = 0;
    try {
      const lsofOut = execFileSync('lsof', ['-n', '-P', '-p', String(hostPid), '-Fn'], {
        encoding: 'utf8',
        stdio: ['ignore', 'pipe', 'ignore'],
      });
      descriptors = lsofOut.split('\n').filter((line) => line.startsWith('f')).length;
    } catch {
      descriptors = 0;
    }
    return { rssKiB, vmKiB, threads, descriptors };
  }
  if (process.platform === 'win32') {
    const command = `$p = Get-Process -Id ${hostPid} -ErrorAction Stop; Write-Output ([string][int64]($p.WorkingSet64/1024) + ' ' + [string][int64]($p.PrivateMemorySize64/1024) + ' ' + $p.Threads.Count + ' ' + $p.HandleCount)`;
    const out = execFileSync(
      WIN_POWERSHELL,
      ['-NoProfile', '-NonInteractive', '-Command', command],
      { encoding: 'utf8', windowsHide: true, stdio: ['ignore', 'pipe', 'ignore'] },
    ).trim();
    const [rssKiB, vmKiB, threads, descriptors] = out.split(/\s+/).map(Number);
    assert.ok(rssKiB > 0 && vmKiB > 0 && threads > 0, `Windows Get-Process parses: ${out}`);
    return { rssKiB, vmKiB, threads, descriptors };
  }
  throw new Error(`Unsupported platform for snapshotHostProcess: ${process.platform}`);
}
