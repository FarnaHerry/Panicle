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

module paniterm.ssh.state;

import std;
import asio;
import huxerui;
import huxerui.terminal;
import paniterm.ssh;

namespace paniterm::ssh::detail {

namespace ht = huxerui::terminal;

namespace {

constexpr std::size_t kExecStdoutCapBytes = 256 * 1024;
constexpr std::size_t kExecStderrCapBytes = 64 * 1024;
constexpr int kOpenTerminalTimeoutMs = 15'000;

inline LIBSSH2_SESSION* Raw(OpaqueSession* s) noexcept { return reinterpret_cast<LIBSSH2_SESSION*>(s); }
inline LIBSSH2_CHANNEL* Raw(OpaqueChannel* c) noexcept { return reinterpret_cast<LIBSSH2_CHANNEL*>(c); }
inline OpaqueChannel* Wrap(LIBSSH2_CHANNEL* c) noexcept { return reinterpret_cast<OpaqueChannel*>(c); }

class ExecChannelImpl final : public ActiveExecChannel {
public:
    ExecChannelImpl(
        std::shared_ptr<SshConnectionState> state,
        OpaqueChannel* channel,
        std::shared_ptr<asio::steady_timer> timer,
        std::shared_ptr<huxerui::CallbackCompletion<ht::TerminalResult<SshExecResult>>> done,
        std::shared_ptr<std::atomic<bool>> settled)
        : state_(std::move(state)),
          channel_(channel),
          timer_(std::move(timer)),
          done_(std::move(done)),
          settled_(std::move(settled)) {}

    ~ExecChannelImpl() override {
        if (!closed_) {
            CloseSync({
                .code = ht::TerminalErrorCode::Closed,
                .message = "SSH exec channel closed",
            });
        }
    }

    int Pump() override {
        if (closed_ || !state_ || state_->session == nullptr || channel_ == nullptr) {
            return 0;
        }
        LIBSSH2_SESSION* raw_session = Raw(state_->session);
        LIBSSH2_CHANNEL* raw_ch = Raw(channel_);
        int block_dirs = 0;

        if (!closing_) {
            std::array<char, 4096> buf{};
            while (true) {
                const auto rc = libssh2_channel_read(raw_ch, buf.data(), buf.size());
                if (rc > 0) {
                    const std::size_t count = static_cast<std::size_t>(rc);
                    if (stdout_text_.size() < kExecStdoutCapBytes) {
                        const std::size_t take = std::min(count, kExecStdoutCapBytes - stdout_text_.size());
                        stdout_text_.append(buf.data(), take);
                    }
                    continue;
                }
                if (rc == LIBSSH2_ERROR_EAGAIN) {
                    block_dirs |= libssh2_session_block_directions(raw_session);
                    break;
                }
                if (rc == 0) {
                    break;
                }
                CloseSync({
                    .code = ht::TerminalErrorCode::IoFailed,
                    .message = "SSH exec stdout read failed: " + LastSessionError(state_->session),
                });
                return 0;
            }

            while (true) {
                const auto rc = libssh2_channel_read_stderr(raw_ch, buf.data(), buf.size());
                if (rc > 0) {
                    const std::size_t count = static_cast<std::size_t>(rc);
                    if (stderr_text_.size() < kExecStderrCapBytes) {
                        const std::size_t take = std::min(count, kExecStderrCapBytes - stderr_text_.size());
                        stderr_text_.append(buf.data(), take);
                    }
                    continue;
                }
                if (rc == LIBSSH2_ERROR_EAGAIN) {
                    block_dirs |= libssh2_session_block_directions(raw_session);
                    break;
                }
                if (rc == 0) {
                    break;
                }
                CloseSync({
                    .code = ht::TerminalErrorCode::IoFailed,
                    .message = "SSH exec stderr read failed: " + LastSessionError(state_->session),
                });
                return 0;
            }

            if (libssh2_channel_eof(raw_ch) != 0) {
                closing_ = true;
            }
        }

        if (closing_ && !wait_closed_) {
            const int rc = libssh2_channel_close(raw_ch);
            if (rc == LIBSSH2_ERROR_EAGAIN) {
                return block_dirs | libssh2_session_block_directions(raw_session);
            }
            wait_closed_ = true;
        }

        if (wait_closed_) {
            const int rc = libssh2_channel_wait_closed(raw_ch);
            if (rc == LIBSSH2_ERROR_EAGAIN) {
                return block_dirs | libssh2_session_block_directions(raw_session);
            }
            SshExecResult result{};
            result.exit_code = libssh2_channel_get_exit_status(raw_ch);
            char* exit_sig = nullptr;
            std::size_t exit_sig_len = 0;
            (void)libssh2_channel_get_exit_signal(
                raw_ch, &exit_sig, &exit_sig_len, nullptr, nullptr, nullptr, nullptr);
            if (exit_sig != nullptr) {
                result.exit_signal.assign(exit_sig, exit_sig_len);
                libssh2_free(raw_session, exit_sig);
            }
            result.stdout_text = std::move(stdout_text_);
            result.stderr_text = std::move(stderr_text_);

            if (timer_) timer_->cancel();
            libssh2_channel_free(raw_ch);
            channel_ = nullptr;
            closed_ = true;

            if (settled_ && !settled_->exchange(true, std::memory_order_acq_rel) && done_) {
                done_->Complete(ht::TerminalResult<SshExecResult>::Success(std::move(result)));
            }
        }

        return block_dirs;
    }

