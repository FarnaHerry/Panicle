# Paniterm 核心设计决策与命名记录（ADR）

## 0. 项目与品牌命名：Paniterm（Panicle + Terminal）
- **决策**：自 `v0.2.1` 之后，原 **Panicle** 项目、桌面客户端软件、CLI 命令及 GitHub 组织统一更名为 **Paniterm**（包名/命令名 `paniterm`，组织与主仓库 `https://github.com/Paniterm/Paniterm`）。
- **词源与意象**：**Paniterm** = **Pani**cle + **Term**inal：
  1. **Pani-** ← **Panicle**（`/ˈpænɪkəl/`，源自拉丁语 *panicula*）：植物学“圆锥花序”（稻穗），对应“绿茎金穗”视觉标识；主轴分叉挂载成百上千谷粒喻指本地轻量核心并发管理多台远程会话，成熟稻穗自然低垂象征沉稳、不打扰工作流的设计克制美学。
  2. **-term** ← **Terminal**（终端）：延续开源终端领域经典 `-term` 命名传统（`xterm`、`iTerm`、`WezTerm` 等），明确传达 SSH 与现代化终端属性。
- **标语**：中文 *Paniterm（稻穗终端）—— 轻量、现代、可靠的跨平台 SSH 图形化终端客户端。* / 英文 *Paniterm — A sleek, modern SSH & terminal client rooted in simplicity.*
- **历史兼容**：仓库内的历史发行说明 [docs/releases/v0.1.0.md](../docs/releases/v0.1.0.md)–[v0.2.1.md](../docs/releases/v0.2.1.md) 保留当年真实名 `Panicle` 记录，仅在打包/Pages 收集脚本中自动跳过更名前的 `panicle-*` 资产；仓库 GPG 签名密钥（[paniterm.asc](../website/paniterm.asc)）延续原有指纹以保持签名身份连续性。

## 1. 规则与技能组织方式
- **决策**：采用 `AGENTS.md`（≤ 150 行、≤ 6,000 字符）作为唯一权威规范，`CLAUDE.md` 仅通过 `@AGENTS.md` 引用；领域操作流程放入 `project-skills/`（≤ 100 行/文件），现状/决策/坑点放入 `project-memory/`。
- **依据**：综合 `Clash-Flux`、`Irasio`、`Hxlings`、`Lychee` 的演进经验，避免双份规则漂移与上下文窗口膨胀。

## 2. SSH 协议栈选用 `compat.libssh2` + 隔离 `.cpp` 实现单元
- **决策**：使用 `mcpp` 索引中的 `compat.libssh2`（图内纯 C11 静态构建，基于 `mbedtls` + `zlib`），并将 `<libssh2.h>` 与 socket 头文件隔离在 `src/ssh/libssh2_*.cpp` 的全局模块片段中。
- **依据**：`compat.libssh2` 无需宿主 `platform-sdk` 即可跨 Linux（glibc/musl）、macOS、Windows 及未来移动端统一编译；隔离 C 头文件可确保 `.cppm` 接口和 `src/ui/` 保持 100% 纯 C++23 Modules，不受宏污染与 `hcg` 扫描异常影响。

## 3. 终端视图基于 `huxerui.terminal` 的 `TerminalBackend`
- **决策**：直接复用 `huxerui.terminal` 提供的 `libvterm` VT 解析、滚动回看、剪贴板与输入法支持，SSH 通道通过实现 `TerminalBackend`（`ReadAsync` / `WriteAsync` / `ResizeAsync` / `CloseAsync`）接入 `OpenTransportAsync`。
- **依据**：避免重复造终端仿真器，同时保留本地命令会话与本地 PTY Shell 的统一标签页体验。

## 4. 平台入口采用 `platform/<os>/main.cpp`
- **决策**：遵循 `Lychee` 与 `HuxerUI 0.5.5` 官方推荐结构，各平台独立维护轻量入口（先尝试 `paniterm::cli::TryRunCli`，非 CLI 模式经 `SingleInstanceGuard` 后调用 `huxerui::RunApplication()`），`[build] sources = []` 全权交由 `huxerui.rules` 管理。
- **依据**：单二进制兼顾桌面 GUI 与无头 AI CLI，并为后续扩展 Android 与 iOS 保留一致结构。
