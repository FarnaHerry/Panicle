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

export struct ConnectOptions {
    HostConfig config;
    huxerui::terminal::TerminalSize initial_size;
    HostKeyConfirmFn on_host_key;
};

export ValidationResult ValidateHostConfig(const HostConfig& config);

export std::string Libssh2Version();

export std::filesystem::path DefaultKnownHostsPath();

export std::string Base64Encode(std::span<const std::byte> data);

export huxerui::Task<huxerui::terminal::TerminalResult<std::unique_ptr<huxerui::terminal::TerminalBackend>>>
ConnectSshAsync(ConnectOptions options);

} // namespace panicle::ssh
