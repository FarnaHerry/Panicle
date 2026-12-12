export module paniterm.ssh;

import std;
import huxerui;
import huxerui.terminal;

namespace paniterm::ssh {

export enum class AuthMethod {
    Auto,
    PublicKey,
    Password,
    KeyboardInteractive,
};

export struct JumpHopConfig {
    std::string host;
    std::uint16_t port = 22;
    std::string username;
    AuthMethod auth = AuthMethod::Auto;
    std::string private_key_path;
    std::string passphrase;
    std::string password;
    std::filesystem::path known_hosts_path;
    bool strict_host_key = true;
    bool persist_trusted_host_key = true;
    int connect_timeout_ms = 10'000;

    bool operator==(const JumpHopConfig&) const = default;
};

export enum class TunnelKind {
    LocalForward,
    DynamicSocks5,
};

export struct SshTunnelRule {
    std::string id;
    TunnelKind kind = TunnelKind::LocalForward;
    std::string listen_host = "127.0.0.1";
    std::uint16_t listen_port = 0;
    std::string target_host;
    std::uint16_t target_port = 0;
    bool auto_start = false;

    bool operator==(const SshTunnelRule&) const = default;
};

export struct ActiveTunnelInfo {
    std::string id;
    TunnelKind kind = TunnelKind::LocalForward;
    std::string listen_host;
    std::uint16_t bound_port = 0;
    std::string target_host;
    std::uint16_t target_port = 0;
    std::size_t active_connections = 0;
    std::string last_error;

    bool operator==(const ActiveTunnelInfo&) const = default;
};

export struct HostConfig {
    std::string host;
    std::uint16_t port = 22;
    std::string username;
    AuthMethod auth = AuthMethod::Auto;
    std::string private_key_path;
    std::string passphrase;
    std::string password;
    std::filesystem::path known_hosts_path;
    bool strict_host_key = true;
    bool persist_trusted_host_key = true;
    int connect_timeout_ms = 10'000;
    bool open_terminal_channel = true;
    std::vector<JumpHopConfig> jump_hosts;
    std::vector<SshTunnelRule> tunnels;
};

export struct ValidationResult {
    bool ok = false;
    std::string error;
};

export struct HostKeyChallenge {
    std::string host;
    std::uint16_t port = 22;
    std::string key_type;
    std::string sha256_fingerprint;
    bool mismatch = false;
};

export using HostKeyConfirmFn = std::function<huxerui::Task<bool>(HostKeyChallenge)>;

export enum class SftpEntryKind {
    File,
    Directory,
    Symlink,
    Other,
};

export struct SftpEntry {
    std::string name;
    std::string full_path;
    SftpEntryKind kind = SftpEntryKind::Other;
    std::uint64_t size = 0;
    std::uint64_t mtime = 0;
    std::uint32_t permissions = 0;

    bool operator==(const SftpEntry&) const = default;
};

export struct TransferProgress {
    std::uint64_t transferred = 0;
    std::uint64_t total = 0;
};

export using TransferProgressFn = std::function<void(TransferProgress)>;

export class SftpClient {
public:
    virtual ~SftpClient() = default;

    virtual huxerui::Task<huxerui::terminal::TerminalResult<std::string>>
    RealPathAsync(std::string path) = 0;

    virtual huxerui::Task<huxerui::terminal::TerminalResult<std::vector<SftpEntry>>>
    ListDirAsync(std::string path) = 0;

    virtual huxerui::Task<huxerui::terminal::TerminalResult<void>>
    MkdirAsync(std::string path) = 0;

    virtual huxerui::Task<huxerui::terminal::TerminalResult<void>>
    RenameAsync(std::string old_path, std::string new_path) = 0;

    virtual huxerui::Task<huxerui::terminal::TerminalResult<void>>
    RemoveAsync(std::string path, bool is_directory) = 0;

    virtual huxerui::Task<huxerui::terminal::TerminalResult<std::uint64_t>>
    UploadFileAsync(
        huxerui::FileReference local_file,
        std::string remote_path,
        TransferProgressFn on_progress = {},
        std::shared_ptr<std::atomic<bool>> cancel_flag = {}) = 0;

