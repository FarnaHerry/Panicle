export module panicle.ssh;

import std;
import huxerui;
import huxerui.terminal;

namespace panicle::ssh {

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
    int connect_timeout_ms = 10'000;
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
    int connect_timeout_ms = 10'000;
    std::vector<JumpHopConfig> jump_hosts;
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
    DownloadFileAsync(
        std::string remote_path,
        huxerui::File local_file,
        std::uint64_t expected_size = 0,
        TransferProgressFn on_progress = {},
        std::shared_ptr<std::atomic<bool>> cancel_flag = {}) = 0;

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
};

export ValidationResult ValidateHostConfig(const HostConfig& config);

export bool IsSafeSingleSegmentName(std::string_view name);

export std::string JoinRemotePath(std::string_view base, std::string_view child);

export std::string ParentRemotePath(std::string_view path);

export std::string Libssh2Version();

export std::filesystem::path DefaultKnownHostsPath();

export std::string Base64Encode(std::span<const std::byte> data);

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

export huxerui::Task<huxerui::terminal::TerminalResult<ConnectResult>>
ConnectSshAsync(ConnectOptions options);

} // namespace panicle::ssh
