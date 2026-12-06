module paniterm.transport.detail;

import std;
import huxerui;
import huxerui.terminal;

namespace paniterm::transport::detail {

namespace ht = huxerui::terminal;

std::vector<std::byte> ApplyCrlfOutbound(std::span<const std::byte> data, bool crlf) {
    if (!crlf) return {data.begin(), data.end()};
    std::vector<std::byte> out;
    out.reserve(data.size() + 8);
    for (std::size_t i = 0; i < data.size(); ++i) {
        const auto ch = static_cast<unsigned char>(data[i]);
        if (ch == '\r') {
            out.push_back(std::byte{'\r'});
            const bool next_lf = (i + 1 < data.size() && static_cast<unsigned char>(data[i + 1]) == '\n');
            if (!next_lf) out.push_back(std::byte{'\n'});
        } else if (ch == '\n' && (i == 0 || static_cast<unsigned char>(data[i - 1]) != '\r')) {
            out.push_back(std::byte{'\r'});
            out.push_back(std::byte{'\n'});
        } else {
            out.push_back(data[i]);
        }
    }
    return out;
}

std::vector<std::byte> BuildLocalEchoBytes(std::span<const std::byte> raw_tx) {
    std::vector<std::byte> out;
    out.reserve(raw_tx.size() + 8);
    for (std::size_t i = 0; i < raw_tx.size(); ++i) {
        const auto ch = static_cast<unsigned char>(raw_tx[i]);
        if (ch == '\r') {
            out.push_back(std::byte{'\r'});
            out.push_back(std::byte{'\n'});
        } else if (ch == '\x7f' || ch == '\b') {
            out.push_back(std::byte{'\b'});
            out.push_back(std::byte{' '});
            out.push_back(std::byte{'\b'});
        } else {
            out.push_back(raw_tx[i]);
        }
    }
    return out;
}

namespace {

struct PendingRead {
    std::size_t max_bytes = 0;
    huxerui::CallbackCompletion<ht::TerminalResult<ht::TerminalRead>> done;
};

struct PendingWrite {
    huxerui::Bytes bytes;
    huxerui::CallbackCompletion<ht::TerminalResult<void>> done;
};

struct StreamState : std::enable_shared_from_this<StreamState> {
    std::unique_ptr<ByteStreamAdapter> adapter;
    StreamLineOptions options;
    std::atomic<bool> close_posted{false};
    bool closed = false;
    bool reading = false;
    bool writing = false;
    std::vector<std::byte> rx_buffer;
    std::array<std::byte, 8192> raw_read_buf{};
    std::optional<PendingRead> pending_read;
    std::deque<PendingWrite> pending_writes;
    std::optional<ht::TerminalExit> peer_exit;
    std::optional<ht::TerminalError> fatal_error;

    StreamState(std::unique_ptr<ByteStreamAdapter> in_adapter, StreamLineOptions in_options)
        : adapter(std::move(in_adapter)), options(in_options) {}

    void DeliverReadIfReady() {
        if (!pending_read) return;
        if (!rx_buffer.empty()) {
            const std::size_t count = std::min(pending_read->max_bytes, rx_buffer.size());
            huxerui::Bytes chunk(
                rx_buffer.begin(),
                rx_buffer.begin() + static_cast<std::ptrdiff_t>(count));
            rx_buffer.erase(rx_buffer.begin(), rx_buffer.begin() + static_cast<std::ptrdiff_t>(count));
            auto req = std::move(*pending_read);
            pending_read.reset();
            req.done.Complete(ht::TerminalResult<ht::TerminalRead>::Success(ht::TerminalRead(std::move(chunk))));
            return;
        }
        if (peer_exit) {
            auto req = std::move(*pending_read);
            pending_read.reset();
            req.done.Complete(ht::TerminalResult<ht::TerminalRead>::Success(ht::TerminalRead(*peer_exit)));
            return;
        }
        if (fatal_error) {
            auto req = std::move(*pending_read);
            pending_read.reset();
            req.done.Complete(ht::TerminalResult<ht::TerminalRead>::Failure(*fatal_error));
        }
    }

    void FailPendingWrites(const ht::TerminalError& err) {
        while (!pending_writes.empty()) {
            auto req = std::move(pending_writes.front());
            pending_writes.pop_front();
            req.done.Complete(ht::TerminalResult<void>::Failure(err));
        }
    }

