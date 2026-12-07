export module paniterm.ui.launcher;

import std;
import mcpplibs.os;
import huxerui;
import huxerui.terminal;
import paniterm.log;
import paniterm.ssh;
import paniterm.hosts;
import paniterm.settings;
import paniterm.transport;
import paniterm.workspace;
import paniterm.ui.connect;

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
        opts = ht::TerminalShellOptions{
            .executable = "powershell.exe",
            .arguments = {"-NoLogo", "-NoProfile"},
        };
    } else if constexpr (mcpplibs::os::is_macos) {
        opts = ht::TerminalShellOptions{
            .executable = "/bin/zsh",
            .arguments = {"-f"},
        };
    } else if constexpr (mcpplibs::os::is_linux) {
        opts = ht::TerminalShellOptions{
            .executable = "/bin/bash",
            .arguments = {"--noprofile", "--norc"},
        };
    }
    if (opts.has_value()) {
        opts->environment = BuildLocalShellEnv();
    }
    return opts;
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
        if (res.Succeeded()) tab->terminal = std::move(res).Value();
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
    tasks.Launch([tabs, id, options = std::move(options), fallback_to_console]() mutable -> Task<void> {
        auto res = co_await ht::OpenShellAsync(options);
        if (!res.Succeeded() && fallback_to_console &&
            res.Error().code == ht::TerminalErrorCode::Unsupported) {
            plog::LogWarn("terminal", "PTY unsupported on host; falling back to embedded command console");
            auto fallback = OpenConsoleSession();
            ps::WorkspaceTabs updated = tabs;
            if (auto* tab = updated.Find(id)) {
                tab->kind = ps::SessionKind::Console;
                tab->connecting = false;
                if (fallback.Succeeded()) tab->terminal = std::move(fallback).Value();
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
            if (res.Succeeded()) {
                plog::LogInfo("terminal", "Opened local process tab #" + std::to_string(id));
                tab->terminal = std::move(res).Value();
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
    for (auto& session : removed.terminals) {
        app_tasks.Launch([s = std::move(session)]() -> Task<void> {
            (void)co_await s.CloseAsync();
        });
    }
    for (auto& sftp : removed.sftps) {
        if (!sftp) continue;
        app_tasks.Launch([client = std::move(sftp)]() -> Task<void> {
            (void)co_await client->CloseAsync();
        });
    }
    for (auto& tun : removed.tunnels) {
        if (!tun) continue;
        app_tasks.Launch([mgr = std::move(tun)]() -> Task<void> {
            (void)co_await mgr->CloseAsync();
        });
    }
}

void LaunchSshConnect(
    State<ps::WorkspaceTabs> tabs,
    const TaskScope& tasks,
    const TaskScope& app_tasks,
    DialogHandle dialogs,
    ps::TabId id,
    pssh::HostConfig config) {
    const std::string target_desc = config.username + "@" + config.host + ":" + std::to_string(config.port);
    const std::vector<pssh::SshTunnelRule> auto_tunnels = config.tunnels;
    plog::LogInfo("ssh", "Connecting to " + target_desc +
                             (config.open_terminal_channel ? " (SSH)" : " (SFTP-only)"));
    tasks.Launch([tabs, app_tasks, dialogs, id, target_desc, config = std::move(config), auto_tunnels]() mutable -> Task<void> {
        const ht::TerminalSize initial_size{.columns = 80, .rows = 24};
        auto conn_res = co_await pssh::ConnectSshAsync({
            .config = std::move(config),
            .initial_size = initial_size,
            .on_host_key = [dialogs](pssh::HostKeyChallenge challenge) -> Task<bool> {
                co_return co_await ConfirmHostKeyAsync(dialogs, std::move(challenge));
            },
        });
        if (!conn_res.Succeeded()) {
            plog::LogError("ssh", "Connection failed for " + target_desc + ": " + conn_res.Error().message);
            ps::WorkspaceTabs updated = tabs;
            if (auto* tab = updated.Find(id)) {
                tab->connecting = false;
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
                if (term_err.empty()) {
                    plog::LogInfo("ssh", "Connected to " + target_desc);
                    if (term_session.has_value()) tab->terminal = std::move(*term_session);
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
            for (const auto& rule : auto_tunnels) {
                if (!rule.auto_start) continue;
                auto tun_res = co_await started_tunnels->StartTunnelAsync(rule);
                if (!tun_res.Succeeded()) {
                    plog::LogWarn("tunnel", "Auto-start tunnel failed: " + tun_res.Error().message);
                }
            }
        }
    });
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
        if (session_res.Succeeded()) {
            plog::LogInfo("transport", "Connected " + target_desc);
            tab->terminal = std::move(session_res).Value();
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
    tasks.Launch([tabs, id, desc, config = std::move(config)]() mutable -> Task<void> {
        const ht::TerminalSize initial_size{.columns = 80, .rows = 24};
        auto conn_res = co_await pt::ConnectSerialAsync(std::move(config));
        co_await AttachBackendToTabAsync(tabs, id, desc, std::move(conn_res), initial_size);
    });
}

void LaunchTcpConnect(
    State<ps::WorkspaceTabs> tabs,
    const TaskScope& tasks,
    DialogHandle dialogs,
    ps::TabId id,
    pt::TcpConfig config) {
    const std::string desc = "tcp:" + config.host + ":" + std::to_string(config.port);
    plog::LogInfo("transport", "Connecting " + desc);
    tasks.Launch([tabs, dialogs, id, desc, config = std::move(config)]() mutable -> Task<void> {
        const ht::TerminalSize initial_size{.columns = 80, .rows = 24};
        auto conn_res = co_await pt::ConnectTcpAsync({
            .config = std::move(config),
            .initial_size = initial_size,
            .on_tls_cert = [dialogs](pt::TlsCertChallenge challenge) -> Task<bool> {
                co_return co_await ConfirmTlsCertAsync(dialogs, std::move(challenge));
            },
        });
        co_await AttachBackendToTabAsync(tabs, id, desc, std::move(conn_res), initial_size);
    });
}

void LaunchUnixSocketConnect(
    State<ps::WorkspaceTabs> tabs,
    const TaskScope& tasks,
    ps::TabId id,
    pt::UnixSocketConfig config) {
    const std::string desc = "unix:" + config.socket_path;
    plog::LogInfo("transport", "Connecting " + desc);
    tasks.Launch([tabs, id, desc, config = std::move(config)]() mutable -> Task<void> {
        const ht::TerminalSize initial_size{.columns = 80, .rows = 24};
        auto conn_res = co_await pt::ConnectUnixSocketAsync(std::move(config));
        co_await AttachBackendToTabAsync(tabs, id, desc, std::move(conn_res), initial_size);
    });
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

export void OpenSshRequestTab(
    State<ps::WorkspaceTabs> tabs,
    const TaskScope& tasks,
    const TaskScope& app_tasks,
    DialogHandle dialogs,
    const ps::AppSettings& settings,
    ConnectRequest req) {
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
        const auto spec = pt::BuildWslLaunchSpec(req.wsl_config);
        ps::WorkspaceTabs next = tabs;
        const ps::TabId id = next.AppendTab(
            ps::SessionKind::Wsl, label, true, std::nullopt, {},
            std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::move(req.wsl_config));
        tabs = std::move(next);
        LaunchCommandTab(tabs, tasks, id, spec);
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

    if (!req.jump_error.empty()) {
        plog::LogError("ssh", "Jump chain resolution failed for " + label + ": " + req.jump_error);
        ps::WorkspaceTabs next = tabs;
        const ps::TabId id = next.AppendTab(
            tab_kind, label, false, std::move(req.config), std::move(req.default_remote_dir));
        if (auto* tab = next.Find(id)) {
            tab->error = std::move(req.jump_error);
        }
        tabs = std::move(next);
        return;
    }

    ps::WorkspaceTabs next = tabs;
    const ps::TabId id = next.AppendTab(
        tab_kind, label, true, req.config, std::move(req.default_remote_dir));
    tabs = std::move(next);
    LaunchSshConnect(tabs, tasks, app_tasks, dialogs, id, std::move(req.config));
}

export void CloseTab(State<ps::WorkspaceTabs> tabs, const TaskScope& app_tasks, ps::TabId id) {
    ps::RemovedSessions removed;
    tabs.Update([&removed, id](ps::WorkspaceTabs& w) { removed = w.RemoveTab(id); });
    CloseRemovedSessionsAsync(app_tasks, std::move(removed));
}

export void DuplicateTab(
    State<ps::WorkspaceTabs> tabs,
    const TaskScope& tasks,
    const TaskScope& app_tasks,
    DialogHandle dialogs,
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
    }
    if ((kind == ps::SessionKind::Ssh || kind == ps::SessionKind::Sftp) && cfg.has_value()) {
        OpenSshRequestTab(tabs, tasks, app_tasks, dialogs, settings, ConnectRequest{
            .protocol = (kind == ps::SessionKind::Sftp) ? ps::SessionProtocol::Sftp : ps::SessionProtocol::Ssh,
            .config = std::move(*cfg),
            .default_remote_dir = std::move(remote_dir),
        });
    } else if (kind == ps::SessionKind::Serial && serial_cfg.has_value()) {
        OpenSshRequestTab(tabs, tasks, app_tasks, dialogs, settings, ConnectRequest{
            .protocol = ps::SessionProtocol::Serial,
            .serial_config = std::move(*serial_cfg),
        });
    } else if ((kind == ps::SessionKind::Telnet || kind == ps::SessionKind::RawTcp ||
                kind == ps::SessionKind::TlsTcp) &&
               tcp_cfg.has_value()) {
        OpenSshRequestTab(tabs, tasks, app_tasks, dialogs, settings, ConnectRequest{
            .protocol = ProtocolForTcpKind(kind),
            .tcp_config = std::move(*tcp_cfg),
        });
    } else if (kind == ps::SessionKind::UnixSocket && unix_cfg.has_value()) {
        OpenSshRequestTab(tabs, tasks, app_tasks, dialogs, settings, ConnectRequest{
            .protocol = ps::SessionProtocol::UnixSocket,
            .unix_socket_config = std::move(*unix_cfg),
        });
    } else if (kind == ps::SessionKind::Container && container_cfg.has_value()) {
        OpenSshRequestTab(tabs, tasks, app_tasks, dialogs, settings, ConnectRequest{
            .protocol = ps::SessionProtocol::Container,
            .container_config = std::move(*container_cfg),
        });
    } else if (kind == ps::SessionKind::Wsl && wsl_cfg.has_value()) {
        OpenSshRequestTab(tabs, tasks, app_tasks, dialogs, settings, ConnectRequest{
            .protocol = ps::SessionProtocol::Wsl,
            .wsl_config = std::move(*wsl_cfg),
        });
    } else if (kind == ps::SessionKind::Console) {
        OpenConsoleTab(tabs);
    } else {
        OpenLocalShellTab(tabs, tasks);
    }
}

export void ReconnectTab(
    State<ps::WorkspaceTabs> tabs,
    const TaskScope& tasks,
    const TaskScope& app_tasks,
    DialogHandle dialogs,
    ps::TabId id) {
    std::optional<pssh::HostConfig> cfg;
    std::optional<pt::SerialConfig> serial_cfg;
    std::optional<pt::TcpConfig> tcp_cfg;
    std::optional<pt::UnixSocketConfig> unix_cfg;
    std::optional<pt::ContainerConfig> container_cfg;
    std::optional<pt::WslConfig> wsl_cfg;
    ps::RemovedSessions old;
    tabs.Update([&cfg, &serial_cfg, &tcp_cfg, &unix_cfg, &container_cfg, &wsl_cfg, &old, id](ps::WorkspaceTabs& w) {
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
        LaunchSshConnect(tabs, tasks, app_tasks, dialogs, id, *cfg);
    } else if (serial_cfg.has_value()) {
        LaunchSerialConnect(tabs, tasks, id, *serial_cfg);
    } else if (tcp_cfg.has_value()) {
        LaunchTcpConnect(tabs, tasks, dialogs, id, *tcp_cfg);
    } else if (unix_cfg.has_value()) {
        LaunchUnixSocketConnect(tabs, tasks, id, *unix_cfg);
    } else if (container_cfg.has_value()) {
        LaunchCommandTab(tabs, tasks, id, pt::BuildContainerExecSpec(*container_cfg));
    } else if (wsl_cfg.has_value()) {
        LaunchCommandTab(tabs, tasks, id, pt::BuildWslLaunchSpec(*wsl_cfg));
    }
}

} // namespace paniterm::ui
