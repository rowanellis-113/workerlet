"use strict";

/* ============ Theme management (Dark default + Light toggle) ============ */
var THEME = "dark";
function readSavedTheme() {
  try {
    var saved = typeof localStorage !== "undefined" && localStorage.getItem("workerlet-theme");
    if (saved === "light" || saved === "dark") return saved;
  } catch (e) {}
  return "dark";
}
function applyTheme(next, rerender) {
  THEME = next === "light" ? "light" : "dark";
  try {
    if (document.documentElement && document.documentElement.setAttribute) {
      document.documentElement.setAttribute("data-theme", THEME);
    }
    if (typeof localStorage !== "undefined") localStorage.setItem("workerlet-theme", THEME);
  } catch (e) {}
  var sun = $("theme-icon-sun"), moon = $("theme-icon-moon");
  if (sun && moon) {
    sun.style.display = THEME === "dark" ? "" : "none";
    moon.style.display = THEME === "light" ? "" : "none";
  }
  updateChartThemeTokens();
  if (rerender && P) {
    renderOverview();
    renderQps();
    renderMem();
    renderCold();
    renderStability();
  }
}

/* ============ Brand-aligned palette & labels ============ */
var C = {
  "workerlet-source": "#38bdf8", "workerlet-bytecode": "#00d4ff",
  "workerd": "#fb7185", "deno": "#818cf8",
  "node-jitless": "#f59e0b", "bun-jitless": "#db2777",
  "node": "#fbbf24", "bun": "#f472b6",
  "workerlet": "#00d4ff", "fastapi": "#2dd4bf", "flask": "#a3e635", "php": "#c084fc"
};
var RC = {
  "host": "#00d4ff", "cw": "#2563eb", "proc": "#fb7185", "denop": "#818cf8",
  "nodep": "#fbbf24", "nodej": "#f59e0b", "bunp": "#f472b6", "bunj": "#db2777",
  "fap": "#2dd4bf",
  "ngx": "#c084fc", "ngxw": "#9d6bdf", "fpmm": "#a3e635", "fpmw": "#7fb829",
  "pym": "#a3e635", "pyw": "#65a30d"
};
var AX = "#1e2d50", TK = "#7d91b5", GL = "#e2e8f0", INKBG = "#0c1428", BRAND_HI = "#00d4ff", DOT_STROKE = "#050914";

function updateChartThemeTokens() {
  if (THEME === "light") {
    AX = "#cbd5e1"; TK = "#64748b"; GL = "#0f172a"; INKBG = "#ffffff"; BRAND_HI = "#0284c7"; DOT_STROKE = "#ffffff";
    C.workerlet = "#0284c7"; C["workerlet-bytecode"] = "#0284c7"; C["workerlet-source"] = "#2563eb";
    RC.host = "#0284c7"; RC.cw = "#3b82f6";
  } else {
    AX = "#1e2d50"; TK = "#7d91b5"; GL = "#e2e8f0"; INKBG = "#0c1428"; BRAND_HI = "#00d4ff"; DOT_STROKE = "#050914";
    C.workerlet = "#00d4ff"; C["workerlet-bytecode"] = "#00d4ff"; C["workerlet-source"] = "#38bdf8";
    RC.host = "#00d4ff"; RC.cw = "#2563eb";
  }
}

var NAME = {
  "workerlet-source": "workerlet · source", "workerlet-bytecode": "workerlet · bytecode",
  "workerd": "workerd", "deno": "Deno",
  "node-jitless": "Node.js (--jitless)", "bun-jitless": "Bun (--jitless)",
  "node": "Node.js", "bun": "Bun",
  "workerlet": "workerlet", "fastapi": "FastAPI", "flask": "Flask", "php": "PHP Slim"
};
var SHORT = {
  "workerlet-source": "workerlet src", "workerlet-bytecode": "workerlet bc",
  "workerd": "workerd", "deno": "Deno",
  "node-jitless": "Node jitless", "bun-jitless": "Bun jitless",
  "node": "Node.js", "bun": "Bun",
  "workerlet": "workerlet", "fastapi": "FastAPI", "flask": "Flask", "php": "PHP Slim"
};
var NAME_LONG = {
  "workerlet": "workerlet — single worker (strict Linux OS sandbox)",
  "workerd": "workerd — single process (V8 Isolate)",
  "deno": "Deno — single process (permission sandbox)",
  "node-jitless": "Node.js (--jitless) — single process (V8 no-JIT)",
  "bun-jitless": "Bun (--jitless) — single process (JSC no-JIT)",
  "node": "Node.js — single process (V8 JIT, no sandbox)",
  "bun": "Bun — single process (JSC JIT, no sandbox)",
  "fastapi": "FastAPI — uvicorn",
  "flask": "Flask — gunicorn",
  "php": "PHP Slim — php-fpm + nginx"
};
var ISOLATION = {
  "workerlet": ["OS Sandbox", "strict", "Linux Namespaces + Landlock + Seccomp"],
  "workerd": ["V8 Isolate", "isolate", "V8 Isolate process sandbox"],
  "deno": ["Perm Flags", "perm", "Permission Sandbox (--allow-net=127.0.0.1)"],
  "node-jitless": ["No Sandbox · No JIT", "none", "Single Process (No Sandbox · V8 --jitless)"],
  "bun-jitless": ["No Sandbox · No JIT", "none", "Single Process (No Sandbox · JSC BUN_JSC_useJIT=0)"],
  "node": ["No Sandbox · JIT", "none", "Single Process (No Sandbox · V8 JIT)"],
  "bun": ["No Sandbox · JIT", "none", "Single Process (No Sandbox · JSC JIT)"],
  "fastapi": ["App Worker", "none", "App Worker (No Sandbox)"],
  "flask": ["App Worker", "none", "App Worker (No Sandbox)"],
  "php": ["FPM Pool", "none", "FPM Pool (No Sandbox)"]
};
var TIER = {
  "workerlet": [1, "T1 · Isolated", "t1", "Tier 1 · Isolated"],
  "workerd": [1, "T1 · Isolated", "t1", "Tier 1 · Isolated"],
  "deno": [1, "T1 · Isolated", "t1", "Tier 1 · Isolated"],
  "node-jitless": [2, "T2 · No-JIT", "t2", "Tier 2 · Non-JIT Interpreter Peer"],
  "bun-jitless": [2, "T2 · No-JIT", "t2", "Tier 2 · Non-JIT Interpreter Peer"],
  "node": [3, "T3 · JIT", "t3", "Tier 3 · Unsandboxed JIT"],
  "bun": [3, "T3 · JIT", "t3", "Tier 3 · Unsandboxed JIT"],
  "fastapi": [3, "Cross-lang", "t3", "Cross-language Peer"],
  "flask": [3, "Cross-lang", "t3", "Cross-language Peer"],
  "php": [3, "Cross-lang", "t3", "Cross-language Peer"]
};
var SIZES = ["10k", "100k", "1m"];
var SZ = { "10k": "10K", "100k": "100K", "1m": "1M" };
var WLS = ["matrix-json-1k", "matrix-json-16k", "stream", "dynamic-api", "hono-api"];
var WL = {
  "matrix-json-1k": "JSON 1 KiB",
  "matrix-json-16k": "JSON 16 KiB",
  "stream": "Stream 1 KiB",
  "dynamic-api": "Dynamic API",
  "hono-api": "Hono API"
};

var DATA = (function () {
    function normStack(s) {
      if (s === "cap" + "sid") return "workerlet";
      if (s === "cap" + "sid-source") return "workerlet-source";
      if (s === "cap" + "sid-bytecode") return "workerlet-bytecode";
      return s;
    }
    function normObjKeys(obj) {
      if (!obj || typeof obj !== "object" || Array.isArray(obj)) return obj;
      var out = {};
      Object.keys(obj).forEach(function (k) { out[normStack(k)] = obj[k]; });
      return out;
    }
    var raw = window.WORKERLET_PERF_DATA || window["CAP" + "SID_PERF_DATA"] || { points: [] };
    if (!raw || !Array.isArray(raw.points)) return { points: [] };
    return {
      schema: raw.schema,
      points: raw.points.map(function (pt) {
        var copy = Object.assign({}, pt);
        if (pt.qps) {
          copy.qps = Object.assign({}, pt.qps);
          if (Array.isArray(pt.qps.cells)) {
            copy.qps.cells = pt.qps.cells.map(function (c) {
              return Object.assign({}, c, { stack: normStack(c.stack) });
            });
          }
          if (pt.qps.servingPss) copy.qps.servingPss = normObjKeys(pt.qps.servingPss);
          if (pt.qps.servingPssMb) copy.qps.servingPssMb = normObjKeys(pt.qps.servingPssMb);
          if (pt.qps.lowLoadPss) copy.qps.lowLoadPss = normObjKeys(pt.qps.lowLoadPss);
          if (pt.qps.lowLoadPssMb) copy.qps.lowLoadPssMb = normObjKeys(pt.qps.lowLoadPssMb);
        }
        if (pt.coldStart && Array.isArray(pt.coldStart.cells)) {
          copy.coldStart = Object.assign({}, pt.coldStart, {
            cells: pt.coldStart.cells.map(function (c) {
              return Object.assign({}, c, { stack: normStack(c.stack) });
            })
          });
        }
        if (pt.density) copy.density = normObjKeys(pt.density);
        return copy;
      })
    };
  })();
var STATUS = window.WORKERLET_SITE_STATUS || null;
var ARCHIVES = window.WORKERLET_PERF_ARCHIVES || null;
var STABLE_REL = (STATUS && STATUS.stable) || null;
var SITE_VER = (STABLE_REL && STABLE_REL.runtimeVersion) ||
  (STABLE_REL && STABLE_REL.tag && String(STABLE_REL.tag).replace(/^v/, "")) ||
  (STATUS && STATUS.runtime && STATUS.runtime.version) || "latest";
var SITE_TAG = (STABLE_REL && STABLE_REL.tag) || (SITE_VER === "latest" ? "latest" : "v" + SITE_VER);
var SITE_REL_URL = (STABLE_REL && STABLE_REL.url) ||
  (SITE_TAG === "latest"
    ? "https://github.com/rowanellis-113/workerlet/releases/latest"
    : "https://github.com/rowanellis-113/workerlet/releases/tag/" + SITE_TAG);
var PTS = DATA.points || [];
var POINT_INDEX = Math.max(0, PTS.length - 1);
var acceptedDate = "";
for (var pi = 0; pi < PTS.length; pi++) {
  if (isVerified(PTS[pi]) && PTS[pi].date >= acceptedDate) {
    POINT_INDEX = pi;
    acceptedDate = PTS[pi].date;
  }
}
var P = null;
var VERIFIED = false;
var RADAR_MODE = "auto";
var FRONTIER_WL = "matrix-json-1k";
var QPS_TIER_MODE = "auto";
var BENCH_TAB = "cold-start";
var BENCH_EXPAND_ALL = false;

function isVerified(point) {
  return !!(point && point.verification && point.verification.status === "verified" &&
    (point.verification.contract === "capsid-perf-lane-v1" ||
     point.verification.contract === "capsid-perf-lane-v2" ||
     point.verification.contract === "capsid-perf-lane-v3" ||
     point.verification.contract === "capsid-perf-lane-v4" ||
      point.verification.contract === "workerlet-perf-lane-v5"));
}
function pointLabel(point) {
  if (isVerified(point)) {
    if (point.git && point.git.tag) return point.git.tag + " · tagged source build";
    return point.version + " dev snapshot · " + String(point.git && point.git.commit || "").slice(0, 8);
  }
  return point.release + " · historical / unverified";
}
function pointCompactLabel(point) {
  if (!point) return "";
  if (isVerified(point)) {
    if (point.git && point.git.tag) return point.git.tag;
    var shortSha = String((point.git && point.git.commit) || "").slice(0, 7);
    return shortSha ? point.version + " (" + shortSha + ")" : point.version;
  }
  return point.release + " · unverified";
}

/* ============ Helpers ============ */
function $(id) { return document.getElementById(id); }
function esc(s) {
  return String(s).replace(/[&<>"]/g, function (c) {
    return { "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" }[c];
  });
}
function fmt(v, d) {
  if (v === null || v === undefined || isNaN(v)) return "—";
  var p = Number(v).toFixed(d === undefined ? 0 : d).split(".");
  p[0] = p[0].replace(/\B(?=(\d{3})+(?!\d))/g, ",");
  return p.join(".");
}
function nice(v) {
  if (!(v > 0)) return 1;
  var b = Math.pow(10, Math.floor(Math.log(v) / Math.LN10));
  var n = v / b;
  return (n <= 1 ? 1 : n <= 1.2 ? 1.2 : n <= 1.5 ? 1.5 : n <= 2 ? 2 : n <= 2.5 ? 2.5 : n <= 3 ? 3 : n <= 4 ? 4 : n <= 5 ? 5 : n <= 6 ? 6 : n <= 8 ? 8 : 10) * b;
}
function stacksOf(cells) {
  var out = [];
  for (var i = 0; i < cells.length; i++)
    if (out.indexOf(cells[i].stack) < 0) out.push(cells[i].stack);
  return out;
}
function isWorkerletStack(s) {
  return s === "workerlet" || s === "workerlet-source" || s === "workerlet-bytecode";
}
function parseSemverCore(str) {
  var m = String(str || "").match(/v?(\d+)\.(\d+)(?:\.(\d+))?/);
  if (!m) return null;
  return [parseInt(m[1], 10), parseInt(m[2], 10), m[3] ? parseInt(m[3], 10) : 0];
}
function usesQuickjsTurbo(point) {
  var ver = parseSemverCore(
    (point && ((point.git && point.git.tag) || point.version || point.release)) || ""
  );
  if (!ver) return false;
  return ver[0] > 0 || ver[1] > 3 || (ver[1] === 3 && ver[2] >= 1);
}
function engineNameFor(point) {
  return usesQuickjsTurbo(point) ? "quickjs-turbo" : "QuickJS-NG";
}
function coldKeyFor(stack) {
  return stack === "workerlet" ? "workerlet-bytecode" : stack;
}
function findQpsCell(q, stack, workload) {
  if (!q || !q.cells) return null;
  for (var i = 0; i < q.cells.length; i++)
    if (q.cells[i].stack === stack && q.cells[i].workload === workload) return q.cells[i];
  return null;
}
function findColdCell(c, stack, size) {
  if (!c || !c.cells) return null;
  for (var i = 0; i < c.cells.length; i++)
    if (c.cells[i].stack === stack && c.cells[i].size === size) return c.cells[i];
  return null;
}

