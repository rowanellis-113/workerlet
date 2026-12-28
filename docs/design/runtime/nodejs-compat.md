# Node.js compatibility and fetch listeners

[Enable the flags](../../guides/use-nodejs-compat.md) for a working app.
This page explains what the Host negotiates, how the worker isolates
requests and which APIs need porting.

## How the Host enables compatibility <a id="zero-overhead-opt-in"></a>

The Host compiles the effective flags for each `workerlet/app-v4` application.
Protocol descriptor v2 or later carries the capability bits.

| Flag | Capability | Effect in the User Runtime |
| --- | --- | --- |
| `nodejs_compat` | `WORKERLET_PROTOCOL_CAP_NODEJS_COMPAT` (bit 11) | Enables built-in imports and the globals `Buffer`, `process`, `global`, `setImmediate`, `clearImmediate`, and Node-compatible `Timeout`-returning `setTimeout`/`setInterval` (with `Symbol.toPrimitive` numeric coercion and real C-level `.unref()`). |
| `service_worker_syntax` | `WORKERLET_PROTOCOL_CAP_SERVICE_WORKER` (bit 12) | Enables `FetchEvent` and global fetch listeners. Requires `WORKERLET_PROTOCOL_CAP_MODULE_WORKER` for tail tasks. |

The flags are independent. Omit `compatibility.flags` to inherit Host
defaults or set it to `[]` to opt out. The Host checks the requested flags
against `maximums.compatibility.allowedFlags`. Trusted Bindings receive
neither capability.

### Startup and memory

With both flags off, the Worker skips the compatibility globals and Node
bytecode. With Node support enabled, the runtime loads built-ins from
read-only bytecode as needed. Imports and `process.getBuiltinModule()`
share module instances.

The Worker uses vendored mbedcrypto and Ed25519, pure-C implementations of
scrypt, BLAKE2, RFC 8032 Ed448, FIPS 202 SHAKE128/256, and RFC 3394/5649
AES-KW, pure-C compression libraries (`zlib 1.3.1` with `Z_PREFIX`/`Z_SOLO`,
`brotli 1.1.0` with `BROTLI_ENCODER_CLEANUP_ON_OOM=1`, and single-threaded
`zstd 1.5.7`), and the operating system random number generator. It has no
OpenSSL dependency.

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
- **Timers (`TIMER-ISO-01`).** With `nodejs_compat` enabled, `globalThis.setTimeout`
  and `globalThis.setInterval` return Node `Timeout` objects (`ref`, `unref`,
  `hasRef`, `refresh`, `close`, `Symbol.toPrimitive`, `Symbol.dispose`) so
  Node npm packages work without porting; pure-Web mode (`nodejs_compat` off)
  retains WHATWG numeric timer IDs. `.unref()` routes to txiki's C-level
  unreffed timer handle (`setTimeoutUnref`) so settled requests and `101`
  WebSocket upgrades cancel unreffed handles without poisoning the Worker.
  `.refresh()` is pinned to the timer's originating `RequestToken` generation
  and creation-time `AsyncLocalStorage` snapshot. Unlike `workerd`, which keeps
  numeric `globalThis.setTimeout` IDs even under `nodejs_compat`, workerlet
  returns `Timeout` objects with numeric `Symbol.toPrimitive` coercion so both
  Node `.unref()`/`.refresh()` callers and `clearTimeout(+id)` callers succeed.
- **Streaming compression (`ZLIB-STREAM-01` & `ZLIB-QUOTA-01`).** `node:zlib`
  streams (`Gzip`, `Gunzip`, `Deflate`, `Inflate`, `DeflateRaw`, `InflateRaw`,
  `Unzip`, `BrotliCompress`, `BrotliDecompress`, `ZstdCompress`,
  `ZstdDecompress`) use vendored pure-C `zlib 1.3.1` (`Z_PREFIX`, `Z_SOLO`),
  `brotli 1.1.0` (`BROTLI_ENCODER_CLEANUP_ON_OOM=1`), and single-threaded
  `zstd 1.5.7` with 100% of codec and buffer allocations routed through QuickJS
  `js_malloc_rt`/`js_free_rt`. Streams enforce chunk-bounded backpressure
  (`chunkSize` per step, pausing when `Readable` hits `highWaterMark`),
  incremental `Z_NO_FLUSH` through `Z_BLOCK`/`Z_FINISH` flushes, preset
  dictionaries, Zstd window-log caps (`<= 23`, 8 MiB) and Brotli large-window
  rejection, cumulative `maxOutputLength` (`ERR_BUFFER_TOO_LARGE`), `.reset()`,
  and idempotent `.close()` cleanup before GC.
