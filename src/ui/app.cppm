export module app;

import std;
import mcpplibs.os;
import huxerui;
import huxerui.terminal;
import app.resources;
import panicle.ssh;
import panicle.hosts;
import panicle.workspace;
import panicle.ui.connect;

using namespace huxerui;
namespace ht = huxerui::terminal;
namespace ps = panicle::session;
namespace pssh = panicle::ssh;
namespace pui = panicle::ui;

namespace {

const WindowOptions main_window_options{
    .title = "Panicle",
    .initial_size = {1160.0F, 720.0F},
    .minimum_size = Size{760.0F, 480.0F},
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

void OpenSshTab(
    State<ps::WorkspaceTabs> tabs,
    const TaskScope& tasks,
    DialogHandle dialogs,
    pssh::HostConfig config) {
    const std::string label = config.username.empty() || config.host.empty()
        ? std::string("SSH")
        : (config.username + "@" + config.host);
    ps::WorkspaceTabs next = tabs;
    const ps::TabId id = next.AppendTab(ps::SessionKind::Ssh, label, true);
    tabs = std::move(next);

    tasks.Launch([tabs, dialogs, id, config = std::move(config)]() mutable -> Task<void> {
        const ht::TerminalSize initial_size{.columns = 80, .rows = 24};
        auto backend_res = co_await pssh::ConnectSshAsync({
            .config = std::move(config),
            .initial_size = initial_size,
            .on_host_key = [dialogs](pssh::HostKeyChallenge challenge) -> Task<bool> {
                co_return co_await pui::ConfirmHostKeyAsync(dialogs, std::move(challenge));
            },
        });
        if (!backend_res.Succeeded()) {
            ps::WorkspaceTabs updated = tabs;
            if (auto* tab = updated.Find(id)) {
                tab->connecting = false;
                tab->error = std::move(backend_res).Error().message;
                tabs = std::move(updated);
            }
            co_return;
        }
        auto session_res = co_await ht::OpenTransportAsync(
            std::move(backend_res).Value(),
            ht::TerminalSessionOptions{.initial_size = initial_size});
        ps::WorkspaceTabs updated = tabs;
        if (auto* tab = updated.Find(id)) {
            tab->connecting = false;
            if (session_res.Succeeded()) tab->terminal = std::move(session_res).Value();
            else tab->error = std::move(session_res).Error().message;
            tabs = std::move(updated);
        } else if (session_res.Succeeded()) {
            (void)co_await session_res.Value().CloseAsync();
        }
    });
}

void CloseTab(State<ps::WorkspaceTabs> tabs, const TaskScope& app_tasks, ps::TabId id) {
    ps::WorkspaceTabs next = tabs;
    auto removed = next.RemoveTab(id);
    tabs = std::move(next);
    if (removed) {
        app_tasks.Launch([session = std::move(*removed)]() -> Task<void> {
            (void)co_await session.CloseAsync();
        });
    }
}

std::string FormatStatus(const ht::TerminalSnapshot& snap) {
    if (snap.error) return snap.error->message;
    switch (snap.status) {
        case ht::TerminalStatus::Open: return "Ready";
        case ht::TerminalStatus::Closing: return "Closing";
        case ht::TerminalStatus::Closed: return "Closed";
        case ht::TerminalStatus::Failed: return "Failed";
        case ht::TerminalStatus::Exited:
            if (snap.exit && snap.exit->code) {
                return "Exited (" + std::to_string(*snap.exit->code) + ")";
            }
            return "Disconnected";
    }
    return {};
}

[[huxerui::composable]]
View AppearanceBar(State<std::optional<ThemeBrightness>> appearance) {
    const ThemeSpec& theme = UseTheme();
    const std::optional<ThemeBrightness>& selected = appearance;
    return Row {
        Chip(app::strings::appearance_system, !selected.has_value())
            .OnChanged([appearance](bool on) { if (on) appearance = std::nullopt; }),
        Chip(app::strings::appearance_light, selected == ThemeBrightness::Light)
            .OnChanged([appearance](bool on) { if (on) appearance = ThemeBrightness::Light; }),
        Chip(app::strings::appearance_dark, selected == ThemeBrightness::Dark)
            .OnChanged([appearance](bool on) { if (on) appearance = ThemeBrightness::Dark; }),
    }.With(Spacing(theme.spacing.small));
}

[[huxerui::composable]]
View SessionPane(ht::TerminalSession session, ps::TabId id) {
    const ThemeSpec& theme = UseTheme();
    const ViewHandle focus = UseViewHandle();
    const TaskScope tasks = UseTaskScope();
    Lifecycle([focus, tasks] {
        tasks.Launch([focus]() -> Task<void> {
            focus.RequestFocus();
            co_return;
        });
        return [] {};
    }, id);
    const ht::TerminalSnapshot snap = session.Snapshot();
    const std::string dims =
        std::to_string(snap.size.columns) + " \xC3\x97 " + std::to_string(snap.size.rows);
    return Column {
        ht::Terminal(session).Key(id).With(Grow(1.0F), focus),
        Row {
            Text(FormatStatus(snap)).With(Grow(1.0F)),
            Text("libssh2 " + pssh::Libssh2Version()),
            Text(dims),
        }.With(Padding(EdgeInsets::Symmetric(12.0F, 4.0F)), Spacing(theme.spacing.medium),
               Background(theme.colors.surface_container)),
    }.With(Grow(1.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View Workspace(State<std::optional<ThemeBrightness>> appearance) {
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
            for (const auto& tab : tabs->tabs) {
                if (tab.terminal) {
                    app_tasks.Launch([session = *tab.terminal]() -> Task<void> {
                        (void)co_await session.CloseAsync();
                    });
                }
            }
        };
    });

    const ps::WorkspaceTabs& current = tabs;
    std::vector<View> tab_views;
    for (const auto& tab : current.tabs) {
        const bool active = current.active == tab.id;
        tab_views.push_back(Row {
            Button(tab.title)
                .With(Semantics{.role = SemanticRole::Tab, .selected = active})
                .OnClick([tabs, id = tab.id] {
                    tabs.Update([id](ps::WorkspaceTabs& w) { w.active = id; });
                }),
            Button("x").OnClick([tabs, app_tasks, id = tab.id] { CloseTab(tabs, app_tasks, id); }),
        }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Center), CornerRadius(6.0F),
               Background(active ? theme.colors.surface_container_highest : theme.colors.surface_container_low))
             .Key(tab.id));
    }

