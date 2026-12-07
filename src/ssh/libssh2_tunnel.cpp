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
import huxerui;
import huxerui.terminal;
import paniterm.ssh;

namespace paniterm::ssh::detail {

namespace ht = huxerui::terminal;

namespace {

inline LIBSSH2_SESSION* Raw(OpaqueSession* s) noexcept {
    return reinterpret_cast<LIBSSH2_SESSION*>(s);
}

class ForwardBridge final
    : public ActiveTunnelChannel,
      public std::enable_shared_from_this<ForwardBridge> {
public:
    ForwardBridge(
        std::weak_ptr<SshConnectionState> state,
        LIBSSH2_CHANNEL* channel,
        asio::ip::tcp::socket local_sock,
        std::string initial_to_local,
        std::string initial_to_remote,
        std::function<void()> on_closed)
        : state_(std::move(state)),
          channel_(channel),
          local_sock_(std::move(local_sock)),
          to_local_(std::move(initial_to_local)),
          to_remote_(std::move(initial_to_remote)),
          on_closed_(std::move(on_closed)) {}

    bool WantsSessionRead() const noexcept override {
        return !closed_ && !chan_eof_ && to_local_.empty();
    }

    bool IsClosed() const noexcept override {
        return closed_;
    }

    int Pump() override {
        if (closed_ || channel_ == nullptr) return 0;
        const auto state = state_.lock();
        if (!state || state->session_closed || state->session == nullptr) {
            CloseSync();
            return 0;
        }
        LIBSSH2_SESSION* raw_session = Raw(state->session);
        int block_dirs = 0;

        bool progress = true;
        while (progress && !closed_) {
            progress = false;

            if (!to_remote_.empty()) {
                const auto rc = libssh2_channel_write(
                    channel_, to_remote_.data() + to_remote_off_, to_remote_.size() - to_remote_off_);
                if (rc > 0) {
                    to_remote_off_ += static_cast<std::size_t>(rc);
                    if (to_remote_off_ >= to_remote_.size()) {
                        to_remote_.clear();
                        to_remote_off_ = 0;
                    }
                    progress = true;
                } else if (rc == LIBSSH2_ERROR_EAGAIN) {
                    block_dirs |= libssh2_session_block_directions(raw_session);
                } else {
                    CloseSync();
                    return 0;
                }
            } else if (local_eof_ && !remote_eof_sent_) {
                const int rc = libssh2_channel_send_eof(channel_);
                if (rc == 0) {
                    remote_eof_sent_ = true;
                } else if (rc == LIBSSH2_ERROR_EAGAIN) {
                    block_dirs |= libssh2_session_block_directions(raw_session);
                } else {
                    CloseSync();
                    return 0;
                }
            } else if (!local_eof_ && local_sock_.is_open()) {
                std::array<char, 16384> tmp{};
                asio::error_code ec;
                const std::size_t n = local_sock_.read_some(asio::buffer(tmp), ec);
                if (n > 0) {
                    to_remote_.assign(tmp.data(), n);
                    to_remote_off_ = 0;
                    progress = true;
                } else if (ec == asio::error::eof) {
                    local_eof_ = true;
                    progress = true;
                } else if (ec && ec != asio::error::would_block && ec != asio::error::try_again) {
                    CloseSync();
                    return 0;
                }
            }

            if (!to_local_.empty()) {
                asio::error_code ec;
                const std::size_t n = local_sock_.write_some(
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
                    return 0;
                }
            } else if (chan_eof_ && !local_eof_sent_) {
                asio::error_code ec;
                local_sock_.shutdown(asio::ip::tcp::socket::shutdown_send, ec);
                local_eof_sent_ = true;
            } else if (!chan_eof_) {
                std::array<char, 16384> tmp{};
                const auto rc = libssh2_channel_read(channel_, tmp.data(), tmp.size());
                if (rc > 0) {
                    to_local_.assign(tmp.data(), static_cast<std::size_t>(rc));
                    to_local_off_ = 0;
                    progress = true;
                } else if (rc == LIBSSH2_ERROR_EAGAIN) {
                    block_dirs |= libssh2_session_block_directions(raw_session);
                } else {
                    if (libssh2_channel_eof(channel_) != 0 || rc == 0) {
                        chan_eof_ = true;
                        progress = true;
                    } else {
                        CloseSync();
                        return 0;
                    }
                }
            }
        }

        if (local_eof_ && chan_eof_ && to_remote_.empty() && to_local_.empty()) {
            CloseSync();
            return 0;
        }
        ArmLocalWaits();
        return block_dirs;
    }

    void CloseSync() override {
        if (closed_) return;
        closed_ = true;
        if (channel_ != nullptr) {
            (void)libssh2_channel_send_eof(channel_);
            (void)libssh2_channel_close(channel_);
            libssh2_channel_free(channel_);
            channel_ = nullptr;
        }
        asio::error_code ec;
        if (local_sock_.is_open()) {
            local_sock_.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
            local_sock_.close(ec);
        }
        if (on_closed_) {
            auto cb = std::move(on_closed_);
            cb();
        }
    }

private:
    void ArmLocalWaits() {
        if (closed_ || !local_sock_.is_open()) return;
        auto self = shared_from_this();
        if (!wait_local_read_ && to_remote_.empty() && !local_eof_) {
            wait_local_read_ = true;
            local_sock_.async_wait(asio::ip::tcp::socket::wait_read, [self](asio::error_code ec) {
                self->wait_local_read_ = false;
                if (self->closed_ || ec == asio::error::operation_aborted) return;
                if (const auto state = self->state_.lock();
                    state && !state->session_closed.load(std::memory_order_acquire)) {
                    const int dirs = self->Pump();
                    if (self->closed_) {
                        std::erase_if(state->forward_channels, [](const auto& ch) { return !ch || ch->IsClosed(); });
                        state->MaybeCloseSessionIfIdle();
                    } else {
                        state->ArmSocketWaits(dirs);
                    }
                }
            });
        }
        if (!wait_local_write_ && !to_local_.empty()) {
            wait_local_write_ = true;
            local_sock_.async_wait(asio::ip::tcp::socket::wait_write, [self](asio::error_code ec) {
                self->wait_local_write_ = false;
                if (self->closed_ || ec == asio::error::operation_aborted) return;
                if (const auto state = self->state_.lock();
                    state && !state->session_closed.load(std::memory_order_acquire)) {
                    const int dirs = self->Pump();
                    if (self->closed_) {
                        std::erase_if(state->forward_channels, [](const auto& ch) { return !ch || ch->IsClosed(); });
                        state->MaybeCloseSessionIfIdle();
                    } else {
                        state->ArmSocketWaits(dirs);
                    }
                }
            });
        }
    }

    std::weak_ptr<SshConnectionState> state_;
    LIBSSH2_CHANNEL* channel_ = nullptr;
    asio::ip::tcp::socket local_sock_;
    std::string to_local_;
    std::size_t to_local_off_ = 0;
    std::string to_remote_;
    std::size_t to_remote_off_ = 0;
    std::function<void()> on_closed_;

    bool local_eof_ = false;
    bool chan_eof_ = false;
    bool remote_eof_sent_ = false;
    bool local_eof_sent_ = false;
    bool closed_ = false;
    bool wait_local_read_ = false;
    bool wait_local_write_ = false;
};

struct TunnelRegistry;

struct TunnelListenerEntry : public std::enable_shared_from_this<TunnelListenerEntry> {
    SshTunnelRule rule;
    asio::ip::tcp::acceptor acceptor;
    std::uint16_t bound_port = 0;
    std::size_t active_connections = 0;
    std::string last_error;
    bool closed = false;
    std::vector<std::weak_ptr<ForwardBridge>> channels;
    std::vector<std::weak_ptr<asio::ip::tcp::socket>> pending_handshakes;
    std::weak_ptr<SshConnectionState> state_weak;
    std::weak_ptr<TunnelRegistry> registry_weak;

