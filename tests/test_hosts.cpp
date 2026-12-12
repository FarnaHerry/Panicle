import std;
import mcpplibs.mtest;
import paniterm.hosts;
import paniterm.log;
import paniterm.settings;
import paniterm.ssh;
import paniterm.system_ssh;
import paniterm.transport;

using namespace mcpplibs::mtest;
namespace ps = paniterm::session;
namespace pssh = paniterm::ssh;
namespace pt = paniterm::transport;

UTest hosts_round_trip{"SavedHost round-trips via temp JSON file without storing secrets", [] {
    const auto dir = std::filesystem::temp_directory_path() / "paniterm_test_hosts";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    const auto file = dir / "hosts.json";

    const std::vector<ps::SavedHost> input{
        {
            .id = ps::MakeHostId("10.0.0.10", 2222, "deploy"),
            .name = "Prod Bastion",
            .group = "Production",
            .host = "10.0.0.10",
            .port = 2222,
            .username = "deploy",
            .auth = pssh::AuthMethod::PublicKey,
            .private_key_path = "/tmp/fake_key",
            .default_remote_dir = "/srv/app",
            .jump_host_id = "ops@edge:22",
            .tunnels = {
                {
                    .id = "tun_l1",
                    .kind = pssh::TunnelKind::LocalForward,
                    .listen_host = "127.0.0.1",
                    .listen_port = 18080,
                    .target_host = "10.0.0.20",
                    .target_port = 80,
                    .auto_start = true,
                },
                {
                    .id = "tun_d1",
                    .kind = pssh::TunnelKind::DynamicSocks5,
                    .listen_host = "127.0.0.1",
                    .listen_port = 11080,
                    .auto_start = false,
                },
            },
        },
        {
            .id = ps::MakeSftpHostId("files.internal", 22, "sftpuser"),
            .protocol = ps::SessionProtocol::Sftp,
            .name = "Artifact Drop",
            .group = "Production",
            .host = "files.internal",
            .port = 22,
            .username = "sftpuser",
            .auth = pssh::AuthMethod::PublicKey,
            .default_remote_dir = "/uploads",
        },
        {
            .id = ps::MakeSerialHostId("/dev/ttyUSB0"),
            .protocol = ps::SessionProtocol::Serial,
            .name = "Router Console",
            .group = "Lab",
            .serial_config = pt::SerialConfig{
                .port_name = "/dev/ttyUSB0",
                .baud_rate = 115200,
                .data_bits = 8,
                .parity = pt::SerialParity::Even,
                .stop_bits = pt::SerialStopBits::One,
                .flow_control = pt::SerialFlowControl::Hardware,
                .local_echo = true,
                .crlf = true,
            },
        },
        {
            .id = ps::MakeTcpHostId(ps::SessionProtocol::Telnet, "192.168.1.1", 2323),
            .protocol = ps::SessionProtocol::Telnet,
            .name = "Core Switch",
            .group = "Lab",
            .host = "192.168.1.1",
            .port = 2323,
            .tcp_config = pt::TcpConfig{
                .host = "192.168.1.1",
                .port = 2323,
                .mode = pt::TcpMode::Telnet,
                .local_echo = false,
                .crlf = true,
                .strict_tls = true,
            },
        },
        {
            .id = ps::MakeUnixSocketHostId("/run/demo.sock"),
            .protocol = ps::SessionProtocol::UnixSocket,
            .name = "Demo Daemon",
            .group = "Local",
            .unix_socket_config = pt::UnixSocketConfig{
                .socket_path = "/run/demo.sock",
                .local_echo = true,
                .crlf = false,
            },
        },
        {
            .id = ps::MakeContainerHostId(pt::ContainerRuntime::Podman, "web_app"),
            .protocol = ps::SessionProtocol::Container,
            .name = "Web Container",
            .group = "Local",
            .container_config = pt::ContainerConfig{
                .runtime = pt::ContainerRuntime::Podman,
                .container_name = "web_app",
                .shell = "/bin/bash",
            },
        },
        {
            .id = ps::MakeWslHostId("Ubuntu-24.04"),
            .protocol = ps::SessionProtocol::Wsl,
            .name = "Ubuntu WSL",
            .group = "Local",
            .wsl_config = pt::WslConfig{
                .distro = "Ubuntu-24.04",
                .login_account = "farna",
            },
        },
    };
    expect(ps::SaveHostsToFile(input, file));

    const auto loaded = ps::LoadSavedHosts(file);
    expect(eq(loaded.size(), std::size_t{7}));
    expect(loaded[0] == input[0]);
    expect(loaded[1] == input[1]);
    expect(loaded[2] == input[2]);
    expect(loaded[3] == input[3]);
    expect(loaded[4] == input[4]);
    expect(loaded[5] == input[5]);
    expect(loaded[6] == input[6]);
    expect(ps::HostMatchesFilter(loaded[1], "files.internal", "Production"));
    expect(ps::HostMatchesFilter(loaded[2], "ttyusb0", "Lab"));
    expect(ps::HostMatchesFilter(loaded[3], "2323", "Lab"));
    expect(ps::HostMatchesFilter(loaded[4], "demo.sock", "Local"));
    expect(ps::HostMatchesFilter(loaded[5], "podman", "Local"));
    expect(ps::HostMatchesFilter(loaded[6], "ubuntu", "Local"));

    std::ifstream in(file);
    const std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    expect(raw.find("password") == std::string::npos);
    expect(raw.find("passphrase") == std::string::npos);

    std::filesystem::remove_all(dir, ec);
}};

