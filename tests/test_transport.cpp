#if !defined(_WIN32)
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/ecp.h>
#include <mbedtls/entropy.h>
#include <mbedtls/pk.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

import std;
import asio;
import huxerui;
import huxerui.terminal;
import DeviceIO;
import mcpplibs.mtest;
import paniterm.settings;
import paniterm.transport;
import paniterm.transport.detail;

using namespace mcpplibs::mtest;
namespace ps = paniterm::session;
namespace pt = paniterm::transport;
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

template <class Coro>
std::string RunAsyncInHeadlessApp(Coro&& coro) {
    struct State {
        std::mutex mutex;
        bool finished = false;
        std::string error;
    } state;

    const huxerui::Application app{
        []() -> huxerui::View { return huxerui::Spacer(); },
        {
            .application_hooks = {
                ht::Install,
                huxerui::deviceio::Install,
                [&state, coro = std::forward<Coro>(coro)](huxerui::ApplicationContext&) mutable {
                    const auto tasks = huxerui::UseApplicationTaskScope();
                    const auto serial = huxerui::UseService<huxerui::deviceio::Serial>();
                    tasks.Launch([&state, tasks, serial, coro = std::move(coro)]() mutable -> huxerui::Task<void> {
                        std::string err;
                        if constexpr (std::invocable<Coro&, const huxerui::TaskScope&, std::shared_ptr<huxerui::deviceio::Serial>>) {
                            err = co_await coro(tasks, serial);
                        } else {
                            err = co_await coro();
                        }
                        std::lock_guard lock(state.mutex);
                        state.error = err;
                        state.finished = true;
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
            if (state.finished) return state.error;
        }
        if (!platform.RunNext(window, deadline)) {
            return "timed out waiting for async transport check";
        }
    }
}

} // namespace

UTest serial_config_validation{"ValidateSerialConfig checks port name, baud rate, data bits, and DeviceIO limits", [] {
    expect(!pt::ValidateSerialConfig({}).ok);
    expect(!pt::ValidateSerialConfig({.port_name = "/dev/ttyUSB0", .baud_rate = 0}).ok);
    expect(!pt::ValidateSerialConfig({.port_name = "/dev/ttyUSB0", .baud_rate = 115200, .data_bits = 4}).ok);
    expect(!pt::ValidateSerialConfig({.port_name = "/dev/ttyUSB0", .baud_rate = 115200, .data_bits = 9}).ok);
    expect(!pt::ValidateSerialConfig({.port_name = "/dev/ttyUSB0", .baud_rate = 115200, .stop_bits = pt::SerialStopBits::OnePointFive}).ok);
    expect(!pt::ValidateSerialConfig({.port_name = "/dev/ttyUSB0", .baud_rate = 115200, .data_bits = 5, .stop_bits = pt::SerialStopBits::Two}).ok);
    expect(!pt::ValidateSerialConfig({.port_name = "/dev/ttyUSB0", .baud_rate = 115200, .flow_control = pt::SerialFlowControl::Hardware}).ok);
    expect(pt::ValidateSerialConfig({.port_name = "/dev/ttyUSB0", .baud_rate = 115200, .data_bits = 8}).ok);
}};

UTest serial_port_discovery{"DiscoverSerialPortsAsync enumerates through DeviceIO without throwing", [] {
    const std::string err = RunAsyncInHeadlessApp(
        [](const huxerui::TaskScope&, std::shared_ptr<huxerui::deviceio::Serial> serial) -> huxerui::Task<std::string> {
            auto res = co_await pt::DiscoverSerialPortsAsync(std::move(serial));
            if (!res.Succeeded()) co_return "DiscoverSerialPortsAsync failed: " + res.Error().message;
            for (const auto& p : res.Value()) {
                if (p.path.empty() || p.label.empty() || p.token == 0) {
                    co_return "DiscoverSerialPortsAsync returned an incomplete entry";
                }
            }
            co_return "";
        });
    expect(eq(err, std::string{}));
}};

UTest serial_async_connect_errors{"ConnectSerialAsync propagates validation, missing service, and missing port errors", [] {
    const std::string err = RunAsyncInHeadlessApp(
        [](const huxerui::TaskScope& tasks, std::shared_ptr<huxerui::deviceio::Serial> serial) -> huxerui::Task<std::string> {
            auto bad_flow = co_await pt::ConnectSerialAsync(
                serial,
                tasks,
                {.port_name = "/dev/ttyUSB0", .flow_control = pt::SerialFlowControl::Hardware});
            if (bad_flow.Succeeded() || bad_flow.Error().code != ht::TerminalErrorCode::InvalidConfiguration) {
                co_return "expected unsupported flow_control to fail with InvalidConfiguration";
            }

            auto no_service = co_await pt::ConnectSerialAsync(nullptr, tasks, {.port_name = "/dev/ttyUSB0"});
            if (no_service.Succeeded() || no_service.Error().code != ht::TerminalErrorCode::StartFailed) {
                co_return "expected null DeviceIO Serial service to fail with StartFailed";
            }

            auto missing = co_await pt::ConnectSerialAsync(
                std::move(serial),
                tasks,
                {.port_name = "/dev/paniterm_nonexistent_tty_99"});
            if (missing.Succeeded() || missing.Error().code != ht::TerminalErrorCode::StartFailed) {
                co_return "expected nonexistent serial port to fail with StartFailed";
            }
            co_return "";
        });
    expect(eq(err, std::string{}));
}};

UTest tcp_config_and_telnet_codec{"ValidateTcpConfig and TelnetCodec handle IAC, NAWS, TTYPE, and escaping", [] {
    expect(!pt::ValidateTcpConfig({.host = "", .port = 23}).ok);
    expect(!pt::ValidateTcpConfig({.host = "127.0.0.1", .port = 0}).ok);
    expect(pt::ValidateTcpConfig({.host = "127.0.0.1", .port = 23}).ok);

    pt::TelnetCodec codec({.columns = 100, .rows = 40});
    std::vector<std::byte> reply;
    // Server sends: IAC DO NAWS (31), IAC DO TTYPE (24), IAC SB TTYPE SEND(1) IAC SE, "hi" + IAC IAC
    const std::vector<std::byte> inbound{
        std::byte{255}, std::byte{253}, std::byte{31},
        std::byte{255}, std::byte{253}, std::byte{24},
        std::byte{255}, std::byte{250}, std::byte{24}, std::byte{1}, std::byte{255}, std::byte{240},
        std::byte{'h'}, std::byte{'i'}, std::byte{255}, std::byte{255},
    };
    const auto text = codec.ProcessInbound(inbound, reply);
    expect(eq(text.size(), std::size_t{3}));
    expect(text[0] == std::byte{'h'} && text[1] == std::byte{'i'} && text[2] == std::byte{255});
    expect(codec.NawsEnabled());
    // Reply should contain WILL NAWS (251, 31) + NAWS SB + WILL TTYPE (251, 24) + TTYPE xterm-256color
    expect(reply.size() >= 12);

    const auto escaped = codec.EncodeOutbound(std::array<std::byte, 2>{std::byte{'a'}, std::byte{255}});
    expect(eq(escaped.size(), std::size_t{3}));
    expect(escaped[1] == std::byte{255} && escaped[2] == std::byte{255});

    const auto naws_pkt = codec.EncodeResize({.columns = 120, .rows = 30});
    expect(eq(naws_pkt.size(), std::size_t{9}));
    expect(naws_pkt[2] == std::byte{31} && naws_pkt[4] == std::byte{120} && naws_pkt[6] == std::byte{30});

    // RFC 1143 anti-loop: repeated DO/WILL for known or unknown options must not keep re-sending replies
    std::vector<std::byte> loop_reply;
    const std::vector<std::byte> dup_do{std::byte{255}, std::byte{253}, std::byte{31},
                                        std::byte{255}, std::byte{253}, std::byte{99},
                                        std::byte{255}, std::byte{251}, std::byte{99}};
    (void)codec.ProcessInbound(dup_do, loop_reply);
    expect(eq(loop_reply.size(), std::size_t{6})); // WONT 99 + DONT 99 once
    loop_reply.clear();
    (void)codec.ProcessInbound(dup_do, loop_reply);
    expect(loop_reply.empty());

    // WILL ECHO / WONT ECHO toggles server_echo_
    std::vector<std::byte> echo_reply;
    (void)codec.ProcessInbound(std::array<std::byte, 3>{std::byte{255}, std::byte{251}, std::byte{1}}, echo_reply);
    expect(codec.ServerEchoEnabled());
    (void)codec.ProcessInbound(std::array<std::byte, 3>{std::byte{255}, std::byte{252}, std::byte{1}}, echo_reply);
    expect(!codec.ServerEchoEnabled());
}};

UTest tcp_and_telnet_loopback{"ConnectTcpAsync exchanges bytes over Raw TCP and Telnet loopback sockets", [] {
    asio::io_context srv_io;
    asio::ip::tcp::acceptor acceptor(srv_io, asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), 0));
    const std::uint16_t port = acceptor.local_endpoint().port();

    std::string server_seen;
    std::thread server_thread([&] {
        // 1. Raw TCP client
        {
            asio::error_code ec;
            asio::ip::tcp::socket s(srv_io);
            acceptor.accept(s, ec);
            if (!ec) {
                char buf[64]{};
                const std::size_t n = s.read_some(asio::buffer(buf), ec);
                server_seen.assign(buf, n);
                const std::string pong = "RAW_PONG\r\n";
                asio::write(s, asio::buffer(pong), ec);
                s.close(ec);
            }
        }
        // 2. Telnet client
        {
            asio::error_code ec;
            asio::ip::tcp::socket s(srv_io);
            acceptor.accept(s, ec);
            if (!ec) {
                const unsigned char do_naws[] = {255, 253, 31, 'W', 'E', 'L', 'C', 'O', 'M', 'E', '\r', '\n'};
                asio::write(s, asio::buffer(do_naws), ec);
                char buf[64]{};
                (void)s.read_some(asio::buffer(buf), ec); // reads WILL NAWS + SB NAWS
                s.close(ec);
            }
        }
    });

    const std::string err = RunAsyncInHeadlessApp([port]() -> huxerui::Task<std::string> {
        auto unused = co_await pt::ConnectTcpAsync({
            .config = {.host = "127.0.0.1", .port = 1, .mode = pt::TcpMode::Raw, .connect_timeout_ms = 1000},
        });
        if (unused.Succeeded()) co_return "expected closed port to fail";

        // 1. Raw TCP loopback
        auto raw_res = co_await pt::ConnectTcpAsync({
            .config = {.host = "127.0.0.1", .port = port, .mode = pt::TcpMode::Raw, .local_echo = false, .crlf = true},
        });
        if (!raw_res.Succeeded()) co_return "Raw TCP connect failed: " + raw_res.Error().message;
        auto raw_backend = std::move(raw_res).Value();
        const std::string ping = "PING\r";
        huxerui::Bytes tx;
        for (char c : ping) tx.push_back(static_cast<std::byte>(c));
        auto wres = co_await raw_backend->WriteAsync(std::move(tx));
        if (!wres.Succeeded()) co_return "Raw TCP write failed";
        auto rres = co_await raw_backend->ReadAsync(256);
        if (!rres.Succeeded() || !std::holds_alternative<huxerui::Bytes>(rres.Value())) {
            co_return "Raw TCP read failed";
        }
        std::string got;
        for (std::byte b : std::get<huxerui::Bytes>(rres.Value())) got.push_back(static_cast<char>(b));
        if (got.find("RAW_PONG") == std::string::npos) co_return "Unexpected Raw TCP payload: " + got;
        (void)co_await raw_backend->CloseAsync();

        // 2. Telnet loopback
        auto tel_res = co_await pt::ConnectTcpAsync({
            .config = {.host = "127.0.0.1", .port = port, .mode = pt::TcpMode::Telnet},
            .initial_size = {.columns = 90, .rows = 30},
        });
        if (!tel_res.Succeeded()) co_return "Telnet connect failed: " + tel_res.Error().message;
        auto tel_backend = std::move(tel_res).Value();
        auto trres = co_await tel_backend->ReadAsync(256);
        if (!trres.Succeeded() || !std::holds_alternative<huxerui::Bytes>(trres.Value())) {
            co_return "Telnet read failed";
        }
        std::string tgot;
        for (std::byte b : std::get<huxerui::Bytes>(trres.Value())) tgot.push_back(static_cast<char>(b));
        if (tgot != "WELCOME\r\n") co_return "Expected stripped Telnet WELCOME, got: " + tgot;
        (void)co_await tel_backend->CloseAsync();

        co_return "";
    });

    asio::error_code close_ec;
    acceptor.close(close_ec);
    server_thread.join();
    expect(eq(err, std::string{}));
    expect(eq(server_seen, std::string("PING\r\n")));
}};

UTest container_and_wsl_discovery_parsers{
    "Container/WSL validation, discovery parsers, and launch specs work cleanly", [] {
        expect(!pt::ValidateContainerConfig({.container_name = ""}).ok);
        expect(pt::ValidateContainerConfig({.container_name = "app"}).ok);
        expect(!pt::ValidateWslConfig({.distro = ""}).ok);
        expect(pt::ValidateWslConfig({.distro = "Ubuntu"}).ok);

        const auto containers = pt::ParseContainerPsOutput(
            pt::ContainerRuntime::Docker,
            "a1b2c3\tweb_api\tnginx:alpine\tUp 2 hours\n"
            "\n"
            "d4e5f6\tredis_cache\tredis:7\tUp 5 minutes\r\n");
        expect(eq(containers.size(), std::size_t{2}));
        expect(containers[0].runtime == pt::ContainerRuntime::Docker);
        expect(eq(containers[0].id, std::string("a1b2c3")));
        expect(eq(containers[0].name, std::string("web_api")));
        expect(eq(containers[0].image, std::string("nginx:alpine")));
        expect(eq(containers[1].name, std::string("redis_cache")));

        // UTF-16LE BOM + "Ubuntu\r\nDebian\r\n"
        const std::string utf16_chars = "Ubuntu\r\nDebian\r\n";
        std::vector<std::byte> utf16_le{std::byte{0xFF}, std::byte{0xFE}};
        for (char c : utf16_chars) {
            utf16_le.push_back(static_cast<std::byte>(c));
            utf16_le.push_back(std::byte{0});
        }
        const auto distros = pt::ParseWslListOutput(utf16_le);
        expect(eq(distros.size(), std::size_t{2}));
        expect(eq(distros[0], std::string("Ubuntu")));
        expect(eq(distros[1], std::string("Debian")));

        // Plain UTF-8 fallback
        const std::string utf8_raw = "Arch\nAlpine\r\n";
        std::vector<std::byte> utf8_bytes;
        for (char c : utf8_raw) utf8_bytes.push_back(static_cast<std::byte>(c));
        const auto utf8_distros = pt::ParseWslListOutput(utf8_bytes);
        expect(eq(utf8_distros.size(), std::size_t{2}));
        expect(eq(utf8_distros[0], std::string("Arch")));
        expect(eq(utf8_distros[1], std::string("Alpine")));

        const auto ctr_spec = pt::BuildContainerExecSpec({
            .runtime = pt::ContainerRuntime::Podman,
            .container_name = "web_api",
            .shell = "/bin/bash",
        });
        expect(eq(ctr_spec.executable, std::string("podman")));
        expect(ctr_spec.arguments == std::vector<std::string>{"exec", "-it", "web_api", "/bin/bash"});

        const auto ctr_args_spec = pt::BuildContainerExecSpec({
            .runtime = pt::ContainerRuntime::Docker,
            .container_name = "app",
            .shell = "/bin/sh -l -c 'echo hi'",
        });
        expect(ctr_args_spec.arguments == std::vector<std::string>{"exec", "-it", "app", "/bin/sh", "-l", "-c", "echo hi"});

        const auto ctr_blank_spec = pt::BuildContainerExecSpec({
            .runtime = pt::ContainerRuntime::Docker,
            .container_name = "app",
            .shell = "   ",
        });
        expect(ctr_blank_spec.arguments == std::vector<std::string>{"exec", "-it", "app", "/bin/sh"});

        const auto wsl_spec = pt::BuildWslLaunchSpec({
            .distro = "Ubuntu-24.04",
            .login_account = "farna",
        });
        expect(eq(wsl_spec.executable, std::string("wsl.exe")));
        expect(wsl_spec.arguments == std::vector<std::string>{"-d", "Ubuntu-24.04", "-u", "farna"});

        expect(eq(
            pt::FormatWslCommandLine({.distro = "fedora45"}),
            std::string("wsl.exe -d fedora45")));
        expect(eq(
            pt::FormatWslCommandLine({.distro = "Ubuntu-24.04", .login_account = "farna"}),
            std::string("wsl.exe -d Ubuntu-24.04 -u farna")));
        expect(eq(
            pt::FormatWslCommandLine({.distro = "My Distro", .login_account = "dev"}),
            std::string("wsl.exe -d \"My Distro\" -u dev")));
    }};

UTest unix_socket_config_and_loopback{
    "ValidateUnixSocketConfig and ConnectUnixSocketAsync handle validation and loopback", [] {
        expect(!pt::ValidateUnixSocketConfig({.socket_path = ""}).ok);
        expect(!pt::ValidateUnixSocketConfig({.socket_path = std::string(120, 'a')}).ok);
        expect(pt::ValidateUnixSocketConfig({.socket_path = "/tmp/paniterm.sock"}).ok);

#if !defined(_WIN32)
        const std::string sock_path = "/tmp/paniterm_test_unix_" + std::to_string(::getpid()) + ".sock";
        ::unlink(sock_path.c_str());

        const int listen_fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        expect(listen_fd >= 0);
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        std::strncpy(addr.sun_path, sock_path.c_str(), sizeof(addr.sun_path) - 1);
        const int bind_rc = ::bind(listen_fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
        const int listen_rc = ::listen(listen_fd, 1);
        expect(eq(bind_rc, 0));
        expect(eq(listen_rc, 0));

        std::string server_seen;
        std::thread srv_thread([&] {
            const int conn_fd = ::accept(listen_fd, nullptr, nullptr);
            if (conn_fd >= 0) {
                char buf[64]{};
                const ssize_t n = ::recv(conn_fd, buf, sizeof(buf), 0);
                if (n > 0) server_seen.assign(buf, static_cast<std::size_t>(n));
                const char reply[] = "UNIX_PONG\r\n";
                (void)::send(conn_fd, reply, sizeof(reply) - 1, 0);
                ::close(conn_fd);
            }
            ::close(listen_fd);
        });

        const std::string err = RunAsyncInHeadlessApp([sock_path]() -> huxerui::Task<std::string> {
            auto missing = co_await pt::ConnectUnixSocketAsync({
                .socket_path = "/tmp/paniterm_nonexistent_test.sock",
                .connect_timeout_ms = 1000,
            });
            if (missing.Succeeded()) co_return "expected nonexistent unix socket to fail";

            auto res = co_await pt::ConnectUnixSocketAsync({
                .socket_path = sock_path,
                .connect_timeout_ms = 2000,
                .local_echo = false,
                .crlf = true,
            });
            if (!res.Succeeded()) co_return "Unix socket connect failed: " + res.Error().message;
            auto backend = std::move(res).Value();
            huxerui::Bytes tx;
            for (char c : std::string_view("HELLO\r")) tx.push_back(static_cast<std::byte>(c));
            auto wres = co_await backend->WriteAsync(std::move(tx));
            if (!wres.Succeeded()) co_return "Unix socket write failed";
            auto rres = co_await backend->ReadAsync(256);
            if (!rres.Succeeded() || !std::holds_alternative<huxerui::Bytes>(rres.Value())) {
                co_return "Unix socket read failed";
            }
            std::string got;
            for (std::byte b : std::get<huxerui::Bytes>(rres.Value())) got.push_back(static_cast<char>(b));
            (void)co_await backend->CloseAsync();
            if (got.find("UNIX_PONG") == std::string::npos) co_return "Unexpected UNIX read: " + got;
            co_return "";
        });

        srv_thread.join();
        ::unlink(sock_path.c_str());
        expect(eq(err, std::string{}));
        expect(eq(server_seen, std::string("HELLO\r\n")));
#endif
    }};

UTest tls_loopback_cert_and_io{"ConnectTcpAsync TLS enforces cert callback and exchanges encrypted bytes", [] {
    mbedtls_entropy_context entropy{};
    mbedtls_ctr_drbg_context ctr_drbg{};
    mbedtls_pk_context key{};
    mbedtls_x509write_cert crt_write{};
    mbedtls_x509_crt srv_cert{};
    mbedtls_ssl_config srv_conf{};

    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&ctr_drbg);
    mbedtls_pk_init(&key);
    mbedtls_x509write_crt_init(&crt_write);
    mbedtls_x509_crt_init(&srv_cert);
    mbedtls_ssl_config_init(&srv_conf);

    const char* pers = "paniterm_tls_test_srv";
    expect(eq(mbedtls_ctr_drbg_seed(
        &ctr_drbg, mbedtls_entropy_func, &entropy,
        reinterpret_cast<const unsigned char*>(pers), std::strlen(pers)), 0));
    expect(eq(mbedtls_pk_setup(&key, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)), 0));
    expect(eq(mbedtls_ecp_gen_key(
        MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(key), mbedtls_ctr_drbg_random, &ctr_drbg), 0));

    mbedtls_x509write_crt_set_version(&crt_write, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&crt_write, MBEDTLS_MD_SHA256);
    mbedtls_x509write_crt_set_subject_key(&crt_write, &key);
    mbedtls_x509write_crt_set_issuer_key(&crt_write, &key);
    expect(eq(mbedtls_x509write_crt_set_subject_name(&crt_write, "CN=127.0.0.1"), 0));
    expect(eq(mbedtls_x509write_crt_set_issuer_name(&crt_write, "CN=127.0.0.1"), 0));
    unsigned char serial[] = {0x01};
    expect(eq(mbedtls_x509write_crt_set_serial_raw(&crt_write, serial, sizeof(serial)), 0));
    expect(eq(mbedtls_x509write_crt_set_validity(&crt_write, "20200101000000", "20351231235959"), 0));

    std::vector<unsigned char> der(4096, 0);
    const int der_len = mbedtls_x509write_crt_der(
        &crt_write, der.data(), der.size(), mbedtls_ctr_drbg_random, &ctr_drbg);
    expect(der_len > 0);
    expect(eq(mbedtls_x509_crt_parse_der(
        &srv_cert, der.data() + der.size() - static_cast<std::size_t>(der_len),
        static_cast<std::size_t>(der_len)), 0));

    expect(eq(mbedtls_ssl_config_defaults(
        &srv_conf, MBEDTLS_SSL_IS_SERVER, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT), 0));
    mbedtls_ssl_conf_rng(&srv_conf, mbedtls_ctr_drbg_random, &ctr_drbg);
    expect(eq(mbedtls_ssl_conf_own_cert(&srv_conf, &srv_cert, &key), 0));

    asio::io_context srv_io;
    asio::ip::tcp::acceptor acceptor(srv_io, asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), 0));
    const std::uint16_t port = acceptor.local_endpoint().port();

    auto bio_send = [](void* ctx, const unsigned char* buf, std::size_t len) -> int {
        auto* s = static_cast<asio::ip::tcp::socket*>(ctx);
        asio::error_code ec;
        const std::size_t n = s->write_some(asio::buffer(buf, len), ec);
        return ec ? -1 : static_cast<int>(n);
    };
    auto bio_recv = [](void* ctx, unsigned char* buf, std::size_t len) -> int {
        auto* s = static_cast<asio::ip::tcp::socket*>(ctx);
        asio::error_code ec;
        const std::size_t n = s->read_some(asio::buffer(buf, len), ec);
        if (ec == asio::error::eof) return 0;
        return ec ? -1 : static_cast<int>(n);
    };

    std::string server_seen;
    std::thread server_thread([&] {
        for (int attempt = 0; attempt < 2; ++attempt) {
            asio::error_code ec;
            asio::ip::tcp::socket sock(srv_io);
            acceptor.accept(sock, ec);
            if (ec) break;
            mbedtls_ssl_context ssl{};
            mbedtls_ssl_init(&ssl);
            if (mbedtls_ssl_setup(&ssl, &srv_conf) == 0) {
                mbedtls_ssl_set_bio(&ssl, &sock, bio_send, bio_recv, nullptr);
                int rc = 0;
                while ((rc = mbedtls_ssl_handshake(&ssl)) == MBEDTLS_ERR_SSL_WANT_READ ||
                       rc == MBEDTLS_ERR_SSL_WANT_WRITE) {}
                if (rc == 0 && attempt == 1) {
                    unsigned char buf[64]{};
                    const int n = mbedtls_ssl_read(&ssl, buf, sizeof(buf));
                    if (n > 0) {
                        server_seen.assign(reinterpret_cast<const char*>(buf), static_cast<std::size_t>(n));
                        const unsigned char pong[] = "TLS_PONG\r\n";
                        (void)mbedtls_ssl_write(&ssl, pong, sizeof(pong) - 1);
                    }
                    (void)mbedtls_ssl_close_notify(&ssl);
                }
            }
            mbedtls_ssl_free(&ssl);
            sock.close(ec);
        }
    });

    std::string seen_fp;
    std::string seen_reason;
    const std::string err = RunAsyncInHeadlessApp([port, &seen_fp, &seen_reason]() -> huxerui::Task<std::string> {
        // 1) Self-signed cert rejected by callback under strict_tls=true
        auto rej = co_await pt::ConnectTcpAsync({
            .config = {.host = "127.0.0.1", .port = port, .mode = pt::TcpMode::Tls, .strict_tls = true},
            .on_tls_cert = [&seen_fp, &seen_reason](pt::TlsCertChallenge ch) -> huxerui::Task<bool> {
                seen_fp = ch.sha256_fingerprint;
                seen_reason = ch.verify_error;
                co_return false;
            },
        });
        if (rej.Succeeded()) co_return "expected strict TLS rejection to fail";

        // 2) Accepted by callback -> encrypted round-trip
        auto ok = co_await pt::ConnectTcpAsync({
            .config = {.host = "127.0.0.1", .port = port, .mode = pt::TcpMode::Tls, .crlf = true, .strict_tls = true},
            .on_tls_cert = [](pt::TlsCertChallenge) -> huxerui::Task<bool> { co_return true; },
        });
        if (!ok.Succeeded()) co_return "TLS connect failed: " + ok.Error().message;
        auto backend = std::move(ok).Value();

        huxerui::Bytes tx;
        for (char c : std::string_view("TLS_PING\r")) tx.push_back(static_cast<std::byte>(c));
        auto wres = co_await backend->WriteAsync(std::move(tx));
        if (!wres.Succeeded()) co_return "TLS write failed: " + wres.Error().message;

        auto rres = co_await backend->ReadAsync(256);
        if (!rres.Succeeded() || !std::holds_alternative<huxerui::Bytes>(rres.Value())) {
            co_return "TLS read failed";
        }
        std::string got;
        for (std::byte b : std::get<huxerui::Bytes>(rres.Value())) got.push_back(static_cast<char>(b));
        (void)co_await backend->CloseAsync();
        if (got.find("TLS_PONG") == std::string::npos) co_return "Unexpected TLS reply: " + got;
        co_return "";
    });

    asio::error_code close_ec;
    acceptor.close(close_ec);
    server_thread.join();
    mbedtls_ssl_config_free(&srv_conf);
    mbedtls_x509_crt_free(&srv_cert);
    mbedtls_x509write_crt_free(&crt_write);
    mbedtls_pk_free(&key);
    mbedtls_ctr_drbg_free(&ctr_drbg);
    mbedtls_entropy_free(&entropy);

    expect(eq(err, std::string{}));
    expect(seen_fp.starts_with("SHA256:"));
    expect(!seen_reason.empty());
    expect(eq(server_seen, std::string("TLS_PING\r\n")));
}};

