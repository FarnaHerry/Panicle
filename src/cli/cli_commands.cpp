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

huxerui::Task<void> SleepInterruptibleMsAsync(int ms, std::shared_ptr<std::atomic<bool>> cancel_flag) {
    co_await huxerui::AwaitCallback<void>(
        [ms, cancel_flag = std::move(cancel_flag)](huxerui::CallbackCompletion<void> done) mutable {
            auto stopped = std::make_shared<std::atomic<bool>>(false);
            std::thread([ms, cancel_flag, stopped, done = std::move(done)]() mutable {
                const int steps = std::max(1, (ms + 14) / 15);
                for (int s = 0; s < steps; ++s) {
                    if (stopped->load(std::memory_order_acquire) ||
                        (cancel_flag && cancel_flag->load(std::memory_order_acquire))) {
                        break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(15));
                }
                if (!stopped->exchange(true, std::memory_order_acq_rel)) {
                    done.Complete();
                }
            }).detach();
            return [stopped] { stopped->store(true, std::memory_order_release); };
        });
}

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

int EmitJsonOk(const CliIo& io, nlohmann::json body, int exit_code = 0) {
    body["ok"] = true;
    WriteOut(io, body.dump(2) + "\n");
    return exit_code;
}

int EmitError(
    const CliIo& io,
    CliFormat fmt,
    std::string_view code,
    std::string_view message,
    nlohmann::json extra = nlohmann::json::object(),
    int exit_code = 1) {
    if (fmt == CliFormat::Json) {
        extra["ok"] = false;
        extra["code"] = std::string(code);
        extra["error"] = std::string(message);
        WriteOut(io, extra.dump(2) + "\n");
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
    std::string& err_out) {
    const std::string_view a = args[i];
    auto need_next = [&](std::string_view flag_name) -> std::optional<std::string_view> {
        if (i + 1 >= args.size()) {
            err_out = "Missing value for " + std::string(flag_name);
            return std::nullopt;
        }
        return args[++i];
    };
    if (a == "--json" || a == "-j") { flags.fmt = CliFormat::Json; return true; }
    if (a == "--hosts-file") {
        if (const auto v = need_next(a)) flags.hosts_file = std::filesystem::path(*v);
        return err_out.empty();
    }
    if (a == "--known-hosts") {
        if (const auto v = need_next(a)) flags.known_hosts = std::filesystem::path(*v);
        return err_out.empty();
    }
    if (a == "-u" || a == "--user") {
        if (const auto v = need_next(a)) flags.user = std::string(*v);
        return err_out.empty();
    }
    if (a == "-p" || a == "--port") {
        if (const auto v = need_next(a)) {
            const auto p = ParsePortArg(*v);
            if (!p) err_out = "Invalid port: " + std::string(*v);
            else flags.port = *p;
        }
        return err_out.empty();
    }
    if (a == "-i" || a == "--key") {
        if (const auto v = need_next(a)) flags.key_path = std::string(*v);
        return err_out.empty();
    }
    if (a == "--password-env") {
        if (const auto v = need_next(a)) flags.password_env = std::string(*v);
        return err_out.empty();
    }
    if (a == "--passphrase-env") {
        if (const auto v = need_next(a)) flags.passphrase_env = std::string(*v);
        return err_out.empty();
    }
    if (a == "-J" || a == "--jump") {
        if (const auto v = need_next(a)) flags.jump_host_id = std::string(*v);
        return err_out.empty();
    }
    if (a == "--timeout") {
        if (const auto v = need_next(a)) {
            const auto ms = ParseIntArg(*v);
            if (!ms || *ms < 100) err_out = "Invalid timeout ms: " + std::string(*v);
            else flags.timeout_ms = *ms;
        }
        return err_out.empty();
    }
    if (a == "--host-key") {
        if (const auto v = need_next(a)) {
            if (*v == "strict") flags.host_key_policy = HostKeyPolicy::Strict;
            else if (*v == "tofu") flags.host_key_policy = HostKeyPolicy::Tofu;
            else if (*v == "accept") flags.host_key_policy = HostKeyPolicy::Accept;
            else err_out = "Invalid --host-key policy (expected strict|tofu|accept)";
        }
        return err_out.empty();
    }
    if (a == "--trust-fingerprint") {
        if (const auto v = need_next(a)) flags.trust_fingerprint = std::string(*v);
        return err_out.empty();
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
            if (ConsumeCommonSshFlag(args, i, flags, err)) {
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
        if (flags.fmt == CliFormat::Json) {
            co_return EmitJsonOk(io, {
                {"exit_code", out.exit_code},
                {"exit_signal", out.exit_signal},
                {"stdout", out.stdout_text},
                {"stderr", out.stderr_text},
            }, out.exit_code);
        }
        if (!out.stdout_text.empty()) WriteOut(io, out.stdout_text);
        if (!out.stderr_text.empty()) WriteErr(io, out.stderr_text);
        co_return out.exit_code;
    });
}

int HandleSftpCommand(std::span<const std::string_view> args, const CliIo& io, CliFormat initial_fmt) {
    if (args.empty()) {
        return EmitError(io, initial_fmt, "invalid_args", "Usage: paniterm sftp <ls|realpath|get|put|mkdir|rm|mv> <target> ...");
    }
    const std::string_view sub = args[0];
    CommonSshFlags flags{.fmt = initial_fmt};
    bool is_dir = false;
    std::vector<std::string_view> pos;
    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--dir") { is_dir = true; continue; }
        std::string err;
        if (ConsumeCommonSshFlag(args, i, flags, err)) {
            if (!err.empty()) return EmitError(io, flags.fmt, "invalid_flag", err);
            continue;
        }
        if (args[i].starts_with("-")) return EmitError(io, flags.fmt, "invalid_flag", "Unknown flag: " + std::string(args[i]));
        pos.push_back(args[i]);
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
    bool local_echo = false;
    int wait_ms = 1000;
    std::size_t max_bytes = 65536;
    TlsVerifyPolicy tls_policy = TlsVerifyPolicy::Strict;
    std::optional<std::string> tls_fp;
    int timeout_ms = 10'000;
    std::vector<std::string_view> pos;

    for (std::size_t i = 0; i < args.size(); ++i) {
        const auto a = args[i];
        if (a == "--json" || a == "-j") fmt = CliFormat::Json;
        else if (a == "--hex") hex_mode = true;
        else if (a == "--crlf") crlf = true;
        else if (a == "--local-echo") local_echo = true;
        else if (a == "--hosts-file" && i + 1 < args.size()) hosts_file = std::filesystem::path(args[++i]);
        else if (a == "--wait-ms" && i + 1 < args.size()) {
            const auto ms = ParseIntArg(args[++i]);
            if (!ms || *ms < 0) return EmitError(io, fmt, "invalid_flag", "Invalid --wait-ms");
            wait_ms = *ms;
        } else if (a == "--read-bytes" && i + 1 < args.size()) {
            const auto n = ParseIntArg(args[++i]);
            if (!n || *n <= 0) return EmitError(io, fmt, "invalid_flag", "Invalid --read-bytes");
            max_bytes = static_cast<std::size_t>(*n);
        } else if (a == "--timeout" && i + 1 < args.size()) {
            const auto ms = ParseIntArg(args[++i]);
            if (!ms || *ms < 100) return EmitError(io, fmt, "invalid_flag", "Invalid --timeout");
            timeout_ms = *ms;
        } else if (a == "--tls-verify" && i + 1 < args.size()) {
            const auto v = args[++i];
            if (v == "strict") tls_policy = TlsVerifyPolicy::Strict;
            else if (v == "accept") tls_policy = TlsVerifyPolicy::Accept;
            else return EmitError(io, fmt, "invalid_flag", "Invalid --tls-verify (strict|accept)");
        } else if (a == "--tls-fingerprint" && i + 1 < args.size()) {
            tls_fp = std::string(args[++i]);
        } else if (a.starts_with("-")) {
            return EmitError(io, fmt, "invalid_flag", "Unknown flag: " + std::string(a));
        } else {
            pos.push_back(a);
        }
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
        if (saved->serial_config.has_value()) serial_cfg = *saved->serial_config;
        else if (saved->tcp_config.has_value()) { tcp_cfg = *saved->tcp_config; tcp_cfg->connect_timeout_ms = timeout_ms; }
        else if (saved->unix_socket_config.has_value()) { unix_cfg = *saved->unix_socket_config; unix_cfg->connect_timeout_ms = timeout_ms; }
        else return EmitError(io, fmt, "protocol_mismatch", "Saved session is not Serial/TCP/Telnet/TLS/Unix");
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
        if (!tx_bytes.empty()) {
            auto wres = co_await backend->WriteAsync(tx_bytes);
            if (!wres.Succeeded()) {
                (void)co_await backend->CloseAsync();
                co_return EmitError(io, fmt, "write_failed", wres.Error().message);
            }
        }

        std::vector<std::byte> rx;
        if (wait_ms > 0) {
            auto read_done = std::make_shared<std::atomic<bool>>(false);
            tasks.Launch([backend, read_done, wait_ms]() -> huxerui::Task<void> {
                co_await SleepInterruptibleMsAsync(wait_ms, read_done);
                if (!read_done->exchange(true, std::memory_order_acq_rel)) {
                    (void)co_await backend->CloseAsync();
                }
            });
            auto rres = co_await backend->ReadAsync(max_bytes);
            read_done->store(true, std::memory_order_release);
            if (rres.Succeeded() && std::holds_alternative<huxerui::Bytes>(rres.Value())) {
                const auto& chunk = std::get<huxerui::Bytes>(rres.Value());
                rx.insert(rx.end(), chunk.begin(), chunk.end());
            }
        }
        (void)co_await backend->CloseAsync();

        std::string utf8_text;
        utf8_text.reserve(rx.size());
        for (std::byte b : rx) utf8_text.push_back(static_cast<char>(b));
        if (fmt == CliFormat::Json) {
            co_return EmitJsonOk(io, {
                {"sent_bytes", tx_bytes.size()},
                {"received_bytes", rx.size()},
                {"text", utf8_text},
                {"hex", EncodeHexLower(rx)},
            });
        }
        WriteOut(io, utf8_text);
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
        if (a == "-L" && i + 1 < args.size()) {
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
        if (a == "-D" && i + 1 < args.size()) {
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
        if (a == "--duration-ms" && i + 1 < args.size()) {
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
            (void)EmitJsonOk(io, {{"event", "ready"}, {"tunnels", active_arr}});
        } else {
            for (const auto& item : active_arr) {
                WriteOut(io, "Listening on " + item["listen_host"].get<std::string>() + ":" +
                             std::to_string(item["bound_port"].get<std::uint16_t>()) + "\n");
            }
        }

        const auto started = std::chrono::steady_clock::now();
        while (!StopSignalRequested()) {
            if (duration_ms.has_value()) {
                const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - started);
                if (elapsed.count() >= *duration_ms) break;
            }
            co_await SleepInterruptibleMsAsync(25, nullptr);
        }

        if (conn.tunnels) (void)co_await conn.tunnels->CloseAsync();
        if (conn.sftp) (void)co_await conn.sftp->CloseAsync();
        co_return 0;
    });
}

} // namespace

int RunCliArgs(std::span<const std::string_view> args, const CliIo& io) {
    CliFormat fmt = CliFormat::Text;
    for (const auto a : args) {
        if (a == "--json" || a == "-j") {
            fmt = CliFormat::Json;
            break;
        }
    }

    if (args.empty() || args[0] == "--help" || args[0] == "-h" || args[0] == "help") {
        return detail::HandleHelpCommand(io, fmt);
    }

    const std::string_view cmd = args[0];
    if (cmd == "--version" || cmd == "-V" || cmd == "version" || cmd == "ssh-version") {
        return detail::HandleVersionCommand(io, fmt);
    }

    const auto rest = args.subspan(1);
    if (cmd == "host" || cmd == "hosts") return detail::HandleHostCommand(rest, io, fmt);
    if (cmd == "discover") return detail::HandleDiscoverCommand(rest, io, fmt);
    if (cmd == "exec") return HandleExecCommand(rest, io, fmt);
    if (cmd == "sftp") return HandleSftpCommand(rest, io, fmt);
    if (cmd == "send") return HandleSendCommand(rest, io, fmt);
    if (cmd == "tunnel") return HandleTunnelCommand(rest, io, fmt);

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
