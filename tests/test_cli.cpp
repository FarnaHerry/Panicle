#if !defined(_WIN32)
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

#include "credential_store_fixture.hpp"

import std;
import asio;
import nlohmann.json;
import mcpplibs.os;
import mcpplibs.mtest;
import paniterm.cli;
import paniterm.credentials;
import paniterm.settings;
import paniterm.hosts;
import paniterm.ssh;
import paniterm.transport;

using namespace mcpplibs::mtest;
namespace pcli = paniterm::cli;
namespace ps = paniterm::session;
namespace pssh = paniterm::ssh;
namespace pt = paniterm::transport;

namespace {

struct CapturedCliResult {
    int exit_code = -1;
    std::string out;
    std::string err;
};

CapturedCliResult RunCapturedCli(std::initializer_list<std::string_view> argv) {
    CapturedCliResult res;
    std::vector<std::string_view> args(argv.begin(), argv.end());
    res.exit_code = pcli::RunCliArgs(
        args,
        {
            .write_out = [&res](std::string_view s) { res.out.append(s); },
            .write_err = [&res](std::string_view s) { res.err.append(s); },
        });
    return res;
}

} // namespace

UTest cli_help_and_version{"CLI help, schema JSON, version, and unknown command handling", [] {
    const auto help_json = RunCapturedCli({"--help", "--json"});
    expect(eq(help_json.exit_code, 0));
    const auto hdoc = nlohmann::json::parse(help_json.out, nullptr, false);
    expect(hdoc.is_object());
    expect(hdoc.value("ok", false));
    expect(eq(hdoc.value("name", std::string{}), std::string("paniterm")));
    expect(hdoc.contains("commands") && hdoc["commands"].is_array());

    const auto ver = RunCapturedCli({"version", "--json"});
    expect(eq(ver.exit_code, 0));
    const auto vdoc = nlohmann::json::parse(ver.out, nullptr, false);
    expect(vdoc.is_object() && vdoc.value("ok", false));
    expect(!vdoc.value("version", std::string{}).empty());
    expect(!vdoc.value("libssh2_version", std::string{}).empty());

    const auto bad = RunCapturedCli({"nonexistent-cmd", "--json"});
    expect(bad.exit_code != 0);
    const auto bdoc = nlohmann::json::parse(bad.out, nullptr, false);
    expect(bdoc.is_object() && !bdoc.value("ok", true));
    expect(eq(bdoc.value("code", std::string{}), std::string("unknown_command")));
}};

UTest cli_parsers{"ParseTargetSpec, ParseForwardSpec, and hex payload codecs work cleanly", [] {
    const auto s1 = pcli::ParseTargetSpec("deploy@10.0.0.5:2222");
    expect(s1.scheme == pcli::TargetScheme::Ssh);
    expect(eq(s1.user, std::string("deploy")));
    expect(eq(s1.host, std::string("10.0.0.5")));
    expect(eq(s1.port, std::uint16_t{2222}));

    const auto s2 = pcli::ParseTargetSpec("tcp://127.0.0.1:9100");
    expect(s2.scheme == pcli::TargetScheme::RawTcp);
    expect(eq(s2.host, std::string("127.0.0.1")));
    expect(eq(s2.port, std::uint16_t{9100}));

    const auto s3 = pcli::ParseTargetSpec("unix:///tmp/demo.sock");
    expect(s3.scheme == pcli::TargetScheme::UnixSocket);
    expect(eq(s3.path, std::string("/tmp/demo.sock")));

    const auto s4 = pcli::ParseTargetSpec("serial:///dev/ttyUSB0?baud=9600");
    expect(s4.scheme == pcli::TargetScheme::Serial);
    expect(eq(s4.path, std::string("/dev/ttyUSB0")));
    expect(eq(s4.baud_rate, std::uint32_t{9600}));

    const auto f1 = pcli::ParseForwardSpec("8080:127.0.0.1:80", pssh::TunnelKind::LocalForward);
    expect(f1.ok);
    expect(eq(f1.listen_host, std::string("127.0.0.1")));
    expect(eq(f1.listen_port, std::uint16_t{8080}));
    expect(eq(f1.target_host, std::string("127.0.0.1")));
    expect(eq(f1.target_port, std::uint16_t{80}));

    const auto f2 = pcli::ParseForwardSpec("[::1]:9000:[::1]:3000", pssh::TunnelKind::LocalForward);
    expect(f2.ok);
    expect(eq(f2.listen_host, std::string("::1")));
    expect(eq(f2.target_host, std::string("::1")));
    expect(eq(f2.target_port, std::uint16_t{3000}));

    const auto f3 = pcli::ParseForwardSpec("0.0.0.0:1080", pssh::TunnelKind::DynamicSocks5);
    expect(f3.ok && f3.kind == pssh::TunnelKind::DynamicSocks5);
    expect(eq(f3.listen_host, std::string("0.0.0.0")));
    expect(eq(f3.listen_port, std::uint16_t{1080}));

    expect(!pcli::ParseForwardSpec("broken", pssh::TunnelKind::LocalForward).ok);

    const auto hex_bytes = pcli::DecodePayloadBytes("48 69 0a", true);
    expect(hex_bytes.has_value());
    expect(eq(pcli::EncodeHexLower(*hex_bytes), std::string("48690a")));
    expect(!pcli::DecodePayloadBytes("48a", true).has_value());
}};

