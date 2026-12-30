# Runtime design

[Runtime architecture](runtime-architecture.md) traces a request from worker
startup to completion. Use these pages for individual decisions.

| Area | Design |
| --- | --- |
| Isolation | [Native sandbox and embedding](worker-sunk-cross-platform-sandbox.md) documents platform controls and READY checks. |
| Request lifetime | [Module Workers](module-worker-runtime.md) covers `fetch(request, env, ctx)`, concurrency and `waitUntil()`. |
| Portability | [Node.js compatibility](nodejs-compat.md) covers [on-demand loading](nodejs-compat.md#startup-and-memory), isolation, timers, compression and fetch listeners. |
| Web APIs | [Standards](web-api-standards.md) covers WebSocket, Fetch and events. [Runtime utilities](web-platform-core.md) covers [stream transfer](web-platform-core.md#transfer-a-stream), timers, bytes and timing. |
| Engine | [Engine integration](engine-foundation-upgrade.md) records the txiki.js and QuickJS design behind debugger and HTTP support. |

[All subsystems](../README.md) · [Supported APIs](../../reference/web-conformance.md)
