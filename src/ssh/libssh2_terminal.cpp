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

bool IsChannelOnlyError(std::ptrdiff_t rc) noexcept {
    return rc == LIBSSH2_ERROR_CHANNEL_CLOSED || rc == LIBSSH2_ERROR_CHANNEL_EOF_SENT;
}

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
    if (open_channel_owner == OpenChannelOwner::SftpInit) {
        open_channel_owner = OpenChannelOwner::None;
    }
}

void SshConnectionState::FailQueuedSessionOpenTasks(const ht::TerminalError& err) {
    while (!session_open_tasks.empty()) {
        auto task = std::move(session_open_tasks.front());
        session_open_tasks.pop_front();
        if (task.fail) task.fail(err);
    }
    if (open_channel_owner == OpenChannelOwner::Session) {
        open_channel_owner = OpenChannelOwner::None;
    }
}

void SshConnectionState::CancelQueuedTunnelTasks() {
    while (!tunnel_open_tasks.empty()) {
        auto task = std::move(tunnel_open_tasks.front());
        tunnel_open_tasks.pop_front();
        if (task.cancel) task.cancel();
    }
    if (open_channel_owner == OpenChannelOwner::Tunnel) {
        open_channel_owner = OpenChannelOwner::None;
    }
}

void SshConnectionState::FreeChannelHandle(OpaqueChannel*& handle) {
    if (handle != nullptr) {
        LIBSSH2_CHANNEL* ch = Raw(handle);
        (void)libssh2_channel_send_eof(ch);
        (void)libssh2_channel_close(ch);
        libssh2_channel_free(ch);
        handle = nullptr;
    }
}

void SshConnectionState::FreeChannel() {
    FreeChannelHandle(channel);
}

void SshConnectionState::FreeSftp() {
    if (sftp != nullptr) {
        (void)libssh2_sftp_shutdown(Raw(sftp));
        sftp = nullptr;
    }
}

void SshConnectionState::SettlePendingSlot(TerminalChannelSlot& slot, const ht::TerminalError& err) {
    if (slot.pending_read) {
        auto r = std::move(*slot.pending_read);
        slot.pending_read.reset();
        r.done.Complete(ht::TerminalResult<ht::TerminalRead>::Failure(err));
    }
    while (!slot.pending_writes.empty()) {
        auto w = std::move(slot.pending_writes.front());
        slot.pending_writes.pop_front();
        w.done.Complete(ht::TerminalResult<void>::Failure(err));
    }
    if (slot.pending_resize) {
        auto rz = std::move(*slot.pending_resize);
        slot.pending_resize.reset();
        rz.done.Complete(ht::TerminalResult<void>::Failure(err));
    }
}

void SshConnectionState::SettleAllTerminalSlots(const ht::TerminalError& err) {
    auto slots = std::move(terminal_channels);
    terminal_channels.clear();
    for (const auto& slot : slots) {
        if (!slot) continue;
        slot->closed = true;
        SettlePendingSlot(*slot, err);
        FreeChannelHandle(slot->channel);
    }
}

