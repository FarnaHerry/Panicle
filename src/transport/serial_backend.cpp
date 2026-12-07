module;

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <asio/buffer.hpp>
#include <asio/error.hpp>
#include <asio/executor_work_guard.hpp>
#include <asio/io_context.hpp>
#include <asio/post.hpp>
#include <asio/serial_port.hpp>
#include <asio/write.hpp>

module paniterm.transport;

import std;
import huxerui;
import huxerui.terminal;
import paniterm.transport.detail;

namespace paniterm::transport {

namespace ht = huxerui::terminal;

namespace {

asio::serial_port_base::parity::type MapParity(SerialParity parity) noexcept {
    switch (parity) {
        case SerialParity::None: return asio::serial_port_base::parity::none;
        case SerialParity::Odd: return asio::serial_port_base::parity::odd;
        case SerialParity::Even: return asio::serial_port_base::parity::even;
    }
    return asio::serial_port_base::parity::none;
}

asio::serial_port_base::stop_bits::type MapStopBits(SerialStopBits stop) noexcept {
    switch (stop) {
        case SerialStopBits::One: return asio::serial_port_base::stop_bits::one;
        case SerialStopBits::OnePointFive: return asio::serial_port_base::stop_bits::onepointfive;
        case SerialStopBits::Two: return asio::serial_port_base::stop_bits::two;
    }
    return asio::serial_port_base::stop_bits::one;
}

asio::serial_port_base::flow_control::type MapFlowControl(SerialFlowControl flow) noexcept {
    switch (flow) {
        case SerialFlowControl::None: return asio::serial_port_base::flow_control::none;
        case SerialFlowControl::Software: return asio::serial_port_base::flow_control::software;
        case SerialFlowControl::Hardware: return asio::serial_port_base::flow_control::hardware;
    }
    return asio::serial_port_base::flow_control::none;
}

struct SerialOwner {
    asio::io_context io;
    asio::executor_work_guard<asio::io_context::executor_type> work;
    asio::serial_port port;

    SerialOwner() : work(asio::make_work_guard(io)), port(io) {}

    void StopIo() {
        asio::error_code ec;
        if (port.is_open()) {
            port.cancel(ec);
            port.close(ec);
        }
        work.reset();
        io.stop();
    }

    ~SerialOwner() {
        StopIo();
    }
};

class SerialAdapter final : public detail::ByteStreamAdapter {
public:
    SerialAdapter() : owner_(std::make_shared<SerialOwner>()) {}

    ~SerialAdapter() override {
        auto owner = owner_;
        if (worker_.joinable()) {
            if (worker_.get_id() == std::this_thread::get_id()) {
                CloseSync();
                if (owner) owner->StopIo();
                worker_.detach();
            } else {
                if (owner) {
                    asio::post(owner->io, [owner] { owner->StopIo(); });
                }
                worker_.join();
            }
        } else {
            CloseSync();
            if (owner) owner->StopIo();
        }
    }

    std::error_code Open(const SerialConfig& config) {
        std::error_code ec;
        std::string device_path = config.port_name;
#ifdef _WIN32
        // Windows 下打开 COM10 及以上编号串口必须带 \\.\ 设备前缀
        if (!device_path.starts_with("\\\\.\\") && device_path.size() >= 5) {
            const bool is_com =
                (device_path[0] == 'C' || device_path[0] == 'c') &&
                (device_path[1] == 'O' || device_path[1] == 'o') &&
                (device_path[2] == 'M' || device_path[2] == 'm');
            if (is_com) {
                bool all_digits = true;
                for (std::size_t i = 3; i < device_path.size(); ++i) {
                    if (device_path[i] < '0' || device_path[i] > '9') {
                        all_digits = false;
                        break;
                    }
                }
                if (all_digits) {
                    device_path = "\\\\.\\" + device_path;
                }
            }
        }
#endif
        owner_->port.open(device_path, ec);
        if (ec) return ec;

        owner_->port.set_option(asio::serial_port_base::baud_rate(config.baud_rate), ec);
        if (ec) { asio::error_code ignored; owner_->port.close(ignored); return ec; }

        owner_->port.set_option(asio::serial_port_base::character_size(config.data_bits), ec);
        if (ec) { asio::error_code ignored; owner_->port.close(ignored); return ec; }

        owner_->port.set_option(asio::serial_port_base::parity(MapParity(config.parity)), ec);
        if (ec) { asio::error_code ignored; owner_->port.close(ignored); return ec; }

        owner_->port.set_option(asio::serial_port_base::stop_bits(MapStopBits(config.stop_bits)), ec);
        if (ec) { asio::error_code ignored; owner_->port.close(ignored); return ec; }

        owner_->port.set_option(asio::serial_port_base::flow_control(MapFlowControl(config.flow_control)), ec);
        if (ec) { asio::error_code ignored; owner_->port.close(ignored); return ec; }

        worker_ = std::thread([o = owner_] { o->io.run(); });
        return {};
    }

