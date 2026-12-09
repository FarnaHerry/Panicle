module paniterm.cli;

import std;
import paniterm.credentials;
import paniterm.hosts;
import paniterm.settings;
import paniterm.ssh;

namespace paniterm::cli {

namespace ps = paniterm::session;
namespace pssh = paniterm::ssh;

// 优先按稳定标识查找，其次按用户可见名称匹配
const ps::SavedHost* FindSavedHost(const std::vector<ps::SavedHost>& hosts, std::string_view key) {
    if (const auto it = std::ranges::find(hosts, key, &ps::SavedHost::id); it != hosts.end()) {
        return &*it;
    }
    for (const auto& h : hosts) {
        if (h.name == key) return &h;
    }
    return nullptr;
}

// 目标及跳板共用当前主机目录的凭据库，环境变量仅覆盖目标的对应字段
SshTargetResolution ResolveSshConfig(
    std::string_view target,
    const CommonSshFlags& flags,
    const ps::AppSettings& settings) {
    SshTargetResolution res;
    const auto hpath = flags.hosts_file.value_or(ps::DefaultHostsFilePath());
    const auto credentials = ps::CredentialsPathForHostsFile(hpath);
    const auto all_hosts = ps::LoadSavedHosts(hpath);
    const ParsedTarget parsed = ParseTargetSpec(target);

    pssh::HostConfig cfg;
    pssh::HostSecretGuard cleanup{cfg};
    cfg.connect_timeout_ms = flags.timeout_ms.value_or(settings.connect_timeout_ms);
    // --host-key accept 为临时放行，不写入 known_hosts 防止篡改或污染本机信任库
    cfg.persist_trusted_host_key = (flags.host_key_policy != HostKeyPolicy::Accept);
    if (flags.known_hosts.has_value()) cfg.known_hosts_path = *flags.known_hosts;

    std::string self_id;
    std::string jump_id = flags.jump_host_id.value_or(std::string{});

    // 早期主机标识也可能是 user@host:port，显式 ssh:// 地址仍按直接目标解析
    const ps::SavedHost* saved = FindSavedHost(all_hosts, target);
    if (saved && (parsed.scheme == TargetScheme::SavedOrHost ||
                  (parsed.scheme == TargetScheme::Ssh && !target.starts_with("ssh://")))) {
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
    } else if (parsed.scheme == TargetScheme::Ssh) {
        cfg.host = parsed.host;
        cfg.port = parsed.port == 0 ? settings.default_port : parsed.port;
        cfg.username = parsed.user.empty() ? settings.default_username : parsed.user;
    } else if (parsed.scheme == TargetScheme::SavedOrHost) {
        cfg.host = std::string(target);
        cfg.port = settings.default_port;
        cfg.username = settings.default_username;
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
        auto pw = ReadEnvVar(*flags.password_env);
        if (!pw.has_value()) {
            res.error_code = "missing_env";
            res.error_message = "Environment variable not set: " + *flags.password_env;
            return res;
        }
        cfg.password = *pw;
        pssh::SecureClearString(*pw);
    }
    if (flags.passphrase_env.has_value()) {
        auto pp = ReadEnvVar(*flags.passphrase_env);
        if (!pp.has_value()) {
            res.error_code = "missing_env";
            res.error_message = "Environment variable not set: " + *flags.passphrase_env;
            return res;
        }
        cfg.passphrase = *pp;
        pssh::SecureClearString(*pp);
    }

    const bool load_password = !self_id.empty() && !flags.password_env;
    const bool load_passphrase = !self_id.empty() && !flags.passphrase_env &&
                                 cfg.private_key_path == saved->private_key_path;
    if (load_password || load_passphrase) {
        if (auto secret = ps::LoadHostSecret({self_id, cfg.host, cfg.port, cfg.username}, credentials)) {
            if (load_password) cfg.password = secret->password;
            if (load_passphrase) cfg.passphrase = secret->passphrase;
            ps::SecureClearHostSecret(*secret);
        }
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
            auto& config = cfg.jump_hosts.back();
            ps::FillSavedCredentials(ps::TargetForHost(hop), config.password, config.passphrase, credentials);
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

} // namespace paniterm::cli
