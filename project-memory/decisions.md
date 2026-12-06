# Panicle 核心设计决策（ADR）

## 1. 规则与技能组织方式
- **决策**：采用 `AGENTS.md`（≤ 150 行、≤ 6,000 字符）作为唯一权威规范，`CLAUDE.md` 仅通过 `@AGENTS.md` 引用；领域操作流程放入 `project-skills/`（≤ 100 行/文件），现状/决策/坑点放入 `project-memory/`。
- **依据**：综合 `Clash-Flux`、`Irasio`、`Hxlings`、`Lychee` 的演进经验，避免双份规则漂移与上下文窗口膨胀。

## 2. SSH 协议栈选用 `compat.libssh2` + 隔离 `.cpp` 实现单元
- **决策**：使用 `mcpp` 索引中的 `compat.libssh2`（图内纯 C11 静态构建，基于 `mbedtls` + `zlib`），并将 `<libssh2.h>` 与 socket 头文件隔离在 `src/ssh/libssh2_backend.cpp` 的全局模块片段中。
- **依据**：`compat.libssh2` 无需宿主 `platform-sdk` 即可跨 Linux（glibc/musl）、macOS、Windows 及未来移动端统一编译；隔离 C 头文件可确保 `.cppm` 接口和 `src/ui/` 保持 100% 纯 C++23 Modules，不受宏污染与 `hcg` 扫描异常影响。

## 3. 终端视图基于 `huxerui.terminal` 的 `TerminalBackend`
- **决策**：直接复用 `huxerui.terminal` 提供的 `libvterm` VT 解析、滚动回看、剪贴板与输入法支持，SSH 通道通过实现 `TerminalBackend`（`ReadAsync` / `WriteAsync` / `ResizeAsync` / `CloseAsync`）接入 `OpenTransportAsync`。
- **依据**：避免重复造终端仿真器，同时保留本地命令会话与本地 PTY Shell 的统一标签页体验。

## 4. 平台入口采用 `platform/<os>/main.cpp`
- **决策**：遵循 `Lychee` 与 `HuxerUI 0.5.5` 官方推荐结构，各平台独立维护轻量入口（仅调用 `huxerui::RunApplication()`），`[build] sources = []` 全权交由 `huxerui.rules` 管理。
- **依据**：为后续扩展 Android（`main = false` + Gradle）与 iOS（`platform/ios/App/main.mm`）保留一致结构，无需推翻 `mcpp.toml` 目标配置。
