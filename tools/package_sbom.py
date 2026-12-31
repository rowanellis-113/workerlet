#!/usr/bin/env python3
"""Generate, validate, and compare workerlet release package manifests and SPDX 2.3 SBOMs."""

import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import stat
import sys

from release_package_providers import (
    SAFE_BASENAME_RE,
    SHA256_RE,
    WINICONV_FILES,
    _canonical_provider_comment,
    _unique_object,
    load_winiconv_lock,
)

EXCLUDED_MANIFEST_REL = {
    "share/workerlet/FILE-MANIFEST.txt",
    "share/workerlet/SBOM.spdx.json",
}
DETERMINISTIC_PREFIXES = (
    "include/",
    "share/doc/",
    "share/licenses/",
    "lib/cmake/",
)
DETERMINISTIC_EXACT = {
    "share/workerlet/build-info.txt",
    "share/workerlet/native-providers.json",
}


class PackageMetadataError(ValueError):
    """Raised when package manifest, identity, provider, or SBOM metadata fails validation."""


def _fail(message: str):
    raise PackageMetadataError(message)


def _sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _load_json_strict(path: Path):
    if not path.is_file():
        _fail(f"missing JSON file: {path}")
    try:
        return json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=_unique_object)
    except Exception as exc:
        _fail(f"invalid JSON in {path}: {exc}")


def _read_lws_version(repo_source: Path) -> str:
    lws_cmake = (repo_source / "vendor/txiki.js/deps/libwebsockets/CMakeLists.txt").read_text(
        encoding="utf-8"
    )
    parts = []
    for key in ("MAJOR", "MINOR", "PATCH_NUMBER"):
        match = re.search(rf'set\(CPACK_PACKAGE_VERSION_{key}\s+"([0-9]+)"\)', lws_cmake)
        if not match:
            _fail(f"cannot read libwebsockets {key} version")
        parts.append(match.group(1))
    return ".".join(parts)


def _require_sha256(value: str, label: str):
    if not isinstance(value, str) or SHA256_RE.fullmatch(value) is None:
        _fail(f"native provider {label} must be a 64-hex SHA256 digest: {value}")


def _require_safe_basename(value: str, label: str):
    if (
        not isinstance(value, str)
        or value in {".", ".."}
        or SAFE_BASENAME_RE.fullmatch(value) is None
    ):
        _fail(f"native provider {label} must be a plain filename: {value}")


def read_package_native_providers(root: Path, source: Path | None = None) -> dict:
    meta_path = root / "share/workerlet/native-providers.json"
    if not meta_path.is_file():
        _fail("package is missing share/workerlet/native-providers.json")
    doc = _load_json_strict(meta_path)
    if not isinstance(doc, dict) or set(doc.keys()) != {"schema", "providers"}:
        _fail("native-providers.json requires exactly schema and providers")
    if doc["schema"] != "workerlet-native-providers-v1":
        _fail(f"unsupported native-providers.json schema: {doc['schema']}")
    providers = doc["providers"]
    if not isinstance(providers, dict):
        _fail("native-providers.json providers must be an object")

    lock_providers = None
    winiconv_lock = None
    if source is not None:
        lock_providers = _load_json_strict(source / "patches/native-providers/manifest.json")[
            "providers"
        ]
        winiconv_lock = load_winiconv_lock(source)

    result = {
        "has_openssl": False,
        "openssl_has_ssl": False,
        "openssl_version": "",
        "openssl_comment": "",
        "has_cares": False,
        "cares_version": "",
        "cares_comment": "",
        "has_winiconv": False,
        "winiconv_version": "",
        "winiconv_comment": "",
    }
    allowed = {"openssl", "c-ares", "win-iconv"}
    for name, entry in providers.items():
        if name not in allowed or not isinstance(entry, dict):
            _fail(f"unexpected or duplicate native provider entry: {name}")
        version = entry.get("version")
        provenance = entry.get("provenance")
        if not isinstance(version, str) or not re.fullmatch(
            r"[0-9]+\.[0-9]+\.[0-9]+[A-Za-z0-9._+-]*", version
        ):
            _fail(f"invalid version for native provider {name}: {version}")

        if name in {"openssl", "c-ares"}:
            manifest_key = "cares" if name == "c-ares" else "openssl"
            if provenance == "patched-source":
                if set(entry.keys()) != {
                    "version",
                    "provenance",
                    "upstreamArchiveSHA256",
                    "patchSHA256",
                    "libraries",
                }:
                    _fail(f"patched-source provider {name} requires exactly 5 fields")
                _require_sha256(entry["upstreamArchiveSHA256"], f"{name}.upstreamArchiveSHA256")
                _require_sha256(entry["patchSHA256"], f"{name}.patchSHA256")
                if lock_providers is not None:
                    lock = lock_providers[manifest_key]
                    if (
                        version != lock["version"]
                        or entry["upstreamArchiveSHA256"] != lock["source"]["sha256"]
                        or entry["patchSHA256"] != lock["patchSHA256"]
                    ):
                        _fail(
                            f"patched-source provider {name} does not match "
                            "patches/native-providers/manifest.json"
                        )
            elif provenance == "system":
                if set(entry.keys()) != {"version", "provenance", "libraries"}:
                    _fail(f"system provider {name} requires exactly 3 fields")
            else:
                _fail(f"unsupported provenance for {name}: {provenance}")

            libs = entry.get("libraries")
            if not isinstance(libs, list) or len(libs) < 1:
                _fail(f"native provider {name} requires at least one library")
            seen_roles = []
            for lib in libs:
                if not isinstance(lib, dict) or set(lib.keys()) != {"role", "file", "sha256"}:
                    _fail(f"native provider {name} library entry requires 3 fields")
                role = lib["role"]
                if name == "openssl":
                    if role not in {"crypto", "ssl"}:
                        _fail(f"unexpected OpenSSL library role: {role}")
                elif role != "cares":
                    _fail(f"unexpected c-ares library role: {role}")
                if role in seen_roles:
                    _fail(f"duplicate library role {role} for {name}")
                seen_roles.append(role)
                _require_safe_basename(lib["file"], f"{name}.{role}.file")
                _require_sha256(lib["sha256"], f"{name}.{role}.sha256")

            comment = _canonical_provider_comment(name, entry)
            if name == "openssl":
                if "crypto" not in seen_roles:
                    _fail("OpenSSL native provider metadata requires crypto library")
                result["has_openssl"] = True
                result["openssl_has_ssl"] = "ssl" in seen_roles
                result["openssl_version"] = version
                result["openssl_comment"] = comment
            else:
                result["has_cares"] = True
                result["cares_version"] = version
                result["cares_comment"] = comment
        elif name == "win-iconv":
            if (
                set(entry.keys()) != {"version", "provenance", "tag", "vendorCommit", "files"}
                or provenance != "vendored"
            ):
                _fail("win-iconv metadata requires 5 fields and provenance=vendored")
            tag = entry["tag"]
            commit = entry["vendorCommit"]
            if (
                tag != f"v{version}"
                or not isinstance(commit, str)
                or not re.fullmatch(r"[0-9a-f]{40}", commit)
            ):
                _fail("invalid win-iconv tag or vendorCommit")
            files = entry["files"]
            if not isinstance(files, list) or len(files) != 3:
                _fail("win-iconv metadata requires 3 vendored source files")
            for idx, expected_name in enumerate(WINICONV_FILES):
                item = files[idx]
                if not isinstance(item, dict) or set(item.keys()) != {"file", "sha256"}:
                    _fail("win-iconv file entry requires 2 fields")
                if item["file"] != expected_name:
                    _fail(
                        f"win-iconv file list mismatch: expected {expected_name}, got {item['file']}"
                    )
                _require_sha256(item["sha256"], f"win-iconv.{expected_name}")
                if winiconv_lock is not None:
                    if item["sha256"] != winiconv_lock["files"][idx]["sha256"]:
                        _fail(f"win-iconv {expected_name} SHA256 differs from source tree")
            if winiconv_lock is not None:
                if tag != winiconv_lock["tag"] or commit != winiconv_lock["vendorCommit"]:
                    _fail("win-iconv tag/commit differs from vendor/win-iconv/VENDOR.txt")
            result["has_winiconv"] = True
            result["winiconv_version"] = version
            result["winiconv_comment"] = _canonical_provider_comment("win-iconv", entry)
    return result