UTest system_ssh_discovery_and_trust{"DiscoverSystemSshHosts parses config, ProxyJump, and known_hosts safely", [] {
    const auto dir = std::filesystem::temp_directory_path() / "paniterm_test_system_ssh";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    const auto ssh_dir = dir / ".ssh";
    const auto conf_d = ssh_dir / "conf.d";
    std::filesystem::create_directories(conf_d, ec);

    {
        std::ofstream id_file(ssh_dir / "id_custom");
        id_file << "dummy-key";
    }
    {
        std::ofstream inc(conf_d / "prod.conf");
        inc << "Host prod-db\n"
            << "    HostName 10.20.0.8\n"
            << "    Port 2202\n"
            << "    ProxyJump bastion\n";
    }
    {
        std::ofstream cfg(ssh_dir / "config");
        cfg << "Include conf.d/*.conf\n\n"
            << "Host bastion\n"
            << "    HostName 203.0.113.10\n"
            << "    User ops\n"
            << "    Port 2222\n"
            << "    IdentityFile ~/.ssh/id_custom\n\n"
            << "Host web-* !web-skip\n"
            << "    User www\n\n"
            << "Host *\n"
            << "    User defaultuser\n";
    }
    {
        std::ofstream kh(ssh_dir / "known_hosts");
        kh << "[203.0.113.10]:2222 ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl\n"
           << "192.168.50.9 ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl\n"
           << "|1|c2FsdA==|aGFzaA== ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl\n";
    }

    const auto discovered = ps::DiscoverSystemSshHosts(ssh_dir, ssh_dir / "known_hosts", dir);
    expect(eq(discovered.hashed_known_hosts_count, std::size_t{1}));
    expect(eq(discovered.hosts.size(), std::size_t{3}));

    const ps::SystemSshHost* db = nullptr;
    const ps::SystemSshHost* bastion = nullptr;
    const ps::SystemSshHost* legacy = nullptr;
    for (const auto& item : discovered.hosts) {
        if (item.alias == "prod-db") db = &item;
        else if (item.alias == "bastion") bastion = &item;
        else if (item.host == "192.168.50.9") legacy = &item;
    }
    expect(db != nullptr && bastion != nullptr && legacy != nullptr);

    expect(db->from_config && !db->from_known_hosts && !db->trusted);
    expect(eq(db->host, std::string("10.20.0.8")));
    expect(eq(db->port, std::uint16_t{2202}));
    expect(eq(db->username, std::string("defaultuser")));
    expect(eq(db->proxy_jump, std::string("bastion")));
    expect(eq(db->jump_hops.size(), std::size_t{1}));
    expect(eq(db->jump_hops[0].host, std::string("203.0.113.10")));
    expect(eq(db->jump_hops[0].port, std::uint16_t{2222}));
    expect(eq(db->jump_hops[0].username, std::string("ops")));

    expect(bastion->from_config && bastion->from_known_hosts && bastion->trusted);
    expect(eq(bastion->username, std::string("ops")));
    expect(bastion->private_key_path.find("id_custom") != std::string::npos);
    expect(!bastion->sha256_fingerprint.empty());

    expect(!legacy->from_config && legacy->from_known_hosts && legacy->trusted);
    expect(eq(legacy->port, std::uint16_t{22}));

    expect(ps::SystemSshHostMatchesFilter(*db, "BASTION"));
    expect(!ps::SystemSshHostMatchesFilter(*legacy, "bastion"));

    expect(ps::RemoveTrustedSystemSshHost(*legacy, ssh_dir / "known_hosts"));
    const auto after_remove = ps::DiscoverSystemSshHosts(ssh_dir, ssh_dir / "known_hosts", dir);
    expect(eq(after_remove.hosts.size(), std::size_t{2}));
    expect(eq(after_remove.hashed_known_hosts_count, std::size_t{1}));

    std::filesystem::remove_all(dir, ec);
}};

