module;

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
#include <mbedtls/sha256.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

module paniterm.transport;

import std;
import huxerui;
import huxerui.terminal;
import paniterm.transport.detail;

namespace paniterm::transport {

namespace ht = huxerui::terminal;

namespace {

constexpr std::byte kIac{255};
constexpr std::byte kDont{254};
constexpr std::byte kDo{253};
constexpr std::byte kWont{252};
constexpr std::byte kWill{251};
constexpr std::byte kSb{250};
constexpr std::byte kSe{240};
constexpr std::byte kOptEcho{1};
constexpr std::byte kOptSga{3};
constexpr std::byte kOptTtype{24};
constexpr std::byte kOptNaws{31};

void AppendIacCmd(std::vector<std::byte>& out, std::byte cmd, std::byte opt) {
    out.push_back(kIac);
    out.push_back(cmd);
    out.push_back(opt);
}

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

TelnetCodec::TelnetCodec(ht::TerminalSize initial_size) : size_(initial_size) {}

std::vector<std::byte> TelnetCodec::ProcessInbound(
    std::span<const std::byte> data,
    std::vector<std::byte>& reply_out) {
    std::vector<std::byte> out;
    out.reserve(data.size());

    for (const std::byte b : data) {
        switch (state_) {
            case State::Data:
                if (b == kIac) {
                    state_ = State::Iac;
                } else {
                    out.push_back(b);
                }
                break;
            case State::Iac:
                if (b == kIac) {
                    out.push_back(kIac);
                    state_ = State::Data;
                } else if (b == kWill || b == kWont || b == kDo || b == kDont) {
                    cmd_ = b;
                    state_ = State::Command;
                } else if (b == kSb) {
                    sb_buf_.clear();
                    state_ = State::Subneg;
                } else {
                    state_ = State::Data;
                }
                break;
            case State::Command:
                if (cmd_ == kDo) {
                    if (b == kOptSga || b == kOptTtype) {
                        AppendIacCmd(reply_out, kWill, b);
                    } else if (b == kOptNaws) {
                        AppendIacCmd(reply_out, kWill, kOptNaws);
                        naws_enabled_ = true;
                        const auto naws = EncodeResize(size_);
                        reply_out.insert(reply_out.end(), naws.begin(), naws.end());
                    } else {
                        AppendIacCmd(reply_out, kWont, b);
                    }
                } else if (cmd_ == kWill) {
                    if (b == kOptEcho) {
                        server_echo_ = true;
                        AppendIacCmd(reply_out, kDo, kOptEcho);
                    } else if (b == kOptSga) {
                        AppendIacCmd(reply_out, kDo, kOptSga);
                    } else {
                        AppendIacCmd(reply_out, kDont, b);
                    }
                } else if (cmd_ == kWont && b == kOptEcho) {
                    server_echo_ = false;
                } else if (cmd_ == kDont && b == kOptNaws) {
                    naws_enabled_ = false;
                }
                state_ = State::Data;
                break;
            case State::Subneg:
                if (b == kIac) {
                    state_ = State::SubnegIac;
                } else if (sb_buf_.size() < 256) {
                    sb_buf_.push_back(b);
                }
                break;
            case State::SubnegIac:
                if (b == kIac) {
                    if (sb_buf_.size() < 256) sb_buf_.push_back(kIac);
                    state_ = State::Subneg;
                } else if (b == kSe) {
                    if (sb_buf_.size() >= 2 && sb_buf_[0] == kOptTtype && sb_buf_[1] == std::byte{1}) {
                        static constexpr std::string_view kTerm = "xterm-256color";
                        reply_out.push_back(kIac);
                        reply_out.push_back(kSb);
                        reply_out.push_back(kOptTtype);
                        reply_out.push_back(std::byte{0});
                        for (char ch : kTerm) reply_out.push_back(static_cast<std::byte>(ch));
                        reply_out.push_back(kIac);
                        reply_out.push_back(kSe);
                    }
                    sb_buf_.clear();
                    state_ = State::Data;
                } else {
                    sb_buf_.clear();
                    state_ = State::Data;
                }
                break;
        }
    }
    return out;
}

std::vector<std::byte> TelnetCodec::EncodeOutbound(std::span<const std::byte> data) const {
    std::vector<std::byte> out;
    out.reserve(data.size() + 8);
    for (const std::byte b : data) {
        out.push_back(b);
        if (b == kIac) out.push_back(kIac);
    }
    return out;
}

std::vector<std::byte> TelnetCodec::EncodeResize(ht::TerminalSize size) {
    size_ = size;
    if (!naws_enabled_) return {};
    const std::uint16_t w = static_cast<std::uint16_t>(std::clamp(size.columns, 1, 65535));
    const std::uint16_t h = static_cast<std::uint16_t>(std::clamp(size.rows, 1, 65535));
    std::vector<std::byte> out;
    out.reserve(9);
    out.push_back(kIac);
    out.push_back(kSb);
    out.push_back(kOptNaws);
    auto push_escaped = [&](std::uint8_t byte) {
        const std::byte b{byte};
        out.push_back(b);
        if (b == kIac) out.push_back(kIac);
    };
    push_escaped(static_cast<std::uint8_t>((w >> 8U) & 0xFFU));
    push_escaped(static_cast<std::uint8_t>(w & 0xFFU));
    push_escaped(static_cast<std::uint8_t>((h >> 8U) & 0xFFU));
    push_escaped(static_cast<std::uint8_t>(h & 0xFFU));
    out.push_back(kIac);
    out.push_back(kSe);
    return out;
}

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

void JoinOrDetachWorker(std::thread& worker, const std::shared_ptr<SocketOwner>& owner) {
    if (owner) owner->StopIo();
    if (worker.joinable()) {
        if (worker.get_id() == std::this_thread::get_id()) {
            worker.detach();
        } else {
            worker.join();
        }
    }
}

struct QueuedWrite {
    std::vector<std::byte> data;
    std::function<void(std::error_code, std::size_t)> on_done;
};

class TcpAdapter final : public detail::ByteStreamAdapter {
public:
    TcpAdapter(
        std::shared_ptr<SocketOwner> owner,
        bool telnet,
        ht::TerminalSize initial_size)
        : owner_(std::move(owner)),
          telnet_(telnet),
          codec_(initial_size) {
        worker_ = LaunchOwnerWorker(owner_);
    }