def read_package_asan_runtime(root: Path) -> dict:
    meta_path = root / "share/workerlet/asan-runtime.json"
    runtime = _load_json_strict(meta_path)
    if not isinstance(runtime, dict) or set(runtime.keys()) != {
        "schema",
        "file",
        "sha256",
        "compilerId",
        "compilerVersion",
        "crtFiles",
    }:
        _fail("ASan runtime metadata requires exactly six fields")
    name = runtime["file"]
    compiler = runtime["compilerId"]
    version = runtime["compilerVersion"]
    if (
        runtime["schema"] != "workerlet-msvc-asan-runtime-v1"
        or not isinstance(name, str)
        or not re.fullmatch(r"clang_rt\.asan_dynamic-(x86_64|i386|aarch64)\.dll", name)
        or compiler != "MSVC"
        or not isinstance(version, str)
        or not re.fullmatch(r"[0-9]+(\.[0-9]+)+", version)
    ):
        _fail("ASan runtime metadata identity differs")
    crt_files = runtime["crtFiles"]
    if not isinstance(crt_files, list) or len(crt_files) != 2:
        _fail("ASan runtime metadata requires the two declared VC runtime DLLs")
    names = [name]
    hashes = [runtime["sha256"]]
    expected_crts = {"vcruntime140.dll", "vcruntime140_1.dll"}
    for item in crt_files:
        if (
            not isinstance(item, dict)
            or set(item.keys()) != {"file", "sha256"}
            or item["file"] not in expected_crts
            or item["file"] in names
        ):
            _fail("ASan runtime metadata has an unexpected or duplicate VC runtime DLL")
        names.append(item["file"])
        hashes.append(item["sha256"])
    comment_parts = [f"compiler={compiler}", f"version={version}"]
    for dll, expected_hash in zip(names, hashes):
        dll_path = root / "bin" / dll
        if (
            not isinstance(expected_hash, str)
            or SHA256_RE.fullmatch(expected_hash) is None
            or not dll_path.is_file()
        ):
            _fail(f"ASan runtime DLL missing or SHA256 malformed: {dll}")
        if _sha256_file(dll_path) != expected_hash:
            _fail(f"ASan runtime DLL checksum differs: {dll}")
        comment_parts.append(f"{dll}=sha256:{expected_hash}")
    return {
        "asan_runtime": name,
        "runtime_files": names,
        "compiler_id": compiler,
        "compiler_version": version,
        "comment": " ".join(comment_parts),
    }


def _collect_regular_package_files(
    root: Path, *, exclude_manifest_outputs: bool = True
) -> list[tuple[str, Path]]:
    root_path = Path(root)
    if os.path.islink(root_path):
        _fail(f"package root must not be a symlink: {root_path}")
    try:
        root_st = os.lstat(root_path)
    except OSError as exc:
        _fail(f"cannot stat package root {root_path}: {exc}")
    if stat.S_ISLNK(root_st.st_mode):
        _fail(f"package root must not be a symlink: {root_path}")
    if not stat.S_ISDIR(root_st.st_mode):
        _fail(f"package root is not a directory: {root_path}")

    files: list[tuple[str, Path]] = []
    for dirpath, dirnames, filenames in os.walk(root_path, followlinks=False):
        dir_p = Path(dirpath)
        dirnames.sort()
        filenames.sort()
        for dname in dirnames:
            entry = dir_p / dname
            rel = entry.relative_to(root_path).as_posix()
            if os.path.islink(entry):
                _fail(f"package tree must not contain symlinks: {rel}")
            try:
                st = os.lstat(entry)
            except OSError as exc:
                _fail(f"cannot lstat package directory {rel}: {exc}")
            if stat.S_ISLNK(st.st_mode):
                _fail(f"package tree must not contain symlinks: {rel}")
            if not stat.S_ISDIR(st.st_mode):
                _fail(f"package tree contains non-directory entry: {rel}")
        for fname in filenames:
            entry = dir_p / fname
            rel = entry.relative_to(root_path).as_posix()
            if os.path.islink(entry):
                _fail(f"package tree must not contain symlinks: {rel}")
            try:
                st = os.lstat(entry)
            except OSError as exc:
                _fail(f"cannot lstat package file {rel}: {exc}")
            if stat.S_ISLNK(st.st_mode):
                _fail(f"package tree must not contain symlinks: {rel}")
            if not stat.S_ISREG(st.st_mode):
                _fail(f"package tree contains non-regular file: {rel}")
            if exclude_manifest_outputs and rel in EXCLUDED_MANIFEST_REL:
                continue
            files.append((rel, entry))
    files.sort(key=lambda item: item[0])
    return files


