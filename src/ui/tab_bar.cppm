export module panicle.ui.tabs;

import std;
import huxerui;
import huxerui.terminal;
import app.resources;
import panicle.workspace;

using namespace huxerui;
namespace ht = huxerui::terminal;
namespace ps = panicle::session;

namespace panicle::ui {

export struct TabCallbacks {
    std::function<void()> on_new_shell;
    std::function<void()> on_new_console;
    std::function<void(ps::TabId)> on_duplicate;
    std::function<void(ps::TabId)> on_reconnect;
    std::function<void(ps::TabId)> on_close;
    std::function<void(ps::TabId)> on_close_others;
    std::function<void(ps::TabId)> on_close_right;
};

std::string_view KindBadge(ps::SessionKind kind) {
    switch (kind) {
        case ps::SessionKind::Ssh: return "SSH";
        case ps::SessionKind::LocalShell: return "SH";
        case ps::SessionKind::Console: return "CMD";
    }
    return {};
}

Color TabStatusColor(const ps::SessionTab& tab, const ColorScheme& colors) {
    if (!tab.error.empty()) return colors.error;
    if (tab.connecting) return colors.on_tertiary_container;
    if (tab.terminal) {
        const auto status = tab.terminal->Snapshot().status;
        if (status == ht::TerminalStatus::Open) return colors.primary;
        if (status == ht::TerminalStatus::Failed) return colors.error;
    }
    return colors.on_surface_variant;
}

bool CanReconnectTab(const ps::SessionTab& tab) {
    if (tab.kind != ps::SessionKind::Ssh || !tab.ssh_config.has_value() || tab.connecting) {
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
        if (event.modifiers.shift && event.key == Key::W) {
            if (const auto active = tabs.Get().active; active.has_value() && callbacks.on_close) {
                callbacks.on_close(*active);
                return true;
            }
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
        const Color dot_color = TabStatusColor(tab, colors);
        const std::string badge(KindBadge(tab.kind));

        View item = Row {
            Stack {}
                .With(Frame{.width = 8.0F, .height = 8.0F}, CornerRadius(4.0F), Background(dot_color)),
            Text(badge)
                .Style({Font::Monospace(11.0F).WithWeight(FontWeight::SemiBold), colors.on_surface_variant}),
            Button(tab.title)
                .With(Semantics{.role = SemanticRole::Tab, .selected = active})
                .OnClick([tabs, tab_id] {
                    tabs.Update([tab_id](ps::WorkspaceTabs& w) { w.active = tab_id; });
                }),
            Button("×")
                .With(Tooltip(app::strings::tab_close))
                .OnClick([on_close = callbacks.on_close, tab_id] {
                    if (on_close) on_close(tab_id);
                }),
        }
            .With(
                Padding(EdgeInsets::Symmetric(8.0F, 2.0F)),
                Spacing(6.0F),
                CrossAlign(CrossAxisAlignment::Center),
                CornerRadius(6.0F),
                Background(active ? colors.surface_container_highest : colors.surface_container_low))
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
        ScrollView(
            Row(std::move(tab_views))
                .With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center), Semantics{.role = SemanticRole::TabList}))
            .ScrollAxis(Axis::Horizontal)
            .With(Grow(1.0F), ScrollBar{}),
        Button("+")
            .With(add_anchor, Tooltip(app::strings::tab_new))
            .OnClick([menu, add_anchor, callbacks] {
                std::vector<MenuEntry> entries;
                if (callbacks.on_new_shell) {
                    entries.emplace_back(MenuItem(app::strings::action_local_shell, callbacks.on_new_shell));
                }
                if (callbacks.on_new_console) {
                    entries.emplace_back(MenuItem(app::strings::action_console, callbacks.on_new_console));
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
        Background(colors.surface_container));
}

} // namespace panicle::ui
