import std;
import mcpplibs.mtest;
import paniterm.ssh;
import paniterm.transport;
import paniterm.workspace;

using namespace mcpplibs::mtest;
namespace ps = paniterm::session;
namespace pssh = paniterm::ssh;
namespace pt = paniterm::transport;

UTest workspace_tab_lifecycle{"WorkspaceTabs append, switch active, and remove correctly", [] {
    ps::WorkspaceTabs ws;
    const auto first = ws.AppendTab(ps::SessionKind::Console, "Console 1");
    const auto second = ws.AppendTab(
        ps::SessionKind::Ssh, "alice@host", true, pssh::HostConfig{.host = "host", .username = "alice"});
    expect(ws.active == second);
    expect(ws.ActiveTab() != nullptr);
    expect(eq(ws.ActiveTab()->title, std::string("alice@host")));
    expect(ws.ActiveTab()->ssh_config.has_value());

    (void)ws.RemoveTab(second);
    expect(ws.active == first);
    expect(eq(ws.tabs.size(), std::size_t{1}));

    (void)ws.RemoveTab(first);
    expect(!ws.active.has_value());
    expect(ws.tabs.empty());
}};

UTest workspace_tab_navigation_and_reorder{"WorkspaceTabs cycles, indexes, and moves tabs with bounds", [] {
    ps::WorkspaceTabs ws;
    const auto t1 = ws.AppendTab(ps::SessionKind::Console, "T1");
    const auto t2 = ws.AppendTab(ps::SessionKind::LocalShell, "T2");
    const auto t3 = ws.AppendTab(ps::SessionKind::Ssh, "T3");
    expect(ws.active == t3);

    expect(ws.SelectNextTab());
    expect(ws.active == t1);
    expect(ws.SelectPrevTab());
    expect(ws.active == t3);

    expect(ws.SelectTabByIndex(1));
    expect(ws.active == t2);
    expect(!ws.SelectTabByIndex(9));
    expect(ws.active == t2);

    expect(!ws.MoveTab(t1, -1));
    expect(!ws.MoveTab(t3, 1));
    expect(ws.MoveTab(t1, 1));
    expect(ws.IndexOf(t1) == std::size_t{1});
    expect(ws.IndexOf(t2) == std::size_t{0});
}};

UTest workspace_tab_bulk_close{"WorkspaceTabs closes other tabs and tabs to right cleanly", [] {
    ps::WorkspaceTabs ws;
    const auto t1 = ws.AppendTab(ps::SessionKind::Console, "T1");
    const auto t2 = ws.AppendTab(ps::SessionKind::LocalShell, "T2");
    const auto t3 = ws.AppendTab(ps::SessionKind::Ssh, "T3");
    const auto t4 = ws.AppendTab(ps::SessionKind::Ssh, "T4");
    expect(ws.active == t4);

    (void)ws.RemoveTabsToRight(t2);
    expect(eq(ws.tabs.size(), std::size_t{2}));
    expect(ws.active == t2);
    expect(ws.Find(t3) == nullptr);
    expect(ws.Find(t4) == nullptr);

    (void)ws.RemoveOtherTabs(t1);
    expect(eq(ws.tabs.size(), std::size_t{1}));
    expect(ws.active == t1);
    expect(ws.Find(t2) == nullptr);
}};

UTest workspace_serial_tab{"WorkspaceTabs tracks Serial session config cleanly", [] {
    ps::WorkspaceTabs ws;
    const auto sid = ws.AppendTab(
        ps::SessionKind::Serial,
        "/dev/ttyUSB0",
        true,
        std::nullopt,
        {},
        pt::SerialConfig{.port_name = "/dev/ttyUSB0", .baud_rate = 9600});
    expect(ws.ActiveTab() != nullptr);
    expect(ws.ActiveTab()->kind == ps::SessionKind::Serial);
    expect(ws.ActiveTab()->serial_config.has_value());
    expect(eq(ws.ActiveTab()->serial_config->baud_rate, std::uint32_t{9600}));
    (void)ws.RemoveTab(sid);
    expect(ws.tabs.empty());
}};

UTest workspace_tcp_tabs{"WorkspaceTabs tracks Telnet, RawTcp, and TlsTcp session configs", [] {
    ps::WorkspaceTabs ws;
    const auto tid = ws.AppendTab(
        ps::SessionKind::Telnet,
        "sw:23",
        true,
        std::nullopt,
        {},
        std::nullopt,
        pt::TcpConfig{.host = "sw", .port = 23, .mode = pt::TcpMode::Telnet});
    expect(ws.ActiveTab() != nullptr);
    expect(ws.ActiveTab()->kind == ps::SessionKind::Telnet);
    expect(ws.ActiveTab()->tcp_config.has_value());
    expect(eq(ws.ActiveTab()->tcp_config->port, std::uint16_t{23}));
    (void)ws.RemoveTab(tid);
    expect(ws.tabs.empty());
}};

