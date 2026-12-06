module;

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif
#include <libssh2.h>
#include <libssh2_sftp.h>

module paniterm.ssh.state;

import std;
import asio;
import huxerui;
import huxerui.terminal;
import paniterm.ssh;

namespace paniterm::ssh::detail {

namespace ht = huxerui::terminal;

namespace {

inline LIBSSH2_SESSION* Raw(OpaqueSession* s) noexcept { return reinterpret_cast<LIBSSH2_SESSION*>(s); }
inline LIBSSH2_CHANNEL* Raw(OpaqueChannel* c) noexcept { return reinterpret_cast<LIBSSH2_CHANNEL*>(c); }
inline LIBSSH2_SFTP* Raw(OpaqueSftp* s) noexcept { return reinterpret_cast<LIBSSH2_SFTP*>(s); }

std::once_flag g_libssh2_once;

} // namespace

SshConnectionState::SshConnectionState()
    : work(asio::make_work_guard(io)), sock(io), connect_timer(io) {}

SshConnectionState::~SshConnectionState() {
    ShutdownSync();
    if (worker.joinable()) {
        if (worker.get_id() == std::this_thread::get_id()) {
            worker.detach();
        } else {
            worker.join();
        }
    }
}

void SshConnectionState::StartWorker() {
    if (worker.joinable()) return;
    worker = std::thread([this] { io.run(); });
}

void SshConnectionState::ShutdownSync() {
    cancelled.store(true, std::memory_order_release);
    if (io.stopped()) {
        FreeChannel();
        FreeSftp();
        FreeSessionAndSocket();
        return;
    }
    if (worker.joinable() && worker.get_id() != std::this_thread::get_id()) {
        std::promise<void> done;
        auto fut = done.get_future();
        asio::post(io, [this, &done] {
            terminal_closed = true;
            sftp_closed = true;
            SettlePendingTerminalAsClosed("SSH session closed");
            sftp_tasks.clear();
            tunnel_open_tasks.clear();
            if (on_tunnels_shutdown) {
                auto cb = std::move(on_tunnels_shutdown);
                cb();
            }
            for (const auto& ch : forward_channels) {
                if (ch) ch->CloseSync();
            }
            forward_channels.clear();
            FreeChannel();
            FreeSftp();
            FreeSessionAndSocket();
            done.set_value();
        });
        fut.wait();
        work.reset();
        io.stop();
    } else {
        tunnel_open_tasks.clear();
        if (on_tunnels_shutdown) {
            auto cb = std::move(on_tunnels_shutdown);
            cb();
        }
        for (const auto& ch : forward_channels) {
            if (ch) ch->CloseSync();
        }
        forward_channels.clear();
        FreeChannel();
        FreeSftp();
        FreeSessionAndSocket();
        work.reset();
        io.stop();
    }
}

void SshConnectionState::FreeChannel() {
    if (channel != nullptr) {
        LIBSSH2_CHANNEL* ch = Raw(channel);
        (void)libssh2_channel_send_eof(ch);
        (void)libssh2_channel_close(ch);
        libssh2_channel_free(ch);
        channel = nullptr;
    }
}

void SshConnectionState::FreeSftp() {
    if (sftp != nullptr) {
        (void)libssh2_sftp_shutdown(Raw(sftp));
        sftp = nullptr;
    }
}

void SshConnectionState::FreeSessionAndSocket() {
    if (session != nullptr) {
        LIBSSH2_SESSION* raw = Raw(session);
        (void)libssh2_session_disconnect(raw, "Client closed session");
        libssh2_session_free(raw);
        session = nullptr;
    }
    asio::error_code ec;
    connect_timer.cancel();
    if (sock.is_open()) {
        sock.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
        sock.close(ec);
    }
    for (auto it = jump_tunnels.rbegin(); it != jump_tunnels.rend(); ++it) {
        if (*it) (*it)->CloseSync();
    }
    jump_tunnels.clear();
    session_closed = true;
}

void SshConnectionState::SettlePendingTerminalAsClosed(std::string_view reason) {
    const ht::TerminalError err{
        .code = ht::TerminalErrorCode::Closed,
        .message = std::string(reason),
    };
    if (pending_read) {
        auto r = std::move(*pending_read);
        pending_read.reset();
        r.done.Complete(ht::TerminalResult<ht::TerminalRead>::Failure(err));
    }
    while (!pending_writes.empty()) {
        auto w = std::move(pending_writes.front());
        pending_writes.pop_front();
        w.done.Complete(ht::TerminalResult<void>::Failure(err));
    }
    if (pending_resize) {
        auto rz = std::move(*pending_resize);
        pending_resize.reset();
        rz.done.Complete(ht::TerminalResult<void>::Failure(err));
    }
}

void SshConnectionState::MaybeCloseSessionIfIdle() {
    if (terminal_closed && sftp_closed && active_tunnel_listeners == 0 &&
        forward_channels.empty() && tunnel_open_tasks.empty() && !session_closed) {
        FreeSessionAndSocket();
    }
}

void SshConnectionState::BeginTerminalCloseOnWorker() {
    if (!terminal_closed) {
        terminal_closed = true;
        SettlePendingTerminalAsClosed("SSH session closed");
        FreeChannel();
        MaybeCloseSessionIfIdle();
    }
    if (pending_terminal_close) {
        auto c = std::move(*pending_terminal_close);
        pending_terminal_close.reset();
        c.Complete(ht::TerminalResult<void>::Success());
    }
}

void SshConnectionState::BeginSftpCloseOnWorker() {
    if (!sftp_closed) {
        sftp_closed = true;
        sftp_tasks.clear();
        FreeSftp();
        MaybeCloseSessionIfIdle();
    }
    if (pending_sftp_close) {
        auto c = std::move(*pending_sftp_close);
        pending_sftp_close.reset();
        c.Complete(ht::TerminalResult<void>::Success());
    }
}

void SshConnectionState::FailAll(ht::TerminalErrorCode code, std::string message) {
    if (session_closed) return;
    terminal_closed = true;
    sftp_closed = true;
    const ht::TerminalError err{.code = code, .message = std::move(message)};
    if (pending_read) {
        auto r = std::move(*pending_read);
        pending_read.reset();
        r.done.Complete(ht::TerminalResult<ht::TerminalRead>::Failure(err));
    }
    while (!pending_writes.empty()) {
        auto w = std::move(pending_writes.front());
        pending_writes.pop_front();
        w.done.Complete(ht::TerminalResult<void>::Failure(err));
    }
    if (pending_resize) {
        auto rz = std::move(*pending_resize);
        pending_resize.reset();
        rz.done.Complete(ht::TerminalResult<void>::Failure(err));
    }
    sftp_tasks.clear();
    tunnel_open_tasks.clear();
    if (on_tunnels_shutdown) {
        auto cb = std::move(on_tunnels_shutdown);
        cb();
    }
    for (const auto& ch : forward_channels) {
        if (ch) ch->CloseSync();
    }
    forward_channels.clear();
    FreeChannel();
    FreeSftp();
    FreeSessionAndSocket();
}

void SshConnectionState::ArmSocketWaits() {
    if (session_closed || session == nullptr || !sock.is_open()) return;
    bool tunnel_wants_read = false;
    for (const auto& ch : forward_channels) {
        if (ch && !ch->IsClosed() && ch->WantsSessionRead()) {
            tunnel_wants_read = true;
            break;
        }
    }
    const bool need_any =
        pending_read.has_value() || !pending_writes.empty() || pending_resize.has_value() ||
        !sftp_tasks.empty() || !tunnel_open_tasks.empty() || !forward_channels.empty();
    if (!need_any) return;

    const int dirs = libssh2_session_block_directions(Raw(session));
    const bool want_read = (dirs & LIBSSH2_SESSION_BLOCK_INBOUND) != 0 || pending_read.has_value() || tunnel_wants_read;
    const bool want_write = (dirs & LIBSSH2_SESSION_BLOCK_OUTBOUND) != 0;

    auto self = shared_from_this();
    if (want_read && !wait_read_armed) {
        wait_read_armed = true;
        sock.async_wait(asio::ip::tcp::socket::wait_read, [self](asio::error_code ec) {
            self->wait_read_armed = false;
            if (self->session_closed) return;
            if (ec && ec != asio::error::operation_aborted) {
                self->FailAll(ht::TerminalErrorCode::IoFailed, "Socket read wait failed: " + ec.message());
                return;
            }
            self->Pump();
        });
    }
    if (want_write && !wait_write_armed) {
        wait_write_armed = true;
        sock.async_wait(asio::ip::tcp::socket::wait_write, [self](asio::error_code ec) {
            self->wait_write_armed = false;
            if (self->session_closed) return;
            if (ec && ec != asio::error::operation_aborted) {
                self->FailAll(ht::TerminalErrorCode::IoFailed, "Socket write wait failed: " + ec.message());
                return;
            }
            self->Pump();
        });
    }
}

void SshConnectionState::Pump() {
    if (session_closed || session == nullptr) return;
    LIBSSH2_SESSION* raw_session = Raw(session);
    LIBSSH2_CHANNEL* raw_channel = Raw(channel);

    if (!terminal_closed && raw_channel != nullptr) {
        if (pending_resize) {
            const int rc = libssh2_channel_request_pty_size_ex(
                raw_channel, pending_resize->size.columns, pending_resize->size.rows, 0, 0);
            if (rc == 0) {
                auto rz = std::move(*pending_resize);
                pending_resize.reset();
                rz.done.Complete(ht::TerminalResult<void>::Success());
            } else if (rc != LIBSSH2_ERROR_EAGAIN) {
                auto rz = std::move(*pending_resize);
                pending_resize.reset();
                rz.done.Complete(ht::TerminalResult<void>::Failure({
                    .code = ht::TerminalErrorCode::IoFailed,
                    .message = "PTY resize failed: " + LastSessionError(session),
                }));
            }
        }

        while (!pending_writes.empty()) {
            auto& front = pending_writes.front();
            if (front.offset >= front.bytes.size()) {
                auto w = std::move(front);
                pending_writes.pop_front();
                w.done.Complete(ht::TerminalResult<void>::Success());
                continue;
            }
            const auto rc = libssh2_channel_write(
                raw_channel,
                reinterpret_cast<const char*>(front.bytes.data() + front.offset),
                front.bytes.size() - front.offset);
            if (rc > 0) {
                front.offset += static_cast<std::size_t>(rc);
                if (front.offset >= front.bytes.size()) {
                    auto w = std::move(front);
                    pending_writes.pop_front();
                    w.done.Complete(ht::TerminalResult<void>::Success());
                }
            } else if (rc == LIBSSH2_ERROR_EAGAIN) {
                break;
            } else {
                auto w = std::move(front);
                pending_writes.pop_front();
                w.done.Complete(ht::TerminalResult<void>::Failure({
                    .code = ht::TerminalErrorCode::IoFailed,
                    .message = "SSH write failed: " + LastSessionError(session),
                }));
            }
        }

        if (pending_read) {
            const std::size_t cap = std::max<std::size_t>(1, pending_read->max_bytes);
            huxerui::Bytes buf(cap);
            auto rc = libssh2_channel_read(raw_channel, reinterpret_cast<char*>(buf.data()), buf.size());
            if (rc <= 0 && rc != LIBSSH2_ERROR_EAGAIN) {
                const auto err_rc = libssh2_channel_read_stderr(
                    raw_channel, reinterpret_cast<char*>(buf.data()), buf.size());
                if (err_rc > 0) rc = err_rc;
            }
            if (rc > 0) {
                buf.resize(static_cast<std::size_t>(rc));
                auto r = std::move(*pending_read);
                pending_read.reset();
                r.done.Complete(ht::TerminalResult<ht::TerminalRead>::Success(std::move(buf)));
            } else if (rc != LIBSSH2_ERROR_EAGAIN) {
                if (libssh2_channel_eof(raw_channel) != 0 || rc == 0) {
                    const int exit_code = libssh2_channel_get_exit_status(raw_channel);
                    char* exit_sig = nullptr;
                    (void)libssh2_channel_get_exit_signal(
                        raw_channel, &exit_sig, nullptr, nullptr, nullptr, nullptr, nullptr);
                    ht::TerminalExit exit_info{
                        .reason = (exit_sig != nullptr)
                                      ? ht::TerminalExitReason::Signaled
                                      : ht::TerminalExitReason::Exited,
                        .code = exit_code,
                    };
                    if (exit_sig != nullptr) libssh2_free(raw_session, exit_sig);
                    auto r = std::move(*pending_read);
                    pending_read.reset();
                    r.done.Complete(ht::TerminalResult<ht::TerminalRead>::Success(exit_info));
                } else {
                    FailAll(ht::TerminalErrorCode::IoFailed, "SSH read failed: " + LastSessionError(session));
                    return;
                }
            }
        }
    }

    while (!sftp_closed && !sftp_tasks.empty()) {
        if (!sftp_tasks.front()()) {
            break;
        }
        sftp_tasks.pop_front();
    }

    while (!session_closed && !tunnel_open_tasks.empty()) {
        if (!tunnel_open_tasks.front()()) {
            break;
        }
        tunnel_open_tasks.pop_front();
    }

    if (!session_closed && !forward_channels.empty()) {
        const auto snapshot = forward_channels;
        for (const auto& ch : snapshot) {
            if (session_closed) break;
            if (ch && !ch->IsClosed()) ch->Pump();
        }
        std::erase_if(forward_channels, [](const auto& ch) { return !ch || ch->IsClosed(); });
        MaybeCloseSessionIfIdle();
    }

    ArmSocketWaits();
}

namespace {

class Libssh2Backend final : public ht::TerminalBackend {
public:
    explicit Libssh2Backend(std::shared_ptr<SshConnectionState> state) : state_(std::move(state)) {}

