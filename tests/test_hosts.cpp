import std;
import mcpplibs.mtest;
import paniterm.hosts;
import paniterm.log;
import paniterm.settings;
import paniterm.ssh;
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

    const ps::AppSettings custom{
        .theme = ps::ThemePreference::Dark,
        .language = "zh",
        .terminal_font_size = 16,
        .terminal_font_family = "JetBrainsMono Nerd Font Mono",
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
        .terminal_font_size = 4,
        .terminal_font_family = "  MesloLGS NF \n",
        .default_username = "",
        .default_port = 0,
        .connect_timeout_ms = 500,
        .default_sftp_dir = "",
        .log_max_file_mb = 500,
    });
    expect(clamped.language.empty());
    expect(eq(clamped.terminal_font_size, 10));
    expect(eq(clamped.terminal_font_family, std::string("MesloLGS NF")));
    expect(eq(clamped.default_username, std::string("root")));
    expect(eq(clamped.default_port, std::uint16_t{22}));
    expect(eq(clamped.connect_timeout_ms, 2000));
    expect(eq(clamped.default_sftp_dir, std::string(".")));
    expect(eq(clamped.log_max_file_mb, 100));

    expect(eq(ps::ResolveTerminalFontFamily("  Cascadia Code NF "), std::string("Cascadia Code NF")));
    expect(!ps::DiscoverTerminalFonts().empty());
#if defined(__linux__)
    expect(!ps::ResolveTerminalFontFamily("").empty());
#endif

    std::filesystem::remove_all(dir, ec);
}};
