"""Build the Pages download site and signed repositories from public stable Releases."""

import argparse
import hashlib
import html
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tomllib
from urllib.parse import quote


STABLE_VERSION = re.compile(r"v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)")
LABELS = {
    "linux-x86_64.AppImage": "Linux x86_64 · AppImage",
    "linux-x86_64.tar.gz": "Linux x86_64 · 便携归档",
    "linux-amd64.deb": "Debian / Ubuntu amd64 · deb",
    "linux-x86_64.rpm": "Fedora / RPM x86_64 · rpm",
    "windows-x86_64.exe": "Windows x86_64 · exe 安装包",
    "windows-x86_64.zip": "Windows x86_64 · 便携 zip",
    "macos-arm64.dmg": "macOS arm64 · dmg 镜像（未公证）",
    "macos-arm64.tar.gz": "macOS arm64 · 便携归档（未公证）",
}


def stable_releases(releases):
    selected = []
    tags = set()
    for release in releases:
        if release["draft"] or release["prerelease"]:
            continue
        tag = release["tag_name"]
        if not STABLE_VERSION.fullmatch(tag):
            continue
        if tag in tags:
            raise ValueError(f"Duplicate stable release: {tag}")
        tags.add(tag)
        selected.append(release)
    return sorted(selected, key=lambda item: tuple(map(int, item["tag_name"][1:].split("."))), reverse=True)


def parse_checksums(text: str):
    sums = {}
    for line in text.splitlines():
        match = re.fullmatch(r"([0-9a-f]{64})  ([A-Za-z0-9][A-Za-z0-9._+-]*)", line)
        if match is None or match[2] in sums:
            raise ValueError("Malformed or duplicate SHA256SUMS entry")
        sums[match[2]] = match[1]
    if not sums:
        raise ValueError("Empty SHA256SUMS")
    return sums


def verify_package(path: Path, expected: str) -> None:
    if not path.is_file() or path.is_symlink() or path.stat().st_size == 0:
        raise ValueError(f"Missing, empty or symlinked release asset: {path}")
    with path.open("rb") as stream:
        digest = hashlib.file_digest(stream, "sha256").hexdigest()
    if digest != expected:
        raise ValueError(f"Release checksum mismatch: {path.name}")


def download_assets(repository: str, release, destination: Path, names) -> None:
    command = ["gh", "release", "download", release["tag_name"], "--repo", repository, "--dir", str(destination)]
    for name in names:
        command += ["--pattern", name]
    subprocess.run(command, check=True)


def collect_releases(repository: str, releases, directory: Path):
    """Download only Paniterm repository packages; skip historical Panicle releases."""
    selected = stable_releases(releases)
    published = []
    for release in selected:
        version = release["tag_name"][1:]
        assets = {asset["name"] for asset in release["assets"]}
        if len(assets) != len(release["assets"]):
            raise ValueError(f"Duplicate assets in {release['tag_name']}")
        expected = {f"paniterm-{version}-{suffix}" for suffix in LABELS}
        legacy_expected = {f"panicle-{version}-{suffix}" for suffix in LABELS}
        visible = sorted(assets & expected)
        if not visible:
            if assets & legacy_expected:
                continue
            raise ValueError(f"Stable release has no recognized Paniterm assets: {version}")
        native = {f"paniterm-{version}-linux-amd64.deb", f"paniterm-{version}-linux-x86_64.rpm"}
        if assets & native and not native <= assets:
            raise ValueError(f"Incomplete deb/rpm release: {version}")
        if "SHA256SUMS" not in assets:
            raise ValueError(f"Missing SHA256SUMS for stable release: {version}")
        folder = directory / version
        folder.mkdir(parents=True)
        download_assets(repository, release, folder, ["SHA256SUMS", *sorted(assets & native)])
        sums = parse_checksums((folder / "SHA256SUMS").read_text(encoding="utf-8"))
        if not set(visible) <= sums.keys():
            raise ValueError(f"Release assets are missing checksums: {version}")
        for name in sorted(assets & native):
            verify_package(folder / name, sums[name])
        release["downloads"] = visible
        published.append(release)
    return published


