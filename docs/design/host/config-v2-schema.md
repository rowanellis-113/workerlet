# Host and application configuration

Use `workerlet/host-v3` for operator policy and `workerlet/app-v4` for a Module
Worker. Start with the [working example](../../guides/configure-application.md#run-the-example).
This reference covers [example files](#section-3), [Host fields](#section-4)
and [local startup](#section-5).

## Who sets each field <a id="section-1"></a>

| File | Owner | Controls |
| --- | --- | --- |
| `host.json` | Operator | Listeners, paths, Admin socket, trusted keys, isolation, recovery and machine capacity |
| `host.json` | Operator | Per-app defaults, maximums, permission ceilings and allowed compatibility flags |
| `workerlet.json` | Application | Entry point, permissions, Bindings, health checks, worker, request and pool settings |

## Units and inheritance <a id="section-2"></a>

Write durations and sizes as strings with an integer and a unit.

| Value | Units | Examples |
| --- | --- | --- |
| Duration | `ms`, `s`, `m` | `"500ms"`, `"30s"`, `"1m"` |
| Size | `KiB`, `MiB`, `GiB`, `KB`, `MB`, `GB` | `"32KiB"`, `"2GB"` |

The parser rejects hours (`h`), bare bytes (`B`) and unitless sizes.
Worker counts and descriptor limits are JSON integers.

The Host checks explicit app settings first, then Host defaults, then
built-in values. An app value or Host default above a maximum is invalid.

| Setting | When both app and Host default omit it |
| --- | --- |
| `worker.memoryMax` | Use the Host maximum if present. Otherwise the platform defaults apply. |
| `worker.jsHeap` | 64 MiB, capped at the Host maximum and checked against the resolved memory budget |
| `worker.fileDescriptors` | 64, capped at the Host maximum. Allowed range 4 through `UINT32_MAX`. |
| `request.timeout` | 30s, capped at the Host maximum |
| `request.maxInflight` | 64 requests per worker, capped at the Host maximum |
| `request.tailTimeout` | 30s, capped at the Host maximum. Zero disables background work. |
| `pool` | One fixed worker. See [elastic pool defaults](elastic-pools.md#section-9) for scale-to-zero. |

The JS heap must fit `INT_MAX`. A 32 MiB memory limit with an inherited
64 MiB heap fails validation. Set both values together.

An app that omits `compatibility.flags` inherits the Host defaults.
An empty list opts out. See [Node.js flags](../../guides/use-nodejs-compat.md#choose-the-flags)
for the allowed combinations.

### Network targets

Use `host` or `host:p1,p2` in Host `permissions.fetchTargets`, app
`permissions.fetch.allow` and app `bindings.<id>.permissions.net.allow`.
The parser accepts names, `*.` wildcards, IP literals and CIDR prefixes.
Ports range from 1 to 65535. A Binding manifest grants one port per target.
The compiler checks each requested port against the installed package.

## Minimal and full configuration examples <a id="section-3"></a>

### 3.1 Minimal configuration

#### Minimal `host.json`

Use this path router with `--mode managed` and `--data-dir`. For local
development, use [the single-app listener](../../../examples/configuration/host.json).

```json
{
  "apiVersion": "workerlet/host-v3",
  "listeners": [
    {
      "name": "public",
      "tcp": "127.0.0.1:8080",
      "routing": {
        "mode": "path"
      }
    }
  ]
}
```

#### Minimal `workerlet.json` (`workerlet/app-v4`)

```json
{
  "apiVersion": "workerlet/app-v4"
}
```

### 3.2 Extended examples

#### Full `host.json`

This Linux example assumes the operator has provisioned the listed
directories, trusted key, Binding and delegated cgroup. For a policy shared
across systems, use [the portable template](../../../examples/configuration/host-managed.json)
and set [storage paths at launch](../../reference/host-configuration.md#storage-and-the-admin-socket).


```json
{
  "apiVersion": "workerlet/host-v3",
  "paths": {
    "applications": "/srv/workerlet/applications",
    "state": "/srv/workerlet/state",
    "secrets": "/srv/workerlet/secrets/{application}",
    "bindings": "/etc/workerlet/bindings"
  },
  "admin": {
    "unix": "/run/workerlet/admin.sock"
  },
  "isolation": {
    "mode": "strict",
    "required": ["platform-strict"],
    "linux": {
      "required": ["cgroup_v2"],
      "cgroupRoot": "/sys/fs/cgroup/workerlet"
    }
  },
  "trustedBytecodeKeys": {
    "2026-11": "/etc/workerlet/keys/ed25519-2026-11.pub"
  },
  "listeners": [
    {
      "name": "public",
      "tcp": "0.0.0.0:8080",
      "publicOrigin": "https://apps.example.com",
      "trusted": false,
      "routing": {
        "mode": "subdomain",
        "suffix": ".apps.example.com"
      },
      "limits": {
        "connections": 512,
        "headerSize": "32KiB",
        "headerTimeout": "5s",
        "bodyIdleTimeout": "30s",
        "streamIdleTimeout": "60s",
        "writeTimeout": "10s",
        "channels": 128
      },
      "cors": {
        "allowedOrigins": [
          "https://dev.example.com"
        ],
        "allowedMethods": [
          "GET",
          "POST",
          "OPTIONS"
        ],
        "allowedHeaders": [
          "content-type",
          "workerlet-app",
          "access-token"
        ],
        "allowCredentials": false,
        "maxAge": "86400s"
      }
    }
  ],
  "permissions": {
    "modules": [
      "workerlet:env",
      "workerlet:fs",
      "workerlet:storage",
      "workerlet:stdio"
    ],
    "environmentNames": [
      "APP_MODE",
      "DATABASE_*"
    ],
    "fsReadRoots": [
      "/srv/workerlet/config"
    ],
    "fetchTargets": [
      "api.example.com:443",
      "metrics.example.com:443"
    ],
    "storageNamespaces": [
      "session"
    ],
    "stdioStreams": [
      "stdout",
      "stderr"
    ],
    "engine": {
      "deny": [
        "eval",
        "wasm"
      ]
    }
  },
  "defaults": {
    "worker": {
      "memoryMax": "256MiB",
      "jsHeap": "64MiB",
      "fileDescriptors": 64
    },
    "request": {
      "timeout": "5s",
      "tailTimeout": "15s",
      "maxInflight": 64
    },
    "pool": {
      "workers": 2,
      "queueRequests": 256,
      "queueTimeout": "10s"
    },
    "compatibility": {
      "date": "2026-12-01",
      "flags": [
        "nodejs_compat"
      ]
    }
  },
  "maximums": {
    "worker": {
      "memoryMax": "512MiB",
      "jsHeap": "256MiB",
      "fileDescriptors": 256
    },
    "request": {
      "timeout": "30s",
      "tailTimeout": "30s",
      "maxInflight": 128
    },
    "pool": {
      "workers": 16,
      "queueRequests": 1024,
      "queueTimeout": "30s"
    },
    "compatibility": {
      "allowedFlags": [
        "nodejs_compat",
        "service_worker_syntax"
      ]
    }
  },
  "capacity": {
    "workersTotal": 64,
    "memory": "2GiB",
    "channelsTotal": 1024,
    "maxChannelMessageSize": "1MiB",
    "channelIdleTimeout": "60s"
  },
  "tenancy": {
    "defaultQuota": {
      "maxWorkers": 16,
      "hardMemory": "512MiB"
    },
    "overrides": {
      "vip-acme": {
        "maxWorkers": 32,
        "minSoftMemory": "256MiB",
        "hardMemory": "1GiB"
      }
    }
  },
  "recovery": {
    "crashBudget": {
      "maxEvents": 5,
      "window": "60s"
    },
    "healthCheck": {
      "interval": "30s",
      "failures": 3
    }
  }
}
```

#### Full `workerlet.json` (`workerlet/app-v4`)

```json
{
  "apiVersion": "workerlet/app-v4",
  "entry": "bundle.mjs",
  "permissions": {
    "modules": [
      "workerlet:env",
      "workerlet:fs",
      "workerlet:storage",
      "workerlet:stdio"
    ],
    "env": {
      "APP_MODE": {
        "value": "production"
      },
      "DATABASE_URL": {
        "valueFrom": "db-url"
      }
    },
    "fs": {
      "read": {
        "allow": [
          "/srv/workerlet/config"
        ],
        "deny": [
          "/srv/workerlet/config/private.json"
        ]
      }
    },
    "fetch": {
      "allow": [
        "api.example.com:443",
        "metrics.example.com:443"
      ]
    },
    "storage": {
      "namespaces": [
        "session"
      ]
    },
    "stdio": [
      "stdout",
      "stderr"
    ],
    "engine": {
      "deny": [
        "eval",
        "wasm"
      ]
    }
  },
  "bindings": {
    "redis": {
      "envName": "REDIS",
      "permissions": {
        "net": {
          "allow": [
            "10.0.1.15:6379"
          ]
        }
      },
      "config": {
        "keyPrefix": "orders:"
      },
      "secrets": {
        "password": {
          "valueFrom": "redis-password"
        }
      }
    }
  },
  "worker": {
    "memoryMax": "256MiB",
    "jsHeap": "64MiB",
    "fileDescriptors": 64
  },
  "request": {
    "timeout": "5s",
    "tailTimeout": "15s",
    "maxInflight": 64
  },
  "pool": {
    "workers": 2,
    "queueRequests": 256,
    "queueTimeout": "10s"
  },
  "healthCheck": {
    "path": "/health",
    "timeout": "2s"
  }
}
```

#### Restrict dynamic code with `permissions.engine`

The `deny` array accepts `"eval"` and `"wasm"` once each. Omitting the
field or passing an empty array adds no restrictions.

| Operation | Result when denied |
| --- | --- |
| `eval` | Blocks `eval`, `new Function` and the generator and async function constructors |
| `wasm` | `Module`, `compile`, `instantiate(bytes)`, `compileStreaming` and `instantiateStreaming` fail with `WebAssembly.CompileError`. `validate()` returns `false` before WAMR runs. |

The Host combines both deny lists into `WORKERLET_PERMISSION_ENGINE` rules.
Either party can disable an operation. For positive grants such as modules
or network targets, both parties must allow the request.

Set `permissions.engine.deny` in `workerlet/host-v3` or `workerlet/app-v4`.
A Host Wasm denial also covers trusted Bindings.

## Capacity scopes and Host field reference <a id="section-4"></a>

### 4.1 Per-application and machine-wide worker limits

In managed mode, one `workerlet` hosts several applications. Size individual pools and the machine-wide process budget separately.

```text
Host capacity.workersTotal = 64 (maximum total worker processes)
 ├── orders:  workerlet.json sets pool.workers = 2
 ├── payment: workerlet.json omits pool and inherits host defaults.pool.workers = 2
 ├── search:  workerlet.json sets pool.workers = 12, below host maximums.pool.workers = 16
 └── Slots available to other deployments: 64 - (2 + 2 + 12) = 48
```

| Setting | Scope | Effect |
| --- | --- | --- |
| `workerlet.json` → `pool.workers` | One application | Number of worker processes requested by the application. |
| `host.json` → `defaults.pool.workers` | Per-application default | Allocation when the application omits `pool.workers`. |
| `host.json` → `maximums.pool.workers` | Per-application ceiling | Prevent a single pool from consuming the whole machine. |
| `host.json` → `capacity.workersTotal` | All applications on the Host | Reject a deployment that would take the sum of `pool.workers` above this limit. |

### 4.2 Host v3 field reference

| Section | Required or default | Purpose |
| --- | --- | --- |
| `paths` | Managed storage paths can come from `--data-dir` | Applications, state and a secrets template ending in `{application}`. Set `bindings` explicitly to enable the registry. |
| `admin` | `unix` defaults to `<root>/run/admin.sock` with `--data-dir` | The full socket path can use up to 103 bytes on macOS or 107 on Linux and Windows. |
| `isolation` | Managed workers use `strict` | Combine common requirements with the active OS block. See [accepted values and Linux cgroup setup](../../reference/host-configuration.md#isolation). |
| `trustedBytecodeKeys` | Empty | Map key IDs to absolute Ed25519 public key paths. Only managed mode with `--data-dir` accepts bare filenames under `<data-dir>/keys/`. |
| `listeners[]` | Exactly one listener with `name`, `tcp` and `routing.mode` | Public origin, trusted ingress, routing, request limits and CORS |
| `permissions` | No resource grants, empty `engine.deny` | Limit modules, environment, read roots, network targets, storage and standard streams. Combine Host and app engine denials. |
| `defaults` and `maximums` | See [inheritance](#section-2) | Set per-app limits and compatibility settings. |
| `capacity` | One worker and 1024 channels | Machine-wide worker and memory limits. Messages default to 1 MiB and idle channels to 60s. |
| `tenancy` | Disabled | Set `defaultQuota` and per-tenant overrides for workers and memory. |
| `recovery` | 5 crashes in 60s, 3 failed probes 30s apart | Quarantine unstable workers and schedule health checks. |

Both modes support `path`, `subdomain` and `header` routing. Only the local
Host accepts `single`.
The default public origin is `http://<tcp>`. Exact CORS origin allowlists
add `Vary: Origin`. A wildcard response uses `Access-Control-Allow-Origin: *`.

## Run the package locally <a id="section-5"></a>

Put `workerlet.json` and `bundle.mjs` in the same directory. Use `entry` if
the bundle has a different name. Run from its parent directory.

```sh
workerlet --app-dir ./dist --strict-sandbox on --ready-fd 1
```

The local Host mounts the app at `/` and finds the worker beside the Host
executable. Use `--host-config` to check the operator's ceilings. See
[local options](../../reference/host-configuration.md#local-options) for
CLI overrides and [managed deployment](../../guides/deploy-managed.md)
for versioned packages on Linux, macOS and Windows.
