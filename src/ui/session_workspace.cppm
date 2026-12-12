export module paniterm.ui.session_workspace;

import std;
import huxerui;
import huxerui.terminal;
import app.resources;
import paniterm.hosts;
import paniterm.settings;
import paniterm.ssh;
import paniterm.transport;
import paniterm.workspace;
import paniterm.ui.connect_types;
import paniterm.ui.icons;
import paniterm.ui.kit;
import paniterm.ui.palette;
import paniterm.ui.session_sidebar;
import paniterm.ui.sftp;
import paniterm.ui.theme;

using namespace huxerui;
namespace ht = huxerui::terminal;
namespace ps = paniterm::session;
namespace pssh = paniterm::ssh;
namespace pt = paniterm::transport;

namespace paniterm::ui {

namespace {

StringVariant FormatTerminalStatus(const ht::TerminalSnapshot& snap) {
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

Color TerminalStatusColor(
    const ht::TerminalSnapshot& snap,
    const ColorScheme& colors,
    const PanitermPalette& pal) noexcept {
    if (snap.error || snap.status == ht::TerminalStatus::Failed) return colors.error;
    if (snap.status == ht::TerminalStatus::Open) return pal.success;
    if (snap.status == ht::TerminalStatus::Closing) return pal.warning;
    return colors.on_surface_variant;
}

std::string SessionBackendBadge(const ps::SessionTab& tab) {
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
    if (tab.ssh_config.has_value()) return "libssh2 " + pssh::Libssh2Version();
    return "Local PTY";
}

bool HasTabReconnectTarget(const ps::SessionTab& tab) noexcept {
    return tab.ssh_config.has_value() || tab.serial_config.has_value() ||
           tab.tcp_config.has_value() || tab.unix_socket_config.has_value() ||
           tab.container_config.has_value() || tab.wsl_config.has_value();
}

// 单个服务器连接实例内的终端子页签项：显示终端序号、异常/连接状态点及多页签关闭按钮
[[huxerui::composable]]
View TerminalPaneTab(
    StringVariant label,
    bool active,
    bool connecting,
    bool has_error,
    bool can_close,
    std::function<void()> on_select,
    std::function<void()> on_close) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const ColorScheme& colors = theme.colors;
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);

    const Color icon_col = has_error
        ? colors.error
        : (active ? colors.primary : pal.text_muted);
    const Color text_col = has_error
        ? colors.error
        : (active ? colors.on_surface : colors.on_surface_variant);

