module paniterm.cli;

import std;
import nlohmann.json;
import mcpplibs.os;
import paniterm.ssh;
import paniterm.hosts;
import paniterm.transport;

namespace paniterm::cli::detail {

namespace ps = paniterm::session;
namespace pssh = paniterm::ssh;
namespace pt = paniterm::transport;

namespace {

constexpr const char* kPanitermVersion = "0.2.3";

std::string_view ProtocolName(ps::SessionProtocol p) noexcept {
    switch (p) {
        case ps::SessionProtocol::Ssh: return "ssh";
        case ps::SessionProtocol::Sftp: return "sftp";
        case ps::SessionProtocol::Serial: return "serial";
        case ps::SessionProtocol::Telnet: return "telnet";
        case ps::SessionProtocol::RawTcp: return "tcp";
        case ps::SessionProtocol::TlsTcp: return "tls";
        case ps::SessionProtocol::UnixSocket: return "unix";
        case ps::SessionProtocol::Container: return "container";
        case ps::SessionProtocol::Wsl: return "wsl";
    }
    return "ssh";
}

void WriteOut(const CliIo& io, std::string_view s) {
    if (io.write_out) io.write_out(s);
}

void WriteErr(const CliIo& io, std::string_view s) {
    if (io.write_err) io.write_err(s);
}

int EmitJsonOk(const CliIo& io, nlohmann::json body, int exit_code = 0) {
    body["ok"] = true;
    WriteOut(io, body.dump(2) + "\n");
    return exit_code;
}

int EmitError(
    const CliIo& io,
    CliFormat fmt,
    std::string_view code,
    std::string_view message) {
    if (fmt == CliFormat::Json) {
        nlohmann::json body = {
            {"ok", false},
            {"code", std::string(code)},
            {"error", std::string(message)},
        };
        WriteOut(io, body.dump(2) + "\n");
    } else {
        WriteErr(io, std::string("error [") + std::string(code) + "]: " + std::string(message) + "\n");
    }
    return 1;
}

const ps::SavedHost* FindSavedHost(const std::vector<ps::SavedHost>& hosts, std::string_view key) {
    if (const auto it = std::ranges::find(hosts, key, &ps::SavedHost::id); it != hosts.end()) {
        return &*it;
    }
    for (const auto& h : hosts) {
        if (h.name == key) return &h;
    }
    return nullptr;
}

nlohmann::json HostToJson(const ps::SavedHost& h) {
    nlohmann::json obj = {
        {"id", h.id},
        {"protocol", ProtocolName(h.protocol)},
        {"name", h.name},
        {"group", h.group},
    };
    if (h.protocol == ps::SessionProtocol::Ssh || h.protocol == ps::SessionProtocol::Sftp) {
        obj["host"] = h.host;
        obj["port"] = h.port;
        obj["username"] = h.username;
        obj["private_key_path"] = h.private_key_path;
        obj["default_remote_dir"] = h.default_remote_dir;
        obj["jump_host_id"] = h.jump_host_id;
        nlohmann::json tuns = nlohmann::json::array();
        for (const auto& t : h.tunnels) {
            tuns.push_back({
                {"id", t.id},
                {"kind", t.kind == pssh::TunnelKind::DynamicSocks5 ? "socks5" : "local"},
                {"listen_host", t.listen_host},
                {"listen_port", t.listen_port},
                {"target_host", t.target_host},
                {"target_port", t.target_port},
                {"auto_start", t.auto_start},
            });
        }
        obj["tunnels"] = std::move(tuns);
    } else if (h.serial_config.has_value()) {
        obj["serial"] = {
            {"port_name", h.serial_config->port_name},
            {"baud_rate", h.serial_config->baud_rate},
            {"data_bits", h.serial_config->data_bits},
            {"local_echo", h.serial_config->local_echo},
            {"crlf", h.serial_config->crlf},
        };
    } else if (h.tcp_config.has_value()) {
        obj["tcp"] = {
            {"host", h.tcp_config->host},
            {"port", h.tcp_config->port},
            {"local_echo", h.tcp_config->local_echo},
            {"crlf", h.tcp_config->crlf},
            {"strict_tls", h.tcp_config->strict_tls},
        };
    } else if (h.unix_socket_config.has_value()) {
        obj["unix"] = {{"socket_path", h.unix_socket_config->socket_path}};
    } else if (h.container_config.has_value()) {
        obj["container"] = {
            {"runtime", h.container_config->runtime == pt::ContainerRuntime::Podman ? "podman" : "docker"},
            {"container_name", h.container_config->container_name},
            {"shell", h.container_config->shell},
        };
    } else if (h.wsl_config.has_value()) {
        obj["wsl"] = {
            {"distro", h.wsl_config->distro},
            {"login_account", h.wsl_config->login_account},
        };
    }
    return obj;
}

nlohmann::json HelpSchemaJson() {
    return {
        {"name", "paniterm"},
        {"version", kPanitermVersion},
        {"libssh2_version", pssh::Libssh2Version()},
        {"global_flags", {"--json", "--help", "--version", "--gui"}},
        {"target_formats", {
            "saved_host_id_or_name",
            "user@host[:port]",
            "ssh://user@host[:port]",
            "tcp://host:port",
            "telnet://host:port",
            "tls://host:port",
            "unix:///path/to.sock",
            "serial:///dev/ttyUSB0?baud=115200",
        }},
        {"commands", {
            {{"name", "version"}, {"usage", "paniterm version [--json]"}},
            {{"name", "host list"}, {"usage", "paniterm host list [--group G] [--query Q] [--hosts-file P] [--json]"}},
            {{"name", "host show"}, {"usage", "paniterm host show <id-or-name> [--hosts-file P] [--json]"}},
            {{"name", "host remove"}, {"usage", "paniterm host remove <id-or-name> [--hosts-file P] [--json]"}},
            {{"name", "discover"}, {"usage", "paniterm discover <serial|containers|wsl|keys|known-hosts> [--ssh-dir D] [--known-hosts P] [--json]"}},
            {{"name", "exec"}, {"usage", "paniterm exec <target> <command> [-u USER] [-p PORT] [-i KEY] [-J JUMP] [--host-key strict|tofu|accept] [--trust-fingerprint FP] [--password-env VAR] [--passphrase-env VAR] [--timeout MS] [--hosts-file P] [--known-hosts P] [--json]"}},
            {{"name", "sftp ls|realpath|get|put|mkdir|rm|mv"}, {"usage", "paniterm sftp <op> <target> [args...] [--dir] [ssh flags...] [--json]"}},
            {{"name", "send"}, {"usage", "paniterm send <target-or-uri> <payload> [--hex] [--crlf] [--wait-ms MS] [--read-bytes N] [--tls-verify strict|accept] [--tls-fingerprint FP] [--json]"}},
            {{"name", "tunnel"}, {"usage", "paniterm tunnel <target> <-L [bind:]lp:th:tp | -D [bind:]lp> [--duration-ms MS] [ssh flags...] [--json]"}},
        }},
    };
}

std::string HelpText() {
    return
        "Paniterm CLI v" + std::string(kPanitermVersion) + " (GUI launches when invoked with no arguments)\n\n"
        "Commands:\n"
        "  paniterm version [--json]\n"
        "  paniterm host list|show|remove ... [--json]\n"
        "  paniterm discover serial|containers|wsl|keys|known-hosts [--json]\n"
        "  paniterm exec <target> <command> [ssh flags...] [--json]\n"
        "  paniterm sftp ls|realpath|get|put|mkdir|rm|mv <target> ... [--json]\n"
        "  paniterm send <target-or-uri> <payload> [--hex] [--crlf] [--wait-ms MS] [--json]\n"
        "  paniterm tunnel <target> -L [bind:]lp:th:tp | -D [bind:]lp [--duration-ms MS] [--json]\n\n"
        "Common SSH Flags:\n"
        "  -u, --user <user>        -p, --port <port>       -i, --key <path>\n"
        "  -J, --jump <host-id>     --password-env <VAR>    --passphrase-env <VAR>\n"
        "  --host-key <strict|tofu|accept>  --trust-fingerprint <SHA256:...>\n"
        "  --hosts-file <path>      --known-hosts <path>    --timeout <ms>\n"
        "  --json                   Structured JSON output for automation/AI\n"
        "  --gui [--debug]          Launch GUI (--debug / --allow-multiple skips single-instance)\n";
}

} // namespace

int HandleHelpCommand(const CliIo& io, CliFormat fmt) {
    if (fmt == CliFormat::Json) return EmitJsonOk(io, HelpSchemaJson());
    WriteOut(io, HelpText());
    return 0;
}

int HandleVersionCommand(const CliIo& io, CliFormat fmt) {
    if (fmt == CliFormat::Json) {
        return EmitJsonOk(io, {
            {"name", "paniterm"},
            {"version", kPanitermVersion},
            {"libssh2_version", pssh::Libssh2Version()},
        });
    }
    WriteOut(io, "paniterm " + std::string(kPanitermVersion) + " (libssh2 " + pssh::Libssh2Version() + ")\n");
    return 0;
}

int HandleHostCommand(std::span<const std::string_view> args, const CliIo& io, CliFormat fmt) {
    if (args.empty()) return EmitError(io, fmt, "invalid_args", "Usage: paniterm host <list|show|remove>");
    const std::string_view sub = args[0];
    std::filesystem::path hosts_file = ps::DefaultHostsFilePath();
    std::string group;
    std::string query;
    std::vector<std::string_view> pos;

    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto a = args[i];
        if (a == "--json" || a == "-j") fmt = CliFormat::Json;
        else if (a == "--hosts-file") {
            if (i + 1 >= args.size()) return EmitError(io, fmt, "invalid_flag", "Missing value for --hosts-file");
            hosts_file = mcpplibs::os::fs::from_utf8(args[++i]);
        } else if (a == "--group") {
            if (i + 1 >= args.size()) return EmitError(io, fmt, "invalid_flag", "Missing value for --group");
            group = std::string(args[++i]);
        } else if (a == "--query") {
            if (i + 1 >= args.size()) return EmitError(io, fmt, "invalid_flag", "Missing value for --query");
            query = std::string(args[++i]);
        } else if (a.starts_with("-")) return EmitError(io, fmt, "invalid_flag", "Unknown flag: " + std::string(a));
        else pos.push_back(a);
    }

