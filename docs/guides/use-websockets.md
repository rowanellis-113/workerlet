# Use WebSockets

Use [`WebSocketPair`](../../examples/websocket.js) to accept a connection
or [`new WebSocket(url)`](../../examples/websocket-outbound.js) to connect
to a remote service. The [runnable example](../../examples/websocket-showcase/README.md)
includes a verifier for all eight routes.

## 1. Inbound WebSockets (`WebSocketPair`)

Use the [local app setup](run-application.md#run-the-local-host) and save this
handler as `bundle.mjs`. It accepts a WebSocket upgrade, echoes text and
binary frames, and returns 426 for ordinary HTTP requests.

```js
export default {
  fetch(request) {
    if (request.headers.get('upgrade')?.toLowerCase() !== 'websocket') {
      return new Response('Upgrade required', { status: 426 });
    }

    const [client, server] = new WebSocketPair();
    server.accept();
    server.binaryType = 'arraybuffer';
    server.addEventListener('message', (event) => {
      server.send(event.data);
    });

    return new Response(null, { status: 101, webSocket: client });
  },
};
```

With the Host listening on port 8080, run this in a second terminal with
Node.js 24 and Bash. Expect `hello` and close code `1000`.

```sh
node --input-type=module <<'JS'
const ws = new WebSocket('ws://127.0.0.1:8080/');
ws.onopen = () => ws.send('hello');
ws.onmessage = (event) => {
  console.log(event.data);
  ws.close(1000);
};
ws.onclose = (event) => console.log(event.code);
JS
```

### Important inbound behaviors

**In v0.7.3, the socket and background tasks have separate lifetimes.**
You can call `ctx.waitUntil()` before returning the 101 response, even
if the promise has already settled. The echo handler above needs no
background task to stay connected.

A background task still has a [tail timeout](configure-application.md#resource-limits-timeouts-and-queues).
Closing the socket does not cancel that task. See the [lifetime rules](../reference/protocol/websocket-semantics.md#close-and-lifetime)
and [run the upgrade tests](run-tests.md#check-an-upgrade-with-background-work).

| Task | Behavior |
| --- | --- |
| Receive binary data | The pinned workerd `2026-08-20` profile defaults to `"blob"`. Set `binaryType` to `"arraybuffer"` to receive an `ArrayBuffer`. Invalid assignments leave the mode unchanged. |
| Choose a subprotocol | Read `Sec-WebSocket-Protocol` and include the selected protocol in the 101 response headers. |
| Send a final message | Call `server.accept({ allowHalfOpen: true })`. After a clean peer Close frame, send the last message in the `close` handler and call `server.close(1000, 'done')`. |
| Delay acceptance | Early frames wait in order until `accept()`. The deadline is the earlier of the request deadline and 10 seconds. |
| Keep a connection open | Active WebSockets are exempt from elastic idle eviction. Host connection limits and drain deadlines still apply. |
| Build the response | A `webSocket` requires status 101. Other statuses throw `RangeError`. An upgrade requires an empty body and cannot be cloned. |

## 2. Outbound WebSockets (`ws://` / `wss://`)

Outbound WebSockets use Host-mediated DNS, egress checks, TCP/TLS/SNI, and
RFC 6455 handshakes governed by **`permissions.fetch.allow`** in `workerlet.json`
(and `permissions.fetchTargets` in managed `host.json`). Outbound access is
denied by default:

```json
{
  "apiVersion": "workerlet/app-v4",
  "entry": "bundle.mjs",
  "permissions": {
    "fetch": {
      "allow": [
        "echo.example.com:443"
      ]
    }
  }
}
```

The grant covers the outbound connection only. An inbound echo server
does not need this permission.

```js
export default {
  async fetch(request, env, ctx) {
    const reply = await new Promise((resolve, reject) => {
      const ws = new WebSocket('wss://echo.example.com/ws', ['demo.v1']);
      ws.binaryType = 'arraybuffer';
      ws.onopen = () => ws.send('hello');
      ws.onmessage = (event) => {
        ws.close(1000, 'done');
        resolve(event.data);
      };
      ws.onerror = () => reject(new Error('WebSocket failed'));
    });
    return new Response(reply);
  },
};
```

- workerlet enforces RFC 6455 §4.1 strictly: if a server returns a subprotocol not
  in the offered list, the connection is rejected.
- An unfinished outbound constructor follows its owning HTTP request's lifetime;
  once `open` fires, an established connection can outlive the response body
  within Host channel budgets, but another HTTP request can never reuse its
  native I/O origin.

## 3. HTTP Upgrade fallback (`fetch` with `Upgrade: websocket`)

Calling `fetch(url, { headers: { Upgrade: 'websocket' } })` against an endpoint
that replies with an ordinary HTTP status (for example `200 OK`, including
`Content-Encoding: gzip`) falls back cleanly to a credit-controlled Fetch
response body with transparent streaming gzip decoding. See
[Native runtime behavior](../reference/runtime-behavior.md#upgrade-fallback-gzip).

## 4. Framing, close codes, and transport budgets

The Host handles masking, fragmentation and Ping/Pong. Incoming text must be
valid UTF-8 across all fragments. Invalid text closes the connection with
1007. Outgoing text replaces isolated surrogates with U+FFFD. Sending a
`Blob` produces a binary frame.

| Operation | Behavior |
| --- | --- |
| Client `close(code, reason)` | Code 1000 or 3000–4999. Other codes throw `InvalidAccessError`. A UTF-8 reason over 123 bytes throws `SyntaxError`. |
| Server `WebSocketPair` close | Codes 1000–4999 except 1004, 1005, 1006 and 1015 |
| Invalid peer close code | Protocol error 1002. A peer may send 1001. |
| Client `send()` | Throws `InvalidStateError` while connecting. Returns silently while closing or closed. |

| Default budget | Host config | C ABI |
| --- | --- | --- |
| Message size | 1 MiB | 1 MiB |
| Sends per worker | 4 MiB | 16 MiB |
| Queue per channel | 2 MiB | 4 MiB |

Compression, hibernation and cross-worker broadcast are unavailable.

## Next steps

- Run and verify every scenario locally with
  [examples/websocket-showcase](../../examples/websocket-showcase/README.md).
- [Run the connection tests](run-tests.md#streaming-and-websockets) and
  [check memory and file descriptors](../reference/benchmarks.md#websocket-and-sse-stability)
  during echo, concurrent connections, resets and slow reads.
- Read the complete compatibility scope in
  [WebSocket Semantics](../reference/protocol/websocket-semantics.md).
- Configure egress targets and pool settings in
  [Configure an application](configure-application.md) and
  [Host configuration](../reference/host-configuration.md).
