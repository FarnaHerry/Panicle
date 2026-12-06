export module paniterm.ui.tunnel_dialog;

import std;
import huxerui;
import app.resources;
import paniterm.ssh;
import paniterm.ui.connect;

using namespace huxerui;
namespace pssh = paniterm::ssh;

namespace paniterm::ui {

struct TunnelDialogDraft {
    pssh::TunnelKind kind = pssh::TunnelKind::LocalForward;
    TextEditingValue listen_host{.text = "127.0.0.1"};
    TextEditingValue listen_port{.text = "8080"};
    TextEditingValue target_host{.text = "127.0.0.1"};
    TextEditingValue target_port{.text = "80"};
};

std::string FormatTunnelRule(const pssh::SshTunnelRule& r) {
    const std::string host = r.listen_host.empty() ? std::string("127.0.0.1") : r.listen_host;
    if (r.kind == pssh::TunnelKind::DynamicSocks5) {
        return "SOCKS5 (-D)  " + host + ":" + std::to_string(r.listen_port);
    }
    return "Local (-L)   " + host + ":" + std::to_string(r.listen_port) +
           " -> " + r.target_host + ":" + std::to_string(r.target_port);
}

[[huxerui::composable]]
View TunnelsDialogContent(
    DialogContext ctx,
    std::shared_ptr<pssh::SshTunnelManager> manager,
    std::vector<pssh::SshTunnelRule> initial_rules) {
    const ThemeSpec& theme = UseTheme();
    const ColorScheme& colors = theme.colors;
    const bool is_compact = UseViewportClass() == ViewportClass::Compact;
    const TaskScope tasks = UseTaskScope();

    const State<std::vector<pssh::SshTunnelRule>> rules = UseState(std::move(initial_rules));
    const State<std::vector<pssh::ActiveTunnelInfo>> active =
        UseState(manager ? manager->ListActiveTunnels() : std::vector<pssh::ActiveTunnelInfo>{});
    const State<TunnelDialogDraft> draft_state = UseState(TunnelDialogDraft{});
    const State<std::string> error_msg = UseState(std::string{});

    const TunnelDialogDraft& draft = draft_state;
    auto sync_active = [manager, active] {
        if (manager) active = manager->ListActiveTunnels();
    };

    std::vector<pssh::SshTunnelRule> merged = rules.Get();
    const auto active_list = active.Get();
    for (const auto& a : active_list) {
        const bool seen = std::ranges::any_of(merged, [&](const pssh::SshTunnelRule& r) {
            return r.id == a.id;
        });
        if (!seen) {
            merged.push_back(pssh::SshTunnelRule{
                .id = a.id,
                .kind = a.kind,
                .listen_host = a.listen_host,
                .listen_port = a.bound_port,
                .target_host = a.target_host,
                .target_port = a.target_port,
            });
        }
    }

    std::vector<View> row_views;
    for (const auto& rule : merged) {
        const auto act_it = std::ranges::find(active_list, rule.id, &pssh::ActiveTunnelInfo::id);
        const bool running = act_it != active_list.end();
        const std::string status_str = running
            ? (" · " + std::to_string(act_it->active_connections) + " conn")
            : std::string{};
        const std::string err_str = (running && !act_it->last_error.empty()) ? act_it->last_error : std::string{};
        row_views.push_back(Column {
            Row {
                Column {
                    Text(FormatTunnelRule(rule) + status_str)
                        .Style({Font::Monospace(12.0F), colors.on_surface})
                        .LineLimit(1),
                    !err_str.empty()
                        ? View(Text(err_str).Style({Font::System(11.0F), colors.error}).LineLimit(2))
                        : View{},
                }.With(Grow(1.0F), Spacing(2.0F)),
                Chip(running ? app::strings::tunnel_stop : app::strings::tunnel_start, running)
                    .OnChanged([manager, tasks, error_msg, sync_active, rule, running](bool) {
                        if (!manager) return;
                        tasks.Launch([manager, error_msg, sync_active, rule, running]() mutable -> Task<void> {
                            if (running) {
                                (void)co_await manager->StopTunnelAsync(rule.id);
                                sync_active();
                                co_return;
                            }
                            auto res = co_await manager->StartTunnelAsync(rule);
                            if (!res.Succeeded()) {
                                error_msg = std::move(res).Error().message;
                            } else {
                                error_msg = std::string{};
                            }
                            sync_active();
                        });
                    }),
            }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
        }.With(Padding(8.0F), CornerRadius(8.0F), Background(colors.surface_container))
         .Key(rule.id));
    }
    if (row_views.empty()) {
        row_views.push_back(
            Text(app::strings::tunnel_empty).Style({Font::System(12.0F), colors.on_surface_variant}));
    }

    const bool is_local = draft.kind == pssh::TunnelKind::LocalForward;
    return Column {
        Row {
            Text(app::strings::tunnels_title, TextRole::Title).With(Grow(1.0F)),
            IconButton(app::images::icon_refresh, app::strings::discover_refresh)
                .With(Tooltip(app::strings::discover_refresh))
                .OnClick([sync_active] { sync_active(); }),
            IconButton(app::images::icon_close, app::strings::keys_close)
                .With(Tooltip(app::strings::keys_close))
                .OnClick([ctx] { (void)ctx.Dismiss(); }),
        }.With(CrossAlign(CrossAxisAlignment::Center)),
        ScrollView(Column(std::move(row_views)).With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)))
            .With(Grow(1.0F), ScrollBar{}),
        Divider(),
        Flow {
            Chip(app::strings::tunnel_kind_local, is_local)
                .OnChanged([draft_state](bool on) {
                    if (!on) return;
                    draft_state.Update([](TunnelDialogDraft& d) {
                        d.kind = pssh::TunnelKind::LocalForward;
                        if (d.listen_port.text == "1080") d.listen_port.text = "8080";
                    });
                }),
            Chip(app::strings::tunnel_kind_socks5, !is_local)
                .OnChanged([draft_state](bool on) {
                    if (!on) return;
                    draft_state.Update([](TunnelDialogDraft& d) {
                        d.kind = pssh::TunnelKind::DynamicSocks5;
                        if (d.listen_port.text == "8080") d.listen_port.text = "1080";
                    });
                }),
        }.With(Spacing(6.0F)),
        Row {
            TextField(draft.listen_host)
                .Placeholder(app::strings::tunnel_listen_host)
                .Variant(TextFieldVariant::Outlined)
                .OnChanged([draft_state](const TextEditingValue& v) {
                    draft_state.Update([v](TunnelDialogDraft& d) { d.listen_host = v; });
                })
                .With(Grow(1.0F)),
            TextField(draft.listen_port)
                .Placeholder(app::strings::tunnel_listen_port)
                .Variant(TextFieldVariant::Outlined)
                .OnChanged([draft_state](const TextEditingValue& v) {
                    draft_state.Update([v](TunnelDialogDraft& d) { d.listen_port = v; });
                })
                .With(Frame{.width = 96.0F}),
        }.With(Spacing(theme.spacing.small)),
        is_local
            ? View(Row {
                  TextField(draft.target_host)
                      .Placeholder(app::strings::tunnel_target_host)
                      .Variant(TextFieldVariant::Outlined)
                      .OnChanged([draft_state](const TextEditingValue& v) {
                          draft_state.Update([v](TunnelDialogDraft& d) { d.target_host = v; });
                      })
                      .With(Grow(1.0F)),
                  TextField(draft.target_port)
                      .Placeholder(app::strings::tunnel_target_port)
                      .Variant(TextFieldVariant::Outlined)
                      .OnChanged([draft_state](const TextEditingValue& v) {
                          draft_state.Update([v](TunnelDialogDraft& d) { d.target_port = v; });
                      })
                      .With(Frame{.width = 96.0F}),
              }.With(Spacing(theme.spacing.small)))
            : View{},
        !error_msg.Get().empty()
            ? View(Text(error_msg.Get()).Style({Font::System(12.0F), colors.error}))
            : View{},
        Row {
            Spacer().With(Grow(1.0F)),
            Chip(app::images::icon_add, app::strings::tunnel_add, false)
                .OnChanged([manager, tasks, rules, draft_state, error_msg, sync_active](bool) {
                    const TunnelDialogDraft d = draft_state.Get();
                    pssh::SshTunnelRule next{
                        .id = pssh::MakeTunnelRuleId(),
                        .kind = d.kind,
                        .listen_host = d.listen_host.text.empty() ? std::string("127.0.0.1") : d.listen_host.text,
                        .listen_port = ParsePortOrDefault(d.listen_port.text, 0),
                        .target_host = d.target_host.text,
                        .target_port = ParsePortOrDefault(d.target_port.text, 0),
                        .auto_start = false,
                    };
                    if (!pssh::ValidateTunnelRule(next).ok) {
                        error_msg = std::string("Invalid tunnel configuration");
                        return;
                    }
                    error_msg = std::string{};
                    rules.Update([next](std::vector<pssh::SshTunnelRule>& list) { list.push_back(next); });
                    if (!manager) return;
                    tasks.Launch([manager, error_msg, sync_active, next]() mutable -> Task<void> {
                        auto res = co_await manager->StartTunnelAsync(next);
                        if (!res.Succeeded()) error_msg = std::move(res).Error().message;
                        sync_active();
                    });
                }),
        },
    }.With(
        Frame{
            .width = is_compact ? 336.0F : 480.0F,
            .height = is_compact ? 430.0F : 500.0F,
            .max_width = 540.0F,
        },
        Padding(is_compact ? theme.spacing.medium : theme.spacing.large),
        Spacing(theme.spacing.small),
        CrossAlign(CrossAxisAlignment::Stretch));
}

export void ShowTunnelsDialog(
    const DialogHandle& dialogs,
    std::shared_ptr<pssh::SshTunnelManager> manager,
    std::vector<pssh::SshTunnelRule> initial_rules) {
    dialogs.Show(
        [manager = std::move(manager), initial_rules = std::move(initial_rules)](DialogContext ctx) -> View {
            return TunnelsDialogContent(ctx, manager, initial_rules);
        });
}

} // namespace paniterm::ui