    ~Libssh2Backend() override {
        if (state_) {
            asio::post(state_->io, [state = state_] { state->BeginTerminalCloseOnWorker(); });
        }
    }

    huxerui::Task<ht::TerminalResult<ht::TerminalRead>> ReadAsync(std::size_t maximum_bytes) override {
        auto state = state_;
        co_return co_await huxerui::AwaitCallback<ht::TerminalResult<ht::TerminalRead>>(
            [state, maximum_bytes](huxerui::CallbackCompletion<ht::TerminalResult<ht::TerminalRead>> done) {
                asio::post(state->io, [state, maximum_bytes, done = std::move(done)]() mutable {
                    if (state->session_closed || state->terminal_closed || state->channel == nullptr) {
                        done.Complete(ht::TerminalResult<ht::TerminalRead>::Failure({
                            .code = ht::TerminalErrorCode::Closed,
                            .message = "SSH session is closed",
                        }));
                        return;
                    }
                    state->pending_read.emplace(PendingRead{
                        .max_bytes = maximum_bytes,
                        .done = std::move(done),
                    });
                    state->Pump();
                });
                return [state] {
                    asio::post(state->io, [state] { state->pending_read.reset(); });
                };
            });
    }

    huxerui::Task<ht::TerminalResult<void>> WriteAsync(huxerui::Bytes bytes) override {
        auto state = state_;
        co_return co_await huxerui::AwaitCallback<ht::TerminalResult<void>>(
            [state, bytes = std::move(bytes)](huxerui::CallbackCompletion<ht::TerminalResult<void>> done) mutable {
                asio::post(state->io, [state, bytes = std::move(bytes), done = std::move(done)]() mutable {
                    if (state->session_closed || state->terminal_closed || state->channel == nullptr) {
                        done.Complete(ht::TerminalResult<void>::Failure({
                            .code = ht::TerminalErrorCode::Closed,
                            .message = "SSH session is closed",
                        }));
                        return;
                    }
                    state->pending_writes.push_back(PendingWrite{
                        .bytes = std::move(bytes),
                        .offset = 0,
                        .done = std::move(done),
                    });
                    state->Pump();
                });
                return std::function<void()>{};
            });
    }

