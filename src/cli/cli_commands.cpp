module;

#include <cstdlib>

module paniterm.cli;

import std;
import nlohmann.json;
import mcpplibs.os;
import huxerui;
import huxerui.terminal;
import paniterm.ssh;
import paniterm.hosts;
import paniterm.settings;
import paniterm.transport;

namespace paniterm::cli {

namespace ht = huxerui::terminal;
namespace ps = paniterm::session;
namespace pssh = paniterm::ssh;
namespace pt = paniterm::transport;

namespace {

std::optional<std::uint16_t> ParsePortArg(std::string_view text) {
    if (text.empty()) return std::nullopt;
    unsigned long v = 0;
    for (char ch : text) {
        if (ch < '0' || ch > '9') return std::nullopt;
        v = v * 10 + static_cast<unsigned long>(ch - '0');
        if (v > 65535) return std::nullopt;
    }
    return v == 0 ? std::nullopt : std::optional<std::uint16_t>(static_cast<std::uint16_t>(v));
}

std::optional<int> ParseIntArg(std::string_view text) {
    if (text.empty()) return std::nullopt;
    long long v = 0;
    bool neg = false;
    std::size_t i = 0;
    if (text[0] == '-') {
        neg = true;
        i = 1;
        if (i >= text.size()) return std::nullopt;
    }
    for (; i < text.size(); ++i) {
        if (text[i] < '0' || text[i] > '9') return std::nullopt;
        v = v * 10 + (text[i] - '0');
        if (v > 86'400'000LL) return std::nullopt;
    }
    return static_cast<int>(neg ? -v : v);
}

std::string_view SftpKindName(pssh::SftpEntryKind k) noexcept {
    switch (k) {
        case pssh::SftpEntryKind::File: return "file";
        case pssh::SftpEntryKind::Directory: return "dir";
        case pssh::SftpEntryKind::Symlink: return "symlink";
        case pssh::SftpEntryKind::Other: return "other";
    }
    return "other";
}

void WriteOut(const CliIo& io, std::string_view s) {
    if (io.write_out) io.write_out(s);
}

void WriteErr(const CliIo& io, std::string_view s) {
    if (io.write_err) io.write_err(s);
}

int EmitJsonOk(const CliIo& io, nlohmann::json body, int exit_code = 0, bool compact_line = false) {
    body["ok"] = true;
    const int indent = compact_line ? -1 : 2;
    WriteOut(io, body.dump(indent, ' ', false, nlohmann::json::error_handler_t::replace) + "\n");
    return exit_code;
}

int EmitError(
    const CliIo& io,
    CliFormat fmt,
    std::string_view code,
    std::string_view message,
    nlohmann::json extra = nlohmann::json::object(),
    int exit_code = 1,
    bool compact_line = false) {
    if (fmt == CliFormat::Json) {
        extra["ok"] = false;
        extra["code"] = std::string(code);
        extra["error"] = std::string(message);
        const int indent = compact_line ? -1 : 2;
        WriteOut(io, extra.dump(indent, ' ', false, nlohmann::json::error_handler_t::replace) + "\n");
    } else {
        WriteErr(io, std::string("error [") + std::string(code) + "]: " + std::string(message) + "\n");
    }
    return exit_code;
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

struct CommonSshFlags {
    CliFormat fmt = CliFormat::Text;
    std::optional<std::filesystem::path> hosts_file;
    std::optional<std::filesystem::path> known_hosts;
    std::optional<std::string> user;
    std::optional<std::uint16_t> port;
    std::optional<std::string> key_path;
    std::optional<std::string> password_env;
    std::optional<std::string> passphrase_env;
    std::optional<std::string> jump_host_id;
    std::optional<int> timeout_ms;
    HostKeyPolicy host_key_policy = HostKeyPolicy::Strict;
    std::optional<std::string> trust_fingerprint;
};

struct SshTargetResolution {
    bool ok = false;
    std::string error_code = "invalid_args";
    std::string error_message;
    pssh::HostConfig config;
};

SshTargetResolution ResolveSshConfig(
    std::string_view target,
    const CommonSshFlags& flags,
    const ps::AppSettings& settings) {
    SshTargetResolution res;
    const auto hpath = flags.hosts_file.value_or(ps::DefaultHostsFilePath());
    const auto all_hosts = ps::LoadSavedHosts(hpath);
    const ParsedTarget parsed = ParseTargetSpec(target);

    pssh::HostConfig cfg;
    cfg.connect_timeout_ms = flags.timeout_ms.value_or(settings.connect_timeout_ms);
    // --host-key accept 为临时放行，不写入 known_hosts 防止篡改或污染本机信任库
    cfg.persist_trusted_host_key = (flags.host_key_policy != HostKeyPolicy::Accept);
    if (flags.known_hosts.has_value()) cfg.known_hosts_path = *flags.known_hosts;

    std::string self_id;
    std::string jump_id = flags.jump_host_id.value_or(std::string{});

    if (parsed.scheme == TargetScheme::Ssh) {
        cfg.host = parsed.host;
        cfg.port = parsed.port == 0 ? settings.default_port : parsed.port;
        cfg.username = parsed.user.empty() ? settings.default_username : parsed.user;
    } else if (parsed.scheme == TargetScheme::SavedOrHost) {
        if (const ps::SavedHost* saved = FindSavedHost(all_hosts, target)) {
            if (saved->protocol != ps::SessionProtocol::Ssh && saved->protocol != ps::SessionProtocol::Sftp) {
                res.error_code = "protocol_mismatch";
                res.error_message = "Saved session '" + std::string(target) + "' is not an SSH/SFTP host";
                return res;
            }
            self_id = saved->id;
            cfg.host = saved->host;
            cfg.port = saved->port;
            cfg.username = saved->username;
            cfg.auth = saved->auth;
            cfg.private_key_path = saved->private_key_path;
            if (jump_id.empty()) jump_id = saved->jump_host_id;
        } else {
            cfg.host = std::string(target);
            cfg.port = settings.default_port;
            cfg.username = settings.default_username;
        }
    } else {
        res.error_code = "invalid_target";
        res.error_message = "Expected SSH target (saved host, user@host[:port], or ssh://...)";
        return res;
    }

    if (flags.user.has_value()) cfg.username = *flags.user;
    if (flags.port.has_value()) cfg.port = *flags.port;
    if (flags.key_path.has_value()) {
        cfg.private_key_path = *flags.key_path;
        cfg.auth = pssh::AuthMethod::PublicKey;
    }
    if (flags.password_env.has_value()) {
        const auto pw = ReadEnvVar(*flags.password_env);
        if (!pw.has_value()) {
            res.error_code = "missing_env";
            res.error_message = "Environment variable not set: " + *flags.password_env;
            return res;
        }
        cfg.password = *pw;
    }
    if (flags.passphrase_env.has_value()) {
        const auto pp = ReadEnvVar(*flags.passphrase_env);
        if (!pp.has_value()) {
            res.error_code = "missing_env";
            res.error_message = "Environment variable not set: " + *flags.passphrase_env;
            return res;
        }
        cfg.passphrase = *pp;
    }

    if (!jump_id.empty()) {
        const auto jres = ps::ResolveJumpChain(all_hosts, jump_id, self_id);
        if (!jres.ok) {
            res.error_code = "invalid_jump_host";
            res.error_message = jres.error;
            return res;
        }
        for (const auto& hop : jres.hops) {
            cfg.jump_hosts.push_back(pssh::JumpHopConfig{
                .host = hop.host,
                .port = hop.port,
                .username = hop.username,
                .auth = hop.auth,
                .private_key_path = hop.private_key_path,
                .known_hosts_path = cfg.known_hosts_path,
                .persist_trusted_host_key = cfg.persist_trusted_host_key,
                .connect_timeout_ms = cfg.connect_timeout_ms,
            });
        }
    }

    if (const auto valid = pssh::ValidateHostConfig(cfg); !valid.ok) {
        res.error_code = "invalid_config";
        res.error_message = valid.error;
        return res;
    }
    res.ok = true;
    res.config = std::move(cfg);
    return res;
}

struct HostKeyAudit {
    std::optional<pssh::HostKeyChallenge> rejected_challenge;
};

pssh::HostKeyConfirmFn MakeHostKeyCallback(
    const CommonSshFlags& flags,
    std::shared_ptr<HostKeyAudit> audit) {
    return [policy = flags.host_key_policy,
            trust_fp = flags.trust_fingerprint,
            audit](pssh::HostKeyChallenge challenge) -> huxerui::Task<bool> {
        if (trust_fp.has_value() && challenge.sha256_fingerprint == *trust_fp) {
            co_return true;
        }
        if (policy == HostKeyPolicy::Accept) {
            co_return true;
        }
        if (policy == HostKeyPolicy::Tofu && !challenge.mismatch) {
            co_return true;
        }
        audit->rejected_challenge = std::move(challenge);
        co_return false;
    };
}

int ReportHostKeyOrSshFailure(
    const CliIo& io,
    CliFormat fmt,
    const ht::TerminalError& err,
    const std::shared_ptr<HostKeyAudit>& audit) {
    if (audit && audit->rejected_challenge.has_value()) {
        const auto& ch = *audit->rejected_challenge;
        return EmitError(
            io,
            fmt,
            ch.mismatch ? "host_key_mismatch" : "host_key_untrusted",
            err.message,
            {
                {"host", ch.host},
                {"port", ch.port},
                {"key_type", ch.key_type},
                {"sha256_fingerprint", ch.sha256_fingerprint},
                {"mismatch", ch.mismatch},
            });
    }
    return EmitError(io, fmt, "ssh_failed", err.message);
}

bool ConsumeCommonSshFlag(
    std::span<const std::string_view> args,
    std::size_t& i,
    CommonSshFlags& flags,
    std::string& err_out,
    bool allow_short_flags = true) {
    const std::string_view a = args[i];
    if (!allow_short_flags && a.size() == 2 && a[0] == '-' && a[1] != '-') {
        return false;
    }
    auto need_next = [&](std::string_view flag_name) -> std::optional<std::string_view> {
        if (i + 1 >= args.size()) {
            err_out = "Missing value for " + std::string(flag_name);
            return std::nullopt;
        }
        return args[++i];
    };
    if (a == "--json" || (allow_short_flags && a == "-j")) { flags.fmt = CliFormat::Json; return true; }
    if (a == "--hosts-file") {
        if (const auto v = need_next(a)) flags.hosts_file = mcpplibs::os::fs::from_utf8(*v);
        return true;
    }
    if (a == "--known-hosts") {
        if (const auto v = need_next(a)) flags.known_hosts = mcpplibs::os::fs::from_utf8(*v);
        return true;
    }
    if ((allow_short_flags && a == "-u") || a == "--user") {
        if (const auto v = need_next(a)) flags.user = std::string(*v);
        return true;
    }
    if ((allow_short_flags && a == "-p") || a == "--port") {
        if (const auto v = need_next(a)) {
            const auto p = ParsePortArg(*v);
            if (!p) err_out = "Invalid port: " + std::string(*v);
            else flags.port = *p;
        }
        return true;
    }
    if ((allow_short_flags && a == "-i") || a == "--key") {
        if (const auto v = need_next(a)) flags.key_path = std::string(*v);
        return true;
    }
    if (a == "--password-env") {
        if (const auto v = need_next(a)) flags.password_env = std::string(*v);
        return true;
    }
    if (a == "--passphrase-env") {
        if (const auto v = need_next(a)) flags.passphrase_env = std::string(*v);
        return true;
    }
    if ((allow_short_flags && a == "-J") || a == "--jump") {
        if (const auto v = need_next(a)) flags.jump_host_id = std::string(*v);
        return true;
    }
    if (a == "--timeout") {
        if (const auto v = need_next(a)) {
            const auto ms = ParseIntArg(*v);
            if (!ms || *ms < 100) err_out = "Invalid timeout ms: " + std::string(*v);
            else flags.timeout_ms = *ms;
        }
        return true;
    }
    if (a == "--host-key") {
        if (const auto v = need_next(a)) {
            if (*v == "strict") flags.host_key_policy = HostKeyPolicy::Strict;
            else if (*v == "tofu") flags.host_key_policy = HostKeyPolicy::Tofu;
            else if (*v == "accept") flags.host_key_policy = HostKeyPolicy::Accept;
            else err_out = "Invalid --host-key policy (expected strict|tofu|accept)";
        }
        return true;
    }
    if (a == "--trust-fingerprint") {
        if (const auto v = need_next(a)) flags.trust_fingerprint = std::string(*v);
        return true;
    }
    return false;
}

int HandleExecCommand(std::span<const std::string_view> args, const CliIo& io, CliFormat initial_fmt) {
    CommonSshFlags flags{.fmt = initial_fmt};
    std::vector<std::string_view> pos;
    bool after_dashdash = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (!after_dashdash && args[i] == "--") { after_dashdash = true; continue; }
        if (!after_dashdash) {
            std::string err;
            // 远端命令开始后不再截获短参数，避免误吞 id -u / ls -p 等远端命令选项
            const bool allow_short = pos.size() < 2;
            if (ConsumeCommonSshFlag(args, i, flags, err, allow_short)) {
                if (!err.empty()) return EmitError(io, flags.fmt, "invalid_flag", err);
                continue;
            }
            if (args[i].starts_with("-") && pos.size() < 2) {
                return EmitError(io, flags.fmt, "invalid_flag", "Unknown flag: " + std::string(args[i]));
            }
        }
        pos.push_back(args[i]);
    }
    if (pos.size() < 2) {
        return EmitError(io, flags.fmt, "invalid_args", "Usage: paniterm exec <target> <command>");
    }
    const auto settings = ps::LoadAppSettings();
    const auto target = ResolveSshConfig(pos[0], flags, settings);
    if (!target.ok) return EmitError(io, flags.fmt, target.error_code, target.error_message);

    std::string cmd;
    for (std::size_t k = 1; k < pos.size(); ++k) {
        if (k > 1) cmd.push_back(' ');
        cmd.append(pos[k]);
    }

    auto audit = std::make_shared<HostKeyAudit>();
    return RunCliTaskSync([&, cfg = target.config, cmd = std::move(cmd)](const huxerui::TaskScope&) mutable -> huxerui::Task<int> {
        auto res = co_await pssh::ExecSshCommandAsync({
            .config = std::move(cfg),
            .command = std::move(cmd),
            .on_host_key = MakeHostKeyCallback(flags, audit),
        });
        if (!res.Succeeded()) {
            co_return ReportHostKeyOrSshFailure(io, flags.fmt, res.Error(), audit);
        }
        const auto& out = res.Value();
        const int effective_exit = (!out.exit_signal.empty() && out.exit_code == 0) ? 128 : out.exit_code;
        if (flags.fmt == CliFormat::Json) {
            co_return EmitJsonOk(io, {
                {"exit_code", out.exit_code},
                {"exit_signal", out.exit_signal},
                {"stdout", out.stdout_text},
                {"stderr", out.stderr_text},
            }, effective_exit);
        }
        if (!out.stdout_text.empty()) WriteOut(io, out.stdout_text);
        if (!out.stderr_text.empty()) WriteErr(io, out.stderr_text);
        co_return effective_exit;
    });
}

int HandleSftpCommand(std::span<const std::string_view> args, const CliIo& io, CliFormat initial_fmt) {
    if (args.empty()) {
        return EmitError(io, initial_fmt, "invalid_args", "Usage: paniterm sftp <ls|realpath|get|put|mkdir|rm|mv> <target> ...");
    }
    const std::string_view sub = args[0];
    CommonSshFlags flags{.fmt = initial_fmt};
    bool is_dir = false;
    bool after_dashdash = false;
    std::vector<std::string_view> pos;
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (!after_dashdash && args[i] == "--") { after_dashdash = true; continue; }
        if (!after_dashdash) {
            if (args[i] == "--dir") { is_dir = true; continue; }
            std::string err;
            if (ConsumeCommonSshFlag(args, i, flags, err)) {
                if (!err.empty()) return EmitError(io, flags.fmt, "invalid_flag", err);
                continue;
            }
            if (args[i].starts_with("-")) return EmitError(io, flags.fmt, "invalid_flag", "Unknown flag: " + std::string(args[i]));
        }
        pos.push_back(args[i]);
    }
    if (sub != "realpath" && sub != "ls" && sub != "get" && sub != "put" &&
        sub != "mkdir" && sub != "rm" && sub != "mv") {
        return EmitError(io, flags.fmt, "invalid_args", "Unknown sftp subcommand: " + std::string(sub));
    }
    if (pos.empty()) return EmitError(io, flags.fmt, "invalid_args", "Missing target host");

