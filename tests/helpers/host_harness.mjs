import { execFileSync, spawn } from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
import os from 'node:os';
import path from 'node:path';

export function parseArgs(argv = process.argv) {
  const out = { host: '', worker: '' };
  for (let i = 2; i + 1 < argv.length; i += 2) {
    const key = argv[i];
    const value = argv[i + 1];
    if (key === '--host') {
      out.host = value;
    } else if (key === '--worker') {
      out.worker = value;
    } else {
      throw new Error(`Unknown flag: ${key}`);
    }
  }
  if (!out.host || !out.worker) {
    throw new Error('--host and --worker are required');
  }
  return out;
}

export function httpGet(port, reqPath, { headers = {} } = {}) {
  return new Promise((resolve, reject) => {
    http
      .get({ host: '127.0.0.1', port, path: reqPath, headers, agent: false }, (res) => {
        const chunks = [];
        res.on('data', (chunk) => chunks.push(chunk));
        res.on('end', () => {
          resolve({
            status: res.statusCode,
            headers: res.headers,
            body: Buffer.concat(chunks).toString('utf8'),
          });
        });
      })
      .on('error', reject);
  });
}

export async function httpGetJson(port, reqPath, options) {
  const res = await httpGet(port, reqPath, options);
  return {
    status: res.status,
    headers: res.headers,
    body: JSON.parse(res.body),
  };
}

export function startHost(hostBin, workerBin, appDir, extraArgs = [], { timeoutMs = 15000 } = {}) {
  return new Promise((resolve, reject) => {
    const child = spawn(
      hostBin,
      [
        '--app-dir',
        appDir,
        '--worker',
        workerBin,
        '--listen',
        '127.0.0.1:0',
        '--ready-fd',
        '1',
        ...extraArgs,
      ],
      { stdio: ['ignore', 'pipe', 'pipe'] },
    );
    let readyPort = 0;
    let stderr = '';
    let stdoutBuf = '';
    const timer = setTimeout(() => {
      try {
        child.kill('SIGKILL');
      } catch {}
      reject(new Error(`Timed out waiting for workerlet ready: ${stderr}`));
    }, timeoutMs);

    child.stdout.on('data', (chunk) => {
      stdoutBuf += chunk.toString('utf8');
      const lines = stdoutBuf.split('\n');
      stdoutBuf = lines.pop() ?? '';
      for (const line of lines) {
        const trimmed = line.trim();
        if (!trimmed) {
          continue;
        }
        try {
          const parsed = JSON.parse(trimmed);
          if (parsed && parsed.port) {
            readyPort = parsed.port;
            clearTimeout(timer);
            resolve({
              child,
              port: readyPort,
              getStderr: () => stderr,
              stop: () => stopHost(child),
            });
            return;
          }
        } catch {}
      }
    });

    child.stderr.on('data', (chunk) => {
      stderr += chunk.toString('utf8');
    });

    child.on('error', (err) => {
      if (!readyPort) {
        clearTimeout(timer);
        reject(err);
      }
    });

    child.on('exit', (code, signal) => {
      if (!readyPort) {
        clearTimeout(timer);
        reject(new Error(`host exited early (code=${code}, signal=${signal}): ${stderr}`));
      }
    });
  });
}

export function startSingleWorkerHost(hostBin, workerBin, appDir, extraArgs = [], options) {
  return startHost(hostBin, workerBin, appDir, ['--workers', '1', ...extraArgs], options);
}

export function stopHost(child, { killTimeoutMs = 4000 } = {}) {
  return new Promise((resolve) => {
    if (!child || child.exitCode !== null || child.signalCode !== null) {
      child?.stdout?.destroy();
      child?.stderr?.destroy();
      resolve();
      return;
    }
    const finish = () => {
      clearTimeout(killTimer);
      child.stdout?.destroy();
      child.stderr?.destroy();
      resolve();
    };
    const killTimer = setTimeout(() => {
      if (child.exitCode === null && child.signalCode === null) {
        try {
          child.kill('SIGKILL');
        } catch {}
      }
      finish();
    }, killTimeoutMs);
    child.once('exit', finish);
    try {
      child.kill('SIGTERM');
    } catch {
      finish();
    }
  });
}

export function listenLoopbackServer(handler) {
  const server = http.createServer(handler);
  return new Promise((resolve, reject) => {
    server.once('error', reject);
    server.listen(0, '127.0.0.1', () => {
      resolve({
        server,
        port: server.address().port,
        close: () => new Promise((done) => server.close(() => done())),
      });
    });
  });
}