    return Row {
        GlyphIcon(IconGlyph::Terminal, 13.0F, icon_col),
        (connecting || has_error)
            ? StatusDot(has_error ? colors.error : pal.warning, 5.5F)
            : View{},
        Text(std::move(label))
            .Style({fonts.Ui(12.0F).WithWeight(active ? FontWeight::Medium : FontWeight::Regular), text_col})
            .LineLimit(1),
        (can_close && on_close)
            ? IconActionButton(
                  IconGlyph::Close,
                  app::strings::session_close_terminal,
                  std::move(on_close),
                  IconButtonSize::Compact)
            : View{},
    }
        .With(
            Frame{.height = 28.0F},
            Padding(EdgeInsets{
                .top = 0.0F,
                .right = (can_close && on_close) ? 3.0F : 9.0F,
                .bottom = 0.0F,
                .left = 9.0F,
            }),
            Spacing(6.0F),
            CrossAlign(CrossAxisAlignment::Center),
            CornerRadius(6.5F),
            Border{active ? pal.accent_border : Color::Transparent(), active ? 1.0F : 0.0F},
            Background(active ? pal.accent_soft : Color::Transparent()),
            Indication{
                .geometry = IndicationGeometry{.clip_corner_radii = CornerRadii{6.5F}},
                .hover = IndicationLayer{
                    .fill = active ? Color::Transparent() : colors.surface_container,
                    .placement = IndicationPlacement::BehindContent,
                    .enter = TweenSpec{.duration = 0.12, .easing = Easing::EaseOut},
                    .exit = TweenSpec{.duration = 0.18, .easing = Easing::EaseOut},
                },
                .press = IndicationLayer{
                    .fill = colors.surface_container_highest,
                    .placement = IndicationPlacement::BehindContent,
                    .enter = TweenSpec{.duration = 0.06, .easing = Easing::EaseOut},
                    .exit = TweenSpec{.duration = 0.14, .easing = Easing::EaseOut},
                },
            },
            Semantics{.role = SemanticRole::Tab, .selected = active})
        .OnClick(std::move(on_select));
}

std::int64_t NowSteadyMs() noexcept {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

// 终端视图容器：依赖 Lib-Terminal 内置 10px 紧凑内边距，内置 530ms 光标闪烁（输入/点击/滚动时保持常亮）与稳定焦点归还
[[huxerui::composable]]
View TerminalCanvasView(
    ht::TerminalSession session,
    ps::TabId tab_id,
    ps::PaneId pane_id,
    std::uint64_t revision,
    int terminal_font_size,
    bool cursor_blink) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    const ViewHandle focus = UseViewHandle();
    const TaskScope tasks = UseTaskScope();
    const State<bool> blink_visible = UseState(true);
    const State<std::shared_ptr<std::atomic<std::int64_t>>> last_activity_ms =
        UseState(std::make_shared<std::atomic<std::int64_t>>(NowSteadyMs()));

    Lifecycle([focus, tasks] {
        tasks.Launch([focus]() -> Task<void> {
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
    }, tab_id, pane_id, revision);

    Lifecycle([tasks, blink_visible, last_activity_ms, cursor_blink] {
        blink_visible = true;
        if (!cursor_blink) {
            return std::function<void()>([] {});
        }
        auto alive = std::make_shared<std::atomic<bool>>(true);
        const auto activity = last_activity_ms.Get();
        activity->store(NowSteadyMs(), std::memory_order_release);
        TaskHandle timer = tasks.Launch([alive, blink_visible, activity]() -> Task<void> {
            while (alive->load(std::memory_order_acquire)) {
                co_await Delay(std::chrono::milliseconds(530));
                if (!alive->load(std::memory_order_acquire)) co_return;
                const std::int64_t elapsed = NowSteadyMs() - activity->load(std::memory_order_acquire);
                if (elapsed < 500) {
                    if (!blink_visible.Get()) blink_visible = true;
                } else {
                    blink_visible = !blink_visible.Get();
                }
            }
        });
        return std::function<void()>([alive, timer]() mutable {
            alive->store(false, std::memory_order_release);
            timer.Cancel();
        });
    }, tab_id, pane_id, cursor_blink);

    auto mark_activity = [blink_visible, last_activity_ms] {
        last_activity_ms.Get()->store(NowSteadyMs(), std::memory_order_release);
        if (!blink_visible.Get()) blink_visible = true;
    };

    // 终端已通过活动光标指示键盘焦点，局部关闭 focus_ring 避免输入按键触发 focus_visible 时在外圈绘制蓝框
    // ProvideEnvironment 节点禁止直接挂载修饰符，Grow(1.0F) 由其唯一子节点透传给外层 Column
    ThemeSpec terminal_theme = theme;
    terminal_theme.interactions.focus_ring = FocusRing{Color::Transparent(), 0.0F, 0.0F};
    const std::string term_key = "pane:" + std::to_string(tab_id) + ":" + std::to_string(pane_id);
    const bool show_cursor = !cursor_blink || blink_visible.Get();

    return Column {
        ProvideEnvironment(
            std::move(terminal_theme),
            ht::Terminal(session, BuildPanitermTerminalStyle(theme, fonts, terminal_font_size, show_cursor))
                .Key(term_key)
                .With(Grow(1.0F), focus)),
    }
        .With(
            Grow(1.0F),
            CrossAlign(CrossAxisAlignment::Stretch),
            Background(pal.terminal_bg))
        .On<ViewEvents::KeyIntercept>([mark_activity](const KeyEvent& event) {
            if (event.type == KeyEventType::Down) mark_activity();
            return false;
        })
        .On<ViewEvents::ScrollInput>([mark_activity](const ScrollInputEvent&) {
            mark_activity();
            return false;
        })
        .On<ViewEvents::PointerIntercept>([focus, mark_activity](const PointerEvent& event) {
            if (event.type == PointerEventType::Down) {
                mark_activity();
                if (event.changed_button == PointerButton::Primary ||
                    event.device_kind == PointerDeviceKind::Touch) {
                    (void)focus.RequestFocus(false);
                }
            }
            return false;
        });
}

} // namespace

export struct SessionWorkspaceCallbacks {
    std::function<void()> on_open_tunnels;
    std::function<void()> on_tunnels_changed;
    std::function<void()> on_toggle_sftp;
    std::function<void()> on_close_sftp;
    std::function<void()> on_reconnect;
    std::function<void()> on_duplicate;
    std::function<void(ConnectRequest)> on_connect_host;
    std::function<void(ps::TabId)> on_activate_tab;
    std::function<void()> on_refresh_latency;
    std::function<void()> on_refresh_sysinfo;
    std::function<void()> on_new_pane;
    std::function<void(ps::PaneId)> on_select_pane;
    std::function<void(ps::PaneId)> on_close_pane;
};

// 会话工作区主体：左侧可折叠 264px 会话概览/端口转发/主机面板 + 右侧多终端子页签与垂直分割（终端 + 底部 SFTP） + 底部状态条
[[huxerui::composable]]
export View SessionWorkspaceView(
    const ps::SessionTab& tab,
    const std::vector<ps::SavedHost>& saved_hosts,
    const ps::WorkspaceTabs& all_tabs,
    const LatencyMap& latency,
    const ps::AppSettings& settings,
    State<bool> session_sidebar_open,
    SessionWorkspaceCallbacks callbacks) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const ColorScheme& colors = theme.colors;
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    const bool is_compact = UseViewportClass() == ViewportClass::Compact;
    const std::string tunnels_label_base = UseString(app::strings::action_tunnels);

    const State<std::vector<Frame>> sess_h_frames = UseState(std::vector<Frame>{
        {.width = 264.0F, .min_width = 212.0F, .max_width = 380.0F},
        {.min_width = 320.0F},
    });
    const State<std::vector<Grow>> sess_h_grows = UseState(std::vector<Grow>{Grow(0.0F), Grow(1.0F)});
    const State<std::vector<Frame>> sess_v_frames = UseState(std::vector<Frame>{
        {.min_height = 180.0F},
        {.height = 232.0F, .min_height = 140.0F, .max_height = 480.0F},
    });
    const State<std::vector<Grow>> sess_v_grows = UseState(std::vector<Grow>{Grow(1.0F), Grow(0.0F)});

    const bool is_sftp_only = tab.kind == ps::SessionKind::Sftp && tab.sftp != nullptr;
    const std::size_t active_tunnels = tab.tunnels ? tab.tunnels->ListActiveTunnels().size() : 0;
    const ps::TerminalPane* active_pane = tab.ActivePane();

    std::vector<View> pane_tab_views;
    if (!is_sftp_only) {
        if (!tab.panes.empty()) {
            const bool can_close_pane = tab.panes.size() > 1 && static_cast<bool>(callbacks.on_close_pane);
            pane_tab_views.reserve(tab.panes.size());
            for (const auto& pane : tab.panes) {
                const bool is_active_pane = active_pane != nullptr && active_pane->id == pane.id;
                const ps::PaneId pid = pane.id;
                StringVariant pane_label = pane.title.empty()
                    ? StringVariant::Format(app::strings::session_terminal_pane_fmt, std::to_string(pane.id))
                    : StringVariant(pane.title);
                pane_tab_views.push_back(
                    TerminalPaneTab(
                        std::move(pane_label),
                        is_active_pane,
                        pane.connecting,
                        !pane.error.empty(),
                        can_close_pane,
                        [on_select = callbacks.on_select_pane, pid] {
                            if (on_select) on_select(pid);
                        },
                        [on_close = callbacks.on_close_pane, pid] {
                            if (on_close) on_close(pid);
                        })
                        .Key("subpane:" + std::to_string(tab.id) + ":" + std::to_string(pane.id)));
            }
        } else {
            pane_tab_views.push_back(
                TerminalPaneTab(
                    StringVariant::Format(app::strings::session_terminal_pane_fmt, std::string("1")),
                    true,
                    tab.connecting,
                    !tab.error.empty(),
                    false,
                    [] {},
                    {})
                    .Key("subpane_placeholder:" + std::to_string(tab.id)));
        }
    }

    View pane_strip = !pane_tab_views.empty()
        ? HorizontalScrollPane(
              Row(std::move(pane_tab_views))
                  .With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center),
                        Semantics{.role = SemanticRole::TabList}),
              240.0F)
              .With(Grow(1.0F), Frame{.height = 28.0F})
        : Spacer().With(Grow(1.0F));

    View sub_bar = Row {
        IconActionButton(
            IconGlyph::SidebarToggle,
            app::strings::session_toggle_sidebar,
            [session_sidebar_open] { session_sidebar_open = !session_sidebar_open.Get(); },
            IconButtonSize::Compact,
            session_sidebar_open.Get()),
        std::move(pane_strip),
        (!is_sftp_only && tab.CanOpenAdditionalPane() && callbacks.on_new_pane)
            ? CompactToolButton(
                  app::strings::session_new_terminal,
                  callbacks.on_new_pane,
                  IconGlyph::Add)
            : View{},
        (tab.tunnels && !is_compact && callbacks.on_open_tunnels)
            ? CompactToolButton(
                  active_tunnels > 0
                      ? StringVariant(tunnels_label_base + " · " + std::to_string(active_tunnels))
                      : StringVariant(app::strings::action_tunnels),
                  callbacks.on_open_tunnels,
                  IconGlyph::Network,
                  active_tunnels > 0)
            : View{},
        (tab.sftp && !is_sftp_only && callbacks.on_toggle_sftp)
            ? CompactToolButton(
                  app::strings::session_sftp_files,
                  callbacks.on_toggle_sftp,
                  IconGlyph::Sftp,
                  tab.sftp_open)
            : View{},
        (!is_compact && HasTabReconnectTarget(tab) && callbacks.on_reconnect)
            ? CompactToolButton(app::strings::tab_reconnect, callbacks.on_reconnect, IconGlyph::Reconnect)
            : View{},
        (!is_compact && callbacks.on_duplicate)
            ? IconActionButton(
                  IconGlyph::Duplicate,
                  app::strings::tab_duplicate,
                  callbacks.on_duplicate,
                  IconButtonSize::Compact)
            : View{},
    }.With(
        Frame{.height = 38.0F},
        Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
        Spacing(7.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background(pal.panel_bg));

    View upper_content;
    if (is_sftp_only) {
        upper_content = SftpPanel(tab.id, tab.sftp, tab.default_remote_dir)
            .Key("sftp_full_" + std::to_string(tab.id))
            .With(Grow(1.0F));
    } else if (active_pane != nullptr && active_pane->terminal.has_value()) {
        upper_content = TerminalCanvasView(
            *active_pane->terminal,
            tab.id,
            active_pane->id,
            active_pane->revision,
            settings.terminal_font_size,
            settings.terminal_cursor_blink);
    } else {
        const bool pane_failed = active_pane != nullptr && !active_pane->error.empty();
        const bool pane_connecting = active_pane != nullptr && active_pane->connecting;
        const bool has_error = pane_failed || !tab.error.empty();
        const bool is_connecting = pane_connecting || tab.connecting;

        StringVariant fallback_text = app::strings::status_opening;
        if (pane_failed) {
            fallback_text = StringVariant(active_pane->error);
        } else if (!tab.error.empty()) {
            fallback_text = StringVariant(tab.error);
        } else if (pane_connecting) {
            fallback_text = StringVariant::Format(
                app::strings::status_connecting,
                tab.title + " · #" + std::to_string(active_pane->id));
        } else if (tab.connecting) {
            fallback_text = StringVariant::Format(app::strings::status_connecting, tab.title);
        }

        View action_btn;
        if (pane_failed && tab.panes.size() > 1 && callbacks.on_close_pane) {
            const ps::PaneId failed_pid = active_pane->id;
            action_btn = ActionButton(
                app::strings::session_close_terminal,
                [on_close = callbacks.on_close_pane, failed_pid] { on_close(failed_pid); },
                ActionTone::Secondary);
        } else if (!is_connecting && HasTabReconnectTarget(tab) && callbacks.on_reconnect) {
            action_btn = ActionButton(app::strings::tab_reconnect, callbacks.on_reconnect, ActionTone::Primary);
        }

        upper_content = Column {
            Row {
                GlyphIcon(
                    has_error ? IconGlyph::Shield : IconGlyph::Terminal,
                    22.0F,
                    has_error ? colors.error : colors.primary),
            }.With(
                Frame{.width = 46.0F, .height = 46.0F},
                MainAlign(MainAxisAlignment::Center),
                CrossAlign(CrossAxisAlignment::Center),
                CornerRadius(12.0F),
                Background(has_error ? pal.danger_container : pal.accent_soft)),
            Text(std::move(fallback_text))
                .Style({fonts.Ui(13.5F), has_error ? colors.error : colors.on_surface_variant})
                .Align(TextAlign::Center),
            std::move(action_btn),
        }.Key("terminal_fallback")
         .With(Grow(1.0F), Padding(24.0F), Spacing(14.0F),
               MainAlign(MainAxisAlignment::Center), CrossAlign(CrossAxisAlignment::Center),
               Background(pal.terminal_bg));
    }

    View terminal_stage = Column {
        std::move(sub_bar),
        Divider(),
        std::move(upper_content),
    }.With(Grow(1.0F), CrossAlign(CrossAxisAlignment::Stretch));

    // 保持垂直 SplitLayout 树结构与 terminal_stage Key 稳定，避免开关底部宽表 SFTP 触发 TerminalSession 重复挂载
    const std::vector<Frame> vf = sess_v_frames.Get();
    const std::vector<Grow> vg = sess_v_grows.Get();
    const bool show_bottom_sftp = !is_sftp_only && tab.sftp != nullptr && tab.sftp_open;
    std::vector<View> v_panes;
    if (show_bottom_sftp) {
        v_panes.push_back(std::move(terminal_stage).With(vf[0], vg[0]).Key("terminal_stage"));
        v_panes.push_back(
            SftpPanel(tab.id, tab.sftp, tab.default_remote_dir, callbacks.on_close_sftp)
                .With(vf[1], vg[1])
                .Key("bottom_sftp"));
    } else {
        v_panes.push_back(std::move(terminal_stage).With(Frame{.min_height = 0.0F}, Grow(1.0F)).Key("terminal_stage"));
    }

    View right_split = SplitLayout(std::move(v_panes))
        .Orientation(Axis::Vertical)
        .OnChanged([sess_v_frames, sess_v_grows, show_bottom_sftp](const std::vector<SplitChange>& changes) {
            if (!show_bottom_sftp) return;
            std::vector<Frame> nf = sess_v_frames.Get();
            std::vector<Grow> ng = sess_v_grows.Get();
            for (const auto& c : changes) {
                if (c.index < nf.size()) {
                    nf[c.index] = c.frame;
                    ng[c.index] = c.grow;
                }
            }
            sess_v_frames = std::move(nf);
            sess_v_grows = std::move(ng);
        })
        .With(Grow(1.0F));

    View left_session_panel = SessionSidebar(
        tab,
        saved_hosts,
        all_tabs,
        latency,
        SessionSidebarCallbacks{
            .on_open_tunnels = callbacks.on_open_tunnels,
            .on_tunnels_changed = callbacks.on_tunnels_changed,
            .on_connect_host = callbacks.on_connect_host,
            .on_activate_tab = callbacks.on_activate_tab,
            .on_refresh_latency = callbacks.on_refresh_latency,
            .on_refresh_sysinfo = callbacks.on_refresh_sysinfo,
        });

    View workspace_split;
    const std::vector<Frame> hf = sess_h_frames.Get();
    const std::vector<Grow> hg = sess_h_grows.Get();
    std::vector<View> h_panes;
    if (!is_compact && session_sidebar_open.Get()) {
        h_panes.push_back(std::move(left_session_panel).With(hf[0], hg[0]).Key("session_sidebar"));
        h_panes.push_back(std::move(right_split).With(hf[1], hg[1]).Key("session_right"));
        workspace_split = SplitLayout(std::move(h_panes))
            .OnChanged([sess_h_frames, sess_h_grows](const std::vector<SplitChange>& changes) {
                std::vector<Frame> nf = sess_h_frames.Get();
                std::vector<Grow> ng = sess_h_grows.Get();
                for (const auto& c : changes) {
                    if (c.index < nf.size()) {
                        nf[c.index] = c.frame;
                        ng[c.index] = c.grow;
                    }
                }
                sess_h_frames = std::move(nf);
                sess_h_grows = std::move(ng);
            })
            .With(Grow(1.0F));
    } else if (!is_compact) {
        h_panes.push_back(std::move(right_split).With(Frame{.min_width = 0.0F}, Grow(1.0F)).Key("session_right"));
        workspace_split = SplitLayout(std::move(h_panes)).With(Grow(1.0F));
    } else {
        h_panes.push_back(std::move(right_split).With(Frame{.min_width = 0.0F}, Grow(1.0F)).Key("session_right"));
        workspace_split = DrawerLayout(
            SplitLayout(std::move(h_panes)).With(Grow(1.0F)),
            StartDrawer(std::move(left_session_panel))
                .Open(session_sidebar_open.Get())
                .OnOpenChanged([session_sidebar_open](bool next) { session_sidebar_open = next; }))
            .With(Grow(1.0F));
    }

    Color dot_col = pal.success;
    StringVariant status_txt = app::strings::status_ready;
    std::string dims_txt;
    if (active_pane != nullptr && active_pane->terminal.has_value()) {
        const auto snap = active_pane->terminal->Snapshot();
        dot_col = TerminalStatusColor(snap, colors, pal);
        status_txt = FormatTerminalStatus(snap);
        dims_txt = std::to_string(snap.size.columns) + " \xC3\x97 " + std::to_string(snap.size.rows);
    } else if (active_pane != nullptr && !active_pane->error.empty()) {
        dot_col = colors.error;
        status_txt = StringVariant(active_pane->error);
    } else if (!tab.error.empty()) {
        dot_col = colors.error;
        status_txt = StringVariant(tab.error);
    } else if (tab.connecting || (active_pane != nullptr && active_pane->connecting)) {
        dot_col = pal.warning;
        status_txt = StringVariant::Format(app::strings::status_connecting, tab.title);
    }

    const std::optional<int> tab_rtt = tab.ssh_config.has_value()
        ? latency.Lookup(tab.ssh_config->host, tab.ssh_config->port)
        : std::nullopt;

    View status_bar = Row {
        StatusDot(dot_col, 6.5F),
        Text(std::move(status_txt))
            .Style({fonts.Ui(11.0F), pal.text_muted})
            .LineLimit(1)
            .With(Grow(1.0F)),
        (tab_rtt.has_value() && !is_compact) ? LatencyBadge(tab_rtt, false) : View{},
        is_compact
            ? View{}
            : View(Text(SessionBackendBadge(tab)).Style({fonts.Mono(11.0F), pal.text_muted})),
        !dims_txt.empty()
            ? View(Text(std::move(dims_txt)).Style({fonts.Mono(11.0F), pal.text_muted}))
            : View{},
    }.With(
        Frame{.height = 26.0F},
        Padding(EdgeInsets::Symmetric(12.0F, 0.0F)),
        Spacing(10.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background(pal.chrome_bg));

    return Column {
        std::move(workspace_split),
        Divider(),
        std::move(status_bar),
    }.With(Grow(1.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

} // namespace paniterm::ui
