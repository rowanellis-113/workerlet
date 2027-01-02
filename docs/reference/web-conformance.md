# Web conformance

workerlet implements `WORKERLET-MIN-2025-subset-v1`, a selected subset of ECMA-429.
The [capability matrix](#3-capability-tracking-matrix) lists the tests for
each API. A passing result covers the selected inputs and adaptations.

[Known differences](#2-conformance-deviations) · [Resource limits](#deployment-resource-policy) ·
[Review a public API change](#qualifying-public-api-changes) · [Run tests](../guides/run-tests.md)

## 1. Standard Source Lock

### WinterTC Alignment

Apps normally export `fetch(request, env, ctx)`. The Web profile covers
Fetch, EventSource, streams, URLs and URLPattern, text encoding, Web Crypto,
events, timers, messaging and selected WebAssembly APIs. The worker exposes
a frozen `navigator` with `navigator.userAgent === "workerlet-runtime"`.
[Node.js compatibility and fetch listeners](../guides/use-nodejs-compat.md)
are optional extensions.

| Source | Pinned input |
| --- | --- |
| ECMA-429 | [Minimum common web API, first edition, December 2025](https://ecma-international.org/wp-content/uploads/ECMA-429_1st_edition_december_2025.pdf) |
| PDF SHA-256 | `9f8abe3fa86517675cb8388b8b2b3a4024bb6d5d9e3467b89ae4013d20ae30b5` |
| WinterTC editorial source | `WinterTC55/proposal-minimum-common-api` at `fe94bc2b0e349d7aae635c27c653b5165039ab66` |
| [Web Platform Tests](../../tests/wpt/manifest.json) | `web-platform-tests/wpt` at `1985b47aa8972a970f005957f2bfa036da1787c6` |
| [Test262](../../tests/test262/manifest.json) | `tc39/test262` at `5ef1e5723be95296f36afb0386676fed0205869c` |

Use the published edition for normative text. Review changes to the
editor's draft, living standards and test revisions before adopting them.

### WPT Lock

Run each of the 175 selected paths in its own worker realm. CMake checks
the pinned commit. Build and CTest checks compare the selected files,
harness and transitive resources against their original bytes.

For HTML fixtures, extract the original inline script and use the WPT URL
as its source name. The document-scoped `promise-rejection-events.html`
harness remains outside the worker model (`WORKERLET-D005`). The worker
support source runs with two additional callback-count assertions. Each
delayed case must receive exactly one matching `rejectionhandled` event.
All upstream reason assertions stay intact.

### Test262 Lock (ES2022–ES2025)

The selected corpus has 80 upstream files and nine harness files. The
[runner](../../tools/run-test262-gate.mjs) checks their digests, then runs
strict and non-strict variants in fresh workers. Cross-realm cases,
`SharedArrayBuffer` and `Atomics` are outside the selection.

The [comparison ledger](../data/test262-differential-v060.json) records
160 matching results with workerd `v1.20261010.1`, compatibility date
`2026-08-20` and no flags. See [release status](release-status.md) for
the build under review.

### Evidence Layers

| Check | What it covers |
| --- | --- |
| `worker_p1_platform_contract` | workerlet's own process-level assertions |
| Adapted WPT | Upstream assertions and metadata with a worker harness, pinned resources and result transport |
| Host integration | IPC, lifecycle, network, limits and the C ABI |

Run each layer independently. The WPT adapter supports synchronous,
asynchronous and Promise tests. Unsupported harness operations fail
the batch. Test URLs, resource maps and rejection triggers stay in the
test realm.

The adapter concatenates classic scripts in a fixed order, removes duplicate
helper declarations and renames the illegal strict-mode rest parameter
`arguments` to `importArguments`. The constructor probe uses
`Reflect.construct` under `WORKERLET-D009`.

An expected failure needs the exact path, subtest, registered deviation,
error class and first diagnostic line. Only test-phase assertion failures
qualify. A timeout, cleanup error, different diagnostic or unexpected
pass fails the run. Reports retain each accepted failure and diagnostic.

The validator checks success fields and empty failure arrays, rejects
duplicate keys and invalid JSON scalars, and requires a positive subtest
count. Independent comparisons with `resources/testharness.js` cover
NaN, sparse arrays, exception subclasses and nested assertion failures.

### Selection and Exclusion

Use deterministic local fixtures. Preserve upstream tests. Every unexecuted
in-profile test needs a deviation or gap ID. Fix harness incompatibilities
separately. Window, Document, ServiceWorker and WASI fall outside this
profile. Include tentative tests only for an explicit, stable requirement.

### Update Process

Review the changes between pinned commits, run all three test layers,
check that vendor sources stayed clean and update both tables below.
CI rejects any WPT checkout that differs from the manifest.

## 2. Conformance Deviations

The [Web API design](../design/runtime/web-api-standards.md) describes
the default behavior. An open implementation gap blocks a conformance
claim for that capability. The [original comparison](https://github.com/rowanellis-113/workerlet/blob/1c5137df7edb10b3c1fefe83d2ea3325a6e090e4/docs/reference/web-conformance.md#2-conformance-deviations)
retains the detailed observations and closure dates.

| ID | API and status | Application impact | Verification |
| --- | --- | --- | --- |
| WORKERLET-D001 | Wasm exceptions excluded | `Tag`, `Exception` and `JSTag` are unavailable. | Enable engine support and pass the pinned JS API tests before expanding the profile. |
| WORKERLET-D002 | Wasm SIMD excluded | SIMD modules fail validation or compilation. | `WAMR_BUILD_SIMD=0`. A new profile needs passing SIMD tests. |
| WORKERLET-D003 | Console closed | Selected methods and namespace checks pass. | Preserve `console-is-a-namespace.any.js` and format tests. |
| WORKERLET-D004 | HR-Time verification open | A realtime clock jump affected a captured test. | Retain the failing window and test on a stable clock with the original tolerance. |
| WORKERLET-D005 | Rejection lifecycle coverage open | Worker cases pass. The document-scoped HTML harness remains untested. | Keep the constructor test, 36 worker cases and explicit HTML gap. |
| WORKERLET-D006 | Legacy encodings closed | Selected streaming, EOF and fatal cases pass for seven multibyte encodings. | Keep the pinned state-machine corpus. |
| WORKERLET-D007 | Web Compression Streams omit Brotli | Use gzip, deflate or deflate-raw. v0.7.3 also offers [Brotli via `node:zlib`](../guides/use-nodejs-compat.md#stream-a-brotli-response) with `nodejs_compat`. | Require Web API implementation and pinned tests to add Brotli to Compression Streams. |
| WORKERLET-D008 | Shared Wasm memory excluded | Threaded modules cannot rely on shared memory growth. | `WAMR_BUILD_SHARED_MEMORY=0`. Retain the specific expected failure. |
| WORKERLET-D009 | Proxy constructor probe provisional | QuickJS can reject a constructible Proxy target. | Retain the alternate IDL probe until the original passes. |
| WORKERLET-D010 | MessagePort closed | Call `start()` or assign `onmessage` to enable the FIFO task queue. | Keep initial-disabled, transfer and rejection ordering tests. |
| WORKERLET-D011 | GB18030 closed | Linux and Windows now use the same 207 ranges, U+E7C7 exception and 23,940-entry index. | Preserve all 275 cases, including the 18 corrected mappings. |
| WORKERLET-D012 | DOM events closed | Listener exceptions go to `reportError`. `currentTarget` resets after dispatch. | Keep EventTarget and rejection WPT plus locked workerd comparisons. |
| WORKERLET-D013 | Fetch headers closed | Iteration sees live mutations. Invalid ByteString input can throw. | Preserve both Headers WPT files, 99 contract cases and all 32 recorded differences. |

### Deployment Resource Policy

Operators should publish the limits that can reject otherwise valid inputs.

- Wasm linear memory is capped at 256 pages (16 MiB) and tables at 1024 elements.
  Live instances reserve their maximum linear memory plus a 512 KiB execution
  stack against a separate per-runtime budget of the smaller of 64 MiB and
  the configured JS heap limit. This can reject an instance before it grows.
  It does not account for every native allocation. The interpreter checks
  active request and Binding deadlines at intervals of 1,024 instructions.
  Dynamic Wasm compilation honors Host denials in both runtimes. Application
  denials apply only to the application runtime.
- Web Crypto PBKDF2 accepts at most 1,000,000 iterations and 65,536 output
  bytes. The product of iterations and output bytes must not exceed
  64,000,000. RSA generation accepts at most 4096 bits. Excess work is
  rejected before submission to the shared thread pool. These deployment
  limits apply to both application and Binding calls.
- Set `max_fetch_request_body_bytes` or `max_fetch_response_body_bytes`
  to cap aggregate egress bodies. Zero imposes no additional total limit.
- Sandbox setup and OS limits can reject startup or interrupt work.
  See [platform support](platform-support.md).

workerlet defines its own policies for WASI, module access, files, SQLite,
native sockets and process APIs. See [module permissions](security/module-permissions.md)
and [Binding permissions](security/binding-permissions.md) for availability.

#### Candidate qualification against v0.6.1

On Linux x86-64, the published v0.6.1 binaries and the v0.7.0 candidate
both passed all 42 standard checks and 46 design checks in
`tools/check-public-api.mjs`. All 36 repair assertions passed. The table
distinguishes changes from behavior already present in v0.6.1.

| Contract | v0.6.1 observation | Candidate and permanent check |
| --- | --- | --- |
| HTML MessagePort queue (`WORKERLET-D010`) | Posting A and B before assigning `onmessage`, then C immediately after, delivered ABC. All three Host modes passed. | `native_message_port_order_*` preserves Web ordering. `worker_nodejs_compat_contract` also checks that A, B and C retain their respective `AsyncLocalStorage` values. |
| Streams reader and workerlet response bridge | A custom `getReader()` returning `null` produced HTTP 500 and logged `[uninitialized]`. | `worker_response_stream_adversarial` requires a `TypeError` for GET and POST. The HTTP status stays 500. |
| Console formatting (`WORKERLET-D003`) | A throwing property getter left sibling values readable and the handler returned 200. | `wasm_policy_and_intrinsic_hardening` checks the `[Thrown: TypeError]` marker and readable fields in objects, arrays and errors. |
| Gzip members (RFC 1952 §2.2) | All eight native Fetch cases passed. `node:zlib` was unavailable. | `native_fetch_gzip_members` checks Fetch delivery. `worker_nodejs_compat_contract` checks that `gunzipSync` joins members, rejects a bad trailer and applies `maxOutputLength` to the combined result. |
| [Listener CORS](host-configuration.md#listener-cors) | Early 413 and 431 responses on reused connections repeated the preceding request’s allowed origin and credentials. | `host_managed_listener_contract` checks that neither 413 nor 431 inherits CORS headers from the prior request. |
| [Opt-in globals](../design/runtime/nodejs-compat.md#zero-overhead-opt-in) | All six optional globals were absent. The Host rejected `--compat-flag`. | `COMPAT-01` keeps them absent by default. `worker_nodejs_compat_contract` tests Node.js and FetchEvent dispatch with the flags enabled. |

The listener and native Fetch comparisons used local builds of the
v0.6.1 tag with the candidate test cases. Each listener case ran separately
on the prior build because its first failed assertion ends the suite.
The two 413 cases cover fixed-length and chunked bodies. The 431 case
covers oversized headers.

The following checks cover deployment policy and Binding contracts outside
the standards inventory.

| Contract | v0.6.1 observation | Candidate assertion |
| --- | --- | --- |
| Host and application engine policy in [Host configuration](host-configuration.md) | With a Host Wasm denial, the Binding validated and compiled the module. | `wasm_policy_and_intrinsic_hardening` requires false and CompileError for Host denial. The same test requires the Binding to return 42 under application-only denial. |
| [Binding SQLite](security/binding-permissions.md#sqlite) | A 17th connection opened. Single null and byte-array arguments failed. Excess BigInt values wrapped. | `worker_binding_sqlite` checks rejection, slot reuse, exact SQL values and integer range errors. |
| Instance and crypto limits above | A Binding with 64 MiB of heap created four instances with 256-page maxima and accepted 1,000,001 PBKDF2 iterations. | `worker_binding_sqlite` checks the fourth allocation fails, bounded computation times out, and excess PBKDF2 and RSA work rejects. |
| [Binding access](security/binding-permissions.md#files-and-native-work) | A canceled continuation could still access a file. | `worker_zero_binding_regression` checks denied reads and writes, successful close, bounded file reads and both preopen modes. |

The `worker_binding_v2` regression creates an instance with exported memory and
a function on each of ten requests. The v0.6.1 build returned ten successful
responses. At `31e6b90a`, requests four through ten returned HTTP 500. The
candidate returns HTTP 200 with the expected export values on every request.
The same suite requires clean shutdown with a hostname fetch pending in a
Binding shutdown hook.

The candidate also has a session-lifetime timer assertion in
`inspector_cdp_e2e` and network profile assertions in the Linux Binding
sandbox tests. No new standards deviations are proposed. Native macOS
evidence and prior-release results for every platform-specific check are
outstanding. These observations do not constitute signed release receipts.

### Application behavior

| Feature | Default or requirement |
| --- | --- |
| EventSource | Open in request scope. Each event is limited to 1 MiB. |
| Outbound HTTP | Connections can be reused when authority, TLS and egress checks match. |
| [Module Workers](../design/runtime/module-worker-runtime.md) | All `workerlet/app-v4` handlers receive `request`, frozen `env` and request-local `ctx`. |
| `ctx.waitUntil()` | Up to 64 registrations per invocation. The post-response deadline is at most 30s. |
| [Node.js built-ins](../guides/use-nodejs-compat.md) | Enable `nodejs_compat` in `workerlet/app-v4`. In v0.7.3, this also switches global timers to Node `Timeout` handles. |
| Legacy fetch events | `workerlet/app-v4` with `service_worker_syntax`. A successful `respondWith()` stops later listeners. |
| `navigator.userAgent` | `workerlet-runtime` |

### Node.js test coverage

The [upstream check](../guides/run-tests.md#run-the-upstream-suite) selects
**564 files across 20 test groups** from Node.js v24.14.0 `test/parallel`.
A group can cover several [built-in names](../guides/use-nodejs-compat.md#check-your-dependencies).
For example, `stream` covers Web Streams adapters and stream consumers.

| Outcome in the Linux strict sandbox | Files | Scope |
| --- | ---: | --- |
| Passed | 555 | Includes all 192 stream cases, 44 compression cases and 40 timer cases in the selection. |
| Skipped at runtime | 5 | Memory requirements, DES3 wrap, a Windows-only test, TTY support and Intl. |
| Expected limit rejection | 4 | Two deep async stacks and two oversized Buffer cases. Each must fail with a recognized limit error. |

We ran these tests on Linux with the [v0.7.3 test build](https://github.com/rowanellis-113/workerlet/commit/4ea55c6cbfc5b74bc9f62a61466f31ceb11cfbf5)
at `4ea55c6c`. The runner counts the four expected limit errors under
`fail` and verifies each cause. No unexpected failures occurred. This run
does not cover macOS, Windows or distributed binaries.

The [manifest](../../tests/node-compat/manifest.json) permits no ordinary
expected failures. The runner excludes tests that require unavailable
modules, OS fixtures, Node CLI options or engine-specific behavior.
For example, it omits a V8-specific Promise count on `await` and a test
that requires `EventSource` to be absent. The Web profile exposes
`EventSource`. Results apply to the selected files only.

### Changes since v0.7.2

The table below covers the [Node compatibility contract](../design/runtime/nodejs-compat.md)
with `nodejs_compat` enabled. The [worker regression suite](../../tests/test_nodejs_compat.cc)
checks request isolation and resource limits alongside the upstream groups.

| Contract | Published v0.7.2 | v0.7.3 | Permanent check |
| --- | --- | --- | --- |
| Global timers | Numeric IDs | `Timeout` handles support `ref()`, `unref()`, `refresh()` and numeric conversion. Web-only handlers keep numeric IDs. | `TIMER-ISO-01` and `timers` |
| Node streams | 16 KiB byte high-water mark. A bare `Transform` forwarded input. | 64 KiB. Supply a transform or use `PassThrough`. Adapters handle BYOB reads. | `PROTO-ISO-01` and `stream` |
| Compression | Buffered input with miniz. Brotli, Zstandard, dictionaries and `Z_BLOCK` were unavailable. | Incremental codecs pause on backpressure. `maxOutputLength` raises `ERR_BUFFER_TOO_LARGE` instead of `ERR_BUFFER_OUT_OF_BOUNDS`. A one-byte `Unzip` at EOF raises `Z_BUF_ERROR`. | `ZLIB-STREAM-01`, `ZLIB-QUOTA-01` and `zlib` |
| Buffers | `equals` and `concat` accepted `DataView`. A `NaN` length threw. | `DataView` raises `ERR_INVALID_ARG_TYPE`. `Buffer.from(ab, 0, NaN)` returns an empty buffer. `SlowBuffer` emits `DEP0030`. | `BUF-ISO-01` and `buffer` |
| Cryptography | Signing and verification with supplied keys. Key generation threw `ERR_UNSUPPORTED_OPERATION`. | Adds [key generation, DiffieHellman and Weierstrass ECDH key agreement, SHAKE, RFC 3394/5649 AES key wrap and multi-chunk AES-ECB](../design/runtime/nodejs-compat.md#cryptographic-operations-crypto-sec-01). | `CRYPTO-SEC-01` and `crypto` |
| Async hooks | Calling `createHook()` threw `ERR_UNSUPPORTED_OPERATION`. | Hooks belong to the enabling request. `AsyncResource` preserves the originating generation. | `HOOK-ISO-01` and `async_hooks` |
| Windows paths | `win32.normalize()` lacked checks for reserved device names. | `normalize()` and `join()` handle reserved names and extended device paths. `matchesGlob()` bounds brace translation. | `PATH-ISO-01`, `path` and the Windows device-name cases in the worker suite |
| Mutable defaults | Some listeners and defaults persisted across requests. | [Request-scoped state](../design/runtime/nodejs-compat.md#state-shared-across-requests) includes console counters, process listeners and handler subscriptions. | `events`, `console`, `process`, `diagnostics_channel`, `util` and `perf_hooks` |
| `process.version` and Web globals | `URLPattern` wrapper omitted `Symbol.toStringTag`. | `process.version` remains `'v22.14.0'` (`process.versions.node === '22.14.0'`) alongside the v24.14.0 test selection. `nodejs_compat` adapts `URLSearchParams`, `URL.prototype`, `URLPattern` (preserving `[Symbol.toStringTag]: 'URLPattern'`), `console`, `Event` and `SubtleCrypto.prototype.decrypt`. | `PROTO-ISO-01`, `url` and `worker_nodejs_compat_contract` |

**Web stream transfer also changes with the flag off.** In v0.7.2,
transferring a readable stream with `structuredClone()` raised
`DataCloneError`. v0.7.3 added `structuredClone()` transfer for readable,
writable and transform streams under the
[Streams transfer rules](https://streams.spec.whatwg.org/#rs-transfer)
(`STR-02` in `tools/check-public-api.mjs`). v0.7.4 unifies
`MessagePort.prototype.postMessage` and `structuredClone()` on one four-phase
atomic transfer engine so `MessagePort.prototype.postMessage` transfers
`ReadableStream`, `WritableStream` and `TransformStream`, and
`structuredClone()` transfers `MessagePort` (`STR-03` in
`tools/check-public-api.mjs`, `44/44` standards and `48/48` design checks).
The worker suite checks invalid brands, duplicate endpoints, atomic rollback,
immutable `ArrayBuffer` rejection and transfer of both ends of a transform.
See [stream ownership](../design/runtime/web-platform-core.md#transfer-a-stream).

## Qualifying public API changes

1. Name the changed input, output, exception, event sequence or resource
   lifetime. Cite the standard or workerlet contract. For a workerd difference,
   record its effect on applications and the review decision.
2. Add a permanent assertion. Use WPT for a matching standard, a real
   worker for JavaScript dispatch and a real peer for network delivery.
   Measure memory both in flight and after cleanup.
3. For a fix, run the prior release and the candidate. Check the failure
   state and a neighboring success case. Retain the seed and smallest
   reproducing sequence for stateful behavior.
4. Link the tests and results in the [PR checklist](../../CONTRIBUTING.md#pull-request-checklist).
   Record confirmed differences, approved deviations and missing evidence.
   Review additions and losses when inputs, harnesses or standards change.

### Run the public API check

Use the build directory containing both `workerlet` and `workerlet-core`.
For release checks, replace `vX.Y.Z` with the target tag.

```sh
node tools/check-public-api.mjs BUILD --output BUILD/public-api-contracts.json
node tools/check-public-api.mjs BUILD --release vX.Y.Z --output BUILD/public-api-release.json
```

[Testing validity](../../.github/workflows/testing-validity.yml) runs the
[driver](../../tools/check-public-api.mjs) on Linux, macOS and Windows.
It sends GET and body-bearing POST requests and checks both plain and
accessor-based `RequestInit` dictionaries. The report includes raw
observations, binary digests and totals by API family. Missing or unexpected
observations fail CI. Protocol, Binding VM and long-stream tests run separately.

### Add a rule or close a discrepancy

1. Give each [rule](../../tools/public-api-contracts.mjs) a stable ID,
   family, source, observation and independent expected result. For an
   approved departure from a standard, include `standardExpected`,
   the design decision and `impact`.
2. For a repair, record the released value, baseline tag and target release
   in `repair`. Verify the prior archive checksum and extracted binaries.
   Run the current probe against them and compare the new result with the
   [stored baseline](../../tools/public-api-baselines). Preserve the prior
   evidence when the probe changes.

   ```sh
   node tools/check-public-api.mjs OLD_BUILD \
     --capture-baseline vX.Y.Z --output new-baseline.json
   ```

3. While `open: true`, each path must reproduce the recorded behavior or
   the expected value. A third result fails. Set `open: false` in the same
   change once all paths pass. CI then rejects the old result. Removing a
   repair requires an inventory and evidence review.
4. Tags enforce repairs due by that release. Prereleases use the same
   major, minor and patch numbers. Report the inventory revision, results
   by family, approved deviations, missing tests and unavailable platforms.
   Count each rule once and mark zero denominators inapplicable.

| Metric | What counts | v0.7.0 Linux check |
| --- | --- | ---: |
| Standards alignment | Matches the standard on every required path | 42/42 |
| Design fidelity | Matches the documented design, including workerlet extensions | 46/46 |
| Regression protection | Due repairs with a recorded failure and a closed passing assertion | 36/36 |

These figures cover a local Linux build with `--release v0.7.0`.
`COMPAT-01` checks that the default Web worker omits the opt-in Node.js
and FetchEvent globals. A deliberate deviation can meet the design while
differing from the standard. See the [original qualification record](https://github.com/rowanellis-113/workerlet/blob/1c5137df7edb10b3c1fefe83d2ea3325a6e090e4/docs/reference/web-conformance.md#qualifying-public-api-changes)
for the first 14 repair receipts and archive digest.

### v0.7.1 public contract cutover (`capsid` -> `workerlet`)

Per [AGENTS.md](../../AGENTS.md) #1 and #11, `v0.7.1` renames all active public
contracts outright without legacy shims or fallback aliases:

- **Affected contracts**: Public C/C++ SDK (`include/workerlet/*`, `workerlet_*`
  ABI v8, `namespace workerlet`), CMake package (`find_package(workerlet 0.7.1
  EXACT CONFIG REQUIRED)` exporting `workerlet::runtime`), executable trio
  (`workerlet`, `workerlet-core`, `workerlet-compile`), app/host/binding configs
  (`workerlet.json`, `workerlet/app-v3`, `workerlet/host-v2`,
  `workerlet/binding-v1`), default path route (`/@workerlet/<app>`), JS built-in
  module namespace (`workerlet:*`), `navigator.userAgent` (`"capsid-runtime"` ->
  `"workerlet-runtime"`), Prometheus metrics (`workerlet_*`), and authenticated
  local bytecode sidecar magic (`WLBCAC02`, `memfd_create("workerlet-source")`).
- **Permanent assertions**: `cmake/test-workerlet-product-names.cmake`
  (case-sensitive lowercase `workerlet` + legacy name ban),
  `tests/package_consumer/` + `tests/test_package_consumer_controls.cmake`,
  `tools/check-public-api.mjs --release v0.7.1` (preserving all historical
  `repair` probe hashes; local WSL2 Linux x86-64 candidate verified `42/42` Web
  standard, `46/46` design fidelity, and `36/36` regression protection against
  prior published `v0.6.1`), `tests/test_host_local_bytecode_cache.cc`,
  `tests/test_local_bytecode_cache_e2e.mjs`, and `tests/audit-current-docs.mjs`.
- **Preserved historical evidence**: Pre-`v0.7.1` release notes,
  `docs/evidence/**`, `docs/history/**`, `tools/public-api-baselines/*.json`,
  SHA-256-locked `workerd` reference fixtures, and sealed `<= v0.7.0`
  `perf-archives` (`schema 1..4`) remain untouched per [AGENTS.md](../../AGENTS.md) #9.

### v0.7.2 managed Host and configuration contracts

The [Host configuration reference](host-configuration.md) defines these
contracts. They apply on Linux, macOS and Windows. C ABI v8 continues to
require explicit [Module Worker negotiation](embedding-api.md).

| Contract | Expected result | Permanent check |
| --- | --- | --- |
| File versions | Accept `workerlet/host-v3`, `workerlet/app-v4` and `workerlet/binding-v2`. Reject prior versions at `/apiVersion`. | `host_config`, `host_config_model`, `host_binding_manifest`, `host_binding_registry` and `host_binding_registry_win` |
| Handler arguments | The Host passes `request`, `env` and `ctx`. Only the owning request may register tail work. | `CTX-01` in `tools/check-public-api.mjs` |
| Storage defaults | Managed `--data-dir` fills omitted fields. Bindings remain opt-in. Bare trusted key names resolve under `keys/`. Reject `--data-dir` in local mode. | `host_managed_cross_platform` |
| Isolation | Validate every OS block. Only the active block changes the effective policy digest. Reject unsupported top-level requirements. | `host_config_model` and `host_managed_cross_platform` |
| Private storage | Verify ownership and file identities. Use `sha256-<hex>` on disk and `sha256:<hex>` in the API and active record. | `host_managed_fs` and `host_managed_cross_platform` |
| Service lifecycle | Signal readiness after recovery, authenticate local clients, deploy and roll back, drain on stop and preserve retirement on restart. | `host_managed_cross_platform` |

### v0.7.3 request lifetime and local paths

On v0.7.2 Linux and Windows x86_64, adding `ctx.waitUntil(Promise.resolve())`
to the inbound 101 echo handler caused `terminal continuation leak`.
Without that call the handler echoed the message and closed with code 1000.

| Contract | v0.7.3 behavior | Permanent check |
| --- | --- | --- |
| [Inbound WebSocket](protocol/websocket-semantics.md#close-and-lifetime) | Publish tail completion after the HTTP response settles, even when the promise resolves first. | `module_worker_tail_lifecycle` cases D–F |
| [Request cleanup](../design/runtime/module-worker-runtime.md#cancellation-and-cleanup) | Return the request token on all five cancellation and timeout paths. | `module_worker_tail_lifecycle` repeats requests beyond the 64 cached slots. |
| [Local Host](../guides/run-application.md#run-the-local-host) | Reject a symbolic link passed as `--app-dir` on POSIX even when the path ends in a slash. | `host_local_workerlet_policy` |

[Run the upgrade and path tests](../guides/run-tests.md#check-an-upgrade-with-background-work)
to check the fixes. The [echo example](../guides/use-websockets.md#important-inbound-behaviors)
shows the normal connection lifecycle. The [Linux stream tests](benchmarks.md#websocket-and-sse-stability)
measure delivery, memory and descriptor cleanup separately.

[Run the Host checks](../guides/run-tests.md#managed-host) ·
[Platform requirements](platform-support.md) ·
[Published build evidence](release-status.md#verify-the-published-build)

### v0.7.4 robustness, sandbox, and stream-transfer contracts

Per [AGENTS.md](../../AGENTS.md) #11, the table below records every observable
public contract change or defect repair introduced between published `v0.7.3`
and `v0.7.4`. C ABI v8, FetchRPC v4, Binding RPC v2, and the
`workerlet/host-v3` / `app-v4` / `binding-v2` schemas remain unchanged.

| ID | Affected contract & design/standard reference | Prior `v0.7.3` behavior | `v0.7.4` candidate behavior | Permanent assertion |
| --- | --- | --- | --- | --- |
| `R-01` | Binding request duplicate-ID rejection ([Binding RPC v2](../design/bindings/rpc-v2.md)) | `compile_effective_bindings()` ran `std::binary_search` on an unsorted `std::vector`, causing Debug STL abort or missed duplicate IDs when requests arrived out of order. | Uses `std::unordered_set` for exact O(1) duplicate detection regardless of declaration order. | `host_binding_compile` (unordered duplicate ID regression) |
| `R-02` | `queueMicrotask` & timer/callback CPU-timeout & `Runtime.terminateExecution` hard-unwind (`WORKERLET-D001`, [HTML Microtasks](https://html.spec.whatwg.org/multipage/webappapis.html#microtask-queuing)) | `js_microtask_job` and `call_handler` called `JS_GetException()` before checking `JS_IsHardUnwindActive()`, clearing the one-shot unwind flag; uncaught Binding timer errors or libuv hard-unwinds called `TJS_Stop(qrt)`. | Returns `JS_EXCEPTION` / dispatches the hard-unwind hook before reading any exception, and installs a Binding timer exception hook so the shared Worker loop stays alive. | `quickjs_hard_unwind_contracts`, `worker_p1_platform_contract`, & `worker_nodejs_compat_contract` |
| `R-04` | Windows managed `healthCheck` probes, exclusive TCP listeners, Admin `AF_UNIX` token hardening, & loopback IPC socketpair ([Host configuration](host-configuration.md)) | `worker_supervisor.cc` gated active `healthCheck` polling behind `#if !defined(_WIN32)`, Windows TCP listeners set `SO_REUSEADDR`, Admin `AF_UNIX` checked only `TokenUser` SID with empty-SID fallthrough, and Win32 loopback `socketpair` leaked handles on `_open_osfhandle` failure. | Runs active `healthCheck` probes on Windows, sets `SO_EXCLUSIVEADDRUSE` on Windows data-plane / `--inspect` / loopback socketpair listeners, rejects Restricted/AppContainer/Low-IL/empty-SID Admin `AF_UNIX` peers, ignores `SIGPIPE` / sets `SO_NOSIGPIPE`, and scales Apple Silicon Mach CPU ticks via `mach_timebase_info`. | `host_managed_executable_active_health_recycles_unhealthy`, `host_admin_socket_mode`, `host_admin_peer_credentials`, `host_admin_global_authorization`, `worker_package_smoke` (managed `healthCheck`), `worker_spawn_rollback`, & `host_managed_cross_platform` |
| `R-05` | Pure Web `console` isolation & unified User Timing timeline ([WHATWG Console](https://console.spec.whatwg.org/), [W3C User Timing L3](https://w3c.github.io/user-timing/)) | Pure Web workers stored `consoleCounts`/`consoleTimers`/`consoleGroupDepth` globally across requests, and loading `node:perf_hooks` split `performance.mark()` storage from Web `performance`. | Scopes pure Web `console` counters/timers/group depth (with bounded nesting) per request, keeps `PerformanceObserver` state in a primordial `WeakMap` so cleanup cannot run user setters, and shares one per-request User Timing store across Web and `node:perf_hooks`. | `body_bytes_formdata_and_console`, `scheduler_abort_and_user_timing`, & `worker_nodejs_compat_contract` |
| `R-08` | Packaged Host outbound `wss://` & Worker `fetch('https://...')` OS trust store without `SSL_CERT_FILE` ([WebSocket semantics](protocol/websocket-semantics.md)) | Static release OpenSSL builds used non-system `--openssldir` with no OS root-store fallback, macOS short-circuited Keychain trust settings, and Host did not forward `SSL_CERT_FILE` into Worker `fetch()`. | Falls back to OS trust stores (Windows CryptoAPI `ROOT` with Server-Auth EKU / disallowed / expiry filtering, macOS User/Admin/System Keychain `SecTrustSettings` merge with Deny filtering + `/etc/ssl/cert.pem`, Linux CA bundle paths), propagates `SSL_CERT_FILE` into Worker TLS contexts (fail-closed on invalid explicit path), uses neutral `--openssldir`, and rejects build-root/runner/SDK path leaks in packages. | `host_dns_dialer_lifecycle` & `worker_package_smoke` (`smoke_tls_probe.mjs` positive+negative TLS + `package_leak_scan.py`) |
| `R-09` | `WebSocket 101` + `nodejs_compat` generation ownership ([WebSocket semantics](protocol/websocket-semantics.md#close-and-lifetime), [Node.js compatibility](../design/runtime/nodejs-compat.md)) | Per-frame WS tokens changed `generation` and cleared `process.env`, silently invalidating timers, `Immediate`, `AsyncResource`, and env lookups after frame 1. | Resolves connection `origin_generation` for WS tokens and defers `clear_request_env` until connection teardown. | `worker_nodejs_compat_contract` (WS 101 + `nodejs_compat` multi-frame regression) |
| `R-10` | Windows trusted Ed25519 key TOCTOU, parent-junction, & DACL verification ([Host configuration](host-configuration.md)) | Windows `fstat_identity()` used `_fstat64` (`st_ino == 0`, 1s timestamps, no `ChangeTime`, no parent-junction or post-read DACL check), failing open on same-second or weak-ACL tampering. | Uses `GetFileInformationByHandle` (64-bit `FileIndex` + 100ns timestamps), `FileBasicInfo.ChangeTime`, parent-directory reparse checks, and post-read non-owner write DACL verification. | `host_artifact_safe_read` & `host_trusted_key_store` (Windows tamper/ACL cases) |
| `R-11` | Windows/macOS strict sandbox FS, UTF-16 spawn, console drain, `.tmp` fail-closed, & RO source section ([Embedding API](embedding-api.md), [Managed Host](../guides/deploy-managed.md)) | ANSI `CreateProcessA` failed on Unicode/`>260`-char paths, non-inheritable stdio handles caused `win32=87`, `workerlet:fs` failed on Windows directories & macOS `/tmp`/`/var`/`/etc`, 8.3 short names bypassed Windows `DENY`, `CTRL_CLOSE_EVENT` returned before drain, `.tmp` errors were ignored, and `borrowed_source_handle` accepted writable `PAGE_READWRITE` sections. | Migrated spawn/CLI paths to UTF-16 with inheritable-stdio filtering and `BUILTIN\Users` ACL diagnostics, fixed Windows directory `fs.stat()` and `GetFinalPathNameByHandleW` 8.3 policy verification, canonicalized macOS `/tmp`/`/var`/`/etc` to `/private/...`, synchronized `CTRL_CLOSE_EVENT` drain, failed closed on `.tmp` checks, and rejected `FILE_MAP_WRITE` sections in both `workerlet_worker_spawn_ex` and `map_borrowed_source`. | `embedded_worker_strict_sandbox`, `worker_sandbox_enforcement`, `worker_zero_binding_regression`, `host_managed_recovery_*`, `host_parent_stop_single-worker_*`, `host_parent_stop_static-pool_*`, & `host_parent_stop_managed_ctrl-break` |
| `R-12` | Public C++ SDK `workerlet::Worker` / `workerlet::Error`, `LocalDevHost` paths, `DecompressionStream`, `formData()`, `nodejs_compat`, & relocatable macOS packages ([Embedding API](embedding-api.md), [WHATWG Compression Streams](https://compression.spec.whatwg.org/), [WHATWG Fetch](https://fetch.spec.whatwg.org/#dom-body-formdata)) | `workerlet::Error` dropped `workerlet_last_error()` detail, `workerlet::Worker` lacked request/lifecycle wrappers, `DecompressionStream` missed `flush()` / split gzip trailers / trailing-junk `TypeError`, `formData()` misparsed `filename`-first / unquoted params / padded boundaries, macOS `workerlet-targets.cmake` leaked Xcode `.sdk` paths & ELF `$ORIGIN`, and `node:url`/`stream/web`/`buffer` missed Node 22+ exports. | Appends `workerlet_last_error()` detail, completes `workerlet::Worker` C++ wrappers and `--` CLI stop, enforces WHATWG `DecompressionStream` `flush()` / split trailer / trailing-junk `TypeError`, fixes `formData()` parameter & boundary parsing, supports relative subdirectory `entry` paths & percent-encoded `file://` URLs, exports relocatable `-framework` flags & `@loader_path/../lib` on macOS, and adds `fileURLToPath(..., { windows })`, missing `node:stream/web` classes, and `node:buffer` `File`. | `cpp_runtime_wrapper`, `decompression_stream_contract`, `structured_clone_unification_contract`, `worker_package_smoke`, & `worker_nodejs_compat_contract` |
| `STR-02` / `STR-03` | Unified `structuredClone()`, `MessagePort.prototype.postMessage()`, & Wasm `Memory`/`Table` lifetime and active-segment semantics ([WHATWG Streams](https://streams.spec.whatwg.org/#transferable-streams), [WebAssembly JS API §4.6](https://webassembly.github.io/spec/js-api/#memories)) | `MessagePort.prototype.postMessage` rejected stream transfer, `structuredClone()` rejected `MessagePort` and native `Error` while collapsing `Blob`/`File`/`CryptoKey` and non-cloneable Web IDL objects to `{}`, `WebAssembly.Memory.prototype.buffer` could be transferred/UAF'd across GC, and imported `Memory`/`Table` overwrote active `(data)`/`(elem)` segments. | Both APIs share one four-phase atomic transfer engine (`js/structured-clone.js`) supporting streams, `MessagePort`, built-in `Error` subclasses, `Blob`, `File`, `CryptoKey`, and length-tracking RAB views while throwing `DataCloneError` on non-cloneable Web IDL objects and non-detachable `WebAssembly.Memory` buffers; `tjs_wasm_instance_finalizer` detaches linear memory before deinstantiation and preserves pre-existing imported `Memory`/`Table` content across active `(data)`/`(elem)` segments. | `STR-02` & `STR-03` in `tools/check-public-api.mjs` (`44/44` standards, `48/48` design), `structured_clone_unification_contract`, `wasm_policy_and_intrinsic_hardening`, `worker_p1_platform_contract`, & `worker_wasm_minimal` |

## 3. Capability Tracking Matrix

Require both the selected tests and process integration checks before
claiming coverage. The matrix describes the pinned suites. Consult the
[release status](release-status.md) for evidence on a particular build.

| Capability group | Spec/conformance evidence | Process evidence | Status |
| --- | --- | --- | --- |
| Global surface and txiki isolation | versioned profile manifest | `worker_global_surface`, module denial, `worker_p1_platform_contract` | Selected surface and isolation pass |
| Event and rejection reporting | 3 EventTarget files, 4 AbortSignal files, `reportError`, `PromiseRejectionEvent` constructor, `promise-rejection-events.js` (36/36) | `worker_p1_platform_contract`, `scheduler_abort_and_user_timing`, and `worker_wpt_*` | All selected EventTarget, AbortSignal, `PromiseRejectionEvent`, and `promise-rejection-events.js` WPT files pass (`WORKERLET-D012` closed); document-scoped HTML lifecycle remains under `WORKERLET-D005` |
| Timer, microtask, and Scheduler | 2 timer files, 1 `queueMicrotask` file, 1 `Scheduler` file | `worker_p1_platform_contract`, `engine_permissions_and_top_level_io`, `scheduler_abort_and_user_timing` | Pass (`scheduler.wait` and request-scoped timers verified) |
| Encoding | 39 pinned files, including Web IDL, stream, legacy multibyte corpus | `worker_p1_platform_contract` | Selected corpus passes; WORKERLET-D006 closed |
| URL / URLPattern | 20 URL / URLSearchParams / URLPattern files | `worker_p1_platform_contract`, `body_bytes_formdata_and_console` | 20/20 files pass, including URL constructor/origin vectors, WHATWG `application/x-www-form-urlencoded` byte parsing, and Web IDL `record<USVString, USVString>` semantics |
| Streams / MessageChannel | 17 Streams, 4 MessageChannel/Port files | `worker_p1_platform_contract`, `worker_wpt_*`, `worker_long_stream_memory_smoke`, `worker_long_stream_sse_smoke`, `fetch_and_api_contracts` | 21/21 selected WPT files pass (`WORKERLET-D010` closed). The Linux x64 candidate stayed within the measured open-heap allowance (`0 B` excursion above 20k) across five 80,000-chunk SDK pipelines. Both local and managed Linux Hosts delivered 80,000 ordered SSE events with separate Host/Worker sampling and demonstrably stalled the producer under real loopback TCP backpressure. |
| Blob / File / FormData | 10 Blob/File files, 9 FormData files | `worker_p1_platform_contract`, `fetch_and_api_contracts`, `body_bytes_formdata_and_console` | 19/19 WPT files pass; `.bytes()`, `[Clamp] long long` `slice()`, `EndingType` validation, FormData multipart/url-encoded/LF-preserving serialization, and Blob snapshot isolation verified |
| Compression | compression-stream and pinned resources | `worker_p1_platform_contract` | gzip/deflate/deflate-raw pass; brotli is WORKERLET-D007 |
| Console | 4 Console namespace, label, and symbol WPT files | `worker_p1_platform_contract`, `body_bytes_formdata_and_console` | 4/4 WPT files and `%s/%d/%i/%f/%o/%O` cycle-safe formatting pass; WORKERLET-D003 closed |
| Web Crypto | 11 getRandomValues, randomUUID, digest, AES-CBC/CTR/GCM, HMAC, ECDSA, Ed25519, and CryptoKey WPT files | `worker_p1_platform_contract` | 11/11 files and digest/cipher/sign/verify process behavior pass |
| Fetch | 17 Headers, Body, Request and Response files | Direct Fetch, HTTP/HTTPS, cancel, network policy, `headers_compatibility_actual_vms`, `headers_fastpath_boundaries_actual_vm`, `worker_p1_platform_contract`, `fetch_and_api_contracts`, `body_bytes_formdata_and_console` and `fetch_seeded_sequences` | 17/17 selected files pass. WORKERLET-D013 is closed. |
| Performance | 2 HR-Time (`basic`, `monotonic-clock`) and 14 User Timing Level 3 files | `worker_p1_platform_contract`, `engine_permissions_and_top_level_io`, `scheduler_abort_and_user_timing` | 16/16 selected HR-Time and request-local User Timing WPT files pass, with Unix Epoch `performance.timeOrigin` and bounded 256-entry per-request User Timing timelines. `WORKERLET-D004` remains open for host `CLOCK_REALTIME` NTP jump sensitivity. |
| WebAssembly subset | 12 compile/instantiate/validate, Memory/Table/Global and streaming files | `worker_wasm_minimal` and shared/exported resource regressions | 12/12 files pass; WORKERLET-D001/002/008 are accepted exclusions |
| ECMAScript ES2022–ES2025 core | 80 pinned Test262 files (160 strict/non-strict runs) and `docs/data/test262-differential-v060.json` | `test262_es2022_es2025_gate`, `test262_differential_contract_controls` | 160/160 runs pass with 160/160 parity against locked `workerd v1.20261010.1` |
| Host capability policy (non-conformance extension) | capability manifest, module contract, policy/audit/parser and fuzz | permissions, utility, env, system, storage, stdio, fs real worker contracts, per-module denial matrix and final binary audit | ABI v8 / policy v2 three-layer gates pass; the twelve `workerlet:` modules can be authorized item by item, with known deferred modules and operations staying `unavailable` |

The [WPT manifest](../../tests/wpt/manifest.json) lists one expected
failure, shared WebAssembly memory growth (`WORKERLET-D008`). Keep upstream
assertions unchanged.

### Differences from the pinned workerd build

| Area | workerlet behavior | Application impact |
| --- | --- | --- |
| MessagePort | A disabled FIFO queue starts on `start()` or `onmessage` assignment. Delivery uses tasks. | Call `start()` when registering listeners with `addEventListener()`. The pinned workerd build delivers via Promise microtasks. |
| Headers | Iteration is live, sorted and combined. Names must be valid HTTP tokens and values obey ByteString conversion. | Mutating during iteration can affect later entries. Invalid names and values can throw. |
| WebSocket | The Host owns framing and checks fragmented UTF-8. Invalid text closes with 1007. | Use [WebSocket semantics](protocol/websocket-semantics.md) for client states and close codes. |

The [comparison profile](../../tests/wpt/workerd-default-profile-v2.json)
preserves five historical differences covering rejection events, MessagePort
and Headers. It pins the binaries, compatibility settings, WPT inputs and
original digests. The ordinary suite checks standard behavior independently.

The [Headers fixtures](../../tests/fixtures/workerd-headers.mjs) retain 99
cases. The [contract check](../../tools/headers-contract.mjs) distinguishes
32 expected differences from 67 matches. Separate boundary tests cover
ASCII names and values, empty names and ByteString rejection.

### Fetch behavior

The [original Fetch review](../history/v0.4.3/execution-plan.md) covers
the first 33 rules. The [independent verification](../history/v0.4.3/execution-plan.md#12-r6-sign-off-review)
records the release evidence for those changes.

| Contract | Behavior |
| --- | --- |
| `REQ-09–12` | Explicit stream uploads reject `keepalive: true`. A copy inheriting an unread stream in `cors` mode accepts it. Streams with null source reject `no-cors`. String and Blob sources survive reads of `.body` and copies. |
| `REQ-13` | Each clone keeps its source metadata in a private WeakMap entry. Subclass getters cannot affect unrelated requests. |
| `REQ-14–19` | Copying transfers a body through an identity TransformStream. The source locks immediately without calling a subclass's `getReader()`. EOF, error or completed cancellation releases it. All wrappers see the disturbed stream. |
| `BODY-05` | An absent multipart body rejects `formData()` with `TypeError` and keeps `bodyUsed === false`. |

workerlet serializes empty FormData with a closing multipart delimiter so it
round-trips through `new Response(new FormData()).formData()`. The upstream
empty-body text tests expect zero bytes. See the [multipart decision and
54 unselected files](../history/v0.4.3/execution-plan.md#13-unselected-fetch-wpt-classification-empty-formdata-disposition-and-local-ga-evidence)
for the RFC references, Node.js comparison and 25 standalone runs.

### Porting from workerd `v1.20261010.1`

- **Check the timer type.** At compatibility date `2026-08-20`, workerd
  returns `Timeout` objects by default. In workerlet v0.7.3, [enable
  `nodejs_compat`](../design/runtime/nodejs-compat.md#porting-from-workerd)
  if a package calls `.unref()` or `.refresh()`.
- **Clone before reading.** A disturbed body throws `TypeError` on
  `clone()`, including after EOF or lock release (`BODY-03`). The pinned
  workerd build returned an empty clone for an unlocked, used response.
- **Choose the request mode.** `no-cors` restricts methods to GET, HEAD
  and POST and drops headers outside the safelist (`HDR-01`). Use `cors`
  or `same-origin` for custom headers.
- **Construct redirects with custom headers.** Headers on `Response.error()`,
  `Response.redirect()` and their clones are immutable (`RES-03`, `RES-04`).

### Transport and Binding limits

workerlet preserves URLs and the `cache`, `keepalive`, `referrerPolicy`,
`integrity` and `duplex` fields. `only-if-cached` requires `same-origin`.
Outbound Fetch has no HTTP cache store or response-body SRI enforcement.

Binding RPC transfers the method, URL, headers, body and referrer.
The [Binding VM test](../../tests/test_fetch_and_api_contracts.mjs) checks
the projection, read-only response status and app behavior with zero and
one Binding.