    void Pump() {
        DeliverReadIfReady();
        if (closed || fatal_error || peer_exit) return;

        if (!reading && rx_buffer.size() < 65536) {
            reading = true;
            std::weak_ptr<StreamState> weak = shared_from_this();
            adapter->AsyncReadSome(
                raw_read_buf,
                [weak](std::error_code ec, std::size_t bytes_transferred) {
                    const auto self = weak.lock();
                    if (!self) return;
                    self->reading = false;
                    if (bytes_transferred > 0) {
                        auto transformed = self->adapter->TransformInbound(
                            std::span<const std::byte>(self->raw_read_buf.data(), bytes_transferred));
                        self->rx_buffer.insert(self->rx_buffer.end(), transformed.begin(), transformed.end());
                    }
                    if (ec) {
                        if (!self->closed) {
                            if (ec == std::errc::operation_canceled) {
                                self->peer_exit = ht::TerminalExit{.reason = ht::TerminalExitReason::Disconnected};
                            } else if (ec.value() == 2 && std::string_view(ec.category().name()) == "asio.misc") {
                                self->peer_exit = ht::TerminalExit{.reason = ht::TerminalExitReason::Disconnected};
                            } else if (ec == std::errc::connection_reset || ec == std::errc::broken_pipe ||
                                       ec == std::errc::not_connected) {
                                self->peer_exit = ht::TerminalExit{.reason = ht::TerminalExitReason::Disconnected};
                            } else {
                                self->fatal_error = ht::TerminalError{
                                    .code = ht::TerminalErrorCode::IoFailed,
                                    .message = ec.message(),
                                };
                            }
                        }
                        self->DeliverReadIfReady();
                        if (self->fatal_error) {
                            self->FailPendingWrites(*self->fatal_error);
                        }
                        return;
                    }
                    self->Pump();
                });
        }

        if (!writing && !pending_writes.empty()) {
            writing = true;
            auto req = std::move(pending_writes.front());
            pending_writes.pop_front();

            if (options.local_echo) {
                auto echo = BuildLocalEchoBytes(req.bytes);
                rx_buffer.insert(rx_buffer.end(), echo.begin(), echo.end());
                DeliverReadIfReady();
            }

            const auto line_adjusted = ApplyCrlfOutbound(req.bytes, options.crlf);
            auto outbound = std::make_shared<std::vector<std::byte>>(
                adapter->TransformOutbound(line_adjusted));
            std::weak_ptr<StreamState> weak = shared_from_this();
            adapter->AsyncWrite(
                *outbound,
                [weak, outbound, done = std::move(req.done)](std::error_code ec, std::size_t) mutable {
                    const auto self = weak.lock();
                    if (!self) {
                        done.Complete(ht::TerminalResult<void>::Failure({
                            .code = ht::TerminalErrorCode::Closed,
                            .message = "Stream closed",
                        }));
                        return;
                    }
                    self->writing = false;
                    if (ec) {
                        done.Complete(ht::TerminalResult<void>::Failure({
                            .code = self->closed ? ht::TerminalErrorCode::Closed : ht::TerminalErrorCode::IoFailed,
                            .message = ec.message(),
                        }));
                    } else {
                        done.Complete(ht::TerminalResult<void>::Success());
                    }
                    self->Pump();
                });
        }
    }

    void CloseOnWorker() {
        if (closed) return;
        closed = true;
        adapter->CloseSync();
        const ht::TerminalError err{
            .code = ht::TerminalErrorCode::Closed,
            .message = "Transport session closed",
        };
        if (pending_read) {
            auto r = std::move(*pending_read);
            pending_read.reset();
            r.done.Complete(ht::TerminalResult<ht::TerminalRead>::Failure(err));
        }
        FailPendingWrites(err);
    }
};

class StreamBackend final : public ht::TerminalBackend {
public:
    explicit StreamBackend(std::shared_ptr<StreamState> state) : state_(std::move(state)) {}

    ~StreamBackend() override {
        if (state_ && state_->adapter && !state_->close_posted.exchange(true, std::memory_order_acq_rel)) {
            state_->adapter->PostTask([state = state_] { state->CloseOnWorker(); });
        }
    }

    huxerui::Task<ht::TerminalResult<ht::TerminalRead>> ReadAsync(std::size_t maximum_bytes) override {
        auto state = state_;
        co_return co_await huxerui::AwaitCallback<ht::TerminalResult<ht::TerminalRead>>(
            [state, maximum_bytes](huxerui::CallbackCompletion<ht::TerminalResult<ht::TerminalRead>> done) {
                state->adapter->PostTask([state, maximum_bytes, done = std::move(done)]() mutable {
                    if (state->closed) {
                        done.Complete(ht::TerminalResult<ht::TerminalRead>::Failure({
                            .code = ht::TerminalErrorCode::Closed,
                            .message = "Transport session is closed",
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
                    state->adapter->PostTask([state] { state->pending_read.reset(); });
                };
            });
    }

    huxerui::Task<ht::TerminalResult<void>> WriteAsync(huxerui::Bytes bytes) override {
        auto state = state_;
        co_return co_await huxerui::AwaitCallback<ht::TerminalResult<void>>(
            [state, bytes = std::move(bytes)](huxerui::CallbackCompletion<ht::TerminalResult<void>> done) mutable {
                state->adapter->PostTask([state, bytes = std::move(bytes), done = std::move(done)]() mutable {
                    if (state->closed) {
                        done.Complete(ht::TerminalResult<void>::Failure({
                            .code = ht::TerminalErrorCode::Closed,
                            .message = "Transport session is closed",
                        }));
                        return;
                    }
                    state->pending_writes.push_back(PendingWrite{
                        .bytes = std::move(bytes),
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
                state->adapter->PostTask([state, size, done = std::move(done)]() mutable {
                    if (!state->closed) state->adapter->OnResize(size);
                    done.Complete(ht::TerminalResult<void>::Success());
                });
                return std::function<void()>{};
            });
    }

    huxerui::Task<ht::TerminalResult<void>> CloseAsync() override {
        auto state = state_;
        state->close_posted.store(true, std::memory_order_release);
        co_return co_await huxerui::AwaitCallback<ht::TerminalResult<void>>(
            [state](huxerui::CallbackCompletion<ht::TerminalResult<void>> done) {
                state->adapter->PostTask([state, done = std::move(done)]() mutable {
                    state->CloseOnWorker();
                    done.Complete(ht::TerminalResult<void>::Success());
                });
                return std::function<void()>{};
            });
    }

private:
    std::shared_ptr<StreamState> state_;
};

} // namespace

std::unique_ptr<ht::TerminalBackend> CreateStreamTerminalBackend(
    std::unique_ptr<ByteStreamAdapter> adapter,
    StreamLineOptions options) {
    auto state = std::make_shared<StreamState>(std::move(adapter), options);
    state->adapter->PostTask([state] { state->Pump(); });
    return std::make_unique<StreamBackend>(std::move(state));
}

} // namespace paniterm::transport::detail
