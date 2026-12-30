# Install workerlet

Choose the SDK for your OS and CPU. Each archive contains both `workerlet`
and `workerlet-core`. Keep them together. To try a handler with Chrome
DevTools, use the [debugger image](run-application.md#debug-with-chrome-devtools-ghcriorowanellis-113workerlet).

[Linux or macOS](#install-on-linux-or-macos) · [Windows](#install-on-windows) · [Docker](#official-container-images-ghcr-ubuntu-2204-amd64--arm64)

## Release Channels

| Channel | Version | Source commit |
| --- | --- | --- |
| Official release (`Latest`) | [v0.7.2](https://github.com/rowanellis-113/workerlet/releases/tag/v0.7.2) | `a8e1a341ac04fa0d041d0148126c7d144096d9e2` |

Pin the published tag in automation. The commands below install v0.7.2.
For the v0.7.3 candidate, [build the measured revision](build-from-source.md#build-the-v073-candidate).
Use that build for [Brotli streams and Node timer handles](use-nodejs-compat.md#what-changes-in-a-source-build).
Check [release status](../reference/release-status.md#release-and-development-channels)
for the source and verification record of each build.

## Install on Linux or macOS

The installer selects the OS, CPU and libc, checks the SHA-256 sidecar
and installs under `$HOME/.local`. On Linux, use `--libc gnu`, `--libc musl`
or `WORKERLET_LIBC` to select a libc explicitly.

Current official release (`v0.7.2`):

```sh
curl -fsSL https://github.com/rowanellis-113/workerlet/releases/download/v0.7.2/install.sh \
  | WORKERLET_REPO=rowanellis-113/workerlet bash -s -- v0.7.2
```

To install under a different prefix, use this command instead.

```sh
curl -fsSL https://github.com/rowanellis-113/workerlet/releases/download/v0.7.2/install.sh \
  | WORKERLET_REPO=rowanellis-113/workerlet bash -s -- --prefix "$HOME/opt/workerlet" v0.7.2
```

For the default prefix, verify both executables in the same shell.

```sh
export PATH="$HOME/.local/bin:$PATH"
workerlet --version
workerlet-core --version
```

Both should report `0.7.2`. [Run a handler](run-application.md) or
[deploy a managed app](deploy-managed.md).

### Manual download

Use Bash and the file name for your platform. This example uses Linux
x86_64 with glibc 2.28 or later. For static musl, set
`archive=workerlet-0.7.2-linux-musl-x86_64.tar.gz` instead.

```bash
base=https://github.com/rowanellis-113/workerlet/releases/download/v0.7.2
archive=workerlet-0.7.2-linux-gnu-x86_64.tar.gz
curl -fSLO "$base/$archive"
curl -fSLO "$base/$archive.sha256"
sha256sum -c "$archive.sha256" && tar -xzf "$archive"
```

Add the extracted `bin` directory to `PATH`. Keep TLS verification enabled.

## Install on Windows

Run PowerShell in a new directory. These commands verify the Windows x86_64
archive before extracting it. They change `PATH` only in the current terminal.

```powershell
$ErrorActionPreference = 'Stop'
$base = 'https://github.com/rowanellis-113/workerlet/releases/download/v0.7.2'
$archive = 'workerlet-0.7.2-windows-x86_64.zip'
$sidecar = "$archive.sha256"
Invoke-WebRequest "$base/$archive" -OutFile $archive
Invoke-WebRequest "$base/$sidecar" -OutFile $sidecar

$expected = ((Get-Content -Raw $sidecar).Trim() -split '\s+')[0]
$actual = (Get-FileHash $archive -Algorithm SHA256).Hash
if ($actual -ine $expected) { throw 'SHA-256 mismatch' }

$dest = "$HOME\workerlet-0.7.2"
Expand-Archive -LiteralPath $archive -DestinationPath $dest
$bin = Join-Path $dest 'workerlet-0.7.2-windows-x86_64\bin'
$env:Path = "$bin;$env:Path"
workerlet.exe --version
workerlet-core.exe --version
```

Expect `0.7.2` from both commands. [Start a local app](run-application.md)
or [prepare a private managed directory](deploy-managed.md#windows).

## Official Container Images (GHCR, Ubuntu 22.04 `amd64` / `arm64`)

Both images support `linux/amd64` and `linux/arm64`.

| Image | Use |
| --- | --- |
| `ghcr.io/rowanellis-113/workerlet:v0.7.2` | [Run an app and attach Chrome DevTools](run-application.md#debug-with-chrome-devtools-ghcriorowanellis-113workerlet) |
| `ghcr.io/rowanellis-113/workerlet-bench:v0.7.2` | [Run the benchmark suite](../reference/benchmarks.md#reproducing-benchmarks-locally) |

<a id="development-package-matrix"></a>

## Published Packages

The installer requires a matching OS and CPU. Choose GNU for glibc 2.28 or
later, or the static musl build for Alpine and minimal Linux images.
Select the native CPU on macOS.

| Platform | SDK archive |
| --- | --- |
| Linux x86_64 (`manylinux_2_28`) | `workerlet-0.7.2-linux-gnu-x86_64.tar.gz` |
| Linux arm64 (`manylinux_2_28`) | `workerlet-0.7.2-linux-gnu-arm64.tar.gz` |
| Linux x86_64 (`musl`) | `workerlet-0.7.2-linux-musl-x86_64.tar.gz` |
| Linux arm64 (`musl`) | `workerlet-0.7.2-linux-musl-arm64.tar.gz` |
| macOS arm64 | `workerlet-0.7.2-darwin-arm64.tar.gz` |
| macOS x86_64 | `workerlet-0.7.2-darwin-x86_64.tar.gz` |
| Windows x86_64 | `workerlet-0.7.2-windows-x86_64.zip` |

Each SDK contains the Host, worker, bytecode compiler, runtime library,
headers, CMake package, build metadata, file manifest, licenses and SPDX
SBOM. The Linux `workerlet-bench-tools` archives provide `loadgen` and
`cold-start`. Each archive has a `.sha256` sidecar.

## Keep Artifact Identities Together

Use the Host, worker, runtime library and compiler from one build. For
trusted bytecode, compare the compiler's compatibility ID with the
[runtime build information](../reference/embedding-api.md).

```sh
workerlet-compile --print-compatibility-id
```
