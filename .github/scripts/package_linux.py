"""Produce the official Paniterm Debian and RPM packages (`mcpp --mode system`)."""

import argparse
import json
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import tempfile
import tomllib

from package_desktop import linux_runtime, linux_system_runtime, refresh_metadata, require_file, verify_tree


SEMVER = re.compile(
    r"(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)"
    r"(?:-([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*))?"
    r"(?:\+([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*))?\Z"
)


def parse_version(version: str) -> tuple[str, str, str]:
    match = SEMVER.fullmatch(version)
    if not match or any(part.isdigit() and len(part) > 1 and part[0] == "0"
                        for part in (match[4] or "").split(".")):
        raise RuntimeError(f"Invalid manifest SemVer: {version!r}")
    return ".".join(match.group(1, 2, 3)), match[4] or "", match[5] or ""


def package_versions(version: str) -> tuple[str, str, str]:
    """Return Debian Version, RPM Version, RPM Release (nfpm revision 1)."""
    base, prerelease, metadata = parse_version(version)
    debian = base + ("~" + prerelease if prerelease else "") + ("+" + metadata if metadata else "")
    rpm = base + ("~" + prerelease.replace("-", "_") if prerelease else "")
    rpm += "+" + metadata.replace("-", "_") if metadata else ""
    return debian + "-1", rpm, "1"


def collect_legal_files(root: Path) -> list[str]:
    return ["LICENSE", "NOTICE"] + sorted(
        path.relative_to(root).as_posix()
        for path in (root / "licenses").glob("*.txt")
        if path.is_file()
    )


def prepare_stage(root: Path, stage: Path) -> None:
    """Called only by the native packaging pass, before plugin enumeration."""
    if not stage.is_dir():
        raise RuntimeError(f"mcpp did not provide a staged runtime directory: {stage}")
    verify_tree(stage)
    metadata = json.loads(require_file(stage / "mcpp-package.json").read_text(encoding="utf-8"))
    if metadata.get("mode") != "system":
        raise RuntimeError("Native Linux packages require mcpp --mode system")
    launcher_path = require_file(stage / "paniterm")
    if 'export HUXERUI_RESOURCES_DIR="$here/bin/paniterm.resources"' not in launcher_path.read_text(encoding="utf-8"):
        linux_system_runtime(stage)
    legal_files = collect_legal_files(root)
    for relative in legal_files:
        source = require_file(root / relative)
        destination = stage / relative
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.write_bytes(source.read_bytes())
    require_file(stage / "bin/paniterm.resources/huxerui/resources.bin")
    launcher = require_file(stage / "paniterm").read_text(encoding="utf-8")
    if ('HUXERUI_RESOURCES_DIR="$here/bin/paniterm.resources"' not in launcher
            or '"$here/bin/paniterm"' not in launcher):
        raise RuntimeError("Native launcher does not resolve its program and resources")
    for path in stage.rglob("*"):
        if not path.is_file() or path.is_symlink():
            continue
        with path.open("rb") as stream:
            if stream.read(4) != b"\x7fELF":
                continue
        dynamic = subprocess.check_output(["readelf", "--dynamic", str(path)], text=True)
        for value in re.findall(r"\((?:RPATH|RUNPATH)\).*?\[([^]]*)\]", dynamic):
            if any(entry and not entry.startswith("$ORIGIN") for entry in value.split(":")):
                raise RuntimeError(f"Non-relocatable runtime search path in {path}: {value}")
    refresh_metadata(stage, legal_files)
    verify_tree(stage)


def stage_linux_theme_icons(root: Path, stage: Path) -> list[str]:
    icons = [
        ("platform/linux/package/paniterm.svg", "share/icons/hicolor/scalable/apps/paniterm.svg"),
        ("resources/images/app_icon@2x.png", "share/icons/hicolor/256x256/apps/paniterm.png"),
    ]
    staged: list[str] = []
    for src_rel, dst_rel in icons:
        src = require_file(root / src_rel)
        dst = stage / dst_rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, dst)
        staged.append(dst_rel)
    return staged


def prepare_appimage_stage(root: Path, stage: Path) -> None:
    """Prepare `mcpp pack --mode self-contained` stage tree for AppImage bundling."""
    if not stage.is_dir():
        raise RuntimeError(f"mcpp did not provide a staged runtime directory: {stage}")
    verify_tree(stage)
    metadata = json.loads(require_file(stage / "mcpp-package.json").read_text(encoding="utf-8"))
    if metadata.get("mode") != "self-contained":
        raise RuntimeError("Paniterm AppImage requires mcpp --mode self-contained")
    launcher_path = require_file(stage / "paniterm")
    if 'export HUXERUI_RESOURCES_DIR="$here/bin/paniterm.resources"' not in launcher_path.read_text(encoding="utf-8"):
        linux_runtime(stage, verbose=False)
    legal_files = collect_legal_files(root)
    for relative in legal_files:
        source = require_file(root / relative)
        destination = stage / relative
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.write_bytes(source.read_bytes())
    staged_icons = stage_linux_theme_icons(root, stage)
    require_file(stage / "bin/paniterm.resources/huxerui/resources.bin")
    refresh_metadata(stage, [*legal_files, *staged_icons])
    verify_tree(stage)