    auto hosts = ps::LoadSavedHosts(hosts_file);
    if (sub == "list") {
        nlohmann::json arr = nlohmann::json::array();
        std::string text;
        for (const auto& h : hosts) {
            if (!ps::HostMatchesFilter(h, query, group)) continue;
            arr.push_back(HostToJson(h));
            text += h.id + "  [" + std::string(ProtocolName(h.protocol)) + "]  " + h.name + "\n";
        }
        if (fmt == CliFormat::Json) {
            return EmitJsonOk(io, {{"hosts_file", mcpplibs::os::fs::utf8(hosts_file)}, {"hosts", std::move(arr)}});
        }
        WriteOut(io, text);
        return 0;
    }
    if (sub == "show") {
        if (pos.empty()) return EmitError(io, fmt, "invalid_args", "Usage: paniterm host show <id-or-name>");
        const auto* h = FindSavedHost(hosts, pos[0]);
        if (!h) return EmitError(io, fmt, "not_found", "Host not found: " + std::string(pos[0]));
        if (fmt == CliFormat::Json) return EmitJsonOk(io, {{"host", HostToJson(*h)}});
        WriteOut(io, HostToJson(*h).dump(2) + "\n");
        return 0;
    }
    if (sub == "remove") {
        if (pos.empty()) return EmitError(io, fmt, "invalid_args", "Usage: paniterm host remove <id-or-name>");
        const auto* h = FindSavedHost(hosts, pos[0]);
        if (!h) return EmitError(io, fmt, "not_found", "Host not found: " + std::string(pos[0]));
        const std::string removed_id = h->id;
        std::erase_if(hosts, [&](const ps::SavedHost& item) { return item.id == removed_id; });
        if (!ps::SaveHostsToFile(hosts, hosts_file)) {
            return EmitError(io, fmt, "io_error", "Failed to save hosts file");
        }
        if (fmt == CliFormat::Json) return EmitJsonOk(io, {{"removed_id", removed_id}});
        WriteOut(io, "Removed " + removed_id + "\n");
        return 0;
    }
    return EmitError(io, fmt, "invalid_args", "Unknown host subcommand: " + std::string(sub));
}

