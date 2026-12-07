module;

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincrypt.h>
#endif

#include <asio/buffer.hpp>
#include <asio/connect.hpp>
#include <asio/error.hpp>
#include <asio/executor_work_guard.hpp>
#include <asio/io_context.hpp>
#include <asio/ip/tcp.hpp>
#include <asio/post.hpp>
#include <asio/steady_timer.hpp>
#include <asio/write.hpp>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/sha256.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

module paniterm.transport;

import std;
import mcpplibs.os;
import huxerui;
import huxerui.terminal;
import paniterm.transport.detail;

namespace paniterm::transport {

namespace ht = huxerui::terminal;

namespace {

std::string FormatSha256ColonHex(std::span<const unsigned char> digest) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(digest.size() * 3);
    for (std::size_t i = 0; i < digest.size(); ++i) {
        if (i > 0) out.push_back(':');
        out.push_back(kHex[(digest[i] >> 4U) & 0x0FU]);
        out.push_back(kHex[digest[i] & 0x0FU]);
    }
    return out;
}

std::string MbedtlsErrorString(int err) {
    char buf[256]{};
    mbedtls_strerror(err, buf, sizeof(buf));
    return std::string(buf);
}

} // namespace

ValidationResult ValidateTcpConfig(const TcpConfig& config) {
    if (config.host.empty()) {
        return {.ok = false, .error = "Host cannot be empty"};
    }
    if (config.port == 0) {
        return {.ok = false, .error = "Port must be greater than zero"};
    }
    return {.ok = true};
}

namespace {

struct SocketOwner {
    asio::io_context io;
    std::optional<asio::executor_work_guard<asio::io_context::executor_type>> work;
    asio::ip::tcp::socket sock;

    SocketOwner() : sock(io) {}

    void StopIo() {
        asio::error_code ec;
        if (sock.is_open()) {
            sock.cancel(ec);
            sock.close(ec);
        }
        work.reset();
        io.stop();
    }

    ~SocketOwner() {
        StopIo();
    }
};

std::thread LaunchOwnerWorker(const std::shared_ptr<SocketOwner>& owner) {
    owner->io.restart();
    owner->work.emplace(asio::make_work_guard(owner->io));
    return std::thread([o = owner] { o->io.run(); });
}

template <class CloseFn>
void ShutdownAndJoinWorker(
    std::thread& worker,
    const std::shared_ptr<SocketOwner>& owner,
    CloseFn&& close_on_worker) {
    if (worker.joinable()) {
        if (worker.get_id() == std::this_thread::get_id()) {
            close_on_worker();
            if (owner) owner->StopIo();
            worker.detach();
        } else {
            if (owner) {
                asio::post(owner->io, [o = owner, fn = std::forward<CloseFn>(close_on_worker)]() mutable {
                    fn();
                    o->StopIo();
                });
            }
            worker.join();
        }
    } else {
        close_on_worker();
        if (owner) owner->StopIo();
    }
}

struct QueuedWrite {
    std::vector<std::byte> data;
    std::function<void(std::error_code, std::size_t)> on_done;
};

struct TcpWriteState : std::enable_shared_from_this<TcpWriteState> {
    std::shared_ptr<SocketOwner> owner;
    std::deque<QueuedWrite> write_queue;
    bool writing = false;
    bool closed = false;

    explicit TcpWriteState(std::shared_ptr<SocketOwner> in_owner) : owner(std::move(in_owner)) {}

    void FailRemaining(std::error_code ec) {
        while (!write_queue.empty()) {
            auto q = std::move(write_queue.front());
            write_queue.pop_front();
            if (q.on_done) q.on_done(ec, 0);
        }
    }

    void Flush() {
        if (closed || writing || write_queue.empty()) return;
        writing = true;
        auto item = std::make_shared<QueuedWrite>(std::move(write_queue.front()));
        write_queue.pop_front();
        std::weak_ptr<TcpWriteState> weak = shared_from_this();
        asio::async_write(
            owner->sock,
            asio::buffer(item->data.data(), item->data.size()),
            [weak, item](const asio::error_code& ec, std::size_t n) {
                const auto self = weak.lock();
                if (!self) {
                    if (item->on_done) {
                        item->on_done(std::make_error_code(std::errc::operation_canceled), 0);
                    }
                    return;
                }
                self->writing = false;
                if (ec) {
                    // 先清空并失败剩余排队项再回调当前项，避免回调重入打乱队列
                    self->FailRemaining(ec);
                    if (item->on_done) item->on_done(ec, n);
                    return;
                }
                if (item->on_done) item->on_done(ec, n);
                if (!self->closed) self->Flush();
            });
    }
};

class TcpAdapter final : public detail::ByteStreamAdapter {
public:
    TcpAdapter(
        std::shared_ptr<SocketOwner> owner,
        bool telnet,
        ht::TerminalSize initial_size)
        : owner_(std::move(owner)),
          write_state_(std::make_shared<TcpWriteState>(owner_)),
          telnet_(telnet),
          codec_(initial_size) {
        worker_ = LaunchOwnerWorker(owner_);
    }

