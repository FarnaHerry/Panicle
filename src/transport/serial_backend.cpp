module paniterm.transport;

import std;
import huxerui;
import huxerui.terminal;
import DeviceIO;
import paniterm.transport.detail;

namespace paniterm::transport {

namespace dio = huxerui::deviceio;
namespace ht = huxerui::terminal;

namespace {

dio::Parity MapParity(SerialParity parity) noexcept {
    switch (parity) {
        case SerialParity::None: return dio::Parity::None;
        case SerialParity::Odd: return dio::Parity::Odd;
        case SerialParity::Even: return dio::Parity::Even;
    }
    return dio::Parity::None;
}

dio::StopBits MapStopBits(SerialStopBits stop) noexcept {
    switch (stop) {
        case SerialStopBits::One:
        case SerialStopBits::OnePointFive:
            return dio::StopBits::One;
        case SerialStopBits::Two:
            return dio::StopBits::Two;
    }
    return dio::StopBits::One;
}

ht::TerminalError MapDeviceError(const dio::DeviceError& err, ht::TerminalErrorCode fallback) {
    ht::TerminalErrorCode code = fallback;
    switch (err.code) {
        case dio::DeviceErrorCode::Unsupported:
            code = ht::TerminalErrorCode::Unsupported;
            break;
        case dio::DeviceErrorCode::InvalidArgument:
            code = ht::TerminalErrorCode::InvalidConfiguration;
            break;
        case dio::DeviceErrorCode::Closed:
            code = ht::TerminalErrorCode::Closed;
            break;
        case dio::DeviceErrorCode::PermissionRequired:
        case dio::DeviceErrorCode::PermissionDenied:
        case dio::DeviceErrorCode::Busy:
        case dio::DeviceErrorCode::Disconnected:
        case dio::DeviceErrorCode::Timeout:
        case dio::DeviceErrorCode::Io:
            code = fallback;
            break;
    }
    return {.code = code, .message = err.message};
}

std::string StripWindowsDevicePrefix(std::string_view name) {
    if (name.starts_with("\\\\.\\") || name.starts_with("\\\\?\\")) {
        return std::string(name.substr(4));
    }
    return std::string(name);
}

bool EqualsAsciiCaseInsensitive(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        auto lower = [](char c) noexcept -> char {
            return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
        };
        if (lower(a[i]) != lower(b[i])) return false;
    }
    return true;
}

bool PortNameMatches(std::string_view candidate, std::string_view target) {
    if (candidate == target) return true;
    const std::string c_stripped = StripWindowsDevicePrefix(candidate);
    const std::string t_stripped = StripWindowsDevicePrefix(target);
    return EqualsAsciiCaseInsensitive(c_stripped, t_stripped);
}

const dio::SerialPortInfo* FindPortMatch(
    const std::vector<dio::SerialPortInfo>& ports,
    std::string_view port_name,
    std::uint64_t preferred_token) {
    if (preferred_token != 0) {
        for (const auto& p : ports) {
            if (p.id.token == preferred_token && PortNameMatches(p.name, port_name)) {
                return &p;
            }
        }
    }
    for (const auto& p : ports) {
        if (p.name == port_name) return &p;
    }
    for (const auto& p : ports) {
        if (PortNameMatches(p.name, port_name)) return &p;
    }
    return nullptr;
}

struct PendingSerialRead {
    std::uint64_t id = 0;
    std::size_t max_bytes = 0;
    huxerui::CallbackCompletion<ht::TerminalResult<ht::TerminalRead>> done;
};

struct SerialIoState : std::enable_shared_from_this<SerialIoState> {
    dio::SerialConnection conn;
    bool local_echo = false;
    bool crlf = false;
    bool closed = false;
    std::uint64_t next_read_id = 1;
    std::vector<std::byte> rx_buffer;
    std::optional<ht::TerminalExit> peer_exit;
    std::optional<ht::TerminalError> fatal_error;
    std::optional<PendingSerialRead> pending_read;
    std::optional<huxerui::CallbackCompletion<void>> wake_reader;
    std::optional<huxerui::TaskHandle> reader_task;

    SerialIoState(dio::SerialConnection in_conn, bool in_local_echo, bool in_crlf)
        : conn(std::move(in_conn)), local_echo(in_local_echo), crlf(in_crlf) {}

