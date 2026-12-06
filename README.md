# Panicle

[![CI](https://github.com/FarnaHerry/Panicle/actions/workflows/ci.yml/badge.svg)](https://github.com/FarnaHerry/Panicle/actions/workflows/ci.yml)
[![License: Apache-2.0](https://img.shields.io/badge/License-Apache--2.0-blue.svg)](LICENSE)

[English](README.en.md) · [源码仓库](https://github.com/FarnaHerry/Panicle) · [下载与 Linux 软件仓库](https://farnaherry.github.io/Panicle/) · [Releases](https://github.com/FarnaHerry/Panicle/releases)

基于 **C++23 Modules**、`mcpp`、`HuxerUI`、`huxerui.terminal` 与 `libssh2` 构建的跨平台桌面 SSH 客户端。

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
- 按需读取技能位于 `project-skills/`，项目现状与设计记忆位于 `project-memory/`。
- CI 与发布流程见 [.github/workflows/](.github/workflows/)，双语发版说明位于 `docs/releases/`。

## 开源协议

Panicle 原创代码采用 [Apache License 2.0](LICENSE) 开源；第三方组件版权与协议文本保留在 [NOTICE](NOTICE) 与 [licenses/](licenses/) 目录。
