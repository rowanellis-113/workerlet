# workerlet documentation

[Install v0.7.4](guides/install-packages.md) · [Build from source](guides/build-from-source.md#build-v074) · [Run one app](guides/run-application.md) · [Deploy multiple versions](guides/deploy-managed.md)

## Choose your starting point

| I want to… | What to prepare |
| --- | --- |
| Write a handler | Put `bundle.mjs` and [`workerlet.json`](guides/configure-application.md) in one directory. Use `workerlet/app-v4` and export `fetch(request, env, ctx)`. |
| Run a service | Write one [`host.json`](reference/host-configuration.md) with `workerlet/host-v3`. Pass `--data-dir` on each machine. |
| Give an app a trusted operation | Install a [Binding](guides/use-binding-rpc-v2.md) with a `workerlet/binding-v2` manifest and grant it to the app. |
| Check a deployment | Compare [platform controls](reference/platform-support.md), [release artifacts](reference/release-status.md) and [benchmark inputs](reference/benchmarks.md). |

## Updating to v0.7.4

- **Web applications.** [Transfer streams and `MessagePort`](design/runtime/web-platform-core.md#transfer-a-stream)
  with `structuredClone()` or `MessagePort.prototype.postMessage()`, and review the
  [v0.7.4 qualification ledger](reference/web-conformance.md#v074-robustness-sandbox-and-stream-transfer-contracts).
- **npm applications.** Check [timer handles, stream defaults and compression](guides/use-nodejs-compat.md#nodejs-changes-in-v073).
- **Operators.** Compare [Linux measurements](reference/benchmarks.md#what-changed-between-builds)
  and check the [build behind each result](reference/release-status.md).

[Release notes](../release-notes/v0.7.4.md)

## Build an application

| Task | Start here |
| --- | --- |
| Start the Host | [Install packages](guides/install-packages.md) · [Run locally](guides/run-application.md#run-the-local-host) |
| Configure the app and Host | [Run both files together](guides/configure-application.md#run-the-example) · [Match permissions](guides/configure-application.md#match-permissions) |
| Check Node.js behavior | [Timer handles, streams and compression](guides/use-nodejs-compat.md#nodejs-changes-in-v073) · [Upstream tests](guides/run-tests.md#nodejs-compatibility) |
| Port a Node.js app | [Choose flags](guides/use-nodejs-compat.md#choose-the-flags) · [Bundle TypeScript](guides/use-nodejs-compat.md#bundle-a-typescript-app) · [Check dependencies](guides/use-nodejs-compat.md#check-your-dependencies) |
| Port a Worker | [Module Worker example](../examples/module-worker/README.md) · [Legacy fetch listeners](guides/use-nodejs-compat.md#port-a-fetch-listener) |
| Connect a service | [Trusted Bindings](guides/use-binding-rpc-v2.md) · [WebSockets](guides/use-websockets.md) |
| Embed a worker in C/C++ | [Embedding API](reference/embedding-api.md) · [Capability policy](reference/security/capability-policy.md) |

## Run and operate

- [Enable strict mode](guides/run-application.md#enable-the-strict-sandbox) and
  [compare Linux, macOS and Windows](reference/platform-support.md).
- [Deploy, roll back and restart](guides/deploy-managed.md)
  and [set pool sizes, timeouts and limits](guides/configure-application.md#resource-limits-timeouts-and-queues).
- [Check framework support](reference/frameworks/README.md) or
  [verify a release](reference/release-status.md).
- [Measure independent apps](reference/benchmarks.md#independent-application-density) or
  [size a pool of identical workers](reference/benchmarks.md#copies-of-one-application-in-2-gib).
- [Compare builds](reference/benchmarks.md#what-changed-between-builds) or
  [review long-lived streams](reference/benchmarks.md#websocket-and-sse-stability).
- [Test SSE and WebSockets](guides/run-tests.md#streaming-and-websockets) for delivery, backpressure and cleanup.

## Find a document

| Section | Contents |
| --- | --- |
| [Guides](guides/README.md) | Step-by-step instructions for users and contributors |
| [Reference](reference/README.md) | API contracts, configuration fields, protocols and compatibility |
| [Design](design/README.md) | How the Host, runtime, Bindings and debugger work |
| [Roadmap](../ROADMAP.md) | Planned milestones and acceptance criteria |
| [History](history/README.md) | Dated reviews, decisions and qualification reports |
| [Evidence](evidence/) and [data](data/) | Captured results, manifests and baselines |

## Filing a document

Use lowercase names with hyphens. Name guides for a task and references for
a subject. Include a version only when it names a contract, such as
`fetchrpc-v4.md`. File designs by subsystem and dated reviews by release.

Link the page from its section index, update the
[documentation inventory](data/documentation-coverage.json) and run the
[documentation checks](guides/run-tests.md#documentation-checks).