    TunnelListenerEntry(SshTunnelRule r, asio::ip::tcp::acceptor acc, std::uint16_t port)
        : rule(std::move(r)), acceptor(std::move(acc)), bound_port(port) {}

    ActiveTunnelInfo Snapshot() const {
        return {
            .id = rule.id,
            .kind = rule.kind,
            .listen_host = rule.listen_host,
            .bound_port = bound_port,
            .target_host = rule.target_host,
            .target_port = rule.target_port,
            .active_connections = active_connections,
            .last_error = last_error,
        };
    }

    void CloseAll() {
        if (closed) return;
        closed = true;
        asio::error_code ec;
        if (acceptor.is_open()) acceptor.close(ec);
        for (const auto& wk : pending_handshakes) {
            if (const auto s = wk.lock(); s && s->is_open()) {
                s->close(ec);
            }
        }
        pending_handshakes.clear();
        for (const auto& wk : channels) {
            if (const auto ch = wk.lock()) ch->CloseSync();
        }
        channels.clear();
        active_connections = 0;
    }
};

struct TunnelRegistry : public std::enable_shared_from_this<TunnelRegistry> {
    explicit TunnelRegistry(std::shared_ptr<SshConnectionState> state)
        : state(std::move(state)) {}

    struct PendingResolve {
        std::shared_ptr<asio::ip::tcp::resolver> resolver;
        std::function<void()> fail_closed;
    };

