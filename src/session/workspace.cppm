export module paniterm.workspace;

import std;
import huxerui.terminal;
import paniterm.ssh;
import paniterm.transport;

namespace paniterm::session {

export using TabId = std::uint64_t;
export using PaneId = std::uint64_t;

export enum class SessionKind {
    Console,
    LocalShell,
    Ssh,
    Sftp,
    Serial,
    Telnet,
    RawTcp,
    TlsTcp,
    UnixSocket,
    Container,
    Wsl,
};

export struct SshSecretUsage {
    bool password = false;
    bool passphrase = false;
};

export struct RemovedTabEntry {
    TabId id = 0;
    std::function<void()> cancel_connect;
};

export struct RemovedSessions {
    std::vector<RemovedTabEntry> removed_tabs;
    std::vector<std::function<void()>> pane_cancels;
    std::vector<huxerui::terminal::TerminalSession> terminals;
    std::vector<std::shared_ptr<paniterm::ssh::SftpClient>> sftps;
    std::vector<std::shared_ptr<paniterm::ssh::SshTunnelManager>> tunnels;
    std::vector<std::shared_ptr<paniterm::ssh::SshSessionController>> controllers;
};

// 单个服务器或本地会话实例下的独立终端子页签状态
export struct TerminalPane {
    PaneId id = 0;
    std::string title;
    bool connecting = false;
    std::optional<huxerui::terminal::TerminalSession> terminal;
    std::uint64_t revision = 0;
    std::function<void()> cancel_connect;
    std::string error;

    void AttachTerminal(huxerui::terminal::TerminalSession session) {
        terminal = std::move(session);
        connecting = false;
        cancel_connect = {};
        error.clear();
        ++revision;
    }
};

export struct SessionTab {
    TabId id = 0;
    SessionKind kind = SessionKind::Console;
    std::string title;
    bool connecting = false;
    bool sftp_open = false;
    std::string saved_host_id;
    std::vector<std::string> ssh_jump_host_ids;
    std::string unresolved_jump_host_id;
    std::vector<SshSecretUsage> ssh_jump_secret_usage;
    bool ssh_used_password = false;
    bool ssh_used_passphrase = false;
    std::optional<paniterm::ssh::HostConfig> ssh_config;
    std::string default_remote_dir;
    std::optional<paniterm::transport::SerialConfig> serial_config;
    std::optional<paniterm::transport::TcpConfig> tcp_config;
    std::optional<paniterm::transport::UnixSocketConfig> unix_socket_config;
    std::optional<paniterm::transport::ContainerConfig> container_config;
    std::optional<paniterm::transport::WslConfig> wsl_config;
    std::vector<TerminalPane> panes;
    std::optional<PaneId> active_pane;
    PaneId next_pane_id = 1;
    std::uint64_t terminal_revision = 0;
    std::shared_ptr<paniterm::ssh::SftpClient> sftp;
    std::shared_ptr<paniterm::ssh::SshTunnelManager> tunnels;
    std::shared_ptr<paniterm::ssh::SshSessionController> ssh_controller;
    std::function<void()> cancel_connect;
    std::string error;
    std::string os_kind;
    std::string os_label;
    std::string kernel_version;
    std::string timezone;
    std::optional<double> uptime_seconds;
    std::string server_banner;
    std::string host_key_type;
    std::string host_key_fingerprint;
    std::string local_shell_path;
    std::optional<int> latency_ms;

    TerminalPane* FindPane(PaneId pane_id) {
        const auto it = std::ranges::find(panes, pane_id, &TerminalPane::id);
        return it == panes.end() ? nullptr : &*it;
    }

    const TerminalPane* FindPane(PaneId pane_id) const {
        const auto it = std::ranges::find(panes, pane_id, &TerminalPane::id);
        return it == panes.end() ? nullptr : &*it;
    }

    TerminalPane* ActivePane() {
        if (active_pane.has_value()) {
            if (auto* found = FindPane(*active_pane)) return found;
        }
        return panes.empty() ? nullptr : &panes.front();
    }

    const TerminalPane* ActivePane() const {
        if (active_pane.has_value()) {
            if (const auto* found = FindPane(*active_pane)) return found;
        }
        return panes.empty() ? nullptr : &panes.front();
    }

    const huxerui::terminal::TerminalSession* ActiveTerminal() const {
        const auto* pane = ActivePane();
        return (pane != nullptr && pane->terminal.has_value()) ? &*pane->terminal : nullptr;
    }

    PaneId AppendPane(std::string pane_title = {}, bool is_connecting = false) {
        const PaneId pane_id = next_pane_id++;
        panes.push_back(TerminalPane{
            .id = pane_id,
            .title = std::move(pane_title),
            .connecting = is_connecting,
        });
        active_pane = pane_id;
        return pane_id;
    }

    bool SelectPane(PaneId pane_id) {
        if (FindPane(pane_id) == nullptr) return false;
        active_pane = pane_id;
        return true;
    }

    std::optional<TerminalPane> RemovePane(PaneId pane_id) {
        const auto it = std::ranges::find(panes, pane_id, &TerminalPane::id);
        if (it == panes.end()) return std::nullopt;
        TerminalPane removed = std::move(*it);
        const auto next_it = panes.erase(it);
        if (active_pane == pane_id) {
            if (panes.empty()) {
                active_pane.reset();
            } else {
                active_pane = (next_it == panes.end()) ? panes.back().id : next_it->id;
            }
        }
        return removed;
    }

    bool CanOpenAdditionalPane() const noexcept {
        if (kind == SessionKind::Ssh) {
            return ssh_controller != nullptr && ssh_controller->IsSessionAlive();
        }
        if (kind == SessionKind::LocalShell || kind == SessionKind::Console ||
            kind == SessionKind::Container || kind == SessionKind::Wsl) {
            return !connecting;
        }
        return false;
    }