int HandleDiscoverCommand(std::span<const std::string_view> args, const CliIo& io, CliFormat fmt) {
    if (args.empty()) {
        return EmitError(io, fmt, "invalid_args", "Usage: paniterm discover <serial|containers|wsl|keys|known-hosts>");
    }
    const std::string_view sub = args[0];
    std::filesystem::path ssh_dir = pssh::DefaultSshDir();
    std::filesystem::path kh_path = pssh::DefaultKnownHostsPath();
    for (std::size_t i = 1; i < args.size(); ++i) {
        const auto a = args[i];
        if (a == "--json" || a == "-j") fmt = CliFormat::Json;
        else if (a == "--ssh-dir") {
            if (i + 1 >= args.size()) return EmitError(io, fmt, "invalid_flag", "Missing value for --ssh-dir");
            ssh_dir = mcpplibs::os::fs::from_utf8(args[++i]);
        } else if (a == "--known-hosts") {
            if (i + 1 >= args.size()) return EmitError(io, fmt, "invalid_flag", "Missing value for --known-hosts");
            kh_path = mcpplibs::os::fs::from_utf8(args[++i]);
        } else return EmitError(io, fmt, "invalid_flag", "Unknown flag: " + std::string(a));
    }

    if (sub == "serial") {
        const auto ports = pt::DiscoverSerialPorts();
        nlohmann::json arr = nlohmann::json::array();
        std::string text;
        for (const auto& p : ports) {
            arr.push_back({{"path", p.path}, {"label", p.label}});
            text += p.path + "\n";
        }
        if (fmt == CliFormat::Json) return EmitJsonOk(io, {{"ports", std::move(arr)}});
        WriteOut(io, text);
        return 0;
    }
    if (sub == "containers") {
        const auto list = pt::DiscoverContainers();
        nlohmann::json arr = nlohmann::json::array();
        std::string text;
        for (const auto& c : list) {
            const std::string rt = c.runtime == pt::ContainerRuntime::Podman ? "podman" : "docker";
            arr.push_back({{"runtime", rt}, {"id", c.id}, {"name", c.name}, {"image", c.image}, {"status", c.status}});
            text += rt + "  " + c.name + "  (" + c.image + ")  " + c.status + "\n";
        }
        if (fmt == CliFormat::Json) return EmitJsonOk(io, {{"containers", std::move(arr)}});
        WriteOut(io, text);
        return 0;
    }
    if (sub == "wsl") {
        const auto distros = pt::DiscoverWslDistros();
        nlohmann::json arr = nlohmann::json::array();
        std::string text;
        for (const auto& d : distros) {
            arr.push_back(d);
            text += d + "\n";
        }
        if (fmt == CliFormat::Json) return EmitJsonOk(io, {{"distros", std::move(arr)}});
        WriteOut(io, text);
        return 0;
    }
    if (sub == "keys") {
        const auto keys = pssh::DiscoverSshKeys(ssh_dir);
        nlohmann::json arr = nlohmann::json::array();
        std::string text;
        for (const auto& k : keys) {
            arr.push_back({
                {"name", k.name},
                {"private_path", k.has_private ? mcpplibs::os::fs::utf8(k.private_path) : std::string{}},
                {"public_path", k.has_public ? mcpplibs::os::fs::utf8(k.public_path) : std::string{}},
                {"key_type", k.key_type},
                {"fingerprint", k.fingerprint},
                {"comment", k.comment},
            });
            text += k.name + "  " + k.key_type + "  " + k.fingerprint + "\n";
        }
        if (fmt == CliFormat::Json) return EmitJsonOk(io, {{"keys", std::move(arr)}});
        WriteOut(io, text);
        return 0;
    }
    if (sub == "known-hosts") {
        const auto entries = pssh::ListKnownHosts(kh_path);
        nlohmann::json arr = nlohmann::json::array();
        std::string text;
        for (const auto& e : entries) {
            arr.push_back({
                {"index", e.index},
                {"host_pattern", e.host_pattern},
                {"key_type", e.key_type},
                {"key_prefix", e.key_prefix},
                {"sha256_fingerprint", e.sha256_fingerprint},
            });
            text += std::to_string(e.index) + "  " + e.host_pattern + "  " + e.key_type + "\n";
        }
        if (fmt == CliFormat::Json) return EmitJsonOk(io, {{"known_hosts", std::move(arr)}});
        WriteOut(io, text);
        return 0;
    }
    return EmitError(io, fmt, "invalid_args", "Unknown discover target: " + std::string(sub));
}