    ~TcpAdapter() override {
        auto owner = owner_;
        auto ws = write_state_;
        ShutdownAndJoinWorker(worker_, owner, [owner, ws] {
            ws->closed = true;
            asio::error_code ec;
            if (owner && owner->sock.is_open()) {
                owner->sock.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
                owner->sock.close(ec);
            }
            ws->FailRemaining(std::make_error_code(std::errc::operation_canceled));
        });
    }

    void PostTask(std::function<void()> task) override {
        asio::post(owner_->io, std::move(task));
    }

    void AsyncReadSome(
        std::span<std::byte> buffer,
        std::function<void(std::error_code, std::size_t)> on_done) override {
        owner_->sock.async_read_some(
            asio::buffer(buffer.data(), buffer.size()),
            [cb = std::move(on_done)](const asio::error_code& ec, std::size_t n) mutable {
                if (ec == asio::error::eof) {
                    cb(detail::StreamEofError(), n);
                } else {
                    cb(ec, n);
                }
            });
    }

    void AsyncWrite(
        std::span<const std::byte> data,
        std::function<void(std::error_code, std::size_t)> on_done) override {
        if (write_state_->closed) {
            if (on_done) on_done(std::make_error_code(std::errc::operation_canceled), 0);
            return;
        }
        write_state_->write_queue.push_back(QueuedWrite{
            .data = {data.begin(), data.end()},
            .on_done = std::move(on_done),
        });
        write_state_->Flush();
    }

    std::vector<std::byte> TransformInbound(std::span<const std::byte> data) override {
        if (!telnet_) return {data.begin(), data.end()};
        std::vector<std::byte> reply;
        auto out = codec_.ProcessInbound(data, reply);
        if (!reply.empty() && !write_state_->closed) {
            write_state_->write_queue.push_back(QueuedWrite{
                .data = std::move(reply),
                .on_done = {},
            });
            write_state_->Flush();
        }
        return out;
    }

    std::vector<std::byte> TransformOutbound(std::span<const std::byte> data) override {
        if (!telnet_) return {data.begin(), data.end()};
        return codec_.EncodeOutbound(data);
    }

    bool ShouldLocalEcho(bool configured_local_echo) const noexcept override {
        if (telnet_ && codec_.ServerEchoEnabled()) return false;
        return configured_local_echo;
    }

    void OnResize(ht::TerminalSize size) override {
        if (!telnet_) return;
        auto packet = codec_.EncodeResize(size);
        if (!packet.empty() && !write_state_->closed) {
            write_state_->write_queue.push_back(QueuedWrite{
                .data = std::move(packet),
                .on_done = {},
            });
            write_state_->Flush();
        }
    }

