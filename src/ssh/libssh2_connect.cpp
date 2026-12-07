module;

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif
#include <libssh2.h>

module paniterm.ssh;

import std;
import asio;
import mcpplibs.os;
import huxerui;
import huxerui.terminal;
import paniterm.ssh.state;

namespace paniterm::ssh {

namespace detail {

std::string SaveTrustedHostKey(OpaqueSession* opaque_session, const JumpHopConfig& config);

namespace {

constexpr std::size_t kMaxExecOutputBytes = 16ULL * 1024ULL * 1024ULL;

inline LIBSSH2_SESSION* Raw(OpaqueSession* s) noexcept { return reinterpret_cast<LIBSSH2_SESSION*>(s); }
inline OpaqueSession* Wrap(LIBSSH2_SESSION* s) noexcept { return reinterpret_cast<OpaqueSession*>(s); }
inline OpaqueChannel* Wrap(LIBSSH2_CHANNEL* c) noexcept { return reinterpret_cast<OpaqueChannel*>(c); }

JumpHopConfig ToHopConfig(const HostConfig& cfg) {
    return JumpHopConfig{
        .host = cfg.host,
        .port = cfg.port,
        .username = cfg.username,
        .auth = cfg.auth,
        .private_key_path = cfg.private_key_path,
        .passphrase = cfg.passphrase,
        .password = cfg.password,
        .known_hosts_path = cfg.known_hosts_path,
        .strict_host_key = cfg.strict_host_key,
        .persist_trusted_host_key = cfg.persist_trusted_host_key,
        .connect_timeout_ms = cfg.connect_timeout_ms,
    };
}

void ClearHopSecrets(JumpHopConfig& cfg) noexcept {
    SecureClearString(cfg.password);
    SecureClearString(cfg.passphrase);
}

void ClearHostSecrets(HostConfig& cfg) noexcept {
    SecureClearString(cfg.password);
    SecureClearString(cfg.passphrase);
    for (auto& hop : cfg.jump_hosts) {
        ClearHopSecrets(hop);
    }
}

ValidationResult ValidateHop(const JumpHopConfig& config, std::string_view label) {
    const std::string prefix = label.empty() ? std::string() : (std::string(label) + ": ");
    if (config.host.empty()) return {.ok = false, .error = prefix + "host must not be empty"};
    if (config.port == 0) return {.ok = false, .error = prefix + "port must be in 1..65535"};
    if (config.username.empty()) return {.ok = false, .error = prefix + "username must not be empty"};
    return {.ok = true, .error = {}};
}

std::string KeyTypeLabel(int key_type) {
    switch (key_type) {
        case LIBSSH2_HOSTKEY_TYPE_RSA: return "ssh-rsa";
        case LIBSSH2_HOSTKEY_TYPE_DSS: return "ssh-dss";
        case LIBSSH2_HOSTKEY_TYPE_ECDSA_256: return "ecdsa-sha2-nistp256";
        case LIBSSH2_HOSTKEY_TYPE_ECDSA_384: return "ecdsa-sha2-nistp384";
        case LIBSSH2_HOSTKEY_TYPE_ECDSA_521: return "ecdsa-sha2-nistp521";
        case LIBSSH2_HOSTKEY_TYPE_ED25519: return "ssh-ed25519";
        default: return "unknown";
    }
}

std::string FormatSha256Fingerprint(LIBSSH2_SESSION* session) {
    const char* raw = libssh2_hostkey_hash(session, LIBSSH2_HOSTKEY_HASH_SHA256);
    if (raw == nullptr) return "SHA256:unavailable";
    std::string b64 = Base64Encode(
        std::span<const std::byte>{reinterpret_cast<const std::byte*>(raw), 32});
    while (!b64.empty() && b64.back() == '=') b64.pop_back();
    return "SHA256:" + b64;
}

bool LooksLikeUnsupportedEd25519Key(const std::filesystem::path& key_path) {
    const std::string fname = mcpplibs::os::fs::utf8(key_path.filename());
    if (fname.find("ed25519") != std::string::npos || fname.find("ED25519") != std::string::npos) {
        return true;
    }
    const auto pub_path = std::filesystem::path(key_path).concat(".pub");
    if (const auto pub = mcpplibs::os::fs::read(pub_path); pub.has_value()) {
        if (pub->starts_with("ssh-ed25519 ")) return true;
    }
    return false;
}

std::vector<std::filesystem::path> CandidatePrivateKeys(const JumpHopConfig& config) {
    std::vector<std::filesystem::path> out;
    if (!config.private_key_path.empty()) {
        out.push_back(mcpplibs::os::fs::from_utf8(config.private_key_path));
        return out;
    }
    const auto home = mcpplibs::os::dirs::home();
    if (!home.has_value() || home->empty()) return out;
    const auto ssh_dir = *home / ".ssh";
    for (const char* name : {"id_ecdsa", "id_rsa", "id_ed25519"}) {
        const auto p = ssh_dir / name;
        std::error_code ec;
        if (std::filesystem::is_regular_file(p, ec)) {
            out.push_back(p);
        }
    }
    return out;
}

struct HandshakeOutcome {
    bool ok = false;
    std::string error;
    bool host_key_needs_confirm = false;
    HostKeyChallenge challenge;
};

struct KbdInteractiveCtx {
    const std::string* password = nullptr;
};

void KbdInteractiveCallback(
    const char*, int, const char*, int, int num_prompts,
    const LIBSSH2_USERAUTH_KBDINT_PROMPT* prompts,
    LIBSSH2_USERAUTH_KBDINT_RESPONSE* responses,
    void** abstract) {
    if (abstract == nullptr || *abstract == nullptr || prompts == nullptr || responses == nullptr) return;
    const auto* ctx = static_cast<const KbdInteractiveCtx*>(*abstract);
    if (ctx->password == nullptr) return;
    for (int i = 0; i < num_prompts; ++i) {
        if (ctx->password->empty()) continue;
        const std::size_t len = ctx->password->size();
        auto* copy = static_cast<char*>(std::malloc(len + 1));
        if (copy == nullptr) continue;
        std::memcpy(copy, ctx->password->data(), len);
        copy[len] = '\0';
        responses[i].text = copy;
        responses[i].length = static_cast<unsigned int>(len);
    }
}

void ArmPhaseTimeout(
    const std::shared_ptr<SshConnectionState>& state,
    int timeout_ms,
    std::weak_ptr<asio::ip::tcp::resolver> resolver_weak = {}) {
    state->connect_timer.expires_after(std::chrono::milliseconds(std::max(500, timeout_ms)));
    state->connect_timer.async_wait([state, resolver_weak](asio::error_code ec) {
        if (ec == asio::error::operation_aborted) return;
        state->cancelled.store(true, std::memory_order_release);
        if (const auto res = resolver_weak.lock()) {
            res->cancel();
        }
        asio::error_code close_ec;
        state->sock.close(close_ec);
    });
}

asio::awaitable<HandshakeOutcome> HandshakeOnCurrentSocket(
    std::shared_ptr<SshConnectionState> state,
    const JumpHopConfig& config,
    bool connect_tcp) {
    HandshakeOutcome out;
    asio::error_code ec;
    if (connect_tcp) {
        auto resolver = std::make_shared<asio::ip::tcp::resolver>(state->io);
        ArmPhaseTimeout(state, config.connect_timeout_ms, resolver);
        const auto endpoints = co_await resolver->async_resolve(
            config.host, std::to_string(config.port),
            asio::redirect_error(asio::use_awaitable, ec));
        if (ec || state->cancelled.load(std::memory_order_acquire)) {
            state->connect_timer.cancel();
            out.error = state->cancelled.load()
                ? "Connection timed out"
                : ("DNS resolve failed: " + ec.message());
            co_return out;
        }

        co_await asio::async_connect(state->sock, endpoints, asio::redirect_error(asio::use_awaitable, ec));
        if (ec || state->cancelled.load(std::memory_order_acquire)) {
            state->connect_timer.cancel();
            out.error = state->cancelled.load()
                ? "Connection timed out"
                : ("TCP connect failed: " + ec.message());
            co_return out;
        }
    } else {
        ArmPhaseTimeout(state, config.connect_timeout_ms);
    }

    state->sock.non_blocking(true, ec);
    if (ec) {
        state->connect_timer.cancel();
        out.error = "Failed to enable non-blocking socket: " + ec.message();
        co_return out;
    }

    LIBSSH2_SESSION* raw_session = libssh2_session_init();
    if (raw_session == nullptr) {
        state->connect_timer.cancel();
        out.error = "Failed to allocate libssh2 session";
        co_return out;
    }
    state->session = Wrap(raw_session);
    libssh2_session_set_blocking(raw_session, 0);

    const auto fd = static_cast<libssh2_socket_t>(state->sock.native_handle());
    int rc = 0;
    while ((rc = libssh2_session_handshake(raw_session, fd)) == LIBSSH2_ERROR_EAGAIN) {
        if (state->cancelled.load(std::memory_order_acquire)) break;
        const auto wec = co_await WaitSessionIo(state->sock, state->session);
        if (wec) {
            state->connect_timer.cancel();
            out.error = state->cancelled.load()
                ? "SSH handshake timed out"
                : ("SSH handshake I/O error: " + wec.message());
            co_return out;
        }
    }
    state->connect_timer.cancel();
    if (state->cancelled.load(std::memory_order_acquire)) {
        out.error = "SSH handshake timed out";
        co_return out;
    }
    if (rc != 0) {
        out.error = "SSH handshake failed: " + LastSessionError(state->session);
        co_return out;
    }

    std::size_t hk_len = 0;
    int hk_type = 0;
    const char* hk_ptr = libssh2_session_hostkey(raw_session, &hk_len, &hk_type);
    if (hk_ptr == nullptr || hk_len == 0) {
        out.error = "Server provided no host key";
        co_return out;
    }

    out.challenge = HostKeyChallenge{
        .host = config.host,
        .port = config.port,
        .key_type = KeyTypeLabel(hk_type),
        .sha256_fingerprint = FormatSha256Fingerprint(raw_session),
        .mismatch = false,
    };

    const std::filesystem::path kh_path =
        config.known_hosts_path.empty() ? DefaultKnownHostsPath() : config.known_hosts_path;
    LIBSSH2_KNOWNHOSTS* hosts = libssh2_knownhost_init(raw_session);
    if (hosts == nullptr) {
        out.error = "Failed to initialize known_hosts";
        co_return out;
    }
    std::error_code fs_ec;
    if (std::filesystem::is_regular_file(kh_path, fs_ec)) {
        (void)libssh2_knownhost_readfile(
            hosts, mcpplibs::os::fs::utf8(kh_path).c_str(), LIBSSH2_KNOWNHOST_FILE_OPENSSH);
    }
    const int check = libssh2_knownhost_checkp(
        hosts, config.host.c_str(), static_cast<int>(config.port), hk_ptr, hk_len,
        LIBSSH2_KNOWNHOST_TYPE_PLAIN | LIBSSH2_KNOWNHOST_KEYENC_RAW, nullptr);
    libssh2_knownhost_free(hosts);

    if (check == LIBSSH2_KNOWNHOST_CHECK_MATCH) {
        out.ok = true;
        co_return out;
    }
    if (check == LIBSSH2_KNOWNHOST_CHECK_MISMATCH) {
        out.challenge.mismatch = true;
        out.host_key_needs_confirm = true;
        out.ok = true;
        co_return out;
    }
    if (check == LIBSSH2_KNOWNHOST_CHECK_NOTFOUND) {
        out.host_key_needs_confirm = config.strict_host_key;
        out.ok = true;
        co_return out;
    }

    out.error = "known_hosts check failed";
    co_return out;
}

asio::awaitable<std::string> AuthenticateCurrentSession(
    std::shared_ptr<SshConnectionState> state,
    JumpHopConfig config,
    bool persist_host_key) {
    struct SecretGuard {
        JumpHopConfig& ref;
        ~SecretGuard() { ClearHopSecrets(ref); }
    } secret_guard{config};

    LIBSSH2_SESSION* raw_session = Raw(state->session);
    if (persist_host_key && config.persist_trusted_host_key) {
        if (std::string err = SaveTrustedHostKey(state->session, config); !err.empty()) {
            co_return err;
        }
    }

    ArmPhaseTimeout(state, config.connect_timeout_ms);

    char* auth_list = nullptr;
    while ((auth_list = libssh2_userauth_list(
                raw_session, config.username.data(), static_cast<unsigned int>(config.username.size()))) ==
           nullptr) {
        if (libssh2_session_last_errno(raw_session) == LIBSSH2_ERROR_EAGAIN) {
            if (state->cancelled.load(std::memory_order_acquire)) {
                state->connect_timer.cancel();
                co_return "SSH authentication timed out";
            }
            const auto wec = co_await WaitSessionIo(state->sock, state->session);
            if (wec) {
                state->connect_timer.cancel();
                co_return state->cancelled.load()
                    ? "SSH authentication timed out"
                    : ("SSH auth probe error: " + wec.message());
            }
            continue;
        }
        break;
    }
    const std::string methods = auth_list != nullptr ? std::string(auth_list) : std::string();

    bool authenticated = (libssh2_userauth_authenticated(raw_session) != 0);
    const char* passphrase = config.passphrase.empty() ? nullptr : config.passphrase.c_str();
    bool saw_ed25519_key = false;

    if (!authenticated && (config.auth == AuthMethod::Auto || config.auth == AuthMethod::PublicKey)) {
        for (const auto& key_path : CandidatePrivateKeys(config)) {
            if (LooksLikeUnsupportedEd25519Key(key_path)) {
                saw_ed25519_key = true;
            }
            const std::string key_utf8 = mcpplibs::os::fs::utf8(key_path);
            std::filesystem::path pub_path = key_path;
            pub_path.concat(".pub");
            std::error_code pub_ec;
            const std::string pub_utf8 = std::filesystem::is_regular_file(pub_path, pub_ec)
                ? mcpplibs::os::fs::utf8(pub_path)
                : std::string{};
            const char* pub_arg = pub_utf8.empty() ? nullptr : pub_utf8.c_str();

            int rc = 0;
            while ((rc = libssh2_userauth_publickey_fromfile_ex(
                        raw_session,
                        config.username.data(),
                        static_cast<unsigned int>(config.username.size()),
                        pub_arg,
                        key_utf8.c_str(),
                        passphrase)) == LIBSSH2_ERROR_EAGAIN) {
                if (state->cancelled.load(std::memory_order_acquire)) {
                    state->connect_timer.cancel();
                    co_return "SSH authentication timed out";
                }
                const auto wec = co_await WaitSessionIo(state->sock, state->session);
                if (wec) {
                    state->connect_timer.cancel();
                    co_return state->cancelled.load()
                        ? "SSH authentication timed out"
                        : ("SSH publickey I/O error: " + wec.message());
                }
            }
            if (rc == 0) {
                authenticated = true;
                break;
            }
        }
    }

    if (!authenticated && !config.password.empty() &&
        (config.auth == AuthMethod::Auto || config.auth == AuthMethod::Password)) {
        int rc = 0;
        while ((rc = libssh2_userauth_password_ex(
                    raw_session,
                    config.username.data(),
                    static_cast<unsigned int>(config.username.size()),
                    config.password.data(),
                    static_cast<unsigned int>(config.password.size()),
                    nullptr)) == LIBSSH2_ERROR_EAGAIN) {
            if (state->cancelled.load(std::memory_order_acquire)) {
                state->connect_timer.cancel();
                co_return "SSH authentication timed out";
            }
            const auto wec = co_await WaitSessionIo(state->sock, state->session);
            if (wec) {
                state->connect_timer.cancel();
                co_return state->cancelled.load()
                    ? "SSH authentication timed out"
                    : ("SSH password I/O error: " + wec.message());
            }
        }
        if (rc == 0) authenticated = true;
    }

    if (!authenticated && !config.password.empty() &&
        (config.auth == AuthMethod::Auto || config.auth == AuthMethod::KeyboardInteractive)) {
        KbdInteractiveCtx kbd_ctx{.password = &config.password};
        void** abs = libssh2_session_abstract(raw_session);
        void* prev_abs = abs != nullptr ? *abs : nullptr;
        if (abs != nullptr) *abs = &kbd_ctx;
        int rc = 0;
        while ((rc = libssh2_userauth_keyboard_interactive_ex(
                    raw_session,
                    config.username.data(),
                    static_cast<unsigned int>(config.username.size()),
                    &KbdInteractiveCallback)) == LIBSSH2_ERROR_EAGAIN) {
            if (state->cancelled.load(std::memory_order_acquire)) {
                if (abs != nullptr) *abs = prev_abs;
                state->connect_timer.cancel();
                co_return "SSH authentication timed out";
            }
            const auto wec = co_await WaitSessionIo(state->sock, state->session);
            if (wec) {
                if (abs != nullptr) *abs = prev_abs;
                state->connect_timer.cancel();
                co_return state->cancelled.load()
                    ? "SSH authentication timed out"
                    : ("SSH keyboard-interactive I/O error: " + wec.message());
            }
        }
        if (abs != nullptr) *abs = prev_abs;
        if (rc == 0) authenticated = true;
    }

    state->connect_timer.cancel();
    if (!authenticated) {
        std::string msg = "Authentication failed on " + config.username + "@" + config.host;
        if (!methods.empty()) {
            msg += " (server methods: " + methods + ")";
        }
        if (saw_ed25519_key) {
            msg += " [note: built-in mbedtls backend supports RSA/ECDSA PEM keys; Ed25519 keys are unsupported]";
        }
        co_return msg;
    }
    co_return std::string();
}

asio::awaitable<std::string> AuthenticateAndOpenTunnel(
    std::shared_ptr<SshConnectionState> state,
    JumpHopConfig hop_cfg,
    bool persist_host_key,
    std::string next_host,
    std::uint16_t next_port) {
    const int timeout_ms = hop_cfg.connect_timeout_ms;
    if (std::string auth_err = co_await AuthenticateCurrentSession(state, std::move(hop_cfg), persist_host_key);
        !auth_err.empty()) {
        co_return auth_err;
    }
    ArmPhaseTimeout(state, timeout_ms);
    auto err = co_await OpenJumpTunnelChannel(state, std::move(next_host), next_port);
    state->connect_timer.cancel();
    co_return err;
}

asio::awaitable<std::string> AuthenticateAndOpenShell(
    std::shared_ptr<SshConnectionState> state,
    HostConfig config,
    huxerui::terminal::TerminalSize initial_size,
    bool persist_host_key) {
    struct HostSecretGuard {
        HostConfig& ref;
        ~HostSecretGuard() { ClearHostSecrets(ref); }
    } host_secret_guard{config};

    const int timeout_ms = config.connect_timeout_ms;
    if (std::string auth_err = co_await AuthenticateCurrentSession(
            state, ToHopConfig(config), persist_host_key);
        !auth_err.empty()) {
        co_return auth_err;
    }

    if (!config.open_terminal_channel) {
        state->terminal_closed = true;
        co_return std::string();
    }

    ArmPhaseTimeout(state, timeout_ms);

    LIBSSH2_SESSION* raw_session = Raw(state->session);
    LIBSSH2_CHANNEL* channel = nullptr;
    while ((channel = libssh2_channel_open_session(raw_session)) == nullptr) {
        if (libssh2_session_last_errno(raw_session) == LIBSSH2_ERROR_EAGAIN) {
            if (state->cancelled.load(std::memory_order_acquire)) {
                state->connect_timer.cancel();
                co_return "SSH channel open timed out";
            }
            const auto wec = co_await WaitSessionIo(state->sock, state->session);
            if (wec) {
                state->connect_timer.cancel();
                co_return state->cancelled.load()
                    ? "SSH channel open timed out"
                    : ("SSH channel open error: " + wec.message());
            }
            continue;
        }
        state->connect_timer.cancel();
        co_return "Failed to open SSH session channel: " + LastSessionError(state->session);
    }
    state->channel = Wrap(channel);

    const int cols = std::max(1, initial_size.columns);
    const int rows = std::max(1, initial_size.rows);
    int rc = 0;
    while ((rc = libssh2_channel_request_pty_ex(
                channel, "xterm-256color", 14, nullptr, 0, cols, rows, 0, 0)) == LIBSSH2_ERROR_EAGAIN) {
        if (state->cancelled.load(std::memory_order_acquire)) {
            state->connect_timer.cancel();
            co_return "SSH PTY request timed out";
        }
        const auto wec = co_await WaitSessionIo(state->sock, state->session);
        if (wec) {
            state->connect_timer.cancel();
            co_return state->cancelled.load()
                ? "SSH PTY request timed out"
                : ("SSH PTY request error: " + wec.message());
        }
    }
    if (rc != 0) {
        state->connect_timer.cancel();
        co_return "Failed to request SSH PTY: " + LastSessionError(state->session);
    }

    while ((rc = libssh2_channel_shell(channel)) == LIBSSH2_ERROR_EAGAIN) {
        if (state->cancelled.load(std::memory_order_acquire)) {
            state->connect_timer.cancel();
            co_return "SSH shell start timed out";
        }
        const auto wec = co_await WaitSessionIo(state->sock, state->session);
        if (wec) {
            state->connect_timer.cancel();
            co_return state->cancelled.load()
                ? "SSH shell start timed out"
                : ("SSH shell start error: " + wec.message());
        }
    }
    state->connect_timer.cancel();
    if (rc != 0) {
        co_return "Failed to start remote shell: " + LastSessionError(state->session);
    }

    co_return std::string();
}

asio::awaitable<std::pair<std::string, SshExecResult>> RunExecOnAuthenticatedSession(
    std::shared_ptr<SshConnectionState> state,
    std::string command,
    int timeout_ms) {
    SshExecResult out;
    LIBSSH2_SESSION* raw_session = Raw(state->session);
    ArmPhaseTimeout(state, timeout_ms);

    LIBSSH2_CHANNEL* channel = nullptr;
    while ((channel = libssh2_channel_open_session(raw_session)) == nullptr) {
        if (libssh2_session_last_errno(raw_session) == LIBSSH2_ERROR_EAGAIN) {
            if (state->cancelled.load(std::memory_order_acquire)) {
                state->connect_timer.cancel();
                co_return std::pair{"SSH exec timed out", out};
            }
            const auto wec = co_await WaitSessionIo(state->sock, state->session);
            if (wec) {
                state->connect_timer.cancel();
                co_return std::pair{
                    state->cancelled.load() ? "SSH exec timed out" : ("SSH channel open error: " + wec.message()),
                    out,
                };
            }
            continue;
        }
        state->connect_timer.cancel();
        co_return std::pair{"Failed to open SSH session channel: " + LastSessionError(state->session), out};
    }

    int rc = 0;
    while ((rc = libssh2_channel_exec(channel, command.c_str())) == LIBSSH2_ERROR_EAGAIN) {
        if (state->cancelled.load(std::memory_order_acquire)) {
            state->connect_timer.cancel();
            libssh2_channel_free(channel);
            co_return std::pair{"SSH exec timed out", out};
        }
        const auto wec = co_await WaitSessionIo(state->sock, state->session);
        if (wec) {
            state->connect_timer.cancel();
            libssh2_channel_free(channel);
            co_return std::pair{
                state->cancelled.load() ? "SSH exec timed out" : ("SSH exec error: " + wec.message()),
                out,
            };
        }
    }
    state->connect_timer.cancel();
    if (rc != 0) {
        const std::string err = "Failed to execute remote command: " + LastSessionError(state->session);
        libssh2_channel_free(channel);
        co_return std::pair{err, out};
    }

    std::array<char, 16384> buf{};
    bool stdout_done = false;
    bool stderr_done = false;
    while (!stdout_done || !stderr_done) {
        bool progressed = false;
        if (!stdout_done) {
            const auto n = libssh2_channel_read(channel, buf.data(), buf.size());
            if (n > 0) {
                if (out.stdout_text.size() + out.stderr_text.size() + static_cast<std::size_t>(n) >
                    kMaxExecOutputBytes) {
                    libssh2_channel_free(channel);
                    co_return std::pair{"SSH exec output exceeded 16 MiB limit", out};
                }
                out.stdout_text.append(buf.data(), static_cast<std::size_t>(n));
                progressed = true;
            } else if (n == 0) {
                stdout_done = true;
            } else if (n != LIBSSH2_ERROR_EAGAIN) {
                const std::string err = "SSH stdout read failed: " + LastSessionError(state->session);
                libssh2_channel_free(channel);
                co_return std::pair{err, out};
            }
        }
        if (!stderr_done) {
            const auto n = libssh2_channel_read_stderr(channel, buf.data(), buf.size());
            if (n > 0) {
                if (out.stdout_text.size() + out.stderr_text.size() + static_cast<std::size_t>(n) >
                    kMaxExecOutputBytes) {
                    libssh2_channel_free(channel);
                    co_return std::pair{"SSH exec output exceeded 16 MiB limit", out};
                }
                out.stderr_text.append(buf.data(), static_cast<std::size_t>(n));
                progressed = true;
            } else if (n == 0) {
                stderr_done = true;
            } else if (n != LIBSSH2_ERROR_EAGAIN) {
                const std::string err = "SSH stderr read failed: " + LastSessionError(state->session);
                libssh2_channel_free(channel);
                co_return std::pair{err, out};
            }
        }
        if (stdout_done && stderr_done) break;
        if (!progressed) {
            const auto wec = co_await WaitSessionIo(state->sock, state->session);
            if (wec) {
                const std::string err = "SSH exec I/O error: " + wec.message();
                libssh2_channel_free(channel);
                co_return std::pair{err, out};
            }
        }
    }

    while ((rc = libssh2_channel_close(channel)) == LIBSSH2_ERROR_EAGAIN) {
        const auto wec = co_await WaitSessionIo(state->sock, state->session);
        if (wec) break;
    }
    while ((rc = libssh2_channel_wait_closed(channel)) == LIBSSH2_ERROR_EAGAIN) {
        const auto wec = co_await WaitSessionIo(state->sock, state->session);
        if (wec) break;
    }

    out.exit_code = libssh2_channel_get_exit_status(channel);
    char* exit_sig = nullptr;
    (void)libssh2_channel_get_exit_signal(
        channel, &exit_sig, nullptr, nullptr, nullptr, nullptr, nullptr);
    if (exit_sig != nullptr) {
        out.exit_signal = exit_sig;
        libssh2_free(raw_session, exit_sig);
    }
    libssh2_channel_free(channel);
    co_return std::pair{std::string{}, std::move(out)};
}

struct AuthenticatedSessionOutcome {
    std::shared_ptr<SshConnectionState> state;
    bool persist_host_key = false;
};

huxerui::Task<std::optional<bool>> ResolveHostKeyConfirmationAsync(
    const detail::HandshakeOutcome& handshake,
    const HostKeyConfirmFn& on_host_key,
    std::string& error_out) {
    if (!handshake.host_key_needs_confirm) {
        co_return false;
    }
    if (!on_host_key) {
        error_out = handshake.challenge.mismatch
            ? "Host key mismatch (" + handshake.challenge.sha256_fingerprint + ")"
            : "Unknown host key (" + handshake.challenge.sha256_fingerprint + ")";
        co_return std::nullopt;
    }
    const bool accepted = co_await on_host_key(handshake.challenge);
    if (!accepted) {
        error_out = "Host key rejected by user";
        co_return std::nullopt;
    }
    co_return true;
}

huxerui::Task<huxerui::terminal::TerminalResult<AuthenticatedSessionOutcome>>
EstablishAuthenticatedStateAsync(HostConfig config, HostKeyConfirmFn on_host_key) {
    using Return = huxerui::terminal::TerminalResult<AuthenticatedSessionOutcome>;
    struct SecretCleanup {
        HostConfig& ref;
        ~SecretCleanup() { ClearHostSecrets(ref); }
    } cleanup{config};

    const ValidationResult check = ValidateHostConfig(config);
    if (!check.ok) {
        co_return Return::Failure({
            .code = huxerui::terminal::TerminalErrorCode::InvalidConfiguration,
            .message = check.error,
        });
    }
    EnsureLibssh2Init();

    auto state = std::make_shared<SshConnectionState>();
    state->StartWorker();

    auto run_handshake = [state](JumpHopConfig hop, bool connect_tcp)
        -> huxerui::Task<HandshakeOutcome> {
        co_return co_await huxerui::AwaitCallback<HandshakeOutcome>(
            [state, hop = std::move(hop), connect_tcp](
                huxerui::CallbackCompletion<HandshakeOutcome> done) {
                asio::co_spawn(
                    state->io,
                    [state, hop = std::move(hop), connect_tcp, done = std::move(done)]() mutable
                        -> asio::awaitable<void> {
                        auto result = co_await HandshakeOnCurrentSocket(
                            state, hop, connect_tcp);
                        ClearHopSecrets(hop);
                        done.Complete(std::move(result));
                    },
                    asio::detached);
                return [state] {
                    state->cancelled.store(true, std::memory_order_release);
                    asio::post(state->io, [state] { state->ShutdownSync(); });
                };
            });
    };

    const std::size_t hop_count = config.jump_hosts.size();
    for (std::size_t i = 0; i < hop_count; ++i) {
        const JumpHopConfig& hop = config.jump_hosts[i];
        const HandshakeOutcome handshake = co_await run_handshake(hop, i == 0);
        if (!handshake.ok) {
            state->ShutdownSync();
            co_return Return::Failure({
                .code = huxerui::terminal::TerminalErrorCode::StartFailed,
                .message = handshake.error,
            });
        }

        std::string confirm_err;
        const std::optional<bool> persist = co_await ResolveHostKeyConfirmationAsync(
            handshake, on_host_key, confirm_err);
        if (!persist.has_value()) {
            state->ShutdownSync();
            co_return Return::Failure({
                .code = huxerui::terminal::TerminalErrorCode::StartFailed,
                .message = confirm_err,
            });
        }

        const std::string& next_host =
            (i + 1 < hop_count) ? config.jump_hosts[i + 1].host : config.host;
        const std::uint16_t next_port =
            (i + 1 < hop_count) ? config.jump_hosts[i + 1].port : config.port;

        const std::string tunnel_err = co_await huxerui::AwaitCallback<std::string>(
            [state, hop, persist_hk = *persist, next_host, next_port](
                huxerui::CallbackCompletion<std::string> done) {
                asio::co_spawn(
                    state->io,
                    [state, hop, persist_hk, next_host, next_port, done = std::move(done)]() mutable
                        -> asio::awaitable<void> {
                        auto err = co_await AuthenticateAndOpenTunnel(
                            state, std::move(hop), persist_hk, std::move(next_host), next_port);
                        done.Complete(std::move(err));
                    },
                    asio::detached);
                return [state] {
                    state->cancelled.store(true, std::memory_order_release);
                    asio::post(state->io, [state] { state->ShutdownSync(); });
                };
            });

        if (!tunnel_err.empty()) {
            state->ShutdownSync();
            co_return Return::Failure({
                .code = huxerui::terminal::TerminalErrorCode::StartFailed,
                .message = tunnel_err,
            });
        }
    }

    const HandshakeOutcome target_hs = co_await run_handshake(
        ToHopConfig(config), hop_count == 0);
    if (!target_hs.ok) {
        state->ShutdownSync();
        co_return Return::Failure({
            .code = huxerui::terminal::TerminalErrorCode::StartFailed,
            .message = target_hs.error,
        });
    }

    std::string target_confirm_err;
    const std::optional<bool> persist_target_hk = co_await ResolveHostKeyConfirmationAsync(
        target_hs, on_host_key, target_confirm_err);
    if (!persist_target_hk.has_value()) {
        state->ShutdownSync();
        co_return Return::Failure({
            .code = huxerui::terminal::TerminalErrorCode::StartFailed,
            .message = target_confirm_err,
        });
    }

    co_return Return::Success(AuthenticatedSessionOutcome{
        .state = std::move(state),
        .persist_host_key = *persist_target_hk,
    });
}

} // namespace

} // namespace detail

ValidationResult ValidateHostConfig(const HostConfig& config) {
    if (const auto res = detail::ValidateHop(detail::ToHopConfig(config), {}); !res.ok) {
        return res;
    }
    for (std::size_t i = 0; i < config.jump_hosts.size(); ++i) {
        const auto hop_res = detail::ValidateHop(
            config.jump_hosts[i], "jump host #" + std::to_string(i + 1));
        if (!hop_res.ok) return hop_res;
    }
    return {.ok = true, .error = {}};
}

huxerui::Task<huxerui::terminal::TerminalResult<ConnectResult>>
ConnectSshAsync(ConnectOptions options) {
    using Return = huxerui::terminal::TerminalResult<ConnectResult>;
    auto auth_state_res = co_await detail::EstablishAuthenticatedStateAsync(
        options.config, options.on_host_key);
    if (!auth_state_res.Succeeded()) {
        detail::ClearHostSecrets(options.config);
        co_return Return::Failure(auth_state_res.Error());
    }
    auto outcome = std::move(auth_state_res).Value();
    auto state = std::move(outcome.state);
    const bool persist_target_hk = outcome.persist_host_key;

    const bool want_terminal = options.config.open_terminal_channel;
    const std::string shell_err = co_await huxerui::AwaitCallback<std::string>(
        [state, cfg = std::move(options.config), size = options.initial_size, persist_hk = persist_target_hk](
            huxerui::CallbackCompletion<std::string> done) mutable {
            asio::co_spawn(
                state->io,
                [state, cfg = std::move(cfg), size, persist_hk, done = std::move(done)]() mutable
                    -> asio::awaitable<void> {
                    auto err = co_await detail::AuthenticateAndOpenShell(
                        state, std::move(cfg), size, persist_hk);
                    done.Complete(std::move(err));
                },
                asio::detached);
            return [state] {
                state->cancelled.store(true, std::memory_order_release);
                asio::post(state->io, [state] { state->ShutdownSync(); });
            };
        });

    if (!shell_err.empty()) {
        state->ShutdownSync();
        co_return Return::Failure({
            .code = huxerui::terminal::TerminalErrorCode::StartFailed,
            .message = shell_err,
        });
    }

    co_return Return::Success(ConnectResult{
        .backend = want_terminal ? detail::MakeLibssh2TerminalBackend(state) : nullptr,
        .sftp = detail::MakeLibssh2SftpClient(state),
        .tunnels = detail::MakeLibssh2TunnelManager(state),
    });
}

huxerui::Task<huxerui::terminal::TerminalResult<SshExecResult>>
ExecSshCommandAsync(SshExecOptions options) {
    using Return = huxerui::terminal::TerminalResult<SshExecResult>;
    if (options.command.empty()) {
        detail::ClearHostSecrets(options.config);
        co_return Return::Failure({
            .code = huxerui::terminal::TerminalErrorCode::InvalidConfiguration,
            .message = "SSH exec command cannot be empty",
        });
    }

    auto auth_state_res = co_await detail::EstablishAuthenticatedStateAsync(
        options.config, options.on_host_key);
    if (!auth_state_res.Succeeded()) {
        detail::ClearHostSecrets(options.config);
        co_return Return::Failure(auth_state_res.Error());
    }
    auto outcome = std::move(auth_state_res).Value();
    auto state = std::move(outcome.state);
    const int timeout_ms = options.config.connect_timeout_ms;

    const auto exec_res = co_await huxerui::AwaitCallback<std::pair<std::string, SshExecResult>>(
        [state, cfg = std::move(options.config), cmd = std::move(options.command),
         persist_hk = outcome.persist_host_key, timeout_ms](
            huxerui::CallbackCompletion<std::pair<std::string, SshExecResult>> done) mutable {
            asio::co_spawn(
                state->io,
                [state, cfg = std::move(cfg), cmd = std::move(cmd), persist_hk, timeout_ms,
                 done = std::move(done)]() mutable -> asio::awaitable<void> {
                    const auto hop = detail::ToHopConfig(cfg);
                    detail::ClearHostSecrets(cfg);
                    if (std::string auth_err = co_await detail::AuthenticateCurrentSession(
                            state, hop, persist_hk);
                        !auth_err.empty()) {
                        done.Complete({std::move(auth_err), SshExecResult{}});
                        co_return;
                    }
                    auto result = co_await detail::RunExecOnAuthenticatedSession(state, std::move(cmd), timeout_ms);
                    done.Complete(std::move(result));
                },
                asio::detached);
            return [state] {
                state->cancelled.store(true, std::memory_order_release);
                asio::post(state->io, [state] { state->ShutdownSync(); });
            };
        });

    state->ShutdownSync();
    if (!exec_res.first.empty()) {
        co_return Return::Failure({
            .code = huxerui::terminal::TerminalErrorCode::IoFailed,
            .message = exec_res.first,
        });
    }
    co_return Return::Success(exec_res.second);
}

} // namespace paniterm::ssh
