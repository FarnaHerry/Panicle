export module paniterm.ui.connect;

import std;
import mcpplibs.os;
import huxerui;
import app.resources;
import paniterm.log;
import paniterm.ssh;
import paniterm.hosts;
import paniterm.credentials;
import paniterm.transport;
import paniterm.ui.icons;
import paniterm.ui.kit;
import paniterm.ui.palette;
import paniterm.ui.connect_types;

using namespace huxerui;
namespace pssh = paniterm::ssh;
namespace ps = paniterm::session;
namespace pt = paniterm::transport;
namespace plog = paniterm::log;

namespace paniterm::ui {

export std::uint16_t ParsePortOrDefault(std::string_view text, std::uint16_t fallback = 22) {
    if (text.empty()) return fallback;
    unsigned long value = 0;
    for (const char ch : text) {
        if (ch < '0' || ch > '9') return fallback;
        value = value * 10 + static_cast<unsigned long>(ch - '0');
        if (value > 65535) return fallback;
    }
    return value == 0 ? fallback : static_cast<std::uint16_t>(value);
}

export bool IsTcpProto(ps::SessionProtocol p) noexcept {
    return p == ps::SessionProtocol::Telnet || p == ps::SessionProtocol::RawTcp || p == ps::SessionProtocol::TlsTcp;
}

// 为跳板建立独立认证配置，不复用目标主机密码
pssh::JumpHopConfig ToJumpHopConfig(const ps::SavedHost& h, const std::filesystem::path& path) {
    auto hop = pssh::JumpHopConfig{
        .host = h.host,
        .port = h.port,
        .username = h.username,
        .auth = h.auth,
        .private_key_path = h.private_key_path,
    };
    ps::FillSavedCredentials(ps::TargetForHost(h), hop.password, hop.passphrase, path);
    return hop;
}

export pt::SerialConfig BuildSerialConfigFromForm(const QuickConnectForm& f) {
    return pt::SerialConfig{
        .port_name = f.serial_port.text,
        .baud_rate = f.serial_baud,
        .data_bits = f.serial_data_bits,
        .parity = f.serial_parity,
        .stop_bits = f.serial_stop_bits,
        .flow_control = f.serial_flow,
        .local_echo = f.serial_local_echo,
        .crlf = f.serial_crlf,
    };
}

pt::TcpMode TcpModeForProto(ps::SessionProtocol p) noexcept {
    if (p == ps::SessionProtocol::RawTcp) return pt::TcpMode::Raw;
    if (p == ps::SessionProtocol::TlsTcp) return pt::TcpMode::Tls;
    return pt::TcpMode::Telnet;
}

export pt::TcpConfig BuildTcpConfigFromForm(const QuickConnectForm& f) {
    const std::uint16_t fallback =
        f.protocol == ps::SessionProtocol::TlsTcp ? 443 : (f.protocol == ps::SessionProtocol::RawTcp ? 9000 : 23);
    return pt::TcpConfig{
        .host = f.tcp_host.text,
        .port = ParsePortOrDefault(f.tcp_port.text, fallback),
        .mode = TcpModeForProto(f.protocol),
        .local_echo = f.tcp_local_echo,
        .crlf = f.tcp_crlf,
        .strict_tls = f.tcp_strict_tls,
    };
}

export pt::UnixSocketConfig BuildUnixConfigFromForm(const QuickConnectForm& f) {
    return pt::UnixSocketConfig{
        .socket_path = f.unix_socket_path.text,
        .local_echo = f.unix_local_echo,
        .crlf = f.unix_crlf,
    };
}

export pt::ContainerConfig BuildContainerConfigFromForm(const QuickConnectForm& f) {
    return pt::ContainerConfig{
        .runtime = f.container_runtime,
        .container_name = f.container_name.text,
        .shell = f.container_shell.text.empty() ? std::string("/bin/sh") : f.container_shell.text,
    };
}

export pt::WslConfig BuildWslConfigFromForm(const QuickConnectForm& f) {
    return pt::WslConfig{
        .distro = f.wsl_distro.text,
        .login_account = f.wsl_user.text,
    };
}

export ps::SavedHost BuildSavedHost(const QuickConnectForm& f) {
    const std::string resolved_id = f.editing_host_id.empty() ? ps::MakeUniqueHostId() : f.editing_host_id;
    if (f.protocol == ps::SessionProtocol::Serial) {
        pt::SerialConfig sc = BuildSerialConfigFromForm(f);
        return ps::SavedHost{
            .id = resolved_id,
            .protocol = ps::SessionProtocol::Serial,
            .name = f.name.text.empty() ? sc.port_name : f.name.text,
            .group = f.group.text,
            .serial_config = std::move(sc),
        };
    }
    if (IsTcpProto(f.protocol)) {
        pt::TcpConfig tc = BuildTcpConfigFromForm(f);
        return ps::SavedHost{
            .id = resolved_id,
            .protocol = f.protocol,
            .name = f.name.text.empty() ? (tc.host + ":" + std::to_string(tc.port)) : f.name.text,
            .group = f.group.text,
            .host = tc.host,
            .port = tc.port,
            .tcp_config = std::move(tc),
        };
    }
    if (f.protocol == ps::SessionProtocol::UnixSocket) {
        pt::UnixSocketConfig uc = BuildUnixConfigFromForm(f);
        return ps::SavedHost{
            .id = resolved_id,
            .protocol = ps::SessionProtocol::UnixSocket,
            .name = f.name.text.empty() ? uc.socket_path : f.name.text,
            .group = f.group.text,
            .unix_socket_config = std::move(uc),
        };
    }
    if (f.protocol == ps::SessionProtocol::Container) {
        pt::ContainerConfig cc = BuildContainerConfigFromForm(f);
        return ps::SavedHost{
            .id = resolved_id,
            .protocol = ps::SessionProtocol::Container,
            .name = f.name.text.empty() ? cc.container_name : f.name.text,
            .group = f.group.text,
            .container_config = std::move(cc),
        };
    }
    if (f.protocol == ps::SessionProtocol::Wsl) {
        pt::WslConfig wc = BuildWslConfigFromForm(f);
        return ps::SavedHost{
            .id = resolved_id,
            .protocol = ps::SessionProtocol::Wsl,
            .name = f.name.text.empty() ? wc.distro : f.name.text,
            .group = f.group.text,
            .wsl_config = std::move(wc),
        };
    }
    const std::uint16_t port = ParsePortOrDefault(f.port.text);
    const bool is_sftp = f.protocol == ps::SessionProtocol::Sftp;
    return ps::SavedHost{
        .id = resolved_id,
        .protocol = is_sftp ? ps::SessionProtocol::Sftp : ps::SessionProtocol::Ssh,
        .name = f.name.text.empty() ? (f.username.text + "@" + f.host.text) : f.name.text,
        .group = f.group.text,
        .host = f.host.text,
        .port = port,
        .username = f.username.text,
        .auth = f.auth,
        .private_key_path = f.private_key_path.text,
        .default_remote_dir = f.default_remote_dir.text,
        .jump_host_id = f.jump_host_id,
        .tunnels = f.tunnels,
        .os_kind = f.os_kind.empty() && f.original_host ? f.original_host->os_kind : f.os_kind,
        .os_label = f.os_label.empty() && f.original_host ? f.original_host->os_label : f.os_label,
        .last_connected_ms = f.original_host ? f.original_host->last_connected_ms : 0,
    };
}

// 对比当前输入与打开弹窗时的端点，端口尚未输入完整时也不使用旧凭据
export bool SameSavedEndpoint(const QuickConnectForm& form) {
    return form.original_host && !form.editing_host_id.empty() &&
           ps::TargetForHost(*form.original_host) == ps::CredentialTarget{
               form.editing_host_id, form.host.text, ParsePortOrDefault(form.port.text, 0), form.username.text};
}

// 空输入保留同端点的密文，改址或关闭记忆时清除旧记录
export SavedSessionSubmission BuildSessionSubmission(const QuickConnectForm& form) {
    SavedSessionSubmission result{.host = BuildSavedHost(form)};
    if (!form.remember_credentials ||
        (form.protocol != ps::SessionProtocol::Ssh && form.protocol != ps::SessionProtocol::Sftp)) return result;
    const bool same_endpoint = SameSavedEndpoint(form);
    if (form.password.text.empty() && form.passphrase.text.empty()) {
        if (same_endpoint && (form.has_saved_password || form.has_saved_passphrase || form.saved_secret_unreadable))
            result.credentials = CredentialChange::Preserve;
        return result;
    }
    result.credentials = CredentialChange::Save;
    result.secret.password = form.password.text;
    result.secret.passphrase = form.passphrase.text;
    if (same_endpoint && !form.saved_secret_unreadable) {
        if (form.password.text.empty()) result.retain = ps::RetainSecretField::Password;
        else if (form.passphrase.text.empty() && form.original_host->private_key_path == form.private_key_path.text)
            result.retain = ps::RetainSecretField::Passphrase;
    }
    return result;
}

// 还原会话资料，只把凭据存在状态带入输入控件
export QuickConnectForm FormFromSavedHost(const ps::SavedHost& h,
                                          const std::filesystem::path& path = ps::DefaultCredentialsFilePath()) {
    if (h.protocol == ps::SessionProtocol::Serial && h.serial_config.has_value()) {
        const auto& sc = *h.serial_config;
        return QuickConnectForm{
            .editing_host_id = h.id,
            .protocol = ps::SessionProtocol::Serial,
            .name = TextEditingValue::FromText(h.name),
            .group = TextEditingValue::FromText(h.group),
            .serial_port = TextEditingValue::FromText(sc.port_name),
            .serial_baud = sc.baud_rate,
            .serial_baud_input = TextEditingValue::FromText(std::to_string(sc.baud_rate)),
            .serial_data_bits = sc.data_bits,
            .serial_parity = sc.parity,
            .serial_stop_bits = sc.stop_bits == pt::SerialStopBits::Two ? pt::SerialStopBits::Two : pt::SerialStopBits::One,
            .serial_flow = pt::SerialFlowControl::None,
            .serial_local_echo = sc.local_echo,
            .serial_crlf = sc.crlf,
        };
    }
    if (IsTcpProto(h.protocol) && h.tcp_config.has_value()) {
        const auto& tc = *h.tcp_config;
        return QuickConnectForm{
            .editing_host_id = h.id,
            .protocol = h.protocol,
            .name = TextEditingValue::FromText(h.name),
            .group = TextEditingValue::FromText(h.group),
            .tcp_host = TextEditingValue::FromText(tc.host),
            .tcp_port = TextEditingValue::FromText(std::to_string(tc.port)),
            .tcp_local_echo = tc.local_echo,
            .tcp_crlf = tc.crlf,
            .tcp_strict_tls = tc.strict_tls,
        };
    }
    if (h.protocol == ps::SessionProtocol::UnixSocket && h.unix_socket_config.has_value()) {
        const auto& uc = *h.unix_socket_config;
        return QuickConnectForm{
            .editing_host_id = h.id,
            .protocol = ps::SessionProtocol::UnixSocket,
            .name = TextEditingValue::FromText(h.name),
            .group = TextEditingValue::FromText(h.group),
            .unix_socket_path = TextEditingValue::FromText(uc.socket_path),
            .unix_local_echo = uc.local_echo,
            .unix_crlf = uc.crlf,
        };
    }
    if (h.protocol == ps::SessionProtocol::Container && h.container_config.has_value()) {
        const auto& cc = *h.container_config;
        return QuickConnectForm{
            .editing_host_id = h.id,
            .protocol = ps::SessionProtocol::Container,
            .name = TextEditingValue::FromText(h.name),
            .group = TextEditingValue::FromText(h.group),
            .container_runtime = cc.runtime,
            .container_name = TextEditingValue::FromText(cc.container_name),
            .container_shell = TextEditingValue::FromText(cc.shell),
        };
    }
    if (h.protocol == ps::SessionProtocol::Wsl && h.wsl_config.has_value()) {
        const auto& wc = *h.wsl_config;
        return QuickConnectForm{
            .editing_host_id = h.id,
            .protocol = ps::SessionProtocol::Wsl,
            .name = TextEditingValue::FromText(h.name),
            .group = TextEditingValue::FromText(h.group),
            .wsl_distro = TextEditingValue::FromText(wc.distro),
            .wsl_user = TextEditingValue::FromText(wc.login_account),
        };
    }
    auto form = QuickConnectForm{
        .editing_host_id = h.id,
        .protocol = (h.protocol == ps::SessionProtocol::Sftp)
            ? ps::SessionProtocol::Sftp
            : ps::SessionProtocol::Ssh,
        .name = TextEditingValue::FromText(h.name),
        .group = TextEditingValue::FromText(h.group),
        .host = TextEditingValue::FromText(h.host),
        .port = TextEditingValue::FromText(std::to_string(h.port)),
        .username = TextEditingValue::FromText(h.username),
        .auth = h.auth,
        .private_key_path = TextEditingValue::FromText(h.private_key_path),
        .original_host = h,
        .default_remote_dir = TextEditingValue::FromText(h.default_remote_dir),
        .jump_host_id = h.jump_host_id,
        .tunnels = h.tunnels,
        .os_kind = h.os_kind,
        .os_label = h.os_label,
    };
    auto loaded = ps::LoadHostSecretDetailed(ps::TargetForHost(h), path);
    form.saved_secret_unreadable = loaded.status == ps::LoadSecretStatus::Failed;
    if (loaded.status == ps::LoadSecretStatus::Ok) {
        form.has_saved_password = !loaded.secret.password.empty();
        form.has_saved_passphrase = !loaded.secret.passphrase.empty();
        ps::SecureClearHostSecret(loaded.secret);
    }
    return form;
}

// 按实际连接顺序保存跳板标识，供同一标签后续重新取密
export void ResolveRequestJumps(ConnectRequest& req, const std::vector<ps::SavedHost>& hosts,
                         const std::string& jump_id, const std::string& target_id,
                         const std::filesystem::path& path = ps::DefaultCredentialsFilePath()) {
    if (jump_id.empty()) return;
    const auto chain = ps::ResolveJumpChain(hosts, jump_id, target_id);
    if (!chain.ok) {
        req.jump_error = chain.error;
        req.unresolved_jump_host_id = jump_id;
        return;
    }
    for (const auto& hop : chain.hops) {
        req.ssh_jump_host_ids.push_back(hop.id);
        req.config.jump_hosts.push_back(ToJumpHopConfig(hop, path));
    }
}

// 显式输入优先，仅在原端点连接时补全空字段，私钥变更后忽略旧口令
export ConnectRequest BuildConnectRequest(
    const QuickConnectForm& form,
    const std::vector<ps::SavedHost>& all_hosts,
    const std::filesystem::path& path = ps::DefaultCredentialsFilePath()) {
    if (form.protocol == ps::SessionProtocol::Serial) {
        return {.protocol = ps::SessionProtocol::Serial, .serial_config = BuildSerialConfigFromForm(form)};
    }
    if (IsTcpProto(form.protocol)) {
        return {.protocol = form.protocol, .tcp_config = BuildTcpConfigFromForm(form)};
    }
    if (form.protocol == ps::SessionProtocol::UnixSocket) {
        return {.protocol = ps::SessionProtocol::UnixSocket, .unix_socket_config = BuildUnixConfigFromForm(form)};
    }
    if (form.protocol == ps::SessionProtocol::Container) {
        return {.protocol = ps::SessionProtocol::Container, .container_config = BuildContainerConfigFromForm(form)};
    }
    if (form.protocol == ps::SessionProtocol::Wsl) {
        return {.protocol = ps::SessionProtocol::Wsl, .wsl_config = BuildWslConfigFromForm(form)};
    }
    const bool is_sftp = form.protocol == ps::SessionProtocol::Sftp;
    const std::uint16_t port = ParsePortOrDefault(form.port.text);
    const std::string target_id = form.editing_host_id.empty()
        ? ps::MakeHostId(form.host.text, port, form.username.text)
        : form.editing_host_id;
    pssh::HostConfig cfg{
        .host = form.host.text,
        .port = port,
        .username = form.username.text,
        .auth = form.auth,
        .private_key_path = form.private_key_path.text,
        .passphrase = form.passphrase.text,
        .password = form.password.text,
        .open_terminal_channel = !is_sftp,
        .tunnels = form.tunnels,
    };
    if (SameSavedEndpoint(form)) {
        ps::FillSavedCredentials(ps::TargetForHost(*form.original_host), cfg.password, cfg.passphrase, path,
                                 form.original_host->private_key_path == cfg.private_key_path);
    }
    ConnectRequest req{
        .protocol = form.protocol,
        .saved_host_id = form.editing_host_id,
        .display_title = form.name.text,
        .os_kind = form.os_kind,
        .os_label = form.os_label,
        .config = std::move(cfg),
        .default_remote_dir = form.default_remote_dir.text,
    };
    ResolveRequestJumps(req, all_hosts, form.jump_host_id, target_id, path);
    return req;
}

// 从已保存会话构建请求，逐字段优先采用本次提供的秘密
export ConnectRequest BuildConnectRequestFromSaved(
    const ps::SavedHost& h,
    const QuickConnectForm& secret_source,
    const std::vector<ps::SavedHost>& all_hosts) {
    if (h.protocol == ps::SessionProtocol::Serial && h.serial_config.has_value()) {
        return {.protocol = ps::SessionProtocol::Serial, .serial_config = *h.serial_config};
    }
    if (IsTcpProto(h.protocol) && h.tcp_config.has_value()) {
        return {.protocol = h.protocol, .tcp_config = *h.tcp_config};
    }
    if (h.protocol == ps::SessionProtocol::UnixSocket && h.unix_socket_config.has_value()) {
        return {.protocol = ps::SessionProtocol::UnixSocket, .unix_socket_config = *h.unix_socket_config};
    }
    if (h.protocol == ps::SessionProtocol::Container && h.container_config.has_value()) {
        return {.protocol = ps::SessionProtocol::Container, .container_config = *h.container_config};
    }
    if (h.protocol == ps::SessionProtocol::Wsl && h.wsl_config.has_value()) {
        return {.protocol = ps::SessionProtocol::Wsl, .wsl_config = *h.wsl_config};
    }
    const bool is_sftp = h.protocol == ps::SessionProtocol::Sftp;
    pssh::HostConfig cfg{
        .host = h.host,
        .port = h.port,
        .username = h.username,
        .auth = h.auth,
        .private_key_path = h.private_key_path,
        .passphrase = secret_source.passphrase.text,
        .password = secret_source.password.text,
        .open_terminal_channel = !is_sftp,
        .tunnels = h.tunnels,
    };
    ps::FillSavedCredentials(ps::TargetForHost(h), cfg.password, cfg.passphrase);
    ConnectRequest req{
        .protocol = h.protocol,
        .saved_host_id = h.id,
        .display_title = h.name,
        .os_kind = h.os_kind,
        .os_label = h.os_label,
        .config = std::move(cfg),
        .default_remote_dir = h.default_remote_dir,
    };
    ResolveRequestJumps(req, all_hosts, h.jump_host_id, h.id);
    return req;
}

Task<bool> ConfirmTrustDialogAsync(
    DialogHandle dialogs,
    StringVariant title,
    StringVariant message,
    StringResource trust_label,
    StringResource reject_label) {
    co_return co_await AwaitCallback<bool>(
        [dialogs, title = std::move(title), message = std::move(message), trust_label, reject_label](
            CallbackCompletion<bool> done) mutable {
            auto settled = std::make_shared<std::atomic<bool>>(false);
            auto finish = [settled, done = std::move(done)](bool accepted) mutable {
                if (!settled->exchange(true)) done.Complete(accepted);
            };
            auto layer_id = std::make_shared<LayerId>();
            *layer_id = dialogs.Show(
                std::move(title),
                std::move(message),
                trust_label,
                reject_label,
                [finish]() mutable { finish(true); },
                [finish]() mutable { finish(false); },
                DialogOptions{
                    .dismiss_on_outside_press = false,
                    .dismiss_on_cancel = true,
                    .on_dismiss_request = [dialogs, layer_id, finish]() mutable {
                        (void)dialogs.Dismiss(*layer_id);
                        finish(false);
                    },
                });
            return [dialogs, layer_id, settled] {
                if (!settled->exchange(true)) (void)dialogs.Dismiss(*layer_id);
            };
        });
}

export Task<bool> ConfirmHostKeyAsync(DialogHandle dialogs, pssh::HostKeyChallenge challenge) {
    const StringVariant title = challenge.mismatch
        ? StringVariant(app::strings::hostkey_mismatch_title)
        : StringVariant(app::strings::hostkey_unknown_title);
    const StringVariant message = challenge.mismatch
        ? StringVariant::Format(
              app::strings::hostkey_mismatch_body,
              challenge.host,
              challenge.port,
              challenge.key_type,
              challenge.sha256_fingerprint)
        : StringVariant::Format(
              app::strings::hostkey_unknown_body,
              challenge.host,
              challenge.port,
              challenge.key_type,
              challenge.sha256_fingerprint);
    const bool accepted = co_await ConfirmTrustDialogAsync(
        std::move(dialogs), std::move(title), std::move(message),
        app::strings::hostkey_trust, app::strings::hostkey_reject);
    if (accepted) {
        plog::LogInfo("ssh", "Trusted host key for " + challenge.host + ":" + std::to_string(challenge.port) +
                                 " (" + challenge.key_type + " " + challenge.sha256_fingerprint + ")");
    } else {
        plog::LogWarn("ssh", "Rejected host key for " + challenge.host + ":" + std::to_string(challenge.port) +
                                 " (" + challenge.key_type + ")");
    }
    co_return accepted;
}

export Task<bool> ConfirmTlsCertAsync(DialogHandle dialogs, pt::TlsCertChallenge challenge) {
    const StringVariant message = StringVariant::Format(
        app::strings::tlscert_body,
        challenge.host,
        challenge.port,
        challenge.subject.empty() ? std::string("-") : challenge.subject,
        challenge.sha256_fingerprint.empty() ? std::string("-") : challenge.sha256_fingerprint,
        challenge.verify_error.empty() ? std::string("Untrusted certificate") : challenge.verify_error);
    const bool accepted = co_await ConfirmTrustDialogAsync(
        std::move(dialogs),
        StringVariant(app::strings::tlscert_title),
        std::move(message),
        app::strings::tlscert_trust,
        app::strings::tlscert_reject);
    if (accepted) {
        plog::LogInfo("tls", "Trusted TLS certificate for " + challenge.host + ":" + std::to_string(challenge.port) +
                                 " (" + challenge.sha256_fingerprint + ")");
    } else {
        plog::LogWarn("tls", "Rejected TLS certificate for " + challenge.host + ":" + std::to_string(challenge.port));
    }
    co_return accepted;
}

// 为缺失的密码或私钥口令显示对应的掩码输入框
[[huxerui::composable]]
View PasswordPromptContent(
    DialogContext ctx,
    std::string target_label,
    bool passphrase,
    std::function<void(std::optional<std::string>)> finish) {
    const State<SecretEditingValue> pw_input = UseState(SecretEditingValue{});
    auto clear = [pw_input] { pw_input = SecretEditingValue{}; };
    Lifecycle([clear] { return clear; });
    auto submit = [ctx, pw_input, finish, clear] {
        std::string secret = pw_input.Get().text;
        clear();
        (void)ctx.Dismiss();
        finish(std::move(secret));
    };
    auto cancel = [ctx, finish, clear] {
        clear();
        (void)ctx.Dismiss();
        finish(std::nullopt);
    };
    return DialogScaffold(
        DialogHeader(app::strings::prompt_auth_title, cancel, {}, IconGlyph::Lock),
        Column {
            Text(StringVariant::Format(
                passphrase ? app::strings::prompt_passphrase_body : app::strings::prompt_auth_body, target_label))
                .Style({UseEnvironment<PanitermFonts>().Ui(13.0F), UseTheme().colors.on_surface_variant}),
            TextField(pw_input.Get())
                .Placeholder(passphrase ? app::strings::field_passphrase : app::strings::field_password)
                .Variant(TextFieldVariant::Outlined)
                .Secure(true)
                .OnChanged([pw_input](const TextEditingValue& v) { pw_input = SecretEditingValue{v}; })
                .OnSubmitted(submit),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        DialogActionsBar({
            ActionButton(app::strings::action_cancel, cancel, ActionTone::Ghost),
            ActionButton(app::strings::action_confirm, submit, ActionTone::Primary),
        }),
        DialogSize::Compact);
}

// 异步等待单个认证字段，关闭或取消弹窗时返回空值
export Task<std::optional<std::string>> PromptPasswordAsync(
    DialogHandle dialogs,
    std::string target_label, bool passphrase = false) {
    co_return co_await AwaitCallback<std::optional<std::string>>(
        [dialogs, target_label = std::move(target_label), passphrase](
            CallbackCompletion<std::optional<std::string>> done) mutable {
            auto settled = std::make_shared<std::atomic<bool>>(false);
            auto finish = [settled, done = std::move(done)](std::optional<std::string> secret) mutable {
                if (!settled->exchange(true)) done.Complete(std::move(secret));
            };
            auto layer_id = std::make_shared<LayerId>();
            *layer_id = dialogs.Show(
                [target_label = std::move(target_label), passphrase, finish](DialogContext ctx) -> View {
                    return PasswordPromptContent(ctx, target_label, passphrase, finish);
                },
                DialogOptions{
                    .dismiss_on_outside_press = false,
                    .dismiss_on_cancel = true,
                    .on_dismiss_request = [dialogs, layer_id, finish]() mutable {
                        (void)dialogs.Dismiss(*layer_id);
                        finish(std::nullopt);
                    },
                });
            return [dialogs, layer_id, settled] {
                if (!settled->exchange(true)) (void)dialogs.Dismiss(*layer_id);
            };
        });
}

struct HostDisplaySummary {
    IconGlyph icon = IconGlyph::Connect;
    Color accent;
    std::string badge;
    std::string title;
    std::string subtitle;
};

HostDisplaySummary DescribeSavedHost(
    const ps::SavedHost& h,
    const ColorScheme& colors,
    const PanitermPalette& pal) {
    HostDisplaySummary out{.accent = colors.primary, .badge = "SSH", .title = h.name};
    if (h.protocol == ps::SessionProtocol::Serial && h.serial_config.has_value()) {
        out.icon = IconGlyph::Serial;
        out.accent = pal.warning;
        out.badge = "SER";
        if (out.title.empty()) out.title = h.serial_config->port_name;
        out.subtitle = h.serial_config->port_name + " · " + std::to_string(h.serial_config->baud_rate);
    } else if (IsTcpProto(h.protocol) && h.tcp_config.has_value()) {
        const bool is_tls = h.protocol == ps::SessionProtocol::TlsTcp;
        out.icon = is_tls ? IconGlyph::Lock : IconGlyph::Network;
        out.accent = is_tls ? pal.accent_violet : colors.secondary;
        out.badge = is_tls ? "TLS" : (h.protocol == ps::SessionProtocol::RawTcp ? "TCP" : "TEL");
        if (out.title.empty()) out.title = h.tcp_config->host + ":" + std::to_string(h.tcp_config->port);
        out.subtitle = h.tcp_config->host + ":" + std::to_string(h.tcp_config->port);
    } else if (h.protocol == ps::SessionProtocol::UnixSocket && h.unix_socket_config.has_value()) {
        out.icon = IconGlyph::Socket;
        out.accent = colors.secondary;
        out.badge = "UNIX";
        if (out.title.empty()) out.title = h.unix_socket_config->socket_path;
        out.subtitle = h.unix_socket_config->socket_path;
    } else if (h.protocol == ps::SessionProtocol::Container && h.container_config.has_value()) {
        out.icon = IconGlyph::Container;
        out.accent = pal.accent_cyan;
        out.badge = h.container_config->runtime == pt::ContainerRuntime::Podman ? "POD" : "DKR";
        if (out.title.empty()) out.title = h.container_config->container_name;
        out.subtitle = h.container_config->container_name;
    } else if (h.protocol == ps::SessionProtocol::Wsl && h.wsl_config.has_value()) {
        out.icon = IconGlyph::Terminal;
        out.accent = pal.success;
        out.badge = "WSL";
        if (out.title.empty()) out.title = h.wsl_config->distro;
        out.subtitle = h.wsl_config->distro;
    } else {
        const bool is_sftp = h.protocol == ps::SessionProtocol::Sftp;
        out.icon = is_sftp ? IconGlyph::Sftp : IconGlyph::Connect;
        out.accent = is_sftp ? pal.accent_cyan : colors.primary;
        out.badge = is_sftp ? "SFTP" : "SSH";
        if (out.title.empty()) out.title = h.username + "@" + h.host;
        out.subtitle = h.username + "@" + h.host + ":" + std::to_string(h.port);
        if (!h.jump_host_id.empty()) out.subtitle += " · jump";
        if (!h.tunnels.empty()) out.subtitle += " · " + std::to_string(h.tunnels.size()) + " tun";
    }
    return out;
}

Color SidebarAlpha(Color c, float alpha) noexcept {
    c.alpha = alpha;
    return c;
}

// 列出已保存会话并发起连接，密码认证缺少密码时转到编辑表单
[[huxerui::composable]]
export View ConnectSidebar(
    State<std::vector<ps::SavedHost>> saved_hosts,
    std::function<void(ConnectRequest)> on_connect,
    std::function<void()> on_add_session,
    std::function<void(ps::SavedHost)> on_edit_host,
    std::function<bool(std::string)> on_delete_host,
    std::optional<State<TextEditingValue>> shared_search = std::nullopt,
    View extra_section = {}) {
    const ThemeSpec& theme = UseTheme();
    const ColorScheme& colors = theme.colors;
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    const DialogHandle dialogs = UseDialog();
    const ToastHandle toast = UseToast();
    const MenuHandle menu = UseMenu();
    const State<TextEditingValue> local_search_input = UseState(TextEditingValue{});
    const State<TextEditingValue>& search_input = shared_search ? *shared_search : local_search_input;
    const State<std::string> group_filter = UseState(std::string{});

    const std::vector<ps::SavedHost>& hosts = saved_hosts;
    const std::string active_group = group_filter.Get();
    const std::string search_text = search_input.Get().text;

    const std::vector<std::string> groups = ps::ListHostGroups(hosts);
    std::vector<View> group_chips;
    if (!groups.empty()) {
        group_chips.push_back(
            Chip(app::strings::filter_all, active_group.empty())
                .OnChanged([group_filter](bool on) {
                    if (on) group_filter = std::string{};
                }));
        for (const auto& g : groups) {
            group_chips.push_back(
                Chip(g, active_group == g)
                    .OnChanged([group_filter, g](bool on) {
                        if (on) group_filter = g;
                    })
                    .Key("grp:" + g));
        }
    }

    auto request_delete_host = [dialogs, toast, on_delete_host](const ps::SavedHost& h, const std::string& title) {
        ShowConfirmDialog(
            dialogs,
            app::strings::confirm_delete_host_title,
            StringVariant::Format(app::strings::confirm_delete_host_body, title),
            app::strings::action_delete,
            app::strings::action_cancel,
            [on_delete_host, toast, id = h.id, title] {
                if (!on_delete_host || !on_delete_host(id)) {
                    toast.Show(app::strings::toast_host_delete_failed);
                    return;
                }
                plog::LogInfo("hosts", "Deleted saved session: " + title);
                toast.Show(app::strings::toast_host_deleted);
            },
            true);
    };

    std::vector<View> host_rows;
    for (const auto& h : hosts) {
        if (!ps::HostMatchesFilter(h, search_text, active_group)) continue;
        const HostDisplaySummary summary = DescribeSavedHost(h, colors, pal);
        auto launch_host = [saved_hosts, h, on_connect, on_edit_host] {
            auto req = BuildConnectRequestFromSaved(h, QuickConnectForm{}, saved_hosts.Get());
            if (req.config.password.empty() && (h.protocol == ps::SessionProtocol::Ssh || h.protocol == ps::SessionProtocol::Sftp) &&
                (h.auth == pssh::AuthMethod::Password || h.auth == pssh::AuthMethod::KeyboardInteractive)) {
                pssh::ClearHostSecrets(req.config);
                if (on_edit_host) on_edit_host(h);
                return;
            }
            on_connect(std::move(req));
        };

        const std::string tip = h.group.empty()
            ? summary.subtitle
            : ("[" + h.group + "] " + summary.subtitle);

        host_rows.push_back(
            Row {
                Row {
                    GlyphIcon(summary.icon, 13.5F, summary.accent),
                    Text(summary.title)
                        .Style({fonts.Ui(12.5F).WithWeight(FontWeight::Medium), colors.on_surface})
                        .LineLimit(1)
                        .With(Grow(1.0F)),
                    ProtocolBadge(summary.badge, summary.accent, SidebarAlpha(summary.accent, 0.13F)),
                }
                    .With(
                        Grow(1.0F),
                        Padding(EdgeInsets::Symmetric(6.0F, 3.0F)),
                        Spacing(7.0F),
                        CrossAlign(CrossAxisAlignment::Center),
                        CornerRadius(6.0F),
                        Tooltip(tip),
                        Indication{
                            .geometry = IndicationGeometry{.clip_corner_radii = CornerRadii{6.0F}},
                            .hover = IndicationLayer{
                                .fill = SidebarAlpha(colors.on_surface, 0.05F),
                                .placement = IndicationPlacement::BehindContent,
                            },
                            .press = IndicationLayer{
                                .fill = SidebarAlpha(colors.on_surface, 0.10F),
                                .placement = IndicationPlacement::BehindContent,
                            },
                        })
                    .OnClick(launch_host),
                Row {
                    IconActionButton(
                        IconGlyph::Edit,
                        app::strings::action_edit,
                        [on_edit_host, h] {
                            if (on_edit_host) on_edit_host(h);
                        },
                        IconButtonSize::Compact),
                    IconActionButton(
                        IconGlyph::Delete,
                        app::strings::action_delete,
                        [request_delete_host, h, title = summary.title] {
                            request_delete_host(h, title);
                        },
                        IconButtonSize::Compact,
                        false,
                        true,
                        true),
                }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Center)),
            }
                .With(
                    Padding(EdgeInsets{.top = 3.0F, .right = 4.0F, .bottom = 3.0F, .left = 2.0F}),
                    Spacing(2.0F),
                    CrossAlign(CrossAxisAlignment::Center),
                    CornerRadius(7.0F),
                    Background(colors.surface_container),
                    Border{pal.border_subtle, 1.0F})
                .On<ViewEvents::ContextMenuRequested>(
                    [menu, launch_host, on_edit_host, request_delete_host, h, title = summary.title](Point pos) {
                        std::vector<MenuEntry> entries;
                        entries.emplace_back(MenuItem(app::strings::action_ssh_connect, launch_host));
                        if (on_edit_host) {
                            entries.emplace_back(MenuItem(app::strings::action_edit, [on_edit_host, h] {
                                on_edit_host(h);
                            }));
                        }
                        entries.emplace_back(MenuSection{});
                        entries.emplace_back(MenuItem(app::strings::action_delete,
                                                      [request_delete_host, h, title] {
                                                          request_delete_host(h, title);
                                                      }));
                        menu.ShowAt(pos, std::move(entries));
                    })
                .Key(h.id));
    }