UTest cli_saved_credentials{"SSH resolution loads the selected store and applies per-field environment overrides", [] {
    paniterm::test::CredentialStoreFixture store;
    const auto hosts = store.dir / "hosts.json";
    const auto credentials = ps::CredentialsPathForHostsFile(hosts);
    const ps::SavedHost hop{.id = "jump", .name = "Jump", .host = "jump.test", .username = "ops"};
    const ps::SavedHost target{.id = ps::MakeUniqueHostId(), .protocol = ps::SessionProtocol::Sftp, .name = "ops@files.test",
                               .host = "files.test", .port = 2222, .username = "ops",
                               .private_key_path = "saved-key", .jump_host_id = hop.id};
    expect(ps::SaveHostsToFile({hop, target}, hosts));
    expect(ps::SaveHostSecret(ps::TargetForHost(hop), {"jump password", "jump passphrase"}, credentials));
    expect(ps::SaveHostSecret(ps::TargetForHost(target), {"target password", "target passphrase"}, credentials));

    pcli::CommonSshFlags flags{.hosts_file = hosts};
    const auto saved = pcli::ResolveSshConfig(target.name, flags, {});
    expect(saved.ok && saved.config.port == 2222);
    expect(saved.config.password == "target password" && saved.config.passphrase == "target passphrase");
    expect(saved.config.jump_hosts.at(0).password == "jump password");
    expect(saved.config.jump_hosts.at(0).passphrase == "jump passphrase");

    flags.user = "other";
    auto changed = pcli::ResolveSshConfig(target.name, flags, {});
    expect(changed.ok && changed.config.password.empty() && changed.config.passphrase.empty());
    expect(changed.config.jump_hosts.at(0).password == "jump password");
    flags.user.reset();
    flags.port = 22;
    changed = pcli::ResolveSshConfig(target.name, flags, {});
    expect(changed.ok && changed.config.password.empty() && changed.config.passphrase.empty());
    flags.port.reset();
    flags.key_path = "different-key";
    changed = pcli::ResolveSshConfig(target.name, flags, {});
    expect(changed.ok && changed.config.password == "target password" && changed.config.passphrase.empty());
    flags.key_path.reset();
    const auto direct = pcli::ResolveSshConfig("ssh://ops@files.test", flags, {});
    expect(direct.ok && direct.config.port == 22 && direct.config.password.empty());

    // PATH 在运行测试的子进程中已存在，验证覆盖顺序无需修改进程环境
    const auto value = pcli::ReadEnvVar("PATH").value();
    flags.password_env = "PATH";
    const auto mixed = pcli::ResolveSshConfig(target.id, flags, {});
    expect(mixed.ok && mixed.config.password == value && mixed.config.passphrase == "target passphrase");
    flags.passphrase_env = "PATH";
    const auto both = pcli::ResolveSshConfig(target.id, flags, {});
    expect(both.ok && both.config.password == value && both.config.passphrase == value);
    expect(both.config.jump_hosts.at(0).passphrase == "jump passphrase");

    const auto file_arg = mcpplibs::os::fs::utf8(hosts);
    const auto listed = RunCapturedCli({"host", "list", "--hosts-file", file_arg, "--json"});
    expect(eq(listed.exit_code, 0));
    expect(listed.out.find("password") == std::string::npos && listed.out.find("passphrase") == std::string::npos);
    expect(listed.err.empty());
    const auto removed = RunCapturedCli({"host", "remove", target.id, "--hosts-file", file_arg, "--json"});
    expect(eq(removed.exit_code, 0));
    expect(!ps::LoadHostSecret(ps::TargetForHost(target), credentials));
    expect(ps::LoadHostSecret(ps::TargetForHost(hop), credentials).has_value());
}};