    void PostTask(std::function<void()> task) override {
        asio::post(owner_->io, std::move(task));
    }

    void AsyncReadSome(
        std::span<std::byte> buffer,
        std::function<void(std::error_code, std::size_t)> on_done) override {
        owner_->port.async_read_some(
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
        asio::async_write(
            owner_->port,
            asio::buffer(data.data(), data.size()),
            [cb = std::move(on_done)](const asio::error_code& ec, std::size_t n) mutable {
                cb(ec, n);
            });
    }

    void CloseSync() override {
        if (!owner_) return;
        asio::error_code ec;
        if (owner_->port.is_open()) {
            owner_->port.cancel(ec);
            owner_->port.close(ec);
        }
    }

private:
    std::shared_ptr<SerialOwner> owner_;
    std::thread worker_;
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
    return {.ok = true};
}

std::vector<SerialPortInfo> DiscoverSerialPorts() {
    std::vector<SerialPortInfo> out;
#ifdef _WIN32
    std::vector<wchar_t> buf(65536, L'\0');
    const DWORD len = ::QueryDosDeviceW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (len > 0) {
        const wchar_t* p = buf.data();
        while (*p != L'\0') {
            std::wstring ws(p);
            if (ws.size() >= 4 && ws.compare(0, 3, L"COM") == 0 && ws[3] >= L'0' && ws[3] <= L'9') {
                std::string name;
                for (wchar_t ch : ws) name.push_back(static_cast<char>(ch));
                out.push_back({.path = name, .label = name});
            }
            p += ws.size() + 1;
        }
    }
#elif defined(__APPLE__)
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator("/dev", ec)) {
        const std::string name = entry.path().filename().string();
        if (!name.starts_with("cu.")) continue;
        if (name == "cu.Bluetooth-Incoming-Port" || name == "cu.debug-console") continue;
        out.push_back({.path = entry.path().string(), .label = name});
    }
#else
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator("/sys/class/tty", ec)) {
        const std::string name = entry.path().filename().string();
        if (!std::filesystem::exists(entry.path() / "device", ec)) continue;
        const std::string dev = "/dev/" + name;
        if (std::filesystem::exists(dev, ec)) {
            out.push_back({.path = dev, .label = dev});
        }
    }
    for (const auto& entry : std::filesystem::directory_iterator("/dev", ec)) {
        const std::string name = entry.path().filename().string();
        if (!(name.starts_with("ttyUSB") || name.starts_with("ttyACM") || name.starts_with("rfcomm"))) continue;
        const std::string dev = entry.path().string();
        if (std::ranges::find(out, dev, &SerialPortInfo::path) == out.end()) {
            out.push_back({.path = dev, .label = dev});
        }
    }
#endif
    std::ranges::sort(out, {}, &SerialPortInfo::path);
    return out;
}

huxerui::Task<ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>>
ConnectSerialAsync(SerialConfig config) {
    const auto valid = ValidateSerialConfig(config);
    if (!valid.ok) {
        co_return ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Failure({
            .code = ht::TerminalErrorCode::InvalidConfiguration,
            .message = valid.error,
        });
    }

    co_return co_await huxerui::AwaitCallback<ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>>(
        [config = std::move(config)](
            huxerui::CallbackCompletion<ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>> done) mutable {
            std::thread([config = std::move(config), done = std::move(done)]() mutable {
                auto adapter = std::make_unique<SerialAdapter>();
                if (const std::error_code ec = adapter->Open(config)) {
                    done.Complete(ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Failure({
                        .code = ht::TerminalErrorCode::StartFailed,
                        .message = config.port_name + ": " + ec.message(),
                    }));
                    return;
                }
                auto backend = detail::CreateStreamTerminalBackend(
                    std::move(adapter),
                    {.local_echo = config.local_echo, .crlf = config.crlf});
                done.Complete(ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Success(std::move(backend)));
            }).detach();
            return std::function<void()>{};
        });
}

} // namespace paniterm::transport
