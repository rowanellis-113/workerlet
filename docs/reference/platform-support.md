# Platform Support Overview

Linux, macOS and Windows support embedded workers, the local Host and
the managed Host in workerlet 0.7.4. All three support strict mode.
The OS determines which controls enforce it and how memory is measured.

[Deploy a version](../guides/deploy-managed.md) · [Install a package](../guides/install-packages.md)

## Strict sandbox

The managed Host always uses strict mode. For local development, use
[`--strict-sandbox on`](../guides/run-application.md#enable-the-strict-sandbox)
or set `config.strict_sandbox = 1` in the C API. Both the local Host and
the C API default to off. The runtime verifies the worker's platform-specific
sandbox features before reporting READY.

| OS | Strict worker controls | Resource accounting |
| --- | --- | --- |
| Linux | Landlock, seccomp, `no_new_privs`, resource limits | Address-space limits or delegated cgroup v2 memory limits |
| macOS | XNU Seatbelt, `PT_DENY_ATTACH`, descriptor limits | Sampled footprint (`darwin-phys-footprint`) |
| Windows | Low-integrity restricted primary token, Job Object, process mitigations | Job commit (`windows-job-commit`) and a handle quota |

The same switch works for a separate worker executable and a program that
spawns itself as the worker. Embedded callers can require the portable
`WORKERLET_SANDBOX_FEATURE_PLATFORM_STRICT_BASE` mask and check any additional
features in `WORKERLET_EVENT_READY.flags`. See the [embedding API](embedding-api.md#cross-platform-strict-sandbox-and-automatic-ready-proof-verification)
and [sandbox design](../design/runtime/worker-sunk-cross-platform-sandbox.md).

## Managed deployments

The same [managed template](../../examples/configuration/host-managed.json)
runs on all three systems with `--mode managed --data-dir`. Use
[OS-specific blocks](host-configuration.md#isolation) for requirements that
only apply on one platform. The Host validates all blocks but activates
only the one for the current OS.

| Portable requirement | Linux | macOS | Windows |
| --- | --- | --- | --- |
| `platform-strict` | Native strict controls | Native strict controls | Native strict controls |
| `fs-isolation` | Landlock | Seatbelt | Restricted token |
| `syscall-filter` | seccomp | Seatbelt | Process mitigations |
| `process-containment` | Resource limits and `no_new_privs` | Resource limits and the applicable debugger restriction | Job Object |

These controls use different OS mechanisms. For untrusted multi-tenant
production workloads, use Linux and verify
[namespace and delegated cgroup v2 requirements](security/linux-sandbox.md).
See the [security policy](../../SECURITY.md) for the supported boundary.

## Local Host and embedded workers

Run one application with `--app-dir` on any platform. Use `pool.workers` or
`--workers` for multiple workers behind one port. The pool routes requests
to the least busy worker, rotates ties and replaces workers after a crash.
If no worker is ready, the Host returns HTTP 503, including for WebSocket
handshakes, until shutdown closes the listener.

All three platforms support Module Workers, [Node.js compatibility flags](../guides/use-nodejs-compat.md),
Fetch, WebSockets, CORS, trusted bytecode and local Bindings. The loopback
[debugger](../design/debugger/single-worker-cdp.md) requires a debugger build
and one local worker.

## Platform differences

| Feature | Linux | macOS | Windows |
| --- | --- | --- | --- |
| Admin peer identity (`AF_UNIX`) | `SO_PEERCRED` | `getpeereid()` | `SIO_AF_UNIX_GETPEERPID`, process creation time and user SID |
| Private directories and files | `0700` and `0600` | `0700` and `0600` | Allowlisted NTFS DACL |
| Read-only `workerlet:fs` paths | `openat2` checks | Component-by-component directory walk | Absolute drive paths, no reparse points |
| Local Binding registry | Owner and mode checks | Owner and mode checks | Allowlist owner SIDs and non-owner write-ACE checks |
| CPU affinity | Supported | Unavailable | Current processor group |
| Native packages | x86_64 and arm64, glibc or static musl | Separate Intel and Apple Silicon builds | x86_64, MSVC static CRT |

All three reject symbolic links in protected paths. Linux namespace and
cgroup controls apply only on Linux. In managed mode a delegated memory
limit above 256 MiB can replace the SDK address-space guard. See
[platform resource limits](../design/host/platform-resource-limits.md).

## Build and verify

[Install packages](../guides/install-packages.md#development-package-matrix) ·
[Build on Linux or macOS](../guides/build-from-source.md) ·
[Build on Windows](../guides/build-on-windows.md)

The [validity workflow](../../.github/workflows/testing-validity.yml) runs
Release/LTO, WPT and delegated sandbox tests on Linux, plus sanitizers,
fuzzing and native macOS and Windows jobs. Record platform skips separately.
For the commands and required evidence, see [Run tests](../guides/run-tests.md).