    const std::size_t min_args =
        (sub == "get" || sub == "put" || sub == "mv") ? 3 : ((sub == "mkdir" || sub == "rm") ? 2 : 1);
    if (pos.size() < min_args) {
        return EmitError(io, flags.fmt, "invalid_args", "Insufficient arguments for sftp " + std::string(sub));
    }

    const auto settings = ps::LoadAppSettings();
    auto target = ResolveSshConfig(pos[0], flags, settings);
    if (!target.ok) return EmitError(io, flags.fmt, target.error_code, target.error_message);
    target.config.open_terminal_channel = false;

    auto audit = std::make_shared<HostKeyAudit>();
    return RunCliTaskSync([&, cfg = std::move(target.config), pos, sub, is_dir](const huxerui::TaskScope&) mutable -> huxerui::Task<int> {
        auto conn_res = co_await pssh::ConnectSshAsync({
            .config = std::move(cfg),
            .on_host_key = MakeHostKeyCallback(flags, audit),
        });
        if (!conn_res.Succeeded()) {
            co_return ReportHostKeyOrSshFailure(io, flags.fmt, conn_res.Error(), audit);
        }
        auto conn = std::move(conn_res).Value();
        auto close_all = [&]() -> huxerui::Task<void> {
            if (conn.sftp) (void)co_await conn.sftp->CloseAsync();
            if (conn.tunnels) (void)co_await conn.tunnels->CloseAsync();
        };

        int rc = 0;
        if (sub == "realpath") {
            const std::string path = pos.size() >= 2 ? std::string(pos[1]) : std::string(".");
            auto r = co_await conn.sftp->RealPathAsync(path);
            if (!r.Succeeded()) {
                rc = EmitError(io, flags.fmt, "sftp_failed", r.Error().message);
            } else if (flags.fmt == CliFormat::Json) {
                rc = EmitJsonOk(io, {{"path", r.Value()}});
            } else {
                WriteOut(io, r.Value() + "\n");
            }
        } else if (sub == "ls") {
            std::string path = pos.size() >= 2 ? std::string(pos[1]) : std::string(".");
            if (path == ".") {
                auto rp = co_await conn.sftp->RealPathAsync(".");
                if (rp.Succeeded() && !rp.Value().empty()) path = rp.Value();
            }
            auto r = co_await conn.sftp->ListDirAsync(path);
            if (!r.Succeeded()) {
                rc = EmitError(io, flags.fmt, "sftp_failed", r.Error().message);
            } else if (flags.fmt == CliFormat::Json) {
                nlohmann::json arr = nlohmann::json::array();
                for (const auto& e : r.Value()) {
                    arr.push_back({
                        {"name", e.name},
                        {"full_path", e.full_path},
                        {"kind", SftpKindName(e.kind)},
                        {"size", e.size},
                        {"mtime", e.mtime},
                        {"permissions", e.permissions},
                    });
                }
                rc = EmitJsonOk(io, {{"path", path}, {"entries", std::move(arr)}});
            } else {
                for (const auto& e : r.Value()) {
                    WriteOut(io, std::string(SftpKindName(e.kind)) + "\t" + std::to_string(e.size) + "\t" + e.name + "\n");
                }
            }
        } else if (sub == "get") {
            auto r = co_await conn.sftp->DownloadFileAsync(std::string(pos[1]), huxerui::File(pos[2]));
            if (!r.Succeeded()) {
                rc = EmitError(io, flags.fmt, "sftp_failed", r.Error().message);
            } else if (flags.fmt == CliFormat::Json) {
                rc = EmitJsonOk(io, {{"remote_path", std::string(pos[1])}, {"local_path", std::string(pos[2])}, {"bytes", r.Value()}});
            } else {
                WriteOut(io, "Downloaded " + std::to_string(r.Value()) + " bytes\n");
            }
        } else if (sub == "put") {
            auto r = co_await conn.sftp->UploadLocalPathAsync(std::string(pos[1]), std::string(pos[2]));
            if (!r.Succeeded()) {
                rc = EmitError(io, flags.fmt, "sftp_failed", r.Error().message);
            } else if (flags.fmt == CliFormat::Json) {
                rc = EmitJsonOk(io, {{"local_path", std::string(pos[1])}, {"remote_path", std::string(pos[2])}, {"bytes", r.Value()}});
            } else {
                WriteOut(io, "Uploaded " + std::to_string(r.Value()) + " bytes\n");
            }
        } else if (sub == "mkdir") {
            auto r = co_await conn.sftp->MkdirAsync(std::string(pos[1]));
            if (!r.Succeeded()) rc = EmitError(io, flags.fmt, "sftp_failed", r.Error().message);
            else if (flags.fmt == CliFormat::Json) rc = EmitJsonOk(io, {{"created", std::string(pos[1])}});
        } else if (sub == "rm") {
            auto r = co_await conn.sftp->RemoveAsync(std::string(pos[1]), is_dir);
            if (!r.Succeeded()) rc = EmitError(io, flags.fmt, "sftp_failed", r.Error().message);
            else if (flags.fmt == CliFormat::Json) rc = EmitJsonOk(io, {{"removed", std::string(pos[1])}});
        } else if (sub == "mv") {
            auto r = co_await conn.sftp->RenameAsync(std::string(pos[1]), std::string(pos[2]));
            if (!r.Succeeded()) rc = EmitError(io, flags.fmt, "sftp_failed", r.Error().message);
            else if (flags.fmt == CliFormat::Json) rc = EmitJsonOk(io, {{"old_path", std::string(pos[1])}, {"new_path", std::string(pos[2])}});
        } else {
            rc = EmitError(io, flags.fmt, "invalid_args", "Unknown sftp subcommand: " + std::string(sub));
        }

        co_await close_all();
        co_return rc;
    });
}

int HandleSendCommand(std::span<const std::string_view> args, const CliIo& io, CliFormat fmt) {
    std::filesystem::path hosts_file = ps::DefaultHostsFilePath();
    bool hex_mode = false;
    bool crlf = false;
    bool crlf_set = false;
    bool local_echo = false;
    bool local_echo_set = false;
    int wait_ms = 1000;
    std::size_t max_bytes = 65536;
    TlsVerifyPolicy tls_policy = TlsVerifyPolicy::Strict;
    bool tls_policy_set = false;
    std::optional<std::string> tls_fp;
    int timeout_ms = 10'000;
    bool after_dashdash = false;
    std::vector<std::string_view> pos;

    for (std::size_t i = 0; i < args.size(); ++i) {
        const auto a = args[i];
        if (!after_dashdash && a == "--") { after_dashdash = true; continue; }
        if (!after_dashdash) {
            if (a == "--json" || a == "-j") { fmt = CliFormat::Json; continue; }
            if (a == "--hex") { hex_mode = true; continue; }
            if (a == "--crlf") { crlf = true; crlf_set = true; continue; }
            if (a == "--local-echo") { local_echo = true; local_echo_set = true; continue; }
            if (a == "--hosts-file") {
                if (i + 1 >= args.size()) return EmitError(io, fmt, "invalid_flag", "Missing value for --hosts-file");
                hosts_file = mcpplibs::os::fs::from_utf8(args[++i]);
                continue;
            }
            if (a == "--wait-ms") {
                if (i + 1 >= args.size()) return EmitError(io, fmt, "invalid_flag", "Missing value for --wait-ms");
                const auto ms = ParseIntArg(args[++i]);
                if (!ms || *ms < 0) return EmitError(io, fmt, "invalid_flag", "Invalid --wait-ms");
                wait_ms = *ms;
                continue;
            }
            if (a == "--read-bytes") {
                if (i + 1 >= args.size()) return EmitError(io, fmt, "invalid_flag", "Missing value for --read-bytes");
                const auto n = ParseIntArg(args[++i]);
                if (!n || *n <= 0) return EmitError(io, fmt, "invalid_flag", "Invalid --read-bytes");
                max_bytes = static_cast<std::size_t>(*n);
                continue;
            }
            if (a == "--timeout") {
                if (i + 1 >= args.size()) return EmitError(io, fmt, "invalid_flag", "Missing value for --timeout");
                const auto ms = ParseIntArg(args[++i]);
                if (!ms || *ms < 100) return EmitError(io, fmt, "invalid_flag", "Invalid --timeout");
                timeout_ms = *ms;
                continue;
            }
            if (a == "--tls-verify") {
                if (i + 1 >= args.size()) return EmitError(io, fmt, "invalid_flag", "Missing value for --tls-verify");
                const auto v = args[++i];
                if (v == "strict") tls_policy = TlsVerifyPolicy::Strict;
                else if (v == "accept") tls_policy = TlsVerifyPolicy::Accept;
                else return EmitError(io, fmt, "invalid_flag", "Invalid --tls-verify (strict|accept)");
                tls_policy_set = true;
                continue;
            }
            if (a == "--tls-fingerprint") {
                if (i + 1 >= args.size()) return EmitError(io, fmt, "invalid_flag", "Missing value for --tls-fingerprint");
                tls_fp = std::string(args[++i]);
                continue;
            }
            if (a.starts_with("-")) {
                return EmitError(io, fmt, "invalid_flag", "Unknown flag: " + std::string(a));
            }
        }
        pos.push_back(a);
    }

    if (pos.empty()) return EmitError(io, fmt, "invalid_args", "Usage: paniterm send <target-or-uri> [payload]");
    const std::string_view target = pos[0];
    std::string payload_str;
    for (std::size_t k = 1; k < pos.size(); ++k) {
        if (k > 1) payload_str.push_back(' ');
        payload_str.append(pos[k]);
    }
    const auto payload_opt = DecodePayloadBytes(payload_str, hex_mode);
    if (!payload_opt) return EmitError(io, fmt, "invalid_payload", "Invalid hex payload");
    huxerui::Bytes tx_bytes(payload_opt->begin(), payload_opt->end());

    const ParsedTarget parsed = ParseTargetSpec(target);
    std::optional<pt::SerialConfig> serial_cfg;
    std::optional<pt::TcpConfig> tcp_cfg;
    std::optional<pt::UnixSocketConfig> unix_cfg;

    if (parsed.scheme == TargetScheme::RawTcp || parsed.scheme == TargetScheme::Telnet ||
        parsed.scheme == TargetScheme::TlsTcp) {
        pt::TcpMode mode = pt::TcpMode::Raw;
        if (parsed.scheme == TargetScheme::Telnet) mode = pt::TcpMode::Telnet;
        else if (parsed.scheme == TargetScheme::TlsTcp) mode = pt::TcpMode::Tls;
        tcp_cfg = pt::TcpConfig{
            .host = parsed.host,
            .port = parsed.port,
            .mode = mode,
            .connect_timeout_ms = timeout_ms,
            .local_echo = local_echo,
            .crlf = crlf,
            .strict_tls = true,
        };
    } else if (parsed.scheme == TargetScheme::UnixSocket) {
        unix_cfg = pt::UnixSocketConfig{
            .socket_path = parsed.path,
            .connect_timeout_ms = timeout_ms,
            .local_echo = local_echo,
            .crlf = crlf,
        };
    } else if (parsed.scheme == TargetScheme::Serial) {
        serial_cfg = pt::SerialConfig{
            .port_name = parsed.path,
            .baud_rate = parsed.baud_rate,
            .local_echo = local_echo,
            .crlf = crlf,
        };
    } else {
        const auto all_hosts = ps::LoadSavedHosts(hosts_file);
        const auto* saved = FindSavedHost(all_hosts, target);
        if (!saved) {
            return EmitError(io, fmt, "not_found", "Unknown transport target/URI: " + std::string(target));
        }
        if (saved->serial_config.has_value()) {
            serial_cfg = *saved->serial_config;
            if (crlf_set) serial_cfg->crlf = crlf;
            if (local_echo_set) serial_cfg->local_echo = local_echo;
        } else if (saved->tcp_config.has_value()) {
            tcp_cfg = *saved->tcp_config;
            tcp_cfg->connect_timeout_ms = timeout_ms;
            if (crlf_set) tcp_cfg->crlf = crlf;
            if (local_echo_set) tcp_cfg->local_echo = local_echo;
            if (tls_policy_set) tcp_cfg->strict_tls = (tls_policy == TlsVerifyPolicy::Strict);
        } else if (saved->unix_socket_config.has_value()) {
            unix_cfg = *saved->unix_socket_config;
            unix_cfg->connect_timeout_ms = timeout_ms;
            if (crlf_set) unix_cfg->crlf = crlf;
            if (local_echo_set) unix_cfg->local_echo = local_echo;
        } else {
            return EmitError(io, fmt, "protocol_mismatch", "Saved session is not Serial/TCP/Telnet/TLS/Unix");
        }
    }

    auto rejected_cert = std::make_shared<std::optional<pt::TlsCertChallenge>>();
    return RunCliTaskSync([&, tx_bytes = std::move(tx_bytes), serial_cfg, tcp_cfg, unix_cfg,
                           wait_ms, max_bytes, tls_policy, tls_fp, rejected_cert](
                              const huxerui::TaskScope& tasks) mutable -> huxerui::Task<int> {
        ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>> conn_res =
            ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Failure({
                .code = ht::TerminalErrorCode::InvalidConfiguration,
                .message = "Missing transport config",
            });
        if (serial_cfg) {
            conn_res = co_await pt::ConnectSerialAsync(*serial_cfg);
        } else if (unix_cfg) {
            conn_res = co_await pt::ConnectUnixSocketAsync(*unix_cfg);
        } else if (tcp_cfg) {
            conn_res = co_await pt::ConnectTcpAsync({
                .config = *tcp_cfg,
                .initial_size = {.columns = 80, .rows = 24},
                .on_tls_cert = [tls_policy, tls_fp, rejected_cert](pt::TlsCertChallenge ch) -> huxerui::Task<bool> {
                    if (tls_fp && ch.sha256_fingerprint == *tls_fp) co_return true;
                    if (tls_policy == TlsVerifyPolicy::Accept) co_return true;
                    *rejected_cert = std::move(ch);
                    co_return false;
                },
            });
        }
        if (!conn_res.Succeeded()) {
            if (*rejected_cert) {
                co_return EmitError(io, fmt, "tls_cert_untrusted", conn_res.Error().message, {
                    {"host", (*rejected_cert)->host},
                    {"port", (*rejected_cert)->port},
                    {"subject", (*rejected_cert)->subject},
                    {"sha256_fingerprint", (*rejected_cert)->sha256_fingerprint},
                });
            }
            co_return EmitError(io, fmt, "connect_failed", conn_res.Error().message);
        }

        std::shared_ptr<ht::TerminalBackend> backend(std::move(conn_res).Value().release());
        auto timed_out = std::make_shared<std::atomic<bool>>(false);
        std::optional<huxerui::TaskHandle> timer_handle;
        if (wait_ms > 0) {
            // 在写入前即启动定时器，同时保护阻塞写入与等待响应两阶段
            timer_handle = tasks.Launch([backend, wait_ms, timed_out]() -> huxerui::Task<void> {
                co_await huxerui::Delay(std::chrono::milliseconds(wait_ms));
                timed_out->store(true, std::memory_order_release);
                (void)co_await backend->CloseAsync();
            });
        }

        if (!tx_bytes.empty()) {
            auto wres = co_await backend->WriteAsync(tx_bytes);
            if (!wres.Succeeded()) {
                if (timer_handle) timer_handle->Cancel();
                (void)co_await backend->CloseAsync();
                co_return EmitError(
                    io, fmt,
                    timed_out->load(std::memory_order_acquire) ? "timeout" : "write_failed",
                    timed_out->load(std::memory_order_acquire) ? "Send timed out while writing" : wres.Error().message);
            }
        }

        std::vector<std::byte> rx;
        std::optional<ht::TerminalError> read_err;
        if (wait_ms > 0) {
            while (rx.size() < max_bytes) {
                auto rres = co_await backend->ReadAsync(max_bytes - rx.size());
                if (!rres.Succeeded()) {
                    if (!timed_out->load(std::memory_order_acquire) &&
                        rres.Error().code != ht::TerminalErrorCode::Closed) {
                        read_err = rres.Error();
                    }
                    break;
                }
                if (!std::holds_alternative<huxerui::Bytes>(rres.Value())) {
                    break;
                }
                const auto& chunk = std::get<huxerui::Bytes>(rres.Value());
                if (chunk.empty()) break;
                rx.insert(rx.end(), chunk.begin(), chunk.end());
            }
            if (timer_handle) timer_handle->Cancel();
        }
        (void)co_await backend->CloseAsync();
        if (read_err.has_value()) {
            co_return EmitError(io, fmt, "read_failed", read_err->message);
        }

        std::string raw_text;
        raw_text.reserve(rx.size());
        for (std::byte b : rx) raw_text.push_back(static_cast<char>(b));

        if (fmt == CliFormat::Json) {
            co_return EmitJsonOk(io, {
                {"sent_bytes", tx_bytes.size()},
                {"received_bytes", rx.size()},
                {"text", std::move(raw_text)},
                {"hex", EncodeHexLower(rx)},
            });
        }
        WriteOut(io, raw_text);
        co_return 0;
    });
}

int HandleTunnelCommand(std::span<const std::string_view> args, const CliIo& io, CliFormat initial_fmt) {
    CommonSshFlags flags{.fmt = initial_fmt};
    std::vector<pssh::SshTunnelRule> rules;
    std::optional<int> duration_ms;
    std::vector<std::string_view> pos;

    for (std::size_t i = 0; i < args.size(); ++i) {
        const auto a = args[i];
        if (a == "-L") {
            if (i + 1 >= args.size()) return EmitError(io, flags.fmt, "invalid_flag", "Missing value for -L");
            const auto fp = ParseForwardSpec(args[++i], pssh::TunnelKind::LocalForward);
            if (!fp.ok) return EmitError(io, flags.fmt, "invalid_forward", fp.error);
            rules.push_back({
                .id = pssh::MakeTunnelRuleId(),
                .kind = fp.kind,
                .listen_host = fp.listen_host,
                .listen_port = fp.listen_port,
                .target_host = fp.target_host,
                .target_port = fp.target_port,
            });
            continue;
        }
        if (a == "-D") {
            if (i + 1 >= args.size()) return EmitError(io, flags.fmt, "invalid_flag", "Missing value for -D");
            const auto fp = ParseForwardSpec(args[++i], pssh::TunnelKind::DynamicSocks5);
            if (!fp.ok) return EmitError(io, flags.fmt, "invalid_forward", fp.error);
            rules.push_back({
                .id = pssh::MakeTunnelRuleId(),
                .kind = fp.kind,
                .listen_host = fp.listen_host,
                .listen_port = fp.listen_port,
            });
            continue;
        }
        if (a == "--duration-ms") {
            if (i + 1 >= args.size()) return EmitError(io, flags.fmt, "invalid_flag", "Missing value for --duration-ms");
            const auto ms = ParseIntArg(args[++i]);
            if (!ms || *ms < 0) return EmitError(io, flags.fmt, "invalid_flag", "Invalid --duration-ms");
            duration_ms = *ms;
            continue;
        }
        std::string err;
        if (ConsumeCommonSshFlag(args, i, flags, err)) {
            if (!err.empty()) return EmitError(io, flags.fmt, "invalid_flag", err);
            continue;
        }
        if (a.starts_with("-")) return EmitError(io, flags.fmt, "invalid_flag", "Unknown flag: " + std::string(a));
        pos.push_back(a);
    }

    if (pos.empty() || rules.empty()) {
        return EmitError(io, flags.fmt, "invalid_args", "Usage: paniterm tunnel <target> <-L [bind:]lp:th:tp | -D [bind:]lp>");
    }

    const auto settings = ps::LoadAppSettings();
    auto target = ResolveSshConfig(pos[0], flags, settings);
    if (!target.ok) return EmitError(io, flags.fmt, target.error_code, target.error_message);
    target.config.open_terminal_channel = false;

    InstallSignalHandlers();
    auto audit = std::make_shared<HostKeyAudit>();
    return RunCliTaskSync([&, cfg = std::move(target.config), rules = std::move(rules), duration_ms](
                              const huxerui::TaskScope&) mutable -> huxerui::Task<int> {
        auto conn_res = co_await pssh::ConnectSshAsync({
            .config = std::move(cfg),
            .on_host_key = MakeHostKeyCallback(flags, audit),
        });
        if (!conn_res.Succeeded()) {
            co_return ReportHostKeyOrSshFailure(io, flags.fmt, conn_res.Error(), audit);
        }
        auto conn = std::move(conn_res).Value();
        nlohmann::json active_arr = nlohmann::json::array();
        for (const auto& rule : rules) {
            auto tres = co_await conn.tunnels->StartTunnelAsync(rule);
            if (!tres.Succeeded()) {
                (void)co_await conn.tunnels->CloseAsync();
                if (conn.sftp) (void)co_await conn.sftp->CloseAsync();
                co_return EmitError(io, flags.fmt, "tunnel_failed", tres.Error().message);
            }
            const auto& info = tres.Value();
            active_arr.push_back({
                {"id", info.id},
                {"kind", info.kind == pssh::TunnelKind::DynamicSocks5 ? "socks5" : "local"},
                {"listen_host", info.listen_host},
                {"bound_port", info.bound_port},
                {"target_host", info.target_host},
                {"target_port", info.target_port},
            });
        }

        if (flags.fmt == CliFormat::Json) {
            // 隧道运行期间会输出多条流式事件，采用单行紧凑 NDJSON 保证可逐行解析
            (void)EmitJsonOk(io, {{"event", "ready"}, {"tunnels", active_arr}}, 0, true);
        } else {
            for (const auto& item : active_arr) {
                WriteOut(io, "Listening on " + item["listen_host"].get<std::string>() + ":" +
                             std::to_string(item["bound_port"].get<std::uint16_t>()) + "\n");
            }
        }

        const auto started = std::chrono::steady_clock::now();
        bool session_lost = false;
        while (!StopSignalRequested()) {
            if (!conn.tunnels->IsSessionAlive()) {
                session_lost = true;
                break;
            }
            if (duration_ms.has_value()) {
                const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - started);
                if (elapsed.count() >= *duration_ms) break;
            }
            co_await huxerui::Delay(std::chrono::milliseconds(50));
        }

        if (conn.tunnels) (void)co_await conn.tunnels->CloseAsync();
        if (conn.sftp) (void)co_await conn.sftp->CloseAsync();
        if (session_lost) {
            co_return EmitError(
                io, flags.fmt, "ssh_disconnected", "SSH tunnel session disconnected",
                nlohmann::json::object(), 1, true);
        }
        co_return 0;
    });
}

} // namespace