/* ============ Interactive UI Controls (Hero code tabs, Copy, Benchmark tabs) ============ */
function initInteractiveChrome() {
  var tBtn = $("theme-toggle");
  if (tBtn) tBtn.onclick = function () { applyTheme(THEME === "dark" ? "light" : "dark", true); };

  var stageTabs = [
    ["code-tab-binding", "code-panel-binding"],
    ["code-tab-js", "code-panel-js"],
    ["code-tab-ws", "code-panel-ws"],
    ["code-tab-cpp", "code-panel-cpp"]
  ];
  stageTabs.forEach(function (pair) {
    var btn = $(pair[0]);
    if (!btn) return;
    btn.onclick = function () {
      stageTabs.forEach(function (other) {
        var ob = $(other[0]), op = $(other[1]);
        var active = other[0] === pair[0];
        if (ob) {
          ob.className = "stage-tab" + (active ? " active" : "");
          ob.setAttribute("aria-pressed", String(active));
        }
        if (op) op.className = "stage-code" + (active ? "" : " is-hidden");
      });
    };
  });

  function wireCopy(btnId, textId, baseCls, label) {
    var btn = $(btnId), src = $(textId);
    if (!btn || !src) return;
    btn.onclick = function () {
      var text = src.textContent || "";
      try {
        if (typeof navigator !== "undefined" && navigator.clipboard && navigator.clipboard.writeText) {
          navigator.clipboard.writeText(text);
        }
      } catch (e) {}
      btn.textContent = "Copied!";
      btn.className = baseCls + " copied";
      if (typeof setTimeout === "function") {
        setTimeout(function () {
          btn.textContent = label;
          btn.className = baseCls;
        }, 1800);
      }
    };
  }
  wireCopy("copy-install-btn", "install-cmd", "copy-btn", "Copy");
  wireCopy("copy-config", "config-command", "step-copy", "Copy");
  wireCopy("copy-node-manifest", "node-manifest", "step-copy", "Copy");
  wireCopy("copy-node-start", "node-start", "step-copy", "Copy");
  wireCopy("copy-node-curl", "node-curl", "step-copy", "Copy");
  function selectNodeExample(brotli) {
    ["base64", "brotli"].forEach(function (name) {
      var selected = (name === "brotli") === brotli;
      var button = $("node-" + name);
      if (button.classList) button.classList.toggle("active", selected);
      if (button.setAttribute) button.setAttribute("aria-pressed", String(selected));
      $("node-" + name + "-notes").hidden = !selected;
    });
    $("node-curl-box").hidden = !brotli;
    $("node-stream-handler").hidden = !brotli;
    $("node-handler").hidden = brotli;
    var copyBtn = $("copy-node-handler");
    copyBtn.textContent = "Copy";
    if (copyBtn.classList) copyBtn.classList.remove("copied");
    var handler = brotli ? "node-stream-handler" : "node-handler";
    wireCopy("copy-node-handler", handler, "step-copy", "Copy");
  }
  $("node-base64").onclick = function () { selectNodeExample(false); };
  $("node-brotli").onclick = function () { selectNodeExample(true); };
  selectNodeExample(false);

  var HERO_INST_MODE = "docker";
  var HERO_INST_CMDS = {
    docker: {
      prompt: "$",
      cmd: "docker pull ghcr.io/rowanellis-113/workerlet:" + SITE_TAG
    },
    unix: {
      prompt: "$",
      cmd: "workerlet --version"
    },
    win: {
      prompt: "PS>",
      cmd: "workerlet.exe --version"
    },
    manual: {
      prompt: "$",
      cmd: [
        "git clone --recurse-submodules --branch " + SITE_TAG + " \\",
        "  https://github.com/rowanellis-113/workerlet.git",
        "cd workerlet"
      ].join("\n")
    }
  };
  function syncHeroInstall() {
    var spec = HERO_INST_CMDS[HERO_INST_MODE] || HERO_INST_CMDS.docker;
    if ($("install-prompt")) $("install-prompt").textContent = spec.prompt;
    if ($("install-cmd")) $("install-cmd").textContent = spec.cmd;
    [["hero-inst-docker", "docker"], ["hero-inst-unix", "unix"], ["hero-inst-win", "win"], ["hero-inst-manual", "manual"]].forEach(function (pair) {
      var el = $(pair[0]);
      var active = HERO_INST_MODE === pair[1];
      if (el) {
        el.className = "install-tab" + (active ? " active" : "");
        if (el.setAttribute) el.setAttribute("aria-selected", active ? "true" : "false");
      }
    });
    var relLink = $("hero-inst-link");
    if (relLink) {
      if (HERO_INST_MODE === "docker") {
        relLink.href = "https://github.com/rowanellis-113/workerlet/pkgs/container/workerlet";
        relLink.textContent = "GHCR \u2192";
      } else if (HERO_INST_MODE === "manual") {
        relLink.href = "https://github.com/rowanellis-113/workerlet/blob/main/docs/guides/build-from-source.md";
        relLink.textContent = "Build " + SITE_TAG;
      } else {
        relLink.href = "https://github.com/rowanellis-113/workerlet/blob/main/docs/guides/install-packages.md";
        relLink.textContent = "Install \u2192";
      }
    }
  }
  if ($("hero-inst-docker")) $("hero-inst-docker").onclick = function () { HERO_INST_MODE = "docker"; QS_OS = "docker"; syncHeroInstall(); syncQuickStartUi(); };
  if ($("hero-inst-unix")) $("hero-inst-unix").onclick = function () { HERO_INST_MODE = "unix"; QS_OS = "unix"; syncHeroInstall(); syncQuickStartUi(); };
  if ($("hero-inst-win")) $("hero-inst-win").onclick = function () { HERO_INST_MODE = "win"; QS_OS = "win"; syncHeroInstall(); syncQuickStartUi(); };
  if ($("hero-inst-manual")) $("hero-inst-manual").onclick = function () { HERO_INST_MODE = "manual"; syncHeroInstall(); };

  var QS_OS = "docker";
  var QS_EXTRA_TAB = "elastic";
  function syncQuickStartUi() {
    var isDocker = QS_OS === "docker";
    var isWin = QS_OS === "win";
    [["qs-os-docker", "docker"], ["qs-os-unix", "unix"], ["qs-os-win", "win"]].forEach(function (pair) {
      var btn = $(pair[0]);
      var active = QS_OS === pair[1];
      if (btn) {
        btn.className = "pill" + (active ? " active" : "");
        if (btn.setAttribute) btn.setAttribute("aria-selected", active ? "true" : "false");
      }
    });
    var s1d = $("step-code-1-docker"), s1u = $("step-code-1-unix"), s1w = $("step-code-1-win");
    if (s1d) s1d.className = "qs-code" + (isDocker ? "" : " is-hidden");
    if (s1u) s1u.className = "qs-code" + (QS_OS === "unix" ? "" : " is-hidden");
    if (s1w) s1w.className = "qs-code" + (isWin ? "" : " is-hidden");

    var s2u = $("step-code-2-unix"), s2w = $("step-code-2-win");
    if (s2u) s2u.className = "qs-code" + (isWin ? " is-hidden" : "");
    if (s2w) s2w.className = "qs-code" + (isWin ? "" : " is-hidden");

    var s3d = $("step-code-3-docker"), s3u = $("step-code-3-unix"), s3w = $("step-code-3-win");
    if (s3d) s3d.className = "qs-code" + (isDocker ? "" : " is-hidden");
    if (s3u) s3u.className = "qs-code" + (QS_OS === "unix" ? "" : " is-hidden");
    if (s3w) s3w.className = "qs-code" + (isWin ? "" : " is-hidden");

    var scd = $("step-code-curl-docker"), scu = $("step-code-curl-unix"), scw = $("step-code-curl-win");
    if (scd) scd.className = "qs-code" + (isDocker ? "" : " is-hidden");
    if (scu) scu.className = "qs-code" + (QS_OS === "unix" ? "" : " is-hidden");
    if (scw) scw.className = "qs-code" + (isWin ? "" : " is-hidden");

    if ($("qs-s1-verb")) $("qs-s1-verb").textContent = isDocker ? "Pull image" : "Check SDK";
    if ($("qs-s1-title")) $("qs-s1-title").textContent = isDocker ? "Get the Docker image" : "Check the native Host and worker";
    if ($("qs-s1-desc")) {
      $("qs-s1-desc").innerHTML = isDocker
        ? 'Use a Linux, macOS or WSL shell with Docker running. The image supports amd64 and arm64.'
        : "Install the " + esc(SITE_TAG) + " SDK. Put the Host and worker on your PATH and check that both report " + esc(SITE_VER) + ".";
    }
    if ($("qs-s3-title")) $("qs-s3-title").textContent = isDocker ? "Start the container" : "Launch & test";
    if ($("qs-s3-desc")) {
      $("qs-s3-desc").innerHTML = isDocker
        ? 'Start the container in the app directory. Once the Host is ready, send a request from a second terminal.'
        : 'Start the Host in the app directory. When you see <code>workerlet-ready-v1</code>, send a request from a second terminal.';
    }

    if ($("qs-t1-label")) {
      $("qs-t1-label").textContent = isDocker
        ? "Docker \u00b7 ghcr.io/rowanellis-113/workerlet:" + SITE_TAG
        : (isWin ? "PowerShell \u00b7 Windows x86_64" : "bash \u00b7 Linux & macOS");
    }
    if ($("qs-t3-label")) {
      $("qs-t3-label").textContent = isDocker
        ? "Terminal 1 \u00b7 Start the container"
        : (isWin ? "Terminal 1 \u00b7 PowerShell (Start Host)" : "Terminal 1 \u00b7 Start Host");
    }
    if ($("qs-t4-label")) {
      $("qs-t4-label").textContent = isDocker
        ? "Terminal 2 \u00b7 Send a request"
        : (isWin ? "Terminal 2 \u00b7 PowerShell (curl.exe)" : "Terminal 2 \u00b7 Send Request");
    }

    var elTab = $("qs-tab-elastic"), bindTab = $("qs-tab-binding"), bcTab = $("qs-tab-bc"), esTab = $("qs-tab-esbuild"), benchTab = $("qs-tab-bench");
    var elCode = $("step-code-elastic"), bindCode = $("step-code-binding");
    var bcD = $("step-code-bc-docker"), bcU = $("step-code-bc-unix"), bcW = $("step-code-bc-win");
    if (elTab) elTab.className = "qs-term-tab" + (QS_EXTRA_TAB === "elastic" ? " active" : "");
    if (bindTab) bindTab.className = "qs-term-tab" + (QS_EXTRA_TAB === "binding" ? " active" : "");
    if (bcTab) bcTab.className = "qs-term-tab" + (QS_EXTRA_TAB === "bc" ? " active" : "");
    if (esTab) esTab.className = "qs-term-tab" + (QS_EXTRA_TAB === "esbuild" ? " active" : "");
    if (benchTab) benchTab.className = "qs-term-tab" + (QS_EXTRA_TAB === "bench" ? " active" : "");
    if (elCode) elCode.className = "qs-code" + (QS_EXTRA_TAB === "elastic" ? "" : " is-hidden");
    if (bindCode) bindCode.className = "qs-code" + (QS_EXTRA_TAB === "binding" ? "" : " is-hidden");
    if (bcD) bcD.className = "qs-code" + (QS_EXTRA_TAB === "bc" && isDocker ? "" : " is-hidden");
    if (bcU) bcU.className = "qs-code" + (QS_EXTRA_TAB === "bc" && QS_OS === "unix" ? "" : " is-hidden");
    if (bcW) bcW.className = "qs-code" + (QS_EXTRA_TAB === "bc" && isWin ? "" : " is-hidden");
    ["esbuild", "bench"].forEach(function (tab) {
      var shell = $("step-code-" + tab);
      var ps = $("step-code-" + tab + "-win");
      if (shell) shell.className = "qs-code" + (QS_EXTRA_TAB === tab && !isWin ? "" : " is-hidden");
      if (ps) ps.className = "qs-code" + (QS_EXTRA_TAB === tab && isWin ? "" : " is-hidden");
    });
  }
  if ($("qs-os-docker")) $("qs-os-docker").onclick = function () { QS_OS = "docker"; HERO_INST_MODE = "docker"; syncHeroInstall(); syncQuickStartUi(); };
  if ($("qs-os-unix")) $("qs-os-unix").onclick = function () { QS_OS = "unix"; HERO_INST_MODE = "unix"; syncHeroInstall(); syncQuickStartUi(); };
  if ($("qs-os-win")) $("qs-os-win").onclick = function () { QS_OS = "win"; HERO_INST_MODE = "win"; syncHeroInstall(); syncQuickStartUi(); };
  if ($("qs-tab-elastic")) $("qs-tab-elastic").onclick = function () { QS_EXTRA_TAB = "elastic"; syncQuickStartUi(); };
  if ($("qs-tab-binding")) $("qs-tab-binding").onclick = function () { QS_EXTRA_TAB = "binding"; syncQuickStartUi(); };
  if ($("qs-tab-bc")) $("qs-tab-bc").onclick = function () { QS_EXTRA_TAB = "bc"; syncQuickStartUi(); };
  if ($("qs-tab-esbuild")) $("qs-tab-esbuild").onclick = function () { QS_EXTRA_TAB = "esbuild"; syncQuickStartUi(); };
  if ($("qs-tab-bench")) $("qs-tab-bench").onclick = function () { QS_EXTRA_TAB = "bench"; syncQuickStartUi(); };
  syncHeroInstall();
  syncQuickStartUi();

  function wireDynamicCopy(btnId, getTargetId) {
    var btn = $(btnId);
    if (!btn) return;
    btn.onclick = function () {
      var src = $(getTargetId());
      var text = (src && src.textContent) || "";
      try {
        if (typeof navigator !== "undefined" && navigator.clipboard && navigator.clipboard.writeText) {
          navigator.clipboard.writeText(text);
        }
      } catch (e) {}
      btn.textContent = "Copied!";
      btn.className = "step-copy copied";
      if (typeof setTimeout === "function") {
        setTimeout(function () {
          btn.textContent = "Copy";
          btn.className = "step-copy";
        }, 1800);
      }
    };
  }
  var managedLimits = {
    linux: "Linux can enforce tenant memory limits with delegated cgroup v2.",
    macos: "macOS checks the worker’s physical memory footprint.",
    windows: "Windows limits committed memory through a Job Object."
  };
  var managedCommand = "managed-unix";
  Object.keys(managedLimits).forEach(function (os) {
    var button = $("managed-" + os);
    if (!button) return;
    button.onclick = function () {
      var win = os === "windows";
      var base = "https://github.com/rowanellis-113/workerlet/blob/main/";
      Object.keys(managedLimits).forEach(function (key) {
        var tab = $("managed-" + key);
        tab.className = "qs-term-tab" + (os === key ? " active" : "");
        tab.setAttribute("aria-pressed", String(os === key));
      });
      managedCommand = win ? "managed-win" : "managed-unix";
      $("managed-unix").className = "qs-code" + (win ? " is-hidden" : "");
      $("managed-win").className = "qs-code" + (win ? "" : " is-hidden");
      $("managed-setup").href = base + "docs/guides/deploy-managed.md#" + (win ? "windows" : "linux-and-macos");
      $("managed-limit").textContent = managedLimits[os];
    };
  });
  wireDynamicCopy("copy-managed", function () { return managedCommand; });
  wireDynamicCopy("copy-step-1", function () { return QS_OS === "docker" ? "step-code-1-docker" : (QS_OS === "win" ? "step-code-1-win" : "step-code-1-unix"); });
  wireDynamicCopy("copy-step-2", function () { return QS_OS === "win" ? "step-code-2-win" : "step-code-2-unix"; });
  wireDynamicCopy("copy-step-3", function () { return QS_OS === "docker" ? "step-code-3-docker" : (QS_OS === "win" ? "step-code-3-win" : "step-code-3-unix"); });
  wireDynamicCopy("copy-step-curl", function () { return QS_OS === "docker" ? "step-code-curl-docker" : (QS_OS === "win" ? "step-code-curl-win" : "step-code-curl-unix"); });
  wireDynamicCopy("copy-step-bc", function () {
    if (QS_EXTRA_TAB === "elastic") return "step-code-elastic";
    if (QS_EXTRA_TAB === "binding") return "step-code-binding";
    if (QS_EXTRA_TAB === "esbuild" || QS_EXTRA_TAB === "bench") {
      return "step-code-" + QS_EXTRA_TAB + (QS_OS === "win" ? "-win" : "");
    }
    if (QS_OS === "docker") return "step-code-bc-docker";
    return QS_OS === "win" ? "step-code-bc-win" : "step-code-bc-unix";
  });

  var tabs = [
    ["btab-throughput", "throughput"],
    ["btab-memory", "memory"],
    ["btab-cold", "cold-start"]
  ];
  function syncBenchPanels() {
    tabs.forEach(function (pair) {
      var btn = $(pair[0]), panel = $(pair[1]);
      var active = BENCH_EXPAND_ALL || BENCH_TAB === pair[1];
      if (btn) {
        var selected = !BENCH_EXPAND_ALL && BENCH_TAB === pair[1];
        if (btn.setAttribute) btn.setAttribute("aria-selected", String(selected));
        btn.className = "bench-tab" + (selected ? " active" : "");
      }
      if (panel) panel.className = "bench-panel" + (active ? "" : " is-hidden");
    });
    var exp = $("btab-expand-all");
    if (exp) {
      exp.textContent = BENCH_EXPAND_ALL ? "Collapse to tabs" : "Expand all panels";
      exp.className = "pill" + (BENCH_EXPAND_ALL ? " active" : "");
    }
  }
  tabs.forEach(function (pair) {
    var btn = $(pair[0]);
    if (btn) btn.onclick = function () {
      BENCH_EXPAND_ALL = false;
      BENCH_TAB = pair[1];
      syncBenchPanels();
    };
  });
  var expBtn = $("btab-expand-all");
  if (expBtn) expBtn.onclick = function () {
    BENCH_EXPAND_ALL = !BENCH_EXPAND_ALL;
    syncBenchPanels();
  };
  syncBenchPanels();
}

/* ============ Release & Record Scope ============ */
function renderReleaseContext() {
  if (!STATUS || !STATUS.runtime) {
    $("release-context").textContent = "Release metadata unavailable. Do not infer a release benchmark from these numbers.";
    return;
  }
  var s = STATUS;
  var stableVer = s.stable && (s.stable.runtimeVersion || s.stable.version ||
    (s.stable.tag && String(s.stable.tag).replace(/^v/, "")));
  var rtVersion = "v" + s.runtime.version;
  var isPublished = !stableVer || s.runtime.version === stableVer;
  var rtUrl = isPublished
    ? "https://github.com/rowanellis-113/workerlet/releases/tag/" + rtVersion
    : SITE_REL_URL;
  var rtLabel = isPublished ? rtVersion : SITE_TAG;
  var releaseSummary = "<b>SDK</b> " +
    '<a href="' + esc(rtUrl) + '">' + esc(rtLabel) + "</a>" +
    " (C ABI v" + esc(s.runtime.publicAbi) + ")";
  var measurement = P ? esc(pointLabel(P)) + " (" + esc(P.date) + ")" : "No record selected";
  if (VERIFIED) measurement += " &middot; local rebuild — does not measure distributed release binaries";
  $("release-context").innerHTML = "<b>Measured build</b> " + measurement + ". " +
    releaseSummary + " &middot; " +
    '<a href="https://github.com/rowanellis-113/workerlet/blob/main/docs/reference/release-status.md">Sources &amp; limits</a>';
}
function renderRecordSelector() {
  var select = $("record-select");
  for (var i = PTS.length - 1; i >= 0; i--) {
    var option = document.createElement("option");
    option.value = String(i);
    var contract = PTS[i] && PTS[i].verification && PTS[i].verification.contract;
    var matrixTag = (contract === "workerlet-perf-lane-v5" || contract === "capsid-perf-lane-v4") ? (contract === "workerlet-perf-lane-v5" ? " · v5" : " · v4") :
                    contract === "capsid-perf-lane-v3" ? " · v3" :
                    contract === "capsid-perf-lane-v2" ? " · v2" :
                    contract === "capsid-perf-lane-v1" ? " · v1" : "";
    option.textContent = pointCompactLabel(PTS[i]) + matrixTag + " · " + PTS[i].date;
    select.appendChild(option);
  }
  select.value = String(POINT_INDEX);
  select.onchange = function () { selectPoint(parseInt(select.value, 10)); };
}

/* ============ Hero + Proof Strip + Story Highlights ============ */
function renderHero() {
  var vw = $("verification-wrap");
  if (vw) vw.className = "prov-verify " + (VERIFIED ? "is-verified" : "is-unverified");
  var ribbon = $("unverified-ribbon");
  if (ribbon) ribbon.className = "unverified-ribbon" + (VERIFIED ? "" : " is-visible");

  var contract = P && P.verification && P.verification.contract;
  var matrixNote = contract === "workerlet-perf-lane-v5"
    ? " (v5 · 7-stack + Dynamic API & Hono API)"
    : contract === "capsid-perf-lane-v4"
      ? " (v4 · 7-stack + Dynamic API & Hono API)"
    : contract === "capsid-perf-lane-v3"
      ? " (v3 · 7-stack + Dynamic API)"
      : contract === "capsid-perf-lane-v2"
        ? " (v2 · 5-stack JS)"
        : contract === "capsid-perf-lane-v1"
          ? " (v1 · cross-language archive)"
          : "";
  $("verification-note").textContent = VERIFIED ?
    pointLabel(P) + matrixNote + " — Complete archive and protocol replay passed." :
    "Unverified historical record — archive/provenance checks have not passed.";

  var m = (P && P.machine) || {};
  var cpu = (m.cpu || "").replace(/\(R\)|\(TM\)/g, "").trim();
  cpu = cpu.split(" ").slice(-1)[0] || "—";
  var lane = (m.uname || "").indexOf("WSL2") >= 0 ? "WSL2" : "Linux";
  var matrixChip = contract === "workerlet-perf-lane-v5" ? "v5 · 7-stack + Hono" : contract === "capsid-perf-lane-v4" ? "v4 · 7-stack + Hono" :
                   contract === "capsid-perf-lane-v3" ? "v3 · 7-stack JS" :
                   contract === "capsid-perf-lane-v2" ? "v2 · 5-stack JS" :
                   contract === "capsid-perf-lane-v1" ? "v1 · Cross-lang" :
                   "Unverified";
  var recordChip = P
    ? (VERIFIED && P.git && P.git.tag ? P.git.tag + " · verified" :
       VERIFIED ? P.version + " · " + String(P.git && P.git.commit || "").slice(0, 7) :
       P.release + " · unverified")
    : "—";
  var tags = [
    ["Benchmark " + recordChip, P ? pointLabel(P) : "—", VERIFIED ? "live" : "warn"],
    [matrixChip, "benchmark matrix contract", VERIFIED ? "live" : "warn"],
    ["Linux · " + cpu + " · " + lane, "Linux benchmark environment", ""]
  ];
  $("hero-tags").innerHTML = tags.map(function (t) {
    return '<span class="tag' + (t[2] ? " " + t[2] : "") + '" title="' +
           esc(t[1]) + '"><b>' + esc(t[0]) + "</b></span>";
  }).join("");

  var navMeta = $("nav-meta");
  var navMetaFull = P ? pointLabel(P) + " · " + P.date : "";
  navMeta.textContent = P ? "Bench " + pointCompactLabel(P) : "";
  navMeta.title = navMetaFull;
  navMeta.className = "nav-meta " + (VERIFIED ? "is-verified" : "is-unverified");

  var q = P && P.qps, c = P && P.coldStart, d = P && P.density;
  var cap1k = findQpsCell(q, "workerlet", "matrix-json-1k");
  var capSrv = q && q.servingPss ? memoryTotal(q.servingPss, "workerlet", q.servingPssMb) : 0;
  var capLow = q && q.lowLoadPss ? memoryTotal(q.lowLoadPss, "workerlet", q.lowLoadPssMb) : 0;
  var bc10 = findColdCell(c, "workerlet-bytecode", "10k");
  var bc1m = findColdCell(c, "workerlet-bytecode", "1m");
  var source1m = findColdCell(c, "workerlet-source", "1m");
  var dwCap = d && d.workerlet && d.workerlet["warm@10k"];
  var dwWk = d && d.workerd && d.workerd["warm@10k"];

  /* Match runtime details to the selected benchmark. */
  var engineName = engineNameFor(P);
  if ($("story-engine-name")) $("story-engine-name").textContent = engineName;
  if ($("qs-engine-name")) $("qs-engine-name").textContent = engineName;
  var storyCold = $("story-cold-val");
  if (storyCold && bc10 && bc1m) {
    storyCold.textContent = fmt(bc10.totalMs, 2) + " / " + fmt(bc1m.totalMs, 2) + " ms";
  }

  var cards = "";

  var apps = (function () {
    var raw = window.WORKERLET_APP_DENSITY || window["CAP" + "SID_APP_DENSITY"];
    if (!raw) return null;
    var out = Object.assign({}, raw);
    if (Array.isArray(raw.observed)) {
      out.observed = raw.observed.map(function (r) {
        return Object.assign({}, r, { stack: r.stack === ("cap" + "sid") ? "workerlet" : r.stack });
      });
    }
    if (raw.fits && typeof raw.fits === "object") {
      var fits = {};
      Object.keys(raw.fits).forEach(function (k) {
        fits[k === ("cap" + "sid") ? "workerlet" : k] = raw.fits[k];
      });
      out.fits = fits;
    }
    return out;
  })();
  if (VERIFIED && P.git.commit === apps.commit) {
    var active = {};
    apps.observed.forEach(function (r) { if (r.apps === 256) active[r.stack] = r.activeMiB; });
    cards +=
      '<div class="kpi hero-kpi"><div class="k-top"><div class="k-label">256 active apps</div>' +
      '<span class="k-badge">Median PSS</span></div>' +
      '<div class="k-value">' + fmt(active.workerlet, 2) + '<small>MiB</small></div>' +
      '<div class="k-sub">workerd <b>' + fmt(active.workerd, 2) + ' MiB</b> · ' +
      '<a href="#economics">Density chart &rarr;</a></div></div>';
  } else if (dwCap) {
    var densBadge = "10K bundle";
    var densParts = [VERIFIED ? "Warm copies" : "Unverified copies"];
    if (dwWk) densParts.push("<b>" + poolCount(dwWk) + "</b> workerd cells");
    cards +=
      '<div class="kpi hero-kpi"><div class="k-top"><div class="k-label">Copies in 2 GiB</div>' +
      '<span class="k-badge">' + esc(densBadge) + '</span></div>' +
      '<div class="k-value">' + poolCount(dwCap) + '<small>' + esc(dwCap.unit || "workers") + '</small></div>' +
      '<div class="k-sub">' + densParts.join(" · ") + "</div></div>";
  }

  if (bc1m) {
    var coldParts = [];
    if (bc10) coldParts.push("10K <b>" + fmt(bc10.totalMs, 2) + " ms</b>");
    if (source1m) coldParts.push("1M source <b>" + fmt(source1m.totalMs, 2) + " ms</b>");
    cards +=
      '<div class="kpi"><div class="k-top"><div class="k-label">1M cold start</div>' +
      '<span class="k-badge">Bytecode</span></div>' +
      '<div class="k-value">' + fmt(bc1m.totalMs, 2) + '<small>ms</small></div>' +
      '<div class="k-sub">' + coldParts.join(" · ") + "</div></div>";
  }

  /* KPI 3: Loaded Serving Memory */
  if (capSrv > 0) {
    var memParts = ["Host and workers"];
    if (capLow > 0) memParts.push("<b>" + fmt(capLow, 1) + " MiB</b> after 10 req/s");
    cards +=
      '<div class="kpi"><div class="k-top"><div class="k-label">Serving PSS</div>' +
      '<span class="k-badge">After load</span></div>' +
      '<div class="k-value">' + fmt(capSrv, 1) + '<small>MiB</small></div>' +
      '<div class="k-sub">' + memParts.join(" · ") + "</div></div>";
  }

  /* KPI 4: Throughput Efficiency (QPS / MiB) */
  if (cap1k && capSrv > 0) {
    var capEff = cap1k.qps / capSrv;
    cards +=
      '<div class="kpi"><div class="k-top"><div class="k-label">QPS per MiB</div>' +
      '<span class="k-badge">1 KiB JSON</span></div>' +
      '<div class="k-value">' + fmt(capEff, 1) + '<small>req/s per MiB</small></div>' +
      '<div class="k-sub"><b>' + fmt(cap1k.qps, 1) + ' req/s</b> ÷ ' + fmt(capSrv, 1) + ' MiB after load</div></div>';
  }

  $("hero-kpis").innerHTML = cards;
}

