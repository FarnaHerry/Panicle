export module paniterm.ui.tabs;

import std;
import huxerui;
import huxerui.terminal;
import app.resources;
import paniterm.workspace;

using namespace huxerui;
namespace ht = huxerui::terminal;
namespace ps = paniterm::session;

namespace paniterm::ui {

export struct TabCallbacks {
    std::function<void()> on_new_shell;
    std::function<void()> on_new_console;
    std::function<void()> on_add_session;
    std::function<void()> on_toggle_sidebar;
    std::function<void()> on_toggle_sftp;
    std::function<void()> on_open_keys;
    std::function<void(ps::TabId)> on_duplicate;
    std::function<void(ps::TabId)> on_reconnect;
    std::function<void(ps::TabId)> on_close;
    std::function<void(ps::TabId)> on_close_others;
    std::function<void(ps::TabId)> on_close_right;
};

Color WithAlpha(Color color, float alpha) {
    color.alpha = alpha;
    return color;
}

ImageVariant KindIcon(ps::SessionKind kind) {
    switch (kind) {
        case ps::SessionKind::Ssh: return app::images::icon_connect;
        case ps::SessionKind::Sftp: return app::images::icon_sftp;
        case ps::SessionKind::Serial: return app::images::icon_serial;
        case ps::SessionKind::Telnet:
        case ps::SessionKind::RawTcp: return app::images::icon_network;
        case ps::SessionKind::TlsTcp: return app::images::icon_lock;
        case ps::SessionKind::UnixSocket: return app::images::icon_socket;
        case ps::SessionKind::Container: return app::images::icon_container;
        case ps::SessionKind::Wsl:
        case ps::SessionKind::LocalShell: return app::images::icon_terminal;
        case ps::SessionKind::Console: return app::images::icon_console;
    }
    return app::images::icon_console;
}

Color TabStatusColor(const ps::SessionTab& tab, const ColorScheme& colors, bool active) {
    if (!tab.error.empty()) return colors.error;
    if (tab.connecting) return colors.on_tertiary_container;
    if (tab.terminal) {
        const auto status = tab.terminal->Snapshot().status;
        if (status == ht::TerminalStatus::Failed) return colors.error;
        if (status == ht::TerminalStatus::Open && active) return colors.primary;
    }
    return active ? colors.primary : colors.on_surface_variant;
}

bool CanReconnectTab(const ps::SessionTab& tab) {
    const bool has_target =
        ((tab.kind == ps::SessionKind::Ssh || tab.kind == ps::SessionKind::Sftp) && tab.ssh_config.has_value()) ||
        (tab.kind == ps::SessionKind::Serial && tab.serial_config.has_value()) ||
        ((tab.kind == ps::SessionKind::Telnet || tab.kind == ps::SessionKind::RawTcp ||
          tab.kind == ps::SessionKind::TlsTcp) &&
         tab.tcp_config.has_value()) ||
        (tab.kind == ps::SessionKind::UnixSocket && tab.unix_socket_config.has_value()) ||
        (tab.kind == ps::SessionKind::Container && tab.container_config.has_value()) ||
        (tab.kind == ps::SessionKind::Wsl && tab.wsl_config.has_value());
    if (!has_target || tab.connecting) {
        return false;
    }
    if (!tab.error.empty()) return true;
    if (!tab.terminal) return false;
    const auto status = tab.terminal->Snapshot().status;
    return status == ht::TerminalStatus::Exited ||
           status == ht::TerminalStatus::Closed ||
           status == ht::TerminalStatus::Failed;
}

export bool HandleTabKeyShortcut(
    const KeyEvent& event,
    State<ps::WorkspaceTabs> tabs,
    const TabCallbacks& callbacks) {
    if (event.type != KeyEventType::Down) return false;

    if (event.modifiers.control && !event.modifiers.alt && !event.modifiers.meta) {
        if (event.key == Key::Tab) {
            bool changed = false;
            tabs.Update([&changed, shift = event.modifiers.shift](ps::WorkspaceTabs& w) {
                changed = shift ? w.SelectPrevTab() : w.SelectNextTab();
            });
            return changed;
        }
        if (event.key == Key::PageDown && !event.modifiers.shift) {
            bool changed = false;
            tabs.Update([&changed](ps::WorkspaceTabs& w) { changed = w.SelectNextTab(); });
            return changed;
        }
        if (event.key == Key::PageUp && !event.modifiers.shift) {
            bool changed = false;
            tabs.Update([&changed](ps::WorkspaceTabs& w) { changed = w.SelectPrevTab(); });
            return changed;
        }
        if (event.modifiers.shift && event.key == Key::T) {
            if (callbacks.on_new_shell) callbacks.on_new_shell();
            return true;
        }
        if (event.modifiers.shift && event.key == Key::O) {
            if (callbacks.on_new_console) callbacks.on_new_console();
            return true;
        }
        if (event.modifiers.shift && event.key == Key::N) {
            if (callbacks.on_add_session) callbacks.on_add_session();
            return true;
        }
        if (event.modifiers.shift && event.key == Key::B) {
            if (callbacks.on_toggle_sidebar) callbacks.on_toggle_sidebar();
            return true;
        }
        if (event.modifiers.shift && event.key == Key::E) {
            if (callbacks.on_toggle_sftp) callbacks.on_toggle_sftp();
            return true;
        }
        if (event.modifiers.shift && event.key == Key::K) {
            if (callbacks.on_open_keys) callbacks.on_open_keys();
            return true;
        }
        if (event.modifiers.shift && event.key == Key::D) {
            if (const auto active = tabs.Get().active; active.has_value() && callbacks.on_duplicate) {
                callbacks.on_duplicate(*active);
                return true;
            }
        }
        if (event.modifiers.shift && event.key == Key::R) {
            const ps::WorkspaceTabs current = tabs.Get();
            if (const auto* tab = current.ActiveTab();
                tab != nullptr && CanReconnectTab(*tab) && callbacks.on_reconnect) {
                callbacks.on_reconnect(tab->id);
                return true;
            }
        }
        if (event.modifiers.shift && event.key == Key::W) {
            if (const auto active = tabs.Get().active; active.has_value() && callbacks.on_close) {
                callbacks.on_close(*active);
                return true;
            }
        }
        if (event.modifiers.shift && (event.key == Key::ArrowLeft || event.key == Key::ArrowRight)) {
            const int delta = event.key == Key::ArrowLeft ? -1 : 1;
            bool moved = false;
            tabs.Update([&moved, delta](ps::WorkspaceTabs& w) {
                if (w.active.has_value()) moved = w.MoveTab(*w.active, delta);
            });
            return moved;
        }
    }

    if (event.modifiers.alt && !event.modifiers.control && !event.modifiers.meta && !event.modifiers.shift) {
        std::optional<std::size_t> index;
        switch (event.key) {
            case Key::Digit1: index = 0; break;
            case Key::Digit2: index = 1; break;
            case Key::Digit3: index = 2; break;
            case Key::Digit4: index = 3; break;
            case Key::Digit5: index = 4; break;
            case Key::Digit6: index = 5; break;
            case Key::Digit7: index = 6; break;
            case Key::Digit8: index = 7; break;
            case Key::Digit9: index = 8; break;
            default: break;
        }
        if (index.has_value()) {
            bool changed = false;
            tabs.Update([&changed, idx = *index](ps::WorkspaceTabs& w) {
                changed = w.SelectTabByIndex(idx);
            });
            return changed;
        }
    }
    return false;
}

[[huxerui::composable]]
export View TabBar(State<ps::WorkspaceTabs> tabs, TabCallbacks callbacks) {
    const ThemeSpec& theme = UseTheme();
    const ColorScheme& colors = theme.colors;
    const bool is_compact = UseViewportClass() == ViewportClass::Compact;
    const MenuHandle menu = UseMenu();
    const ViewHandle add_anchor = UseViewHandle();
    const ps::WorkspaceTabs& current = tabs;
    const std::size_t count = current.tabs.size();

    std::vector<View> tab_views;
    tab_views.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const ps::SessionTab& tab = current.tabs[i];
        const bool active = current.active == tab.id;
        const bool can_move_left = i > 0;
        const bool can_move_right = (i + 1) < count;
        const bool has_others = count > 1;
        const bool can_reconnect = CanReconnectTab(tab);
        const ps::TabId tab_id = tab.id;
        const Color icon_color = TabStatusColor(tab, colors, active);
        const Color label_color = !tab.error.empty()
            ? colors.error
            : (active ? colors.on_surface : colors.on_surface_variant);

        View item = Row {
            Image(KindIcon(tab.kind))
                .Tint(icon_color)
                .With(Frame{.width = 14.0F, .height = 14.0F}),
            Text(tab.title)
                .Style({Font::System(12.5F).WithWeight(active ? FontWeight::Medium : FontWeight::Regular),
                        label_color})
                .LineLimit(1)
                .With(Frame{.max_width = is_compact ? 140.0F : 200.0F}),
            IconButton(app::images::icon_close, app::strings::tab_close)
                .With(Tooltip(app::strings::tab_close))
                .OnClick([on_close = callbacks.on_close, tab_id] {
                    if (on_close) on_close(tab_id);
                }),
        }
            .With(
                Frame{.min_height = 28.0F},
                Padding(EdgeInsets{.top = 3.0F, .right = 5.0F, .bottom = 3.0F, .left = 10.0F}),
                Spacing(6.0F),
                CrossAlign(CrossAxisAlignment::Center),
                CornerRadius(6.0F),
                Border{active ? WithAlpha(colors.outline, 0.36F) : Color::Transparent(), 1.0F},
                Background(active ? colors.surface : Color::Transparent()),
                Indication{
                    .geometry = IndicationGeometry{
                        .clip_corner_radii = CornerRadii{6.0F},
                    },
                    .hover = IndicationLayer{
                        .fill = active ? Color::Transparent() : colors.surface_container_high,
                        .placement = IndicationPlacement::BehindContent,
                    },
                    .press = IndicationLayer{
                        .fill = colors.surface_container_highest,
                        .placement = IndicationPlacement::BehindContent,
                    },
                },
                Semantics{.role = SemanticRole::Tab, .selected = active})
            .OnClick([tabs, tab_id] {
                tabs.Update([tab_id](ps::WorkspaceTabs& w) { w.active = tab_id; });
            })
            .On<ViewEvents::ContextMenuRequested>(
                [menu, tabs, callbacks, tab_id, can_move_left, can_move_right, has_others, can_reconnect](
                    Point pos) {
                    std::vector<MenuEntry> entries;
                    if (can_reconnect && callbacks.on_reconnect) {
                        entries.emplace_back(
                            MenuItem(app::images::icon_reconnect, app::strings::tab_reconnect, [cb = callbacks.on_reconnect, tab_id] {
                                cb(tab_id);
                            }));
                    }
                    if (callbacks.on_duplicate) {
                        entries.emplace_back(
                            MenuItem(app::images::icon_copy, app::strings::tab_duplicate, [cb = callbacks.on_duplicate, tab_id] {
                                cb(tab_id);
                            }));
                    }
                    entries.emplace_back(MenuSection{});
                    entries.emplace_back(
                        MenuItem(app::strings::tab_move_left, [tabs, tab_id] {
                            tabs.Update([tab_id](ps::WorkspaceTabs& w) { (void)w.MoveTab(tab_id, -1); });
                        }).Enabled(can_move_left));
                    entries.emplace_back(
                        MenuItem(app::strings::tab_move_right, [tabs, tab_id] {
                            tabs.Update([tab_id](ps::WorkspaceTabs& w) { (void)w.MoveTab(tab_id, 1); });
                        }).Enabled(can_move_right));
                    entries.emplace_back(MenuSection{});
                    entries.emplace_back(
                        MenuItem(app::images::icon_close, app::strings::tab_close, [cb = callbacks.on_close, tab_id] {
                            if (cb) cb(tab_id);
                        }));
                    entries.emplace_back(
                        MenuItem(app::strings::tab_close_others, [cb = callbacks.on_close_others, tab_id] {
                            if (cb) cb(tab_id);
                        }).Enabled(has_others));
                    entries.emplace_back(
                        MenuItem(app::strings::tab_close_right, [cb = callbacks.on_close_right, tab_id] {
                            if (cb) cb(tab_id);
                        }).Enabled(can_move_right));
                    menu.ShowAt(pos, std::move(entries));
                })
            .Key(tab_id);

        tab_views.push_back(std::move(item));
    }

