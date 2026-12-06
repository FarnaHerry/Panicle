export module app;

import std;
import mcpplibs.os;
import huxerui;
import huxerui.terminal;
import app.resources;
import paniterm.ssh;
import paniterm.hosts;
import paniterm.settings;
import paniterm.single_instance;
import paniterm.transport;
import paniterm.workspace;
import paniterm.ui.connect;
import paniterm.ui.launcher;
import paniterm.ui.session_dialog;
import paniterm.ui.keys;
import paniterm.ui.settings;
import paniterm.ui.tabs;
import paniterm.ui.sftp;
import paniterm.ui.tunnel_dialog;
import paniterm.ui.theme;

using namespace huxerui;
namespace ht = huxerui::terminal;
namespace ps = paniterm::session;
namespace pssh = paniterm::ssh;
namespace pt = paniterm::transport;
namespace pui = paniterm::ui;

using pui::CloseRemovedSessionsAsync;
using pui::CloseTab;
using pui::DuplicateTab;
using pui::OpenConsoleTab;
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

[[huxerui::composable]]
View SessionPane(
    ht::TerminalSession session,
    const ps::SessionTab& tab,
    int terminal_font_size,
    std::function<void()> on_reconnect,
    std::function<void()> on_toggle_sftp,
    std::function<void()> on_open_tunnels) {
    const ThemeSpec& theme = UseTheme();
    const bool compact = UseViewportClass() == ViewportClass::Compact;
    const ViewHandle focus = UseViewHandle();
    const TaskScope tasks = UseTaskScope();
    Lifecycle([focus, tasks] {
        tasks.Launch([focus]() -> Task<void> {
            focus.RequestFocus();
            co_return;
        });
        return [] {};
    }, tab.id);
    const ht::TerminalSnapshot snap = session.Snapshot();
    const bool ended = snap.status == ht::TerminalStatus::Exited ||
                       snap.status == ht::TerminalStatus::Closed ||
                       snap.status == ht::TerminalStatus::Failed;
    const bool can_reconnect = HasReconnectTarget(tab);
    const std::size_t active_tunnels = tab.tunnels ? tab.tunnels->ListActiveTunnels().size() : 0;
    const std::string dims =
        std::to_string(snap.size.columns) + " \xC3\x97 " + std::to_string(snap.size.rows);
    return Column {
        ht::Terminal(session, pui::BuildPanitermTerminalStyle(theme, terminal_font_size))
            .Key(tab.id)
            .With(Grow(1.0F), focus),
        Row {
            Text(FormatStatus(snap)).Key("status").With(Grow(1.0F)),
            (ended && can_reconnect && on_reconnect)
                ? View(Chip(app::images::icon_reconnect, app::strings::tab_reconnect, false)
                           .Key("reconnect")
                           .OnChanged([cb = std::move(on_reconnect)](bool) { cb(); }))
                : View{},
            (tab.tunnels && on_open_tunnels)
                ? View(Chip(app::images::icon_network, app::strings::action_tunnels, active_tunnels > 0)
                           .Key("tunnels_btn")
                           .OnChanged([cb = std::move(on_open_tunnels)](bool) { cb(); }))
                : View{},
            (tab.sftp && on_toggle_sftp)
                ? View(Chip(app::images::icon_sftp,
                            tab.sftp_open ? app::strings::action_hide_sftp : app::strings::action_sftp,
                            tab.sftp_open)
                           .Key("sftp_toggle")
                           .OnChanged([cb = std::move(on_toggle_sftp)](bool) { cb(); }))
                : View{},
            compact
                ? View{}
                : View(Text(BackendBadgeLabel(tab)).Key("ssh_version")),
            Text(dims).Key("dimensions"),
        }.Key("status_bar")
         .With(Padding(EdgeInsets::Symmetric(12.0F, 4.0F)), Spacing(theme.spacing.medium),
               CrossAlign(CrossAxisAlignment::Center), Background(theme.colors.surface_container)),
    }.Key("session_pane").With(Grow(1.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View StandaloneSftpPane(
    const ps::SessionTab& tab,
    std::function<void()> on_open_tunnels) {
    const ThemeSpec& theme = UseTheme();
    const bool compact = UseViewportClass() == ViewportClass::Compact;
    const std::size_t active_tunnels = tab.tunnels ? tab.tunnels->ListActiveTunnels().size() : 0;
    return Column {
        pui::SftpPanel(tab.id, tab.sftp, tab.default_remote_dir)
            .Key("sftp_full_" + std::to_string(tab.id))
            .With(Grow(1.0F)),
        Row {
            Text(tab.title).Key("status").With(Grow(1.0F)),
            (tab.tunnels && on_open_tunnels)
                ? View(Chip(app::images::icon_network, app::strings::action_tunnels, active_tunnels > 0)
                           .Key("sftp_tunnels_btn")
                           .OnChanged([cb = std::move(on_open_tunnels)](bool) { cb(); }))
                : View{},
            compact
                ? View{}
                : View(Text(BackendBadgeLabel(tab)).Key("ssh_version")),
        }.Key("sftp_status_bar")
         .With(Padding(EdgeInsets::Symmetric(12.0F, 4.0F)), Spacing(theme.spacing.medium),
               CrossAlign(CrossAxisAlignment::Center), Background(theme.colors.surface_container)),
    }.Key("sftp_only_pane").With(Grow(1.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View Workspace(State<ps::AppSettings> settings_state) {
    const ThemeSpec& theme = UseTheme();
    const ColorScheme& colors = theme.colors;
    const ViewportClass viewport = UseViewportClass();
    const bool is_compact = viewport == ViewportClass::Compact;
    const bool is_expanded = viewport == ViewportClass::Expanded;
    const ps::AppSettings& settings = settings_state;

    const State<ps::WorkspaceTabs> tabs = UseState(ps::WorkspaceTabs{});
    const State<std::vector<ps::SavedHost>> saved_hosts = UseState(std::vector<ps::SavedHost>{});
    const State<bool> sidebar_open = UseState(true);
    const State<bool> settings_open = UseState(false);
    const TaskScope tasks = UseTaskScope();
    const TaskScope app_tasks = UseApplicationTaskScope();
    const DialogHandle dialogs = UseDialog();
    const ApplicationHandle application = UseApplication();
    const WindowHandle window = UseWindow();
    const std::shared_ptr<TrayController> tray_ctl = UseService<TrayController>();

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

    Lifecycle([tabs, saved_hosts, app_tasks] {
        saved_hosts = ps::LoadSavedHosts();
        OpenConsoleTab(tabs);
        return [tabs, app_tasks] {
            ps::RemovedSessions to_close;
            for (const auto& tab : tabs->tabs) {
                if (tab.terminal) to_close.terminals.push_back(*tab.terminal);
                if (tab.sftp) to_close.sftps.push_back(tab.sftp);
                if (tab.tunnels) to_close.tunnels.push_back(tab.tunnels);
            }
            CloseRemovedSessionsAsync(app_tasks, std::move(to_close));
        };
    });

    auto on_connect = [tabs, tasks, app_tasks, dialogs, settings_state, settings_open](pui::ConnectRequest req) {
        settings_open = false;
        OpenSshRequestTab(tabs, tasks, app_tasks, dialogs, settings_state.Get(), std::move(req));
    };
    auto on_save_host = [saved_hosts](ps::SavedHost host) {
        saved_hosts.Update([host](std::vector<ps::SavedHost>& list) {
            const auto it = std::ranges::find(list, host.id, &ps::SavedHost::id);
            if (it != list.end()) *it = host;
            else list.push_back(host);
        });
        (void)ps::SaveHostsToFile(saved_hosts.Get());
    };
    auto on_pick_key = [dialogs](std::function<void(std::string)> on_pick) {
        pui::ShowKeyManagerDialog(dialogs, std::move(on_pick));
    };
    auto open_add_session = [dialogs, settings_state, saved_hosts, on_connect, on_save_host, on_pick_key] {
        const ps::AppSettings cur = settings_state.Get();
        pui::ShowSessionDialog(
            dialogs,
            pui::QuickConnectForm{
                .port = TextEditingValue{.text = std::to_string(cur.default_port)},
                .username = TextEditingValue{.text = cur.default_username},
                .default_remote_dir = TextEditingValue{.text = cur.default_sftp_dir},
            },
            false,
            saved_hosts,
            on_connect,
            on_save_host,
            on_pick_key);
    };
    auto open_edit_session = [dialogs, saved_hosts, on_connect, on_save_host, on_pick_key](const ps::SavedHost& host) {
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
        .on_new_console = [tabs] { OpenConsoleTab(tabs); },
        .on_add_session = open_add_session,
        .on_toggle_sidebar = [sidebar_open] { sidebar_open = !sidebar_open.Get(); },
        .on_toggle_sftp = [tabs] {
            tabs.Update([](ps::WorkspaceTabs& w) {
                if (auto* t = w.active ? w.Find(*w.active) : nullptr; t != nullptr && t->sftp) {
                    t->sftp_open = !t->sftp_open;
                }
            });
        },
        .on_open_keys = [dialogs] { pui::ShowKeyManagerDialog(dialogs, {}); },
        .on_duplicate = [tabs, tasks, app_tasks, dialogs, settings_state](ps::TabId id) {
            DuplicateTab(tabs, tasks, app_tasks, dialogs, settings_state.Get(), id);
        },
        .on_reconnect = [tabs, tasks, app_tasks, dialogs](ps::TabId id) {
            ReconnectTab(tabs, tasks, app_tasks, dialogs, id);
        },
        .on_close = [tabs, app_tasks](ps::TabId id) { CloseTab(tabs, app_tasks, id); },
        .on_close_others = [tabs, app_tasks](ps::TabId keep_id) {
            ps::RemovedSessions closed;
            tabs.Update([&closed, keep_id](ps::WorkspaceTabs& w) { closed = w.RemoveOtherTabs(keep_id); });
            CloseRemovedSessionsAsync(app_tasks, std::move(closed));
        },
        .on_close_right = [tabs, app_tasks](ps::TabId pivot_id) {
            ps::RemovedSessions closed;
            tabs.Update([&closed, pivot_id](ps::WorkspaceTabs& w) { closed = w.RemoveTabsToRight(pivot_id); });
            CloseRemovedSessionsAsync(app_tasks, std::move(closed));
        },
    };

    const ps::WorkspaceTabs& current = tabs;
    const ps::SessionTab* active = current.ActiveTab();
    const bool in_settings = settings_open.Get();

    StringVariant fallback_text = app::strings::empty_title;
    if (active) {
        if (!active->error.empty()) fallback_text = StringVariant(active->error);
        else if (active->connecting) fallback_text = StringVariant::Format(app::strings::status_connecting, active->title);
        else fallback_text = app::strings::status_opening;
    }

    auto open_tunnels_for = [dialogs](const ps::SessionTab& tab) {
        if (!tab.tunnels) return;
        const std::vector<pssh::SshTunnelRule> saved =
            tab.ssh_config ? tab.ssh_config->tunnels : std::vector<pssh::SshTunnelRule>{};
        pui::ShowTunnelsDialog(dialogs, tab.tunnels, saved);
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
                [tabs, tasks, app_tasks, dialogs, id = active->id] {
                    ReconnectTab(tabs, tasks, app_tasks, dialogs, id);
                },
                [tabs, id = active->id] {
                    tabs.Update([id](ps::WorkspaceTabs& w) {
                        if (auto* t = w.Find(id)) t->sftp_open = !t->sftp_open;
                    });
                },
                [open_tunnels_for, tab = *active] { open_tunnels_for(tab); });
        }
        return View(Column {
              Text(std::move(fallback_text))
                  .Style({Font::System(14.0F),
                          (active && !active->error.empty()) ? colors.error : colors.on_surface_variant}),
              (active && !active->connecting && HasReconnectTarget(*active))
                  ? View(Button(app::strings::tab_reconnect)
                             .OnClick([tabs, tasks, app_tasks, dialogs, id = active->id] {
                                 ReconnectTab(tabs, tasks, app_tasks, dialogs, id);
                             }))
                  : View{},
          }
              .Key("terminal_fallback")
              .With(Grow(1.0F), Padding(24.0F), Spacing(theme.spacing.medium),
                    MainAlign(MainAxisAlignment::Center), CrossAlign(CrossAxisAlignment::Center)));
    }();

    View sidebar = sidebar_open.Get()
        ? pui::ConnectSidebar(
              saved_hosts,
              on_connect,
              open_add_session,
              open_edit_session,
              [saved_hosts](std::string id) {
                  saved_hosts.Update([id](std::vector<ps::SavedHost>& list) {
                      std::erase_if(list, [&id](const ps::SavedHost& item) { return item.id == id; });
                  });
                  (void)ps::SaveHostsToFile(saved_hosts.Get());
              },
              [dialogs] { pui::ShowKeyManagerDialog(dialogs, {}); })
              .Key("hosts_sidebar")
        : View{};

    View workspace_pane = Column {
        pui::TabBar(tabs, tab_callbacks),
        Divider(),
        std::move(terminal_body),
    }.Key("workspace_pane").With(Grow(1.0F), CrossAlign(CrossAxisAlignment::Stretch));

    std::optional<StartDrawer> start_drawer;
    if (sidebar_open.Get()) {
        start_drawer.emplace(
            StartDrawer(std::move(sidebar))
                .Open(true)
                .OnOpenChanged([sidebar_open](bool next) { sidebar_open = next; }));
    }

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

    View drawer_host = [&]() -> View {
        if (start_drawer && end_drawer) {
            return DrawerLayout(std::move(workspace_pane), std::move(*start_drawer), std::move(*end_drawer))
                .With(Grow(1.0F));
        }
        if (start_drawer) {
            return DrawerLayout(std::move(workspace_pane), std::move(*start_drawer)).With(Grow(1.0F));
        }
        if (end_drawer) {
            return DrawerLayout(std::move(workspace_pane), std::move(*end_drawer)).With(Grow(1.0F));
        }
        return DrawerLayout(std::move(workspace_pane)).With(Grow(1.0F));
    }();

    Environment drawer_env;
    drawer_env.Set(pui::BuildPanitermDrawerStyle(theme, viewport));

    View main_content = in_settings
        ? pui::SettingsPage(
              settings_state,
              [settings_open] { settings_open = false; },
              [dialogs] { pui::ShowKeyManagerDialog(dialogs, {}); })
              .Key("settings_page")
        : std::move(drawer_host).Key("workspace_row");

    const StringVariant title_context = in_settings
        ? StringVariant(app::strings::settings_title)
        : (active ? StringVariant(active->title) : StringVariant{});

    View title_leading = in_settings
        ? (is_compact
               ? View(IconButton(app::images::icon_back, app::strings::action_back)
                          .Key("title_back")
                          .With(Tooltip(app::strings::action_back))
                          .OnClick([settings_open] { settings_open = false; }))
               : View(Chip(app::images::icon_back, app::strings::action_back, false)
                          .Key("title_back")
                          .OnChanged([settings_open](bool) { settings_open = false; })))
        : View(Row {
              is_compact
                  ? View(IconButton(app::images::icon_hosts,
                                    sidebar_open.Get() ? app::strings::action_hide_hosts : app::strings::action_hosts)
                             .Key("title_hosts")
                             .With(Tooltip(sidebar_open.Get() ? app::strings::action_hide_hosts
                                                              : app::strings::action_hosts))
                             .OnClick([sidebar_open] { sidebar_open = !sidebar_open.Get(); }))
                  : View(Chip(app::images::icon_hosts,
                              sidebar_open.Get() ? app::strings::action_hide_hosts : app::strings::action_hosts,
                              sidebar_open.Get())
                             .Key("title_hosts")
                             .OnChanged([sidebar_open](bool on) { sidebar_open = on; })),
              is_compact
                  ? View(IconButton(app::images::icon_add, app::strings::action_add_session)
                             .Key("title_add_session")
                             .With(Tooltip(app::strings::action_add_session))
                             .OnClick([open_add_session] { open_add_session(); }))
                  : View(Chip(app::images::icon_add, app::strings::action_add_session, false)
                             .Key("title_add_session")
                             .OnChanged([open_add_session](bool) { open_add_session(); })),
          }.Key("title_left_actions")
           .With(Spacing(is_compact ? 2.0F : 4.0F), CrossAlign(CrossAxisAlignment::Center)));

    View title_console = is_expanded
        ? View(Chip(app::images::icon_console, app::strings::action_console, false)
                   .Key("title_console")
                   .OnChanged([tabs, settings_open](bool) {
                       settings_open = false;
                       OpenConsoleTab(tabs);
                   }))
        : View(IconButton(app::images::icon_console, app::strings::action_console)
                   .Key("title_console")
                   .With(Tooltip(app::strings::action_console))
                   .OnClick([tabs, settings_open] {
                       settings_open = false;
                       OpenConsoleTab(tabs);
                   }));

    View title_shell = is_expanded
        ? View(Chip(app::images::icon_terminal, app::strings::action_local_shell, false)
                   .Key("title_shell")
                   .OnChanged([tabs, tasks, settings_open](bool) {
                       settings_open = false;
                       OpenLocalShellTab(tabs, tasks);
                   }))
        : View(IconButton(app::images::icon_terminal, app::strings::action_local_shell)
                   .Key("title_shell")
                   .With(Tooltip(app::strings::action_local_shell))
                   .OnClick([tabs, tasks, settings_open] {
                       settings_open = false;
                       OpenLocalShellTab(tabs, tasks);
                   }));

    View title_settings = is_compact
        ? View(IconButton(app::images::icon_settings, app::strings::action_settings)
                   .Key("title_settings")
                   .With(Tooltip(app::strings::action_settings))
                   .OnClick([settings_open] { settings_open = !settings_open.Get(); }))
        : View(Chip(app::images::icon_settings, app::strings::action_settings, in_settings)
                   .Key("title_settings")
                   .OnChanged([settings_open](bool on) { settings_open = on; }));

    return ProvideEnvironment(
        std::move(drawer_env),
        Column {
            WindowTitleBar {
                std::move(title_leading),
                Row {
                    Stack {}.With(Frame{.width = 10.0F, .height = 10.0F}, CornerRadius(5.0F), Background(colors.primary)),
                    Text(app::strings::app_title, TextRole::Title),
                }.Key("title_brand").With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
                is_expanded && (active || in_settings)
                    ? View(
                          Row {
                              Text(title_context)
                                  .Style({Font::System(12.0F).WithWeight(FontWeight::Medium),
                                          colors.on_secondary_container})
                                  .LineLimit(1),
                          }.Key("title_context")
                           .With(
                               Frame{.max_width = 240.0F},
                               Padding(EdgeInsets::Symmetric(10.0F, 3.0F)),
                               CornerRadius(theme.shapes.small),
                               Background(colors.secondary_container)))
                    : View{},
                Spacer().Key("title_spacer").With(Grow(1.0F)),
                std::move(title_console),
                std::move(title_shell),
                std::move(title_settings),
            }.With(
                Padding(EdgeInsets::Symmetric(is_compact ? 6.0F : 10.0F, 4.0F)),
                Spacing(is_compact ? 4.0F : theme.spacing.small),
                Background(colors.surface_container_high)),
            Divider(),
            std::move(main_content).With(SafeAreaPadding{.top = false}),
        }
            .With(CrossAlign(CrossAxisAlignment::Stretch), Background(colors.background))
            .On<ViewEvents::KeyIntercept>([tabs, tab_callbacks, settings_open, settings_state](const KeyEvent& event) {
                if (event.type != KeyEventType::Down) return false;
                if (event.modifiers.control && !event.modifiers.alt && !event.modifiers.meta &&
                    !event.modifiers.shift) {
                    if (event.key == Key::Comma) {
                        settings_open = !settings_open.Get();
                        return true;
                    }
                    if (!settings_open.Get() &&
                        (event.key == Key::Equal || event.key == Key::Minus || event.key == Key::Digit0)) {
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
                if (settings_open.Get()) {
                    if (event.key == Key::Escape) {
                        settings_open = false;
                        return true;
                    }
                    return false;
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
        MaterialTheme {
            pui::BuildPanitermThemeSpec(brightness),
            Workspace(settings),
        });
}

const Application application{
    App,
    {
        .window = main_window_options,
        .show_debug_overlay = false,
        .application_hooks = {ht::Install, InstallTray},
    },
};
