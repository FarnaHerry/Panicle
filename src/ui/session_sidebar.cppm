export module paniterm.ui.session_sidebar;

import std;
import huxerui;
import huxerui.terminal;
import app.resources;
import paniterm.hosts;
import paniterm.log;
import paniterm.ssh;
import paniterm.transport;
import paniterm.workspace;
import paniterm.ui.connect;
import paniterm.ui.connect_types;
import paniterm.ui.icons;
import paniterm.ui.kit;
import paniterm.ui.palette;

using namespace huxerui;
namespace ht = huxerui::terminal;
namespace ps = paniterm::session;
namespace pssh = paniterm::ssh;
namespace pt = paniterm::transport;
namespace plog = paniterm::log;

namespace paniterm::ui {

namespace {

// 收敛侧栏检索与标签状态到结构体，规避 Clang 23.1.6 跨 BMI State<TextEditingValue> 冲突
struct SessionSidebarState {
    std::size_t active_tab = 0; // 0: 概览, 1: 端口转发, 2: 主机
    TextEditingValue host_search;
};

Color SidebarTabAlpha(Color c, float alpha) noexcept {
    c.alpha = alpha;
    return c;
}

std::string FormatTunnelBrief(const pssh::SshTunnelRule& r) {
    const std::string host = r.listen_host.empty() ? std::string("127.0.0.1") : r.listen_host;
    if (r.kind == pssh::TunnelKind::DynamicSocks5) {
        return "SOCKS5  " + host + ":" + std::to_string(r.listen_port);
    }
    return host + ":" + std::to_string(r.listen_port) + " -> " + r.target_host + ":" + std::to_string(r.target_port);
}

[[huxerui::composable]]
View SidebarTabButton(StringResource label, bool active, std::function<void()> on_click) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const ColorScheme& colors = theme.colors;
    const std::string label_str = UseString(label);
    return Row {
        Text(label)
            .Style({fonts.Ui(12.0F).WithWeight(active ? FontWeight::SemiBold : FontWeight::Medium),
                    active ? colors.on_surface : colors.on_surface_variant})
            .LineLimit(1),
    }.With(
        Grow(1.0F),
        Frame{.height = 38.0F},
        MainAlign(MainAxisAlignment::Center),
        CrossAlign(CrossAxisAlignment::Center),
        Padding(EdgeInsets::Symmetric(6.0F, 0.0F)),
        Indication{
            .hover = IndicationLayer{
                .fill = active ? Color::Transparent() : SidebarTabAlpha(colors.on_surface, 0.05F),
                .placement = IndicationPlacement::BehindContent,
                .enter = TweenSpec{.duration = 0.12, .easing = Easing::EaseOut},
                .exit = TweenSpec{.duration = 0.18, .easing = Easing::EaseOut},
            },
            .press = IndicationLayer{
                .fill = SidebarTabAlpha(colors.on_surface, 0.10F),
                .placement = IndicationPlacement::BehindContent,
                .enter = TweenSpec{.duration = 0.06, .easing = Easing::EaseOut},
                .exit = TweenSpec{.duration = 0.14, .easing = Easing::EaseOut},
            },
        },
        Semantics{.role = SemanticRole::Tab, .label = label_str, .selected = active})
     .OnClick(std::move(on_click));
}

[[huxerui::composable]]
View InfoKvRow(StringResource key, View value_view) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    View val = value_view;
    return Row {
        Text(key)
            .Style({fonts.Ui(11.5F), pal.text_muted})
            .LineLimit(1)
            .With(Frame{.width = 66.0F}),
        std::move(val).With(Grow(1.0F)),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
}

[[huxerui::composable]]
View ReservedMetricRow(StringResource label) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    return Column {
        Row {
            Text(label)
                .Style({fonts.Ui(11.5F), theme.colors.on_surface_variant})
                .With(Grow(1.0F)),
            Text("—")
                .Style({fonts.Mono(11.5F), pal.text_muted}),
        }.With(CrossAlign(CrossAxisAlignment::Center)),
        Row {}.With(
            Frame{.height = 4.0F},
            CornerRadius(2.0F),
            Background(pal.border_subtle)),
    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

IconGlyph SessionGlyph(ps::SessionKind kind) noexcept {
    switch (kind) {
        case ps::SessionKind::Ssh: return IconGlyph::Connect;
        case ps::SessionKind::Sftp: return IconGlyph::Sftp;
        case ps::SessionKind::Serial: return IconGlyph::Serial;
        case ps::SessionKind::Container: return IconGlyph::Container;
        case ps::SessionKind::TlsTcp: return IconGlyph::Lock;
        case ps::SessionKind::UnixSocket: return IconGlyph::Socket;
        case ps::SessionKind::Telnet:
        case ps::SessionKind::RawTcp: return IconGlyph::Network;
        default: return IconGlyph::Terminal;
    }
}

} // namespace

export struct SessionSidebarCallbacks {
    std::function<void()> on_open_tunnels;
    std::function<void()> on_tunnels_changed;
    std::function<void(ConnectRequest)> on_connect_host;
    std::function<void(ps::TabId)> on_activate_tab;
    std::function<void()> on_refresh_latency;
    std::function<void()> on_refresh_sysinfo;
};

// 会话工作区左侧可折叠面板（264px）：顶部 38px 栏与右侧会话子栏齐平，包含会话概览、端口转发与主机快速切换
[[huxerui::composable]]
export View SessionSidebar(
    const ps::SessionTab& active_tab,
    const std::vector<ps::SavedHost>& saved_hosts,
    const ps::WorkspaceTabs& all_tabs,
    const LatencyMap& latency,
    SessionSidebarCallbacks callbacks) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const ColorScheme& colors = theme.colors;
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    const bool is_zh = UseString(app::strings::session_uptime) != "Uptime";
    const ApplicationHandle application = UseApplication();
    const ToastHandle toast = UseToast();
    const TaskScope tasks = UseTaskScope();

