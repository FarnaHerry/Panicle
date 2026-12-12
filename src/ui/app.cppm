export module app;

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
import paniterm.single_instance;
import paniterm.system_ssh;
import paniterm.transport;
import paniterm.workspace;
import paniterm.ui.connect;
import paniterm.ui.connect_types;
import paniterm.ui.home;
import paniterm.ui.home_form;
import paniterm.ui.icons;
import paniterm.ui.kit;
import paniterm.ui.local_launch;
import paniterm.ui.palette;
import paniterm.ui.launcher;
import paniterm.ui.panes;
import paniterm.ui.session_dialog;
import paniterm.ui.session_workspace;
import paniterm.ui.system_ssh;
import paniterm.ui.keys;
import paniterm.ui.settings;
import paniterm.ui.tabs;
import paniterm.ui.sftp;
import paniterm.ui.tunnel_dialog;
import paniterm.ui.theme;
import paniterm.ui.windows;

using namespace huxerui;
namespace ht = huxerui::terminal;
namespace ps = paniterm::session;
namespace pssh = paniterm::ssh;
namespace pt = paniterm::transport;
namespace pui = paniterm::ui;
namespace plog = paniterm::log;

using pui::CloseRemovedSessionsAsync;
using pui::CloseTab;
using pui::DuplicateTab;
using pui::OpenLocalShellTab;
using pui::OpenSshRequestTab;
using pui::ReconnectTab;

namespace {

const WindowOptions main_window_options{
    .title = "Paniterm",
    .initial_size = {1340.0F, 820.0F},
    .minimum_size = Size{420.0F, 500.0F},
    .content_mode = WindowContentMode::EdgeToEdge,
    .chrome_mode = WindowChromeMode::Custom,
    .title_bar_height = 40.0F,
};

struct TrayController {
    std::optional<WindowHandle> main_window;
    std::atomic<bool> quitting{false};

    void ShowAndActivate() const {
        if (main_window && main_window->IsOpen()) {
            main_window->Show();
            main_window->Activate();
        }
    }