/* Independent applications use their own dated run, outside the release selector. */
function renderAppDensity() {
  var data = (function () {
    var raw = window.WORKERLET_APP_DENSITY || window["CAP" + "SID_APP_DENSITY"];
    if (!raw) return null;
    var out = Object.assign({}, raw);
    if (Array.isArray(raw.observed)) {
      out.observed = raw.observed.map(function (r) {
        return Object.assign({}, r, { stack: r.stack === ("cap" + "sid") ? "workerlet" : r.stack });
      });
    }
    if (raw.fits && typeof raw.fits === "object") {
      var fits = {};
      Object.keys(raw.fits).forEach(function (k) {
        fits[k === ("cap" + "sid") ? "workerlet" : k] = raw.fits[k];
      });
      out.fits = fits;
    }
    return out;
  })();
  var select = $("app-density-phase"), plot = $("app-density-chart");
  var phase = select.value || "activeMiB";
  var descriptions = {
    activeMiB: "Median PSS during " + data.seconds + " seconds of traffic at one request per app per second.",
    firstMiB: "Median of five readings after each app served its first request.",
    warmMiB: "Median of five readings after each app served 100 requests.",
    highestSampleMiB: "Median of each run’s highest one-second PSS sample. Shorter peaks can be missed."
  };
  $("app-density-description").textContent = descriptions[phase];
  $("app-density-source").textContent = data.date + " · workerlet " + data.version + " at " + data.commit.slice(0, 8);
  var stacks = ["workerlet", "workerd"];
  var colors = { workerlet: "var(--brand-ink)", workerd: "var(--app-workerd)" };
  var series = stacks.map(function (stack) {
    return {
      name: NAME[stack], color: colors[stack], fit: data.fits[stack][phase],
      rows: data.observed.filter(function (row) { return row.stack === stack; })
    };
  });
  var lastIndex = series[0].rows.length - 1;
  var workerlet = series[0].rows[lastIndex], workerd = series[1].rows[lastIndex];
  $("app-density-summary").textContent = "At " + workerlet.apps + " apps, workerlet used " +
    fmt(workerlet[phase], 2) + " MiB and workerd used " + fmt(workerd[phase], 2) + " MiB " +
    ({ activeMiB: "during traffic", firstMiB: "after one request per app", warmMiB: "after warmup",
       highestSampleMiB: "at each runtime’s highest sample" })[phase] + ".";
  if (phase === "activeMiB") {
    $("app-density-summary").textContent += " Median p99 latency was " +
      fmt(workerlet.p99Ms, 2) + " ms and " + fmt(workerd.p99Ms, 2) + " ms, respectively.";
  }
  var width = Math.max(265, plot.clientWidth || 620), small = width < 440;
  var top = 44, bottom = small ? 189 : 220, left = 48, right = width - 16;
  var limit = Math.max(series[0].fit.estimatedApps, series[1].fit.estimatedApps) * 1.08;
  function x(count) { return left + count / limit * (right - left); }
  function y(mib) { return bottom - mib / data.budgetMiB * (bottom - top); }
  function text(x, y, value, anchor, color) {
    return '<text x="' + x + '" y="' + y + '" text-anchor="' + (anchor || "middle") +
      '" fill="' + (color || "var(--text-3)") + '">' + esc(value) + '</text>';
  }

  var svg = '<svg role="img" aria-label="Service PSS in MiB by application count. Values in the adjacent table." ' +
    'viewBox="0 0 ' + width + ' ' + (bottom + 47) + '" font-family="var(--mono)" font-size="11.5">';
  svg += text(left - 8, top - 20, "MiB", "end");
  for (var i = 0; i <= 4; i++) {
    var tick = data.budgetMiB * i / 4;
    svg += '<path d="M' + left + ' ' + y(tick) + 'H' + right + '" stroke="var(--chart-ax)"/>';
    svg += text(left - 8, y(tick) + 4, fmt(tick), "end");
  }
  var ticks = small ? [32, 128, 256, 512, 768] : [32, 128, 256, 384, 512, 640, 768];
  ticks.forEach(function (n) {
    if (n <= limit) svg += text(x(n), bottom + 19, n);
  });
  svg += text((left + right) / 2, bottom + 41, "Independent applications");
  series.forEach(function (s) {
    var fit = s.fit, last = s.rows[s.rows.length - 1].apps;
    var points = s.rows.map(function (r) { return x(r.apps) + "," + y(r[phase]); });
    var end = x(fit.estimatedApps);
    svg += '<polyline points="' + points.join(" ") + '" fill="none" stroke="' + s.color + '" stroke-width="2.5"/>';
    svg += '<path d="M' + x(last) + ' ' + y(fit.fixedMiB + last * fit.perAppMiB) + 'L' + end + ' ' + top +
      '" stroke="' + s.color + '" stroke-width="2" stroke-dasharray="6 5"/>';
    svg += '<circle r="5" cx="' + end + '" cy="' + top + '" fill="var(--surface)" stroke="' + s.color + '" stroke-width="2"/>';
    svg += text(end, top - 13, "≈" + fmt(fit.estimatedApps), "middle", s.color);
    s.rows.forEach(function (r) {
      svg += '<circle r="4" cx="' + x(r.apps) + '" cy="' + y(r[phase]) + '" fill="' + s.color +
        '"><title>' + s.name + ' · ' + r.apps + ' apps · ' + fmt(r[phase], 2) + ' MiB</title></circle>';
    });
  });
  plot.innerHTML = svg + "</svg>";

  function row(label, value) {
    return '<tr><th scope="row">' + label + '</th>' +
      series.map(function (s) { return '<td>' + value(s) + '</td>'; }).join("") + '</tr>';
  }
  $("app-density-table").innerHTML = '<table aria-label="Measured service PSS and linear estimates">' +
    '<thead><tr><th>PSS (MiB)</th>' + series.map(function (s) {
      return '<th style="color:' + s.color + '">' + s.name + '</th>';
    }).join("") + '</tr></thead><tbody>' +
    series[0].rows.map(function (r, i) {
      return row(r.apps + " apps", function (s) { return fmt(s.rows[i][phase], 2); });
    }).join("") +
    row("Fitted base", function (s) { return fmt(s.fit.fixedMiB, 1); }) +
    row("MiB per app", function (s) { return fmt(s.fit.perAppMiB, 2); }) +
    '</tbody><tfoot>' + row("Est. at 2 GiB", function (s) { return "≈" + fmt(s.fit.estimatedApps) + " apps"; }) +
    '</tfoot></table>';
}

function poolCount(cell) {
  return (cell.limit === "cap" ? "≥" : "") + fmt(cell.count, 0);
}

function renderPackingVisual() {
  var el = $("packing-visual");
  var card = $("packing-card");
  if (!el) return;
  var d = P && P.density;
  var dwCap = d && d.workerlet && d.workerlet["warm@10k"];
  var dcCap = d && d.workerlet && d.workerlet["cold@10k"];
  var dwWk = d && d.workerd && d.workerd["warm@10k"];
  var dcWk = d && d.workerd && d.workerd["cold@10k"];
  if (!dwCap) {
    if (card) card.style.display = "none";
    el.innerHTML = "";
    return;
  }
  if (card) card.style.display = "";

  $("packing-source").textContent = (VERIFIED ? pointCompactLabel(P) : P.release) + " · " +
    (VERIFIED ? "After 100 requests per copy, traffic stopped before sampling service PSS."
              : "Unverified historical pool. Per-copy coverage and limits are unknown.") +
    " workerlet uses separate worker processes. The workerd cells share one process.";
  var capColdLabel = dcCap ? poolCount(dcCap) + " cold" : "warm";
  var rows = [
    {
      name: "workerlet", sub: VERIFIED ? "Worker processes" : "Unverified workers", count: dwCap.count,
      label: poolCount(dwCap) + " workers", meta: fmt(dwCap.pssMb, 1) + " MiB · " + capColdLabel,
      color: C.workerlet, isCap: true
    }
  ];
  if (dwWk) {
    var workerdColdLabel = dcWk ? poolCount(dcWk) + " cold" : "warm";
    rows.push({
      name: "workerd", sub: VERIFIED ? "Shared process" : "Unverified cells", count: dwWk.count,
      label: poolCount(dwWk) + " cells", meta: fmt(dwWk.pssMb, 1) + " MiB · " + workerdColdLabel,
      color: C.workerd, isCap: false
    });
  }
  var maxCount = rows.reduce(function (m, r) { return Math.max(m, r.count); }, 1);
  el.innerHTML = rows.map(function (r) {
    var pct = Math.max(2.5, (r.count / maxCount) * 100);
    return '<div class="pack-row">' +
      '<div class="pack-name"><span class="sw" style="background:' + r.color + '"></span><div>' +
        esc(r.name) + '<span class="sub-tag">' + esc(r.sub) + '</span></div></div>' +
      '<div class="pack-track"><div class="pack-fill' + (r.isCap ? " is-workerlet" : "") + '" style="width:' + pct.toFixed(1) + '%;' +
        (r.isCap ? "" : "background:" + r.color + ";opacity:0.86") + '"></div></div>' +
      '<div class="pack-val' + (r.isCap ? " is-workerlet" : "") + '">' + r.label + '<small>' + esc(r.meta) + '</small></div>' +
    '</div>';
  }).join("");
}

/* ============ Executive Overview (Radar + Frontier + Scorecard + Scenario) ============ */
function renderOverview() {
  renderPackingVisual();
  renderRadar();
  renderFrontier();
  renderScorecard();
  renderScenarioGuide();
}

function renderRadar() {
  var q = P && P.qps, c = P && P.coldStart, d = P && P.density;
  if (!q || !q.cells || !q.cells.length) {
    $("radar-chart").innerHTML = '<p class="footnote">No multi-axis data in this record.</p>';
    $("radar-tabs").innerHTML = "";
    $("radar-legend").innerHTML = "";
    return;
  }
  var qStacks = stacksOf(q.cells);
  var fullStacks = qStacks.filter(function (st) {
    return !!findColdCell(c, coldKeyFor(st), "1m");
  });
  var hasAllFull = fullStacks.length >= 3;
  var hasTier1Multi = fullStacks.filter(function (st) { return TIER[st] && TIER[st][0] === 1; }).length >= 3;
  var hasSandboxedDens = !!(d && d.workerlet && d.workerlet["warm@10k"] && d.workerd && d.workerd["warm@10k"] &&
    fullStacks.indexOf("workerlet") >= 0 && fullStacks.indexOf("workerd") >= 0);
  var hasNoJitPeer = (fullStacks.indexOf("node-jitless") >= 0 || fullStacks.indexOf("bun-jitless") >= 0) &&
    fullStacks.indexOf("workerlet") >= 0;
  var canToggleV1 = !hasAllFull && fullStacks.length >= 2;

  var mode;
  if (hasAllFull) {
    if (RADAR_MODE === "isolated" && hasTier1Multi) mode = "isolated";
    else if (RADAR_MODE === "sandboxed" && hasSandboxedDens) mode = "sandboxed";
    else if (RADAR_MODE === "nojit" && hasNoJitPeer) mode = "nojit";
    else if (RADAR_MODE === "full") mode = "full";
    else mode = hasTier1Multi ? "isolated" : "full";
  } else {
    mode = RADAR_MODE === "full" && canToggleV1 ? "full" : "serving";
  }

  var tabsEl = $("radar-tabs");
  if (hasAllFull && (hasTier1Multi || hasSandboxedDens || hasNoJitPeer)) {
    tabsEl.innerHTML =
      (hasTier1Multi ? '<button type="button" class="pill' + (mode === "isolated" ? " active" : "") + '" id="rtab-isolated">T1 · Isolated</button>' : "") +
      (hasNoJitPeer ? '<button type="button" class="pill' + (mode === "nojit" ? " active" : "") + '" id="rtab-nojit">T2 · No-JIT</button>' : "") +
      (hasSandboxedDens ? '<button type="button" class="pill' + (mode === "sandboxed" ? " active" : "") + '" id="rtab-sandboxed">Single-app pool</button>' : "") +
      '<button type="button" class="pill' + (mode === "full" ? " active" : "") + '" id="rtab-full">All ' + fullStacks.length + '</button>';
    var bi = $("rtab-isolated"), bf = $("rtab-full"), bs = $("rtab-sandboxed"), bn = $("rtab-nojit");
    if (bi) bi.onclick = function () { RADAR_MODE = "isolated"; renderRadar(); };
    if (bf) bf.onclick = function () { RADAR_MODE = "full"; renderRadar(); };
    if (bs) bs.onclick = function () { RADAR_MODE = "sandboxed"; renderRadar(); };
    if (bn) bn.onclick = function () { RADAR_MODE = "nojit"; renderRadar(); };
  } else if (canToggleV1) {
    tabsEl.innerHTML =
      '<button type="button" class="pill' + (mode === "serving" ? " active" : "") + '" id="rtab-serving">All Serving Stacks</button>' +
      '<button type="button" class="pill' + (mode === "full" ? " active" : "") + '" id="rtab-full">Full-Lane (workerlet vs workerd)</button>';
    var b1 = $("rtab-serving"), b2 = $("rtab-full");
    if (b1) b1.onclick = function () { RADAR_MODE = "serving"; renderRadar(); };
    if (b2) b2.onclick = function () { RADAR_MODE = "full"; renderRadar(); };
  } else {
    tabsEl.innerHTML = "";
  }

  var activeStacks = mode === "isolated" ? fullStacks.filter(function (st) { return TIER[st] && TIER[st][0] === 1; }) :
                     mode === "sandboxed" ? ["workerlet", "workerd"] :
                     mode === "nojit" ? fullStacks.filter(function (st) { return st === "workerlet" || st === "node-jitless" || st === "bun-jitless"; }) :
                     mode === "full" ? fullStacks : qStacks;
  var axes = [];
  if (mode === "full" || mode === "sandboxed" || mode === "nojit" || mode === "isolated") {
    var hasWarmDens = activeStacks.every(function (st) { return d && d[st] && d[st]["warm@10k"]; });
    axes = [
      {
        label: "QPS / MiB", sub: "1 KiB QPS \u00f7 serving PSS",
        raw: function (st) {
          var cell = findQpsCell(q, st, "matrix-json-1k");
          var mem = memoryTotal(q.servingPss, st, q.servingPssMb);
          return (cell && mem > 0) ? cell.qps / mem : null;
        },
        scoreVal: function (v) { return v; },
        fmtRaw: function (v) { return fmt(v, 1) + " req/s per MiB"; }
      },
      {
        label: "Cold Speed (1M)", sub: "1 \u00f7 1M cold ms",
        raw: function (st) {
          var cell = findColdCell(c, coldKeyFor(st), "1m");
          return cell && cell.totalMs > 0 ? cell.totalMs : null;
        },
        scoreVal: function (v) { return 1 / v; },
        fmtRaw: function (v) { return fmt(v, 1) + " ms"; }
      },
      {
        label: "PSS after load", sub: "1 \u00f7 settled PSS",
        raw: function (st) {
          var mem = memoryTotal(q.servingPss, st, q.servingPssMb);
          return mem > 0 ? mem : null;
        },
        scoreVal: function (v) { return 1 / v; },
        fmtRaw: function (v) { return fmt(v, 1) + " MiB"; }
      },
      hasWarmDens ? {
        label: "Copies in 2 GiB", sub: "One warm 10K app",
        raw: function (st) { return d[st]["warm@10k"].count; },
        scoreVal: function (v) { return v; },
        fmtRaw: function (v) { return fmt(v, 0) + " warm copies"; }
      } : {
        label: "PSS after trickle", sub: "1 \u00f7 10 req/s PSS",
        raw: function (st) {
          var mem = q.lowLoadPss ? memoryTotal(q.lowLoadPss, st, q.lowLoadPssMb) : 0;
          return mem > 0 ? mem : null;
        },
        scoreVal: function (v) { return 1 / v; },
        fmtRaw: function (v) { return fmt(v, 1) + " MiB"; }
      },
      {
        label: "Raw 1 KiB QPS", sub: "median req/s",
        raw: function (st) {
          var cell = findQpsCell(q, st, "matrix-json-1k");
          return cell ? cell.qps : null;
        },
        scoreVal: function (v) { return v; },
        fmtRaw: function (v) { return fmt(v, 0) + " req/s"; }
      }
    ];
  } else {
    axes = [
      {
        label: "QPS / MiB", sub: "1 KiB QPS \u00f7 serving PSS",
        raw: function (st) {
          var cell = findQpsCell(q, st, "matrix-json-1k");
          var mem = memoryTotal(q.servingPss, st, q.servingPssMb);
          return (cell && mem > 0) ? cell.qps / mem : null;
        },
        scoreVal: function (v) { return v; },
        fmtRaw: function (v) { return fmt(v, 1) + " req/s per MiB"; }
      },
      {
        label: "PSS after load", sub: "1 \u00f7 settled PSS",
        raw: function (st) {
          var mem = memoryTotal(q.servingPss, st, q.servingPssMb);
          return mem > 0 ? mem : null;
        },
        scoreVal: function (v) { return 1 / v; },
        fmtRaw: function (v) { return fmt(v, 1) + " MiB"; }
      },
      {
        label: "PSS after trickle", sub: "1 \u00f7 10 req/s PSS",
        raw: function (st) {
          var mem = q.lowLoadPss ? memoryTotal(q.lowLoadPss, st, q.lowLoadPssMb) : 0;
          return mem > 0 ? mem : null;
        },
        scoreVal: function (v) { return 1 / v; },
        fmtRaw: function (v) { return fmt(v, 1) + " MiB"; }
      },
      {
        label: "Tail Latency", sub: "1 \u00f7 1 KiB p95 ms",
        raw: function (st) {
          var cell = findQpsCell(q, st, "matrix-json-1k");
          return cell && cell.p95Ms > 0 ? cell.p95Ms : null;
        },
        scoreVal: function (v) { return 1 / v; },
        fmtRaw: function (v) { return fmt(v, 1) + " ms p95"; }
      },
      {
        label: "Raw 1 KiB QPS", sub: "median req/s",
        raw: function (st) {
          var cell = findQpsCell(q, st, "matrix-json-1k");
          return cell ? cell.qps : null;
        },
        scoreVal: function (v) { return v; },
        fmtRaw: function (v) { return fmt(v, 0) + " req/s"; }
      }
    ];
  }

  var axisMax = axes.map(function (ax) {
    var best = 0;
    activeStacks.forEach(function (st) {
      var r = ax.raw(st);
      if (r != null && r > 0) best = Math.max(best, ax.scoreVal(r));
    });
    return best || 1;
  });

  var drawOrder = activeStacks.filter(function (st) { return st !== "workerlet"; });
  if (activeStacks.indexOf("workerlet") >= 0) drawOrder.push("workerlet");

  $("radar-legend").innerHTML = activeStacks.map(function (st) {
    return '<span><i style="background:' + (C[st] || "#888") + '"></i>' + esc(NAME[st] || st) + "</span>";
  }).join("");

  var W = 540, H = 372, cx = 270, cy = 194, R = 128, N = axes.length;
  function pt(i, frac) {
    var ang = -Math.PI / 2 + (2 * Math.PI * i) / N;
    return [cx + R * frac * Math.cos(ang), cy + R * frac * Math.sin(ang)];
  }
  var s = '<svg viewBox="0 0 ' + W + " " + H + '" xmlns="http://www.w3.org/2000/svg" role="img" aria-label="multi-axis runtime capability radar">';
  s += '<style>.rg{fill:none;stroke:' + AX + ';stroke-width:1}' +
       '.rs{stroke:' + AX + ';stroke-dasharray:2 4;stroke-width:1}' +
       '.rt{fill:' + TK + ';font-size:10px;font-family:"JetBrains Mono",ui-monospace,monospace}' +
       '.rl{fill:' + GL + ';font-size:12px;font-weight:700}' +
       '.rl2{fill:' + TK + ';font-size:10px;font-family:"JetBrains Mono",ui-monospace,monospace}</style>';

  [0.25, 0.5, 0.75, 1].forEach(function (ring) {
    var pts = [];
    for (var i = 0; i < N; i++) {
      var p = pt(i, ring);
      pts.push(p[0].toFixed(1) + "," + p[1].toFixed(1));
    }
    s += '<polygon class="rg" points="' + pts.join(" ") + '"/>';
    var tp = pt(0, ring);
    s += '<text class="rt" x="' + (tp[0] + 6).toFixed(1) + '" y="' + (tp[1] + 3).toFixed(1) + '">' + Math.round(ring * 100) + "</text>";
  });

  for (var i = 0; i < N; i++) {
    var ep = pt(i, 1);
    s += '<line class="rs" x1="' + cx + '" y1="' + cy + '" x2="' + ep[0].toFixed(1) + '" y2="' + ep[1].toFixed(1) + '"/>';
    var lp = pt(i, 1.24);
    var anc = Math.abs(lp[0] - cx) < 18 ? "middle" : (lp[0] > cx ? "start" : "end");
    var lx = lp[0] + (anc === "start" ? 4 : (anc === "end" ? -4 : 0));
    var ly = lp[1] + (lp[1] < cy - 80 ? -6 : (lp[1] > cy + 80 ? 8 : 0));
    s += '<text class="rl" x="' + lx.toFixed(1) + '" y="' + ly.toFixed(1) + '" text-anchor="' + anc + '">' + esc(axes[i].label) + "</text>";
    s += '<text class="rl2" x="' + lx.toFixed(1) + '" y="' + (ly + 13).toFixed(1) + '" text-anchor="' + anc + '">' + esc(axes[i].sub) + "</text>";
  }

  drawOrder.forEach(function (st) {
    var isCap = st === "workerlet";
    var col = C[st] || "#888";
    var coords = [];
    var raws = [];
    for (var j = 0; j < N; j++) {
      var rv = axes[j].raw(st);
      var frac = (rv != null && rv > 0) ? Math.max(0.06, Math.min(1, axes[j].scoreVal(rv) / axisMax[j])) : 0.06;
      coords.push(pt(j, frac));
      raws.push(rv);
    }
    var polyPts = coords.map(function (c0) { return c0[0].toFixed(1) + "," + c0[1].toFixed(1); }).join(" ");
    s += '<polygon points="' + polyPts + '" fill="' + col + '" fill-opacity="' + (isCap ? "0.22" : "0.07") +
         '" stroke="' + col + '" stroke-width="' + (isCap ? "2.6" : "1.45") + '" stroke-linejoin="round"' +
         (isCap ? "" : ' stroke-opacity="0.82"') + "/>";
    coords.forEach(function (c0, idx2) {
      var tip = (NAME[st] || st) + " — " + axes[idx2].label + ": " +
                (raws[idx2] != null ? axes[idx2].fmtRaw(raws[idx2]) : "n/a") +
                " (score " + Math.round((raws[idx2] != null ? axes[idx2].scoreVal(raws[idx2]) / axisMax[idx2] : 0) * 100) + "/100)";
      s += '<circle cx="' + c0[0].toFixed(1) + '" cy="' + c0[1].toFixed(1) + '" r="' + (isCap ? "4.5" : "3") +
           '" fill="' + col + '" stroke="' + DOT_STROKE + '" stroke-width="1.5"><title>' + esc(tip) + "</title></circle>";
    });
  });

  s += "</svg>";
  $("radar-chart").innerHTML = s;
}

