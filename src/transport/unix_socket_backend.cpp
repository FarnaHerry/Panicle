module;

#include <asio/buffer.hpp>
#include <asio/error.hpp>
#include <asio/executor_work_guard.hpp>
#include <asio/io_context.hpp>
#include <asio/local/stream_protocol.hpp>
#include <asio/post.hpp>
#include <asio/steady_timer.hpp>
#include <asio/write.hpp>

module panicle.transport;

import std;
import huxerui;
import huxerui.terminal;
import panicle.transport.detail;

namespace panicle::transport {

namespace ht = huxerui::terminal;

ValidationResult ValidateUnixSocketConfig(const UnixSocketConfig& config) {
    if (config.socket_path.empty()) {
        return {.ok = false, .error = "Socket path cannot be empty"};
    }
    if (config.socket_path.size() >= 107) {
        return {.ok = false, .error = "Socket path exceeds 107-byte AF_UNIX limit"};
    }
    return {.ok = true};
}

namespace {

#if defined(ASIO_HAS_LOCAL_SOCKETS)

struct UnixSocketOwner {
    asio::io_context io;
    std::optional<asio::executor_work_guard<asio::io_context::executor_type>> work;
    asio::local::stream_protocol::socket sock;
    std::thread worker;

    UnixSocketOwner() : sock(io) {}

    void StartWorker() {
        if (worker.joinable()) return;
        io.restart();
        work.emplace(asio::make_work_guard(io));
        worker = std::thread([this] { io.run(); });
    }

    ~UnixSocketOwner() {
        asio::error_code ec;
        if (sock.is_open()) {
            sock.cancel(ec);
            sock.close(ec);
        }
        work.reset();
        io.stop();
        if (worker.joinable()) {
            if (worker.get_id() == std::this_thread::get_id()) {
                worker.detach();
            } else {
                worker.join();
            }
        }
    }
};

struct QueuedUnixWrite {
    std::vector<std::byte> data;
    std::function<void(std::error_code, std::size_t)> on_done;
};

class UnixSocketAdapter final : public detail::ByteStreamAdapter {
public:
    explicit UnixSocketAdapter(std::unique_ptr<UnixSocketOwner> owner)
        : owner_(std::move(owner)) {
        owner_->StartWorker();
    }

    ~UnixSocketAdapter() override {
        CloseSync();
    }

    void PostTask(std::function<void()> task) override {
        asio::post(owner_->io, std::move(task));
    }

    void AsyncReadSome(
        std::span<std::byte> buffer,
        std::function<void(std::error_code, std::size_t)> on_done) override {
        owner_->sock.async_read_some(
            asio::buffer(buffer.data(), buffer.size()),
            [cb = std::move(on_done)](const asio::error_code& ec, std::size_t n) mutable {
                cb(ec, n);
            });
    }

    void AsyncWrite(
        std::span<const std::byte> data,
        std::function<void(std::error_code, std::size_t)> on_done) override {
        write_queue_.push_back(QueuedUnixWrite{
            .data = {data.begin(), data.end()},
            .on_done = std::move(on_done),
        });
        FlushWriteQueue();
    }

    void CloseSync() override {
        closed_ = true;
        asio::error_code ec;
        if (owner_->sock.is_open()) {
            owner_->sock.shutdown(asio::local::stream_protocol::socket::shutdown_both, ec);
            owner_->sock.close(ec);
        }
        while (!write_queue_.empty()) {
            auto q = std::move(write_queue_.front());
            write_queue_.pop_front();
            if (q.on_done) q.on_done(std::make_error_code(std::errc::operation_canceled), 0);
        }
    }

private:
    void FlushWriteQueue() {
        if (closed_ || writing_ || write_queue_.empty()) return;
        writing_ = true;
        auto item = std::make_shared<QueuedUnixWrite>(std::move(write_queue_.front()));
        write_queue_.pop_front();
        asio::async_write(
            owner_->sock,
            asio::buffer(item->data.data(), item->data.size()),
            [this, item](const asio::error_code& ec, std::size_t n) {
                writing_ = false;
                if (item->on_done) item->on_done(ec, n);
                if (!ec && !closed_) FlushWriteQueue();
            });
    }

