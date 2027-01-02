# workerlet roadmap

workerlet 0.7.4 runs Fetch apps in separate processes on Linux, macOS and
Windows. The managed Host deploys and recovers app versions. Operators can
use one policy across systems and supply local paths at startup.

[Build v0.7.4](docs/guides/build-from-source.md#build-v074) · [Release notes](release-notes/v0.7.4.md) · [Install v0.7.4](docs/guides/install-packages.md)

## What works in v0.7

| Task | Where to start |
| --- | --- |
| Serve requests and schedule work after a response | [Module Workers and `ctx.waitUntil()`](examples/module-worker/README.md) |
| Port npm dependencies or a fetch listener | [`nodejs_compat` and `service_worker_syntax`](docs/guides/use-nodejs-compat.md) |
| Grant access to a trusted service | [Binding RPC v2](docs/guides/use-binding-rpc-v2.md) |
| Run one app locally | [App and Host configuration](docs/guides/configure-application.md) |
| Serve multiple apps on one listener | [Managed deployment](docs/guides/deploy-managed.md) |
| Embed a worker and verify its sandbox | [C/C++ API](docs/reference/embedding-api.md) and [platform guarantees](docs/reference/platform-support.md) |
| Plan Linux capacity | [Memory for independent apps under traffic](docs/reference/benchmarks.md#independent-application-density) and [copies of a single app after warmup](docs/reference/benchmarks.md#copies-of-one-application-in-2-gib) |

## New in v0.7.4

- **Runtime, Host, and Windows hardening.** Outbound `wss://` falls back to
  OS certificate stores without `SSL_CERT_FILE`, `WebSocket 101` +
  `nodejs_compat` preserves connection `origin_generation`, `queueMicrotask`
  honors CPU hard-unwind, pure Web `console` and User Timing are isolated per
  request, and Windows managed `healthCheck`, trusted-key TOCTOU/DACL checks,
  and UTF-16 process spawning are hardened. See the
  [v0.7.4 qualification ledger](docs/reference/web-conformance.md#v074-robustness-sandbox-and-stream-transfer-contracts).
- **Unified stream and `MessagePort` transfer.** `structuredClone()` and
  `MessagePort.prototype.postMessage` share one four-phase atomic transfer
  engine (`STR-02` / `STR-03`).
- **Cross-platform parity and 7-target native package gate.** Managed Host,
  Admin `AF_UNIX`, strict sandbox, WPT, npm frameworks, and `nodejs_compat`
  suites run across Linux, macOS, and Windows; all 7 native release packages
  run core runtime/sandbox/Test262/managed-healthCheck gates before upload;
  and Alpine `musl` Host threads run with explicit 2 MiB stacks.

## Planned milestones

The following targets describe proposed work. Scope may change after design
review. Each milestone has its own acceptance criteria.

### v0.8.0 · Cache, TCP, services and assets

Expose four APIs through trusted Bindings. The Host chooses the destinations
and grants. Native sockets stay in the Binding runtime.

| API | What must work |
| --- | --- |
| `caches.default` and `caches.open()` | Match, store and delete entries, including conditional requests and streaming bodies |
| `cloudflare:sockets.connect()` | Read and write streams, connection promises, half-close, `close()` and `startTls()` |
| Service Bindings | Route `fetch()` and method calls to authorized services, support `WorkerEntrypoint`, `RpcTarget` and stub disposal |
| `env.ASSETS.fetch()` | Serve static assets through a Host-selected Binding |

Exercise slow readers, bounded stream credits, disconnects, service failures,
deadlines, quotas and denied operations end to end under the sandbox.

### v0.9.0 · Wrangler projects on workerlet

Use pinned Wrangler and esbuild versions to build existing HTTP Worker and
Assets projects. The proposed `@workerlet/wrangler` package would provide three
commands.

- `workerlet-wrangler build` reads TOML, JSON or JSONC and runs a dry build.
  Support entry points, compatibility settings, environments, vars, defines,
  tsconfig, custom builds, rules, minification, unbundled code and assets.
- `workerlet-wrangler dev` applies local environment overrides, watches files,
  rebuilds the app and starts a local Host with an optional debugger.
- `workerlet-wrangler deploy` writes an immutable `workerlet/app-v4` generation and
  activates it through the workerlet Admin API.

Representative projects must run without source changes. Unsupported fields
must identify the offending setting. A failed build or warm-up must leave the
active generation serving traffic.

### v0.10.0 · Compatibility and performance

Run Wrangler templates and the Workers builds of Hono, itty-router, H3 and
Elysia end to end. Expand WPT, Test262, flag, concurrency, duplex and Binding
coverage. Publish machine-readable results and document application-visible
differences for each workerd upgrade.

Set regression limits for cold start, HTTP, streams, WebSockets, Cache, TCP
and RPC. Require CI, sanitizer, fuzz, sandbox, soak and performance checks to
pass. List omitted capabilities in the compatibility report.

### v1.0.0 · Stable contracts

Stabilize `workerlet/app-v4`, `workerlet/host-v3`, the C ABI and Binding RPC v2.
Route later breaking changes through versioned schemas or explicit capabilities.
Keep vendor adapters opt-in and document the applications that need them.

## How we review changes

- Follow Web standards for default behavior. Pin the workerd build, date,
  flags, tool versions and test revisions used for comparison. Run the same
  fixtures on both runtimes and check expected results independently.
  [Public API review](docs/reference/web-conformance.md#qualifying-public-api-changes)
- Keep [FetchRPC](docs/reference/protocol/fetchrpc-v4.md) for Host-to-worker
  traffic and [Binding RPC](docs/design/bindings/rpc-v2.md) for calls between
  runtimes. Test cancellation, ownership, stream limits and process cleanup.
- Check C embedding, native enforcement and elastic pools. Compare
  [independent apps](bench/app-density.md) at the same app counts and
  request rate. Track service memory and per-app tail latency together.
  [Test guide](docs/guides/run-tests.md) · [Benchmark method](docs/reference/benchmarks.md)

## Outside the v1.0 scope

- Cloudflare accounts, provisioning, deployment and managed products such as
  R2, D1, KV, Durable Objects, Queues, AI, Analytics and Email.
- Scheduled, queue and email handlers, inbound TCP listeners, HTMLRewriter
  and browser DOM APIs.
- Unmodified `npx wrangler dev`, every workerd flag, full Node.js, child
  processes, worker threads, native add-ons and ambient OS access.
- A second engine, V8 JIT or bytecode, and V8-specific profiling behavior.

`WorkerLoader` needs a concrete use case that Host deployments cannot serve.
`passThroughOnException()` needs a real origin or fallback route. Neither has
a scheduled milestone.
