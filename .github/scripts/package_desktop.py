"""Package the native mcpp runtime tree and verify bundle integrity."""

import argparse
import hashlib
import json
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import tarfile
import tempfile
import tomllib
import zipfile


HOST_LIBRARIES = "/usr/lib/x86_64-linux-gnu:/usr/lib64:/lib/x86_64-linux-gnu:/lib64"
PLATFORMS = ("linux-x86_64", "windows-x86_64", "macos-arm64")


def require_file(path: Path) -> Path:
    if not path.is_file() or path.stat().st_size == 0:
        raise RuntimeError(f"Missing or empty package file: {path}")
    return path


def find_program(tree: Path, name: str) -> Path:
    programs = [path for path in tree.rglob(name) if path.is_file()]
    if len(programs) != 1:
        raise RuntimeError(f"Expected one {name} in {tree}, found {programs}")
    return require_file(programs[0])


def verify_tree(tree: Path) -> None:
    for path in tree.rglob("*"):
        if path.is_symlink() and not path.resolve().is_relative_to(tree.resolve()):
            raise RuntimeError(f"Package symlink escapes its tree: {path}")


def refresh_metadata(tree: Path, legal_files: list[str]) -> None:
    metadata_path = require_file(tree / "mcpp-package.json")
    metadata = json.loads(metadata_path.read_text(encoding="utf-8"))
    entries = {entry["path"]: entry for entry in metadata["files"]}
    for relative, entry in entries.items():
        path = tree / relative
        if path.is_symlink() or not path.is_file():
            continue
        with path.open("rb") as stream:
            entry["sha256"] = hashlib.file_digest(stream, "sha256").hexdigest()
    for relative in ("paniterm", "run.sh", *legal_files):
        path = tree / relative
        if path.is_symlink() or not path.is_file():
            continue
        with path.open("rb") as stream:
            digest = hashlib.file_digest(stream, "sha256").hexdigest()
        if relative in entries:
            entries[relative]["sha256"] = digest
        else:
            metadata["files"].append({"leg": None, "path": relative, "role": "metadata", "sha256": digest})
    metadata_path.write_text(json.dumps(metadata, indent=2) + "\n", encoding="utf-8")


def strip_linux_debug_info(library: Path, *, verbose: bool = True) -> None:
    """Strip DWARF debug sections from bundled Linux shared libraries safely."""
    strip_tool = shutil.which("strip") or shutil.which("llvm-strip")
    if not strip_tool:
        return
    targets = []
    before_bytes = 0
    for path in sorted(library.rglob("*")):
        if path.is_symlink() or not path.is_file():
            continue
        with path.open("rb") as stream:
            if stream.read(4) != b"\x7fELF":
                continue
        before_bytes += path.stat().st_size
        if not (path.stat().st_mode & 0o200):
            path.chmod(path.stat().st_mode | 0o200)
        targets.append(path)
    if not targets:
        return
    for offset in range(0, len(targets), 64):
        chunk = targets[offset : offset + 64]
        subprocess.run([strip_tool, "--strip-debug", *(str(p) for p in chunk)], check=True)
    after_bytes = sum(path.stat().st_size for path in targets)
    saved_mib = max(0, before_bytes - after_bytes) / (1024 * 1024)
    if verbose:
        print(f"Stripped {saved_mib:.2f} MiB of debug sections across {len(targets)} Linux runtime libraries")


def linux_runtime(tree: Path, *, verbose: bool = True) -> None:
    program = require_file(tree / "bin" / "paniterm")
    library = tree / "lib"
    loader = require_file(library / "ld-linux-x86-64.so.2")
    require_file(library / "libc.so.6")
    require_file(library / "libm.so.6")
    require_file(program.with_suffix(".resources") / "huxerui" / "resources.bin")
    if not (library / "gconv").is_dir():
        raise RuntimeError("Self-contained Linux package is missing glibc gconv modules")
    strip_linux_debug_info(library, verbose=verbose)
    old = '--library-path "$here/lib"'
    new = f'--library-path "$here/lib:{HOST_LIBRARIES}"'
    resource_export = 'export HUXERUI_RESOURCES_DIR="$here/bin/paniterm.resources"'
    for name in ("paniterm", "run.sh"):
        launcher = require_file(tree / name)
        text = launcher.read_text(encoding="utf-8")
        if old not in text:
            raise RuntimeError(f"Unrecognized bundled-loader search path in {launcher}")
        text = text.replace(old, new)
        text, count = re.subn(r"^exec ", resource_export + "\nexec ", text, count=1, flags=re.MULTILINE)
        if count != 1:
            raise RuntimeError(f"Unrecognized bundled-loader launcher: {launcher}")
        launcher.write_text(text, encoding="utf-8", newline="\n")
        launcher.chmod(launcher.stat().st_mode | 0o111)
    output = subprocess.check_output(
        [str(loader), "--library-path", f"{library}:{HOST_LIBRARIES}", "--list", str(program)],
        text=True,
    )
    if "not found" in output:
        raise RuntimeError(output)
    for soname in ("libc.so.6", "libm.so.6", "libgtk-4.so.1"):
        line = next((line for line in output.splitlines() if line.lstrip().startswith(f"{soname} =>")), "")
        resolved = line.partition("=>")[2].strip().rsplit(" (", 1)[0]
        if not resolved or not Path(resolved).resolve().is_relative_to(library.resolve()):
            raise RuntimeError(f"Runtime library does not resolve inside the bundle: {soname}\n{output}")


