export module paniterm.cli;

import std;
import huxerui;
export import paniterm.cli.runner;
import paniterm.ssh;
import paniterm.hosts;
import paniterm.settings;
import paniterm.transport;

namespace paniterm::cli {

export enum class CliFormat {
    Text,
    Json,
};

export enum class HostKeyPolicy {
    Strict,
    Tofu,
    Accept,
};

export enum class TlsVerifyPolicy {
    Strict,
    Accept,
};

export enum class TargetScheme {
    SavedOrHost,
    Ssh,
    RawTcp,
    Telnet,
    TlsTcp,
    UnixSocket,
    Serial,
};

export struct ParsedTarget {
    TargetScheme scheme = TargetScheme::SavedOrHost;
    std::string raw;
    std::string user;
    std::string host;
    std::uint16_t port = 0;
    std::string path;
    std::uint32_t baud_rate = 115200;

    bool operator==(const ParsedTarget&) const = default;
};

export struct ForwardParseResult {
    bool ok = false;
    paniterm::ssh::TunnelKind kind = paniterm::ssh::TunnelKind::LocalForward;
    std::string listen_host = "127.0.0.1";
    std::uint16_t listen_port = 0;
    std::string target_host;
    std::uint16_t target_port = 0;
    std::string error;

    bool operator==(const ForwardParseResult&) const = default;
};

export struct CliIo {
    std::function<void(std::string_view)> write_out;
    std::function<void(std::string_view)> write_err;
};

export CliIo DefaultCliIo();

export ParsedTarget ParseTargetSpec(std::string_view raw);

export ForwardParseResult ParseForwardSpec(
    std::string_view raw,
    paniterm::ssh::TunnelKind kind);

export std::optional<std::vector<std::byte>> DecodePayloadBytes(
    std::string_view payload,
    bool hex_mode);

export std::string EncodeHexLower(std::span<const std::byte> data);

export void AttachConsoleOnWindowsIfNeeded();

export std::optional<std::string> ReadEnvVar(std::string_view name);

export bool StopSignalRequested() noexcept;

export void InstallSignalHandlers();

export int RunCliArgs(
    std::span<const std::string_view> args,
    const CliIo& io = DefaultCliIo());

export std::optional<int> TryRunCli(int argc, const char* const* argv);

export struct CommonSshFlags {
    CliFormat fmt = CliFormat::Text;
    std::optional<std::filesystem::path> hosts_file;
    std::optional<std::filesystem::path> known_hosts;
    std::optional<std::string> user;
    std::optional<std::uint16_t> port;
    std::optional<std::string> key_path;
    std::optional<std::string> password_env;
    std::optional<std::string> passphrase_env;
    std::optional<std::string> jump_host_id;
    std::optional<int> timeout_ms;
    HostKeyPolicy host_key_policy = HostKeyPolicy::Strict;
    std::optional<std::string> trust_fingerprint;
};

export struct SshTargetResolution {
    bool ok = false;
    std::string error_code = "invalid_args";
    std::string error_message;
    paniterm::ssh::HostConfig config;
};

// 为无头命令解析最终认证配置，调用方负责把结果交给 SSH 传输层
export SshTargetResolution ResolveSshConfig(std::string_view target, const CommonSshFlags& flags,
                                           const paniterm::session::AppSettings& settings);

const paniterm::session::SavedHost* FindSavedHost(const std::vector<paniterm::session::SavedHost>& hosts,
                                                 std::string_view key);

namespace detail {

int HandleHelpCommand(const CliIo& io, CliFormat fmt);
int HandleVersionCommand(const CliIo& io, CliFormat fmt);
int HandleHostCommand(std::span<const std::string_view> args, const CliIo& io, CliFormat fmt);
int HandleDiscoverCommand(std::span<const std::string_view> args, const CliIo& io, CliFormat fmt);

} // namespace detail

} // namespace paniterm::cli