UTest hosts_handles_missing_and_corrupt{"LoadSavedHosts handles missing and corrupt files safely", [] {
    const auto dir = std::filesystem::temp_directory_path() / "paniterm_test_hosts_bad";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);

    expect(ps::LoadSavedHosts(dir / "missing.json").empty());

    const auto bad = dir / "corrupt.json";
    {
        std::ofstream out(bad);
        out << "{ not valid json";
    }
    const auto missing_res = ps::LoadSavedHostsDetailed(dir / "missing.json");
    expect(missing_res.file_missing && !missing_res.parse_failed && missing_res.hosts.empty());

    const auto bad_res = ps::LoadSavedHostsDetailed(bad);
    expect(!bad_res.file_missing && bad_res.parse_failed && bad_res.hosts.empty());
    expect(ps::LoadSavedHosts(bad).empty());

    // Saving over corrupt hosts.json preserves a .corrupt backup and skips malformed protocol entries cleanly
    const std::string uid1 = ps::MakeUniqueHostId();
    const std::string uid2 = ps::MakeUniqueHostId();
    expect(!uid1.empty() && uid1 != uid2);

    const std::vector<ps::SavedHost> mixed{
        {.id = uid1, .protocol = ps::SessionProtocol::Serial, .name = "Missing Serial Config"},
        {.id = uid2, .protocol = ps::SessionProtocol::Ssh, .name = "Valid SSH", .host = "10.0.0.1", .username = "ops"},
    };
    expect(ps::SaveHostsToFile(mixed, bad));
    auto backup = bad;
    backup += ".corrupt";
    expect(std::filesystem::is_regular_file(backup, ec));
    const auto reloaded = ps::LoadSavedHosts(bad);
    expect(eq(reloaded.size(), std::size_t{1}));
    expect(eq(reloaded[0].id, uid2));

    std::filesystem::remove_all(dir, ec);
}};

UTest hosts_groups_filters_and_jump_chains{"Hosts group listing, search filtering, and jump chain resolution handle cycles", [] {
    const std::vector<ps::SavedHost> hosts{
        {.id = "j1", .name = "Edge", .group = "Bastions", .host = "edge.example", .username = "ops"},
        {.id = "j2", .name = "Core", .group = "Bastions", .host = "core.internal", .username = "ops", .jump_host_id = "j1"},
        {.id = "db", .name = "DB Node", .group = "Prod", .host = "db.internal", .username = "dba", .jump_host_id = "j2"},
        {.id = "loopA", .name = "A", .host = "a.internal", .username = "u", .jump_host_id = "loopB"},
        {.id = "loopB", .name = "B", .host = "b.internal", .username = "u", .jump_host_id = "loopA"},
    };

    const auto groups = ps::ListHostGroups(hosts);
    expect(eq(groups.size(), std::size_t{2}));
    expect(eq(groups[0], std::string("Bastions")));
    expect(eq(groups[1], std::string("Prod")));

    expect(ps::HostMatchesFilter(hosts[2], "DB.INT", "Prod"));
    expect(!ps::HostMatchesFilter(hosts[2], "DB.INT", "Bastions"));

    const auto chain = ps::ResolveJumpChain(hosts, hosts[2].jump_host_id, hosts[2].id);
    expect(chain.ok);
    expect(eq(chain.hops.size(), std::size_t{2}));
    expect(eq(chain.hops[0].id, std::string("j1")));
    expect(eq(chain.hops[1].id, std::string("j2")));

    const auto cycle = ps::ResolveJumpChain(hosts, "loopA", "loopB");
    expect(!cycle.ok);
    expect(!cycle.error.empty());
}};

