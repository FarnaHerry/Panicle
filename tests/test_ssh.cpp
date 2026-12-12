#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#else
#include <sys/stat.h>
#endif
#include <libssh2.h>

import std;
import asio;
import huxerui;
import huxerui.terminal;
import mcpplibs.mtest;
import paniterm.ssh;
import paniterm.ssh.state;

using namespace mcpplibs::mtest;
namespace pssh = paniterm::ssh;
namespace ht = huxerui::terminal;

namespace {

class HeadlessPlatform final : public huxerui::UiWindow, public huxerui::Runtime {
public:
    HeadlessPlatform()
        : huxerui::Runtime([this](std::function<void()> cb) {
              {
                  std::lock_guard lock(mutex_);
                  callbacks_.push_back(std::move(cb));
              }
              cv_.notify_all();
          }) {}

    ~HeadlessPlatform() override {
        UiWindow::Retire();
        huxerui::Runtime::Retire();
    }

    void Start(const huxerui::Application& app) {
        InitializeApplication(app);
        InitializeWindow(*this, app.root_factory, app.options.window);
    }

    void OnRuntimeStopped() override {}

    void RequestFrameAt(double) override {
        {
            std::lock_guard lock(mutex_);
            frame_requested_ = true;
        }
        cv_.notify_all();
    }

    double Now() const noexcept override {
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    huxerui::FontMetrics Metrics(const huxerui::Font&) override { return {}; }
    huxerui::TextRunMetrics MeasureRun(
        std::string_view, const huxerui::TextStyle&, const huxerui::TextShapingOptions&) override {
        return {};
    }
    huxerui::TextLayoutMetrics MeasureText(
        const huxerui::AttributedText&, const huxerui::TextStyle&, float,
        const huxerui::TextLayoutOptions&) override {
        return {};
    }

    bool RunNext(huxerui::UiWindow& window, std::chrono::steady_clock::time_point deadline) {
        std::function<void()> cb;
        bool build_frame = false;
        {
            std::unique_lock lock(mutex_);
            cv_.wait_until(lock, deadline, [this] {
                return !callbacks_.empty() || frame_requested_;
            });
            if (!callbacks_.empty()) {
                cb = std::move(callbacks_.front());
                callbacks_.pop_front();
            } else if (frame_requested_) {
                frame_requested_ = false;
                build_frame = true;
            } else {
                return false;
            }
        }
        if (cb) cb();
        else if (build_frame) window.BuildFrame();
        return true;
    }

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> callbacks_;
    bool frame_requested_ = false;
};

struct RunnerState {
    std::mutex mutex;
    bool finished = false;
    std::string error;

