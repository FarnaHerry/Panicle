export module paniterm.ui.session_dialog;

import std;
import mcpplibs.os;
import huxerui;
import app.resources;
import paniterm.log;
import paniterm.ssh;
import paniterm.hosts;
import paniterm.transport;
import paniterm.ui.connect;
import paniterm.ui.kit;

using namespace huxerui;
namespace pssh = paniterm::ssh;
namespace ps = paniterm::session;
namespace pt = paniterm::transport;
namespace plog = paniterm::log;

namespace paniterm::ui {

Task<void> RefreshSerialPortsAsync(State<std::vector<pt::SerialPortInfo>> target) {
    target = co_await RunWorker(pt::DiscoverSerialPorts);
}

Task<void> RefreshContainersAsync(State<std::vector<pt::ContainerInfo>> target) {
    target = co_await RunWorker(pt::DiscoverContainers);
}

Task<void> RefreshWslAsync(State<std::vector<std::string>> target) {
    target = co_await RunWorker(pt::DiscoverWslDistros);
}

std::optional<std::uint32_t> ParsePositiveBaud(std::string_view text) noexcept {
    if (text.empty()) return std::nullopt;
    std::uint64_t val = 0;
    for (const char ch : text) {
        if (ch < '0' || ch > '9') return std::nullopt;
        val = val * 10 + static_cast<std::uint64_t>(ch - '0');
        if (val > 4'000'000ULL) return std::nullopt;
    }
    return val == 0 ? std::nullopt : std::optional<std::uint32_t>(static_cast<std::uint32_t>(val));
}

StringResource ValidationErrorFor(ps::SessionProtocol p) noexcept {
    switch (p) {
        case ps::SessionProtocol::Serial: return app::strings::session_serial_required;
        case ps::SessionProtocol::Telnet:
        case ps::SessionProtocol::RawTcp:
        case ps::SessionProtocol::TlsTcp: return app::strings::session_tcp_required;
        case ps::SessionProtocol::UnixSocket: return app::strings::session_unix_required;
        case ps::SessionProtocol::Container: return app::strings::session_container_required;
        case ps::SessionProtocol::Wsl: return app::strings::session_wsl_required;
        case ps::SessionProtocol::Sftp:
        case ps::SessionProtocol::Ssh: return app::strings::session_form_required;
    }
    return app::strings::session_form_required;
}

bool ValidateDialogForm(const QuickConnectForm& f) {
    switch (f.protocol) {
        case ps::SessionProtocol::Serial:
            return ParsePositiveBaud(f.serial_baud_input.text).has_value() &&
                   pt::ValidateSerialConfig(BuildSerialConfigFromForm(f)).ok;
        case ps::SessionProtocol::Telnet:
        case ps::SessionProtocol::RawTcp:
        case ps::SessionProtocol::TlsTcp:
            return !f.tcp_host.text.empty() && ParsePortOrDefault(f.tcp_port.text, 0) != 0 &&
                   pt::ValidateTcpConfig(BuildTcpConfigFromForm(f)).ok;
        case ps::SessionProtocol::UnixSocket:
            return pt::ValidateUnixSocketConfig(BuildUnixConfigFromForm(f)).ok;
        case ps::SessionProtocol::Container:
            return pt::ValidateContainerConfig(BuildContainerConfigFromForm(f)).ok;
        case ps::SessionProtocol::Wsl:
            return pt::ValidateWslConfig(BuildWslConfigFromForm(f)).ok;
        case ps::SessionProtocol::Sftp:
        case ps::SessionProtocol::Ssh:
            return !f.host.text.empty() && !f.username.text.empty() &&
                   ParsePortOrDefault(f.port.text, 0) != 0;
    }
    return false;
}

struct ProtoChoice {
    ps::SessionProtocol proto;
    StringResource label;
    ImageVariant icon;
    std::string_view default_port;
};

std::vector<ProtoChoice> VisibleProtoChoices(ps::SessionProtocol current_proto) {
    std::vector<ProtoChoice> choices{
        {ps::SessionProtocol::Ssh, app::strings::proto_ssh, app::images::icon_connect, {}},
        {ps::SessionProtocol::Sftp, app::strings::proto_sftp, app::images::icon_sftp, {}},
        {ps::SessionProtocol::Serial, app::strings::proto_serial, app::images::icon_serial, {}},
        {ps::SessionProtocol::Telnet, app::strings::proto_telnet, app::images::icon_network, "23"},
        {ps::SessionProtocol::RawTcp, app::strings::proto_tcp, app::images::icon_network, "9000"},
        {ps::SessionProtocol::TlsTcp, app::strings::proto_tls, app::images::icon_lock, "443"},
        {ps::SessionProtocol::UnixSocket, app::strings::proto_unix, app::images::icon_socket, {}},
        {ps::SessionProtocol::Container, app::strings::proto_container, app::images::icon_container, {}},
    };
    if constexpr (mcpplibs::os::is_windows) {
        choices.push_back({ps::SessionProtocol::Wsl, app::strings::proto_wsl, app::images::icon_terminal, {}});
    } else if (current_proto == ps::SessionProtocol::Wsl) {
        choices.push_back({ps::SessionProtocol::Wsl, app::strings::proto_wsl, app::images::icon_terminal, {}});
    }
    return choices;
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
    const ToastHandle toast = UseToast();
    const std::shared_ptr<FilePicker> picker = UseService<FilePicker>();
    const State<QuickConnectForm> form_state = UseState(std::move(initial_form));
    const State<bool> show_required_error = UseState(false);
    const State<std::vector<pt::SerialPortInfo>> serial_ports = UseState(std::vector<pt::SerialPortInfo>{});
    const State<std::vector<pt::ContainerInfo>> containers = UseState(std::vector<pt::ContainerInfo>{});
    const State<std::vector<std::string>> wsl_distros = UseState(std::vector<std::string>{});
    struct DraftTunnelForm {
        pssh::TunnelKind kind = pssh::TunnelKind::LocalForward;
        TextEditingValue listen_port = TextEditingValue::FromText("8080");
        TextEditingValue target_host = TextEditingValue::FromText("127.0.0.1");
        TextEditingValue target_port = TextEditingValue::FromText("80");
    };
    const State<DraftTunnelForm> draft_tunnel = UseState(DraftTunnelForm{});
    const DraftTunnelForm& tun_draft = draft_tunnel;

    const QuickConnectForm& form = form_state;
    const ps::SessionProtocol proto = form.protocol;

    Lifecycle([proto, tasks, serial_ports, containers, wsl_distros] {
        if (proto == ps::SessionProtocol::Serial) {
            tasks.Launch([serial_ports]() -> Task<void> { co_await RefreshSerialPortsAsync(serial_ports); });
        } else if (proto == ps::SessionProtocol::Container) {
            tasks.Launch([containers]() -> Task<void> { co_await RefreshContainersAsync(containers); });
        } else if (proto == ps::SessionProtocol::Wsl) {
            tasks.Launch([wsl_distros]() -> Task<void> { co_await RefreshWslAsync(wsl_distros); });
        }
        return [] {};
    }, proto);

    const std::vector<ps::SavedHost>& hosts = saved_hosts;
    const std::string form_target_id = form.editing_host_id.empty()
        ? ps::MakeHostId(form.host.text, ParsePortOrDefault(form.port.text), form.username.text)
        : form.editing_host_id;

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
        ? View(Column {name_field, group_field}
                   .With(Spacing(theme.spacing.small), CrossAlign(CrossAxisAlignment::Stretch)))
        : View(Row {std::move(name_field).With(Grow(1.0F)), std::move(group_field).With(Grow(1.0F))}
                   .With(Spacing(theme.spacing.small)));

    std::vector<View> saved_tunnel_views;
    for (const auto& rule : form.tunnels) {
        const std::string desc = (rule.kind == pssh::TunnelKind::DynamicSocks5)
            ? ("SOCKS5 -D " + rule.listen_host + ":" + std::to_string(rule.listen_port))
            : ("-L " + rule.listen_host + ":" + std::to_string(rule.listen_port) +
               " -> " + rule.target_host + ":" + std::to_string(rule.target_port));
        saved_tunnel_views.push_back(
            Row {
                Text(desc).Style({Font::Monospace(11.5F), colors.on_surface}).LineLimit(1).With(Grow(1.0F)),
                Chip(app::strings::tunnel_auto_start, rule.auto_start)
                    .OnChanged([form_state, id = rule.id](bool on) {
                        form_state.Update([&](QuickConnectForm& f) {
                            for (auto& t : f.tunnels) {
                                if (t.id == id) t.auto_start = on;
                            }
                        });
                    }),
                IconButton(app::images::icon_delete, app::strings::action_delete)
                    .OnClick([form_state, id = rule.id] {
                        form_state.Update([&](QuickConnectForm& f) {
                            std::erase_if(f.tunnels, [&](const pssh::SshTunnelRule& t) { return t.id == id; });
                        });
                    }),
            }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center))
             .Key("tun:" + rule.id));
    }

    const std::size_t auth_idx = form.auth == pssh::AuthMethod::PublicKey
        ? 1U
        : (form.auth == pssh::AuthMethod::Password
               ? 2U
               : (form.auth == pssh::AuthMethod::KeyboardInteractive ? 3U : 0U));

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
            std::move(port_field).With(Frame{.width = 80.0F}),
        }.With(Spacing(theme.spacing.small)),
        SegmentedButton(
            std::vector<SegmentedButtonItem>{
                SegmentedButtonItem(app::strings::auth_auto),
                SegmentedButtonItem(app::images::icon_key, app::strings::auth_key),
                SegmentedButtonItem(app::images::icon_lock, app::strings::auth_password),
                SegmentedButtonItem(app::strings::auth_kbdint),
            },
            auth_idx)
            .OnChanged([form_state](std::size_t idx) {
                form_state.Update([idx](QuickConnectForm& f) {
                    if (idx == 1U) f.auth = pssh::AuthMethod::PublicKey;
                    else if (idx == 2U) f.auth = pssh::AuthMethod::Password;
                    else if (idx == 3U) f.auth = pssh::AuthMethod::KeyboardInteractive;
                    else f.auth = pssh::AuthMethod::Auto;
                });
            }),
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
                                    f.private_key_path = TextEditingValue::FromText(path);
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
                            f.private_key_path = TextEditingValue::FromText(path);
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
        Text(app::strings::field_jump_host, TextRole::Label),
        Select(jump_options, selected_jump_idx, [](const JumpOption& opt) {
            return Text(opt.label).LineLimit(1).Key(opt.id.empty() ? std::string("__none__") : opt.id);
        })
            .Label(app::strings::field_jump_host)
            .OnChanged([form_state, jump_options](std::size_t idx) {
                if (idx >= jump_options.size()) return;
                const std::string chosen = jump_options[idx].id;
                form_state.Update([chosen](QuickConnectForm& f) { f.jump_host_id = chosen; });
            }),
        Divider(),
        Text(app::strings::tunnels_title, TextRole::Label),
        saved_tunnel_views.empty()
            ? View{}
            : Column(std::move(saved_tunnel_views)).With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        SegmentedButton(
            std::vector<StringVariant>{
                app::strings::tunnel_kind_local,
                app::strings::tunnel_kind_socks5,
            },
            tun_draft.kind == pssh::TunnelKind::LocalForward ? std::size_t{0} : std::size_t{1})
            .OnChanged([draft_tunnel](std::size_t idx) {
                draft_tunnel.Update([idx](DraftTunnelForm& d) {
                    d.kind = idx == 0U ? pssh::TunnelKind::LocalForward : pssh::TunnelKind::DynamicSocks5;
                });
            }),
        Row {
            TextField(tun_draft.listen_port)
                .Placeholder(app::strings::tunnel_listen_port)
                .Variant(TextFieldVariant::Outlined)
                .OnChanged([draft_tunnel](const TextEditingValue& v) {
                    draft_tunnel.Update([v](DraftTunnelForm& d) { d.listen_port = v; });
                })
                .With(Frame{.width = 92.0F}),
            tun_draft.kind == pssh::TunnelKind::LocalForward
                ? View(TextField(tun_draft.target_host)
                           .Placeholder(app::strings::tunnel_target_host)
                           .Variant(TextFieldVariant::Outlined)
                           .OnChanged([draft_tunnel](const TextEditingValue& v) {
                               draft_tunnel.Update([v](DraftTunnelForm& d) { d.target_host = v; });
                           }))
                      .With(Grow(1.0F))
                : View(Spacer().With(Grow(1.0F))),
            tun_draft.kind == pssh::TunnelKind::LocalForward
                ? View(TextField(tun_draft.target_port)
                           .Placeholder(app::strings::tunnel_target_port)
                           .Variant(TextFieldVariant::Outlined)
                           .OnChanged([draft_tunnel](const TextEditingValue& v) {
                               draft_tunnel.Update([v](DraftTunnelForm& d) { d.target_port = v; });
                           }))
                      .With(Frame{.width = 78.0F})
                : View{},
            IconButton(app::images::icon_add, app::strings::tunnel_add)
                .With(Tooltip(app::strings::tunnel_add))
                .OnClick([form_state, draft_tunnel, toast] {
                    const DraftTunnelForm d = draft_tunnel.Get();
                    pssh::SshTunnelRule rule{
                        .id = pssh::MakeTunnelRuleId(),
                        .kind = d.kind,
                        .listen_host = "127.0.0.1",
                        .listen_port = ParsePortOrDefault(d.listen_port.text, 0),
                        .target_host = d.target_host.text,
                        .target_port = ParsePortOrDefault(d.target_port.text, 0),
                        .auto_start = true,
                    };
                    if (!pssh::ValidateTunnelRule(rule).ok) {
                        toast.Show(app::strings::tunnel_invalid);
                        return;
                    }
                    form_state.Update([rule = std::move(rule)](QuickConnectForm& f) mutable {
                        f.tunnels.push_back(std::move(rule));
                    });
                }),
        }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)),
    }.With(Spacing(theme.spacing.small), CrossAlign(CrossAxisAlignment::Stretch));

    std::vector<View> port_chips;
    for (const auto& p : serial_ports.Get()) {
        port_chips.push_back(
            Chip(p.label, form.serial_port.text == p.path)
                .Key("sp:" + p.path)
                .OnChanged([form_state, show_required_error, path = p.path](bool on) {
                    if (!on) return;
                    show_required_error = false;
                    form_state.Update([path](QuickConnectForm& f) {
                        f.serial_port = TextEditingValue::FromText(path);
                    });
                }));
    }
    std::vector<View> baud_chips;
    for (const std::uint32_t baud : {9600U, 19200U, 38400U, 57600U, 115200U, 921600U}) {
        baud_chips.push_back(
            Chip(std::to_string(baud), form.serial_baud == baud)
                .Key("baud:" + std::to_string(baud))
                .OnChanged([form_state, baud](bool on) {
                    if (!on) return;
                    form_state.Update([baud](QuickConnectForm& f) {
                        f.serial_baud = baud;
                        f.serial_baud_input = TextEditingValue::FromText(std::to_string(baud));
                    });
                }));
    }
    const std::size_t databits_idx =
        (form.serial_data_bits >= 5 && form.serial_data_bits <= 8)
            ? static_cast<std::size_t>(form.serial_data_bits - 5)
            : 3U;
    const std::size_t stopbits_idx = form.serial_stop_bits == pt::SerialStopBits::OnePointFive
        ? 1U
        : (form.serial_stop_bits == pt::SerialStopBits::Two ? 2U : 0U);
    const std::size_t parity_idx = form.serial_parity == pt::SerialParity::Odd
        ? 1U
        : (form.serial_parity == pt::SerialParity::Even ? 2U : 0U);
    const std::size_t flow_idx = form.serial_flow == pt::SerialFlowControl::Software
        ? 1U
        : (form.serial_flow == pt::SerialFlowControl::Hardware ? 2U : 0U);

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
                .OnClick([tasks, serial_ports] {
                    tasks.Launch([serial_ports]() -> Task<void> { co_await RefreshSerialPortsAsync(serial_ports); });
                }),
        }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)),
        port_chips.empty()
            ? View(Text(app::strings::serial_no_ports)
                       .Style({Font::System(11.5F), colors.on_surface_variant}))
            : Flow(std::move(port_chips)).With(Spacing(4.0F)),
        Text(app::strings::field_serial_baud, TextRole::Label),
        Flow(std::move(baud_chips)).With(Spacing(4.0F)),
        TextField(form.serial_baud_input)
            .Placeholder(app::strings::field_serial_custom_baud)
            .Variant(TextFieldVariant::Outlined)
            .OnChanged([form_state](const TextEditingValue& v) {
                form_state.Update([v](QuickConnectForm& f) {
                    f.serial_baud_input = v;
                    f.serial_baud = ParsePositiveBaud(v.text).value_or(0);
                });
            }),
        Text(app::strings::field_serial_databits, TextRole::Label),
        SegmentedButton(
            std::vector<StringVariant>{"5", "6", "7", "8"},
            databits_idx)
            .OnChanged([form_state](std::size_t idx) {
                form_state.Update([idx](QuickConnectForm& f) {
                    f.serial_data_bits = static_cast<std::uint8_t>(std::min<std::size_t>(idx, 3U) + 5U);
                });
            }),
        Text(app::strings::field_serial_stopbits, TextRole::Label),
        SegmentedButton(
            std::vector<StringVariant>{"1", "1.5", "2"},
            stopbits_idx)
            .OnChanged([form_state](std::size_t idx) {
                form_state.Update([idx](QuickConnectForm& f) {
                    if (idx == 1U) f.serial_stop_bits = pt::SerialStopBits::OnePointFive;
                    else if (idx == 2U) f.serial_stop_bits = pt::SerialStopBits::Two;
                    else f.serial_stop_bits = pt::SerialStopBits::One;
                });
            }),
        Text(app::strings::field_serial_parity, TextRole::Label),
        SegmentedButton(
            std::vector<StringVariant>{
                app::strings::serial_parity_none,
                app::strings::serial_parity_odd,
                app::strings::serial_parity_even,
            },
            parity_idx)
            .OnChanged([form_state](std::size_t idx) {
                form_state.Update([idx](QuickConnectForm& f) {
                    if (idx == 1U) f.serial_parity = pt::SerialParity::Odd;
                    else if (idx == 2U) f.serial_parity = pt::SerialParity::Even;
                    else f.serial_parity = pt::SerialParity::None;
                });
            }),
        Text(app::strings::field_serial_flow, TextRole::Label),
        SegmentedButton(
            std::vector<StringVariant>{
                app::strings::serial_flow_none,
                app::strings::serial_flow_sw,
                app::strings::serial_flow_hw,
            },
            flow_idx)
            .OnChanged([form_state](std::size_t idx) {
                form_state.Update([idx](QuickConnectForm& f) {
                    if (idx == 1U) f.serial_flow = pt::SerialFlowControl::Software;
                    else if (idx == 2U) f.serial_flow = pt::SerialFlowControl::Hardware;
                    else f.serial_flow = pt::SerialFlowControl::None;
                });
            }),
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
        proto == ps::SessionProtocol::TlsTcp
            ? View(Switch(app::strings::tls_strict_verify, form.tcp_strict_tls)
                       .OnChanged([form_state](bool on) {
                           form_state.Update([on](QuickConnectForm& f) { f.tcp_strict_tls = on; });
                       }))
            : View{},
        Switch(app::strings::serial_local_echo, form.tcp_local_echo)
            .OnChanged([form_state](bool on) {
                form_state.Update([on](QuickConnectForm& f) { f.tcp_local_echo = on; });
            }),
        Switch(app::strings::serial_crlf, form.tcp_crlf)
            .OnChanged([form_state](bool on) {
                form_state.Update([on](QuickConnectForm& f) { f.tcp_crlf = on; });
            }),
    }.With(Spacing(theme.spacing.small), CrossAlign(CrossAxisAlignment::Stretch));

    View unix_fields = Column {
        TextField(form.unix_socket_path)
            .Placeholder(app::strings::field_socket_path)
            .Variant(TextFieldVariant::Outlined)
            .OnChanged([form_state, show_required_error](const TextEditingValue& v) {
                show_required_error = false;
                form_state.Update([v](QuickConnectForm& f) { f.unix_socket_path = v; });
            }),
        Switch(app::strings::serial_local_echo, form.unix_local_echo)
            .OnChanged([form_state](bool on) {
                form_state.Update([on](QuickConnectForm& f) { f.unix_local_echo = on; });
            }),
        Switch(app::strings::serial_crlf, form.unix_crlf)
            .OnChanged([form_state](bool on) {
                form_state.Update([on](QuickConnectForm& f) { f.unix_crlf = on; });
            }),
    }.With(Spacing(theme.spacing.small), CrossAlign(CrossAxisAlignment::Stretch));

    std::vector<View> container_chips;
    for (const auto& c : containers.Get()) {
        const std::string tag = c.runtime == pt::ContainerRuntime::Podman ? "podman" : "docker";
        const std::string label = c.image.empty() ? (tag + ":" + c.name) : (c.name + " (" + c.image + ")");
        const bool selected = form.container_runtime == c.runtime && form.container_name.text == c.name;
        container_chips.push_back(
            Chip(label, selected)
                .Key("ctr:" + tag + ":" + c.id)
                .OnChanged([form_state, show_required_error, c](bool on) {
                    if (!on) return;
                    show_required_error = false;
                    form_state.Update([c](QuickConnectForm& f) {
                        f.container_runtime = c.runtime;
                        f.container_name = TextEditingValue::FromText(c.name);
                        if (f.name.text.empty()) f.name = TextEditingValue::FromText(c.name);
                    });
                }));
    }
    View container_fields = Column {
        SegmentedButton(
            std::vector<StringVariant>{"Docker", "Podman"},
            form.container_runtime == pt::ContainerRuntime::Podman ? std::size_t{1} : std::size_t{0})
            .OnChanged([form_state](std::size_t idx) {
                form_state.Update([idx](QuickConnectForm& f) {
                    f.container_runtime = idx == 1U ? pt::ContainerRuntime::Podman : pt::ContainerRuntime::Docker;
                });
            }),
        Row {
            TextField(form.container_name)
                .Placeholder(app::strings::field_container_name)
                .Variant(TextFieldVariant::Outlined)
                .OnChanged([form_state, show_required_error](const TextEditingValue& v) {
                    show_required_error = false;
                    form_state.Update([v](QuickConnectForm& f) { f.container_name = v; });
                })
                .With(Grow(1.0F)),
            IconButton(app::images::icon_refresh, app::strings::discover_refresh)
                .With(Tooltip(app::strings::discover_refresh))
                .OnClick([tasks, containers] {
                    tasks.Launch([containers]() -> Task<void> { co_await RefreshContainersAsync(containers); });
                }),
        }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)),
        container_chips.empty()
            ? View(Text(app::strings::no_containers)
                       .Style({Font::System(11.5F), colors.on_surface_variant}))
            : Flow(std::move(container_chips)).With(Spacing(4.0F)),
        TextField(form.container_shell)
            .Placeholder(app::strings::field_container_shell)
            .Variant(TextFieldVariant::Outlined)
            .OnChanged([form_state](const TextEditingValue& v) {
                form_state.Update([v](QuickConnectForm& f) { f.container_shell = v; });
            }),
    }.With(Spacing(theme.spacing.small), CrossAlign(CrossAxisAlignment::Stretch));

    std::vector<View> wsl_chips;
    for (const auto& distro : wsl_distros.Get()) {
        wsl_chips.push_back(
            Chip(distro, form.wsl_distro.text == distro)
                .Key("wsl:" + distro)
                .OnChanged([form_state, show_required_error, distro](bool on) {
                    if (!on) return;
                    show_required_error = false;
                    form_state.Update([distro](QuickConnectForm& f) {
                        f.wsl_distro = TextEditingValue::FromText(distro);
                        if (f.name.text.empty()) f.name = TextEditingValue::FromText(distro);
                    });
                }));
    }
    View wsl_fields = Column {
        Row {
            TextField(form.wsl_distro)
                .Placeholder(app::strings::field_wsl_distro)
                .Variant(TextFieldVariant::Outlined)
                .OnChanged([form_state, show_required_error](const TextEditingValue& v) {
                    show_required_error = false;
                    form_state.Update([v](QuickConnectForm& f) { f.wsl_distro = v; });
                })
                .With(Grow(1.0F)),
            IconButton(app::images::icon_refresh, app::strings::discover_refresh)
                .With(Tooltip(app::strings::discover_refresh))
                .OnClick([tasks, wsl_distros] {
                    tasks.Launch([wsl_distros]() -> Task<void> { co_await RefreshWslAsync(wsl_distros); });
                }),
        }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)),
        wsl_chips.empty()
            ? View(Text(app::strings::no_wsl_distros)
                       .Style({Font::System(11.5F), colors.on_surface_variant}))
            : Flow(std::move(wsl_chips)).With(Spacing(4.0F)),
        TextField(form.wsl_user)
            .Placeholder(app::strings::field_wsl_user)
            .Variant(TextFieldVariant::Outlined)
            .OnChanged([form_state](const TextEditingValue& v) {
                form_state.Update([v](QuickConnectForm& f) { f.wsl_user = v; });
            }),
    }.With(Spacing(theme.spacing.small), CrossAlign(CrossAxisAlignment::Stretch));

    View body_fields = [&]() -> View {
        switch (proto) {
            case ps::SessionProtocol::Serial: return std::move(serial_fields).Key("serial_fields");
            case ps::SessionProtocol::Telnet:
            case ps::SessionProtocol::RawTcp:
            case ps::SessionProtocol::TlsTcp: return std::move(tcp_fields).Key("tcp_fields");
            case ps::SessionProtocol::UnixSocket: return std::move(unix_fields).Key("unix_fields");
            case ps::SessionProtocol::Container: return std::move(container_fields).Key("container_fields");
            case ps::SessionProtocol::Wsl: return std::move(wsl_fields).Key("wsl_fields");
            case ps::SessionProtocol::Sftp:
            case ps::SessionProtocol::Ssh: return std::move(ssh_fields).Key("ssh_fields");
        }
        return std::move(ssh_fields).Key("ssh_fields");
    }();

    const std::vector<ProtoChoice> proto_choices = VisibleProtoChoices(proto);
    std::size_t proto_idx = 0;
    for (std::size_t i = 0; i < proto_choices.size(); ++i) {
        if (proto_choices[i].proto == proto) {
            proto_idx = i;
            break;
        }
    }

    View body_content = Column {
        Select(
            proto_choices,
            proto_idx,
            [](const ProtoChoice& choice) {
                const std::string label = UseString(choice.label);
                return Row {
                    Image(choice.icon).Tint(UseTheme().colors.primary).With(Frame{.width = 16.0F, .height = 16.0F}),
                    Text(label).LineLimit(1),
                }.With(
                    Spacing(8.0F),
                    CrossAlign(CrossAxisAlignment::Center),
                    Semantics{.label = label})
                 .Key(static_cast<int>(choice.proto));
            })
            .OnChanged([form_state, show_required_error, proto_choices](std::size_t idx) {
                if (idx >= proto_choices.size()) return;
                const auto& chosen = proto_choices[idx];
                show_required_error = false;
                form_state.Update([chosen](QuickConnectForm& f) {
                    f.protocol = chosen.proto;
                    if (!chosen.default_port.empty()) {
                        f.tcp_port = TextEditingValue::FromText(std::string(chosen.default_port));
                        f.tcp_local_echo = (chosen.proto == ps::SessionProtocol::RawTcp);
                        f.tcp_crlf = true;
                    }
                });
            }),
        ScrollView(
            Column {
                std::move(body_fields),
                std::move(name_group_row),
            }.With(Spacing(theme.spacing.small), CrossAlign(CrossAxisAlignment::Stretch)))
            .With(Grow(1.0F), ScrollBar{}),
        show_required_error.Get()
            ? View(Text(ValidationErrorFor(proto)).Style({Font::System(12.0F), colors.error}))
            : View{},
    }.With(Grow(1.0F), Spacing(theme.spacing.small), CrossAlign(CrossAxisAlignment::Stretch));

    return DialogScaffold(
        DialogHeader(
            is_edit ? app::strings::dialog_edit_session : app::strings::dialog_add_session,
            [ctx] { (void)ctx.Dismiss(); }),
        std::move(body_content),
        DialogActionsBar({
            ActionButton(app::strings::action_cancel, [ctx] { (void)ctx.Dismiss(); }, ActionTone::Secondary),
            ActionButton(
                app::strings::action_save_host,
                [ctx, form_state, show_required_error, on_save_host, toast] {
                    const QuickConnectForm f = form_state.Get();
                    if (!ValidateDialogForm(f)) {
                        show_required_error = true;
                        return;
                    }
                    ps::SavedHost saved = BuildSavedHost(f);
                    plog::LogInfo("hosts", "Saved session: " + saved.name);
                    if (on_save_host) on_save_host(std::move(saved));
                    toast.Show(app::strings::toast_host_saved);
                    (void)ctx.Dismiss();
                },
                ActionTone::Secondary),
            ActionButton(
                app::strings::action_ssh_connect,
                [ctx, form_state, saved_hosts, show_required_error, on_connect] {
                    const QuickConnectForm f = form_state.Get();
                    if (!ValidateDialogForm(f)) {
                        show_required_error = true;
                        return;
                    }
                    if (on_connect) on_connect(BuildConnectRequest(f, saved_hosts.Get()));
                    (void)ctx.Dismiss();
                },
                ActionTone::Primary),
        }),
        DialogSize::Wide,
        560.0F);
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

} // namespace paniterm::ui
