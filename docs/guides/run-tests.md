# Testing and validation

Choose the checks that exercise the change. Keep the source revision, build, test selection, exit code and raw failures or skips with the result.

## Choose the Right Check

| Change | Start with | What it does not establish |
| --- | --- | --- |
| Documentation | Documentation/link/archive audit; execute changed examples where possible | Runtime or release qualification |
| Runtime or Host behavior | Relevant CTests, causal regression and adjacent lifetime/policy tests | Unselected configurations or platforms |
| Streams and WebSockets | [Live delivery and cleanup](#streaming-and-websockets) | A 30-minute memory trend or sustained network capacity |
| Node.js compatibility | [Worker contracts, npm bundles and upstream cases](#nodejs-compatibility) | Support for every Node.js API or npm package |
| Standards/framework behavior | Pinned references, actual runtime cases and negative controls | Full browser or ECMA-429 conformance |
| Sanitizer changes | Dedicated instrumented build with matching provider coverage | Production RSS or throughput |
| Release | Full required CI, actual platform packages, source-bound review and asset verification | Closure of every historical issue |
| Performance | The complete declared benchmark protocol and session | Acceptance from CI timing or sampled diagnostics alone |

## Documentation Checks

From the repository root, using the project's Node runtime:

```sh
python3 tools/refresh-documentation-data.py --check
python3 tools/generate-readme-charts.py --check
node tests/audit-current-docs.mjs .
node --test tests/test_documentation_archive.mjs
node tests/audit-testing-validity-workflow.mjs .
python3 tests/test_perf_archive.py
```

The [coverage inventory](../data/documentation-coverage.json) separates
current pages from dated plans and exact archives. The checks verify links,
source identity, chart data, release evidence and workflow contracts.
Run the examples you change separately.

For changes to the performance site or archive format, also run the
[full archive replay and layout checks](../../perf-site/README.md#prepare-the-site).
Use local archives when reviewing a measurement before publication.

The three release archives cover throughput, startup and copies of one
app. For the [independent app chart](../../bench/app-density.md#run-and-replay),
run `python3 bench/app-density.py --verify DIR` against its own run directory.
The offline `benchmark_app_density` test checks the runner with fixtures.

## Streaming and WebSockets

Use Linux, Node.js 24.14.0 and a [Release build](build-from-source.md)
with `WORKERLET_BUILD_HOST=ON` and `BUILD_TESTING=ON`. Run these checks
from the repository root. The managed tests need a working [strict sandbox](../reference/platform-support.md#strict-sandbox).

```sh
ctest --test-dir build-release --no-tests=error --output-on-failure \
  -R '^worker_long_stream_(memory|sse)_smoke$'

node tests/test_long_stream_sse_managed.mjs \
  --host build-release/workerlet --worker build-release/workerlet-core \
  --managed --mode gated --chunks 80000

node tests/test_long_stream_ws_managed.mjs \
  --host build-release/workerlet --worker build-release/workerlet-core \
  --mode all
```

The two CTests use 4,000 chunks. The [managed SSE test](../../tests/test_long_stream_sse_managed.mjs)
then delivers 80,000 chunks in stages. Check that `received` equals
`totalChunks` and that `workerPid0` matches `workerPid1`.

The [WebSocket test](../../tests/test_long_stream_ws_managed.mjs) checks
80,000 echo frames, 32 concurrent connections, clean closes and resets,
then a paused reader. Use `--mode echo` to run just the first case.
Keep its memory samples separate from any throughput repeats.

### Check an upgrade with background work

```sh
ctest --test-dir build-release --no-tests=error --output-on-failure \
  -R '^(module_worker_tail_lifecycle|worker_websocket|host_local_workerlet_policy)$'
```

The [tail lifecycle test](../../tests/test_module_worker_tail_lifecycle.cc)
returns a 101 response with an immediately resolved promise, a rejected
promise, then a mix of settled and delayed tasks. Each case must keep
the socket usable and serve another HTTP request on the same worker.
The Host policy test also checks the [local path fix](../reference/web-conformance.md#v073-request-lifetime-and-local-paths).

### Reading the 30-minute SSE record

The [v0.7.3 measurement](../reference/benchmarks.md#websocket-and-sse-stability)
used an instrumented driver with a 2,700-second request timeout. The
checked-in managed test sets 120 seconds. A 30-minute response would
exceed that deadline.

Open [`sse30m.timeline`](../data/stability-v073.json) and compare `open-1m`
with `open-30m-pre-eof` to measure growth during delivery. Compare the first and
last samples separately to see what remained after the response closed.

## Node.js compatibility

Use the [v0.7.4 checkout](build-from-source.md#build-v074) with `BUILD_TESTING=ON`. The
commands below assume `build-release` and the repository's locked npm
dependencies. Use Node.js 24.14.0 to match CI.

| Question | Check |
| --- | --- |
| Do flags, request isolation and quotas work? | `worker_nodejs_compat_contract` runs the worker directly. |
| Does a package resolve and run? | [npm package tests](use-nodejs-compat.md#run-the-npm-package-tests) bundle with `workerd,worker` and `worker`. |
| Which Node.js behaviors match? | The upstream suite runs selected `test/parallel` files from [Node.js v24.14.0](https://github.com/nodejs/node/tree/f657bb8ed86365ff3fdbe32e27563e778b41486a/test/parallel). |

```sh
ctest --test-dir build-release --no-tests=error --output-on-failure \
  -R '^worker_nodejs_compat_contract$'
npm test -- --build-dir build-release
node --test tests/node-compat/runner-contract.test.mjs
```

### Run the upstream suite

From the repository root, fetch the pinned tests once. Use a separate
directory for the Node.js checkout. Run the full check on Linux with the
strict sandbox enabled.

```sh
node tools/run-node-parallel-suite.mjs \
  --mode checkout --node-root build-release/node-test-src

node tools/run-node-parallel-suite.mjs \
  --mode gate --node-root build-release/node-test-src \
  --build-dir build-release --strict-sandbox on --concurrency 2 \
  --output build-release/node-parallel-compat-report.json
```

The runner verifies file hashes, bundles each selected test with a
[`test/common` adapter](../../tests/node-compat/common-shim.mjs) and runs it
inside a worker. Tests that depend on the Node CLI, privileged OS fixtures
or unsupported modules fall outside the selection. The
[manifest](../../tests/node-compat/manifest.json) records the expected
outcome of each selected file.

| Expected outcome | Files | What the runner checks |
| --- | ---: | --- |
| `expectedPass` | 555 | The test must pass. |
| `expectedRuntimeSkip` | 5 | The test must report a skip at runtime. |
| `expectedSandboxLimitSkip` | 4 | The worker must reject an oversized buffer or deep call stack with a recognized error. A crash fails the check. |

On Linux at `4ea55c6c` the summary reads `executed=564 pass=555 runtimeSkip=5 fail=4`.
The four limit checks appear under `fail`. Check the final exit code and
the individual outcomes. A new failure cannot replace an expected one.
The full run rejects new candidates without expectations, missing tests
and any entries in `expectedFail` or `excludedVacuous`.

To investigate one group, add `--module stream` to the second command.
Use `--mode survey` for exploration. Run the unfiltered gate before
reporting [compatibility results](../reference/web-conformance.md#nodejs-test-coverage).

## Local Development Tests

Prepare the [build dependencies](build-from-source.md), including all locked framework
packages. Use a separate Debug build:

```sh
cmake -S . -B build-dev -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug -DWORKERLET_ENABLE_LTO=OFF \
  -DWORKERLET_STATIC_PROVIDERS=OFF \
  -DWORKERLET_BUILD_HOST=ON -DBUILD_TESTING=ON
cmake --build build-dev --parallel 2
ctest --test-dir build-dev --show-only=json-v1
```

The last command lists registrations; it does not run them. Run relevant tests
with an explicit empty-selection failure:

```sh
ctest --test-dir build-dev --no-tests=error --output-on-failure \
  -R '^(worker_memory_metrics_reclaimed|worker_memory_metrics_retained)$'
```

A broad local development run without an installed WPT checkout can explicitly
exclude only the missing-WPT sentinel:

```sh
ctest --test-dir build-dev --no-tests=error --output-on-failure \
  -E '^wpt_conformance_not_configured$'
```

**This intentionally omits WPT and is not full CI acceptance.** Other required
reference/client inputs can still fail their own checks. Do not add exclusions,
repeat failed tests until green, increase budgets or reinterpret skips as passes.
Windows commands must run natively with the prerequisites in [Windows](build-on-windows.md).

### Debugger Tests

`WORKERLET_ENABLE_DEBUGGER` defaults to `OFF`. Default builds register and run the
fail-closed behavior checks for disabled debugger flags, while the CDP
debugger suite (`-L debugger`) is compiled and registered only when configured
with `-DWORKERLET_ENABLE_DEBUGGER=ON`:

```sh
cmake -S . -B build-debugger -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug -DWORKERLET_ENABLE_LTO=OFF \
  -DWORKERLET_STATIC_PROVIDERS=OFF \
  -DWORKERLET_BUILD_HOST=ON -DWORKERLET_ENABLE_DEBUGGER=ON -DBUILD_TESTING=ON
cmake --build build-debugger --parallel 2
ctest --test-dir build-debugger --no-tests=error --output-on-failure -L debugger
```

## Pinned Web Platform Tests

Obtain the repository and exact revision declared in
[`tests/wpt/manifest.json`](../../tests/wpt/manifest.json). Configure its absolute
checkout path:

```sh
cmake -S . -B build-wpt -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug -DWORKERLET_ENABLE_LTO=OFF \
  -DWORKERLET_STATIC_PROVIDERS=OFF \
  -DWORKERLET_BUILD_HOST=ON -DBUILD_TESTING=ON \
  -DWORKERLET_WPT_ROOT=/absolute/path/to/pinned/wpt
cmake --build build-wpt --parallel 2
ctest --test-dir build-wpt --no-tests=error --output-on-failure
```

Keep the file inventory, source hashes and raw CTest result. The ordinary
suite must exit successfully. The separate workerd comparison checks
portability. See the [conformance reference](../reference/web-conformance.md)
for known differences and expected failures.

### Pinned ES2022–ES2025 Test262 Gate

The repository vendors an unmodified, SHA-256-locked 80-file ES2022–ES2025
`tc39/test262` corpus under [`tests/test262/`](../../tests/test262/manifest.json)
so every platform runs the language conformance gate offline without an external
checkout:

```sh
ctest --test-dir build-dev --no-tests=error --output-on-failure -L test262
node tools/run-test262-gate.mjs \
  --host build-dev/workerlet --worker build-dev/workerlet-core \
  --verify-differential docs/data/test262-differential-v060.json
```

Pass `--workerd /path/to/locked/workerd --differential-output docs/data/test262-differential-v060.json`
when regenerating or re-verifying the live differential ledger against locked
`workerd v1.20261010.1`.

## WebSocket and Independent Clients

For a focused v0.7.3 check, run the lifecycle and local Host tests.
They cover early `waitUntil()` completion, request slot reuse after
cancellation and local directory policy.

```sh
ctest --test-dir build-release --no-tests=error --output-on-failure \
  -R '^(module_worker_tail_lifecycle|host_local_workerlet_policy)$'
```

The reference gate uses locked workerd, Node and Python/client identities.
For a Linux development environment with Node 24.14.0 and full Python 3.12.3:

```sh
node tools/workerd-reference.mjs install /tmp/workerlet-workerd/workerd
export WORKERLET_WORKERD_REF=/tmp/workerlet-workerd/workerd
python3.12 tools/setup-ws-interop-python.py /tmp/workerlet-ws-clients
export WORKERLET_WS_INTEROP_PYTHON=/tmp/workerlet-ws-clients/bin/python
export WORKERLET_WS_INTEROP_NODE_PACKAGE=/tmp/workerlet-ws-clients/node-ws
node tools/run-workerd-ws-gate.mjs build-dev build-dev/workerd-ws-evidence
```

Use short, private paths for native socket fixtures. The gate checks complete
registration, actual reference/product runs, semantic observations, source and
binary identities, negative controls and shutdown. Installing a reference or
running an API-only subset does not complete the gate. The Linux comparison
includes a managed backend. See the [WebSocket comparison](../reference/protocol/websocket-semantics.md)
for the profiles exercised on each platform.

## Managed Host

Use a build with the Host and tests enabled. Set `--test-dir` to the build
directory and add `-C Release` for a multi-configuration Release build.

```sh
ctest --test-dir build --output-on-failure --no-tests=error \
  -R '^host_managed_(fs|cross_platform)$'
```

`host_managed_fs` checks private storage. `host_managed_cross_platform`
starts a Host, deploys two versions, rolls back, restarts and checks that
retirement persists. You can also run the integration test directly
against an extracted package from the repository root.

```sh
node tests/test_host_managed_cross_platform.mjs \
  --host "$(command -v workerlet)" --worker "$(command -v workerlet-core)"
```

```powershell
$hostBin = (Get-Command workerlet.exe).Source
$workerBin = (Get-Command workerlet-core.exe).Source
node tests/test_host_managed_cross_platform.mjs --host $hostBin --worker $workerBin
```

For manual checks see [Deploy an app](deploy-managed.md).

## Sanitizers, Fuzzing and Isolation

Use dedicated build trees for ASan, UBSan and TSan. Do not reuse their binaries
for ordinary performance evidence or combine TSan with ASan/UBSan. CMake disables
LTO for instrumentation and rejects unsupported allocator/profile combinations.

The current hosted TSan lane uses **Clang on Ubuntu**; the exact compiler,
provider flags, exclusions and budgets are in the
[checked-in workflow](../../.github/workflows/testing-validity.yml). Older journal
sections about a local GCC/musl environment are historical, not a universal
Clang prohibition.

Linux has two distinct sandbox profiles:

- `WORKERLET_SANDBOX_PROFILE=production`: production isolation policy; required for
  production isolation acceptance.
- `WORKERLET_SANDBOX_PROFILE=sanitizer`: diagnostic policy requiring sanitizer
  instrumentation. It permits tooling operations needed by the instruments and
  is not the production security policy.

Instrumented provider compilation must be verified; linking a sanitizer driver
against uninstrumented dependency objects is not complete coverage. Fatal
sanitizer reports and ordinary sanitizer-test failures cannot be waived as RSS
measurement differences. The narrowly scoped instrumented-memory acceptors keep
raw results and require their original conditions.

Fuzz evidence includes the actual selected harnesses, corpus, budgets, fatal
diagnostics and execution outcome. A compile or a later seed passing does not
close an earlier timeout's cause.

For sandbox checks, unavailable cgroup/namespace/filesystem prerequisites must
remain genuine skips or failures. Delegated Linux CI requires real positive
isolation execution; macOS/Windows native passes cannot replace it. Do not
change host security policy or global system settings just to make a test pass.

## Full Qualification and Evidence

The hosted validity workflow covers Release/LTO, ASan/UBSan/TSan, fuzz, native
macOS and Windows, plus a final hosted evidence index. Release packaging depends
on successful validation. Supplemental Debug and uninterrupted soak evidence is
recorded separately for the qualifying source. Follow the actual workflow and
qualification contract, not a copied historical test count.

Keep at least:

- Exact product commit/tree, dependency locks, build configuration and binary
  identities; distinguish the product checkout from a workflow overlay commit.
- Registration inventory, actual exit code, JUnit, `Testing/Temporary/LastTest.log`
  and complete relevant command logs, including failed and skipped results.
- Reference and tool identities, provider instrumentation, real protocol/OS
  observations, original selections and budgets.
- Package archives, original SHA-256 sidecars, metadata/file manifest, SBOM and
  actual native program compatibility checks.
- Separate reviews for archive integrity and semantic acceptance. An index or a
  coordinator's exit code cannot override a real failed test.

Any infrastructure-only retry needs explicit scope and authorization. Retain the
original outcome and attempt provenance; never present a retried execution as
first-attempt evidence or rerun unrelated successful jobs.

[Release evidence](../reference/release-status.md) ·
[Benchmark method](../reference/benchmarks.md) ·
[Archived test journal](../history/archives/2026-11-17/testing.md.txt)