// 将任意原始字节清洗为合法 UTF-8，避免二进制响应导致 nlohmann::json::dump 抛异常
std::string SanitizeUtf8ForJson(std::span<const std::byte> data) {
    std::string out;
    out.reserve(data.size());
    std::size_t i = 0;
    while (i < data.size()) {
        const auto b0 = static_cast<unsigned char>(data[i]);
        if (b0 <= 0x7FU) {
            out.push_back(static_cast<char>(b0));
            ++i;
            continue;
        }
        auto is_cont = [&](std::size_t idx) noexcept -> bool {
            return idx < data.size() && (static_cast<unsigned char>(data[idx]) & 0xC0U) == 0x80U;
        };
        if ((b0 & 0xE0U) == 0xC0U && is_cont(i + 1)) {
            const auto b1 = static_cast<unsigned char>(data[i + 1]);
            const std::uint32_t cp = ((b0 & 0x1FU) << 6U) | (b1 & 0x3FU);
            if (cp >= 0x80U) {
                out.push_back(static_cast<char>(b0));
                out.push_back(static_cast<char>(b1));
                i += 2;
                continue;
            }
        } else if ((b0 & 0xF0U) == 0xE0U && is_cont(i + 1) && is_cont(i + 2)) {
            const auto b1 = static_cast<unsigned char>(data[i + 1]);
            const auto b2 = static_cast<unsigned char>(data[i + 2]);
            const std::uint32_t cp = ((b0 & 0x0FU) << 12U) | ((b1 & 0x3FU) << 6U) | (b2 & 0x3FU);
            if (cp >= 0x800U && (cp < 0xD800U || cp > 0xDFFFU)) {
                out.push_back(static_cast<char>(b0));
                out.push_back(static_cast<char>(b1));
                out.push_back(static_cast<char>(b2));
                i += 3;
                continue;
            }
        } else if ((b0 & 0xF8U) == 0xF0U && is_cont(i + 1) && is_cont(i + 2) && is_cont(i + 3)) {
            const auto b1 = static_cast<unsigned char>(data[i + 1]);
            const auto b2 = static_cast<unsigned char>(data[i + 2]);
            const auto b3 = static_cast<unsigned char>(data[i + 3]);
            const std::uint32_t cp =
                ((b0 & 0x07U) << 18U) | ((b1 & 0x3FU) << 12U) | ((b2 & 0x3FU) << 6U) | (b3 & 0x3FU);
            if (cp >= 0x10000U && cp <= 0x10FFFFU) {
                out.push_back(static_cast<char>(b0));
                out.push_back(static_cast<char>(b1));
                out.push_back(static_cast<char>(b2));
                out.push_back(static_cast<char>(b3));
                i += 4;
                continue;
            }
        }
        out.append("\xEF\xBF\xBD");
        ++i;
    }
    return out;
}

} // namespace paniterm::cli::detail
