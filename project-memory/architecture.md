# Panicle 架构与当前边界

## 技术栈与依赖

- 构建与包管理：`mcpp`（C++23 Modules），构建程序为 [build.mcpp](../build.mcpp)，包清单为 [mcpp.toml](../mcpp.toml)。
- UI 与终端组件：`huxerui.huxerui`（`0.5.5`）+ `huxerui.terminal`（`0.1.0`），通过 `huxerui::terminal::Install` 注册运行时。
- 网络与 SSH 协议：`compat.libssh2`（`1.11.1`，图内静态构建，关闭默认 `zlib` 特性以避免与 Linux GTK4 运行时 `libz.so.1` 符号重叠，后端 `compat.mbedtls`）与 `chriskohlhoff.asio`（`1.38.2`）。
- 跨平台系统与数据工具：`mcpplibs.os`（`0.4.9`）、`nlohmann.json`（`3.12.0`）；单元测试使用 `mcpplibs.mtest`（`0.11.3`）。

## 模块与目录职责

| 路径 / 模块 | 职责 |
| --- | --- |
| [src/ssh/session.cppm](../src/ssh/session.cppm)（`panicle.ssh`） | SSH 主机配置、认证方式、`HostKeyChallenge` 与 `ConnectSshAsync` 异步连接接口 |
| [src/ssh/libssh2_backend.cpp](../src/ssh/libssh2_backend.cpp) | `asio` + `libssh2` 非阻塞握手、`known_hosts` 校验/保存、认证与 `TerminalBackend` 实现 |
| [src/session/hosts.cppm](../src/session/hosts.cppm) / [hosts.cpp](../src/session/hosts.cpp)（`panicle.hosts`） | `SavedHost` 书签原子化 JSON 持久化（不保存密码/口令） |
| [src/session/workspace.cppm](../src/session/workspace.cppm)（`panicle.workspace`） | 多标签页会话列表、连接态与活动标签切换 |
| [src/ui/connect_panel.cppm](../src/ui/connect_panel.cppm)（`panicle.ui.connect`） | 主机书签侧边栏、快速连接表单（含掩码密码框）与 `ConfirmHostKeyAsync` 弹窗 |
| [src/ui/app.cppm](../src/ui/app.cppm)（`app`） | 主窗口、标签栏、本地终端/控制台/SSH 接入与状态栏 |
| [platform/](../platform/) | Linux / Windows / macOS 平台进程入口（调用 `huxerui::RunApplication()`） |
| [resources/strings/](../resources/strings/) | 英文默认与中文界面文案，经 `hrc` 编译为 `app.resources` |

## 当前阶段与能力边界

- 已实现基于 `asio::io_context` 单线程事件循环的非阻塞 `libssh2` SSH 客户端核心：`ConnectSshAsync` 覆盖 TCP 解析/连接超时、SSH 握手、`known_hosts` 校验与交互式 HostKey 信任弹窗（SHA-256 指纹）、公钥（含默认 `~/.ssh/id_{ed25519,ecdsa,rsa}`）/密码/`keyboard-interactive` 认证、`xterm-256color` PTY 申请、非阻塞读写与 `ResizeAsync` / `CloseAsync`。
- 已实现本地主机书签持久化（`hosts.json`，明文秘密字段不落盘）与侧边栏快速连接 UI。
- 尚未覆盖真实远程 SSH 服务器的端到端实机联调、SFTP 文件传输面板、端口转发及移动端（Android / iOS）平台壳。
