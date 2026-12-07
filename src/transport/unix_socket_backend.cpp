module;

#include <asio/buffer.hpp>
#include <asio/error.hpp>
#include <asio/executor_work_guard.hpp>
#include <asio/io_context.hpp>
#include <asio/local/stream_protocol.hpp>
#include <asio/post.hpp>
#include <asio/steady_timer.hpp>
#include <asio/write.hpp>

module paniterm.transport;

import std;
import huxerui;
import huxerui.terminal;
import paniterm.transport.detail;

namespace paniterm::transport {

namespace ht = huxerui::terminal;

ValidationResult ValidateUnixSocketConfig(const UnixSocketConfig& config) {
    if (config.socket_path.empty()) {
        return {.ok = false, .error = "Socket path cannot be empty"};
    }
#if defined(__APPLE__)
    constexpr std::size_t kMaxUnixPath = 104;
#else
    constexpr std::size_t kMaxUnixPath = 107;
#endif
    if (config.socket_path.size() >= kMaxUnixPath) {
        return {
            .ok = false,
            .error = "Socket path exceeds " + std::to_string(kMaxUnixPath) + "-byte AF_UNIX limit",
        };
    }
    return {.ok = true};
}

namespace {

#if defined(ASIO_HAS_LOCAL_SOCKETS)

struct UnixSocketOwner {
    asio::io_context io;
    std::optional<asio::executor_work_guard<asio::io_context::executor_type>> work;
    asio::local::stream_protocol::socket sock;

    UnixSocketOwner() : sock(io) {}

    void StopIo() {
        asio::error_code ec;
        if (sock.is_open()) {
            sock.cancel(ec);
            sock.close(ec);
        }
        work.reset();
        io.stop();
    }

    ~UnixSocketOwner() {
        StopIo();
    }
};

struct QueuedUnixWrite {
    std::vector<std::byte> data;
    std::function<void(std::error_code, std::size_t)> on_done;
};

struct UnixWriteState : std::enable_shared_from_this<UnixWriteState> {
    std::shared_ptr<UnixSocketOwner> owner;
    std::deque<QueuedUnixWrite> write_queue;
    bool writing = false;
    bool closed = false;

    explicit UnixWriteState(std::shared_ptr<UnixSocketOwner> in_owner) : owner(std::move(in_owner)) {}

    void FailRemaining(std::error_code ec) {
        while (!write_queue.empty()) {
            auto q = std::move(write_queue.front());
            write_queue.pop_front();
            if (q.on_done) q.on_done(ec, 0);
        }
    }

    void Flush() {
        if (closed || writing || write_queue.empty()) return;
        writing = true;
        auto item = std::make_shared<QueuedUnixWrite>(std::move(write_queue.front()));
        write_queue.pop_front();
        std::weak_ptr<UnixWriteState> weak = shared_from_this();
        asio::async_write(
            owner->sock,
            asio::buffer(item->data.data(), item->data.size()),
            [weak, item](const asio::error_code& ec, std::size_t n) {
                const auto self = weak.lock();
                if (!self) {
                    if (item->on_done) {
                        item->on_done(std::make_error_code(std::errc::operation_canceled), 0);
                    }
                    return;
                }
                self->writing = false;
                if (ec) {
                    self->FailRemaining(ec);
                    if (item->on_done) item->on_done(ec, n);
                    return;
                }
                if (item->on_done) item->on_done(ec, n);
                if (!self->closed) self->Flush();
            });
    }
};

class UnixSocketAdapter final : public detail::ByteStreamAdapter {
public:
    explicit UnixSocketAdapter(std::shared_ptr<UnixSocketOwner> owner)
        : owner_(std::move(owner)),
          write_state_(std::make_shared<UnixWriteState>(owner_)) {
        owner_->io.restart();
        owner_->work.emplace(asio::make_work_guard(owner_->io));
        worker_ = std::thread([o = owner_] { o->io.run(); });
    }

    ~UnixSocketAdapter() override {
        auto owner = owner_;
        auto ws = write_state_;
        if (worker_.joinable()) {
            if (worker_.get_id() == std::this_thread::get_id()) {
                CloseSync();
                if (owner) owner->StopIo();
                worker_.detach();
            } else {
                if (owner) {
                    asio::post(owner->io, [owner, ws] {
                        ws->closed = true;
                        asio::error_code ec;
                        if (owner->sock.is_open()) {
                            owner->sock.shutdown(asio::local::stream_protocol::socket::shutdown_both, ec);
                            owner->sock.close(ec);
                        }
                        ws->FailRemaining(std::make_error_code(std::errc::operation_canceled));
                        owner->StopIo();
                    });
                }
                worker_.join();
            }
        } else {
            CloseSync();
            if (owner) owner->StopIo();
        }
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
                if (ec == asio::error::eof) {
                    cb(detail::StreamEofError(), n);
                } else {
                    cb(ec, n);
                }
            });
    }

    void AsyncWrite(
        std::span<const std::byte> data,
        std::function<void(std::error_code, std::size_t)> on_done) override {
        if (write_state_->closed) {
            if (on_done) on_done(std::make_error_code(std::errc::operation_canceled), 0);
            return;
        }
        write_state_->write_queue.push_back(QueuedUnixWrite{
            .data = {data.begin(), data.end()},
            .on_done = std::move(on_done),
        });
        write_state_->Flush();
    }

    void CloseSync() override {
        write_state_->closed = true;
        asio::error_code ec;
        if (owner_->sock.is_open()) {
            owner_->sock.shutdown(asio::local::stream_protocol::socket::shutdown_both, ec);
            owner_->sock.close(ec);
        }
        write_state_->FailRemaining(std::make_error_code(std::errc::operation_canceled));
    }

private:
    std::shared_ptr<UnixSocketOwner> owner_;
    std::shared_ptr<UnixWriteState> write_state_;
    std::thread worker_;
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
    auto sock_res = co_await huxerui::AwaitCallback<ht::TerminalResult<std::shared_ptr<UnixSocketOwner>>>(
        [path = config.socket_path, timeout_ms = config.connect_timeout_ms](
            huxerui::CallbackCompletion<ht::TerminalResult<std::shared_ptr<UnixSocketOwner>>> done) mutable {
            auto owner = std::make_shared<UnixSocketOwner>();
            auto cancelled = std::make_shared<std::atomic<bool>>(false);

            std::thread([owner, cancelled, path = std::move(path), timeout_ms, done = std::move(done)]() mutable {
                auto& raw = *owner;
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
                    done.Complete(ht::TerminalResult<std::shared_ptr<UnixSocketOwner>>::Failure({
                        .code = ht::TerminalErrorCode::StartFailed,
                        .message = "Connection timed out",
                    }));
                    return;
                }
                if (connect_ec) {
                    done.Complete(ht::TerminalResult<std::shared_ptr<UnixSocketOwner>>::Failure({
                        .code = ht::TerminalErrorCode::StartFailed,
                        .message = connect_ec.message(),
                    }));
                    return;
                }
                done.Complete(ht::TerminalResult<std::shared_ptr<UnixSocketOwner>>::Success(std::move(owner)));
            }).detach();

            return [owner, cancelled] {
                cancelled->store(true, std::memory_order_release);
                asio::post(owner->io, [o = owner] {
                    asio::error_code ignored;
                    o->sock.close(ignored);
                });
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

} // namespace paniterm::transport