    void CloseSync() override {
        write_state_->closed = true;
        asio::error_code ec;
        if (owner_->sock.is_open()) {
            owner_->sock.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
            owner_->sock.close(ec);
        }
        write_state_->FailRemaining(std::make_error_code(std::errc::operation_canceled));
    }

private:
    std::shared_ptr<SocketOwner> owner_;
    std::shared_ptr<TcpWriteState> write_state_;
    std::thread worker_;
    bool telnet_ = false;
    TelnetCodec codec_;
};

std::filesystem::path ReadEnvPath(const char* name) {
    if (name == nullptr) return {};
#ifdef _WIN32
    std::wstring wname;
    for (const char* p = name; *p != '\0'; ++p) wname.push_back(static_cast<wchar_t>(*p));
    const DWORD len = ::GetEnvironmentVariableW(wname.c_str(), nullptr, 0);
    if (len == 0) return {};
    std::wstring out(len, L'\0');
    const DWORD copied = ::GetEnvironmentVariableW(wname.c_str(), out.data(), len);
    if (copied == 0) return {};
    out.resize(copied);
    return std::filesystem::path(std::move(out));
#else
    const char* val = std::getenv(name);
    return (val != nullptr && *val != '\0') ? mcpplibs::os::fs::from_utf8(val) : std::filesystem::path{};
#endif
}

bool LoadCaPemFile(mbedtls_x509_crt* crt, const std::filesystem::path& path) {
    const auto pem = mcpplibs::os::fs::read(path);
    if (!pem.has_value() || pem->empty()) return false;
    std::string nul_terminated = *pem;
    nul_terminated.push_back('\0');
    const int rc = mbedtls_x509_crt_parse(
        crt,
        reinterpret_cast<const unsigned char*>(nul_terminated.data()),
        nul_terminated.size());
    return rc >= 0 && crt->version != 0;
}

// 优先按 SSL_CERT_FILE 加载根证书，否则从宿主平台系统 CA 路径或 Windows ROOT 存储加载
bool LoadSystemCaBundle(mbedtls_x509_crt* crt) {
    const std::filesystem::path env_file = ReadEnvPath("SSL_CERT_FILE");
    if (!env_file.empty()) {
        return LoadCaPemFile(crt, env_file);
    }
#ifdef _WIN32
    bool loaded = false;
    if (HMODULE mod = ::LoadLibraryW(L"crypt32.dll")) {
        using OpenStoreFn = HCERTSTORE(WINAPI*)(HCRYPTPROV_LEGACY, LPCSTR);
        using EnumCertFn = PCCERT_CONTEXT(WINAPI*)(HCERTSTORE, PCCERT_CONTEXT);
        using CloseStoreFn = BOOL(WINAPI*)(HCERTSTORE, DWORD);
        const auto open_fn = reinterpret_cast<OpenStoreFn>(::GetProcAddress(mod, "CertOpenSystemStoreA"));
        const auto enum_fn = reinterpret_cast<EnumCertFn>(::GetProcAddress(mod, "CertEnumCertificatesInStore"));
        const auto close_fn = reinterpret_cast<CloseStoreFn>(::GetProcAddress(mod, "CertCloseStore"));
        if (open_fn && enum_fn && close_fn) {
            if (HCERTSTORE store = open_fn(0, "ROOT")) {
                PCCERT_CONTEXT ctx = nullptr;
                while ((ctx = enum_fn(store, ctx)) != nullptr) {
                    if (ctx->pbCertEncoded != nullptr && ctx->cbCertEncoded > 0) {
                        if (mbedtls_x509_crt_parse_der(crt, ctx->pbCertEncoded, ctx->cbCertEncoded) == 0) {
                            loaded = true;
                        }
                    }
                }
                close_fn(store, 0);
            }
        }
        ::FreeLibrary(mod);
    }
    return loaded;
#else
    static constexpr const char* kCaPaths[] = {
        "/etc/ssl/certs/ca-certificates.crt",
        "/etc/pki/tls/certs/ca-bundle.crt",
        "/etc/ssl/ca-bundle.pem",
        "/etc/ssl/cert.pem",
        "/opt/homebrew/etc/openssl@3/cert.pem",
        "/usr/local/etc/openssl@3/cert.pem",
    };
    for (const char* path : kCaPaths) {
        if (LoadCaPemFile(crt, std::filesystem::path(path))) {
            return true;
        }
    }
    return false;
#endif
}

struct TlsSessionHolder {
    std::shared_ptr<SocketOwner> owner;
    mbedtls_entropy_context entropy{};
    mbedtls_ctr_drbg_context ctr_drbg{};
    mbedtls_x509_crt cacert{};
    mbedtls_ssl_config conf{};
    mbedtls_ssl_context ssl{};
    bool has_ca_chain = false;
    bool initialized = false;
    std::error_code last_bio_error;

    TlsSessionHolder() {
        mbedtls_entropy_init(&entropy);
        mbedtls_ctr_drbg_init(&ctr_drbg);
        mbedtls_x509_crt_init(&cacert);
        mbedtls_ssl_config_init(&conf);
        mbedtls_ssl_init(&ssl);
        initialized = true;
    }