function renderFrontier() {
  var q = P && P.qps;
  if (!q || !q.cells || !q.cells.length || !q.servingPss) {
    $("frontier-chart").innerHTML = '<p class="footnote">No throughput/memory frontier data.</p>';
    $("frontier-tabs").innerHTML = "";
    $("frontier-note").textContent = "";
    return;
  }
  var availWls = WLS.filter(function (w) {
    return q.cells.some(function (cell) { return cell.workload === w; });
  });
  if (availWls.indexOf(FRONTIER_WL) < 0) FRONTIER_WL = availWls[0] || "matrix-json-1k";

  var tabsEl = $("frontier-tabs");
  tabsEl.innerHTML = availWls.map(function (w) {
    return '<button type="button" class="pill' + (w === FRONTIER_WL ? " active" : "") + '" id="ftab-' + esc(w) + '">' + esc(WL[w] || w) + "</button>";
  }).join("");
  availWls.forEach(function (w) {
    var btn = $("ftab-" + w);
    if (btn) btn.onclick = function () { FRONTIER_WL = w; renderFrontier(); };
  });

  var sts = stacksOf(q.cells);
  var pts = [];
  sts.forEach(function (st) {
    var cell = findQpsCell(q, st, FRONTIER_WL);
    var mem = memoryTotal(q.servingPss, st, q.servingPssMb);
    if (cell && mem > 0) pts.push({ st: st, qps: cell.qps, mem: mem, eff: cell.qps / mem });
  });
  if (!pts.length) { $("frontier-chart").innerHTML = ""; return; }

  var W = 540, H = 372, left = 64, right = 26, top = 26, bottom = 52;
  var plotW = W - left - right, plotH = H - top - bottom;
  var maxQ = nice(pts.reduce(function (acc, p) { return Math.max(acc, p.qps); }, 1) * 1.18);
  var minM = 10, maxM = 1000;
  pts.forEach(function (p) {
    if (p.mem < minM) minM = 5;
    if (p.mem > maxM) maxM = 2000;
  });
  var logMin = Math.log10(minM), logMax = Math.log10(maxM);
  function sx(mem) { return left + plotW * ((Math.log10(mem) - logMin) / (logMax - logMin)); }
  function sy(qps) { return top + plotH * (1 - qps / maxQ); }

  var s = '<svg viewBox="0 0 ' + W + " " + H + '" xmlns="http://www.w3.org/2000/svg" role="img" aria-label="throughput versus serving memory frontier">';
  s += '<defs><linearGradient id="fz" x1="0" y1="0" x2="1" y2="1">' +
       '<stop offset="0%" stop-color="' + BRAND_HI + '" stop-opacity="0.16"/>' +
       '<stop offset="55%" stop-color="' + BRAND_HI + '" stop-opacity="0.03"/>' +
       '<stop offset="100%" stop-color="' + BRAND_HI + '" stop-opacity="0"/>' +
       '</linearGradient></defs>';
  s += '<style>.fg{stroke:' + AX + ';stroke-dasharray:3 5;stroke-width:1}' +
       '.ft{fill:' + TK + ';font-size:10.5px;font-family:"JetBrains Mono",ui-monospace,monospace}' +
       '.fax{fill:' + TK + ';font-size:11px;font-weight:600}' +
       '.fiso{fill:none;stroke:' + BRAND_HI + ';stroke-opacity:0.24;stroke-dasharray:4 5;stroke-width:1}' +
       '.fisol{fill:' + BRAND_HI + ';fill-opacity:0.65;font-size:9.5px;font-family:"JetBrains Mono",ui-monospace,monospace}' +
       '.flbl{fill:' + GL + ';font-size:11.5px;font-weight:700}' +
       '.fsub{fill:' + TK + ';font-size:10px;font-family:"JetBrains Mono",ui-monospace,monospace}</style>';

  s += '<rect x="' + left + '" y="' + top + '" width="' + plotW + '" height="' + plotH + '" rx="8" fill="url(#fz)" stroke="' + AX + '"/>';
  s += '<text x="' + (left + 12) + '" y="' + (top + 18) + '" fill="' + BRAND_HI + '" font-size="10.5" font-weight="700" font-family="ui-monospace,monospace" opacity="0.88">HIGH-EFFICIENCY ZONE</text>';

  [10, 20, 50, 100, 200, 500, 1000].forEach(function (mv) {
    if (mv < minM || mv > maxM) return;
    var x = sx(mv);
    s += '<line class="fg" x1="' + x.toFixed(1) + '" y1="' + top + '" x2="' + x.toFixed(1) + '" y2="' + (top + plotH) + '"/>';
    s += '<text class="ft" x="' + x.toFixed(1) + '" y="' + (top + plotH + 17) + '" text-anchor="middle">' + mv + " MiB</text>";
  });

  for (var g = 0; g <= 4; g++) {
    var qv = (maxQ * g) / 4;
    var y = sy(qv);
    s += '<line class="fg" x1="' + left + '" y1="' + y.toFixed(1) + '" x2="' + (left + plotW) + '" y2="' + y.toFixed(1) + '"/>';
    var ql = qv === 0 ? "0" : (qv >= 1000 ? fmt(qv / 1000, qv % 1000 === 0 ? 0 : 1) + "k" : fmt(qv, 0));
    s += '<text class="ft" x="' + (left - 8) + '" y="' + (y + 4).toFixed(1) + '" text-anchor="end">' + ql + "</text>";
  }

  var placedBoxes = [];
  [100, 500, 1500].forEach(function (k) {
    var dPath = "", lastPt = null;
    for (var step = 0; step <= 40; step++) {
      var mv = Math.pow(10, logMin + ((logMax - logMin) * step) / 40);
      var qv = k * mv;
      if (qv > maxQ) {
        var mEdge = maxQ / k;
        if (mEdge >= minM && mEdge <= maxM) {
          var xe = sx(mEdge), ye = sy(maxQ);
          dPath += (dPath ? "L" : "M") + xe.toFixed(1) + "," + ye.toFixed(1);
          lastPt = [xe, ye];
        }
        break;
      }
      var x = sx(mv), y = sy(qv);
      dPath += (dPath ? "L" : "M") + x.toFixed(1) + "," + y.toFixed(1);
      lastPt = [x, y];
    }
    if (dPath && lastPt) {
      s += '<path class="fiso" d="' + dPath + '"/>';
      var isoLbl = fmt(k, 0) + "/MiB";
      var lx = Math.min(left + plotW - 6, Math.max(left + 44, lastPt[0] - 4));
      var ly = Math.max(top + 28, Math.min(top + plotH - 8, lastPt[1] + 13));
      s += '<text class="fisol" x="' + lx.toFixed(1) + '" y="' + ly.toFixed(1) + '" text-anchor="end">' + isoLbl + "</text>";
      var isoW = isoLbl.length * 6.5 + 6;
      placedBoxes.push({ x1: lx - isoW, y1: ly - 11, x2: lx + 2, y2: ly + 3 });
    }
  });

  s += '<text class="fax" x="' + (left + plotW / 2) + '" y="' + (H - 10) + '" text-anchor="middle">\u2190 Lower PSS after load (MiB, log scale)</text>';
  s += '<text class="fax" transform="rotate(-90)" x="' + (-(top + plotH / 2)) + '" y="16" text-anchor="middle">Throughput (req/s) \u2192</text>';

  pts.sort(function (a, b) { return (a.st === "workerlet" ? 1 : 0) - (b.st === "workerlet" ? 1 : 0); });
  var dotCoords = pts.map(function (p) { return { x: sx(p.mem), y: sy(p.qps), r: p.st === "workerlet" ? 13 : 9 }; });

  function boxOverlaps(b1, b2) {
    return !(b1.x2 < b2.x1 || b1.x1 > b2.x2 || b1.y2 < b2.y1 || b1.y1 > b2.y2);
  }
  function boxHitsDot(box, skipIdx) {
    for (var di = 0; di < dotCoords.length; di++) {
      if (di === skipIdx) continue;
      var dc = dotCoords[di];
      if (dc.x + dc.r >= box.x1 && dc.x - dc.r <= box.x2 && dc.y + dc.r >= box.y1 && dc.y - dc.r <= box.y2)
        return true;
    }
    return false;
  }

  var labelOrder = pts.map(function (_, idx2) { return idx2; }).sort(function (ia, ib) {
    if (pts[ia].st === "workerlet") return -1;
    if (pts[ib].st === "workerlet") return 1;
    return pts[ib].qps - pts[ia].qps;
  });
  var labelPlacement = {};
  labelOrder.forEach(function (idx2) {
    var p = pts[idx2];
    var px = dotCoords[idx2].x, py = dotCoords[idx2].y;
    var nameStr = SHORT[p.st] || p.st;
    var subStr = fmt(p.eff, 0) + " /MiB";
    var bw = Math.max(nameStr.length * 7.4, subStr.length * 6.6) + 10;
    var bh = 28;
    var cands = [
      { dx: 12, dy: -22, anc: "start" },
      { dx: 12, dy: 6, anc: "start" },
      { dx: -12, dy: -22, anc: "end" },
      { dx: -12, dy: 6, anc: "end" },
      { dx: 0, dy: -36, anc: "middle" },
      { dx: 16, dy: -42, anc: "start" },
      { dx: -16, dy: -42, anc: "end" },
      { dx: 24, dy: -16, anc: "start" },
      { dx: -24, dy: -16, anc: "end" },
      { dx: 0, dy: 16, anc: "middle" },
      { dx: 16, dy: 22, anc: "start" },
      { dx: -16, dy: 22, anc: "end" },
      { dx: 34, dy: 4, anc: "start" },
      { dx: -34, dy: 4, anc: "end" },
      { dx: 0, dy: 30, anc: "middle" }
    ];
    var chosen = null;
    for (var ci = 0; ci < cands.length; ci++) {
      var c0 = cands[ci];
      var tx = px + c0.dx, ty = py + c0.dy;
      var x1 = c0.anc === "start" ? tx - 2 : (c0.anc === "end" ? tx - bw + 2 : tx - bw / 2);
      var x2 = x1 + bw;
      var y1 = ty - 11, y2 = ty + bh - 11;
      if (x1 < left + 4 || x2 > left + plotW - 4 || y1 < top + 24 || y2 > top + plotH - 4) continue;
      var box = { x1: x1, y1: y1, x2: x2, y2: y2 };
      var bad = boxHitsDot(box, idx2);
      for (var bi = 0; !bad && bi < placedBoxes.length; bi++)
        if (boxOverlaps(box, placedBoxes[bi])) bad = true;
      if (!bad) {
        chosen = { tx: tx, ty: ty, anc: c0.anc, box: box, nudged: ci >= 4 };
        break;
      }
    }
    if (!chosen) {
      var alignRight = px > left + plotW * 0.65;
      var tx2 = alignRight ? Math.max(left + bw + 6, px - 12) : Math.min(left + plotW - bw - 6, px + 12);
      var ty2 = Math.max(top + 36, Math.min(top + plotH - 18, py - 8));
      var x1f = alignRight ? tx2 - bw : tx2;
      chosen = { tx: tx2, ty: ty2, anc: alignRight ? "end" : "start", box: { x1: x1f, y1: ty2 - 11, x2: x1f + bw, y2: ty2 + bh - 11 }, nudged: true };
    }
    placedBoxes.push(chosen.box);
    labelPlacement[idx2] = chosen;
  });

  pts.forEach(function (p, idx2) {
    var px = dotCoords[idx2].x, py = dotCoords[idx2].y;
    var col = C[p.st] || "#888";
    var isCap = p.st === "workerlet";
    var lp = labelPlacement[idx2];
    if (lp.nudged) {
      var lx2 = lp.anc === "start" ? lp.box.x1 : (lp.anc === "end" ? lp.box.x2 : lp.tx);
      var ly2 = (lp.box.y1 + lp.box.y2) / 2;
      s += '<line x1="' + px.toFixed(1) + '" y1="' + py.toFixed(1) + '" x2="' + lx2.toFixed(1) + '" y2="' + ly2.toFixed(1) + '" stroke="' + col + '" stroke-opacity="0.45" stroke-width="1"/>';
    }
    if (isCap) {
      s += '<circle cx="' + px.toFixed(1) + '" cy="' + py.toFixed(1) + '" r="15" fill="' + col + '" fill-opacity="0.18"/>';
      s += '<circle cx="' + px.toFixed(1) + '" cy="' + py.toFixed(1) + '" r="8.5" fill="' + col + '" stroke="' + DOT_STROKE + '" stroke-width="2">' +
           '<title>' + esc((NAME[p.st] || p.st) + ": " + fmt(p.qps, 0) + " req/s · " + fmt(p.mem, 1) + " MiB PSS (" + fmt(p.eff, 1) + " req/s per MiB)") + "</title></circle>";
    } else {
      s += '<circle cx="' + px.toFixed(1) + '" cy="' + py.toFixed(1) + '" r="6" fill="' + col + '" fill-opacity="0.92" stroke="' + DOT_STROKE + '" stroke-width="1.5">' +
           '<title>' + esc((NAME[p.st] || p.st) + ": " + fmt(p.qps, 0) + " req/s · " + fmt(p.mem, 1) + " MiB PSS (" + fmt(p.eff, 1) + " req/s per MiB)") + "</title></circle>";
    }
    s += '<text class="flbl" x="' + lp.tx.toFixed(1) + '" y="' + lp.ty.toFixed(1) + '" text-anchor="' + lp.anc + '"' +
         (isCap ? ' fill="' + BRAND_HI + '"' : "") + ">" + esc(SHORT[p.st] || p.st) + "</text>";
    s += '<text class="fsub" x="' + lp.tx.toFixed(1) + '" y="' + (lp.ty + 13).toFixed(1) + '" text-anchor="' + lp.anc + '"' +
         (isCap ? ' fill="' + BRAND_HI + '"' : "") + ">" + fmt(p.eff, 0) + " /MiB</text>";
  });

  s += "</svg>";
  $("frontier-chart").innerHTML = s;
  $("frontier-note").textContent =
    "Dashed contours trace constant throughput-per-MiB ratios on " + (WL[FRONTIER_WL] || FRONTIER_WL) +
    ". workerlet's point includes the host supervisor and strict Linux sandbox worker.";
}

