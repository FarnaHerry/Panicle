export module paniterm.transport;

import std;
import huxerui;
import huxerui.terminal;
import DeviceIO;
import paniterm.settings;

namespace paniterm::transport {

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
    std::uint64_t token = 0;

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
    std::string verify_error;
};

export using TlsCertConfirmFn = std::function<huxerui::Task<bool>(TlsCertChallenge)>;

export struct TcpConnectOptions {
    TcpConfig config;
    huxerui::terminal::TerminalSize initial_size;
    TlsCertConfirmFn on_tls_cert;
};

export struct UnixSocketConfig {
    std::string socket_path;
    int connect_timeout_ms = 5000;
    bool local_echo = false;
    bool crlf = true;

    bool operator==(const UnixSocketConfig&) const = default;
};

export enum class ContainerRuntime {
    Docker,
    Podman,
};

export struct ContainerInfo {
    ContainerRuntime runtime = ContainerRuntime::Docker;
    std::string id;
    std::string name;
    std::string image;
    std::string status;

    bool operator==(const ContainerInfo&) const = default;
};

export struct ContainerConfig {
    ContainerRuntime runtime = ContainerRuntime::Docker;
    std::string container_name;
    std::string shell = "/bin/sh";

    bool operator==(const ContainerConfig&) const = default;
};

export struct WslConfig {
    std::string distro;
    std::string login_account;

    bool operator==(const WslConfig&) const = default;
};

export struct CommandLaunchSpec {
    std::string executable;
    std::vector<std::string> arguments;

    bool operator==(const CommandLaunchSpec&) const = default;
};

export struct LocalShellInfo {
    std::string name;
    std::string path;
    bool is_default = false;

    bool operator==(const LocalShellInfo&) const = default;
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
    std::array<bool, 256> local_enabled_{};
    std::array<bool, 256> local_refused_{};
    std::array<bool, 256> remote_enabled_{};
    std::array<bool, 256> remote_refused_{};
};

export ValidationResult ValidateSerialConfig(const SerialConfig& config);
export ValidationResult ValidateTcpConfig(const TcpConfig& config);
export ValidationResult ValidateUnixSocketConfig(const UnixSocketConfig& config);
export ValidationResult ValidateContainerConfig(const ContainerConfig& config);
export ValidationResult ValidateWslConfig(const WslConfig& config);

export huxerui::Task<huxerui::terminal::TerminalResult<std::vector<SerialPortInfo>>>
DiscoverSerialPortsAsync(std::shared_ptr<huxerui::deviceio::Serial> serial);
export std::vector<ContainerInfo> ParseContainerPsOutput(
    ContainerRuntime runtime,
    std::string_view stdout_text);
export std::vector<std::string> ParseWslListOutput(std::span<const std::byte> raw_bytes);
export std::vector<ContainerInfo> DiscoverContainers();
export std::vector<std::string> DiscoverWslDistros();
export std::vector<LocalShellInfo> DiscoverLocalShells();
export CommandLaunchSpec BuildContainerExecSpec(const ContainerConfig& config);
export CommandLaunchSpec BuildWslLaunchSpec(const WslConfig& config);
export std::string FormatWslCommandLine(const WslConfig& config);

export huxerui::Task<huxerui::terminal::TerminalResult<std::unique_ptr<huxerui::terminal::TerminalBackend>>>
ConnectSerialAsync(
    std::shared_ptr<huxerui::deviceio::Serial> serial,
    const huxerui::TaskScope& tasks,
    SerialConfig config,
    std::uint64_t port_token = 0);

export huxerui::Task<huxerui::terminal::TerminalResult<std::unique_ptr<huxerui::terminal::TerminalBackend>>>
ConnectTcpAsync(TcpConnectOptions options);

export huxerui::Task<huxerui::terminal::TerminalResult<std::unique_ptr<huxerui::terminal::TerminalBackend>>>
ConnectUnixSocketAsync(UnixSocketConfig config);

export huxerui::Task<huxerui::terminal::TerminalResult<std::unique_ptr<huxerui::terminal::TerminalBackend>>>
ConnectWslAsync(
    WslConfig config,
    huxerui::terminal::TerminalSize initial_size = {.columns = 80, .rows = 24});

export huxerui::Task<huxerui::terminal::TerminalResult<std::unique_ptr<huxerui::terminal::TerminalBackend>>>
ConnectLocalPtyAsync(
    huxerui::terminal::TerminalShellOptions shell,
    huxerui::terminal::TerminalSize initial_size = {.columns = 80, .rows = 24});

export void SetGlobalTerminalCursorStyle(paniterm::session::TerminalCursorStyle style);

export paniterm::session::TerminalCursorStyle GetGlobalTerminalCursorStyle() noexcept;

export std::string RewriteDefaultCursorReset(
    std::string_view chunk,
    paniterm::session::TerminalCursorStyle default_style,
    std::string& pending_tail);

export std::unique_ptr<huxerui::terminal::TerminalBackend> WrapTerminalBackendWithCursorMode(
    std::unique_ptr<huxerui::terminal::TerminalBackend> inner,
    huxerui::TaskScope tasks);

} // namespace paniterm::transport
