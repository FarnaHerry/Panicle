export module paniterm.ui.launcher;

import std;
import mcpplibs.os;
import huxerui;
import huxerui.terminal;
import DeviceIO;
import app.resources;
import paniterm.log;
import paniterm.ssh;
import paniterm.hosts;
import paniterm.credentials;
import paniterm.settings;
import paniterm.transport;
import paniterm.workspace;
import paniterm.ui.connect;
import paniterm.ui.connect_types;

using namespace huxerui;
namespace ht = huxerui::terminal;
namespace ps = paniterm::session;
namespace pssh = paniterm::ssh;
namespace pt = paniterm::transport;
namespace plog = paniterm::log;

namespace paniterm::ui {

std::map<std::string, std::string> BuildLocalShellEnv() {
    std::map<std::string, std::string> env;
    if (const auto self_exe = mcpplibs::os::env::image(); self_exe.has_value()) {
        const std::filesystem::path self_dir = self_exe->parent_path();
        if (!self_dir.empty()) {
            std::vector<std::filesystem::path> path_entries;
            path_entries.push_back(self_dir);
            for (auto& existing : mcpplibs::os::env::search_path()) {
                if (existing != self_dir) {
                    path_entries.push_back(std::move(existing));
                }
            }
            env["PATH"] = mcpplibs::os::env::join_list(path_entries);
        }
    }
    return env;
}

std::optional<ht::TerminalShellOptions> DefaultShellOptions() {
    std::optional<ht::TerminalShellOptions> opts;
    if constexpr (mcpplibs::os::is_windows) {
        std::string shell_exe = "powershell.exe";
        for (const auto& dir : mcpplibs::os::env::search_path()) {
            std::error_code ec;
            if (std::filesystem::is_regular_file(dir / "pwsh.exe", ec)) {
                shell_exe = "pwsh.exe";
                break;
            }
        }
        opts = ht::TerminalShellOptions{
            .executable = std::move(shell_exe),
            .arguments = {"-NoLogo"},
        };
    } else {
        std::string shell_exe;
        if (const auto env_shell = mcpplibs::os::env::get("SHELL");
            env_shell.has_value() && !env_shell->empty()) {
            std::error_code ec;
            if (std::filesystem::is_regular_file(mcpplibs::os::fs::from_utf8(*env_shell), ec)) {
                shell_exe = *env_shell;
            }
        }
        if (shell_exe.empty()) {
            const std::array<const char*, 3> fallbacks = mcpplibs::os::is_macos
                ? std::array<const char*, 3>{"/bin/zsh", "/bin/bash", "/bin/sh"}
                : std::array<const char*, 3>{"/bin/bash", "/bin/zsh", "/bin/sh"};
            for (const char* candidate : fallbacks) {
                std::error_code ec;
                if (std::filesystem::is_regular_file(candidate, ec)) {
                    shell_exe = candidate;
                    break;
                }
            }
        }
        if (!shell_exe.empty()) {
            opts = ht::TerminalShellOptions{
                .executable = std::move(shell_exe),
                .arguments = {},
            };
        }
    }
    if (opts.has_value()) {
        opts->environment = BuildLocalShellEnv();
    }
    return opts;
}

void StoreTabCancelHandle(State<ps::WorkspaceTabs> tabs, ps::TabId id, TaskHandle handle) {
    bool stored = false;
    tabs.Update([&stored, id, handle](ps::WorkspaceTabs& w) mutable {
        if (auto* tab = w.Find(id); tab != nullptr && tab->connecting) {
            tab->cancel_connect = [handle]() mutable { handle.Cancel(); };
            stored = true;
        }
    });
    if (!stored) {
        handle.Cancel();
    }
}

// 构建可常驻标签页的脱敏配置
pssh::HostConfig StripSshSecrets(pssh::HostConfig cfg) {
    pssh::ClearHostSecrets(cfg);
    return cfg;
}

ht::TerminalResult<ht::TerminalSession> OpenConsoleSession() {
    return ht::CreateCommandSession({
        .prompt = "paniterm \xE2\x9D\xAF ",
        .commands = {
            {
                .name = "ssh-version",
                .help = "Print linked libssh2 version",
                .handler = [](ht::TerminalCommandContext ctx) -> Task<int> {
                    const std::string line = "libssh2 " + pssh::Libssh2Version() + "\n";
                    co_return (co_await ctx.output.WriteAsync(line)).Succeeded() ? 0 : 1;
                },
            },
        },
    });
}

export void OpenConsoleTab(State<ps::WorkspaceTabs> tabs) {
    ps::WorkspaceTabs next = tabs;
    const ps::TabId id = next.AppendTab(ps::SessionKind::Console, "Terminal " + std::to_string(next.next_id));
    auto res = OpenConsoleSession();
    if (auto* tab = next.Find(id)) {
        if (res.Succeeded()) tab->AttachTerminal(std::move(res).Value());
        else tab->error = std::move(res).Error().message;
    }
    tabs = std::move(next);
}

void LaunchCommandTab(
    State<ps::WorkspaceTabs> tabs,
    const TaskScope& tasks,
    ps::TabId id,
    ht::TerminalShellOptions options,
    bool fallback_to_console) {
    TaskHandle handle = tasks.Launch([tabs, id, options = std::move(options), fallback_to_console]() mutable -> Task<void> {
        auto res = co_await ht::OpenShellAsync(options);
        if (!res.Succeeded() && fallback_to_console &&
            res.Error().code == ht::TerminalErrorCode::Unsupported) {
            plog::LogWarn("terminal", "PTY unsupported on host; falling back to embedded command console");
            auto fallback = OpenConsoleSession();
            ps::WorkspaceTabs updated = tabs;
            if (auto* tab = updated.Find(id)) {
                tab->kind = ps::SessionKind::Console;
                tab->connecting = false;
                tab->cancel_connect = {};
                if (fallback.Succeeded()) tab->AttachTerminal(std::move(fallback).Value());
                else tab->error = std::move(fallback).Error().message;
                tabs = std::move(updated);
            } else if (fallback.Succeeded()) {
                (void)co_await fallback.Value().CloseAsync();
            }
            co_return;
        }
        ps::WorkspaceTabs updated = tabs;
        if (auto* tab = updated.Find(id)) {
            tab->connecting = false;
            tab->cancel_connect = {};
            if (res.Succeeded()) {
                plog::LogInfo("terminal", "Opened local process tab #" + std::to_string(id));
                tab->AttachTerminal(std::move(res).Value());
            } else {
                plog::LogError("terminal", "Failed to open local process tab #" + std::to_string(id) +
                                               ": " + res.Error().message);
                tab->error = std::move(res).Error().message;
            }
            tabs = std::move(updated);
        } else if (res.Succeeded()) {
            (void)co_await res.Value().CloseAsync();
        }
    });
    StoreTabCancelHandle(tabs, id, std::move(handle));
}

void LaunchCommandTab(
    State<ps::WorkspaceTabs> tabs,
    const TaskScope& tasks,
    ps::TabId id,
    pt::CommandLaunchSpec spec) {
    LaunchCommandTab(
        tabs,
        tasks,
        id,
        ht::TerminalShellOptions{
            .executable = std::move(spec.executable),
            .arguments = std::move(spec.arguments),
        },
        false);
}

export void OpenLocalShellTab(State<ps::WorkspaceTabs> tabs, const TaskScope& tasks) {
    const auto shell = DefaultShellOptions();
    if (!shell) {
        OpenConsoleTab(tabs);
        return;
    }
    ps::WorkspaceTabs next = tabs;
    const ps::TabId id =
        next.AppendTab(ps::SessionKind::LocalShell, "Terminal " + std::to_string(next.next_id), true);
    tabs = std::move(next);
    LaunchCommandTab(tabs, tasks, id, *shell, true);
}

export void CloseRemovedSessionsAsync(const TaskScope& app_tasks, ps::RemovedSessions removed) {
    for (auto& entry : removed.removed_tabs) {
        if (entry.cancel_connect) entry.cancel_connect();
    }
    auto try_launch = [&app_tasks](auto&& fn) {
        try {
            app_tasks.Launch(std::forward<decltype(fn)>(fn));
        } catch (...) {
            // 应用退出阶段 TaskScope 可能已关闭，清理回调位于 noexcept 边界内不得抛出
        }
    };
    for (auto& session : removed.terminals) {
        try_launch([s = std::move(session)]() -> Task<void> {
            (void)co_await s.CloseAsync();
        });
    }
    for (auto& sftp : removed.sftps) {
        if (!sftp) continue;
        try_launch([client = std::move(sftp)]() -> Task<void> {
            (void)co_await client->CloseAsync();
        });
    }
    for (auto& tun : removed.tunnels) {
        if (!tun) continue;
        try_launch([mgr = std::move(tun)]() -> Task<void> {
            (void)co_await mgr->CloseAsync();
        });
    }
}

void LaunchSshConnect(
    State<ps::WorkspaceTabs> tabs,
    const TaskScope& tasks,
    const TaskScope& app_tasks,
    DialogHandle dialogs,
    ToastHandle toast,
    std::function<void()> on_tunnels_changed,
    ps::TabId id,
    pssh::HostConfig config,
    std::function<void()> on_known_hosts_changed = {}) {
    const std::string target_desc = config.username + "@" + config.host + ":" + std::to_string(config.port);
    const std::vector<pssh::SshTunnelRule> auto_tunnels = config.tunnels;
    plog::LogInfo("ssh", "Connecting to " + target_desc +
                             (config.open_terminal_channel ? " (SSH)" : " (SFTP-only)"));
    TaskHandle handle = tasks.Launch(
        [tabs, app_tasks, dialogs, toast, on_tunnels_changed = std::move(on_tunnels_changed),
         on_known_hosts_changed = std::move(on_known_hosts_changed),
         id, target_desc, config = std::move(config), auto_tunnels]() mutable -> Task<void> {
        const ht::TerminalSize initial_size{.columns = 80, .rows = 24};
        auto trusted_host_key = std::make_shared<std::atomic<bool>>(false);
        auto conn_res = co_await pssh::ConnectSshAsync({
            .config = std::move(config),
            .initial_size = initial_size,
            .on_host_key = [tabs, dialogs, id, trusted_host_key](pssh::HostKeyChallenge challenge) -> Task<bool> {
                if (tabs.Get().Find(id) == nullptr) co_return false;
                const bool accepted = co_await ConfirmHostKeyAsync(dialogs, std::move(challenge));
                if (accepted) trusted_host_key->store(true, std::memory_order_release);
                co_return accepted;
            },
        });
        if (trusted_host_key->load(std::memory_order_acquire) && on_known_hosts_changed) {
            on_known_hosts_changed();
        }
        if (!conn_res.Succeeded()) {
            plog::LogError("ssh", "Connection failed for " + target_desc + ": " + conn_res.Error().message);
            ps::WorkspaceTabs updated = tabs;
            if (auto* tab = updated.Find(id)) {
                tab->connecting = false;
                tab->cancel_connect = {};
                tab->error = std::move(conn_res).Error().message;
                tabs = std::move(updated);
            }
            co_return;
        }
        auto conn = std::move(conn_res).Value();
        std::optional<ht::TerminalSession> term_session;
        std::string term_err;
        if (conn.backend) {
            auto session_res = co_await ht::OpenTransportAsync(
                std::move(conn.backend),
                ht::TerminalSessionOptions{.initial_size = initial_size});
            if (session_res.Succeeded()) {
                term_session.emplace(std::move(session_res).Value());
            } else {
                term_err = std::move(session_res).Error().message;
            }
        }
        std::shared_ptr<pssh::SshTunnelManager> started_tunnels;
        {
            ps::WorkspaceTabs updated = tabs;
            if (auto* tab = updated.Find(id)) {
                tab->connecting = false;
                tab->cancel_connect = {};
                if (term_err.empty()) {
                    plog::LogInfo("ssh", "Connected to " + target_desc);
                    if (term_session.has_value()) tab->AttachTerminal(std::move(*term_session));
                    tab->sftp = std::move(conn.sftp);
                    tab->tunnels = std::move(conn.tunnels);
                    started_tunnels = tab->tunnels;
                } else {
                    plog::LogError("ssh", "Terminal attach failed for " + target_desc + ": " + term_err);
                    tab->error = std::move(term_err);
                    if (conn.sftp) {
                        app_tasks.Launch([s = std::move(conn.sftp)]() -> Task<void> {
                            (void)co_await s->CloseAsync();
                        });
                    }
                    if (conn.tunnels) {
                        app_tasks.Launch([t = std::move(conn.tunnels)]() -> Task<void> {
                            (void)co_await t->CloseAsync();
                        });
                    }
                }
                tabs = std::move(updated);
                if (!term_err.empty()) co_return;
            } else {
                if (term_session.has_value()) (void)co_await term_session->CloseAsync();
                if (conn.sftp) (void)co_await conn.sftp->CloseAsync();
                if (conn.tunnels) (void)co_await conn.tunnels->CloseAsync();
                co_return;
            }
        }
        if (started_tunnels) {
            bool any_started = false;
            for (const auto& rule : auto_tunnels) {
                if (!rule.auto_start) continue;
                if (tabs.Get().Find(id) == nullptr || !started_tunnels->IsSessionAlive()) break;
                auto tun_res = co_await started_tunnels->StartTunnelAsync(rule);
                if (!tun_res.Succeeded()) {
                    if (tabs.Get().Find(id) == nullptr || !started_tunnels->IsSessionAlive()) break;
                    plog::LogWarn("tunnel", "Auto-start tunnel failed: " + tun_res.Error().message);
                    toast.Show(StringVariant::Format(
                        app::strings::toast_tunnel_auto_failed, tun_res.Error().message));
                } else {
                    any_started = true;
                }
            }
            if (any_started && on_tunnels_changed && tabs.Get().Find(id) != nullptr) {
                on_tunnels_changed();
            }
        }
    });
    StoreTabCancelHandle(tabs, id, std::move(handle));
}

Task<void> AttachBackendToTabAsync(
    State<ps::WorkspaceTabs> tabs,
    ps::TabId id,
    std::string target_desc,
    ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>> conn_res,
    ht::TerminalSize initial_size) {
    if (!conn_res.Succeeded()) {
        plog::LogError("transport", "Connect failed for " + target_desc + ": " + conn_res.Error().message);
        ps::WorkspaceTabs updated = tabs;
        if (auto* tab = updated.Find(id)) {
            tab->connecting = false;
            tab->cancel_connect = {};
            tab->error = std::move(conn_res).Error().message;
            tabs = std::move(updated);
        }
        co_return;
    }
    auto session_res = co_await ht::OpenTransportAsync(
        std::move(conn_res).Value(),
        ht::TerminalSessionOptions{.initial_size = initial_size});
    ps::WorkspaceTabs updated = tabs;
    if (auto* tab = updated.Find(id)) {
        tab->connecting = false;
        tab->cancel_connect = {};
        if (session_res.Succeeded()) {
            plog::LogInfo("transport", "Connected " + target_desc);
            tab->AttachTerminal(std::move(session_res).Value());
        } else {
            plog::LogError("transport", "OpenTransport failed for " + target_desc + ": " + session_res.Error().message);
            tab->error = std::move(session_res).Error().message;
        }
        tabs = std::move(updated);
    } else if (session_res.Succeeded()) {
        (void)co_await session_res.Value().CloseAsync();
    }
}

void LaunchSerialConnect(
    State<ps::WorkspaceTabs> tabs,
    const TaskScope& tasks,
    ps::TabId id,
    pt::SerialConfig config) {
    const std::string desc = "serial:" + config.port_name;
    plog::LogInfo("transport", "Connecting " + desc);
    const auto serial = UseService<huxerui::deviceio::Serial>();
    TaskHandle handle = tasks.Launch([tabs, tasks, serial, id, desc, config = std::move(config)]() mutable -> Task<void> {
        const ht::TerminalSize initial_size{.columns = 80, .rows = 24};
        auto conn_res = co_await pt::ConnectSerialAsync(std::move(serial), tasks, std::move(config));
        co_await AttachBackendToTabAsync(tabs, id, desc, std::move(conn_res), initial_size);
    });
    StoreTabCancelHandle(tabs, id, std::move(handle));
}

void LaunchTcpConnect(
    State<ps::WorkspaceTabs> tabs,
    const TaskScope& tasks,
    DialogHandle dialogs,
    ps::TabId id,
    pt::TcpConfig config) {
    const std::string desc = "tcp:" + config.host + ":" + std::to_string(config.port);
    plog::LogInfo("transport", "Connecting " + desc);
    TaskHandle handle = tasks.Launch([tabs, dialogs, id, desc, config = std::move(config)]() mutable -> Task<void> {
        const ht::TerminalSize initial_size{.columns = 80, .rows = 24};
        auto conn_res = co_await pt::ConnectTcpAsync({
            .config = std::move(config),
            .initial_size = initial_size,
            .on_tls_cert = [tabs, dialogs, id](pt::TlsCertChallenge challenge) -> Task<bool> {
                if (tabs.Get().Find(id) == nullptr) co_return false;
                co_return co_await ConfirmTlsCertAsync(dialogs, std::move(challenge));
            },
        });
        co_await AttachBackendToTabAsync(tabs, id, desc, std::move(conn_res), initial_size);
    });
    StoreTabCancelHandle(tabs, id, std::move(handle));
}

void LaunchUnixSocketConnect(
    State<ps::WorkspaceTabs> tabs,
    const TaskScope& tasks,
    ps::TabId id,
    pt::UnixSocketConfig config) {
    const std::string desc = "unix:" + config.socket_path;
    plog::LogInfo("transport", "Connecting " + desc);
    TaskHandle handle = tasks.Launch([tabs, id, desc, config = std::move(config)]() mutable -> Task<void> {
        const ht::TerminalSize initial_size{.columns = 80, .rows = 24};
        auto conn_res = co_await pt::ConnectUnixSocketAsync(std::move(config));
        co_await AttachBackendToTabAsync(tabs, id, desc, std::move(conn_res), initial_size);
    });
    StoreTabCancelHandle(tabs, id, std::move(handle));
}

void LaunchWslConnect(
    State<ps::WorkspaceTabs> tabs,
    const TaskScope& tasks,
    ps::TabId id,
    pt::WslConfig config) {
    const std::string desc = "wsl:" + config.distro;
    plog::LogInfo("transport", "Connecting " + desc);
    TaskHandle handle = tasks.Launch([tabs, id, desc, config = std::move(config)]() mutable -> Task<void> {
        const ht::TerminalSize initial_size{.columns = 80, .rows = 24};
        auto conn_res = co_await pt::ConnectWslAsync(std::move(config), initial_size);
        co_await AttachBackendToTabAsync(tabs, id, desc, std::move(conn_res), initial_size);
    });
    StoreTabCancelHandle(tabs, id, std::move(handle));
}

ps::SessionKind SessionKindForProtocol(ps::SessionProtocol proto) noexcept {
    switch (proto) {
        case ps::SessionProtocol::Serial: return ps::SessionKind::Serial;
        case ps::SessionProtocol::Telnet: return ps::SessionKind::Telnet;
        case ps::SessionProtocol::RawTcp: return ps::SessionKind::RawTcp;
        case ps::SessionProtocol::TlsTcp: return ps::SessionKind::TlsTcp;
        case ps::SessionProtocol::UnixSocket: return ps::SessionKind::UnixSocket;
        case ps::SessionProtocol::Container: return ps::SessionKind::Container;
        case ps::SessionProtocol::Wsl: return ps::SessionKind::Wsl;
        case ps::SessionProtocol::Sftp: return ps::SessionKind::Sftp;
        case ps::SessionProtocol::Ssh: return ps::SessionKind::Ssh;
    }
    return ps::SessionKind::Ssh;
}

ps::SessionProtocol ProtocolForTcpKind(ps::SessionKind kind) noexcept {
    if (kind == ps::SessionKind::RawTcp) return ps::SessionProtocol::RawTcp;
    if (kind == ps::SessionKind::TlsTcp) return ps::SessionProtocol::TlsTcp;
    return ps::SessionProtocol::Telnet;
}

// 启动对应协议的标签，SSH 元数据只保存标识、使用标志及脱敏配置
export void OpenSshRequestTab(
    State<ps::WorkspaceTabs> tabs,
    const TaskScope& tasks,
    const TaskScope& app_tasks,
    DialogHandle dialogs,
    ToastHandle toast,
    std::function<void()> on_tunnels_changed,
    const ps::AppSettings& settings,
    ConnectRequest req,
    std::function<void()> on_known_hosts_changed = {}) {
    if (req.protocol == ps::SessionProtocol::Serial) {
        const std::string label = req.serial_config.port_name.empty()
            ? std::string("Serial")
            : req.serial_config.port_name;
        ps::WorkspaceTabs next = tabs;
        const ps::TabId id = next.AppendTab(
            ps::SessionKind::Serial, label, true, std::nullopt, {}, req.serial_config);
        tabs = std::move(next);
        LaunchSerialConnect(tabs, tasks, id, std::move(req.serial_config));
        return;
    }
    if (req.protocol == ps::SessionProtocol::Telnet ||
        req.protocol == ps::SessionProtocol::RawTcp ||
        req.protocol == ps::SessionProtocol::TlsTcp) {
        req.tcp_config.connect_timeout_ms = settings.connect_timeout_ms;
        const std::string label = req.tcp_config.host.empty()
            ? std::string("TCP")
            : (req.tcp_config.host + ":" + std::to_string(req.tcp_config.port));
        ps::WorkspaceTabs next = tabs;
        const ps::TabId id = next.AppendTab(
            SessionKindForProtocol(req.protocol), label, true, std::nullopt, {}, std::nullopt, req.tcp_config);
        tabs = std::move(next);
        LaunchTcpConnect(tabs, tasks, dialogs, id, std::move(req.tcp_config));
        return;
    }
    if (req.protocol == ps::SessionProtocol::UnixSocket) {
        req.unix_socket_config.connect_timeout_ms = settings.connect_timeout_ms;
        const std::string label = req.unix_socket_config.socket_path.empty()
            ? std::string("Unix")
            : req.unix_socket_config.socket_path;
        ps::WorkspaceTabs next = tabs;
        const ps::TabId id = next.AppendTab(
            ps::SessionKind::UnixSocket, label, true, std::nullopt, {},
            std::nullopt, std::nullopt, req.unix_socket_config);
        tabs = std::move(next);
        LaunchUnixSocketConnect(tabs, tasks, id, std::move(req.unix_socket_config));
        return;
    }
    if (req.protocol == ps::SessionProtocol::Container) {
        const std::string label = req.container_config.container_name.empty()
            ? std::string("Container")
            : req.container_config.container_name;
        const auto spec = pt::BuildContainerExecSpec(req.container_config);
        ps::WorkspaceTabs next = tabs;
        const ps::TabId id = next.AppendTab(
            ps::SessionKind::Container, label, true, std::nullopt, {},
            std::nullopt, std::nullopt, std::nullopt, std::move(req.container_config));
        tabs = std::move(next);
        LaunchCommandTab(tabs, tasks, id, spec);
        return;
    }
    if (req.protocol == ps::SessionProtocol::Wsl) {
        const std::string label = req.wsl_config.distro.empty()
            ? std::string("WSL")
            : ("WSL:" + req.wsl_config.distro);
        pt::WslConfig wsl_cfg = req.wsl_config;
        ps::WorkspaceTabs next = tabs;
        const ps::TabId id = next.AppendTab(
            ps::SessionKind::Wsl, label, true, std::nullopt, {},
            std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::move(req.wsl_config));
        tabs = std::move(next);
        LaunchWslConnect(tabs, tasks, id, std::move(wsl_cfg));
        return;
    }

    const bool is_sftp_only = req.protocol == ps::SessionProtocol::Sftp;
    req.config.open_terminal_channel = !is_sftp_only;
    req.config.connect_timeout_ms = settings.connect_timeout_ms;
    for (auto& hop : req.config.jump_hosts) {
        hop.connect_timeout_ms = settings.connect_timeout_ms;
    }
    if (req.default_remote_dir.empty()) {
        req.default_remote_dir = settings.default_sftp_dir;
    }

    const ps::SessionKind tab_kind = is_sftp_only ? ps::SessionKind::Sftp : ps::SessionKind::Ssh;
    const std::string label = req.config.username.empty() || req.config.host.empty()
        ? (is_sftp_only ? std::string("SFTP") : std::string("SSH"))
        : (req.config.username + "@" + req.config.host);

    const bool used_password = !req.config.password.empty();
    const bool used_passphrase = !req.config.passphrase.empty();
    if (!req.jump_error.empty()) {
        plog::LogError("ssh", "Jump chain resolution failed for " + label + ": " + req.jump_error);
        ps::WorkspaceTabs next = tabs;
        const ps::TabId id = next.AppendTab(
            tab_kind, label, false, StripSshSecrets(std::move(req.config)), std::move(req.default_remote_dir));
        if (auto* tab = next.Find(id)) {
            tab->saved_host_id = std::move(req.saved_host_id);
            tab->unresolved_jump_host_id = std::move(req.unresolved_jump_host_id);
            tab->ssh_used_password = used_password;
            tab->ssh_used_passphrase = used_passphrase;
            tab->error = std::move(req.jump_error);
        }
        tabs = std::move(next);
        return;
    }

    // 标签页元数据不常驻明文密码或私钥口令，仅保留非敏感标志并在本次连接后剥离
    ps::WorkspaceTabs next = tabs;
    const ps::TabId id = next.AppendTab(
        tab_kind, label, true, StripSshSecrets(req.config), std::move(req.default_remote_dir));
    if (auto* tab = next.Find(id)) {
        tab->saved_host_id = std::move(req.saved_host_id);
        tab->ssh_jump_host_ids = std::move(req.ssh_jump_host_ids);
        for (const auto& hop : req.config.jump_hosts) {
            tab->ssh_jump_secret_usage.push_back({!hop.password.empty(), !hop.passphrase.empty()});
        }
        tab->ssh_used_password = used_password;
        tab->ssh_used_passphrase = used_passphrase;
    }
    tabs = std::move(next);
    LaunchSshConnect(
        tabs, tasks, app_tasks, dialogs, toast, std::move(on_tunnels_changed), id, std::move(req.config),
        std::move(on_known_hosts_changed));
}

export std::vector<ps::RemovedTabEntry> CloseTab(State<ps::WorkspaceTabs> tabs, const TaskScope& app_tasks, ps::TabId id) {
    ps::RemovedSessions removed;
    tabs.Update([&removed, id](ps::WorkspaceTabs& w) { removed = w.RemoveTab(id); });
    std::vector<ps::RemovedTabEntry> closed_ids;
    closed_ids.reserve(removed.removed_tabs.size());
    for (const auto& entry : removed.removed_tabs) {
        closed_ids.push_back(ps::RemovedTabEntry{.id = entry.id});
    }
    CloseRemovedSessionsAsync(app_tasks, std::move(removed));
    return closed_ids;
}

// 用标签快照中的实际端点直接认证密文，目标与各跳板独立取密
export void RestoreTabCredentials(const ps::SessionTab& tab, pssh::HostConfig& cfg,
                                  const std::filesystem::path& credentials_path = ps::DefaultCredentialsFilePath()) {
    auto restore = [&](const std::string& id, auto& endpoint) {
        ps::FillSavedCredentials({id, endpoint.host, endpoint.port, endpoint.username},
                                 endpoint.password, endpoint.passphrase, credentials_path);
    };
    restore(tab.saved_host_id, cfg);
    for (std::size_t i = 0; i < tab.ssh_jump_host_ids.size() && i < cfg.jump_hosts.size(); ++i)
        restore(tab.ssh_jump_host_ids[i], cfg.jump_hosts[i]);
}

// 重试曾解析失败的跳板链，失败时保留 SSH 错误页，成功后记下实际跳板
bool RetryUnresolvedJumps(State<ps::WorkspaceTabs> tabs, ps::TabId id, pssh::HostConfig& cfg) {
    const auto* tab = tabs.Get().Find(id);
    if (tab->unresolved_jump_host_id.empty()) return true;
    ConnectRequest req;
    const auto target_id = tab->saved_host_id.empty()
        ? ps::MakeHostId(cfg.host, cfg.port, cfg.username) : tab->saved_host_id;
    ResolveRequestJumps(req, ps::LoadSavedHosts(), tab->unresolved_jump_host_id, target_id);
    const bool ok = req.jump_error.empty();
    tabs.Update([&](ps::WorkspaceTabs& w) {
        auto* current = w.Find(id);
        if (!ok) {
            current->connecting = false;
            current->error = std::move(req.jump_error);
            return;
        }
        cfg.jump_hosts = std::move(req.config.jump_hosts);
        current->ssh_jump_host_ids = std::move(req.ssh_jump_host_ids);
        current->ssh_jump_secret_usage.clear();
        for (auto& hop : cfg.jump_hosts) {
            hop.connect_timeout_ms = cfg.connect_timeout_ms;
            current->ssh_jump_secret_usage.push_back({!hop.password.empty(), !hop.passphrase.empty()});
        }
        current->ssh_config = StripSshSecrets(cfg);
        current->unresolved_jump_host_id.clear();
    });
    return ok;
}

// 收集目标和各跳板缺少的认证字段，依连接顺序逐个询问
void LaunchSshWithSecretPromptIfNeeded(
    State<ps::WorkspaceTabs> tabs,
    const TaskScope& tasks,
    const TaskScope& app_tasks,
    DialogHandle dialogs,
    ToastHandle toast,
    std::function<void()> on_tunnels_changed,
    ps::TabId id,
    pssh::HostConfig cfg,
    bool used_password,
    bool used_passphrase,
    bool remove_on_cancel) {
    pssh::HostSecretGuard cleanup{cfg};
    if (!RetryUnresolvedJumps(tabs, id, cfg)) return;
    struct MissingField {
        std::size_t endpoint;
        bool passphrase;
    };
    std::vector<MissingField> missing;
    auto check = [&](const auto& endpoint, std::size_t index, ps::SshSecretUsage used) {
        if (endpoint.password.empty() && (used.password || endpoint.auth == pssh::AuthMethod::Password ||
                                          endpoint.auth == pssh::AuthMethod::KeyboardInteractive))
            missing.push_back({index, false});
        if (used.passphrase && endpoint.passphrase.empty()) missing.push_back({index, true});
    };
    const auto& usage = tabs.Get().Find(id)->ssh_jump_secret_usage;
    for (std::size_t i = 0; i < cfg.jump_hosts.size(); ++i) {
        check(cfg.jump_hosts[i], i, usage.at(i));
    }
    check(cfg, cfg.jump_hosts.size(), {used_password, used_passphrase});
    if (missing.empty()) {
        LaunchSshConnect(
            tabs, tasks, app_tasks, dialogs, toast, std::move(on_tunnels_changed), id, std::move(cfg));
        return;
    }
    TaskHandle handle = tasks.Launch(
        [tabs, tasks, app_tasks, dialogs, toast, on_tunnels_changed = std::move(on_tunnels_changed),
         id, cfg = std::move(cfg), missing = std::move(missing), remove_on_cancel]() mutable -> Task<void> {
            pssh::HostSecretGuard prompt_cleanup{cfg};
            for (const auto& field : missing) {
                auto prompt = [&](auto& endpoint) -> Task<bool> {
                    auto secret = co_await PromptPasswordAsync(dialogs, endpoint.username + "@" + endpoint.host +
                                                              ":" + std::to_string(endpoint.port), field.passphrase);
                    if (!secret) co_return false;
                    (field.passphrase ? endpoint.passphrase : endpoint.password) = *secret;
                    pssh::SecureClearString(*secret);
                    co_return true;
                };
                const bool accepted = field.endpoint == cfg.jump_hosts.size()
                    ? co_await prompt(cfg) : co_await prompt(cfg.jump_hosts[field.endpoint]);
                if (accepted && tabs.Get().Find(id) != nullptr) continue;
                if (remove_on_cancel) {
                    (void)CloseTab(tabs, app_tasks, id);
                } else {
                    tabs.Update([id](ps::WorkspaceTabs& w) {
                        if (auto* tab = w.Find(id)) {
                            tab->connecting = false;
                            tab->cancel_connect = {};
                            tab->error = "Authentication cancelled";
                        }
                    });
                }
                co_return;
            }
            LaunchSshConnect(
                tabs, tasks, app_tasks, dialogs, toast, std::move(on_tunnels_changed), id, std::move(cfg));
        });
    StoreTabCancelHandle(tabs, id, std::move(handle));
}

// 复制标签的非敏感元数据，启动新连接时重新获取凭据
export void DuplicateTab(
    State<ps::WorkspaceTabs> tabs,
    const TaskScope& tasks,
    const TaskScope& app_tasks,
    DialogHandle dialogs,
    ToastHandle toast,
    std::function<void()> on_tunnels_changed,
    const ps::AppSettings& settings,
    ps::TabId id) {
    ps::SessionKind kind = ps::SessionKind::LocalShell;
    std::optional<pssh::HostConfig> cfg;
    std::optional<pt::SerialConfig> serial_cfg;
    std::optional<pt::TcpConfig> tcp_cfg;
    std::optional<pt::UnixSocketConfig> unix_cfg;
    std::optional<pt::ContainerConfig> container_cfg;
    std::optional<pt::WslConfig> wsl_cfg;
    std::string remote_dir;
    bool used_password = false;
    bool used_passphrase = false;
    {
        const ps::WorkspaceTabs& current = tabs.Get();
        const ps::SessionTab* source = current.Find(id);
        if (source == nullptr) return;
        kind = source->kind;
        cfg = source->ssh_config;
        serial_cfg = source->serial_config;
        tcp_cfg = source->tcp_config;
        unix_cfg = source->unix_socket_config;
        container_cfg = source->container_config;
        wsl_cfg = source->wsl_config;
        remote_dir = source->default_remote_dir;
        used_password = source->ssh_used_password;
        used_passphrase = source->ssh_used_passphrase;
    }
    if ((kind == ps::SessionKind::Ssh || kind == ps::SessionKind::Sftp) && cfg.has_value()) {
        const bool is_sftp_only = kind == ps::SessionKind::Sftp;
        cfg->open_terminal_channel = !is_sftp_only;
        cfg->connect_timeout_ms = settings.connect_timeout_ms;
        for (auto& hop : cfg->jump_hosts) hop.connect_timeout_ms = settings.connect_timeout_ms;
        const std::string label = cfg->username.empty() || cfg->host.empty()
            ? (is_sftp_only ? std::string("SFTP") : std::string("SSH"))
            : (cfg->username + "@" + cfg->host);
        ps::WorkspaceTabs next = tabs;
        const ps::TabId new_id = next.AppendTab(
            kind, label, true, StripSshSecrets(*cfg),
            remote_dir.empty() ? settings.default_sftp_dir : std::move(remote_dir));
        if (auto* tab = next.Find(new_id)) {
            const auto* source = next.Find(id);
            tab->saved_host_id = source->saved_host_id;
            tab->unresolved_jump_host_id = source->unresolved_jump_host_id;
            tab->ssh_jump_host_ids = source->ssh_jump_host_ids;
            tab->ssh_jump_secret_usage = source->ssh_jump_secret_usage;
            RestoreTabCredentials(*tab, *cfg);
            tab->ssh_used_password = used_password;
            tab->ssh_used_passphrase = used_passphrase;
        }
        tabs = std::move(next);
        LaunchSshWithSecretPromptIfNeeded(
            tabs, tasks, app_tasks, dialogs, toast, std::move(on_tunnels_changed), new_id, std::move(*cfg),
            used_password, used_passphrase, true);
    } else if (kind == ps::SessionKind::Serial && serial_cfg.has_value()) {
        OpenSshRequestTab(tabs, tasks, app_tasks, dialogs, toast, std::move(on_tunnels_changed), settings, ConnectRequest{
            .protocol = ps::SessionProtocol::Serial,
            .serial_config = std::move(*serial_cfg),
        });
    } else if ((kind == ps::SessionKind::Telnet || kind == ps::SessionKind::RawTcp ||
                kind == ps::SessionKind::TlsTcp) &&
               tcp_cfg.has_value()) {
        OpenSshRequestTab(tabs, tasks, app_tasks, dialogs, toast, std::move(on_tunnels_changed), settings, ConnectRequest{
            .protocol = ProtocolForTcpKind(kind),
            .tcp_config = std::move(*tcp_cfg),
        });
    } else if (kind == ps::SessionKind::UnixSocket && unix_cfg.has_value()) {
        OpenSshRequestTab(tabs, tasks, app_tasks, dialogs, toast, std::move(on_tunnels_changed), settings, ConnectRequest{
            .protocol = ps::SessionProtocol::UnixSocket,
            .unix_socket_config = std::move(*unix_cfg),
        });
    } else if (kind == ps::SessionKind::Container && container_cfg.has_value()) {
        OpenSshRequestTab(tabs, tasks, app_tasks, dialogs, toast, std::move(on_tunnels_changed), settings, ConnectRequest{
            .protocol = ps::SessionProtocol::Container,
            .container_config = std::move(*container_cfg),
        });
    } else if (kind == ps::SessionKind::Wsl && wsl_cfg.has_value()) {
        OpenSshRequestTab(tabs, tasks, app_tasks, dialogs, toast, std::move(on_tunnels_changed), settings, ConnectRequest{
            .protocol = ps::SessionProtocol::Wsl,
            .wsl_config = std::move(*wsl_cfg),
        });
    } else if (kind == ps::SessionKind::Console) {
        OpenConsoleTab(tabs);
    } else {
        OpenLocalShellTab(tabs, tasks);
    }
}

// 关闭旧连接并为本次重连重新加载凭据，缺失项交由认证弹窗填写
export void ReconnectTab(
    State<ps::WorkspaceTabs> tabs,
    const TaskScope& tasks,
    const TaskScope& app_tasks,
    DialogHandle dialogs,
    ToastHandle toast,
    std::function<void()> on_tunnels_changed,
    ps::TabId id) {
    std::optional<pssh::HostConfig> cfg;
    std::optional<pt::SerialConfig> serial_cfg;
    std::optional<pt::TcpConfig> tcp_cfg;
    std::optional<pt::UnixSocketConfig> unix_cfg;
    std::optional<pt::ContainerConfig> container_cfg;
    std::optional<pt::WslConfig> wsl_cfg;
    bool used_password = false;
    bool used_passphrase = false;
    ps::RemovedSessions old;
    tabs.Update([&cfg, &serial_cfg, &tcp_cfg, &unix_cfg, &container_cfg, &wsl_cfg,
                 &used_password, &used_passphrase, &old, id](ps::WorkspaceTabs& w) {
        if (auto* tab = w.Find(id);
            tab != nullptr &&
            (tab->ssh_config.has_value() || tab->serial_config.has_value() ||
             tab->tcp_config.has_value() || tab->unix_socket_config.has_value() ||
             tab->container_config.has_value() || tab->wsl_config.has_value())) {
            cfg = tab->ssh_config;
            serial_cfg = tab->serial_config;
            tcp_cfg = tab->tcp_config;
            unix_cfg = tab->unix_socket_config;
            container_cfg = tab->container_config;
            wsl_cfg = tab->wsl_config;
            used_password = tab->ssh_used_password;
            used_passphrase = tab->ssh_used_passphrase;
            if (tab->cancel_connect) {
                old.removed_tabs.push_back(ps::RemovedTabEntry{
                    .id = id,
                    .cancel_connect = std::move(tab->cancel_connect),
                });
            }
            if (tab->terminal) {
                old.terminals.push_back(std::move(*tab->terminal));
                tab->terminal.reset();
            }
            if (tab->sftp) {
                old.sftps.push_back(std::move(tab->sftp));
            }
            if (tab->tunnels) {
                old.tunnels.push_back(std::move(tab->tunnels));
            }
            tab->error.clear();
            tab->connecting = true;
            w.active = id;
        }
    });
    CloseRemovedSessionsAsync(app_tasks, std::move(old));
    if (cfg.has_value()) {
        RestoreTabCredentials(*tabs.Get().Find(id), *cfg);
        LaunchSshWithSecretPromptIfNeeded(
            tabs, tasks, app_tasks, dialogs, toast, std::move(on_tunnels_changed), id, std::move(*cfg),
            used_password, used_passphrase, false);
    } else if (serial_cfg.has_value()) {
        LaunchSerialConnect(tabs, tasks, id, *serial_cfg);
    } else if (tcp_cfg.has_value()) {
        LaunchTcpConnect(tabs, tasks, dialogs, id, *tcp_cfg);
    } else if (unix_cfg.has_value()) {
        LaunchUnixSocketConnect(tabs, tasks, id, *unix_cfg);
    } else if (container_cfg.has_value()) {
        LaunchCommandTab(tabs, tasks, id, pt::BuildContainerExecSpec(*container_cfg));
    } else if (wsl_cfg.has_value()) {
        LaunchWslConnect(tabs, tasks, id, std::move(*wsl_cfg));
    }
}

} // namespace paniterm::ui
