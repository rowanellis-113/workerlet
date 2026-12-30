# workerlet benchmarks

We measured the [v0.7.3 source](../guides/build-from-source.md#reproduce-the-linux-benchmark-revision)
at `4ea55c6c` on WSL2 Linux. Choose the test that matches your deployment.

| Question | Observed result |
| --- | --- |
| How much memory do different apps use under traffic? | At 256 active apps, service PSS was 729.53 MiB for workerlet and 1,455.10 MiB for workerd. |
| How many copies of one app fit after warmup? | Within 2 GiB of service PSS, workerlet kept 1,103 copies of 10K or 1,006 copies of 1M after traffic stopped. |
| When does precompiling help? | For 1M, the first response took 8.68 ms from bytecode and 62.76 ms from source. For 10K the difference was 0.09 ms. |
| How fast does a Host serve requests? | At 64 connections, workerlet served 68,291.3 requests/s for 1 KiB JSON and 17,853.6 for Hono. |

The results cover local Linux builds, including the
[stability tests](#websocket-and-sse-stability) on the same `4ea55c6c` binaries.
See [release status](release-status.md) for the
published SDK and platform checks.

- [Compare runtimes](#serving-and-memory) on five HTTP workloads.
- [Compare independent apps](#independent-application-density) under steady traffic.
- [Size a pool](#copies-of-one-application-in-2-gib) of identical workers by bundle size.
- [Compare workerlet builds](#what-changed-between-builds) with the same Hono bundle.
- [Check long-lived connections](#websocket-and-sse-stability) while traffic is still flowing.

## Current benchmark inputs

All seven stacks run the same Hono `5.0.5` throughput workload. The reference
binaries are workerd `v1.20261217.1`, Node.js `v26.15.1`, Bun `1.5.0` and
Deno `2.9.10`. The workerd binary reports `2026-12-17`. Its application
compatibility date stays at `2026-08-20`.

workerlet runs the Web API handler with `nodejs_compat` off. The Node.js rows
run separate Node.js v26.15.1 processes. The [Node.js v24.14.0 compatibility
suite](web-conformance.md#nodejs-test-coverage) checks behavior inside a
worker. These charts cannot estimate the cost of enabling the flag.

## Latest Accepted Record (`workerlet-perf-lane-v5`)

The v0.7.3 run uses schema 5. The [archive reader](../../bench/perf-evidence.md)
also accepts the original schemas of earlier runs.

| Field | Recorded value |
| --- | --- |
| Source | `4ea55c6cbfc5b74bc9f62a61466f31ceb11cfbf5`, untagged v0.7.3 candidate |
| Tree | `ebf725e7205e3f4df0a2533fd3e11dca5ec36b12` |
| Session | `local-wsl-v073-v5-20261230T060335Z-4ea55c6` |
| Machine | 2026-12-30 UTC, WSL2 Linux x86-64, i5-12400F, CPUs 0–3 of 12 |
| Build | Local Release with LTO, GCC 13.3.0, CMake 4.4.2, debugger and mimalloc off |
| Engine | txiki.js v26.11.0 and QuickJS-Turbo `v0.18.0-turbo.4` at `c5b166d0` |
| Isolation | Strict Linux sandbox, C ABI for startup and managed Host for serving and density |
| Evidence | 24 startup cases, 12 single-app pool counts and 35 serving results across 2,153 files |

The preflight recorded 0.01% busy time across the Linux guest over six
seconds. The four readings form one aggregate. Separate quiet windows and
exclusive use of the physical Windows machine remain unverified. The
[release record](release-status.md) tracks package qualification separately.

## Serving and memory

Each throughput figure is the median of five rounds. Each round starts
with five seconds of warmup followed by 15 seconds of measurement.
The client kept 64 requests in flight on 64 connections and checked
145,685,126 responses byte for byte during the measured rounds.
That count excludes 43,776,231 warmup responses.

| Stack | Execution | JSON 1 KiB | JSON 16 KiB | Stream 1 KiB | Dynamic API | Hono API | After trickle (MiB) | After load (MiB) | JSON 1 KiB QPS/MiB |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **workerlet** | Strict Linux sandbox | 68,291.3 | 26,892.0 | 61,451.7 | 43,070.1 | 17,853.6 | 15.0 | 26.9 | 2,538.7 |
| workerd | V8 isolate | 36,612.6 | 25,786.4 | 27,011.5 | 26,338.5 | 21,264.2 | 62.2 | 488.0 | 75.0 |
| Deno | `--allow-net=127.0.0.1` | 143,858.4 | 46,237.0 | 83,587.5 | 54,838.0 | 35,550.9 | 42.6 | 131.5 | 1,094.0 |
| Node `--jitless` | V8 without JIT | 12,046.2 | 12,011.0 | 10,551.1 | 8,657.6 | 3,284.8 | 59.6 | 134.5 | 89.6 |
| Bun `--jitless` | JSC without JIT | 142,722.3 | 45,447.9 | 142,128.5 | 46,782.8 | 21,608.6 | 18.9 | 21.3 | 6,700.6 |
| Node.js | V8 with JIT | 113,721.1 | 38,194.9 | 87,246.2 | 53,892.8 | 21,422.3 | 64.3 | 176.2 | 645.4 |
| Bun | JSC with JIT | 132,594.1 | 42,875.8 | 136,556.8 | 93,377.8 | 64,260.6 | 19.5 | 39.1 | 3,391.2 |

<details>
<summary>Final-round latency in milliseconds (p50 / p95)</summary>

| Stack | JSON 1 KiB | JSON 16 KiB | Stream 1 KiB | Dynamic API | Hono API |
| --- | ---: | ---: | ---: | ---: | ---: |
| **workerlet** | 0.96 / 1.67 | 2.20 / 4.60 | 0.99 / 1.69 | 1.38 / 2.27 | 3.38 / 4.56 |
| workerd | 1.57 / 1.89 | 2.11 / 4.27 | 2.14 / 2.59 | 2.22 / 2.75 | 2.69 / 3.21 |
| Deno | 0.36 / 0.94 | 1.20 / 3.45 | 0.67 / 1.46 | 1.09 / 2.06 | 1.80 / 3.17 |
| Node `--jitless` | 5.31 / 8.12 | 5.34 / 9.81 | 6.08 / 9.13 | 7.37 / 9.48 | 19.22 / 20.54 |
| Bun `--jitless` | 0.35 / 1.11 | 1.20 / 3.39 | 0.33 / 1.12 | 1.25 / 2.80 | 3.01 / 5.38 |
| Node.js | 0.47 / 1.15 | 1.45 / 4.14 | 0.62 / 1.47 | 1.13 / 2.14 | 3.06 / 5.47 |
| Bun | 0.35 / 1.24 | 1.24 / 3.83 | 0.36 / 1.12 | 0.55 / 1.45 | 0.85 / 2.00 |

</details>

**Memory after traffic.** Proportional set size (PSS) divides the cost of
shared pages among the processes using them. We summed PSS across each
service tree in two separate runs.

- **After trickle** uses a fresh service that handled 10 requests/s for 15 seconds.
- **After load** uses another service that ran all five workloads at 64 connections.

After each run, the probe waits one second and samples until two readings
agree within 32 KiB. The final column divides 1 KiB JSON throughput by
the after-load reading. This ratio uses one settled value per stack across
all workloads. It cannot tell you peak memory during the JSON test.

The Node.js and Bun runs have no sandbox.
Deno restricts network access to loopback. These boundaries differ from
a strict workerlet worker or a workerd isolate.

**Dynamic API** parses the URL and headers, awaits a microtask, builds an
eight-item order and returns JSON with an FNV-1a checksum. **Hono API**
exercises routing, middleware, path parameters and JSON. workerlet led
workerd on the first four workloads. On Hono, workerd led by 3,410.6 requests/s.

## Cold start and density

The **10K**, **100K** and **1M** fixtures contain 10,432, 100,488 and
1,000,632 bytes of workerlet source. The other runtimes use slightly different
entry points. Each size shows **time to the first validated response (ms) /
PSS after 50 more requests (MiB)**. The final column gives the median
warm request time for each size.

| Startup | 10K | 100K | 1M | Warm ms (10K / 100K / 1M) |
| --- | ---: | ---: | ---: | ---: |
| workerlet source | 4.23 / 7.1 | 8.02 / 7.2 | 62.76 / 7.3 | 0.040 / 0.040 / 0.044 |
| workerlet bytecode | 4.32 / 7.1 | 4.68 / 7.2 | 8.68 / 8.5 | 0.044 / 0.043 / 0.043 |
| workerd | 22.14 / 62.2 | 23.65 / 63.9 | 42.79 / 76.8 | 0.172 / 0.175 / 0.186 |
| Deno | 35.05 / 38.1 | 40.30 / 38.7 | 107.94 / 46.3 | 0.122 / 0.120 / 0.116 |
| Node `--jitless` | 73.10 / 60.6 | 78.77 / 61.2 | 93.91 / 75.8 | 0.187 / 0.191 / 0.170 |
| Bun `--jitless` | 8.85 / 16.0 | 14.29 / 17.0 | 50.54 / 27.0 | 0.116 / 0.117 / 0.115 |
| Node.js | 47.90 / 63.7 | 47.73 / 64.1 | 69.00 / 79.1 | 0.207 / 0.179 / 0.170 |
| Bun | 8.64 / 17.6 | 13.85 / 18.6 | 50.74 / 28.9 | 0.117 / 0.117 / 0.118 |

The probe discards the first launch for each configuration. It measures
five launches. Timing stops at the first validated response. The probe then
sends 50 warm requests and measures settled PSS. workerlet uses the C ABI
and excludes the calling process. Other runtimes use loopback HTTP.
The transports contribute to the timings. Bytecode compilation happens
before the timer starts.

### Independent application density

At 256 active apps, workerlet used **729.53 MiB** of service memory and
workerd used **1,455.10 MiB**. Both served the same bundles through one
HTTP listener per runtime. Each set contained equal numbers of Hono,
itty-router, orders and pricing apps. Within each family the apps share
a template, with distinct fee rules and private module state.

| Active apps | workerlet PSS | workerd PSS | workerlet p99 | workerd p99 |
| ---: | ---: | ---: | ---: | ---: |
| 32 | 104.59 MiB | 248.69 MiB | 1.36 ms | 1.94 ms |
| 128 | 372.78 MiB | 764.30 MiB | 1.47 ms | 1.98 ms |
| 256 | 729.53 MiB | 1,455.10 MiB | 1.43 ms | 1.79 ms |

Each latency is the median of the runs’ 99th percentiles. These requests
arrived at a fixed rate. Use the [throughput test](#serving-and-memory)
to compare performance under heavier load.

<a href="https://rowanellis-113.github.io/workerlet/#economics">
  <picture>
    <source media="(max-width: 640px) and (prefers-color-scheme: dark)" srcset="assets/readme-density-mobile-dark.svg" />
    <source media="(max-width: 640px)" srcset="assets/readme-density-mobile-light.svg" />
    <source media="(prefers-color-scheme: dark)" srcset="assets/readme-density-dark.svg" />
    <source media="(prefers-color-scheme: light)" srcset="assets/readme-density-light.svg" />
    <img alt="Measured service memory at 32, 128 and 256 independent applications. Dashed lines project the app count at 2 GiB." src="assets/readme-density-light.svg" width="100%" />
  </picture>
</a>

**What we measured.** Each app handled 100 warmup requests, then one
request per second for 60 seconds. We sampled PSS every second across
the service process tree, including routing. workerlet ran one strict worker
process per app. workerd ran one service per app and a JavaScript gateway
in a shared process.

We alternated launch order and took the median of each run’s median PSS.
Each runtime ran four times at 32 apps and twice each at 128 and 256.
The [interactive chart](https://rowanellis-113.github.io/workerlet/#economics)
also shows the first request, the end of warmup and the highest sample
during traffic.

**What we estimated.** The dashed lines extend a linear fit through the
three medians, weighting each app count equally. The intersection with
2 GiB gives **729 apps for workerlet** and **366 for workerd** if memory
keeps growing at the same rate. Fitting only the 128- and 256-app points
also gives 729 and 366 respectively.

We stopped at 256 apps without imposing a 2 GiB limit. Bursts, larger working
sets and brief peaks between samples can all reduce capacity.

This separate WSL2 run used the same binaries as the v0.7.3 pool test. The service used CPUs 0–3 and the
client and sampler used CPUs 4–7.
The [16 trial summaries](../data/app-density-v073.json) sit outside the
release archives. [Run the benchmark](../../bench/app-density.md) to
collect the raw observations and replay the calculation.

### Copies of one application in 2 GiB

Each cell gives **copy count / total PSS in MiB**. workerlet runs the same
source bundle in separate worker processes. The workerd cells share a
process. A cold copy completes one request and a warm copy completes 100.

| Pool | Phase | 10K | 100K | 1M |
| --- | --- | ---: | ---: | ---: |
| **workerlet** workers | cold | 1,132 / 2,045.9 | 1,127 / 2,047.9 | 1,030 / 2,047.3 |
| **workerlet** workers | warm | 1,103 / 2,047.8 | 1,097 / 2,046.5 | 1,006 / 2,047.9 |
| workerd cells | cold | 859 / 2,046.9 | 743 / 2,046.0 | 340 / 2,043.5 |
| workerd cells | warm | 562 / 2,044.5 | 504 / 2,045.3 | 267 / 2,042.1 |

The probe stops traffic and requires two identical service PSS readings.
All 12 searches reached the memory boundary before the copy cap.
The counts describe verified pools within a PSS budget. They do not
establish a maximum under an enforced cgroup limit.

## What changed between builds

The two sessions used the same machine, reference runtimes and Hono 5.0.5
bundle with `nodejs_compat` off. They ran a week apart. They show how the
builds performed on those dates. They cannot isolate the cost of a single
change.

| Measurement | v0.7.0 · `2a1a5f8f` | v0.7.3 · `4ea55c6c` |
| --- | ---: | ---: |
| Service PSS after trickle / load | 16.5 / 28.3 MiB | 15.0 / 26.9 MiB |
| Service PSS with 256 active apps | 726.89 MiB | 729.53 MiB |
| Warm copies in 2 GiB, 10K / 100K / 1M | 1,106 / 1,094 / 1,007 | 1,103 / 1,097 / 1,006 |
| First response from source, 10K / 1M | 4.99 / 61.94 ms | 4.23 / 62.76 ms |
| First response from bytecode, 10K / 1M | 4.26 / 8.10 ms | 4.32 / 8.68 ms |
| JSON 1 KiB, requests/s | 71,738.6 | 68,291.3 |
| Hono API, requests/s | 17,425.4 | 17,853.6 |

Memory after load fell 4.9%. At 256 active apps it rose 0.4%. The warm
pools differed by at most three workers. JSON throughput fell 4.8% and
Hono throughput rose 2.5%.

### Node.js module loading

[PR #33](https://github.com/rowanellis-113/workerlet/pull/33) compared
private memory per worker across 16 live Linux processes before and after
[on-demand loading](../design/runtime/nodejs-compat.md#startup-and-memory).
The difference depends on the modules the app uses.

| App with `nodejs_compat` | Before (KiB) | After (KiB) |
| --- | ---: | ---: |
| `Buffer` only | 2,146.0 | 2,192.5 |
| `node:path` | 2,594.8 | 2,215.5 |
| `node:stream` | 3,146.5 | 2,849.0 |
| `gzipSync()` | 3,554.8 | 2,459.5 |
| `createGzip()` | 3,704.2 | 3,218.5 |

One-shot gzip saved about 1.07 MiB per worker. The Buffer-only case
used 46.5 KiB more. Private memory excludes shared pages. Use the
[service PSS test](#independent-application-density) to size a deployment.

### Executable size

[PR #34](https://github.com/rowanellis-113/workerlet/pull/34) measured
packaged executables in a separate Linux Release build with LTO off and
system OpenSSL. Their combined size fell **48.5%**, from 37.51 MiB to
19.32 MiB. The compiler alone fell from 8.35 to 2.37 MiB. These figures
describe disk space. Runtime memory and compressed archive sizes vary
independently.

### Earlier startup and density results

From `v0.6.1` (`9649f8e1`, December 15) to `v0.7.0`
(`2a1a5f8f`, December 23), lazy QBC v2 loading increased 1M warm copies in
2 GiB from 285 to 1,007 (**3.53×**) and reduced 1M bytecode startup by 45.2%.

| Bundle (`v0.6.1 → v0.7.0`) | Source ms | Bytecode ms | Warm copies in 2 GiB |
| --- | ---: | ---: | ---: |
| 10K | 8.41 → 4.99 (−40.7%) | 7.93 → 4.26 (−46.3%) | 779 → 1,106 (+42.0%) |
| 100K | 12.69 → 8.70 (−31.4%) | 8.55 → 4.52 (−47.1%) | 680 → 1,094 (+60.9%) |
| 1M | 67.10 → 61.94 (−7.7%) | 14.77 → 8.10 (−45.2%) | 285 → 1,007 (+253.3%) |

### Throughput with a fixed bundle (`v0.6.1 → v0.7.0`)

**Recorded QPS** compares the two dated sessions. Hono changed from
4.13.23 to 5.0.5, and 29 of 35 results across all stacks fell.
**Same-session QPS** compares just the two workerlet builds with the same
load generator, Hono 5.0.5 bundle, CPU set and concurrency. The p95 latency
comes from the fifth round. Each QPS figure is a five-round median.

| Workload | Recorded QPS | Change | Same-session QPS | Change | Same-session p95 ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| JSON 1 KiB | 79,937.7 → 71,738.6 | −10.3% | 70,494.4 → 70,078.2 | −0.6% | 1.72 → 1.65 |
| JSON 16 KiB | 30,875.1 → 28,006.3 | −9.3% | 25,241.3 → 28,371.9 | +12.4% | 4.81 → 4.65 |
| Stream 1 KiB | 68,977.2 → 63,478.5 | −8.0% | 61,298.3 → 62,142.7 | +1.4% | 1.74 → 1.72 |
| Dynamic API | 47,621.5 → 44,501.4 | −6.6% | 44,194.4 → 43,160.6 | −2.3% | 2.23 → 2.31 |
| Hono API | 19,552.1 → 17,425.4 | −10.9% | 17,191.4 → 16,856.6 | −1.9% | 5.61 → 5.04 |

The same-session check validated 32,904,904 responses across 50 rounds.
PSS after load rose from 26.9 to 28.0 MiB. After light traffic it rose
from 16.3 to 16.5 MiB. The older build ran first. This single run order limits what
we can attribute to the runtime. The [individual rounds](../data/performance-review-v070.json)
remain separate from the seven-stack results.

## WebSocket and SSE stability

The [v0.7.3 record](../data/stability-v073.json) uses the same Host and
worker binaries as the Linux benchmarks at `4ea55c6c`. The tests measure
three different things. PSS covers a process’s share of memory. The
QuickJS heap covers live JavaScript allocations. File descriptors show
whether the Host released sockets.

### One SSE response over 30 minutes

One worker delivered **18,000 events** at 100 ms intervals. The managed
Host used `workerlet/app-v4` and a 2,700-second request timeout. The driver
sampled both processes every 600 events, kept the response open for five
seconds after the last event and verified the response digest.

| Process PSS | Warm idle | Minute 1 | Minute 30, still open | After close |
| --- | ---: | ---: | ---: | ---: |
| Worker | 7,420 KiB | 7,648 KiB | 7,649 KiB | 7,649 KiB |
| Host | 7,527 KiB | 7,550 KiB | 7,551 KiB | 7,551 KiB |

Each process grew **1 KiB from minute 1 to minute 30**. That interval
excludes the first minute. After close, worker PSS was 229 KiB above
warm idle and Host PSS was 24 KiB above warm idle.

### WebSocket delivery and cleanup

| Test | While open | After completion |
| --- | --- | --- |
| 80,000 echoes, half text and half binary | Worker and Host PSS each changed by 0 KiB from frame 40,000 to 80,000. | Host descriptors fell from 18 to 17. The worker held 10 throughout. |
| 32 concurrent sockets | Each client exchanged 500 frames. Worker PSS was 8,271 KiB with all sockets open. | Host descriptors went from 17 to 49 and back to 17. |
| 150 clean closes and 50 resets | The driver opened and closed 200 connections. | Neither process gained file descriptors. |
| Paused TCP reader | The producer stalled after sending 1,779 of 4,000 messages of 4 KiB each. | The reader resumed and received all 4,000 messages in total. |

The first echo run supplied the memory samples and reached 39,408.9
frames/s. Five additional runs ranged from **39,215.7 to 39,604.0 frames/s**,
with a median of **39,408.9 frames/s**.
The Node.js 24.14.0 driver includes connection setup, close and a 300 ms
wait. The [v0.7.0 median](../data/stability-v070.json) was 38,647.3 frames/s,
about 2% lower.

### Web Streams and SSE delivery

Across five pipelines and five runs per pipeline, the largest measured
increase in live JS heap between chunks 20,000 and 80,000 was **0 bytes**.
After completion, the heap remained 5,320 to 24,981 bytes above its
initial reading. A control that deliberately retained chunks grew by
32,460,000 bytes over the same 20,000-to-80,000 interval.

The local and managed SSE delivery tests each received all 80,000 chunks
on a single worker. [Run these checks](../guides/run-tests.md#streaming-and-websockets)
separately from the timed SSE measurement.

## Evidence and replay

- The [session review](../data/performance-review-v073.json) records build
  settings, response counts and checksums for `v0.7.3` (`4ea55c6c`), while
  the [v0.7.0 review](../data/performance-review-v070.json) retains the
  `v0.6.1 → v0.7.0` fixed-bundle comparison.
  The [source manifest](../data/performance-source-manifest-v073.json)
  identifies the 2,355 measured source entries.
- The [archive index](../../perf-site/archive-index.json) lists the three
  bundles for each verified record. [Replay them locally](../../perf-site/README.md#restore-and-independently-check-an-existing-point)
  to check the results without rerunning workloads.
- The [stability record](../data/stability-v073.json) contains the timed
  SSE samples, stream heap readings and WebSocket results. The three
  archives do not include these tests.
- The [independent app trials](../data/app-density-v073.json) have their own
  [replay command](../../bench/app-density.md#run-and-replay).
- Choose an earlier record in the [interactive charts](https://rowanellis-113.github.io/workerlet/)
  to see its original measurements and inputs. Independent app and stability
  charts retain their own version labels.

## Reproducing Benchmarks Locally

For a quick comparison on Linux, run the CLI from the repository root.
The first command downloads and verifies v0.7.3 in `bench/.cache/`.
The second adds the pinned reference runtimes, cold start and
single-application pools. To measure different apps under traffic, run
[the independent app benchmark](../../bench/app-density.md#run-and-replay) separately.

```sh
python3 bench/bench.py --release v0.7.3
python3 bench/bench.py --release v0.7.3 --bootstrap-all --lanes all
```

The quick density profile uses the 10K fixture, 512 MiB of service PSS
and 20 requests per warm copy. For all three sizes, 2 GiB and 100 requests
per warm copy, use `--full`. For a local build, replace `--release` with
`--build-dir`. The CLI rejects combining the two.

```sh
python3 bench/bench.py --build-dir ./build-release --lanes all --full
```

The v0.7.3 benchmark image includes its own binaries. Use `--build-dir`
to measure a local build. The image requires a
privileged Linux container with a private cgroup namespace. Use a dedicated
benchmark machine. The ordinary application image has different requirements.

```sh
docker run --rm --privileged --cgroupns=private \
  ghcr.io/rowanellis-113/workerlet-bench:v0.7.3

docker run --rm --privileged --cgroupns=private \
  ghcr.io/rowanellis-113/workerlet-bench:v0.7.3 --lanes all --full
```

Check the versions in the output. A local run, even with `--full`, produces
an observation. A [publishable record](../../bench/SPEC.md) requires all
three tests from one session and replay of the archived evidence. Use
`python3 bench/bench.py --help` for runtime selection and cache options.

## Historical source

Read the dated checkpoints and their recorded measurements in the
[English journal](../history/archives/2026-11-17/performance-benchmarks.md.txt). They are not current release instructions.
