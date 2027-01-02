# Verify the owned CPack archive before prerelease artifact upload/publication.
from pathlib import Path, PurePosixPath
import hashlib, json, os, re, struct, subprocess, tarfile, tempfile, zipfile

from package_sbom import validate_package_metadata
from release_package_architecture import (
    native_release_platform,
    verify_linux_binary,
    verify_linux_manylinux_binary,
    verify_macos_binary,
)
from release_package_providers import verify_release_providers

PE_MACHINES = {"x86_64": 0x8664}
WINDOWS_ALLOWED_IMPORT_DLLS = frozenset(
    {
        "advapi32.dll",
        "bcrypt.dll",
        "bcryptprimitives.dll",
        "crypt32.dll",
        "dbghelp.dll",
        "iphlpapi.dll",
        "kernel32.dll",
        "mswsock.dll",
        "netapi32.dll",
        "normaliz.dll",
        "ntdll.dll",
        "ole32.dll",
        "oleaut32.dll",
        "psapi.dll",
        "rpcrt4.dll",
        "secur32.dll",
        "shell32.dll",
        "shlwapi.dll",
        "ucrtbase.dll",
        "user32.dll",
        "userenv.dll",
        "winhttp.dll",
        "wldap32.dll",
        "ws2_32.dll",
    }
)
WINDOWS_ALLOWED_IMPORT_RE = re.compile(
    r"^(?:api-ms-win-[a-z0-9_.-]+|ext-ms-win-[a-z0-9_.-]+|vcruntime[0-9_]+|msvcp[0-9_]+|bcrypt[a-z0-9_]*)\.dll$"
)
FORBIDDEN_CMAKE_EXPORT_PATTERNS = (
    (re.compile(r"/Applications/Xcode", re.I), "macOS Xcode runner path"),
    (re.compile(r"\.sdk/", re.I), "macOS SDK absolute path"),
    (re.compile(r"/Library/Developer/", re.I), "macOS Developer SDK path"),
    (re.compile(r"/System/Library/Frameworks/", re.I), "absolute macOS framework path"),
    (re.compile(r"/(?:Users|home)/runner/", re.I), "CI runner home path"),
    (re.compile(r"[A-Za-z]:[/\\](?:Users[/\\]runneradmin|a[/\\])", re.I), "Windows CI runner path"),
)


def _pe_rva_to_offset(rva: int, sections: list[tuple[int, int, int, int]]) -> int:
    for virtual_size, virtual_addr, raw_size, raw_ptr in sections:
        span = max(virtual_size, raw_size)
        if virtual_addr <= rva < virtual_addr + span:
            delta = rva - virtual_addr
            if delta < raw_size:
                return raw_ptr + delta
    raise ValueError(f"PE RVA 0x{rva:x} does not map to any section")


def _pe_read_cstr(data: bytes, offset: int) -> str:
    end = data.find(b"\x00", offset)
    if end == -1 or end == offset:
        raise ValueError(f"unterminated or empty PE import DLL name at offset 0x{offset:x}")
    return data[offset:end].decode("ascii")


