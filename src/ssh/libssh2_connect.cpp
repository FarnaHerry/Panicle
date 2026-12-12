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

// 仅收集握手及主机密钥校验所需字段，避免把认证秘密复制到异步握手任务
JumpHopConfig StripHopSecretsForHandshake(const JumpHopConfig& cfg) {
    return {.host = cfg.host, .port = cfg.port, .username = cfg.username,
            .known_hosts_path = cfg.known_hosts_path, .strict_host_key = cfg.strict_host_key,
            .persist_trusted_host_key = cfg.persist_trusted_host_key, .connect_timeout_ms = cfg.connect_timeout_ms};
}

void ClearHopSecrets(JumpHopConfig& cfg) noexcept {
    SecureClearString(cfg.password);
    SecureClearString(cfg.passphrase);
}

ValidationResult ValidateEndpointFields(
    std::string_view host, std::uint16_t port, std::string_view username, std::string_view label) {
    const std::string prefix = label.empty() ? std::string() : (std::string(label) + ": ");
    if (host.empty()) return {.ok = false, .error = prefix + "host must not be empty"};
    if (port == 0) return {.ok = false, .error = prefix + "port must be in 1..65535"};
    if (username.empty()) return {.ok = false, .error = prefix + "username must not be empty"};
    return {.ok = true, .error = {}};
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
    std::string remote_banner;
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

// 阶段超时令牌守卫：cancel 后已入队的过期回调通过 active 标志静默忽略，避免误杀后续健康连接
class PhaseTimeoutGuard {
public:
    PhaseTimeoutGuard(
        std::shared_ptr<SshConnectionState> state,
        int timeout_ms,
        std::weak_ptr<asio::ip::tcp::resolver> resolver_weak = {})
        : state_(std::move(state)), active_(std::make_shared<bool>(true)) {
        state_->connect_timer.expires_after(std::chrono::milliseconds(std::max(500, timeout_ms)));
        state_->connect_timer.async_wait(
            [state = state_, active = active_, resolver_weak = std::move(resolver_weak)](asio::error_code ec) {
                if (!*active || ec == asio::error::operation_aborted) return;
                state->cancelled.store(true, std::memory_order_release);
                if (const auto res = resolver_weak.lock()) {
                    res->cancel();
                }
                asio::error_code close_ec;
                state->sock.close(close_ec);
            });
    }

    ~PhaseTimeoutGuard() { Disarm(); }

    void Disarm() {
        if (active_ && *active_) {
            *active_ = false;
            if (state_) state_->connect_timer.cancel();
        }
    }

private:
    std::shared_ptr<SshConnectionState> state_;
    std::shared_ptr<bool> active_;
};

asio::awaitable<HandshakeOutcome> HandshakeOnCurrentSocket(
    std::shared_ptr<SshConnectionState> state,
    const JumpHopConfig& config,
    bool connect_tcp) {
    HandshakeOutcome out;
    asio::error_code ec;
    auto resolver = connect_tcp ? std::make_shared<asio::ip::tcp::resolver>(state->io) : nullptr;
    PhaseTimeoutGuard phase_timer(state, config.connect_timeout_ms, resolver);

    if (connect_tcp) {
        const auto endpoints = co_await resolver->async_resolve(
            config.host, std::to_string(config.port),
            asio::redirect_error(asio::use_awaitable, ec));
        if (ec || state->cancelled.load(std::memory_order_acquire)) {
            out.error = state->cancelled.load()
                ? "Connection timed out"
                : ("DNS resolve failed: " + ec.message());
            co_return out;
        }

        co_await asio::async_connect(state->sock, endpoints, asio::redirect_error(asio::use_awaitable, ec));
        if (ec || state->cancelled.load(std::memory_order_acquire)) {
            out.error = state->cancelled.load()
                ? "Connection timed out"
                : ("TCP connect failed: " + ec.message());
            co_return out;
        }
    }

    state->sock.non_blocking(true, ec);
    if (ec) {
        out.error = "Failed to enable non-blocking socket: " + ec.message();
        co_return out;
    }

    LIBSSH2_SESSION* raw_session = libssh2_session_init();
    if (raw_session == nullptr) {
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
            out.error = state->cancelled.load()
                ? "SSH handshake timed out"
                : ("SSH handshake I/O error: " + wec.message());
            co_return out;
        }
    }
    phase_timer.Disarm();
    if (state->cancelled.load(std::memory_order_acquire)) {
        out.error = "SSH handshake timed out";
        co_return out;
    }
    if (rc != 0) {
        out.error = "SSH handshake failed: " + LastSessionError(state->session);
        co_return out;
    }

    if (const char* banner = libssh2_session_banner_get(raw_session); banner != nullptr) {
        out.remote_banner = banner;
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
        .key_type = KnownHostKeyTypeLabel(hk_type),
        .sha256_fingerprint = FormatSha256Fingerprint(raw_session),
        .mismatch = false,
    };

    const KnownHostCheckOutcome check = CheckKnownHostKey(
        config.host, config.port, hk_ptr, hk_len, hk_type, config.known_hosts_path);
    if (check == KnownHostCheckOutcome::Match) {
        out.ok = true;
        co_return out;
    }
    if (check == KnownHostCheckOutcome::Mismatch) {
        out.challenge.mismatch = true;
        out.host_key_needs_confirm = true;
        out.ok = true;
        co_return out;
    }
    if (check == KnownHostCheckOutcome::NotFound) {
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
        std::size_t hk_len = 0;
        int hk_type = 0;
        const char* hk_ptr = libssh2_session_hostkey(raw_session, &hk_len, &hk_type);
        std::string save_err;
        if (!SaveTrustedHostKey(
                config.host, config.port, hk_ptr, hk_len, hk_type, config.known_hosts_path, save_err)) {
            co_return save_err;
        }
    }

    PhaseTimeoutGuard phase_timer(state, config.connect_timeout_ms);

    char* auth_list = nullptr;
    while ((auth_list = libssh2_userauth_list(
                raw_session, config.username.data(), static_cast<unsigned int>(config.username.size()))) ==
           nullptr) {
        if (libssh2_session_last_errno(raw_session) == LIBSSH2_ERROR_EAGAIN) {
            if (state->cancelled.load(std::memory_order_acquire)) {
                co_return "SSH authentication timed out";
            }
            const auto wec = co_await WaitSessionIo(state->sock, state->session);
            if (wec) {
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
            // 使用 UTF-8 安全的 mcpplibs::os::fs::read 读入内存认证，避免 Windows CRT fopen 对非 ASCII 路径失败
            auto priv_bytes_res = mcpplibs::os::fs::read(key_path);
            if (!priv_bytes_res.has_value() || priv_bytes_res->empty()) {
                continue;
            }
            std::string priv_bytes = std::move(*priv_bytes_res);
            struct PrivClearGuard {
                std::string& ref;
                ~PrivClearGuard() { SecureClearString(ref); }
            } priv_clear_guard{priv_bytes};

            std::filesystem::path pub_path = key_path;
            pub_path.concat(".pub");
            std::string pub_bytes;
            if (auto pub_res = mcpplibs::os::fs::read(pub_path); pub_res.has_value() && !pub_res->empty()) {
                pub_bytes = std::move(*pub_res);
            }
            const char* pub_data = pub_bytes.empty() ? nullptr : pub_bytes.data();
            const std::size_t pub_len = pub_bytes.size();

            int rc = 0;
            while ((rc = libssh2_userauth_publickey_frommemory(
                        raw_session,
                        config.username.data(),
                        config.username.size(),
                        pub_data,
                        pub_len,
                        priv_bytes.data(),
                        priv_bytes.size(),
                        passphrase)) == LIBSSH2_ERROR_EAGAIN) {
                if (state->cancelled.load(std::memory_order_acquire)) {
                    co_return "SSH authentication timed out";
                }
                const auto wec = co_await WaitSessionIo(state->sock, state->session);
                if (wec) {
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
                co_return "SSH authentication timed out";
            }
            const auto wec = co_await WaitSessionIo(state->sock, state->session);
            if (wec) {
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
                co_return "SSH authentication timed out";
            }
            const auto wec = co_await WaitSessionIo(state->sock, state->session);
            if (wec) {
                if (abs != nullptr) *abs = prev_abs;
                co_return state->cancelled.load()
                    ? "SSH authentication timed out"
                    : ("SSH keyboard-interactive I/O error: " + wec.message());
            }
        }
        if (abs != nullptr) *abs = prev_abs;
        if (rc == 0) authenticated = true;
    }

    phase_timer.Disarm();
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
    PhaseTimeoutGuard phase_timer(state, timeout_ms);
    co_return co_await OpenJumpTunnelChannel(state, std::move(next_host), next_port);
}

asio::awaitable<std::string> AuthenticateAndOpenShell(
    std::shared_ptr<SshConnectionState> state,
    HostConfig config,
    huxerui::terminal::TerminalSize initial_size,
    bool persist_host_key) {
    HostSecretGuard host_secret_guard{config};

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

    PhaseTimeoutGuard phase_timer(state, timeout_ms);

    LIBSSH2_SESSION* raw_session = Raw(state->session);
    LIBSSH2_CHANNEL* channel = nullptr;
    while ((channel = libssh2_channel_open_session(raw_session)) == nullptr) {
        if (libssh2_session_last_errno(raw_session) == LIBSSH2_ERROR_EAGAIN) {
            if (state->cancelled.load(std::memory_order_acquire)) {
                co_return "SSH channel open timed out";
            }
            const auto wec = co_await WaitSessionIo(state->sock, state->session);
            if (wec) {
                co_return state->cancelled.load()
                    ? "SSH channel open timed out"
                    : ("SSH channel open error: " + wec.message());
            }
            continue;
        }
        co_return "Failed to open SSH session channel: " + LastSessionError(state->session);
    }
    state->channel = Wrap(channel);

    const int cols = std::max(1, initial_size.columns);
    const int rows = std::max(1, initial_size.rows);
    int rc = 0;
    while ((rc = libssh2_channel_request_pty_ex(
                channel, "xterm-256color", 14, nullptr, 0, cols, rows, 0, 0)) == LIBSSH2_ERROR_EAGAIN) {
        if (state->cancelled.load(std::memory_order_acquire)) {
            co_return "SSH PTY request timed out";
        }
        const auto wec = co_await WaitSessionIo(state->sock, state->session);
        if (wec) {
            co_return state->cancelled.load()
                ? "SSH PTY request timed out"
                : ("SSH PTY request error: " + wec.message());
        }
    }
    if (rc != 0) {
        co_return "Failed to request SSH PTY: " + LastSessionError(state->session);
    }

    while ((rc = libssh2_channel_shell(channel)) == LIBSSH2_ERROR_EAGAIN) {
        if (state->cancelled.load(std::memory_order_acquire)) {
            co_return "SSH shell start timed out";
        }
        const auto wec = co_await WaitSessionIo(state->sock, state->session);
        if (wec) {
            co_return state->cancelled.load()
                ? "SSH shell start timed out"
                : ("SSH shell start error: " + wec.message());
        }
    }
    phase_timer.Disarm();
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
    PhaseTimeoutGuard phase_timer(state, timeout_ms);

    LIBSSH2_CHANNEL* channel = nullptr;
    while ((channel = libssh2_channel_open_session(raw_session)) == nullptr) {
        if (libssh2_session_last_errno(raw_session) == LIBSSH2_ERROR_EAGAIN) {
            if (state->cancelled.load(std::memory_order_acquire)) {
                co_return std::pair{"SSH exec timed out", out};
            }
            const auto wec = co_await WaitSessionIo(state->sock, state->session);
            if (wec) {
                co_return std::pair{
                    state->cancelled.load() ? "SSH exec timed out" : ("SSH channel open error: " + wec.message()),
                    out,
                };
            }
            continue;
        }
        co_return std::pair{"Failed to open SSH session channel: " + LastSessionError(state->session), out};
    }

    int rc = 0;
    while ((rc = libssh2_channel_exec(channel, command.c_str())) == LIBSSH2_ERROR_EAGAIN) {
        if (state->cancelled.load(std::memory_order_acquire)) {
            libssh2_channel_free(channel);
            co_return std::pair{"SSH exec timed out", out};
        }
        const auto wec = co_await WaitSessionIo(state->sock, state->session);
        if (wec) {
            libssh2_channel_free(channel);
            co_return std::pair{
                state->cancelled.load() ? "SSH exec timed out" : ("SSH exec error: " + wec.message()),
                out,
            };
        }
    }
    phase_timer.Disarm();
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
    std::string remote_banner;
    std::string host_key_type;
    std::string host_key_fingerprint;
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
    HostSecretGuard cleanup{config};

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
                huxerui::CallbackCompletion<HandshakeOutcome> done) mutable {
                asio::co_spawn(
                    state->io,
                    [state, hop = std::move(hop), connect_tcp, done = std::move(done)]() mutable
                        -> asio::awaitable<void> {
                        auto result = co_await HandshakeOnCurrentSocket(
                            state, hop, connect_tcp);
                        done.Complete(std::move(result));
                    },
                    asio::detached);
                std::weak_ptr<SshConnectionState> weak = state;
                return [weak] {
                    if (const auto s = weak.lock()) {
                        s->cancelled.store(true, std::memory_order_release);
                        (void)s->PostToWorker([weak] {
                            if (const auto locked = weak.lock()) locked->ShutdownSync();
                        });
                    }
                };
            });
    };

    const std::size_t hop_count = config.jump_hosts.size();
    for (std::size_t i = 0; i < hop_count; ++i) {
        JumpHopConfig& hop = config.jump_hosts[i];
        const HandshakeOutcome handshake = co_await run_handshake(
            StripHopSecretsForHandshake(hop), i == 0);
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
            [state, hop = std::move(hop), persist_hk = *persist, next_host, next_port](
                huxerui::CallbackCompletion<std::string> done) mutable {
                asio::co_spawn(
                    state->io,
                    [state, hop = std::move(hop), persist_hk, next_host, next_port, done = std::move(done)]() mutable
                        -> asio::awaitable<void> {
                        auto err = co_await AuthenticateAndOpenTunnel(
                            state, std::move(hop), persist_hk, std::move(next_host), next_port);
                        done.Complete(std::move(err));
                    },
                    asio::detached);
                std::weak_ptr<SshConnectionState> weak = state;
                return [weak] {
                    if (const auto s = weak.lock()) {
                        s->cancelled.store(true, std::memory_order_release);
                        (void)s->PostToWorker([weak] {
                            if (const auto locked = weak.lock()) locked->ShutdownSync();
                        });
                    }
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

    JumpHopConfig target_hs_hop{
        .host = config.host,
        .port = config.port,
        .username = config.username,
        .known_hosts_path = config.known_hosts_path,
        .strict_host_key = config.strict_host_key,
        .persist_trusted_host_key = config.persist_trusted_host_key,
        .connect_timeout_ms = config.connect_timeout_ms,
    };
    const HandshakeOutcome target_hs = co_await run_handshake(
        std::move(target_hs_hop), hop_count == 0);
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
        .remote_banner = target_hs.remote_banner,
        .host_key_type = target_hs.challenge.key_type,
        .host_key_fingerprint = target_hs.challenge.sha256_fingerprint,
    });
}

} // namespace

} // namespace detail

