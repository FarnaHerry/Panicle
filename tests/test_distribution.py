"""Distribution boundary regressions; run with Python's unittest, not mcpp."""

import hashlib
import importlib.util
from pathlib import Path
import sys
import tempfile
import unittest


SCRIPT = Path(__file__).resolve().parents[1] / ".github/scripts/build_pages.py"
SPEC = importlib.util.spec_from_file_location("build_pages", SCRIPT)
PAGES = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(PAGES)
sys.path.insert(0, str(SCRIPT.parent))
import build_repositories as REPOSITORIES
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
            PAGES.parse_checksums(f"{digest}  panicle-1.0.0-linux-amd64.deb\n"),
            {"panicle-1.0.0-linux-amd64.deb": digest},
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
            entries = [release("v1.0.0", assets=["panicle-1.0.0-linux-amd64.deb", "SHA256SUMS"])]
            with self.assertRaisesRegex(ValueError, "Incomplete deb/rpm release"):
                PAGES.collect_releases("owner/repository", entries, Path(temporary))

    def test_native_release_without_checksums_is_rejected_before_download(self):
        with tempfile.TemporaryDirectory() as temporary:
            entries = [release("v1.0.0", assets=["panicle-1.0.0-linux-amd64.deb", "panicle-1.0.0-linux-x86_64.rpm"])]
            with self.assertRaisesRegex(ValueError, "Missing SHA256SUMS"):
                PAGES.collect_releases("owner/repository", entries, Path(temporary))


class NativePackageBoundaries(unittest.TestCase):
    def test_prereleases_sort_before_final_native_versions(self):
        self.assertEqual(LINUX.package_versions("1.2.3-rc.1"), ("1.2.3~rc.1-1", "1.2.3~rc.1", "1"))
        self.assertEqual(LINUX.package_versions("1.2.3"), ("1.2.3-1", "1.2.3", "1"))
        with self.assertRaisesRegex(RuntimeError, "Invalid manifest SemVer"):
            LINUX.package_versions("1.2.3-01")

    def test_unstable_asset_cannot_enter_stable_repository(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "panicle-1.2.3-rc.1-linux-amd64.deb").write_bytes(b"untrusted asset")
            with self.assertRaisesRegex(RuntimeError, "Prerelease cannot enter"):
                REPOSITORIES.collect_assets(root)

    def test_escaping_dangling_and_external_payload_paths_are_rejected(self):
        for change, message in (
            ({"/opt/panicle/lib/libc.so.6": (0, "../../../../etc/shadow")}, "Escaping package symlink"),
            ({"/opt/panicle/lib/libc.so.6": (0, "missing.so")}, "dangling payload file"),
            ({"/usr/local/bin/panicle": (4, "")}, "Unexpected installed path"),
        ):
            with self.subTest(change=change):
                files = {name: (1, "") for name in REPOSITORIES.REQUIRED_FILES}
                files.update(change)
                with self.assertRaisesRegex(RuntimeError, message):
                    REPOSITORIES.check_payload(files, "test package")


if __name__ == "__main__":
    unittest.main()