    ~TlsSessionHolder() {
        if (initialized) {
            mbedtls_ssl_free(&ssl);
            mbedtls_ssl_config_free(&conf);
            mbedtls_x509_crt_free(&cacert);
            mbedtls_ctr_drbg_free(&ctr_drbg);
            mbedtls_entropy_free(&entropy);
        }
    }
};

int TlsBioSend(void* ctx, const unsigned char* buf, std::size_t len) {
    auto* holder = static_cast<TlsSessionHolder*>(ctx);
    asio::error_code ec;
    const std::size_t written = holder->owner->sock.write_some(asio::buffer(buf, len), ec);
    if (!ec) return static_cast<int>(written);
    if (ec == asio::error::would_block || ec == asio::error::try_again) {
        return MBEDTLS_ERR_SSL_WANT_WRITE;
    }
    holder->last_bio_error = ec;
    return MBEDTLS_ERR_NET_SEND_FAILED;
}

int TlsBioRecv(void* ctx, unsigned char* buf, std::size_t len) {
    auto* holder = static_cast<TlsSessionHolder*>(ctx);
    asio::error_code ec;
    const std::size_t n = holder->owner->sock.read_some(asio::buffer(buf, len), ec);
    if (!ec) return static_cast<int>(n);
    if (ec == asio::error::would_block || ec == asio::error::try_again) {
        return MBEDTLS_ERR_SSL_WANT_READ;
    }
    if (ec == asio::error::eof) {
        return 0;
    }
    holder->last_bio_error = ec;
    return MBEDTLS_ERR_NET_RECV_FAILED;
}

struct PendingTlsRead {
    std::span<std::byte> buffer;
    std::function<void(std::error_code, std::size_t)> on_done;
};

struct QueuedTlsWrite {
    std::vector<std::byte> data;
    std::size_t offset = 0;
    std::function<void(std::error_code, std::size_t)> on_done;
};

// 在单一 io_context 线程上串行驱动 mbedtls_ssl_read 与 mbedtls_ssl_write，杜绝并发与裸 this 悬垂
struct TlsIoState : std::enable_shared_from_this<TlsIoState> {
    std::shared_ptr<TlsSessionHolder> holder;
    bool closed = false;
    bool waiting_read = false;
    bool waiting_write = false;
    std::optional<PendingTlsRead> pending_read;
    std::deque<QueuedTlsWrite> write_queue;

    explicit TlsIoState(std::shared_ptr<TlsSessionHolder> in_holder)
        : holder(std::move(in_holder)) {}

    void DispatchDone(std::function<void(std::error_code, std::size_t)> cb, std::error_code ec, std::size_t n) {
        if (!cb) return;
        // 经 io_context 异步派发回调，切断 TlsIoState::Pump <-> StreamState::Pump 相互递归
        asio::post(holder->owner->io, [fn = std::move(cb), ec, n]() mutable { fn(ec, n); });
    }

    void FailAll(std::error_code ec) {
        if (pending_read) {
            auto r = std::move(*pending_read);
            pending_read.reset();
            DispatchDone(std::move(r.on_done), ec, 0);
        }
        while (!write_queue.empty()) {
            auto w = std::move(write_queue.front());
            write_queue.pop_front();
            DispatchDone(std::move(w.on_done), ec, w.offset);
        }
    }

    void AbortWithError(std::error_code ec) {
        closed = true;
        asio::error_code ignored;
        if (holder->owner->sock.is_open()) {
            holder->owner->sock.shutdown(asio::ip::tcp::socket::shutdown_both, ignored);
            holder->owner->sock.close(ignored);
        }
        FailAll(ec);
    }

    void Close() {
        if (closed) return;
        closed = true;
        (void)mbedtls_ssl_close_notify(&holder->ssl);
        asio::error_code ec;
        if (holder->owner->sock.is_open()) {
            holder->owner->sock.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
            holder->owner->sock.close(ec);
        }
        FailAll(std::make_error_code(std::errc::operation_canceled));
    }