    void AttachTerminal(huxerui::terminal::TerminalSession session) {
        if (panes.empty()) {
            (void)AppendPane({}, false);
        }
        if (auto* pane = ActivePane()) {
            pane->AttachTerminal(std::move(session));
        }
        ++terminal_revision;
    }

    void CollectResources(RemovedSessions& out) {
        out.removed_tabs.push_back(RemovedTabEntry{
            .id = id,
            .cancel_connect = std::move(cancel_connect),
        });
        for (auto& pane : panes) {
            if (pane.cancel_connect) {
                out.pane_cancels.push_back(std::move(pane.cancel_connect));
            }
            if (pane.terminal) {
                out.terminals.push_back(std::move(*pane.terminal));
                pane.terminal.reset();
            }
        }
        panes.clear();
        active_pane.reset();
        if (sftp) out.sftps.push_back(std::move(sftp));
        if (tunnels) out.tunnels.push_back(std::move(tunnels));
        if (ssh_controller) out.controllers.push_back(std::move(ssh_controller));
    }
};

export struct WorkspaceTabs {
    std::vector<SessionTab> tabs;
    std::optional<TabId> active;
    TabId next_id = 1;

    TabId AppendTab(
        SessionKind kind,
        std::string title,
        bool connecting = false,
        std::optional<paniterm::ssh::HostConfig> ssh_config = std::nullopt,
        std::string default_remote_dir = {},
        std::optional<paniterm::transport::SerialConfig> serial_config = std::nullopt,
        std::optional<paniterm::transport::TcpConfig> tcp_config = std::nullopt,
        std::optional<paniterm::transport::UnixSocketConfig> unix_socket_config = std::nullopt,
        std::optional<paniterm::transport::ContainerConfig> container_config = std::nullopt,
        std::optional<paniterm::transport::WslConfig> wsl_config = std::nullopt) {
        const TabId id = next_id++;
        tabs.push_back(SessionTab{
            .id = id,
            .kind = kind,
            .title = std::move(title),
            .connecting = connecting,
            .ssh_config = std::move(ssh_config),
            .default_remote_dir = std::move(default_remote_dir),
            .serial_config = std::move(serial_config),
            .tcp_config = std::move(tcp_config),
            .unix_socket_config = std::move(unix_socket_config),
            .container_config = std::move(container_config),
            .wsl_config = std::move(wsl_config),
        });
        active = id;
        return id;
    }

    SessionTab* Find(TabId id) {
        const auto it = std::ranges::find(tabs, id, &SessionTab::id);
        return it == tabs.end() ? nullptr : &*it;
    }

    const SessionTab* Find(TabId id) const {
        const auto it = std::ranges::find(tabs, id, &SessionTab::id);
        return it == tabs.end() ? nullptr : &*it;
    }

    const SessionTab* ActiveTab() const {
        if (!active.has_value()) return nullptr;
        return Find(*active);
    }

    std::optional<std::size_t> IndexOf(TabId id) const {
        for (std::size_t i = 0; i < tabs.size(); ++i) {
            if (tabs[i].id == id) return i;
        }
        return std::nullopt;
    }

    bool SelectNextTab() {
        if (tabs.size() <= 1 || !active.has_value()) return false;
        const auto idx = IndexOf(*active);
        if (!idx.has_value()) return false;
        active = tabs[(*idx + 1) % tabs.size()].id;
        return true;
    }

    bool SelectPrevTab() {
        if (tabs.size() <= 1 || !active.has_value()) return false;
        const auto idx = IndexOf(*active);
        if (!idx.has_value()) return false;
        active = tabs[(*idx + tabs.size() - 1) % tabs.size()].id;
        return true;
    }

    bool SelectTabByIndex(std::size_t index) {
        if (index >= tabs.size()) return false;
        active = tabs[index].id;
        return true;
    }

    bool MoveTab(TabId id, int delta) {
        const auto idx = IndexOf(id);
        if (!idx.has_value() || delta == 0) return false;
        const std::ptrdiff_t target = static_cast<std::ptrdiff_t>(*idx) + delta;
        if (target < 0 || target >= static_cast<std::size_t>(tabs.size())) return false;
        std::swap(tabs[*idx], tabs[static_cast<std::size_t>(target)]);
        return true;
    }

    RemovedSessions RemoveTab(TabId id) {
        RemovedSessions removed;
        const auto it = std::ranges::find(tabs, id, &SessionTab::id);
        if (it == tabs.end()) return removed;
        it->CollectResources(removed);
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

    RemovedSessions RemoveOtherTabs(TabId keep_id) {
        RemovedSessions closed;
        if (!Find(keep_id)) return closed;
        std::vector<SessionTab> kept;
        for (auto& tab : tabs) {
            if (tab.id == keep_id) {
                kept.push_back(std::move(tab));
            } else {
                tab.CollectResources(closed);
            }
        }
        tabs = std::move(kept);
        active = keep_id;
        return closed;
    }

    RemovedSessions RemoveTabsToRight(TabId pivot_id) {
        RemovedSessions closed;
        const auto idx = IndexOf(pivot_id);
        if (!idx.has_value() || *idx + 1 >= tabs.size()) return closed;
        bool active_removed = false;
        for (std::size_t i = *idx + 1; i < tabs.size(); ++i) {
            if (active == tabs[i].id) active_removed = true;
            tabs[i].CollectResources(closed);
        }
        tabs.erase(tabs.begin() + static_cast<std::ptrdiff_t>(*idx + 1), tabs.end());
        if (active_removed) {
            active = pivot_id;
        }
        return closed;
    }
};

} // namespace paniterm::session
