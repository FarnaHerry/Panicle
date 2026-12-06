module;

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <csignal>
#include <cstdio>
#include <cstdlib>

module paniterm.cli;

import std;
import huxerui;
import paniterm.ssh;

namespace paniterm::cli {

namespace {

std::atomic<bool> g_stop_signal{false};

void OnSignal(int) {
    g_stop_signal.store(true, std::memory_order_release);
}

std::optional<std::uint16_t> ParseU16Strict(std::string_view text) {
    if (text.empty()) return std::nullopt;
    unsigned long val = 0;
    for (char ch : text) {
        if (ch < '0' || ch > '9') return std::nullopt;
        val = val * 10 + static_cast<unsigned long>(ch - '0');
        if (val > 65535) return std::nullopt;
    }
    return static_cast<std::uint16_t>(val);
}

std::optional<std::uint32_t> ParseU32Strict(std::string_view text) {
    if (text.empty()) return std::nullopt;
    std::uint64_t val = 0;
    for (char ch : text) {
        if (ch < '0' || ch > '9') return std::nullopt;
        val = val * 10 + static_cast<std::uint64_t>(ch - '0');
        if (val > 0xFFFFFFFFULL) return std::nullopt;
    }
    return static_cast<std::uint32_t>(val);
}

bool SplitHostAndPort(std::string_view input, std::string& host_out, std::uint16_t& port_out) {
    if (input.empty()) return false;
    if (input.front() == '[') {
        const auto close = input.find(']');
        if (close == std::string_view::npos) return false;
        host_out.assign(input.substr(1, close - 1));
        if (close + 1 == input.size()) return true;
        if (input[close + 1] != ':') return false;
        const auto p = ParseU16Strict(input.substr(close + 2));
        if (!p || *p == 0) return false;
        port_out = *p;
        return true;
    }
    const auto colon = input.rfind(':');
    if (colon != std::string_view::npos && input.find(':') == colon) {
        const auto p = ParseU16Strict(input.substr(colon + 1));
        if (!p || *p == 0) return false;
        host_out.assign(input.substr(0, colon));
        port_out = *p;
        return !host_out.empty();
    }
    host_out.assign(input);
    return !host_out.empty();
}

int HexNibble(char ch) noexcept {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
    if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
    return -1;
}

class HeadlessCliRuntime final : public huxerui::Runtime {
public:
    HeadlessCliRuntime()
        : huxerui::Runtime([this](std::function<void()> cb) {
              {
                  std::lock_guard lock(mutex_);
                  callbacks_.push_back(std::move(cb));
              }
              cv_.notify_all();
          }) {}

    void Wakeup() { cv_.notify_all(); }

    void OnRuntimeStopped() override {}

