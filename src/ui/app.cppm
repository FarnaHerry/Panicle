export module app;

import std;
import mcpplibs.os;
import huxerui;
import huxerui.terminal;
import app.resources;
import panicle.ssh;
import panicle.hosts;
import panicle.settings;
import panicle.workspace;
import panicle.ui.connect;
import panicle.ui.keys;
import panicle.ui.tabs;
import panicle.ui.sftp;

using namespace huxerui;
namespace ht = huxerui::terminal;
namespace ps = panicle::session;
namespace pssh = panicle::ssh;
namespace pui = panicle::ui;

namespace {

const WindowOptions main_window_options{
    .title = "Panicle",
    .initial_size = {1280.0F, 760.0F},
    .minimum_size = Size{800.0F, 500.0F},
};

std::optional<ht::TerminalShellOptions> DefaultShellOptions() {
    if constexpr (mcpplibs::os::is_windows) {
        return ht::TerminalShellOptions{
            .executable = "powershell.exe",
            .arguments = {"-NoLogo", "-NoProfile"},
        };
    } else if constexpr (mcpplibs::os::is_macos) {
        return ht::TerminalShellOptions{
            .executable = "/bin/zsh",
            .arguments = {"-f"},
        };
    } else if constexpr (mcpplibs::os::is_linux) {
        return ht::TerminalShellOptions{
            .executable = "/bin/bash",
            .arguments = {"--noprofile", "--norc"},
        };
    } else {
        return std::nullopt;
    }
}

ht::TerminalResult<ht::TerminalSession> OpenConsoleSession() {
    return ht::CreateCommandSession({
        .prompt = "panicle \xE2\x9D\xAF ",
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

void OpenConsoleTab(State<ps::WorkspaceTabs> tabs) {
    ps::WorkspaceTabs next = tabs;
    const ps::TabId id = next.AppendTab(ps::SessionKind::Console, "Console " + std::to_string(next.next_id));
    auto res = OpenConsoleSession();
    if (auto* tab = next.Find(id)) {
        if (res.Succeeded()) tab->terminal = std::move(res).Value();
        else tab->error = std::move(res).Error().message;
    }
    tabs = std::move(next);
}

void OpenLocalShellTab(State<ps::WorkspaceTabs> tabs, const TaskScope& tasks) {
    const auto shell = DefaultShellOptions();
    if (!shell) return;
    ps::WorkspaceTabs next = tabs;
    const ps::TabId id =
        next.AppendTab(ps::SessionKind::LocalShell, "Shell " + std::to_string(next.next_id), true);
    tabs = std::move(next);
    tasks.Launch([tabs, id, options = *shell]() -> Task<void> {
        auto res = co_await ht::OpenShellAsync(options);
        ps::WorkspaceTabs updated = tabs;
        if (auto* tab = updated.Find(id)) {
            tab->connecting = false;
            if (res.Succeeded()) tab->terminal = std::move(res).Value();
            else tab->error = std::move(res).Error().message;
            tabs = std::move(updated);
        } else if (res.Succeeded()) {
            (void)co_await res.Value().CloseAsync();
        }
    });
}

void CloseRemovedSessionsAsync(const TaskScope& app_tasks, ps::RemovedSessions removed) {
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
}

void LaunchSshConnect(
    State<ps::WorkspaceTabs> tabs,
    const TaskScope& tasks,
    const TaskScope& app_tasks,
    DialogHandle dialogs,
    ps::TabId id,
    pssh::HostConfig config) {
    tasks.Launch([tabs, app_tasks, dialogs, id, config = std::move(config)]() mutable -> Task<void> {
        const ht::TerminalSize initial_size{.columns = 80, .rows = 24};
        auto conn_res = co_await pssh::ConnectSshAsync({
            .config = std::move(config),
            .initial_size = initial_size,
            .on_host_key = [dialogs](pssh::HostKeyChallenge challenge) -> Task<bool> {
                co_return co_await pui::ConfirmHostKeyAsync(dialogs, std::move(challenge));
            },
        });
        if (!conn_res.Succeeded()) {
            ps::WorkspaceTabs updated = tabs;
            if (auto* tab = updated.Find(id)) {
                tab->connecting = false;
                tab->error = std::move(conn_res).Error().message;
                tabs = std::move(updated);
            }
            co_return;
        }
        auto conn = std::move(conn_res).Value();
        auto session_res = co_await ht::OpenTransportAsync(
            std::move(conn.backend),
            ht::TerminalSessionOptions{.initial_size = initial_size});
        ps::WorkspaceTabs updated = tabs;
        if (auto* tab = updated.Find(id)) {
            tab->connecting = false;
            if (session_res.Succeeded()) {
                tab->terminal = std::move(session_res).Value();
                tab->sftp = std::move(conn.sftp);
            } else {
                tab->error = std::move(session_res).Error().message;
                if (conn.sftp) {
                    app_tasks.Launch([s = std::move(conn.sftp)]() -> Task<void> {
                        (void)co_await s->CloseAsync();
                    });
                }
            }
            tabs = std::move(updated);
        } else {
            if (session_res.Succeeded()) {
                (void)co_await session_res.Value().CloseAsync();
            }
            if (conn.sftp) {
                (void)co_await conn.sftp->CloseAsync();
            }
        }
    });
}

void OpenSshRequestTab(
    State<ps::WorkspaceTabs> tabs,
    const TaskScope& tasks,
    const TaskScope& app_tasks,
    DialogHandle dialogs,
    pui::ConnectRequest req) {
    const std::string label = req.config.username.empty() || req.config.host.empty()
        ? std::string("SSH")
        : (req.config.username + "@" + req.config.host);

    if (!req.jump_error.empty()) {
        ps::WorkspaceTabs next = tabs;
        const ps::TabId id = next.AppendTab(
            ps::SessionKind::Ssh, label, false, std::move(req.config), std::move(req.default_remote_dir));
        if (auto* tab = next.Find(id)) {
            tab->error = std::move(req.jump_error);
        }
        tabs = std::move(next);
        return;
    }

    ps::WorkspaceTabs next = tabs;
    const ps::TabId id = next.AppendTab(
        ps::SessionKind::Ssh, label, true, req.config, std::move(req.default_remote_dir));
    tabs = std::move(next);
    LaunchSshConnect(tabs, tasks, app_tasks, dialogs, id, std::move(req.config));
}

void CloseTab(State<ps::WorkspaceTabs> tabs, const TaskScope& app_tasks, ps::TabId id) {
    ps::RemovedSessions removed;
    tabs.Update([&removed, id](ps::WorkspaceTabs& w) { removed = w.RemoveTab(id); });
    CloseRemovedSessionsAsync(app_tasks, std::move(removed));
}

void DuplicateTab(
    State<ps::WorkspaceTabs> tabs,
    const TaskScope& tasks,
    const TaskScope& app_tasks,
    DialogHandle dialogs,
    ps::TabId id) {
    ps::SessionKind kind = ps::SessionKind::Console;
    std::optional<pssh::HostConfig> cfg;
    std::string remote_dir;
    {
        const ps::WorkspaceTabs& current = tabs.Get();
        const ps::SessionTab* source = current.Find(id);
        if (source == nullptr) return;
        kind = source->kind;
        cfg = source->ssh_config;
        remote_dir = source->default_remote_dir;
    }
    if (kind == ps::SessionKind::Ssh && cfg.has_value()) {
        OpenSshRequestTab(tabs, tasks, app_tasks, dialogs, pui::ConnectRequest{
            .config = std::move(*cfg),
            .default_remote_dir = std::move(remote_dir),
        });
    } else if (kind == ps::SessionKind::LocalShell) {
        OpenLocalShellTab(tabs, tasks);
    } else {
        OpenConsoleTab(tabs);
    }
}

void ReconnectTab(
    State<ps::WorkspaceTabs> tabs,
    const TaskScope& tasks,
    const TaskScope& app_tasks,
    DialogHandle dialogs,
    ps::TabId id) {
    std::optional<pssh::HostConfig> cfg;
    ps::RemovedSessions old;
    tabs.Update([&cfg, &old, id](ps::WorkspaceTabs& w) {
        if (auto* tab = w.Find(id); tab != nullptr && tab->ssh_config.has_value()) {
            cfg = tab->ssh_config;
            if (tab->terminal) {
                old.terminals.push_back(std::move(*tab->terminal));
                tab->terminal.reset();
            }
            if (tab->sftp) {
                old.sftps.push_back(std::move(tab->sftp));
            }
            tab->error.clear();
            tab->connecting = true;
            w.active = id;
        }
    });
    CloseRemovedSessionsAsync(app_tasks, std::move(old));
    if (cfg.has_value()) {
        LaunchSshConnect(tabs, tasks, app_tasks, dialogs, id, *cfg);
    }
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

[[huxerui::composable]]
View AppearanceSelector(State<ps::AppSettings> settings_state) {
    const ps::AppSettings& settings = settings_state;
    const std::vector<StringResource> options{
        app::strings::appearance_system,
        app::strings::appearance_light,
        app::strings::appearance_dark,
    };
    const std::size_t selected = static_cast<std::size_t>(settings.theme);
    return Select(options, selected, [](const StringResource& res) {
        return Text(res).Key(std::string(res.Key()));
    })
        .OnChanged([settings_state](std::size_t idx) {
            if (idx > 2) return;
            ps::AppSettings next = settings_state.Get();
            next.theme = static_cast<ps::ThemePreference>(idx);
            settings_state = next;
            (void)ps::SaveAppSettings(next);
        });
}

[[huxerui::composable]]
View LanguageSelector(State<ps::AppSettings> settings_state) {
    const ps::AppSettings& settings = settings_state;
    const std::vector<StringResource> options{
        app::strings::language_system,
        app::strings::language_en,
        app::strings::language_zh,
    };
    std::size_t selected = 0;
    if (settings.language == "en") selected = 1;
    else if (settings.language == "zh") selected = 2;

    return Select(options, selected, [](const StringResource& res) {
        return Text(res).Key(std::string(res.Key()));
    })
        .OnChanged([settings_state](std::size_t idx) {
            ps::AppSettings next = settings_state.Get();
            if (idx == 1) next.language = "en";
            else if (idx == 2) next.language = "zh";
            else next.language.clear();
            settings_state = next;
            (void)ps::SaveAppSettings(next);
        });
}

[[huxerui::composable]]
View SessionPane(
    ht::TerminalSession session,
    const ps::SessionTab& tab,
    std::function<void()> on_reconnect,
    std::function<void()> on_toggle_sftp) {
    const ThemeSpec& theme = UseTheme();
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
    const std::string dims =
        std::to_string(snap.size.columns) + " \xC3\x97 " + std::to_string(snap.size.rows);
    return Column {
        ht::Terminal(session).Key(tab.id).With(Grow(1.0F), focus),
        Row {
            Text(FormatStatus(snap)).With(Grow(1.0F)),
            (ended && tab.ssh_config.has_value() && on_reconnect)
                ? View(Button(app::strings::tab_reconnect).OnClick(std::move(on_reconnect)))
                : View{},
            (tab.sftp && on_toggle_sftp)
                ? View(Button(tab.sftp_open ? app::strings::action_hide_sftp : app::strings::action_sftp)
                           .OnClick(std::move(on_toggle_sftp)))
                : View{},
            Text("libssh2 " + pssh::Libssh2Version()),
            Text(dims),
        }.With(Padding(EdgeInsets::Symmetric(12.0F, 4.0F)), Spacing(theme.spacing.medium),
               CrossAlign(CrossAxisAlignment::Center), Background(theme.colors.surface_container)),
    }.With(Grow(1.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View Workspace(State<ps::AppSettings> settings_state) {
    const ThemeSpec& theme = UseTheme();
    const State<ps::WorkspaceTabs> tabs = UseState(ps::WorkspaceTabs{});
    const State<pui::QuickConnectForm> form = UseState(pui::QuickConnectForm{});
    const State<std::vector<ps::SavedHost>> saved_hosts = UseState(std::vector<ps::SavedHost>{});
    const State<bool> sidebar_open = UseState(true);
    const TaskScope tasks = UseTaskScope();
    const TaskScope app_tasks = UseApplicationTaskScope();
    const DialogHandle dialogs = UseDialog();

    Lifecycle([tabs, saved_hosts, app_tasks] {
        saved_hosts = ps::LoadSavedHosts();
        OpenConsoleTab(tabs);
        return [tabs, app_tasks] {
            ps::RemovedSessions to_close;
            for (const auto& tab : tabs->tabs) {
                if (tab.terminal) to_close.terminals.push_back(*tab.terminal);
                if (tab.sftp) to_close.sftps.push_back(tab.sftp);
            }
            CloseRemovedSessionsAsync(app_tasks, std::move(to_close));
        };
    });

    const pui::TabCallbacks tab_callbacks{
        .on_new_shell = [tabs, tasks] { OpenLocalShellTab(tabs, tasks); },
        .on_new_console = [tabs] { OpenConsoleTab(tabs); },
        .on_duplicate = [tabs, tasks, app_tasks, dialogs](ps::TabId id) {
            DuplicateTab(tabs, tasks, app_tasks, dialogs, id);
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

    StringVariant fallback_text = app::strings::empty_title;
    if (active) {
        if (!active->error.empty()) fallback_text = StringVariant(active->error);
        else if (active->connecting) fallback_text = StringVariant::Format(app::strings::status_connecting, active->title);
        else fallback_text = app::strings::status_opening;
    }

    View terminal_body = (active && active->terminal)
        ? SessionPane(
              *active->terminal,
              *active,
              [tabs, tasks, app_tasks, dialogs, id = active->id] {
                  ReconnectTab(tabs, tasks, app_tasks, dialogs, id);
              },
              [tabs, id = active->id] {
                  tabs.Update([id](ps::WorkspaceTabs& w) {
                      if (auto* t = w.Find(id)) t->sftp_open = !t->sftp_open;
                  });
              })
        : View(Column {
              Text(std::move(fallback_text))
                  .Style({Font::System(14.0F),
                          (active && !active->error.empty()) ? theme.colors.error : theme.colors.on_surface_variant}),
              (active && !active->connecting && active->ssh_config.has_value())
                  ? View(Button(app::strings::tab_reconnect)
                             .OnClick([tabs, tasks, app_tasks, dialogs, id = active->id] {
                                 ReconnectTab(tabs, tasks, app_tasks, dialogs, id);
                             }))
                  : View{},
          }.With(Grow(1.0F), Padding(24.0F), Spacing(theme.spacing.medium),
                 MainAlign(MainAxisAlignment::Center), CrossAlign(CrossAxisAlignment::Center)));

    View sftp_drawer = (active && active->sftp && active->sftp_open)
        ? Row {
              Divider(Axis::Vertical),
              pui::SftpPanel(active->id, active->sftp, active->default_remote_dir),
          }
        : View{};

    View body = Row {
        std::move(terminal_body),
        std::move(sftp_drawer),
    }.With(Grow(1.0F), CrossAlign(CrossAxisAlignment::Stretch));

    View sidebar = sidebar_open.Get()
        ? pui::ConnectSidebar(
              form,
              saved_hosts,
              [tabs, tasks, app_tasks, dialogs](pui::ConnectRequest req) {
                  OpenSshRequestTab(tabs, tasks, app_tasks, dialogs, std::move(req));
              },
              [saved_hosts](ps::SavedHost host) {
                  saved_hosts.Update([host](std::vector<ps::SavedHost>& list) {
                      const auto it = std::ranges::find(list, host.id, &ps::SavedHost::id);
                      if (it != list.end()) *it = host;
                      else list.push_back(host);
                  });
                  (void)ps::SaveHostsToFile(saved_hosts.Get());
              },
              [saved_hosts](std::string id) {
                  saved_hosts.Update([id](std::vector<ps::SavedHost>& list) {
                      std::erase_if(list, [&id](const ps::SavedHost& item) { return item.id == id; });
                  });
                  (void)ps::SaveHostsToFile(saved_hosts.Get());
              },
              [dialogs, form] {
                  pui::ShowKeyManagerDialog(dialogs, [form](std::string path) {
                      form.Update([path = std::move(path)](pui::QuickConnectForm& f) {
                          f.private_key_path.text = path;
                      });
                  });
              })
        : View{};

    return Column {
        Flow {
            Button(sidebar_open.Get() ? app::strings::action_hide_hosts : app::strings::action_hosts)
                .OnClick([sidebar_open] { sidebar_open = !sidebar_open.Get(); }),
            Text(app::strings::app_title, TextRole::Title),
            Button(app::strings::action_console).OnClick([tabs] { OpenConsoleTab(tabs); }),
            Button(app::strings::action_local_shell).OnClick([tabs, tasks] { OpenLocalShellTab(tabs, tasks); }),
            Button(app::strings::action_keys).OnClick([dialogs, form] {
                pui::ShowKeyManagerDialog(dialogs, [form](std::string path) {
                    form.Update([path = std::move(path)](pui::QuickConnectForm& f) {
                        f.private_key_path.text = path;
                    });
                });
            }),
            Spacer().With(Grow(1.0F)),
            LanguageSelector(settings_state),
            AppearanceSelector(settings_state),
        }.With(Padding(theme.spacing.small), Spacing(theme.spacing.small),
               CrossAlign(CrossAxisAlignment::Center), Background(theme.colors.surface_container)),
        Divider(),
        Row {
            std::move(sidebar),
            sidebar_open.Get() ? Divider(Axis::Vertical) : View{},
            Column {
                pui::TabBar(tabs, tab_callbacks),
                Divider(),
                std::move(body),
            }.With(Grow(1.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        }.With(Grow(1.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    }
        .With(CrossAlign(CrossAxisAlignment::Stretch), Background(theme.colors.background))
        .On<ViewEvents::KeyIntercept>([tabs, tab_callbacks](const KeyEvent& event) {
            return pui::HandleTabKeyShortcut(event, tabs, tab_callbacks);
        });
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
            brightness == ThemeBrightness::Dark ? MaterialDarkThemeSpec() : MaterialLightThemeSpec(),
            Workspace(settings),
        });
}

const Application application{
    App,
    {
        .window = main_window_options,
        .show_debug_overlay = false,
        .application_hooks = {ht::Install},
    },
};