    ~TcpAdapter() override {
        CloseSync();
        JoinOrDetachWorker(worker_, owner_);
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
                cb(ec, n);
            });
    }

    void AsyncWrite(
        std::span<const std::byte> data,
        std::function<void(std::error_code, std::size_t)> on_done) override {
        write_queue_.push_back(QueuedWrite{
            .data = {data.begin(), data.end()},
            .on_done = std::move(on_done),
        });
        FlushWriteQueue();
    }

    std::vector<std::byte> TransformInbound(std::span<const std::byte> data) override {
        if (!telnet_) return {data.begin(), data.end()};
        std::vector<std::byte> reply;
        auto out = codec_.ProcessInbound(data, reply);
        if (!reply.empty()) {
            write_queue_.push_back(QueuedWrite{
                .data = std::move(reply),
                .on_done = {},
            });
            FlushWriteQueue();
        }
        return out;
    }

    std::vector<std::byte> TransformOutbound(std::span<const std::byte> data) override {
        if (!telnet_) return {data.begin(), data.end()};
        return codec_.EncodeOutbound(data);
    }

    void OnResize(ht::TerminalSize size) override {
        if (!telnet_) return;
        auto packet = codec_.EncodeResize(size);
        if (!packet.empty()) {
            write_queue_.push_back(QueuedWrite{
                .data = std::move(packet),
                .on_done = {},
            });
            FlushWriteQueue();
        }
    }