def linux_system_runtime(tree: Path) -> None:
    """Prepare launcher resource env for `mcpp pack --mode system` stage."""
    program = require_file(tree / "bin" / "paniterm")
    require_file(program.with_suffix(".resources") / "huxerui" / "resources.bin")
    resource_export = 'export HUXERUI_RESOURCES_DIR="$here/bin/paniterm.resources"'
    for name in ("paniterm", "run.sh"):
        launcher = tree / name
        if not launcher.is_file():
            if name == "paniterm":
                raise RuntimeError(f"Missing launcher in system package stage: {launcher}")
            continue
        text = launcher.read_text(encoding="utf-8")
        if resource_export not in text:
            text, count = re.subn(r"^exec ", resource_export + "\nexec ", text, count=1, flags=re.MULTILINE)
            if count != 1:
                raise RuntimeError(f"Unrecognized system-mode launcher: {launcher}")
            launcher.write_text(text, encoding="utf-8", newline="\n")
        launcher.chmod(launcher.stat().st_mode | 0o111)


def windows_runtime(tree: Path) -> None:
    program = find_program(tree, "paniterm.exe")
    require_file(program.with_suffix(".resources") / "huxerui" / "resources.bin")
    filenames = {path.name.lower() for path in program.parent.iterdir() if path.is_file()}
    for name in ("vcruntime140.dll", "msvcp140.dll"):
        if name not in filenames:
            raise RuntimeError(f"Windows package is missing redistributable {name}")


def windows_setup_installer(dist: Path, version: str, profile: str) -> Path:
    result = subprocess.run(
        ["mcpp", "pack", "paniterm", "--profile", profile, "--pkg-format", "setup", "--message-format", "json"],
        check=True,
        stdout=subprocess.PIPE,
        text=True,
    )
    artifacts = json.loads(result.stdout)["data"]["artifacts"]
    exes = [Path(item["path"]) for item in artifacts if Path(item["path"]).suffix.lower() == ".exe"]
    if len(exes) != 1:
        raise RuntimeError(f"Expected one Windows setup installer .exe, found {artifacts}")
    source = require_file(exes[0])
    if source.stat().st_size < 100_000:
        raise RuntimeError(f"Windows setup installer is implausibly small: {source} ({source.stat().st_size} bytes)")
    with source.open("rb") as stream:
        if stream.read(2) != b"MZ":
            raise RuntimeError(f"Windows setup installer is not a PE executable: {source}")
    output = dist / f"paniterm-{version}-windows-x86_64.exe"
    shutil.copy2(source, output)
    return require_file(output)