UTest stream_local_echo_and_peer_disconnect_write{
    "BuildLocalEchoBytes filters VT/CRLF cleanly and StreamBackend WriteAsync fails after peer EOF", [] {
        auto to_bytes = [](std::string_view s) {
            std::vector<std::byte> b;
            for (char ch : s) b.push_back(static_cast<std::byte>(ch));
            return b;
        };
        auto to_str = [](std::span<const std::byte> b) {
            std::string s;
            for (std::byte v : b) s.push_back(static_cast<char>(v));
            return s;
        };

        // CRLF 仅回显单个 \r\n，CSI 与 OSC 序列被过滤
        const auto echo1 = pt::detail::BuildLocalEchoBytes(to_bytes("ab\r\n\x1b[31mhi\x1b]0;title\x07\x7f"));
        expect(eq(to_str(echo1), std::string("ab\r\nhi\b \b")));

        // 对端连接建立后立即关闭，客户端确认 EOF 后 WriteAsync 必须立即失败而不是永久挂起
        asio::io_context srv_io;
        asio::ip::tcp::acceptor acceptor(srv_io, asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), 0));
        const std::uint16_t port = acceptor.local_endpoint().port();
        std::thread srv_thread([&] {
            asio::error_code ec;
            asio::ip::tcp::socket s(srv_io);
            acceptor.accept(s, ec);
            if (!ec) s.close(ec);
        });

        const std::string err = RunAsyncInHeadlessApp([port]() -> huxerui::Task<std::string> {
            auto res = co_await pt::ConnectTcpAsync({
                .config = {.host = "127.0.0.1", .port = port, .mode = pt::TcpMode::Raw},
            });
            if (!res.Succeeded()) co_return "connect failed: " + res.Error().message;
            auto backend = std::move(res).Value();
            auto rres = co_await backend->ReadAsync(64);
            if (!rres.Succeeded() || !std::holds_alternative<ht::TerminalExit>(rres.Value())) {
                (void)co_await backend->CloseAsync();
                co_return "expected peer TerminalExit";
            }
            huxerui::Bytes payload{std::byte{'x'}};
            auto wres = co_await backend->WriteAsync(std::move(payload));
            (void)co_await backend->CloseAsync();
            if (wres.Succeeded()) co_return "expected WriteAsync to fail after peer disconnect";
            co_return "";
        });

        asio::error_code close_ec;
        acceptor.close(close_ec);
        srv_thread.join();
        expect(eq(err, std::string{}));
    }};