    void CloseSync() override {
        closed_ = true;
        asio::error_code ec;
        if (owner_->sock.is_open()) {
            owner_->sock.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
            owner_->sock.close(ec);
        }
        while (!write_queue_.empty()) {
            auto q = std::move(write_queue_.front());
            write_queue_.pop_front();
            if (q.on_done) q.on_done(std::make_error_code(std::errc::operation_canceled), 0);
        }
    }

private:
    void FlushWriteQueue() {
        if (closed_ || writing_ || write_queue_.empty()) return;
        writing_ = true;
        auto item = std::make_shared<QueuedWrite>(std::move(write_queue_.front()));
        write_queue_.pop_front();
        asio::async_write(
            owner_->sock,
            asio::buffer(item->data.data(), item->data.size()),
            [this, item](const asio::error_code& ec, std::size_t n) {
                writing_ = false;
                if (item->on_done) item->on_done(ec, n);
                if (!ec && !closed_) FlushWriteQueue();
            });
    }

    std::shared_ptr<SocketOwner> owner_;
    std::thread worker_;
    bool telnet_ = false;
    TelnetCodec codec_;
    std::deque<QueuedWrite> write_queue_;
    bool writing_ = false;
    bool closed_ = false;
};

struct TlsSessionHolder {
    std::shared_ptr<SocketOwner> owner;
    mbedtls_entropy_context entropy{};
    mbedtls_ctr_drbg_context ctr_drbg{};
    mbedtls_ssl_config conf{};
    mbedtls_ssl_context ssl{};
    bool initialized = false;
    std::error_code last_bio_error;

    TlsSessionHolder() {
        mbedtls_entropy_init(&entropy);
        mbedtls_ctr_drbg_init(&ctr_drbg);
        mbedtls_ssl_config_init(&conf);
        mbedtls_ssl_init(&ssl);
        initialized = true;
    }

    ~TlsSessionHolder() {
        if (initialized) {
            mbedtls_ssl_free(&ssl);
            mbedtls_ssl_config_free(&conf);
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
    return -1;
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
    return -1;
}

class TlsAdapter final : public detail::ByteStreamAdapter {
public:
    explicit TlsAdapter(std::shared_ptr<TlsSessionHolder> holder) : holder_(std::move(holder)) {
        worker_ = LaunchOwnerWorker(holder_->owner);
    }

    ~TlsAdapter() override {
        CloseSync();
        JoinOrDetachWorker(worker_, holder_ ? holder_->owner : nullptr);
    }

    void PostTask(std::function<void()> task) override {
        asio::post(holder_->owner->io, std::move(task));
    }

    void AsyncReadSome(
        std::span<std::byte> buffer,
        std::function<void(std::error_code, std::size_t)> on_done) override {
        StepRead(buffer, std::move(on_done));
    }

    void AsyncWrite(
        std::span<const std::byte> data,
        std::function<void(std::error_code, std::size_t)> on_done) override {
        StepWrite(data, 0, std::move(on_done));
    }

    void CloseSync() override {
        if (closed_) return;
        closed_ = true;
        (void)mbedtls_ssl_close_notify(&holder_->ssl);
        asio::error_code ec;
        if (holder_->owner->sock.is_open()) {
            holder_->owner->sock.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
            holder_->owner->sock.close(ec);
        }
    }

private:
    void StepRead(
        std::span<std::byte> buffer,
        std::function<void(std::error_code, std::size_t)> on_done) {
        if (closed_) {
            on_done(std::make_error_code(std::errc::operation_canceled), 0);
            return;
        }
        const int rc = mbedtls_ssl_read(
            &holder_->ssl,
            reinterpret_cast<unsigned char*>(buffer.data()),
            buffer.size());
        if (rc > 0) {
            on_done({}, static_cast<std::size_t>(rc));
            return;
        }
        if (rc == 0 || rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
            on_done(asio::error::eof, 0);
            return;
        }
        if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
            const auto wait_type = (rc == MBEDTLS_ERR_SSL_WANT_WRITE)
                ? asio::ip::tcp::socket::wait_write
                : asio::ip::tcp::socket::wait_read;
            holder_->owner->sock.async_wait(
                wait_type,
                [this, buffer, on_done = std::move(on_done)](const asio::error_code& ec) mutable {
                    if (ec) {
                        on_done(ec, 0);
                        return;
                    }
                    StepRead(buffer, std::move(on_done));
                });
            return;
        }
        on_done(holder_->last_bio_error ? holder_->last_bio_error : std::make_error_code(std::errc::io_error), 0);
    }

    void StepWrite(
        std::span<const std::byte> data,
        std::size_t offset,
        std::function<void(std::error_code, std::size_t)> on_done) {
        if (closed_) {
            on_done(std::make_error_code(std::errc::operation_canceled), offset);
            return;
        }
        while (offset < data.size()) {
            const int rc = mbedtls_ssl_write(
                &holder_->ssl,
                reinterpret_cast<const unsigned char*>(data.data() + offset),
                data.size() - offset);
            if (rc > 0) {
                offset += static_cast<std::size_t>(rc);
                continue;
            }
            if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
                const auto wait_type = (rc == MBEDTLS_ERR_SSL_WANT_READ)
                    ? asio::ip::tcp::socket::wait_read
                    : asio::ip::tcp::socket::wait_write;
                holder_->owner->sock.async_wait(
                    wait_type,
                    [this, data, offset, on_done = std::move(on_done)](const asio::error_code& ec) mutable {
                        if (ec) {
                            on_done(ec, offset);
                            return;
                        }
                        StepWrite(data, offset, std::move(on_done));
                    });
                return;
            }
            on_done(holder_->last_bio_error ? holder_->last_bio_error : std::make_error_code(std::errc::io_error), offset);
            return;
        }
        on_done({}, offset);
    }

