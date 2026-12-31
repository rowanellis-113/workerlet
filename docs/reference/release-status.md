# Release status

## Release and Development Channels

[Download workerlet v0.7.3](https://github.com/rowanellis-113/workerlet/releases/tag/v0.7.3)
or [build the release tag](../guides/build-from-source.md#build-v073).
Use the same tag for the SDK, Docker images and source checkout.

| Goal | Version | Where to start |
| --- | --- | --- |
| Install the Host and worker | v0.7.3 | [Native packages and checksums](../guides/install-packages.md) |
| Debug an application | `workerlet:v0.7.3` | [Docker with Chrome DevTools](../guides/run-application.md#debug-with-chrome-devtools-ghcriorowanellis-113workerlet) |
| Measure local performance | `workerlet-bench:v0.7.3` | [Run the benchmarks](benchmarks.md#reproducing-benchmarks-locally) |
| Inspect the Linux measurements | v0.7.3 at `4ea55c6c` | [Startup, memory and throughput](benchmarks.md) |
| Check long connections | v0.7.3 at `4ea55c6c` | [SSE memory and WebSocket cleanup](benchmarks.md#websocket-and-sse-stability) · [Local tests](../guides/run-tests.md#streaming-and-websockets) |

The Linux benchmarks and stream tests used one local Release build with LTO.
The [stability record](../data/stability-v073.json) identifies the Host
and worker by SHA-256. Check the SDK you install separately.

## Verify the published build

Check the archive against its `.sha256` sidecar before extracting it.
Run `workerlet --version` and `workerlet-core --version`. Both should
report `0.7.3`. The SDK records its source commit in
`share/workerlet/build-info.txt`. Keep the Host, worker and bytecode
compiler together.

## What changed in v0.7.3

- [WebSocket upgrades](../guides/use-websockets.md#important-inbound-behaviors)
  handle background work that finishes before the 101 response.
  Cancellations and timeouts release request slots.
- [Web Stream transfer](../design/runtime/web-platform-core.md#transfer-a-stream)
  works with the default Web profile.
- [Node.js applications](../guides/use-nodejs-compat.md#nodejs-changes-in-v073)
  gain timer handles, request hooks, stream adapters, compression codecs
  and key generation. See the [selected upstream tests](web-conformance.md#nodejs-test-coverage).
- [Module loading and packaging](benchmarks.md#nodejs-module-loading)
  affect worker memory and executable sizes. The main Linux benchmarks
  use the Web profile.

## Configuration and protocols

Use `workerlet/host-v3`, `workerlet/app-v4` and `workerlet/binding-v2`.
The [C ABI](embedding-api.md) remains at v8. [FetchRPC v4](protocol/fetchrpc-v4.md)
and [Binding RPC v2](../design/bindings/rpc-v2.md) keep their wire versions.

## Publication evidence

The [v0.7.3 publication record](../evidence/v0.7.3/2026-12-31-v073-publication/v073-publication-final-r1.json)
covers commit `5b9d4bfcc1d9177d28376d87204a5fad3e7c0a3e` (all 24 Release jobs,
23 release assets and both multi-arch GHCR images). The previous
[v0.7.2 publication record](../evidence/v0.7.2/2026-12-27-v072-publication/v072-publication-final-r1.json)
covers commit `a8e1a341ac04fa0d041d0148126c7d144096d9e2`.
The [upgrade comparison](web-conformance.md#v073-request-lifetime-and-local-paths)
describes the earlier WebSocket issue and the checks for the fix.

[Release notes](../../release-notes/v0.7.3.md) · [Release capture](../data/release-status.json) · [Machine-readable status](../data/current-status.json) · [History](../history/README.md)