let cachedWindowsUserSid = null;

function resolveWindowsSystem32Tool(toolName) {
  const sysRoot = process.env.SystemRoot || 'C:\\Windows';
  const candidate = path.join(sysRoot, 'System32', toolName);
  return fs.existsSync(candidate) ? candidate : toolName;
}

function getWindowsUserSid() {
  if (cachedWindowsUserSid) {
    return cachedWindowsUserSid;
  }
  const out = execFileSync(
    resolveWindowsSystem32Tool('whoami.exe'),
    ['/user', '/fo', 'csv', '/nh'],
    { encoding: 'utf8', stdio: ['ignore', 'pipe', 'pipe'], windowsHide: true },
  );
  const match = out.match(/"(S-1-[^"]+)"/);
  if (!match) {
    throw new Error(`cannot parse current user SID from whoami output: ${out}`);
  }
  cachedWindowsUserSid = match[1];
  return cachedWindowsUserSid;
}

export function secureOwnerOnlyDir(dirPath) {
  fs.mkdirSync(dirPath, { recursive: true });
  if (process.platform === 'win32') {
    const sid = getWindowsUserSid();
    execFileSync(
      resolveWindowsSystem32Tool('icacls.exe'),
      [
        dirPath,
        '/inheritance:r',
        '/grant:r',
        '*S-1-5-18:(OI)(CI)F',
        '*S-1-5-32-544:(OI)(CI)F',
        `*${sid}:(OI)(CI)F`,
      ],
      { stdio: 'pipe', windowsHide: true },
    );
  } else {
    fs.chmodSync(dirPath, 0o700);
  }
}

export function secureOwnerOnlyFile(filePath, content) {
  if (Buffer.isBuffer(content) || content instanceof Uint8Array) {
    fs.writeFileSync(filePath, content);
  } else {
    fs.writeFileSync(filePath, content, 'utf8');
  }
  if (process.platform === 'win32') {
    const sid = getWindowsUserSid();
    execFileSync(
      resolveWindowsSystem32Tool('icacls.exe'),
      [filePath, '/inheritance:r', '/grant:r', '*S-1-5-18:F', '*S-1-5-32-544:F', `*${sid}:F`],
      { stdio: 'pipe', windowsHide: true },
    );
  } else {
    fs.chmodSync(filePath, 0o600);
  }
}

export function pathExistsNoFollow(targetPath) {
  try {
    return fs.readdirSync(path.dirname(targetPath)).includes(path.basename(targetPath));
  } catch {
    return false;
  }
}

export function makeShortTempDir(prefix = 'wl-') {
  const baseTmp = fs.realpathSync(os.tmpdir());
  // Keep AF_UNIX sun_path comfortably under macOS (103 B) and Windows (107 B) caps.
  let parent = baseTmp;
  if (Buffer.byteLength(path.join(parent, `${prefix}123456`, 'run', 'admin.sock')) > 96) {
    if (process.platform === 'win32') {
      const shortRoot = path.join(path.parse(baseTmp).root, 'Temp');
      try {
        fs.mkdirSync(shortRoot, { recursive: true });
        parent = shortRoot;
      } catch {
        // Fall back to baseTmp if root Temp is not writable.
      }
    } else {
      parent = '/tmp';
    }
  }
  const dir = fs.mkdtempSync(path.join(parent, prefix));
  secureOwnerOnlyDir(dir);
  return dir;
}