    std::shared_ptr<TlsSessionHolder> holder_;
    std::thread worker_;
    bool closed_ = false;
};

huxerui::Task<ht::TerminalResult<std::shared_ptr<SocketOwner>>> ConnectRawTcpSocketAsync(
    std::string host,
    std::uint16_t port,
    int timeout_ms) {
    co_return co_await huxerui::AwaitCallback<ht::TerminalResult<std::shared_ptr<SocketOwner>>>(
        [host = std::move(host), port, timeout_ms](
            huxerui::CallbackCompletion<ht::TerminalResult<std::shared_ptr<SocketOwner>>> done) mutable {
            auto owner = std::make_shared<SocketOwner>();
            auto cancelled = std::make_shared<std::atomic<bool>>(false);

            std::thread([owner, cancelled, host = std::move(host), port, timeout_ms, done = std::move(done)]() mutable {
                asio::error_code ec;
                auto& raw = *owner;
                asio::ip::tcp::resolver resolver(raw.io);
                const auto results = resolver.resolve(host, std::to_string(port), ec);
                if (ec) {
                    done.Complete(ht::TerminalResult<std::shared_ptr<SocketOwner>>::Failure({
                        .code = ht::TerminalErrorCode::StartFailed,
                        .message = "Resolve failed: " + ec.message(),
                    }));
                    return;
                }

                asio::steady_timer timer(raw.io);
                timer.expires_after(std::chrono::milliseconds(std::max(1000, timeout_ms)));
                bool timed_out = false;
                bool connect_done = false;
                asio::error_code connect_ec;

                timer.async_wait([&](const asio::error_code& tec) {
                    if (!tec && !connect_done) {
                        timed_out = true;
                        asio::error_code ignored;
                        raw.sock.close(ignored);
                    }
                });

                asio::async_connect(
                    raw.sock,
                    results,
                    [&](const asio::error_code& cec, const asio::ip::tcp::endpoint&) {
                        connect_done = true;
                        connect_ec = cec;
                        timer.cancel();
                    });

                raw.io.run();
                if (cancelled->load(std::memory_order_acquire)) {
                    return;
                }
                raw.io.restart();
                if (timed_out) {
                    done.Complete(ht::TerminalResult<std::shared_ptr<SocketOwner>>::Failure({
                        .code = ht::TerminalErrorCode::StartFailed,
                        .message = "Connection timed out",
                    }));
                    return;
                }
                if (connect_ec) {
                    done.Complete(ht::TerminalResult<std::shared_ptr<SocketOwner>>::Failure({
                        .code = ht::TerminalErrorCode::StartFailed,
                        .message = connect_ec.message(),
                    }));
                    return;
                }
                raw.sock.set_option(asio::ip::tcp::no_delay(true), ec);
                done.Complete(ht::TerminalResult<std::shared_ptr<SocketOwner>>::Success(std::move(owner)));
            }).detach();

            return [owner, cancelled] {
                cancelled->store(true, std::memory_order_release);
                asio::post(owner->io, [o = owner] {
                    asio::error_code ignored;
                    o->sock.close(ignored);
                });
            };
        });
}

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
    mbedtls_ssl_conf_authmode(&holder->conf, MBEDTLS_SSL_VERIFY_OPTIONAL);
    mbedtls_ssl_conf_rng(&holder->conf, mbedtls_ctr_drbg_random, &holder->ctr_drbg);

    const int setup_rc = mbedtls_ssl_setup(&holder->ssl, &holder->conf);
    if (setup_rc != 0) {
        co_return ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Failure({
            .code = ht::TerminalErrorCode::StartFailed,
            .message = "TLS setup failed: " + MbedtlsErrorString(setup_rc),
        });
    }
    (void)mbedtls_ssl_set_hostname(&holder->ssl, options.config.host.c_str());
    mbedtls_ssl_set_bio(&holder->ssl, holder.get(), TlsBioSend, TlsBioRecv, nullptr);

    auto hs_res = co_await huxerui::AwaitCallback<ht::TerminalResult<TlsCertChallenge>>(
        [holder, host = options.config.host, port = options.config.port](
            huxerui::CallbackCompletion<ht::TerminalResult<TlsCertChallenge>> done) mutable {
            std::thread([holder, host = std::move(host), port, done = std::move(done)]() mutable {
                int rc = 0;
                while ((rc = mbedtls_ssl_handshake(&holder->ssl)) != 0) {
                    if (rc == MBEDTLS_ERR_SSL_WANT_READ) {
                        asio::error_code wec;
                        holder->owner->sock.wait(asio::ip::tcp::socket::wait_read, wec);
                        if (wec) {
                            done.Complete(ht::TerminalResult<TlsCertChallenge>::Failure({
                                .code = ht::TerminalErrorCode::StartFailed,
                                .message = wec.message(),
                            }));
                            return;
                        }
                        continue;
                    }
                    if (rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
                        asio::error_code wec;
                        holder->owner->sock.wait(asio::ip::tcp::socket::wait_write, wec);
                        if (wec) {
                            done.Complete(ht::TerminalResult<TlsCertChallenge>::Failure({
                                .code = ht::TerminalErrorCode::StartFailed,
                                .message = wec.message(),
                            }));
                            return;
                        }
                        continue;
                    }
                    done.Complete(ht::TerminalResult<TlsCertChallenge>::Failure({
                        .code = ht::TerminalErrorCode::StartFailed,
                        .message = "TLS handshake failed: " + MbedtlsErrorString(rc),
                    }));
                    return;
                }

                TlsCertChallenge challenge{.host = host, .port = port};
                if (const mbedtls_x509_crt* cert = mbedtls_ssl_get_peer_cert(&holder->ssl)) {
                    char subj[256]{};
                    (void)mbedtls_x509_dn_gets(subj, sizeof(subj), &cert->subject);
                    challenge.subject = subj;
                    std::array<unsigned char, 32> digest{};
                    if (mbedtls_sha256(cert->raw.p, cert->raw.len, digest.data(), 0) == 0) {
                        challenge.sha256_fingerprint = "SHA256:" + FormatSha256ColonHex(digest);
                    }
                }
                done.Complete(ht::TerminalResult<TlsCertChallenge>::Success(std::move(challenge)));
            }).detach();
            return std::function<void()>{};
        });

    if (!hs_res.Succeeded()) {
        co_return ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Failure(hs_res.Error());
    }

    if (options.config.strict_tls) {
        const auto challenge = std::move(hs_res).Value();
        bool trusted = false;
        if (options.on_tls_cert) {
            trusted = co_await options.on_tls_cert(challenge);
        }
        if (!trusted) {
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
