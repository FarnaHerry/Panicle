import std;
import asio;
import huxerui;
import huxerui.terminal;
import mcpplibs.mtest;
import panicle.ssh;

using namespace mcpplibs::mtest;
namespace pssh = panicle::ssh;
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