    const bool show_extra = active_group.empty() && static_cast<bool>(extra_section);
    std::vector<View> scroll_items;
    if (host_rows.empty()) {
        if (show_extra) {
            scroll_items.push_back(
                Text(app::strings::empty_saved_hosts)
                    .Style({fonts.Ui(11.5F), colors.on_surface_variant})
                    .With(Padding(EdgeInsets{.top = 4.0F, .right = 6.0F, .bottom = 4.0F, .left = 14.0F})));
        } else {
            scroll_items.push_back(
                Column {
                    Row {
                        GlyphIcon(IconGlyph::Terminal, 20.0F, colors.primary),
                    }.With(
                        Frame{.width = 40.0F, .height = 40.0F},
                        MainAlign(MainAxisAlignment::Center),
                        CrossAlign(CrossAxisAlignment::Center),
                        CornerRadius(10.0F),
                        Background(colors.primary_container)),
                    Text(app::strings::empty_saved_hosts)
                        .Style({fonts.Ui(13.0F).WithWeight(FontWeight::SemiBold), colors.on_surface}),
                    Text(app::strings::empty_saved_hosts_hint)
                        .Style({fonts.Ui(11.5F), colors.on_surface_variant})
                        .Align(TextAlign::Center),
                    on_add_session
                        ? View(ActionButton(app::strings::action_add_session, on_add_session, ActionTone::Primary))
                        : View{},
                }.With(
                    Padding(EdgeInsets::Symmetric(16.0F, 22.0F)),
                    Spacing(10.0F),
                    CrossAlign(CrossAxisAlignment::Center),
                    CornerRadius(10.0F),
                    Background(colors.surface_container),
                    Border{pal.border_subtle, 1.0F}));
        }
    } else {
        scroll_items.push_back(
            Column(std::move(host_rows))
                .With(
                    Padding(EdgeInsets{.left = 14.0F}),
                    Spacing(4.0F),
                    CrossAlign(CrossAxisAlignment::Stretch)));
    }