    void Pump() {
        if (closed) {
            FailAll(std::make_error_code(std::errc::operation_canceled));
            return;
        }
        bool need_read = false;
        bool need_write = false;

        if (pending_read) {
            holder->last_bio_error.clear();
            const int rc = mbedtls_ssl_read(
                &holder->ssl,
                reinterpret_cast<unsigned char*>(pending_read->buffer.data()),
                pending_read->buffer.size());
            if (rc > 0) {
                auto r = std::move(*pending_read);
                pending_read.reset();
                DispatchDone(std::move(r.on_done), {}, static_cast<std::size_t>(rc));
            } else if (rc == 0 || rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
                auto r = std::move(*pending_read);
                pending_read.reset();
                DispatchDone(std::move(r.on_done), detail::StreamEofError(), 0);
            } else if (rc == MBEDTLS_ERR_SSL_WANT_READ) {
                need_read = true;
            } else if (rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
                need_write = true;
            } else {
                // Mbed TLS 致命错误后禁止继续复用 ssl 上下文，直接中止全部挂起读写
                const auto err = holder->last_bio_error
                    ? holder->last_bio_error
                    : std::make_error_code(std::errc::io_error);
                AbortWithError(err);
                return;
            }
        }

        while (!closed && !write_queue.empty()) {
            auto& front = write_queue.front();
            if (front.offset >= front.data.size()) {
                auto done = std::move(front.on_done);
                const std::size_t total = front.offset;
                write_queue.pop_front();
                DispatchDone(std::move(done), {}, total);
                continue;
            }
            holder->last_bio_error.clear();
            const int rc = mbedtls_ssl_write(
                &holder->ssl,
                reinterpret_cast<const unsigned char*>(front.data.data() + front.offset),
                front.data.size() - front.offset);
            if (rc > 0) {
                front.offset += static_cast<std::size_t>(rc);
                if (front.offset >= front.data.size()) {
                    auto done = std::move(front.on_done);
                    const std::size_t total = front.offset;
                    write_queue.pop_front();
                    DispatchDone(std::move(done), {}, total);
                }
                continue;
            }
            if (rc == MBEDTLS_ERR_SSL_WANT_READ) {
                need_read = true;
                break;
            }
            if (rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
                need_write = true;
                break;
            }
            const auto err = holder->last_bio_error
                ? holder->last_bio_error
                : std::make_error_code(std::errc::io_error);
            AbortWithError(err);
            return;
        }

        if (closed || !holder->owner->sock.is_open()) return;

        std::weak_ptr<TlsIoState> weak = shared_from_this();
        if (need_read && !waiting_read) {
            waiting_read = true;
            holder->owner->sock.async_wait(
                asio::ip::tcp::socket::wait_read,
                [weak](const asio::error_code& ec) {
                    const auto self = weak.lock();
                    if (!self) return;
                    self->waiting_read = false;
                    if (ec && !self->closed) {
                        self->FailAll(ec == asio::error::eof ? detail::StreamEofError() : ec);
                        return;
                    }
                    self->Pump();
                });
        }
        if (need_write && !waiting_write) {
            waiting_write = true;
            holder->owner->sock.async_wait(
                asio::ip::tcp::socket::wait_write,
                [weak](const asio::error_code& ec) {
                    const auto self = weak.lock();
                    if (!self) return;
                    self->waiting_write = false;
                    if (ec && !self->closed) {
                        self->FailAll(ec);
                        return;
                    }
                    self->Pump();
                });
        }
    }
};

class TlsAdapter final : public detail::ByteStreamAdapter {
public:
    explicit TlsAdapter(std::shared_ptr<TlsSessionHolder> holder)
        : holder_(std::move(holder)),
          io_state_(std::make_shared<TlsIoState>(holder_)) {
        worker_ = LaunchOwnerWorker(holder_->owner);
    }

    ~TlsAdapter() override {
        auto owner = holder_ ? holder_->owner : nullptr;
        auto io_st = io_state_;
        ShutdownAndJoinWorker(worker_, owner, [io_st] {
            if (io_st) io_st->Close();
        });
    }

    void PostTask(std::function<void()> task) override {
        asio::post(holder_->owner->io, std::move(task));
    }

    void AsyncReadSome(
        std::span<std::byte> buffer,
        std::function<void(std::error_code, std::size_t)> on_done) override {
        if (io_state_->pending_read && io_state_->pending_read->on_done) {
            auto prev = std::move(*io_state_->pending_read);
            io_state_->pending_read.reset();
            prev.on_done(std::make_error_code(std::errc::operation_canceled), 0);
        }
        io_state_->pending_read.emplace(PendingTlsRead{
            .buffer = buffer,
            .on_done = std::move(on_done),
        });
        io_state_->Pump();
    }

    void AsyncWrite(
        std::span<const std::byte> data,
        std::function<void(std::error_code, std::size_t)> on_done) override {
        if (io_state_->closed) {
            if (on_done) on_done(std::make_error_code(std::errc::operation_canceled), 0);
            return;
        }
        io_state_->write_queue.push_back(QueuedTlsWrite{
            .data = {data.begin(), data.end()},
            .offset = 0,
            .on_done = std::move(on_done),
        });
        io_state_->Pump();
    }

    void CloseSync() override {
        io_state_->Close();
    }

private:
    std::shared_ptr<TlsSessionHolder> holder_;
    std::shared_ptr<TlsIoState> io_state_;
    std::thread worker_;
};

struct ResolveConnectState {
    std::shared_ptr<SocketOwner> owner;
    asio::ip::tcp::resolver resolver;
    asio::steady_timer timer;
    std::atomic<bool> cancelled{false};
    bool timed_out = false;
    bool finished = false;
    asio::error_code error;
    std::string stage = "TCP connect";