UTest workspace_local_extensions{"WorkspaceTabs tracks UnixSocket, Container, and Wsl configs", [] {
    ps::WorkspaceTabs ws;
    const auto u_id = ws.AppendTab(
        ps::SessionKind::UnixSocket,
        "/tmp/demo.sock",
        true,
        std::nullopt,
        {},
        std::nullopt,
        std::nullopt,
        pt::UnixSocketConfig{.socket_path = "/tmp/demo.sock"});
    const auto c_id = ws.AppendTab(
        ps::SessionKind::Container,
        "redis",
        true,
        std::nullopt,
        {},
        std::nullopt,
        std::nullopt,
        std::nullopt,
        pt::ContainerConfig{.runtime = pt::ContainerRuntime::Docker, .container_name = "redis"});
    const auto w_id = ws.AppendTab(
        ps::SessionKind::Wsl,
        "WSL:Ubuntu",
        true,
        std::nullopt,
        {},
        std::nullopt,
        std::nullopt,
        std::nullopt,
        std::nullopt,
        pt::WslConfig{.distro = "Ubuntu", .login_account = "dev"});

    expect(ws.Find(u_id)->unix_socket_config.has_value());
    expect(ws.Find(c_id)->container_config.has_value());
    expect(ws.Find(w_id)->wsl_config.has_value());
    expect(eq(ws.ActiveTab()->id, w_id));

    const auto sftp_id = ws.AppendTab(
        ps::SessionKind::Sftp,
        "sftp@files",
        true,
        paniterm::ssh::HostConfig{.host = "files", .username = "sftp", .open_terminal_channel = false},
        "/var/data");
    expect(ws.Find(sftp_id)->kind == ps::SessionKind::Sftp);
    expect(ws.Find(sftp_id)->ssh_config.has_value());
    expect(!ws.Find(sftp_id)->ssh_config->open_terminal_channel);
    expect(eq(ws.ActiveTab()->id, sftp_id));
    expect(eq(ws.Find(w_id)->terminal_revision, std::uint64_t{0}));
}};

UTest workspace_cancel_hooks_on_removal{"WorkspaceTabs carries cancel callbacks and tab IDs in RemovedSessions", [] {
    ps::WorkspaceTabs ws;
    int cancelled = 0;
    const auto t1 = ws.AppendTab(ps::SessionKind::Ssh, "t1", true);
    const auto t2 = ws.AppendTab(ps::SessionKind::Ssh, "t2", true);
    const auto t3 = ws.AppendTab(ps::SessionKind::Ssh, "t3", true);
    ws.Find(t1)->cancel_connect = [&] { ++cancelled; };
    ws.Find(t2)->cancel_connect = [&] { ++cancelled; };
    ws.Find(t3)->cancel_connect = [&] { ++cancelled; };

    const auto r1 = ws.RemoveTab(t2);
    expect(eq(r1.removed_tabs.size(), std::size_t{1}));
    expect(eq(r1.removed_tabs[0].id, t2));
    if (r1.removed_tabs[0].cancel_connect) r1.removed_tabs[0].cancel_connect();
    expect(eq(cancelled, 1));

    const auto r2 = ws.RemoveOtherTabs(t1);
    expect(eq(r2.removed_tabs.size(), std::size_t{1}));
    expect(eq(r2.removed_tabs[0].id, t3));
    if (r2.removed_tabs[0].cancel_connect) r2.removed_tabs[0].cancel_connect();
    expect(eq(cancelled, 2));

    const auto t4 = ws.AppendTab(ps::SessionKind::Ssh, "t4", true);
    const auto t5 = ws.AppendTab(ps::SessionKind::Ssh, "t5", true);
    ws.Find(t4)->cancel_connect = [&] { ++cancelled; };
    ws.Find(t5)->cancel_connect = [&] { ++cancelled; };
    const auto r3 = ws.RemoveTabsToRight(t1);
    expect(eq(r3.removed_tabs.size(), std::size_t{2}));
    for (const auto& entry : r3.removed_tabs) {
        if (entry.cancel_connect) entry.cancel_connect();
    }
    expect(eq(cancelled, 4));
}};

UTest workspace_multi_pane_lifecycle{
    "SessionTab manages multiple terminal panes and collects pane cancel hooks on tab removal", [] {
        ps::WorkspaceTabs ws;
        const auto id = ws.AppendTab(ps::SessionKind::LocalShell, "fish", false);
        auto* tab = ws.Find(id);
        expect(tab != nullptr);
        expect(tab->CanOpenAdditionalPane());

        const auto p1 = tab->AppendPane({}, false);
        const auto p2 = tab->AppendPane({}, true);
        const auto p3 = tab->AppendPane("logs", true);
        expect(eq(tab->panes.size(), std::size_t{3}));
        expect(tab->ActivePane() != nullptr);
        expect(eq(tab->ActivePane()->id, p3));
        expect(eq(tab->ActivePane()->title, std::string("logs")));

        expect(tab->SelectPane(p1));
        expect(eq(tab->ActivePane()->id, p1));
        expect(!tab->SelectPane(999));

        int pane_cancelled = 0;
        tab->FindPane(p2)->cancel_connect = [&] { ++pane_cancelled; };
        tab->FindPane(p3)->cancel_connect = [&] { ++pane_cancelled; };

        auto removed_p2 = tab->RemovePane(p2);
        expect(removed_p2.has_value());
        expect(eq(removed_p2->id, p2));
        if (removed_p2->cancel_connect) removed_p2->cancel_connect();
        expect(eq(pane_cancelled, 1));
        expect(eq(tab->panes.size(), std::size_t{2}));
        expect(eq(tab->ActivePane()->id, p1));

        // 选中尾页签后移除它，应自动回退激活前一个子页签
        expect(tab->SelectPane(p3));
        const auto removed_tab = ws.RemoveTab(id);
        expect(eq(removed_tab.removed_tabs.size(), std::size_t{1}));
        expect(eq(removed_tab.pane_cancels.size(), std::size_t{1}));
        removed_tab.pane_cancels[0]();
        expect(eq(pane_cancelled, 2));

        // 独占 1:1 传输（串口）与未认证控制器 SSH 不允许直接新建子终端
        const auto serial_id = ws.AppendTab(ps::SessionKind::Serial, "/dev/ttyUSB0", false);
        expect(!ws.Find(serial_id)->CanOpenAdditionalPane());
        const auto ssh_id = ws.AppendTab(ps::SessionKind::Ssh, "prod", false);
        expect(!ws.Find(ssh_id)->CanOpenAdditionalPane());
    }};