// 清除一次 SSH 连接中所有认证字段，保留可供标签页重用的端点配置
void ClearHostSecrets(HostConfig& cfg) noexcept {
    SecureClearString(cfg.password);
    SecureClearString(cfg.passphrase);
    for (auto& hop : cfg.jump_hosts) detail::ClearHopSecrets(hop);
}

ValidationResult ValidateHostConfig(const HostConfig& config) {
    if (const auto res = detail::ValidateEndpointFields(config.host, config.port, config.username, {}); !res.ok) {
        return res;
    }
    for (std::size_t i = 0; i < config.jump_hosts.size(); ++i) {
        const auto& hop = config.jump_hosts[i];
        const auto hop_res = detail::ValidateEndpointFields(
            hop.host, hop.port, hop.username, "jump host #" + std::to_string(i + 1));
        if (!hop_res.ok) return hop_res;
    }
    return {.ok = true, .error = {}};
}

huxerui::Task<huxerui::terminal::TerminalResult<ConnectResult>>
ConnectSshAsync(ConnectOptions options) {
    using Return = huxerui::terminal::TerminalResult<ConnectResult>;
    HostSecretGuard secret_guard{options.config};

    HostConfig handshake_cfg = options.config;
    // 握手阶段不需要目标机密码/口令，仅保留跳板机凭据，避免冗余拷贝
    SecureClearString(handshake_cfg.password);
    SecureClearString(handshake_cfg.passphrase);
    auto auth_state_res = co_await detail::EstablishAuthenticatedStateAsync(
        std::move(handshake_cfg), options.on_host_key);
    if (!auth_state_res.Succeeded()) {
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
            std::weak_ptr<detail::SshConnectionState> weak = state;
            return [weak] {
                if (const auto s = weak.lock()) {
                    s->cancelled.store(true, std::memory_order_release);
                    (void)s->PostToWorker([weak] {
                        if (const auto locked = weak.lock()) locked->ShutdownSync();
                    });
                }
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
        .controller = detail::MakeLibssh2SessionController(state),
        .remote_banner = std::move(outcome.remote_banner),
        .host_key_type = std::move(outcome.host_key_type),
        .host_key_fingerprint = std::move(outcome.host_key_fingerprint),
    });
}

