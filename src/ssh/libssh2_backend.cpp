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

module panicle.ssh;

import std;
import asio;
import mcpplibs.os;
import huxerui;
import huxerui.terminal;

namespace panicle::ssh {

namespace {

namespace ht = huxerui::terminal;

std::once_flag g_libssh2_once;

void EnsureLibssh2Init() {
    std::call_once(g_libssh2_once, [] { (void)libssh2_init(0); });
}

std::string LastSessionError(LIBSSH2_SESSION* session) {
    if (session == nullptr) return "missing SSH session";
    char* msg = nullptr;
    int len = 0;
    libssh2_session_last_error(session, &msg, &len, 0);
    if (msg != nullptr && len > 0) {
        return std::string(msg, static_cast<std::size_t>(len));
    }
    return "libssh2 error " + std::to_string(libssh2_session_last_errno(session));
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

int KnownHostKeyBit(int key_type) {
    switch (key_type) {
        case LIBSSH2_HOSTKEY_TYPE_RSA: return LIBSSH2_KNOWNHOST_KEY_SSHRSA;
        case LIBSSH2_HOSTKEY_TYPE_DSS: return LIBSSH2_KNOWNHOST_KEY_SSHDSS;
        case LIBSSH2_HOSTKEY_TYPE_ECDSA_256: return LIBSSH2_KNOWNHOST_KEY_ECDSA_256;
        case LIBSSH2_HOSTKEY_TYPE_ECDSA_384: return LIBSSH2_KNOWNHOST_KEY_ECDSA_384;
        case LIBSSH2_HOSTKEY_TYPE_ECDSA_521: return LIBSSH2_KNOWNHOST_KEY_ECDSA_521;
        case LIBSSH2_HOSTKEY_TYPE_ED25519: return LIBSSH2_KNOWNHOST_KEY_ED25519;
        default: return LIBSSH2_KNOWNHOST_KEY_UNKNOWN;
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

std::string KnownHostEntryName(std::string_view host, std::uint16_t port) {
    if (port == 22) return std::string(host);
    return "[" + std::string(host) + "]:" + std::to_string(port);
}

std::vector<std::filesystem::path> CandidatePrivateKeys(const HostConfig& config) {
    std::vector<std::filesystem::path> out;
    if (!config.private_key_path.empty()) {
        out.push_back(mcpplibs::os::fs::from_utf8(config.private_key_path));
        return out;
    }
    const auto home = mcpplibs::os::dirs::home();
    if (!home.has_value() || home->empty()) return out;
    const auto ssh_dir = *home / ".ssh";
    for (const char* name : {"id_ed25519", "id_ecdsa", "id_rsa"}) {
        const auto p = ssh_dir / name;
        std::error_code ec;
        if (std::filesystem::is_regular_file(p, ec)) {
            out.push_back(p);
        }
    }
    return out;
}

asio::awaitable<asio::error_code> WaitSessionIo(asio::ip::tcp::socket& sock, LIBSSH2_SESSION* session) {
    const int dir = libssh2_session_block_directions(session);
    asio::error_code ec;
    if ((dir & LIBSSH2_SESSION_BLOCK_OUTBOUND) != 0 &&
        (dir & LIBSSH2_SESSION_BLOCK_INBOUND) == 0) {
        co_await sock.async_wait(asio::ip::tcp::socket::wait_write,
                                 asio::redirect_error(asio::use_awaitable, ec));
    } else {
        co_await sock.async_wait(asio::ip::tcp::socket::wait_read,
                                 asio::redirect_error(asio::use_awaitable, ec));
    }
    co_return ec;
}

struct PendingRead {
    std::size_t max_bytes = 0;
    huxerui::CallbackCompletion<ht::TerminalResult<ht::TerminalRead>> done;
};

struct PendingWrite {
    huxerui::Bytes bytes;
    std::size_t offset = 0;
    huxerui::CallbackCompletion<ht::TerminalResult<void>> done;
};

struct PendingResize {
    ht::TerminalSize size;
    huxerui::CallbackCompletion<ht::TerminalResult<void>> done;
};

using WorkGuard = decltype(asio::make_work_guard(std::declval<asio::io_context&>()));

// Dedicated single-threaded Asio worker owning socket, LIBSSH2_SESSION, and LIBSSH2_CHANNEL.
struct SshConnectionState : public std::enable_shared_from_this<SshConnectionState> {
    asio::io_context io;
    std::optional<WorkGuard> work;
    asio::ip::tcp::socket sock;
    asio::steady_timer connect_timer;
    LIBSSH2_SESSION* session = nullptr;
    LIBSSH2_CHANNEL* channel = nullptr;
    std::thread worker;

    std::atomic<bool> cancelled{false};
    bool closed = false;
    bool wait_read_armed = false;
    bool wait_write_armed = false;

    std::optional<PendingRead> pending_read;
    std::deque<PendingWrite> pending_writes;
    std::optional<PendingResize> pending_resize;
    std::optional<huxerui::CallbackCompletion<ht::TerminalResult<void>>> pending_close;

    SshConnectionState()
        : work(asio::make_work_guard(io)), sock(io), connect_timer(io) {}

    ~SshConnectionState() {
        ShutdownSync();
        if (worker.joinable()) {
            if (worker.get_id() == std::this_thread::get_id()) {
                worker.detach();
            } else {
                worker.join();
            }
        }
    }

    void StartWorker() {
        if (worker.joinable()) return;
        worker = std::thread([this] { io.run(); });
    }

    void ShutdownSync() {
        cancelled.store(true, std::memory_order_release);
        if (io.stopped()) {
            FreeLibssh2Handles();
            return;
        }
        if (worker.joinable() && worker.get_id() != std::this_thread::get_id()) {
            std::promise<void> done;
            auto fut = done.get_future();
            asio::post(io, [this, &done] {
                BeginCloseOnWorker();
                done.set_value();
            });
            fut.wait();
            work.reset();
            io.stop();
        } else {
            FreeLibssh2Handles();
            work.reset();
            io.stop();
        }
    }

    void FreeLibssh2Handles() {
        if (channel != nullptr) {
            (void)libssh2_channel_send_eof(channel);
            (void)libssh2_channel_close(channel);
            libssh2_channel_free(channel);
            channel = nullptr;
        }
        if (session != nullptr) {
            (void)libssh2_session_disconnect(session, "Client closed session");
            libssh2_session_free(session);
            session = nullptr;
        }
        asio::error_code ec;
        connect_timer.cancel();
        if (sock.is_open()) {
            sock.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
            sock.close(ec);
        }
    }

    void SettlePendingAsClosed(std::string_view reason) {
        const ht::TerminalError err{
            .code = ht::TerminalErrorCode::Closed,
            .message = std::string(reason),
        };
        if (pending_read) {
            auto r = std::move(*pending_read);
            pending_read.reset();
            r.done.Complete(ht::TerminalResult<ht::TerminalRead>::Failure(err));
        }
        while (!pending_writes.empty()) {
            auto w = std::move(pending_writes.front());
            pending_writes.pop_front();
            w.done.Complete(ht::TerminalResult<void>::Failure(err));
        }
        if (pending_resize) {
            auto rz = std::move(*pending_resize);
            pending_resize.reset();
            rz.done.Complete(ht::TerminalResult<void>::Failure(err));
        }
    }

    void BeginCloseOnWorker() {
        if (closed) {
            if (pending_close) {
                auto c = std::move(*pending_close);
                pending_close.reset();
                c.Complete(ht::TerminalResult<void>::Success());
            }
            return;
        }
        closed = true;
        SettlePendingAsClosed("SSH session closed");
        FreeLibssh2Handles();
        if (pending_close) {
            auto c = std::move(*pending_close);
            pending_close.reset();
            c.Complete(ht::TerminalResult<void>::Success());
        }
    }

    void ArmSocketWaits() {
        if (closed || session == nullptr || !sock.is_open()) return;
        const bool need_any =
            pending_read.has_value() || !pending_writes.empty() || pending_resize.has_value();
        if (!need_any) return;

        const int dirs = libssh2_session_block_directions(session);
        const bool want_read = (dirs & LIBSSH2_SESSION_BLOCK_INBOUND) != 0 || pending_read.has_value();
        const bool want_write = (dirs & LIBSSH2_SESSION_BLOCK_OUTBOUND) != 0;

        auto self = shared_from_this();
        if (want_read && !wait_read_armed) {
            wait_read_armed = true;
            sock.async_wait(asio::ip::tcp::socket::wait_read, [self](asio::error_code ec) {
                self->wait_read_armed = false;
                if (self->closed) return;
                if (ec && ec != asio::error::operation_aborted) {
                    self->FailAll(ht::TerminalErrorCode::IoFailed, "Socket read wait failed: " + ec.message());
                    return;
                }
                self->Pump();
            });
        }
        if (want_write && !wait_write_armed) {
            wait_write_armed = true;
            sock.async_wait(asio::ip::tcp::socket::wait_write, [self](asio::error_code ec) {
                self->wait_write_armed = false;
                if (self->closed) return;
                if (ec && ec != asio::error::operation_aborted) {
                    self->FailAll(ht::TerminalErrorCode::IoFailed, "Socket write wait failed: " + ec.message());
                    return;
                }
                self->Pump();
            });
        }
    }

    void FailAll(ht::TerminalErrorCode code, std::string message) {
        if (closed) return;
        closed = true;
        const ht::TerminalError err{.code = code, .message = std::move(message)};
        if (pending_read) {
            auto r = std::move(*pending_read);
            pending_read.reset();
            r.done.Complete(ht::TerminalResult<ht::TerminalRead>::Failure(err));
        }
        while (!pending_writes.empty()) {
            auto w = std::move(pending_writes.front());
            pending_writes.pop_front();
            w.done.Complete(ht::TerminalResult<void>::Failure(err));
        }
        if (pending_resize) {
            auto rz = std::move(*pending_resize);
            pending_resize.reset();
            rz.done.Complete(ht::TerminalResult<void>::Failure(err));
        }
        FreeLibssh2Handles();
    }

    void Pump() {
        if (closed || session == nullptr || channel == nullptr) return;

        if (pending_resize) {
            const int rc = libssh2_channel_request_pty_size_ex(
                channel, pending_resize->size.columns, pending_resize->size.rows, 0, 0);
            if (rc == 0) {
                auto rz = std::move(*pending_resize);
                pending_resize.reset();
                rz.done.Complete(ht::TerminalResult<void>::Success());
            } else if (rc != LIBSSH2_ERROR_EAGAIN) {
                auto rz = std::move(*pending_resize);
                pending_resize.reset();
                rz.done.Complete(ht::TerminalResult<void>::Failure({
                    .code = ht::TerminalErrorCode::IoFailed,
                    .message = "PTY resize failed: " + LastSessionError(session),
                }));
            }
        }

        while (!pending_writes.empty()) {
            auto& front = pending_writes.front();
            if (front.offset >= front.bytes.size()) {
                auto w = std::move(front);
                pending_writes.pop_front();
                w.done.Complete(ht::TerminalResult<void>::Success());
                continue;
            }
            const auto rc = libssh2_channel_write(
                channel,
                reinterpret_cast<const char*>(front.bytes.data() + front.offset),
                front.bytes.size() - front.offset);
            if (rc > 0) {
                front.offset += static_cast<std::size_t>(rc);
                if (front.offset >= front.bytes.size()) {
                    auto w = std::move(front);
                    pending_writes.pop_front();
                    w.done.Complete(ht::TerminalResult<void>::Success());
                }
            } else if (rc == LIBSSH2_ERROR_EAGAIN) {
                break;
            } else {
                auto w = std::move(front);
                pending_writes.pop_front();
                w.done.Complete(ht::TerminalResult<void>::Failure({
                    .code = ht::TerminalErrorCode::IoFailed,
                    .message = "SSH write failed: " + LastSessionError(session),
                }));
            }
        }

        if (pending_read) {
            const std::size_t cap = std::max<std::size_t>(1, pending_read->max_bytes);
            huxerui::Bytes buf(cap);
            auto rc = libssh2_channel_read(channel, reinterpret_cast<char*>(buf.data()), buf.size());
            if (rc <= 0 && rc != LIBSSH2_ERROR_EAGAIN) {
                const auto err_rc = libssh2_channel_read_stderr(
                    channel, reinterpret_cast<char*>(buf.data()), buf.size());
                if (err_rc > 0) rc = err_rc;
            }
            if (rc > 0) {
                buf.resize(static_cast<std::size_t>(rc));
                auto r = std::move(*pending_read);
                pending_read.reset();
                r.done.Complete(ht::TerminalResult<ht::TerminalRead>::Success(std::move(buf)));
            } else if (rc != LIBSSH2_ERROR_EAGAIN) {
                if (libssh2_channel_eof(channel) != 0 || rc == 0) {
                    const int exit_code = libssh2_channel_get_exit_status(channel);
                    char* exit_sig = nullptr;
                    (void)libssh2_channel_get_exit_signal(
                        channel, &exit_sig, nullptr, nullptr, nullptr, nullptr, nullptr);
                    ht::TerminalExit exit_info{
                        .reason = (exit_sig != nullptr)
                                      ? ht::TerminalExitReason::Signaled
                                      : ht::TerminalExitReason::Exited,
                        .code = exit_code,
                    };
                    if (exit_sig != nullptr) {
                        libssh2_free(session, exit_sig);
                    }
                    auto r = std::move(*pending_read);
                    pending_read.reset();
                    r.done.Complete(ht::TerminalResult<ht::TerminalRead>::Success(exit_info));
                } else {
                    FailAll(ht::TerminalErrorCode::IoFailed, "SSH read failed: " + LastSessionError(session));
                    return;
                }
            }
        }

        ArmSocketWaits();
    }
};

class Libssh2Backend final : public ht::TerminalBackend {
public:
    explicit Libssh2Backend(std::shared_ptr<SshConnectionState> state) : state_(std::move(state)) {}

    ~Libssh2Backend() override {
        if (state_) {
            state_->ShutdownSync();
        }
    }

    huxerui::Task<ht::TerminalResult<ht::TerminalRead>> ReadAsync(std::size_t maximum_bytes) override {
        auto state = state_;
        co_return co_await huxerui::AwaitCallback<ht::TerminalResult<ht::TerminalRead>>(
            [state, maximum_bytes](huxerui::CallbackCompletion<ht::TerminalResult<ht::TerminalRead>> done) {
                asio::post(state->io, [state, maximum_bytes, done = std::move(done)]() mutable {
                    if (state->closed || state->channel == nullptr) {
                        done.Complete(ht::TerminalResult<ht::TerminalRead>::Failure({
                            .code = ht::TerminalErrorCode::Closed,
                            .message = "SSH session is closed",
                        }));
                        return;
                    }
                    state->pending_read.emplace(PendingRead{
                        .max_bytes = maximum_bytes,
                        .done = std::move(done),
                    });
                    state->Pump();
                });
                return [state] {
                    asio::post(state->io, [state] { state->pending_read.reset(); });
                };
            });
    }

    huxerui::Task<ht::TerminalResult<void>> WriteAsync(huxerui::Bytes bytes) override {
        auto state = state_;
        co_return co_await huxerui::AwaitCallback<ht::TerminalResult<void>>(
            [state, bytes = std::move(bytes)](huxerui::CallbackCompletion<ht::TerminalResult<void>> done) mutable {
                asio::post(state->io, [state, bytes = std::move(bytes), done = std::move(done)]() mutable {
                    if (state->closed || state->channel == nullptr) {
                        done.Complete(ht::TerminalResult<void>::Failure({
                            .code = ht::TerminalErrorCode::Closed,
                            .message = "SSH session is closed",
                        }));
                        return;
                    }
                    state->pending_writes.push_back(PendingWrite{
                        .bytes = std::move(bytes),
                        .offset = 0,
                        .done = std::move(done),
                    });
                    state->Pump();
                });
                return std::function<void()>{};
            });
    }

    huxerui::Task<ht::TerminalResult<void>> ResizeAsync(ht::TerminalSize size) override {
        auto state = state_;
        co_return co_await huxerui::AwaitCallback<ht::TerminalResult<void>>(
            [state, size](huxerui::CallbackCompletion<ht::TerminalResult<void>> done) {
                asio::post(state->io, [state, size, done = std::move(done)]() mutable {
                    if (state->closed || state->channel == nullptr) {
                        done.Complete(ht::TerminalResult<void>::Failure({
                            .code = ht::TerminalErrorCode::Closed,
                            .message = "SSH session is closed",
                        }));
                        return;
                    }
                    state->pending_resize.emplace(PendingResize{
                        .size = size,
                        .done = std::move(done),
                    });
                    state->Pump();
                });
                return std::function<void()>{};
            });
    }

    huxerui::Task<ht::TerminalResult<void>> CloseAsync() override {
        auto state = state_;
        if (!state) {
            co_return ht::TerminalResult<void>::Success();
        }
        auto res = co_await huxerui::AwaitCallback<ht::TerminalResult<void>>(
            [state](huxerui::CallbackCompletion<ht::TerminalResult<void>> done) {
                asio::post(state->io, [state, done = std::move(done)]() mutable {
                    state->pending_close = std::move(done);
                    state->BeginCloseOnWorker();
                });
                return std::function<void()>{};
            });
        state->ShutdownSync();
        co_return res;
    }

private:
    std::shared_ptr<SshConnectionState> state_;
};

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

asio::awaitable<HandshakeOutcome> RunConnectAndHandshake(
    std::shared_ptr<SshConnectionState> state, HostConfig config) {
    HandshakeOutcome out;
    const int timeout_ms = std::max(500, config.connect_timeout_ms);
    state->connect_timer.expires_after(std::chrono::milliseconds(timeout_ms));
    state->connect_timer.async_wait([state](asio::error_code ec) {
        if (ec == asio::error::operation_aborted) return;
        state->cancelled.store(true, std::memory_order_release);
        asio::error_code close_ec;
        state->sock.close(close_ec);
    });

    asio::error_code ec;
    asio::ip::tcp::resolver resolver(state->io);
    const auto endpoints = co_await resolver.async_resolve(
        config.host, std::to_string(config.port),
        asio::redirect_error(asio::use_awaitable, ec));
    if (ec || state->cancelled.load(std::memory_order_acquire)) {
        state->connect_timer.cancel();
        out.error = state->cancelled.load() ? "Connection timed out" : ("DNS resolve failed: " + ec.message());
        co_return out;
    }

    co_await asio::async_connect(state->sock, endpoints, asio::redirect_error(asio::use_awaitable, ec));
    if (ec || state->cancelled.load(std::memory_order_acquire)) {
        state->connect_timer.cancel();
        out.error = state->cancelled.load() ? "Connection timed out" : ("TCP connect failed: " + ec.message());
        co_return out;
    }

    state->sock.non_blocking(true, ec);
    if (ec) {
        state->connect_timer.cancel();
        out.error = "Failed to enable non-blocking socket: " + ec.message();
        co_return out;
    }

    state->session = libssh2_session_init();
    if (state->session == nullptr) {
        state->connect_timer.cancel();
        out.error = "Failed to allocate libssh2 session";
        co_return out;
    }
    libssh2_session_set_blocking(state->session, 0);

    const auto fd = static_cast<libssh2_socket_t>(state->sock.native_handle());
    int rc = 0;
    while ((rc = libssh2_session_handshake(state->session, fd)) == LIBSSH2_ERROR_EAGAIN) {
        if (state->cancelled.load(std::memory_order_acquire)) break;
        const auto wec = co_await WaitSessionIo(state->sock, state->session);
        if (wec) {
            state->connect_timer.cancel();
            out.error = state->cancelled.load() ? "SSH handshake timed out" : ("SSH handshake I/O error: " + wec.message());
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
    const char* hk_ptr = libssh2_session_hostkey(state->session, &hk_len, &hk_type);
    if (hk_ptr == nullptr || hk_len == 0) {
        out.error = "Server provided no host key";
        co_return out;
    }

    out.challenge = HostKeyChallenge{
        .host = config.host,
        .port = config.port,
        .key_type = KeyTypeLabel(hk_type),
        .sha256_fingerprint = FormatSha256Fingerprint(state->session),
        .mismatch = false,
    };

    const std::filesystem::path kh_path =
        config.known_hosts_path.empty() ? DefaultKnownHostsPath() : config.known_hosts_path;
    LIBSSH2_KNOWNHOSTS* hosts = libssh2_knownhost_init(state->session);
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
        out.host_key_needs_confirm = true;
        out.ok = true;
        co_return out;
    }

    out.error = "known_hosts check failed";
    co_return out;
}

std::string SaveTrustedHostKey(LIBSSH2_SESSION* session, const HostConfig& config) {
    std::size_t hk_len = 0;
    int hk_type = 0;
    const char* hk_ptr = libssh2_session_hostkey(session, &hk_len, &hk_type);
    if (hk_ptr == nullptr || hk_len == 0) return "missing server host key";

    const std::filesystem::path kh_path =
        config.known_hosts_path.empty() ? DefaultKnownHostsPath() : config.known_hosts_path;
    std::error_code ec;
    if (!kh_path.parent_path().empty()) {
        std::filesystem::create_directories(kh_path.parent_path(), ec);
    }

    LIBSSH2_KNOWNHOSTS* hosts = libssh2_knownhost_init(session);
    if (hosts == nullptr) return "failed to initialize known_hosts";
    const std::string kh_utf8 = mcpplibs::os::fs::utf8(kh_path);
    if (std::filesystem::is_regular_file(kh_path, ec)) {
        (void)libssh2_knownhost_readfile(hosts, kh_utf8.c_str(), LIBSSH2_KNOWNHOST_FILE_OPENSSH);
    }
    struct libssh2_knownhost* existing = nullptr;
    while (libssh2_knownhost_checkp(
               hosts, config.host.c_str(), static_cast<int>(config.port), hk_ptr, hk_len,
               LIBSSH2_KNOWNHOST_TYPE_PLAIN | LIBSSH2_KNOWNHOST_KEYENC_RAW, &existing) ==
               LIBSSH2_KNOWNHOST_CHECK_MISMATCH &&
           existing != nullptr) {
        (void)libssh2_knownhost_del(hosts, existing);
        existing = nullptr;
    }
    const std::string host_entry = KnownHostEntryName(config.host, config.port);
    const int typemask = LIBSSH2_KNOWNHOST_TYPE_PLAIN | LIBSSH2_KNOWNHOST_KEYENC_RAW | KnownHostKeyBit(hk_type);
    const int add_rc = libssh2_knownhost_addc(
        hosts, host_entry.c_str(), nullptr, hk_ptr, hk_len, nullptr, 0, typemask, nullptr);
    const int write_rc = (add_rc == 0)
                             ? libssh2_knownhost_writefile(hosts, kh_utf8.c_str(), LIBSSH2_KNOWNHOST_FILE_OPENSSH)
                             : add_rc;
    libssh2_knownhost_free(hosts);
    if (write_rc != 0) {
        return "failed to persist known_hosts entry";
    }
    return {};
}

asio::awaitable<std::string> AuthenticateAndOpenShell(
    std::shared_ptr<SshConnectionState> state,
    HostConfig config,
    ht::TerminalSize initial_size,
    bool persist_host_key) {
    if (persist_host_key) {
        if (std::string err = SaveTrustedHostKey(state->session, config); !err.empty()) {
            co_return err;
        }
    }

    char* userauth_list = nullptr;
    while ((userauth_list = libssh2_userauth_list(
                state->session, config.username.data(), static_cast<unsigned int>(config.username.size()))) ==
           nullptr) {
        if (libssh2_session_last_errno(state->session) == LIBSSH2_ERROR_EAGAIN) {
            const auto wec = co_await WaitSessionIo(state->sock, state->session);
            if (wec) co_return "SSH auth probe error: " + wec.message();
            continue;
        }
        break;
    }
    const std::string methods = userauth_list != nullptr ? std::string(userauth_list) : std::string();

    bool authenticated = (libssh2_userauth_authenticated(state->session) != 0);
    const char* passphrase = config.passphrase.empty() ? nullptr : config.passphrase.c_str();

    if (!authenticated && (config.auth == AuthMethod::Auto || config.auth == AuthMethod::PublicKey)) {
        for (const auto& key_path : CandidatePrivateKeys(config)) {
            const std::string key_utf8 = mcpplibs::os::fs::utf8(key_path);
            int rc = 0;
            while ((rc = libssh2_userauth_publickey_fromfile_ex(
                        state->session,
                        config.username.data(),
                        static_cast<unsigned int>(config.username.size()),
                        nullptr,
                        key_utf8.c_str(),
                        passphrase)) == LIBSSH2_ERROR_EAGAIN) {
                const auto wec = co_await WaitSessionIo(state->sock, state->session);
                if (wec) co_return "SSH publickey I/O error: " + wec.message();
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
                    state->session,
                    config.username.data(),
                    static_cast<unsigned int>(config.username.size()),
                    config.password.data(),
                    static_cast<unsigned int>(config.password.size()),
                    nullptr)) == LIBSSH2_ERROR_EAGAIN) {
            const auto wec = co_await WaitSessionIo(state->sock, state->session);
            if (wec) co_return "SSH password I/O error: " + wec.message();
        }
        if (rc == 0) authenticated = true;
    }

    if (!authenticated && !config.password.empty() &&
        (config.auth == AuthMethod::Auto || config.auth == AuthMethod::KeyboardInteractive)) {
        KbdInteractiveCtx kbd_ctx{.password = &config.password};
        void** abs = libssh2_session_abstract(state->session);
        void* prev_abs = abs != nullptr ? *abs : nullptr;
        if (abs != nullptr) *abs = &kbd_ctx;
        int rc = 0;
        while ((rc = libssh2_userauth_keyboard_interactive_ex(
                    state->session,
                    config.username.data(),
                    static_cast<unsigned int>(config.username.size()),
                    &KbdInteractiveCallback)) == LIBSSH2_ERROR_EAGAIN) {
            const auto wec = co_await WaitSessionIo(state->sock, state->session);
            if (wec) {
                if (abs != nullptr) *abs = prev_abs;
                co_return "SSH keyboard-interactive I/O error: " + wec.message();
            }
        }
        if (abs != nullptr) *abs = prev_abs;
        if (rc == 0) authenticated = true;
    }

    if (!authenticated) {
        co_return "Authentication failed" + (methods.empty() ? std::string() : (" (server methods: " + methods + ")"));
    }

    LIBSSH2_CHANNEL* channel = nullptr;
    while ((channel = libssh2_channel_open_session(state->session)) == nullptr) {
        if (libssh2_session_last_errno(state->session) == LIBSSH2_ERROR_EAGAIN) {
            const auto wec = co_await WaitSessionIo(state->sock, state->session);
            if (wec) co_return "SSH channel open error: " + wec.message();
            continue;
        }
        co_return "Failed to open SSH session channel: " + LastSessionError(state->session);
    }
    state->channel = channel;

    const int cols = std::max(1, initial_size.columns);
    const int rows = std::max(1, initial_size.rows);
    int rc = 0;
    while ((rc = libssh2_channel_request_pty_ex(
                channel, "xterm-256color", 14, nullptr, 0, cols, rows, 0, 0)) == LIBSSH2_ERROR_EAGAIN) {
        const auto wec = co_await WaitSessionIo(state->sock, state->session);
        if (wec) co_return "SSH PTY request error: " + wec.message();
    }
    if (rc != 0) {
        co_return "Failed to request SSH PTY: " + LastSessionError(state->session);
    }

    while ((rc = libssh2_channel_shell(channel)) == LIBSSH2_ERROR_EAGAIN) {
        const auto wec = co_await WaitSessionIo(state->sock, state->session);
        if (wec) co_return "SSH shell start error: " + wec.message();
    }
    if (rc != 0) {
        co_return "Failed to start remote shell: " + LastSessionError(state->session);
    }

    co_return std::string();
}

} // namespace

ValidationResult ValidateHostConfig(const HostConfig& config) {
    if (config.host.empty()) {
        return {.ok = false, .error = "host must not be empty"};
    }
    if (config.port == 0) {
        return {.ok = false, .error = "port must be in 1..65535"};
    }
    if (config.username.empty()) {
        return {.ok = false, .error = "username must not be empty"};
    }
    return {.ok = true, .error = {}};
}

std::string Libssh2Version() {
    EnsureLibssh2Init();
    const char* ver = libssh2_version(0);
    return ver != nullptr ? std::string(ver) : std::string("unknown");
}

std::filesystem::path DefaultKnownHostsPath() {
    if (const auto home = mcpplibs::os::dirs::home(); home.has_value() && !home->empty()) {
        return *home / ".ssh" / "known_hosts";
    }
    if (const auto cfg = mcpplibs::os::dirs::config(); cfg.has_value() && !cfg->empty()) {
        return *cfg / "panicle" / "known_hosts";
    }
    return mcpplibs::os::dirs::temp() / "panicle" / "known_hosts";
}

std::string Base64Encode(std::span<const std::byte> data) {
    static constexpr char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);
    for (std::size_t i = 0; i < data.size(); i += 3) {
        const auto b0 = static_cast<unsigned int>(data[i]);
        const bool has1 = (i + 1) < data.size();
        const bool has2 = (i + 2) < data.size();
        const auto b1 = has1 ? static_cast<unsigned int>(data[i + 1]) : 0U;
        const auto b2 = has2 ? static_cast<unsigned int>(data[i + 2]) : 0U;
        const unsigned int triple = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kAlphabet[(triple >> 18) & 0x3F]);
        out.push_back(kAlphabet[(triple >> 12) & 0x3F]);
        out.push_back(has1 ? kAlphabet[(triple >> 6) & 0x3F] : '=');
        out.push_back(has2 ? kAlphabet[triple & 0x3F] : '=');
    }
    return out;
}

huxerui::Task<ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>>
ConnectSshAsync(ConnectOptions options) {
    using Return = ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>;
    const ValidationResult check = ValidateHostConfig(options.config);
    if (!check.ok) {
        co_return Return::Failure({
            .code = ht::TerminalErrorCode::InvalidConfiguration,
            .message = check.error,
        });
    }
    EnsureLibssh2Init();

    auto state = std::make_shared<SshConnectionState>();
    state->StartWorker();

    const HandshakeOutcome handshake = co_await huxerui::AwaitCallback<HandshakeOutcome>(
        [state, cfg = options.config](huxerui::CallbackCompletion<HandshakeOutcome> done) {
            asio::co_spawn(
                state->io,
                [state, cfg, done = std::move(done)]() mutable -> asio::awaitable<void> {
                    auto result = co_await RunConnectAndHandshake(state, std::move(cfg));
                    done.Complete(std::move(result));
                },
                asio::detached);
            return [state] {
                state->cancelled.store(true, std::memory_order_release);
                asio::post(state->io, [state] { state->BeginCloseOnWorker(); });
            };
        });

    if (!handshake.ok) {
        state->ShutdownSync();
        co_return Return::Failure({
            .code = ht::TerminalErrorCode::StartFailed,
            .message = handshake.error,
        });
    }

    bool persist_host_key = false;
    if (handshake.host_key_needs_confirm) {
        if (!options.on_host_key) {
            state->ShutdownSync();
            co_return Return::Failure({
                .code = ht::TerminalErrorCode::StartFailed,
                .message = handshake.challenge.mismatch
                               ? "Host key mismatch (" + handshake.challenge.sha256_fingerprint + ")"
                               : "Unknown host key (" + handshake.challenge.sha256_fingerprint + ")",
            });
        }
        const bool accepted = co_await options.on_host_key(handshake.challenge);
        if (!accepted) {
            state->ShutdownSync();
            co_return Return::Failure({
                .code = ht::TerminalErrorCode::StartFailed,
                .message = "Host key rejected by user",
            });
        }
        persist_host_key = true;
    }

    const std::string shell_err = co_await huxerui::AwaitCallback<std::string>(
        [state, cfg = std::move(options.config), size = options.initial_size, persist_host_key](
            huxerui::CallbackCompletion<std::string> done) mutable {
            asio::co_spawn(
                state->io,
                [state, cfg = std::move(cfg), size, persist_host_key, done = std::move(done)]() mutable
                    -> asio::awaitable<void> {
                    auto err = co_await AuthenticateAndOpenShell(state, std::move(cfg), size, persist_host_key);
                    done.Complete(std::move(err));
                },
                asio::detached);
            return [state] {
                state->cancelled.store(true, std::memory_order_release);
                asio::post(state->io, [state] { state->BeginCloseOnWorker(); });
            };
        });

    if (!shell_err.empty()) {
        state->ShutdownSync();
        co_return Return::Failure({
            .code = ht::TerminalErrorCode::StartFailed,
            .message = shell_err,
        });
    }

    co_return Return::Success(std::make_unique<Libssh2Backend>(std::move(state)));
}

} // namespace panicle::ssh