def validate_appimage(path: Path, version: str) -> None:
    path = require_file(path).resolve()
    path.chmod(path.stat().st_mode | 0o755)
    with path.open("rb") as stream:
        header = stream.read(12)
    if header[:4] != b"\x7fELF" or header[8:11] != b"AI\x02":
        raise RuntimeError(f"Invalid type-2 AppImage header: {path}")
    env = os.environ.copy()
    env["APPIMAGE_EXTRACT_AND_RUN"] = "1"
    with tempfile.TemporaryDirectory(prefix="paniterm-appimage-verify-") as temporary:
        subprocess.run(
            [str(path), "--appimage-extract"],
            cwd=temporary,
            env=env,
            check=True,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        extracted = Path(temporary) / "squashfs-root"
        for rel in (
            "AppRun",
            "Paniterm.desktop",
            "Paniterm.svg",
            ".DirIcon",
            "paniterm",
            "bin/paniterm",
            "bin/paniterm.resources/huxerui/resources.bin",
            "share/icons/hicolor/scalable/apps/paniterm.svg",
            "share/icons/hicolor/256x256/apps/paniterm.png",
            "lib/ld-linux-x86-64.so.2",
            "lib/libgtk-4.so.1",
            "LICENSE",
            "NOTICE",
        ):
            require_file(extracted / rel)
        desktop = (extracted / "Paniterm.desktop").read_text(encoding="utf-8")
        if "Name=Paniterm" not in desktop or f"X-AppImage-Version={version}" not in desktop:
            raise RuntimeError(f"Unexpected Paniterm.desktop content in AppImage:\n{desktop}")
    output = subprocess.check_output([str(path), "version"], env=env, text=True)
    if f"paniterm {version}" not in output:
        raise RuntimeError(f"AppImage CLI version check failed: {output!r}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile", default="release", help="Existing mcpp build profile (default: release)")
    parser.add_argument("--prepare-stage", action="store_true",
                        help="Build-hook mode: prepare MCPP_PACK_STAGE_DIR before deb/rpm runs")
    parser.add_argument("--prepare-appimage-stage", action="store_true",
                        help="Build-hook mode: prepare MCPP_PACK_STAGE_DIR before appimagetool runs")
    args = parser.parse_args()
    if platform.system() != "Linux" or platform.machine() not in {"x86_64", "amd64"}:
        raise RuntimeError("Linux native packages require a Linux x86_64 build host")
    root = Path(os.environ["MCPP_MANIFEST_DIR"]) if (args.prepare_stage or args.prepare_appimage_stage) else Path.cwd()
    manifest = tomllib.loads((root / "mcpp.toml").read_text(encoding="utf-8"))
    package = manifest["package"]
    version = package["version"]
    versions = package_versions(version)
    if args.prepare_stage:
        stage = os.environ.get("MCPP_PACK_STAGE_DIR")
        if not stage:
            raise RuntimeError("--prepare-stage is only valid inside the mcpp packaging pass")
        prepare_stage(root, Path(stage))
        return
    if args.prepare_appimage_stage:
        stage = os.environ.get("MCPP_PACK_STAGE_DIR")
        if not stage:
            raise RuntimeError("--prepare-appimage-stage is only valid inside the mcpp packaging pass")
        prepare_appimage_stage(root, Path(stage))
        return
    authors = package.get("authors", [])
    if not authors or not re.fullmatch(r"[^<>\r\n]+ <[^<>\s]+@[^<>\s]+>", authors[0]):
        raise RuntimeError("[package] authors must start with the authoritative maintainer name and email")
    require_file(root / "platform/linux/package/paniterm.svg")
    dist = root / "dist"
    dist.mkdir(exist_ok=True)
    from build_repositories import validate_deb, validate_rpm

    for kind, architecture, normalized, validate in (
        ("deb", "amd64", versions[0].removesuffix("-1"), validate_deb),
        ("rpm", "x86_64", versions[1], validate_rpm),
    ):
        output = dist / f"paniterm-{version}-linux-{architecture}.{kind}"
        environment = os.environ.copy()
        environment["PANITERM_NATIVE_PACKAGE_VERSION"] = normalized
        result = subprocess.run(
            ["mcpp", "pack", "paniterm", "--profile", args.profile, "--mode", "system",
             "--pkg-format", kind, "--message-format", "json"],
            env=environment, check=True, stdout=subprocess.PIPE, text=True,
        )
        artifacts = json.loads(result.stdout)["data"]["artifacts"]
        if len(artifacts) != 1 or artifacts[0]["format"] != kind:
            raise RuntimeError(f"mcpp did not report one native {kind} package: {artifacts}")
        packed = require_file(Path(artifacts[0]["path"]))
        shutil.copy2(packed, output)
        validate(require_file(output), version)
        print(output)

    appimage_output = dist / f"paniterm-{version}-linux-x86_64.AppImage"
    result = subprocess.run(
        ["mcpp", "pack", "paniterm", "--profile", args.profile, "--mode", "self-contained",
         "--pkg-format", "appimage", "--message-format", "json"],
        check=True, stdout=subprocess.PIPE, text=True,
    )
    artifacts = json.loads(result.stdout)["data"]["artifacts"]
    if len(artifacts) != 1 or artifacts[0]["format"] != "appimage":
        raise RuntimeError(f"mcpp did not report one AppImage package: {artifacts}")
    packed = require_file(Path(artifacts[0]["path"]))
    shutil.copy2(packed, appimage_output)
    appimage_output.chmod(appimage_output.stat().st_mode | 0o755)
    validate_appimage(appimage_output, version)
    print(appimage_output)


if __name__ == "__main__":
    main()
