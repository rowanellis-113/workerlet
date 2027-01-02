# Guides

[Build v0.7.4](build-from-source.md#build-v074) · [Check Node.js changes](use-nodejs-compat.md#nodejs-changes-in-v073) · [WebSocket upgrades](use-websockets.md#important-inbound-behaviors)

## Running and Deploying Applications

- [Install packages](install-packages.md) — Download, verify SHA-256 checksums, and install prebuilt Linux, macOS, and Windows releases
- [Run an application](run-application.md) — Serve a request, enable strict mode and attach Chrome DevTools
- [Configure the app and Host](configure-application.md) — Run `workerlet.json` with `host.json`, match permissions and set timeouts, memory and pool limits
- [Deploy an app](deploy-managed.md) — Use one Host policy on Linux, macOS and Windows. Verify a rollout, rollback and restart.
- [Use Node.js APIs](use-nodejs-compat.md) — Bundle npm dependencies, check API support and stream a Brotli response
- [Use Binding RPC v2](use-binding-rpc-v2.md) — Build and call Trusted Bindings with streaming and `Request`/`Response` transfer
- [Use WebSockets](use-websockets.md) — Accept upgrades, echo frames and open outbound connections

## Building and Contributing

- [Build from source](build-from-source.md) — Linux and macOS toolchains, submodules and CMake options
- [Build on Windows](build-on-windows.md) — Windows MSVC static-CRT build, local and managed Host support, and platform differences
- [Format source](format-source.md) — Install the pinned formatters and check changed files
- [Check streams and WebSockets](run-tests.md#streaming-and-websockets) — Test delivery, slow readers and cleanup after disconnects
- [Run tests](run-tests.md) — Focused CTest suites, sanitizers, Linux sandbox gates, and documentation verification

Back to [Documentation index](../README.md).