    IconButtonStyle compact_icon = IconButtonStyle::Default();
    compact_icon.foreground = colors.on_surface_variant;
    compact_icon.disabled_foreground = WithAlpha(colors.on_surface_variant, 0.38F);
    compact_icon.icon_size = 14.0F;
    compact_icon.minimum_interactive_size = 24.0F;
    compact_icon.state_layer_size = 22.0F;
    compact_icon.corner_radius = 6.0F;

    Environment tab_env;
    tab_env.Set(compact_icon);

    return ProvideEnvironment(
        std::move(tab_env),
        Row {
            ScrollView(
                Row(std::move(tab_views))
                    .With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center), Semantics{.role = SemanticRole::TabList}))
                .ScrollAxis(Axis::Horizontal)
                .With(Grow(1.0F), ScrollBar{}),
            IconButton(app::images::icon_add, app::strings::tab_new)
                .With(add_anchor, Tooltip(app::strings::tab_new))
                .OnClick([menu, add_anchor, callbacks] {
                    std::vector<MenuEntry> entries;
                    if (callbacks.on_new_shell) {
                        entries.emplace_back(MenuItem(app::images::icon_terminal, app::strings::action_local_shell, callbacks.on_new_shell));
                    }
                    if (callbacks.on_new_console) {
                        entries.emplace_back(MenuItem(app::images::icon_console, app::strings::action_console, callbacks.on_new_console));
                    }
                    menu.Show(
                        add_anchor,
                        std::move(entries),
                        {.placement = {AnchorSide::Below, AnchorAlignment::End}});
                }),
        }.With(
            Padding(EdgeInsets::Symmetric(8.0F, 4.0F)),
            Spacing(6.0F),
            CrossAlign(CrossAxisAlignment::Center),
            Background(colors.surface_container)));
}

} // namespace paniterm::ui
