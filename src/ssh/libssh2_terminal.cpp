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
            // worker 线程退出后若为最后持有者，io.run() 此时已返回，可安全分离并析构成员
            worker.detach();
        } else {
            worker.join();
        }
    }
}

void SshConnectionState::StartWorker() {
    if (worker.joinable()) return;
    auto self = shared_from_this();
    worker = std::thread([self = std::move(self)] {
        self->io.run();
        {
            std::lock_guard lock(self->worker_mutex);
            self->worker_exited = true;
        }
        self->worker_cv.notify_all();
    });
}

void SshConnectionState::FailQueuedSftpTasks(const ht::TerminalError& err) {
    while (!sftp_tasks.empty()) {
        auto task = std::move(sftp_tasks.front());
        sftp_tasks.pop_front();
        if (task.fail) task.fail(err);
    }
}

void SshConnectionState::CancelQueuedTunnelTasks() {
    while (!tunnel_open_tasks.empty()) {
        auto task = std::move(tunnel_open_tasks.front());
        tunnel_open_tasks.pop_front();
        if (task.cancel) task.cancel();
    }
}

void SshConnectionState::CloseAllResourcesOnWorker(const ht::TerminalError& err) {
    terminal_closed = true;
    sftp_closed = true;
    SettlePendingTerminal(err);
    FailQueuedSftpTasks(err);
    CancelQueuedTunnelTasks();
    if (on_tunnels_shutdown) {
        auto cb = std::move(on_tunnels_shutdown);
        cb(false);
    }
    for (const auto& ch : forward_channels) {
        if (ch) ch->CloseSync();
    }
    forward_channels.clear();
    FreeChannel();
    FreeSftp();
    FreeSessionAndSocket();
}