def _file_license_concluded(rel_path: str, runtime_files: set[str]) -> str:
    if rel_path.startswith("bin/"):
        dll = rel_path.removeprefix("bin/")
        if "/" not in dll and dll in runtime_files:
            return "NOASSERTION"
    if rel_path.startswith("share/licenses/workerlet/"):
        if rel_path == "share/licenses/workerlet/LICENSE":
            return "Apache-2.0"
        if rel_path.startswith("share/licenses/workerlet/zlib/"):
            return "Zlib"
        if rel_path.startswith("share/licenses/workerlet/zstd/"):
            return "BSD-3-Clause"
        if re.match(
            r"^share/licenses/workerlet/(sqlite-vec|brotli|nodejs|web-streams-polyfill|c-ares)/",
            rel_path,
        ):
            return "MIT"
        _fail(f"unmapped third-party license path in package: {rel_path}")
    return "Apache-2.0"


def generate_package_artifacts(
    *,
    prefix: Path,
    sbom_name: str,
    version: str,
    build_id: str,
    compat_id: str,
    commit: str,
    commit_date: str,
    quickjs_commit: str,
    overlay_key: str,
    overlay_manifest: str,
    source_dir: Path,
):
    for label, value, bad_re in [
        ("name", sbom_name, r'["\n\r\t ]'),
        ("version", version, r'["\n\r\t ]'),
        ("build_id", build_id, r'["\n\r\t ]'),
        ("compat_id", compat_id, r'["\n\r\t ]'),
        ("commit", commit, r'["\n\r\t ]'),
        ("commit_date", commit_date, r'["\n\r\t ]'),
        ("quickjs_commit", quickjs_commit, r'["\n\r\t ]'),
        ("overlay_key", overlay_key, r'["\n\r\t ]'),
        ("overlay_manifest", overlay_manifest, r'["\n\r\t ]'),
        ("prefix", str(prefix), r'["\n\r\t;]'),
    ]:
        if not value or re.search(bad_re, value):
            _fail(f"package_sbom generate: invalid {label}: [{value}]")

    if os.path.islink(prefix):
        _fail(f"package root must not be a symlink: {prefix}")
    prefix = prefix.resolve()
    out_dir = prefix / "share/workerlet"
    out_dir.mkdir(parents=True, exist_ok=True)
    manifest_path = out_dir / "FILE-MANIFEST.txt"
    sbom_path = out_dir / "SBOM.spdx.json"

    all_files = _collect_regular_package_files(prefix, exclude_manifest_outputs=True)
    entries = []
    manifest_lines = []
    for rel, file_path in all_files:
        size = file_path.stat().st_size
        sha = _sha256_file(file_path)
        manifest_lines.append(f"{rel}\t{size}\t{sha}\n")
        entries.append((rel, size, sha))
    manifest_path.write_text("".join(manifest_lines), encoding="utf-8", newline="\n")

    baseline_path = source_dir / "docs/data/txiki-upgrade-baseline.json"
    txiki_version = "v26.11.0"
    if baseline_path.is_file():
        txiki_version = _load_json_strict(baseline_path)["vendor"]["tag"]
    lws_version = _read_lws_version(source_dir)

    packages = [
        {
            "SPDXID": "SPDXRef-Package-workerlet",
            "name": "workerlet",
            "versionInfo": version,
            "licenseConcluded": "Apache-2.0",
            "downloadLocation": "NOASSERTION",
            "copyrightText": "NOASSERTION",
            "builtDate": commit_date,
            "comment": f"build_id={build_id} compatibility_id={compat_id}",
        },
        {
            "SPDXID": "SPDXRef-Package-Txiki",
            "name": "txiki.js",
            "versionInfo": txiki_version,
            "licenseConcluded": "MIT",
            "downloadLocation": "NOASSERTION",
            "copyrightText": "NOASSERTION",
            "comment": f"overlay_key={overlay_key} overlay_manifest={overlay_manifest}",
        },
        {
            "SPDXID": "SPDXRef-Package-QuickJS",
            "name": "quickjs-turbo",
            "versionInfo": quickjs_commit,
            "licenseConcluded": "MIT",
            "downloadLocation": "NOASSERTION",
            "copyrightText": "NOASSERTION",
            "comment": "locked quickjs-turbo commit layered over the txiki.js overlay",
        },
        {
            "SPDXID": "SPDXRef-Package-LibWebSockets",
            "name": "libwebsockets",
            "versionInfo": lws_version,
            "licenseConcluded": "MIT",
            "downloadLocation": "NOASSERTION",
            "copyrightText": "NOASSERTION",
            "comment": "vendored under the txiki.js overlay (0011-lws-cpack-top-level)",
        },
    ]
    dep_ids = [
        "SPDXRef-Package-Txiki",
        "SPDXRef-Package-QuickJS",
        "SPDXRef-Package-LibWebSockets",
    ]

    vec_vendor = prefix / "share/licenses/workerlet/sqlite-vec/VENDOR.txt"
    if vec_vendor.is_file():
        first_line = vec_vendor.read_text(encoding="utf-8").splitlines()[0]
        match = re.match(r"^sqlite-vec v([0-9]+\.[0-9]+\.[0-9]+) ", first_line)
        if not match:
            _fail(f"Invalid sqlite-vec version in {vec_vendor}")
        packages.append(
            {
                "SPDXID": "SPDXRef-Package-SqliteVec",
                "name": "sqlite-vec",
                "versionInfo": match.group(1),
                "licenseConcluded": "MIT",
                "downloadLocation": "NOASSERTION",
                "copyrightText": "NOASSERTION",
            }
        )
        dep_ids.append("SPDXRef-Package-SqliteVec")

    for comp_name, comp_spdx, comp_lic in [
        ("zlib", "SPDXRef-Package-Zlib", "Zlib"),
        ("brotli", "SPDXRef-Package-Brotli", "MIT"),
        ("zstd", "SPDXRef-Package-Zstd", "BSD-3-Clause"),
    ]:
        comp_vendor = prefix / "share/licenses/workerlet" / comp_name / "VENDOR.txt"
        if comp_vendor.is_file():
            match = re.search(
                r"Version:[ \t]*([0-9]+\.[0-9]+\.[0-9]+)",
                comp_vendor.read_text(encoding="utf-8"),
            )
            if not match:
                _fail(f"Invalid {comp_name} version in {comp_vendor}")
            packages.append(
                {
                    "SPDXID": comp_spdx,
                    "name": comp_name,
                    "versionInfo": match.group(1),
                    "licenseConcluded": comp_lic,
                    "downloadLocation": "NOASSERTION",
                    "copyrightText": "NOASSERTION",
                }
            )
            dep_ids.append(comp_spdx)

    if (prefix / "share/licenses/workerlet/nodejs/LICENSE").is_file():
        packages.append(
            {
                "SPDXID": "SPDXRef-Package-NodeJS",
                "name": "nodejs",
                "versionInfo": "24.14.0",
                "licenseConcluded": "MIT",
                "downloadLocation": "NOASSERTION",
                "copyrightText": "NOASSERTION",
            }
        )
        dep_ids.append("SPDXRef-Package-NodeJS")

    providers = read_package_native_providers(prefix, None)
    if providers["has_openssl"]:
        packages.append(
            {
                "SPDXID": "SPDXRef-Package-OpenSSL",
                "name": "openssl",
                "versionInfo": providers["openssl_version"],
                "licenseConcluded": "Apache-2.0",
                "downloadLocation": "NOASSERTION",
                "copyrightText": "NOASSERTION",
                "comment": providers["openssl_comment"],
            }
        )
        dep_ids.append("SPDXRef-Package-OpenSSL")
    if providers["has_cares"]:
        packages.append(
            {
                "SPDXID": "SPDXRef-Package-CAres",
                "name": "c-ares",
                "versionInfo": providers["cares_version"],
                "licenseConcluded": "MIT",
                "downloadLocation": "NOASSERTION",
                "copyrightText": "NOASSERTION",
                "comment": providers["cares_comment"],
            }
        )
        dep_ids.append("SPDXRef-Package-CAres")
    if providers["has_winiconv"]:
        packages.append(
            {
                "SPDXID": "SPDXRef-Package-WinIconv",
                "name": "win-iconv",
                "versionInfo": providers["winiconv_version"],
                "licenseConcluded": "NOASSERTION",
                "downloadLocation": "NOASSERTION",
                "copyrightText": "NOASSERTION",
                "comment": providers["winiconv_comment"],
            }
        )
        dep_ids.append("SPDXRef-Package-WinIconv")

    runtime_files = set()
    if (prefix / "share/workerlet/asan-runtime.json").is_file():
        asan_info = read_package_asan_runtime(prefix)
        runtime_files = set(asan_info["runtime_files"])
        packages.append(
            {
                "SPDXID": "SPDXRef-Package-MsvcRuntime",
                "name": "msvc-runtime",
                "versionInfo": asan_info["compiler_version"],
                "licenseConcluded": "NOASSERTION",
                "downloadLocation": "NOASSERTION",
                "copyrightText": "NOASSERTION",
                "comment": asan_info["comment"],
            }
        )
        dep_ids.append("SPDXRef-Package-MsvcRuntime")

    files_json = []
    file_rels = []
    for index, (rel, _size, sha) in enumerate(entries):
        file_id = f"SPDXRef-File-{index}"
        files_json.append(
            {
                "SPDXID": file_id,
                "fileName": f"/{rel}",
                "licenseConcluded": _file_license_concluded(rel, runtime_files),
                "copyrightText": "NOASSERTION",
                "checksums": [{"algorithm": "SHA256", "checksumValue": sha}],
            }
        )
        file_rels.append(
            {
                "spdxElementId": "SPDXRef-Package-workerlet",
                "relatedSpdxElement": file_id,
                "relationshipType": "CONTAINS",
            }
        )

    relationships = [
        {
            "spdxElementId": "SPDXRef-DOCUMENT",
            "relatedSpdxElement": "SPDXRef-Package-workerlet",
            "relationshipType": "DESCRIBES",
        }
    ]
    for dep_id in dep_ids:
        relationships.append(
            {
                "spdxElementId": "SPDXRef-Package-workerlet",
                "relatedSpdxElement": dep_id,
                "relationshipType": "DEPENDS_ON",
            }
        )
    relationships.extend(file_rels)

    sbom_doc = {
        "spdxVersion": "SPDX-2.3",
        "dataLicense": "CC0-1.0",
        "SPDXID": "SPDXRef-DOCUMENT",
        "name": f"{sbom_name}-sbom",
        "documentNamespace": f"https://workerlet.dev/sbom/{build_id}",
        "documentDescribes": ["SPDXRef-Package-workerlet"],
        "creationInfo": {
            "created": commit_date,
            "creators": ["Tool: workerlet-build"],
        },
        "packages": packages,
        "files": files_json,
        "relationships": relationships,
    }
    sbom_path.write_text(json.dumps(sbom_doc, indent=2) + "\n", encoding="utf-8", newline="\n")


