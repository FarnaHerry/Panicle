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
import huxerui;
import huxerui.terminal;
import mcpplibs.mtest;
import panicle.transport;

using namespace mcpplibs::mtest;
namespace pt = panicle::transport;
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
        auto missing = co_await pt::ConnectSerialAsync({.port_name = "/dev/panicle_nonexistent_tty_99"});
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
