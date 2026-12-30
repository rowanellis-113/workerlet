<div align="center">

<img src="logo.png" alt="workerlet" width="144" />

**Self-hosted JS workers, one per process.**

[![Testing](https://github.com/rowanellis-113/workerlet/actions/workflows/testing-validity.yml/badge.svg)](https://github.com/rowanellis-113/workerlet/actions/workflows/testing-validity.yml)
[![Formatting](https://github.com/rowanellis-113/workerlet/actions/workflows/format.yml/badge.svg)](https://github.com/rowanellis-113/workerlet/actions/workflows/format.yml)
[![workerlet v0.7.3 candidate](https://img.shields.io/badge/workerlet-v0.7.3_candidate-2563eb)](release-notes/v0.7.3.md)
[![Benchmarks](https://img.shields.io/badge/benchmarks-perf--site-10b981)](https://rowanellis-113.github.io/workerlet/)
[![C ABI](https://img.shields.io/badge/C_ABI-v8-0f766e)](docs/reference/embedding-api.md)
[![License](https://img.shields.io/badge/license-Apache--2.0-blue.svg)](LICENSE)

[Quick Start](#quick-start) · [Config](#configuration) · [Node.js](#nodejs-compatibility) · [Deploy](#managed-deployments) · [Bindings](#trusted-bindings) · [C/C++](#architecture--cc-embedding) · [Benchmarks](#benchmarks) · [Docs](docs/README.md)

</div>

---

## Why workerlet

Run user scripts and AI-generated JavaScript on your own servers.

- **Isolation.** Your Host starts and stops each worker. [Strict mode](#strict-sandbox) applies OS restrictions.
- **Permissions.** Outbound requests are blocked by default. A [Binding](#trusted-bindings) can sign data without sharing the key.
- **npm packages.** Bundle dependencies and enable [Node.js APIs](#nodejs-compatibility) per app. The worker runs them in QuickJS-Turbo.
- **Deployment.** [Manage apps](#managed-deployments) on Linux, macOS and Windows, or [embed workerlet](#architecture--cc-embedding) through its C ABI.

<picture>
  <source media="(max-width: 640px) and (prefers-color-scheme: dark)" srcset="docs/reference/assets/readme-why-mobile-dark.svg" />
  <source media="(max-width: 640px)" srcset="docs/reference/assets/readme-why-mobile-light.svg" />
  <source media="(prefers-color-scheme: dark)" srcset="docs/reference/assets/readme-why-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="docs/reference/assets/readme-why-light.svg" />
  <img alt="workerlet and workerd measurements alongside the factors that affect container and microVM costs." src="docs/reference/assets/readme-why-light.svg" width="100%" />
</picture>

<sub>[Linux tests on v0.7.3](docs/reference/benchmarks.md) · Cold start uses bytecode via C ABI for workerlet and HTTP for workerd. Container and microVM costs are illustrative.</sub>

## Quick Start

Start in an empty directory on Linux, macOS or WSL. This Docker example
uses the [published v0.7.2 image](docs/guides/install-packages.md).
To try [v0.7.3](release-notes/v0.7.3.md), [build the candidate](docs/guides/build-from-source.md#build-the-v073-candidate)
and run the same files with the native Host below.

```sh
cat > workerlet.json <<'JSON'
{
  "apiVersion": "workerlet/app-v4"
}
JSON

cat > bundle.mjs <<'JS'
export default {
  fetch() {
    return new Response('Hello, workerlet!');
  },
};
JS

docker run --rm -it -u "$(id -u):$(id -g)" \
  -p 127.0.0.1:8080:8080 \
  -v "$PWD:/app:ro" ghcr.io/rowanellis-113/workerlet:v0.7.2 \
  --app-dir /app --listen 0.0.0.0:8080 --ready-fd 1
```

Open [127.0.0.1:8080](http://127.0.0.1:8080/) or run this in another terminal.

```sh
curl -fsS http://127.0.0.1:8080/
# Hello, workerlet!
```

**Native install** · Use the same two files and start the [local Host](docs/guides/run-application.md).

```sh
workerlet --version
workerlet --app-dir . --listen 127.0.0.1:8080 --ready-fd 1
```

[Install packages](docs/guides/install-packages.md) or
[build from source](docs/guides/build-from-source.md).

### Edit the handler

Stop the server with Ctrl+C. Replace `bundle.mjs` with this handler.

```js
export default {
  fetch(request) {
    const url = new URL(request.url);
    const name = url.searchParams.get('name');
    const hello = name ?? 'world';
    return Response.json({ hello });
  },
};
```

Restart with just the `docker run` or `workerlet` command, then try a name.

```sh
curl -fsS 'http://127.0.0.1:8080/?name=Ada'
# {"hello":"Ada"}
```

<details>
<summary>Debug with Chrome DevTools in Docker</summary>

Stop the running server and restart it with the inspector enabled.

```sh
# Use a dedicated bridge. Omit -u in PowerShell or CMD.
docker network create workerlet-dev 2>/dev/null || true
docker run --rm -it --network workerlet-dev -u "$(id -u):$(id -g)" \
  -e WORKERLET_CONTAINER_INSPECT_BRIDGE=1 \
  -p 127.0.0.1:8080:8080 -p 127.0.0.1:9229:9229 \
  -v "$PWD:/app:ro" ghcr.io/rowanellis-113/workerlet:v0.7.2 \
  --app-dir /app --listen 0.0.0.0:8080 --strict-sandbox off --inspect on
```

Open `chrome://inspect` and configure `127.0.0.1:9229`. Keep the bridge
private to this container. See the [debugging guide](docs/guides/run-application.md#debug-with-chrome-devtools-ghcriorowanellis-113workerlet).

</details>

<details>
<summary>Build from source (Ubuntu 24.04 / 22.04 / 20.04, macOS &amp; Windows)</summary>

```sh
# From the root of your workerlet checkout
git submodule update --init --recursive
npm ci --ignore-scripts
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DWORKERLET_BUILD_HOST=ON -DWORKERLET_STATIC_PROVIDERS=OFF -DBUILD_TESTING=OFF
cmake --build build-release --parallel
cmake --install build-release --prefix "$HOME/opt/workerlet-sdk"
```

For local debugging, add `-DWORKERLET_ENABLE_DEBUGGER=ON` to the CMake command.
On Ubuntu 20.04 or 22.04, run
`tools/bootstrap-linux-deps.sh --prefix "$HOME/.local/workerlet-deps"` first.
Then add `-DCMAKE_PREFIX_PATH="$HOME/.local/workerlet-deps"` to CMake.

[Linux / macOS guide &amp; Ubuntu 20.04/22.04 version matrix](docs/guides/build-from-source.md) · [Windows MSVC guide](docs/guides/build-on-windows.md)

</details>

## Configuration

Each file has one owner. In v0.7.3, use these exact `apiVersion` values.

| File | `apiVersion` | Who controls it |
| --- | --- | --- |
| [`workerlet.json`](examples/configuration/app/workerlet.json) | `workerlet/app-v4` | The app requests permissions, timeouts and workers. |
| [`host.json`](examples/configuration/host.json) | `workerlet/host-v3` | The operator sets one listener, grants and limits. |
| [`manifest.json`](docs/guides/use-binding-rpc-v2.md#binding-manifest) | `workerlet/binding-v2` | The Binding provider declares what the package can use. |

Put `workerlet.json` beside `bundle.mjs`. This app requests one worker and a five-second timeout.

```json
{
  "apiVersion": "workerlet/app-v4",
  "request": {
    "timeout": "5s"
  },
  "pool": {
    "workers": 1
  }
}
```

Keep `host.json` outside the app directory. The local Host reads it only
with `--host-config`. A Host limit of `10s` accepts the `5s` above and rejects
`11s`. Outbound targets must appear in [both allowlists](docs/guides/configure-application.md#match-permissions)
when a Host policy applies.

Run [the two-file example](docs/guides/configure-application.md#run-the-example)
from the repo root.

```sh
cd examples/configuration
workerlet --app-dir ./app --host-config ./host.json --ready-fd 1
```

Open [127.0.0.1:8081/ping](http://127.0.0.1:8081/ping) to see `{"env":"demo","path":"/ping"}`.

[Host options](docs/reference/host-configuration.md#local-options) · [Memory and timeouts](docs/guides/configure-application.md#resource-limits-timeouts-and-queues)

## Managed deployments

Use `--app-dir` to run one app. Use `--mode managed` to serve several apps
on one listener, switch versions and restore active apps after a restart.

The same [Host policy](examples/configuration/host-managed.json) works on
Linux, macOS and Windows. `--data-dir` supplies the machine's directories
and private Admin socket. Once you [prepare the sample app](docs/guides/deploy-managed.md),
start the Host with its private copy of the policy.

```sh
root="$HOME/wl-demo"
workerlet --mode managed --host-config "$root/host.json" \
  --data-dir "$root" \
  --worker "$(command -v workerlet-core)" --ready-fd 1
```

Wait for `1`, then deploy `orders` over the Admin socket. Check the returned
operation before sending a request to `/@workerlet/orders/ping`.

[PowerShell setup](docs/guides/deploy-managed.md#windows) · [Deploy and roll back](docs/guides/deploy-managed.md#deploy-and-verify) · [Host settings](docs/reference/host-configuration.md#hostjson)

## Strict sandbox

The managed Host always runs strict workers. For untrusted tenants, use
[Linux namespaces and delegated cgroup v2](docs/reference/security/linux-sandbox.md).
The local Host and C API leave strict mode off by default.

```sh
workerlet --app-dir . --listen 127.0.0.1:8080 --strict-sandbox on
```

| Platform | Worker controls |
| --- | --- |
| Linux | Landlock, seccomp, resource limits and `no_new_privs` |
| macOS | Seatbelt, debugger attachment restrictions and resource limits |
| Windows | Low-integrity restricted token, Job Object and process mitigations |

C and C++ embedders set `config.strict_sandbox = 1`.
[Check platform requirements](docs/reference/platform-support.md) before deployment.

## Trusted Bindings

Let an app sign a quote without reading the signing key.
The Host exposes the [signer](docs/guides/use-binding-rpc-v2.md#1-create-the-files) as `env.VAULT`.

```js
export default {
  async fetch(request, env) {
    const text = await request.text();
    const sig = await env.VAULT.sign(text);
    return Response.json({ sig });
  },
};
```

The Binding has its own JavaScript heap inside the worker process.
Store durable state outside the worker and expose it through a Binding.

[Run the signer](docs/guides/use-binding-rpc-v2.md#2-run-the-signer) · [Streams and remote objects](examples/binding-rpc-v2/README.md) · [Permissions](docs/reference/security/binding-permissions.md)

## Node.js compatibility

Enable `nodejs_compat` for packages that use `Buffer`, streams or
`AsyncLocalStorage`. The flag covers [30 built-in names](docs/guides/use-nodejs-compat.md#check-your-dependencies).
File access and outbound requests still need Host permission.

Stop the Quick Start server. Keep `workerlet.json` and replace `bundle.mjs`.

```js
import { Buffer } from 'node:buffer';

export default {
  fetch() {
    const bytes = Buffer.from('workerlet');
    return new Response(bytes.toString('base64'));
  },
};
```

Add `--compat-flag nodejs_compat` to the Docker command or run the local Host.

```sh
workerlet --app-dir . --listen 127.0.0.1:8080 \
  --compat-flag nodejs_compat
```

In another terminal, run `curl -fsS http://127.0.0.1:8080/`. Expect `d29ya2VybGV0`.

**New in v0.7.3.** Use [Brotli or Zstandard](docs/guides/use-nodejs-compat.md#stream-a-brotli-response)
to compress a response. Global timers now return Node `Timeout` handles
when the flag is on. Check the [porting notes](docs/guides/use-nodejs-compat.md#what-changes-in-a-source-build)
for stream defaults, async hooks and key generation.

[Bundle TypeScript](docs/guides/use-nodejs-compat.md#bundle-a-typescript-app) · [Port a fetch listener](docs/guides/use-nodejs-compat.md#port-a-fetch-listener) · [Check Node.js test coverage](docs/guides/run-tests.md#nodejs-compatibility)

## Benchmarks

We measured the [v0.7.3 candidate](docs/reference/benchmarks.md) at `4ea55c6c`
on WSL2 Linux with the strict sandbox on and `nodejs_compat` off.

### Independent application density

At **256 active apps**, workerlet used **729.53 MiB** of service PSS,
about half of workerd’s **1,455.10 MiB**. Both served the same mix of Hono,
itty-router, orders and pricing apps. After warmup each app handled one
request per second for 60 seconds.

<a href="https://rowanellis-113.github.io/workerlet/#economics">
  <picture>
    <source media="(max-width: 640px) and (prefers-color-scheme: dark)" srcset="docs/reference/assets/readme-density-mobile-dark.svg" />
    <source media="(max-width: 640px)" srcset="docs/reference/assets/readme-density-mobile-light.svg" />
    <source media="(prefers-color-scheme: dark)" srcset="docs/reference/assets/readme-density-dark.svg" />
    <source media="(prefers-color-scheme: light)" srcset="docs/reference/assets/readme-density-light.svg" />
    <img alt="Measured service memory at 32, 128 and 256 independent applications. Dashed lines project the app count at 2 GiB." src="docs/reference/assets/readme-density-light.svg" width="100%" />
  </picture>
</a>

We tested up to 256 apps. The dashed lines estimate **729 apps** for
workerlet and **366** for workerd at 2 GiB if memory grows at the same rate.

[Switch sampling phases](https://rowanellis-113.github.io/workerlet/#economics) · [Read the method](docs/reference/benchmarks.md#independent-application-density) · [Run the app benchmark](bench/app-density.md)

### Cold start and throughput

For a **1M bundle**, precompiling cut time to first response from
**62.76 ms** to **8.68 ms**. For 10K, source and bytecode were close
at 4.23 ms and 4.32 ms. Compilation time is excluded.

With 64 keep-alive connections, workerlet served **68,291.3 requests/s**
for 1 KiB JSON. It led workerd on four of five workloads. On Hono,
workerd served 21,264.2 requests/s to workerlet’s 17,853.6.
[Compare with the previous run](docs/reference/benchmarks.md#what-changed-between-builds).

<a href="https://rowanellis-113.github.io/workerlet/#overview">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/reference/assets/readme-bench-dark.svg" />
    <source media="(prefers-color-scheme: light)" srcset="docs/reference/assets/readme-bench-light.svg" />
    <img alt="Linux throughput, memory, cold start and copies of one application. Open interactive charts." src="docs/reference/assets/readme-bench-light.svg" width="100%" />
  </picture>
</a>

Cloudflare [recommends an additional sandbox for standalone workerd](https://github.com/cloudflare/workerd#security)
when running potentially malicious code. Its managed service adds other isolation layers.

### Run the standard benchmarks

For a quick throughput check on Linux, run the native CLI. It uses a
local installation or downloads the published release into `bench/.cache/`.
To test v0.7.3, point it at your [local build](docs/guides/build-from-source.md)
with `--build-dir ./build-release`.

```sh
python3 bench/bench.py
```

On a dedicated machine, this privileged container runs throughput and
startup tests across seven stacks. Its density test counts copies of
one application on workerlet and workerd. Omit `--lanes all --full` for a
quick throughput check.

```sh
docker run --rm --privileged --cgroupns=private \
  ghcr.io/rowanellis-113/workerlet-bench:latest --lanes all --full
```

[Check the current inputs](docs/reference/benchmarks.md#current-benchmark-inputs)
or [measure a local build](docs/reference/benchmarks.md#reproducing-benchmarks-locally).

<details>
<summary>Full numbers (all 7 stacks, cold start &amp; copies in 2 GiB)</summary>

**Throughput and memory.** Median requests per second over five rounds.
PSS covers the service process tree after traffic stops. The two
columns use fresh services for 10 requests/s and for the full
64-connection run. QPS/MiB uses the latter reading.
The Node.js rows run Node itself. workerlet uses Web APIs with `nodejs_compat` off.

| Stack | Execution | JSON 1 KiB | JSON 16 KiB | Stream 1 KiB | Dynamic API | Hono API | After trickle (MiB) | After load (MiB) | JSON 1 KiB QPS/MiB |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **workerlet** | Strict Linux sandbox | 68,291.3 | 26,892.0 | 61,451.7 | 43,070.1 | 17,853.6 | 15.0 | 26.9 | 2,538.7 |
| workerd | V8 isolate | 36,612.6 | 25,786.4 | 27,011.5 | 26,338.5 | 21,264.2 | 62.2 | 488.0 | 75.0 |
| Deno | `--allow-net=127.0.0.1` | 143,858.4 | 46,237.0 | 83,587.5 | 54,838.0 | 35,550.9 | 42.6 | 131.5 | 1,094.0 |
| Node `--jitless` | V8 without JIT | 12,046.2 | 12,011.0 | 10,551.1 | 8,657.6 | 3,284.8 | 59.6 | 134.5 | 89.6 |
| Bun `--jitless` | JSC without JIT | 142,722.3 | 45,447.9 | 142,128.5 | 46,782.8 | 21,608.6 | 18.9 | 21.3 | 6,700.6 |
| Node.js | V8 with JIT | 113,721.1 | 38,194.9 | 87,246.2 | 53,892.8 | 21,422.3 | 64.3 | 176.2 | 645.4 |
| Bun | JSC with JIT | 132,594.1 | 42,875.8 | 136,556.8 | 93,377.8 | 64,260.6 | 19.5 | 39.1 | 3,391.2 |

**Cold start.** Each cell shows milliseconds to the first validated
response and PSS in MiB after 50 more requests. workerlet uses the C ABI.
Other stacks use loopback HTTP.

| Startup | 10K | 100K | 1M |
| --- | ---: | ---: | ---: |
| workerlet source | 4.23 / 7.1 | 8.02 / 7.2 | 62.76 / 7.3 |
| workerlet bytecode | 4.32 / 7.1 | 4.68 / 7.2 | 8.68 / 8.5 |
| workerd | 22.14 / 62.2 | 23.65 / 63.9 | 42.79 / 76.8 |
| Deno | 35.05 / 38.1 | 40.30 / 38.7 | 107.94 / 46.3 |
| Node `--jitless` | 73.10 / 60.6 | 78.77 / 61.2 | 93.91 / 75.8 |
| Bun `--jitless` | 8.85 / 16.0 | 14.29 / 17.0 | 50.54 / 27.0 |
| Node.js | 47.90 / 63.7 | 47.73 / 64.1 | 69.00 / 79.1 |
| Bun | 8.64 / 17.6 | 13.85 / 18.6 | 50.74 / 28.9 |

**Copies of one application.** Each copy handles one request for the
cold count or 100 for the warm count. After traffic stops, the test
checks which pools stay within 2 GiB of service PSS. workerlet runs one
process per worker. The workerd cells share a process.

| Pool | Phase | 10K | 100K | 1M |
| --- | --- | ---: | ---: | ---: |
| **workerlet** workers | cold | 1,132 | 1,127 | 1,030 |
| **workerlet** workers | warm | 1,103 | 1,097 | 1,006 |
| workerd cells | cold | 859 | 743 | 340 |
| workerd cells | warm | 562 | 504 | 267 |

<sub>The measurements use a local Release/LTO build on WSL2 (i5-12400F, CPUs 0–3)
with the debugger off. [See the measured commit and binary versions](docs/reference/benchmarks.md#latest-accepted-record-workerlet-perf-lane-v5).</sub>

</details>

[Methodology](docs/reference/benchmarks.md) · [Spec](bench/SPEC.md) · [Archive replay](perf-site/README.md#restore-and-independently-check-an-existing-point) · [Interactive charts ↗](https://rowanellis-113.github.io/workerlet/#overview)

## WebSocket &amp; Streaming Stability

In v0.7.3 a WebSocket stays open when a `ctx.waitUntil()` task finishes
before the upgrade response. See the [echo handler](docs/guides/use-websockets.md#important-inbound-behaviors)
for the lifetime rules.

The last long-running Linux test used **v0.7.0** at `2a1a5f8f`.
One worker delivered 18,000 SSE events over 30 minutes. Its PSS fell
568 KiB between minutes 1 and 30. With 32 WebSockets open, the Host used
49 file descriptors and returned to 17 after close. The
[stability results](docs/reference/benchmarks.md#websocket-and-sse-stability)
include the first echo run and all five repeats.

<a href="https://rowanellis-113.github.io/workerlet/#stability">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/reference/assets/readme-stability-dark.svg" />
    <source media="(prefers-color-scheme: light)" srcset="docs/reference/assets/readme-stability-light.svg" />
    <img alt="workerlet Long-Lived WebSocket and SSE Stability" src="docs/reference/assets/readme-stability-light.svg" width="100%" />
  </picture>
</a>

[Raw receipt](docs/data/stability-v070.json) · [SSE soak test](tests/test_long_stream_sse_managed.mjs) · [WebSocket soak test](tests/test_long_stream_ws_managed.mjs) · [Interactive timeline ↗](https://rowanellis-113.github.io/workerlet/#stability)

## Architecture & C/C++ Embedding

The Host routes requests. The runtime starts each worker and checks its
sandbox at READY. Embedders can ship a separate
`workerlet-core` or [spawn their own executable as the worker](docs/design/runtime/worker-sunk-cross-platform-sandbox.md).
Both paths support the native strict sandbox.

```mermaid
flowchart LR
    Client["HTTP / SSE / WS"] <--> Router["workerlet<br/>Router & Elastic Pool"]
    subgraph Worker["Worker process (platform sandbox)"]
        direction TB
        AppHeap["App Heap<br/>QuickJS-Turbo · 0 JIT"] <-->|"Binding RPC v2"| BindingHeap["Optional Trusted<br/>Binding Heap"]
    end
    Policy["Host policy &amp; limits"] -.-> Worker
    Router <-->|"FetchRPC v4"| AppHeap
```

The v0.7.3 SDK uses C ABI v8. Link `libworkerlet_runtime` and include
`<workerlet/runtime.h>` for C or `<workerlet/runtime.hpp>` for C++.
Use this example inside your [server startup function](docs/reference/embedding-api.md).

```cpp
#include <workerlet/runtime.hpp>

workerlet::CapabilityPolicyBuilder policy;
policy.application_identity("tenant-a/webhook");
policy.allow_module("workerlet:uuid");

workerlet_worker_config config;
workerlet_worker_config_init(&config);
config.worker_path = "/usr/local/bin/workerlet-core";
config.strict_sandbox = 1;
config.capability_policy = &policy.descriptor();

workerlet::Worker worker(config);
```

<details>
<summary>Security defaults &amp; 12 built-in <code>workerlet:*</code> modules</summary>

- **Strict mode.** `strict_sandbox` is off by default in the C API. Check that `WORKERLET_EVENT_READY.flags` contains the sandbox features required by the deployment. Use `WORKERLET_SANDBOX_FEATURE_PLATFORM_STRICT_BASE` with v0.7.3 headers.
- **Deny-by-default:** When `egress_policy == NULL` and `capability_policy->net_policy == NULL`, all egress Fetch requests are denied. `tjs:*` modules cannot be enabled through configuration. Load only trusted bytecode built for the matching worker.
- **Resource &amp; policy modules:** `workerlet:env`, `workerlet:fs`, `workerlet:stdio`, `workerlet:storage`, `workerlet:system`, `workerlet:permissions`
- **Utility modules:** `workerlet:assert`, `workerlet:getopts`, `workerlet:hashing`, `workerlet:ipaddr`, `workerlet:utils`, `workerlet:uuid`

</details>

## Documentation

[Guides](docs/README.md) · [Frameworks](docs/reference/frameworks/README.md) · [Host configuration](docs/reference/host-configuration.md) · [C/C++ API](docs/reference/embedding-api.md) · [Platform support](docs/reference/platform-support.md)

[Architecture](docs/design/README.md) · [Web conformance](docs/reference/web-conformance.md) · [Release notes](release-notes/v0.7.3.md) · [Roadmap](ROADMAP.md)

---

**License**: Apache-2.0 ([`LICENSE`](LICENSE)) · [Contributing](CONTRIBUTING.md) · [Security Policy](SECURITY.md) — powered by [QuickJS-Turbo](https://github.com/rowanellis-113/quickjs-turbo).