export function adminUnixRequest(socketPath, method, reqPath, bodyObj = null, timeoutMs = 15000) {
  if (process.platform === 'win32') {
    // Node.js libuv treats socketPath on Windows as a Named Pipe, not Winsock
    // AF_UNIX. Windows 10/11 ships System32\curl.exe with native Winsock --unix-socket.
    const maxTimeSec = Math.max(1, Math.ceil(timeoutMs / 1000));
    const curlArgs = [
      '--silent',
      '--show-error',
      '--max-time',
      String(maxTimeSec),
      '--unix-socket',
      socketPath,
      '-X',
      method,
      '-w',
      '\n%{http_code}',
    ];
    let payload = null;
    if (bodyObj !== null && bodyObj !== undefined) {
      curlArgs.push('-H', 'Content-Type: application/json', '--data-binary', '@-');
      payload = JSON.stringify(bodyObj);
    }
    curlArgs.push(`http://local${reqPath}`);
    const curlBin = resolveWindowsSystem32Tool('curl.exe');
    return new Promise((resolve, reject) => {
      const child = spawn(curlBin, curlArgs, {
        stdio: [payload !== null ? 'pipe' : 'ignore', 'pipe', 'pipe'],
        windowsHide: true,
      });
      const outChunks = [];
      const errChunks = [];
      let settled = false;
      const timer = setTimeout(() => {
        if (settled) return;
        settled = true;
        try {
          child.kill('SIGKILL');
        } catch {}
        reject(new Error(`adminUnixRequest(${method} ${reqPath}) timed out after ${timeoutMs}ms`));
      }, timeoutMs);
      child.stdout.on('data', (chunk) => outChunks.push(chunk));
      child.stderr.on('data', (chunk) => errChunks.push(chunk));
      child.on('error', (err) => {
        if (settled) return;
        settled = true;
        clearTimeout(timer);
        reject(err);
      });
      child.on('close', (code) => {
        if (settled) return;
        settled = true;
        clearTimeout(timer);
        const out = Buffer.concat(outChunks).toString('utf8');
        const errText = Buffer.concat(errChunks).toString('utf8').trim();
        if (code !== 0) {
          reject(
            new Error(
              `curl --unix-socket failed (code=${code}) for ${method} ${reqPath}: ${errText || out}`,
            ),
          );
          return;
        }
        const lastNl = out.lastIndexOf('\n');
        const text = lastNl >= 0 ? out.slice(0, lastNl) : '';
        const status = Number.parseInt(lastNl >= 0 ? out.slice(lastNl + 1).trim() : out.trim(), 10);
        let json = null;
        try {
          json = text ? JSON.parse(text) : null;
        } catch {
          // non-JSON response (e.g. /metrics)
        }
        resolve({ status, text, json, body: json });
      });
      if (payload !== null) {
        child.stdin.end(payload, 'utf8');
      }
    });
  }
  return new Promise((resolve, reject) => {
    const headers = { Host: 'local' };
    let payload = null;
    if (bodyObj !== null && bodyObj !== undefined) {
      payload = Buffer.from(JSON.stringify(bodyObj), 'utf8');
      headers['Content-Type'] = 'application/json';
      headers['Content-Length'] = String(payload.length);
    }
    const req = http.request({ socketPath, method, path: reqPath, headers }, (res) => {
      const chunks = [];
      res.on('data', (chunk) => chunks.push(chunk));
      res.on('end', () => {
        const text = Buffer.concat(chunks).toString('utf8');
        let json = null;
        try {
          json = text ? JSON.parse(text) : null;
        } catch {
          // non-JSON response (e.g. /metrics)
        }
        resolve({ status: res.statusCode, text, json, body: json });
      });
    });
    req.setTimeout(timeoutMs, () => {
      req.destroy(
        new Error(`adminUnixRequest(${method} ${reqPath}) timed out after ${timeoutMs}ms`),
      );
    });
    req.on('error', reject);
    if (payload !== null) {
      req.write(payload);
    }
    req.end();
  });
}

export async function waitForAdminSocket(
  socketPath,
  { child = null, getStderr = null, timeoutMs = 15000 } = {},
) {
  const deadline = Date.now() + timeoutMs;
  let lastErr = '';
  while (Date.now() < deadline) {
    if (child && (child.exitCode !== null || child.signalCode !== null)) {
      const stderr = getStderr ? getStderr() : '';
      throw new Error(
        `managed host exited (code=${child.exitCode}, signal=${child.signalCode}): ${stderr}`,
      );
    }
    if (pathExistsNoFollow(socketPath)) {
      try {
        const remaining = Math.max(500, Math.min(2000, deadline - Date.now()));
        const res = await adminUnixRequest(socketPath, 'GET', '/v1/status', null, remaining);
        if (Number.isFinite(res.status) && res.status >= 100) {
          return;
        }
      } catch (err) {
        lastErr = err?.message || String(err);
      }
    }
    await new Promise((r) => setTimeout(r, 50));
  }
  const stderr = getStderr ? getStderr() : '';
  throw new Error(
    `admin socket timeout (${socketPath})${lastErr ? ` lastErr=${lastErr}` : ''}: ${stderr}`,
  );
}
