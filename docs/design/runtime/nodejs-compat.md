# Node.js compatibility and fetch listeners

The [application guide](../../guides/use-nodejs-compat.md) shows how to run
a bundle. This page describes v0.7.3. See [changes since v0.7.2](../../reference/web-conformance.md#changes-since-v072)
when upgrading an existing application.

## How the Host enables compatibility <a id="zero-overhead-opt-in"></a>

The Host compiles the effective flags for each `workerlet/app-v4` application.
Protocol descriptor v2 or later carries the capability bits.

| Flag | Capability | Effect in the User Runtime |
| --- | --- | --- |
| `nodejs_compat` | `WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT` (bit 11) | Adds built-ins, `Buffer`, `process`, `global`, immediate timers and Node timer handles. |
| `service_worker_syntax` | `WORKERLET_PROTOCOL_CAP_SERVICE_WORKER` (bit 12) | Enables `FetchEvent` and global fetch listeners. Requires `WORKERLET_PROTOCOL_CAP_MODULE_WORKER` for tail tasks. |

The flags are independent. Omit `compatibility.flags` to inherit Host
defaults or set it to `[]` to opt out. The Host checks the requested flags
against `maximums.compatibility.allowedFlags`. Trusted Bindings receive
neither capability.

### Startup and memory

With both flags off, the worker skips the compatibility globals and
Node bytecode. With `nodejs_compat` enabled, imports and
`process.getBuiltinModule()` share module instances.

In v0.7.3 the worker loads eight groups of core modules on demand. For
example, an import of `node:path` leaves the URL and assertion code unloaded.
A call to `gzipSync(data)` also avoids loading `node:stream`. Requesting
`{ info: true }` returns an engine along with the result and needs the
stream implementation. A streaming call such as `createGzip()` needs it too.

The [worker contract test](../../../tests/test_nodejs_compat.cc) checks which
modules load. See the [Linux comparison](../../reference/benchmarks.md#nodejs-module-loading)
for the effect on different workloads.

The worker uses the OS random number generator, mbedcrypto and vendored
implementations of the additional algorithms. The Host uses OpenSSL for its
own networking. Enabling `nodejs_compat` does not start a Node.js process.

## Request isolation

The permanent assertions live in [test_nodejs_compat.cc](../../../tests/test_nodejs_compat.cc).
Run `ctest --test-dir build -R '^worker_nodejs_compat_contract$' --output-on-failure`
after building the test target.

### Data and callbacks

- **Buffers (`BUF-ISO-01`).** `Buffer.allocUnsafe()` and
  `Buffer.allocUnsafeSlow()` zero-fill independent backing stores. Accessing
  `buf.buffer` cannot expose another request's slab.
- **Environment (`ENV-ISO-01`).** The Worker reads length-delimited values
  from the Host snapshot. It never looks up OS environment variables.
  Top-level code gets read-only access. A request can write up to 512 entries
  and 256 KiB in a private overlay. The overlay expires with its `RequestToken`.
- **Scheduling (`NEXTTICK-01`).** `process.nextTick()` uses `JS_EnqueueJob`.
  Jobs inherit the request token, async context, microtask budget and cancellation.
  Catchable callback exceptions go through `scoped_microtask_exception`.
- **Async context (`ALS-ISO-01`).** The Worker saves the `JSContext` snapshot
  with `JS_GetAsyncLocalSnapshot` and restores it with `JS_SwapAsyncLocalSnapshot`.
  Promises, async functions and generators, timers, `MessageChannel` and async
  key derivation callbacks carry the snapshot. Host bridge calls clear ambient
  context. Top-level `enterWith()` throws. `disable()` affects the current context.
- **Built-ins (`PROTO-ISO-01`).** Modules capture Web Streams, URI encoding,
  map iteration and typed-array operations at startup. They check options with
  `Object.hasOwn` and pass raw `ArrayBuffer` values through native bridges.

### Timers and async hooks

With `nodejs_compat`, the global `setTimeout()` and `setInterval()`
return `Timeout` handles. They support `ref()`, `unref()`, `hasRef()`,
`refresh()`, `close()`, `Symbol.dispose` and numeric conversion. A timer
that calls `unref()` cannot keep a finished request alive. The worker
cancels it at response completion or WebSocket upgrade. Refreshing a timer
uses its original request and async context (`TIMER-ISO-01`).

`setImmediate()` returns an `Immediate` handle with `ref()`, `unref()`
and `hasRef()`. Pass the handle to `clearImmediate()` to cancel the callback.

Enable `async_hooks.createHook()` during a request. Top-level `enable()`
throws. QuickJS-Turbo's `JS_SetPromiseHook` and the job queue route callbacks
to that request. Hook delivery preserves pending exceptions and cannot
extend a CPU deadline. The worker removes hooks when the request ends.
`AsyncResource` keeps its originating request generation (`HOOK-ISO-01`).

### State shared across requests

The worker can serve overlapping requests. Keep user data out of module
globals. The runtime isolates the following state for you.

| State | Lifetime |
| --- | --- |
| `process` and standard-stream listeners, exception capture callbacks | Changes inside a request expire with that request. |
| `buffer.INSPECT_MAX_BYTES`, stream high-water marks, `EventEmitter` defaults and `util.inspect.defaultOptions` | A handler can change its own defaults without changing a concurrent handler's view. |
| Console counters, groups and timers | Names belong to the current request. |
| `diagnostics_channel` | Top-level subscribers and stores remain available to later requests. Subscriptions made in a handler stay local, even on a cached channel. |

### Streams and compression

The worker uses the [Node.js v24.14.0 stream implementation](../../../js/node/streams/node_core.js)
and adapters. Use `Readable.fromWeb()` for a Fetch request body and
`Readable.toWeb()` for a Fetch response. The default high-water mark for
byte streams is 64 KiB. It controls when a writer should pause. It does
not cap total memory or output size.

`node:zlib` supports gzip, zlib-wrapped and raw deflate, automatic unzip,
Brotli and Zstandard. The worker links zlib 1.3.1, Brotli 1.1.0 and
single-threaded Zstandard 1.5.7. See the [Brotli example](../../guides/use-nodejs-compat.md#stream-a-brotli-response).

| Resource | Enforcement |
| --- | --- |
| Stream output (`ZLIB-STREAM-01`) | Each step produces at most `chunkSize` bytes. A full readable queue pauses production. The zlib streams support preset dictionaries and incremental flushes, including `Z_BLOCK`. |
| Output length (`ZLIB-QUOTA-01`) | `maxOutputLength` counts output across chunks. The default is the smaller of 32 MiB and `buffer.kMaxLength`. Exceeding it raises `ERR_BUFFER_TOO_LARGE`. |
| Codec memory | Native allocations count against the worker JS heap. The Zstandard decoder accepts `windowLogMax` up to 27 (128 MiB). Brotli decoding rejects large-window mode. A smaller heap can run out first. |

`reset()` starts a new compression state. Calling `close()` repeatedly
is safe. The Web `CompressionStream` formats remain separate from `node:zlib`.

### Cryptographic operations (`CRYPTO-SEC-01`)

| Operation | Supported APIs and limits |
| --- | --- |
| Hashes and key derivation | Hash and HMAC, SHAKE128/256, BLAKE2, PBKDF2, scrypt and HKDF |
| Symmetric operations | AES CBC, CTR, ECB and GCM, AES key wrap with and without padding (RFC 3394 and RFC 5649), and ChaCha20-Poly1305 |
| Signatures | RSA, RSA-PSS, ECDSA and Ed25519 |
| Keys | `KeyObject` import and export in PEM, DER and JWK formats where applicable. `generateKeyPair()` and `generateKeyPairSync()` support RSA, RSA-PSS, EC, Ed25519, Ed448, X25519, X448 and DH. |
| Key agreement | `DiffieHellman` and Weierstrass `ECDH` (`createECDH()`). The DH modulus limit is 4096 bits. |
| Unavailable operations | `crypto.diffieHellman()`, `Ed448` signing and verification, `Certificate`, `X509Certificate`, the RSA encrypt/decrypt helpers and `setFips()` throw `ERR_UNSUPPORTED_OPERATION`. |

AES-GCM accepts tags of 4, 8, 12, 13, 14, 15 or 16 bytes. The default is
16 bytes. Tags must match the configured `authTagLength`. ChaCha20-Poly1305
requires a 12-byte IV and a 16-byte tag.

`createPublicKey(privKey)` strips private material. `createPrivateKey(pubKey)`
rejects public keys. Memory and concurrency quotas bound key derivation.
Worker teardown cancels pending jobs and releases their request tokens.

### Fetch listeners (`SW-SYNTAX-01`)

The Host dispatches a trusted `FetchEvent` that extends `Event`. User-created
events have `isTrusted === false`. A listener must call `respondWith()` during
dispatch. The first successful call stops later listeners. A second call throws
`InvalidStateError`. The request's `ExecutionContext` tracks `waitUntil()` work.

Declared Bindings become read-only, non-enumerable globals. Name collisions
fail startup. Values from `permissions.env` stay off `globalThis`.

## Module lookup

The [module list](../../guides/use-nodejs-compat.md#check-your-dependencies)
groups all 30 names by task. The resolver in `src/common/node_builtin_modules.h`
recognizes both `node:buffer` and `buffer` as names for the same module.

For a reserved but unavailable built-in such as `node:fs`, `node:child_process`,
`node:http`, `node:tls`, `node:vm` or `node:worker_threads`, an import or
`createRequire().resolve()` fails with `ERR_UNSUPPORTED_NODE_MODULE`.
`module.isBuiltin()` recognizes the name. `process.getBuiltinModule()`
returns `undefined`.

## Porting from workerd

The [Linux reference build](../../../tests/fixtures/workerd-ws/reference-lock.json)
uses workerd `v1.20261010.1` with compatibility date `2026-08-20`.
It returns `Timeout` objects for `setTimeout()` and `setInterval()` even
with an empty flag list. In workerlet, the date alone never enables Node APIs.

| Feature | What changes when porting |
| --- | --- |
| Compatibility dates | Use `nodejs_compat` across all accepted dates. workerlet has no separate `nodejs_compat_v2` switch. |
| `node:net` | Keep IP validation. Replace socket use with an authorized transport such as Fetch for HTTP. |
| `node:crypto` | Check [operations and limits](#cryptographic-operations-crypto-sec-01) before selecting a library. An exported function can still throw `ERR_UNSUPPORTED_OPERATION`. |
| `FetchEvent.passThroughOnException()` | Return an explicit response on failure. workerlet has no implicit upstream origin. |
| `process.version` and Web globals | `process.version` reports `'v22.14.0'` (`process.versions.node === '22.14.0'`) while built-in behavior is verified against the Node.js v24.14.0 `test/parallel` selection. Startup captures Web Streams and `URLPattern` primordials (`PROTO-ISO-01`) and installs Node-compatible global adapters on `URLSearchParams`, `URL.prototype`, `URLPattern` (preserving `[Symbol.toStringTag]: 'URLPattern'`), `console`, `Event` and `SubtleCrypto.prototype.decrypt`. |
| `process.env` and `AsyncLocalStorage` | Move writes and `enterWith()` into request scope. Top-level environment reads are allowed. |
| Global timers | In v0.7.3, enable `nodejs_compat` before calling `.unref()` or `.refresh()`. The Web profile and published v0.7.2 SDK return numeric IDs. |
| Windows paths | `path.win32.normalize()` and `join()` handle reserved Windows device names on every OS. Path operations grant no filesystem access. |
| `Buffer.allocUnsafe()` | The buffer is zero-filled and has independent backing storage. |

[Supported modules](../../guides/use-nodejs-compat.md#check-your-dependencies) ·
[Worker entry and lifetime](module-worker-runtime.md) ·
[Protocol](../../reference/protocol/fetchrpc-v4.md)
