export module paniterm.ui.home;

import std;
import huxerui;
import app.resources;
import paniterm.hosts;
import paniterm.log;
import paniterm.settings;
import paniterm.ssh;
import paniterm.system_ssh;
import paniterm.workspace;
import paniterm.ui.connect_types;
import paniterm.ui.home_views;
import paniterm.ui.icons;
import paniterm.ui.kit;
import paniterm.ui.palette;

using namespace huxerui;
namespace ps = paniterm::session;
namespace pssh = paniterm::ssh;
namespace plog = paniterm::log;

namespace paniterm::ui {

namespace {

enum class HomeScope { Hosts, Recent, SystemSsh };
enum class HomeViewMode { Cards, List };

// 收敛主页交互状态到结构体，规避 Clang 23.1.6 跨 BMI 重复具象化 State<TextEditingValue>
struct HomeWorkspaceState {
    HomeScope scope = HomeScope::Hosts;
    HomeViewMode view_mode = HomeViewMode::Cards;
    TextEditingValue search;
    std::unordered_set<std::string> collapsed_groups;
};

std::optional<ps::TabId> FindOpenTabForHost(const ps::WorkspaceTabs& ws, const ps::SavedHost& h) {
    for (const auto& tab : ws.tabs) {
        if (!tab.saved_host_id.empty() && tab.saved_host_id == h.id) {
            return tab.id;
        }
        if (tab.ssh_config.has_value() &&
            tab.ssh_config->host == h.host &&
            tab.ssh_config->port == h.port &&
            tab.ssh_config->username == h.username) {
            return tab.id;
        }
    }
    return std::nullopt;
}

std::string SystemHostTitleLocal(const ps::SystemSshHost& e) {
    if (!e.alias.empty()) return e.alias;
    if (e.port != 22) return e.host + ":" + std::to_string(e.port);
    return e.host;
}

std::string SystemHostUserLocal(const ps::SystemSshHost& e, std::string_view def_user) {
    if (!e.username.empty()) return e.username;
    return def_user.empty() ? std::string("root") : std::string(def_user);
}

} // namespace

export struct HomeManagerCallbacks {
    std::function<void(ps::SavedHost, bool force_new)> on_launch_saved;
    std::function<void(ps::SavedHost)> on_edit_saved;
    std::function<void(ps::SavedHost)> on_duplicate_saved;
    std::function<bool(std::string)> on_delete_host;
    std::function<void(ps::SystemSshHost)> on_launch_system_ssh;
    std::function<void(ps::SystemSshHost)> on_save_system_ssh;
    std::function<void(ps::SystemSshHost)> on_edit_system_ssh;
    std::function<void(ViewHandle)> on_open_local_menu;
    std::function<void()> on_open_keys;
    std::function<void()> on_refresh_system_ssh;
    std::function<void()> on_refresh_latency;
};

// 主页连接管理器（与其它面板保持平行解耦）：接收左侧内联表单视图，渲染右侧分组卡片/7列对齐列表
[[huxerui::composable]]
export View HomeManager(
    View left_form_panel,
    const std::vector<ps::SavedHost>& saved_hosts,
    const ps::SystemSshDiscovery& system_ssh,
    const ps::WorkspaceTabs& tabs,
    const LatencyMap& latency,
    const ps::AppSettings& settings,
    State<bool> left_panel_open,
    HomeManagerCallbacks callbacks) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const ColorScheme& colors = theme.colors;
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    const ViewportClass viewport = UseViewportClass();
    const bool is_compact = viewport == ViewportClass::Compact;
    const ApplicationHandle application = UseApplication();
    const DialogHandle dialogs = UseDialog();
    const ToastHandle toast = UseToast();
    const MenuHandle menu = UseMenu();
    const TaskScope tasks = UseTaskScope();
    const ViewHandle local_btn_anchor = UseViewHandle();