    explicit ResolveConnectState(std::shared_ptr<SocketOwner> in_owner)
        : owner(std::move(in_owner)), resolver(owner->io), timer(owner->io) {}
};

huxerui::Task<ht::TerminalResult<std::shared_ptr<SocketOwner>>> ConnectRawTcpSocketAsync(
    std::string host,
    std::uint16_t port,
    int timeout_ms) {
    co_return co_await huxerui::AwaitCallback<ht::TerminalResult<std::shared_ptr<SocketOwner>>>(
        [host = std::move(host), port, timeout_ms](
            huxerui::CallbackCompletion<ht::TerminalResult<std::shared_ptr<SocketOwner>>> done) mutable {
            auto st = std::make_shared<ResolveConnectState>(std::make_shared<SocketOwner>());
            auto cancel_owner = st->owner;

            std::thread([st, host = std::move(host), port, timeout_ms, done = std::move(done)]() mutable {
                st->timer.expires_after(std::chrono::milliseconds(std::max(1000, timeout_ms)));
                st->timer.async_wait([st](const asio::error_code& tec) {
                    if (!tec && !st->finished) {
                        st->timed_out = true;
                        st->finished = true;
                        st->resolver.cancel();
                        asio::error_code ignored;
                        st->owner->sock.close(ignored);
                    }
                });

                st->resolver.async_resolve(
                    host,
                    std::to_string(port),
                    [st](const asio::error_code& rec, asio::ip::tcp::resolver::results_type results) {
                        if (st->finished || st->timed_out || st->cancelled.load(std::memory_order_acquire)) return;
                        if (rec) {
                            st->stage = "Resolve";
                            st->error = rec;
                            st->finished = true;
                            st->timer.cancel();
                            return;
                        }
                        asio::async_connect(
                            st->owner->sock,
                            results,
                            [st](const asio::error_code& cec, const asio::ip::tcp::endpoint&) {
                                if (!st->finished) {
                                    st->error = cec;
                                    st->finished = true;
                                }
                                st->timer.cancel();
                            });
                    });

                st->owner->io.run();
                if (st->cancelled.load(std::memory_order_acquire)) {
                    return;
                }
                st->owner->io.restart();
                if (st->timed_out) {
                    done.Complete(ht::TerminalResult<std::shared_ptr<SocketOwner>>::Failure({
                        .code = ht::TerminalErrorCode::StartFailed,
                        .message = "Connection timed out",
                    }));
                    return;
                }
                if (st->error) {
                    done.Complete(ht::TerminalResult<std::shared_ptr<SocketOwner>>::Failure({
                        .code = ht::TerminalErrorCode::StartFailed,
                        .message = st->stage + " failed: " + st->error.message(),
                    }));
                    return;
                }
                asio::error_code ec;
                st->owner->sock.set_option(asio::ip::tcp::no_delay(true), ec);
                auto result_owner = st->owner;
                done.Complete(ht::TerminalResult<std::shared_ptr<SocketOwner>>::Success(std::move(result_owner)));
            }).detach();

            return [st, cancel_owner] {
                st->cancelled.store(true, std::memory_order_release);
                asio::post(cancel_owner->io, [st, cancel_owner] {
                    st->finished = true;
                    st->resolver.cancel();
                    st->timer.cancel();
                    asio::error_code ignored;
                    cancel_owner->sock.close(ignored);
                });
            };
        });
}

struct TlsHandshakeOutcome {
    bool ca_verified = false;
    TlsCertChallenge challenge;
};

struct TlsHandshakeState : std::enable_shared_from_this<TlsHandshakeState> {
    std::shared_ptr<TlsSessionHolder> holder;
    asio::steady_timer timer;
    std::atomic<bool> cancelled{false};
    bool timed_out = false;
    bool finished = false;
    std::string error;

    explicit TlsHandshakeState(std::shared_ptr<TlsSessionHolder> in_holder)
        : holder(std::move(in_holder)), timer(holder->owner->io) {}

