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
import paniterm.ui.icons;
import paniterm.ui.kit;
import paniterm.ui.palette;
import paniterm.ui.launcher;
import paniterm.ui.session_dialog;
import paniterm.ui.keys;
import paniterm.ui.settings;
import paniterm.ui.tabs;
import paniterm.ui.sftp;
import paniterm.ui.system_ssh;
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
    .initial_size = {1280.0F, 760.0F},
    .minimum_size = Size{420.0F, 480.0F},
    .content_mode = WindowContentMode::EdgeToEdge,
    .chrome_mode = WindowChromeMode::Custom,
    .title_bar_height = 44.0F,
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

StringVariant FormatStatus(const ht::TerminalSnapshot& snap) {
    if (snap.error) return StringVariant(snap.error->message);
    switch (snap.status) {
        case ht::TerminalStatus::Open: return app::strings::status_ready;
        case ht::TerminalStatus::Closing: return app::strings::status_closing;
        case ht::TerminalStatus::Closed: return app::strings::status_closed;
        case ht::TerminalStatus::Failed: return app::strings::status_failed;
        case ht::TerminalStatus::Exited:
            if (snap.exit && snap.exit->code) {
                return StringVariant::Format(app::strings::status_exited, *snap.exit->code);
            }
            return app::strings::status_disconnected;
    }
    return {};
}

Color StatusIndicatorColor(
    const ht::TerminalSnapshot& snap,
    const ColorScheme& colors,
    const pui::PanitermPalette& pal) noexcept {
    if (snap.error || snap.status == ht::TerminalStatus::Failed) return colors.error;
    if (snap.status == ht::TerminalStatus::Open) return pal.success;
    if (snap.status == ht::TerminalStatus::Closing) return pal.warning;
    return colors.on_surface_variant;
}

std::string BackendBadgeLabel(const ps::SessionTab& tab) {
    if (tab.kind == ps::SessionKind::Serial && tab.serial_config.has_value()) {
        return std::to_string(tab.serial_config->baud_rate) + " baud";
    }
    if (tab.tcp_config.has_value()) {
        if (tab.kind == ps::SessionKind::TlsTcp) return "TLS";
        if (tab.kind == ps::SessionKind::RawTcp) return "Raw TCP";
        return "Telnet";
    }
    if (tab.unix_socket_config.has_value()) return "Unix Socket";
    if (tab.container_config.has_value()) {
        return tab.container_config->runtime == pt::ContainerRuntime::Podman ? "Podman" : "Docker";
    }
    if (tab.wsl_config.has_value()) return "WSL";
    if (tab.kind == ps::SessionKind::Sftp) return "SFTP · libssh2 " + pssh::Libssh2Version();
    return "libssh2 " + pssh::Libssh2Version();
}

bool HasReconnectTarget(const ps::SessionTab& tab) noexcept {
    return tab.ssh_config.has_value() || tab.serial_config.has_value() ||
           tab.tcp_config.has_value() || tab.unix_socket_config.has_value() ||
           tab.container_config.has_value() || tab.wsl_config.has_value();
}

Color StatusBarAlpha(Color c, float alpha) noexcept {
    c.alpha = alpha;
    return c;
}

