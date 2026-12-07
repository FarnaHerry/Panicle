export module paniterm.ui.tabs;

import std;
import mcpplibs.os;
import huxerui;
import huxerui.terminal;
import app.resources;
import paniterm.workspace;
import paniterm.ui.icons;
import paniterm.ui.kit;
import paniterm.ui.palette;

using namespace huxerui;
namespace ht = huxerui::terminal;
namespace ps = paniterm::session;

namespace paniterm::ui {

export struct TabCallbacks {
    std::function<void()> on_new_shell;
    std::function<void()> on_add_session;
    std::function<void()> on_toggle_sftp;
    std::function<void()> on_open_keys;
    std::function<void(ps::TabId)> on_duplicate;
    std::function<void(ps::TabId)> on_reconnect;
    std::function<void(ps::TabId)> on_close;
    std::function<void(ps::TabId)> on_close_others;
    std::function<void(ps::TabId)> on_close_right;
};

IconGlyph KindGlyph(ps::SessionKind kind) noexcept {
    switch (kind) {
        case ps::SessionKind::Ssh: return IconGlyph::Connect;
        case ps::SessionKind::Sftp: return IconGlyph::Sftp;
        case ps::SessionKind::Serial: return IconGlyph::Serial;
        case ps::SessionKind::Telnet:
        case ps::SessionKind::RawTcp: return IconGlyph::Network;
        case ps::SessionKind::TlsTcp: return IconGlyph::Lock;
        case ps::SessionKind::UnixSocket: return IconGlyph::Socket;
        case ps::SessionKind::Container: return IconGlyph::Container;
        case ps::SessionKind::Wsl:
        case ps::SessionKind::LocalShell:
        case ps::SessionKind::Console: return IconGlyph::Terminal;
    }
    return IconGlyph::Terminal;
}

Color TabStatusColor(
    const ps::SessionTab& tab,
    const ColorScheme& colors,
    const PanitermPalette& pal,
    bool active) noexcept {
    if (!tab.error.empty()) return colors.error;
    if (tab.connecting) return pal.warning;
    if (tab.terminal) {
        const auto status = tab.terminal->Snapshot().status;
        if (status == ht::TerminalStatus::Failed) return colors.error;
        if (status == ht::TerminalStatus::Exited || status == ht::TerminalStatus::Closed) {
            return colors.on_surface_variant;
        }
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

    const bool primary = mcpplibs::os::is_macos
        ? (event.modifiers.meta && !event.modifiers.control)
        : (event.modifiers.control && !event.modifiers.meta);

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
    }

    if (primary && !event.modifiers.alt) {
        if (event.modifiers.shift && event.key == Key::T) {
            if (callbacks.on_new_shell) callbacks.on_new_shell();
            return true;
        }
        if (event.modifiers.shift && event.key == Key::N) {
            if (callbacks.on_add_session) callbacks.on_add_session();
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

    const bool jump_mod = mcpplibs::os::is_macos
        ? (event.modifiers.meta && !event.modifiers.control && !event.modifiers.alt && !event.modifiers.shift)
        : (event.modifiers.alt && !event.modifiers.control && !event.modifiers.meta && !event.modifiers.shift);
    if (jump_mod) {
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
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    const bool is_compact = UseViewportClass() == ViewportClass::Compact;
    const MenuHandle menu = UseMenu();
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
        const Color icon_color = TabStatusColor(tab, colors, pal, active);
        const Color label_color = !tab.error.empty()
            ? colors.error
            : (active ? colors.on_surface : colors.on_surface_variant);

        View item = Row {
            GlyphIcon(KindGlyph(tab.kind), 13.5F, icon_color),
            Text(tab.title)
                .Style({Font::System(12.5F).WithWeight(active ? FontWeight::Medium : FontWeight::Regular),
                        label_color})
                .LineLimit(1)
                .With(Frame{.max_width = is_compact ? 140.0F : 200.0F}),
            IconActionButton(
                IconGlyph::Close,
                app::strings::tab_close,
                [on_close = callbacks.on_close, tab_id] {
                    if (on_close) on_close(tab_id);
                },
                IconButtonSize::Compact),
        }
            .With(
                Frame{.min_height = 30.0F},
                Padding(EdgeInsets{.top = 3.0F, .right = 4.0F, .bottom = 3.0F, .left = 10.0F}),
                Spacing(7.0F),
                CrossAlign(CrossAxisAlignment::Center),
                CornerRadius(7.0F),
                Border{active ? pal.border_default : Color::Transparent(), active ? 1.0F : 0.0F},
                Background(active ? colors.surface_container_high : Color::Transparent()),
                Indication{
                    .geometry = IndicationGeometry{
                        .clip_corner_radii = CornerRadii{7.0F},
                    },
                    .hover = IndicationLayer{
                        .fill = active ? Color::Transparent() : colors.surface_container,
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
                            MenuItem(app::strings::tab_reconnect, [cb = callbacks.on_reconnect, tab_id] {
                                cb(tab_id);
                            }));
                    }
                    if (callbacks.on_duplicate) {
                        entries.emplace_back(
                            MenuItem(app::strings::tab_duplicate, [cb = callbacks.on_duplicate, tab_id] {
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
                        MenuItem(app::strings::tab_close, [cb = callbacks.on_close, tab_id] {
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

    return Row {
        HorizontalScrollPane(
            Row(std::move(tab_views))
                .With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center), Semantics{.role = SemanticRole::TabList}),
            320.0F)
            .With(Grow(1.0F), Frame{.height = 30.0F}),
        IconActionButton(
            IconGlyph::Add,
            app::strings::tab_new,
            [on_new_shell = callbacks.on_new_shell] {
                if (on_new_shell) on_new_shell();
            },
            IconButtonSize::Toolbar),
    }.With(
        Frame{.min_height = 38.0F},
        Padding(EdgeInsets::Symmetric(8.0F, 4.0F)),
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background(colors.surface));
}

} // namespace paniterm::ui