    void Step() {
        if (finished || cancelled.load(std::memory_order_acquire)) return;
        const int rc = mbedtls_ssl_handshake(&holder->ssl);
        if (rc == 0) {
            finished = true;
            timer.cancel();
            return;
        }
        if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
            const auto wait_type = (rc == MBEDTLS_ERR_SSL_WANT_WRITE)
                ? asio::ip::tcp::socket::wait_write
                : asio::ip::tcp::socket::wait_read;
            std::weak_ptr<TlsHandshakeState> weak = shared_from_this();
            holder->owner->sock.async_wait(wait_type, [weak](const asio::error_code& wec) {
                const auto self = weak.lock();
                if (!self || self->finished) return;
                if (wec) {
                    if (!self->timed_out) self->error = wec.message();
                    self->finished = true;
                    self->timer.cancel();
                    return;
                }
                self->Step();
            });
            return;
        }
        if ((rc == MBEDTLS_ERR_NET_SEND_FAILED || rc == MBEDTLS_ERR_NET_RECV_FAILED) &&
            holder->last_bio_error) {
            error = "TLS handshake I/O failed: " + holder->last_bio_error.message();
        } else {
            error = "TLS handshake failed: " + MbedtlsErrorString(rc);
        }
        finished = true;
        timer.cancel();
    }
};

} // namespace

