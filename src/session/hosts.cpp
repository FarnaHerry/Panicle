module paniterm.hosts;

import std;
import mcpplibs.os;
import nlohmann.json;
import paniterm.log;
import paniterm.ssh;
import paniterm.transport;

namespace paniterm::session {

namespace pt = paniterm::transport;

namespace {

std::string_view ProtocolToString(SessionProtocol protocol) noexcept {
    switch (protocol) {
        case SessionProtocol::Ssh: return "ssh";
        case SessionProtocol::Sftp: return "sftp";
        case SessionProtocol::Serial: return "serial";
        case SessionProtocol::Telnet: return "telnet";
        case SessionProtocol::RawTcp: return "tcp";
        case SessionProtocol::TlsTcp: return "tls";
        case SessionProtocol::UnixSocket: return "unix";
        case SessionProtocol::Container: return "container";
        case SessionProtocol::Wsl: return "wsl";
    }
    return "ssh";
}

SessionProtocol ParseProtocol(std::string_view text) noexcept {
    if (text == "sftp") return SessionProtocol::Sftp;
    if (text == "serial") return SessionProtocol::Serial;
    if (text == "telnet") return SessionProtocol::Telnet;
    if (text == "tcp") return SessionProtocol::RawTcp;
    if (text == "tls") return SessionProtocol::TlsTcp;
    if (text == "unix") return SessionProtocol::UnixSocket;
    if (text == "container") return SessionProtocol::Container;
    if (text == "wsl") return SessionProtocol::Wsl;
    return SessionProtocol::Ssh;
}

std::string_view ContainerRuntimeToString(pt::ContainerRuntime rt) noexcept {
    return rt == pt::ContainerRuntime::Podman ? "podman" : "docker";
}

pt::ContainerRuntime ParseContainerRuntime(std::string_view text) noexcept {
    return text == "podman" ? pt::ContainerRuntime::Podman : pt::ContainerRuntime::Docker;
}

pt::TcpMode TcpModeForProtocol(SessionProtocol p) noexcept {
    if (p == SessionProtocol::RawTcp) return pt::TcpMode::Raw;
    if (p == SessionProtocol::TlsTcp) return pt::TcpMode::Tls;
    return pt::TcpMode::Telnet;
}

bool IsTcpProtocol(SessionProtocol p) noexcept {
    return p == SessionProtocol::Telnet || p == SessionProtocol::RawTcp || p == SessionProtocol::TlsTcp;
}

std::string_view ParityToString(pt::SerialParity p) noexcept {
    switch (p) {
        case pt::SerialParity::None: return "none";
        case pt::SerialParity::Odd: return "odd";
        case pt::SerialParity::Even: return "even";
    }
    return "none";
}

pt::SerialParity ParseParity(std::string_view text) noexcept {
    if (text == "odd") return pt::SerialParity::Odd;
    if (text == "even") return pt::SerialParity::Even;
    return pt::SerialParity::None;
}

std::string_view StopBitsToString(pt::SerialStopBits s) noexcept {
    switch (s) {
        case pt::SerialStopBits::One: return "1";
        case pt::SerialStopBits::OnePointFive: return "1.5";
        case pt::SerialStopBits::Two: return "2";
    }
    return "1";
}

pt::SerialStopBits ParseStopBits(std::string_view text) noexcept {
    if (text == "1.5") return pt::SerialStopBits::OnePointFive;
    if (text == "2") return pt::SerialStopBits::Two;
    return pt::SerialStopBits::One;
}

std::string_view FlowToString(pt::SerialFlowControl f) noexcept {
    switch (f) {
        case pt::SerialFlowControl::None: return "none";
        case pt::SerialFlowControl::Software: return "software";
        case pt::SerialFlowControl::Hardware: return "hardware";
    }
    return "none";
}

pt::SerialFlowControl ParseFlow(std::string_view text) noexcept {
    if (text == "software") return pt::SerialFlowControl::Software;
    if (text == "hardware") return pt::SerialFlowControl::Hardware;
    return pt::SerialFlowControl::None;
}

std::string_view AuthToString(paniterm::ssh::AuthMethod auth) noexcept {
    switch (auth) {
        case paniterm::ssh::AuthMethod::Auto: return "auto";
        case paniterm::ssh::AuthMethod::PublicKey: return "publickey";
        case paniterm::ssh::AuthMethod::Password: return "password";
        case paniterm::ssh::AuthMethod::KeyboardInteractive: return "keyboard-interactive";
    }
    return "auto";
}

paniterm::ssh::AuthMethod ParseAuth(std::string_view text) noexcept {
    if (text == "publickey") return paniterm::ssh::AuthMethod::PublicKey;
    if (text == "password") return paniterm::ssh::AuthMethod::Password;
    if (text == "keyboard-interactive") return paniterm::ssh::AuthMethod::KeyboardInteractive;
    return paniterm::ssh::AuthMethod::Auto;
}

} // namespace

std::filesystem::path DefaultHostsFilePath() {
    if (const auto cfg = mcpplibs::os::dirs::config(); cfg.has_value() && !cfg->empty()) {
        return *cfg / "paniterm" / "hosts.json";
    }
    if (const auto home = mcpplibs::os::dirs::home(); home.has_value() && !home->empty()) {
        return *home / ".config" / "paniterm" / "hosts.json";
    }
    return mcpplibs::os::dirs::temp() / "paniterm" / "hosts.json";
}

std::string MakeUniqueHostId() {
    static std::atomic<std::uint64_t> seq{0};
    const std::uint64_t n = seq.fetch_add(1, std::memory_order_relaxed) + 1;
    std::random_device rd;
    const std::uint64_t salt =
        (static_cast<std::uint64_t>(rd()) << 32U) ^
        static_cast<std::uint64_t>(rd()) ^
        static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    static constexpr char kHex[] = "0123456789abcdef";
    std::string hex(16, '0');
    std::uint64_t v = salt;
    for (int i = 15; i >= 0; --i) {
        hex[static_cast<std::size_t>(i)] = kHex[v & 0x0FULL];
        v >>= 4U;
    }
    return "host-" + hex + "-" + std::to_string(n);
}

std::string MakeHostId(std::string_view host, std::uint16_t port, std::string_view username) {
    return std::string(username) + "@" + std::string(host) + ":" + std::to_string(port);
}

std::string MakeSftpHostId(std::string_view host, std::uint16_t port, std::string_view username) {
    return "sftp:" + std::string(username) + "@" + std::string(host) + ":" + std::to_string(port);
}

std::string MakeSerialHostId(std::string_view port_name) {
    return "serial:" + std::string(port_name);
}

std::string MakeTcpHostId(SessionProtocol protocol, std::string_view host, std::uint16_t port) {
    return std::string(ProtocolToString(protocol)) + ":" + std::string(host) + ":" + std::to_string(port);
}

std::string MakeUnixSocketHostId(std::string_view socket_path) {
    return "unix:" + std::string(socket_path);
}

std::string MakeContainerHostId(pt::ContainerRuntime runtime, std::string_view container_name) {
    return std::string(ContainerRuntimeToString(runtime)) + ":" + std::string(container_name);
}

std::string MakeWslHostId(std::string_view distro) {
    return "wsl:" + std::string(distro);
}

LoadHostsResult LoadSavedHostsDetailed(const std::filesystem::path& path) {
    LoadHostsResult result;
    std::error_code fs_ec;
    if (!std::filesystem::exists(path, fs_ec)) {
        result.file_missing = true;
        return result;
    }
    const auto raw = mcpplibs::os::fs::read(path);
    if (!raw.has_value()) {
        result.parse_failed = true;
        result.error = "Failed to read hosts file: " + mcpplibs::os::fs::utf8(path);
        paniterm::log::LogError("hosts", result.error);
        return result;
    }
    const auto doc = nlohmann::json::parse(raw->begin(), raw->end(), nullptr, false);
    if (!doc.is_object() || !doc.contains("hosts") || !doc["hosts"].is_array()) {
        result.parse_failed = true;
        result.error = "Malformed hosts JSON in: " + mcpplibs::os::fs::utf8(path);
        paniterm::log::LogError("hosts", result.error);
        return result;
    }
    auto& out = result.hosts;
    for (const auto& entry : doc["hosts"]) {
        if (!entry.is_object()) continue;
        SavedHost item;
        if (entry.contains("protocol") && entry["protocol"].is_string()) {
            item.protocol = ParseProtocol(entry["protocol"].get<std::string>());
        }
        if (entry.contains("id") && entry["id"].is_string()) {
            item.id = entry["id"].get<std::string>();
        }
        if (entry.contains("name") && entry["name"].is_string()) {
            item.name = entry["name"].get<std::string>();
        }
        if (entry.contains("group") && entry["group"].is_string()) {
            item.group = entry["group"].get<std::string>();
        }
        if (item.protocol == SessionProtocol::Serial) {
            if (!entry.contains("serial") || !entry["serial"].is_object()) continue;
            const auto& sobj = entry["serial"];
            pt::SerialConfig sc;
            if (sobj.contains("port_name") && sobj["port_name"].is_string()) {
                sc.port_name = sobj["port_name"].get<std::string>();
            }
            if (sobj.contains("baud_rate") && sobj["baud_rate"].is_number_unsigned()) {
                sc.baud_rate = sobj["baud_rate"].get<std::uint32_t>();
            } else if (sobj.contains("baud_rate") && sobj["baud_rate"].is_number_integer()) {
                const int b = sobj["baud_rate"].get<int>();
                if (b > 0) sc.baud_rate = static_cast<std::uint32_t>(b);
            }
            if (sobj.contains("data_bits") && sobj["data_bits"].is_number_integer()) {
                const int db = sobj["data_bits"].get<int>();
                if (db >= 5 && db <= 8) sc.data_bits = static_cast<std::uint8_t>(db);
            }
            if (sobj.contains("parity") && sobj["parity"].is_string()) {
                sc.parity = ParseParity(sobj["parity"].get<std::string>());
            }
            if (sobj.contains("stop_bits") && sobj["stop_bits"].is_string()) {
                sc.stop_bits = ParseStopBits(sobj["stop_bits"].get<std::string>());
            }
            if (sobj.contains("flow_control") && sobj["flow_control"].is_string()) {
                sc.flow_control = ParseFlow(sobj["flow_control"].get<std::string>());
            }
            if (sobj.contains("local_echo") && sobj["local_echo"].is_boolean()) {
                sc.local_echo = sobj["local_echo"].get<bool>();
            }
            if (sobj.contains("crlf") && sobj["crlf"].is_boolean()) {
                sc.crlf = sobj["crlf"].get<bool>();
            }
            if (sc.port_name.empty()) continue;
            item.serial_config = std::move(sc);
            if (item.id.empty()) item.id = MakeSerialHostId(item.serial_config->port_name);
            if (item.name.empty()) item.name = item.serial_config->port_name;
            out.push_back(std::move(item));
            continue;
        }
        if (IsTcpProtocol(item.protocol)) {
            pt::TcpConfig tc;
            tc.mode = TcpModeForProtocol(item.protocol);
            const auto& src = (entry.contains("tcp") && entry["tcp"].is_object()) ? entry["tcp"] : entry;
            if (src.contains("host") && src["host"].is_string()) {
                tc.host = src["host"].get<std::string>();
            }
            if (src.contains("port") && src["port"].is_number_integer()) {
                const int p = src["port"].get<int>();
                if (p > 0 && p <= 65535) tc.port = static_cast<std::uint16_t>(p);
            }
            if (src.contains("local_echo") && src["local_echo"].is_boolean()) {
                tc.local_echo = src["local_echo"].get<bool>();
            }
            if (src.contains("crlf") && src["crlf"].is_boolean()) {
                tc.crlf = src["crlf"].get<bool>();
            }
            if (src.contains("strict_tls") && src["strict_tls"].is_boolean()) {
                tc.strict_tls = src["strict_tls"].get<bool>();
            }
            if (tc.host.empty() || tc.port == 0) continue;
            item.host = tc.host;
            item.port = tc.port;
            item.tcp_config = std::move(tc);
            if (item.id.empty()) item.id = MakeTcpHostId(item.protocol, item.host, item.port);
            if (item.name.empty()) item.name = item.host + ":" + std::to_string(item.port);
            out.push_back(std::move(item));
            continue;
        }
        if (item.protocol == SessionProtocol::UnixSocket) {
            if (!entry.contains("unix") || !entry["unix"].is_object()) continue;
            const auto& uobj = entry["unix"];
            pt::UnixSocketConfig uc;
            if (uobj.contains("socket_path") && uobj["socket_path"].is_string()) {
                uc.socket_path = uobj["socket_path"].get<std::string>();
            }
            if (uobj.contains("local_echo") && uobj["local_echo"].is_boolean()) {
                uc.local_echo = uobj["local_echo"].get<bool>();
            }
            if (uobj.contains("crlf") && uobj["crlf"].is_boolean()) {
                uc.crlf = uobj["crlf"].get<bool>();
            }
            if (uc.socket_path.empty()) continue;
            item.unix_socket_config = std::move(uc);
            if (item.id.empty()) item.id = MakeUnixSocketHostId(item.unix_socket_config->socket_path);
            if (item.name.empty()) item.name = item.unix_socket_config->socket_path;
            out.push_back(std::move(item));
            continue;
        }
        if (item.protocol == SessionProtocol::Container) {
            if (!entry.contains("container") || !entry["container"].is_object()) continue;
            const auto& cobj = entry["container"];
            pt::ContainerConfig cc;
            if (cobj.contains("runtime") && cobj["runtime"].is_string()) {
                cc.runtime = ParseContainerRuntime(cobj["runtime"].get<std::string>());
            }
            if (cobj.contains("container_name") && cobj["container_name"].is_string()) {
                cc.container_name = cobj["container_name"].get<std::string>();
            }
            if (cobj.contains("shell") && cobj["shell"].is_string()) {
                cc.shell = cobj["shell"].get<std::string>();
            }
            if (cc.container_name.empty()) continue;
            item.container_config = std::move(cc);
            if (item.id.empty()) {
                item.id = MakeContainerHostId(item.container_config->runtime, item.container_config->container_name);
            }
            if (item.name.empty()) item.name = item.container_config->container_name;
            out.push_back(std::move(item));
            continue;
        }
        if (item.protocol == SessionProtocol::Wsl) {
            if (!entry.contains("wsl") || !entry["wsl"].is_object()) continue;
            const auto& wobj = entry["wsl"];
            pt::WslConfig wc;
            if (wobj.contains("distro") && wobj["distro"].is_string()) {
                wc.distro = wobj["distro"].get<std::string>();
            }
            if (wobj.contains("login_account") && wobj["login_account"].is_string()) {
                wc.login_account = wobj["login_account"].get<std::string>();
            }
            if (wc.distro.empty()) continue;
            item.wsl_config = std::move(wc);
            if (item.id.empty()) item.id = MakeWslHostId(item.wsl_config->distro);
            if (item.name.empty()) item.name = item.wsl_config->distro;
            out.push_back(std::move(item));
            continue;
        }
        if (entry.contains("host") && entry["host"].is_string()) {
            item.host = entry["host"].get<std::string>();
        }
        if (entry.contains("port") && entry["port"].is_number_integer()) {
            const int p = entry["port"].get<int>();
            if (p > 0 && p <= 65535) {
                item.port = static_cast<std::uint16_t>(p);
            }
        }
        if (entry.contains("username") && entry["username"].is_string()) {
            item.username = entry["username"].get<std::string>();
        }
        if (entry.contains("auth") && entry["auth"].is_string()) {
            item.auth = ParseAuth(entry["auth"].get<std::string>());
        }
        if (entry.contains("private_key_path") && entry["private_key_path"].is_string()) {
            item.private_key_path = entry["private_key_path"].get<std::string>();
        }
        if (entry.contains("default_remote_dir") && entry["default_remote_dir"].is_string()) {
            item.default_remote_dir = entry["default_remote_dir"].get<std::string>();
        }
        if (entry.contains("jump_host_id") && entry["jump_host_id"].is_string()) {
            item.jump_host_id = entry["jump_host_id"].get<std::string>();
        }
        if (entry.contains("os_kind") && entry["os_kind"].is_string()) {
            item.os_kind = NormalizeOsKind(entry["os_kind"].get<std::string>());
        }
        if (entry.contains("os_label") && entry["os_label"].is_string()) {
            item.os_label = entry["os_label"].get<std::string>();
        }
        if (entry.contains("last_connected_ms") && entry["last_connected_ms"].is_number_integer()) {
            const auto ts = entry["last_connected_ms"].get<std::int64_t>();
            if (ts > 0) item.last_connected_ms = ts;
        }
        if (entry.contains("tunnels") && entry["tunnels"].is_array()) {
            std::unordered_set<std::string> seen_tunnel_ids;
            for (const auto& tentry : entry["tunnels"]) {
                if (!tentry.is_object()) continue;
                paniterm::ssh::SshTunnelRule r;
                if (tentry.contains("id") && tentry["id"].is_string()) {
                    r.id = tentry["id"].get<std::string>();
                }
                if (tentry.contains("kind") && tentry["kind"].is_string() &&
                    tentry["kind"].get<std::string>() == "socks5") {
                    r.kind = paniterm::ssh::TunnelKind::DynamicSocks5;
                }
                if (tentry.contains("listen_host") && tentry["listen_host"].is_string()) {
                    r.listen_host = tentry["listen_host"].get<std::string>();
                }
                if (tentry.contains("listen_port") && tentry["listen_port"].is_number_integer()) {
                    const int lp = tentry["listen_port"].get<int>();
                    if (lp > 0 && lp <= 65535) r.listen_port = static_cast<std::uint16_t>(lp);
                }
                if (tentry.contains("target_host") && tentry["target_host"].is_string()) {
                    r.target_host = tentry["target_host"].get<std::string>();
                }
                if (tentry.contains("target_port") && tentry["target_port"].is_number_integer()) {
                    const int tp = tentry["target_port"].get<int>();
                    if (tp > 0 && tp <= 65535) r.target_port = static_cast<std::uint16_t>(tp);
                }
                if (tentry.contains("auto_start") && tentry["auto_start"].is_boolean()) {
                    r.auto_start = tentry["auto_start"].get<bool>();
                }
                while (r.id.empty() || seen_tunnel_ids.contains(r.id)) {
                    r.id = paniterm::ssh::MakeTunnelRuleId();
                }
                if (paniterm::ssh::ValidateTunnelRule(r).ok) {
                    seen_tunnel_ids.insert(r.id);
                    item.tunnels.push_back(std::move(r));
                }
            }
        }
        if (item.host.empty() || item.username.empty()) continue;
        if (item.id.empty()) {
            item.id = (item.protocol == SessionProtocol::Sftp)
                ? MakeSftpHostId(item.host, item.port, item.username)
                : MakeHostId(item.host, item.port, item.username);
        }
        if (item.name.empty()) item.name = item.username + "@" + item.host;
        out.push_back(std::move(item));
    }
    return result;
}

std::vector<SavedHost> LoadSavedHosts(const std::filesystem::path& path) {
    return LoadSavedHostsDetailed(path).hosts;
}

bool SaveHostsToFile(const std::vector<SavedHost>& hosts, const std::filesystem::path& path) {
    // 写入前若现有文件损坏，先另存为 .corrupt 备份防止用户配置静默丢失
    std::error_code check_ec;
    if (std::filesystem::is_regular_file(path, check_ec)) {
        if (const auto existing = mcpplibs::os::fs::read(path); existing.has_value()) {
            const auto parsed = nlohmann::json::parse(existing->begin(), existing->end(), nullptr, false);
            if (!parsed.is_object() || !parsed.contains("hosts") || !parsed["hosts"].is_array()) {
                auto backup = path;
                backup += ".corrupt";
                std::error_code copy_ec;
                std::filesystem::copy_file(
                    path, backup, std::filesystem::copy_options::overwrite_existing, copy_ec);
                if (!copy_ec) {
                    paniterm::log::LogWarn(
                        "hosts",
                        "Backed up malformed hosts file before overwrite: " + mcpplibs::os::fs::utf8(backup));
                } else {
                    paniterm::log::LogWarn(
                        "hosts",
                        "Failed to back up malformed hosts file: " + copy_ec.message());
                }
            }
        }
    }

    nlohmann::json arr = nlohmann::json::array();
    for (const auto& h : hosts) {
        nlohmann::json obj = nlohmann::json::object();
        if (h.protocol != SessionProtocol::Ssh) {
            obj["protocol"] = std::string(ProtocolToString(h.protocol));
        }
        switch (h.protocol) {
            case SessionProtocol::Serial: {
                if (!h.serial_config.has_value()) continue;
                const auto& sc = *h.serial_config;
                obj["id"] = h.id.empty() ? MakeSerialHostId(sc.port_name) : h.id;
                obj["name"] = h.name.empty() ? sc.port_name : h.name;
                if (!h.group.empty()) obj["group"] = h.group;
                nlohmann::json sobj = nlohmann::json::object();
                sobj["port_name"] = sc.port_name;
                sobj["baud_rate"] = sc.baud_rate;
                sobj["data_bits"] = sc.data_bits;
                sobj["parity"] = std::string(ParityToString(sc.parity));
                sobj["stop_bits"] = std::string(StopBitsToString(sc.stop_bits));
                sobj["flow_control"] = std::string(FlowToString(sc.flow_control));
                if (sc.local_echo) sobj["local_echo"] = true;
                if (sc.crlf) sobj["crlf"] = true;
                obj["serial"] = std::move(sobj);
                arr.push_back(std::move(obj));
                break;
            }
            case SessionProtocol::Telnet:
            case SessionProtocol::RawTcp:
            case SessionProtocol::TlsTcp: {
                if (!h.tcp_config.has_value()) continue;
                const auto& tc = *h.tcp_config;
                obj["id"] = h.id.empty() ? MakeTcpHostId(h.protocol, tc.host, tc.port) : h.id;
                obj["name"] = h.name.empty() ? (tc.host + ":" + std::to_string(tc.port)) : h.name;
                if (!h.group.empty()) obj["group"] = h.group;
                nlohmann::json tobj = nlohmann::json::object();
                tobj["host"] = tc.host;
                tobj["port"] = tc.port;
                if (tc.local_echo) tobj["local_echo"] = true;
                if (!tc.crlf) tobj["crlf"] = false;
                if (!tc.strict_tls) tobj["strict_tls"] = false;
                obj["tcp"] = std::move(tobj);
                arr.push_back(std::move(obj));
                break;
            }
            case SessionProtocol::UnixSocket: {
                if (!h.unix_socket_config.has_value()) continue;
                const auto& uc = *h.unix_socket_config;
                obj["id"] = h.id.empty() ? MakeUnixSocketHostId(uc.socket_path) : h.id;
                obj["name"] = h.name.empty() ? uc.socket_path : h.name;
                if (!h.group.empty()) obj["group"] = h.group;
                nlohmann::json uobj = nlohmann::json::object();
                uobj["socket_path"] = uc.socket_path;
                if (uc.local_echo) uobj["local_echo"] = true;
                if (!uc.crlf) uobj["crlf"] = false;
                obj["unix"] = std::move(uobj);
                arr.push_back(std::move(obj));
                break;
            }
            case SessionProtocol::Container: {
                if (!h.container_config.has_value()) continue;
                const auto& cc = *h.container_config;
                obj["id"] = h.id.empty() ? MakeContainerHostId(cc.runtime, cc.container_name) : h.id;
                obj["name"] = h.name.empty() ? cc.container_name : h.name;
                if (!h.group.empty()) obj["group"] = h.group;
                nlohmann::json cobj = nlohmann::json::object();
                cobj["runtime"] = std::string(ContainerRuntimeToString(cc.runtime));
                cobj["container_name"] = cc.container_name;
                if (!cc.shell.empty()) cobj["shell"] = cc.shell;
                obj["container"] = std::move(cobj);
                arr.push_back(std::move(obj));
                break;
            }
            case SessionProtocol::Wsl: {
                if (!h.wsl_config.has_value()) continue;
                const auto& wc = *h.wsl_config;
                obj["id"] = h.id.empty() ? MakeWslHostId(wc.distro) : h.id;
                obj["name"] = h.name.empty() ? wc.distro : h.name;
                if (!h.group.empty()) obj["group"] = h.group;
                nlohmann::json wobj = nlohmann::json::object();
                wobj["distro"] = wc.distro;
                if (!wc.login_account.empty()) wobj["login_account"] = wc.login_account;
                obj["wsl"] = std::move(wobj);
                arr.push_back(std::move(obj));
                break;
            }
            case SessionProtocol::Ssh:
            case SessionProtocol::Sftp: {
                obj["id"] = h.id.empty()
                    ? ((h.protocol == SessionProtocol::Sftp)
                           ? MakeSftpHostId(h.host, h.port, h.username)
                           : MakeHostId(h.host, h.port, h.username))
                    : h.id;
                obj["name"] = h.name.empty() ? (h.username + "@" + h.host) : h.name;
                if (!h.group.empty()) obj["group"] = h.group;
                obj["host"] = h.host;
                obj["port"] = h.port;
                obj["username"] = h.username;
                obj["auth"] = std::string(AuthToString(h.auth));
                if (!h.private_key_path.empty()) {
                    obj["private_key_path"] = h.private_key_path;
                }
                if (!h.default_remote_dir.empty()) {
                    obj["default_remote_dir"] = h.default_remote_dir;
                }
                if (!h.jump_host_id.empty()) {
                    obj["jump_host_id"] = h.jump_host_id;
                }
                if (!h.os_kind.empty()) {
                    obj["os_kind"] = NormalizeOsKind(h.os_kind);
                }
                if (!h.os_label.empty()) {
                    obj["os_label"] = h.os_label;
                }
                if (h.last_connected_ms > 0) {
                    obj["last_connected_ms"] = h.last_connected_ms;
                }
                if (!h.tunnels.empty()) {
                    nlohmann::json tarr = nlohmann::json::array();
                    for (const auto& r : h.tunnels) {
                        nlohmann::json robj = nlohmann::json::object();
                        robj["id"] = r.id;
                        robj["kind"] = r.kind == paniterm::ssh::TunnelKind::DynamicSocks5 ? "socks5" : "local";
                        robj["listen_host"] = r.listen_host;
                        robj["listen_port"] = r.listen_port;
                        if (!r.target_host.empty()) robj["target_host"] = r.target_host;
                        if (r.target_port != 0) robj["target_port"] = r.target_port;
                        if (r.auto_start) robj["auto_start"] = true;
                        tarr.push_back(std::move(robj));
                    }
                    obj["tunnels"] = std::move(tarr);
                }
                arr.push_back(std::move(obj));
                break;
            }
        }
    }
    nlohmann::json root = nlohmann::json::object();
    root["version"] = 1;
    root["hosts"] = std::move(arr);

    std::error_code ec;
    const auto parent = path.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
    }
    return mcpplibs::os::fs::write_atomic(path, root.dump(2) + "\n").has_value();
}