    void CloseSync(const ht::TerminalError& err) override {
        if (closed_) return;
        closed_ = true;
        if (timer_) timer_->cancel();
        if (state_) {
            state_->FreeChannelHandle(channel_);
        } else if (channel_ != nullptr) {
            libssh2_channel_free(Raw(channel_));
            channel_ = nullptr;
        }
        if (settled_ && !settled_->exchange(true, std::memory_order_acq_rel) && done_) {
            done_->Complete(ht::TerminalResult<SshExecResult>::Failure(err));
        }
    }

    bool WantsSessionRead() const noexcept override { return !closed_; }
    bool IsClosed() const noexcept override { return closed_; }

private:
    std::shared_ptr<SshConnectionState> state_;
    OpaqueChannel* channel_ = nullptr;
    std::shared_ptr<asio::steady_timer> timer_;
    std::shared_ptr<huxerui::CallbackCompletion<ht::TerminalResult<SshExecResult>>> done_;
    std::shared_ptr<std::atomic<bool>> settled_;
    std::string stdout_text_;
    std::string stderr_text_;
    bool closing_ = false;
    bool wait_closed_ = false;
    bool closed_ = false;
};

class Libssh2SessionController final : public SshSessionController {
public:
    explicit Libssh2SessionController(std::shared_ptr<SshConnectionState> state)
        : state_(std::move(state)) {}

    ~Libssh2SessionController() override {
        if (state_) {
            std::weak_ptr<SshConnectionState> weak = state_;
            (void)state_->PostToWorker([weak] {
                if (const auto s = weak.lock()) s->BeginControllerCloseOnWorker();
            });
        }
    }