    huxerui::Task<ht::TerminalResult<void>> ResizeAsync(ht::TerminalSize size) override {
        auto state = state_;
        co_return co_await huxerui::AwaitCallback<ht::TerminalResult<void>>(
            [state, size](huxerui::CallbackCompletion<ht::TerminalResult<void>> done) {
                asio::post(state->io, [state, size, done = std::move(done)]() mutable {
                    if (state->session_closed || state->terminal_closed || state->channel == nullptr) {
                        done.Complete(ht::TerminalResult<void>::Failure({
                            .code = ht::TerminalErrorCode::Closed,
                            .message = "SSH session is closed",
                        }));
                        return;
                    }
                    state->pending_resize.emplace(PendingResize{
                        .size = size,
                        .done = std::move(done),
                    });
                    state->Pump();
                });
                return std::function<void()>{};
            });
    }

    huxerui::Task<ht::TerminalResult<void>> CloseAsync() override {
        auto state = state_;
        if (!state) co_return ht::TerminalResult<void>::Success();
        co_return co_await huxerui::AwaitCallback<ht::TerminalResult<void>>(
            [state](huxerui::CallbackCompletion<ht::TerminalResult<void>> done) {
                asio::post(state->io, [state, done = std::move(done)]() mutable {
                    state->pending_terminal_close = std::move(done);
                    state->BeginTerminalCloseOnWorker();
                });
                return std::function<void()>{};
            });
    }

private:
    std::shared_ptr<SshConnectionState> state_;
};

} // namespace

std::unique_ptr<ht::TerminalBackend> MakeLibssh2TerminalBackend(std::shared_ptr<SshConnectionState> state) {
    return std::make_unique<Libssh2Backend>(std::move(state));
}

void EnsureLibssh2Init() {
    std::call_once(g_libssh2_once, [] { (void)libssh2_init(0); });
}

std::string LastSessionError(OpaqueSession* session) {
    LIBSSH2_SESSION* raw = Raw(session);
    if (raw == nullptr) return "missing SSH session";
    char* msg = nullptr;
    int len = 0;
    libssh2_session_last_error(raw, &msg, &len, 0);
    if (msg != nullptr && len > 0) {
        return std::string(msg, static_cast<std::size_t>(len));
    }
    return "libssh2 error " + std::to_string(libssh2_session_last_errno(raw));
}

asio::awaitable<asio::error_code> WaitSessionIo(asio::ip::tcp::socket& sock, OpaqueSession* session) {
    const int dir = libssh2_session_block_directions(Raw(session));
    asio::error_code ec;
    if ((dir & LIBSSH2_SESSION_BLOCK_OUTBOUND) != 0 &&
        (dir & LIBSSH2_SESSION_BLOCK_INBOUND) == 0) {
        co_await sock.async_wait(asio::ip::tcp::socket::wait_write,
                                 asio::redirect_error(asio::use_awaitable, ec));
    } else {
        co_await sock.async_wait(asio::ip::tcp::socket::wait_read,
                                 asio::redirect_error(asio::use_awaitable, ec));
    }
    co_return ec;
}

} // namespace paniterm::ssh::detail
