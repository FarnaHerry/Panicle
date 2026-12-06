export module panicle.workspace;

import std;
import huxerui.terminal;

namespace panicle::session {

export using TabId = std::uint64_t;

export enum class SessionKind {
    Console,
    LocalShell,
    Ssh,
};

export struct SessionTab {
    TabId id = 0;
    SessionKind kind = SessionKind::Console;
    std::string title;
    bool connecting = false;
    std::optional<huxerui::terminal::TerminalSession> terminal;
    std::string error;
};

export struct WorkspaceTabs {
    std::vector<SessionTab> tabs;
    std::optional<TabId> active;
    TabId next_id = 1;

    TabId AppendTab(SessionKind kind, std::string title, bool connecting = false) {
        const TabId id = next_id++;
        tabs.push_back(SessionTab{
            .id = id,
            .kind = kind,
            .title = std::move(title),
            .connecting = connecting,
        });
        active = id;
        return id;
    }

    SessionTab* Find(TabId id) {
        const auto it = std::ranges::find(tabs, id, &SessionTab::id);
        return it == tabs.end() ? nullptr : &*it;
    }

    const SessionTab* ActiveTab() const {
        if (!active.has_value()) return nullptr;
        const auto it = std::ranges::find(tabs, *active, &SessionTab::id);
        return it == tabs.end() ? nullptr : &*it;
    }

    std::optional<huxerui::terminal::TerminalSession> RemoveTab(TabId id) {
        const auto it = std::ranges::find(tabs, id, &SessionTab::id);
        if (it == tabs.end()) return std::nullopt;
        auto removed = std::move(it->terminal);
        const auto next_it = tabs.erase(it);
        if (active == id) {
            if (tabs.empty()) {
                active.reset();
            } else {
                active = (next_it == tabs.end()) ? tabs.back().id : next_it->id;
            }
        }
        return removed;
    }
};

} // namespace panicle::session