function renderScorecard() {
  var q = P && P.qps, c = P && P.coldStart, d = P && P.density;
  var sts = [];
  if (q && q.cells) stacksOf(q.cells).forEach(function (st) { if (sts.indexOf(st) < 0) sts.push(st); });
  if (c && c.cells) {
    stacksOf(c.cells).forEach(function (st) {
      var norm = isWorkerletStack(st) ? "workerlet" : st;
      if (sts.indexOf(norm) < 0) sts.push(norm);
    });
  }
  if (!sts.length) { $("scorecard-table").innerHTML = ""; return; }

  var isPureJs = !!(P && P.verification &&
    (P.verification.contract === "capsid-perf-lane-v2" ||
     P.verification.contract === "capsid-perf-lane-v3" ||
     P.verification.contract === "capsid-perf-lane-v4" ||
    P.verification.contract === "workerlet-perf-lane-v5"));
  var hasDyn = !!(q && q.cells && q.cells.some(function (cell) { return cell.workload === "dynamic-api"; }));
  var hasHono = !!(q && q.cells && q.cells.some(function (cell) { return cell.workload === "hono-api"; }));
  var hasDens = !!(d && Object.keys(d).length);

  if (isPureJs) {
    sts.sort(function (a, b) {
      if (a === "workerlet") return -1;
      if (b === "workerlet") return 1;
      var ta = TIER[a] ? TIER[a][0] : 9;
      var tb = TIER[b] ? TIER[b][0] : 9;
      return ta - tb;
    });
  }

  var maxEff = 0;
  var rows = sts.map(function (st) {
    var c1k = findQpsCell(q, st, "matrix-json-1k");
    var cdyn = hasDyn ? findQpsCell(q, st, "dynamic-api") : null;
    var chono = hasHono ? findQpsCell(q, st, "hono-api") : null;
    var srv = q && q.servingPss && q.servingPss[st] ? memoryTotal(q.servingPss, st, q.servingPssMb) : null;
    var low = q && q.lowLoadPss && q.lowLoadPss[st] ? memoryTotal(q.lowLoadPss, st, q.lowLoadPssMb) : null;
    var eff = (c1k && srv && srv > 0) ? c1k.qps / srv : null;
    if (eff != null && eff > maxEff) maxEff = eff;
    var cold1m = findColdCell(c, coldKeyFor(st), "1m");
    var dens10k = d && d[st] && d[st]["warm@10k"];
    return { st: st, c1k: c1k, cdyn: cdyn, chono: chono, srv: srv, low: low, eff: eff, cold1m: cold1m, dens10k: dens10k };
  });

  var head = '<table class="scorecard-tbl"><thead><tr>' +
    '<th scope="col" class="col-left">Runtime</th>' +
    (isPureJs ? '<th scope="col" class="col-left">Tier</th>' : "") +
    '<th scope="col" class="col-left">Isolation</th>' +
    '<th scope="col" class="gsep">JSON 1 KiB</th>' +
    (hasDyn ? '<th scope="col">Dynamic API</th>' : "") +
    (hasHono ? '<th scope="col">Hono API</th>' : "") +
    '<th scope="col">PSS after load</th>' +
    '<th scope="col">QPS / MiB</th>' +
    '<th scope="col" class="gsep">1M cold · PSS</th>' +
    (hasDens ? '<th scope="col" class="gsep">10K copies / 2 GiB</th>' : "") +
    "</tr></thead><tbody>";

  var body = rows.map(function (r) {
    var iso = ISOLATION[r.st] || ["Measured runtime", "none", "Measured runtime"];
    var tier = TIER[r.st] || [3, "Reference", "t3", "Reference"];
    var effHtml = "—";
    if (r.eff != null) {
      var pct = maxEff > 0 ? Math.max(4, Math.min(100, (r.eff / maxEff) * 100)) : 0;
      effHtml = '<span class="eff-cell"><span>' + fmt(r.eff, 1) + '</span>' +
        '<span class="eff-track"><span class="eff-fill" style="width:' + pct.toFixed(0) + '%;background:' + (C[r.st] || "#888") + '"></span></span></span>';
    }
    var srvTitle = r.low != null ? ' title="After trickle (10 req/s) ' + fmt(r.low, 1) + ' MiB"' : "";
    var srvHtml = r.srv != null ? fmt(r.srv, 1) + " MiB" : "—";
    var coldHtml = r.cold1m
      ? fmt(r.cold1m.totalMs, 2) + " ms" +
        (r.cold1m.pssMb != null ? ' <span class="dim">/ ' + fmt(r.cold1m.pssMb, 1) + " MiB</span>" : "")
      : "—";
    var densHtml = r.dens10k
      ? poolCount(r.dens10k) + ' <span class="dim">' + esc(r.dens10k.unit || "") + "</span>"
      : "—";
    return '<tr' + (r.st === "workerlet" ? ' class="mine"' : "") + ">" +
      '<td><span class="sw" style="background:' + (C[r.st] || "#888") + '"></span>' + esc(NAME[r.st] || r.st) + "</td>" +
      (isPureJs ? '<td class="col-left"><span class="tier-tag ' + tier[2] + '" title="' + esc(tier[3] || tier[1]) + '">' + esc(tier[1]) + "</span></td>" : "") +
      '<td class="col-left"><span class="iso-badge ' + iso[1] + '" title="' + esc(iso[2] || iso[0]) + '">' + esc(iso[0]) + "</span></td>" +
      '<td class="gsep">' + (r.c1k ? fmt(r.c1k.qps, 0) : "—") + "</td>" +
      (hasDyn ? "<td>" + (r.cdyn ? fmt(r.cdyn.qps, 0) : "—") + "</td>" : "") +
      (hasHono ? "<td>" + (r.chono ? fmt(r.chono.qps, 0) : "—") + "</td>" : "") +
      "<td" + srvTitle + ">" + srvHtml + "</td>" +
      "<td>" + effHtml + "</td>" +
      '<td class="gsep">' + coldHtml + "</td>" +
      (hasDens ? '<td class="gsep">' + densHtml + "</td>" : "") +
      "</tr>";
  }).join("");

  $("scorecard-table").innerHTML = head + body + "</tbody></table>" +
    '<div class="footnote">1M startup uses workerlet bytecode. The adjacent PSS reading follows warm requests. ' +
    'Warm copies use the same 10K source. A dash means no measurement.</div>';
}

function renderScenarioGuide() {
  var el = $("scenario-grid");
  var card = $("scenario-card");
  if (!el) return;
  var q = P && P.qps, c = P && P.coldStart, d = P && P.density;
  if (!q || !q.cells || !q.cells.length) {
    if (card) card.style.display = "none";
    el.innerHTML = "";
    return;
  }
  if (card) card.style.display = "";
  var cap1k = findQpsCell(q, "workerlet", "matrix-json-1k");
  var wk1k = findQpsCell(q, "workerd", "matrix-json-1k");
  var dn1k = findQpsCell(q, "deno", "matrix-json-1k");
  var nd1k = findQpsCell(q, "node", "matrix-json-1k");
  var bn1k = findQpsCell(q, "bun", "matrix-json-1k");
  var nj1k = findQpsCell(q, "node-jitless", "matrix-json-1k");
  var bj1k = findQpsCell(q, "bun-jitless", "matrix-json-1k");
  var capSrv = q.servingPss ? memoryTotal(q.servingPss, "workerlet", q.servingPssMb) : 0;
  var wkSrv = q.servingPss && q.servingPss.workerd ? memoryTotal(q.servingPss, "workerd", q.servingPssMb) : 0;
  var dnSrv = q.servingPss && q.servingPss.deno ? memoryTotal(q.servingPss, "deno", q.servingPssMb) : 0;
  var bc10 = findColdCell(c, "workerlet-bytecode", "10k");
  var bc1m = findColdCell(c, "workerlet-bytecode", "1m");
  var dwCap = d && d.workerlet && d.workerlet["warm@10k"];

  var capBullets = [
    "<b>Linux benchmark.</b> The measured workers use namespaces, Landlock, seccomp and cgroup v2. For other systems, see <a href=\"#architecture\">native sandbox support</a>.",
    "<b>Elastic process pools:</b> Scale-to-zero (<span class=\"mono\">minReady: 0</span>), OS page reclamation on eviction, two-stage tenant-fair LRU, and drain-safe rolling generations.",
    bc10 && bc1m
      ? "workerlet bytecode reached the first response in <b>" + fmt(bc10.totalMs, 2) + " ms</b> (10K) and <b>" + fmt(bc1m.totalMs, 2) + " ms</b> (1M)."
      : "Workers can load precompiled " + esc(engineNameFor(P)) + " bytecode.",
    dwCap && VERIFIED
      ? "A 2 GiB PSS budget held <b>" + poolCount(dwCap) + "</b> warm copies of the same 10K bundle."
      : (cap1k && capSrv > 0 ? "The JSON service handled <b>" + fmt(cap1k.qps / capSrv, 0) + " req/s per MiB</b>." : "")
  ];

  var v8Bullets = [
    wk1k && wkSrv > 0
      ? "<b>workerd</b> served <b>" + fmt(wk1k.qps, 0) + " req/s</b> for 1 KiB JSON. PSS after all workloads was <b>" + fmt(wkSrv, 1) + " MiB</b>."
      : "<b>workerd:</b> Cloudflare Workers V8 isolate compatibility with V8 JIT throughput.",
    dn1k && dnSrv > 0
      ? "<b>Deno:</b> <b>" + fmt(dn1k.qps, 0) + " req/s</b> for 1 KiB JSON. PSS after all workloads was <b>" + fmt(dnSrv, 1) + " MiB</b> with <span class=\"mono\">--allow-net</span> permission flags."
      : "<b>Trade-off:</b> stronger single-isolate V8 JIT speed at higher per-instance memory.",
    "<b>Best fit:</b> trusted Workers/TypeScript apps where V8 JIT outweighs OS per-tenant isolation."
  ];

  var jitBullets = [
    bn1k && nd1k
      ? "With JIT, Bun served <b>" + fmt(bn1k.qps, 0) + " req/s</b> and Node.js served <b>" + fmt(nd1k.qps, 0) + " req/s</b> for 1 KiB JSON."
      : "Use the throughput table to compare a single workload.",
    nj1k && bj1k
      ? "Without JIT, Bun served <b>" + fmt(bj1k.qps, 0) + " req/s</b> and Node.js served <b>" + fmt(nj1k.qps, 0) + " req/s</b>."
      : "Compare JIT modes separately.",
    "Both run without a sandbox. Account for any isolation your deployment adds."
  ];

  el.innerHTML =
    '<div class="scenario-item is-workerlet">' +
      '<div class="sc-head"><span class="sc-pick">Choose workerlet</span><h4>Untrusted AI &amp; Multi-Tenant</h4></div>' +
      '<p>AI tool sandboxes, user functions, SaaS plugins, and dense edge pools where OS isolation and RAM dominate.</p>' +
      '<ul>' + capBullets.filter(Boolean).map(function (b) { return "<li>" + b + "</li>"; }).join("") + '</ul>' +
    '</div>' +
    '<div class="scenario-item">' +
      '<div class="sc-head"><span class="sc-pick">workerd / Deno</span><h4>V8 Isolate &amp; Web APIs</h4></div>' +
      '<p>Trusted or semi-trusted Web-Standard services needing V8 JIT speed with isolate or CLI permission flags.</p>' +
      '<ul>' + v8Bullets.map(function (b) { return "<li>" + b + "</li>"; }).join("") + '</ul>' +
    '</div>' +
    '<div class="scenario-item">' +
      '<div class="sc-head"><span class="sc-pick">Node.js / Bun (JIT)</span><h4>Single-application throughput</h4></div>' +
      '<p>Dedicated first-party services running one trusted app per host where raw single-core JIT speed wins.</p>' +
      '<ul>' + jitBullets.map(function (b) { return "<li>" + b + "</li>"; }).join("") + '</ul>' +
    '</div>';
}

/* ============ Chart Primitives ============ */
var _mctx = null;
function labelFont() {
  try {
    return "600 13.5px " + getComputedStyle(document.body).fontFamily;
  } catch (e) { return "600 13.5px sans-serif"; }
}
function labelW(str) {
  try {
    if (!_mctx) _mctx = document.createElement("canvas").getContext("2d");
    _mctx.font = labelFont();
    return _mctx.measureText(String(str)).width;
  } catch (e) { return String(str).length * 8.6; }
}
function gutterFor(labels) {
  var w = 0;
  for (var i = 0; i < labels.length; i++) w = Math.max(w, labelW(labels[i]));
  return Math.max(98, Math.min(204, Math.ceil(w) + 22));
}

function barChart(rows, series, opts) {
  opts = opts || {};
  var n = Math.max(1, series.length);
  var rowH = Math.max(48, n * 19 + 18);
  var bh = Math.min(15, Math.max(9, Math.floor((rowH - 8) / n) - 4));
  var W = 780, top = 38, right = 148;
  var left = opts.left || gutterFor(rows);
  var H = top + rows.length * rowH + 6;
  var valsAll = [];
  for (var i = 0; i < series.length; i++)
    for (var j = 0; j < series[i].values.length; j++) {
      var v0 = series[i].values[j];
      if (v0 != null) valsAll.push(v0);
    }
  valsAll.sort(function (a, b) { return b - a; });
  var broken = valsAll.length > 1 && valsAll[0] > valsAll[1] * 2.5;
  var mx = broken ? nice(valsAll[1] * 1.05 || 1)
                  : nice((valsAll[0] || 1) * 1.05);
  var plot = W - left - right;
  var s = '<svg viewBox="0 0 ' + W + " " + H + '" xmlns="http://www.w3.org/2000/svg" role="img" aria-label="' + esc(opts.aria || "chart") + '">';
  s += '<style>.g{stroke:' + AX + ';stroke-dasharray:3 5}' +
       '.t{fill:' + TK + ';font-size:11.5px;font-family:"JetBrains Mono",ui-monospace,monospace}' +
       '.l{fill:' + GL + ';font-size:13px;font-weight:600}' +
       '.v{fill:' + GL + ';font-size:12.5px;font-weight:600;font-family:"JetBrains Mono",ui-monospace,monospace}' +
       '.vm{fill:' + BRAND_HI + ';font-size:12.5px;font-weight:700;font-family:"JetBrains Mono",ui-monospace,monospace}' +
       '.vw2{fill:' + TK + ';font-size:10.5px;font-family:"JetBrains Mono",ui-monospace,monospace}</style>';
  for (var g = 0; g <= 4; g++) {
    var x = left + plot * g / 4, gv = mx * g / 4;
    s += '<line class="g" x1="' + x + '" y1="' + top + '" x2="' + x + '" y2="' + (H - 6) + '"/>';
    s += '<text class="t" x="' + x + '" y="' + (top - 12) + '" text-anchor="middle">' + (gv === 0 ? "0" : fmt(gv, gv >= 10 ? 0 : 1)) + "</text>";
  }
  for (var r = 0; r < rows.length; r++) {
    var y0 = top + r * rowH;
    s += '<text class="l" x="' + (left - 14) + '" y="' + (y0 + rowH / 2 + 5) + '" text-anchor="end">' + esc(rows[r]) + "</text>";
    for (var k = 0; k < n; k++) {
      var val = series[k].values[r];
      if (val == null) continue;
      var w = Math.max(2, plot * (val / mx));
      var y = y0 + 8 + k * (bh + 5);
      var lbl = fmt(val, val >= 100 ? 0 : 1) + (opts.suffix || "");
      var vcls = series[k].highlight ? "vm" : "v";
      if (broken && val > mx) {
        s += '<rect x="' + left + '" y="' + y + '" width="' + plot + '" height="' + bh + '" rx="4" fill="' + series[k].color + '" opacity="0.48"><title>' + esc(series[k].name) + ": " + fmt(val, 1) + " (clipped; axis scaled to the rest)</title></rect>";
        var bx = left + plot * 0.86;
        s += '<line x1="' + (bx - 4) + '" y1="' + (y + bh + 1) + '" x2="' + (bx + 4) + '" y2="' + (y - 1) + '" stroke="' + INKBG + '" stroke-width="3"></line>';
        s += '<line x1="' + (bx + 4) + '" y1="' + (y + bh + 1) + '" x2="' + (bx + 12) + '" y2="' + (y - 1) + '" stroke="' + INKBG + '" stroke-width="3"></line>';
        s += '<text class="' + vcls + '" x="' + (left + plot + 8) + '" y="' + (y + bh / 2 - 1) + '">' + fmt(val, 0) + (opts.suffix || "") + "</text>";
        s += '<text class="vw2" x="' + (left + plot + 8) + '" y="' + (y + bh / 2 + 11) + '">clipped \u00b7 ' + fmt(val / mx, 0) + "\u00d7 axis</text>";
      } else {
        s += '<rect x="' + left + '" y="' + y + '" width="' + w + '" height="' + bh + '" rx="4" fill="' + series[k].color + '" opacity="' + (series[k].highlight ? "1" : "0.88") + '"><title>' + esc(series[k].name) + ": " + fmt(val, 1) + (opts.suffix || "") + "</title></rect>";
        s += '<text class="' + vcls + '" x="' + (left + w + 8) + '" y="' + (y + bh - 3) + '">' + lbl + "</text>";
      }
    }
  }
  return s + "</svg>";
}

