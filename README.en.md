# Panicle

[![CI](https://github.com/FarnaHerry/Panicle/actions/workflows/ci.yml/badge.svg)](https://github.com/FarnaHerry/Panicle/actions/workflows/ci.yml)
[![License: Apache-2.0](https://img.shields.io/badge/License-Apache--2.0-blue.svg)](LICENSE)

[中文](README.md) · [Repository](https://github.com/FarnaHerry/Panicle) · [Downloads & Linux Repos](https://farnaherry.github.io/Panicle/) · [Releases](https://github.com/FarnaHerry/Panicle/releases)

A cross-platform desktop SSH client built with **C++23 Modules**, `mcpp`, `HuxerUI`, `huxerui.terminal`, and `libssh2`.

## Quick Install (Linux APT / RPM Repo)

```bash
curl -fsSL https://farnaherry.github.io/Panicle/setup-repo.sh | sudo bash
```

> Verifies and imports the Panicle GPG signing key, configures APT (Debian/Ubuntu) or RPM (Fedora/RHEL/openSUSE), and installs `panicle`. Pass `--repo-only` to configure only or `--uninstall` to remove the repo; portable Windows/macOS/Linux archives are linked on the [downloads page](https://farnaherry.github.io/Panicle/).

## Stack

- Build & dependencies: [mcpp](https://github.com/mcpp-community/mcpp) (modular C++23 build graph)
- UI & terminal widget: `huxerui.huxerui` (`0.5.5`) + `huxerui.terminal` (`0.1.0`)
- SSH protocol stack: `compat.libssh2` (`1.11.1`, in-graph source build with `compat.mbedtls`) + `chriskohlhoff.asio`

## Build & Test

```bash
# Build application
mcpp build

# Launch local application
mcpp run

# Run unit tests
mcpp test
```

## Conventions & Structure

- Engineering & AI guidelines live in [AGENTS.md](AGENTS.md) (`CLAUDE.md` points to the same source of truth).
- Task-scoped skills live under `project-skills/`, and architectural memory under `project-memory/`.
- CI and tag-based release workflows live under `.github/workflows/`, with bilingual release notes in `docs/releases/`.

## License

Panicle's original source code is licensed under the [Apache License 2.0](LICENSE). Third-party attributions and license texts are preserved in [NOTICE](NOTICE) and [licenses/](licenses/).
