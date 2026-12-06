#if !defined(_WIN32)
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#endif
#if defined(__linux__)
#include <pty.h>
#include <stdlib.h>
#include <termios.h>
#include <unistd.h>
#elif defined(__APPLE__)
#include <stdlib.h>
#include <termios.h>
#include <unistd.h>
#include <util.h>
#endif

import std;
import asio;
import huxerui;
import huxerui.terminal;
import mcpplibs.mtest;
import paniterm.transport;

using namespace mcpplibs::mtest;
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
                [&state, coro = std::forward<Coro>(coro)](huxerui::ApplicationContext&) mutable {
                    const auto tasks = huxerui::UseApplicationTaskScope();
                    tasks.Launch([&state, coro = std::move(coro)]() mutable -> huxerui::Task<void> {
                        const std::string err = co_await coro();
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

UTest serial_config_validation{"ValidateSerialConfig checks port name, baud rate, and data bits", [] {
    expect(!pt::ValidateSerialConfig({}).ok);
    expect(!pt::ValidateSerialConfig({.port_name = "/dev/ttyUSB0", .baud_rate = 0}).ok);
    expect(!pt::ValidateSerialConfig({.port_name = "/dev/ttyUSB0", .baud_rate = 115200, .data_bits = 4}).ok);
    expect(!pt::ValidateSerialConfig({.port_name = "/dev/ttyUSB0", .baud_rate = 115200, .data_bits = 9}).ok);
    expect(pt::ValidateSerialConfig({.port_name = "/dev/ttyUSB0", .baud_rate = 115200, .data_bits = 8}).ok);
}};

UTest serial_port_discovery{"DiscoverSerialPorts enumerates without throwing", [] {
    const auto ports = pt::DiscoverSerialPorts();
    for (const auto& p : ports) {
        expect(!p.path.empty());
        expect(!p.label.empty());
    }
}};

UTest serial_async_connect_and_loopback{"ConnectSerialAsync handles invalid path and PTY loopback cleanly", [] {
    const std::string err = RunAsyncInHeadlessApp([]() -> huxerui::Task<std::string> {
        auto missing = co_await pt::ConnectSerialAsync({.port_name = "/dev/paniterm_nonexistent_tty_99"});
        if (missing.Succeeded()) co_return "expected nonexistent serial port to fail";

#if defined(__linux__) || defined(__APPLE__)
        int master_fd = -1;
        int slave_fd = -1;
        if (::openpty(&master_fd, &slave_fd, nullptr, nullptr, nullptr) != 0) {
            co_return "openpty failed";
        }
        struct termios tio{};
        if (::tcgetattr(slave_fd, &tio) == 0) {
            ::cfmakeraw(&tio);
            ::tcsetattr(slave_fd, TCSANOW, &tio);
        }
        const char* slave_name = ::ptsname(master_fd);
        const std::string port_path = slave_name != nullptr ? std::string(slave_name) : std::string{};
        if (port_path.empty()) {
            ::close(slave_fd);
            ::close(master_fd);
            co_return "ptsname returned empty";
        }

        auto conn = co_await pt::ConnectSerialAsync({
            .port_name = port_path,
            .baud_rate = 115200,
            .local_echo = false,
            .crlf = false,
        });
        if (!conn.Succeeded()) {
            ::close(slave_fd);
            ::close(master_fd);
            co_return "ConnectSerialAsync on PTY slave failed: " + conn.Error().message;
        }
        auto backend = std::move(conn).Value();

        const std::string tx_text = "AT+PING\n";
        huxerui::Bytes tx_bytes;
        for (char c : tx_text) tx_bytes.push_back(static_cast<std::byte>(c));
        auto write_res = co_await backend->WriteAsync(std::move(tx_bytes));
        if (!write_res.Succeeded()) {
            (void)co_await backend->CloseAsync();
            ::close(slave_fd);
            ::close(master_fd);
            co_return "serial WriteAsync failed: " + write_res.Error().message;
        }

        char master_buf[64]{};
        const ssize_t nread = ::read(master_fd, master_buf, sizeof(master_buf));
        if (nread <= 0 || std::string_view(master_buf, static_cast<std::size_t>(nread)).find("AT+PING") == std::string_view::npos) {
            (void)co_await backend->CloseAsync();
            ::close(slave_fd);
            ::close(master_fd);
            co_return "master PTY did not receive written serial payload";
        }

        const std::string rx_text = "OK\r\n";
        (void)::write(master_fd, rx_text.data(), rx_text.size());

        auto read_res = co_await backend->ReadAsync(256);
        if (!read_res.Succeeded() || !std::holds_alternative<huxerui::Bytes>(read_res.Value())) {
            (void)co_await backend->CloseAsync();
            ::close(slave_fd);
            ::close(master_fd);
            co_return "serial ReadAsync did not return payload";
        }
        const auto& got = std::get<huxerui::Bytes>(read_res.Value());
        std::string got_str;
        for (std::byte b : got) got_str.push_back(static_cast<char>(b));
        if (got_str.find("OK") == std::string::npos) {
            (void)co_await backend->CloseAsync();
            ::close(slave_fd);
            ::close(master_fd);
            co_return "unexpected serial read payload: " + got_str;
        }

        auto close_res = co_await backend->CloseAsync();
        ::close(slave_fd);
        ::close(master_fd);
        if (!close_res.Succeeded()) co_return "serial CloseAsync failed";
#endif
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

        const auto wsl_spec = pt::BuildWslLaunchSpec({
            .distro = "Ubuntu-24.04",
            .login_account = "farna",
        });
        expect(eq(wsl_spec.executable, std::string("wsl.exe")));
        expect(wsl_spec.arguments == std::vector<std::string>{"-d", "Ubuntu-24.04", "-u", "farna"});

        (void)pt::DiscoverContainers();
        (void)pt::DiscoverWslDistros();
    }};

UTest unix_socket_config_and_loopback{
    "ValidateUnixSocketConfig and ConnectUnixSocketAsync handle validation and loopback", [] {
        expect(!pt::ValidateUnixSocketConfig({.socket_path = ""}).ok);
        expect(!pt::ValidateUnixSocketConfig({.socket_path = std::string(120, 'a')}).ok);
        expect(pt::ValidateUnixSocketConfig({.socket_path = "/tmp/paniterm.sock"}).ok);

#if !defined(_WIN32)
        const std::string sock_path = "/tmp/paniterm_test_unix.sock";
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
