#!/usr/bin/env python3
"""Fast unit controls for tools/package_sbom.py generate and validate paths."""

import json
import os
from pathlib import Path
import re
import shutil
import stat
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import package_sbom  # noqa: E402


def _repo_metadata():
    cmake_text = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    ver_match = re.search(r"project\(workerlet_runtime\s+VERSION\s+([0-9.]+)\s", cmake_text)
    if not ver_match:
        raise AssertionError("cannot read workerlet version from CMakeLists.txt")
    baseline = json.loads((ROOT / "docs/data/txiki-upgrade-baseline.json").read_text("utf-8"))
    return {
        "version": ver_match.group(1),
        "quickjs_commit": baseline["quickjs"]["commit"],
        "overlay_key": baseline["overlay"]["key"],
        "overlay_manifest": baseline["overlay"]["manifest"],
    }


class PackageSbomUnitTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.meta = _repo_metadata()
        cls.build_id = "sha256:" + ("a" * 64)
        cls.compat_id = "sha256:" + ("b" * 64)
        cls.commit = "c" * 40
        cls.commit_date = "2026-04-15T00:00:00Z"
        cls.basename = f"workerlet-{cls.meta['version']}-linux-musl-x86_64"

    def _stage_minimal_package(self, prefix: Path):
        (prefix / "include/workerlet").mkdir(parents=True, exist_ok=True)
        (prefix / "share/workerlet").mkdir(parents=True, exist_ok=True)
        (prefix / "share/licenses/workerlet/zlib").mkdir(parents=True, exist_ok=True)
        (prefix / "share/doc/workerlet/docs/guides").mkdir(parents=True, exist_ok=True)

        (prefix / "include/workerlet/runtime.h").write_text("/* public header */\n", "utf-8")
        (prefix / "share/licenses/workerlet/LICENSE").write_text("Apache-2.0\n", "utf-8")
        (prefix / "share/licenses/workerlet/zlib/LICENSE").write_text("Zlib license\n", "utf-8")
        shutil.copyfile(
            ROOT / "docs/guides/install-packages.md",
            prefix / "share/doc/workerlet/docs/guides/install-packages.md",
        )
        (prefix / "share/workerlet/native-providers.json").write_text(
            json.dumps({"schema": "workerlet-native-providers-v1", "providers": {}}, indent=2)
            + "\n",
            encoding="utf-8",
        )
        (prefix / "share/workerlet/build-info.txt").write_text(
            "\n".join(
                [
                    "workerlet-build-info-v1",
                    f"version={self.meta['version']}",
                    f"commit={self.commit}",
                    f"commitDate={self.commit_date}",
                    f"buildId={self.build_id}",
                    f"compatibilityId={self.compat_id}",
                    "compilerId=GNU",
                    "compilerVersion=13.2.0",
                    "targetTriple=x86_64-unknown-Linux",
                    "featureFlags=worker=OFF host=OFF asan=OFF ubsan=OFF tsan=OFF",
                    "cmakeBuildType=Release",
                    "--- build provenance record (v1) ---",
                    "schema=workerlet-build-provenance-v1",
                ]
            )
            + "\n",
            encoding="utf-8",
        )

    def _generate(self, prefix: Path):
        package_sbom.generate_package_artifacts(
            prefix=prefix,
            sbom_name=self.basename,
            version=self.meta["version"],
            build_id=self.build_id,
            compat_id=self.compat_id,
            commit=self.commit,
            commit_date=self.commit_date,
            quickjs_commit=self.meta["quickjs_commit"],
            overlay_key=self.meta["overlay_key"],
            overlay_manifest=self.meta["overlay_manifest"],
            source_dir=ROOT,
        )

    def _validate(self, prefix: Path):
        return package_sbom.validate_package_metadata(prefix, ROOT, self.basename)

    def _try_symlink(self, target: Path, link_path: Path, *, target_is_directory: bool = False):
        try:
            os.symlink(target, link_path, target_is_directory=target_is_directory)
            return True
        except OSError as exc:
            if getattr(exc, "winerror", None) == 1314:
                return False
            raise

    def test_generate_and_validate_positive_control(self):
        with tempfile.TemporaryDirectory() as tmp:
            prefix = Path(tmp) / self.basename
            self._stage_minimal_package(prefix)

            rc_gen = package_sbom.main(
                [
                    "generate",
                    "--prefix",
                    str(prefix),
                    "--name",
                    self.basename,
                    "--version",
                    self.meta["version"],
                    "--build-id",
                    self.build_id,
                    "--compat-id",
                    self.compat_id,
                    "--commit",
                    self.commit,
                    "--commit-date",
                    self.commit_date,
                    "--quickjs-commit",
                    self.meta["quickjs_commit"],
                    "--overlay-key",
                    self.meta["overlay_key"],
                    "--overlay-manifest",
                    self.meta["overlay_manifest"],
                    "--source-dir",
                    str(ROOT),
                ]
            )
            self.assertEqual(rc_gen, 0)

            rc_val = package_sbom.main(
                [
                    "validate",
                    "--root",
                    str(prefix),
                    "--source",
                    str(ROOT),
                    "--basename",
                    self.basename,
                ]
            )
            self.assertEqual(rc_val, 0)

            sbom = json.loads((prefix / "share/workerlet/SBOM.spdx.json").read_text("utf-8"))
            by_name = {entry["fileName"]: entry for entry in sbom["files"]}
            self.assertEqual(
                by_name["/share/licenses/workerlet/LICENSE"]["licenseConcluded"], "Apache-2.0"
            )
            self.assertEqual(
                by_name["/share/licenses/workerlet/zlib/LICENSE"]["licenseConcluded"], "Zlib"
            )

    def test_rejects_live_file_symlink_in_generate_and_validate(self):
        with tempfile.TemporaryDirectory() as tmp:
            outside = Path(tmp) / "outside.txt"
            outside.write_text("external payload\n", encoding="utf-8")

            prefix = Path(tmp) / self.basename
            self._stage_minimal_package(prefix)
            link_path = prefix / "include/workerlet/live-link.h"
            if self._try_symlink(outside, link_path):
                with self.assertRaisesRegex(package_sbom.PackageMetadataError, "symlink"):
                    self._generate(prefix)
                link_path.unlink()
                self._generate(prefix)
                self._try_symlink(outside, link_path)
                with self.assertRaisesRegex(package_sbom.PackageMetadataError, "symlink"):
                    self._validate(prefix)
            else:
                # Fallback when running on Windows without symlink creation privilege.
                link_path.write_text("placeholder\n", encoding="utf-8")
                resolved_link = link_path.resolve()
                real_islink = os.path.islink

                def fake_islink(p):
                    return Path(p).resolve() == resolved_link or real_islink(p)

                with mock.patch("package_sbom.os.path.islink", side_effect=fake_islink):
                    with self.assertRaisesRegex(package_sbom.PackageMetadataError, "symlink"):
                        self._generate(prefix)

    def test_rejects_broken_symlink_in_generate_and_validate(self):
        with tempfile.TemporaryDirectory() as tmp:
            missing_target = Path(tmp) / "does-not-exist.txt"
            prefix = Path(tmp) / self.basename
            self._stage_minimal_package(prefix)
            broken_link = prefix / "include/workerlet/dangling.h"
            if self._try_symlink(missing_target, broken_link):
                with self.assertRaisesRegex(package_sbom.PackageMetadataError, "symlink"):
                    self._generate(prefix)
                broken_link.unlink()
                self._generate(prefix)
                self._try_symlink(missing_target, broken_link)
                with self.assertRaisesRegex(package_sbom.PackageMetadataError, "symlink"):
                    self._validate(prefix)
            else:
                self._generate(prefix)
                broken_link.write_text("placeholder\n", encoding="utf-8")
                resolved_broken = broken_link.resolve()
                real_lstat = os.lstat

                class FakeLinkStat:
                    st_mode = stat.S_IFLNK | 0o777
                    st_size = 0

                def fake_lstat(p):
                    return FakeLinkStat() if Path(p).resolve() == resolved_broken else real_lstat(p)

                with mock.patch("package_sbom.os.lstat", side_effect=fake_lstat):
                    with self.assertRaisesRegex(package_sbom.PackageMetadataError, "symlink"):
                        self._validate(prefix)

    def test_rejects_directory_symlink_in_generate_and_validate(self):
        with tempfile.TemporaryDirectory() as tmp:
            outside_dir = Path(tmp) / "outside-dir"
            outside_dir.mkdir()
            (outside_dir / "leak.txt").write_text("secret\n", encoding="utf-8")
            prefix = Path(tmp) / self.basename
            self._stage_minimal_package(prefix)
            dir_link = prefix / "share/doc/workerlet/linked-dir"
            if self._try_symlink(outside_dir, dir_link, target_is_directory=True):
                with self.assertRaisesRegex(package_sbom.PackageMetadataError, "symlink"):
                    self._generate(prefix)
                dir_link.unlink()
                self._generate(prefix)
                self._try_symlink(outside_dir, dir_link, target_is_directory=True)
                with self.assertRaisesRegex(package_sbom.PackageMetadataError, "symlink"):
                    self._validate(prefix)

    def test_rejects_special_non_regular_file(self):
        with tempfile.TemporaryDirectory() as tmp:
            prefix = Path(tmp) / self.basename
            self._stage_minimal_package(prefix)
            if hasattr(os, "mkfifo"):
                fifo_path = prefix / "include/workerlet/fifo-entry"
                os.mkfifo(fifo_path)
                with self.assertRaisesRegex(package_sbom.PackageMetadataError, "non-regular file"):
                    self._generate(prefix)
                fifo_path.unlink()
                self._generate(prefix)
                os.mkfifo(fifo_path)
                with self.assertRaisesRegex(package_sbom.PackageMetadataError, "non-regular file"):
                    self._validate(prefix)
            else:
                fake_fifo = (prefix / "include/workerlet/runtime.h").resolve()
                real_lstat = os.lstat

                class FakeFifoStat:
                    st_mode = stat.S_IFIFO | 0o644
                    st_size = 0

                def fake_lstat(p):
                    return FakeFifoStat() if Path(p).resolve() == fake_fifo else real_lstat(p)

                with mock.patch("package_sbom.os.lstat", side_effect=fake_lstat):
                    with self.assertRaisesRegex(
                        package_sbom.PackageMetadataError, "non-regular file"
                    ):
                        self._generate(prefix)

                self._generate(prefix)
                with mock.patch("package_sbom.os.lstat", side_effect=fake_lstat):
                    with self.assertRaisesRegex(
                        package_sbom.PackageMetadataError, "(non-regular file|not a file)"
                    ):
                        self._validate(prefix)

    def test_rejects_unmapped_third_party_license_in_generate_and_validate(self):
        with tempfile.TemporaryDirectory() as tmp:
            prefix = Path(tmp) / self.basename
            self._stage_minimal_package(prefix)
            unmapped_dir = prefix / "share/licenses/workerlet/unmapped-vendor"
            unmapped_dir.mkdir(parents=True, exist_ok=True)
            unmapped_file = unmapped_dir / "LICENSE"
            unmapped_file.write_text("Proprietary-Custom\n", encoding="utf-8")

            with self.assertRaisesRegex(
                package_sbom.PackageMetadataError, "unmapped third-party license"
            ):
                self._generate(prefix)

            with self.assertRaisesRegex(
                package_sbom.PackageMetadataError, "unmapped third-party license"
            ):
                package_sbom._file_license_concluded(
                    "share/licenses/workerlet/unmapped-vendor/LICENSE", set()
                )

    def test_validate_rejects_tampered_file_and_missing_relationship(self):
        with tempfile.TemporaryDirectory() as tmp:
            prefix = Path(tmp) / self.basename
            self._stage_minimal_package(prefix)
            self._generate(prefix)
            self._validate(prefix)

            sbom_path = prefix / "share/workerlet/SBOM.spdx.json"
            original_sbom = sbom_path.read_text(encoding="utf-8")
            mutated = json.loads(original_sbom)
            mutated["relationships"].pop()
            sbom_path.write_text(json.dumps(mutated, indent=2) + "\n", encoding="utf-8")
            with self.assertRaisesRegex(package_sbom.PackageMetadataError, "relationship"):
                self._validate(prefix)
            sbom_path.write_text(original_sbom, encoding="utf-8")

            (prefix / "include/workerlet/runtime.h").write_text(
                "/* tampered */\n", encoding="utf-8"
            )
            with self.assertRaisesRegex(package_sbom.PackageMetadataError, "(size|checksum)"):
                self._validate(prefix)

    def test_validate_rejects_symlink_package_root(self):
        with tempfile.TemporaryDirectory() as tmp:
            prefix = Path(tmp) / self.basename
            self._stage_minimal_package(prefix)
            self._generate(prefix)
            root_link = Path(tmp) / f"{self.basename}-link"
            if not self._try_symlink(prefix, root_link, target_is_directory=True):
                with mock.patch("package_sbom.os.path.islink", return_value=True):
                    with self.assertRaisesRegex(
                        package_sbom.PackageMetadataError, "package root must not be a symlink"
                    ):
                        self._validate(prefix)
                return
            with self.assertRaisesRegex(
                package_sbom.PackageMetadataError, "package root must not be a symlink"
            ):
                self._validate(root_link)


if __name__ == "__main__":
    unittest.main()
