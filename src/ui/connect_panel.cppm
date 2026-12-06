export module panicle.ui.connect;

import std;
import mcpplibs.os;
import huxerui;
import app.resources;
import panicle.ssh;
import panicle.hosts;
import panicle.transport;

using namespace huxerui;
namespace pssh = panicle::ssh;
namespace ps = panicle::session;
namespace pt = panicle::transport;

namespace panicle::ui {

export struct QuickConnectForm {
    ps::SessionProtocol protocol = ps::SessionProtocol::Ssh;
    TextEditingValue name;
    TextEditingValue group;
    TextEditingValue host{.text = "127.0.0.1"};
    TextEditingValue port{.text = "22"};
    TextEditingValue username{.text = "root"};
    pssh::AuthMethod auth = pssh::AuthMethod::Auto;
    TextEditingValue private_key_path;
    TextEditingValue passphrase;
    TextEditingValue password;
    TextEditingValue default_remote_dir;
    std::string jump_host_id;
    TextEditingValue serial_port;
    std::uint32_t serial_baud = 115200;
    std::uint8_t serial_data_bits = 8;
    pt::SerialParity serial_parity = pt::SerialParity::None;
    pt::SerialStopBits serial_stop_bits = pt::SerialStopBits::One;
    pt::SerialFlowControl serial_flow = pt::SerialFlowControl::None;
    bool serial_local_echo = false;
    bool serial_crlf = false;
    TextEditingValue tcp_host{.text = "127.0.0.1"};
    TextEditingValue tcp_port{.text = "23"};
    bool tcp_local_echo = false;
    bool tcp_crlf = true;
    bool tcp_strict_tls = true;
};

export struct ConnectRequest {
    ps::SessionProtocol protocol = ps::SessionProtocol::Ssh;
    pssh::HostConfig config;
    std::string default_remote_dir;
    std::string jump_error;
    pt::SerialConfig serial_config;
    pt::TcpConfig tcp_config;
};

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

pssh::JumpHopConfig ToJumpHopConfig(const ps::SavedHost& h) {
    return pssh::JumpHopConfig{
        .host = h.host,
        .port = h.port,
        .username = h.username,
        .auth = h.auth,
        .private_key_path = h.private_key_path,
    };
}

pt::SerialConfig BuildSerialConfigFromForm(const QuickConnectForm& f) {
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

bool IsTcpProto(ps::SessionProtocol p) noexcept {
    return p == ps::SessionProtocol::Telnet || p == ps::SessionProtocol::RawTcp || p == ps::SessionProtocol::TlsTcp;
}

pt::TcpMode TcpModeForProto(ps::SessionProtocol p) noexcept {
    if (p == ps::SessionProtocol::RawTcp) return pt::TcpMode::Raw;
    if (p == ps::SessionProtocol::TlsTcp) return pt::TcpMode::Tls;
    return pt::TcpMode::Telnet;
}

pt::TcpConfig BuildTcpConfigFromForm(const QuickConnectForm& f) {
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

ps::SavedHost BuildSavedHost(const QuickConnectForm& f) {
    if (f.protocol == ps::SessionProtocol::Serial) {
        pt::SerialConfig sc = BuildSerialConfigFromForm(f);
        return ps::SavedHost{
            .id = ps::MakeSerialHostId(sc.port_name),
            .protocol = ps::SessionProtocol::Serial,
            .name = f.name.text.empty() ? sc.port_name : f.name.text,
            .group = f.group.text,
            .serial_config = std::move(sc),
        };
    }
    if (IsTcpProto(f.protocol)) {
        pt::TcpConfig tc = BuildTcpConfigFromForm(f);
        return ps::SavedHost{
            .id = ps::MakeTcpHostId(f.protocol, tc.host, tc.port),
            .protocol = f.protocol,
            .name = f.name.text.empty() ? (tc.host + ":" + std::to_string(tc.port)) : f.name.text,
            .group = f.group.text,
            .host = tc.host,
            .port = tc.port,
            .tcp_config = std::move(tc),
        };
    }
    const std::uint16_t port = ParsePortOrDefault(f.port.text);
    return ps::SavedHost{
        .id = ps::MakeHostId(f.host.text, port, f.username.text),
        .protocol = ps::SessionProtocol::Ssh,
        .name = f.name.text.empty() ? (f.username.text + "@" + f.host.text) : f.name.text,
        .group = f.group.text,
        .host = f.host.text,
        .port = port,
        .username = f.username.text,
        .auth = f.auth,
        .private_key_path = f.private_key_path.text,
        .default_remote_dir = f.default_remote_dir.text,
        .jump_host_id = f.jump_host_id,
    };
}

QuickConnectForm FormFromSavedHost(const ps::SavedHost& h) {
    if (h.protocol == ps::SessionProtocol::Serial && h.serial_config.has_value()) {
        const auto& sc = *h.serial_config;
        if (IsTcpProto(h.protocol) && h.tcp_config.has_value()) {
        const auto& tc = *h.tcp_config;
        return QuickConnectForm{
            .protocol = h.protocol,
            .name = TextEditingValue{.text = h.name},
            .group = TextEditingValue{.text = h.group},
            .tcp_host = TextEditingValue{.text = tc.host},
            .tcp_port = TextEditingValue{.text = std::to_string(tc.port)},
            .tcp_local_echo = tc.local_echo,
            .tcp_crlf = tc.crlf,
            .tcp_strict_tls = tc.strict_tls,
        };
    }
    return QuickConnectForm{
            .protocol = ps::SessionProtocol::Serial,
            .name = TextEditingValue{.text = h.name},
            .group = TextEditingValue{.text = h.group},
            .serial_port = TextEditingValue{.text = sc.port_name},
            .serial_baud = sc.baud_rate,
            .serial_data_bits = sc.data_bits,
            .serial_parity = sc.parity,
            .serial_stop_bits = sc.stop_bits,
            .serial_flow = sc.flow_control,
            .serial_local_echo = sc.local_echo,
            .serial_crlf = sc.crlf,
        };
    }
    if (IsTcpProto(h.protocol) && h.tcp_config.has_value()) {
        const auto& tc = *h.tcp_config;
        return QuickConnectForm{
            .protocol = h.protocol,
            .name = TextEditingValue{.text = h.name},
            .group = TextEditingValue{.text = h.group},
            .tcp_host = TextEditingValue{.text = tc.host},
            .tcp_port = TextEditingValue{.text = std::to_string(tc.port)},
            .tcp_local_echo = tc.local_echo,
            .tcp_crlf = tc.crlf,
            .tcp_strict_tls = tc.strict_tls,
        };
    }
    return QuickConnectForm{
        .protocol = ps::SessionProtocol::Ssh,
        .name = TextEditingValue{.text = h.name},
        .group = TextEditingValue{.text = h.group},
        .host = TextEditingValue{.text = h.host},
        .port = TextEditingValue{.text = std::to_string(h.port)},
        .username = TextEditingValue{.text = h.username},
        .auth = h.auth,
        .private_key_path = TextEditingValue{.text = h.private_key_path},
        .default_remote_dir = TextEditingValue{.text = h.default_remote_dir},
        .jump_host_id = h.jump_host_id,
    };
}

export ConnectRequest BuildConnectRequest(
    const QuickConnectForm& form,
    const std::vector<ps::SavedHost>& all_hosts) {
    if (form.protocol == ps::SessionProtocol::Serial) {
        return ConnectRequest{
            .protocol = ps::SessionProtocol::Serial,
            .serial_config = BuildSerialConfigFromForm(form),
        };
    }
    if (IsTcpProto(form.protocol)) {
        return ConnectRequest{
            .protocol = form.protocol,
            .tcp_config = BuildTcpConfigFromForm(form),
        };
    }
    const std::uint16_t port = ParsePortOrDefault(form.port.text);
    const std::string target_id = ps::MakeHostId(form.host.text, port, form.username.text);
    pssh::HostConfig cfg{
        .host = form.host.text,
        .port = port,
        .username = form.username.text,
        .auth = form.auth,
        .private_key_path = form.private_key_path.text,
        .passphrase = form.passphrase.text,
        .password = form.password.text,
    };
    std::string jump_err;
    if (!form.jump_host_id.empty()) {
        const auto resolved = ps::ResolveJumpChain(all_hosts, form.jump_host_id, target_id);
        if (!resolved.ok) {
            jump_err = resolved.error;
        } else {
            for (const auto& hop : resolved.hops) {
                cfg.jump_hosts.push_back(ToJumpHopConfig(hop));
            }
        }
    }
    return ConnectRequest{
        .protocol = ps::SessionProtocol::Ssh,
        .config = std::move(cfg),
        .default_remote_dir = form.default_remote_dir.text,
        .jump_error = std::move(jump_err),
    };
}

export ConnectRequest BuildConnectRequestFromSaved(
    const ps::SavedHost& h,
    const QuickConnectForm& secret_source,
    const std::vector<ps::SavedHost>& all_hosts) {
    if (h.protocol == ps::SessionProtocol::Serial && h.serial_config.has_value()) {
        return ConnectRequest{
            .protocol = ps::SessionProtocol::Serial,
            .serial_config = *h.serial_config,
        };
    }
    if (IsTcpProto(h.protocol) && h.tcp_config.has_value()) {
        return ConnectRequest{
            .protocol = h.protocol,
            .tcp_config = *h.tcp_config,
        };
    }
    pssh::HostConfig cfg{
        .host = h.host,
        .port = h.port,
        .username = h.username,
        .auth = h.auth,
        .private_key_path = h.private_key_path,
        .passphrase = secret_source.passphrase.text,
        .password = secret_source.password.text,
    };
    std::string jump_err;
    if (!h.jump_host_id.empty()) {
        const auto resolved = ps::ResolveJumpChain(all_hosts, h.jump_host_id, h.id);
        if (!resolved.ok) {
            jump_err = resolved.error;
        } else {
            for (const auto& hop : resolved.hops) {
                cfg.jump_hosts.push_back(ToJumpHopConfig(hop));
            }
        }
    }
    return ConnectRequest{
        .protocol = ps::SessionProtocol::Ssh,
        .config = std::move(cfg),
        .default_remote_dir = h.default_remote_dir,
        .jump_error = std::move(jump_err),
    };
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
    return ConfirmTrustDialogAsync(
        std::move(dialogs), std::move(title), std::move(message),
        app::strings::hostkey_trust, app::strings::hostkey_reject);
}

export Task<bool> ConfirmTlsCertAsync(DialogHandle dialogs, pt::TlsCertChallenge challenge) {
    const StringVariant message = StringVariant::Format(
        app::strings::tlscert_body,
        challenge.host,
        challenge.port,
        challenge.subject.empty() ? std::string("-") : challenge.subject,
        challenge.sha256_fingerprint.empty() ? std::string("-") : challenge.sha256_fingerprint);
    return ConfirmTrustDialogAsync(
        std::move(dialogs),
        StringVariant(app::strings::tlscert_title),
        std::move(message),
        app::strings::tlscert_trust,
        app::strings::tlscert_reject);
}

[[huxerui::composable]]
View SessionDialogContent(
    DialogContext ctx,
    bool is_edit,
    QuickConnectForm initial_form,
    State<std::vector<ps::SavedHost>> saved_hosts,
    std::function<void(ConnectRequest)> on_connect,
    std::function<void(ps::SavedHost)> on_save_host,
    std::function<void(std::function<void(std::string)>)> on_pick_key) {
    const ThemeSpec& theme = UseTheme();
    const ColorScheme& colors = theme.colors;
    const bool is_compact = UseViewportClass() == ViewportClass::Compact;
    const TaskScope tasks = UseTaskScope();
    const std::shared_ptr<FilePicker> picker = UseService<FilePicker>();
    const State<QuickConnectForm> form_state = UseState(std::move(initial_form));
    const State<bool> show_required_error = UseState(false);
    const State<std::vector<pt::SerialPortInfo>> serial_ports = UseState(pt::DiscoverSerialPorts());

    const QuickConnectForm& form = form_state;
    const bool is_serial = form.protocol == ps::SessionProtocol::Serial;
    const bool is_tcp = IsTcpProto(form.protocol);
    const std::vector<ps::SavedHost>& hosts = saved_hosts;
    const std::string form_target_id =
        ps::MakeHostId(form.host.text, ParsePortOrDefault(form.port.text), form.username.text);

    struct JumpOption {
        std::string id;
        std::string label;
    };
    std::vector<JumpOption> jump_options;
    jump_options.push_back({.id = {}, .label = UseString(app::strings::jump_none)});
    std::size_t selected_jump_idx = 0;
    for (const auto& h : hosts) {
        if (h.protocol != ps::SessionProtocol::Ssh || h.id == form_target_id) continue;
        if (h.id == form.jump_host_id) selected_jump_idx = jump_options.size();
        const std::string display = h.name.empty() ? (h.username + "@" + h.host) : h.name;
        jump_options.push_back({.id = h.id, .label = display + " (" + h.host + ")"});
    }

    View user_field = TextField(form.username)
        .Placeholder(app::strings::field_user)
        .Variant(TextFieldVariant::Outlined)
        .OnChanged([form_state, show_required_error](const TextEditingValue& v) {
            show_required_error = false;
            form_state.Update([v](QuickConnectForm& f) { f.username = v; });
        });
    View port_field = TextField(form.port)
        .Placeholder(app::strings::field_port)
        .Variant(TextFieldVariant::Outlined)
        .OnChanged([form_state](const TextEditingValue& v) {
            form_state.Update([v](QuickConnectForm& f) { f.port = v; });
        });

    View name_field = TextField(form.name)
        .Placeholder(app::strings::field_name)
        .Variant(TextFieldVariant::Outlined)
        .OnChanged([form_state](const TextEditingValue& v) {
            form_state.Update([v](QuickConnectForm& f) { f.name = v; });
        });
    View group_field = TextField(form.group)
        .Placeholder(app::strings::field_group)
        .Variant(TextFieldVariant::Outlined)
        .OnChanged([form_state](const TextEditingValue& v) {
            form_state.Update([v](QuickConnectForm& f) { f.group = v; });
        });

    View name_group_row = is_compact
        ? View(Column {std::move(name_field), std::move(group_field)}
                   .With(Spacing(theme.spacing.small), CrossAlign(CrossAxisAlignment::Stretch)))
        : View(Row {std::move(name_field).With(Grow(1.0F)), std::move(group_field).With(Grow(1.0F))}
                   .With(Spacing(theme.spacing.small)));

    std::vector<View> port_chips;
    for (const auto& p : serial_ports.Get()) {
        port_chips.push_back(
            Chip(p.label, form.serial_port.text == p.path)
                .Key("sp:" + p.path)
                .OnChanged([form_state, show_required_error, path = p.path](bool on) {
                    if (!on) return;
                    show_required_error = false;
                    form_state.Update([path](QuickConnectForm& f) { f.serial_port.text = path; });
                }));
    }

    std::vector<View> baud_chips;
    for (const std::uint32_t baud : {9600U, 19200U, 38400U, 57600U, 115200U, 921600U}) {
        baud_chips.push_back(
            Chip(std::to_string(baud), form.serial_baud == baud)
                .Key("baud:" + std::to_string(baud))
                .OnChanged([form_state, baud](bool on) {
                    if (on) form_state.Update([baud](QuickConnectForm& f) { f.serial_baud = baud; });
                }));
    }

    View ssh_fields = Column {
        TextField(form.host)
            .Placeholder(app::strings::field_host)
            .Variant(TextFieldVariant::Outlined)
            .OnChanged([form_state, show_required_error](const TextEditingValue& v) {
                show_required_error = false;
                form_state.Update([v](QuickConnectForm& f) { f.host = v; });
            }),
        Row {
            std::move(user_field).With(Grow(1.0F)),
            std::move(port_field).With(Frame{.width = 76.0F}),
        }.With(Spacing(theme.spacing.small)),
        Flow {
            Chip(app::strings::auth_auto, form.auth == pssh::AuthMethod::Auto)
                .OnChanged([form_state](bool on) {
                    if (on) form_state.Update([](QuickConnectForm& f) { f.auth = pssh::AuthMethod::Auto; });
                }),
            Chip(app::images::icon_key, app::strings::auth_key, form.auth == pssh::AuthMethod::PublicKey)
                .OnChanged([form_state](bool on) {
                    if (on) form_state.Update([](QuickConnectForm& f) { f.auth = pssh::AuthMethod::PublicKey; });
                }),
            Chip(app::images::icon_lock, app::strings::auth_password, form.auth == pssh::AuthMethod::Password)
                .OnChanged([form_state](bool on) {
                    if (on) form_state.Update([](QuickConnectForm& f) { f.auth = pssh::AuthMethod::Password; });
                }),
        }.With(Spacing(4.0F)),
        TextField(form.password)
            .Placeholder(app::strings::field_password)
            .Variant(TextFieldVariant::Outlined)
            .Secure(true)
            .OnChanged([form_state](const TextEditingValue& v) {
                form_state.Update([v](QuickConnectForm& f) { f.password = v; });
            }),
        Row {
            TextField(form.private_key_path)
                .Placeholder(app::strings::field_key_path)
                .Variant(TextFieldVariant::Outlined)
                .OnChanged([form_state](const TextEditingValue& v) {
                    form_state.Update([v](QuickConnectForm& f) { f.private_key_path = v; });
                })
                .With(Grow(1.0F)),
            IconButton(app::images::icon_folder, app::strings::action_browse)
                .With(Tooltip(app::strings::action_browse))
                .OnClick([picker, tasks, form_state] {
                    if (!picker || !picker->CanOpenFiles()) return;
                    tasks.Launch([picker, form_state]() -> Task<void> {
                        auto picked = co_await picker->OpenFileAsync();
                        if (picked.has_value()) {
                            if (const auto local = picked->AsFile(); local.has_value()) {
                                const std::string path = mcpplibs::os::fs::utf8(local->Path());
                                form_state.Update([path](QuickConnectForm& f) {
                                    f.private_key_path.text = path;
                                });
                            }
                        }
                    });
                }),
            IconButton(app::images::icon_key, app::strings::action_keys)
                .With(Tooltip(app::strings::action_keys))
                .OnClick([on_pick_key, form_state] {
                    if (!on_pick_key) return;
                    on_pick_key([form_state](std::string path) {
                        form_state.Update([path = std::move(path)](QuickConnectForm& f) {
                            f.private_key_path.text = path;
                        });
                    });
                }),
        }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)),
        TextField(form.passphrase)
            .Placeholder(app::strings::field_passphrase)
            .Variant(TextFieldVariant::Outlined)
            .Secure(true)
            .OnChanged([form_state](const TextEditingValue& v) {
                form_state.Update([v](QuickConnectForm& f) { f.passphrase = v; });
            }),
        TextField(form.default_remote_dir)
            .Placeholder(app::strings::field_remote_dir)
            .Variant(TextFieldVariant::Outlined)
            .OnChanged([form_state](const TextEditingValue& v) {
                form_state.Update([v](QuickConnectForm& f) { f.default_remote_dir = v; });
            }),
        Text(app::strings::field_jump_host)
            .Style({Font::System(11.5F), colors.on_surface_variant}),
        Select(jump_options, selected_jump_idx, [](const JumpOption& opt) {
            return Text(opt.label).LineLimit(1).Key(opt.id.empty() ? std::string("__none__") : opt.id);
        })
            .Label(app::strings::field_jump_host)
            .OnChanged([form_state, jump_options](std::size_t idx) {
                if (idx >= jump_options.size()) return;
                const std::string chosen = jump_options[idx].id;
                form_state.Update([chosen](QuickConnectForm& f) { f.jump_host_id = chosen; });
            }),
    }.With(Spacing(theme.spacing.small), CrossAlign(CrossAxisAlignment::Stretch));

    View serial_fields = Column {
        Row {
            TextField(form.serial_port)
                .Placeholder(app::strings::field_serial_port)
                .Variant(TextFieldVariant::Outlined)
                .OnChanged([form_state, show_required_error](const TextEditingValue& v) {
                    show_required_error = false;
                    form_state.Update([v](QuickConnectForm& f) { f.serial_port = v; });
                })
                .With(Grow(1.0F)),
            IconButton(app::images::icon_refresh, app::strings::serial_refresh_ports)
                .With(Tooltip(app::strings::serial_refresh_ports))
                .OnClick([serial_ports] { serial_ports = pt::DiscoverSerialPorts(); }),
        }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)),
        port_chips.empty()
            ? View(Text(app::strings::serial_no_ports)
                       .Style({Font::System(11.5F), colors.on_surface_variant}))
            : Flow(std::move(port_chips)).With(Spacing(4.0F)),
        Text(app::strings::field_serial_baud, TextRole::Label),
        Flow(std::move(baud_chips)).With(Spacing(4.0F)),
        Text(app::strings::field_serial_parity, TextRole::Label),
        Flow {
            Chip(app::strings::serial_parity_none, form.serial_parity == pt::SerialParity::None)
                .OnChanged([form_state](bool on) {
                    if (on) form_state.Update([](QuickConnectForm& f) { f.serial_parity = pt::SerialParity::None; });
                }),
            Chip(app::strings::serial_parity_odd, form.serial_parity == pt::SerialParity::Odd)
                .OnChanged([form_state](bool on) {
                    if (on) form_state.Update([](QuickConnectForm& f) { f.serial_parity = pt::SerialParity::Odd; });
                }),
            Chip(app::strings::serial_parity_even, form.serial_parity == pt::SerialParity::Even)
                .OnChanged([form_state](bool on) {
                    if (on) form_state.Update([](QuickConnectForm& f) { f.serial_parity = pt::SerialParity::Even; });
                }),
            Chip("8N1", form.serial_data_bits == 8 && form.serial_stop_bits == pt::SerialStopBits::One)
                .OnChanged([form_state](bool on) {
                    if (on) form_state.Update([](QuickConnectForm& f) {
                        f.serial_data_bits = 8;
                        f.serial_stop_bits = pt::SerialStopBits::One;
                    });
                }),
            Chip("7E1", form.serial_data_bits == 7 && form.serial_parity == pt::SerialParity::Even &&
                            form.serial_stop_bits == pt::SerialStopBits::One)
                .OnChanged([form_state](bool on) {
                    if (on) form_state.Update([](QuickConnectForm& f) {
                        f.serial_data_bits = 7;
                        f.serial_parity = pt::SerialParity::Even;
                        f.serial_stop_bits = pt::SerialStopBits::One;
                    });
                }),
        }.With(Spacing(4.0F)),
        Text(app::strings::field_serial_flow, TextRole::Label),
        Flow {
            Chip(app::strings::serial_flow_none, form.serial_flow == pt::SerialFlowControl::None)
                .OnChanged([form_state](bool on) {
                    if (on) form_state.Update([](QuickConnectForm& f) { f.serial_flow = pt::SerialFlowControl::None; });
                }),
            Chip(app::strings::serial_flow_sw, form.serial_flow == pt::SerialFlowControl::Software)
                .OnChanged([form_state](bool on) {
                    if (on) form_state.Update([](QuickConnectForm& f) { f.serial_flow = pt::SerialFlowControl::Software; });
                }),
            Chip(app::strings::serial_flow_hw, form.serial_flow == pt::SerialFlowControl::Hardware)
                .OnChanged([form_state](bool on) {
                    if (on) form_state.Update([](QuickConnectForm& f) { f.serial_flow = pt::SerialFlowControl::Hardware; });
                }),
        }.With(Spacing(4.0F)),
        Switch(app::strings::serial_local_echo, form.serial_local_echo)
            .OnChanged([form_state](bool on) {
                form_state.Update([on](QuickConnectForm& f) { f.serial_local_echo = on; });
            }),
        Switch(app::strings::serial_crlf, form.serial_crlf)
            .OnChanged([form_state](bool on) {
                form_state.Update([on](QuickConnectForm& f) { f.serial_crlf = on; });
            }),
    }.With(Spacing(theme.spacing.small), CrossAlign(CrossAxisAlignment::Stretch));

    View tcp_fields = Column {
        Row {
            TextField(form.tcp_host)
                .Placeholder(app::strings::field_host)
                .Variant(TextFieldVariant::Outlined)
                .OnChanged([form_state, show_required_error](const TextEditingValue& v) {
                    show_required_error = false;
                    form_state.Update([v](QuickConnectForm& f) { f.tcp_host = v; });
                })
                .With(Grow(1.0F)),
            TextField(form.tcp_port)
                .Placeholder(app::strings::field_port)
                .Variant(TextFieldVariant::Outlined)
                .OnChanged([form_state, show_required_error](const TextEditingValue& v) {
                    show_required_error = false;
                    form_state.Update([v](QuickConnectForm& f) { f.tcp_port = v; });
                })
                .With(Frame{.width = 88.0F}),
        }.With(Spacing(theme.spacing.small)),
        Switch(app::strings::serial_local_echo, form.tcp_local_echo)
            .OnChanged([form_state](bool on) {
                form_state.Update([on](QuickConnectForm& f) { f.tcp_local_echo = on; });
            }),
        Switch(app::strings::serial_crlf, form.tcp_crlf)
            .OnChanged([form_state](bool on) {
                form_state.Update([on](QuickConnectForm& f) { f.tcp_crlf = on; });
            }),
    }.With(Spacing(theme.spacing.small), CrossAlign(CrossAxisAlignment::Stretch));

    auto is_valid_form = [](const QuickConnectForm& f) {
        if (f.protocol == ps::SessionProtocol::Serial) {
            return pt::ValidateSerialConfig(BuildSerialConfigFromForm(f)).ok;
        }
        if (IsTcpProto(f.protocol)) {
            return pt::ValidateTcpConfig(BuildTcpConfigFromForm(f)).ok;
        }
        return !f.host.text.empty() && !f.username.text.empty();
    };

    auto select_protocol = [form_state, show_required_error](ps::SessionProtocol proto, std::string_view default_port) {
        show_required_error = false;
        form_state.Update([proto, default_port](QuickConnectForm& f) {
            f.protocol = proto;
            if (!default_port.empty()) {
                f.tcp_port.text = std::string(default_port);
                f.tcp_local_echo = (proto == ps::SessionProtocol::RawTcp);
                f.tcp_crlf = true;
            }
        });
    };

    return Column {
        Row {
            Text(is_edit ? app::strings::dialog_edit_session : app::strings::dialog_add_session, TextRole::Title)
                .With(Grow(1.0F)),
            IconButton(app::images::icon_close, app::strings::keys_close)
                .With(Tooltip(app::strings::keys_close))
                .OnClick([ctx] { (void)ctx.Dismiss(); }),
        }.With(CrossAlign(CrossAxisAlignment::Center)),
        Flow {
            Chip(app::images::icon_connect, app::strings::proto_ssh, form.protocol == ps::SessionProtocol::Ssh)
                .OnChanged([select_protocol](bool on) { if (on) select_protocol(ps::SessionProtocol::Ssh, {}); }),
            Chip(app::images::icon_serial, app::strings::proto_serial, is_serial)
                .OnChanged([select_protocol](bool on) { if (on) select_protocol(ps::SessionProtocol::Serial, {}); }),
            Chip(app::images::icon_network, app::strings::proto_telnet, form.protocol == ps::SessionProtocol::Telnet)
                .OnChanged([select_protocol](bool on) { if (on) select_protocol(ps::SessionProtocol::Telnet, "23"); }),
            Chip(app::images::icon_network, app::strings::proto_tcp, form.protocol == ps::SessionProtocol::RawTcp)
                .OnChanged([select_protocol](bool on) { if (on) select_protocol(ps::SessionProtocol::RawTcp, "9000"); }),
            Chip(app::images::icon_lock, app::strings::proto_tls, form.protocol == ps::SessionProtocol::TlsTcp)
                .OnChanged([select_protocol](bool on) { if (on) select_protocol(ps::SessionProtocol::TlsTcp, "443"); }),
        }.With(Spacing(4.0F)),
        ScrollView(
            Column {
                is_serial
                    ? std::move(serial_fields).Key("serial_fields")
                    : (is_tcp ? std::move(tcp_fields).Key("tcp_fields") : std::move(ssh_fields).Key("ssh_fields")),
                std::move(name_group_row),
            }.With(Spacing(theme.spacing.small), CrossAlign(CrossAxisAlignment::Stretch)))
            .With(Grow(1.0F), ScrollBar{}),
        show_required_error.Get()
            ? View(Text(is_serial
                            ? app::strings::session_serial_required
                            : (is_tcp ? app::strings::session_tcp_required : app::strings::session_form_required))
                       .Style({Font::System(12.0F), colors.error}))
            : View{},
        Divider(),
        Flow {
            Button(app::strings::sftp_cancel).OnClick([ctx] { (void)ctx.Dismiss(); }),
            Chip(app::images::icon_save, app::strings::action_save_host, false)
                .OnChanged([ctx, form_state, show_required_error, on_save_host, is_valid_form](bool) {
                    const QuickConnectForm f = form_state.Get();
                    if (!is_valid_form(f)) {
                        show_required_error = true;
                        return;
                    }
                    if (on_save_host) on_save_host(BuildSavedHost(f));
                    (void)ctx.Dismiss();
                }),
            Chip(app::images::icon_connect, app::strings::action_ssh_connect, true)
                .OnChanged([ctx, form_state, saved_hosts, show_required_error, on_connect, is_valid_form](bool) {
                    const QuickConnectForm f = form_state.Get();
                    if (!is_valid_form(f)) {
                        show_required_error = true;
                        return;
                    }
                    if (on_connect) on_connect(BuildConnectRequest(f, saved_hosts.Get()));
                    (void)ctx.Dismiss();
                }),
        }.With(Spacing(theme.spacing.small)),
    }.With(
        Frame{
            .width = is_compact ? 336.0F : 460.0F,
            .height = is_compact ? 450.0F : 540.0F,
            .max_width = 520.0F,
        },
        Padding(is_compact ? theme.spacing.medium : theme.spacing.large),
        Spacing(theme.spacing.small),
        CrossAlign(CrossAxisAlignment::Stretch));
}