def render_site(repository: str, base_url: str, releases, output: Path, fingerprint: str) -> None:
    source = Path(__file__).resolve().parents[2]
    shutil.copy2(source / "website/style.css", output / "style.css")
    shutil.copy2(source / "website/paniterm.asc", output / "paniterm.asc")
    shutil.copy2(source / "assets/paniterm.svg", output / "icon.svg")
    shutil.copy2(source / "assets/app.ico", output / "favicon.ico")
    shutil.copy2(source / "resources/images/app_icon@2x.png", output / "icon-256.png")
    shutil.copy2(source / "LICENSE", output / "LICENSE")
    shutil.copy2(source / "NOTICE", output / "NOTICE")
    (output / "licenses").mkdir(exist_ok=True)
    for path in sorted((source / "licenses").glob("*.txt")):
        shutil.copy2(path, output / "licenses" / path.name)

    manifest_version = tomllib.loads((source / "mcpp.toml").read_text(encoding="utf-8"))["package"]["version"]
    template = (source / "website/index.html").read_text(encoding="utf-8")
    cards = []
    if releases:
        release = releases[0]
        version = release["tag_name"][1:]
        version_tag = f"v{version}"
        status = f"最新稳定版：{version_tag}。请先核对同一 Release 的 SHA256SUMS。"
        for name in release["downloads"]:
            label = LABELS[name.removeprefix(f"paniterm-{version}-")]
            url = f"https://github.com/{repository}/releases/download/v{version}/{quote(name)}"
            cards.append(f'<li><a href="{html.escape(url, quote=True)}">{html.escape(label)}</a></li>')
        sums_url = f"https://github.com/{repository}/releases/download/v{version}/SHA256SUMS"
        cards.append(f'<li><a href="{sums_url}">SHA256SUMS · {version_tag}</a></li>')
    else:
        version = manifest_version
        version_tag = f"v{manifest_version}"
        status = "尚无公开的 Paniterm 稳定版本（v0.2.1 及此前版本以 Panicle 归档于 GitHub Releases）；首个 Paniterm 稳定 Release 发布后会自动收录安装包。"

    script_replacements = {
        "@BASE_URL@": base_url,
        "@REPOSITORY@": repository,
        "@FINGERPRINT@": fingerprint,
    }
    setup_script = (source / "website/setup-repo.sh").read_text(encoding="utf-8")
    for token, value in script_replacements.items():
        setup_script = setup_script.replace(token, value)
    (output / "setup-repo.sh").write_text(setup_script, encoding="utf-8", newline="\n")

    replacements = {
        "@BASE_URL@": html.escape(base_url, quote=True),
        "@REPOSITORY@": html.escape(repository, quote=True),
        "@STATUS@": html.escape(status),
        "@DOWNLOADS@": f'<ul class="downloads" role="list">{"".join(cards)}</ul>' if cards else "",
        "@FINGERPRINT@": html.escape(fingerprint),
        "@LATEST_VERSION@": html.escape(version, quote=True),
        "@VERSION_TAG@": html.escape(version_tag),
    }
    for token, value in replacements.items():
        template = template.replace(token, value)
    (output / "index.html").write_text(template, encoding="utf-8", newline="\n")
    (output / ".nojekyll").touch()


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repository", required=True)
    parser.add_argument("--base-url", required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--downloads", type=Path, required=True)
    args = parser.parse_args()
    if not re.fullmatch(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+", args.repository):
        parser.error("Expected an owner/repository GitHub identity")
    base_url = args.base_url.rstrip("/")
    if not re.fullmatch(r"https://[A-Za-z0-9.-]+(?:/[A-Za-z0-9_.-]+)*", base_url):
        parser.error("Pages base URL must be an HTTPS origin/path without query, fragment or shell characters")
    if args.output.exists() or args.downloads.exists():
        parser.error("Output and download directories must be new to prevent publishing stale packages")
    fingerprint = os.environ["REPOSITORY_GPG_FINGERPRINT"]
    if not re.fullmatch(r"[0-9A-F]{40}", fingerprint):
        parser.error("Expected a full OpenPGP v4 signing-key fingerprint")
    response = subprocess.check_output(
        ["gh", "api", "--paginate", "--slurp", f"repos/{args.repository}/releases"],
        text=True,
    )
    releases = [release for page in json.loads(response) for release in page]
    args.downloads.mkdir(parents=True)
    selected = collect_releases(args.repository, releases, args.downloads)
    subprocess.run(
        [
            "python3",
            str(Path(__file__).with_name("build_repositories.py")),
            "--input",
            str(args.downloads),
            "--output",
            str(args.output),
            "--base-url",
            base_url,
        ],
        check=True,
    )
    render_site(args.repository, base_url, selected, args.output, fingerprint)


if __name__ == "__main__":
    main()
