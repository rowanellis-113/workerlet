# Use Node.js APIs in a Worker

If an npm dependency imports `node:buffer`, `node:stream` or another
[supported built-in](#check-your-dependencies), enable `nodejs_compat` for
that app. Bundle the package before deployment. QuickJS-Turbo runs the
bundle inside the worker process.

The [v0.7.2 SDK](install-packages.md) runs the Base64 example. For the
[new stream, timer and crypto APIs](#what-changes-in-a-source-build),
[build the Host and worker](build-from-source.md) from this checkout.
Published packages report `0.7.2`; source builds from this checkout report
`0.7.3`. Keep the executables together and check the build's source
revision when comparing behavior.

## Run a Worker

Create two files in an empty directory. Save the application manifest as
`workerlet.json`.

```json
{
  "apiVersion": "workerlet/app-v4",
  "compatibility": {
    "flags": ["nodejs_compat"]
  }
}
```

Save the handler as `bundle.mjs`.

```js
import { Buffer } from 'node:buffer';

export default {
  fetch() {
    const bytes = Buffer.from('workerlet');
    return new Response(bytes.toString('base64'));
  },
};
```

Run the Host from that directory.

```sh
workerlet --app-dir . --listen 127.0.0.1:8080 --ready-fd 1
```

In a second terminal, run `curl -fsS http://127.0.0.1:8080/`. The response
should be `d29ya2VybGV0`, the Base64 encoding of `workerlet`.

To try the same handler without editing an existing app manifest, pass
the flag on the command line. Stop any Host already using port 8080.

```sh
workerlet --app-dir . --listen 127.0.0.1:8080 --compat-flag nodejs_compat
```

## Choose the flags

| Your application | Flags |
| --- | --- |
| Exports a Web `fetch` handler and uses only Web APIs | `[]` |
| Imports Node built-ins or expects `Buffer` or `process` | `["nodejs_compat"]` |
| Registers a global `fetch` listener | `["service_worker_syntax"]` |
| Uses both Node built-ins and a global listener | `["nodejs_compat", "service_worker_syntax"]` |

In `workerlet/app-v4` both flags are optional. Use either one or both.
For a local test, repeat `--compat-flag` for each option.

When a Host configuration is present, omitting `compatibility.flags` inherits
`defaults.compatibility.flags` from `host.json`. Set `"flags": []` to opt out.
The Host rejects flags outside `maximums.compatibility.allowedFlags`.
The optional `compatibility.date` accepts dates from `2020-01-01` through
`2030-12-31`. The date alone cannot enable a flag.

## Bundle a TypeScript app

If your app uses npm packages, bundle them before starting the Host. This
example uses Hono and `node:buffer`. Keep the same `workerlet.json` as above
and save the following file as `src/index.ts` in a new project.

```ts
import { Hono } from 'hono';
import { Buffer } from 'node:buffer';

const app = new Hono();

app.get('/encode/:text', (c) => {
  const text = c.req.param('text');
  return c.text(Buffer.from(text).toString('base64'));
});

export default app;
```

Run these commands from the project root. The build puts Hono in
`bundle.mjs` and leaves imports beginning with `node:` for workerlet.

```sh
npm install hono@5.0.5
npm install --save-dev esbuild@0.28.1
npx esbuild src/index.ts \
  --bundle --format=esm --platform=neutral \
  --conditions=workerd,worker \
  --target=es2022 '--external:node:*' \
  --outfile=bundle.mjs

workerlet --app-dir . --listen 127.0.0.1:8080
```

In a second terminal, check the response.

```sh
curl -fsS http://127.0.0.1:8080/encode/workerlet
# d29ya2VybGV0
```

Rebuild and restart the Host after changing `src/index.ts`. Deploy only
`bundle.mjs` and `workerlet.json` for this example. The worker needs neither
`node_modules` nor a Node.js installation.

### Run the npm package tests

The [test app](../../tests/fixtures/nodejs_compat_packages.mjs) imports ten
packages. Six declare a `workerd` or `worker` export. The test checks the
entry points esbuild actually selected for two sets of conditions.

| Package | `workerd,worker` | `worker` |
| --- | --- | --- |
| `h3`, `srvx` | Cloudflare | Generic |
| `react-dom/server` | Edge | Browser |
| `solid-js` | Server | Server |
| `node-fetch-native`, `ofetch` | Native fetch and web client | Native fetch and web client |

The app reads a split UTF-8 stream with `get-stream`, parses CSV with
`csv-parse`, then routes a request through H3 and renders the result with
`react` and `react-dom`. Each response includes a 16-character ID from
`nanoid`. The test checks the ID format, parsed rows and escaped HTML.

From the repository root, [build the Host and worker](build-from-source.md)
in `build-release`. Run `npm test` to check both bundles on Node.js and workerlet.
For another build directory, use `npm test -- --build-dir build-dev`.

CI also runs both bundles on the pinned workerd build. To repeat that comparison
with the [locked Node.js version](build-from-source.md), run

```sh
node tools/workerd-reference.mjs install build-release/workerd
npm test -- --workerd build-release/workerd
```

For upstream coverage, [run the Node.js test suite](run-tests.md#nodejs-compatibility).
The npm tests check complete bundles. The upstream tests exercise individual
APIs inside the worker.

## What changes in a source build

The changes below apply to this checkout after v0.7.2. They use the same
`nodejs_compat` flag. No new compatibility date is required.

| API | What to check |
| --- | --- |
| Global timers | `setTimeout()` and `setInterval()` now return handles with `.unref()`, `.ref()` and `.refresh()`. Use `clearTimeout(handle)` directly. Convert with `+handle` only when a library requires a number. |
| Node streams | Use `PassThrough` for an unchanged stream. A bare `Transform` needs a `_transform` implementation. The default byte high-water mark increased from 16 to 64 KiB. |
| Compression | `node:zlib` adds Brotli, Zstandard, preset dictionaries and incremental flushes. Handle `ERR_BUFFER_TOO_LARGE` when output exceeds `maxOutputLength`. |
| Request tracing | Enable `createHook()` inside `fetch`. Prefer `AsyncLocalStorage.run()` when all you need is a request ID across `await`. |
| `node:crypto` | Check the [supported operations](../design/runtime/nodejs-compat.md#cryptographic-operations-crypto-sec-01) before porting. Certificate inspection remains unavailable. |

### Stream a Brotli response

Keep the manifest from [Run a Worker](#run-a-worker) and replace `bundle.mjs`.
This example always sends Brotli, so use a client that accepts `br`.

```js
import { Readable } from 'node:stream';
import { createBrotliCompress } from 'node:zlib';

export default {
  fetch() {
    const input = Readable.from(['hello', ' workerlet']);
    const output = input.pipe(createBrotliCompress());

    return new Response(Readable.toWeb(output), {
      headers: { 'Content-Encoding': 'br' },
    });
  },
};
```

Restart the source-built Host. In another terminal, use curl with Brotli
support to request and decode the response.

```sh
curl -fsS --compressed -H 'Accept-Encoding: br' http://127.0.0.1:8080/
# hello workerlet
```

`Readable.toWeb()` adapts the compressed stream to a Fetch response body.
For an endpoint that also serves other clients, negotiate `Accept-Encoding`
and set `Vary: Accept-Encoding`. The Web `CompressionStream` API still
accepts gzip, deflate and deflate-raw.

## Check your dependencies

workerlet recognizes 30 built-in names, including subpaths such as
`stream/promises`. Each exposes selected APIs. Use the `node:` prefix
so the esbuild command above leaves the import intact. The runtime also
accepts bare names such as `buffer`.

| Task | Module names after `node:` |
| --- | --- |
| Bytes, text and compression | `buffer`, `string_decoder`, `zlib` |
| Streams and conversion | `stream`, `stream/consumers`, `stream/promises`, `stream/web` |
| Events and async context | `events`, `async_hooks`, `diagnostics_channel` |
| Timing and scheduling | `perf_hooks`, `timers`, `timers/promises` |
| Paths, URLs and IP validation | `path`, `path/posix`, `path/win32`, `url`, `querystring`, `net` |
| Assertions and utilities | `assert`, `assert/strict`, `util`, `util/types` |
| Runtime information and logging | `console`, `constants`, `module`, `os`, `process`, `tty` |
| Hashes, signatures and other cryptographic operations | `crypto` |

### Common migration issues

| Symptom | What to change |
| --- | --- |
| A supported import fails at startup | Check the Host version, the effective flags and the application schema. Keep Node imports in the application bundle. Trusted Bindings do not inherit these flags. |
| `ERR_UNSUPPORTED_NODE_MODULE` for `node:fs` or `node:http` | Use [read-only files](configure-application.md#read-only-filesystem-permissionsfs) or the Web `fetch` API with the required permissions. The flag grants no file or network access. |
| `net.connect()` fails | `node:net` supports IP validation. Use `fetch` for HTTP requests. Raw TCP sockets are unavailable. |
| A package reads a missing environment variable | Declare it in [permissions.env](configure-application.md#environment-variables-permissionsenv). The Host supplies the environment. Top-level code can read it. Writes inside a handler expire with the request. |
| A package calls `createRequire()` to load files | Bundle those dependencies ahead of time. Runtime lookup covers built-ins only. |

`process.getBuiltinModule(name)` returns `undefined` for an unavailable
module. `module.isBuiltin(name)` also recognizes reserved names. Test the
operation you need on the build you ship. For example, v0.7.2 exports
`createBrotliCompress` as a function but calling it throws
`ERR_ZLIB_UNSUPPORTED`.

## Port a fetch listener

For a script that already uses `addEventListener`, select
`"flags": ["service_worker_syntax"]` and replace `bundle.mjs` with this example.

```js
addEventListener('fetch', (event) => {
  event.respondWith(new Response(new URL(event.request.url).pathname));
});
```

Restart the Host and run `curl -fsS http://127.0.0.1:8080/orders`.
The response is `/orders`.
Call `respondWith()` during dispatch. If the response takes time, pass a
promise to `respondWith()` before awaiting anything. The first successful
call stops later fetch listeners. Use `event.waitUntil(promise)` to finish
background work within the [tail timeout](configure-application.md#resource-limits-timeouts-and-queues).

See the [runtime contracts and workerd differences](../design/runtime/nodejs-compat.md)
for async context, unsupported methods and request isolation.