[[huxerui::composable]]
View StatusBarAction(
    pui::IconGlyph icon,
    StringResource label,
    bool active,
    std::function<void()> on_click,
    bool compact_icon_only = false) {
    const ThemeSpec& theme = UseTheme();
    const ColorScheme& colors = theme.colors;
    const Color fg = active ? colors.on_primary_container : colors.on_surface_variant;
    const std::string label_str = UseString(label);
    return Row {
        pui::GlyphIcon(icon, 12.5F, fg),
        compact_icon_only
            ? View{}
            : View(Text(label).Style({Font::System(11.5F).WithWeight(FontWeight::Medium), fg})),
    }.With(
        Padding(compact_icon_only ? EdgeInsets::Symmetric(6.0F, 3.0F) : EdgeInsets::Symmetric(8.0F, 2.5F)),
        Spacing(compact_icon_only ? 0.0F : 5.0F),
        CrossAlign(CrossAxisAlignment::Center),
        CornerRadius(5.5F),
        Background(active ? colors.primary_container : Color::Transparent()),
        Border{active ? StatusBarAlpha(colors.primary, 0.36F) : Color::Transparent(), active ? 1.0F : 0.0F},
        Tooltip(label),
        Semantics{.role = SemanticRole::Button, .label = label_str, .selected = active},
        Indication{
            .geometry = IndicationGeometry{.clip_corner_radii = CornerRadii{5.5F}},
            .hover = IndicationLayer{
                .fill = active ? Color::Transparent() : StatusBarAlpha(colors.on_surface, 0.08F),
                .placement = IndicationPlacement::BehindContent,
            },
            .press = IndicationLayer{
                .fill = StatusBarAlpha(colors.on_surface, 0.14F),
                .placement = IndicationPlacement::BehindContent,
            },
        })
     .OnClick(std::move(on_click));
}