export void ShowSessionDialog(
    const DialogHandle& dialogs,
    QuickConnectForm initial_form,
    bool is_edit,
    State<std::vector<ps::SavedHost>> saved_hosts,
    std::function<void(ConnectRequest)> on_connect,
    std::function<void(ps::SavedHost)> on_save_host,
    std::function<void(std::function<void(std::string)>)> on_pick_key) {
    dialogs.Show(
        [is_edit,
         initial_form = std::move(initial_form),
         saved_hosts,
         on_connect = std::move(on_connect),
         on_save_host = std::move(on_save_host),
         on_pick_key = std::move(on_pick_key)](DialogContext ctx) -> View {
            return SessionDialogContent(
                ctx,
                is_edit,
                initial_form,
                saved_hosts,
                on_connect,
                on_save_host,
                on_pick_key);
        });
}

export void ShowEditSessionDialog(
    const DialogHandle& dialogs,
    const ps::SavedHost& host,
    State<std::vector<ps::SavedHost>> saved_hosts,
    std::function<void(ConnectRequest)> on_connect,
    std::function<void(ps::SavedHost)> on_save_host,
    std::function<void(std::function<void(std::string)>)> on_pick_key) {
    ShowSessionDialog(
        dialogs,
        FormFromSavedHost(host),
        true,
        saved_hosts,
        std::move(on_connect),
        std::move(on_save_host),
        std::move(on_pick_key));
}

