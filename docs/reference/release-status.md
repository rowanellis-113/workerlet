# Release status

## Release and Development Channels

[workerlet v0.7.2](https://github.com/rowanellis-113/workerlet/releases/tag/v0.7.2)
shipped on December 26, 2026 UTC. [Install an SDK](../guides/install-packages.md)
or [build the tag](../guides/build-from-source.md).

| Record | Version and source | What it covers |
| --- | --- | --- |
| [Published SDK](../data/release-status.json) | v0.7.2 · `a8e1a341` | Seven native packages, four Linux benchmark tool packages, checksums and installer |
| [Current configuration](host-configuration.md) | v0.7.3 source | Local and managed operation on Linux, macOS and Windows |
| [Linux benchmarks](benchmarks.md) | v0.7.3 candidate · `4ea55c6c` | Startup, single-app and 256-app density, and throughput on the measured build (`v0.7.0` · `2a1a5f8f` for long-stream stability) |

## v0.7.3 candidate source

Source builds from this checkout report `0.7.3` while published packages
remain at `0.7.2` until the `v0.7.3` tag ships. The
[Node.js compatibility update](../guides/use-nodejs-compat.md#what-changes-in-a-source-build)
adds timer handles, request-scoped hooks, stream adapters, compression
formats and key generation, split into on-demand `.rodata` bytecode slices,
alongside smaller stripped Release binaries and the WebSocket upgrade and
request cancellation fixes. The [qualification table](web-conformance.md#nodejs-test-coverage)
compares the published v0.7.2 SDK with this checkout. Check `commit` in
`share/workerlet/build-info.txt` when identifying an SDK. The
[Linux performance data](benchmarks.md) measures this `4ea55c6c` build with
the Web profile (`nodejs_compat` off).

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
upgrade can interrupt the connection. Source builds from `0.7.3` fix this
lifecycle. On v0.7.2 binaries, use the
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
