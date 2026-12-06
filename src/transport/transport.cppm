export module panicle.transport;

import std;
import huxerui;
import huxerui.terminal;

namespace panicle::transport {

export enum class SerialParity {
    None,
    Odd,
    Even,
};

export enum class SerialStopBits {
    One,
    OnePointFive,
    Two,
};

export enum class SerialFlowControl {
    None,
    Software,
    Hardware,
};

export struct SerialConfig {
    std::string port_name;
    std::uint32_t baud_rate = 115200;
    std::uint8_t data_bits = 8;
    SerialParity parity = SerialParity::None;
    SerialStopBits stop_bits = SerialStopBits::One;
    SerialFlowControl flow_control = SerialFlowControl::None;
    bool local_echo = false;
    bool crlf = false;

    bool operator==(const SerialConfig&) const = default;
};

export struct SerialPortInfo {
    std::string path;
    std::string label;

    bool operator==(const SerialPortInfo&) const = default;
};

export struct ValidationResult {
    bool ok = false;
    std::string error;
};

export ValidationResult ValidateSerialConfig(const SerialConfig& config);

export std::vector<SerialPortInfo> DiscoverSerialPorts();

export huxerui::Task<huxerui::terminal::TerminalResult<std::unique_ptr<huxerui::terminal::TerminalBackend>>>
ConnectSerialAsync(SerialConfig config);

} // namespace panicle::transport