- **Async hooks (`HOOK-ISO-01`).** `async_hooks.createHook()` binds to
  `quickjs-turbo`'s native `JS_SetPromiseHook` and per-job context envelopes
  with zero overhead when disabled. Hooks are isolated per `RequestToken`
  generation, preserve pending JS exceptions and CPU-timeout hard unwinds
  (`WORKERLET-D001`), and automatically uninstall when a request ends.
  `AsyncResource` instances pin their originating `RequestToken` generation so
  cross-request calls cannot leak another request's `AsyncLocalStorage` store.
- **Per-request mutable defaults.** `buffer.INSPECT_MAX_BYTES`,
  `stream.setDefaultHighWaterMark()`, `EventEmitter.defaultMaxListeners`,
  `EventEmitter.captureRejections`, `util.inspect.defaultOptions`,
  `diagnostics_channel` registries, `globalThis.console` timers/counters/groups,
  `process` EventEmitter listeners (including `prependListener`, `rawListeners`,
  `eventNames`, `setMaxListeners`, and `setUncaughtExceptionCaptureCallback`),
  and `process.stdin`/`stdout`/`stderr` listeners are all isolated in
  per-`RequestToken` C++-reclaimed bags or override slots cleared when the
  request ends.
- **Windows path safety (`CVE-2025-27210`).** `path.win32.normalize` and
  `path.win32.join` guard Windows reserved device names (`CON`, `PRN`, `AUX`,
  `NUL`, `COM1..9`, `COM¹..³`, `LPT1..9`, `LPT¹..³`, `CONIN$`, `CONOUT$`,
  including `\\?\COM1:` extended-device roots and trailing-dot prefixes)
  against directory traversal across all host platforms.
- **Engine / WinterTC upstream test exclusions.** Within the pinned Node.js
  `v24.14.0` `test/parallel` corpus (`564` runnable tests: `555` `expectedPass`,
  `5` `expectedRuntimeSkip`, `4` `expectedSandboxLimitSkip`, `0` `expectedFail`,
  `0` `excludedVacuous`), two non-isolate tests are explicitly excluded by
  design: `test-async-hooks-async-await.js` (V8 allocates an extra ECMAScript
  `thrownawayCapability` Promise on `await`, which `quickjs-turbo` elides) and
  `test-eventsource-disabled.js` (Workerlet ships WinterTC `EventSource`
  globally by default, whereas Node v24 gates it behind an experimental flag).

### Cryptographic operations (`CRYPTO-SEC-01`)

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

| Feature | What changes when porting |
| --- | --- |
| Compatibility dates | Use `nodejs_compat` across all accepted dates. workerlet has no separate `nodejs_compat_v2` switch. |
| `node:net` | Keep IP validation. Replace socket use with an authorized transport such as Fetch for HTTP. |
| `node:crypto` | Supports hashing/HMAC/SHAKE/BLAKE2, symmetric ciphers (`aes-*-cbc/ctr/ecb/gcm`, `aes128/192/256` aliases, `chacha20-poly1305`, RFC 3394/5649 AES-KW/KWP), KDFs (`pbkdf2`, `scrypt`, `hkdf`), `KeyObject` PEM/DER/JWK import/export, `generateKeyPair`/`Sync` (`rsa`, `rsa-pss`, `ec`, `ed25519`, `ed448`, `x25519`, `x448`, `dh` up to 4096-bit modulus ceiling), and `DiffieHellman`/`ECDH`. `X509Certificate` and `Certificate` remain unavailable (`ERR_UNSUPPORTED_OPERATION`). |
| `FetchEvent.passThroughOnException()` | Return an explicit response on failure. workerlet has no implicit upstream origin. |
| `process.env` and `AsyncLocalStorage` | Move writes and `enterWith()` into request scope. Top-level environment reads are allowed. |
| Global timers (`setTimeout` / `setInterval`) | Under `nodejs_compat`, `globalThis.setTimeout` and `setInterval` return Node `Timeout` handles with `.unref()`, `.ref()`, `.refresh()`, and numeric `[Symbol.toPrimitive]` coercion (while pure-Web workers retain numeric WHATWG IDs). Unrefed timers do not hold a request open past response completion. |
| `Buffer.allocUnsafe()` | The buffer is zero-filled and has independent backing storage. |

[Supported modules](../../guides/use-nodejs-compat.md#check-your-dependencies) ·
[Worker entry and lifetime](module-worker-runtime.md) ·
[Protocol](../../reference/protocol/fetchrpc-v4.md)