int RunCliArgs(std::span<const std::string_view> args, const CliIo& io) {
    CliFormat fmt = CliFormat::Text;
    while (!args.empty() && (args[0] == "--json" || args[0] == "-j")) {
        fmt = CliFormat::Json;
        args = args.subspan(1);
    }

    auto scan_json_before_dashdash = [&](std::span<const std::string_view> slice) {
        for (const auto a : slice) {
            if (a == "--") break;
            if (a == "--json" || a == "-j") {
                fmt = CliFormat::Json;
                break;
            }
        }
    };

    if (args.empty() || args[0] == "--help" || args[0] == "-h" || args[0] == "help") {
        scan_json_before_dashdash(args);
        return detail::HandleHelpCommand(io, fmt);
    }

    const std::string_view cmd = args[0];
    if (cmd == "--version" || cmd == "-V" || cmd == "version" || cmd == "ssh-version") {
        scan_json_before_dashdash(args);
        return detail::HandleVersionCommand(io, fmt);
    }

    const auto rest = args.subspan(1);
    if (cmd == "host" || cmd == "hosts") return detail::HandleHostCommand(rest, io, fmt);
    if (cmd == "discover") return detail::HandleDiscoverCommand(rest, io, fmt);
    if (cmd == "exec") return HandleExecCommand(rest, io, fmt);
    if (cmd == "sftp") return HandleSftpCommand(rest, io, fmt);
    if (cmd == "send") return HandleSendCommand(rest, io, fmt);
    if (cmd == "tunnel") return HandleTunnelCommand(rest, io, fmt);

    scan_json_before_dashdash(rest);
    return EmitError(io, fmt, "unknown_command", "Unknown CLI command: " + std::string(cmd));
}

std::optional<int> TryRunCli(int argc, const char* const* argv) {
    if (argc <= 1 || argv == nullptr) return std::nullopt;
    std::vector<std::string_view> args;
    args.reserve(static_cast<std::size_t>(argc - 1));
    for (int i = 1; i < argc; ++i) {
        if (argv[i] != nullptr) args.emplace_back(argv[i]);
    }
    if (args.empty()) return std::nullopt;
    bool gui_only_flags = true;
    for (const auto a : args) {
        if (a == "--gui") return std::nullopt;
        if (a != "--debug" && a != "--allow-multiple" && !a.starts_with("-psn_")) {
            gui_only_flags = false;
        }
    }
    if (gui_only_flags) return std::nullopt;
    AttachConsoleOnWindowsIfNeeded();
    return RunCliArgs(args, DefaultCliIo());
}

} // namespace paniterm::cli
