module paniterm.ssh;

import std;
import asio;

namespace paniterm::ssh {

namespace {

constexpr std::uint8_t kSocksVersion5 = 0x05;
constexpr std::uint8_t kSocksAuthNone = 0x00;
constexpr std::uint8_t kSocksAuthNoAcceptable = 0xFF;
constexpr std::uint8_t kSocksCmdConnect = 0x01;
constexpr std::uint8_t kSocksAtypIpv4 = 0x01;
constexpr std::uint8_t kSocksAtypDomain = 0x03;
constexpr std::uint8_t kSocksAtypIpv6 = 0x04;

inline std::uint8_t U8(std::byte b) noexcept {
    return static_cast<std::uint8_t>(b);
}

std::atomic<std::uint64_t> g_next_tunnel_id{1};

} // namespace

std::string MakeTunnelRuleId() {
    const std::uint64_t seq = g_next_tunnel_id.fetch_add(1, std::memory_order_relaxed);
    return "tun_" + std::to_string(seq);
}

ValidationResult ValidateTunnelRule(const SshTunnelRule& rule, bool allow_ephemeral_listen_port) {
    if (rule.listen_host.empty()) {
        return {.ok = false, .error = "Listen host cannot be empty"};
    }
    if (!allow_ephemeral_listen_port && rule.listen_port == 0) {
        return {.ok = false, .error = "Listen port must be between 1 and 65535"};
    }
    if (rule.kind == TunnelKind::LocalForward) {
        if (rule.target_host.empty()) {
            return {.ok = false, .error = "Target host is required for local forward"};
        }
        if (rule.target_port == 0) {
            return {.ok = false, .error = "Target port must be between 1 and 65535"};
        }
    }
    return {.ok = true};
}

Socks5GreetingResult ParseSocks5Greeting(std::span<const std::byte> data) {
    if (data.size() < 2) return {};
    if (U8(data[0]) != kSocksVersion5) {
        return {.complete = true, .accepted = false, .consumed = 1, .error = "Unsupported SOCKS version"};
    }
    const std::size_t nmethods = U8(data[1]);
    if (data.size() < 2 + nmethods) return {};
    bool supports_none = false;
    for (std::size_t i = 0; i < nmethods; ++i) {
        if (U8(data[2 + i]) == kSocksAuthNone) {
            supports_none = true;
            break;
        }
    }
    return {
        .complete = true,
        .accepted = supports_none,
        .consumed = 2 + nmethods,
        .error = supports_none ? std::string{} : std::string("No supported SOCKS5 auth method"),
    };
}

Socks5RequestResult ParseSocks5ConnectRequest(std::span<const std::byte> data) {
    if (data.size() < 4) return {};
    if (U8(data[0]) != kSocksVersion5) {
        return {.complete = true, .ok = false, .reply_code = 0x01, .consumed = 1, .error = "Invalid SOCKS5 version"};
    }
    if (U8(data[1]) != kSocksCmdConnect) {
        return {.complete = true, .ok = false, .reply_code = 0x07, .consumed = 4, .error = "Unsupported SOCKS5 command"};
    }
    if (U8(data[2]) != 0x00) {
        return {.complete = true, .ok = false, .reply_code = 0x01, .consumed = 4, .error = "Invalid SOCKS5 reserved byte"};
    }
    const std::uint8_t atyp = U8(data[3]);
    std::string host;
    std::size_t offset = 4;
    if (atyp == kSocksAtypIpv4) {
        if (data.size() < offset + 4 + 2) return {};
        std::array<unsigned char, 4> bytes{};
        for (std::size_t i = 0; i < 4; ++i) bytes[i] = U8(data[offset + i]);
        host = asio::ip::address_v4(bytes).to_string();
        offset += 4;
    } else if (atyp == kSocksAtypDomain) {
        if (data.size() < offset + 1) return {};
        const std::size_t len = U8(data[offset]);
        offset += 1;
        if (len == 0) {
            return {.complete = true, .ok = false, .reply_code = 0x01, .consumed = offset, .error = "Empty SOCKS5 domain"};
        }
        if (data.size() < offset + len + 2) return {};
        host.assign(reinterpret_cast<const char*>(data.data() + offset), len);
        if (host.find('\0') != std::string::npos) {
            return {.complete = true, .ok = false, .reply_code = 0x01, .consumed = offset + len + 2, .error = "SOCKS5 domain contains NUL byte"};
        }
        offset += len;
    } else if (atyp == kSocksAtypIpv6) {
        if (data.size() < offset + 16 + 2) return {};
        std::array<unsigned char, 16> bytes{};
        for (std::size_t i = 0; i < 16; ++i) bytes[i] = U8(data[offset + i]);
        host = asio::ip::address_v6(bytes).to_string();
        offset += 16;
    } else {
        return {.complete = true, .ok = false, .reply_code = 0x08, .consumed = 4, .error = "Unsupported SOCKS5 address type"};
    }

    const std::uint16_t port = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(U8(data[offset])) << 8U) |
        static_cast<std::uint16_t>(U8(data[offset + 1])));
    offset += 2;
    if (port == 0) {
        return {.complete = true, .ok = false, .reply_code = 0x01, .consumed = offset, .error = "SOCKS5 destination port must be non-zero"};
    }
    return {
        .complete = true,
        .ok = true,
        .reply_code = 0x00,
        .dest_host = std::move(host),
        .dest_port = port,
        .consumed = offset,
    };
}

std::array<std::byte, 2> EncodeSocks5MethodSelection(bool no_auth_ok) {
    return {
        std::byte{kSocksVersion5},
        std::byte{no_auth_ok ? kSocksAuthNone : kSocksAuthNoAcceptable},
    };
}

std::array<std::byte, 10> EncodeSocks5Reply(std::uint8_t reply_code) {
    return {
        std::byte{kSocksVersion5},
        std::byte{reply_code},
        std::byte{0x00},
        std::byte{kSocksAtypIpv4},
        std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0},
        std::byte{0}, std::byte{0},
    };
}

} // namespace paniterm::ssh
