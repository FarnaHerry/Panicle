<div align="center">
  <img src="assets/paniterm.svg" width="88" height="88" alt="Paniterm logo">
  <h1>Paniterm</h1>
</div>

[![CI](https://github.com/Paniterm/Paniterm/actions/workflows/ci.yml/badge.svg)](https://github.com/Paniterm/Paniterm/actions/workflows/ci.yml)
[![License: Apache-2.0](https://img.shields.io/badge/License-Apache--2.0-blue.svg)](LICENSE)

[中文](README.md) · [Repository](https://github.com/Paniterm/Paniterm) · [Downloads & Linux Repos](https://paniterm.github.io/Paniterm/) · [Releases](https://github.com/Paniterm/Paniterm/releases)

A sleek, modern, cross-platform SSH & terminal client rooted in simplicity — built with **C++23 Modules**, `mcpp`, `HuxerUI`, `huxerui.terminal`, and `libssh2` (formerly *Panicle*).

## Name Origin

**Paniterm** blends **Panicle** and **Terminal**:

- **Pani-** ← **Panicle** (`/ˈpænɪkəl/`, from Latin *panicula*): A botanical branched flower cluster — notably a rice panicle — preserving the green-stem golden-ear icon. Its branching axis mirrors a lightweight core managing many remote sessions, while a mature drooping panicle reflects calm, unobtrusive craftsmanship.
- **-term** ← **Terminal**: Continues the classic open-source terminal naming tradition (`xterm`, `iTerm`, `WezTerm`), signaling SSH and shell workflows at a glance.

## Quick Install (Linux APT / RPM Repo)

```bash
curl -fsSL https://paniterm.github.io/Paniterm/setup-repo.sh | sudo bash
```

> Verifies and imports the Paniterm GPG signing key, configures APT (Debian/Ubuntu) or RPM (Fedora/RHEL/openSUSE), and installs `paniterm`. Pass `--repo-only` to configure only or `--uninstall` to remove the repo; portable Windows/macOS/Linux archives are linked on the [downloads page](https://paniterm.github.io/Paniterm/).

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
- Task-scoped skills live under `project-skills/`, and architectural memory (including the Paniterm naming ADR) lives under `project-memory/`.
- CI and tag-based release workflows live under `.github/workflows/`, with bilingual release notes in `docs/releases/`.

## License

Paniterm's original source code is licensed under the [Apache License 2.0](LICENSE). Third-party attributions and license texts are preserved in [NOTICE](NOTICE) and [licenses/](licenses/).