def verify_windows_pe_binary(data: bytes, expected_arch: str) -> dict:
    if expected_arch not in PE_MACHINES:
        raise ValueError(f"unsupported expected Windows PE architecture: {expected_arch}")
    if len(data) < 64 or data[:2] != b"MZ":
        raise ValueError("release Windows binary missing MZ DOS header")
    pe_offset = struct.unpack_from("<I", data, 0x3C)[0]
    if pe_offset + 24 > len(data) or data[pe_offset : pe_offset + 4] != b"PE\x00\x00":
        raise ValueError("release Windows binary missing PE\\0\\0 signature")
    machine, num_sections, _ts, _sym_ptr, _num_syms, opt_hdr_size, characteristics = (
        struct.unpack_from("<HHIIIHH", data, pe_offset + 4)
    )
    if machine != PE_MACHINES[expected_arch]:
        raise ValueError(f"PE machine 0x{machine:04x} does not match {expected_arch}")
    if (characteristics & 0x0002) == 0 or (characteristics & 0x2000) != 0:
        raise ValueError(
            f"release Windows binary must be a PE executable image (characteristics=0x{characteristics:04x})"
        )
    opt_off = pe_offset + 24
    if opt_hdr_size < 128 or opt_off + opt_hdr_size > len(data):
        raise ValueError("release Windows binary optional header is truncated")
    magic = struct.unpack_from("<H", data, opt_off)[0]
    if magic != 0x20B:
        raise ValueError(f"release Windows binary must be PE32+ (got magic=0x{magic:04x})")
    image_base = struct.unpack_from("<Q", data, opt_off + 24)[0]
    num_rva_and_sizes = struct.unpack_from("<I", data, opt_off + 108)[0]
    if num_rva_and_sizes < 2:
        raise ValueError("release Windows binary missing PE Import Table data directory")

    sec_off = opt_off + opt_hdr_size
    if sec_off + num_sections * 40 > len(data):
        raise ValueError("release Windows binary section table is truncated")
    sections = []
    for i in range(num_sections):
        entry_off = sec_off + i * 40
        sections.append(struct.unpack_from("<IIII", data, entry_off + 8))

    imports: list[str] = []
    import_rva, import_size = struct.unpack_from("<II", data, opt_off + 112 + 8)
    if import_rva != 0 and import_size != 0:
        desc_off = _pe_rva_to_offset(import_rva, sections)
        while desc_off + 20 <= len(data):
            orig_first, ts, fwd, name_rva, first_thunk = struct.unpack_from(
                "<IIIII", data, desc_off
            )
            if orig_first == 0 and ts == 0 and fwd == 0 and name_rva == 0 and first_thunk == 0:
                break
            dll_name = _pe_read_cstr(data, _pe_rva_to_offset(name_rva, sections))
            imports.append(dll_name.lower())
            desc_off += 20

    if num_rva_and_sizes > 13:
        delay_rva, delay_size = struct.unpack_from("<II", data, opt_off + 112 + 13 * 8)
        if delay_rva != 0 and delay_size != 0:
            desc_off = _pe_rva_to_offset(delay_rva, sections)
            while desc_off + 32 <= len(data):
                attrs, dll_name_rva = struct.unpack_from("<II", data, desc_off)
                if attrs == 0 and dll_name_rva == 0:
                    break
                rva = dll_name_rva if (attrs & 1) != 0 else dll_name_rva - image_base
                dll_name = _pe_read_cstr(data, _pe_rva_to_offset(int(rva), sections))
                imports.append(dll_name.lower())
                desc_off += 32

    if not imports:
        raise ValueError("release Windows PE binary has no Import Directory entries")
    unique_imports = sorted(set(imports))
    disallowed = [
        dll
        for dll in unique_imports
        if dll not in WINDOWS_ALLOWED_IMPORT_DLLS
        and WINDOWS_ALLOWED_IMPORT_RE.fullmatch(dll) is None
    ]
    if disallowed:
        raise ValueError(
            "Windows release binary imports disallowed non-system DLLs: " + ", ".join(disallowed)
        )
    return {
        "architecture": expected_arch,
        "peMachine": machine,
        "pe32Plus": True,
        "imports": unique_imports,
    }


def verify_cmake_export_relocatable(root: Path) -> None:
    targets_cmake = root / "lib/cmake/workerlet/workerlet-targets.cmake"
    assert targets_cmake.is_file(), f"package is missing {targets_cmake}"
    for rel in (
        "lib/cmake/workerlet/workerlet-targets.cmake",
        "lib/cmake/workerlet/workerlet-config.cmake",
    ):
        cmake_file = root / rel
        if not cmake_file.is_file():
            continue
        text = cmake_file.read_text(encoding="utf-8")
        for pat, label in FORBIDDEN_CMAKE_EXPORT_PATTERNS:
            m = pat.search(text)
            assert m is None, f"{rel} leaked non-relocatable {label}: {m.group(0)}"