huxerui::Task<ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>>
ConnectTcpAsync(TcpConnectOptions options) {
    const auto valid = ValidateTcpConfig(options.config);
    if (!valid.ok) {
        co_return ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Failure({
            .code = ht::TerminalErrorCode::InvalidConfiguration,
            .message = valid.error,
        });
    }

    auto sock_res = co_await ConnectRawTcpSocketAsync(
        options.config.host,
        options.config.port,
        options.config.connect_timeout_ms);
    if (!sock_res.Succeeded()) {
        co_return ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Failure(sock_res.Error());
    }

    auto owner = std::move(sock_res).Value();
    if (options.config.mode != TcpMode::Tls) {
        const bool is_telnet = options.config.mode == TcpMode::Telnet;
        auto adapter = std::make_unique<TcpAdapter>(std::move(owner), is_telnet, options.initial_size);
        co_return ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Success(
            detail::CreateStreamTerminalBackend(
                std::move(adapter),
                {.local_echo = options.config.local_echo, .crlf = options.config.crlf}));
    }

    auto holder = std::make_shared<TlsSessionHolder>();
    holder->owner = std::move(owner);
    asio::error_code blocking_ec;
    holder->owner->sock.non_blocking(true, blocking_ec);

    const char* pers = "paniterm_tls_client";
    const int seed_rc = mbedtls_ctr_drbg_seed(
        &holder->ctr_drbg,
        mbedtls_entropy_func,
        &holder->entropy,
        reinterpret_cast<const unsigned char*>(pers),
        std::strlen(pers));
    if (seed_rc != 0) {
        co_return ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Failure({
            .code = ht::TerminalErrorCode::StartFailed,
            .message = "TLS PRNG init failed: " + MbedtlsErrorString(seed_rc),
        });
    }
    const int cfg_rc = mbedtls_ssl_config_defaults(
        &holder->conf,
        MBEDTLS_SSL_IS_CLIENT,
        MBEDTLS_SSL_TRANSPORT_STREAM,
        MBEDTLS_SSL_PRESET_DEFAULT);
    if (cfg_rc != 0) {
        co_return ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Failure({
            .code = ht::TerminalErrorCode::StartFailed,
            .message = "TLS config failed: " + MbedtlsErrorString(cfg_rc),
        });
    }
    holder->has_ca_chain = LoadSystemCaBundle(&holder->cacert);
    if (holder->has_ca_chain) {
        mbedtls_ssl_conf_ca_chain(&holder->conf, &holder->cacert, nullptr);
    }
    mbedtls_ssl_conf_authmode(&holder->conf, MBEDTLS_SSL_VERIFY_OPTIONAL);
    mbedtls_ssl_conf_rng(&holder->conf, mbedtls_ctr_drbg_random, &holder->ctr_drbg);

    const int setup_rc = mbedtls_ssl_setup(&holder->ssl, &holder->conf);
    if (setup_rc != 0) {
        co_return ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Failure({
            .code = ht::TerminalErrorCode::StartFailed,
            .message = "TLS setup failed: " + MbedtlsErrorString(setup_rc),
        });
    }
    const int host_rc = mbedtls_ssl_set_hostname(&holder->ssl, options.config.host.c_str());
    if (host_rc != 0) {
        co_return ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Failure({
            .code = ht::TerminalErrorCode::StartFailed,
            .message = "TLS hostname configuration failed: " + MbedtlsErrorString(host_rc),
        });
    }
    mbedtls_ssl_set_bio(&holder->ssl, holder.get(), TlsBioSend, TlsBioRecv, nullptr);

    auto hs_res = co_await huxerui::AwaitCallback<ht::TerminalResult<TlsHandshakeOutcome>>(
        [holder, host = options.config.host, port = options.config.port,
         timeout_ms = options.config.connect_timeout_ms](
            huxerui::CallbackCompletion<ht::TerminalResult<TlsHandshakeOutcome>> done) mutable {
            auto st = std::make_shared<TlsHandshakeState>(holder);
            std::thread([st, host = std::move(host), port, timeout_ms, done = std::move(done)]() mutable {
                st->timer.expires_after(std::chrono::milliseconds(std::max(1000, timeout_ms)));
                st->timer.async_wait([st](const asio::error_code& tec) {
                    if (!tec && !st->finished) {
                        st->timed_out = true;
                        st->finished = true;
                        asio::error_code ignored;
                        st->holder->owner->sock.close(ignored);
                    }
                });
                asio::post(st->holder->owner->io, [st] { st->Step(); });
                st->holder->owner->io.run();
                if (st->cancelled.load(std::memory_order_acquire)) {
                    return;
                }
                st->holder->owner->io.restart();
                if (st->timed_out) {
                    done.Complete(ht::TerminalResult<TlsHandshakeOutcome>::Failure({
                        .code = ht::TerminalErrorCode::StartFailed,
                        .message = "TLS handshake timed out",
                    }));
                    return;
                }
                if (!st->error.empty()) {
                    done.Complete(ht::TerminalResult<TlsHandshakeOutcome>::Failure({
                        .code = ht::TerminalErrorCode::StartFailed,
                        .message = st->error,
                    }));
                    return;
                }

                TlsHandshakeOutcome outcome;
                outcome.challenge = TlsCertChallenge{.host = host, .port = port};
                const mbedtls_x509_crt* cert = mbedtls_ssl_get_peer_cert(&st->holder->ssl);
                if (cert != nullptr) {
                    char subj[256]{};
                    (void)mbedtls_x509_dn_gets(subj, sizeof(subj), &cert->subject);
                    outcome.challenge.subject = subj;
                    std::array<unsigned char, 32> digest{};
                    if (mbedtls_sha256(cert->raw.p, cert->raw.len, digest.data(), 0) == 0) {
                        outcome.challenge.sha256_fingerprint = "SHA256:" + FormatSha256ColonHex(digest);
                    }
                }
                const std::uint32_t verify_flags = mbedtls_ssl_get_verify_result(&st->holder->ssl);
                if (st->holder->has_ca_chain && cert != nullptr && verify_flags == 0) {
                    outcome.ca_verified = true;
                } else if (cert == nullptr) {
                    outcome.challenge.verify_error = "Peer presented no TLS certificate";
                } else if (!st->holder->has_ca_chain) {
                    outcome.challenge.verify_error = "System CA trust bundle not found";
                } else {
                    char vbuf[256]{};
                    const int vlen = mbedtls_x509_crt_verify_info(vbuf, sizeof(vbuf), "", verify_flags);
                    outcome.challenge.verify_error = vlen > 0 ? std::string(vbuf) : "Certificate verification failed";
                }
                done.Complete(ht::TerminalResult<TlsHandshakeOutcome>::Success(std::move(outcome)));
            }).detach();

            return [st] {
                st->cancelled.store(true, std::memory_order_release);
                asio::post(st->holder->owner->io, [st] {
                    st->timer.cancel();
                    asio::error_code ignored;
                    st->holder->owner->sock.close(ignored);
                });
            };
        });

    if (!hs_res.Succeeded()) {
        co_return ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Failure(hs_res.Error());
    }

    const auto outcome = std::move(hs_res).Value();
    if (!outcome.ca_verified && options.config.strict_tls) {
        bool trusted = false;
        if (options.on_tls_cert) {
            trusted = co_await options.on_tls_cert(outcome.challenge);
        }
        if (!trusted) {
            holder->owner->StopIo();
            co_return ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Failure({
                .code = ht::TerminalErrorCode::StartFailed,
                .message = "TLS peer certificate rejected",
            });
        }
    }

    auto adapter = std::make_unique<TlsAdapter>(std::move(holder));
    co_return ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Success(
        detail::CreateStreamTerminalBackend(
            std::move(adapter),
            {.local_echo = options.config.local_echo, .crlf = options.config.crlf}));
}

} // namespace paniterm::transport