namespace {

bool ContainsCaseInsensitive(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) return true;
    const auto to_lower = [](unsigned char ch) noexcept {
        return (ch >= 'A' && ch <= 'Z') ? static_cast<unsigned char>(ch + ('a' - 'A')) : ch;
    };
    const auto it = std::search(
        haystack.begin(), haystack.end(), needle.begin(), needle.end(),
        [&](char a, char b) {
            return to_lower(static_cast<unsigned char>(a)) == to_lower(static_cast<unsigned char>(b));
        });
    return it != haystack.end();
}

} // namespace

std::vector<std::string> ListHostGroups(const std::vector<SavedHost>& hosts) {
    std::vector<std::string> groups;
    for (const auto& h : hosts) {
        if (!h.group.empty() && std::ranges::find(groups, h.group) == groups.end()) {
            groups.push_back(h.group);
        }
    }
    std::ranges::sort(groups);
    return groups;
}

bool HostMatchesFilter(
    const SavedHost& host,
    std::string_view query,
    std::string_view group_filter) {
    if (!group_filter.empty() && host.group != group_filter) return false;
    if (query.empty()) return true;
    if (ContainsCaseInsensitive(host.name, query) ||
        ContainsCaseInsensitive(host.host, query) ||
        ContainsCaseInsensitive(host.username, query) ||
        ContainsCaseInsensitive(host.group, query) ||
        ContainsCaseInsensitive(host.os_label, query) ||
        ContainsCaseInsensitive(host.os_kind, query)) {
        return true;
    }
    if (host.serial_config.has_value()) {
        return ContainsCaseInsensitive(host.serial_config->port_name, query) ||
               ContainsCaseInsensitive(std::to_string(host.serial_config->baud_rate), query);
    }
    if (host.tcp_config.has_value()) {
        return ContainsCaseInsensitive(host.tcp_config->host, query) ||
               ContainsCaseInsensitive(std::to_string(host.tcp_config->port), query);
    }
    if (host.unix_socket_config.has_value()) {
        return ContainsCaseInsensitive(host.unix_socket_config->socket_path, query);
    }
    if (host.container_config.has_value()) {
        return ContainsCaseInsensitive(host.container_config->container_name, query) ||
               ContainsCaseInsensitive(ContainerRuntimeToString(host.container_config->runtime), query);
    }
    if (host.wsl_config.has_value()) {
        return ContainsCaseInsensitive(host.wsl_config->distro, query) ||
               ContainsCaseInsensitive(host.wsl_config->login_account, query);
    }
    return false;
}