    void HideWindow() const {
        if (main_window && main_window->IsOpen()) {
            main_window->Hide();
        }
    }
};

void PublishTrayPresentation(
    const ApplicationHandle& application,
    const std::shared_ptr<TrayController>& tray_ctl,
    StringVariant show_label,
    StringVariant hide_label,
    StringVariant quit_label) {
    application.SystemTray().Show(
        app::images::tray_icon,
        SystemTrayOptions{
            .tooltip = app::strings::app_title,
            .menu = {
                MenuItem(app::images::tray_icon, std::move(show_label), [tray_ctl] {
                    tray_ctl->ShowAndActivate();
                }),
                MenuItem(std::move(hide_label), [tray_ctl] {
                    tray_ctl->HideWindow();
                }),
                MenuSection{},
                MenuItem(std::move(quit_label), [application, tray_ctl] {
                    tray_ctl->quitting.store(true, std::memory_order_release);
                    application.Quit();
                }),
            },
        });
}

void InstallTray(ApplicationContext& context) {
    auto tray_ctl = std::make_shared<TrayController>();
    context.Provide(tray_ctl);
    context.Provide(std::make_shared<pui::ToolWindowRegistry>());
    context.Provide(std::make_shared<pui::SftpStoreRegistry>());
    const ApplicationHandle application = UseApplication();
    const SystemTrayHandle tray = application.SystemTray();
    tray.OnActivate([tray_ctl] { tray_ctl->ShowAndActivate(); });
    PublishTrayPresentation(
        application,
        tray_ctl,
        app::strings::tray_show,
        app::strings::tray_hide,
        app::strings::tray_quit);
}

std::int64_t CurrentEpochMs() noexcept {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

// 主工作区：统一 40px 顶栏（主页 + 标签 + 全局工具） + 主页连接管理器 / 会话工作区
[[huxerui::composable]]
View Workspace(State<ps::AppSettings> settings_state) {
    const ThemeSpec& theme = UseTheme();
    const pui::PanitermFonts& fonts = UseEnvironment<pui::PanitermFonts>();
    const ColorScheme& colors = theme.colors;
    const pui::PanitermPalette pal = pui::BuildPanitermPalette(theme.brightness);
    const ViewportClass viewport = UseViewportClass();
    const bool is_compact = viewport == ViewportClass::Compact;
    const ps::AppSettings& settings = settings_state;

    const State<ps::WorkspaceTabs> tabs = UseState(ps::WorkspaceTabs{});
    const State<bool> on_home = UseState(true);
    const State<bool> home_form_open = UseState(!is_compact);
    const State<bool> session_sidebar_open = UseState(!is_compact);
    const State<std::vector<ps::SavedHost>> saved_hosts = UseState(std::vector<ps::SavedHost>{});
    const State<ps::SystemSshDiscovery> system_ssh = UseState(ps::SystemSshDiscovery{});
    const State<std::uint64_t> system_ssh_revision = UseState(std::uint64_t{0});
    const State<std::uint64_t> latency_revision = UseState(std::uint64_t{0});
    const State<pui::LatencyMap> latency_map = UseState(pui::LatencyMap{});
    const State<std::vector<pt::LocalShellInfo>> local_shells = UseState(std::vector<pt::LocalShellInfo>{});
    const State<std::uint64_t> tunnel_revision = UseState(std::uint64_t{0});
    const State<pui::QuickConnectForm> home_form_state = UseState(pui::QuickConnectForm{
        .protocol = ps::SessionProtocol::Ssh,
        .host = TextEditingValue{},
        .port = TextEditingValue::FromText(std::to_string(settings.default_port)),
        .username = TextEditingValue::FromText(settings.default_username),
        .remember_credentials = true,
        .default_remote_dir = TextEditingValue::FromText(settings.default_sftp_dir),
    });

    const TaskScope tasks = UseTaskScope();
    const TaskScope app_tasks = UseApplicationTaskScope();
    const DialogHandle dialogs = UseDialog();
    const ToastHandle toast = UseToast();
    const PopupHandle popup = UsePopup();
    const ApplicationHandle application = UseApplication();
    const WindowHandle window = UseWindow();
    const ViewHandle title_local_anchor = UseViewHandle();
    const std::shared_ptr<TrayController> tray_ctl = UseService<TrayController>();
    const std::shared_ptr<pui::ToolWindowRegistry> tool_windows = UseService<pui::ToolWindowRegistry>();
    const std::shared_ptr<pui::SftpStoreRegistry> sftp_stores = UseService<pui::SftpStoreRegistry>();

    (void)tunnel_revision.Get();

    // WindowHandle::OnCloseRequest 内部通过 Lifecycle 注册，必须在组合期顶层调用
    window.OnCloseRequest([application, window, tray_ctl, settings_state] {
        if (tray_ctl->quitting.load(std::memory_order_acquire)) return false;
        if (settings_state.Get().close_to_tray && application.SystemTray().IsAvailable()) {
            window.Hide();
            return true;
        }
        return false;
    });

    Lifecycle([tray_ctl, window, app_tasks] {
        tray_ctl->main_window = window;
        ps::SetSingleInstanceActivationHandler([app_tasks, tray_ctl] {
            app_tasks.Post([tray_ctl] { tray_ctl->ShowAndActivate(); });
        });
        return [tray_ctl] {
            ps::ClearSingleInstanceActivationHandler();
            tray_ctl->main_window.reset();
        };
    });

    const std::string tray_show_text = UseString(app::strings::tray_show);
    const std::string tray_hide_text = UseString(app::strings::tray_hide);
    const std::string tray_quit_text = UseString(app::strings::tray_quit);
    Lifecycle([application, tray_ctl, tray_show_text, tray_hide_text, tray_quit_text] {
        PublishTrayPresentation(application, tray_ctl, tray_show_text, tray_hide_text, tray_quit_text);
        return [] {};
    }, settings.language);

    Lifecycle([cursor_style = settings.terminal_cursor_style] {
        pt::SetGlobalTerminalCursorStyle(cursor_style);
        return [] {};
    }, settings.terminal_cursor_style);

    auto bump_tunnel_revision = [tunnel_revision] {
        tunnel_revision.Update([](std::uint64_t& n) { ++n; });
    };
    auto bump_system_ssh = [system_ssh_revision] {
        system_ssh_revision.Update([](std::uint64_t& n) { ++n; });
    };
    auto bump_latency = [latency_revision] {
        latency_revision.Update([](std::uint64_t& n) { ++n; });
    };

    Lifecycle([tabs, saved_hosts, local_shells, tasks, app_tasks, toast, tool_windows, sftp_stores, bump_latency] {
        const auto loaded = ps::LoadSavedHostsDetailed();
        saved_hosts = loaded.hosts;
        if (loaded.parse_failed) {
            toast.Show(app::strings::toast_hosts_corrupt);
        }
        tasks.Launch([local_shells]() -> Task<void> {
            local_shells = co_await RunWorker(pt::DiscoverLocalShells);
        });
        bump_latency();
        return [tabs, app_tasks, tool_windows, sftp_stores] {
            if (tool_windows) tool_windows->CloseAll();
            if (sftp_stores) sftp_stores->Clear();
            ps::RemovedSessions to_close;
            for (const auto& tab : tabs->tabs) {
                if (tab.cancel_connect) {
                    to_close.removed_tabs.push_back(ps::RemovedTabEntry{
                        .id = tab.id,
                        .cancel_connect = tab.cancel_connect,
                    });
                }
                for (const auto& pane : tab.panes) {
                    if (pane.cancel_connect) to_close.pane_cancels.push_back(pane.cancel_connect);
                    if (pane.terminal) to_close.terminals.push_back(*pane.terminal);
                }
                if (tab.sftp) to_close.sftps.push_back(tab.sftp);
                if (tab.tunnels) to_close.tunnels.push_back(tab.tunnels);
                if (tab.ssh_controller) to_close.controllers.push_back(tab.ssh_controller);
            }
            CloseRemovedSessionsAsync(app_tasks, std::move(to_close));
        };
    });

    Lifecycle([tasks, system_ssh] {
        tasks.Launch([system_ssh]() -> Task<void> {
            system_ssh = co_await RunWorker([] { return ps::DiscoverSystemSshHosts(); });
        });
        return [] {};
    }, system_ssh_revision.Get());

    // 后台并发探测所有已保存与系统 SSH 主机端口的真实 TCP RTT，不阻塞 UI 线程
    Lifecycle([tasks, saved_hosts, system_ssh, latency_map] {
        std::vector<std::pair<std::string, std::uint16_t>> targets;
        std::unordered_set<std::string> seen;
        for (const auto& h : saved_hosts.Get()) {
            if (h.protocol != ps::SessionProtocol::Ssh && h.protocol != ps::SessionProtocol::Sftp) continue;
            if (h.host.empty() || h.port == 0) continue;
            const std::string key = pui::LatencyMap::Key(h.host, h.port);
            if (seen.insert(key).second) targets.emplace_back(h.host, h.port);
        }
        for (const auto& e : system_ssh.Get().hosts) {
            if (e.host.empty() || e.port == 0) continue;
            const std::string key = pui::LatencyMap::Key(e.host, e.port);
            if (seen.insert(key).second) targets.emplace_back(e.host, e.port);
        }
        if (!targets.empty()) {
            latency_map.Update([](pui::LatencyMap& m) { m.probing = true; });
            tasks.Launch([latency_map, targets = std::move(targets)]() mutable -> Task<void> {
                auto measured = co_await RunWorker([targets = std::move(targets)] {
                    std::unordered_map<std::string, int> out;
                    constexpr std::size_t kMaxWorkers = 8;
                    const std::size_t worker_count = std::min(kMaxWorkers, targets.size());
                    std::atomic<std::size_t> cursor{0};
                    std::mutex mu;
                    std::vector<std::thread> pool;
                    pool.reserve(worker_count);
                    for (std::size_t w = 0; w < worker_count; ++w) {
                        pool.emplace_back([&] {
                            while (true) {
                                const std::size_t idx = cursor.fetch_add(1, std::memory_order_relaxed);
                                if (idx >= targets.size()) break;
                                const auto& [host, port] = targets[idx];
                                const auto probe = pssh::ProbeTcpLatency(host, port, 2200);
                                std::lock_guard lock(mu);
                                out[pui::LatencyMap::Key(host, port)] = probe.reachable ? probe.rtt_ms : -1;
                            }
                        });
                    }
                    for (auto& t : pool) t.join();
                    return out;
                });
                latency_map.Update([measured = std::move(measured)](pui::LatencyMap& m) mutable {
                    for (auto& [k, v] : measured) m.rtt_ms[k] = v;
                    m.probing = false;
                });
            });
        }
        return [] {};
    }, latency_revision.Get(), system_ssh.Get().hosts.size());

    auto cleanup_removed_tab_id = [tool_windows, sftp_stores, bump_tunnel_revision](ps::TabId rid) {
        if (tool_windows) tool_windows->Close("tunnels:" + std::to_string(rid));
        if (sftp_stores) sftp_stores->Remove(rid);
        bump_tunnel_revision();
    };
    auto cleanup_removed_entries = [tool_windows, sftp_stores, bump_tunnel_revision, tabs, on_home](
                                       const std::vector<ps::RemovedTabEntry>& entries) {
        for (const auto& entry : entries) {
            if (tool_windows) tool_windows->Close("tunnels:" + std::to_string(entry.id));
            if (sftp_stores) sftp_stores->Remove(entry.id);
        }
        if (!entries.empty()) bump_tunnel_revision();
        if (tabs.Get().tabs.empty()) on_home = true;
    };

    auto save_host_metadata = [saved_hosts, toast](const ps::SavedHost& host)
        -> std::optional<std::vector<ps::SavedHost>> {
        auto list = saved_hosts.Get();
        const auto it = std::ranges::find(list, host.id, &ps::SavedHost::id);
        if (it != list.end()) *it = host;
        else list.push_back(host);
        if (!ps::SaveHostsToFile(list)) {
            toast.Show(app::strings::toast_host_save_failed);
            return std::nullopt;
        }
        return list;
    };
    auto on_save_host = [save_host_metadata, saved_hosts, toast, bump_latency](
                            const pui::SavedSessionSubmission& submission) {
        auto persisted = save_host_metadata(submission.host);
        if (!persisted) return false;
        const bool ok = submission.WriteCredentials();
        saved_hosts = std::move(*persisted);
        bump_latency();
        if (!ok) {
            plog::LogWarn("credentials", "Failed to update saved credentials");
            toast.Show(app::strings::toast_credential_save_failed);
            return false;
        }
        toast.Show(app::strings::toast_host_saved);
        return true;
    };
    auto on_ssh_connected = [saved_hosts](std::string host_id, std::string remote_banner) {
        if (host_id.empty()) return;
        auto list = saved_hosts.Get();
        const auto it = std::ranges::find(list, host_id, &ps::SavedHost::id);
        if (it == list.end()) return;
        it->last_connected_ms = CurrentEpochMs();
        const ps::OsIdentity detected = ps::DetectOsFromSshBanner(remote_banner);
        if (!detected.kind.empty() && it->os_kind.empty()) it->os_kind = detected.kind;
        if (!detected.label.empty() && it->os_label.empty()) it->os_label = detected.label;
        if (ps::SaveHostsToFile(list)) {
            saved_hosts = std::move(list);
        }
    };

    auto on_os_detected = [saved_hosts](std::string host_id, std::string os_kind, std::string os_label) {
        if (host_id.empty() || (os_kind.empty() && os_label.empty())) return;
        auto list = saved_hosts.Get();
        const auto it = std::ranges::find(list, host_id, &ps::SavedHost::id);
        if (it == list.end()) return;
        bool changed = false;
        if (!os_kind.empty() && it->os_kind != os_kind) {
            it->os_kind = os_kind;
            changed = true;
        }
        if (!os_label.empty() && it->os_label != os_label) {
            it->os_label = os_label;
            changed = true;
        }
        if (changed && ps::SaveHostsToFile(list)) {
            saved_hosts = std::move(list);
        }
    };

    auto on_connect = [tabs, tasks, app_tasks, dialogs, toast, bump_tunnel_revision, bump_system_ssh,
                       on_ssh_connected, on_os_detected, settings_state, on_home](pui::ConnectRequest req) {
        on_home = false;
        OpenSshRequestTab(
            tabs, tasks, app_tasks, dialogs, toast, bump_tunnel_revision, settings_state.Get(), std::move(req),
            bump_system_ssh, on_ssh_connected, on_os_detected);
    };
    auto on_open_local_shell = [tabs, tasks, on_home](std::string shell_path) {
        on_home = false;
        OpenLocalShellTab(tabs, tasks, std::move(shell_path));
    };
    auto on_open_serial_dialog = [dialogs, on_connect] {
        pui::ShowSerialTerminalDialog(dialogs, [on_connect](pt::SerialConfig cfg) {
            on_connect(pui::ConnectRequest{
                .protocol = ps::SessionProtocol::Serial,
                .serial_config = std::move(cfg),
            });
        });
    };
    auto on_open_container_dialog = [dialogs, on_connect] {
        pui::ShowContainerTerminalDialog(dialogs, [on_connect](pt::ContainerConfig cfg) {
            on_connect(pui::ConnectRequest{
                .protocol = ps::SessionProtocol::Container,
                .container_config = std::move(cfg),
            });
        });
    };
    auto on_open_wsl_dialog = [dialogs, on_connect] {
        pui::ShowWslTerminalDialog(dialogs, [on_connect](pt::WslConfig cfg) {
            on_connect(pui::ConnectRequest{
                .protocol = ps::SessionProtocol::Wsl,
                .wsl_config = std::move(cfg),
            });
        });
    };
    auto on_pick_key = [dialogs, bump_system_ssh](std::function<void(std::string)> on_pick) {
        pui::ShowKeyManagerDialog(dialogs, std::move(on_pick), bump_system_ssh);
    };
    auto open_keys_dialog = [dialogs, bump_system_ssh] {
        pui::ShowKeyManagerDialog(dialogs, {}, bump_system_ssh);
    };
    auto open_settings_dialog = [dialogs, settings_state, open_keys_dialog] {
        (void)pui::ShowSettingsDialog(dialogs, settings_state, open_keys_dialog);
    };
    auto open_advanced_session_dialog = [dialogs, saved_hosts, on_connect, on_save_host, on_pick_key](
                                            pui::QuickConnectForm form) {
        const bool is_edit = !form.editing_host_id.empty();
        pui::ShowSessionDialog(dialogs, std::move(form), is_edit, saved_hosts, on_connect, on_save_host, on_pick_key);
    };
    auto open_other_protocol_dialog = [dialogs, settings_state, saved_hosts, on_connect, on_save_host, on_pick_key] {
        const ps::AppSettings cur = settings_state.Get();
        pui::ShowSessionDialog(
            dialogs,
            pui::QuickConnectForm{
                .protocol = ps::SessionProtocol::Telnet,
                .port = TextEditingValue::FromText(std::to_string(cur.default_port)),
                .username = TextEditingValue::FromText(cur.default_username),
                .default_remote_dir = TextEditingValue::FromText(cur.default_sftp_dir),
            },
            false,
            saved_hosts,
            on_connect,
            on_save_host,
            on_pick_key);
    };
    auto open_add_session_shortcut = [on_home, home_form_open] {
        on_home = true;
        home_form_open = true;
    };

    const std::string tunnels_win_title = UseString(app::strings::tunnels_title);
    auto open_tunnels_for = [application, dialogs, tool_windows, settings_state,
                             tunnels_win_title, bump_tunnel_revision](const ps::SessionTab& tab) {
        if (!tab.tunnels) return;
        const std::vector<pssh::SshTunnelRule> saved =
            tab.ssh_config ? tab.ssh_config->tunnels : std::vector<pssh::SshTunnelRule>{};
        pui::OpenTunnelsWindow(
            application,
            dialogs,
            tool_windows,
            settings_state,
            tab.id,
            tunnels_win_title,
            tab.title,
            tab.tunnels,
            saved,
            bump_tunnel_revision);
    };

    const pui::TabCallbacks tab_callbacks{
        .on_select_home = [on_home] { on_home = true; },
        .on_select_tab = [tabs, on_home](ps::TabId id) {
            tabs.Update([id](ps::WorkspaceTabs& w) { w.active = id; });
            on_home = false;
        },
        .on_new_shell = [on_open_local_shell] { on_open_local_shell({}); },
        .on_add_session = open_add_session_shortcut,
        .on_toggle_sftp = [tabs] {
            tabs.Update([](ps::WorkspaceTabs& w) {
                if (auto* t = w.active ? w.Find(*w.active) : nullptr; t != nullptr && t->sftp) {
                    t->sftp_open = !t->sftp_open;
                }
            });
        },
        .on_open_keys = open_keys_dialog,
        .on_duplicate = [tabs, tasks, app_tasks, dialogs, toast, bump_tunnel_revision, settings_state, on_home](
                            ps::TabId id) {
            on_home = false;
            DuplicateTab(tabs, tasks, app_tasks, dialogs, toast, bump_tunnel_revision, settings_state.Get(), id);
        },
        .on_reconnect = [tabs, tasks, app_tasks, dialogs, toast, bump_tunnel_revision, cleanup_removed_tab_id,
                         on_home](ps::TabId id) {
            on_home = false;
            cleanup_removed_tab_id(id);
            ReconnectTab(tabs, tasks, app_tasks, dialogs, toast, bump_tunnel_revision, id);
        },
        .on_close = [tabs, app_tasks, cleanup_removed_entries](ps::TabId id) {
            cleanup_removed_entries(CloseTab(tabs, app_tasks, id));
        },
        .on_close_others = [tabs, app_tasks, cleanup_removed_entries](ps::TabId keep_id) {
            ps::RemovedSessions closed;
            tabs.Update([&closed, keep_id](ps::WorkspaceTabs& w) { closed = w.RemoveOtherTabs(keep_id); });
            std::vector<ps::RemovedTabEntry> entries;
            entries.reserve(closed.removed_tabs.size());
            for (const auto& item : closed.removed_tabs) entries.push_back({.id = item.id});
            CloseRemovedSessionsAsync(app_tasks, std::move(closed));
            cleanup_removed_entries(entries);
        },
        .on_close_right = [tabs, app_tasks, cleanup_removed_entries](ps::TabId pivot_id) {
            ps::RemovedSessions closed;
            tabs.Update([&closed, pivot_id](ps::WorkspaceTabs& w) { closed = w.RemoveTabsToRight(pivot_id); });
            std::vector<ps::RemovedTabEntry> entries;
            entries.reserve(closed.removed_tabs.size());
            for (const auto& item : closed.removed_tabs) entries.push_back({.id = item.id});
            CloseRemovedSessionsAsync(app_tasks, std::move(closed));
            cleanup_removed_entries(entries);
        },
    };

    const ps::WorkspaceTabs& current_tabs = tabs;
    const ps::SessionTab* active = current_tabs.ActiveTab();
    const bool showing_home = on_home.Get() || active == nullptr;

    auto show_local_menu_at = [popup, local_shells, on_open_local_shell, on_open_container_dialog,
                               on_open_serial_dialog, on_open_wsl_dialog, open_other_protocol_dialog](ViewHandle anchor) {
        pui::ShowLocalTerminalPopup(
            popup,
            anchor,
            local_shells.Get(),
            on_open_local_shell,
            on_open_container_dialog,
            on_open_serial_dialog,
            on_open_wsl_dialog,
            open_other_protocol_dialog);
    };

    View main_area;
    if (showing_home) {
        const std::size_t host_cnt = saved_hosts.Get().size();
        const std::size_t open_cnt = current_tabs.tabs.size();
        View home_status = Row {
            pui::StatusDot(pal.success, 6.5F),
            Text(UseString(app::strings::nav_home) + "  ·  " + std::to_string(host_cnt) + " " +
                 UseString(app::strings::home_scope_hosts) + "  ·  " + std::to_string(open_cnt) + " " +
                 UseString(app::strings::home_connected_tag))
                .Style({fonts.Ui(11.0F), pal.text_muted})
                .LineLimit(1)
                .With(Grow(1.0F)),
            is_compact
                ? View{}
                : View(Text("libssh2 " + pssh::Libssh2Version())
                           .Style({fonts.Mono(11.0F), pal.text_muted})),
        }.With(
            Frame{.height = 26.0F},
            Padding(EdgeInsets::Symmetric(12.0F, 0.0F)),
            Spacing(7.0F),
            CrossAlign(CrossAxisAlignment::Center),
            Background(pal.chrome_bg));

        View left_form = pui::HomeHostFormPanel(
            home_form_state,
            saved_hosts,
            latency_map.Get(),
            settings,
            pui::HomeFormCallbacks{
                .on_connect = on_connect,
                .on_save_host = on_save_host,
                .on_pick_key = on_pick_key,
                .on_open_advanced = open_advanced_session_dialog,
                .on_refresh_latency = bump_latency,
            });

        main_area = Column {
            pui::HomeManager(
                std::move(left_form),
                saved_hosts.Get(),
                system_ssh.Get(),
                current_tabs,
                latency_map.Get(),
                settings,
                home_form_open,
                pui::HomeManagerCallbacks{
                    .on_launch_saved = [saved_hosts, tabs, on_home, on_connect, home_form_state, home_form_open](
                                           ps::SavedHost h, bool force_new) {
                        if (!force_new) {
                            for (const auto& t : tabs.Get().tabs) {
                                if ((!t.saved_host_id.empty() && t.saved_host_id == h.id) ||
                                    (t.ssh_config.has_value() && t.ssh_config->host == h.host &&
                                     t.ssh_config->port == h.port && t.ssh_config->username == h.username)) {
                                    tabs.Update([id = t.id](ps::WorkspaceTabs& w) { w.active = id; });
                                    on_home = false;
                                    return;
                                }
                            }
                        }
                        auto req = pui::BuildConnectRequestFromSaved(h, pui::QuickConnectForm{}, saved_hosts.Get());
                        if (req.config.password.empty() &&
                            (h.protocol == ps::SessionProtocol::Ssh || h.protocol == ps::SessionProtocol::Sftp) &&
                            (h.auth == pssh::AuthMethod::Password || h.auth == pssh::AuthMethod::KeyboardInteractive)) {
                            pssh::ClearHostSecrets(req.config);
                            home_form_state = pui::FormFromSavedHost(h);
                            home_form_open = true;
                            return;
                        }
                        on_connect(std::move(req));
                    },
                    .on_edit_saved = [home_form_state, home_form_open, open_advanced_session_dialog](ps::SavedHost h) {
                        if (h.protocol != ps::SessionProtocol::Ssh && h.protocol != ps::SessionProtocol::Sftp) {
                            open_advanced_session_dialog(pui::FormFromSavedHost(h));
                            return;
                        }
                        home_form_state = pui::FormFromSavedHost(h);
                        home_form_open = true;
                    },
                    .on_duplicate_saved = [on_save_host](ps::SavedHost h) {
                        ps::SavedHost copy = h;
                        copy.id = ps::MakeUniqueHostId();
                        copy.name = (h.name.empty() ? h.host : h.name) + " (Copy)";
                        copy.last_connected_ms = 0;
                        (void)on_save_host(pui::SavedSessionSubmission{
                            .host = std::move(copy),
                            .credentials = pui::CredentialChange::Preserve,
                        });
                    },
                    .on_delete_host = [saved_hosts, bump_latency](std::string id) {
                        auto remaining = ps::RemoveSavedHost(saved_hosts.Get(), id);
                        if (!remaining) {
                            plog::LogWarn("hosts", remaining.error());
                            return false;
                        }
                        saved_hosts = std::move(*remaining);
                        bump_latency();
                        return true;
                    },
                    .on_launch_system_ssh = [on_connect, def_user = settings.default_username](ps::SystemSshHost e) {
                        auto req = pui::BuildConnectRequestFromSystemSsh(e, def_user, false);
                        req.display_title = !e.alias.empty() ? e.alias : e.host;
                        on_connect(std::move(req));
                    },
                    .on_save_system_ssh = [on_save_host, def_user = settings.default_username](ps::SystemSshHost e) {
                        (void)on_save_host(pui::SavedSessionSubmission{
                            .host = pui::BuildSavedHostFromSystemSsh(e, def_user),
                            .credentials = pui::CredentialChange::Preserve,
                        });
                    },
                    .on_edit_system_ssh = [home_form_state, home_form_open, def_user = settings.default_username](
                                              ps::SystemSshHost e) {
                        home_form_state = pui::FormFromSystemSsh(e, def_user);
                        home_form_open = true;
                    },
                    .on_open_local_menu = show_local_menu_at,
                    .on_open_keys = open_keys_dialog,
                    .on_refresh_system_ssh = bump_system_ssh,
                    .on_refresh_latency = bump_latency,
                })
                .Key("home_manager")
                .With(Grow(1.0F)),
            Divider(),
            std::move(home_status),
        }.With(Grow(1.0F), CrossAlign(CrossAxisAlignment::Stretch));
    } else {
        const ps::SessionTab& tab = *active;
        main_area = pui::SessionWorkspaceView(
            tab,
            saved_hosts.Get(),
            current_tabs,
            latency_map.Get(),
            settings,
            session_sidebar_open,
            pui::SessionWorkspaceCallbacks{
                .on_open_tunnels = [open_tunnels_for, tab] { open_tunnels_for(tab); },
                .on_tunnels_changed = bump_tunnel_revision,
                .on_toggle_sftp = [tabs, id = tab.id] {
                    tabs.Update([id](ps::WorkspaceTabs& w) {
                        if (auto* t = w.Find(id)) t->sftp_open = !t->sftp_open;
                    });
                },
                .on_close_sftp = [tabs, id = tab.id] {
                    tabs.Update([id](ps::WorkspaceTabs& w) {
                        if (auto* t = w.Find(id)) t->sftp_open = false;
                    });
                },
                .on_reconnect = [tabs, tasks, app_tasks, dialogs, toast, bump_tunnel_revision,
                                 cleanup_removed_tab_id, id = tab.id] {
                    cleanup_removed_tab_id(id);
                    ReconnectTab(tabs, tasks, app_tasks, dialogs, toast, bump_tunnel_revision, id);
                },
                .on_duplicate = [tab_callbacks, id = tab.id] {
                    if (tab_callbacks.on_duplicate) tab_callbacks.on_duplicate(id);
                },
                .on_connect_host = on_connect,
                .on_activate_tab = tab_callbacks.on_select_tab,
                .on_refresh_latency = bump_latency,
                .on_refresh_sysinfo = [tabs, tasks, on_os_detected, id = tab.id] {
                    pui::ProbeTabRemoteSystemInfo(tabs, tasks, id, on_os_detected);
                },
                .on_new_pane = [tabs, tasks, toast, id = tab.id] {
                    pui::OpenAdditionalTerminalPane(tabs, tasks, toast, id);
                },
                .on_select_pane = [tabs, id = tab.id](ps::PaneId pane_id) {
                    pui::SelectTerminalPane(tabs, id, pane_id);
                },
                .on_close_pane = [tabs, app_tasks, id = tab.id](ps::PaneId pane_id) {
                    pui::CloseTerminalPane(tabs, app_tasks, id, pane_id);
                },
            })
            .Key("session_workspace");
    }

    Environment drawer_env;
    drawer_env.Set(pui::BuildPanitermDrawerStyle(theme, viewport));

    const bool is_dark = theme.brightness == ThemeBrightness::Dark;
    View brand_anchor = Row {
        Image(app::images::app_icon)
            .Fit(ImageFit::Contain)
            .With(Frame{.width = 18.0F, .height = 18.0F}),
        is_compact
            ? View{}
            : View(Text(app::strings::app_title)
                       .Style({fonts.Ui(13.0F).WithWeight(FontWeight::SemiBold), colors.on_surface})),
    }.With(
        Padding(EdgeInsets::Symmetric(4.0F, 0.0F)),
        Spacing(is_compact ? 0.0F : 7.0F),
        CrossAlign(CrossAxisAlignment::Center));

    View title_sep = Row {}.With(
        Frame{.width = 1.0F, .height = 16.0F},
        Background(pal.border_default));

    View global_right_tools = Row {
        pui::ToolbarActionButton(
            pui::IconGlyph::Terminal,
            app::strings::action_local_shell,
            [show_local_menu_at, title_local_anchor] { show_local_menu_at(title_local_anchor); })
            .With(title_local_anchor)
            .Key("title_local_menu"),
        pui::ToolbarActionButton(
            pui::IconGlyph::Key,
            app::strings::action_keys,
            open_keys_dialog)
            .Key("title_keys"),
        pui::ToolbarActionButton(
            is_dark ? pui::IconGlyph::Sun : pui::IconGlyph::Moon,
            app::strings::action_toggle_theme,
            [settings_state, is_dark] {
                ps::AppSettings next = settings_state.Get();
                next.theme = is_dark ? ps::ThemePreference::Light : ps::ThemePreference::Dark;
                next = ps::NormalizeAppSettings(std::move(next));
                settings_state = next;
                (void)ps::SaveAppSettings(next);
            })
            .Key("title_theme_toggle"),
        pui::ToolbarActionButton(
            pui::IconGlyph::Settings,
            app::strings::action_settings,
            open_settings_dialog)
            .Key("title_settings"),
    }.With(Spacing(3.0F), CrossAlign(CrossAxisAlignment::Center));

    return ProvideEnvironment(
        std::move(drawer_env),
        Column {
            WindowTitleBar {
                std::move(brand_anchor),
                std::move(title_sep),
                pui::UnifiedTabStrip(tabs, showing_home, tab_callbacks),
                std::move(global_right_tools),
            }.With(
                Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
                Spacing(6.0F),
                CrossAlign(CrossAxisAlignment::Center),
                Background(pal.chrome_bg)),
            Divider(),
            std::move(main_area).With(Grow(1.0F), SafeAreaPadding{.top = false}),
        }
            .With(CrossAlign(CrossAxisAlignment::Stretch), Background(colors.background))
            .On<ViewEvents::KeyIntercept>([tabs, tab_callbacks, open_settings_dialog, settings_state](const KeyEvent& event) {
                if (event.type != KeyEventType::Down) return false;
                const bool primary = mcpplibs::os::is_macos
                    ? (event.modifiers.meta && !event.modifiers.control)
                    : (event.modifiers.control && !event.modifiers.meta);
                if (primary && !event.modifiers.alt && !event.modifiers.shift) {
                    if (event.key == Key::Comma) {
                        open_settings_dialog();
                        return true;
                    }
                    if (event.key == Key::Equal || event.key == Key::Minus || event.key == Key::Digit0) {
                        ps::AppSettings next = settings_state.Get();
                        if (event.key == Key::Equal) next.terminal_font_size += 1;
                        else if (event.key == Key::Minus) next.terminal_font_size -= 1;
                        else next.terminal_font_size = 14;
                        next = ps::NormalizeAppSettings(std::move(next));
                        settings_state = next;
                        (void)ps::SaveAppSettings(next);
                        return true;
                    }
                }
                return pui::HandleTabKeyShortcut(event, tabs, tab_callbacks);
            }));
}

} // namespace

export View App() {
    const State<ps::AppSettings> settings = UseState(ps::LoadAppSettings());
    const ps::AppSettings& current = settings;
    const ThemeBrightness brightness =
        current.theme == ps::ThemePreference::Dark
            ? ThemeBrightness::Dark
            : (current.theme == ps::ThemePreference::Light
                   ? ThemeBrightness::Light
                   : UseSystemThemeBrightness());

    const pui::PanitermFonts fonts = pui::ResolvePanitermFonts(current);
    Environment env;
    env.Set(fonts);
    if (!current.language.empty()) {
        env.Set(Locale::FromLanguageTag(current.language));
    }

    return ProvideEnvironment(
        std::move(env),
        Theme {
            pui::BuildPanitermThemeDefinition(brightness, fonts),
            Workspace(settings),
        });
}

const Application application{
    App,
    {
        .window = main_window_options,
        .show_debug_overlay = false,
        .application_hooks = {ht::Install, huxerui::deviceio::Install, InstallTray},
    },
};
