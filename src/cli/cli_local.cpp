module paniterm.cli;

import std;
import nlohmann.json;
import mcpplibs.os;
import huxerui;
import DeviceIO;
import paniterm.ssh;
import paniterm.hosts;
import paniterm.credentials;
import paniterm.transport;

namespace paniterm::cli::detail {

namespace ps = paniterm::session;
namespace pssh = paniterm::ssh;
namespace pt = paniterm::transport;

namespace {

constexpr const char* kPanitermVersion = "0.2.7";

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
    WriteOut(io, body.dump(2, ' ', false, nlohmann::json::error_handler_t::replace) + "\n");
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
        WriteOut(io, body.dump(2, ' ', false, nlohmann::json::error_handler_t::replace) + "\n");
    } else {
        WriteErr(io, std::string("error [") + std::string(code) + "]: " + std::string(message) + "\n");
    }
    return 1;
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

// 管理会话元数据，先保存移除会话后的清单，再删凭据，删密失败时尝试恢复原清单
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

    const auto loaded = ps::LoadSavedHostsDetailed(hosts_file);
    if (loaded.parse_failed) {
        return EmitError(
            io, fmt, "corrupt_hosts_file",
            loaded.error.empty() ? "Saved hosts file is malformed" : loaded.error);
    }
    auto hosts = loaded.hosts;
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
        WriteOut(io, HostToJson(*h).dump(2, ' ', false, nlohmann::json::error_handler_t::replace) + "\n");
        return 0;
    }
    if (sub == "remove") {
        if (pos.empty()) return EmitError(io, fmt, "invalid_args", "Usage: paniterm host remove <id-or-name>");
        const auto* h = FindSavedHost(hosts, pos[0]);
        if (!h) return EmitError(io, fmt, "not_found", "Host not found: " + std::string(pos[0]));
        const std::string removed_id = h->id;
        auto remaining = ps::RemoveSavedHost(hosts, removed_id, hosts_file);
        if (!remaining) return EmitError(io, fmt, "io_error", remaining.error());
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
        return RunCliDeviceTaskSync(
            [&io, fmt](
                const huxerui::TaskScope&,
                std::shared_ptr<huxerui::deviceio::Serial> serial) -> huxerui::Task<int> {
                auto res = co_await pt::DiscoverSerialPortsAsync(std::move(serial));
                if (!res.Succeeded()) {
                    co_return EmitError(io, fmt, "discover_failed", res.Error().message);
                }
                nlohmann::json arr = nlohmann::json::array();
                std::string text;
                for (const auto& p : res.Value()) {
                    arr.push_back({{"path", p.path}, {"label", p.label}});
                    text += p.path + "\n";
                }
                if (fmt == CliFormat::Json) co_return EmitJsonOk(io, {{"ports", std::move(arr)}});
                WriteOut(io, text);
                co_return 0;
            });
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

} // namespace paniterm::cli::detail
