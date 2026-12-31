#!/usr/bin/env python3
"""Derive reader-facing status from committed source locks and captured evidence.

Does not contact GitHub, run a benchmark, qualify binaries, or change historical
records. Refresh release-status.json through a separately reviewed read-only
capture before regenerating. --check is the CI/read-only consistency mode.
"""

import argparse
import hashlib
import importlib.util
import json
import re
import subprocess
import sys
from pathlib import Path


def load(path):
    return json.loads(path.read_text(encoding="utf-8"))


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def compute_checkout_changes(root, base_commit):
    source_paths = [
        "src",
        "include",
        "js",
        "patches",
        "cmake",
        "CMakeLists.txt",
        "vendor",
        "tools/workerlet-compile.cc",
        "tools/bytecode_publish.h",
    ]
    probe = subprocess.run(
        ["git", "-C", str(root), "cat-file", "-e", f"{base_commit}^{{commit}}"],
        check=False,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    assert probe.returncode == 0, (
        f"published baseline commit {base_commit} is missing locally; fetch with fetch-tags: true"
    )
    diff_out = subprocess.check_output(
        [
            "git",
            "-C",
            str(root),
            "diff",
            "--name-only",
            "-z",
            base_commit,
            "HEAD",
            "--",
            *source_paths,
        ]
    ).decode("utf-8")
    build_changes = []
    runtime_changes = []
    vendor_changes = []
    for name in sorted({p for p in diff_out.split("\0") if p}):
        if name.startswith(("patches/", "vendor/")):
            vendor_changes.append(name)
        elif name == "CMakeLists.txt" or name.startswith("cmake/"):
            build_changes.append(name)
        else:
            runtime_changes.append(name)
    return {
        "baseCommit": base_commit,
        "build": build_changes,
        "runtime": runtime_changes,
        "vendor": vendor_changes,
    }


def derive(root):
    release = load(root / "docs/data/release-status.json")
    published = (
        release["prerelease"] if release.get("prerelease") is not None else release["stable"]
    )
    github_latest = release["githubLatest"]
    publication_path = published["publicationEvidence"]
    publication = load(root / publication_path)
    wpt = load(root / "tests/wpt/manifest.json")
    reference = load(root / "tests/wpt/workerd-default-profile-v2.json")
    capability = load(root / "docs/data/capability-manifest.json")
    baseline = load(root / "docs/data/txiki-upgrade-baseline.json")
    review_path = "docs/data/performance-review-v073.json"
    review = load(root / review_path)
    measured_source = load(root / review["measuredSourceManifest"])
    header = (root / "include/workerlet/runtime.h").read_text(encoding="utf-8")
    protocol = (root / "src/common/protocol.h").read_text(encoding="utf-8")
    cmake = (root / "CMakeLists.txt").read_text(encoding="utf-8")
    version = re.search(r"\bVERSION\s+([0-9]+\.[0-9]+\.[0-9]+)", cmake)[1]
    abi = int(re.search(r"#define WORKERLET_ABI_VERSION\s+(\d+)", header)[1])
    wire = int(re.search(r"\bkVersion\s*=\s*(\d+)", protocol)[1])
    assert release["readOnly"] is True and release["noReleaseOrTagMutation"] is True
    assert publication["published"] and publication["allRequiredCiGatesAndNativePackagesPassed"]
    assert publication["productCheckout"] == published["sourceCommit"]
    assert publication["productTree"] == published["sourceTree"]
    for key in ("tag", "releaseId", "draft", "prerelease", "githubLatest", "assets"):
        assert publication[key] == published[key], (
            f"release capture differs from verified publication: {key}"
        )
    assert published["draft"] is False and len(published["assets"]) == 23
    assert published["githubLatest"] == (github_latest["tag"] == published["tag"])
    assert not (published["prerelease"] and published["githubLatest"])
    assert abi == 8 and wire == 4
    assert re.fullmatch(r"\d+\.\d+\.\d+", version)
    checkout_changes = compute_checkout_changes(root, publication["productCheckout"])
    sys.path.insert(0, str(root / "bench"))
    spec = importlib.util.spec_from_file_location(
        "documentation_perf_collector", root / "bench/collect-perf-point.py"
    )
    collector = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(collector)
    history = collector.load_existing(root / "perf-site/data.js")
    points = [p for p in history["points"] if p.get("verification", {}).get("status") == "verified"]
    assert points, "no validated measurement point to describe"
    point = max(points, key=lambda p: (p["date"], p["version"]))
    assert (
        review["wholeLocalSessionAccepted"] and review["productCheckout"] == point["git"]["commit"]
    )
    assert review["session"] == point["verification"]["session"]
    assert review["sourceTag"] == point["git"]["tag"] == measured_source["sourceTag"]
    assert measured_source["sourceCommit"] == point["git"]["commit"]
    assert measured_source["sourceTree"] == review["productTree"]
    assert measured_source["checkoutClean"] is True
    assert measured_source["gitEntries"] == review["measuredSourceFilesVerified"]
    assert review["pointVersion"] == point["version"] and review["pointRelease"] == point["release"]
    assert review["evidenceFiles"] == len(point["evidence"])
    assert review["measurementBuild"] == "local-rebuild"
    assert set(review["lanes"]) == set(point["verification"]["archives"])
    for lane, receipt in review["lanes"].items():
        prefix = point["verification"]["archives"][lane] + "/"
        assert receipt["passed"] and receipt["evidenceFiles"] == sum(
            path.startswith(prefix) for path in point["evidence"]
        )

    def validate_matched_comparison(comp, candidate_point):
        assert comp["profile"] == "observation" and not comp["publicationEligible"]
        serving = candidate_point["origins"]["qps"]
        assert comp["protocol"] == serving["protocol"]
        assert comp["bundleSHA256"] == serving["fixtures"]["qps-worker.mjs"]["sha256"]
        binaries = serving["observedBinarySHA256"]
        assert comp["loadgenSHA256"] == binaries["loadgen"]
        earlier, candidate = comp["runs"]
        bin_keys = (
            ("workerlet", "workerlet-core", "loadgen")
            if "workerlet" in binaries
            else ("capsid-host", "capsid-worker", "loadgen")
        )
        assert candidate["observedBinarySHA256"] == {name: binaries[name] for name in bin_keys}
        assert candidate["commit"] == candidate_point["git"]["commit"]
        assert candidate["version"] == candidate_point["version"]
        assert any(
            p["git"]["commit"] == earlier["commit"] and p["version"] == earlier["version"]
            for p in points
        )
        cand_stack = (
            "workerlet" if "workerlet" in candidate_point["qps"]["lowLoadPssMb"] else "capsid"
        )
        workloads = {
            cell["workload"]
            for cell in candidate_point["qps"]["cells"]
            if cell["stack"] == cand_stack
        }
        for run in comp["runs"]:
            assert run["observedBinarySHA256"]["loadgen"] == comp["loadgenSHA256"]
            assert set(run["workloads"]) == workloads
            for cell in run["workloads"].values():
                rounds = sorted(cell["qpsByRound"])
                assert len(rounds) == comp["protocol"]["rounds"] == 5
                assert round(rounds[2], 1) == cell["medianQps"]

    comparison = review.get("matchedComparison")
    if comparison is not None:
        validate_matched_comparison(comparison, point)
    v070_review = load(root / "docs/data/performance-review-v070.json")
    v070_point = next(
        (
            p
            for p in points
            if p["git"]["commit"] == v070_review["productCheckout"]
            and p["version"] == v070_review["pointVersion"]
        ),
        None,
    )
    assert v070_point is not None, "historical v0.7.0 verified point missing"
    validate_matched_comparison(v070_review["matchedComparison"], v070_point)
    matched_comparisons = [v070_review["matchedComparison"]]
    if comparison is not None and comparison not in matched_comparisons:
        matched_comparisons.append(comparison)
    stack_key = "workerlet"
    assert review["publishedReleaseAssetsMeasured"] is False
    matches_published_source = (
        point["git"]["commit"] == published["sourceCommit"]
        and point["git"]["tag"] == published["tag"]
        and measured_source["sourceTree"] == published["sourceTree"]
    )
    assert reference["wpt"]["commit"] == wpt["commit"]
    conflicts = [
        {"path": row["path"], "subtests": row["total"], "recordedConflicts": len(row["failures"])}
        for row in reference["conflicts"]
    ]
    runtime = {
        "sourceCommit": publication["productCheckout"],
        "sourceTree": publication["productTree"],
        "version": version,
        "publicAbi": abi,
        "defaultWireVersion": wire,
        "negotiatedWireVersion": 4,
        "txiki": baseline["vendor"],
        "quickjsCommit": baseline["quickjs"]["commit"],
        "userModules": capability["modules"]["built_and_available"],
        "capabilityPolicyVersion": capability["policy_version"],
        "appPidLimitFieldEnforced": False,
    }
    qps = {
        cell["workload"]: cell["qps"]
        for cell in point["qps"]["cells"]
        if cell["stack"] == stack_key
    }
    status = {
        "schema": 1,
        "asOfUTC": release["observedAtUTC"],
        "developmentBranch": release["developmentBranch"],
        "stable": release["stable"],
        "githubLatest": github_latest,
        "prerelease": release.get("prerelease"),
        "runtime": runtime,
        "qualification": {
            "sourceCommit": publication["productCheckout"],
            "sourceFiles": publication["sourceFileCount"],
            "allRequiredCiGatesAndNativePackagesPassed": publication[
                "allRequiredCiGatesAndNativePackagesPassed"
            ],
            "sourceQualificationRuns": publication["sourceQualificationRuns"],
            "ordinarySuitePassed": publication["ordinarySuitePassed"],
            "standardsConformanceClaimed": publication["standardsConformanceClaimed"],
            "evidence": publication_path,
        },
        "conformance": {
            "profile": wpt["profile"],
            "wptCommit": wpt["commit"],
            "executedFiles": len(wpt["executedProfile"]),
            "referenceProfile": reference["id"],
            "rawFailingFiles": conflicts,
            "standardsConformanceClaimed": False,
        },
        "performance": {
            "date": point["date"],
            "sourceCommit": point["git"]["commit"],
            "sourceTree": review["productTree"],
            "sourceTag": point["git"]["tag"],
            "archiveReleaseLabel": point["release"],
            "displayLabel": f"{point['release']} local rebuild · {point['git']['commit'][:7]}",
            "measurementBuild": review["measurementBuild"],
            "matchesPublishedReleaseSource": matches_published_source,
            "representsPublishedRelease": review["publishedReleaseAssetsMeasured"],
            "publishedReleasePerformanceMeasured": review["publishedReleaseAssetsMeasured"]
            and matches_published_source,
            "session": point["verification"]["session"],
            "machine": point["machine"],
            "cpuSet": point["origins"]["cold-start"]["protocol"]["sutCpuSet"],
            "physicalHostExclusivityClaimed": not review[
                "physicalWindowsHostExclusivityNotClaimed"
            ],
            "contract": point["verification"]["contract"],
            "evidenceFiles": len(point["evidence"]),
            "qps": qps,
            "lowLoadPssMiB": point["qps"]["lowLoadPssMb"][stack_key],
            "servingPssMiB": point["qps"]["servingPssMb"][stack_key],
            "density": point["density"][stack_key],
            "independentReview": review_path,
            "servingResponsesChecked": review["servingResponsesChecked"],
            "matchedComparison": comparison,
            "sourceBytes": review["sourceBytes"],
            "build": review["build"],
            "measuredSourceManifest": review["measuredSourceManifest"],
        },
        "matchedComparisons": matched_comparisons,
        "historicalPerformancePoints": [
            {
                "version": p["version"],
                "release": p.get("release"),
                "date": p["date"],
                "status": p.get("verification", {}).get(
                    "status", "unverified-historical-observation"
                ),
            }
            for p in history["points"]
            if p is not point
        ],
    }
    return status, point, points, checkout_changes


def application_density(root, run, point):
    """Keep this fixed-count observation outside the release-lane archive."""
    from app_density_report import summarize, trial_name
    from app_density_workload import STACKS, WARM, duration, trials

    path = root / "docs/data/app-density-v073.json"
    if run is not None:
        subprocess.run(
            [sys.executable, "-B", str(root / "bench/app-density.py"), "--verify", str(run)],
            check=True,
        )
        manifest = load(run / "manifest.json")
        summary = load(run / "summary.json")
        if manifest["smoke"] or manifest["publicationEligible"]:
            raise ValueError("App density charts require a full independent application run")
        snapshot = {
            "version": point["version"],
            "commit": point["git"]["commit"],
            "protocol": manifest["protocol"],
            "publicationEligible": False,
            "manifestSHA256": summary["manifestSHA256"],
            "inputs": {
                name: manifest[name]
                for name in (
                    "startedUTC",
                    "system",
                    "seconds",
                    "serviceCPUs",
                    "clientCPUs",
                    "workerd",
                    "esbuild",
                    "binarySHA256",
                    "routerSHA256",
                )
            },
            "trials": summary["trials"],
        }
    else:
        snapshot = load(path)

    assert snapshot["version"] == point["version"] and snapshot["commit"] == point["git"]["commit"]
    assert (
        snapshot["protocol"] == "independent-apps-v1" and snapshot["publicationEligible"] is False
    )
    inputs = snapshot["inputs"]
    origin = point["origins"]["density"]
    if inputs["binarySHA256"] != origin["observedBinarySHA256"]:
        raise ValueError("App density binaries differ from the verified release density run")
    assert inputs["seconds"] == duration(False)
    if inputs["serviceCPUs"] != [0, 1, 2, 3] or inputs["clientCPUs"] != [4, 5, 6, 7]:
        raise ValueError("The v0.7.0 charts use CPUs 0–3 for service and 4–7 for traffic")
    rows = snapshot["trials"]
    for row, key in zip(rows, trials(False, stacks=STACKS), strict=True):
        count, number, _, stack = key
        assert row["trial"] == trial_name(*key)
        assert (row["apps"], row["round"], row["stack"]) == (count, number, stack)
        assert row["scheduled"] == count * inputs["seconds"]
        assert row["responses"] == count * (WARM + 1) + row["scheduled"]
        assert re.fullmatch("[0-9a-f]{64}", row["sha256"])
        assert 0 < row["activeMiB"] <= row["highestSampleMiB"]
    results = summarize(rows, False)
    assert results["modelBudgetMiB"] == origin["protocol"]["budgetMb"]

    # Export rounded display data so the site is stable across Python builds.
    def display(value):
        if isinstance(value, dict):
            return {k: display(v) for k, v in value.items()}
        if isinstance(value, list):
            return [display(v) for v in value]
        return round(value, 6) if isinstance(value, float) else value

    site = display(
        {
            "version": snapshot["version"],
            "commit": snapshot["commit"],
            "date": inputs["startedUTC"][:10],
            "seconds": inputs["seconds"],
            "budgetMiB": results["modelBudgetMiB"],
            "observed": results["observed"],
            "fits": results["linearEstimate"],
        }
    )
    return {
        path: json.dumps(snapshot, indent=2, sort_keys=True) + "\n",
        root / "perf-site/app-density.js": (
            "// Generated from docs/data/app-density-v073.json. Fixed-count observation only.\n"
            "window.WORKERLET_APP_DENSITY = " + json.dumps(site, indent=2, sort_keys=True) + ";\n"
        ),
    }


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--repo", type=Path, default=Path(__file__).resolve().parent.parent)
    ap.add_argument("--check", action="store_true")
    ap.add_argument(
        "--app-density",
        type=Path,
        metavar="DIR",
        help="Replay a full independent application run and refresh its snapshot",
    )
    args = ap.parse_args()
    root = args.repo.resolve()
    status, point, points, checkout_changes = derive(root)
    encoded = json.dumps(status, indent=2, sort_keys=True, ensure_ascii=False) + "\n"
    archive_index = load(root / "perf-site/archive-index.json")
    assert archive_index["measurementCommit"] == status["performance"]["sourceCommit"]
    assert archive_index["session"] == status["performance"]["session"]

    def validate_stability_record(stab):
        stab_point = next(
            (
                p
                for p in points
                if p["git"]["commit"] == stab["commit"] and p["version"] == stab["version"]
            ),
            None,
        )
        assert stab_point is not None, "stability record must match a verified performance point"
        binaries = stab_point["origins"]["qps"]["observedBinarySHA256"]
        worker_bin_key = "workerlet-core" if "workerlet-core" in binaries else "capsid-worker"
        host_bin_key = "workerlet" if "workerlet" in binaries else "capsid-host"
        for scenario in ("websocket", "sse30m", "streams80k"):
            assert stab[scenario]["workerSha256"] == binaries[worker_bin_key]
        for scenario in ("websocket", "sse30m"):
            assert stab[scenario]["hostSha256"] == binaries[host_bin_key]
        echo = stab["websocket"]["echoRepeats"][stab["version"]]
        assert len(echo["framesPerSec"]) == 5
        assert sorted(echo["framesPerSec"])[2] == echo["medianFramesPerSec"]
        stab_comp = next(
            (
                comp
                for comp in status["matchedComparisons"]
                if comp["runs"][1]["commit"] == stab["commit"]
            ),
            None,
        )
        if stab_comp is not None:
            for run in stab_comp["runs"]:
                run_echo = stab["websocket"]["echoRepeats"][run["version"]]
                assert len(run_echo["framesPerSec"]) == 5
                assert sorted(run_echo["framesPerSec"])[2] == run_echo["medianFramesPerSec"]

    validate_stability_record(load(root / "docs/data/stability-v070.json"))
    stability = load(root / "docs/data/stability-v073.json")
    assert (
        stability["commit"] == status["performance"]["sourceCommit"]
        and stability["version"] == point["version"]
    )
    validate_stability_record(stability)
    for ver in ("0.6.1", "0.7.0", "0.7.3"):
        echo = stability["websocket"]["echoRepeats"][ver]
        assert len(echo["framesPerSec"]) == 5
        assert sorted(echo["framesPerSec"])[2] == echo["medianFramesPerSec"]
    outputs = {
        root / "docs/data/current-status.json": encoded,
        root
        / "perf-site/status.js": "// Generated by tools/refresh-documentation-data.py; not a new measurement.\nwindow.WORKERLET_SITE_STATUS = "
        + encoded.rstrip()
        + ";\n",
        root
        / "perf-site/archive-index.js": "// Generated from archive-index.json; transport alone is not acceptance.\nwindow.WORKERLET_PERF_ARCHIVES = "
        + json.dumps(archive_index, indent=2, sort_keys=True)
        + ";\n",
        root
        / "perf-site/stability.js": "// Generated from docs/data/stability-v073.json (clean Release+LTO stability measurements).\nwindow.WORKERLET_PERF_STABILITY = "
        + json.dumps(stability, indent=2, sort_keys=True)
        + ";\n",
    }
    outputs.update(application_density(root, args.app_density, point))
    for path, content in outputs.items():
        if args.check:
            assert path.read_text(encoding="utf-8") == content, (
                f"{path}: stale generated documentation data"
            )
        else:
            path.write_text(content, encoding="utf-8", newline="\n")
    print(
        json.dumps(
            {
                "status": "consistent" if args.check else "generated",
                "runtimeVersion": status["runtime"]["version"],
                "measuredCommit": status["performance"]["sourceCommit"],
                "rawWptFailureFiles": len(status["conformance"]["rawFailingFiles"]),
                "changedInputs": {
                    "build": len(checkout_changes["build"]),
                    "runtime": len(checkout_changes["runtime"]),
                    "vendor": len(checkout_changes["vendor"]),
                },
            },
            sort_keys=True,
        )
    )


if __name__ == "__main__":
    main()
