# Host architecture

Linux, macOS and Windows support both Host modes. The local Host runs
one app from disk. The managed Host routes requests to multiple apps and
switches versions through the Admin API. Both enforce the compiled policy.

[Local options](../../reference/host-configuration.md#local-options) ·
[Deploy a version](../../guides/deploy-managed.md)

## Responsibility Split

| Layer | Owns | Does not imply |
| --- | --- | --- |
| Runtime/C ABI v8 | Worker creation, IPC, bounded queues, request credit, lifecycle and OS sandbox installation | An HTTP listener, deployment policy or tenant scheduler |
| First-party Host | HTTP admission/routing, elastic worker pools, two-stage tenant-fair eviction, tenant cgroup v2 budgets, Upgrade framing, outbound channel dialer, generation rollout, Admin API and metrics | A stable deployment interface or a complete external gateway |
| Application | A self-contained ESM Fetch handler and explicitly authorized capability calls | Ambient filesystem/environment, a raw socket, listener or process |
| Deployment | TLS/gateway policy, DNS/network namespace/firewall, delegated resource roots, secrets and host hardening | Isolation merely because a process started |

## Host modes

| Mode | Routing | Worker lifetime |
| --- | --- | --- |
| `--app-dir` | One app at `/`, default `127.0.0.1:8080` | One shared listener with a local pool. CDP requires one worker and a debugger build. |
| Managed | Host listeners select the app | Immutable generations, elastic pools and tenant limits. The Admin API controls rollout. |

Local runs check the same package registry and grants. A local listener
can bind beyond loopback when configured. Use trusted code for development.

## HTTP and Worker Lifecycle

A worker belongs to one serialized owner loop. The Host loads only an audited
self-contained source bundle or matching trusted bytecode, then waits for READY
and verifies required sandbox/compatibility proof before scheduling requests.
It keeps request, response, deadline, cancellation and byte-credit state per ID.

A response head is forwarded without waiting for a complete streaming body.
Credit is returned after actual downstream consumption; a global queue limit
cannot replace per-request backpressure. Slow clients, client disconnect,
worker exit, timeout and protocol errors have explicit bounded cleanup. A
synchronous CPU timeout or poisoned worker requires replacement, not reuse.

Platform-specific process/event-source operations stay behind adapters. POSIX
uses a Unix socket fd; Windows uses the ABI's CRT fd backed by loopback TCP and
native process/reap mechanics. Business routing/pool code must not treat a
Windows fd as a Unix descriptor or claim Linux security feature bits.

## v4 Channels and WebSocket

The default spawn entry uses FetchRPC v4. Channel-aware hosts use the separately
sized protocol descriptor and explicitly verify effective v4 capabilities.
Matching first-party peers implement A2 layout, confirmation, final Close,
Upgrade-fetch and connection-lifetime extensions. Old peers are not silently
upgraded or downgraded.

Inbound Upgrade uses an admitted HTTP request and Host-assigned channel ID.
WebSocketPair/101 commits the independent connection; application code never
owns the listener or raw RFC 6455 socket. The Host handles frames, masking,
fragmentation, control traffic, transport validation and network write budgets.

Outbound ws/wss uses a Host-resident resolver/TCP/TLS/handshake dialer with the
application's effective egress authority. ACCEPT remains provisional until the
actual result ACK; a phase notification is not proof that ACCEPT is queued.
CANCEL/transport Close stops the real producer and drains its I/O before ACK.
Queue refusal cannot consume IDs, credit or confirmation state.

Physical channels, pending dials, queued bytes and retained incoming owners are
separate bounded resources. A retained local owner after incoming EOF is not a
live network reservation; managed generation liveness accounts for both
atomically, and its original drain deadline still overrides retention.
See the [wire contract](../../reference/protocol/fetchrpc-v4.md) and
[pinned semantics](../../reference/protocol/websocket-semantics.md) for precise behavior and
explicit compatibility/resource differences.

## Managed Generations and Readiness

At startup the Host discovers app IDs under `paths.applications`. It needs
at least one app directory. Adding an ID requires a restart. Deploying a
version of a known app can happen while the Host is running.

The coordinator checks the app against Host policy, verifies the bundle,
captures Bindings and secrets, then checks capacity. It stages an immutable
generation. If warm-up, health checks or commit fail, the serving version
stays active.

| Signal | What it establishes |
| --- | --- |
| `--ready-fd` writes `1` | Recovery finished and the listener is open. Configured apps can still have no active version. |
| `POST /v1/deploy` returns 202 | The Host accepted an operation. Save its ID. |
| The operation is `active` for the expected version | Verify the public route. The durable record can precede the routing change. |

Poll the original operation within the deployment deadline. Resubmitting
can hide a failed rollout. The [Admin socket](../../reference/host-configuration.md#startup-and-operations)
checks the peer's UID on Linux and macOS or its user SID on Windows.

For measurements, the Host owns bind(0) continuously and the controller proves
that child's actual listener identity. Selecting and releasing a free port and
then asking the Host to bind is not an ownership guarantee.

## Security and Bindings

The local Host supports strict workers on Linux, macOS and Windows.
Set `--strict-sandbox on` to require the [native controls](../../reference/platform-support.md#strict-sandbox).
The runtime verifies them at READY. Managed workers always use strict mode.
Linux can also enforce namespaces and delegated cgroup v2 limits.

User authority,
Binding authority and process-wide seccomp/Landlock unions are distinct.
Trusted Binding filesystem/network profiles do not grant those resources to
User JavaScript. Native handles, runtime origins and Binding IDs remain checked
at every relevant operation; no shared JavaScript heap or native handle crosses
the runtime boundary.

The C API defaults to trusted operation: strict sandbox is off and when both
`egress_policy` and `capability_policy->net_policy` are `NULL`, all outbound Fetch
requests are denied (when `capability_policy != NULL`, `capability_policy->net_policy`
is mandatory and intersects with `egress_policy` whenever `egress_policy != NULL`). Unknown modules, schemas, fields, profiles,
invalid resources and forbidden `tjs:*` names fail closed. The Host retains
ownership, reparse/symlink, file-size and identity checks appropriate to each
platform; local development is not a reason to disable them.

[Capability policy](../../reference/security/capability-policy.md), [Binding design](../bindings/architecture-and-sandbox.md),
[Linux sandboxing](../../reference/security/linux-sandbox.md) and [security](../../../SECURITY.md) are the
normative security references.

## Verification

`embedded_worker_strict_sandbox` covers source and bytecode with a separate
worker and a self-spawned worker. `worker_nodejs_compat_contract` checks
compatibility flags and request isolation. The [Node.js upstream tests](../../guides/run-tests.md#run-the-upstream-suite) exercise the selected APIs through the Host.

[Release checks](../../reference/release-status.md) · [Performance measurements](../../reference/benchmarks.md) · [Original Host review](../../history/archives/2026-11-17/host-technical-design-review.md.txt)