/* ============ 01 Throughput ============ */
function renderQps() {
  var q = P && P.qps;
  if (!q || !q.cells || !q.cells.length) {
    $("qps-table").innerHTML = '<p class="footnote">No throughput data.</p>';
    $("qps-eff-chart").innerHTML = "";
    $("qps-eff-legend").innerHTML = "";
    if ($("qps-eff-tabs")) $("qps-eff-tabs").innerHTML = "";
    if ($("qps-raw-tabs")) $("qps-raw-tabs").innerHTML = "";
    return;
  }
  var idx = {};
  q.cells.forEach(function (c) {
    (idx[c.workload] = idx[c.workload] || {})[c.stack] = c;
  });
  var wls = WLS.filter(function (w) { return idx[w]; });
  var allSts = stacksOf(q.cells);
  var fairSts = allSts.filter(function (st) { return TIER[st] && TIER[st][0] <= 2; });
  var hasTierFilter = fairSts.length >= 2 && fairSts.length < allSts.length;
  var tierMode = hasTierFilter
    ? (QPS_TIER_MODE === "all" ? "all" : (QPS_TIER_MODE === "fair" ? "fair" : (fairSts.length >= 4 ? "fair" : "all")))
    : "all";
  var chartSts = tierMode === "fair" ? fairSts : allSts;

  function renderTierTabs(containerId, prefix) {
    var el = $(containerId);
    if (!el) return;
    if (!hasTierFilter) { el.innerHTML = ""; return; }
    el.innerHTML =
      '<button type="button" class="pill' + (tierMode === "fair" ? " active" : "") + '" id="' + prefix + '-fair">Fair Tier (T1 + T2)</button>' +
      '<button type="button" class="pill' + (tierMode === "all" ? " active" : "") + '" id="' + prefix + '-all">All ' + allSts.length + ' (+ JIT)</button>';
    var bf = $(prefix + "-fair"), ba = $(prefix + "-all");
    if (bf) bf.onclick = function () { QPS_TIER_MODE = "fair"; renderQps(); };
    if (ba) ba.onclick = function () { QPS_TIER_MODE = "all"; renderQps(); };
  }
  renderTierTabs("qps-eff-tabs", "qeff");
  renderTierTabs("qps-raw-tabs", "qraw");

  var effSubEl = $("qps-eff-sub"), rawSubEl = $("qps-raw-sub");
  if (effSubEl) {
    effSubEl.textContent = tierMode === "fair"
      ? "Isolated and no-JIT runtimes. Each stack uses one settled PSS reading for all workloads."
      : "Median QPS divided by service PSS after the last workload";
  }
  if (rawSubEl) {
    rawSubEl.textContent = tierMode === "fair"
      ? "Tier 1 (Isolated) & Tier 2 (No-JIT) peers — toggle right to include Tier 3 JIT runtimes"
      : "Median of five 15 s rounds at 64 connections / 64 in-flight — higher is better";
  }

  var legHtml = chartSts.map(function (s2) {
    return "<span><i style=\"background:" + (C[s2] || "#888") + "\"></i>" +
           esc(NAME_LONG[s2] || NAME[s2] || s2) + "</span>";
  }).join("");
  $("qps-legend").innerHTML = legHtml;
  $("qps-eff-legend").innerHTML = legHtml;

  if (q.servingPss) {
    $("qps-eff-chart").innerHTML = barChart(
      wls.map(function (w) { return WL[w] || w; }),
      chartSts.map(function (s2) {
        var mem = memoryTotal(q.servingPss, s2, q.servingPssMb);
        return {
          name: NAME[s2] || s2, color: C[s2] || "#888", highlight: s2 === "workerlet",
          values: wls.map(function (w) {
            return (idx[w][s2] && mem > 0) ? idx[w][s2].qps / mem : null;
          })
        };
      }),
      { aria: "throughput per MiB of serving memory by workload", suffix: "/MiB" }
    );
  } else {
    $("qps-eff-chart").innerHTML = '<p class="footnote">Serving memory breakdown unavailable.</p>';
  }

  var qcEl = $("qps-callout");
  if (qcEl) {
    var c1 = idx["matrix-json-1k"] && idx["matrix-json-1k"].workerlet;
    var cDyn = idx["dynamic-api"] && idx["dynamic-api"].workerlet;
    var cHono = idx["hono-api"] && idx["hono-api"].workerlet;
    var wkHono = idx["hono-api"] && idx["hono-api"].workerd;
    if (c1) {
      var parts = ["<b>workerlet</b> served " + fmt(c1.qps, 1) + " req/s for 1 KiB JSON"];
      var node = idx["matrix-json-1k"]["node-jitless"];
      if (node) parts.push("<b>Node.js (--jitless)</b> " + fmt(node.qps, 1) + " req/s for 1 KiB JSON");
      if (cDyn) parts.push("<b>Dynamic API</b> " + fmt(cDyn.qps, 1) + " req/s");
      if (cHono) parts.push("<b>Hono API</b> " + fmt(cHono.qps, 1) + " req/s" +
        (wkHono ? " vs " + fmt(wkHono.qps, 1) + " on workerd" : ""));
      qcEl.innerHTML = parts.join(" &middot; ") + ".";
      qcEl.style.display = "";
    } else {
      qcEl.innerHTML = "";
      qcEl.style.display = "none";
    }
  }

  $("qps-chart").innerHTML = barChart(
    wls.map(function (w) { return WL[w] || w; }),
    chartSts.map(function (s2) {
      return {
        name: NAME[s2] || s2, color: C[s2] || "#888", highlight: s2 === "workerlet",
        values: wls.map(function (w) { return idx[w][s2] ? idx[w][s2].qps : null; })
      };
    }),
    { aria: "throughput by workload" }
  );

  var head = '<table><thead><tr><th scope="col">Stack</th>';
  wls.forEach(function (w, i) {
    head += '<th scope="col"' + (i ? ' class="gsep"' : "") + ">" + esc(WL[w] || w) + "</th>";
  });
  if (q.servingPss) head += '<th scope="col" class="gsep">1 KiB QPS / MiB</th>';
  head += "</tr></thead><tbody>";
  var body = "";
  allSts.forEach(function (s2) {
    body += '<tr' + (s2 === "workerlet" ? ' class="mine"' : "") + "><td>" +
            '<span class="sw" style="background:' + (C[s2] || "#888") + '"></span>' +
            esc(NAME_LONG[s2] || NAME[s2] || s2) + "</td>";
    wls.forEach(function (w, i) {
      var x = idx[w][s2];
      body += "<td" + (i ? ' class="gsep"' : "") + ">" +
              (x ? fmt(x.qps, 1) : "—") + "</td>";
    });
    if (q.servingPss) {
      var c1k = idx["matrix-json-1k"] && idx["matrix-json-1k"][s2];
      var mem = memoryTotal(q.servingPss, s2, q.servingPssMb);
      body += '<td class="gsep">' + (c1k && mem > 0 ? fmt(c1k.qps / mem, 1) : "—") + "</td>";
    }
    body += "</tr>";
  });
  $("qps-table").innerHTML = head + body + "</tbody></table>";

  var lh = '<table><thead><tr><th rowspan="2" scope="col">Stack</th>';
  wls.forEach(function (w, i) {
    lh += '<th colspan="2" scope="colgroup"' + (i ? ' class="gsep"' : "") + ">" + esc(WL[w] || w) + "</th>";
  });
  lh += '</tr><tr>';
  wls.forEach(function (w, i) {
    lh += '<th scope="col"' + (i ? ' class="gsep"' : "") + '>p50</th><th scope="col">p95</th>';
  });
  lh += "</tr></thead><tbody>";
  var lb = "";
  allSts.forEach(function (s2) {
    lb += '<tr' + (s2 === "workerlet" ? ' class="mine"' : "") + "><td>" +
          '<span class="sw" style="background:' + (C[s2] || "#888") + '"></span>' +
          esc(NAME_LONG[s2] || NAME[s2] || s2) + "</td>";
    wls.forEach(function (w, i) {
      var x = idx[w][s2];
      var sep = i ? ' class="gsep dim"' : ' class="dim2"';
      if (!x) { lb += "<td" + (i ? ' class="gsep"' : "") + ">—</td><td>—</td>"; return; }
      lb += "<td" + sep + ">" + fmt(x.p50Ms, 2) + '</td><td class="dim">' + fmt(x.p95Ms, 2) + "</td>";
    });
    lb += "</tr>";
  });
  $("qps-latency").innerHTML = lh + lb + "</tbody></table>";
}

/* ============ 02 Serving Memory & Density ============ */
var RL = {
  "host": "workerlet host", "cw": "workerlet worker", "proc": "workerd process", "denop": "deno process",
  "nodep": "node process", "nodej": "node --jitless process", "bunp": "bun process", "bunj": "bun --jitless process",
  "fap": "fastapi process",
  "ngx": "nginx", "ngxw": "nginx worker", "fpmm": "php-fpm master",
  "fpmw": "php-fpm child", "pym": "python master", "pyw": "python worker"
};
function rk(st, role) {
  if (role === "worker") {
    if (st === "workerlet") return "cw";
    if (st === "fastapi" || st === "flask") return "pyw";
  }
  if (role === "master") return "pym";
  if (role === "nginx") return "ngx";
  if (role === "nginx-worker") return "ngxw";
  if (role === "fpm-master") return "fpmm";
  if (role === "fpm-worker") return "fpmw";
  if (role === "host") return "host";
  if (role === "process") {
    if (st === "deno") return "denop";
    if (st === "node") return "nodep";
    if (st === "node-jitless") return "nodej";
    if (st === "bun") return "bunp";
    if (st === "bun-jitless") return "bunj";
    if (st === "fastapi") return "fap";
    return "proc";
  }
  return role;
}
function memoryTotal(sp, stack, totals) {
  if (totals && typeof totals[stack] === "number" && isFinite(totals[stack]) && totals[stack] > 0)
    return totals[stack];
  var total = 0;
  ((sp && sp[stack]) || []).forEach(function (part) { total += part.mb; });
  return total;
}

function memStackedChart(sp, chartId, legendId, measuredTotals) {
  var sts = [];
  for (var k in sp) sts.push(k);
  var W = 540, rowH = 44, top = 38, right = 132;
  var left = gutterFor(sts.map(function (s2) { return SHORT[s2] || s2; }));
  var H = top + sts.length * rowH + 4;
  var tot = {};
  sts.forEach(function (s2) { tot[s2] = memoryTotal(sp, s2, measuredTotals); });
  sts.sort(function (a, b) { return tot[a] - tot[b]; });
  var others = sts.filter(function (s2) { return s2 !== "workerd"; });
  var mxOther = 0;
  others.forEach(function (s2) { if (tot[s2] > mxOther) mxOther = tot[s2]; });
  var wk = tot.workerd || 0;
  var broken = wk > mxOther * 2.5;
  var mx = broken ? nice(mxOther * 1.05 || 1) : nice(Math.max(mxOther, wk) * 1.05 || 1);
  var plot = W - left - right;
  var out = '<svg viewBox="0 0 ' + W + " " + H + '" xmlns="http://www.w3.org/2000/svg" role="img" aria-label="serving memory by stack">';
  out += '<style>.g{stroke:' + AX + ';stroke-dasharray:3 5}.t{fill:' + TK + ';font-size:11px;font-family:"JetBrains Mono",ui-monospace,monospace}' +
         '.l{fill:' + GL + ';font-size:12.5px;font-weight:600}.lm{fill:' + BRAND_HI + ';font-size:12.5px;font-weight:700}' +
         '.v{fill:' + GL + ';font-size:12px;font-weight:700;font-family:"JetBrains Mono",ui-monospace,monospace}' +
         '.vm{fill:' + BRAND_HI + ';font-size:12px;font-weight:700;font-family:"JetBrains Mono",ui-monospace,monospace}' +
         '.vw2{fill:' + TK + ';font-size:10px;font-family:"JetBrains Mono",ui-monospace,monospace}</style>';
  for (var g = 0; g <= 4; g++) {
    var x = left + plot * g / 4;
    out += '<line class="g" x1="' + x + '" y1="' + top + '" x2="' + x + '" y2="' + (H - 6) + '"/>';
    out += '<text class="t" x="' + x + '" y="' + (top - 12) + '" text-anchor="middle">' + fmt(mx * g / 4, 0) + "</text>";
  }
  var keys = [];
  sts.forEach(function (s2) {
    var y0 = top + sts.indexOf(s2) * rowH, cx = left;
    var myTot = tot[s2];
    var isCap = s2 === "workerlet";
    out += '<text class="' + (isCap ? "lm" : "l") + '" x="' + (left - 12) + '" y="' + (y0 + rowH / 2 + 5) + '" text-anchor="end">' + esc(SHORT[s2] || s2) + "</text>";
    if (broken && s2 === "workerd") {
      var bw = plot;
      out += '<rect x="' + left + '" y="' + (y0 + 10) + '" width="' + bw + '" height="' + (rowH - 24) + '" rx="4" fill="' + (RC.proc || "#888") + '" opacity="0.48"><title>workerd: ' + fmt(myTot, 1) + " MiB (clipped; axis scaled to the other stacks)</title></rect>";
      var bx = left + plot * 0.86, by1 = y0 + 9, by2 = y0 + rowH - 13;
      out += '<line x1="' + (bx - 5) + '" y1="' + by2 + '" x2="' + (bx + 5) + '" y2="' + by1 + '" stroke="' + INKBG + '" stroke-width="3"></line>';
      out += '<line x1="' + (bx + 4) + '" y1="' + by2 + '" x2="' + (bx + 14) + '" y2="' + by1 + '" stroke="' + INKBG + '" stroke-width="3"></line>';
      out += '<text class="v" x="' + (left + bw + 8) + '" y="' + (y0 + rowH / 2 - 2) + '">' + fmt(myTot, 1) + " MiB</text>";
      out += '<text class="vw2" x="' + (left + bw + 8) + '" y="' + (y0 + rowH / 2 + 12) + '">clipped \u00b7 ' + fmt(myTot / mx, 0) + "\u00d7 axis</text>";
      if (keys.indexOf("proc") < 0) keys.push("proc");
      return;
    }
    sp[s2].forEach(function (p) {
      var w = Math.max(1, plot * (p.mb / mx));
      var key = rk(s2, p.role);
      if (keys.indexOf(key) < 0) keys.push(key);
      out += '<rect x="' + cx.toFixed(1) + '" y="' + (y0 + 10) + '" width="' + w.toFixed(1) + '" height="' + (rowH - 24) + '" rx="4" fill="' + (RC[key] || "#888") + '"><title>' + esc(RL[key] || p.role) + ": " + fmt(p.mb, 1) + " MiB</title></rect>";
      cx += w;
    });
    out += '<text class="' + (isCap ? "vm" : "v") + '" x="' + (cx + 8) + '" y="' + (y0 + rowH / 2 + 5) + '">' + fmt(myTot, 1) + " MiB</text>";
  });
  out += "</svg>";
  $(chartId).innerHTML = out;
  $(legendId).innerHTML = keys.map(function (key) {
    return '<span><i style="background:' + RC[key] + '"></i>' + esc(RL[key] || key) + "</span>";
  }).join("");
}

function workerPart(parts) {
  if (!parts) return null;
  var t = 0, found = false;
  parts.forEach(function (p) {
    if (p.role === "worker" || p.role === "fpm-worker") { t += p.mb; found = true; }
  });
  return found ? t : null;
}

function renderWorkerCost(sp, spLow) {
  var stacks = ["workerlet", "workerd", "deno", "node-jitless", "bun-jitless", "node", "bun", "fastapi", "flask", "php"];
  var entries = [];
  stacks.forEach(function (st) {
    if (!sp[st] && !(spLow && spLow[st])) return;
    var wl, wt;
    if (st === "workerd" || st === "deno" || st === "node" || st === "node-jitless" || st === "bun" || st === "bun-jitless") {
      var t1 = 0, t2 = 0;
      (sp[st] || []).forEach(function (x) { t1 += x.mb; });
      wl = sp[st] ? t1 : null;
      if (spLow && spLow[st]) {
        spLow[st].forEach(function (x) { t2 += x.mb; });
        wt = t2;
      } else {
        wt = null;
      }
    } else {
      wl = workerPart(sp[st]);
      wt = spLow ? workerPart(spLow[st]) : null;
    }
    if (wl == null && wt == null) return;
    entries.push({ st: st, wl: wl, wt: wt });
  });
  entries.sort(function (a, b) { return (a.wl || 0) - (b.wl || 0); });
  var rows = [], load = [], trickle = [];
  entries.forEach(function (e) {
    rows.push(SHORT[e.st] || e.st);
    load.push(e.wl);
    trickle.push(e.wt);
  });
  if (!rows.length) { $("worker-cost-chart").innerHTML = ""; return; }
  $("wc-legend").innerHTML =
    '<span><i style="background:#64748b"></i>after 10 req/s</span>' +
    '<span><i style="background:' + BRAND_HI + '"></i>after 64-conn run</span>';
  $("worker-cost-chart").innerHTML = barChart(
    rows,
    [
      { name: "after 10 req/s", color: "#64748b", values: trickle },
      { name: "after 64-conn run", color: BRAND_HI, values: load, highlight: true }
    ],
    { aria: "worker or single-process PSS", suffix: " MiB" }
  );
}

function renderBudget() {
  var el = $("budget-table");
  var chartEl = $("density-chart");
  var legEl = $("density-legend");
  if (!el) return;
  var dens = (P && P.density) || {};
  $("pool-protocol").textContent = VERIFIED
    ? "Service PSS after one request per copy (cold) or 100 (warm)."
    : "Historical counts. Requests per copy and search limits are unverified.";
  var sizes = ["10k", "100k", "1m"];
  var kinds = [
    ["workerlet", "cold", "workerlet workers · initialized", true, "#2563eb"],
    ["workerlet", "warm", VERIFIED ? "workerlet workers · warmed (100 req each)" : "workerlet workers · warmed (coverage unverified)", true, C.workerlet],
    ["workerd", "cold", "workerd cells · initialized", false, "#fda4af"],
    ["workerd", "warm", VERIFIED ? "workerd cells · warmed (100 req each)" : "workerd cells · warmed (coverage unverified)", false, "#fb7185"]
  ];

  var activeKinds = kinds.filter(function (k) {
    return sizes.some(function (z) { return dens[k[0]] && dens[k[0]][k[1] + "@" + z]; });
  });
  if (chartEl && legEl) {
    if (activeKinds.length) {
      legEl.innerHTML = activeKinds.map(function (k) {
        return '<span><i style="background:' + k[4] + '"></i>' + esc(k[2]) + "</span>";
      }).join("");
      chartEl.innerHTML = barChart(
        sizes.map(function (z) { return SZ[z] || z; }),
        activeKinds.map(function (k) {
          return {
            name: k[2], color: k[4], highlight: k[0] === "workerlet" && k[1] === "warm",
            values: sizes.map(function (z) {
              var cell = dens[k[0]] && dens[k[0]][k[1] + "@" + z];
              return cell ? cell.count : null;
            })
          };
        }),
        { aria: "observed pool counts under 2048 MiB budget" }
      );
    } else {
      legEl.innerHTML = "";
      chartEl.innerHTML = "";
    }
  }

  var head = '<table><thead><tr><th scope="col">Worker kind</th>';
  sizes.forEach(function (z) {
    head += '<th scope="col">' + esc(SZ[z]) + "</th>";
  });
  head += "</tr></thead><tbody>";
  var measured = 0;
  kinds.forEach(function (k) {
    var row = '<tr' + (k[3] ? ' class="mine"' : "") + "><td>" +
              '<span class="sw" style="background:' + k[4] + '"></span>' + esc(k[2]) + "</td>";
    sizes.forEach(function (z) {
      var cell = dens[k[0]] && dens[k[0]][k[1] + "@" + z];
      if (cell) {
        measured++;
        row += "<td>" + poolCount(cell) +
               ' <span class="dim">(' + fmt(cell.pssMb, 1) + " MiB)</span>" +
               (cell.limit === "cap" ? ' <span class="dim">cap reached</span>' : "") + "</td>";
      } else {
        row += "<td>—</td>";
      }
    });
    head += row + "</tr>";
  });
  el.innerHTML = measured
    ? head + '</tbody></table><div class="footnote">Service PSS appears in parentheses. ' +
      (VERIFIED ? "Counts at the probe cap are lower bounds. These pools repeat one source bundle."
                : "Historical per-worker coverage and search limits have not been revalidated.") + "</div>"
    : '<p class="footnote">No pool measurements in this record.</p>';
}

function renderMem() {
  var sp = P && P.qps && P.qps.servingPss;
  var spLow = P && P.qps && P.qps.lowLoadPss;
  if (!sp) {
    $("mem-chart").innerHTML = "";
    renderBudget();
    return;
  }
  memStackedChart(sp, "mem-chart", "mem-legend", P.qps.servingPssMb);
  if (spLow) memStackedChart(spLow, "mem-low-chart", "mem-low-legend", P.qps.lowLoadPssMb);
  renderWorkerCost(sp, spLow);
  renderBudget();

  var spc = spLow && spLow.workerlet ? spLow : sp;
  var memParts = [];
  if (spc.workerlet && spc.workerd) {
    var totals = spc === spLow ? P.qps.lowLoadPssMb : P.qps.servingPssMb;
    var ca = memoryTotal(spc, "workerlet", totals);
    var cw = memoryTotal(spc, "workerd", totals);
    memParts.push((spc === spLow ? "After 10 req/s" : "After load") + " the service used <b>" +
      fmt(ca, 1) + " MiB</b> on workerlet and <b>" + fmt(cw, 1) + " MiB</b> on workerd");
  }
  var dc = P.density && P.density.workerlet && P.density.workerlet["warm@10k"];
  var dw = P.density && P.density.workerd && P.density.workerd["warm@10k"];
  if (dc && dw && dc.limit === "budget" && dw.limit === "budget") {
    memParts.push("Warm copies of one 10K app in 2 GiB &middot; <b>" + fmt(dc.count) + "</b> workerlet workers vs <b>" + fmt(dw.count) + "</b> workerd cells");
  }
  $("mem-callout").innerHTML = memParts.length ? memParts.join(" &middot; ") + "." : "";
}

