<div align="center">
  <img src="assets/paniterm.svg" width="88" height="88" alt="Paniterm 图标">
  <h1>Paniterm</h1>
</div>

[![CI](https://github.com/Paniterm/Paniterm/actions/workflows/ci.yml/badge.svg)](https://github.com/Paniterm/Paniterm/actions/workflows/ci.yml)
[![License: Apache-2.0](https://img.shields.io/badge/License-Apache--2.0-blue.svg)](LICENSE)

[English](README.en.md) · [源码仓库](https://github.com/Paniterm/Paniterm) · [下载与 Linux 软件仓库](https://paniterm.github.io/Paniterm/) · [Releases](https://github.com/Paniterm/Paniterm/releases)

基于 **C++23 Modules**、`mcpp`、`HuxerUI`、`huxerui.terminal` 与 `libssh2` 构建的轻量、现代、可靠的跨平台 SSH 图形化终端客户端（原名 Panicle）。

## 命名由来

**Paniterm** = **Pani**cle + **Term**inal：

- **Pani-** ← **Panicle**（`/ˈpænɪkəl/`，源自拉丁语 *panicula*）：植物学“圆锥花序”（稻穗），延续“绿茎金穗”图标标志；主轴分叉挂载千百谷粒喻指单个轻量核心并发连接多台远端节点，成熟低垂的稻穗象征沉稳、不打扰工作流的设计美学。
- **-term** ← **Terminal**（终端）：延续开源终端经典的 `-term` 命名传统，直观体现 SSH 与命令行终端核心能力。

## 一键安装（Linux 软件源）

```bash
curl -fsSL https://paniterm.github.io/Paniterm/setup-repo.sh | sudo bash
```

> 自动校验并导入 GPG 签名公钥、配置 APT（Debian/Ubuntu）或 RPM（Fedora/RHEL/openSUSE）系统源并安装 `paniterm`；仅配置源可加 `--repo-only`，移除可加 `--uninstall`。其他平台归档与无头 CLI 用法见 [下载页](https://paniterm.github.io/Paniterm/)。

## 技术栈

- 构建与依赖管理：[mcpp](https://github.com/mcpp-community/mcpp)（纯 C++23 Modules 构建图）
- 界面与终端视图：`huxerui.huxerui`（`0.5.5`）+ `huxerui.terminal`（`0.1.0`）
- SSH 协议栈：`compat.libssh2`（`1.11.1`，内置 `compat.mbedtls` 图内源码编译）+ `chriskohlhoff.asio`

## 构建与测试

```bash
# 构建应用
mcpp build

# 运行本地应用
mcpp run

# 运行单元测试
mcpp test
```

## 项目规范与目录

- 工程与 AI 协作规范统一维护在 [AGENTS.md](AGENTS.md)（`CLAUDE.md` 引用同一份规则）。
- 按需读取技能位于 `project-skills/`，项目现状与设计记忆位于 `project-memory/`（命名决策持久化于 [project-memory/decisions.md](project-memory/decisions.md)）。
- CI 与发布流程见 [.github/workflows/](.github/workflows/)，双语发版说明位于 `docs/releases/`。

## 开源协议

Paniterm 原创代码采用 [Apache License 2.0](LICENSE) 开源；第三方组件版权与协议文本保留在 [NOTICE](NOTICE) 与 [licenses/](licenses/) 目录。