void SshConnectionState::ShutdownSync() {
    cancelled.store(true, std::memory_order_release);
    const ht::TerminalError closed_err{
        .code = ht::TerminalErrorCode::Closed,
        .message = "SSH session closed",
    };

    const bool on_other_thread = worker.joinable() && worker.get_id() != std::this_thread::get_id();
    if (!on_other_thread) {
        {
            std::lock_guard lock(worker_mutex);
            accepting_posts = false;
        }
        CloseAllResourcesOnWorker(closed_err);
        io.stop();
        return;
    }

    bool cleaned = false;
    {
        std::unique_lock lock(worker_mutex);
        if (worker_exited) {
            accepting_posts = false;
        } else if (io.stopped()) {
            accepting_posts = false;
            worker_cv.wait(lock, [&] { return worker_exited; });
        } else {
            asio::post(io, [this, &cleaned, closed_err] {
                CloseAllResourcesOnWorker(closed_err);
                {
                    std::lock_guard guard(worker_mutex);
                    cleaned = true;
                    accepting_posts = false;
                }
                worker_cv.notify_all();
                io.stop();
            });
            accepting_posts = false;
            worker_cv.wait(lock, [&] { return cleaned || worker_exited; });
        }
    }

    if (!cleaned) {
        // worker 线程此时已完全退出，安全在调用线程补做收尾释放
        CloseAllResourcesOnWorker(closed_err);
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
    session_closed.store(true, std::memory_order_release);
    {
        std::lock_guard lock(worker_mutex);
        accepting_posts = false;
    }
    work.reset();
}

void SshConnectionState::SettlePendingTerminal(const ht::TerminalError& err) {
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
    if (terminal_closed && sftp_closed && channel == nullptr && sftp == nullptr &&
        active_tunnel_listeners == 0 && forward_channels.empty() && tunnel_open_tasks.empty() &&
        !session_closed.load(std::memory_order_acquire)) {
        FreeSessionAndSocket();
    }
}

void SshConnectionState::BeginTerminalCloseOnWorker() {
    if (!terminal_closed) {
        terminal_closed = true;
        SettlePendingTerminal({
            .code = ht::TerminalErrorCode::Closed,
            .message = "SSH session closed",
        });
        FreeChannel();
        MaybeCloseSessionIfIdle();
    }
}

void SshConnectionState::BeginSftpCloseOnWorker() {
    if (!sftp_closed) {
        sftp_closed = true;
        FailQueuedSftpTasks({
            .code = ht::TerminalErrorCode::Closed,
            .message = "SFTP session closed",
        });
        FreeSftp();
        MaybeCloseSessionIfIdle();
    }
}

void SshConnectionState::FailAll(ht::TerminalErrorCode code, std::string message) {
    if (session_closed.load(std::memory_order_acquire)) return;
    CloseAllResourcesOnWorker(ht::TerminalError{.code = code, .message = std::move(message)});
}

void SshConnectionState::ArmSocketWaits(int extra_block_dirs) {
    if (session_closed.load(std::memory_order_acquire) || session == nullptr || !sock.is_open()) return;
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

    // 合并整轮 Pump 累积的方向与当前方向，防止后续通道读覆盖前序写通道的 OUTBOUND 标志
    const int dirs = extra_block_dirs | libssh2_session_block_directions(Raw(session));
    const bool want_read = (dirs & LIBSSH2_SESSION_BLOCK_INBOUND) != 0 || pending_read.has_value() || tunnel_wants_read;
    const bool want_write = (dirs & LIBSSH2_SESSION_BLOCK_OUTBOUND) != 0;

    auto self = shared_from_this();
    if (want_read && !wait_read_armed) {
        wait_read_armed = true;
        sock.async_wait(asio::ip::tcp::socket::wait_read, [self](asio::error_code ec) {
            self->wait_read_armed = false;
            if (self->session_closed.load(std::memory_order_acquire)) return;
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
            if (self->session_closed.load(std::memory_order_acquire)) return;
            if (ec && ec != asio::error::operation_aborted) {
                self->FailAll(ht::TerminalErrorCode::IoFailed, "Socket write wait failed: " + ec.message());
                return;
            }
            self->Pump();
        });
    }
}

void SshConnectionState::Pump() {
    if (session_closed.load(std::memory_order_acquire) || session == nullptr) return;
    LIBSSH2_SESSION* raw_session = Raw(session);
    LIBSSH2_CHANNEL* raw_channel = Raw(channel);
    int block_dirs = 0;

    if (!terminal_closed && raw_channel != nullptr) {
        if (pending_resize) {
            const int rc = libssh2_channel_request_pty_size_ex(
                raw_channel, pending_resize->size.columns, pending_resize->size.rows, 0, 0);
            if (rc == 0) {
                auto rz = std::move(*pending_resize);
                pending_resize.reset();
                rz.done.Complete(ht::TerminalResult<void>::Success());
            } else if (rc == LIBSSH2_ERROR_EAGAIN) {
                block_dirs |= libssh2_session_block_directions(raw_session);
            } else {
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
                block_dirs |= libssh2_session_block_directions(raw_session);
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
            if (rc == LIBSSH2_ERROR_EAGAIN) {
                block_dirs |= libssh2_session_block_directions(raw_session);
                const auto err_rc = libssh2_channel_read_stderr(
                    raw_channel, reinterpret_cast<char*>(buf.data()), buf.size());
                if (err_rc > 0) {
                    rc = err_rc;
                } else if (err_rc == LIBSSH2_ERROR_EAGAIN) {
                    block_dirs |= libssh2_session_block_directions(raw_session);
                } else if (err_rc < 0) {
                    rc = err_rc;
                } else {
                    // err_rc == 0 可能伴随通道末尾 stdout 数据与 EOF 到达，再读一次 stdout 排空
                    rc = libssh2_channel_read(raw_channel, reinterpret_cast<char*>(buf.data()), buf.size());
                    if (rc == LIBSSH2_ERROR_EAGAIN) {
                        block_dirs |= libssh2_session_block_directions(raw_session);
                    }
                }
            } else if (rc <= 0) {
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
        if (!sftp_tasks.front().run()) {
            block_dirs |= libssh2_session_block_directions(raw_session);
            break;
        }
        sftp_tasks.pop_front();
    }

    while (!session_closed.load(std::memory_order_acquire) && !tunnel_open_tasks.empty()) {
        if (!tunnel_open_tasks.front().run()) {
            block_dirs |= libssh2_session_block_directions(raw_session);
            break;
        }
        tunnel_open_tasks.pop_front();
    }

    if (!session_closed.load(std::memory_order_acquire) && !forward_channels.empty()) {
        const auto snapshot = forward_channels;
        for (const auto& ch : snapshot) {
            if (session_closed.load(std::memory_order_acquire)) break;
            if (ch && !ch->IsClosed()) {
                block_dirs |= ch->Pump();
            }
        }
        std::erase_if(forward_channels, [](const auto& ch) { return !ch || ch->IsClosed(); });
        MaybeCloseSessionIfIdle();
    }

    ArmSocketWaits(block_dirs);
}

namespace {

class Libssh2Backend final : public ht::TerminalBackend {
public:
    explicit Libssh2Backend(std::shared_ptr<SshConnectionState> state) : state_(std::move(state)) {}

    ~Libssh2Backend() override {
        if (state_) {
            std::weak_ptr<SshConnectionState> weak = state_;
            (void)state_->PostToWorker([weak] {
                if (const auto s = weak.lock()) s->BeginTerminalCloseOnWorker();
            });
        }
    }

    huxerui::Task<ht::TerminalResult<ht::TerminalRead>> ReadAsync(std::size_t maximum_bytes) override {
        auto state = state_;
        co_return co_await huxerui::AwaitCallback<ht::TerminalResult<ht::TerminalRead>>(
            [state, maximum_bytes](huxerui::CallbackCompletion<ht::TerminalResult<ht::TerminalRead>> done) {
                auto req_id = std::make_shared<std::atomic<std::uint64_t>>(0);
                state->PostToWorkerOrRunStopped(
                    [state, maximum_bytes, req_id, done = std::move(done)](bool running) mutable {
                        if (!running || state->session_closed.load(std::memory_order_acquire) ||
                            state->terminal_closed || state->channel == nullptr) {
                            done.Complete(ht::TerminalResult<ht::TerminalRead>::Failure({
                                .code = ht::TerminalErrorCode::Closed,
                                .message = "SSH session is closed",
                            }));
                            return;
                        }
                        if (state->pending_read) {
                            auto prev = std::move(*state->pending_read);
                            state->pending_read.reset();
                            prev.done.Complete(ht::TerminalResult<ht::TerminalRead>::Failure({
                                .code = ht::TerminalErrorCode::Closed,
                                .message = "Superseded by newer read request",
                            }));
                        }
                        const std::uint64_t id = state->next_read_id++;
                        req_id->store(id, std::memory_order_release);
                        state->pending_read.emplace(PendingRead{
                            .id = id,
                            .max_bytes = maximum_bytes,
                            .done = std::move(done),
                        });
                        state->Pump();
                    });
                std::weak_ptr<SshConnectionState> weak = state;
                return [weak, req_id] {
                    if (const auto s = weak.lock()) {
                        (void)s->PostToWorker([weak, req_id] {
                            const auto locked = weak.lock();
                            if (!locked || !locked->pending_read) return;
                            const std::uint64_t id = req_id->load(std::memory_order_acquire);
                            if (id != 0 && locked->pending_read->id == id) {
                                locked->pending_read.reset();
                            }
                        });
                    }
                };
            });
    }

    huxerui::Task<ht::TerminalResult<void>> WriteAsync(huxerui::Bytes bytes) override {
        auto state = state_;
        co_return co_await huxerui::AwaitCallback<ht::TerminalResult<void>>(
            [state, bytes = std::move(bytes)](huxerui::CallbackCompletion<ht::TerminalResult<void>> done) mutable {
                state->PostToWorkerOrRunStopped(
                    [state, bytes = std::move(bytes), done = std::move(done)](bool running) mutable {
                        if (!running || state->session_closed.load(std::memory_order_acquire) ||
                            state->terminal_closed || state->channel == nullptr) {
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
                state->PostToWorkerOrRunStopped(
                    [state, size, done = std::move(done)](bool running) mutable {
                        if (!running || state->session_closed.load(std::memory_order_acquire) ||
                            state->terminal_closed || state->channel == nullptr) {
                            done.Complete(ht::TerminalResult<void>::Failure({
                                .code = ht::TerminalErrorCode::Closed,
                                .message = "SSH session is closed",
                            }));
                            return;
                        }
                        if (state->pending_resize) {
                            auto prev = std::move(*state->pending_resize);
                            state->pending_resize.reset();
                            prev.done.Complete(ht::TerminalResult<void>::Success());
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
                state->PostToWorkerOrRunStopped([state, done = std::move(done)](bool running) mutable {
                    if (running) state->BeginTerminalCloseOnWorker();
                    done.Complete(ht::TerminalResult<void>::Success());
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
    const bool want_in = (dir & LIBSSH2_SESSION_BLOCK_INBOUND) != 0;
    const bool want_out = (dir & LIBSSH2_SESSION_BLOCK_OUTBOUND) != 0;
    asio::error_code ec;
    if (want_in && want_out) {
        auto ex = co_await asio::this_coro::executor;
        struct BothWait {
            asio::steady_timer signal;
            bool settled = false;
            asio::error_code ec;
            explicit BothWait(asio::any_io_executor e) : signal(e) {
                signal.expires_at(asio::steady_timer::time_point::max());
            }
        };
        auto waiter = std::make_shared<BothWait>(ex);
        auto on_ready = [waiter, &sock](asio::error_code wait_ec) {
            if (waiter->settled) return;
            waiter->settled = true;
            waiter->ec = wait_ec;
            asio::error_code ignored;
            sock.cancel(ignored);
            waiter->signal.cancel();
        };
        sock.async_wait(asio::ip::tcp::socket::wait_read, on_ready);
        sock.async_wait(asio::ip::tcp::socket::wait_write, on_ready);
        asio::error_code sig_ec;
        co_await waiter->signal.async_wait(asio::redirect_error(asio::use_awaitable, sig_ec));
        co_return waiter->ec;
    }
    if (want_out && !want_in) {
        co_await sock.async_wait(asio::ip::tcp::socket::wait_write,
                                 asio::redirect_error(asio::use_awaitable, ec));
    } else {
        co_await sock.async_wait(asio::ip::tcp::socket::wait_read,
                                 asio::redirect_error(asio::use_awaitable, ec));
    }
    co_return ec;
}

} // namespace paniterm::ssh::detail
