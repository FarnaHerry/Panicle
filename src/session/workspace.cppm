export module paniterm.workspace;

import std;
import huxerui.terminal;
import paniterm.ssh;
import paniterm.transport;

namespace paniterm::session {

export using TabId = std::uint64_t;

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
    std::optional<huxerui::terminal::TerminalSession> terminal;
    std::uint64_t terminal_revision = 0;
    std::shared_ptr<paniterm::ssh::SftpClient> sftp;
    std::shared_ptr<paniterm::ssh::SshTunnelManager> tunnels;
    std::function<void()> cancel_connect;
    std::string error;

    void AttachTerminal(huxerui::terminal::TerminalSession session) {
        terminal = std::move(session);
        ++terminal_revision;
    }
};

export struct RemovedTabEntry {
    TabId id = 0;
    std::function<void()> cancel_connect;
};

export struct RemovedSessions {
    std::vector<RemovedTabEntry> removed_tabs;
    std::vector<huxerui::terminal::TerminalSession> terminals;
    std::vector<std::shared_ptr<paniterm::ssh::SftpClient>> sftps;
    std::vector<std::shared_ptr<paniterm::ssh::SshTunnelManager>> tunnels;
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
        removed.removed_tabs.push_back(RemovedTabEntry{
            .id = it->id,
            .cancel_connect = std::move(it->cancel_connect),
        });
        if (it->terminal) removed.terminals.push_back(std::move(*it->terminal));
        if (it->sftp) removed.sftps.push_back(std::move(it->sftp));
        if (it->tunnels) removed.tunnels.push_back(std::move(it->tunnels));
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
                closed.removed_tabs.push_back(RemovedTabEntry{
                    .id = tab.id,
                    .cancel_connect = std::move(tab.cancel_connect),
                });
                if (tab.terminal) closed.terminals.push_back(std::move(*tab.terminal));
                if (tab.sftp) closed.sftps.push_back(std::move(tab.sftp));
                if (tab.tunnels) closed.tunnels.push_back(std::move(tab.tunnels));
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
            closed.removed_tabs.push_back(RemovedTabEntry{
                .id = tabs[i].id,
                .cancel_connect = std::move(tabs[i].cancel_connect),
            });
            if (tabs[i].terminal) closed.terminals.push_back(std::move(*tabs[i].terminal));
            if (tabs[i].sftp) closed.sftps.push_back(std::move(tabs[i].sftp));
            if (tabs[i].tunnels) closed.tunnels.push_back(std::move(tabs[i].tunnels));
        }
        tabs.erase(tabs.begin() + static_cast<std::ptrdiff_t>(*idx + 1), tabs.end());
        if (active_removed) {
            active = pivot_id;
        }
        return closed;
    }
};

} // namespace paniterm::session
