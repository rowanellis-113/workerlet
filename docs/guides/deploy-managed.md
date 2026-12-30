# Deploy an app with the managed Host

Deploy `orders` on port 8080, switch versions, then roll back without
restarting the Host. Linux, macOS and Windows use the same
[`host-managed.json`](../../examples/configuration/host-managed.json).
The `--data-dir` argument tells the Host where to find this machine's files.

[Linux and macOS](#linux-and-macos) · [Windows](#windows) · [Deploy](#deploy-and-verify) · [Roll back](#roll-back-and-restart)

## Prepare two versions

Use the [v0.7.3 candidate](build-from-source.md#build-the-v073-candidate)
or [published SDK](install-packages.md). Put the matching Host and worker
on `PATH`. In your checkout, switch to [`examples/configuration`](../../examples/configuration).
Choose a short, private path for the data directory. Run both terminals
as the same user and leave port 8080 free.

The sample app returns its `APP_ENV` value and request path. Version `v1`
returns `demo`. The only change in `v2` is the value of `APP_ENV`.

### Linux and macOS

In Bash, create private copies of the app. Start with a fresh directory.

```bash
root="$HOME/wl-demo"
(
  set -e
  umask 077
  mkdir "$root"
  cp host-managed.json "$root/host.json"
  orders="$root/applications/orders"
  mkdir -p "$orders/v1" "$orders/v2"
  cp app/{bundle.mjs,workerlet.json} "$orders/v1/"
  cp app/bundle.mjs "$orders/v2/"
  sed 's/"demo"/"v2"/' app/workerlet.json > "$orders/v2/workerlet.json"
)
```

Start the Host in the same terminal.

```bash
workerlet --mode managed --host-config "$root/host.json" \
  --data-dir "$root" \
  --worker "$(command -v workerlet-core)" --ready-fd 1
```

### Windows

Use **Windows PowerShell 5.1** (`powershell.exe`) on a local NTFS drive.
PowerShell 7 (`pwsh`) lacks the .NET Framework `CreateDirectory` overload
used here. The command gives only the current user access to the new
directory. Copy the Host file there too. A shared checkout may let other
accounts write the configuration, which prevents the Host from starting.

```powershell
$ErrorActionPreference = 'Stop'
$root = Join-Path $HOME 'wl-demo'
if (Test-Path -LiteralPath $root) { throw "Choose a new directory" }

$sid = [Security.Principal.WindowsIdentity]::GetCurrent().User
$acl = [Security.AccessControl.DirectorySecurity]::new()
$acl.SetAccessRuleProtection($true, $false)
$rule = [Security.AccessControl.FileSystemAccessRule]::new(
    $sid, 'FullControl', 'ContainerInherit,ObjectInherit', 'None', 'Allow'
)
$acl.AddAccessRule($rule)
[IO.Directory]::CreateDirectory($root, $acl) | Out-Null
Copy-Item host-managed.json "$root\host.json"

$utf8 = [Text.UTF8Encoding]::new($false)
$manifest = Get-Content -Raw app\workerlet.json
foreach ($version in 'v1', 'v2') {
    $dest = "$root\applications\orders\$version"
    New-Item -ItemType Directory -Path $dest | Out-Null
    Copy-Item app\bundle.mjs $dest
    if ($version -eq 'v2') { $manifest = $manifest.Replace('"demo"', '"v2"') }
    [IO.File]::WriteAllText("$dest\workerlet.json", $manifest, $utf8)
}
```

Start the Host in the same terminal.

```powershell
$core = (Get-Command workerlet-core.exe).Source
workerlet --mode managed --host-config "$root\host.json" `
    --data-dir $root --worker $core --ready-fd 1
```

## Deploy and verify

The Host creates `state/`, `secrets/` and `run/` under `wl-demo` when
the managed template omits those paths. At startup the Host must find at
least one app directory, here `applications/orders/`. Restart the Host to
pick up a new app ID. You can deploy new versions of `orders` while it runs.

Wait for `1` on stdout. The Host is listening and has recovered any saved
state. On a fresh installation no app is active yet.

Open a second terminal. Use curl with `UnixSockets` support. The URL
`http://localhost` supplies the HTTP Host header. Admin requests travel
over the private socket, while app requests go to the public listener.

**Linux and macOS**

```bash
socket="$HOME/wl-demo/run/admin.sock"
admin() { curl -fsS --unix-socket "$socket" "$@"; }
admin http://localhost/v1/deploy -H 'Content-Type: application/json' \
  -d '{"app":"orders","version":"v1"}'
```

**Windows**

```powershell
$socket = "$HOME\wl-demo\run\admin.sock"
$deploy = 'http://localhost/v1/deploy'
$body = '{"app":"orders","version":"v1"}'
$body | curl.exe -fsS --unix-socket $socket $deploy `
    -H 'Content-Type: application/json' --data-binary '@-'
```

HTTP 202 means the Host accepted the request. Replace `ID` below with the
returned `operationId`. Repeat the first command until `state` is `active`
and `version` is `v1`. Stop on `failed` or when your deadline expires.
Inspect the operation and Host log before retrying.

```bash
admin http://localhost/v1/operations/ID
admin http://localhost/v1/apps/orders
curl -fsS http://127.0.0.1:8080/@workerlet/orders/ping
```

```powershell
curl.exe -fsS --unix-socket $socket http://localhost/v1/operations/ID
curl.exe -fsS --unix-socket $socket http://localhost/v1/apps/orders
curl.exe -fsS http://127.0.0.1:8080/@workerlet/orders/ping
```

The app record should report `"active":true` and version `v1`. The last
command should return `{"env":"demo","path":"/ping"}`. The router strips
`/@workerlet/orders` before calling `fetch`.

## Roll back and restart

| Action | Expected result |
| --- | --- |
| Send the deploy request with `"version":"v2"`. | Once the new operation is active, the same public request returns `"env":"v2"`. |
| Deploy `v1` again. | The response returns to `"env":"demo"`. |
| Press Ctrl+C and repeat only the startup command. | After `1` the route serves `v1` without another deploy. |
| Call `/v1/apps/orders/retire` over the Admin socket with `-X POST` and no request body. | When that operation completes the route returns 404, even after restart. |

Keep each version directory unchanged. Preserve `state/` across restarts.
To add a trusted service, set [`paths.bindings` explicitly](use-binding-rpc-v2.md#deploy-on-a-managed-host).

## Troubleshoot

| Symptom | Check |
| --- | --- |
| No readiness line | Verify the Host log, port 8080, the socket path length and the owner of `wl-demo`. |
| Admin request fails | Use the same account and check the socket path. On Windows run `curl.exe --version` and look for `UnixSockets`. |
| The public route returns 404 | Check the `/@workerlet/orders/` prefix and whether the app was retired. |
| The public route returns 503 before the first deployment | No version is serving yet. Check the deployment operation and `GET /v1/apps/orders`. |
| Startup rejects an isolation setting | Put OS-specific requirements in their [platform block](../reference/host-configuration.md#isolation). |

The sample binds to loopback. Review [platform controls](../reference/platform-support.md)
and [pool limits](../design/host/elastic-pools.md) before serving untrusted tenants.
