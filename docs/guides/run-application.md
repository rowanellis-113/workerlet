# Getting started

Run one app at `127.0.0.1:8080` with the [v0.7.3 candidate](build-from-source.md#build-the-v073-candidate)
or [published SDK](install-packages.md). The example needs two files.
Check `workerlet --version` and `workerlet-core --version` before starting.
Use executables from the same build.

For several apps on one listener, use [managed mode](deploy-managed.md).
For local debugging, use the [Docker image](#debug-with-chrome-devtools-ghcriorowanellis-113workerlet).

## Create the handler

Save the following as UTF-8 `bundle.mjs` in a directory you own. In WSL,
prefer your Linux home directory. A Windows mount may report a different owner.

```js
export default {
  fetch(request, env) {
    return Response.json({
      message: 'hello from workerlet',
      path: new URL(request.url).pathname,
      env: env.APP_ENV ?? 'local',
    });
  },
};
```

The Host calls `fetch(request, env, ctx)`. This example uses only the first
two arguments. Use `ctx.waitUntil()` for [background work](../../examples/module-worker/README.md).
If your app imports npm packages, [bundle them first](../reference/frameworks/README.md).

## Run the local Host

Save `workerlet.json` beside `bundle.mjs`.

```json
{
  "apiVersion": "workerlet/app-v4"
}
```

Add the directory containing the matching `workerlet` and `workerlet-core`
binaries to `PATH`. The Host looks for `workerlet-core` beside its own
executable. Run this command from the directory with `workerlet.json`
and `bundle.mjs`.

```sh
workerlet --app-dir . --listen 127.0.0.1:8080 --ready-fd 1
```

After the Host prints a `workerlet-ready-v1` record, request the application root in a second terminal:

```sh
curl http://127.0.0.1:8080/
```

Use `curl.exe` in Windows PowerShell. Expect `{"message":"hello from workerlet","path":"/","env":"local"}`. Stop the Host with Ctrl+C.

## Configure the app and Host

Keep `workerlet.json` beside the bundle. For a local timeout, add
`"request": {"timeout": "5s"}` to that manifest. To restrict what an app can
request, supply a separate Host policy with `--host-config`.

[Run the two-file configuration example](configure-application.md#run-the-example)
or [deploy a versioned app](deploy-managed.md).

## Enable the strict sandbox

Stop the previous Host, then run this command from the application directory on Linux, macOS or Windows.

```sh
workerlet --app-dir . --listen 127.0.0.1:8080 --strict-sandbox on --ready-fd 1
```

The local Host defaults to strict mode off. With strict mode on, startup
requires the [sandbox features for your OS](../reference/platform-support.md#strict-sandbox).
Once the Host reports ready, repeat the request above. If startup fails,
check the platform prerequisites and the Host and worker versions.

For a bundle that imports `node:buffer` or `node:stream`, add
`--compat-flag nodejs_compat` or set the [app flag](use-nodejs-compat.md#choose-the-flags).
The same sandbox and permission rules apply. For Brotli or Zstandard,
use [v0.7.3 with `nodejs_compat`](use-nodejs-compat.md#stream-a-brotli-response).

The managed Host always runs strict workers on Linux, macOS and Windows.
For untrusted multi-tenant production workloads, use
[Linux namespaces and delegated cgroups](../reference/security/linux-sandbox.md).
The Docker debugger below disables strict mode. Use it only with trusted code.

## Debug with Chrome DevTools (`ghcr.io/rowanellis-113/workerlet`)

The published SDK has the inspector disabled. To debug v0.7.3, [build
with CDP](build-from-source.md#optional-single-worker-cdp-debugger).
The commands below use the published v0.7.2 image. Stop the previous Host
and start Docker from your app directory. Publish both ports on loopback.

Create the dedicated `workerlet-dev` network once. Skip the first command
if you already created it.

**Bash on Linux, macOS or WSL**

```bash
docker network create workerlet-dev
docker run --rm -it --network workerlet-dev -u "$(id -u):$(id -g)" \
  -e WORKERLET_CONTAINER_INSPECT_BRIDGE=1 \
  -p 127.0.0.1:8080:8080 -p 127.0.0.1:9229:9229 \
  -v "$PWD:/app:ro" ghcr.io/rowanellis-113/workerlet:v0.7.2 \
  --app-dir /app --listen 0.0.0.0:8080 --strict-sandbox off --inspect-brk on
```

**Windows PowerShell with Docker Desktop in Linux container mode**

```powershell
docker network create workerlet-dev
docker run --rm -it --network workerlet-dev `
    -e WORKERLET_CONTAINER_INSPECT_BRIDGE=1 `
    -p 127.0.0.1:8080:8080 -p 127.0.0.1:9229:9229 `
    -v "${PWD}:/app:ro" ghcr.io/rowanellis-113/workerlet:v0.7.2 `
    --app-dir /app --listen 0.0.0.0:8080 --strict-sandbox off --inspect-brk on
```

Then open `chrome://inspect` in Chrome/Edge and attach to `127.0.0.1:9229`.
On Linux with `--network=host`, omit `WORKERLET_CONTAINER_INSPECT_BRIDGE` so
`workerlet` stays strictly loopback-only with no relay. When opting in to
`WORKERLET_CONTAINER_INSPECT_BRIDGE=1`, isolate the container on a dedicated bridge
without untrusted peer containers and bind port `9229` strictly to `127.0.0.1`
on the host; see
[Single-Worker Developer CDP Debugger](../design/debugger/single-worker-cdp.md)
for all `--inspect*` flags and Binding target options.

## Troubleshooting

| Symptom | Check |
| --- | --- |
| `/apiVersion` | Check the [version for each file](configure-application.md). App manifests use `workerlet/app-v4`. |
| `missing --...` | In managed mode, supply both `--host-config` and `--worker`. Use `--data-dir` if the policy omits storage paths. |
| `--ready-fd is not an open descriptor` | The chosen descriptor must be inherited and open. The interactive example uses stdout, descriptor 1. |
| Listener bind failure | Confirm the address is loopback and the port is free; stop only processes you own. |
| Import or outbound Fetch denied | Add the narrow request to `workerlet.json`; do not broaden policy or disable security checks to hide a failure. |
| Symbolic link or reparse point | Pass the real directory to `--app-dir`. Place regular files directly in it for `workerlet.json` and the bundle. Use regular files for Host configuration and local secrets as well. |
| Must be owned by the current user or root | On Linux and macOS, check the owner of the application directory and files. For a container bind mount, match the container user to the file owner on the host. |
| Strict sandbox unavailable | Check [native controls](../reference/platform-support.md#strict-sandbox) and use a matching Host and worker. Keep strict mode enabled for any deployment that requires isolation. |
| Bytecode compatibility rejection | Use artifacts and compiler from the matching build; do not bypass identity checks. |

## Next Steps

- [Set permissions and timeouts](configure-application.md) or [roll out a new version](deploy-managed.md#roll-back-and-restart).
- [Use Node.js modules](use-nodejs-compat.md) or [bundle a framework app](../reference/frameworks/README.md).
- Try [background tasks](../../examples/module-worker/README.md), [Bindings](use-binding-rpc-v2.md) or [WebSockets](use-websockets.md).
- [Embed the runtime in C/C++](../reference/embedding-api.md).