UTest cli_host_and_discover{"CLI host list/show/remove and discover work against isolated temp files", [] {
    const auto dir = std::filesystem::temp_directory_path() / "paniterm_test_cli_hosts";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    const auto hosts_file = dir / "hosts.json";
    const std::string hosts_utf8 = mcpplibs::os::fs::utf8(hosts_file);

    const std::vector<ps::SavedHost> sample{
        {
            .id = ps::MakeHostId("10.0.0.8", 22, "ops"),
            .name = "Staging Box",
            .group = "Staging",
            .host = "10.0.0.8",
            .port = 22,
            .username = "ops",
        },
        {
            .id = ps::MakeTcpHostId(ps::SessionProtocol::RawTcp, "127.0.0.1", 9000),
            .protocol = ps::SessionProtocol::RawTcp,
            .name = "Mock Metric",
            .group = "Local",
            .host = "127.0.0.1",
            .port = 9000,
            .tcp_config = pt::TcpConfig{.host = "127.0.0.1", .port = 9000, .mode = pt::TcpMode::Raw},
        },
    };
    expect(ps::SaveHostsToFile(sample, hosts_file));

    const auto listed = RunCapturedCli({"host", "list", "--hosts-file", hosts_utf8, "--group", "Staging", "--json"});
    expect(eq(listed.exit_code, 0));
    const auto ldoc = nlohmann::json::parse(listed.out, nullptr, false);
    expect(ldoc.value("ok", false));
    expect(eq(ldoc["hosts"].size(), std::size_t{1}));
    expect(eq(ldoc["hosts"][0]["name"].get<std::string>(), std::string("Staging Box")));

    const auto shown = RunCapturedCli({"host", "show", "Mock Metric", "--hosts-file", hosts_utf8, "--json"});
    expect(eq(shown.exit_code, 0));
    const auto sdoc = nlohmann::json::parse(shown.out, nullptr, false);
    expect(eq(sdoc["host"]["protocol"].get<std::string>(), std::string("tcp")));

    const auto removed = RunCapturedCli({"host", "remove", "Staging Box", "--hosts-file", hosts_utf8, "--json"});
    expect(eq(removed.exit_code, 0));
    expect(eq(ps::LoadSavedHosts(hosts_file).size(), std::size_t{1}));

    const auto disc = RunCapturedCli({"discover", "serial", "--json"});
    expect(eq(disc.exit_code, 0));
    const auto ddoc = nlohmann::json::parse(disc.out, nullptr, false);
    expect(ddoc.value("ok", false) && ddoc.contains("ports"));

    std::filesystem::remove_all(dir, ec);
}};

UTest cli_send_loopback{"CLI paniterm send exchanges bytes over TCP loopback and returns JSON", [] {
    asio::io_context srv_io;
    asio::ip::tcp::acceptor acceptor(srv_io, asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), 0));
    const std::uint16_t port = acceptor.local_endpoint().port();

    std::string server_seen;
    std::thread srv_thread([&] {
        asio::error_code ec;
        asio::ip::tcp::socket s(srv_io);
        acceptor.accept(s, ec);
        if (!ec) {
            char buf[64]{};
            const std::size_t n = s.read_some(asio::buffer(buf), ec);
            server_seen.assign(buf, n);
            asio::write(s, asio::buffer(std::string_view("PONG")), ec);
            s.close(ec);
        }
    });

    const std::string uri = "tcp://127.0.0.1:" + std::to_string(port);
    const auto res = RunCapturedCli({"send", uri, "PING", "--wait-ms", "1500", "--json"});
    srv_thread.join();

    expect(eq(res.exit_code, 0));
    expect(eq(server_seen, std::string("PING")));
    const auto doc = nlohmann::json::parse(res.out, nullptr, false);
    expect(doc.is_object() && doc.value("ok", false));
    expect(eq(doc.value("text", std::string{}), std::string("PONG")));
    expect(eq(doc.value("hex", std::string{}), std::string("504f4e47")));
}};