[[huxerui::composable]]
View SessionPane(
    ht::TerminalSession session,
    const ps::SessionTab& tab,
    int terminal_font_size,
    const std::string& terminal_font_family,
    std::function<void()> on_reconnect,
    std::function<void()> on_toggle_sftp,
    std::function<void()> on_open_tunnels) {
    const ThemeSpec& theme = UseTheme();
    const ColorScheme& colors = theme.colors;
    const pui::PanitermPalette pal = pui::BuildPanitermPalette(theme.brightness);
    const bool compact = UseViewportClass() == ViewportClass::Compact;
    const ViewHandle focus = UseViewHandle();
    const TaskScope tasks = UseTaskScope();
    Lifecycle([focus, tasks] {
        tasks.Launch([focus]() -> Task<void> {
            // 让当前挂载/点击事件及弹窗或抽屉退场动画先完成，再把焦点精确落入终端控件
            co_await Delay(std::chrono::milliseconds(16));
            bool focused = focus.RequestFocus(false);
            for (int attempt = 0; attempt < 20 && !focused; ++attempt) {
                co_await Delay(std::chrono::milliseconds(20));
                focused = focus.RequestFocus(false);
            }
            if (focused) {
                co_await Delay(std::chrono::milliseconds(32));
                (void)focus.RequestFocus(false);
            }
        });
        return [] {};
    }, tab.id, tab.terminal_revision);
    const ht::TerminalSnapshot snap = session.Snapshot();
    const bool ended = snap.status == ht::TerminalStatus::Exited ||
                       snap.status == ht::TerminalStatus::Closed ||
                       snap.status == ht::TerminalStatus::Failed;
    const bool can_reconnect = HasReconnectTarget(tab);
    const std::size_t active_tunnels = tab.tunnels ? tab.tunnels->ListActiveTunnels().size() : 0;
    const std::string dims =
        std::to_string(snap.size.columns) + " \xC3\x97 " + std::to_string(snap.size.rows);
    return Column {
        Column {
            ht::Terminal(session, pui::BuildPanitermTerminalStyle(theme, terminal_font_size, terminal_font_family))
                .Key(tab.id)
                .With(Grow(1.0F), focus),
        }
            .With(Grow(1.0F), CrossAlign(CrossAxisAlignment::Stretch))
            .On<ViewEvents::PointerIntercept>([focus](const PointerEvent& event) {
                if (event.type == PointerEventType::Down &&
                    (event.changed_button == PointerButton::Primary ||
                     event.device_kind == PointerDeviceKind::Touch)) {
                    (void)focus.RequestFocus(false);
                }
                return false;
            }),
        Divider(),
        Row {
            pui::StatusDot(StatusIndicatorColor(snap, colors, pal), 7.0F),
            Text(FormatStatus(snap))
                .Style({Font::System(11.5F), colors.on_surface_variant})
                .LineLimit(1)
                .Key("status")
                .With(Grow(1.0F)),
            (ended && can_reconnect && on_reconnect)
                ? StatusBarAction(pui::IconGlyph::Reconnect, app::strings::tab_reconnect, false, on_reconnect, compact)
                      .Key("reconnect")
                : View{},
            (tab.tunnels && on_open_tunnels)
                ? StatusBarAction(pui::IconGlyph::Network, app::strings::action_tunnels,
                                  active_tunnels > 0, on_open_tunnels, compact)
                      .Key("tunnels_btn")
                : View{},
            (tab.sftp && on_toggle_sftp)
                ? StatusBarAction(pui::IconGlyph::Sftp,
                                  tab.sftp_open ? app::strings::action_hide_sftp : app::strings::action_sftp,
                                  tab.sftp_open, on_toggle_sftp, compact)
                      .Key("sftp_toggle")
                : View{},
            compact
                ? View{}
                : View(Text(BackendBadgeLabel(tab))
                           .Style({Font::Monospace(11.0F), colors.on_surface_variant})
                           .Key("ssh_version")),
            Text(dims)
                .Style({Font::Monospace(11.0F), colors.on_surface_variant})
                .Key("dimensions"),
        }.Key("status_bar")
         .With(Frame{.min_height = 28.0F},
               Padding(compact ? EdgeInsets::Symmetric(8.0F, 3.0F) : EdgeInsets::Symmetric(12.0F, 3.0F)),
               Spacing(compact ? 5.0F : 8.0F),
               CrossAlign(CrossAxisAlignment::Center),
               Background(colors.surface)),
    }.Key("session_pane").With(Grow(1.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View StandaloneSftpPane(
    const ps::SessionTab& tab,
    std::function<void()> on_open_tunnels) {
    const ThemeSpec& theme = UseTheme();
    const ColorScheme& colors = theme.colors;
    const pui::PanitermPalette pal = pui::BuildPanitermPalette(theme.brightness);
    const bool compact = UseViewportClass() == ViewportClass::Compact;
    const std::size_t active_tunnels = tab.tunnels ? tab.tunnels->ListActiveTunnels().size() : 0;
    return Column {
        pui::SftpPanel(tab.id, tab.sftp, tab.default_remote_dir)
            .Key("sftp_full_" + std::to_string(tab.id))
            .With(Grow(1.0F)),
        Divider(),
        Row {
            pui::StatusDot(pal.accent_cyan, 7.0F),
            Text(tab.title)
                .Style({Font::System(11.5F), colors.on_surface_variant})
                .LineLimit(1)
                .Key("status")
                .With(Grow(1.0F)),
            (tab.tunnels && on_open_tunnels)
                ? StatusBarAction(pui::IconGlyph::Network, app::strings::action_tunnels,
                                  active_tunnels > 0, on_open_tunnels, compact)
                      .Key("sftp_tunnels_btn")
                : View{},
            compact
                ? View{}
                : View(Text(BackendBadgeLabel(tab))
                           .Style({Font::Monospace(11.0F), colors.on_surface_variant})
                           .Key("ssh_version")),
        }.Key("sftp_status_bar")
         .With(Frame{.min_height = 28.0F},
               Padding(compact ? EdgeInsets::Symmetric(8.0F, 3.0F) : EdgeInsets::Symmetric(12.0F, 3.0F)),
               Spacing(compact ? 5.0F : 8.0F),
               CrossAlign(CrossAxisAlignment::Center),
               Background(colors.surface)),
    }.Key("sftp_only_pane").With(Grow(1.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

// 协调工作区会话操作，持久化成功后再更新侧栏并提示结果
[[huxerui::composable]]
View Workspace(State<ps::AppSettings> settings_state) {
    const ThemeSpec& theme = UseTheme();
    const ColorScheme& colors = theme.colors;
    const pui::PanitermPalette pal = pui::BuildPanitermPalette(theme.brightness);
    const ViewportClass viewport = UseViewportClass();
    const bool is_compact = viewport == ViewportClass::Compact;
    const ps::AppSettings& settings = settings_state;

    const State<ps::WorkspaceTabs> tabs = UseState(ps::WorkspaceTabs{});
    const State<std::vector<ps::SavedHost>> saved_hosts = UseState(std::vector<ps::SavedHost>{});
    const State<ps::SystemSshDiscovery> system_ssh = UseState(ps::SystemSshDiscovery{});
    const State<std::uint64_t> system_ssh_revision = UseState(std::uint64_t{0});
    const State<TextEditingValue> sidebar_search = UseState(TextEditingValue{});
    const State<bool> compact_sidebar_open = UseState(false);
    const State<std::uint64_t> tunnel_revision = UseState(std::uint64_t{0});
    const State<std::vector<Frame>> split_frames = UseState(std::vector<Frame>{
        {.width = 256.0F, .min_width = 180.0F, .max_width = 440.0F},
        {.min_width = 280.0F},
    });
    const State<std::vector<Grow>> split_grows = UseState(std::vector<Grow>{Grow(0.0F), Grow(1.0F)});
    const TaskScope tasks = UseTaskScope();
    const TaskScope app_tasks = UseApplicationTaskScope();
    const DialogHandle dialogs = UseDialog();
    const ToastHandle toast = UseToast();
    const ApplicationHandle application = UseApplication();
    const WindowHandle window = UseWindow();
    const std::shared_ptr<TrayController> tray_ctl = UseService<TrayController>();
    const std::shared_ptr<pui::ToolWindowRegistry> tool_windows = UseService<pui::ToolWindowRegistry>();
    const std::shared_ptr<pui::SftpStoreRegistry> sftp_stores = UseService<pui::SftpStoreRegistry>();

    (void)tunnel_revision.Get();

    // WindowHandle::OnCloseRequest 内部通过 Lifecycle 注册，必须在组合期顶层调用
    window.OnCloseRequest([application, window, tray_ctl, settings_state] {
        if (tray_ctl->quitting.load(std::memory_order_acquire)) {
            return false;
        }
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

    Lifecycle([tabs, saved_hosts, tasks, app_tasks, toast, tool_windows, sftp_stores] {
        const auto loaded = ps::LoadSavedHostsDetailed();
        saved_hosts = loaded.hosts;
        if (loaded.parse_failed) {
            toast.Show(app::strings::toast_hosts_corrupt);
        }
        OpenLocalShellTab(tabs, tasks);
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
                if (tab.terminal) to_close.terminals.push_back(*tab.terminal);
                if (tab.sftp) to_close.sftps.push_back(tab.sftp);
                if (tab.tunnels) to_close.tunnels.push_back(tab.tunnels);
            }
            CloseRemovedSessionsAsync(app_tasks, std::move(to_close));
        };
    });

    auto bump_tunnel_revision = [tunnel_revision] {
        tunnel_revision.Update([](std::uint64_t& n) { ++n; });
    };
    auto bump_system_ssh = [system_ssh_revision] {
        system_ssh_revision.Update([](std::uint64_t& n) { ++n; });
    };
    Lifecycle([tasks, system_ssh] {
        tasks.Launch([system_ssh]() -> Task<void> {
            system_ssh = co_await RunWorker([] { return ps::DiscoverSystemSshHosts(); });
        });
        return [] {};
    }, system_ssh_revision.Get());
    auto cleanup_removed_tab_id = [tool_windows, sftp_stores, bump_tunnel_revision](ps::TabId rid) {
        if (tool_windows) tool_windows->Close("tunnels:" + std::to_string(rid));
        if (sftp_stores) sftp_stores->Remove(rid);
        bump_tunnel_revision();
    };
    auto cleanup_removed_entries = [tool_windows, sftp_stores, bump_tunnel_revision](
                                       const std::vector<ps::RemovedTabEntry>& entries) {
        for (const auto& entry : entries) {
            if (tool_windows) tool_windows->Close("tunnels:" + std::to_string(entry.id));
            if (sftp_stores) sftp_stores->Remove(entry.id);
        }
        if (!entries.empty()) bump_tunnel_revision();
    };

    auto on_connect = [tabs, tasks, app_tasks, dialogs, toast, bump_tunnel_revision, bump_system_ssh, settings_state,
                       compact_sidebar_open](pui::ConnectRequest req) {
        compact_sidebar_open = false;
        OpenSshRequestTab(
            tabs, tasks, app_tasks, dialogs, toast, bump_tunnel_revision, settings_state.Get(), std::move(req),
            bump_system_ssh);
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
    auto on_save_host = [save_host_metadata, saved_hosts, toast](const pui::SavedSessionSubmission& submission) {
        auto persisted = save_host_metadata(submission.host);
        if (!persisted) return false;
        const bool ok = submission.WriteCredentials();
        saved_hosts = std::move(*persisted);
        if (!ok) {
            plog::LogWarn("credentials", "Failed to update saved credentials");
            toast.Show(app::strings::toast_credential_save_failed);
            return false;
        }
        toast.Show(app::strings::toast_host_saved);
        return true;
    };
    auto on_pick_key = [dialogs, bump_system_ssh](std::function<void(std::string)> on_pick) {
        pui::ShowKeyManagerDialog(dialogs, std::move(on_pick), bump_system_ssh);
    };
    const std::string tunnels_win_title = UseString(app::strings::tunnels_title);

    auto open_keys_dialog = [dialogs, bump_system_ssh] {
        pui::ShowKeyManagerDialog(dialogs, {}, bump_system_ssh);
    };
    auto open_settings_dialog = [dialogs, settings_state, open_keys_dialog] {
        (void)pui::ShowSettingsDialog(dialogs, settings_state, open_keys_dialog);
    };
    auto open_edit_system_host = [dialogs, saved_hosts, on_connect, on_save_host, on_pick_key,
                                  compact_sidebar_open](pui::QuickConnectForm form) {
        compact_sidebar_open = false;
        pui::ShowSessionDialog(
            dialogs,
            std::move(form),
            false,
            saved_hosts,
            on_connect,
            on_save_host,
            on_pick_key);
    };
    auto open_add_session = [dialogs, settings_state, saved_hosts, on_connect, on_save_host, on_pick_key,
                             compact_sidebar_open] {
        compact_sidebar_open = false;
        const ps::AppSettings cur = settings_state.Get();
        pui::ShowSessionDialog(
            dialogs,
            pui::QuickConnectForm{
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
    auto open_edit_session = [dialogs, saved_hosts, on_connect, on_save_host, on_pick_key,
                              compact_sidebar_open](const ps::SavedHost& host) {
        compact_sidebar_open = false;
        pui::ShowEditSessionDialog(
            dialogs,
            host,
            saved_hosts,
            on_connect,
            on_save_host,
            on_pick_key);
    };

    const pui::TabCallbacks tab_callbacks{
        .on_new_shell = [tabs, tasks] { OpenLocalShellTab(tabs, tasks); },
        .on_add_session = open_add_session,
        .on_toggle_sftp = [tabs, compact_sidebar_open] {
            compact_sidebar_open = false;
            tabs.Update([](ps::WorkspaceTabs& w) {
                if (auto* t = w.active ? w.Find(*w.active) : nullptr; t != nullptr && t->sftp) {
                    t->sftp_open = !t->sftp_open;
                }
            });
        },
        .on_open_keys = open_keys_dialog,
        .on_duplicate = [tabs, tasks, app_tasks, dialogs, toast, bump_tunnel_revision, settings_state](ps::TabId id) {
            DuplicateTab(
                tabs, tasks, app_tasks, dialogs, toast, bump_tunnel_revision, settings_state.Get(), id);
        },
        .on_reconnect = [tabs, tasks, app_tasks, dialogs, toast, bump_tunnel_revision, cleanup_removed_tab_id](
                            ps::TabId id) {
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

    const ps::WorkspaceTabs& current = tabs;
    const ps::SessionTab* active = current.ActiveTab();

    StringVariant fallback_text = app::strings::empty_title;
    if (active) {
        if (!active->error.empty()) fallback_text = StringVariant(active->error);
        else if (active->connecting) fallback_text = StringVariant::Format(app::strings::status_connecting, active->title);
        else fallback_text = app::strings::status_opening;
    }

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

    View terminal_body = [&]() -> View {
        if (active && active->kind == ps::SessionKind::Sftp && active->sftp) {
            return StandaloneSftpPane(
                *active,
                [open_tunnels_for, tab = *active] { open_tunnels_for(tab); });
        }
        if (active && active->terminal) {
            return SessionPane(
                *active->terminal,
                *active,
                settings.terminal_font_size,
                settings.terminal_font_family,
                [tabs, tasks, app_tasks, dialogs, toast, bump_tunnel_revision, cleanup_removed_tab_id, id = active->id] {
                    cleanup_removed_tab_id(id);
                    ReconnectTab(tabs, tasks, app_tasks, dialogs, toast, bump_tunnel_revision, id);
                },
                [tabs, id = active->id] {
                    tabs.Update([id](ps::WorkspaceTabs& w) {
                        if (auto* t = w.Find(id)) t->sftp_open = !t->sftp_open;
                    });
                },
                [open_tunnels_for, tab = *active] { open_tunnels_for(tab); });
        }
        return View(Column {
              Row {
                  pui::GlyphIcon(
                      (active && !active->error.empty()) ? pui::IconGlyph::Shield : pui::IconGlyph::Terminal,
                      22.0F,
                      (active && !active->error.empty()) ? colors.error : colors.primary),
              }.With(
                  Frame{.width = 46.0F, .height = 46.0F},
                  MainAlign(MainAxisAlignment::Center),
                  CrossAlign(CrossAxisAlignment::Center),
                  CornerRadius(12.0F),
                  Background((active && !active->error.empty()) ? pal.danger_container : colors.primary_container)),
              Text(std::move(fallback_text))
                  .Style({Font::System(13.5F),
                          (active && !active->error.empty()) ? colors.error : colors.on_surface_variant})
                  .Align(TextAlign::Center),
              (active && !active->connecting && HasReconnectTarget(*active))
                  ? View(pui::ActionButton(
                             app::strings::tab_reconnect,
                             [tabs, tasks, app_tasks, dialogs, toast, bump_tunnel_revision, cleanup_removed_tab_id,
                              id = active->id] {
                                 cleanup_removed_tab_id(id);
                                 ReconnectTab(tabs, tasks, app_tasks, dialogs, toast, bump_tunnel_revision, id);
                             },
                             pui::ActionTone::Primary))
                  : View{},
          }
              .Key("terminal_fallback")
              .With(Grow(1.0F), Padding(24.0F), Spacing(14.0F),
                    MainAlign(MainAxisAlignment::Center), CrossAlign(CrossAxisAlignment::Center),
                    Background(pal.terminal_bg)));
    }();

    View system_ssh_view = pui::SystemSshSection(
        system_ssh.Get(),
        sidebar_search.Get().text,
        settings.default_username,
        on_connect,
        [save_host_metadata, saved_hosts, toast](ps::SavedHost host) {
            if (auto persisted = save_host_metadata(host)) {
                saved_hosts = std::move(*persisted);
                toast.Show(app::strings::toast_host_saved);
            }
        },
        open_edit_system_host,
        open_keys_dialog,
        bump_system_ssh);

    View sidebar = pui::ConnectSidebar(
        saved_hosts,
        on_connect,
        open_add_session,
        open_edit_session,
        [saved_hosts](std::string id) {
            auto remaining = ps::RemoveSavedHost(saved_hosts.Get(), id);
            if (!remaining) {
                plog::LogWarn("hosts", remaining.error());
                return false;
            }
            saved_hosts = std::move(*remaining);
            return true;
        },
        sidebar_search,
        std::move(system_ssh_view))
        .Key("hosts_sidebar");

    View workspace_pane = Column {
        pui::TabBar(tabs, tab_callbacks),
        Divider(),
        std::move(terminal_body),
    }.Key("workspace_pane").With(Grow(1.0F), CrossAlign(CrossAxisAlignment::Stretch));

    std::optional<EndDrawer> end_drawer;
    if (active && active->kind != ps::SessionKind::Sftp && active->sftp && active->sftp_open) {
        end_drawer.emplace(
            EndDrawer(pui::SftpPanel(active->id, active->sftp, active->default_remote_dir))
                .Open(true)
                .OnOpenChanged([tabs, id = active->id](bool next) {
                    tabs.Update([id, next](ps::WorkspaceTabs& w) {
                        if (auto* t = w.Find(id)) t->sftp_open = next;
                    });
                }));
    }

    // 保持 DrawerLayout -> SplitLayout(workspace_host) 结构稳定，防止断点切换或开关 SFTP 时
    // HuxerUI 同步挂载新终端视图导致同一 TerminalSession 抛出重复绑定异常
    const std::vector<Frame> frames_cur = split_frames.Get();
    const std::vector<Grow> grows_cur = split_grows.Get();
    std::vector<View> split_panes;
    if (!is_compact) {
        split_panes.push_back(std::move(sidebar).With(frames_cur[0], grows_cur[0]).Key("hosts_sidebar"));
        split_panes.push_back(std::move(workspace_pane).With(frames_cur[1], grows_cur[1]).Key("workspace_host"));
    } else {
        split_panes.push_back(std::move(workspace_pane).With(Frame{.min_width = 0.0F}, Grow(1.0F)).Key("workspace_host"));
    }

    View split_host = SplitLayout(std::move(split_panes))
        .OnChanged([split_frames, split_grows, is_compact](const std::vector<SplitChange>& changes) {
            if (is_compact) return;
            std::vector<Frame> next_frames = split_frames.Get();
            std::vector<Grow> next_grows = split_grows.Get();
            for (const auto& change : changes) {
                if (change.index < next_frames.size()) {
                    next_frames[change.index] = change.frame;
                    next_grows[change.index] = change.grow;
                }
            }
            split_frames = std::move(next_frames);
            split_grows = std::move(next_grows);
        })
        .With(Grow(1.0F));

    View body_layout;
    if (is_compact) {
        StartDrawer start_drawer = StartDrawer(std::move(sidebar))
            .Open(compact_sidebar_open.Get())
            .OnOpenChanged([compact_sidebar_open](bool next) { compact_sidebar_open = next; });
        body_layout = end_drawer
            ? DrawerLayout(std::move(split_host), std::move(start_drawer), std::move(*end_drawer))
                  .With(Grow(1.0F))
            : DrawerLayout(std::move(split_host), std::move(start_drawer))
                  .With(Grow(1.0F));
    } else {
        body_layout = end_drawer
            ? DrawerLayout(std::move(split_host), std::move(*end_drawer)).With(Grow(1.0F))
            : DrawerLayout(std::move(split_host)).With(Grow(1.0F));
    }

    Environment drawer_env;
    drawer_env.Set(pui::BuildPanitermDrawerStyle(theme, viewport));

    const bool has_tunnels = active && active->tunnels;
    const std::size_t active_tunnel_count =
        has_tunnels ? active->tunnels->ListActiveTunnels().size() : 0;

    View brand_anchor = Row {
        Image(app::images::app_icon)
            .Fit(ImageFit::Contain)
            .With(Frame{.width = 20.0F, .height = 20.0F}),
        is_compact
            ? View{}
            : View(Text(app::strings::app_title)
                       .Style({Font::System(13.5F).WithWeight(FontWeight::SemiBold), colors.on_surface})),
    }.With(
        Padding(is_compact ? EdgeInsets::Symmetric(2.0F, 0.0F) : EdgeInsets::Symmetric(4.0F, 0.0F)),
        Spacing(is_compact ? 0.0F : 7.0F),
        CrossAlign(CrossAxisAlignment::Center));

    View title_sep = is_compact
        ? View{}
        : View(Row {}.With(
              Frame{.width = 1.0F, .height = 18.0F},
              Background(pal.border_default)));

    View left_action_group = Row {
        std::move(brand_anchor),
        std::move(title_sep),
        is_compact
            ? pui::ToolbarActionButton(
                  pui::IconGlyph::Hosts,
                  app::strings::action_toggle_sidebar,
                  [compact_sidebar_open, tabs] {
                      const bool next = !compact_sidebar_open.Get();
                      compact_sidebar_open = next;
                      if (next) {
                          tabs.Update([](ps::WorkspaceTabs& w) {
                              if (auto* t = w.active ? w.Find(*w.active) : nullptr) {
                                  t->sftp_open = false;
                              }
                          });
                      }
                  },
                  compact_sidebar_open.Get())
                  .Key("title_sidebar")
            : View{},
        is_compact
            ? pui::ToolbarActionButton(
                  pui::IconGlyph::Add,
                  app::strings::action_add_session,
                  open_add_session,
                  true)
                  .Key("title_add_session_compact")
            : pui::ToolbarPillButton(
                  pui::IconGlyph::Add,
                  app::strings::action_add_session,
                  open_add_session,
                  true)
                  .Key("title_add_session_pill"),
        pui::ToolbarActionButton(
            pui::IconGlyph::Terminal,
            app::strings::action_local_shell,
            [tabs, tasks] { OpenLocalShellTab(tabs, tasks); })
            .Key("title_shell"),
        pui::ToolbarActionButton(
            pui::IconGlyph::Key,
            app::strings::action_keys,
            open_keys_dialog)
            .Key("title_keys"),
        pui::ToolbarActionButton(
            pui::IconGlyph::Network,
            app::strings::action_tunnels,
            [open_tunnels_for, tabs] {
                if (const ps::SessionTab* cur_tab = tabs.Get().ActiveTab()) {
                    open_tunnels_for(*cur_tab);
                }
            },
            active_tunnel_count > 0,
            has_tunnels)
            .Key("title_tunnels"),
    }.Key("title_action_group")
     .With(Spacing(is_compact ? 4.0F : 6.0F), CrossAlign(CrossAxisAlignment::Center));

    return ProvideEnvironment(
        std::move(drawer_env),
        Column {
            WindowTitleBar {
                std::move(left_action_group),
                Spacer().Key("title_spacer").With(Grow(1.0F)),
                pui::ToolbarActionButton(
                    pui::IconGlyph::Settings,
                    app::strings::action_settings,
                    open_settings_dialog)
                    .Key("title_settings"),
            }.With(
                Padding(is_compact ? EdgeInsets::Symmetric(8.0F, 5.0F) : EdgeInsets::Symmetric(10.0F, 5.0F)),
                Spacing(is_compact ? 4.0F : 6.0F),
                Background(colors.surface_container)),
            Divider(),
            std::move(body_layout).With(SafeAreaPadding{.top = false}),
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

    Environment env;
    if (!current.language.empty()) {
        env.Set(Locale::FromLanguageTag(current.language));
    }

    return ProvideEnvironment(
        std::move(env),
        Theme {
            pui::BuildPanitermThemeDefinition(brightness),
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
