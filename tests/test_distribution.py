"""Distribution boundary regressions; run with Python's unittest, not mcpp."""

import hashlib
import importlib.util
from pathlib import Path
import json
import sys
import tempfile
import unittest


SCRIPT = Path(__file__).resolve().parents[1] / ".github/scripts/build_pages.py"
SPEC = importlib.util.spec_from_file_location("build_pages", SCRIPT)
PAGES = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(PAGES)
sys.path.insert(0, str(SCRIPT.parent))
import build_repositories as REPOSITORIES
import package_desktop as DESKTOP
import package_linux as LINUX


def release(tag, *, draft=False, prerelease=False, assets=()):
    return {
        "tag_name": tag,
        "draft": draft,
        "prerelease": prerelease,
        "assets": [{"name": name} for name in assets],
    }


class DistributionBoundaries(unittest.TestCase):
    def test_stable_repository_excludes_drafts_and_prereleases_and_sorts_versions(self):
        entries = [
            release("v1.9.0"),
            release("v1.10.0"),
            release("v2.0.0", draft=True),
            release("v3.0.0", prerelease=True),
            release("v4.0.0-rc.1"),
            release("v01.0.0"),
        ]
        self.assertEqual([item["tag_name"] for item in PAGES.stable_releases(entries)], ["v1.10.0", "v1.9.0"])

    def test_duplicate_stable_versions_are_rejected(self):
        with self.assertRaisesRegex(ValueError, "Duplicate stable release"):
            PAGES.stable_releases([release("v1.0.0"), release("v1.0.0")])

    def test_checksums_reject_traversal_duplicates_empty_and_malformed_entries(self):
        digest = "a" * 64
        for text in (
            "",
            f"{digest}  ../package.deb\n",
            f"{digest}  /package.deb\n",
            f"{digest}  package.deb\n{digest}  package.deb\n",
            "broken checksum\n",
        ):
            with self.subTest(text=text), self.assertRaises(ValueError):
                PAGES.parse_checksums(text)
        self.assertEqual(
            PAGES.parse_checksums(f"{digest}  paniterm-1.0.0-linux-amd64.deb\n"),
            {"paniterm-1.0.0-linux-amd64.deb": digest},
        )

    def test_tampered_empty_and_symlinked_packages_cannot_be_published(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            package = root / "package.deb"
            original = b"original released package"
            package.write_bytes(original)
            digest = hashlib.sha256(original).hexdigest()
            package.write_bytes(b"modified release asset")
            with self.assertRaisesRegex(ValueError, "checksum mismatch"):
                PAGES.verify_package(package, digest)
            package.write_bytes(b"")
            with self.assertRaisesRegex(ValueError, "Missing, empty or symlinked"):
                PAGES.verify_package(package, digest)
            package.write_bytes(original)
            link = root / "link.deb"
            link.symlink_to(package)
            with self.assertRaisesRegex(ValueError, "symlinked"):
                PAGES.verify_package(link, digest)

    def test_incomplete_native_release_is_rejected_before_download(self):
        with tempfile.TemporaryDirectory() as temporary:
            entries = [release("v1.0.0", assets=["paniterm-1.0.0-linux-amd64.deb", "SHA256SUMS"])]
            with self.assertRaisesRegex(ValueError, "Incomplete deb/rpm release"):
                PAGES.collect_releases("owner/repository", entries, Path(temporary))

    def test_native_release_without_checksums_is_rejected_before_download(self):
        with tempfile.TemporaryDirectory() as temporary:
            entries = [release("v1.0.0", assets=["paniterm-1.0.0-linux-amd64.deb", "paniterm-1.0.0-linux-x86_64.rpm"])]
            with self.assertRaisesRegex(ValueError, "Missing SHA256SUMS"):
                PAGES.collect_releases("owner/repository", entries, Path(temporary))

    def test_legacy_panicle_releases_are_skipped_by_collect_releases(self):
        with tempfile.TemporaryDirectory() as temporary:
            entries = [release("v0.2.1", assets=["panicle-0.2.1-linux-amd64.deb", "panicle-0.2.1-linux-x86_64.rpm", "SHA256SUMS"])]
            self.assertEqual(PAGES.collect_releases("Paniterm/Paniterm", entries, Path(temporary)), [])

    def test_render_site_outputs_one_line_setup_script_and_no_unreplaced_tokens(self):
        with tempfile.TemporaryDirectory() as temporary:
            output = Path(temporary) / "site"
            output.mkdir()
            fingerprint = "A" * 40
            sample = release(
                "v0.2.2",
                assets=[
                    "paniterm-0.2.2-linux-x86_64.tar.gz",
                    "paniterm-0.2.2-linux-x86_64.AppImage",
                    "paniterm-0.2.2-linux-amd64.deb",
                    "paniterm-0.2.2-linux-x86_64.rpm",
                    "paniterm-0.2.2-windows-x86_64.zip",
                    "paniterm-0.2.2-windows-x86_64.exe",
                    "paniterm-0.2.2-macos-arm64.dmg",
                    "SHA256SUMS",
                ],
            )
            sample["downloads"] = [a["name"] for a in sample["assets"] if a["name"] != "SHA256SUMS"]
            PAGES.render_site(
                "Paniterm/Paniterm",
                "https://paniterm.github.io/Paniterm",
                [sample],
                output,
                fingerprint,
            )
            self.assertTrue((output / "paniterm.asc").is_file())
            self.assertTrue((output / "setup-repo.sh").is_file())
            script = (output / "setup-repo.sh").read_text(encoding="utf-8")
            index = (output / "index.html").read_text(encoding="utf-8")
            self.assertIn('DEFAULT_BASE_URL="https://paniterm.github.io/Paniterm"', script)
            self.assertIn(f'EXPECTED_FINGERPRINT="{fingerprint}"', script)
            self.assertIn("curl -fsSL https://paniterm.github.io/Paniterm/setup-repo.sh | sudo bash", index)
            for token in ("@BASE_URL@", "@REPOSITORY@", "@FINGERPRINT@", "@LATEST_VERSION@", "@VERSION_TAG@"):
                self.assertNotIn(token, script)
                self.assertNotIn(token, index)
            for asset in ("icon.svg", "favicon.ico", "icon-256.png"):
                self.assertTrue((output / asset).is_file() and (output / asset).stat().st_size > 0, asset)


class NativePackageBoundaries(unittest.TestCase):
    def test_prereleases_sort_before_final_native_versions(self):
        self.assertEqual(LINUX.package_versions("1.2.3-rc.1"), ("1.2.3~rc.1-1", "1.2.3~rc.1", "1"))
        self.assertEqual(LINUX.package_versions("1.2.3"), ("1.2.3-1", "1.2.3", "1"))
        with self.assertRaisesRegex(RuntimeError, "Invalid manifest SemVer"):
            LINUX.package_versions("1.2.3-01")

    def test_unstable_asset_cannot_enter_stable_repository(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "paniterm-1.2.3-rc.1-linux-amd64.deb").write_bytes(b"untrusted asset")
            with self.assertRaisesRegex(RuntimeError, "Prerelease cannot enter"):
                REPOSITORIES.collect_assets(root)

    def test_escaping_dangling_and_external_payload_paths_are_rejected(self):
        for change, message in (
            ({"/opt/paniterm/lib/libc.so.6": (0, "../../../../etc/shadow")}, "Escaping package symlink"),
            ({"/opt/paniterm/lib/libc.so.6": (0, "missing.so")}, "dangling payload file"),
            ({"/usr/local/bin/paniterm": (4, "")}, "Unexpected installed path"),
        ):
            with self.subTest(change=change):
                files = {name: (1, "") for name in REPOSITORIES.REQUIRED_FILES}
                files.update(change)
                with self.assertRaisesRegex(RuntimeError, message):
                    REPOSITORIES.check_payload(files, "test package")

    def test_refresh_metadata_updates_stripped_library_checksums(self):
        with tempfile.TemporaryDirectory() as temporary:
            tree = Path(temporary)
            (tree / "lib").mkdir()
            lib_file = tree / "lib/libdemo.so.1"
            lib_file.write_bytes(b"stripped-shared-lib")
            (tree / "paniterm").write_bytes(b"#!/bin/sh\n")
            (tree / "run.sh").write_bytes(b"#!/bin/sh\n")
            (tree / "LICENSE").write_bytes(b"Apache-2.0\n")
            (tree / "mcpp-package.json").write_text(
                json.dumps({
                    "name": "paniterm",
                    "files": [{"leg": "x86_64-linux-gnu", "path": "lib/libdemo.so.1", "role": "library", "sha256": "stale"}],
                }),
                encoding="utf-8",
            )
            DESKTOP.refresh_metadata(tree, ["LICENSE"])
            updated = json.loads((tree / "mcpp-package.json").read_text(encoding="utf-8"))
            by_path = {entry["path"]: entry["sha256"] for entry in updated["files"]}
            self.assertEqual(by_path["lib/libdemo.so.1"], hashlib.sha256(b"stripped-shared-lib").hexdigest())
            self.assertEqual(by_path["LICENSE"], hashlib.sha256(b"Apache-2.0\n").hexdigest())

    def test_pages_labels_cover_all_desktop_and_installer_formats(self):
        for suffix in (
            "linux-x86_64.AppImage",
            "linux-x86_64.tar.gz",
            "linux-amd64.deb",
            "linux-x86_64.rpm",
            "windows-x86_64.exe",
            "windows-x86_64.zip",
            "macos-arm64.dmg",
        ):
            self.assertIn(suffix, PAGES.LABELS)


if __name__ == "__main__":
    unittest.main()