void SshConnectionState::CloseAllResourcesOnWorker(const ht::TerminalError& err) {
    terminal_closed = true;
    sftp_closed = true;
    controller_closed = true;
    open_channel_owner = OpenChannelOwner::None;
    SettleAllTerminalSlots(err);
    FailQueuedSftpTasks(err);
    FailQueuedSessionOpenTasks(err);
    CancelQueuedTunnelTasks();
    if (on_tunnels_shutdown) {
        auto cb = std::move(on_tunnels_shutdown);
        cb(false);
    }
    for (const auto& ch : forward_channels) {
        if (ch) ch->CloseSync();
    }
    forward_channels.clear();
    for (const auto& ch : exec_channels) {
        if (ch) ch->CloseSync(err);
    }
    exec_channels.clear();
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

void SshConnectionState::MaybeCloseSessionIfIdle() {
    if (channel == nullptr && terminal_channels.empty() &&
        sftp_closed && sftp == nullptr && sftp_tasks.empty() &&
        controller_closed && session_open_tasks.empty() && exec_channels.empty() &&
        active_tunnel_listeners == 0 && forward_channels.empty() && tunnel_open_tasks.empty() &&
        !session_closed.load(std::memory_order_acquire)) {
        terminal_closed = true;
        FreeSessionAndSocket();
    }
}

void SshConnectionState::CloseTerminalSlotOnWorker(const std::shared_ptr<TerminalChannelSlot>& slot) {
    if (!slot) return;
    if (!slot->closed) {
        slot->closed = true;
        SettlePendingSlot(*slot, {
            .code = ht::TerminalErrorCode::Closed,
            .message = "SSH terminal channel closed",
        });
        FreeChannelHandle(slot->channel);
    }
    std::erase_if(terminal_channels, [&](const auto& item) {
        return !item || item == slot || item->closed;
    });
    if (terminal_channels.empty() && channel == nullptr) {
        terminal_closed = true;
    }
    MaybeCloseSessionIfIdle();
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

void SshConnectionState::BeginControllerCloseOnWorker() {
    if (!controller_closed) {
        controller_closed = true;
        const ht::TerminalError closed_err{
            .code = ht::TerminalErrorCode::Closed,
            .message = "SSH session controller closed",
        };
        FailQueuedSessionOpenTasks(closed_err);
        for (const auto& ch : exec_channels) {
            if (ch) ch->CloseSync(closed_err);
        }
        exec_channels.clear();
        MaybeCloseSessionIfIdle();
    }
}

void SshConnectionState::FailAll(ht::TerminalErrorCode code, std::string message) {
    if (session_closed.load(std::memory_order_acquire)) return;
    CloseAllResourcesOnWorker(ht::TerminalError{.code = code, .message = std::move(message)});
}

void SshConnectionState::ArmSocketWaits(int extra_block_dirs) {
    if (session_closed.load(std::memory_order_acquire) || session == nullptr || !sock.is_open()) return;

    bool terminal_wants_read = false;
    bool terminal_has_work = false;
    for (const auto& slot : terminal_channels) {
        if (!slot || slot->closed || slot->channel == nullptr) continue;
        if (slot->pending_read.has_value()) {
            terminal_wants_read = true;
            terminal_has_work = true;
        }
        if (!slot->pending_writes.empty() || slot->pending_resize.has_value()) {
            terminal_has_work = true;
        }
    }

    bool tunnel_wants_read = false;
    for (const auto& ch : forward_channels) {
        if (ch && !ch->IsClosed() && ch->WantsSessionRead()) {
            tunnel_wants_read = true;
            break;
        }
    }

    bool exec_wants_read = false;
    for (const auto& ch : exec_channels) {
        if (ch && !ch->IsClosed() && ch->WantsSessionRead()) {
            exec_wants_read = true;
            break;
        }
    }

    const bool need_any =
        terminal_has_work || !sftp_tasks.empty() || !tunnel_open_tasks.empty() ||
        !session_open_tasks.empty() || !forward_channels.empty() || !exec_channels.empty();
    if (!need_any) return;

    // 合并整轮 Pump 累积的方向与当前方向，防止后续通道读覆盖前序写通道的 OUTBOUND 标志
    const int dirs = extra_block_dirs | libssh2_session_block_directions(Raw(session));
    const bool want_read =
        (dirs & LIBSSH2_SESSION_BLOCK_INBOUND) != 0 ||
        terminal_wants_read || tunnel_wants_read || exec_wants_read;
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
    int block_dirs = 0;

    // 逐个推进已打开的终端子通道，单个子通道退出不影响同会话其余终端与控制面
    const auto term_snapshot = terminal_channels;
    for (const auto& slot : term_snapshot) {
        if (session_closed.load(std::memory_order_acquire) || session == nullptr) return;
        if (!slot || slot->closed || slot->channel == nullptr) continue;
        LIBSSH2_CHANNEL* raw_channel = Raw(slot->channel);

        if (slot->pending_resize) {
            const int rc = libssh2_channel_request_pty_size_ex(
                raw_channel, slot->pending_resize->size.columns, slot->pending_resize->size.rows, 0, 0);
            if (rc == 0) {
                auto rz = std::move(*slot->pending_resize);
                slot->pending_resize.reset();
                rz.done.Complete(ht::TerminalResult<void>::Success());
            } else if (rc == LIBSSH2_ERROR_EAGAIN) {
                block_dirs |= libssh2_session_block_directions(raw_session);
            } else {
                auto rz = std::move(*slot->pending_resize);
                slot->pending_resize.reset();
                rz.done.Complete(ht::TerminalResult<void>::Failure({
                    .code = ht::TerminalErrorCode::IoFailed,
                    .message = "PTY resize failed: " + LastSessionError(session),
                }));
            }
        }

        while (!slot->closed && !slot->pending_writes.empty()) {
            auto& front = slot->pending_writes.front();
            if (front.offset >= front.bytes.size()) {
                auto w = std::move(front);
                slot->pending_writes.pop_front();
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
                    slot->pending_writes.pop_front();
                    w.done.Complete(ht::TerminalResult<void>::Success());
                }
            } else if (rc == LIBSSH2_ERROR_EAGAIN) {
                block_dirs |= libssh2_session_block_directions(raw_session);
                break;
            } else {
                auto w = std::move(front);
                slot->pending_writes.pop_front();
                w.done.Complete(ht::TerminalResult<void>::Failure({
                    .code = ht::TerminalErrorCode::IoFailed,
                    .message = "SSH write failed: " + LastSessionError(session),
                }));
            }
        }

        if (!slot->closed && slot->pending_read) {
            const std::size_t cap = std::max<std::size_t>(1, slot->pending_read->max_bytes);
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
                auto r = std::move(*slot->pending_read);
                slot->pending_read.reset();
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
                    auto r = std::move(*slot->pending_read);
                    slot->pending_read.reset();
                    r.done.Complete(ht::TerminalResult<ht::TerminalRead>::Success(exit_info));
                } else if (IsChannelOnlyError(rc)) {
                    CloseTerminalSlotOnWorker(slot);
                } else {
                    FailAll(ht::TerminalErrorCode::IoFailed, "SSH read failed: " + LastSessionError(session));
                    return;
                }
            }
        }
    }

    // SFTP 子系统初始化完成后可直接推进，无需占用 open_channel_owner
    if (!sftp_closed && sftp != nullptr) {
        while (!sftp_closed && !sftp_tasks.empty()) {
            if (!sftp_tasks.front().run()) {
                block_dirs |= libssh2_session_block_directions(raw_session);
                break;
            }
            sftp_tasks.pop_front();
        }
    }

    // 串行化共享 session->open_state 的三类建通道队列：SFTP 初始化、端口转发直连、新终端/exec 会话
    bool progress = true;
    while (progress && !session_closed.load(std::memory_order_acquire) && session != nullptr) {
        progress = false;

        if (open_channel_owner == OpenChannelOwner::SftpInit ||
            (open_channel_owner == OpenChannelOwner::None && !sftp_closed && sftp == nullptr && !sftp_tasks.empty())) {
            open_channel_owner = OpenChannelOwner::SftpInit;
            while (!sftp_closed && !sftp_tasks.empty()) {
                const bool done = sftp_tasks.front().run();
                if (!done) {
                    block_dirs |= libssh2_session_block_directions(raw_session);
                    if (sftp != nullptr) {
                        open_channel_owner = OpenChannelOwner::None;
                        progress = true;
                    }
                    break;
                }
                sftp_tasks.pop_front();
                progress = true;
                if (sftp != nullptr) {
                    open_channel_owner = OpenChannelOwner::None;
                    break;
                }
            }
            if (sftp_tasks.empty() || sftp != nullptr || sftp_closed) {
                open_channel_owner = OpenChannelOwner::None;
            }
            if (open_channel_owner != OpenChannelOwner::None) break;
        }

        if (open_channel_owner == OpenChannelOwner::Tunnel ||
            (open_channel_owner == OpenChannelOwner::None && !tunnel_open_tasks.empty())) {
            open_channel_owner = OpenChannelOwner::Tunnel;
            while (!session_closed.load(std::memory_order_acquire) && !tunnel_open_tasks.empty()) {
                if (!tunnel_open_tasks.front().run()) {
                    block_dirs |= libssh2_session_block_directions(raw_session);
                    break;
                }
                tunnel_open_tasks.pop_front();
                open_channel_owner = OpenChannelOwner::None;
                progress = true;
            }
            if (tunnel_open_tasks.empty()) {
                open_channel_owner = OpenChannelOwner::None;
            }
            if (open_channel_owner != OpenChannelOwner::None) break;
        }

        if (open_channel_owner == OpenChannelOwner::Session ||
            (open_channel_owner == OpenChannelOwner::None && !controller_closed && !session_open_tasks.empty())) {
            open_channel_owner = OpenChannelOwner::Session;
            while (!session_closed.load(std::memory_order_acquire) && !controller_closed && !session_open_tasks.empty()) {
                if (!session_open_tasks.front().run()) {
                    block_dirs |= libssh2_session_block_directions(raw_session);
                    break;
                }
                session_open_tasks.pop_front();
                open_channel_owner = OpenChannelOwner::None;
                progress = true;
            }
            if (session_open_tasks.empty() || controller_closed) {
                open_channel_owner = OpenChannelOwner::None;
            }
            if (open_channel_owner != OpenChannelOwner::None) break;
        }
    }

    if (!session_closed.load(std::memory_order_acquire) && !exec_channels.empty()) {
        const auto snapshot = exec_channels;
        for (const auto& ch : snapshot) {
            if (session_closed.load(std::memory_order_acquire)) break;
            if (ch && !ch->IsClosed()) {
                block_dirs |= ch->Pump();
            }
        }
        std::erase_if(exec_channels, [](const auto& ch) { return !ch || ch->IsClosed(); });
        MaybeCloseSessionIfIdle();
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
    Libssh2Backend(
        std::shared_ptr<SshConnectionState> state,
        std::shared_ptr<TerminalChannelSlot> slot)
        : state_(std::move(state)), slot_(std::move(slot)) {}

    ~Libssh2Backend() override {
        if (state_ && slot_) {
            std::weak_ptr<SshConnectionState> weak = state_;
            auto slot = slot_;
            (void)state_->PostToWorker([weak, slot = std::move(slot)] {
                if (const auto s = weak.lock()) s->CloseTerminalSlotOnWorker(slot);
            });
        }
    }

    huxerui::Task<ht::TerminalResult<ht::TerminalRead>> ReadAsync(std::size_t maximum_bytes) override {
        auto state = state_;
        auto slot = slot_;
        co_return co_await huxerui::AwaitCallback<ht::TerminalResult<ht::TerminalRead>>(
            [state, slot, maximum_bytes](huxerui::CallbackCompletion<ht::TerminalResult<ht::TerminalRead>> done) {
                auto req_id = std::make_shared<std::atomic<std::uint64_t>>(0);
                state->PostToWorkerOrRunStopped(
                    [state, slot, maximum_bytes, req_id, done = std::move(done)](bool running) mutable {
                        if (!running || !slot || state->session_closed.load(std::memory_order_acquire) ||
                            slot->closed || slot->channel == nullptr) {
                            done.Complete(ht::TerminalResult<ht::TerminalRead>::Failure({
                                .code = ht::TerminalErrorCode::Closed,
                                .message = "SSH session is closed",
                            }));
                            return;
                        }
                        if (slot->pending_read) {
                            auto prev = std::move(*slot->pending_read);
                            slot->pending_read.reset();
                            prev.done.Complete(ht::TerminalResult<ht::TerminalRead>::Failure({
                                .code = ht::TerminalErrorCode::Closed,
                                .message = "Superseded by newer read request",
                            }));
                        }
                        const std::uint64_t id = state->next_read_id++;
                        req_id->store(id, std::memory_order_release);
                        slot->pending_read.emplace(PendingRead{
                            .id = id,
                            .max_bytes = maximum_bytes,
                            .done = std::move(done),
                        });
                        state->Pump();
                    });
                std::weak_ptr<SshConnectionState> weak = state;
                std::weak_ptr<TerminalChannelSlot> weak_slot = slot;
                return [weak, weak_slot, req_id] {
                    if (const auto s = weak.lock()) {
                        (void)s->PostToWorker([weak, weak_slot, req_id] {
                            const auto locked = weak.lock();
                            const auto locked_slot = weak_slot.lock();
                            if (!locked || !locked_slot || !locked_slot->pending_read) return;
                            const std::uint64_t id = req_id->load(std::memory_order_acquire);
                            if (id != 0 && locked_slot->pending_read->id == id) {
                                locked_slot->pending_read.reset();
                            }
                        });
                    }
                };
            });
    }

    huxerui::Task<ht::TerminalResult<void>> WriteAsync(huxerui::Bytes bytes) override {
        auto state = state_;
        auto slot = slot_;
        co_return co_await huxerui::AwaitCallback<ht::TerminalResult<void>>(
            [state, slot, bytes = std::move(bytes)](huxerui::CallbackCompletion<ht::TerminalResult<void>> done) mutable {
                state->PostToWorkerOrRunStopped(
                    [state, slot, bytes = std::move(bytes), done = std::move(done)](bool running) mutable {
                        if (!running || !slot || state->session_closed.load(std::memory_order_acquire) ||
                            slot->closed || slot->channel == nullptr) {
                            done.Complete(ht::TerminalResult<void>::Failure({
                                .code = ht::TerminalErrorCode::Closed,
                                .message = "SSH session is closed",
                            }));
                            return;
                        }
                        slot->pending_writes.push_back(PendingWrite{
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
        auto slot = slot_;
        co_return co_await huxerui::AwaitCallback<ht::TerminalResult<void>>(
            [state, slot, size](huxerui::CallbackCompletion<ht::TerminalResult<void>> done) {
                state->PostToWorkerOrRunStopped(
                    [state, slot, size, done = std::move(done)](bool running) mutable {
                        if (!running || !slot || state->session_closed.load(std::memory_order_acquire) ||
                            slot->closed || slot->channel == nullptr) {
                            done.Complete(ht::TerminalResult<void>::Failure({
                                .code = ht::TerminalErrorCode::Closed,
                                .message = "SSH session is closed",
                            }));
                            return;
                        }
                        if (slot->pending_resize) {
                            auto prev = std::move(*slot->pending_resize);
                            slot->pending_resize.reset();
                            prev.done.Complete(ht::TerminalResult<void>::Success());
                        }
                        slot->pending_resize.emplace(PendingResize{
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
        auto slot = slot_;
        if (!state || !slot) co_return ht::TerminalResult<void>::Success();
        co_return co_await huxerui::AwaitCallback<ht::TerminalResult<void>>(
            [state, slot](huxerui::CallbackCompletion<ht::TerminalResult<void>> done) {
                state->PostToWorkerOrRunStopped([state, slot, done = std::move(done)](bool running) mutable {
                    if (running) state->CloseTerminalSlotOnWorker(slot);
                    done.Complete(ht::TerminalResult<void>::Success());
                });
                return std::function<void()>{};
            });
    }

private:
    std::shared_ptr<SshConnectionState> state_;
    std::shared_ptr<TerminalChannelSlot> slot_;
};

} // namespace

std::unique_ptr<ht::TerminalBackend> MakeLibssh2TerminalBackendForSlot(
    std::shared_ptr<SshConnectionState> state,
    std::shared_ptr<TerminalChannelSlot> slot) {
    return std::make_unique<Libssh2Backend>(std::move(state), std::move(slot));
}

std::unique_ptr<ht::TerminalBackend> MakeLibssh2TerminalBackend(std::shared_ptr<SshConnectionState> state) {
    auto slot = std::make_shared<TerminalChannelSlot>();
    if (state) {
        slot->id = state->next_channel_slot_id++;
        slot->channel = std::exchange(state->channel, nullptr);
        if (slot->channel != nullptr) {
            state->terminal_closed = false;
            state->terminal_channels.push_back(slot);
        } else {
            slot->closed = true;
        }
    } else {
        slot->closed = true;
    }
    return MakeLibssh2TerminalBackendForSlot(std::move(state), std::move(slot));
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