def read_build_info_header(root: Path) -> list[str]:
    info_path = root / "share/workerlet/build-info.txt"
    if not info_path.is_file():
        _fail(f"package is missing build-info.txt: {info_path}")
    lines = [line for line in info_path.read_text(encoding="utf-8").splitlines() if line != ""]
    if not lines or lines[0] != "workerlet-build-info-v1":
        schema = lines[0] if lines else ""
        _fail(f"unsupported package build-info schema: {schema}")
    header = []
    for line in lines[1:]:
        if line.startswith("--- "):
            break
        header.append(line)
    return header


def read_verified_package_manifest(root: Path) -> list[str]:
    if os.path.islink(root):
        _fail(f"package root must not be a symlink: {root}")
    manifest_path = root / "share/workerlet/FILE-MANIFEST.txt"
    if os.path.islink(manifest_path) or not manifest_path.is_file():
        _fail(f"package manifest is empty: {root}")
    lines = [line for line in manifest_path.read_text(encoding="utf-8").splitlines() if line != ""]
    if not lines:
        _fail(f"package manifest is empty: {root}")
    names = []
    seen = set()
    for line in lines:
        fields = line.split("\t")
        if len(fields) != 3:
            _fail(f"package manifest must contain name, size and checksum: {line}")
        name, size_str, checksum = fields
        posix_path = PurePosixPath(name)
        if (
            name.startswith("/")
            or posix_path.is_absolute()
            or ".." in posix_path.parts
            or "\\" in name
            or re.match(r"^[A-Za-z]:", name)
        ):
            _fail(f"package manifest path must stay inside the package: {name}")
        if name in seen:
            _fail(f"duplicate package manifest entry: {name}")
        seen.add(name)
        target = root / name
        if os.path.islink(target):
            _fail(f"package manifest entry must not be a symlink: {name}")
        try:
            target_st = os.lstat(target)
        except OSError:
            _fail(f"package manifest entry is not a file: {name}")
        if stat.S_ISLNK(target_st.st_mode):
            _fail(f"package manifest entry must not be a symlink: {name}")
        if not stat.S_ISREG(target_st.st_mode):
            _fail(f"package manifest entry is not a file: {name}")
        if not size_str.isdigit() or SHA256_RE.fullmatch(checksum) is None:
            _fail(f"package manifest size/checksum is malformed: {name}")
        if int(size_str) != target_st.st_size:
            _fail(f"package manifest size differs: {name}")
        if checksum != _sha256_file(target):
            _fail(f"package manifest checksum differs: {name}")
        names.append(name)

    actual_names = [
        rel for rel, _ in _collect_regular_package_files(root, exclude_manifest_outputs=True)
    ]
    if sorted(names) != actual_names:
        _fail(f"package manifest does not list the complete file inventory: {root}")
    return sorted(names)