    void Finish(std::string msg = {}) {
        std::lock_guard lock(mutex);
        finished = true;
        error = std::move(msg);
    }
};

RunnerState* g_runner = nullptr;

huxerui::Task<void> RunAsyncSshChecks(std::uint16_t unused_port, std::uint16_t bad_banner_port) {
    try {
        auto invalid = co_await pssh::ConnectSshAsync({
            .config = {.host = "", .port = 22, .username = "alice"},
        });
        if (invalid.Succeeded() || invalid.Error().code != ht::TerminalErrorCode::InvalidConfiguration) {
            g_runner->Finish("expected InvalidConfiguration");
            co_return;
        }

        auto refused = co_await pssh::ConnectSshAsync({
            .config = {.host = "127.0.0.1", .port = unused_port, .username = "alice", .connect_timeout_ms = 1500},
        });
        if (refused.Succeeded() || refused.Error().code != ht::TerminalErrorCode::StartFailed) {
            g_runner->Finish("expected StartFailed on closed loopback port");
            co_return;
        }

        auto bad_ssh = co_await pssh::ConnectSshAsync({
            .config = {.host = "127.0.0.1", .port = bad_banner_port, .username = "alice", .connect_timeout_ms = 1500},
        });
        if (bad_ssh.Succeeded() || bad_ssh.Error().code != ht::TerminalErrorCode::StartFailed) {
            g_runner->Finish("expected StartFailed on non-SSH loopback banner");
            co_return;
        }

        auto bad_jump = co_await pssh::ConnectSshAsync({
            .config = {
                .host = "10.0.0.2",
                .port = 22,
                .username = "app",
                .connect_timeout_ms = 1500,
                .jump_hosts = {
                    {.host = "127.0.0.1", .port = unused_port, .username = "bastion", .connect_timeout_ms = 1500},
                },
            },
        });
        if (bad_jump.Succeeded() || bad_jump.Error().code != ht::TerminalErrorCode::StartFailed) {
            g_runner->Finish("expected StartFailed on unreachable jump host");
            co_return;
        }

        g_runner->Finish();
    } catch (const std::exception& ex) {
        g_runner->Finish(ex.what());
    }
}

std::uint16_t FindUnusedLoopbackPort() {
    asio::io_context io;
    asio::ip::tcp::acceptor acc(io, asio::ip::tcp::endpoint(asio::ip::make_address("127.0.0.1"), 0));
    return acc.local_endpoint().port();
}

} // namespace

UTest ssh_rejects_empty_host{"ValidateHostConfig rejects empty host", [] {
    const auto res = pssh::ValidateHostConfig({.host = "", .port = 22, .username = "alice"});
    expect(!res.ok);
}};

UTest ssh_rejects_zero_port{"ValidateHostConfig rejects zero port", [] {
    const auto res = pssh::ValidateHostConfig({.host = "example.com", .port = 0, .username = "alice"});
    expect(!res.ok);
}};

UTest ssh_rejects_empty_username{"ValidateHostConfig rejects empty username", [] {
    const auto res = pssh::ValidateHostConfig({.host = "example.com", .port = 22, .username = ""});
    expect(!res.ok);
}};

UTest ssh_defaults_strict_host_key{"HostConfig defaults strict_host_key to true", [] {
    const pssh::HostConfig cfg{};
    expect(cfg.strict_host_key);
    expect(eq(cfg.port, std::uint16_t{22}));
}};

UTest ssh_base64_encodes_rfc4648{"Base64Encode matches RFC 4648 test vectors", [] {
    const std::string input = "foobar";
    const auto span = std::as_bytes(std::span{input.data(), input.size()});
    expect(eq(pssh::Base64Encode(span), std::string("Zm9vYmFy")));
}};

UTest sftp_remote_path_helpers{"Remote path helpers guard single-segment names and resolve join/parent", [] {
    expect(pssh::IsSafeSingleSegmentName("report.tar.gz"));
    expect(pssh::IsSafeSingleSegmentName(".bashrc"));
    expect(!pssh::IsSafeSingleSegmentName(""));
    expect(!pssh::IsSafeSingleSegmentName("."));
    expect(!pssh::IsSafeSingleSegmentName(".."));
    expect(!pssh::IsSafeSingleSegmentName("a/b"));
    expect(!pssh::IsSafeSingleSegmentName("a\\b"));

    expect(eq(pssh::JoinRemotePath("/", "etc"), std::string("/etc")));
    expect(eq(pssh::JoinRemotePath("/home/user", "file.txt"), std::string("/home/user/file.txt")));
    expect(eq(pssh::JoinRemotePath("/home/user/", "file.txt"), std::string("/home/user/file.txt")));
    expect(eq(pssh::ParentRemotePath("/home/user/file.txt"), std::string("/home/user")));
    expect(eq(pssh::ParentRemotePath("/home"), std::string("/")));
    expect(eq(pssh::ParentRemotePath("/"), std::string("/")));
}};

UTest ssh_validates_jump_hosts{"ValidateHostConfig validates target and jump_hosts entries", [] {
    const auto bad = pssh::ValidateHostConfig({
        .host = "db.internal",
        .port = 22,
        .username = "dba",
        .jump_hosts = {{.host = "", .port = 22, .username = "ops"}},
    });
    expect(!bad.ok);

    const auto good = pssh::ValidateHostConfig({
        .host = "db.internal",
        .port = 22,
        .username = "dba",
        .jump_hosts = {{.host = "bastion.example", .port = 2222, .username = "ops"}},
    });
    expect(good.ok);
}};

UTest ssh_ecdsa_keygen_discover_and_fingerprint{"GenerateEcdsaKeyPair creates valid PEM/OpenSSH pair and DiscoverSshKeys lists it", [] {
    const auto suffix = std::to_string(
        static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto dir = std::filesystem::temp_directory_path() / ("paniterm_test_keys_" + suffix);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);

    const auto gen = pssh::GenerateEcdsaKeyPair(dir, "id_paniterm_test", "ops@paniterm\nevil-extra-line");
    expect(gen.Succeeded());
    const auto& key = gen.Value();
    expect(key.has_private);
    expect(key.has_public);
    expect(eq(key.key_type, std::string("ecdsa-sha2-nistp256")));
    expect(key.fingerprint.starts_with("SHA256:"));
    expect(key.public_key_line.starts_with("ecdsa-sha2-nistp256 "));
    expect(key.public_key_line.find('\n') == std::string::npos);
    expect(key.public_key_line.find('\r') == std::string::npos);

#ifndef _WIN32
    struct stat st{};
    expect(eq(::stat(key.private_path.c_str(), &st), 0));
    expect(eq(static_cast<unsigned int>(st.st_mode & 0777U), 0600U));
#endif

    std::string secret = "top-secret-passphrase";
    pssh::SecureClearString(secret);
    expect(secret.empty());

    const auto discovered = pssh::DiscoverSshKeys(dir);
    expect(eq(discovered.size(), std::size_t{1}));
    expect(eq(discovered[0].name, std::string("id_paniterm_test")));
    expect(eq(discovered[0].fingerprint, key.fingerprint));
    expect(eq(pssh::ComputeOpenSshPublicFingerprint(key.public_key_line), key.fingerprint));

    // 向已存在密钥路径再次生成必须失败且不能删除原私钥/公钥文件
    const auto dup = pssh::GenerateEcdsaKeyPair(dir, "id_paniterm_test", "overwrite-attempt");
    expect(!dup.Succeeded());
    expect(std::filesystem::exists(key.private_path, ec));
    expect(std::filesystem::exists(key.public_path, ec));

    std::filesystem::remove_all(dir, ec);
}};

UTest ssh_known_hosts_list_and_remove{"ListKnownHosts and RemoveKnownHostEntry manage OpenSSH known_hosts", [] {
    const auto suffix = std::to_string(
        static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto dir = std::filesystem::temp_directory_path() / ("paniterm_test_known_hosts_" + suffix);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);

    const auto kh = dir / "known_hosts";
    const auto key = pssh::GenerateEcdsaKeyPair(dir, "sample_hk", "test");
    expect(key.Succeeded());
    const auto sp1 = key.Value().public_key_line.find(' ');
    const auto sp2 = key.Value().public_key_line.find(' ', sp1 + 1);
    const std::string b64 = key.Value().public_key_line.substr(sp1 + 1, sp2 - sp1 - 1);
    const std::string ed25519_line = "gamma.example ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIMockKeyDataForPreservationTest\n";
    const std::string ca_line = "@cert-authority *.corp.example ecdsa-sha2-nistp256 " + b64 + "\n";
    {
        std::ofstream out(kh);
        out << "# keep-this-comment\n";
        out << ca_line;
        out << "alpha.example ecdsa-sha2-nistp256 " << b64 << "\n";
        out << ed25519_line;
        out << "beta.example ecdsa-sha2-nistp256 " << b64 << "\n";
    }

    const auto list1 = pssh::ListKnownHosts(kh);
    expect(eq(list1.size(), std::size_t{3}));
    expect(eq(list1[0].host_pattern, std::string("alpha.example")));
    expect(list1[0].sha256_fingerprint.starts_with("SHA256:"));
    expect(eq(list1[1].host_pattern, std::string("gamma.example")));
    expect(eq(list1[2].host_pattern, std::string("beta.example")));

    expect(pssh::RemoveKnownHostEntry(0, kh));
    const auto list2 = pssh::ListKnownHosts(kh);
    expect(eq(list2.size(), std::size_t{2}));
    expect(eq(list2[0].host_pattern, std::string("gamma.example")));
    expect(eq(list2[1].host_pattern, std::string("beta.example")));

    // Matching removal preserves comments, @cert-authority, and ssh-ed25519 entries
    expect(pssh::RemoveKnownHostEntryMatching("beta.example", "ecdsa-sha2-nistp256", list2[1].sha256_fingerprint, kh));
    std::string after;
    {
        std::ifstream in(kh);
        after.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }
    expect(after.find("# keep-this-comment") != std::string::npos);
    expect(after.find("@cert-authority *.corp.example") != std::string::npos);
    expect(after.find("gamma.example ssh-ed25519") != std::string::npos);
    expect(after.find("alpha.example") == std::string::npos);
    expect(after.find("beta.example") == std::string::npos);

    // 验证多算法同主机与非 22 端口隔离：保存 ecdsa 与非 22 端口不应破坏原有 ssh-ed25519 或 22 端口条目
    const std::string raw_ecdsa_key = "mock-ecdsa-raw-hostkey-bytes-for-test-0123456789";
    const std::string raw_alt_port_key = "mock-ecdsa-alt-port-2222-key-bytes-9876543210";
    std::string save_err;
    expect(pssh::detail::SaveTrustedHostKey(
        "gamma.example", 22, raw_ecdsa_key.data(), raw_ecdsa_key.size(),
        LIBSSH2_HOSTKEY_TYPE_ECDSA_256, kh, save_err));
    expect(pssh::detail::SaveTrustedHostKey(
        "gamma.example", 2222, raw_alt_port_key.data(), raw_alt_port_key.size(),
        LIBSSH2_HOSTKEY_TYPE_ECDSA_256, kh, save_err));

    expect(pssh::detail::CheckKnownHostKey(
               "gamma.example", 22, raw_ecdsa_key.data(), raw_ecdsa_key.size(),
               LIBSSH2_HOSTKEY_TYPE_ECDSA_256, kh) == pssh::detail::KnownHostCheckOutcome::Match);
    expect(pssh::detail::CheckKnownHostKey(
               "gamma.example", 2222, raw_alt_port_key.data(), raw_alt_port_key.size(),
               LIBSSH2_HOSTKEY_TYPE_ECDSA_256, kh) == pssh::detail::KnownHostCheckOutcome::Match);
    expect(pssh::detail::CheckKnownHostKey(
               "gamma.example", 2222, raw_ecdsa_key.data(), raw_ecdsa_key.size(),
               LIBSSH2_HOSTKEY_TYPE_ECDSA_256, kh) == pssh::detail::KnownHostCheckOutcome::Mismatch);
    // 未记录的非 22 端口必须返回 NotFound，绝不回退误匹配 22 端口条目
    expect(pssh::detail::CheckKnownHostKey(
               "gamma.example", 2223, raw_ecdsa_key.data(), raw_ecdsa_key.size(),
               LIBSSH2_HOSTKEY_TYPE_ECDSA_256, kh) == pssh::detail::KnownHostCheckOutcome::NotFound);

    std::string after2;
    {
        std::ifstream in2(kh);
        after2.assign((std::istreambuf_iterator<char>(in2)), std::istreambuf_iterator<char>());
    }
    expect(after2.find("gamma.example ssh-ed25519") != std::string::npos);
    expect(after2.find("gamma.example ecdsa-sha2-nistp256") != std::string::npos);
    expect(after2.find("[gamma.example]:2222 ecdsa-sha2-nistp256") != std::string::npos);

    std::filesystem::remove_all(dir, ec);
}};

UTest ssh_connect_async_loopback_failures{"ConnectSshAsync handles invalid, closed, and non-SSH loopback cleanly", [] {
    const std::uint16_t unused_port = FindUnusedLoopbackPort();

    asio::io_context server_io;
    asio::ip::tcp::acceptor acceptor(
        server_io, asio::ip::tcp::endpoint(asio::ip::make_address("127.0.0.1"), 0));
    const std::uint16_t banner_port = acceptor.local_endpoint().port();
    std::jthread server_thread([&](std::stop_token) {
        asio::error_code ec;
        asio::ip::tcp::socket client(server_io);
        acceptor.accept(client, ec);
        if (!ec) {
            const std::string reply = "NOT-SSH-2.0\r\n";
            asio::write(client, asio::buffer(reply), ec);
            client.close(ec);
        }
    });

    RunnerState state;
    g_runner = &state;
    {
        const huxerui::Application app{
            []() -> huxerui::View { return huxerui::Spacer(); },
            {
                .application_hooks = {
                    ht::Install,
                    [unused_port, banner_port](huxerui::ApplicationContext&) {
                        const auto tasks = huxerui::UseApplicationTaskScope();
                        tasks.Launch([unused_port, banner_port]() -> huxerui::Task<void> {
                            co_await RunAsyncSshChecks(unused_port, banner_port);
                        });
                    },
                },
            },
        };
        HeadlessPlatform platform;
        platform.Start(app);
        huxerui::UiWindow& window = platform;
        window.SetWindowMetrics({.viewport = {400.0F, 300.0F}});
        window.BuildFrame();

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
        while (true) {
            {
                std::lock_guard lock(state.mutex);
                if (state.finished) break;
            }
            if (!platform.RunNext(window, deadline)) {
                state.Finish("timed out waiting for async SSH checks");
                break;
            }
        }
    }
    std::lock_guard lock(state.mutex);
    expect(state.finished);
    expect(eq(state.error, std::string{}));
}};

UTest socks5_and_tunnel_helpers{
    "ValidateTunnelRule and RFC 1928 SOCKS5 parsers/encoders work cleanly", [] {
        const std::string id1 = paniterm::ssh::MakeTunnelRuleId();
        const std::string id2 = paniterm::ssh::MakeTunnelRuleId();
        expect(!id1.empty() && id1 != id2);

        expect(!paniterm::ssh::ValidateTunnelRule({
            .kind = paniterm::ssh::TunnelKind::LocalForward,
            .listen_host = "",
            .listen_port = 8080,
            .target_host = "127.0.0.1",
            .target_port = 80,
        }).ok);
        expect(!paniterm::ssh::ValidateTunnelRule({
            .kind = paniterm::ssh::TunnelKind::LocalForward,
            .listen_host = "127.0.0.1",
            .listen_port = 0,
            .target_host = "127.0.0.1",
            .target_port = 80,
        }).ok);
        expect(paniterm::ssh::ValidateTunnelRule({
            .kind = paniterm::ssh::TunnelKind::LocalForward,
            .listen_host = "127.0.0.1",
            .listen_port = 0,
            .target_host = "127.0.0.1",
            .target_port = 80,
        }, true).ok);
        expect(!paniterm::ssh::ValidateTunnelRule({
            .kind = paniterm::ssh::TunnelKind::LocalForward,
            .listen_host = "127.0.0.1",
            .listen_port = 8080,
            .target_host = "",
            .target_port = 80,
        }).ok);
        expect(paniterm::ssh::ValidateTunnelRule({
            .kind = paniterm::ssh::TunnelKind::DynamicSocks5,
            .listen_host = "127.0.0.1",
            .listen_port = 1080,
        }).ok);

        // Greeting: partial, NO_AUTH, no acceptable, bad version
        const std::array<std::byte, 2> partial_g{std::byte{0x05}, std::byte{0x02}};
        expect(!paniterm::ssh::ParseSocks5Greeting(partial_g).complete);

        const std::array<std::byte, 4> valid_g{std::byte{0x05}, std::byte{0x02}, std::byte{0x02}, std::byte{0x00}};
        const auto g_ok = paniterm::ssh::ParseSocks5Greeting(valid_g);
        expect(g_ok.complete && g_ok.accepted);
        expect(eq(g_ok.consumed, std::size_t{4}));

        const std::array<std::byte, 3> no_auth_g{std::byte{0x05}, std::byte{0x01}, std::byte{0x02}};
        const auto g_rej = paniterm::ssh::ParseSocks5Greeting(no_auth_g);
        expect(g_rej.complete && !g_rej.accepted);

        const auto sel_ok = paniterm::ssh::EncodeSocks5MethodSelection(true);
        expect(sel_ok[0] == std::byte{0x05} && sel_ok[1] == std::byte{0x00});
        const auto sel_no = paniterm::ssh::EncodeSocks5MethodSelection(false);
        expect(sel_no[0] == std::byte{0x05} && sel_no[1] == std::byte{0xFF});

        // CONNECT IPv4 10.20.30.40:8080
        const std::array<std::byte, 10> ipv4_req{
            std::byte{0x05}, std::byte{0x01}, std::byte{0x00}, std::byte{0x01},
            std::byte{10}, std::byte{20}, std::byte{30}, std::byte{40},
            std::byte{0x1F}, std::byte{0x90},
        };
        const auto r4 = paniterm::ssh::ParseSocks5ConnectRequest(ipv4_req);
        expect(r4.complete && r4.ok);
        expect(eq(r4.dest_host, std::string("10.20.30.40")));
        expect(eq(r4.dest_port, std::uint16_t{8080}));
        expect(eq(r4.consumed, std::size_t{10}));

        // CONNECT Domain example.com:443
        const std::array<std::byte, 18> dom_req{
            std::byte{0x05}, std::byte{0x01}, std::byte{0x00}, std::byte{0x03}, std::byte{11},
            std::byte{'e'}, std::byte{'x'}, std::byte{'a'}, std::byte{'m'}, std::byte{'p'},
            std::byte{'l'}, std::byte{'e'}, std::byte{'.'}, std::byte{'c'}, std::byte{'o'}, std::byte{'m'},
            std::byte{0x01}, std::byte{0xBB},
        };
        const auto rd = paniterm::ssh::ParseSocks5ConnectRequest(dom_req);
        expect(rd.complete && rd.ok);
        expect(eq(rd.dest_host, std::string("example.com")));
        expect(eq(rd.dest_port, std::uint16_t{443}));

        // Domain containing embedded NUL byte must be rejected
        const std::array<std::byte, 10> nul_dom_req{
            std::byte{0x05}, std::byte{0x01}, std::byte{0x00}, std::byte{0x03}, std::byte{3},
            std::byte{'a'}, std::byte{0x00}, std::byte{'b'},
            std::byte{0x00}, std::byte{80},
        };
        const auto rnul = paniterm::ssh::ParseSocks5ConnectRequest(nul_dom_req);
        expect(rnul.complete && !rnul.ok);

        // CONNECT IPv6 ::1:22
        const std::array<std::byte, 22> ipv6_req{
            std::byte{0x05}, std::byte{0x01}, std::byte{0x00}, std::byte{0x04},
            std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0},
            std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0},
            std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0},
            std::byte{0}, std::byte{0}, std::byte{0}, std::byte{1},
            std::byte{0x00}, std::byte{22},
        };
        const auto r6 = paniterm::ssh::ParseSocks5ConnectRequest(ipv6_req);
        expect(r6.complete && r6.ok);
        expect(eq(r6.dest_host, std::string("::1")));
        expect(eq(r6.dest_port, std::uint16_t{22}));

        // Unsupported command (UDP ASSOCIATE = 0x03) -> reply 0x07
        const std::array<std::byte, 4> bad_cmd{
            std::byte{0x05}, std::byte{0x03}, std::byte{0x00}, std::byte{0x01},
        };
        const auto rc = paniterm::ssh::ParseSocks5ConnectRequest(bad_cmd);
        expect(rc.complete && !rc.ok);
        expect(eq(rc.reply_code, std::uint8_t{0x07}));

        // Non-zero RSV byte -> rejected
        const std::array<std::byte, 10> bad_rsv{
            std::byte{0x05}, std::byte{0x01}, std::byte{0x01}, std::byte{0x01},
            std::byte{10}, std::byte{20}, std::byte{30}, std::byte{40},
            std::byte{0x00}, std::byte{80},
        };
        const auto rrsv = paniterm::ssh::ParseSocks5ConnectRequest(bad_rsv);
        expect(rrsv.complete && !rrsv.ok);

        // Zero destination port -> rejected
        const std::array<std::byte, 10> bad_port{
            std::byte{0x05}, std::byte{0x01}, std::byte{0x00}, std::byte{0x01},
            std::byte{10}, std::byte{20}, std::byte{30}, std::byte{40},
            std::byte{0x00}, std::byte{0x00},
        };
        const auto rzero = paniterm::ssh::ParseSocks5ConnectRequest(bad_port);
        expect(rzero.complete && !rzero.ok);

        const auto rep = paniterm::ssh::EncodeSocks5Reply(0x00);
        expect(rep[0] == std::byte{0x05} && rep[1] == std::byte{0x00} && rep[3] == std::byte{0x01});
    }};