    std::shared_ptr<SshConnectionState> state;
    mutable std::mutex snapshot_mutex;
    std::vector<ActiveTunnelInfo> snapshot;
    std::vector<std::shared_ptr<TunnelListenerEntry>> listeners;
    std::vector<PendingResolve> pending_resolves;
    std::atomic<bool> closed{false};

    void RefreshSnapshotOnWorker() {
        std::vector<ActiveTunnelInfo> next;
        next.reserve(listeners.size());
        for (const auto& entry : listeners) {
            if (entry && !entry->closed) next.push_back(entry->Snapshot());
        }
        if (state) state->active_tunnel_listeners = next.size();
        std::lock_guard lock(snapshot_mutex);
        snapshot = std::move(next);
    }

    void EnqueueForwardOpen(
        const std::shared_ptr<TunnelListenerEntry>& entry,
        std::shared_ptr<asio::ip::tcp::socket> sock_ptr,
        std::string target_host,
        std::uint16_t target_port,
        std::string initial_to_local,
        std::string initial_to_remote,
        bool send_socks_error_on_fail) {
        if (!state || state->session_closed.load(std::memory_order_acquire) || entry->closed) return;
        auto reg = shared_from_this();
        std::weak_ptr<TunnelListenerEntry> entry_weak = entry;

        QueuedTunnelOpenTask task;
        task.cancel = [sock_ptr]() {
            if (sock_ptr && sock_ptr->is_open()) {
                asio::error_code ignored;
                sock_ptr->close(ignored);
            }
        };
        task.run =
            [state = state, reg, entry_weak, sock_ptr,
             target_host = std::move(target_host), target_port,
             initial_to_local = std::move(initial_to_local),
             initial_to_remote = std::move(initial_to_remote),
             send_socks_error_on_fail]() mutable -> bool {
                const auto entry = entry_weak.lock();
                if (!entry || entry->closed ||
                    state->session_closed.load(std::memory_order_acquire) || state->session == nullptr) {
                    if (sock_ptr && sock_ptr->is_open()) {
                        asio::error_code ignored;
                        sock_ptr->close(ignored);
                    }
                    return true;
                }
                LIBSSH2_SESSION* raw_session = Raw(state->session);
                LIBSSH2_CHANNEL* ch = libssh2_channel_direct_tcpip_ex(
                    raw_session, target_host.c_str(), static_cast<int>(target_port), "127.0.0.1", 0);
                if (ch == nullptr) {
                    if (libssh2_session_last_errno(raw_session) == LIBSSH2_ERROR_EAGAIN) {
                        return false;
                    }
                    entry->last_error = "Forward open failed (" + target_host + ":" +
                                        std::to_string(target_port) + "): " + LastSessionError(state->session);
                    if (send_socks_error_on_fail && sock_ptr->is_open()) {
                        // 异步发送 SOCKS5 错误包，避免在共享 SSH worker 上阻塞
                        auto err_pkt = std::make_shared<std::array<std::byte, 10>>(EncodeSocks5Reply(0x05));
                        asio::async_write(
                            *sock_ptr,
                            asio::buffer(*err_pkt),
                            [sock_ptr, err_pkt](const asio::error_code&, std::size_t) {
                                asio::error_code ignored;
                                sock_ptr->close(ignored);
                            });
                    } else if (sock_ptr->is_open()) {
                        asio::error_code ignored;
                        sock_ptr->close(ignored);
                    }
                    reg->RefreshSnapshotOnWorker();
                    return true;
                }

                asio::error_code ec;
                sock_ptr->non_blocking(true, ec);
                ++entry->active_connections;
                auto on_closed = [reg, entry_weak] {
                    if (const auto e = entry_weak.lock(); e && e->active_connections > 0) {
                        --e->active_connections;
                    }
                    reg->RefreshSnapshotOnWorker();
                };
                auto bridge = std::make_shared<ForwardBridge>(
                    state, ch, std::move(*sock_ptr),
                    std::move(initial_to_local), std::move(initial_to_remote), std::move(on_closed));
                std::erase_if(entry->channels, [](const std::weak_ptr<ForwardBridge>& w) { return w.expired(); });
                entry->channels.push_back(bridge);
                state->forward_channels.push_back(bridge);
                reg->RefreshSnapshotOnWorker();
                (void)bridge->Pump();
                return true;
            };
        state->tunnel_open_tasks.push_back(std::move(task));
        state->Pump();
    }

