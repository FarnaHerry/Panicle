---
name: paniterm-ssh-terminal
description: 开发或修改 Paniterm 的 libssh2 会话、非阻塞 I/O、TerminalBackend 适配、HostKey 校验、认证或 PTY 逻辑时使用。
---

# SSH 协议与 Lib-Terminal 传输集成

## 模块与 C 头文件隔离

- 公共类型与抽象接口放在 `src/ssh/session.cppm`（`export module paniterm.ssh;`），保持纯 C++23 模块，不暴露 `LIBSSH2_SESSION*`、`LIBSSH2_CHANNEL*` 或平台 socket 宏。
- 所有 `#include <libssh2.h>`、`#include <libssh2_sftp.h>` 及操作系统 socket 头文件严格隔离在 `src/ssh/libssh2_*.cpp` 顶部的 `module;` 全局模块片段中。`mbedtls` 头文件隔离在 `src/ssh/libssh2_*.cpp` 和 `src/session/credentials.cpp` 的全局模块片段中。共享状态定义在纯 C++23 模块 `src/ssh/state.cppm` 中。

## TerminalBackend 契约（huxerui::terminal）

实现 `huxerui::terminal::TerminalBackend` 并通过 `OpenTransportAsync` 接入 `TerminalSession`：

1. `ReadAsync(std::size_t maximum_bytes)`：返回非空 `Bytes` 块或对端结束时的 `TerminalExit`（`Exited` / `Signaled` / `Disconnected`）；支持与 `WriteAsync` / `ResizeAsync` 并发各挂起一个请求。
2. `WriteAsync(Bytes bytes)`：按序完整写入通道，不得静默丢字节。
3. `ResizeAsync(TerminalSize size)`：转发 `libssh2_channel_request_pty_size_ex`（列、行），与写入串行化。
4. `CloseAsync()`：立即唤醒并收敛挂起的读写协程，发送 EOF / 关闭通道并释放会话。

## 非阻塞 I/O 与安全底线

- 严格禁止在 UI 线程执行同步 socket 连接、DNS 解析或 `libssh2_session_handshake`；使用非阻塞模式（`libssh2_session_set_blocking(session, 0)`）配合 `asio` 或独立 I/O 线程 + 协作停止令牌。
- **HostKey 校验**：必须读取并校验服务端主机指纹（`known_hosts`）；未知主机或指纹变更时明确返回需确认状态或错误，不得默认跳过校验。
- **凭据保护**：密码、私钥与口令仅保留在受控内存缓冲中，及时清零，禁止写入调试日志或诊断导出。
- 单元测试不得连接外网 SSH 服务器，使用本地回环 mock 或内存 `TerminalBackend` 验证状态机与错误传播。