UTest wsl_connect_validation_and_platform{
    "ConnectWslAsync validates config and reports platform support", [] {
        const std::string err = RunAsyncInHeadlessApp([]() -> huxerui::Task<std::string> {
            auto empty_res = co_await pt::ConnectWslAsync({.distro = ""});
            if (empty_res.Succeeded() ||
                empty_res.Error().code != ht::TerminalErrorCode::InvalidConfiguration) {
                co_return "expected InvalidConfiguration for empty distro";
            }
            auto ctrl_res = co_await pt::ConnectWslAsync({.distro = "fedora45\nwhoami"});
            if (ctrl_res.Succeeded() ||
                ctrl_res.Error().code != ht::TerminalErrorCode::InvalidConfiguration) {
                co_return "expected InvalidConfiguration for control char";
            }
#if !defined(_WIN32)
            auto non_win = co_await pt::ConnectWslAsync({.distro = "fedora45"});
            if (non_win.Succeeded() ||
                non_win.Error().code != ht::TerminalErrorCode::Unsupported) {
                co_return "expected Unsupported on non-Windows";
            }
#endif
            co_return "";
        });
        expect(eq(err, std::string{}));
    }};

UTest transport_local_shell_discovery{"DiscoverLocalShells discovers unique host interactive shells cleanly", [] {
    const auto shells = pt::DiscoverLocalShells();
    expect(!shells.empty());
    std::unordered_set<std::string> paths;
    for (const auto& s : shells) {
        expect(!s.name.empty());
        expect(!s.path.empty());
        expect(paths.insert(s.path).second);
    }
}};

