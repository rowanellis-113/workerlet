# Framework compatibility

Bundle your app into a single ES module and export a Fetch handler. The
Host listens for HTTP traffic. Choose a Web entry point that leaves server
startup to the Host.

[Bundle a TypeScript app](../../guides/use-nodejs-compat.md#bundle-a-typescript-app) ·
[Check Node.js dependencies](../../guides/use-nodejs-compat.md#check-your-dependencies)

The [HTTP benchmark](../benchmarks.md#serving-and-memory) times a Hono
application. The [independent app test](../benchmarks.md#independent-application-density)
includes both Hono and itty-router. It reports total service memory across
four app families. The tests below check each framework’s behavior.

## Verified frameworks

The matrix follows the package locks in this checkout. The test suite
compares a Node.js reference with a real worker and checks selected results
independently.

| Framework | Pinned version | Differential scope | Notes |
| --- | --- | ---: | --- |
| [Hono](hono.md) | 5.0.5 | 72 vectors | Core routing, middleware, streaming/SSE, validator, and lifecycle |
| [itty-router](itty-router.md) | 5.0.24 | 96 vectors × 3 variants | AutoRouter, Router, IttyRouter |
| [H3 v2](h3-v2.md) | 2.1.2 | 129 vectors | Core, middleware/hooks, some Web-standard utilities |
| [Elysia](elysia.md) | 1.4.34 | 50 vectors | AOT mode, hooks, multipart, plugins and validation |

## Using other frameworks

1. Choose a Fetch entry point. Remove calls to `listen()` and bundle npm
   imports. Check each optional Node.js built-in against the supported list.
2. Verify status, headers, body bytes and error handling. Exercise streaming,
   cancellation, timeouts and a second request in the same worker.
3. Check assumptions about file access, provider services and background
   tasks. The third argument to `fetch` provides `ctx.waitUntil()`.
   A framework adapter may need to forward that context.

These fixtures use only the request argument of the Module Worker handler.
If a package imports Node built-ins, [test its bundled entry points](../../guides/use-nodejs-compat.md#run-the-npm-package-tests)
and check [which APIs your build provides](../../guides/use-nodejs-compat.md#what-changes-in-a-source-build).

## Upgrade process

Update the exact package version and lockfile. Rebuild each entry, audit
its imports and compare the results with the pinned reference. Rerun
lifecycle, exclusion, permission, global and sanitizer checks. Review any
change in expected values, normalization or exclusions.