    const State<SessionSidebarState> state = UseState(SessionSidebarState{});
    const SessionSidebarState& cur = state;
    const State<float> tab_indicator_pos = UseState(static_cast<float>(cur.active_tab));

    Lifecycle([tab_indicator_pos, tasks, target = static_cast<float>(cur.active_tab)] {
        const float start = tab_indicator_pos.Get();
        if (std::abs(target - start) < 0.001F) {
            tab_indicator_pos = target;
            return std::function<void()>([] {});
        }
        auto alive = std::make_shared<std::atomic<bool>>(true);
        TaskHandle handle = tasks.Launch([alive, tab_indicator_pos, start, target]() -> Task<void> {
            constexpr double duration_ms = 200.0;
            const auto t0 = std::chrono::steady_clock::now();
            while (alive->load(std::memory_order_acquire)) {
                co_await Delay(std::chrono::milliseconds(16));
                if (!alive->load(std::memory_order_acquire)) co_return;
                const double elapsed = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - t0).count();
                const float u = static_cast<float>(std::clamp(elapsed / duration_ms, 0.0, 1.0));
                const float inv = 1.0F - u;
                const float eased = 1.0F - inv * inv * inv;
                tab_indicator_pos = start + (target - start) * eased;
                if (u >= 1.0F) break;
            }
        });
        return std::function<void()>([alive, handle]() mutable {
            alive->store(false, std::memory_order_release);
            handle.Cancel();
        });
    }, cur.active_tab);

    const bool is_ssh = active_tab.ssh_config.has_value();
    const std::optional<int> rtt = is_ssh
        ? latency.Lookup(active_tab.ssh_config->host, active_tab.ssh_config->port)
        : std::nullopt;

    View tab_body;
    if (cur.active_tab == 0U) {
        // 卡片 1：连接信息（含主机 IP 复制、操作系统、内核版本、时区、开机运行时间、实时延迟、用户名、端口与主机指纹）
        std::vector<View> info_rows;
        if (is_ssh) {
            const std::string& host_ip = active_tab.ssh_config->host;
            const std::string kernel_text =
                active_tab.kernel_version.empty() ? std::string("\xE2\x80\x94") : active_tab.kernel_version;
            const std::string tz_text =
                active_tab.timezone.empty() ? std::string("\xE2\x80\x94") : active_tab.timezone;
            const std::string uptime_text = active_tab.uptime_seconds.has_value()
                ? pssh::FormatUptimeSeconds(*active_tab.uptime_seconds, is_zh)
                : std::string("\xE2\x80\x94");
            const std::string uptime_display = uptime_text.empty() ? std::string("\xE2\x80\x94") : uptime_text;

            info_rows.push_back(
                InfoKvRow(
                    app::strings::session_host_ip,
                    Row {
                        Text(host_ip)
                            .Style({fonts.Mono(12.0F).WithWeight(FontWeight::Medium), colors.on_surface})
                            .LineLimit(1)
                            .With(Grow(1.0F)),
                        IconActionButton(
                            IconGlyph::Copy,
                            app::strings::home_copy_ip,
                            [application, toast, host_ip] {
                                if (auto cb = application.Clipboard()) {
                                    (void)cb->WriteText(host_ip);
                                    toast.Show(app::strings::toast_copied);
                                }
                            },
                            IconButtonSize::Compact),
                    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center))));
            info_rows.push_back(
                InfoKvRow(
                    app::strings::col_os,
                    Text(OsDisplayLabel(active_tab.os_kind, active_tab.os_label))
                        .Style({fonts.Ui(12.0F), colors.on_surface})
                        .LineLimit(1)));
            info_rows.push_back(
                InfoKvRow(
                    app::strings::session_kernel,
                    Text(kernel_text)
                        .Style({fonts.Mono(11.5F),
                                active_tab.kernel_version.empty() ? pal.text_muted : colors.on_surface})
                        .LineLimit(1)));
            info_rows.push_back(
                InfoKvRow(
                    app::strings::session_timezone,
                    Text(tz_text)
                        .Style({fonts.Mono(11.5F),
                                active_tab.timezone.empty() ? pal.text_muted : colors.on_surface})
                        .LineLimit(1)));
            info_rows.push_back(
                InfoKvRow(
                    app::strings::session_uptime,
                    Text(uptime_display)
                        .Style({fonts.Ui(11.5F),
                                active_tab.uptime_seconds.has_value() ? colors.on_surface : pal.text_muted})
                        .LineLimit(1)));
            info_rows.push_back(
                InfoKvRow(
                    app::strings::col_latency,
                    Row {
                        LatencyBadge(rtt, latency.probing),
                        Spacer().With(Grow(1.0F)),
                        (callbacks.on_refresh_latency || callbacks.on_refresh_sysinfo)
                            ? IconActionButton(
                                  IconGlyph::Refresh,
                                  app::strings::home_probe_latency,
                                  [on_lat = callbacks.on_refresh_latency, on_sys = callbacks.on_refresh_sysinfo] {
                                      if (on_lat) on_lat();
                                      if (on_sys) on_sys();
                                  },
                                  IconButtonSize::Compact)
                            : View{},
                    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center))));
            info_rows.push_back(
                InfoKvRow(
                    app::strings::col_user,
                    Text(active_tab.ssh_config->username)
                        .Style({fonts.Mono(12.0F), colors.on_surface})
                        .LineLimit(1)));
            info_rows.push_back(
                InfoKvRow(
                    app::strings::field_port,
                    Text(std::to_string(active_tab.ssh_config->port))
                        .Style({fonts.Mono(12.0F), colors.on_surface})
                        .LineLimit(1)));
            if (!active_tab.host_key_fingerprint.empty()) {
                info_rows.push_back(
                    InfoKvRow(
                        app::strings::settings_path_known_hosts,
                        Row {
                            ProtocolBadge(
                                UseString(app::strings::session_hostkey_verified),
                                pal.success,
                                pal.success_container),
                            Spacer().With(Grow(1.0F)),
                            IconActionButton(
                                IconGlyph::Copy,
                                app::strings::system_ssh_copy_fp,
                                [application, toast, fp = active_tab.host_key_fingerprint] {
                                    if (auto cb = application.Clipboard()) {
                                        (void)cb->WriteText(fp);
                                        toast.Show(app::strings::toast_copied);
                                    }
                                },
                                IconButtonSize::Compact),
                        }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center))));
            }
        } else if (active_tab.serial_config.has_value()) {
            const auto& sc = *active_tab.serial_config;
            info_rows.push_back(InfoKvRow(
                app::strings::proto_serial,
                Text(sc.port_name).Style({fonts.Mono(12.0F), colors.on_surface}).LineLimit(1)));
            info_rows.push_back(InfoKvRow(
                app::strings::field_serial_baud,
                Text(std::to_string(sc.baud_rate) + " bps")
                    .Style({fonts.Mono(12.0F), colors.on_surface})
                    .LineLimit(1)));
        } else if (active_tab.container_config.has_value()) {
            const auto& cc = *active_tab.container_config;
            info_rows.push_back(InfoKvRow(
                app::strings::proto_container,
                Text(cc.container_name).Style({fonts.Mono(12.0F), colors.on_surface}).LineLimit(1)));
            info_rows.push_back(InfoKvRow(
                app::strings::field_container_shell,
                Text(cc.shell).Style({fonts.Mono(12.0F), colors.on_surface}).LineLimit(1)));
        } else {
            info_rows.push_back(InfoKvRow(
                app::strings::action_local_shell,
                Text(active_tab.local_shell_path.empty() ? active_tab.title : active_tab.local_shell_path)
                    .Style({fonts.Mono(11.5F), colors.on_surface})
                    .LineLimit(1)));
        }

        View conn_card = Column {
            Row {
                is_ssh
                    ? OsLogoIcon(active_tab.os_kind, 18.0F)
                    : GlyphIcon(SessionGlyph(active_tab.kind), 15.0F, colors.primary),
                Text(app::strings::session_conn_info)
                    .Style({fonts.Ui(12.0F).WithWeight(FontWeight::SemiBold), colors.on_surface})
                    .LineLimit(1)
                    .With(Grow(1.0F)),
                StatusDot(
                    !active_tab.error.empty()
                        ? colors.error
                        : (active_tab.connecting ? pal.warning : pal.success),
                    7.0F),
            }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
            Divider(),
            Column(std::move(info_rows)).With(Spacing(7.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        }.With(
            Padding(EdgeInsets::All(12.0F)),
            Spacing(8.0F),
            CrossAlign(CrossAxisAlignment::Stretch),
            CornerRadius(9.0F),
            Background(colors.surface_container),
            Border{pal.border_subtle, 1.0F});

        // 卡片 2：系统面板（按用户要求作为预留区域，仅渲染结构占位，不发起远端采样）
        View sys_reserved_card = Column {
            Row {
                GlyphIcon(IconGlyph::Pulse, 14.0F, pal.text_muted),
                Text(app::strings::session_sys_panel)
                    .Style({fonts.Ui(12.0F).WithWeight(FontWeight::SemiBold), colors.on_surface})
                    .LineLimit(1)
                    .With(Grow(1.0F)),
                ProtocolBadge(
                    UseString(app::strings::session_sys_reserved),
                    pal.text_muted,
                    SidebarTabAlpha(colors.on_surface, 0.06F)),
            }.With(Spacing(7.0F), CrossAlign(CrossAxisAlignment::Center)),
            Divider(),
            ReservedMetricRow(app::strings::session_sys_cpu),
            ReservedMetricRow(app::strings::session_sys_mem),
            ReservedMetricRow(app::strings::session_sys_disk),
            ReservedMetricRow(app::strings::session_sys_net),
            Text(app::strings::session_sys_reserved_hint)
                .Style({fonts.Ui(11.0F), pal.text_muted})
                .With(Padding(EdgeInsets{.top = 2.0F})),
        }.With(
            Padding(EdgeInsets::All(12.0F)),
            Spacing(8.0F),
            CrossAlign(CrossAxisAlignment::Stretch),
            CornerRadius(9.0F),
            Background(colors.surface_container),
            Border{pal.border_subtle, 1.0F});

        std::vector<View> cards;
        cards.push_back(std::move(conn_card));
        cards.push_back(std::move(sys_reserved_card));

        if (active_tab.tunnels) {
            const auto active_tuns = active_tab.tunnels->ListActiveTunnels();
            cards.push_back(
                Column {
                    Row {
                        GlyphIcon(IconGlyph::Network, 14.0F, colors.primary),
                        Text(app::strings::session_active_tunnels)
                            .Style({fonts.Ui(12.0F).WithWeight(FontWeight::SemiBold), colors.on_surface})
                            .LineLimit(1)
                            .With(Grow(1.0F)),
                        ProtocolBadge(
                            std::to_string(active_tuns.size()),
                            active_tuns.empty() ? pal.text_muted : pal.success,
                            active_tuns.empty() ? SidebarTabAlpha(colors.on_surface, 0.06F) : pal.success_container),
                    }.With(Spacing(7.0F), CrossAlign(CrossAxisAlignment::Center)),
                    callbacks.on_open_tunnels
                        ? View(CompactToolButton(
                                   app::strings::session_manage_tunnels,
                                   callbacks.on_open_tunnels,
                                   IconGlyph::Network))
                        : View{},
                }.With(
                    Padding(EdgeInsets::All(12.0F)),
                    Spacing(8.0F),
                    CrossAlign(CrossAxisAlignment::Stretch),
                    CornerRadius(9.0F),
                    Background(colors.surface_container),
                    Border{pal.border_subtle, 1.0F}));
        }

        tab_body = ScrollPane(
            Column(std::move(cards))
                .With(Padding(EdgeInsets::All(10.0F)), Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)),
            520.0F)
            .With(Grow(1.0F));
    } else if (cur.active_tab == 1U) {
        std::vector<View> tun_items;
        if (!active_tab.tunnels) {
            tun_items.push_back(
                Text(app::strings::tunnel_empty)
                    .Style({fonts.Ui(12.0F), pal.text_muted})
                    .With(Padding(EdgeInsets::Symmetric(4.0F, 8.0F))));
        } else {
            const auto mgr = active_tab.tunnels;
            const auto active_list = mgr->ListActiveTunnels();
            std::vector<pssh::SshTunnelRule> rules =
                active_tab.ssh_config ? active_tab.ssh_config->tunnels : std::vector<pssh::SshTunnelRule>{};
            for (const auto& a : active_list) {
                if (std::ranges::none_of(rules, [&](const pssh::SshTunnelRule& r) { return r.id == a.id; })) {
                    rules.push_back(pssh::SshTunnelRule{
                        .id = a.id,
                        .kind = a.kind,
                        .listen_host = a.listen_host,
                        .listen_port = a.bound_port,
                        .target_host = a.target_host,
                        .target_port = a.target_port,
                    });
                }
            }
            if (rules.empty()) {
                tun_items.push_back(
                    Text(app::strings::tunnel_empty)
                        .Style({fonts.Ui(12.0F), pal.text_muted})
                        .With(Padding(EdgeInsets::Symmetric(4.0F, 8.0F))));
            }
            for (const auto& rule : rules) {
                const bool running = std::ranges::any_of(active_list, [&](const pssh::ActiveTunnelInfo& a) {
                    return a.id == rule.id;
                });
                tun_items.push_back(
                    Row {
                        StatusDot(running ? pal.success : pal.text_muted, 6.5F),
                        Text(FormatTunnelBrief(rule))
                            .Style({fonts.Mono(11.0F), colors.on_surface})
                            .LineLimit(1)
                            .With(Grow(1.0F)),
                        CompactToolButton(
                            running ? app::strings::tunnel_stop : app::strings::tunnel_start,
                            [mgr, tasks, toast, on_changed = callbacks.on_tunnels_changed, rule, running] {
                                tasks.Launch([mgr, toast, on_changed, rule, running]() -> Task<void> {
                                    if (running) {
                                        (void)co_await mgr->StopTunnelAsync(rule.id);
                                    } else {
                                        auto res = co_await mgr->StartTunnelAsync(rule);
                                        if (!res.Succeeded()) {
                                            toast.Show(StringVariant(res.Error().message));
                                        }
                                    }
                                    if (on_changed) on_changed();
                                });
                            },
                            std::nullopt,
                            running),
                    }.With(
                        Padding(EdgeInsets::Symmetric(10.0F, 8.0F)),
                        Spacing(7.0F),
                        CrossAlign(CrossAxisAlignment::Center),
                        CornerRadius(8.0F),
                        Background(colors.surface_container),
                        Border{pal.border_subtle, 1.0F})
                     .Key("stun:" + rule.id));
            }
            if (callbacks.on_open_tunnels) {
                tun_items.push_back(
                    ActionButton(app::strings::session_manage_tunnels, callbacks.on_open_tunnels, ActionTone::Secondary));
            }
        }
        tab_body = ScrollPane(
            Column(std::move(tun_items))
                .With(Padding(EdgeInsets::All(10.0F)), Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)),
            420.0F)
            .With(Grow(1.0F));
    } else {
        std::vector<View> host_items;
        const std::string q = cur.host_search.text;
        for (const auto& h : saved_hosts) {
            if (h.protocol != ps::SessionProtocol::Ssh && h.protocol != ps::SessionProtocol::Sftp) continue;
            if (!ps::HostMatchesFilter(h, q)) continue;
            std::optional<ps::TabId> open_id;
            for (const auto& t : all_tabs.tabs) {
                if ((!t.saved_host_id.empty() && t.saved_host_id == h.id) ||
                    (t.ssh_config.has_value() && t.ssh_config->host == h.host &&
                     t.ssh_config->port == h.port && t.ssh_config->username == h.username)) {
                    open_id = t.id;
                    break;
                }
            }
            const bool is_cur = open_id.has_value() && *open_id == active_tab.id;
            const std::string title = h.name.empty() ? h.host : h.name;
            const std::string sub = h.username + " · " + h.host + ":" + std::to_string(h.port);
            host_items.push_back(
                Row {
                    OsLogoIcon(h.os_kind, 16.0F),
                    Column {
                        Text(title)
                            .Style({fonts.Ui(12.0F).WithWeight(FontWeight::Medium), colors.on_surface})
                            .LineLimit(1),
                        Text(sub)
                            .Style({fonts.Mono(10.5F), pal.text_muted})
                            .LineLimit(1),
                    }.With(Grow(1.0F), Spacing(1.0F), CrossAlign(CrossAxisAlignment::Stretch)),
                    open_id.has_value() ? StatusDot(pal.success, 6.0F) : View{},
                }.With(
                    Padding(EdgeInsets::Symmetric(9.0F, 7.0F)),
                    Spacing(8.0F),
                    CrossAlign(CrossAxisAlignment::Center),
                    CornerRadius(7.0F),
                    Background(is_cur ? pal.accent_soft : colors.surface_container),
                    Border{is_cur ? pal.accent_border : pal.border_subtle, 1.0F},
                    Indication{
                        .geometry = IndicationGeometry{.clip_corner_radii = CornerRadii{7.0F}},
                        .hover = IndicationLayer{
                            .fill = SidebarTabAlpha(colors.on_surface, 0.05F),
                            .placement = IndicationPlacement::BehindContent,
                            .enter = TweenSpec{.duration = 0.12, .easing = Easing::EaseOut},
                            .exit = TweenSpec{.duration = 0.18, .easing = Easing::EaseOut},
                        },
                    })
                 .OnClick([callbacks, open_id, h, saved_hosts] {
                     if (open_id.has_value()) {
                         if (callbacks.on_activate_tab) callbacks.on_activate_tab(*open_id);
                     } else if (callbacks.on_connect_host) {
                         callbacks.on_connect_host(BuildConnectRequestFromSaved(h, QuickConnectForm{}, saved_hosts));
                     }
                 })
                 .Key("shost:" + h.id));
        }
        if (host_items.empty()) {
            host_items.push_back(
                Text(app::strings::empty_saved_hosts)
                    .Style({fonts.Ui(12.0F), pal.text_muted})
                    .With(Padding(EdgeInsets::Symmetric(4.0F, 8.0F))));
        }

        tab_body = Column {
            Row {
                GlyphIcon(IconGlyph::Search, 13.5F, pal.text_muted),
                TextField(cur.host_search)
                    .Placeholder(app::strings::field_search)
                    .Variant(TextFieldVariant::Standard)
                    .OnChanged([state](const TextEditingValue& v) {
                        state.Update([v](SessionSidebarState& s) { s.host_search = v; });
                    })
                    .With(Grow(1.0F)),
            }.With(
                Frame{.height = 30.0F},
                Padding(EdgeInsets::Symmetric(9.0F, 0.0F)),
                Spacing(6.0F),
                CrossAlign(CrossAxisAlignment::Center),
                CornerRadius(7.0F),
                Background(pal.input_bg),
                Border{pal.border_default, 1.0F}),
            ScrollPane(
                Column(std::move(host_items)).With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)),
                440.0F)
                .With(Grow(1.0F)),
        }.With(Grow(1.0F), Padding(EdgeInsets::All(10.0F)), Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));
    }

    const float indicator_pos = tab_indicator_pos.Get();
    const Color indicator_col = colors.primary;
    auto switch_sidebar_tab = [state](std::size_t idx) {
        if (state.Get().active_tab == idx) return;
        state.Update([idx](SessionSidebarState& s) { s.active_tab = idx; });
    };

    return Column {
        Stack {
            Row {
                SidebarTabButton(app::strings::session_tab_overview, cur.active_tab == 0U, [switch_sidebar_tab] {
                    switch_sidebar_tab(0U);
                }),
                SidebarTabButton(app::strings::session_tab_tunnels, cur.active_tab == 1U, [switch_sidebar_tab] {
                    switch_sidebar_tab(1U);
                }),
                SidebarTabButton(app::strings::session_tab_hosts, cur.active_tab == 2U, [switch_sidebar_tab] {
                    switch_sidebar_tab(2U);
                }),
            }.With(Frame{.height = 38.0F}),
            Canvas([indicator_pos, indicator_col](PaintContext& ctx, Size size) {
                if (size.width <= 0.0F || size.height <= 0.0F) return;
                constexpr float kTabCount = 3.0F;
                const float slot_w = size.width / kTabCount;
                const float inset = std::min(12.0F, slot_w * 0.16F);
                const float x = std::clamp(indicator_pos, 0.0F, 2.0F) * slot_w + inset;
                const float w = std::max(8.0F, slot_w - inset * 2.0F);
                ctx.DrawRect(Rect{x, size.height - 2.5F, w, 2.5F}, indicator_col, CornerRadii{1.25F});
            }),
        }.With(
            Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch),
            Frame{.height = 38.0F},
            Background(pal.panel_bg)),
        Divider(),
        std::move(tab_body),
    }.With(Grow(1.0F), CrossAlign(CrossAxisAlignment::Stretch), Background(pal.panel_bg));
}

} // namespace paniterm::ui