    asio::awaitable<void> HandleSocks5Client(
        std::shared_ptr<TunnelListenerEntry> entry,
        std::shared_ptr<asio::ip::tcp::socket> sock_ptr) {
        std::erase_if(entry->pending_handshakes,
                      [](const std::weak_ptr<asio::ip::tcp::socket>& w) { return w.expired(); });
        entry->pending_handshakes.push_back(sock_ptr);

        asio::steady_timer hs_timer(state->io);
        auto hs_active = std::make_shared<bool>(true);
        auto cancel_hs_timer = [&hs_timer, &hs_active]() {
            *hs_active = false;
            hs_timer.cancel();
        };
        hs_timer.expires_after(std::chrono::seconds(10));
        hs_timer.async_wait([sock_ptr, hs_active](const asio::error_code& tec) {
            if (*hs_active && !tec && sock_ptr && sock_ptr->is_open()) {
                asio::error_code ignored;
                sock_ptr->close(ignored);
            }
        });

        std::vector<std::byte> rx;
        std::array<std::byte, 1024> chunk{};
        asio::error_code ec;

        Socks5GreetingResult greeting;
        while (true) {
            greeting = ParseSocks5Greeting(rx);
            if (greeting.complete) break;
            const std::size_t n = co_await sock_ptr->async_read_some(
                asio::buffer(chunk), asio::redirect_error(asio::use_awaitable, ec));
            if (ec || n == 0) {
                cancel_hs_timer();
                co_return;
            }
            rx.insert(rx.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(n));
            if (rx.size() > 512) {
                cancel_hs_timer();
                co_return;
            }
        }

        const auto sel = EncodeSocks5MethodSelection(greeting.accepted);
        co_await asio::async_write(*sock_ptr, asio::buffer(sel), asio::redirect_error(asio::use_awaitable, ec));
        if (ec || !greeting.accepted) {
            cancel_hs_timer();
            co_return;
        }
        rx.erase(rx.begin(), rx.begin() + static_cast<std::ptrdiff_t>(greeting.consumed));

        Socks5RequestResult req;
        while (true) {
            req = ParseSocks5ConnectRequest(rx);
            if (req.complete) break;
            const std::size_t n = co_await sock_ptr->async_read_some(
                asio::buffer(chunk), asio::redirect_error(asio::use_awaitable, ec));
            if (ec || n == 0) {
                cancel_hs_timer();
                co_return;
            }
            rx.insert(rx.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(n));
            if (rx.size() > 1024) {
                cancel_hs_timer();
                co_return;
            }
        }

        cancel_hs_timer();
        if (!req.ok) {
            const auto err_pkt = EncodeSocks5Reply(req.reply_code);
            co_await asio::async_write(*sock_ptr, asio::buffer(err_pkt), asio::redirect_error(asio::use_awaitable, ec));
            co_return;
        }
        rx.erase(rx.begin(), rx.begin() + static_cast<std::ptrdiff_t>(req.consumed));

        const auto ok_pkt = EncodeSocks5Reply(0x00);
        std::string init_local(reinterpret_cast<const char*>(ok_pkt.data()), ok_pkt.size());
        std::string init_remote(reinterpret_cast<const char*>(rx.data()), rx.size());
        EnqueueForwardOpen(
            entry, sock_ptr, std::move(req.dest_host), req.dest_port,
            std::move(init_local), std::move(init_remote), true);
    }

