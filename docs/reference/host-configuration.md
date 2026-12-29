# Host and application configuration

[Run one app locally](../guides/configure-application.md#run-the-example) or
[deploy multiple versions](../guides/deploy-managed.md). Both modes run
Module Workers on Linux, macOS and Windows.

| File | `apiVersion` | Purpose |
| --- | --- | --- |
| `host.json` | `workerlet/host-v3` | Public listener, limits and the operator's permission policy |
| `workerlet.json` | `workerlet/app-v4` | Entry point, resources and permissions requested by one app |
| `manifest.json` | `workerlet/binding-v2` | Sandbox profiles and maximum grants for a trusted package |

Use the exact version for each file. A diagnostic at `/apiVersion` means
the file does not match the required schema. A Binding always loads
`index.js`. Its manifest rejects an `entry` field.

## Host modes

| | Local development | Managed service |
| --- | --- | --- |
| Platforms | Linux, macOS, Windows | Linux, macOS, Windows |
| Start | `workerlet --app-dir ./app` | `workerlet --mode managed` with [startup options](#startup-and-operations) |
| App location | One directory with `workerlet.json` and a bundle | `paths.applications/<app>/<version>/` |
| Host policy | Optional `--host-config` with one listener | Required, with one listener. Enforced on deploy and recovery. |
| Route to the sample app | `/ping` with `single` | `/@workerlet/orders/ping` with `path` |
| Strict workers | Enable with `--strict-sandbox on` | Always enabled |
| Change a version | Restart the local Host | Deploy through the Admin socket |
| Readiness &amp; stop hooks | `--ready-fd`, `--stop-fd` | `--ready-fd`, `--stop-fd`, `SIGTERM`/`SIGINT` or Windows console control events |

### Local options

The Host looks for `workerlet-core` beside its own executable. Run
`workerlet --help` for the complete list.

| Option | When to use it |
| --- | --- |
| `--listen 127.0.0.1:8080` | Set the local address or override the configured listener. |
| `--app orders` | Give the app a local ID. The default is `local`. |
| `--host-config ./host.json` | Apply permissions, defaults and limits. Use [the local template](../../examples/configuration/host.json). |
| `--workers 2` | Run a fixed pool within the Host ceiling. |
| `--secrets-dir ./secrets` and `--bindings-dir ./bindings` | Supply local secret files and installed Binding packages. |
| `--strict-sandbox on` | Enable [native worker restrictions](platform-support.md#strict-sandbox) on Linux, macOS or Windows. A local Host file alone does not turn them on. |
| `--compat-flag nodejs_compat` | Add an app compatibility flag. Repeat for `service_worker_syntax`. Host limits still apply. |
| `--inspect on` | Attach a [debugger](../design/debugger/single-worker-cdp.md) to one worker in a debugger build. |
| `--ready-fd 1` | Print the startup record to stdout. |

### Local bytecode compilation

Use `--artifact-mode source` to run source directly. With no active signed
bytecode and no inspector, `--artifact-mode auto` can precompile a bundle
once for the pool. The default selects this optimization for multiple
workers and sources from 4 KiB through 16 MiB. The Host runs an isolated
compiler with a 10-second deadline and shares a read-only mapping across
workers. See [bytecode selection](../guides/configure-application.md#trusted-bytecode-selection-and-artifactjson)
for signing, `--bytecode-version` and the managed Host cache.

| Local strict setting | Linux app worker | Linux compiler |
| --- | --- | --- |
| Omitted | Off | Strict |
| `--strict-sandbox on` | Strict | Strict |
| `--strict-sandbox off` | Off | Best-effort Landlock and seccomp. Resource limits and descriptor cleanup still apply. |

macOS and Windows require strict isolation for local precompilation.
If compilation or source mapping fails, the Host loads the original
source. Look for a `startup` warning with `result=fallback` and
`stage=bytecode_compile` or `stage=source_mapping`.

## host.json

The [managed template](../../examples/configuration/host-managed.json)
uses the same policy on all three platforms. It serves up to eight workers
across all apps, with at most four per app. A request gets three seconds
unless the app asks for another timeout within the ten-second maximum.

Use `--data-dir` with this file. The [local template](../../examples/configuration/host.json)
needs only `--app-dir` and `--host-config`.

```json
{
  "apiVersion": "workerlet/host-v3",
  "listeners": [
    {
      "name": "public",
      "tcp": "127.0.0.1:8080",
      "routing": {
        "mode": "path"
      }
    }
  ],
  "isolation": {
    "mode": "strict",
    "required": ["platform-strict", "fs-isolation", "syscall-filter"]
  },
  "capacity": {
    "workersTotal": 8
  },
  "permissions": {
    "environmentNames": ["APP_ENV"]
  },
  "defaults": {
    "worker": {
      "memoryMax": "64MiB"
    },
    "request": {
      "timeout": "3s"
    }
  },
  "maximums": {
    "worker": {
      "memoryMax": "128MiB",
      "jsHeap": "64MiB"
    },
    "request": {
      "timeout": "10s"
    },
    "pool": {
      "workers": 4
    },
    "compatibility": {
      "allowedFlags": ["nodejs_compat"]
    }
  }
}
```

### Storage and the Admin socket

In managed mode, pass an absolute, private directory to `--data-dir` or
specify the four required paths in `host.json`. The Host resolves each path
independently. Explicit values take precedence. In local mode omit these
paths and use local CLI options.

| Setting | With `--data-dir ROOT` and no explicit value | Who prepares it |
| --- | --- | --- |
| `paths.applications` | `ROOT/applications` | Create at least one `<app>/` directory before startup. |
| `paths.state` | `ROOT/state` | The Host creates it. Preserve it across restarts. |
| `paths.secrets` | `ROOT/secrets/{application}` | The Host creates the parent. The operator installs each app's secrets. |
| `admin.unix` | `ROOT/run/admin.sock` | The Host prepares `run` and binds the socket. |
| `paths.bindings` | Disabled | The operator must set an absolute registry path to enable Bindings. |
| `trustedBytecodeKeys` | No keys | A bare filename such as `release.pub` resolves inside `ROOT/keys/`. The operator supplies the directory and file. |

The Host discovers app IDs at startup. Restart it after adding a new ID.
You can add and deploy versions under an existing `<app>/` without restarting.

The full `admin.unix` path can use up to 103 bytes on macOS or 107 bytes on
Linux and Windows. Shorten `--data-dir` or set a shorter socket path if needed.

Use canonical absolute file paths for trusted keys in local mode and in
managed mode without `--data-dir`.
An explicit secrets path must end in `/{application}` or `\{application}`.
Use absolute drive paths on Windows. UNC shares, device paths and drive-relative
paths are rejected. For explicit layouts, see the
[macOS](../../examples/configuration/host-managed-macos.json) and
[Windows](../../examples/configuration/host-managed-windows.json) examples.

### Isolation

Use `isolation.required` for requirements that apply everywhere. Put
OS-specific controls in `isolation.linux`, `isolation.macos` or
`isolation.windows`. The Host validates every block. Only the active OS
contributes its settings to the effective policy and its digest.

| Field | Accepted values |
| --- | --- |
| `isolation.required` | `platform-strict`, `fs-isolation`, `syscall-filter`, `process-containment` and any mechanism listed below |
| `isolation.linux.required` | `rlimits`, `no_new_privs`, `seccomp`, `landlock`, `cgroup_v2`, `user_namespace`, `mount_namespace`, `ipc_namespace`, `uts_namespace` |
| `isolation.macos.required` | `rlimits`, `no_new_privs`, `seatbelt` |
| `isolation.windows.required` | `job_object`, `restricted_token`, `mitigations` |

A top-level `landlock` requirement prevents startup on macOS and Windows.
Use `fs-isolation` to select each OS's [native controls](platform-support.md#managed-deployments).

This managed Host example requires strict workers everywhere. On Linux,
delegate the cgroup directory to the Host account before starting it.

```json
{
  "isolation": {
    "mode": "strict",
    "required": ["platform-strict"],
    "linux": {
      "required": ["cgroup_v2"],
      "cgroupRoot": "/sys/fs/cgroup/workerlet"
    },
    "macos": {
      "required": ["seatbelt"]
    },
    "windows": {
      "required": ["restricted_token", "job_object"]
    }
  }
}
```

On Linux, setting `isolation.linux.cgroupRoot` enables `cgroup_v2`.
Requiring `cgroup_v2` explicitly also requires a root. Use an absolute
POSIX path even when validating the file on Windows.

**Local Linux development.** Omit both `cgroupRoot` and `cgroup_v2` from
the policy passed to `--host-config` with `--strict-sandbox on`. Only the
managed Host creates a cgroup for each worker. A local worker cannot start
with this requirement.

### How Host settings affect an app

| Change | Edit in `host.json` | Check in `workerlet.json` |
| --- | --- | --- |
| Serve another address | `listeners[].tcp`, `publicOrigin` and `routing` | No app change |
| Allow access to a resource | `permissions` | Request the matching grant under `permissions` |
| Set a worker budget | `defaults.worker` and `maximums.worker` | `worker.jsHeap` must fit the effective `worker.memoryMax` |
| Limit work after a response | `maximums.request.tailTimeout` | `request.tailTimeout` ranges from 0 to 30s |
| Enable Node.js or fetch events | `defaults.compatibility.flags` and `maximums.compatibility.allowedFlags` | Set `compatibility.flags` explicitly or use `[]` to opt out |
| Disable dynamic code | `permissions.engine.deny` | App denials add restrictions. A Host Wasm denial also applies to Bindings. |

The Host rejects a default or app value above a maximum. A heap limit alone
does not set the OS memory budget. See the [field reference](../design/host/config-v2-schema.md#section-4)
for machine capacity, tenant budgets and [per-field defaults](../design/host/config-v2-schema.md#section-2).

When [sizing a pool](../design/host/elastic-pools.md#size-a-pool), count
every live worker across all apps. The [independent app test](benchmarks.md#independent-application-density)
includes the Host and runs one worker per app. If your apps use more
workers, measure that layout under your own traffic.

## workerlet.json

Every app needs a manifest. Save this as `workerlet.json` beside `bundle.mjs`.

```json
{
  "apiVersion": "workerlet/app-v4"
}
```

The Host calls `fetch(request, env, ctx)`. The frozen `env` holds
declared values and Binding facades. Use `ctx.waitUntil()` to register
work that can finish after the response.

The [managed example](../../examples/configuration/host-managed.json) allows
`nodejs_compat`. Each app must still opt in because the example sets no
default flags. An app can omit the flag and keep Web timer semantics on
the same Host.

- [Write the manifest and match Host permissions](../guides/configure-application.md#match-permissions).
- [Set worker, request and pool limits](../guides/configure-application.md#resource-limits-timeouts-and-queues).
- [Choose Node.js and fetch listener flags](../guides/use-nodejs-compat.md#choose-the-flags).
- [Install a Binding and name it on `env`](../guides/configure-application.md#trusted-bindings-bindingsid).

## Secret files

An app reference such as `{"valueFrom":"db-url"}` reads one file in the
app's private secrets directory. For `orders` under `--data-dir /srv/workerlet`,
install the file as the Host account on Linux.

```sh
install -d -m 0700 /srv/workerlet/secrets/orders
install -m 0600 /path/to/private/db-url /srv/workerlet/secrets/orders/db-url
```

- Use a regular file with a name of 1–128 ASCII letters, digits, dots,
  underscores or hyphens. Leading, trailing and consecutive dots are invalid.
  Avoid reserved device names such as `NUL` and `CON` on every OS.
- Each snapshot accepts up to 256 files. Each file must contain valid
  UTF-8 without NUL bytes and fit within 16 KiB. Links and files that
  change during a read are rejected.
- App values enter the frozen `env` object. The worker's OS environment
  does not contain them. Binding secrets go to the Binding runtime.

## Startup and operations

### Prepare a managed service

Follow the [deployment walkthrough](../guides/deploy-managed.md) for Bash
and PowerShell commands. `--mode managed` requires `--host-config` and
`--worker`. Optional arguments are `--data-dir`, `--ready-fd` and
`--stop-fd`. Configure the listener and capacity in `host.json`.

- Use real directories and regular files owned by the Host account. On
  Linux and macOS use `0700` for private directories and `0600` for files.
- On Windows protect the service directory from inherited permissions.
  Allow only the Host user, `SYSTEM` and `Administrators`. Avoid reparse points.
- Read `1\n` from `--ready-fd` after recovery and listener startup.
  For `--stop-fd` use a separate inherited descriptor above 2.

### Deploy and verify

Connect through the local `AF_UNIX` socket as the Host user. The Host
checks the peer UID on Linux and macOS and the peer process's user SID
on Windows. The public listener serves apps separately.

| Method and path | Request or result |
| --- | --- |
| `POST /v1/deploy` | Send `{"app":"orders","version":"v1"}`. Optional `tenant` defaults to the app ID. HTTP 202 returns `operationId`, `application`, `version` and `status`. |
| `GET /v1/operations/<id>` | Poll this operation until `state` is `active` for the requested version. Stop on `failed` or deadline. |
| `GET /v1/apps/orders` | Check `app` and `active`. For an active deployment, verify `version` and `generation`. |
| `GET /metrics` | Read Host metrics on the same private socket. |
| `POST /v1/apps/orders/retire` | Send no body. Track the returned operation. A completed retirement persists across restarts. |

Finally, request `/@workerlet/orders/ping` on the sample public listener.
Only this request exercises routing and the worker. To roll back, deploy
the previous version again.

### Inspect the service

Committed generations live in `apps/<app>/generations/sha256-<64-hex>/`
under `paths.state`. The same digest appears as `sha256:<64-hex>` in
`active.json` and Admin responses. Use the Admin API to change the active
version. Removing an app directory does not retire it.

For graceful shutdown close the writer for `--stop-fd` or use
`SIGTERM`/`SIGINT` on Unix or console control events on Windows.

### Admin transport limits

The Host accepts fragmented HTTP/1 headers and fixed-length or chunked
bodies. It sends one response with `Connection: close`. Headers and
decoded bodies each default to a 64 KiB limit. Each phase keeps its original
deadline as fragments arrive. Pending wire metadata, including unfinished
chunk extensions, is bounded by `max(max_header_bytes, 4096)` bytes.

| Status | Cause |
| --- | --- |
| 400 | Invalid framing or a body on a request other than deploy |
| 403 | Unauthorized peer |
| 404 / 405 | Unknown endpoint or wrong method |
| 413 / 431 | Body or headers exceed the limit |

## Request routing

Each Host has one public listener. Choose its `routing.mode` from the table.

| mode | App source | Constraint |
| --- | --- | --- |
| `path` | The `/@workerlet/<app>/` prefix in the URL | Strip the routing prefix, then hand the path to the worker |
| `subdomain` | The single DNS label before `suffix` in the Host | `suffix` must be a valid, portless domain starting with a dot, such as `.apps.example.com` |
| `header` | The sole configured routing header (default `workerlet-app`) | The listener must explicitly set `trusted: true`; duplicate or invalid App IDs are rejected |
| `single` | Single-application local Host mount at `/` | Local mode only. `--mode managed` rejects `single`. |

Each mode requires exactly one valid Host header. `path`, `header`, and `single`
use the listener's `publicOrigin` to construct the worker-visible URL. For
subdomain routing the Host uses the selected scheme, extracted application and
configured suffix. In `header` mode, `routing.header` customizes the routing
header name (lowercased at parse time, defaulting to `workerlet-app` when omitted;
if `header` is omitted and `suffix` is set, `suffix` is used as a fallback).

`trusted: true` is an explicit declaration of a security boundary in front of the
listener, not TLS, authentication, or a firewall automatically established by workerlet.
Before enabling header routing, deployers must ensure that only a controlled reverse
proxy or trusted source can reach the listener, and that the proxy removes or
overwrites the configured routing header (`workerlet-app` by default) carried by external requests. The typical approach is binding
to loopback/controlled internal network addresses with network ACLs; simply setting
`trusted: true` after exposing the listener to the public Internet is not safe. A
header listener with `trusted: false` fails closed before bind; path and subdomain
routing do not require that declaration.

External reverse proxies (nginx/Caddy/Envoy) handle TLS/H2 termination and external
path, Host, or header mapping. To exercise a managed listener's routing policy
locally, provide it through `--host-config`.

## Listener CORS

The optional `listeners[].cors` object makes the listener itself answer
browser CORS preflights — **before routing** — and stamp the matched
`Access-Control-Allow-Origin` on every response the listener serves. It is an
edge/trust-boundary concern, exactly like `trusted`, and exists because a
preflight can never carry the header-routing control field: the custom header
is precisely what the preflight asks about, so without listener-level CORS
header routing is unreachable from any CORS-enforcing browser client.

| Field | Required | Description |
| --- | --- | --- |
| `allowedOrigins` | ✓ | `"*"` (any origin) or exact `http(s)://host[:port]` origins; `"*"` cannot be mixed with exact entries; scheme/host matching is ASCII case-insensitive |
| `allowedMethods` | ✓ | HTTP method tokens; matched case-insensitively |
| `allowedHeaders` | ✓ | Header names; matched case-insensitively |
| `maxAge` | | Preflight cache lifetime (`Access-Control-Max-Age`); omitted = no caching hint |
| `allowCredentials` | | Boolean; emits `Access-Control-Allow-Credentials: true` on both preflight and actual responses for exact allowed origins; rejected when `allowedOrigins` contains `"*"` |

Semantics:

- `OPTIONS` with `Origin` and `Access-Control-Request-Method` is a preflight:
  the listener answers it itself. Origin, requested method and every requested
  header must match the config; a match is `204` with
  `Access-Control-Allow-Origin` (literal `"*"` for wildcard configs or the
  matched exact origin), `Allow-Methods`, `Allow-Headers`, optional
  `Access-Control-Allow-Credentials: true` (exact origins with
  `allowCredentials: true`), `Vary: Origin` (for non-wildcard configs), and the
  optional `Max-Age`. A mismatch is `403` with `Vary: Origin` (when `Origin` was
  present) and **no** `Access-Control-Allow-*` field — the browser reports the
  CORS failure and no CORS decision leaks.
- Any other request records whether its `Origin` is allowed; both response
  paths (Host-synthesized and worker responses) are then normalized by the
  listener. When `cors` is configured the listener owns the
  `Access-Control-Allow-Origin` field: an App-supplied value is removed and
  replaced with literal `"*"` (wildcard — emitted consistently on every
  non-preflight response, with or without `Origin`, so shared caches never
  store two incompatible representations for the same public URL) or the
  matched Origin (exact-origin allowed requests) or removed entirely
  (disallowed/absent Origin on exact-origin configs), so the Host allow-list
  cannot be bypassed by App headers and wildcard configs never reflect
  arbitrary unvalidated `Origin` strings. `Access-Control-Allow-Credentials`
  is likewise strictly Host-owned when `cors` is configured: the listener emits
  `Access-Control-Allow-Credentials: true` if and only if
  `allowCredentials: true` for an exact allowed origin, and always strips any
  App-supplied `Access-Control-Allow-Credentials` header (including when
  `allowCredentials` is `false` or omitted, or when `allowedOrigins` is `"*"`
  or the request `Origin` is disallowed/absent), so an untrusted application
  cannot smuggle credentialed CORS past listener policy. Wildcard `"*"` omits
  `Vary: Origin` on `204` preflights and all non-preflight responses; for
  non-wildcard (exact-origin) configs, `Vary` is merged token-wise with `Origin`
  across every worker response and Host-synthesized response (such as `404`/`503`,
  including when `Origin` is absent or disallowed), so an App-supplied
  `Vary: Accept-Encoding` or cached unauthenticated error cannot suppress the
  required `Vary: Origin`.
- A duplicate `Origin` header is malformed control input and is rejected
  with `400` before routing.
- An `OPTIONS` without the preflight fields is not a preflight and routes
  normally (the App may handle it).
- Absent `cors`, nothing changes: the App owns CORS entirely.