UTest ssh_exec_error_handling{"ExecSshCommandAsync validates command and fails cleanly on closed loopback", [] {
    struct LocalHeadless {
        static std::string Run() {
            struct Runner final : huxerui::Runtime {
                Runner()
                    : huxerui::Runtime([this](std::function<void()> cb) {
                          { std::lock_guard l(m); q.push_back(std::move(cb)); }
                          cv.notify_all();
                      }) {}
                ~Runner() override { huxerui::Runtime::Retire(); }
                void Start(const huxerui::Application& app) { InitializeApplication(app); }
                void Stop() noexcept {
                    RequestShutdown();
                    huxerui::Runtime::Retire();
                }
                void OnRuntimeStopped() override {}
                std::mutex m; std::condition_variable cv; std::deque<std::function<void()>> q;
            };
            Runner rt;
            std::atomic<bool> done{false};
            std::string err;
            const huxerui::Application app{
                []() -> huxerui::View { return huxerui::Spacer(); },
                {.application_hooks = {[&](huxerui::ApplicationContext&) {
                    huxerui::UseApplicationTaskScope().Launch([&]() -> huxerui::Task<void> {
                        auto r1 = co_await paniterm::ssh::ExecSshCommandAsync({
                            .config = {.host = "127.0.0.1", .port = 22, .username = "root"},
                            .command = "",
                        });
                        if (r1.Succeeded()) { err = "expected empty command to fail"; }
                        else {
                            auto r2 = co_await paniterm::ssh::ExecSshCommandAsync({
                                .config = {.host = "127.0.0.1", .port = 1, .username = "root", .connect_timeout_ms = 1000},
                                .command = "uname -a",
                            });
                            if (r2.Succeeded()) err = "expected closed port exec to fail";
                        }
                        done.store(true, std::memory_order_release);
                        rt.cv.notify_all();
                    });
                }}},
            };
            rt.Start(app);
            while (!done.load(std::memory_order_acquire)) {
                std::function<void()> cb;
                {
                    std::unique_lock l(rt.m);
                    rt.cv.wait_for(l, std::chrono::milliseconds(200), [&] { return !rt.q.empty() || done.load(); });
                    if (rt.q.empty()) continue;
                    cb = std::move(rt.q.front()); rt.q.pop_front();
                }
                if (cb) cb();
            }
            rt.Stop();
            return err;
        }
    };
    expect(eq(LocalHeadless::Run(), std::string{}));
}};