UTest settings_round_trip{"AppSettings theme and language round-trip safely", [] {
    const auto dir = std::filesystem::temp_directory_path() / "paniterm_test_settings";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    const auto file = dir / "settings.json";

    expect(ps::LoadAppSettings(file) == ps::AppSettings{});
    expect(ps::AppSettings{}.terminal_cursor_style == ps::TerminalCursorStyle::Bar);
    expect(ps::AppSettings{}.terminal_cursor_blink);
    expect(eq(std::string(ps::TerminalCursorEscapeSequence(ps::TerminalCursorStyle::Bar)), std::string("\x1b[6 q")));
    expect(eq(std::string(ps::TerminalCursorEscapeSequence(ps::TerminalCursorStyle::Block)), std::string("\x1b[2 q")));
    expect(eq(std::string(ps::TerminalCursorEscapeSequence(ps::TerminalCursorStyle::Underline)), std::string("\x1b[4 q")));
    expect(ps::ParseTerminalCursorStyle("unknown") == ps::TerminalCursorStyle::Bar);

    const ps::AppSettings custom{
        .theme = ps::ThemePreference::Dark,
        .language = "zh",
        .ui_font_family = "Microsoft YaHei UI",
        .terminal_font_size = 16,
        .terminal_font_family = "JetBrainsMono Nerd Font Mono",
        .terminal_cursor_style = ps::TerminalCursorStyle::Underline,
        .terminal_cursor_blink = false,
        .default_username = "deploy",
        .default_port = 2222,
        .connect_timeout_ms = 15'000,
        .default_sftp_dir = "/srv",
        .close_to_tray = false,
        .log_level = paniterm::log::LogLevel::Debug,
        .log_max_file_mb = 20,
    };
    expect(ps::SaveAppSettings(custom, file));
    expect(ps::LoadAppSettings(file) == custom);

    const ps::AppSettings clamped = ps::NormalizeAppSettings(ps::AppSettings{
        .language = "fr",
        .ui_font_family = "  Noto Sans CJK SC \r\n",
        .terminal_font_size = 4,
        .terminal_font_family = "  MesloLGS NF \n",
        .default_username = "",
        .default_port = 0,
        .connect_timeout_ms = 500,
        .default_sftp_dir = "",
        .log_max_file_mb = 500,
    });
    expect(clamped.language.empty());
    expect(eq(clamped.ui_font_family, std::string("Noto Sans CJK SC")));
    expect(eq(clamped.terminal_font_size, 10));
    expect(eq(clamped.terminal_font_family, std::string("MesloLGS NF")));
    expect(eq(clamped.default_username, std::string("root")));
    expect(eq(clamped.default_port, std::uint16_t{22}));
    expect(eq(clamped.connect_timeout_ms, 2000));
    expect(eq(clamped.default_sftp_dir, std::string(".")));
    expect(eq(clamped.log_max_file_mb, 100));

    expect(eq(ps::ResolveUiFontFamily("  Microsoft YaHei UI "), std::string("Microsoft YaHei UI")));
    expect(eq(ps::ResolveTerminalFontFamily("  Cascadia Code NF "), std::string("Cascadia Code NF")));
    expect(!ps::DiscoverTerminalFonts().empty());
#if defined(__linux__)
    const std::string auto_mono = ps::ResolveTerminalFontFamily("");
    expect(!auto_mono.empty());
    expect(auto_mono.find(',') == std::string::npos);
#endif

    std::filesystem::remove_all(dir, ec);
}};

UTest hosts_os_detection_and_metadata{"OS banner detection and SavedHost OS/recent metadata round-trip cleanly", [] {
    expect(eq(ps::NormalizeOsKind("Debian 12"), std::string("debian")));
    expect(eq(ps::NormalizeOsKind("Ubuntu 24.04"), std::string("ubuntu")));
    expect(eq(ps::NormalizeOsKind("Rocky Linux 9"), std::string("rocky")));
    expect(eq(ps::NormalizeOsKind("CentOS 7"), std::string("centos")));
    expect(eq(ps::NormalizeOsKind("Alpine 3.20"), std::string("alpine")));
    expect(eq(ps::NormalizeOsKind("Arch Linux"), std::string("arch")));
    expect(eq(ps::NormalizeOsKind("FreeBSD"), std::string("linux")));
    expect(ps::NormalizeOsKind("").empty());

    const auto deb = ps::DetectOsFromSshBanner("SSH-2.0-OpenSSH_9.2p1 Debian-2+deb12u3");
    expect(eq(deb.kind, std::string("debian")));
    expect(eq(deb.label, std::string("Debian 12")));

    const auto ubu = ps::DetectOsFromSshBanner("SSH-2.0-OpenSSH_9.6p1 Ubuntu-3ubuntu13.5");
    expect(eq(ubu.kind, std::string("ubuntu")));
    expect(eq(ubu.label, std::string("Ubuntu 24.04")));

    const auto generic = ps::DetectOsFromSshBanner("SSH-2.0-OpenSSH_9.8");
    expect(eq(generic.kind, std::string("linux")));
    expect(eq(generic.label, std::string("Linux")));
    expect(ps::DetectOsFromSshBanner("").kind.empty());

    const auto dir = std::filesystem::temp_directory_path() / "paniterm_test_hosts_os";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    const auto file = dir / "hosts.json";

    const std::vector<ps::SavedHost> input{{
        .id = "os-node-1",
        .name = "Edge Debian",
        .group = "Prod",
        .host = "10.1.2.3",
        .port = 22,
        .username = "ops",
        .os_kind = "debian",
        .os_label = "Debian 12",
        .last_connected_ms = 1797000000123LL,
    }};
    expect(ps::SaveHostsToFile(input, file));
    const auto loaded = ps::LoadSavedHosts(file);
    expect(eq(loaded.size(), std::size_t{1}));
    expect(loaded[0] == input[0]);
    expect(ps::HostMatchesFilter(loaded[0], "debian 12"));

    std::filesystem::remove_all(dir, ec);
}};