    const State<HomeWorkspaceState> ui_state = UseState(HomeWorkspaceState{});
    const State<std::vector<Frame>> home_split_frames = UseState(std::vector<Frame>{
        {.width = 288.0F, .min_width = 248.0F, .max_width = 380.0F},
        {.min_width = 360.0F},
    });
    const State<std::vector<Grow>> home_split_grows = UseState(std::vector<Grow>{Grow(0.0F), Grow(1.0F)});

    const HomeWorkspaceState& ui = ui_state;
    const std::string query = ui.search.text;

    auto request_delete_host = [dialogs, toast, callbacks](const ps::SavedHost& h) {
        const std::string title = HomeHostTitle(h);
        ShowConfirmDialog(
            dialogs,
            app::strings::confirm_delete_host_title,
            StringVariant::Format(app::strings::confirm_delete_host_body, title),
            app::strings::action_delete,
            app::strings::action_cancel,
            [callbacks, toast, id = h.id, title] {
                if (!callbacks.on_delete_host || !callbacks.on_delete_host(id)) {
                    toast.Show(app::strings::toast_host_delete_failed);
                    return;
                }
                plog::LogInfo("hosts", "Deleted saved host: " + title);
                toast.Show(app::strings::toast_host_deleted);
            },
            true);
    };

    auto build_host_menu_entries = [application, toast, callbacks, request_delete_host](const ps::SavedHost& h) {
        std::vector<MenuEntry> entries;
        entries.emplace_back(MenuItem(app::strings::action_ssh_connect, [callbacks, h] {
            if (callbacks.on_launch_saved) callbacks.on_launch_saved(h, true);
        }));
        entries.emplace_back(MenuItem(app::strings::action_edit, [callbacks, h] {
            if (callbacks.on_edit_saved) callbacks.on_edit_saved(h);
        }));
        if (!h.host.empty()) {
            entries.emplace_back(MenuItem(app::strings::home_copy_ip, [application, toast, ip = h.host] {
                if (auto cb = application.Clipboard()) {
                    (void)cb->WriteText(ip);
                    toast.Show(app::strings::toast_copied);
                }
            }));
        }
        if (callbacks.on_duplicate_saved) {
            entries.emplace_back(MenuItem(app::strings::home_duplicate_host, [callbacks, h] {
                callbacks.on_duplicate_saved(h);
            }));
        }
        entries.emplace_back(MenuSection{});
        entries.emplace_back(MenuItem(app::strings::action_delete, [request_delete_host, h] {
            request_delete_host(h);
        }));
        return entries;
    };
    auto open_host_context_menu = [menu, build_host_menu_entries](const ps::SavedHost& h, Point pos) {
        menu.ShowAt(pos, build_host_menu_entries(h));
    };
    auto open_host_anchor_menu = [menu, build_host_menu_entries](const ps::SavedHost& h, ViewHandle anchor) {
        menu.Show(anchor, build_host_menu_entries(h));
    };

    // 仅展示远程主机（SSH 与 SFTP 统一归口，串口与容器收进本地终端菜单）
    std::vector<ps::SavedHost> remote_hosts;
    std::vector<ps::SavedHost> recent_hosts;
    for (const auto& h : saved_hosts) {
        if (h.protocol != ps::SessionProtocol::Ssh && h.protocol != ps::SessionProtocol::Sftp) {
            continue;
        }
        if (!ps::HostMatchesFilter(h, query)) continue;
        remote_hosts.push_back(h);
        if (h.last_connected_ms > 0 || FindOpenTabForHost(tabs, h).has_value()) {
            recent_hosts.push_back(h);
        }
    }
    std::ranges::sort(recent_hosts, [](const ps::SavedHost& a, const ps::SavedHost& b) {
        return a.last_connected_ms > b.last_connected_ms;
    });

    std::vector<std::string> group_order;
    std::unordered_map<std::string, std::vector<ps::SavedHost>> grouped_hosts;
    const std::string ungrouped_label = UseString(app::strings::home_ungrouped);