UTest ssh_closed_session_no_hang{
    "SSH terminal, SFTP, and tunnel async calls settle cleanly after session shutdown", [] {
        struct ClosedSessionRunner {
            static std::string Run() {
                struct Rt final : huxerui::Runtime {
                    std::mutex m;
                    std::condition_variable cv;
                    std::deque<std::function<void()>> q;
                    Rt() : huxerui::Runtime([this](std::function<void()> cb) {
                        { std::lock_guard l(m); q.push_back(std::move(cb)); }
                        cv.notify_all();
                    }) {}
                    void OnRuntimeStopped() override {}
                    void Start(const huxerui::Application& app) { InitializeApplication(app); }
                    void Stop() { RequestShutdown(); Retire(); }
                } rt;
                std::atomic<bool> done{false};
                std::string err;
                const huxerui::Application app{
                    []() -> huxerui::View { return huxerui::Spacer(); },
                    {.application_hooks = {ht::Install, [&](huxerui::ApplicationContext&) {
                        const auto scope = huxerui::UseApplicationTaskScope();
                        scope.Launch([&]() -> huxerui::Task<void> {
                            auto st = std::make_shared<pssh::detail::SshConnectionState>();
                            st->StartWorker();
                            auto backend = pssh::detail::MakeLibssh2TerminalBackend(st);
                            auto sftp = pssh::detail::MakeLibssh2SftpClient(st);
                            auto tunnels = pssh::detail::MakeLibssh2TunnelManager(st);

                            // 依次关闭 terminal -> sftp -> tunnels，确认空闲退出 worker 后后续 CloseAsync 与操作绝不挂起
                            (void)co_await backend->CloseAsync();
                            (void)co_await sftp->CloseAsync();
                            (void)co_await tunnels->CloseAsync();

                            if (tunnels->IsSessionAlive()) err = "expected tunnel session to report dead";
                            if (err.empty()) {
                                auto r1 = co_await backend->ReadAsync(32);
                                if (r1.Succeeded()) err = "expected ReadAsync after close to fail";
                            }
                            if (err.empty()) {
                                auto r2 = co_await sftp->ListDirAsync(".");
                                if (r2.Succeeded()) err = "expected ListDirAsync after close to fail";
                            }
                            if (err.empty()) {
                                auto r3 = co_await tunnels->StartTunnelAsync({
                                    .kind = pssh::TunnelKind::DynamicSocks5,
                                    .listen_host = "127.0.0.1",
                                    .listen_port = 0,
                                });
                                if (r3.Succeeded()) err = "expected StartTunnelAsync after close to fail";
                            }
                            if (err.empty()) {
                                (void)co_await tunnels->CloseAsync();
                                (void)co_await sftp->CloseAsync();
                                (void)co_await backend->CloseAsync();
                            }
                            done.store(true, std::memory_order_release);
                            rt.cv.notify_all();
                        });
                    }}},
                };
                rt.Start(app);
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                while (!done.load(std::memory_order_acquire)) {
                    std::function<void()> cb;
                    {
                        std::unique_lock l(rt.m);
                        if (!rt.cv.wait_until(l, deadline, [&] { return !rt.q.empty() || done.load(); })) {
                            err = "timed out waiting for closed SSH session calls";
                            break;
                        }
                        if (rt.q.empty()) continue;
                        cb = std::move(rt.q.front());
                        rt.q.pop_front();
                    }
                    if (cb) cb();
                }
                rt.Stop();
                return err;
            }
        };
        expect(eq(ClosedSessionRunner::Run(), std::string{}));
    }};