    virtual huxerui::Task<huxerui::terminal::TerminalResult<std::uint64_t>>
    UploadLocalPathAsync(
        std::string local_path,
        std::string remote_path,
        TransferProgressFn on_progress = {},
        std::shared_ptr<std::atomic<bool>> cancel_flag = {}) = 0;

    virtual huxerui::Task<huxerui::terminal::TerminalResult<std::uint64_t>>
    DownloadFileAsync(
        std::string remote_path,
        huxerui::File local_file,
        std::uint64_t expected_size = 0,
        TransferProgressFn on_progress = {},
        std::shared_ptr<std::atomic<bool>> cancel_flag = {}) = 0;

    virtual huxerui::Task<huxerui::terminal::TerminalResult<void>>
    CloseAsync() = 0;
};

export class SshTunnelManager {
public:
    virtual ~SshTunnelManager() = default;

    virtual huxerui::Task<huxerui::terminal::TerminalResult<ActiveTunnelInfo>>
    StartTunnelAsync(SshTunnelRule rule) = 0;

    virtual huxerui::Task<huxerui::terminal::TerminalResult<void>>
    StopTunnelAsync(std::string id) = 0;

    virtual std::vector<ActiveTunnelInfo> ListActiveTunnels() const = 0;

    virtual bool IsSessionAlive() const noexcept = 0;

    virtual huxerui::Task<huxerui::terminal::TerminalResult<void>>
    CloseAsync() = 0;
};

export struct Socks5GreetingResult {
    bool complete = false;
    bool accepted = false;
    std::size_t consumed = 0;
    std::string error;
};

export struct Socks5RequestResult {
    bool complete = false;
    bool ok = false;
    std::uint8_t reply_code = 0;
    std::string dest_host;
    std::uint16_t dest_port = 0;
    std::size_t consumed = 0;
    std::string error;
};

export struct RemoteSystemInfo {
    std::string os_kind;
    std::string os_label;
    std::string kernel_version;
    std::string timezone;
    std::optional<double> uptime_seconds;

    bool operator==(const RemoteSystemInfo&) const = default;
};

export struct SshExecResult {
    int exit_code = -1;
    std::string exit_signal;
    std::string stdout_text;
    std::string stderr_text;
};

// 复用已认证 SSH 会话的通道控制器：负责按需开启新终端子通道与执行一次性只读探针命令
export class SshSessionController {
public:
    virtual ~SshSessionController() = default;

    virtual huxerui::Task<huxerui::terminal::TerminalResult<std::unique_ptr<huxerui::terminal::TerminalBackend>>>
    OpenTerminalAsync(huxerui::terminal::TerminalSize initial_size) = 0;

    virtual huxerui::Task<huxerui::terminal::TerminalResult<SshExecResult>>
    ExecCommandAsync(std::string command, int timeout_ms = 8000) = 0;

    virtual bool IsSessionAlive() const noexcept = 0;

    virtual huxerui::Task<huxerui::terminal::TerminalResult<void>>
    CloseAsync() = 0;
};

export struct ConnectOptions {
    HostConfig config;
    huxerui::terminal::TerminalSize initial_size;
    HostKeyConfirmFn on_host_key;
};

export struct ConnectResult {
    std::unique_ptr<huxerui::terminal::TerminalBackend> backend;
    std::shared_ptr<SftpClient> sftp;
    std::shared_ptr<SshTunnelManager> tunnels;
    std::shared_ptr<SshSessionController> controller;
    std::string remote_banner;
    std::string host_key_type;
    std::string host_key_fingerprint;
};

export struct LatencyProbeResult {
    bool reachable = false;
    int rtt_ms = -1;