huxerui::Task<huxerui::terminal::TerminalResult<SshExecResult>>
ExecSshCommandAsync(SshExecOptions options) {
    using Return = huxerui::terminal::TerminalResult<SshExecResult>;
    HostSecretGuard secret_guard{options.config};

    if (options.command.empty()) {
        co_return Return::Failure({
            .code = huxerui::terminal::TerminalErrorCode::InvalidConfiguration,
            .message = "SSH exec command cannot be empty",
        });
    }

    HostConfig handshake_cfg = options.config;
    SecureClearString(handshake_cfg.password);
    SecureClearString(handshake_cfg.passphrase);
    auto auth_state_res = co_await detail::EstablishAuthenticatedStateAsync(
        std::move(handshake_cfg), options.on_host_key);
    if (!auth_state_res.Succeeded()) {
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
                    auto hop = detail::ToHopConfig(cfg);
                    ClearHostSecrets(cfg);
                    if (std::string auth_err = co_await detail::AuthenticateCurrentSession(
                            state, std::move(hop), persist_hk);
                        !auth_err.empty()) {
                        done.Complete({std::move(auth_err), SshExecResult{}});
                        co_return;
                    }
                    auto result = co_await detail::RunExecOnAuthenticatedSession(state, std::move(cmd), timeout_ms);
                    done.Complete(std::move(result));
                },
                asio::detached);
            std::weak_ptr<detail::SshConnectionState> weak = state;
            return [weak] {
                if (const auto s = weak.lock()) {
                    s->cancelled.store(true, std::memory_order_release);
                    (void)s->PostToWorker([weak] {
                        if (const auto locked = weak.lock()) locked->ShutdownSync();
                    });
                }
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