UTest transport_cursor_mode_rewrite_and_live_push{
    "CursorModeBackend emits default DECSCUSR, rewrites reset sequences across chunks, and pushes live changes", [] {
        std::string tail;
        expect(eq(
            pt::RewriteDefaultCursorReset("hi\x1b[0 qok\x1b[ q\x1b[2 q!", ps::TerminalCursorStyle::Bar, tail),
            std::string("hi\x1b[6 qok\x1b[6 q\x1b[2 q!")));
        expect(tail.empty());

        // 跨分片边界的 \x1b[0 q 应无缝重组改写
        const std::string p1 = pt::RewriteDefaultCursorReset("abc\x1b[0", ps::TerminalCursorStyle::Underline, tail);
        expect(eq(p1, std::string("abc")));
        expect(eq(tail, std::string("\x1b[0")));
        const std::string p2 = pt::RewriteDefaultCursorReset(" qdef", ps::TerminalCursorStyle::Underline, tail);
        expect(eq(p2, std::string("\x1b[4 qdef")));
        expect(tail.empty());

        struct BlockingMockBackend final : public ht::TerminalBackend {
            std::mutex m;
            std::optional<huxerui::CallbackCompletion<ht::TerminalResult<ht::TerminalRead>>> pending;
            bool closed = false;

            huxerui::Task<ht::TerminalResult<ht::TerminalRead>> ReadAsync(std::size_t) override {
                co_return co_await huxerui::AwaitCallback<ht::TerminalResult<ht::TerminalRead>>(
                    [this](huxerui::CallbackCompletion<ht::TerminalResult<ht::TerminalRead>> done) {
                        std::lock_guard lock(m);
                        if (closed) {
                            done.Complete(ht::TerminalResult<ht::TerminalRead>::Failure({
                                .code = ht::TerminalErrorCode::Closed,
                                .message = "closed",
                            }));
                            return std::function<void()>{};
                        }
                        pending.emplace(std::move(done));
                        return std::function<void()>{};
                    });
            }
            huxerui::Task<ht::TerminalResult<void>> WriteAsync(huxerui::Bytes) override {
                co_return ht::TerminalResult<void>::Success();
            }
            huxerui::Task<ht::TerminalResult<void>> ResizeAsync(ht::TerminalSize) override {
                co_return ht::TerminalResult<void>::Success();
            }
            huxerui::Task<ht::TerminalResult<void>> CloseAsync() override {
                std::optional<huxerui::CallbackCompletion<ht::TerminalResult<ht::TerminalRead>>> cb;
                {
                    std::lock_guard lock(m);
                    closed = true;
                    cb = std::move(pending);
                    pending.reset();
                }
                if (cb) {
                    cb->Complete(ht::TerminalResult<ht::TerminalRead>::Failure({
                        .code = ht::TerminalErrorCode::Closed,
                        .message = "closed",
                    }));
                }
                co_return ht::TerminalResult<void>::Success();
            }
        };

        pt::SetGlobalTerminalCursorStyle(ps::TerminalCursorStyle::Bar);
        const std::string err = RunAsyncInHeadlessApp([]() -> huxerui::Task<std::string> {
            const auto tasks = huxerui::UseApplicationTaskScope();
            auto wrapped = pt::WrapTerminalBackendWithCursorMode(
                std::make_unique<BlockingMockBackend>(), tasks);

            auto first = co_await wrapped->ReadAsync(256);
            if (!first.Succeeded() || !std::holds_alternative<huxerui::Bytes>(first.Value())) {
                co_return "expected initial cursor escape sequence";
            }
            const auto& b1 = std::get<huxerui::Bytes>(first.Value());
            const std::string s1(reinterpret_cast<const char*>(b1.data()), b1.size());
            if (s1 != "\x1b[6 q") co_return "expected Bar sequence, got: " + s1;

            // 空闲挂起读期间切换全局光标模式，应立即唤醒并推送新序列
            tasks.Launch([]() -> huxerui::Task<void> {
                co_await huxerui::Delay(std::chrono::milliseconds(15));
                pt::SetGlobalTerminalCursorStyle(ps::TerminalCursorStyle::Underline);
            });
            auto second = co_await wrapped->ReadAsync(256);
            (void)co_await wrapped->CloseAsync();
            if (!second.Succeeded() || !std::holds_alternative<huxerui::Bytes>(second.Value())) {
                co_return "expected live cursor switch sequence";
            }
            const auto& b2 = std::get<huxerui::Bytes>(second.Value());
            const std::string s2(reinterpret_cast<const char*>(b2.data()), b2.size());
            if (s2 != "\x1b[4 q") co_return "expected Underline sequence, got: " + s2;
            co_return "";
        });
        pt::SetGlobalTerminalCursorStyle(ps::TerminalCursorStyle::Bar);
        expect(eq(err, std::string{}));
    }};
