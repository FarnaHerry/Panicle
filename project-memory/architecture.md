# Panicle 架构与当前边界

## 技术栈与依赖

- 构建与包管理：`mcpp`（C++23 Modules），构建程序为 [build.mcpp](../build.mcpp)，包清单为 [mcpp.toml](../mcpp.toml)。
- UI 与终端组件：`huxerui.huxerui`（`0.5.5`）+ `huxerui.terminal`（`0.1.0`），通过 `huxerui::terminal::Install` 注册运行时。
- 网络与 SSH 协议：`compat.libssh2`（`1.11.1`，图内静态构建，关闭默认 `zlib` 特性以避免与 Linux GTK4 运行时 `libz.so.1` 符号重叠，后端 `compat.mbedtls`）与 `chriskohlhoff.asio`（`1.38.2`）。
- 跨平台系统与数据工具：`mcpplibs.os`（`0.4.9`）、`nlohmann.json`（`3.12.0`）；单元测试使用 `mcpplibs.mtest`（`0.11.3`）。

## 模块与目录职责

| 路径 / 模块 | 职责 |
| --- | --- |
| [src/ssh/session.cppm](../src/ssh/session.cppm)（`panicle.ssh`） | SSH/SFTP/Jump 公共模型、`SftpClient` 抽象、密钥与 `known_hosts` 管理 API、`ConnectSshAsync` |
| [src/ssh/state.cppm](../src/ssh/state.cppm)（`panicle.ssh.state`） | 单会话单线程 `SshConnectionState`（终端/SFTP/跳板隧道统一调度与不透明 libssh2 句柄） |
| [src/ssh/libssh2_connect.cpp](../src/ssh/libssh2_connect.cpp) / [libssh2_jump.cpp](../src/ssh/libssh2_jump.cpp) / [libssh2_terminal.cpp](../src/ssh/libssh2_terminal.cpp) / [libssh2_sftp.cpp](../src/ssh/libssh2_sftp.cpp) / [libssh2_keys.cpp](../src/ssh/libssh2_keys.cpp) | `asio` + `libssh2` 非阻塞握手/`direct-tcpip` 跳板隧道/`known_hosts`/认证、`TerminalBackend`、SFTP 传输、`mbedtls` ECDSA P-256 密钥生成 |
| [src/session/hosts.cppm](../src/session/hosts.cppm) / [hosts.cpp](../src/session/hosts.cpp)（`panicle.hosts`） | `SavedHost`（分组/默认 SFTP 目录/跳板 ID）持久化、筛选与跳板环路校验（不保存明文秘密） |
| [src/session/settings.cppm](../src/session/settings.cppm) / [settings.cpp](../src/session/settings.cpp)（`panicle.settings`） | `AppSettings` 主题模式、语言偏好、终端字号与默认 SSH/SFTP 参数持久化（`settings.json`） |
| [src/session/workspace.cppm](../src/session/workspace.cppm)（`panicle.workspace`） | 多标签页会话列表、连接态、SFTP 句柄、快捷键切换与批量关闭 |
| [src/ui/tab_bar.cppm](../src/ui/tab_bar.cppm)（`panicle.ui.tabs`） | 紧凑图标+标题横向滚动多标签栏、状态着色、右键菜单、`+` 新建菜单与工作区快捷键调度 |
| [src/ui/sftp_panel.cppm](../src/ui/sftp_panel.cppm)（`panicle.ui.sftp`） | SFTP 目录浏览、文件选择器上传/下载、拖拽上传、取消与进度队列（接入右侧自适应 `EndDrawer`） |
| [src/ui/keys_dialog.cppm](../src/ui/keys_dialog.cppm)（`panicle.ui.keys`） | SSH 密钥与 `known_hosts` 管理弹窗（生成 ECDSA P-256、复制 `.pub`、选用私钥、移除主机指纹） |
| [src/ui/connect_panel.cppm](../src/ui/connect_panel.cppm)（`panicle.ui.connect`） | 左侧会话列表（分组/搜索筛选、直连与编辑/删除）、添加/编辑 SSH 会话弹窗、跳板机选择与 `ConfirmHostKeyAsync` 弹窗 |
| [src/ui/theme.cppm](../src/ui/theme.cppm)（`panicle.ui.theme`） | Panicle 统一“青穗 + 琥珀”浅/深色 `ThemeSpec`、`TerminalStyle` 与响应式 `DrawerStyle` 配置 |
| [src/ui/settings_page.cppm](../src/ui/settings_page.cppm)（`panicle.ui.settings`） | 独立全页设置视图（主题/字号、语言切换、连接/SFTP/托盘配置、密钥安全入口、数据路径与快捷键一览） |
| [src/ui/app.cppm](../src/ui/app.cppm)（`app`） | `WindowChromeMode::Custom`（左上角会话列表/添加会话动作按钮组）、`DrawerLayout` + `UseViewportClass()` 响应式工作区、`SystemTrayHandle` 托盘控制与全局快捷键 |
| [platform/](../platform/) | Linux / Windows / macOS 平台进程入口（调用 `huxerui::RunApplication()`） |
| [resources/](../resources/) | 英文/中文文案、`tray_icon` 光栅 PNG 托盘图标与 27 个矢量 SVG 按钮图标，经 `hrc` 编译为 `app.resources` |

## 当前阶段与能力边界

- 已实现单会话 `asio::io_context` 非阻塞 `libssh2` + SFTP + 多跳 `direct-tcpip`（`ProxyJump`）传输核心，具备 `known_hosts` 校验与确认弹窗、站点分组与搜索、ECDSA P-256 密钥生成及 `known_hosts` 管理、深/浅色主题及运行时中英文切换与设置持久化。
- 尚未覆盖真实远程 SSH 服务器的端到端实机联调、端口转发 UI 配置、以及移动端（Android / iOS）平台壳。