    huxerui::Task<ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>>
    OpenTerminalAsync(ht::TerminalSize initial_size) override {
        using Return = ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>;
        auto state = state_;
        if (!state) {
            co_return Return::Failure({
                .code = ht::TerminalErrorCode::Closed,
                .message = "SSH session is closed",
            });
        }
        const int cols = std::max(1, initial_size.columns);
        const int rows = std::max(1, initial_size.rows);

        co_return co_await huxerui::AwaitCallback<Return>(
            [state, cols, rows](huxerui::CallbackCompletion<Return> done) mutable {
                struct OpenState {
                    enum class Stage { OpenChannel, RequestPty, StartShell };
                    Stage stage = Stage::OpenChannel;
                    OpaqueChannel* channel = nullptr;
                    std::shared_ptr<asio::steady_timer> timer;
                    std::shared_ptr<huxerui::CallbackCompletion<Return>> done;
                    std::shared_ptr<std::atomic<bool>> settled = std::make_shared<std::atomic<bool>>(false);
                    std::atomic<bool> cancelled{false};
                };
                auto op = std::make_shared<OpenState>();
                op->done = std::make_shared<huxerui::CallbackCompletion<Return>>(std::move(done));

                state->PostToWorkerOrRunStopped([state, op, cols, rows](bool running) mutable {
                    if (!running || state->session_closed.load(std::memory_order_acquire) ||
                        state->controller_closed || state->session == nullptr) {
                        if (!op->settled->exchange(true, std::memory_order_acq_rel)) {
                            op->done->Complete(Return::Failure({
                                .code = ht::TerminalErrorCode::Closed,
                                .message = "SSH session is closed",
                            }));
                        }
                        return;
                    }

                    op->timer = std::make_shared<asio::steady_timer>(state->io);
                    op->timer->expires_after(std::chrono::milliseconds(kOpenTerminalTimeoutMs));
                    std::weak_ptr<SshConnectionState> weak_state = state;
                    op->timer->async_wait([weak_state, op](asio::error_code ec) {
                        if (ec == asio::error::operation_aborted) return;
                        op->cancelled.store(true, std::memory_order_release);
                        if (const auto s = weak_state.lock()) {
                            s->FreeChannelHandle(op->channel);
                        }
                        if (!op->settled->exchange(true, std::memory_order_acq_rel)) {
                            op->done->Complete(Return::Failure({
                                .code = ht::TerminalErrorCode::StartFailed,
                                .message = "Timed out opening additional SSH terminal channel",
                            }));
                        }
                    });

                    QueuedSessionOpenTask task;
                    task.run = [state, op, cols, rows]() -> bool {
                        if (op->settled->load(std::memory_order_acquire) ||
                            op->cancelled.load(std::memory_order_acquire)) {
                            if (op->timer) op->timer->cancel();
                            state->FreeChannelHandle(op->channel);
                            return true;
                        }
                        if (state->session_closed.load(std::memory_order_acquire) ||
                            state->controller_closed || state->session == nullptr) {
                            if (op->timer) op->timer->cancel();
                            state->FreeChannelHandle(op->channel);
                            if (!op->settled->exchange(true, std::memory_order_acq_rel)) {
                                op->done->Complete(Return::Failure({
                                    .code = ht::TerminalErrorCode::Closed,
                                    .message = "SSH session is closed",
                                }));
                            }
                            return true;
                        }

                        LIBSSH2_SESSION* raw_session = Raw(state->session);
                        if (op->stage == OpenState::Stage::OpenChannel) {
                            LIBSSH2_CHANNEL* ch = libssh2_channel_open_session(raw_session);
                            if (ch == nullptr) {
                                if (libssh2_session_last_errno(raw_session) == LIBSSH2_ERROR_EAGAIN) {
                                    return false;
                                }
                                if (op->timer) op->timer->cancel();
                                if (!op->settled->exchange(true, std::memory_order_acq_rel)) {
                                    op->done->Complete(Return::Failure({
                                        .code = ht::TerminalErrorCode::StartFailed,
                                        .message = "Failed to open SSH session channel: " +
                                            LastSessionError(state->session),
                                    }));
                                }
                                return true;
                            }
                            op->channel = Wrap(ch);
                            op->stage = OpenState::Stage::RequestPty;
                        }

                        if (op->stage == OpenState::Stage::RequestPty) {
                            const int rc = libssh2_channel_request_pty_ex(
                                Raw(op->channel), "xterm-256color", 14, nullptr, 0, cols, rows, 0, 0);
                            if (rc == LIBSSH2_ERROR_EAGAIN) {
                                return false;
                            }
                            if (rc != 0) {
                                if (op->timer) op->timer->cancel();
                                state->FreeChannelHandle(op->channel);
                                if (!op->settled->exchange(true, std::memory_order_acq_rel)) {
                                    op->done->Complete(Return::Failure({
                                        .code = ht::TerminalErrorCode::StartFailed,
                                        .message = "Failed to request SSH PTY: " +
                                            LastSessionError(state->session),
                                    }));
                                }
                                return true;
                            }
                            op->stage = OpenState::Stage::StartShell;
                        }

                        if (op->stage == OpenState::Stage::StartShell) {
                            const int rc = libssh2_channel_shell(Raw(op->channel));
                            if (rc == LIBSSH2_ERROR_EAGAIN) {
                                return false;
                            }
                            if (rc != 0) {
                                if (op->timer) op->timer->cancel();
                                state->FreeChannelHandle(op->channel);
                                if (!op->settled->exchange(true, std::memory_order_acq_rel)) {
                                    op->done->Complete(Return::Failure({
                                        .code = ht::TerminalErrorCode::StartFailed,
                                        .message = "Failed to start SSH shell: " +
                                            LastSessionError(state->session),
                                    }));
                                }
                                return true;
                            }

                            if (op->timer) op->timer->cancel();
                            auto slot = std::make_shared<TerminalChannelSlot>();
                            slot->id = state->next_channel_slot_id++;
                            slot->channel = std::exchange(op->channel, nullptr);
                            state->terminal_closed = false;
                            state->terminal_channels.push_back(slot);
                            auto backend = MakeLibssh2TerminalBackendForSlot(state, std::move(slot));
                            if (!op->settled->exchange(true, std::memory_order_acq_rel)) {
                                op->done->Complete(Return::Success(std::move(backend)));
                            }
                            return true;
                        }

                        return true;
                    };
                    task.fail = [state, op](ht::TerminalError err) {
                        if (op->timer) op->timer->cancel();
                        state->FreeChannelHandle(op->channel);
                        if (!op->settled->exchange(true, std::memory_order_acq_rel)) {
                            op->done->Complete(Return::Failure(std::move(err)));
                        }
                    };
                    state->session_open_tasks.push_back(std::move(task));
                    state->Pump();
                });

                std::weak_ptr<SshConnectionState> weak = state;
                return [weak, op] {
                    op->cancelled.store(true, std::memory_order_release);
                    if (const auto s = weak.lock()) {
                        (void)s->PostToWorker([weak, op] {
                            if (op->timer) op->timer->cancel();
                            if (const auto locked = weak.lock()) {
                                locked->FreeChannelHandle(op->channel);
                            }
                        });
                    }
                };
            });
    }