    const ps::SessionTab* active = current.ActiveTab();
    View body = (active && active->terminal)
        ? SessionPane(*active->terminal, active->id)
        : View(Stack {
              Text(active
                       ? (!active->error.empty()
                              ? active->error
                              : (active->connecting ? ("Connecting to " + active->title + "...") : "Opening session..."))
                       : "Open a Local Shell, Console, or SSH session to begin.")
                  .Style({Font::System(14.0F),
                          (active && !active->error.empty()) ? theme.colors.error : theme.colors.on_surface_variant}),
          }.With(Grow(1.0F), Padding(24.0F), Align(HorizontalAlignment::Center, VerticalAlignment::Center)));

    View sidebar = sidebar_open.Get()
        ? pui::ConnectSidebar(
              form,
              saved_hosts,
              [tabs, tasks, dialogs](pssh::HostConfig cfg) {
                  OpenSshTab(tabs, tasks, dialogs, std::move(cfg));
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
              })
        : View{};

    return Column {
        Flow {
            Button(sidebar_open.Get() ? "Hide Hosts" : "Hosts")
                .OnClick([sidebar_open] { sidebar_open = !sidebar_open.Get(); }),
            Text(app::strings::app_title, TextRole::Title),
            Button(app::strings::action_console).OnClick([tabs] { OpenConsoleTab(tabs); }),
            Button(app::strings::action_local_shell).OnClick([tabs, tasks] { OpenLocalShellTab(tabs, tasks); }),
            Spacer().With(Grow(1.0F)),
            AppearanceBar(appearance),
        }.With(Padding(theme.spacing.small), Spacing(theme.spacing.small),
               CrossAlign(CrossAxisAlignment::Center), Background(theme.colors.surface_container)),
        Divider(),
        Row {
            std::move(sidebar),
            sidebar_open.Get() ? Divider(Axis::Vertical) : View{},
            Column {
                Row(std::move(tab_views)).With(Padding(EdgeInsets::Symmetric(8.0F, 4.0F)), Spacing(6.0F)),
                Divider(),
                std::move(body),
            }.With(Grow(1.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        }.With(Grow(1.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    }.With(CrossAlign(CrossAxisAlignment::Stretch), Background(theme.colors.background));
}

} // namespace

export View App() {
    const auto appearance = UseState(std::optional<ThemeBrightness>{});
    const std::optional<ThemeBrightness>& selected = appearance;
    const ThemeBrightness brightness = selected ? *selected : UseSystemThemeBrightness();
    return MaterialTheme {
        brightness == ThemeBrightness::Dark ? MaterialDarkThemeSpec() : MaterialLightThemeSpec(),
        Workspace(appearance),
    };
}

const Application application{
    App,
    {
        .window = main_window_options,
        .show_debug_overlay = false,
        .application_hooks = {ht::Install},
    },
};