    if (show_extra) {
        scroll_items.push_back(std::move(extra_section));
    }

    return Column {
        Row {
            Text(app::strings::section_saved_hosts)
                .Style({fonts.Ui(13.0F).WithWeight(FontWeight::SemiBold), colors.on_surface})
                .With(Grow(1.0F)),
            !hosts.empty()
                ? ProtocolBadge(std::to_string(hosts.size()), colors.on_surface_variant, colors.surface_container_high)
                : View{},
            on_add_session
                ? IconActionButton(IconGlyph::Add, app::strings::action_add_session, on_add_session, IconButtonSize::Compact)
                : View{},
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
        TextField(search_input.Get())
            .Placeholder(app::strings::field_search)
            .Variant(TextFieldVariant::Outlined)
            .OnChanged([search_input](const TextEditingValue& v) {
                search_input.Update([v](TextEditingValue& cur) { cur = v; });
            }),
        !group_chips.empty()
            ? Flow(std::move(group_chips)).With(Spacing(5.0F))
            : View{},
        ScrollPane(
            Column(std::move(scroll_items)).With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)),
            420.0F)
            .With(Grow(1.0F)),
    }.With(
        Padding(EdgeInsets::All(12.0F)),
        Spacing(10.0F),
        CrossAlign(CrossAxisAlignment::Stretch),
        Background(colors.surface_container_low));
}

} // namespace paniterm::ui