UTest ssh_tcp_latency_probe{"ProbeTcpLatency measures loopback TCP accept RTT and rejects invalid targets", [] {
    expect(!pssh::ProbeTcpLatency("", 22, 300).reachable);
    expect(!pssh::ProbeTcpLatency("127.0.0.1", 0, 300).reachable);

    asio::io_context io;
    asio::ip::tcp::acceptor acceptor(io, asio::ip::tcp::endpoint(asio::ip::make_address("127.0.0.1"), 0));
    const std::uint16_t port = acceptor.local_endpoint().port();
    std::jthread server([&] {
        asio::ip::tcp::socket peer(io);
        asio::error_code ec;
        acceptor.accept(peer, ec);
    });

    const auto probe = pssh::ProbeTcpLatency("127.0.0.1", port, 1500);
    expect(probe.reachable);
    expect(probe.rtt_ms >= 1);
}};

UTest ssh_remote_sysinfo_parse_and_format{
    "ParseRemoteSystemInfoOutput and FormatUptimeSeconds handle Debian, CentOS, Alpine, and edge inputs", [] {
        const std::string cmd = pssh::BuildRemoteSystemInfoProbeCommand();
        expect(cmd.find("KERNEL=") != std::string::npos);
        expect(cmd.find("/etc/os-release") != std::string::npos);
        expect(cmd.find("UPTIME=") != std::string::npos);

        const auto debian = pssh::ParseRemoteSystemInfoOutput(
            "KERNEL=6.1.0-10-amd64\n"
            "OS_PRETTY_NAME=\"Debian GNU/Linux 12 (bookworm)\"\n"
            "OS_NAME=\"Debian GNU/Linux\"\n"
            "OS_VERSION_ID=\"12\"\n"
            "OS_ID=debian\n"
            "TZ=Asia/Shanghai\n"
            "UPTIME=17827200.50\n");
        expect(eq(debian.kernel_version, std::string("6.1.0-10-amd64")));
        expect(eq(debian.os_kind, std::string("debian")));
        expect(eq(debian.os_label, std::string("Debian 12")));
        expect(eq(debian.timezone, std::string("Asia/Shanghai")));
        expect(debian.uptime_seconds.has_value());
        expect(eq(pssh::FormatUptimeSeconds(*debian.uptime_seconds, true), std::string("206天 8小时")));
        expect(eq(pssh::FormatUptimeSeconds(*debian.uptime_seconds, false), std::string("206d 8h")));

        const auto centos = pssh::ParseRemoteSystemInfoOutput(
            "KERNEL=3.10.0-1160.el7.x86_64\r\n"
            "OS_ID=\"centos\"\r\n"
            "OS_VERSION_ID=\"7\"\r\n"
            "OS_PRETTY_NAME=\"CentOS Linux 7 (Core)\"\r\n"
            "TZ=UTC\r\n"
            "UPTIME=7500.0\r\n");
        expect(eq(centos.kernel_version, std::string("3.10.0-1160.el7.x86_64")));
        expect(eq(centos.os_kind, std::string("centos")));
        expect(eq(centos.os_label, std::string("CentOS 7")));
        expect(eq(centos.timezone, std::string("UTC")));
        expect(centos.uptime_seconds.has_value());
        expect(eq(pssh::FormatUptimeSeconds(*centos.uptime_seconds, true), std::string("2小时 5分钟")));
        expect(eq(pssh::FormatUptimeSeconds(*centos.uptime_seconds, false), std::string("2h 5m")));

        const auto alpine = pssh::ParseRemoteSystemInfoOutput(
            "KERNEL=6.6.32-0-virt\n"
            "OS_ID=alpine\n"
            "OS_VERSION_ID=3.20.2\n"
            "UPTIME=45.0\n");
        expect(eq(alpine.os_kind, std::string("alpine")));
        expect(eq(alpine.os_label, std::string("Alpine 3.20.2")));
        expect(alpine.uptime_seconds.has_value());
        expect(eq(pssh::FormatUptimeSeconds(*alpine.uptime_seconds, true), std::string("< 1分钟")));
        expect(eq(pssh::FormatUptimeSeconds(*alpine.uptime_seconds, false), std::string("< 1m")));

        const auto empty = pssh::ParseRemoteSystemInfoOutput("badline\nUPTIME=not_a_number\n");
        expect(empty.kernel_version.empty());
        expect(empty.timezone.empty());
        expect(!empty.uptime_seconds.has_value());
        expect(pssh::FormatUptimeSeconds(-10.0, true).empty());
    }};
