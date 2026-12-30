# workerlet benchmarks

The v0.7.3 candidate reached its first response in **8.68 ms** with a
precompiled 1M bundle (**4.32 ms** for 10K). The 1M application took **62.76 ms** from source (**4.23 ms** for 10K).
After warmup, **1,006 copies** of the 1M app (**1,103 copies** of 10K) fit within 2 GiB of service PSS.
A separate test measured **729.53 MiB** while **256 different apps** served traffic (**1,455.10 MiB** on workerd).

The primary measurements below use the Linux build of `v0.7.3` at `4ea55c6c`. They do
not measure the [distributed release archives](release-status.md) or macOS and Windows,
and the [30-minute SSE and WebSocket soak record](#websocket-and-sse-stability) remains on `v0.7.0` at `2a1a5f8f`.
Use the [managed deployment guide](../guides/deploy-managed.md) for the
current startup commands.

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

The latest published benchmark point below was captured on the `v0.7.3`
candidate under the `schema: 5` (`workerlet-perf-lane-v5`) contract;
earlier `v0.7.0` and older records (`schema: 1..4`) remain replayable without modification.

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

This WSL2 run on December 30 used the same binaries as the
December 30 v0.7.3 density lane. The service used CPUs 0–3 and the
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

Comparing `v0.7.0` (`2a1a5f8f`, December 23) with `v0.7.3` (`4ea55c6c`,
December 30) on the same machine, reference binaries and Hono `5.0.5`
bundle (`nodejs_compat` off):

- **Service PSS and density.** Service PSS fell from `16.5` to `15.0 MiB`
  after trickle (`-9.1%`) and from `28.3` to `26.9 MiB` after the
  64-connection serving run (`-4.9%`), following the `-48.5%` Release binary
  size pruning and lazy `.rodata` slicing of `node_compat_core`. Warm 2 GiB
  single-app pool counts stayed virtually identical (`1,106 → 1,103` at 10K,
  `1,094 → 1,097` at 100K, `1,007 → 1,006` at 1M), and 256-app active PSS
  changed by `+0.36%` (`726.89 → 729.53 MiB`) despite adding vendored zlib,
  Brotli, Zstandard and full Node.js v24.14.0 stream/hook compatibility.
- **Cold start and serving QPS.** 10K source startup fell from `4.99` to
  `4.23 ms` (`-15.2%`) and 100K source from `8.70` to `8.02 ms` (`-7.8%`);
  Hono API throughput rose from `17,425.4` to `17,853.6` requests/s (`+2.5%`)
  and 1 KiB JSON memory efficiency stayed at `2,538.7` requests/s per MiB
  (`2,534.9` on `v0.7.0`).

Earlier, from `v0.6.1` (`9649f8e1`, December 15) to `v0.7.0`
(`2a1a5f8f`, December 23), lazy QBC v2 loading increased 1M warm copies in
2 GiB from 285 to 1,007 (**3.53×**) and reduced 1M bytecode startup by 45.2%:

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

The [stability record](../data/stability-v070.json) covers the Linux managed
Host on the `v0.7.0` (`2a1a5f8f`) build. The SSE run sampled the same worker every 600 events
and held the response open for five seconds after the final event. That test
used `workerlet/app-v3` with a 2,700-second request timeout.

| Test | While open | After completion |
| --- | --- | --- |
| 18,000 SSE events in 30 minutes | Minutes 1 to 30, worker PSS 7,908 → 7,340 KiB and Host PSS 8,819 → 7,151 KiB | Digest matched. Worker settled at 7,628 KiB and Host at 7,263 KiB. |
| 80,000 WebSocket frames | Worker and Host PSS both changed by 0 KiB from frame 40,000 to 80,000 | Host descriptors returned to 17. |
| 32 simultaneous WebSockets | 16,000 frames, worker PSS 8,574 KiB with all sockets open | Host descriptors 17 → 49 → 17. Worker stayed at 10. |
| 150 clean closes and 50 resets | Repeated connection churn | Net descriptor change was zero in both processes. |
| Paused TCP reader | The sender paused at 1,775 of 4,000 messages of 4 KiB each | All messages arrived after the reader resumed. |
| Five Web Streams pipelines | 25 runs of 80,000 chunks. Maximum measured JS heap growth from 20k to 80k was 0 bytes. | The deliberate retention control detected 32,460,000 bytes. |

The local and managed SSE tests each delivered all 80,000 chunks on
one worker. Across the five Web Streams pipelines, the settled heap
remained 5,320 to 24,981 bytes above the initial reading. The table
reports growth while the streams were open.

The first WebSocket echo run measured **19,417.5 frames/s**. Five additional
runs ranged from **25,316.5 to 38,835.0**, with a median of **38,647.3**
versus **38,461.5** for the earlier build (+0.5%). The Node.js 24.14.0
driver includes setup, close and a 300 ms wait. The first run supplies
the memory timeline. The repeat median describes throughput.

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
- The [independent app trials](../data/app-density-v073.json) have their own
  [replay command](../../bench/app-density.md#run-and-replay). The three
  archives exclude these trials.
- Choose an earlier record in the [interactive charts](https://rowanellis-113.github.io/workerlet/)
  to see its original measurements and inputs. Independent app and stability
  charts retain their own version labels.

## Reproducing Benchmarks Locally

For a quick comparison on Linux, run the CLI from the repository root.
The first command uses a local installation or downloads the latest release
into `bench/.cache/`. The second adds the pinned runtimes, cold start and
single-application pools. To measure different apps under traffic, run
[the independent app benchmark](../../bench/app-density.md#run-and-replay) separately.

```sh
python3 bench/bench.py
python3 bench/bench.py --bootstrap-all --lanes all
```

The quick density profile uses the 10K fixture, 512 MiB of service PSS
and 20 requests per warm copy. For all three sizes, 2 GiB and 100 requests
per warm copy, use `--full`. To test the current checkout, select its build directory.

```sh
python3 bench/bench.py --build-dir ./build-release --lanes all --full
```

The benchmark container includes the reference runtimes. It requires a
privileged Linux container with a private cgroup namespace. Use a dedicated
benchmark machine. The ordinary application image has different requirements.

```sh
docker run --rm --privileged --cgroupns=private \
  ghcr.io/rowanellis-113/workerlet-bench:v0.7.2

docker run --rm --privileged --cgroupns=private \
  ghcr.io/rowanellis-113/workerlet-bench:v0.7.2 --lanes all --full
```

Check the versions in the output. A local run, even with `--full`, produces
an observation. A [publishable record](../../bench/SPEC.md) requires all
three tests from one session and replay of the archived evidence. Use
`python3 bench/bench.py --help` for runtime selection and cache options.

## Historical source

Read the dated checkpoints and their recorded measurements in the
[English journal](../history/archives/2026-11-17/performance-benchmarks.md.txt). They are not current release instructions.