def macos_dmg_package(dist: Path, version: str, profile: str) -> Path:
    result = subprocess.run(
        ["mcpp", "pack", "paniterm", "--profile", profile, "--pkg-format", "dmg", "--message-format", "json"],
        check=True,
        stdout=subprocess.PIPE,
        text=True,
    )
    packed = json.loads(result.stdout)["data"]["artifacts"]
    if len(packed) != 1:
        raise RuntimeError(f"Expected one macOS disk image, found {packed}")
    image = require_file(Path(packed[0]["path"]))
    subprocess.run(["hdiutil", "verify", str(image)], check=True)
    with tempfile.TemporaryDirectory(prefix="paniterm-dmg-verify-") as temporary:
        mount = Path(temporary) / "mount"
        mount.mkdir()
        subprocess.run(["hdiutil", "attach", "-nobrowse", "-readonly", "-mountpoint", str(mount), str(image)], check=True)
        try:
            apps = list(mount.glob("*.app"))
            if len(apps) != 1:
                raise RuntimeError(f"Expected one .app bundle in {mount}, found {apps}")
            app = apps[0]
            require_file(app / "Contents" / "MacOS" / "paniterm")
            require_file(app / "Contents" / "Info.plist")
            with (app / "Contents" / "Info.plist").open("rb") as stream:
                info = plistlib.load(stream)
            if info.get("CFBundleExecutable") != "paniterm" or info.get("CFBundleIdentifier") != "io.github.paniterm.paniterm":
                raise RuntimeError("Incorrect macOS bundle identity")
            if info.get("CFBundleIconFile") not in ("AppIcon", "AppIcon.icns"):
                raise RuntimeError(f"Missing or unexpected macOS CFBundleIconFile: {info.get('CFBundleIconFile')!r}")
            require_file(app / "Contents" / "Resources" / "AppIcon.icns")
            resources = list((app / "Contents" / "Resources").rglob("resources.bin"))
            if len(resources) != 1:
                raise RuntimeError(f"Expected one compiled HuxerUI resource package, found {resources}")
            require_file(resources[0])
            subprocess.run(["codesign", "--verify", "--deep", "--strict", str(app)], check=True)
        finally:
            subprocess.run(["hdiutil", "detach", str(mount)], check=True)
    output = dist / f"paniterm-{version}-macos-arm64.dmg"
    shutil.copy2(image, output)
    return require_file(output)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("platform", choices=PLATFORMS)
    parser.add_argument("--profile", default="release")
    args = parser.parse_args()
    root = Path.cwd()
    manifest = tomllib.loads((root / "mcpp.toml").read_text(encoding="utf-8"))
    version = manifest["package"]["version"]
    if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+(?:-[0-9A-Za-z.-]+)?", version):
        raise RuntimeError(f"Unsafe package version: {version!r}")
    dist = root / "dist"
    dist.mkdir(exist_ok=True)
    if args.platform == "macos-arm64":
        dmg_output = macos_dmg_package(dist, version, args.profile)
        print(dmg_output)
        return
    extension = ".zip" if args.platform == "windows-x86_64" else ".tar.gz"
    stem = f"paniterm-{version}-{args.platform}"
    output = dist / f"{stem}{extension}"
    with tempfile.TemporaryDirectory(prefix="paniterm-package-") as temporary:
        work = Path(temporary)
        payload = work / stem
        command = [
            "mcpp", "pack", "paniterm", "--profile", args.profile, "--pkg-format", "dir",
            "--message-format", "json",
        ]
        if args.platform == "linux-x86_64":
            command += ["--mode", "self-contained"]
        result = subprocess.run(command, check=True, stdout=subprocess.PIPE, text=True)
        packed = json.loads(result.stdout)["data"]["artifacts"]
        if len(packed) != 1:
            raise RuntimeError(f"Expected one native package tree, found {packed}")
        staged = Path(packed[0]["path"])
        if not staged.is_dir():
            raise RuntimeError(f"mcpp did not report a package directory: {staged}")
        shutil.copytree(staged, payload, symlinks=True)
        if args.platform == "linux-x86_64":
            linux_runtime(payload)
        else:
            windows_runtime(payload)
        legal_files = ["LICENSE", "NOTICE"] + sorted(
            path.relative_to(root).as_posix()
            for path in (root / "licenses").glob("*.txt")
            if path.is_file()
        )
        for relative in legal_files:
            source = require_file(root / relative)
            destination = payload / relative
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(source, destination)
        extra_metadata_files = list(legal_files)
        if args.platform == "linux-x86_64":
            for src_rel, dst_rel in (
                ("platform/linux/package/paniterm.svg", "share/icons/hicolor/scalable/apps/paniterm.svg"),
                ("resources/images/app_icon@2x.png", "share/icons/hicolor/256x256/apps/paniterm.png"),
            ):
                dst = payload / dst_rel
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(require_file(root / src_rel), dst)
                extra_metadata_files.append(dst_rel)
        refresh_metadata(payload, extra_metadata_files)
        verify_tree(payload)
        if extension == ".zip":
            with zipfile.ZipFile(output, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
                for path in sorted(payload.rglob("*")):
                    archive.write(path, arcname=path.relative_to(work))
            with zipfile.ZipFile(output) as archive:
                if archive.testzip() is not None:
                    raise RuntimeError("Corrupt Windows ZIP archive")
            setup_output = windows_setup_installer(dist, version, args.profile)
            print(setup_output)
        else:
            with tarfile.open(output, "w:gz") as archive:
                archive.add(payload, arcname=stem)
            with tarfile.open(output) as archive:
                for relative in legal_files:
                    if archive.getmember(f"{stem}/{relative}").size == 0:
                        raise RuntimeError(f"Empty license in archive: {relative}")
        require_file(output)
    print(output)


if __name__ == "__main__":
    main()