UTest cli_exec_untrusted_host{"CLI paniterm exec fails cleanly in strict mode on invalid/untrusted targets", [] {
    paniterm::test::CredentialStoreFixture store;
    const auto hosts_path = store.dir / "hosts.json";
    const auto hosts_arg = mcpplibs::os::fs::utf8(hosts_path);
    const auto res = RunCapturedCli({
        "exec", "root@127.0.0.1:1", "--hosts-file", hosts_arg, "id", "--timeout", "1000", "--json",
    });
    expect(res.exit_code != 0);
    const auto doc = nlohmann::json::parse(res.out, nullptr, false);
    expect(doc.is_object() && !doc.value("ok", true));
    expect(eq(doc.value("code", std::string{}), std::string("ssh_failed")));

    // Short flags after remote command (e.g. `id -u`) must not be stolen as Paniterm flags
    const auto res_short = RunCapturedCli({
        "exec", "root@127.0.0.1:1", "--hosts-file", hosts_arg, "id", "-u", "--timeout", "500", "--json",
    });
    expect(res_short.exit_code != 0);
    const auto sdoc = nlohmann::json::parse(res_short.out, nullptr, false);
    expect(sdoc.is_object());
    expect(eq(sdoc.value("code", std::string{}), std::string("ssh_failed")));

    // `--json` after `--` belongs to the remote command, not Paniterm's output formatter
    const auto res_dd = RunCapturedCli({
        "exec", "root@127.0.0.1:1", "--hosts-file", hosts_arg, "--timeout", "500", "--", "echo", "--json",
    });
    expect(res_dd.exit_code != 0);
    expect(res_dd.out.empty());
    expect(res_dd.err.find("error [ssh_failed]") != std::string::npos);

    // Unknown sftp subcommand must fail immediately before trying to connect
    const auto bad_sftp = RunCapturedCli({"sftp", "bogus", "root@127.0.0.1:1", "--hosts-file", hosts_arg, "--json"});
    expect(bad_sftp.exit_code != 0);
    const auto bdoc = nlohmann::json::parse(bad_sftp.out, nullptr, false);
    expect(bdoc.is_object());
    expect(eq(bdoc.value("code", std::string{}), std::string("invalid_args")));

    // Missing value for SSH flag reports missing value instead of unknown flag
    const auto missing_val = RunCapturedCli({"--json", "exec", "root@127.0.0.1:1", "--hosts-file", hosts_arg, "-u"});
    expect(missing_val.exit_code != 0);
    const auto mdoc = nlohmann::json::parse(missing_val.out, nullptr, false);
    expect(mdoc.is_object() && !mdoc.value("ok", true));
    expect(eq(mdoc.value("code", std::string{}), std::string("invalid_flag")));
    expect(mdoc.value("error", std::string{}).find("Missing value") != std::string::npos);

    // Missing value for tunnel -L flag reports Missing value instead of Unknown flag
    const auto missing_tun = RunCapturedCli({"--json", "tunnel", "root@127.0.0.1:1", "--hosts-file", hosts_arg, "-L"});
    expect(missing_tun.exit_code != 0);
    const auto tdoc = nlohmann::json::parse(missing_tun.out, nullptr, false);
    expect(tdoc.is_object() && !tdoc.value("ok", true));
    expect(eq(tdoc.value("code", std::string{}), std::string("invalid_flag")));
    expect(tdoc.value("error", std::string{}).find("Missing value") != std::string::npos);

    // Corrupt hosts.json reports corrupt_hosts_file rather than silent empty list
    std::filesystem::create_directories(store.dir);
    expect(mcpplibs::os::fs::write(hosts_path, "{ broken json").has_value());
    const auto corrupt_res = RunCapturedCli({"--json", "host", "list", "--hosts-file", hosts_arg});
    expect(corrupt_res.exit_code != 0);
    const auto cdoc = nlohmann::json::parse(corrupt_res.out, nullptr, false);
    expect(cdoc.is_object() && !cdoc.value("ok", true));
    expect(eq(cdoc.value("code", std::string{}), std::string("corrupt_hosts_file")));
}};

UTest cli_send_multichunk_and_binary_json{"CLI paniterm send reads multiple chunks and sanitizes non-UTF8 in JSON", [] {
    asio::io_context srv_io;
    asio::ip::tcp::acceptor acceptor(srv_io, asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), 0));
    const std::uint16_t port = acceptor.local_endpoint().port();

    std::thread srv_thread([&] {
        asio::error_code ec;
        asio::ip::tcp::socket s(srv_io);
        acceptor.accept(s, ec);
        if (!ec) {
            const unsigned char chunk1[] = {0xFF, 0xFE};
            const unsigned char chunk2[] = {'O', 'K'};
            asio::write(s, asio::buffer(chunk1), ec);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            asio::write(s, asio::buffer(chunk2), ec);
            s.close(ec);
        }
    });

    const std::string uri = "tcp://127.0.0.1:" + std::to_string(port);
    const auto res = RunCapturedCli({"send", uri, "--wait-ms", "1500", "--json"});
    srv_thread.join();

    expect(eq(res.exit_code, 0));
    const auto doc = nlohmann::json::parse(res.out, nullptr, false);
    expect(doc.is_object() && doc.value("ok", false));
    expect(eq(doc.value("received_bytes", std::size_t{0}), std::size_t{4}));
    expect(eq(doc.value("hex", std::string{}), std::string("fffe4f4b")));
    expect(doc.value("text", std::string{}).find("OK") != std::string::npos);
}};