    void StartAcceptLoop(const std::shared_ptr<TunnelListenerEntry>& entry) {
        if (!entry || entry->closed || closed.load(std::memory_order_acquire) || !state ||
            state->session_closed.load(std::memory_order_acquire)) {
            return;
        }
        auto reg = shared_from_this();
        auto client = std::make_shared<asio::ip::tcp::socket>(state->io);
        entry->acceptor.async_accept(*client, [reg, entry, client](asio::error_code ec) {
            if (ec) {
                if (ec != asio::error::operation_aborted && !entry->closed) {
                    entry->last_error = ec.message();
                    reg->RefreshSnapshotOnWorker();
                }
                return;
            }
            if (entry->rule.kind == TunnelKind::LocalForward) {
                reg->EnqueueForwardOpen(
                    entry, client, entry->rule.target_host, entry->rule.target_port, {}, {}, false);
            } else {
                asio::co_spawn(
                    reg->state->io,
                    [reg, entry, client]() -> asio::awaitable<void> {
                        co_await reg->HandleSocks5Client(entry, client);
                    },
                    asio::detached);
            }
            reg->StartAcceptLoop(entry);
        });
    }

    void CloseAllOnWorker(bool allow_idle_close = true) {
        closed.store(true, std::memory_order_release);
        auto resolves = std::move(pending_resolves);
        pending_resolves.clear();
        for (auto& p : resolves) {
            if (p.resolver) p.resolver->cancel();
            if (p.fail_closed) p.fail_closed();
        }
        for (const auto& entry : listeners) {
            if (entry) entry->CloseAll();
        }
        listeners.clear();
        if (state) {
            std::erase_if(state->forward_channels, [](const auto& ch) { return !ch || ch->IsClosed(); });
            state->active_tunnel_listeners = 0;
            if (allow_idle_close) {
                state->MaybeCloseSessionIfIdle();
            }
        }
        std::lock_guard lock(snapshot_mutex);
        snapshot.clear();
    }
};

class Libssh2TunnelManager final : public SshTunnelManager {
public:
    explicit Libssh2TunnelManager(std::shared_ptr<SshConnectionState> state)
        : reg_(std::make_shared<TunnelRegistry>(std::move(state))) {
        std::weak_ptr<TunnelRegistry> weak_reg = reg_;
        const bool posted = reg_->state->PostToWorker([weak_reg] {
            if (const auto r = weak_reg.lock(); r && r->state) {
                if (r->state->session_closed.load(std::memory_order_acquire)) {
                    r->closed.store(true, std::memory_order_release);
                    return;
                }
                r->state->on_tunnels_shutdown = [weak_reg](bool allow_idle_close) {
                    if (const auto locked = weak_reg.lock()) {
                        locked->CloseAllOnWorker(allow_idle_close);
                    }
                };
            }
        });
        if (!posted) {
            reg_->closed.store(true, std::memory_order_release);
        }
    }

    ~Libssh2TunnelManager() override {
        if (reg_ && reg_->state) {
            std::weak_ptr<TunnelRegistry> weak_reg = reg_;
            (void)reg_->state->PostToWorker([weak_reg] {
                if (const auto r = weak_reg.lock()) r->CloseAllOnWorker(true);
            });
        }
    }