    int RunTask(std::function<huxerui::Task<int>(const huxerui::TaskScope&)> fn) {
        std::atomic<bool> finished{false};
        int result = 1;
        const huxerui::Application app{
            []() -> huxerui::View { return huxerui::Spacer(); },
            {
                .application_hooks = {
                    [&](huxerui::ApplicationContext&) {
                        const huxerui::TaskScope scope = huxerui::UseApplicationTaskScope();
                        scope.Launch([&, scope]() -> huxerui::Task<void> {
                            result = co_await fn(scope);
                            finished.store(true, std::memory_order_release);
                            Wakeup();
                        });
                    },
                },
            },
        };

        InitializeApplication(app);
        while (!finished.load(std::memory_order_acquire)) {
            std::function<void()> cb;
            {
                std::unique_lock lock(mutex_);
                cv_.wait(lock, [this, &finished] {
                    return !callbacks_.empty() || finished.load(std::memory_order_acquire);
                });
                if (callbacks_.empty()) continue;
                cb = std::move(callbacks_.front());
                callbacks_.pop_front();
            }
            if (cb) cb();
        }
        RequestShutdown();
        Retire();
        return result;
    }

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> callbacks_;
};

} // namespace

CliIo DefaultCliIo() {
    return {
        .write_out = [](std::string_view text) {
            std::fwrite(text.data(), 1, text.size(), stdout);
            std::fflush(stdout);
        },
        .write_err = [](std::string_view text) {
            std::fwrite(text.data(), 1, text.size(), stderr);
            std::fflush(stderr);
        },
    };
}

void AttachConsoleOnWindowsIfNeeded() {
#ifdef _WIN32
    const HANDLE h_out = ::GetStdHandle(STD_OUTPUT_HANDLE);
    if (h_out == nullptr || h_out == INVALID_HANDLE_VALUE || ::GetFileType(h_out) == FILE_TYPE_UNKNOWN) {
        if (::AttachConsole(ATTACH_PARENT_PROCESS)) {
            FILE* dummy = nullptr;
            (void)freopen_s(&dummy, "CONOUT$", "w", stdout);
            (void)freopen_s(&dummy, "CONOUT$", "w", stderr);
            (void)freopen_s(&dummy, "CONIN$", "r", stdin);
        }
    }
#endif
}

std::optional<std::string> ReadEnvVar(std::string_view name) {
    if (name.empty()) return std::nullopt;
    const std::string key(name);
    if (const char* val = std::getenv(key.c_str())) {
        return std::string(val);
    }
    return std::nullopt;
}

bool StopSignalRequested() noexcept {
    return g_stop_signal.load(std::memory_order_acquire);
}

void InstallSignalHandlers() {
    g_stop_signal.store(false, std::memory_order_release);
    (void)std::signal(SIGINT, OnSignal);
    (void)std::signal(SIGTERM, OnSignal);
}

ParsedTarget ParseTargetSpec(std::string_view raw) {
    ParsedTarget out{.raw = std::string(raw)};
    auto parse_authority = [&](std::string_view body, TargetScheme scheme, std::uint16_t default_port) {
        out.scheme = scheme;
        out.port = default_port;
        if (const auto slash = body.find('/'); slash != std::string_view::npos) {
            body = body.substr(0, slash);
        }
        if (const auto at = body.rfind('@'); at != std::string_view::npos) {
            out.user.assign(body.substr(0, at));
            body = body.substr(at + 1);
        }
        (void)SplitHostAndPort(body, out.host, out.port);
        return out;
    };

    if (raw.starts_with("ssh://")) return parse_authority(raw.substr(6), TargetScheme::Ssh, 22);
    if (raw.starts_with("tcp://")) return parse_authority(raw.substr(6), TargetScheme::RawTcp, 0);
    if (raw.starts_with("telnet://")) return parse_authority(raw.substr(9), TargetScheme::Telnet, 23);
    if (raw.starts_with("tls://")) return parse_authority(raw.substr(6), TargetScheme::TlsTcp, 443);
    if (raw.starts_with("unix://")) {
        out.scheme = TargetScheme::UnixSocket;
        out.path.assign(raw.substr(7));
        return out;
    }
    if (raw.starts_with("serial://")) {
        out.scheme = TargetScheme::Serial;
        std::string_view body = raw.substr(9);
        if (const auto q = body.find('?'); q != std::string_view::npos) {
            out.path.assign(body.substr(0, q));
            std::string_view query = body.substr(q + 1);
            while (!query.empty()) {
                const auto amp = query.find('&');
                const auto kv = amp == std::string_view::npos ? query : query.substr(0, amp);
                if (kv.starts_with("baud=")) {
                    if (const auto b = ParseU32Strict(kv.substr(5)); b && *b > 0) out.baud_rate = *b;
                }
                if (amp == std::string_view::npos) break;
                query = query.substr(amp + 1);
            }
        } else {
            out.path.assign(body);
        }
        return out;
    }

    if (const auto at = raw.rfind('@'); at != std::string_view::npos && at > 0) {
        out.user.assign(raw.substr(0, at));
        out.port = 22;
        if (SplitHostAndPort(raw.substr(at + 1), out.host, out.port)) {
            out.scheme = TargetScheme::Ssh;
            return out;
        }
        out.user.clear();
        out.port = 0;
    }
    return out;
}

ForwardParseResult ParseForwardSpec(std::string_view raw, paniterm::ssh::TunnelKind kind) {
    ForwardParseResult out{.kind = kind};
    if (raw.empty()) {
        out.error = "Forwarding specification cannot be empty";
        return out;
    }

    auto consume_token = [](std::string_view& rest, std::string& token_out, bool allow_bracket) -> bool {
        if (rest.empty()) return false;
        if (allow_bracket && rest.front() == '[') {
            const auto close = rest.find(']');
            if (close == std::string_view::npos) return false;
            token_out.assign(rest.substr(1, close - 1));
            rest = rest.substr(close + 1);
            if (!rest.empty()) {
                if (rest.front() != ':') return false;
                rest.remove_prefix(1);
            }
            return !token_out.empty();
        }
        const auto colon = rest.find(':');
        if (colon == std::string_view::npos) {
            token_out.assign(rest);
            rest = {};
            return !token_out.empty();
        }
        token_out.assign(rest.substr(0, colon));
        rest = rest.substr(colon + 1);
        return true;
    };

    std::vector<std::string> parts;
    std::string_view rest = raw;
    while (!rest.empty()) {
        std::string tok;
        if (!consume_token(rest, tok, true)) {
            out.error = "Malformed forwarding specification: " + std::string(raw);
            return out;
        }
        parts.push_back(std::move(tok));
    }

    if (kind == paniterm::ssh::TunnelKind::DynamicSocks5) {
        if (parts.size() == 1) {
            const auto p = ParseU16Strict(parts[0]);
            if (!p) { out.error = "Invalid SOCKS5 listen port"; return out; }
            out.listen_port = *p;
            out.ok = true;
            return out;
        }
        if (parts.size() == 2) {
            const auto p = ParseU16Strict(parts[1]);
            if (!p || parts[0].empty()) { out.error = "Invalid SOCKS5 bind host or port"; return out; }
            out.listen_host = parts[0];
            out.listen_port = *p;
            out.ok = true;
            return out;
        }
        out.error = "Expected [bind_host:]port for -D";
        return out;
    }

    // LocalForward: port:target_host:target_port OR bind_host:port:target_host:target_port
    if (parts.size() == 3) {
        const auto lp = ParseU16Strict(parts[0]);
        const auto tp = ParseU16Strict(parts[2]);
        if (!lp || !tp || *tp == 0 || parts[1].empty()) {
            out.error = "Invalid local forward specification";
            return out;
        }
        out.listen_port = *lp;
        out.target_host = parts[1];
        out.target_port = *tp;
        out.ok = true;
        return out;
    }
    if (parts.size() == 4) {
        const auto lp = ParseU16Strict(parts[1]);
        const auto tp = ParseU16Strict(parts[3]);
        if (!lp || !tp || *tp == 0 || parts[0].empty() || parts[2].empty()) {
            out.error = "Invalid local forward specification";
            return out;
        }
        out.listen_host = parts[0];
        out.listen_port = *lp;
        out.target_host = parts[2];
        out.target_port = *tp;
        out.ok = true;
        return out;
    }
    out.error = "Expected [bind_host:]listen_port:target_host:target_port for -L";
    return out;
}

std::optional<std::vector<std::byte>> DecodePayloadBytes(std::string_view payload, bool hex_mode) {
    if (!hex_mode) {
        std::vector<std::byte> out;
        out.reserve(payload.size());
        for (char c : payload) out.push_back(static_cast<std::byte>(c));
        return out;
    }
    std::vector<std::byte> out;
    std::string compact;
    compact.reserve(payload.size());
    for (char c : payload) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ':') continue;
        compact.push_back(c);
    }
    if (compact.size() % 2 != 0) return std::nullopt;
    for (std::size_t i = 0; i < compact.size(); i += 2) {
        const int hi = HexNibble(compact[i]);
        const int lo = HexNibble(compact[i + 1]);
        if (hi < 0 || lo < 0) return std::nullopt;
        out.push_back(static_cast<std::byte>((hi << 4) | lo));
    }
    return out;
}

std::string EncodeHexLower(std::span<const std::byte> data) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(data.size() * 2);
    for (const std::byte b : data) {
        const auto v = static_cast<unsigned int>(b);
        out.push_back(kHex[(v >> 4U) & 0x0FU]);
        out.push_back(kHex[v & 0x0FU]);
    }
    return out;
}

int RunCliTaskSync(std::function<huxerui::Task<int>(const huxerui::TaskScope&)> fn) {
    HeadlessCliRuntime rt;
    return rt.RunTask(std::move(fn));
}

} // namespace paniterm::cli
