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

export enum class TcpMode {
    Raw,
    Telnet,
    Tls,
};

export struct TcpConfig {
    std::string host;
    std::uint16_t port = 23;
    TcpMode mode = TcpMode::Telnet;
    int connect_timeout_ms = 10'000;
    bool local_echo = false;
    bool crlf = true;
    bool strict_tls = true;

    bool operator==(const TcpConfig&) const = default;
};

export struct TlsCertChallenge {
    std::string host;
    std::uint16_t port = 443;
    std::string subject;
    std::string sha256_fingerprint;
};

export using TlsCertConfirmFn = std::function<huxerui::Task<bool>(TlsCertChallenge)>;

export struct TcpConnectOptions {
    TcpConfig config;
    huxerui::terminal::TerminalSize initial_size;
    TlsCertConfirmFn on_tls_cert;
};

export class TelnetCodec {
public:
    explicit TelnetCodec(huxerui::terminal::TerminalSize initial_size = {});

    std::vector<std::byte> ProcessInbound(
        std::span<const std::byte> data,
        std::vector<std::byte>& reply_out);

    std::vector<std::byte> EncodeOutbound(std::span<const std::byte> data) const;

    std::vector<std::byte> EncodeResize(huxerui::terminal::TerminalSize size);

    bool NawsEnabled() const noexcept { return naws_enabled_; }
    bool ServerEchoEnabled() const noexcept { return server_echo_; }

private:
    enum class State { Data, Iac, Command, Subneg, SubnegIac };

    State state_ = State::Data;
    std::byte cmd_{0};
    std::vector<std::byte> sb_buf_;
    huxerui::terminal::TerminalSize size_;
    bool naws_enabled_ = false;
    bool server_echo_ = false;
};

export ValidationResult ValidateSerialConfig(const SerialConfig& config);
export ValidationResult ValidateTcpConfig(const TcpConfig& config);

export std::vector<SerialPortInfo> DiscoverSerialPorts();

export huxerui::Task<huxerui::terminal::TerminalResult<std::unique_ptr<huxerui::terminal::TerminalBackend>>>
ConnectSerialAsync(SerialConfig config);

export huxerui::Task<huxerui::terminal::TerminalResult<std::unique_ptr<huxerui::terminal::TerminalBackend>>>
ConnectTcpAsync(TcpConnectOptions options);

} // namespace panicle::transport
