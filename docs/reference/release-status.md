# Release status

## Release and Development Channels

Use the **v0.7.3 candidate** to test the new APIs. The [published
release](https://github.com/rowanellis-113/workerlet/releases/tag/v0.7.2)
is v0.7.2, released December 26, 2026 UTC.

| Goal | Build | Where to start |
| --- | --- | --- |
| Test v0.7.3 | Candidate at `4ea55c6c` | [Build from source](../guides/build-from-source.md#build-the-v073-candidate) |
| Install a verified SDK or Docker image | v0.7.2 at `a8e1a341` | [Download and verify](../guides/install-packages.md) |
| Compare startup, memory and throughput | Linux Release with LTO at `4ea55c6c` | [Linux results](benchmarks.md) |
| Check the last extended SSE and WebSocket run | v0.7.0 at `2a1a5f8f` | [Stability measurements](benchmarks.md#websocket-and-sse-stability) |

Run `workerlet --version` and `workerlet-core --version`. For a packaged
SDK, check `commit` in `share/workerlet/build-info.txt`. Use the Host,
worker and bytecode compiler from the same build.

## v0.7.3 candidate source

- [WebSocket upgrades](../guides/use-websockets.md#important-inbound-behaviors)
  handle background work that finishes before the 101 response.
  Cancellations and timeouts release request slots.
- [Web Stream transfer](../design/runtime/web-platform-core.md#transfer-a-stream)
  works with the default Web profile.
- [Node.js applications](../guides/use-nodejs-compat.md#what-changes-in-a-source-build)
  gain timer handles, request hooks, stream adapters, compression codecs
  and key generation. See the [selected upstream tests](web-conformance.md#nodejs-test-coverage).
- [Module loading and packaging](benchmarks.md#nodejs-module-loading)
  affect worker memory and executable sizes. The main Linux benchmarks
  use the Web profile.

## What changed in 0.7.2

- [Deploy, roll back and recover an app](../guides/deploy-managed.md) with a
  shared `host.json`. Supply the machine's storage root with `--data-dir`.
- Set portable requirements in [`isolation.required`](host-configuration.md#isolation).
  Put OS mechanisms in the corresponding platform block.
- Use `workerlet/host-v3`, `workerlet/app-v4` and `workerlet/binding-v2`.
  Earlier versions are rejected at `/apiVersion`. All Host apps use the
  [Module Worker lifecycle](../design/runtime/module-worker-runtime.md).
- The [C ABI](embedding-api.md) remains at v8. Embedders select Module Worker
  support explicitly. [FetchRPC v4](protocol/fetchrpc-v4.md) and
  [Binding RPC v2](../design/bindings/rpc-v2.md) keep their wire versions.

## SDK metadata correction

The v0.7.2 archives list the old app schema in `capability-manifest.json`
for environment injection and both compatibility flags. Use `workerlet/app-v4`.
The [corrected manifest](../data/capability-manifest.json) has a different
SHA-256 digest. Keep the Host, worker and compiler from the same build.

## Known issue in published v0.7.2 packages

In the published v0.7.2 Linux and Windows x86_64 packages, registering an
immediately resolved promise with `ctx.waitUntil()` during a WebSocket
upgrade can interrupt the connection. v0.7.3 fixes this issue. On v0.7.2 binaries, use the
[inbound echo example](../guides/use-websockets.md#important-inbound-behaviors)
without a background task. This case has not been checked on macOS v0.7.2 binaries.

## Verify the published build

The [publication record](../evidence/v0.7.2/2026-12-27-v072-publication/v072-publication-final-r1.json)
lists 23 assets, their SHA-256 digests and the two multi-architecture
container image digests. The release was built from
`a8e1a341ac04fa0d041d0148126c7d144096d9e2`.

| Check | Evidence |
| --- | --- |
| Hosted tests | [Testing validity](https://github.com/rowanellis-113/workerlet/actions/runs/52004602201) |
| Formatting and protected inputs | [Formatting](https://github.com/rowanellis-113/workerlet/actions/runs/52004602268) |
| Packages | [Release workflow](https://github.com/rowanellis-113/workerlet/actions/runs/52004691846) |
| Web API coverage | [Selected tests and known differences](web-conformance.md) |

[Release notes](../../release-notes/v0.7.3.md) · [Source manifest](../data/runtime-source-manifest.json) · [Machine-readable status](../data/current-status.json) · [History](../history/README.md)