JumpChainResult ResolveJumpChain(
    const std::vector<SavedHost>& hosts,
    std::string_view first_jump_id,
    std::string_view target_host_id) {
    JumpChainResult result;
    if (first_jump_id.empty()) {
        result.ok = true;
        return result;
    }

    std::vector<SavedHost> reversed;
    std::vector<std::string> visited;
    if (!target_host_id.empty()) {
        visited.emplace_back(target_host_id);
    }

    std::string cursor(first_jump_id);
    while (!cursor.empty()) {
        if (std::ranges::find(visited, cursor) != visited.end()) {
            result.error = "Cycle detected in SSH jump host chain at: " + cursor;
            return result;
        }
        const auto it = std::ranges::find(hosts, cursor, &SavedHost::id);
        if (it == hosts.end()) {
            result.error = "Jump host not found: " + cursor;
            return result;
        }
        if (it->protocol != SessionProtocol::Ssh) {
            result.error = "Jump host must use SSH protocol: " + cursor;
            return result;
        }
        visited.push_back(cursor);
        reversed.push_back(*it);
        cursor = it->jump_host_id;
    }

    std::ranges::reverse(reversed);
    result.ok = true;
    result.hops = std::move(reversed);
    return result;
}

namespace {

std::string LowerAscii(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (const char ch : input) {
        if (ch >= 'A' && ch <= 'Z') {
            out.push_back(static_cast<char>(ch + ('a' - 'A')));
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

// 从 deb12 / el9 等标记中提取紧跟其后的连续十进制版本号，跳过如 debian 等非数字前缀匹配
std::string ExtractDigitsAfter(std::string_view lower_text, std::string_view prefix) {
    std::size_t search_from = 0;
    while (search_from < lower_text.size()) {
        const std::size_t pos = lower_text.find(prefix, search_from);
        if (pos == std::string_view::npos) return {};
        std::size_t cur = pos + prefix.size();
        std::string digits;
        while (cur < lower_text.size() && lower_text[cur] >= '0' && lower_text[cur] <= '9') {
            digits.push_back(lower_text[cur]);
            ++cur;
        }
        if (!digits.empty()) return digits;
        search_from = pos + prefix.size();
    }
    return {};
}

} // namespace

// 将发行版或系统名称归一化为固定资源键，未知系统回退到通用 linux
std::string NormalizeOsKind(std::string_view text) {
    const std::string low = LowerAscii(text);
    if (low.find("ubuntu") != std::string::npos) return "ubuntu";
    if (low.find("debian") != std::string::npos || low.find("deb1") != std::string::npos ||
        low.find("deb9") != std::string::npos) {
        return "debian";
    }
    if (low.find("rocky") != std::string::npos) return "rocky";
    if (low.find("centos") != std::string::npos) return "centos";
    if (low.find("alpine") != std::string::npos) return "alpine";
    if (low.find("arch") != std::string::npos) return "arch";
    if (low.empty()) return {};
    return "linux";
}

// 从 SSH 服务端 banner 推断发行版与版本标签，仅识别明确特征，其余归为通用 Linux
OsIdentity DetectOsFromSshBanner(std::string_view banner) {
    if (banner.empty()) return {};
    const std::string low = LowerAscii(banner);
    if (low.find("ubuntu") != std::string::npos) {
        std::string label = "Ubuntu";
        if (low.find("openssh_9.6") != std::string::npos || low.find("3ubuntu13") != std::string::npos) {
            label = "Ubuntu 24.04";
        } else if (low.find("openssh_8.9") != std::string::npos || low.find("3ubuntu0") != std::string::npos) {
            label = "Ubuntu 22.04";
        } else if (low.find("openssh_8.2") != std::string::npos || low.find("4ubuntu0") != std::string::npos) {
            label = "Ubuntu 20.04";
        }
        return {.kind = "ubuntu", .label = std::move(label)};
    }
    if (low.find("debian") != std::string::npos) {
        const std::string ver = ExtractDigitsAfter(low, "deb");
        return {
            .kind = "debian",
            .label = ver.empty() ? std::string("Debian") : ("Debian " + ver),
        };
    }
    if (low.find("rocky") != std::string::npos) {
        const std::string ver = ExtractDigitsAfter(low, "el");
        return {
            .kind = "rocky",
            .label = ver.empty() ? std::string("Rocky Linux") : ("Rocky " + ver),
        };
    }
    if (low.find("centos") != std::string::npos) {
        const std::string ver = ExtractDigitsAfter(low, "el");
        return {
            .kind = "centos",
            .label = ver.empty() ? std::string("CentOS") : ("CentOS " + ver),
        };
    }
    if (low.find("alpine") != std::string::npos) {
        return {.kind = "alpine", .label = "Alpine Linux"};
    }
    if (low.find("arch") != std::string::npos) {
        return {.kind = "arch", .label = "Arch Linux"};
    }
    if (low.find("linux") != std::string::npos || low.find("openssh") != std::string::npos ||
        low.find("dropbear") != std::string::npos) {
        return {.kind = "linux", .label = "Linux"};
    }
    return {};
}

} // namespace paniterm::session
