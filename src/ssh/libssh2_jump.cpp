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

module paniterm.ssh.state;

import std;
import asio;

namespace paniterm::ssh::detail {

namespace {

inline LIBSSH2_SESSION* Raw(OpaqueSession* s) noexcept { return reinterpret_cast<LIBSSH2_SESSION*>(s); }

class DirectTcpipTunnel final
    : public JumpTunnel,
      public std::enable_shared_from_this<DirectTcpipTunnel> {
public:
    DirectTcpipTunnel(
        asio::ip::tcp::socket hop_sock,
        LIBSSH2_SESSION* hop_session,
        LIBSSH2_CHANNEL* tunnel_channel,
        asio::ip::tcp::socket bridge_sock)
        : hop_sock_(std::move(hop_sock)),
          hop_session_(hop_session),
          tunnel_channel_(tunnel_channel),
          bridge_sock_(std::move(bridge_sock)) {}

    void Start() { Pump(); }

    void CloseSync() override {
        if (closed_) return;
        closed_ = true;
        if (tunnel_channel_ != nullptr) {
            (void)libssh2_channel_send_eof(tunnel_channel_);
            (void)libssh2_channel_close(tunnel_channel_);
            libssh2_channel_free(tunnel_channel_);
            tunnel_channel_ = nullptr;
        }
        if (hop_session_ != nullptr) {
            (void)libssh2_session_disconnect(hop_session_, "Tunnel closed");
            libssh2_session_free(hop_session_);
            hop_session_ = nullptr;
        }
        asio::error_code ec;
        if (bridge_sock_.is_open()) {
            bridge_sock_.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
            bridge_sock_.close(ec);
        }
        if (hop_sock_.is_open()) {
            hop_sock_.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
            hop_sock_.close(ec);
        }
    }

private:
    void Pump() {
        if (closed_ || hop_session_ == nullptr || tunnel_channel_ == nullptr) return;

        int hop_dirs = 0;
        bool progress = true;
        while (progress && !closed_) {
            progress = false;

            if (!to_remote_.empty()) {
                const auto rc = libssh2_channel_write(
                    tunnel_channel_, to_remote_.data() + to_remote_off_, to_remote_.size() - to_remote_off_);
                if (rc > 0) {
                    to_remote_off_ += static_cast<std::size_t>(rc);
                    if (to_remote_off_ >= to_remote_.size()) {
                        to_remote_.clear();
                        to_remote_off_ = 0;
                    }
                    progress = true;
                } else if (rc == LIBSSH2_ERROR_EAGAIN) {
                    hop_dirs |= libssh2_session_block_directions(hop_session_);
                } else {
                    CloseSync();
                    return;
                }
            } else if (bridge_eof_ && !remote_eof_sent_) {
                const int rc = libssh2_channel_send_eof(tunnel_channel_);
                if (rc == 0) {
                    remote_eof_sent_ = true;
                } else if (rc == LIBSSH2_ERROR_EAGAIN) {
                    hop_dirs |= libssh2_session_block_directions(hop_session_);
                } else {
                    CloseSync();
                    return;
                }
            } else if (!bridge_eof_ && bridge_sock_.is_open()) {
                std::array<char, 16384> tmp{};
                asio::error_code ec;
                const std::size_t n = bridge_sock_.read_some(asio::buffer(tmp), ec);
                if (n > 0) {
                    to_remote_.assign(tmp.data(), n);
                    to_remote_off_ = 0;
                    progress = true;
                } else if (ec == asio::error::eof) {
                    bridge_eof_ = true;
                    progress = true;
                } else if (ec && ec != asio::error::would_block && ec != asio::error::try_again) {
                    CloseSync();
                    return;
                }
            }

            if (!to_local_.empty()) {
                asio::error_code ec;
                const std::size_t n = bridge_sock_.write_some(
                    asio::buffer(to_local_.data() + to_local_off_, to_local_.size() - to_local_off_), ec);
                if (n > 0) {
                    to_local_off_ += n;
                    if (to_local_off_ >= to_local_.size()) {
                        to_local_.clear();
                        to_local_off_ = 0;
                    }
                    progress = true;
                } else if (ec && ec != asio::error::would_block && ec != asio::error::try_again) {
                    CloseSync();
                    return;
                }
            } else if (chan_eof_ && !local_eof_sent_) {
                asio::error_code ec;
                bridge_sock_.shutdown(asio::ip::tcp::socket::shutdown_send, ec);
                local_eof_sent_ = true;
            } else if (!chan_eof_) {
                std::array<char, 16384> tmp{};
                const auto rc = libssh2_channel_read(tunnel_channel_, tmp.data(), tmp.size());
                if (rc > 0) {
                    to_local_.assign(tmp.data(), static_cast<std::size_t>(rc));
                    to_local_off_ = 0;
                    progress = true;
                } else if (rc == LIBSSH2_ERROR_EAGAIN) {
                    hop_dirs |= libssh2_session_block_directions(hop_session_);
                } else {
                    if (libssh2_channel_eof(tunnel_channel_) != 0 || rc == 0) {
                        chan_eof_ = true;
                        progress = true;
                    } else {
                        CloseSync();
                        return;
                    }
                }
            }
        }

        if (bridge_eof_ && chan_eof_ && to_remote_.empty() && to_local_.empty()) {
            CloseSync();
            return;
        }
        ArmWaits(hop_dirs);
    }

    void ArmWaits(int extra_hop_dirs) {
        if (closed_ || hop_session_ == nullptr) return;
        auto self = shared_from_this();

        if (!bridge_wait_read_ && to_remote_.empty() && !bridge_eof_ && bridge_sock_.is_open()) {
            bridge_wait_read_ = true;
            bridge_sock_.async_wait(asio::ip::tcp::socket::wait_read, [self](asio::error_code ec) {
                self->bridge_wait_read_ = false;
                if (self->closed_ || ec == asio::error::operation_aborted) return;
                self->Pump();
            });
        }
        if (!bridge_wait_write_ && !to_local_.empty() && bridge_sock_.is_open()) {
            bridge_wait_write_ = true;
            bridge_sock_.async_wait(asio::ip::tcp::socket::wait_write, [self](asio::error_code ec) {
                self->bridge_wait_write_ = false;
                if (self->closed_ || ec == asio::error::operation_aborted) return;
                self->Pump();
            });
        }

        const int dirs = extra_hop_dirs | libssh2_session_block_directions(hop_session_);
        const bool want_hop_read = (dirs & LIBSSH2_SESSION_BLOCK_INBOUND) != 0 || (!chan_eof_ && to_local_.empty());
        const bool want_hop_write = (dirs & LIBSSH2_SESSION_BLOCK_OUTBOUND) != 0;

        if (!hop_wait_read_ && want_hop_read && hop_sock_.is_open()) {
            hop_wait_read_ = true;
            hop_sock_.async_wait(asio::ip::tcp::socket::wait_read, [self](asio::error_code ec) {
                self->hop_wait_read_ = false;
                if (self->closed_ || ec == asio::error::operation_aborted) return;
                self->Pump();
            });
        }
        if (!hop_wait_write_ && want_hop_write && hop_sock_.is_open()) {
            hop_wait_write_ = true;
            hop_sock_.async_wait(asio::ip::tcp::socket::wait_write, [self](asio::error_code ec) {
                self->hop_wait_write_ = false;
                if (self->closed_ || ec == asio::error::operation_aborted) return;
                self->Pump();
            });
        }
    }

    asio::ip::tcp::socket hop_sock_;
    LIBSSH2_SESSION* hop_session_ = nullptr;
    LIBSSH2_CHANNEL* tunnel_channel_ = nullptr;
    asio::ip::tcp::socket bridge_sock_;

    std::string to_remote_;
    std::size_t to_remote_off_ = 0;
    std::string to_local_;
    std::size_t to_local_off_ = 0;

    bool bridge_eof_ = false;
    bool chan_eof_ = false;
    bool remote_eof_sent_ = false;
    bool local_eof_sent_ = false;
    bool closed_ = false;

    bool bridge_wait_read_ = false;
    bool bridge_wait_write_ = false;
    bool hop_wait_read_ = false;
    bool hop_wait_write_ = false;
};

} // namespace

asio::awaitable<std::string> OpenJumpTunnelChannel(
    std::shared_ptr<SshConnectionState> state,
    std::string next_host,
    std::uint16_t next_port) {
    LIBSSH2_SESSION* raw_session = Raw(state->session);
    LIBSSH2_CHANNEL* tunnel_ch = nullptr;
    while ((tunnel_ch = libssh2_channel_direct_tcpip_ex(
                raw_session, next_host.c_str(), static_cast<int>(next_port), "127.0.0.1", 0)) == nullptr) {
        if (libssh2_session_last_errno(raw_session) == LIBSSH2_ERROR_EAGAIN) {
            if (state->cancelled.load(std::memory_order_acquire)) {
                co_return "Jump tunnel timed out";
            }
            const auto wec = co_await WaitSessionIo(state->sock, state->session);
            if (wec) {
                co_return state->cancelled.load(std::memory_order_acquire)
                    ? "Jump tunnel timed out"
                    : ("Jump tunnel I/O error: " + wec.message());
            }
            continue;
        }
        co_return "Failed to open SSH jump tunnel to " + next_host + ":" + std::to_string(next_port) +
                  ": " + LastSessionError(state->session);
    }

    // 使用共享状态同步管理 acceptor、connect/accept 双方与有限超时，防止异常、半失败挂死与栈悬空
    struct BridgePair {
        asio::ip::tcp::acceptor acceptor;
        asio::ip::tcp::socket bridge_sock;
        asio::ip::tcp::socket next_sock;
        asio::steady_timer done_signal;
        asio::error_code connect_ec;
        asio::error_code accept_ec;
        bool connect_done = false;
        bool accept_done = false;
        bool timed_out = false;
        explicit BridgePair(asio::io_context& io)
            : acceptor(io), bridge_sock(io), next_sock(io), done_signal(io) {}

        void AbortBoth() {
            asio::error_code ignored;
            acceptor.close(ignored);
            if (next_sock.is_open()) next_sock.close(ignored);
            if (bridge_sock.is_open()) bridge_sock.close(ignored);
            done_signal.cancel();
        }

        void CheckDone() {
            if (connect_ec || accept_ec) {
                AbortBoth();
                return;
            }
            if (connect_done && accept_done) {
                done_signal.cancel();
            }
        }
    };

    auto pair = std::make_shared<BridgePair>(state->io);
    asio::error_code ec;
    const asio::ip::tcp::endpoint bind_ep(asio::ip::address_v4::loopback(), 0);
    pair->acceptor.open(bind_ep.protocol(), ec);
    if (!ec) pair->acceptor.bind(bind_ep, ec);
    if (!ec) pair->acceptor.listen(1, ec);
    const asio::ip::tcp::endpoint ep = ec ? asio::ip::tcp::endpoint{} : pair->acceptor.local_endpoint(ec);
    if (ec) {
        (void)libssh2_channel_close(tunnel_ch);
        libssh2_channel_free(tunnel_ch);
        co_return "Failed to bind loopback jump bridge: " + ec.message();
    }

    pair->done_signal.expires_after(std::chrono::seconds(5));
    pair->next_sock.async_connect(ep, [pair](asio::error_code c_ec) {
        pair->connect_ec = c_ec;
        pair->connect_done = true;
        pair->CheckDone();
    });
    pair->acceptor.async_accept(pair->bridge_sock, [pair](asio::error_code a_ec) {
        pair->accept_ec = a_ec;
        pair->accept_done = true;
        pair->CheckDone();
    });

    asio::error_code wait_ec;
    co_await pair->done_signal.async_wait(asio::redirect_error(asio::use_awaitable, wait_ec));
    if (!wait_ec && (!pair->connect_done || !pair->accept_done)) {
        pair->timed_out = true;
        pair->AbortBoth();
    } else {
        asio::error_code close_ec;
        pair->acceptor.close(close_ec);
    }

    if (pair->timed_out || !pair->connect_done || !pair->accept_done || pair->accept_ec || pair->connect_ec) {
        (void)libssh2_channel_close(tunnel_ch);
        libssh2_channel_free(tunnel_ch);
        co_return pair->timed_out ? "Loopback jump bridge timed out" : "Loopback jump bridge failed";
    }

    // 校验对端端口与本端发起连接的 socket 一致，防止同机其他进程抢占回环连接
    asio::error_code ep_ec1;
    asio::error_code ep_ec2;
    const auto accepted_peer = pair->bridge_sock.remote_endpoint(ep_ec1);
    const auto initiated_local = pair->next_sock.local_endpoint(ep_ec2);
    if (ep_ec1 || ep_ec2 || accepted_peer != initiated_local) {
        (void)libssh2_channel_close(tunnel_ch);
        libssh2_channel_free(tunnel_ch);
        co_return "Loopback jump bridge peer mismatch";
    }

    asio::error_code nb_ec1;
    asio::error_code nb_ec2;
    pair->bridge_sock.non_blocking(true, nb_ec1);
    pair->next_sock.non_blocking(true, nb_ec2);
    if (nb_ec1 || nb_ec2) {
        (void)libssh2_channel_close(tunnel_ch);
        libssh2_channel_free(tunnel_ch);
        co_return "Failed to configure non-blocking jump bridge";
    }

    asio::ip::tcp::socket old_hop_sock = std::move(state->sock);
    state->sock = std::move(pair->next_sock);
    state->session = nullptr;

    auto tunnel = std::make_shared<DirectTcpipTunnel>(
        std::move(old_hop_sock), raw_session, tunnel_ch, std::move(pair->bridge_sock));
    state->jump_tunnels.push_back(tunnel);
    tunnel->Start();
    co_return std::string();
}

} // namespace paniterm::ssh::detail