def _sbom_get(doc, *path):
    cur = doc
    for key in path:
        if isinstance(key, int):
            if not isinstance(cur, list) or key < 0 or key >= len(cur):
                _fail(f"SBOM {';'.join(str(p) for p in path)} missing")
            cur = cur[key]
        else:
            if not isinstance(cur, dict) or key not in cur:
                _fail(f"SBOM {';'.join(str(p) for p in path)} missing")
            cur = cur[key]
    return cur


def _sbom_expect(doc, expected, *path):
    actual = _sbom_get(doc, *path)
    if actual != expected:
        joined = ";".join(str(p) for p in path)
        _fail(f"SBOM {joined} differs: expected [{expected}], got [{actual}]")


def validate_package_metadata(root: Path, source: Path, basename: str) -> dict:
    if os.path.islink(root):
        _fail(f"package root must not be a symlink: {root}")
    root = root.resolve()
    source = source.resolve()
    manifest_names = read_verified_package_manifest(root)
    manifest_set = set(manifest_names)
    header = read_build_info_header(root)

    info = {}
    for key in (
        "version",
        "commitDate",
        "buildId",
        "compatibilityId",
        "compilerId",
        "compilerVersion",
        "targetTriple",
        "featureFlags",
    ):
        matches = [
            line.split("=", 1)[1]
            for line in header
            if line.startswith(f"{key}=") and len(line.split("=", 1)[1]) > 0
        ]
        if len(matches) != 1:
            _fail(f"package header requires one nonempty {key}")
        info[key] = matches[0]

    cmake_text = (source / "CMakeLists.txt").read_text(encoding="utf-8")
    ver_match = re.search(r"project\(workerlet_runtime\s+VERSION\s+([0-9.]+)\s", cmake_text)
    if not ver_match:
        _fail("cannot read workerlet source version")
    source_version = ver_match.group(1)
    if info["version"] != source_version:
        _fail("package version does not match source version")

    lock = _load_json_strict(source / "docs/data/txiki-upgrade-baseline.json")
    txiki_version = lock["vendor"]["tag"]
    quickjs_version = lock["quickjs"]["commit"]
    overlay_key = lock["overlay"]["key"]
    overlay_manifest = lock["overlay"]["manifest"]
    lws_version = _read_lws_version(source)

    sbom = _load_json_strict(root / "share/workerlet/SBOM.spdx.json")
    _sbom_expect(sbom, "SPDX-2.3", "spdxVersion")
    _sbom_expect(sbom, "SPDXRef-DOCUMENT", "SPDXID")
    _sbom_expect(sbom, "CC0-1.0", "dataLicense")
    _sbom_expect(sbom, f"{basename}-sbom", "name")
    _sbom_expect(sbom, f"https://workerlet.dev/sbom/{info['buildId']}", "documentNamespace")
    _sbom_expect(sbom, info["commitDate"], "creationInfo", "created")
    describes = _sbom_get(sbom, "documentDescribes")
    if not isinstance(describes, list) or len(describes) != 1:
        _fail("SBOM documentDescribes must contain exactly the workerlet package")
    _sbom_expect(sbom, "SPDXRef-Package-workerlet", "documentDescribes", 0)

    expected_pkgs = {
        "workerlet": ("SPDXRef-Package-workerlet", source_version),
        "txiki.js": ("SPDXRef-Package-Txiki", txiki_version),
        "quickjs-turbo": ("SPDXRef-Package-QuickJS", quickjs_version),
        "libwebsockets": ("SPDXRef-Package-LibWebSockets", lws_version),
    }
    expected_relationships = [
        "SPDXRef-DOCUMENT|DESCRIBES|SPDXRef-Package-workerlet",
        "SPDXRef-Package-workerlet|DEPENDS_ON|SPDXRef-Package-Txiki",
        "SPDXRef-Package-workerlet|DEPENDS_ON|SPDXRef-Package-QuickJS",
        "SPDXRef-Package-workerlet|DEPENDS_ON|SPDXRef-Package-LibWebSockets",
    ]

    if "bin/workerlet-core" in manifest_set or "bin/workerlet-core.exe" in manifest_set:
        for file_name in ("VENDOR.txt", "LICENSE-MIT"):
            rel = f"share/licenses/workerlet/sqlite-vec/{file_name}"
            if rel not in manifest_set:
                _fail(f"Worker package is missing {rel}")
            if _sha256_file(root / rel) != _sha256_file(source / "vendor/sqlite-vec" / file_name):
                _fail(f"Packaged {rel} differs from the vendored file")
        vec_line = (
            (source / "vendor/sqlite-vec/VENDOR.txt").read_text(encoding="utf-8").splitlines()[0]
        )
        vec_match = re.match(r"^sqlite-vec v([0-9]+\.[0-9]+\.[0-9]+) ", vec_line)
        if not vec_match:
            _fail("Invalid vendored sqlite-vec version")
        expected_pkgs["sqlite-vec"] = ("SPDXRef-Package-SqliteVec", vec_match.group(1))
        expected_relationships.append(
            "SPDXRef-Package-workerlet|DEPENDS_ON|SPDXRef-Package-SqliteVec"
        )

        for comp_name, comp_spdx in [
            ("zlib", "SPDXRef-Package-Zlib"),
            ("brotli", "SPDXRef-Package-Brotli"),
            ("zstd", "SPDXRef-Package-Zstd"),
        ]:
            for file_name in ("VENDOR.txt", "LICENSE"):
                rel = f"share/licenses/workerlet/{comp_name}/{file_name}"
                if rel not in manifest_set:
                    _fail(f"Worker package is missing {rel}")
                if _sha256_file(root / rel) != _sha256_file(
                    source / "vendor" / comp_name / file_name
                ):
                    _fail(f"Packaged {rel} differs from the vendored file")
            comp_match = re.search(
                r"Version:[ \t]*([0-9]+\.[0-9]+\.[0-9]+)",
                (source / "vendor" / comp_name / "VENDOR.txt").read_text(encoding="utf-8"),
            )
            if not comp_match:
                _fail(f"Invalid vendored {comp_name} version")
            expected_pkgs[comp_name] = (comp_spdx, comp_match.group(1))
            expected_relationships.append(f"SPDXRef-Package-workerlet|DEPENDS_ON|{comp_spdx}")

        node_lic_rel = "share/licenses/workerlet/nodejs/LICENSE"
        if node_lic_rel not in manifest_set:
            _fail(f"Worker package is missing {node_lic_rel}")
        if _sha256_file(root / node_lic_rel) != _sha256_file(source / "licenses/nodejs/LICENSE"):
            _fail(f"Packaged {node_lic_rel} differs from licenses/nodejs/LICENSE")
        expected_pkgs["nodejs"] = ("SPDXRef-Package-NodeJS", "24.14.0")
        expected_relationships.append("SPDXRef-Package-workerlet|DEPENDS_ON|SPDXRef-Package-NodeJS")

    providers = read_package_native_providers(root, source)
    has_packaged_host = "bin/workerlet" in manifest_set or "bin/workerlet.exe" in manifest_set
    if has_packaged_host and not providers["has_openssl"]:
        _fail("package is missing OpenSSL native provider metadata")
    elif not has_packaged_host and providers["has_openssl"]:
        _fail("unexpected OpenSSL native provider metadata in package")
    if has_packaged_host and not providers["openssl_has_ssl"]:
        _fail("Host package OpenSSL metadata must record both crypto and ssl libraries")
    if providers["has_openssl"]:
        expected_pkgs["openssl"] = ("SPDXRef-Package-OpenSSL", providers["openssl_version"])
        expected_relationships.append(
            "SPDXRef-Package-workerlet|DEPENDS_ON|SPDXRef-Package-OpenSSL"
        )

    if has_packaged_host and not providers["has_cares"]:
        _fail("Host package is missing c-ares native provider metadata")
    elif not has_packaged_host and providers["has_cares"]:
        _fail("non-Host package carries unexpected c-ares native provider metadata")
    if providers["has_cares"]:
        expected_pkgs["c-ares"] = ("SPDXRef-Package-CAres", providers["cares_version"])
        expected_relationships.append("SPDXRef-Package-workerlet|DEPENDS_ON|SPDXRef-Package-CAres")

    expect_winiconv = info["targetTriple"].endswith("-Windows") and bool(
        re.search(r"(^| )worker=ON( |$)", info["featureFlags"])
    )
    if expect_winiconv and not providers["has_winiconv"]:
        _fail("Windows worker package is missing win-iconv provider metadata")
    elif not expect_winiconv and providers["has_winiconv"]:
        _fail("non-Windows-worker package carries unexpected win-iconv metadata")
    if providers["has_winiconv"]:
        expected_pkgs["win-iconv"] = ("SPDXRef-Package-WinIconv", providers["winiconv_version"])
        expected_relationships.append(
            "SPDXRef-Package-workerlet|DEPENDS_ON|SPDXRef-Package-WinIconv"
        )

    asan_runtime_dll = ""
    runtime_files = set()
    asan_comment = ""
    if (
        info["compilerId"] == "MSVC"
        and info["targetTriple"].endswith("-Windows")
        and re.search(r"(^| )asan=ON( |$)", info["featureFlags"])
    ):
        asan_info = read_package_asan_runtime(root)
        if (
            asan_info["compiler_id"] != info["compilerId"]
            or asan_info["compiler_version"] != info["compilerVersion"]
        ):
            _fail("ASan runtime compiler identity differs from build-info")
        asan_runtime_dll = asan_info["asan_runtime"]
        runtime_files = set(asan_info["runtime_files"])
        asan_comment = asan_info["comment"]
        expected_pkgs["msvc-runtime"] = ("SPDXRef-Package-MsvcRuntime", info["compilerVersion"])
        expected_relationships.append(
            "SPDXRef-Package-workerlet|DEPENDS_ON|SPDXRef-Package-MsvcRuntime"
        )
    elif (root / "share/workerlet/asan-runtime.json").exists():
        _fail("ASan runtime metadata present in a non-MSVC-ASan package")

    sbom_packages = _sbom_get(sbom, "packages")
    if not isinstance(sbom_packages, list) or len(sbom_packages) != len(expected_pkgs):
        _fail("SBOM package inventory differs from the declared components")

    seen_packages = set()
    all_ids = {"SPDXRef-DOCUMENT"}
    for idx, pkg in enumerate(sbom_packages):
        name = _sbom_get(sbom, "packages", idx, "name")
        if name not in expected_pkgs or name in seen_packages:
            _fail(f"SBOM unexpected or duplicate package name: {name}")
        exp_id, exp_ver = expected_pkgs[name]
        _sbom_expect(sbom, exp_id, "packages", idx, "SPDXID")
        _sbom_expect(sbom, exp_ver, "packages", idx, "versionInfo")
        if name == "workerlet":
            _sbom_expect(sbom, info["commitDate"], "packages", idx, "builtDate")
            _sbom_expect(
                sbom,
                f"build_id={info['buildId']} compatibility_id={info['compatibilityId']}",
                "packages",
                idx,
                "comment",
            )
        elif name == "txiki.js":
            _sbom_expect(
                sbom,
                f"overlay_key={overlay_key} overlay_manifest={overlay_manifest}",
                "packages",
                idx,
                "comment",
            )
        elif name == "sqlite-vec":
            _sbom_expect(sbom, "MIT", "packages", idx, "licenseConcluded")
        elif name == "zlib":
            _sbom_expect(sbom, "Zlib", "packages", idx, "licenseConcluded")
        elif name == "brotli":
            _sbom_expect(sbom, "MIT", "packages", idx, "licenseConcluded")
        elif name == "zstd":
            _sbom_expect(sbom, "BSD-3-Clause", "packages", idx, "licenseConcluded")
        elif name == "nodejs":
            _sbom_expect(sbom, "MIT", "packages", idx, "licenseConcluded")
        elif name == "openssl":
            _sbom_expect(sbom, providers["openssl_comment"], "packages", idx, "comment")
            _sbom_expect(sbom, "Apache-2.0", "packages", idx, "licenseConcluded")
        elif name == "c-ares":
            _sbom_expect(sbom, providers["cares_comment"], "packages", idx, "comment")
            _sbom_expect(sbom, "MIT", "packages", idx, "licenseConcluded")
        elif name == "win-iconv":
            _sbom_expect(sbom, providers["winiconv_comment"], "packages", idx, "comment")
            _sbom_expect(sbom, "NOASSERTION", "packages", idx, "licenseConcluded")
        elif name == "msvc-runtime":
            _sbom_expect(sbom, asan_comment, "packages", idx, "comment")
            _sbom_expect(sbom, "NOASSERTION", "packages", idx, "licenseConcluded")
        seen_packages.add(name)
        all_ids.add(exp_id)

    sbom_files = _sbom_get(sbom, "files")
    if not isinstance(sbom_files, list) or len(sbom_files) != len(manifest_names):
        _fail("SBOM file inventory count differs from verified package manifest")
    seen_files = set()
    for idx in range(len(sbom_files)):
        file_name = _sbom_get(sbom, "files", idx, "fileName")
        if not isinstance(file_name, str) or not file_name.startswith("/"):
            _fail(f"SBOM unexpected or duplicate file name: {file_name}")
        rel = file_name[1:]
        if rel not in manifest_set or rel in seen_files:
            _fail(f"SBOM unexpected or duplicate file name: {file_name}")
        file_id = _sbom_get(sbom, "files", idx, "SPDXID")
        if (
            not isinstance(file_id, str)
            or not re.fullmatch(r"SPDXRef-File-[0-9]+", file_id)
            or file_id in all_ids
        ):
            _fail(f"SBOM invalid or duplicate file SPDXID: {file_id}")
        checksums = _sbom_get(sbom, "files", idx, "checksums")
        if not isinstance(checksums, list) or len(checksums) != 1:
            _fail(f"SBOM file must have exactly one SHA256 checksum: {file_name}")
        _sbom_expect(sbom, "SHA256", "files", idx, "checksums", 0, "algorithm")
        _sbom_expect(sbom, _sha256_file(root / rel), "files", idx, "checksums", 0, "checksumValue")
        expected_file_lic = _file_license_concluded(rel, runtime_files)
        if expected_file_lic != "Apache-2.0":
            _sbom_expect(sbom, expected_file_lic, "files", idx, "licenseConcluded")
        seen_files.add(rel)
        all_ids.add(file_id)
        expected_relationships.append(f"SPDXRef-Package-workerlet|CONTAINS|{file_id}")

    sbom_rels = _sbom_get(sbom, "relationships")
    if not isinstance(sbom_rels, list) or len(sbom_rels) != len(expected_relationships):
        _fail("SBOM relationship inventory count differs")
    actual_rels = []
    for idx in range(len(sbom_rels)):
        from_id = _sbom_get(sbom, "relationships", idx, "spdxElementId")
        rel_type = _sbom_get(sbom, "relationships", idx, "relationshipType")
        to_id = _sbom_get(sbom, "relationships", idx, "relatedSpdxElement")
        actual_rels.append(f"{from_id}|{rel_type}|{to_id}")
    if sorted(actual_rels) != sorted(expected_relationships):
        _fail("SBOM relationship inventory differs")

    installed_guide = root / "share/doc/workerlet/docs/guides/install-packages.md"
    source_guide = source / "docs/guides/install-packages.md"
    if not installed_guide.is_file():
        _fail(
            "package is missing installed guide: share/doc/workerlet/docs/guides/install-packages.md"
        )
    installed_guide_lf = installed_guide.read_text(encoding="utf-8").replace("\r\n", "\n")
    source_guide_lf = source_guide.read_text(encoding="utf-8").replace("\r\n", "\n")
    if installed_guide_lf != source_guide_lf:
        _fail(
            "installed share/doc/workerlet/docs/guides/install-packages.md differs from source docs/guides/install-packages.md"
        )
    release_repo = _load_json_strict(source / "docs/data/release-status.json")["repository"]
    expected_tag = f"v{source_version}"
    expected_dl_base = f"https://github.com/{release_repo}/releases/download/{expected_tag}"
    for needle in (
        f"[{expected_tag}](https://github.com/{release_repo}/releases/tag/{expected_tag})",
        f"curl -fsSL {expected_dl_base}/install.sh",
        f"| WORKERLET_REPO={release_repo} bash -s -- {expected_tag}",
        f"workerlet-{source_version}-linux-gnu-x86_64.tar.gz",
        f"workerlet-{source_version}-linux-gnu-arm64.tar.gz",
        f"workerlet-{source_version}-linux-musl-x86_64.tar.gz",
        f"workerlet-{source_version}-linux-musl-arm64.tar.gz",
        f"workerlet-{source_version}-darwin-arm64.tar.gz",
        f"workerlet-{source_version}-darwin-x86_64.tar.gz",
        f"workerlet-{source_version}-windows-x86_64.zip",
        f"ghcr.io/{release_repo}:{expected_tag}",
        f"ghcr.io/{release_repo}-bench:{expected_tag}",
    ):
        if needle not in installed_guide_lf:
            _fail(f"installed install-packages.md is missing expected release reference: {needle}")

    return {
        "asan_runtime": asan_runtime_dll,
        "manifest_names": manifest_names,
    }