    void WakeReaderIfNeeded() {
        if (rx_buffer.size() < 65536 && wake_reader) {
            auto wake = std::move(*wake_reader);
            wake_reader.reset();
            wake.Complete();
        }
    }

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
            WakeReaderIfNeeded();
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
};

huxerui::Task<void> RunSerialReaderLoop(std::shared_ptr<SerialIoState> state) {
    while (!state->closed) {
        if (state->rx_buffer.size() >= 65536) {
            co_await huxerui::AwaitCallback<void>(
                [state](huxerui::CallbackCompletion<void> done) -> std::function<void()> {
                    if (state->closed || state->rx_buffer.size() < 65536) {
                        done.Complete();
                        return {};
                    }
                    state->wake_reader.emplace(std::move(done));
                    return [state] { state->wake_reader.reset(); };
                });
            if (state->closed) co_return;
        }

        dio::ReadResult res = co_await state->conn.ReadAsync(8192);
        if (state->closed) co_return;
        if (!res.bytes.empty()) {
            state->rx_buffer.insert(state->rx_buffer.end(), res.bytes.begin(), res.bytes.end());
        }
        if (res.error) {
            if (res.error->code == dio::DeviceErrorCode::Disconnected) {
                state->peer_exit = ht::TerminalExit{.reason = ht::TerminalExitReason::Disconnected};
            } else {
                state->fatal_error = MapDeviceError(*res.error, ht::TerminalErrorCode::IoFailed);
            }
            state->DeliverReadIfReady();
            co_return;
        }
        state->DeliverReadIfReady();
    }
}

class DeviceIoSerialBackend final : public ht::TerminalBackend {
public:
    explicit DeviceIoSerialBackend(std::shared_ptr<SerialIoState> state)
        : state_(std::move(state)) {}

    ~DeviceIoSerialBackend() override {
        if (!state_ || state_->closed) return;
        state_->closed = true;
        if (state_->wake_reader) {
            auto wake = std::move(*state_->wake_reader);
            state_->wake_reader.reset();
            wake.Complete();
        }
        if (state_->pending_read) {
            auto req = std::move(*state_->pending_read);
            state_->pending_read.reset();
            req.done.Complete(ht::TerminalResult<ht::TerminalRead>::Failure({
                .code = ht::TerminalErrorCode::Closed,
                .message = "Transport session closed",
            }));
        }
        if (state_->reader_task) {
            state_->reader_task->Cancel();
            state_->reader_task.reset();
        }
    }

    huxerui::Task<ht::TerminalResult<ht::TerminalRead>> ReadAsync(std::size_t maximum_bytes) override {
        auto state = state_;
        co_return co_await huxerui::AwaitCallback<ht::TerminalResult<ht::TerminalRead>>(
            [state, maximum_bytes](huxerui::CallbackCompletion<ht::TerminalResult<ht::TerminalRead>> done)
                -> std::function<void()> {
                if (state->closed) {
                    done.Complete(ht::TerminalResult<ht::TerminalRead>::Failure({
                        .code = ht::TerminalErrorCode::Closed,
                        .message = "Transport session is closed",
                    }));
                    return {};
                }
                if (maximum_bytes == 0) {
                    done.Complete(ht::TerminalResult<ht::TerminalRead>::Failure({
                        .code = ht::TerminalErrorCode::InvalidConfiguration,
                        .message = "Read size must be positive",
                    }));
                    return {};
                }
                if (state->pending_read) {
                    auto prev = std::move(*state->pending_read);
                    state->pending_read.reset();
                    prev.done.Complete(ht::TerminalResult<ht::TerminalRead>::Failure({
                        .code = ht::TerminalErrorCode::IoFailed,
                        .message = "Superseded by newer read request",
                    }));
                }
                const std::uint64_t id = state->next_read_id++;
                state->pending_read.emplace(PendingSerialRead{
                    .id = id,
                    .max_bytes = maximum_bytes,
                    .done = std::move(done),
                });
                state->DeliverReadIfReady();
                return [state, id] {
                    if (state->pending_read && state->pending_read->id == id) {
                        state->pending_read.reset();
                    }
                };
            });
    }

    huxerui::Task<ht::TerminalResult<void>> WriteAsync(huxerui::Bytes bytes) override {
        auto state = state_;
        if (state->closed) {
            co_return ht::TerminalResult<void>::Failure({
                .code = ht::TerminalErrorCode::Closed,
                .message = "Transport session is closed",
            });
        }
        if (state->fatal_error) {
            co_return ht::TerminalResult<void>::Failure(*state->fatal_error);
        }
        if (state->peer_exit) {
            co_return ht::TerminalResult<void>::Failure({
                .code = ht::TerminalErrorCode::Closed,
                .message = "Peer closed connection",
            });
        }
        if (state->local_echo) {
            auto echo = detail::BuildLocalEchoBytes(bytes);
            if (!echo.empty()) {
                state->rx_buffer.insert(state->rx_buffer.end(), echo.begin(), echo.end());
                state->DeliverReadIfReady();
            }
        }
        auto outbound = detail::ApplyCrlfOutbound(bytes, state->crlf);
        dio::WriteResult wr = co_await state->conn.WriteAsync(std::move(outbound));
        if (wr.error) {
            co_return ht::TerminalResult<void>::Failure(
                MapDeviceError(*wr.error, state->closed ? ht::TerminalErrorCode::Closed : ht::TerminalErrorCode::IoFailed));
        }
        co_return ht::TerminalResult<void>::Success();
    }

    huxerui::Task<ht::TerminalResult<void>> ResizeAsync(ht::TerminalSize) override {
        co_return ht::TerminalResult<void>::Success();
    }