    huxerui::Task<ht::TerminalResult<ActiveTunnelInfo>> StartTunnelAsync(SshTunnelRule rule) override {
        if (rule.listen_host.empty()) rule.listen_host = "127.0.0.1";
        if (rule.id.empty()) rule.id = MakeTunnelRuleId();
        const auto valid = ValidateTunnelRule(rule, true);
        if (!valid.ok) {
            co_return ht::TerminalResult<ActiveTunnelInfo>::Failure({
                .code = ht::TerminalErrorCode::InvalidConfiguration,
                .message = valid.error,
            });
        }
        auto reg = reg_;
        co_return co_await huxerui::AwaitCallback<ht::TerminalResult<ActiveTunnelInfo>>(
            [reg, rule = std::move(rule)](
                huxerui::CallbackCompletion<ht::TerminalResult<ActiveTunnelInfo>> done) mutable {
                reg->state->PostToWorkerOrRunStopped(
                    [reg, rule = std::move(rule), done = std::move(done)](bool running) mutable {
                        if (!running || reg->closed.load(std::memory_order_acquire) ||
                            reg->state->session_closed.load(std::memory_order_acquire) ||
                            reg->state->session == nullptr) {
                            done.Complete(ht::TerminalResult<ActiveTunnelInfo>::Failure({
                                .code = ht::TerminalErrorCode::Closed,
                                .message = "SSH session is closed",
                            }));
                            return;
                        }
                        const auto existing = std::ranges::find_if(reg->listeners, [&](const auto& e) {
                            return e && !e->closed && e->rule.id == rule.id;
                        });
                        if (existing != reg->listeners.end()) {
                            done.Complete(ht::TerminalResult<ActiveTunnelInfo>::Success((*existing)->Snapshot()));
                            return;
                        }

                        auto resolver = std::make_shared<asio::ip::tcp::resolver>(reg->state->io);
                        auto shared_done =
                            std::make_shared<huxerui::CallbackCompletion<ht::TerminalResult<ActiveTunnelInfo>>>(
                                std::move(done));
                        auto settled = std::make_shared<bool>(false);
                        auto finish = [shared_done, settled](ht::TerminalResult<ActiveTunnelInfo> res) {
                            if (*settled) return;
                            *settled = true;
                            shared_done->Complete(std::move(res));
                        };
                        reg->pending_resolves.push_back(TunnelRegistry::PendingResolve{
                            .resolver = resolver,
                            .fail_closed = [finish] {
                                finish(ht::TerminalResult<ActiveTunnelInfo>::Failure({
                                    .code = ht::TerminalErrorCode::Closed,
                                    .message = "SSH session is closed",
                                }));
                            },
                        });
                        resolver->async_resolve(
                            rule.listen_host,
                            std::to_string(rule.listen_port),
                            [reg, resolver, rule = std::move(rule), finish](
                                const asio::error_code& ec,
                                const asio::ip::tcp::resolver::results_type& resolved) mutable {
                                std::erase_if(reg->pending_resolves, [&](const TunnelRegistry::PendingResolve& p) {
                                    return p.resolver == resolver;
                                });
                                if (reg->closed.load(std::memory_order_acquire) ||
                                    reg->state->session_closed.load(std::memory_order_acquire) ||
                                    reg->state->session == nullptr) {
                                    finish(ht::TerminalResult<ActiveTunnelInfo>::Failure({
                                        .code = ht::TerminalErrorCode::Closed,
                                        .message = "SSH session is closed",
                                    }));
                                    return;
                                }
                                // 并发启动同 ID 隧道时，在解析完成后二次去重
                                const auto dup = std::ranges::find_if(reg->listeners, [&](const auto& e) {
                                    return e && !e->closed && e->rule.id == rule.id;
                                });
                                if (dup != reg->listeners.end()) {
                                    finish(ht::TerminalResult<ActiveTunnelInfo>::Success((*dup)->Snapshot()));
                                    return;
                                }
                                if (ec || resolved.begin() == resolved.end()) {
                                    finish(ht::TerminalResult<ActiveTunnelInfo>::Failure({
                                        .code = ht::TerminalErrorCode::StartFailed,
                                        .message = "Resolve listen host failed: " +
                                                   (ec ? ec.message() : std::string("no endpoint")),
                                    }));
                                    return;
                                }
                                const asio::ip::tcp::endpoint bind_ep = resolved.begin()->endpoint();
                                asio::error_code bind_ec;
                                asio::ip::tcp::acceptor acceptor(reg->state->io);
                                acceptor.open(bind_ep.protocol(), bind_ec);
#ifndef _WIN32
                                if (!bind_ec) {
                                    acceptor.set_option(asio::ip::tcp::acceptor::reuse_address(true), bind_ec);
                                }
#endif
                                if (!bind_ec) acceptor.bind(bind_ep, bind_ec);
                                if (!bind_ec) acceptor.listen(asio::socket_base::max_listen_connections, bind_ec);
                                if (bind_ec) {
                                    finish(ht::TerminalResult<ActiveTunnelInfo>::Failure({
                                        .code = ht::TerminalErrorCode::StartFailed,
                                        .message = "Listen failed on " + rule.listen_host + ":" +
                                                   std::to_string(rule.listen_port) + ": " + bind_ec.message(),
                                    }));
                                    return;
                                }
                                const std::uint16_t bound = acceptor.local_endpoint(bind_ec).port();
                                auto entry = std::make_shared<TunnelListenerEntry>(
                                    std::move(rule), std::move(acceptor), bound);
                                entry->state_weak = reg->state;
                                entry->registry_weak = reg;
                                reg->listeners.push_back(entry);
                                reg->RefreshSnapshotOnWorker();
                                reg->StartAcceptLoop(entry);
                                finish(ht::TerminalResult<ActiveTunnelInfo>::Success(entry->Snapshot()));
                            });
                    });
                return std::function<void()>{};
            });
    }