    auto build_host_groups = [&](const std::vector<ps::SavedHost>& source) {
        group_order.clear();
        grouped_hosts.clear();
        for (const auto& h : source) {
            const std::string gkey = h.group.empty() ? std::string("__ungrouped__") : h.group;
            if (!grouped_hosts.contains(gkey)) {
                group_order.push_back(gkey);
            }
            grouped_hosts[gkey].push_back(h);
        }
        std::ranges::sort(group_order, [](const std::string& a, const std::string& b) {
            if (a == "__ungrouped__") return false;
            if (b == "__ungrouped__") return true;
            return a < b;
        });
    };

    std::vector<View> content_sections;
    if (ui.scope == HomeScope::Hosts || ui.scope == HomeScope::Recent) {
        const auto& active_list = ui.scope == HomeScope::Hosts ? remote_hosts : recent_hosts;
        build_host_groups(active_list);

        if (active_list.empty()) {
            content_sections.push_back(
                Column {
                    Row {
                        GlyphIcon(
                            ui.scope == HomeScope::Recent ? IconGlyph::Clock : IconGlyph::Server,
                            22.0F,
                            colors.primary),
                    }.With(
                        Frame{.width = 48.0F, .height = 48.0F},
                        MainAlign(MainAxisAlignment::Center),
                        CrossAlign(CrossAxisAlignment::Center),
                        CornerRadius(12.0F),
                        Background(pal.accent_soft)),
                    Text(ui.scope == HomeScope::Recent
                             ? app::strings::home_empty_recent
                             : app::strings::empty_saved_hosts)
                        .Style({fonts.Ui(14.0F).WithWeight(FontWeight::SemiBold), colors.on_surface}),
                    Text(ui.scope == HomeScope::Recent
                             ? app::strings::home_empty_recent_hint
                             : app::strings::empty_saved_hosts_hint)
                        .Style({fonts.Ui(12.5F), pal.text_muted})
                        .Align(TextAlign::Center),
                }.With(
                    Padding(EdgeInsets::Symmetric(24.0F, 56.0F)),
                    Spacing(10.0F),
                    MainAlign(MainAxisAlignment::Center),
                    CrossAlign(CrossAxisAlignment::Center)));
        } else {
            for (const auto& gkey : group_order) {
                const auto& items = grouped_hosts[gkey];
                const bool collapsed = ui.collapsed_groups.contains(gkey);
                const std::string label = gkey == "__ungrouped__" ? ungrouped_label : gkey;

                View section_body = View{};
                if (!collapsed) {
                    if (ui.view_mode == HomeViewMode::Cards || is_compact) {
                        std::vector<View> cards;
                        cards.reserve(items.size());
                        for (const auto& h : items) {
                            cards.push_back(
                                HomeHostCardItem(
                                    h,
                                    latency.Lookup(h.host, h.port),
                                    latency.probing,
                                    FindOpenTabForHost(tabs, h),
                                    is_compact,
                                    [callbacks, h] {
                                        if (callbacks.on_launch_saved) callbacks.on_launch_saved(h, false);
                                    },
                                    [callbacks, h] {
                                        if (callbacks.on_edit_saved) callbacks.on_edit_saved(h);
                                    },
                                    [open_host_anchor_menu, h](ViewHandle a) { open_host_anchor_menu(h, a); },
                                    [open_host_context_menu, h](Point pos) { open_host_context_menu(h, pos); })
                                    .Key("card:" + h.id));
                        }
                        section_body = is_compact
                            ? View(Column(std::move(cards)).With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)))
                            : View(Flow(std::move(cards)).With(Spacing(10.0F)));
                    } else {
                        std::vector<View> table_rows;
                        table_rows.push_back(HomeHostListHeader());
                        for (const auto& h : items) {
                            table_rows.push_back(Divider());
                            table_rows.push_back(
                                HomeHostListRow(
                                    h,
                                    latency.Lookup(h.host, h.port),
                                    latency.probing,
                                    FindOpenTabForHost(tabs, h),
                                    [callbacks, h] {
                                        if (callbacks.on_launch_saved) callbacks.on_launch_saved(h, false);
                                    },
                                    [callbacks, h] {
                                        if (callbacks.on_edit_saved) callbacks.on_edit_saved(h);
                                    },
                                    [open_host_anchor_menu, h](ViewHandle a) { open_host_anchor_menu(h, a); },
                                    [open_host_context_menu, h](Point pos) { open_host_context_menu(h, pos); })
                                    .Key("row:" + h.id));
                        }
                        section_body = Column(std::move(table_rows)).With(
                            CornerRadius(10.0F),
                            Background(colors.surface_container),
                            Border{pal.border_subtle, 1.0F},
                            CrossAlign(CrossAxisAlignment::Stretch),
                            ClipChildren());
                    }
                }

                content_sections.push_back(
                    Column {
                        HomeGroupHeaderRow(
                            label,
                            items.size(),
                            collapsed,
                            [ui_state, gkey] {
                                ui_state.Update([gkey](HomeWorkspaceState& s) {
                                    if (s.collapsed_groups.contains(gkey)) s.collapsed_groups.erase(gkey);
                                    else s.collapsed_groups.insert(gkey);
                                });
                            }),
                        std::move(section_body),
                    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch))
                     .Key("grp_sec:" + gkey));
            }
        }
    } else {
        std::vector<ps::SystemSshHost> filtered_sys;
        for (const auto& entry : system_ssh.hosts) {
            if (ps::SystemSshHostMatchesFilter(entry, query)) {
                filtered_sys.push_back(entry);
            }
        }

        if (filtered_sys.empty()) {
            content_sections.push_back(
                Column {
                    GlyphIcon(IconGlyph::Shield, 22.0F, pal.text_muted),
                    Text(app::strings::empty_system_ssh)
                        .Style({fonts.Ui(13.0F), pal.text_muted}),
                }.With(Padding(EdgeInsets::Symmetric(24.0F, 48.0F)), Spacing(10.0F),
                       MainAlign(MainAxisAlignment::Center), CrossAlign(CrossAxisAlignment::Center)));
        } else {
            auto make_sys_saved_view = [&](const ps::SystemSshHost& e) {
                return ps::SavedHost{
                    .id = "sys:" + e.id,
                    .protocol = ps::SessionProtocol::Ssh,
                    .name = SystemHostTitleLocal(e),
                    .host = e.host,
                    .port = e.port,
                    .username = SystemHostUserLocal(e, settings.default_username),
                    .os_kind = "linux",
                    .os_label = "Linux",
                };
            };
            auto build_sys_menu_entries = [application, toast, dialogs, tasks, callbacks](const ps::SystemSshHost& e) {
                std::vector<MenuEntry> entries;
                entries.emplace_back(MenuItem(app::strings::action_ssh_connect, [callbacks, e] {
                    if (callbacks.on_launch_system_ssh) callbacks.on_launch_system_ssh(e);
                }));
                entries.emplace_back(MenuItem(app::strings::system_ssh_save_session, [callbacks, e] {
                    if (callbacks.on_save_system_ssh) callbacks.on_save_system_ssh(e);
                }));
                entries.emplace_back(MenuItem(app::strings::system_ssh_edit_save, [callbacks, e] {
                    if (callbacks.on_edit_system_ssh) callbacks.on_edit_system_ssh(e);
                }));
                if (!e.host.empty()) {
                    entries.emplace_back(MenuItem(app::strings::home_copy_ip, [application, toast, ip = e.host] {
                        if (auto cb = application.Clipboard()) {
                            (void)cb->WriteText(ip);
                            toast.Show(app::strings::toast_copied);
                        }
                    }));
                }
                if (e.trusted && !e.sha256_fingerprint.empty()) {
                    entries.emplace_back(MenuItem(app::strings::system_ssh_copy_fp,
                                                  [application, toast, fp = e.sha256_fingerprint] {
                                                      if (auto cb = application.Clipboard()) {
                                                          (void)cb->WriteText(fp);
                                                          toast.Show(app::strings::toast_copied);
                                                      }
                                                  }));
                }
                if (e.trusted) {
                    entries.emplace_back(MenuSection{});
                    entries.emplace_back(MenuItem(app::strings::system_ssh_remove_trust,
                                                  [dialogs, tasks, toast, callbacks, e] {
                                                      const std::string lbl = !e.known_host_pattern.empty()
                                                          ? e.known_host_pattern
                                                          : SystemHostTitleLocal(e);
                                                      ShowConfirmDialog(
                                                          dialogs,
                                                          app::strings::confirm_remove_known_host_title,
                                                          StringVariant::Format(app::strings::confirm_untrust_host_body, lbl),
                                                          app::strings::known_hosts_remove,
                                                          app::strings::action_cancel,
                                                          [tasks, toast, callbacks, e] {
                                                              tasks.Launch([toast, callbacks, e]() -> Task<void> {
                                                                  const bool ok = co_await RunWorker([e] {
                                                                      return ps::RemoveTrustedSystemSshHost(e);
                                                                  });
                                                                  if (ok) {
                                                                      if (callbacks.on_refresh_system_ssh) {
                                                                          callbacks.on_refresh_system_ssh();
                                                                      }
                                                                      toast.Show(app::strings::toast_known_host_removed);
                                                                  } else {
                                                                      toast.Show(app::strings::toast_known_host_remove_failed);
                                                                  }
                                                              });
                                                          },
                                                          true);
                                                  }));
                }
                return entries;
            };
            auto open_sys_menu = [menu, build_sys_menu_entries](const ps::SystemSshHost& e, Point pos) {
                menu.ShowAt(pos, build_sys_menu_entries(e));
            };
            auto open_sys_anchor_menu = [menu, build_sys_menu_entries](const ps::SystemSshHost& e, ViewHandle anchor) {
                menu.Show(anchor, build_sys_menu_entries(e));
            };

            if (ui.view_mode == HomeViewMode::Cards || is_compact) {
                std::vector<View> cards;
                for (const auto& e : filtered_sys) {
                    const ps::SavedHost proxy = make_sys_saved_view(e);
                    cards.push_back(
                        HomeHostCardItem(
                            proxy,
                            latency.Lookup(e.host, e.port),
                            latency.probing,
                            FindOpenTabForHost(tabs, proxy),
                            is_compact,
                            [callbacks, e] {
                                if (callbacks.on_launch_system_ssh) callbacks.on_launch_system_ssh(e);
                            },
                            [callbacks, e] {
                                if (callbacks.on_edit_system_ssh) callbacks.on_edit_system_ssh(e);
                            },
                            [open_sys_anchor_menu, e](ViewHandle a) { open_sys_anchor_menu(e, a); },
                            [open_sys_menu, e](Point pos) { open_sys_menu(e, pos); })
                            .Key("syscard:" + e.id));
                }
                content_sections.push_back(
                    is_compact
                        ? View(Column(std::move(cards)).With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)))
                        : View(Flow(std::move(cards)).With(Spacing(10.0F))));
            } else {
                std::vector<View> rows;
                rows.push_back(HomeHostListHeader());
                for (const auto& e : filtered_sys) {
                    rows.push_back(Divider());
                    const ps::SavedHost proxy = make_sys_saved_view(e);
                    rows.push_back(
                        HomeHostListRow(
                            proxy,
                            latency.Lookup(e.host, e.port),
                            latency.probing,
                            FindOpenTabForHost(tabs, proxy),
                            [callbacks, e] {
                                if (callbacks.on_launch_system_ssh) callbacks.on_launch_system_ssh(e);
                            },
                            [callbacks, e] {
                                if (callbacks.on_edit_system_ssh) callbacks.on_edit_system_ssh(e);
                            },
                            [open_sys_anchor_menu, e](ViewHandle a) { open_sys_anchor_menu(e, a); },
                            [open_sys_menu, e](Point pos) { open_sys_menu(e, pos); })
                            .Key("sysrow:" + e.id));
                }
                content_sections.push_back(
                    Column(std::move(rows)).With(
                        CornerRadius(10.0F),
                        Background(colors.surface_container),
                        Border{pal.border_subtle, 1.0F},
                        CrossAlign(CrossAxisAlignment::Stretch),
                        ClipChildren()));
            }
        }
        if (system_ssh.hashed_known_hosts_count > 0) {
            content_sections.push_back(
                Row {
                    GlyphIcon(IconGlyph::Shield, 13.5F, pal.text_muted),
                    Text(StringVariant::Format(
                             app::strings::system_ssh_hashed_fmt,
                             std::to_string(system_ssh.hashed_known_hosts_count)))
                        .Style({fonts.Ui(11.5F), pal.text_muted})
                        .With(Grow(1.0F)),
                }.With(
                    Padding(EdgeInsets::Symmetric(12.0F, 8.0F)),
                    Spacing(8.0F),
                    CrossAlign(CrossAxisAlignment::Center),
                    CornerRadius(8.0F),
                    Background(colors.surface_container),
                    Border{pal.border_subtle, 1.0F})
                 .OnClick([callbacks] {
                     if (callbacks.on_open_keys) callbacks.on_open_keys();
                 }));
        }
    }

    const bool all_collapsed = !group_order.empty() &&
        std::ranges::all_of(group_order, [&](const std::string& g) { return ui.collapsed_groups.contains(g); });

    View toolbar = Row {
        IconActionButton(
            IconGlyph::SidebarToggle,
            app::strings::home_toggle_form,
            [left_panel_open] { left_panel_open = !left_panel_open.Get(); },
            IconButtonSize::Toolbar,
            left_panel_open.Get()),
        Row {
            HomeScopePill(
                IconGlyph::Server,
                app::strings::home_scope_hosts,
                ui.scope == HomeScope::Hosts,
                [ui_state] { ui_state.Update([](HomeWorkspaceState& s) { s.scope = HomeScope::Hosts; }); }),
            HomeScopePill(
                IconGlyph::Clock,
                app::strings::home_scope_recent,
                ui.scope == HomeScope::Recent,
                [ui_state] { ui_state.Update([](HomeWorkspaceState& s) { s.scope = HomeScope::Recent; }); },
                recent_hosts.size()),
            is_compact
                ? View{}
                : HomeScopePill(
                      IconGlyph::Shield,
                      app::strings::home_scope_system_ssh,
                      ui.scope == HomeScope::SystemSsh,
                      [ui_state] { ui_state.Update([](HomeWorkspaceState& s) { s.scope = HomeScope::SystemSsh; }); },
                      system_ssh.hosts.size()),
        }.With(
            Padding(EdgeInsets::All(2.0F)),
            Spacing(2.0F),
            CrossAlign(CrossAxisAlignment::Center),
            CornerRadius(8.0F),
            Background(pal.input_bg),
            Border{pal.border_subtle, 1.0F}),
        Row {
            GlyphIcon(IconGlyph::Search, 14.0F, pal.text_muted),
            TextField(ui.search)
                .Placeholder(app::strings::home_search_placeholder)
                .Variant(TextFieldVariant::Standard)
                .OnChanged([ui_state](const TextEditingValue& v) {
                    ui_state.Update([v](HomeWorkspaceState& s) { s.search = v; });
                })
                .With(Grow(1.0F)),
        }.With(
            Grow(1.0F),
            Frame{.height = 32.0F, .min_width = is_compact ? 80.0F : 160.0F, .max_width = 360.0F},
            Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
            Spacing(7.0F),
            CrossAlign(CrossAxisAlignment::Center),
            CornerRadius(7.0F),
            Background(pal.input_bg),
            Border{pal.border_default, 1.0F}),
        Spacer().With(Grow(1.0F)),
        IconActionButton(
            IconGlyph::Terminal,
            app::strings::action_local_shell,
            [callbacks, local_btn_anchor] {
                if (callbacks.on_open_local_menu) callbacks.on_open_local_menu(local_btn_anchor);
            },
            IconButtonSize::Toolbar)
            .With(local_btn_anchor),
        IconActionButton(
            IconGlyph::Refresh,
            app::strings::home_probe_latency,
            [callbacks, scope = ui.scope] {
                if (scope == HomeScope::SystemSsh && callbacks.on_refresh_system_ssh) {
                    callbacks.on_refresh_system_ssh();
                }
                if (callbacks.on_refresh_latency) callbacks.on_refresh_latency();
            },
            IconButtonSize::Toolbar),
        is_compact
            ? View{}
            : View(Row {
                       IconActionButton(
                           IconGlyph::Grid,
                           app::strings::home_view_cards,
                           [ui_state] {
                               ui_state.Update([](HomeWorkspaceState& s) { s.view_mode = HomeViewMode::Cards; });
                           },
                           IconButtonSize::Compact,
                           ui.view_mode == HomeViewMode::Cards),
                       IconActionButton(
                           IconGlyph::List,
                           app::strings::home_view_list,
                           [ui_state] {
                               ui_state.Update([](HomeWorkspaceState& s) { s.view_mode = HomeViewMode::List; });
                           },
                           IconButtonSize::Compact,
                           ui.view_mode == HomeViewMode::List),
                   }.With(
                       Padding(EdgeInsets::All(3.0F)),
                       Spacing(2.0F),
                       CrossAlign(CrossAxisAlignment::Center),
                       CornerRadius(7.0F),
                       Background(pal.input_bg),
                       Border{pal.border_default, 1.0F})),
        (!is_compact && ui.scope != HomeScope::SystemSsh && !group_order.empty())
            ? CompactToolButton(
                  all_collapsed ? app::strings::home_expand_all : app::strings::home_collapse_all,
                  [ui_state, group_order, all_collapsed] {
                      ui_state.Update([group_order, all_collapsed](HomeWorkspaceState& s) {
                          if (all_collapsed) {
                              s.collapsed_groups.clear();
                          } else {
                              for (const auto& g : group_order) s.collapsed_groups.insert(g);
                          }
                      });
                  },
                  all_collapsed ? IconGlyph::ExpandAll : IconGlyph::CollapseAll)
            : View{},
    }.With(
        Frame{.height = 48.0F},
        Padding(EdgeInsets::Symmetric(16.0F, 0.0F)),
        Spacing(8.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background(colors.background));

    View right_workspace = Column {
        std::move(toolbar),
        Divider(),
        ScrollPane(
            Column(std::move(content_sections))
                .With(Padding(EdgeInsets::All(16.0F)), Spacing(18.0F), CrossAlign(CrossAxisAlignment::Stretch)),
            600.0F)
            .With(Grow(1.0F)),
    }.With(Grow(1.0F), CrossAlign(CrossAxisAlignment::Stretch), Background(colors.background));

    View left_copy = left_form_panel;
    if (is_compact) {
        return DrawerLayout(
            std::move(right_workspace),
            StartDrawer(std::move(left_copy))
                .Open(left_panel_open.Get())
                .OnOpenChanged([left_panel_open](bool next) { left_panel_open = next; }))
            .With(Grow(1.0F));
    }

    const std::vector<Frame> frames_cur = home_split_frames.Get();
    const std::vector<Grow> grows_cur = home_split_grows.Get();
    std::vector<View> panes;
    if (left_panel_open.Get()) {
        panes.push_back(std::move(left_copy).With(frames_cur[0], grows_cur[0]).Key("home_form_pane"));
        panes.push_back(std::move(right_workspace).With(frames_cur[1], grows_cur[1]).Key("home_content_pane"));
    } else {
        panes.push_back(std::move(right_workspace).With(Frame{.min_width = 0.0F}, Grow(1.0F)).Key("home_content_pane"));
    }

    return SplitLayout(std::move(panes))
        .OnChanged([home_split_frames, home_split_grows, left_panel_open](const std::vector<SplitChange>& changes) {
            if (!left_panel_open.Get()) return;
            std::vector<Frame> nf = home_split_frames.Get();
            std::vector<Grow> ng = home_split_grows.Get();
            for (const auto& c : changes) {
                if (c.index < nf.size()) {
                    nf[c.index] = c.frame;
                    ng[c.index] = c.grow;
                }
            }
            home_split_frames = std::move(nf);
            home_split_grows = std::move(ng);
        })
        .With(Grow(1.0F));
}

} // namespace paniterm::ui
