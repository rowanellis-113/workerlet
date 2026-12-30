// Generated from docs/data/stability-v073.json (clean Release+LTO stability measurements).
window.WORKERLET_PERF_STABILITY = {
  "commit": "4ea55c6cbfc5b74bc9f62a61466f31ceb11cfbf5",
  "machine": "Intel i5-12400F, WSL2 Linux, Release with LTO",
  "measuredDateUTC": "2026-12-30",
  "nodeDriver": "24.14.0",
  "schema": 1,
  "sse30m": {
    "activeStreamingSec": 1801.799,
    "appSchema": "workerlet/app-v4",
    "digestSha256": "61d97001725bf419b4cdc6c3b5cc56c0797f04a213a4d40c8361b16ee05bed8c",
    "hostPssDeltaOpen1mTo30mKiB": 1,
    "hostPssOpen1mKiB": 7550,
    "hostPssOpen30mKiB": 7551,
    "hostPssSettledKiB": 7551,
    "hostPssWarmIdleKiB": 7527,
    "hostSha256": "7a73b1ae61e707a20d50f7d6764c35a53ae3a221e4a1122e1dbe6b514291696e",
    "instrumentedHarnessSHA256": "48481784bd8b024a917c99ca9c83e4bac1a669a66ea20900ca5dfac1940c46cd",
    "intervalMs": 100,
    "ok": true,
    "preEofHoldSeconds": 5,
    "requestTimeoutSeconds": 2700,
    "sameWorkerPid": true,
    "samplingIntervalEvents": 600,
    "timeline": [
      {
        "elapsedSec": 0.004,
        "hostPssKiB": 7527,
        "label": "warm-idle-before",
        "received": 0,
        "workerPssKiB": 7420
      },
      {
        "elapsedSec": 60.07,
        "hostPssKiB": 7550,
        "label": "open-1m",
        "received": 600,
        "workerPssKiB": 7648
      },
      {
        "elapsedSec": 120.146,
        "hostPssKiB": 7550,
        "label": "open-2m",
        "received": 1200,
        "workerPssKiB": 7648
      },
      {
        "elapsedSec": 180.183,
        "hostPssKiB": 7550,
        "label": "open-3m",
        "received": 1800,
        "workerPssKiB": 7648
      },
      {
        "elapsedSec": 240.238,
        "hostPssKiB": 7550,
        "label": "open-4m",
        "received": 2400,
        "workerPssKiB": 7648
      },
      {
        "elapsedSec": 300.303,
        "hostPssKiB": 7550,
        "label": "open-5m",
        "received": 3000,
        "workerPssKiB": 7648
      },
      {
        "elapsedSec": 360.361,
        "hostPssKiB": 7550,
        "label": "open-6m",
        "received": 3600,
        "workerPssKiB": 7648
      },
      {
        "elapsedSec": 420.416,
        "hostPssKiB": 7550,
        "label": "open-7m",
        "received": 4200,
        "workerPssKiB": 7648
      },
      {
        "elapsedSec": 480.464,
        "hostPssKiB": 7550,
        "label": "open-8m",
        "received": 4800,
        "workerPssKiB": 7648
      },
      {
        "elapsedSec": 540.516,
        "hostPssKiB": 7550,
        "label": "open-9m",
        "received": 5400,
        "workerPssKiB": 7648
      },
      {
        "elapsedSec": 600.575,
        "hostPssKiB": 7550,
        "label": "open-10m",
        "received": 6000,
        "workerPssKiB": 7648
      },
      {
        "elapsedSec": 660.631,
        "hostPssKiB": 7550,
        "label": "open-11m",
        "received": 6600,
        "workerPssKiB": 7648
      },
      {
        "elapsedSec": 720.688,
        "hostPssKiB": 7551,
        "label": "open-12m",
        "received": 7200,
        "workerPssKiB": 7649
      },
      {
        "elapsedSec": 780.76,
        "hostPssKiB": 7551,
        "label": "open-13m",
        "received": 7800,
        "workerPssKiB": 7649
      },
      {
        "elapsedSec": 840.82,
        "hostPssKiB": 7551,
        "label": "open-14m",
        "received": 8400,
        "workerPssKiB": 7649
      },
      {
        "elapsedSec": 900.874,
        "hostPssKiB": 7551,
        "label": "open-15m",
        "received": 9000,
        "workerPssKiB": 7649
      },
      {
        "elapsedSec": 960.939,
        "hostPssKiB": 7551,
        "label": "open-16m",
        "received": 9600,
        "workerPssKiB": 7649
      },
      {
        "elapsedSec": 1020.999,
        "hostPssKiB": 7551,
        "label": "open-17m",
        "received": 10200,
        "workerPssKiB": 7649
      },
      {
        "elapsedSec": 1081.053,
        "hostPssKiB": 7551,
        "label": "open-18m",
        "received": 10800,
        "workerPssKiB": 7649
      },
      {
        "elapsedSec": 1141.114,
        "hostPssKiB": 7551,
        "label": "open-19m",
        "received": 11400,
        "workerPssKiB": 7649
      },
      {
        "elapsedSec": 1201.177,
        "hostPssKiB": 7551,
        "label": "open-20m",
        "received": 12000,
        "workerPssKiB": 7649
      },
      {
        "elapsedSec": 1261.238,
        "hostPssKiB": 7551,
        "label": "open-21m",
        "received": 12600,
        "workerPssKiB": 7649
      },
      {
        "elapsedSec": 1321.313,
        "hostPssKiB": 7551,
        "label": "open-22m",
        "received": 13200,
        "workerPssKiB": 7649
      },
      {
        "elapsedSec": 1381.365,
        "hostPssKiB": 7551,
        "label": "open-23m",
        "received": 13800,
        "workerPssKiB": 7649
      },
      {
        "elapsedSec": 1441.417,
        "hostPssKiB": 7551,
        "label": "open-24m",
        "received": 14400,
        "workerPssKiB": 7649
      },
      {
        "elapsedSec": 1501.462,
        "hostPssKiB": 7551,
        "label": "open-25m",
        "received": 15000,
        "workerPssKiB": 7649
      },
      {
        "elapsedSec": 1561.53,
        "hostPssKiB": 7551,
        "label": "open-26m",
        "received": 15600,
        "workerPssKiB": 7649
      },
      {
        "elapsedSec": 1621.597,
        "hostPssKiB": 7551,
        "label": "open-27m",
        "received": 16200,
        "workerPssKiB": 7649
      },
      {
        "elapsedSec": 1681.669,
        "hostPssKiB": 7551,
        "label": "open-28m",
        "received": 16800,
        "workerPssKiB": 7649
      },
      {
        "elapsedSec": 1741.739,
        "hostPssKiB": 7551,
        "label": "open-29m",
        "received": 17400,
        "workerPssKiB": 7649
      },
      {
        "elapsedSec": 1801.799,
        "hostPssKiB": 7551,
        "label": "open-30m-pre-eof",
        "received": 18000,
        "workerPssKiB": 7649
      },
      {
        "elapsedSec": 1807.803,
        "hostPssKiB": 7551,
        "label": "settled-post-eof",
        "received": 18000,
        "workerPssKiB": 7649
      }
    ],
    "totalEvents": 18000,
    "totalOpenSec": 1806.796,
    "workerPid": 913,
    "workerPssDeltaOpen1mTo30mKiB": 1,
    "workerPssOpen1mKiB": 7648,
    "workerPssOpen30mKiB": 7649,
    "workerPssSettledKiB": 7649,
    "workerPssWarmIdleKiB": 7420,
    "workerSha256": "d42096803c6b5519acea6b49f285f8a94096c3d0356ee54fd4707f087a087264"
  },
  "sseGated": {
    "local": {
      "ok": true,
      "received": 80000,
      "sameWorkerPid": true,
      "totalChunks": 80000
    },
    "managed": {
      "ok": true,
      "received": 80000,
      "sameWorkerPid": true,
      "totalChunks": 80000
    }
  },
  "streams80k": {
    "chunksPerRun": 80000,
    "lifecycleControls": {
      "abortPipeTo": true,
      "backpressure": true,
      "cancel": true
    },
    "maxOpenExcursionBytes": 0,
    "pipelines": [
      {
        "allPassed": true,
        "chunks": 80000,
        "heapSeries": [
          {
            "deliveredChunks": 0,
            "label": "idle_baseline",
            "memoryUsedSize": 880175
          },
          {
            "deliveredChunks": 0,
            "label": "cp_0_open",
            "memoryUsedSize": 895727
          },
          {
            "deliveredChunks": 20000,
            "label": "cp_20000_open",
            "memoryUsedSize": 898171
          },
          {
            "deliveredChunks": 40000,
            "label": "cp_40000_open",
            "memoryUsedSize": 898171
          },
          {
            "deliveredChunks": 60000,
            "label": "cp_60000_open",
            "memoryUsedSize": 898171
          },
          {
            "deliveredChunks": 80000,
            "label": "cp_80000_open",
            "memoryUsedSize": 898171
          },
          {
            "deliveredChunks": 0,
            "label": "cp_80000_settled",
            "memoryUsedSize": 889291
          }
        ],
        "maxOpenExcursionBytes": 0,
        "maxSettledDeltaBytes": 9116,
        "minSettledDeltaBytes": 9116,
        "mode": "direct",
        "runs": 5,
        "slopeBytesPerChunk": 0.0
      },
      {
        "allPassed": true,
        "chunks": 80000,
        "heapSeries": [
          {
            "deliveredChunks": 0,
            "label": "idle_baseline",
            "memoryUsedSize": 927989
          },
          {
            "deliveredChunks": 0,
            "label": "cp_0_open",
            "memoryUsedSize": 972501
          },
          {
            "deliveredChunks": 20000,
            "label": "cp_20000_open",
            "memoryUsedSize": 977498
          },
          {
            "deliveredChunks": 40000,
            "label": "cp_40000_open",
            "memoryUsedSize": 977498
          },
          {
            "deliveredChunks": 60000,
            "label": "cp_60000_open",
            "memoryUsedSize": 977498
          },
          {
            "deliveredChunks": 80000,
            "label": "cp_80000_open",
            "memoryUsedSize": 977498
          },
          {
            "deliveredChunks": 0,
            "label": "cp_80000_settled",
            "memoryUsedSize": 952970
          }
        ],
        "maxOpenExcursionBytes": 0,
        "maxSettledDeltaBytes": 24981,
        "minSettledDeltaBytes": 24605,
        "mode": "pipeThrough-1",
        "runs": 5,
        "slopeBytesPerChunk": 0.0
      },
      {
        "allPassed": true,
        "chunks": 80000,
        "heapSeries": [
          {
            "deliveredChunks": 0,
            "label": "idle_baseline",
            "memoryUsedSize": 956525
          },
          {
            "deliveredChunks": 0,
            "label": "cp_0_open",
            "memoryUsedSize": 1042293
          },
          {
            "deliveredChunks": 20000,
            "label": "cp_20000_open",
            "memoryUsedSize": 1046474
          },
          {
            "deliveredChunks": 40000,
            "label": "cp_40000_open",
            "memoryUsedSize": 1046474
          },
          {
            "deliveredChunks": 60000,
            "label": "cp_60000_open",
            "memoryUsedSize": 1046474
          },
          {
            "deliveredChunks": 80000,
            "label": "cp_80000_open",
            "memoryUsedSize": 1046474
          },
          {
            "deliveredChunks": 0,
            "label": "cp_80000_settled",
            "memoryUsedSize": 972210
          }
        ],
        "maxOpenExcursionBytes": 0,
        "maxSettledDeltaBytes": 15685,
        "minSettledDeltaBytes": 15685,
        "mode": "pipeThrough-4",
        "runs": 5,
        "slopeBytesPerChunk": 0.0
      },
      {
        "allPassed": true,
        "chunks": 80000,
        "heapSeries": [
          {
            "deliveredChunks": 0,
            "label": "idle_baseline",
            "memoryUsedSize": 922905
          },
          {
            "deliveredChunks": 0,
            "label": "cp_0_open",
            "memoryUsedSize": 966405
          },
          {
            "deliveredChunks": 20000,
            "label": "cp_20000_open",
            "memoryUsedSize": 970188
          },
          {
            "deliveredChunks": 40000,
            "label": "cp_40000_open",
            "memoryUsedSize": 970188
          },
          {
            "deliveredChunks": 60000,
            "label": "cp_60000_open",
            "memoryUsedSize": 970188
          },
          {
            "deliveredChunks": 80000,
            "label": "cp_80000_open",
            "memoryUsedSize": 970188
          },
          {
            "deliveredChunks": 0,
            "label": "cp_80000_settled",
            "memoryUsedSize": 946340
          }
        ],
        "maxOpenExcursionBytes": 0,
        "maxSettledDeltaBytes": 23435,
        "minSettledDeltaBytes": 23435,
        "mode": "pipeTo",
        "runs": 5,
        "slopeBytesPerChunk": 0.0
      },
      {
        "allPassed": true,
        "chunks": 80000,
        "heapSeries": [
          {
            "deliveredChunks": 0,
            "label": "idle_baseline",
            "memoryUsedSize": 895231
          },
          {
            "deliveredChunks": 0,
            "label": "cp_0_open",
            "memoryUsedSize": 930783
          },
          {
            "deliveredChunks": 20000,
            "label": "cp_20000_open",
            "memoryUsedSize": 930887
          },
          {
            "deliveredChunks": 40000,
            "label": "cp_40000_open",
            "memoryUsedSize": 930887
          },
          {
            "deliveredChunks": 60000,
            "label": "cp_60000_open",
            "memoryUsedSize": 930887
          },
          {
            "deliveredChunks": 80000,
            "label": "cp_80000_open",
            "memoryUsedSize": 930887
          },
          {
            "deliveredChunks": 0,
            "label": "cp_80000_settled",
            "memoryUsedSize": 900551
          }
        ],
        "maxOpenExcursionBytes": 0,
        "maxSettledDeltaBytes": 5320,
        "minSettledDeltaBytes": 5320,
        "mode": "manual-4",
        "runs": 5,
        "slopeBytesPerChunk": 0.0
      }
    ],
    "repeatsPerPipeline": 5,
    "retainControlDetectedBytes": 32460000,
    "retainControlSeries": [
      {
        "deliveredChunks": 0,
        "label": "idle_baseline",
        "memoryUsedSize": 880175
      },
      {
        "deliveredChunks": 0,
        "label": "cp_0_open",
        "memoryUsedSize": 895815
      },
      {
        "deliveredChunks": 20000,
        "label": "cp_20000_open",
        "memoryUsedSize": 11707421
      },
      {
        "deliveredChunks": 40000,
        "label": "cp_40000_open",
        "memoryUsedSize": 22527421
      },
      {
        "deliveredChunks": 60000,
        "label": "cp_60000_open",
        "memoryUsedSize": 33347421
      },
      {
        "deliveredChunks": 80000,
        "label": "cp_80000_open",
        "memoryUsedSize": 44167421
      },
      {
        "deliveredChunks": 0,
        "label": "cp_80000_settled",
        "memoryUsedSize": 889563
      }
    ],
    "totalRuns": 25,
    "workerSha256": "d42096803c6b5519acea6b49f285f8a94096c3d0356ee54fd4707f087a087264"
  },
  "version": "0.7.3",
  "websocket": {
    "backpressure": {
      "frameSizeBytes": 4096,
      "pausedAtReceived": 38,
      "producerStalled": true,
      "received": 4000,
      "stalledProduced": 1779,
      "totalFrames": 4000
    },
    "churn": {
      "abortiveRst": 50,
      "cleanClose": 150,
      "elapsedSec": 0.33,
      "hostFdDelta": 0,
      "hostPssDeltaKiB": 0,
      "totalLifecycles": 200,
      "workerFdDelta": 0
    },
    "concurrent": {
      "clients": 32,
      "elapsedSec": 0.79,
      "framesPerClient": 500,
      "hostFdsAfter": 17,
      "hostFdsBefore": 17,
      "hostFdsOpenAll": 49,
      "totalFrames": 16000,
      "workerPssOpenAllKiB": 8271
    },
    "echoRepeats": {
      "0.6.1": {
        "framesPerSec": [
          40201,
          37914.7,
          38461.5,
          40201,
          38095.2
        ],
        "medianFramesPerSec": 38461.5
      },
      "0.7.0": {
        "framesPerSec": [
          37735.8,
          38647.3,
          25316.5,
          38835,
          38647.3
        ],
        "medianFramesPerSec": 38647.3
      },
      "0.7.3": {
        "framesPerSec": [
          39604,
          39604,
          39408.9,
          39215.7,
          39215.7
        ],
        "medianFramesPerSec": 39408.9
      }
    },
    "hostSha256": "7a73b1ae61e707a20d50f7d6764c35a53ae3a221e4a1122e1dbe6b514291696e",
    "longEcho": {
      "binaryFrames": 40000,
      "digestSha256": "64a1137b9f72ee654904b0a74afbd199586fb9bdaf05383392eb9ab383aafb92",
      "elapsedSec": 2.03,
      "framesPerSec": 39408.9,
      "hostPssDelta40kTo80kKiB": 0,
      "samples": [
        {
          "hostFds": 17,
          "hostPssKiB": 6961,
          "label": "warm-idle-before",
          "workerFds": 10,
          "workerPssKiB": 7327
        },
        {
          "hostFds": 18,
          "hostPssKiB": 7183,
          "label": "open-20000",
          "workerFds": 10,
          "workerPssKiB": 7555
        },
        {
          "hostFds": 18,
          "hostPssKiB": 7195,
          "label": "open-40000",
          "workerFds": 10,
          "workerPssKiB": 7567
        },
        {
          "hostFds": 18,
          "hostPssKiB": 7195,
          "label": "open-60000",
          "workerFds": 10,
          "workerPssKiB": 7567
        },
        {
          "hostFds": 18,
          "hostPssKiB": 7195,
          "label": "open-80000-pre-close",
          "workerFds": 10,
          "workerPssKiB": 7567
        },
        {
          "hostFds": 17,
          "hostPssKiB": 7195,
          "label": "settled-post-close",
          "workerFds": 10,
          "workerPssKiB": 7567
        }
      ],
      "textFrames": 40000,
      "totalFrames": 80000,
      "workerPssDelta20kTo80kKiB": 12,
      "workerPssDelta40kTo80kKiB": 0,
      "workerPssOpen20kKiB": 7555,
      "workerPssOpen80kKiB": 7567
    },
    "ok": true,
    "workerPid": 5984,
    "workerSha256": "d42096803c6b5519acea6b49f285f8a94096c3d0356ee54fd4707f087a087264"
  }
};