    huxerui::Task<ht::TerminalResult<void>> StopTunnelAsync(std::string id) override {
        auto reg = reg_;
        co_return co_await huxerui::AwaitCallback<ht::TerminalResult<void>>(
            [reg, id = std::move(id)](huxerui::CallbackCompletion<ht::TerminalResult<void>> done) mutable {
                reg->state->PostToWorkerOrRunStopped([reg, id = std::move(id), done = std::move(done)](bool running) mutable {
                    if (running) {
                        for (auto& entry : reg->listeners) {
                            if (entry && entry->rule.id == id) entry->CloseAll();
                        }
                        std::erase_if(reg->listeners, [](const auto& e) { return !e || e->closed; });
                        if (reg->state) {
                            std::erase_if(reg->state->forward_channels,
                                          [](const auto& ch) { return !ch || ch->IsClosed(); });
                        }
                        reg->RefreshSnapshotOnWorker();
                        if (reg->state) reg->state->MaybeCloseSessionIfIdle();
                    }
                    done.Complete(ht::TerminalResult<void>::Success());
                });
                return std::function<void()>{};
            });
    }

    std::vector<ActiveTunnelInfo> ListActiveTunnels() const override {
        std::lock_guard lock(reg_->snapshot_mutex);
        return reg_->snapshot;
    }

    bool IsSessionAlive() const noexcept override {
        return reg_ && !reg_->closed.load(std::memory_order_acquire) &&
               reg_->state && !reg_->state->session_closed.load(std::memory_order_acquire);
    }

    huxerui::Task<ht::TerminalResult<void>> CloseAsync() override {
        auto reg = reg_;
        co_return co_await huxerui::AwaitCallback<ht::TerminalResult<void>>(
            [reg](huxerui::CallbackCompletion<ht::TerminalResult<void>> done) mutable {
                reg->state->PostToWorkerOrRunStopped([reg, done = std::move(done)](bool running) mutable {
                    if (running) {
                        reg->CloseAllOnWorker(true);
                    } else {
                        reg->closed.store(true, std::memory_order_release);
                        std::lock_guard lock(reg->snapshot_mutex);
                        reg->snapshot.clear();
                    }
                    done.Complete(ht::TerminalResult<void>::Success());
                });
                return std::function<void()>{};
            });
    }

private:
    std::shared_ptr<TunnelRegistry> reg_;
};

} // namespace

std::shared_ptr<SshTunnelManager> MakeLibssh2TunnelManager(std::shared_ptr<SshConnectionState> state) {
    return std::make_shared<Libssh2TunnelManager>(std::move(state));
}

} // namespace paniterm::ssh::detail