def _is_deterministic_package_file(rel: str) -> bool:
    return rel.startswith(DETERMINISTIC_PREFIXES) or rel in DETERMINISTIC_EXACT


def compare_package_trees(baseline_root: Path, repro_root: Path, diffs_file: Path) -> int:
    baseline_root = baseline_root.resolve()
    repro_root = repro_root.resolve()
    diffs_file.parent.mkdir(parents=True, exist_ok=True)
    diffs_lines = [
        "workerlet reproducibility differences "
        "(allowed: toolchain not bit-reproducible; identity must match)\n"
    ]

    repro_names = read_verified_package_manifest(repro_root)
    baseline_names = read_verified_package_manifest(baseline_root)
    if len(repro_names) != len(baseline_names):
        _fail(
            f"package file counts differ: baseline {len(baseline_names)} vs repro {len(repro_names)}"
        )
    if repro_names != baseline_names:
        _fail(f"package file name lists differ:\nbaseline: {baseline_names}\nrepro: {repro_names}")

    baseline_header = read_build_info_header(baseline_root)
    repro_header = read_build_info_header(repro_root)
    for record in (
        "version",
        "commit",
        "commitDate",
        "buildId",
        "compatibilityId",
        "featureFlags",
        "cmakeBuildType",
    ):
        b_matches = [
            line.split("=", 1)[1] for line in baseline_header if line.startswith(f"{record}=")
        ]
        r_matches = [
            line.split("=", 1)[1] for line in repro_header if line.startswith(f"{record}=")
        ]
        if len(b_matches) != 1 or len(r_matches) != 1:
            _fail(
                f"identity record {record} must appear exactly once "
                f"in each package: baseline {len(b_matches)}, repro {len(r_matches)}"
            )
        if record != "cmakeBuildType" and (b_matches[0] == "" or r_matches[0] == ""):
            _fail(f"identity record {record} must be nonempty")
        if b_matches[0] != r_matches[0]:
            _fail(
                f"identity record {record} differs: baseline [{b_matches[0]}] vs repro [{r_matches[0]}]"
            )

    b_info_sha = _sha256_file(baseline_root / "share/workerlet/build-info.txt")
    r_info_sha = _sha256_file(repro_root / "share/workerlet/build-info.txt")
    if b_info_sha != r_info_sha:
        _fail(
            f"build-info.txt differs beyond the identity records:\n"
            f"baseline {b_info_sha}\nrepro    {r_info_sha}"
        )

    repro_sbom = _load_json_strict(repro_root / "share/workerlet/SBOM.spdx.json")
    baseline_sbom = _load_json_strict(baseline_root / "share/workerlet/SBOM.spdx.json")
    for field in ("name", "spdxVersion", "documentNamespace"):
        b_val = _sbom_get(baseline_sbom, field)
        r_val = _sbom_get(repro_sbom, field)
        if b_val != r_val:
            _fail(f"SBOM field {field} differs: baseline [{b_val}] vs repro [{r_val}]")
    b_created = _sbom_get(baseline_sbom, "creationInfo", "created")
    r_created = _sbom_get(repro_sbom, "creationInfo", "created")
    if b_created != r_created:
        _fail(f"SBOM creationInfo.created differs: baseline [{b_created}] vs repro [{r_created}]")

    diff_count = 0
    for rel in repro_names:
        b_file = baseline_root / rel
        r_file = repro_root / rel
        b_sha = _sha256_file(b_file)
        r_sha = _sha256_file(r_file)
        if _is_deterministic_package_file(rel):
            if b_sha != r_sha:
                _fail(f"deterministic file differs: {rel}\nbaseline {b_sha}\nrepro {r_sha}")
        elif b_sha != r_sha:
            diff_count += 1
            diffs_lines.append(
                f"{rel}\n"
                f"  baseline {b_sha} ({b_file.stat().st_size}B)\n"
                f"  repro    {r_sha} ({r_file.stat().st_size}B)\n"
            )

    diffs_file.write_text("".join(diffs_lines), encoding="utf-8", newline="\n")
    return diff_count


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    gen = sub.add_parser("generate")
    gen.add_argument("--prefix", type=Path, required=True)
    gen.add_argument("--name", required=True)
    gen.add_argument("--version", required=True)
    gen.add_argument("--build-id", required=True)
    gen.add_argument("--compat-id", required=True)
    gen.add_argument("--commit", required=True)
    gen.add_argument("--commit-date", required=True)
    gen.add_argument("--quickjs-commit", required=True)
    gen.add_argument("--overlay-key", required=True)
    gen.add_argument("--overlay-manifest", required=True)
    gen.add_argument("--source-dir", type=Path, default=Path(__file__).resolve().parent.parent)

    val = sub.add_parser("validate")
    val.add_argument("--root", type=Path, required=True)
    val.add_argument("--source", type=Path, required=True)
    val.add_argument("--basename", required=True)
    val.add_argument("--print-asan-runtime", action="store_true")

    cmp_p = sub.add_parser("compare-reproducibility")
    cmp_p.add_argument("--baseline", type=Path, required=True)
    cmp_p.add_argument("--candidate", type=Path, required=True)
    cmp_p.add_argument("--differences", type=Path, required=True)

    args = parser.parse_args(argv)
    try:
        if args.command == "generate":
            generate_package_artifacts(
                prefix=args.prefix,
                sbom_name=args.name,
                version=args.version,
                build_id=args.build_id,
                compat_id=args.compat_id,
                commit=args.commit,
                commit_date=args.commit_date,
                quickjs_commit=args.quickjs_commit,
                overlay_key=args.overlay_key,
                overlay_manifest=args.overlay_manifest,
                source_dir=args.source_dir,
            )
        elif args.command == "validate":
            res = validate_package_metadata(args.root, args.source, args.basename)
            if args.print_asan_runtime:
                print(res["asan_runtime"])
        elif args.command == "compare-reproducibility":
            diff_count = compare_package_trees(args.baseline, args.candidate, args.differences)
            print(
                f"PASS: reproducibility — identity and deterministic text identical; "
                f"{diff_count} binary hash differences recorded at {args.differences}"
            )
    except PackageMetadataError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