/* ============ 03 Cold Start ============ */
function renderCold() {
  $("cold-pss-window").textContent = VERIFIED
    ? "Settled PSS after the first response and 50 additional requests (MiB). workerlet excludes the C ABI client."
    : "Historical PSS in MiB. The sampling window is unverified.";
  var c = P && P.coldStart;
  var cells = c && c.cells ? c.cells : [];
  if (!cells.length) {
    $("cold-table").innerHTML = '<p class="footnote">No cold-start data.</p>';
    $("cold-callout").innerHTML = "";
    return;
  }
  var by = {};
  cells.forEach(function (x) {
    (by[x.size] = by[x.size] || {})[x.stack] = x;
  });
  var sizes = SIZES.filter(function (z) { return by[z]; });
  var sts = stacksOf(cells);

  var bc1m = by["1m"] && by["1m"]["workerlet-bytecode"];
  var source1m = by["1m"] && by["1m"]["workerlet-source"];
  if (bc1m) {
    $("cold-callout").innerHTML =
      "The <b>1M</b> bundle reached its first response in <b>" + fmt(bc1m.totalMs, 2) +
      " ms</b> from workerlet bytecode" +
      (source1m ? " and <b>" + fmt(source1m.totalMs, 2) + " ms</b> from source" : "") +
      ". Precompilation happens before timing starts.";
  } else {
    $("cold-callout").innerHTML = "";
  }

  $("cold-legend").innerHTML = sts.map(function (s2) {
    return '<span><i style="background:' + (C[s2] || "#888") + '"></i>' +
           esc(NAME[s2] || s2) + "</span>";
  }).join("");

  $("cold-chart").innerHTML = barChart(
    sizes.map(function (z) { return SZ[z]; }),
    sts.map(function (s2) {
      return {
        name: NAME[s2] || s2, color: C[s2] || "#888", highlight: isWorkerletStack(s2),
        values: sizes.map(function (z) { return by[z][s2] ? by[z][s2].totalMs : null; })
      };
    }),
    { aria: "cold start ms by size", suffix: " ms" }
  );
  $("cold-pss-chart").innerHTML = barChart(
    sizes.map(function (z) { return SZ[z]; }),
    sts.map(function (s2) {
      return {
        name: NAME[s2] || s2, color: C[s2] || "#888", highlight: isWorkerletStack(s2),
        values: sizes.map(function (z) { return by[z][s2] ? by[z][s2].pssMb : null; })
      };
    }),
    { aria: "runtime memory by size", suffix: " MiB" }
  );

  var head = '<table><thead><tr><th rowspan="2" scope="col">Runtime</th>';
  sizes.forEach(function (z, i) {
    head += '<th colspan="3" scope="colgroup"' + (i ? ' class="gsep"' : "") + ">" + esc(SZ[z] || z) + "</th>";
  });
  head += '</tr><tr>';
  sizes.forEach(function (z, i) {
    head += '<th scope="col"' + (i ? ' class="gsep"' : "") + '>total ms</th>' +
            '<th scope="col">ready ms</th><th scope="col">PSS MiB</th>';
  });
  head += "</tr></thead><tbody>";
  var body = "";
  sts.forEach(function (s2) {
    var mine = isWorkerletStack(s2);
    body += '<tr' + (mine ? ' class="mine"' : "") + "><td>" +
            '<span class="sw" style="background:' + (C[s2] || "#888") + '"></span>' +
            esc(NAME[s2] || s2) + "</td>";
    sizes.forEach(function (z, i) {
      var x = by[z][s2];
      if (!x) {
        body += "<td" + (i ? ' class="gsep"' : "") + '>—</td><td>—</td><td>—</td>';
        return;
      }
      body += "<td" + (i ? ' class="gsep"' : "") + ">" +
              fmt(x.totalMs, 2) + '</td><td class="dim">' + fmt(x.readyMs, 2) +
              '</td><td class="dim">' + (x.pssMb != null ? fmt(x.pssMb, 1) : "—") + "</td>";
    });
    body += "</tr>";
  });
  $("cold-table").innerHTML = head + body + "</tbody></table>";

  var warms = cells.filter(function (x) { return x.warmMs != null && x.warmMs > 0; });
  if (warms.length) {
    var coldOrigin = P && P.origins && P.origins["cold-start"];
    var exactHttp = !!(coldOrigin && coldOrigin.protocol && coldOrigin.protocol.httpClient === "python-http-exact-v1");
    var per = {};
    warms.forEach(function (x) { (per[x.stack] = per[x.stack] || []).push(x.warmMs); });
    var sts2 = [];
    for (var kk in per) sts2.push(kk);
    var med = function (a) {
      var v = a.slice().sort(function (p, q) { return p - q; });
      return v[Math.floor(v.length / 2)];
    };
    var vals = sts2.map(function (st) { return { st: st, v: med(per[st]) }; });
    vals.sort(function (a, b) { return a.v - b.v; });
    var floors = vals.filter(function (d0) { return !isWorkerletStack(d0.st); }).map(function (d0) { return d0.v; });
    var floor = floors.length ? med(floors) : 5.5;

    var W = 780, rowH = 42, top = 44, right = 148;
    var left = gutterFor(vals.map(function (d0) { return SHORT[d0.st] || d0.st; }));
    var H = top + vals.length * rowH + 6;
    var maximumWarm = vals.reduce(function (maximum, d0) { return Math.max(maximum, d0.v); }, 0);
    var mx = nice(exactHttp ? Math.max(maximumWarm * 1.15, 0.1) : Math.max(floor * 1.15, 1));
    var plot = W - left - right;
    var fx = left + plot * (floor / mx);
    var out = '<svg viewBox="0 0 ' + W + " " + H + '" xmlns="http://www.w3.org/2000/svg" role="img" aria-label="warm request latency by runtime">';
    out += '<style>.g{stroke:' + AX + ';stroke-dasharray:3 5}' +
           '.fl{stroke:#fbbf24;stroke-dasharray:6 5;stroke-width:1.5}' +
           '.ft{fill:#fbbf24;font-size:11.5px;font-weight:600;font-family:"JetBrains Mono",ui-monospace,monospace}' +
           '.t{fill:' + TK + ';font-size:11.5px;font-family:"JetBrains Mono",ui-monospace,monospace}' +
           '.l{fill:' + GL + ';font-size:13px;font-weight:600}.lm{fill:' + BRAND_HI + ';font-size:13px;font-weight:700}' +
           '.v{fill:' + GL + ';font-size:12.5px;font-weight:700;font-family:"JetBrains Mono",ui-monospace,monospace}' +
           '.vm{fill:' + BRAND_HI + ';font-size:12.5px;font-weight:700;font-family:"JetBrains Mono",ui-monospace,monospace}' +
           '.vf{fill:' + TK + ';font-size:12.5px;font-weight:600}</style>';
    for (var g2 = 0; g2 <= 4; g2++) {
      var xx = left + plot * g2 / 4, gv = mx * g2 / 4;
      out += '<line class="g" x1="' + xx + '" y1="' + top + '" x2="' + xx + '" y2="' + (H - 6) + '"/>';
      out += '<text class="t" x="' + xx + '" y="' + (top - 12) + '" text-anchor="middle">' + (gv === 0 ? "0" : fmt(gv, mx < 1 ? 2 : 1)) + "</text>";
    }
    if (!exactHttp) {
      out += '<line class="fl" x1="' + fx + '" y1="' + (top - 4) + '" x2="' + fx + '" y2="' + (H - 6) + '"/>';
      out += '<text class="ft" x="' + (fx + 8) + '" y="' + (top - 12) + '">curl floor \u2248 ' + fmt(floor, 1) + " ms</text>";
    }
    vals.forEach(function (d0, i2) {
      var y0 = top + i2 * rowH;
      var isCap = isWorkerletStack(d0.st);
      var w = Math.max(2, plot * (d0.v / mx));
      out += '<text class="' + (isCap ? "lm" : "l") + '" x="' + (left - 14) + '" y="' + (y0 + rowH / 2 + 5) + '" text-anchor="end">' + esc(SHORT[d0.st] || d0.st) + "</text>";
      out += '<rect x="' + left + '" y="' + (y0 + 10) + '" width="' + w + '" height="' + (rowH - 24) + '" rx="4" fill="' + (C[d0.st] || "#888") + '"><title>' + esc(NAME[d0.st] || d0.st) + ": " + fmt(d0.v, 2) + " ms</title></rect>";
      if (isCap || exactHttp) {
        out += '<text class="' + (isCap ? "vm" : "v") + '" x="' + (left + w + 9) + '" y="' + (y0 + rowH / 2 + 5) + '">' + fmt(d0.v, 2) + " ms</text>";
      } else {
        out += '<text class="vf" x="' + (left + w + 9) + '" y="' + (y0 + rowH / 2 + 5) + '">\u2248 floor (unresolved)</text>';
      }
    });
    out += "</svg>";
    $("warm-chart").innerHTML = out;
    var httpPeers = sts.indexOf("bun-jitless") >= 0
      ? "workerd/Deno/Node/Node (--jitless)/Bun/Bun (--jitless)"
      : sts.indexOf("bun") >= 0
        ? "Node/Node (--jitless)/Bun/workerd"
        : "Node/Deno/workerd";
    $("warm-note").innerHTML = exactHttp ?
      "Warm samples use C-ABI IPC for workerlet and a fresh loopback HTTP connection for " + httpPeers +
      ". Every response is validated. Timings include each client and its transport." :
      "Only workerlet's in-process IPC driver resolves sub-millisecond warm latency. " + httpPeers +
      " requests go through <span class=\"mono\">curl</span>, whose process startup dominates their bars — their true in-process latency is below the amber floor line and not measurable on this lane.";
  }
}

function renderMatchedComparison() {
  var card = $("matched-comparison");
  if (!card) return;
  var perf = STATUS && STATUS.performance;
  var list = (STATUS && STATUS.matchedComparisons) ||
    (perf && perf.matchedComparison ? [perf.matchedComparison] : []);
  var comparison = null;
  if (VERIFIED && P && P.git) {
    for (var i = 0; i < list.length; i++) {
      var runs = list[i] && list[i].runs;
      if (runs && runs[1] && runs[1].commit === P.git.commit) {
        comparison = list[i];
        break;
      }
    }
  }
  var active = !!comparison;
  card.hidden = !active;
  $("matched-table").innerHTML = "";
  $("matched-sub").textContent = "";
  $("matched-note").textContent = "";
  if (!active) return;

  var before = comparison.runs[0], after = comparison.runs[1];
  var protocol = comparison.protocol;
  $("matched-sub").textContent = "Separate comparison · " + comparison.application +
    " · " + protocol.connections + " connections · " + protocol.rounds +
    " rounds per build · " + before.commit.slice(0, 8) + " then " + after.commit.slice(0, 8);
  function result(cell) {
    return "<td>" + fmt(cell.medianQps, 1) +
      '<span class="matched-p95">p95 ' + fmt(cell.p95Ms, 2) + " ms</span></td>";
  }
  var rows = WLS.map(function (key) {
    var a = before.workloads[key], b = after.workloads[key];
    var change = 100 * (b.medianQps / a.medianQps - 1);
    return '<tr><th scope="row">' + esc(WL[key]) + "</th>" + result(a) + result(b) +
      "<td>" + (change > 0 ? "+" : "") + fmt(change, 1) + "%</td></tr>";
  });
  $("matched-table").innerHTML =
    "<table><thead><tr><th>Median req/s</th><th>" + esc(before.version) + "</th><th>" +
    esc(after.version) + "</th><th>Change</th></tr></thead><tbody>" +
    rows.join("") + "</tbody></table>";
  $("matched-note").textContent = "Latency is from the final round. PSS after load changed from " + fmt(before.servingPssMiB, 1) +
    " to " + fmt(after.servingPssMiB, 1) + " MiB. The seven-stack charts use the original sessions. " +
    "Those sessions ran on different days with different Hono versions.";
}

