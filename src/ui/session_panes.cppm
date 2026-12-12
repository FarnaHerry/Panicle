export module paniterm.ui.panes;

import std;
import mcpplibs.os;
import huxerui;
import huxerui.terminal;
import app.resources;
import paniterm.log;
import paniterm.ssh;
import paniterm.transport;
import paniterm.workspace;

using namespace huxerui;
namespace ht = huxerui::terminal;
namespace ps = paniterm::session;
namespace pssh = paniterm::ssh;
namespace pt = paniterm::transport;
namespace plog = paniterm::log;

namespace paniterm::ui {

export std::map<std::string, std::string> BuildLocalShellEnv() {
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

export std::optional<ht::TerminalShellOptions> DefaultShellOptions() {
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

export ht::TerminalShellOptions BuildExplicitShellOptions(const std::string& shell_path) {
    std::vector<std::string> args;
    const auto base = mcpplibs::os::fs::utf8(mcpplibs::os::fs::from_utf8(shell_path).filename());
    if constexpr (mcpplibs::os::is_windows) {
        if (base == "pwsh.exe" || base == "powershell.exe") {
            args.emplace_back("-NoLogo");
        }
    }
    return ht::TerminalShellOptions{
        .executable = shell_path,
        .arguments = std::move(args),
        .environment = BuildLocalShellEnv(),
    };
}

export ht::TerminalResult<ht::TerminalSession> OpenConsoleSession() {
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

// 优先通过自定义 POSIX PTY + 光标包装后端启动本地 Shell/容器，确保默认竖线光标与实时切换生效；非 POSIX 平台回退到 Lib-Terminal 内置 OpenShellAsync
export Task<ht::TerminalResult<ht::TerminalSession>> OpenCursorAwareShellAsync(
    ht::TerminalShellOptions options,
    TaskScope tasks) {
    const ht::TerminalSize initial_size{.columns = 80, .rows = 24};
    auto pty_res = co_await pt::ConnectLocalPtyAsync(options, initial_size);
    if (pty_res.Succeeded()) {
        co_return co_await ht::OpenTransportAsync(
            pt::WrapTerminalBackendWithCursorMode(std::move(pty_res).Value(), std::move(tasks)),
            ht::TerminalSessionOptions{.initial_size = initial_size});
    }
    if (pty_res.Error().code == ht::TerminalErrorCode::Unsupported) {
        co_return co_await ht::OpenShellAsync(std::move(options));
    }
    co_return ht::TerminalResult<ht::TerminalSession>::Failure(std::move(pty_res).Error());
}

namespace {

void StorePaneCancelHandle(
    State<ps::WorkspaceTabs> tabs,
    ps::TabId tab_id,
    ps::PaneId pane_id,
    TaskHandle handle) {
    bool stored = false;
    tabs.Update([&stored, tab_id, pane_id, handle](ps::WorkspaceTabs& w) mutable {
        if (auto* tab = w.Find(tab_id)) {
            if (auto* pane = tab->FindPane(pane_id); pane != nullptr && pane->connecting) {
                pane->cancel_connect = [handle]() mutable { handle.Cancel(); };
                stored = true;
            }
        }
    });
    if (!stored) {
        handle.Cancel();
    }
}

void LaunchShellIntoPane(
    State<ps::WorkspaceTabs> tabs,
    const TaskScope& tasks,
    ps::TabId tab_id,
    ps::PaneId pane_id,
    ht::TerminalShellOptions options,
    bool fallback_to_console) {
    TaskHandle handle = tasks.Launch(
        [tabs, tasks, tab_id, pane_id, options = std::move(options), fallback_to_console]() mutable -> Task<void> {
            auto res = co_await OpenCursorAwareShellAsync(std::move(options), tasks);
            if (!res.Succeeded() && fallback_to_console &&
                res.Error().code == ht::TerminalErrorCode::Unsupported) {
                auto fallback = OpenConsoleSession();
                ps::WorkspaceTabs updated = tabs;
                if (auto* tab = updated.Find(tab_id)) {
                    if (auto* pane = tab->FindPane(pane_id)) {
                        if (fallback.Succeeded()) pane->AttachTerminal(std::move(fallback).Value());
                        else {
                            pane->connecting = false;
                            pane->cancel_connect = {};
                            pane->error = std::move(fallback).Error().message;
                        }
                        tabs = std::move(updated);
                        co_return;
                    }
                }
                if (fallback.Succeeded()) (void)co_await fallback.Value().CloseAsync();
                co_return;
            }

            ps::WorkspaceTabs updated = tabs;
            if (auto* tab = updated.Find(tab_id)) {
                if (auto* pane = tab->FindPane(pane_id)) {
                    if (res.Succeeded()) {
                        pane->AttachTerminal(std::move(res).Value());
                    } else {
                        pane->connecting = false;
                        pane->cancel_connect = {};
                        pane->error = std::move(res).Error().message;
                    }
                    tabs = std::move(updated);
                    co_return;
                }
            }
            if (res.Succeeded()) (void)co_await res.Value().CloseAsync();
        });
    StorePaneCancelHandle(tabs, tab_id, pane_id, std::move(handle));
}

} // namespace

// 通过当前已认证的 SSH 连接执行一次性只读系统探针，补充内核版本、时区、运行时间与发行版标识
export void ProbeTabRemoteSystemInfo(
    State<ps::WorkspaceTabs> tabs,
    const TaskScope& tasks,
    ps::TabId tab_id,
    std::function<void(std::string, std::string, std::string)> on_os_detected = {}) {
    std::shared_ptr<pssh::SshSessionController> controller;
    std::string saved_host_id;
    {
        const auto& current = tabs.Get();
        const auto* tab = current.Find(tab_id);
        if (tab == nullptr || !tab->ssh_controller || !tab->ssh_controller->IsSessionAlive()) {
            return;
        }
        controller = tab->ssh_controller;
        saved_host_id = tab->saved_host_id;
    }

    tasks.Launch([tabs, tab_id, controller = std::move(controller), saved_host_id = std::move(saved_host_id),
                  on_os_detected = std::move(on_os_detected)]() mutable -> Task<void> {
        auto res = co_await controller->ExecCommandAsync(pssh::BuildRemoteSystemInfoProbeCommand(), 8000);
        if (!res.Succeeded()) {
            plog::LogDebug("ssh", "Remote sysinfo probe skipped for tab #" + std::to_string(tab_id) +
                                      ": " + res.Error().message);
            co_return;
        }
        const pssh::RemoteSystemInfo info = pssh::ParseRemoteSystemInfoOutput(res.Value().stdout_text);
        if (info.kernel_version.empty() && info.timezone.empty() &&
            !info.uptime_seconds.has_value() && info.os_kind.empty() && info.os_label.empty()) {
            co_return;
        }

        bool applied = false;
        tabs.Update([&](ps::WorkspaceTabs& w) {
            auto* tab = w.Find(tab_id);
            if (tab == nullptr || tab->ssh_controller != controller) return;
            if (!info.kernel_version.empty()) tab->kernel_version = info.kernel_version;
            if (!info.timezone.empty()) tab->timezone = info.timezone;
            if (info.uptime_seconds.has_value()) tab->uptime_seconds = info.uptime_seconds;
            if (!info.os_kind.empty()) tab->os_kind = info.os_kind;
            if (!info.os_label.empty()) tab->os_label = info.os_label;
            applied = true;
        });
        if (applied && on_os_detected && !saved_host_id.empty() &&
            (!info.os_kind.empty() || !info.os_label.empty())) {
            on_os_detected(saved_host_id, info.os_kind, info.os_label);
        }
    });
}

// 在现有服务器或本地会话实例内新增独立终端子页签（SSH 复用已有认证会话，无需再次握手认证）
export void OpenAdditionalTerminalPane(
    State<ps::WorkspaceTabs> tabs,
    const TaskScope& tasks,
    ToastHandle toast,
    ps::TabId tab_id) {
    ps::SessionKind kind = ps::SessionKind::Console;
    std::shared_ptr<pssh::SshSessionController> controller;
    std::string local_shell_path;
    std::optional<pt::ContainerConfig> container_cfg;
    std::optional<pt::WslConfig> wsl_cfg;
    {
        const auto& current = tabs.Get();
        const auto* tab = current.Find(tab_id);
        if (tab == nullptr || !tab->CanOpenAdditionalPane()) return;
        kind = tab->kind;
        controller = tab->ssh_controller;
        local_shell_path = tab->local_shell_path;
        container_cfg = tab->container_config;
        wsl_cfg = tab->wsl_config;
    }

    if (kind == ps::SessionKind::Console) {
        auto res = OpenConsoleSession();
        tabs.Update([&](ps::WorkspaceTabs& w) {
            if (auto* tab = w.Find(tab_id)) {
                const ps::PaneId pane_id = tab->AppendPane({}, false);
                if (auto* pane = tab->FindPane(pane_id)) {
                    if (res.Succeeded()) pane->AttachTerminal(std::move(res).Value());
                    else pane->error = std::move(res).Error().message;
                }
            }
        });
        return;
    }

    ps::PaneId pane_id = 0;
    tabs.Update([&](ps::WorkspaceTabs& w) {
        if (auto* tab = w.Find(tab_id)) {
            pane_id = tab->AppendPane({}, true);
        }
    });
    if (pane_id == 0) return;

    if (kind == ps::SessionKind::Ssh && controller) {
        TaskHandle handle = tasks.Launch([tabs, tasks, toast, tab_id, pane_id, controller]() mutable -> Task<void> {
            const ht::TerminalSize initial_size{.columns = 80, .rows = 24};
            auto backend_res = co_await controller->OpenTerminalAsync(initial_size);
            if (!backend_res.Succeeded()) {
                const std::string err = backend_res.Error().message;
                plog::LogWarn("ssh", "Failed to open additional terminal pane: " + err);
                tabs.Update([&](ps::WorkspaceTabs& w) {
                    if (auto* tab = w.Find(tab_id); tab != nullptr && tab->ssh_controller == controller) {
                        if (auto* pane = tab->FindPane(pane_id)) {
                            pane->connecting = false;
                            pane->cancel_connect = {};
                            pane->error = err;
                        }
                    }
                });
                toast.Show(err);
                co_return;
            }
            auto session_res = co_await ht::OpenTransportAsync(
                pt::WrapTerminalBackendWithCursorMode(std::move(backend_res).Value(), tasks),
                ht::TerminalSessionOptions{.initial_size = initial_size});
            bool attached = false;
            tabs.Update([&](ps::WorkspaceTabs& w) {
                auto* tab = w.Find(tab_id);
                if (tab == nullptr || tab->ssh_controller != controller) return;
                if (auto* pane = tab->FindPane(pane_id)) {
                    if (session_res.Succeeded()) {
                        pane->AttachTerminal(std::move(session_res).Value());
                        attached = true;
                    } else {
                        pane->connecting = false;
                        pane->cancel_connect = {};
                        pane->error = session_res.Error().message;
                    }
                }
            });
            if (!attached && session_res.Succeeded()) {
                (void)co_await session_res.Value().CloseAsync();
            }
        });
        StorePaneCancelHandle(tabs, tab_id, pane_id, std::move(handle));
        return;
    }

    if (kind == ps::SessionKind::LocalShell) {
        std::optional<ht::TerminalShellOptions> shell;
        if (!local_shell_path.empty()) {
            shell = BuildExplicitShellOptions(local_shell_path);
        } else {
            shell = DefaultShellOptions();
        }
        if (shell.has_value()) {
            LaunchShellIntoPane(tabs, tasks, tab_id, pane_id, std::move(*shell), true);
        } else {
            auto res = OpenConsoleSession();
            tabs.Update([&](ps::WorkspaceTabs& w) {
                if (auto* tab = w.Find(tab_id)) {
                    if (auto* pane = tab->FindPane(pane_id)) {
                        if (res.Succeeded()) pane->AttachTerminal(std::move(res).Value());
                        else {
                            pane->connecting = false;
                            pane->error = std::move(res).Error().message;
                        }
                    }
                }
            });
        }
        return;
    }

    if (kind == ps::SessionKind::Container && container_cfg.has_value()) {
        auto spec = pt::BuildContainerExecSpec(*container_cfg);
        LaunchShellIntoPane(
            tabs,
            tasks,
            tab_id,
            pane_id,
            ht::TerminalShellOptions{
                .executable = std::move(spec.executable),
                .arguments = std::move(spec.arguments),
            },
            false);
        return;
    }

    if (kind == ps::SessionKind::Wsl && wsl_cfg.has_value()) {
        TaskHandle handle = tasks.Launch([tabs, tasks, tab_id, pane_id, cfg = std::move(*wsl_cfg)]() mutable -> Task<void> {
            const ht::TerminalSize initial_size{.columns = 80, .rows = 24};
            auto conn_res = co_await pt::ConnectWslAsync(std::move(cfg), initial_size);
            if (!conn_res.Succeeded()) {
                tabs.Update([&](ps::WorkspaceTabs& w) {
                    if (auto* tab = w.Find(tab_id)) {
                        if (auto* pane = tab->FindPane(pane_id)) {
                            pane->connecting = false;
                            pane->cancel_connect = {};
                            pane->error = conn_res.Error().message;
                        }
                    }
                });
                co_return;
            }
            auto session_res = co_await ht::OpenTransportAsync(
                pt::WrapTerminalBackendWithCursorMode(std::move(conn_res).Value(), tasks),
                ht::TerminalSessionOptions{.initial_size = initial_size});
            bool attached = false;
            tabs.Update([&](ps::WorkspaceTabs& w) {
                if (auto* tab = w.Find(tab_id)) {
                    if (auto* pane = tab->FindPane(pane_id)) {
                        if (session_res.Succeeded()) {
                            pane->AttachTerminal(std::move(session_res).Value());
                            attached = true;
                        } else {
                            pane->connecting = false;
                            pane->cancel_connect = {};
                            pane->error = session_res.Error().message;
                        }
                    }
                }
            });
            if (!attached && session_res.Succeeded()) {
                (void)co_await session_res.Value().CloseAsync();
            }
        });
        StorePaneCancelHandle(tabs, tab_id, pane_id, std::move(handle));
    }
}

export void SelectTerminalPane(
    State<ps::WorkspaceTabs> tabs,
    ps::TabId tab_id,
    ps::PaneId pane_id) {
    tabs.Update([tab_id, pane_id](ps::WorkspaceTabs& w) {
        if (auto* tab = w.Find(tab_id)) {
            (void)tab->SelectPane(pane_id);
        }
    });
}

// 关闭指定终端子页签并异步回收底层通道，最后一个子页签保留由顶栏服务器标签统一关闭
export void CloseTerminalPane(
    State<ps::WorkspaceTabs> tabs,
    const TaskScope& app_tasks,
    ps::TabId tab_id,
    ps::PaneId pane_id) {
    std::optional<ps::TerminalPane> removed;
    tabs.Update([&](ps::WorkspaceTabs& w) {
        if (auto* tab = w.Find(tab_id); tab != nullptr && tab->panes.size() > 1) {
            removed = tab->RemovePane(pane_id);
        }
    });
    if (!removed.has_value()) return;
    if (removed->cancel_connect) removed->cancel_connect();
    if (removed->terminal.has_value()) {
        try {
            app_tasks.Launch([s = std::move(*removed->terminal)]() -> Task<void> {
                (void)co_await s.CloseAsync();
            });
        } catch (...) {
        }
    }
}

} // namespace paniterm::ui