    std::unique_ptr<UnixSocketOwner> owner_;
    std::deque<QueuedUnixWrite> write_queue_;
    bool writing_ = false;
    bool closed_ = false;
};

#endif // defined(ASIO_HAS_LOCAL_SOCKETS)

} // namespace

huxerui::Task<ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>>
ConnectUnixSocketAsync(UnixSocketConfig config) {
    const auto valid = ValidateUnixSocketConfig(config);
    if (!valid.ok) {
        co_return ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Failure({
            .code = ht::TerminalErrorCode::InvalidConfiguration,
            .message = valid.error,
        });
    }

#if !defined(ASIO_HAS_LOCAL_SOCKETS)
    co_return ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Failure({
        .code = ht::TerminalErrorCode::Unsupported,
        .message = "Unix domain sockets are not supported on this platform",
    });
#else
    auto sock_res = co_await huxerui::AwaitCallback<ht::TerminalResult<std::unique_ptr<UnixSocketOwner>>>(
        [path = config.socket_path, timeout_ms = config.connect_timeout_ms](
            huxerui::CallbackCompletion<ht::TerminalResult<std::unique_ptr<UnixSocketOwner>>> done) mutable {
            auto owner = std::make_shared<std::unique_ptr<UnixSocketOwner>>(std::make_unique<UnixSocketOwner>());
            auto cancelled = std::make_shared<std::atomic<bool>>(false);

            std::thread([owner, cancelled, path = std::move(path), timeout_ms, done = std::move(done)]() mutable {
                auto& raw = **owner;
                asio::steady_timer timer(raw.io);
                timer.expires_after(std::chrono::milliseconds(std::max(1000, timeout_ms)));
                bool timed_out = false;
                bool connect_done = false;
                asio::error_code connect_ec;

                timer.async_wait([&](const asio::error_code& tec) {
                    if (!tec && !connect_done) {
                        timed_out = true;
                        asio::error_code ignored;
                        raw.sock.close(ignored);
                    }
                });

                asio::local::stream_protocol::endpoint ep(path);
                raw.sock.async_connect(ep, [&](const asio::error_code& cec) {
                    connect_done = true;
                    connect_ec = cec;
                    timer.cancel();
                });

                raw.io.run();
                if (cancelled->load(std::memory_order_acquire)) {
                    return;
                }
                raw.io.restart();
                if (timed_out) {
                    done.Complete(ht::TerminalResult<std::unique_ptr<UnixSocketOwner>>::Failure({
                        .code = ht::TerminalErrorCode::StartFailed,
                        .message = "Connection timed out",
                    }));
                    return;
                }
                if (connect_ec) {
                    done.Complete(ht::TerminalResult<std::unique_ptr<UnixSocketOwner>>::Failure({
                        .code = ht::TerminalErrorCode::StartFailed,
                        .message = connect_ec.message(),
                    }));
                    return;
                }
                done.Complete(ht::TerminalResult<std::unique_ptr<UnixSocketOwner>>::Success(std::move(*owner)));
            }).detach();

            return [owner, cancelled] {
                cancelled->store(true, std::memory_order_release);
                if (*owner) {
                    asio::post((*owner)->io, [o = owner->get()] {
                        asio::error_code ignored;
                        o->sock.close(ignored);
                    });
                }
            };
        });

    if (!sock_res.Succeeded()) {
        co_return ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Failure(sock_res.Error());
    }
    auto adapter = std::make_unique<UnixSocketAdapter>(std::move(sock_res).Value());
    co_return ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Success(
        detail::CreateStreamTerminalBackend(
            std::move(adapter),
            {.local_echo = config.local_echo, .crlf = config.crlf}));
#endif
}

} // namespace panicle::transport