/* ============ WebSocket and SSE stability ============ */
function renderStability() {
  var st = window.WORKERLET_PERF_STABILITY;
  var sec = $("stability");
  if (!st || !sec) return;
  $("stability-source").textContent = "workerlet " + st.version + " at " + st.commit.slice(0, 8) + " on " + st.measuredDateUTC;
  var samplesLink = $("stability-samples-link");
  if (samplesLink && st.version) {
    samplesLink.href = "https://github.com/rowanellis-113/workerlet/blob/main/docs/data/stability-v" +
      String(st.version).replace(/\./g, "") + ".json";
  }
  var s80 = st.streams80k || {};
  var sse = st.sse30m || {};
  var ws = st.websocket || {};
  var wsEcho = ws.longEcho || {};
  var wsConc = ws.concurrent || {};
  var wsChurn = ws.churn || {};
  var wsBp = ws.backpressure || {};
  var echoRuns = ws.echoRepeats[st.version];
  var fmtSignedKiB = function (v) { return (v > 0 ? "+" : "") + v; };
  var kpiEl = $("stability-kpis");
  if (kpiEl) {
    var kpis = [
      {
        label: "Live heap growth",
        badge: s80.totalRuns + " runs",
        val: fmt(s80.maxOpenExcursionBytes),
        unit: "B",
        sub: "20k–80k chunks · control <b>+" + fmt(s80.retainControlDetectedBytes / 1048576, 1) + " MiB</b>"
      },
      {
        label: "SSE memory change",
        badge: "Worker · 1–30 min",
        val: fmtSignedKiB(sse.workerPssDeltaOpen1mTo30mKiB || 0),
        unit: "KiB",
        sub: "<b>" + fmt(sse.totalEvents || 0, 0) + "</b> events · worker " + fmt(sse.workerPssOpen1mKiB) + " → " + fmt(sse.workerPssOpen30mKiB) + "&nbsp;KiB"
      },
      {
        label: "WebSocket echo",
        badge: echoRuns.framesPerSec.length + "-run median",
        val: fmt(echoRuns.medianFramesPerSec, 1),
        unit: "frames/s",
        sub: "First run <b>" + fmt(wsEcho.framesPerSec, 1) + " frames/s</b> · 40k text and 40k binary"
      },
      {
        label: "WebSocket churn",
        badge: wsChurn.totalLifecycles + " connections",
        val: fmt(wsChurn.hostFdDelta),
        unit: "net host FDs",
        sub: "Worker FD change " + fmt(wsChurn.workerFdDelta) + " · " + wsConc.clients +
          " concurrent sockets took host FDs from " + wsConc.hostFdsBefore + " to " +
          wsConc.hostFdsOpenAll + " and back to " + wsConc.hostFdsAfter
      }
    ];
    kpiEl.innerHTML = kpis.map(function (k, idxK) {
      return '<div class="kpi' + (idxK === 0 ? " hero-kpi" : "") + '"><div class="k-top"><div class="k-label">' + esc(k.label) +
        '</div><span class="k-badge">' + esc(k.badge) + '</span></div><div class="k-value">' + esc(k.val) +
        "<small>" + esc(k.unit) + '</small></div><div class="k-sub">' + k.sub + "</div></div>";
    }).join("");
  }

  var isLightTheme = THEME === "light";
  var colHostLine = isLightTheme ? "#4f46e5" : C.deno;
  var colCapLine = isLightTheme ? "#0284c7" : C.workerlet;
  var colRetLine = isLightTheme ? "#e11d48" : C.workerd;

  // Chart 1: 30-minute SSE PSS timeline
  var sseLeg = $("stability-sse-legend");
  var sseChart = $("stability-sse-chart");
  if (sseLeg && sseChart && Array.isArray(sse.timeline) && sse.timeline.length > 2) {
    sseLeg.innerHTML =
      '<span><i style="background:' + colCapLine + '"></i>Worker PSS (MiB)</span>' +
      '<span><i style="background:' + colHostLine + '"></i>Host PSS (MiB)</span>';
    var W = 540, H = 220, ml = 46, mr = 32, mt = 18, mb = 34;
    var pw = W - ml - mr, ph = H - mt - mb;
    // Plot elapsed time while the response is open. The table reports the settled sample.
    var pts = sse.timeline.slice(0, -1);
    var lastOpen = pts[pts.length - 1];
    var minMib = Infinity, maxMib = -Infinity;
    for (var ti = 0; ti < pts.length; ti++) {
      var wm = pts[ti].workerPssKiB / 1024;
      var hm = pts[ti].hostPssKiB / 1024;
      if (wm < minMib) minMib = wm;
      if (hm < minMib) minMib = hm;
      if (wm > maxMib) maxMib = wm;
      if (hm > maxMib) maxMib = hm;
    }
    var yMin = Math.floor(minMib * 10 - 0.5) / 10;
    var yMax = Math.ceil(maxMib * 10 + 0.5) / 10;
    function xAt(seconds) { return ml + (seconds / lastOpen.elapsedSec) * pw; }
    function yAt(mib) { return mt + ph - ((mib - yMin) / (yMax - yMin)) * ph; }
    var grid = "";
    var yTicks = [];
    for (var tv = yMin; tv <= yMax + 0.001; tv += 0.1) yTicks.push(tv);
    yTicks.forEach(function (v) {
      var y = yAt(v);
      grid += '<line x1="' + ml + '" y1="' + y.toFixed(1) + '" x2="' + (W - mr) + '" y2="' + y.toFixed(1) + '" stroke="' + AX + '" stroke-dasharray="3,3"/>';
      grid += '<text x="' + (ml - 8) + '" y="' + (y + 4).toFixed(1) + '" text-anchor="end" fill="' + TK + '" font-size="10" font-family="ui-monospace,monospace">' + v.toFixed(1) + "</text>";
    });
    var wPath = pts.map(function (p, i) { return (i ? "L" : "M") + xAt(p.elapsedSec).toFixed(1) + "," + yAt(p.workerPssKiB / 1024).toFixed(1); }).join(" ");
    var hPath = pts.map(function (p, i) { return (i ? "L" : "M") + xAt(p.elapsedSec).toFixed(1) + "," + yAt(p.hostPssKiB / 1024).toFixed(1); }).join(" ");
    var xTicks = [
      [xAt(0), "idle", "start"],
      [xAt(600), "10m", "middle"],
      [xAt(1200), "20m", "middle"],
      [xAt(lastOpen.elapsedSec), "30m", "end"]
    ];
    var labels = xTicks.map(function (t) {
      return '<text x="' + t[0].toFixed(1) + '" y="' + (H - 10) + '" text-anchor="' + t[2] + '" fill="' + TK + '" font-size="10" font-family="ui-monospace,monospace">' + t[1] + "</text>";
    }).join("");
    var endW = lastOpen.workerPssKiB / 1024;
    var endH = lastOpen.hostPssKiB / 1024;
    var hostLabelDy = endH >= endW ? -6 : 14;
    var workerLabelDy = endW >= endH ? -6 : 14;
    var hostDeltaSse = fmtSignedKiB(sse.hostPssDeltaOpen1mTo30mKiB || 0);
    var workerDeltaSse = fmtSignedKiB(sse.workerPssDeltaOpen1mTo30mKiB || 0);
    sseChart.innerHTML =
      '<svg viewBox="0 0 ' + W + " " + H + '" width="100%" style="display:block">' +
      grid +
      '<path d="' + hPath + '" fill="none" stroke="' + colHostLine + '" stroke-width="2.4" stroke-linejoin="round"/>' +
      '<path d="' + wPath + '" fill="none" stroke="' + colCapLine + '" stroke-width="2.6" stroke-linejoin="round"/>' +
      '<text x="' + (W - mr - 4) + '" y="' + (yAt(endH) + hostLabelDy).toFixed(1) + '" text-anchor="end" fill="' + colHostLine + '" font-size="10" font-weight="600" font-family="ui-monospace,monospace">Host ' + endH.toFixed(2) + " MiB (" + hostDeltaSse + " KiB \u0394)</text>" +
      '<text x="' + (W - mr - 4) + '" y="' + (yAt(endW) + workerLabelDy).toFixed(1) + '" text-anchor="end" fill="' + colCapLine + '" font-size="10" font-weight="600" font-family="ui-monospace,monospace">Worker ' + endW.toFixed(2) + " MiB (" + workerDeltaSse + " KiB \u0394)</text>" +
      labels +
      "</svg>";
  }

  // Chart 2: 80k open-stream heap retention (workerlet pipeThrough-4 & direct vs retain-control)
  var strLeg = $("stability-stream-legend");
  var strChart = $("stability-stream-chart");
  if (strLeg && strChart && Array.isArray(s80.pipelines) && Array.isArray(s80.retainControlSeries)) {
    var pt4 = s80.pipelines[0], dir = s80.pipelines[0];
    for (var pi = 0; pi < s80.pipelines.length; pi++) {
      if (s80.pipelines[pi].mode === "pipeThrough-4") pt4 = s80.pipelines[pi];
      if (s80.pipelines[pi].mode === "direct") dir = s80.pipelines[pi];
    }
    var ret = s80.retainControlSeries;
    var retMib = ((s80.retainControlDetectedBytes || 0) / 1048576).toFixed(1);
    var pt4Ex = pt4 && pt4.maxOpenExcursionBytes != null ? pt4.maxOpenExcursionBytes : 0;
    var dirEx = dir && dir.maxOpenExcursionBytes != null ? dir.maxOpenExcursionBytes : 0;
    strLeg.innerHTML =
      '<span><i style="background:' + colCapLine + '"></i>4 transforms (' + pt4Ex + ' B \u0394)</span>' +
      '<span><i style="background:' + C.fastapi + '"></i>Direct (' + dirEx + ' B \u0394)</span>' +
      '<span><i style="background:' + colRetLine + '"></i>Control (+' + retMib + ' MiB)</span>';
    var W2 = 540, H2 = 220, ml2 = 46, mr2 = 32, mt2 = 18, mb2 = 34;
    var pw2 = W2 - ml2 - mr2, ph2 = H2 - mt2 - mb2;
    var yMax2 = 48.0;
    var nPts = ret.length;
    function x2(i) { return ml2 + (i / (nPts - 1)) * pw2; }
    function y2(mb) { return mt2 + ph2 - (mb / yMax2) * ph2; }
    var grid2 = "";
    [0, 15, 30, 45].forEach(function (v) {
      var y = y2(v);
      grid2 += '<line x1="' + ml2 + '" y1="' + y.toFixed(1) + '" x2="' + (W2 - mr2) + '" y2="' + y.toFixed(1) + '" stroke="' + AX + '" stroke-dasharray="3,3"/>';
      grid2 += '<text x="' + (ml2 - 8) + '" y="' + (y + 4).toFixed(1) + '" text-anchor="end" fill="' + TK + '" font-size="10" font-family="ui-monospace,monospace">' + v + "M</text>";
    });
    function lineFor(arr) {
      return arr.map(function (p, i) { return (i ? "L" : "M") + x2(i).toFixed(1) + "," + y2(p.memoryUsedSize / 1048576).toFixed(1); }).join(" ");
    }
    var xNames = ["idle", "0", "20k", "40k", "60k", "80k", "closed"];
    var labels2 = xNames.map(function (lbl, i) {
      var anc = i === 0 ? "start" : (i === xNames.length - 1 ? "end" : "middle");
      var xPos = i === xNames.length - 1 ? (W2 - 6) : x2(i);
      return '<text x="' + xPos.toFixed(1) + '" y="' + (H2 - 10) + '" text-anchor="' + anc + '" fill="' + TK + '" font-size="10" font-family="ui-monospace,monospace">' + lbl + "</text>";
    }).join("");
    var retPeakMib = (ret[5].memoryUsedSize / 1048576).toFixed(1);
    var pt4PeakMib = (pt4.heapSeries[5].memoryUsedSize / 1048576).toFixed(2);
    strChart.innerHTML =
      '<svg viewBox="0 0 ' + W2 + " " + H2 + '" width="100%" style="display:block">' +
      grid2 +
      '<path d="' + lineFor(ret) + '" fill="none" stroke="' + colRetLine + '" stroke-width="2.2" stroke-dasharray="5,3" stroke-linejoin="round"/>' +
      '<path d="' + lineFor(dir.heapSeries || []) + '" fill="none" stroke="' + C.fastapi + '" stroke-width="2.2" stroke-linejoin="round"/>' +
      '<path d="' + lineFor(pt4.heapSeries || []) + '" fill="none" stroke="' + colCapLine + '" stroke-width="2.6" stroke-linejoin="round"/>' +
      '<circle cx="' + x2(5).toFixed(1) + '" cy="' + y2(ret[5].memoryUsedSize / 1048576).toFixed(1) + '" r="3.5" fill="' + colRetLine + '"/>' +
      '<text x="' + (x2(5) - 6).toFixed(1) + '" y="' + (y2(ret[5].memoryUsedSize / 1048576) - 6).toFixed(1) + '" text-anchor="end" fill="' + colRetLine + '" font-size="10" font-weight="600" font-family="ui-monospace,monospace">' + retPeakMib + " MiB retained</text>" +
      '<text x="' + (x2(5) - 6).toFixed(1) + '" y="' + (y2((pt4.heapSeries[5].memoryUsedSize) / 1048576) - 8).toFixed(1) + '" text-anchor="end" fill="' + colCapLine + '" font-size="10" font-weight="600" font-family="ui-monospace,monospace">4 transforms · ' + pt4PeakMib + " MiB</text>" +
      labels2 +
      "</svg>";
  }

  var tblEl = $("stability-table");
  if (tblEl) {
    var sseWDelta = sse.workerPssDeltaOpen1mTo30mKiB || 0;
    var sseHDelta = sse.hostPssDeltaOpen1mTo30mKiB || 0;
    var wsEchoDelta = wsEcho.workerPssDelta40kTo80kKiB || 0;
    var wsChurnPssDelta = wsChurn.hostPssDeltaKiB;
    var sseDeltaStr = "Worker " + fmtSignedKiB(sseWDelta) + " KiB · Host " + fmtSignedKiB(sseHDelta) + " KiB";
    var wsSamples = wsEcho.samples;
    var wsOpenFds = wsSamples[wsSamples.length - 2].hostFds;
    var wsSettled = wsSamples[wsSamples.length - 1];
    var minimum = Math.min.apply(null, s80.pipelines.map(function (pipe) { return pipe.minSettledDeltaBytes; }));
    var maximum = Math.max.apply(null, s80.pipelines.map(function (pipe) { return pipe.maxSettledDeltaBytes; }));
    var rows = [
      ["Web Streams", s80.totalRuns + " runs of " + fmt(s80.chunksPerRun) + " chunks",
        "Live heap grew by " + fmt(s80.maxOpenExcursionBytes) + " B from 20k to 80k chunks. After close it was " + fmt(minimum) + " to " + fmt(maximum) + " bytes above baseline."],
      ["SSE delivery", "Local and managed Hosts",
        "Delivered " + fmt(st.sseGated.local.received) + " local and " + fmt(st.sseGated.managed.received) + " managed chunks on one worker per run."],
      ["30-Min Managed SSE Soak", fmt(sse.totalEvents) + " events on one worker",
        "PSS from minute 1 to 30 · " + sseDeltaStr + ". After close · worker " + fmt(sse.workerPssSettledKiB) + " KiB · Host " + fmt(sse.hostPssSettledKiB) + " KiB."],
      ["80k WebSocket Duplex Echo", "First run · " + fmt(wsEcho.framesPerSec, 1) + " frames/s",
        "Worker PSS changed by " + fmtSignedKiB(wsEchoDelta) + " KiB from 40k to 80k frames and settled at " + fmt(wsSettled.workerPssKiB) + " KiB. Host FDs fell from " + wsOpenFds + " to " + wsSettled.hostFds + "."],
      ["Echo repeats", echoRuns.framesPerSec.map(function (v) { return fmt(v, 1); }).join(" / ") + " frames/s",
        "Median " + fmt(echoRuns.medianFramesPerSec, 1) + " frames/s including setup, close and a 300 ms wait."],
      ["Concurrent WebSockets", wsConc.clients + " connections × " + wsConc.framesPerClient + " frames",
        "Worker PSS reached " + fmt(wsConc.workerPssOpenAllKiB) + " KiB with all sockets open. Host FDs " + wsConc.hostFdsBefore + " → " + wsConc.hostFdsOpenAll + " → " + wsConc.hostFdsAfter + "."],
      ["WebSocket churn", wsChurn.cleanClose + " clean closes and " + wsChurn.abortiveRst + " resets",
        "Host PSS changed by " + fmtSignedKiB(wsChurnPssDelta) + " KiB. Net FD change was " + wsChurn.hostFdDelta + " for the Host and " + wsChurn.workerFdDelta + " for the worker."],
      ["Paused reader", fmt(wsBp.totalFrames) + " messages of " + (wsBp.frameSizeBytes / 1024) + " KiB",
        "The producer paused after " + fmt(wsBp.stalledProduced) + " messages. The reader resumed and received " + fmt(wsBp.received) + " in total."]
    ];
    tblEl.innerHTML =
      '<table><thead><tr><th>Scenario</th><th>Workload</th><th>Result</th></tr></thead><tbody>' +
      rows.map(function (r) {
        return "<tr><td><b>" + esc(r[0]) + "</b></td><td>" + esc(r[1]) + "</td><td>" + esc(r[2]) + "</td></tr>";
      }).join("") +
      "</tbody></table>";
  }

  var noteEl = $("stability-note");
  if (noteEl) {
    noteEl.innerHTML =
      "Measured on " + esc(st.machine || "") + " (" + esc(st.version || "") + " commit <span class=\"mono\">" +
      esc((st.commit || "").slice(0, 7)) + "</span>, " + esc(st.measuredDateUTC || "") +
      "). Host SHA-256 <span class=\"mono\">" + esc((ws.hostSha256 || "").slice(0, 12)) +
      "</span> · Worker SHA-256 <span class=\"mono\">" + esc((ws.workerSha256 || "").slice(0, 12)) +
      "</span>. The SSE test used " + esc(sse.appSchema || "workerlet/app-v4") + ", a " + fmt(sse.requestTimeoutSeconds) +
      " s timeout and a " + fmt(sse.preEofHoldSeconds) + " s hold before closing.";
  }
}

/* ============ 04 Methodology & Provenance ============ */
function renderMethod() {
  var m = (P && P.machine) || {};
  var ev = (P && P.evidence) || {};
  var n = 0;
  for (var k in ev) n++;
  var links = "";
  var pointBundles = [];
  if (VERIFIED && ARCHIVES && Array.isArray(ARCHIVES.bundles)) {
    var pointPrefixes = (P && P.verification && P.verification.archives)
      ? Object.keys(P.verification.archives).map(function (lane) { return P.verification.archives[lane]; })
      : [];
    if (pointPrefixes.length) {
      pointBundles = ARCHIVES.bundles.filter(function (b) { return pointPrefixes.indexOf(b.prefix) >= 0; });
    } else if (P && P.git && ARCHIVES.measurementCommit === P.git.commit) {
      pointBundles = ARCHIVES.bundles;
    }
  }
  var packed = pointBundles.length > 0;
  if (packed) {
    pointBundles.forEach(function (bundle) {
      links += "<li><b>" + esc(bundle.lane) + "</b> · " + fmt(bundle.files) + " original files · " +
        fmt(bundle.uncompressedBytes / 1048576, 1) + " MiB restored" +
        '<a class="archive-download" href="' + esc(bundle.url) + '" rel="noopener" title="' +
        esc(bundle.asset || bundle.url) + '">Download ' + esc(bundle.lane) +
        " (" + fmt(bundle.bytes / 1048576, 1) + " MiB · " + esc(bundle.release || "") + ")</a>" +
        '<span class="digest">SHA-256: ' + esc(bundle.sha256) + "</span></li>";
    });
  } else if (VERIFIED) {
    Object.keys(ev).sort().forEach(function (name) {
      if (name.indexOf("bench/results/") !== 0 || /(^|\/)\.\.(\/|$)/.test(name)) return;
      var href = name.split("/").map(function (part) { return encodeURIComponent(part); }).join("/");
      links += '<li><a href="evidence/' + esc(href) + '">' + esc(name) +
        '</a> <span class="digest">' + esc(ev[name]) + "</span></li>";
    });
  }
  var fpRows = [
    ["CPU", m.cpu],
    ["Kernel", m.uname],
    ["Logical CPUs", m.nproc],
    ["Test CPU set", P.origins && P.origins["cold-start"] && P.origins["cold-start"].protocol.sutCpuSet],
    ["Node.js", m.node]
  ];
  if (m.bun) fpRows.push(["Bun", m.bun]);
  fpRows.push(["workerd", m.workerd_version]);
  if (m.deno) fpRows.push(["Deno", m.deno]);
  if (m.php_fpm) fpRows.push(["PHP", m.php_fpm]);
  if (m.nginx) fpRows.push(["nginx", m.nginx]);
  if (m.python_pkgs || m.python) fpRows.push(["Python", m.python_pkgs ? String(m.python_pkgs) : (m.python || "")]);
  fpRows.push(["workerlet", P && P.git ? String(P.git.tag || P.git.commit || "") : ""]);
  var perf = STATUS && STATUS.performance;
  if (VERIFIED && perf && P.git.commit === perf.sourceCommit) {
    var appVersion = (perf.matchedComparison && perf.matchedComparison.application) || "Hono 5.0.5";
    fpRows.push(["Application", appVersion]);
    fpRows.push(["workerlet build", perf.build.type + (perf.build.lto ? " with LTO" : "") +
      (perf.build.debugger ? ", debugger on" : ", debugger off")]);
    fpRows.push(["workerlet source sizes", SIZES.map(function (size) {
      return SZ[size] + " · " + fmt(perf.sourceBytes[size]) + " B";
    }).join(" / ")]);
    fpRows.push(["Checked responses", fmt(perf.servingResponsesChecked)]);
  }
  var fp = fpRows.map(function (r) {
    var v = r[1] || "—";
    if (v === "absent" || v === "n/a") v = "not measured";
    return "<dt>" + esc(r[0]) + '</dt><dd title="' + esc(v) + '">' + esc(v) + "</dd>";
  }).join("");

  var contractName = P && P.verification && P.verification.contract;
  var isPureJs = contractName === "capsid-perf-lane-v2" || contractName === "capsid-perf-lane-v3" || (contractName === "capsid-perf-lane-v4" || contractName === "workerlet-perf-lane-v5");
  var memDesc = (contractName === "capsid-perf-lane-v3" || (contractName === "capsid-perf-lane-v4" || contractName === "workerlet-perf-lane-v5"))
    ? "PSS from smaps_rollup, summed recursively over each stack's pinned process tree (workerlet host/worker, workerd, deno, node --jitless, bun --jitless, node, bun). workerd runs untuned self-hosted V8 defaults, not a tuned production limit."
    : isPureJs
      ? "PSS from smaps_rollup, summed recursively over each stack's pinned process tree (workerlet host/worker, node, node --jitless, bun, workerd). workerd runs untuned self-hosted V8 defaults, not a tuned production limit."
      : "PSS from smaps_rollup, decomposed per process (host/worker, nginx/php-fpm, python master/worker). workerd runs an untuned V8 whose heap grows under sustained load with no return observed within the sampling windows — its bar is the self-hosted default, not a tuned production limit.";

  $("method-card").innerHTML =
    '<div class="method-grid">' +
      "<div>" +
        '<div class="m-sub">Protocol</div>' +
        '<ol class="proto">' +
          "<li><b>Throughput</b>frozen repository load generator, closed loop, 64 connections / 64 in-flight, five rounds with 5 s of warmup and 15 s of measurement each. Every round checks response bytes.</li>" +
          "<li><b>Cold start</b>Median time to the first validated response over five launches after one discarded run. workerlet uses the C ABI. Other runtimes use HTTP.</li>" +
          "<li><b>Memory</b>" + memDesc +
          (VERIFIED ? " Trickle and load use separate services. We measure settled PSS after traffic stops." : "") + "</li>" +
          (P.density && VERIFIED ? "<li><b>Single-app pools</b>We check settled service PSS after 1 or 100 requests per copy. The independent app chart uses a separate run.</li>" : "") +
        "</ol>" +
      "</div>" +
      "<div>" +
        '<div class="m-sub">Lane fingerprint</div>' +
        '<dl class="fp">' + fp + "</dl>" +
      "</div>" +
    "</div>" +
    (VERIFIED ? '<div class="footnote" style="margin-top:20px">Evidence for this point: ' + n +
      ' archived files rehashed before staging. Binary identities are recorded in each lane manifest.</div>' +
      (packed ? '<p class="footnote">Restore the bundles in a new directory to replay the checks. ' +
        '<a href="evidence-index.json">Full original file/digest index</a> · <a href="archive-index.json">Archive bundle index</a> · ' +
        '<a href="https://github.com/rowanellis-113/workerlet/blob/main/perf-site/README.md">Replay instructions</a></p>' +
        '<p class="footnote">Run the three standard lanes locally with <span class="mono">docker run --rm --privileged --cgroupns=private ghcr.io/rowanellis-113/workerlet-bench:' + esc(SITE_TAG) + ' --lanes all --full</span> or <span class="mono">python3 bench/bench.py --bootstrap-all --lanes all --full</span>. <a href="#economics">Independent apps</a> use a separate command.</p>' : "") +
      '<details style="margin-top:12px"><summary>Archive downloads and SHA-256</summary>' +
      '<ul class="archive-list">' + links + "</ul></details>" :
      '<div class="footnote" style="margin-top:20px">Historical observation: the current provenance and ' +
      'archive checks have not passed. Historical digest labels in data.js are not verified archive links.</div>');
}

/* ============ Boot ============ */
function selectPoint(index) {
  P = PTS[index] || null;
  VERIFIED = isVerified(P);
  renderReleaseContext();
  RADAR_MODE = "auto";
  FRONTIER_WL = "matrix-json-1k";
  QPS_TIER_MODE = "auto";
  renderHero();
  renderOverview();
  renderQps();
  renderMatchedComparison();
  renderMem();
  renderCold();
  renderStability();
  renderMethod();
}
function bindSiteReleaseVersion() {
  var img = "ghcr.io/rowanellis-113/workerlet:" + SITE_TAG;
  var benchImg = "ghcr.io/rowanellis-113/workerlet-bench:" + SITE_TAG;
  var el;

  el = $("hero-download-link");
  if (el) {
    el.href = SITE_REL_URL;
    el.textContent = "Download " + SITE_TAG;
  }
  el = $("hero-notes-link");
  if (el) {
    el.href = SITE_TAG === "latest"
      ? "https://github.com/rowanellis-113/workerlet/releases"
      : "https://github.com/rowanellis-113/workerlet/blob/main/release-notes/" + SITE_TAG + ".md";
    el.textContent = "What\u2019s new in " + SITE_TAG + " \u2192";
  }
  el = $("node-sdk-link");
  if (el) {
    el.href = SITE_REL_URL;
    el.textContent = SITE_TAG + " SDK";
  }
  el = $("node-sdk-version");
  if (el) el.textContent = SITE_VER;
  el = $("node-compat-version");
  if (el) el.textContent = SITE_TAG;

  el = $("qs-img-pull");
  if (el) el.textContent = img;
  el = $("qs-img-ver");
  if (el) el.textContent = img;
  el = $("qs-img-run");
  if (el) el.textContent = img;
  el = $("qs-img-bc");
  if (el) el.textContent = img;
  el = $("qs-img-bench");
  if (el) el.textContent = benchImg;
  el = $("qs-img-bench-win");
  if (el) el.textContent = benchImg;

  el = $("overview-default-build");
  if (el) {
    var defaultBuild = (STATUS && STATUS.performance && STATUS.performance.archiveReleaseLabel) ||
      (PTS[POINT_INDEX] && ("v" + String(PTS[POINT_INDEX].version).replace(/^v/, "")));
    if (defaultBuild) el.textContent = defaultBuild;
  }
}

applyTheme(readSavedTheme(), false);
bindSiteReleaseVersion();
initInteractiveChrome();
renderRecordSelector();
selectPoint(POINT_INDEX);
renderAppDensity();
$("app-density-phase").onchange = renderAppDensity;
if (window.ResizeObserver) new ResizeObserver(renderAppDensity).observe($("app-density-chart"));