    bool operator==(const LatencyProbeResult&) const = default;
};

export struct SshExecOptions {
    HostConfig config;
    std::string command;
    HostKeyConfirmFn on_host_key;
};

export ValidationResult ValidateHostConfig(const HostConfig& config);
export ValidationResult ValidateTunnelRule(
    const SshTunnelRule& rule,
    bool allow_ephemeral_listen_port = false);
export std::string MakeTunnelRuleId();

export Socks5GreetingResult ParseSocks5Greeting(std::span<const std::byte> data);
export Socks5RequestResult ParseSocks5ConnectRequest(std::span<const std::byte> data);
export std::array<std::byte, 2> EncodeSocks5MethodSelection(bool no_auth_ok);
export std::array<std::byte, 10> EncodeSocks5Reply(std::uint8_t reply_code);

export bool IsSafeSingleSegmentName(std::string_view name);

export std::string JoinRemotePath(std::string_view base, std::string_view child);

export std::string ParentRemotePath(std::string_view path);

export std::string Libssh2Version();

export std::filesystem::path DefaultKnownHostsPath();

export std::string Base64Encode(std::span<const std::byte> data);

export void SecureClearString(std::string& value) noexcept;
export void ClearHostSecrets(HostConfig& cfg) noexcept;

export struct HostSecretGuard {
    HostConfig& ref;
    // 任意退出路径均擦除本配置仍持有的目标和跳板秘密
    ~HostSecretGuard() { ClearHostSecrets(ref); }
};

export struct SshKeyEntry {
    std::string name;
    std::filesystem::path private_path;
    std::filesystem::path public_path;
    bool has_private = false;
    bool has_public = false;
    std::string key_type;
    std::string fingerprint;
    std::string comment;
    std::string public_key_line;

    bool operator==(const SshKeyEntry&) const = default;
};

export struct KnownHostEntry {
    std::size_t index = 0;
    std::string host_pattern;
    std::string key_type;
    std::string key_prefix;
    std::string sha256_fingerprint;

    bool operator==(const KnownHostEntry&) const = default;
};

export std::filesystem::path DefaultSshDir();

export std::vector<SshKeyEntry> DiscoverSshKeys(const std::filesystem::path& ssh_dir = DefaultSshDir());

export std::string ComputeOpenSshPublicFingerprint(std::string_view public_key_line);

export huxerui::terminal::TerminalResult<SshKeyEntry> GenerateEcdsaKeyPair(
    const std::filesystem::path& ssh_dir,
    std::string_view filename,
    std::string_view comment = {});

export std::vector<KnownHostEntry> ListKnownHosts(
    const std::filesystem::path& known_hosts_path = DefaultKnownHostsPath());

export bool RemoveKnownHostEntry(
    std::size_t index,
    const std::filesystem::path& known_hosts_path = DefaultKnownHostsPath());

export bool RemoveKnownHostEntryMatching(
    std::string_view host_pattern,
    std::string_view key_type,
    std::string_view sha256_fingerprint,
    const std::filesystem::path& known_hosts_path = DefaultKnownHostsPath());

export huxerui::Task<huxerui::terminal::TerminalResult<ConnectResult>>
ConnectSshAsync(ConnectOptions options);

export huxerui::Task<huxerui::terminal::TerminalResult<SshExecResult>>
ExecSshCommandAsync(SshExecOptions options);

export LatencyProbeResult ProbeTcpLatency(
    std::string_view host,
    std::uint16_t port,
    int timeout_ms = 2500);

export std::string BuildRemoteSystemInfoProbeCommand();

export RemoteSystemInfo ParseRemoteSystemInfoOutput(std::string_view stdout_text);

export std::string FormatUptimeSeconds(double seconds, bool zh_locale = false);

namespace detail {

export enum class KnownHostCheckOutcome {
    Match,
    Mismatch,
    NotFound,
    Error,
};

export std::string KnownHostKeyTypeLabel(int key_type);

export KnownHostCheckOutcome CheckKnownHostKey(
    const std::string& host,
    std::uint16_t port,
    const char* key_bytes,
    std::size_t key_len,
    int key_type,
    const std::filesystem::path& custom_known_hosts_path);

export bool SaveTrustedHostKey(
    const std::string& host,
    std::uint16_t port,
    const char* key_bytes,
    std::size_t key_len,
    int key_type,
    const std::filesystem::path& custom_known_hosts_path,
    std::string& error_out);

} // namespace detail

} // namespace paniterm::ssh