    huxerui::Task<ht::TerminalResult<SshExecResult>>
    ExecCommandAsync(std::string command, int timeout_ms) override {
        using Return = ht::TerminalResult<SshExecResult>;
        auto state = state_;
        if (!state) {
            co_return Return::Failure({
                .code = ht::TerminalErrorCode::Closed,
                .message = "SSH session is closed",
            });
        }
        if (command.empty()) {
            co_return Return::Failure({
                .code = ht::TerminalErrorCode::InvalidConfiguration,
                .message = "SSH exec command cannot be empty",
            });
        }
        const int clamped_timeout = std::clamp(timeout_ms, 500, 60'000);

        co_return co_await huxerui::AwaitCallback<Return>(
            [state, cmd = std::move(command), clamped_timeout](huxerui::CallbackCompletion<Return> done) mutable {
                struct ExecOpenState {
                    enum class Stage { OpenChannel, StartExec };
                    Stage stage = Stage::OpenChannel;
                    OpaqueChannel* channel = nullptr;
                    std::weak_ptr<ExecChannelImpl> active_exec;
                    std::shared_ptr<asio::steady_timer> timer;
                    std::shared_ptr<huxerui::CallbackCompletion<Return>> done;
                    std::shared_ptr<std::atomic<bool>> settled = std::make_shared<std::atomic<bool>>(false);
                    std::atomic<bool> cancelled{false};
                };
                auto op = std::make_shared<ExecOpenState>();
                op->done = std::make_shared<huxerui::CallbackCompletion<Return>>(std::move(done));

                state->PostToWorkerOrRunStopped(
                    [state, op, cmd = std::move(cmd), clamped_timeout](bool running) mutable {
                        if (!running || state->session_closed.load(std::memory_order_acquire) ||
                            state->controller_closed || state->session == nullptr) {
                            if (!op->settled->exchange(true, std::memory_order_acq_rel)) {
                                op->done->Complete(Return::Failure({
                                    .code = ht::TerminalErrorCode::Closed,
                                    .message = "SSH session is closed",
                                }));
                            }
                            return;
                        }

                        op->timer = std::make_shared<asio::steady_timer>(state->io);
                        op->timer->expires_after(std::chrono::milliseconds(clamped_timeout));
                        std::weak_ptr<SshConnectionState> weak_state = state;
                        op->timer->async_wait([weak_state, op](asio::error_code ec) {
                            if (ec == asio::error::operation_aborted) return;
                            op->cancelled.store(true, std::memory_order_release);
                            const ht::TerminalError timeout_err{
                                .code = ht::TerminalErrorCode::IoFailed,
                                .message = "SSH exec command timed out",
                            };
                            if (const auto exec = op->active_exec.lock()) {
                                exec->CloseSync(timeout_err);
                            }
                            if (const auto s = weak_state.lock()) {
                                s->FreeChannelHandle(op->channel);
                                std::erase_if(s->exec_channels, [](const auto& ch) { return !ch || ch->IsClosed(); });
                                s->MaybeCloseSessionIfIdle();
                            }
                            if (!op->settled->exchange(true, std::memory_order_acq_rel)) {
                                op->done->Complete(Return::Failure(timeout_err));
                            }
                        });

                        QueuedSessionOpenTask task;
                        task.run = [state, op, cmd = std::move(cmd)]() -> bool {
                            if (op->settled->load(std::memory_order_acquire) ||
                                op->cancelled.load(std::memory_order_acquire)) {
                                if (op->timer) op->timer->cancel();
                                state->FreeChannelHandle(op->channel);
                                return true;
                            }
                            if (state->session_closed.load(std::memory_order_acquire) ||
                                state->controller_closed || state->session == nullptr) {
                                if (op->timer) op->timer->cancel();
                                state->FreeChannelHandle(op->channel);
                                if (!op->settled->exchange(true, std::memory_order_acq_rel)) {
                                    op->done->Complete(Return::Failure({
                                        .code = ht::TerminalErrorCode::Closed,
                                        .message = "SSH session is closed",
                                    }));
                                }
                                return true;
                            }

                            LIBSSH2_SESSION* raw_session = Raw(state->session);
                            if (op->stage == ExecOpenState::Stage::OpenChannel) {
                                LIBSSH2_CHANNEL* ch = libssh2_channel_open_session(raw_session);
                                if (ch == nullptr) {
                                    if (libssh2_session_last_errno(raw_session) == LIBSSH2_ERROR_EAGAIN) {
                                        return false;
                                    }
                                    if (op->timer) op->timer->cancel();
                                    if (!op->settled->exchange(true, std::memory_order_acq_rel)) {
                                        op->done->Complete(Return::Failure({
                                            .code = ht::TerminalErrorCode::IoFailed,
                                            .message = "Failed to open SSH exec channel: " +
                                                LastSessionError(state->session),
                                        }));
                                    }
                                    return true;
                                }
                                op->channel = Wrap(ch);
                                op->stage = ExecOpenState::Stage::StartExec;
                            }

                            if (op->stage == ExecOpenState::Stage::StartExec) {
                                const int rc = libssh2_channel_exec(Raw(op->channel), cmd.c_str());
                                if (rc == LIBSSH2_ERROR_EAGAIN) {
                                    return false;
                                }
                                if (rc != 0) {
                                    if (op->timer) op->timer->cancel();
                                    state->FreeChannelHandle(op->channel);
                                    if (!op->settled->exchange(true, std::memory_order_acq_rel)) {
                                        op->done->Complete(Return::Failure({
                                            .code = ht::TerminalErrorCode::IoFailed,
                                            .message = "Failed to start SSH exec command: " +
                                                LastSessionError(state->session),
                                        }));
                                    }
                                    return true;
                                }

                                auto exec_ch = std::make_shared<ExecChannelImpl>(
                                    state,
                                    std::exchange(op->channel, nullptr),
                                    op->timer,
                                    op->done,
                                    op->settled);
                                op->active_exec = exec_ch;
                                state->exec_channels.push_back(std::move(exec_ch));
                                return true;
                            }

                            return true;
                        };
                        task.fail = [state, op](ht::TerminalError err) {
                            if (op->timer) op->timer->cancel();
                            state->FreeChannelHandle(op->channel);
                            if (!op->settled->exchange(true, std::memory_order_acq_rel)) {
                                op->done->Complete(Return::Failure(std::move(err)));
                            }
                        };
                        state->session_open_tasks.push_back(std::move(task));
                        state->Pump();
                    });

                std::weak_ptr<SshConnectionState> weak = state;
                return [weak, op] {
                    op->cancelled.store(true, std::memory_order_release);
                    if (const auto s = weak.lock()) {
                        (void)s->PostToWorker([weak, op] {
                            if (op->timer) op->timer->cancel();
                            if (const auto exec = op->active_exec.lock()) {
                                exec->CloseSync({
                                    .code = ht::TerminalErrorCode::Closed,
                                    .message = "SSH exec cancelled",
                                });
                            }
                            if (const auto locked = weak.lock()) {
                                locked->FreeChannelHandle(op->channel);
                                std::erase_if(locked->exec_channels, [](const auto& ch) {
                                    return !ch || ch->IsClosed();
                                });
                                locked->MaybeCloseSessionIfIdle();
                            }
                        });
                    }
                };
            });
    }

    bool IsSessionAlive() const noexcept override {
        return state_ != nullptr && !state_->session_closed.load(std::memory_order_acquire);
    }

    huxerui::Task<ht::TerminalResult<void>> CloseAsync() override {
        auto state = state_;
        if (!state) co_return ht::TerminalResult<void>::Success();
        co_return co_await huxerui::AwaitCallback<ht::TerminalResult<void>>(
            [state](huxerui::CallbackCompletion<ht::TerminalResult<void>> done) {
                state->PostToWorkerOrRunStopped([state, done = std::move(done)](bool running) mutable {
                    if (running) state->BeginControllerCloseOnWorker();
                    done.Complete(ht::TerminalResult<void>::Success());
                });
                return std::function<void()>{};
            });
    }

private:
    std::shared_ptr<SshConnectionState> state_;
};

} // namespace

std::shared_ptr<SshSessionController> MakeLibssh2SessionController(
    std::shared_ptr<SshConnectionState> state) {
    return std::make_shared<Libssh2SessionController>(std::move(state));
}

} // namespace paniterm::ssh::detail