    huxerui::Task<ht::TerminalResult<void>> CloseAsync() override {
        auto state = state_;
        if (!state->closed) {
            state->closed = true;
            if (state->wake_reader) {
                auto wake = std::move(*state->wake_reader);
                state->wake_reader.reset();
                wake.Complete();
            }
            if (state->pending_read) {
                auto req = std::move(*state->pending_read);
                state->pending_read.reset();
                req.done.Complete(ht::TerminalResult<ht::TerminalRead>::Failure({
                    .code = ht::TerminalErrorCode::Closed,
                    .message = "Transport session closed",
                }));
            }
            if (state->reader_task) {
                state->reader_task->Cancel();
                state->reader_task.reset();
            }
        }
        co_await state->conn.CloseAsync();
        co_return ht::TerminalResult<void>::Success();
    }

private:
    std::shared_ptr<SerialIoState> state_;
};

} // namespace

ValidationResult ValidateSerialConfig(const SerialConfig& config) {
    if (config.port_name.empty()) {
        return {.ok = false, .error = "Serial port path cannot be empty"};
    }
    if (config.baud_rate == 0) {
        return {.ok = false, .error = "Baud rate must be positive"};
    }
    if (config.data_bits < 5 || config.data_bits > 8) {
        return {.ok = false, .error = "Data bits must be between 5 and 8"};
    }
    if (config.stop_bits == SerialStopBits::OnePointFive) {
        return {.ok = false, .error = "1.5 stop bits is not supported"};
    }
    if (config.data_bits == 5 && config.stop_bits == SerialStopBits::Two) {
        return {.ok = false, .error = "Two stop bits with 5 data bits is not supported"};
    }
    if (config.flow_control != SerialFlowControl::None) {
        return {.ok = false, .error = "Serial flow control is not supported"};
    }
    return {.ok = true};
}

huxerui::Task<ht::TerminalResult<std::vector<SerialPortInfo>>>
DiscoverSerialPortsAsync(std::shared_ptr<dio::Serial> serial) {
    if (!serial) {
        co_return ht::TerminalResult<std::vector<SerialPortInfo>>::Failure({
            .code = ht::TerminalErrorCode::StartFailed,
            .message = "DeviceIO Serial service is unavailable",
        });
    }
    auto res = co_await serial->EnumerateAsync();
    if (!res.Succeeded()) {
        co_return ht::TerminalResult<std::vector<SerialPortInfo>>::Failure(
            MapDeviceError(res.Error(), ht::TerminalErrorCode::IoFailed));
    }
    std::vector<SerialPortInfo> out;
    out.reserve(res.Value().size());
    for (const auto& p : res.Value()) {
        out.push_back({.path = p.name, .label = p.name, .token = p.id.token});
    }
    std::ranges::sort(out, {}, &SerialPortInfo::path);
    co_return ht::TerminalResult<std::vector<SerialPortInfo>>::Success(std::move(out));
}

huxerui::Task<ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>>
ConnectSerialAsync(
    std::shared_ptr<dio::Serial> serial,
    const huxerui::TaskScope& tasks,
    SerialConfig config,
    std::uint64_t port_token) {
    const auto valid = ValidateSerialConfig(config);
    if (!valid.ok) {
        co_return ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Failure({
            .code = ht::TerminalErrorCode::InvalidConfiguration,
            .message = valid.error,
        });
    }
    if (!serial) {
        co_return ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Failure({
            .code = ht::TerminalErrorCode::StartFailed,
            .message = "DeviceIO Serial service is unavailable",
        });
    }

    auto listed = co_await serial->EnumerateAsync();
    if (!listed.Succeeded()) {
        co_return ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Failure(
            MapDeviceError(listed.Error(), ht::TerminalErrorCode::StartFailed));
    }
    const dio::SerialPortInfo* match = FindPortMatch(listed.Value(), config.port_name, port_token);
    if (match == nullptr) {
        co_return ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Failure({
            .code = ht::TerminalErrorCode::StartFailed,
            .message = "Serial port not found: " + config.port_name,
        });
    }

    const dio::SerialSettings settings{
        .baud_rate = config.baud_rate,
        .data_bits = config.data_bits,
        .parity = MapParity(config.parity),
        .stop_bits = MapStopBits(config.stop_bits),
    };
    auto opened = co_await serial->OpenAsync(match->id, settings);
    if (!opened.Succeeded()) {
        auto err = MapDeviceError(opened.Error(), ht::TerminalErrorCode::StartFailed);
        err.message = config.port_name + ": " + err.message;
        co_return ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Failure(std::move(err));
    }

    auto state = std::make_shared<SerialIoState>(std::move(opened).Value(), config.local_echo, config.crlf);
    state->reader_task = tasks.Launch([state]() -> huxerui::Task<void> {
        co_await RunSerialReaderLoop(state);
    });
    co_return ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Success(
        std::make_unique<DeviceIoSerialBackend>(std::move(state)));
}

} // namespace paniterm::transport