[[huxerui::composable]]
export View ConnectSidebar(
    State<std::vector<ps::SavedHost>> saved_hosts,
    std::function<void(ConnectRequest)> on_connect,
    std::function<void()> on_add_session,
    std::function<void(ps::SavedHost)> on_edit_host,
    std::function<void(std::string)> on_delete_host,
    std::function<void()> on_open_keys) {
    const ThemeSpec& theme = UseTheme();
    const ColorScheme& colors = theme.colors;
    const State<TextEditingValue> search_input = UseState(TextEditingValue{});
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

    std::vector<View> host_rows;
    for (const auto& h : hosts) {
        if (!ps::HostMatchesFilter(h, search_text, active_group)) continue;
        const bool is_serial = h.protocol == ps::SessionProtocol::Serial && h.serial_config.has_value();
        const bool is_tcp = IsTcpProto(h.protocol) && h.tcp_config.has_value();
        std::string title = h.name;
        std::string sub;
        ImageVariant row_icon = app::images::icon_connect;
        if (is_serial) {
            row_icon = app::images::icon_serial;
            if (title.empty()) title = h.serial_config->port_name;
            sub = h.serial_config->port_name + " · " + std::to_string(h.serial_config->baud_rate) + " baud";
        } else if (is_tcp) {
            row_icon = h.protocol == ps::SessionProtocol::TlsTcp
                ? ImageVariant(app::images::icon_lock)
                : ImageVariant(app::images::icon_network);
            if (title.empty()) title = h.tcp_config->host + ":" + std::to_string(h.tcp_config->port);
            const std::string tag = h.protocol == ps::SessionProtocol::TlsTcp
                ? "TLS"
                : (h.protocol == ps::SessionProtocol::RawTcp ? "TCP" : "Telnet");
            sub = tag + " · " + h.tcp_config->host + ":" + std::to_string(h.tcp_config->port);
        } else {
            if (title.empty()) title = h.username + "@" + h.host;
            sub = h.username + "@" + h.host + ":" + std::to_string(h.port);
            if (!h.jump_host_id.empty()) sub += "  -> jump";
        }
        if (!h.group.empty()) sub = "[" + h.group + "] " + sub;

        host_rows.push_back(Column {
            Row {
                Row {
                    Image(row_icon)
                        .Tint(colors.primary)
                        .With(Frame{.width = 14.0F, .height = 14.0F}),
                    Text(title)
                        .Style({Font::System(13.0F).WithWeight(FontWeight::Medium), colors.on_surface})
                        .LineLimit(1)
                        .With(Grow(1.0F)),
                }
                    .With(
                        Grow(1.0F),
                        Padding(EdgeInsets::Symmetric(6.0F, 5.0F)),
                        Spacing(6.0F),
                        CrossAlign(CrossAxisAlignment::Center),
                        CornerRadius(6.0F),
                        Indication{
                            .geometry = IndicationGeometry{.clip_corner_radii = CornerRadii{6.0F}},
                            .hover = IndicationLayer{
                                .fill = colors.surface_container_high,
                                .placement = IndicationPlacement::BehindContent,
                            },
                            .press = IndicationLayer{
                                .fill = colors.surface_container_highest,
                                .placement = IndicationPlacement::BehindContent,
                            },
                        })
                    .OnClick([saved_hosts, h, on_connect, on_edit_host] {
                        if (h.protocol == ps::SessionProtocol::Ssh && h.auth == pssh::AuthMethod::Password) {
                            if (on_edit_host) on_edit_host(h);
                            return;
                        }
                        on_connect(BuildConnectRequestFromSaved(h, QuickConnectForm{}, saved_hosts.Get()));
                    }),
                IconButton(app::images::icon_edit, app::strings::action_edit)
                    .With(Tooltip(app::strings::action_edit))
                    .OnClick([on_edit_host, h] {
                        if (on_edit_host) on_edit_host(h);
                    }),
                IconButton(app::images::icon_delete, app::strings::action_delete)
                    .With(Tooltip(app::strings::action_delete))
                    .OnClick([on_delete_host, id = h.id] {
                        if (on_delete_host) on_delete_host(id);
                    }),
            }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Center)),
            Text(sub)
                .Style({Font::Monospace(10.5F), colors.on_surface_variant})
                .LineLimit(1)
                .With(Padding(EdgeInsets{.left = 6.0F})),
        }
            .With(Padding(6.0F), Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch),
                  CornerRadius(8.0F), Background(colors.surface_container))
            .Key(h.id));
    }

    if (host_rows.empty()) {
        host_rows.push_back(Column {
            Text(app::strings::empty_saved_hosts)
                .Style({Font::System(12.0F), colors.on_surface_variant}),
            on_add_session
                ? View(Chip(app::images::icon_add, app::strings::action_add_session, false)
                           .OnChanged([on_add_session](bool) { on_add_session(); }))
                : View{},
        }.With(Spacing(theme.spacing.small), CrossAlign(CrossAxisAlignment::Start)));
    }

    return Column {
        Row {
            Text(app::strings::section_saved_hosts, TextRole::Title).With(Grow(1.0F)),
            Row {
                Text(std::to_string(hosts.size()))
                    .Style({Font::Monospace(11.0F).WithWeight(FontWeight::Medium), colors.on_secondary_container}),
            }.With(Padding(EdgeInsets::Symmetric(8.0F, 2.0F)),
                   CornerRadius(theme.shapes.small),
                   Background(colors.secondary_container)),
            IconButton(app::images::icon_key, app::strings::action_keys)
                .With(Tooltip(app::strings::action_keys))
                .OnClick([on_open_keys] {
                    if (on_open_keys) on_open_keys();
                }),
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
        TextField(search_input.Get())
            .Placeholder(app::strings::field_search)
            .Variant(TextFieldVariant::Outlined)
            .OnChanged([search_input](const TextEditingValue& v) {
                search_input.Update([v](TextEditingValue& cur) { cur = v; });
            }),
        !group_chips.empty()
            ? Flow(std::move(group_chips)).With(Spacing(4.0F))
            : View{},
        ScrollView(Column(std::move(host_rows)).With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)))
            .With(Grow(1.0F), ScrollBar{}),
    }.With(Grow(1.0F), Padding(theme.spacing.medium), Spacing(theme.spacing.small),
           CrossAlign(CrossAxisAlignment::Stretch), Background(colors.surface_container_low));
}

} // namespace panicle::ui