def main() -> None:
    source = Path.cwd()
    expected_platform = os.environ.get("WORKERLET_PACKAGE_PLATFORM", native_release_platform())
    expected_libc = "gnu" if expected_platform.startswith("linux-gnu-") else "musl"
    assert expected_platform == native_release_platform(libc=expected_libc), (
        "package target differs from native runner"
    )
    records = []
    for archive in sorted(
        [
            *source.glob("build/workerlet-*.tar.gz"),
            *source.glob("build/workerlet-*.zip"),
            *source.glob("build-musl/workerlet-*.tar.gz"),
            *source.glob("build-manylinux/workerlet-*.tar.gz"),
        ]
    ):
        extension = ".zip" if expected_platform.startswith("windows-") else ".tar.gz"
        assert archive.name.endswith("-" + expected_platform + extension), archive.name
        raw = archive.read_bytes()
        digest = hashlib.sha256(raw).hexdigest()
        sidecar = Path(str(archive) + ".sha256")
        fields = sidecar.read_text().split()
        assert fields[0].lower() == digest and fields[-1].lstrip("*") == archive.name
        scratch = Path(
            tempfile.mkdtemp(prefix="workerlet-beta-package-", dir=os.environ["RUNNER_TEMP"])
        )
        stem = archive.name[:-7] if archive.name.endswith(".tar.gz") else archive.stem
        if archive.suffix == ".zip":
            with zipfile.ZipFile(archive) as z:
                for info in z.infolist():
                    n = PurePosixPath(info.filename)
                    assert not n.is_absolute() and ".." not in n.parts and "\\" not in info.filename
                    assert (info.external_attr >> 16) & 0o170000 != 0o120000
                z.extractall(scratch)
        else:
            with tarfile.open(archive, "r:gz") as t:
                for info in t.getmembers():
                    n = PurePosixPath(info.name)
                    assert not n.is_absolute() and ".." not in n.parts and "\\" not in info.name
                    assert info.isfile() or info.isdir(), info.name
                t.extractall(scratch)
        roots = [p for p in scratch.iterdir() if p.is_dir()]
        assert len(roots) == 1
        root = roots[0]
        expected_version = re.search(
            r"project\(workerlet_runtime\s+VERSION\s+([^\s)]+)",
            (source / "CMakeLists.txt").read_text(encoding="utf-8"),
        )[1]
        info = (root / "share/workerlet/build-info.txt").read_text()
        assert (
            "commit=" + os.environ["PRODUCT_SHA"] in info
            and "treeClean=true" in info
            and "version=" + expected_version in info
        )
        validate_package_metadata(root, source, stem)
        verify_cmake_export_relocatable(root)
        facts = dict(line.split("=", 1) for line in info.splitlines() if "=" in line)
        compat = facts["compatibilityId"]
        assert compat.startswith("sha256:") and len(compat) == 71
        binaries = {}
        architecture_checks = {}
        suffix = ".exe" if os.name == "nt" else ""
        for name in ["workerlet", "workerlet-core", "workerlet-compile"]:
            p = root / "bin" / (name + suffix)
            assert p.is_file()
            data = p.read_bytes()
            if expected_platform.startswith("linux-musl-"):
                architecture_checks[name] = verify_linux_binary(
                    p, data, expected_platform.removeprefix("linux-musl-")
                )
            elif expected_platform.startswith("linux-gnu-"):
                architecture_checks[name] = verify_linux_manylinux_binary(
                    p, data, expected_platform.removeprefix("linux-gnu-")
                )
            elif expected_platform.startswith("darwin-"):
                architecture_checks[name] = verify_macos_binary(
                    data, expected_platform.removeprefix("darwin-")
                )
            elif expected_platform.startswith("windows-"):
                architecture_checks[name] = verify_windows_pe_binary(
                    data, expected_platform.removeprefix("windows-")
                )
            assert compat.encode() in data, (name, "embedded compatibility identity")
            binaries[name] = hashlib.sha256(data).hexdigest()
            if name == "workerlet-compile":
                v = subprocess.run(
                    [str(p), "--print-compatibility-id"], capture_output=True, timeout=20
                )
                assert v.returncode == 0 and v.stdout.decode().strip() == compat
        sbom = root / "share/workerlet/SBOM.spdx.json"
        openssl_report = os.environ.get("WORKERLET_OPENSSL_PROVIDER_REPORT", "").strip()
        cares_report = os.environ.get("WORKERLET_CARES_PROVIDER_REPORT", "").strip()
        assert openssl_report and cares_report, (
            "WORKERLET_OPENSSL_PROVIDER_REPORT and WORKERLET_CARES_PROVIDER_REPORT are required"
        )
        provider_evidence = verify_release_providers(
            root,
            source,
            expected_platform,
            openssl_install_report=Path(openssl_report),
            cares_install_report=Path(cares_report),
        )
        records.append(
            dict(
                archive=str(archive.relative_to(source)),
                sha256=digest,
                bytes=len(raw),
                sbomSHA256=hashlib.sha256(sbom.read_bytes()).hexdigest(),
                nativeProvidersSHA256=provider_evidence["nativeProvidersSHA256"],
                nativeProviders=provider_evidence["nativeProviders"],
                sourceCommit=os.environ["PRODUCT_SHA"],
                platform=expected_platform,
                binaryArchitectureChecks=architecture_checks,
                binaries=binaries,
                metadataValidatorPassed=True,
            )
        )
    assert len(records) == 1, records
    Path(os.environ.get("WORKERLET_PACKAGE_REVIEW_OUT", "beta-package-review.json")).write_text(
        json.dumps(dict(complete=True, records=records, publicationPerformed=False), indent=2)
        + "\n"
    )
    print(json.dumps(records, indent=2))


if __name__ == "__main__":
    main()
