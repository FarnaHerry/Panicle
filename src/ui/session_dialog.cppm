export module paniterm.ui.session_dialog;

import std;
import mcpplibs.os;
import huxerui;
import app.resources;
import paniterm.ssh;
import paniterm.hosts;
import paniterm.transport;
import paniterm.ui.connect;

using namespace huxerui;
namespace pssh = paniterm::ssh;
namespace ps = paniterm::session;
namespace pt = paniterm::transport;

namespace paniterm::ui {

Task<void> RefreshContainersAsync(State<std::vector<pt::ContainerInfo>> target) {
    auto found = co_await AwaitCallback<std::vector<pt::ContainerInfo>>(
        [](CallbackCompletion<std::vector<pt::ContainerInfo>> done) mutable {
            std::thread([done = std::move(done)]() mutable {
                done.Complete(pt::DiscoverContainers());
            }).detach();
            return std::function<void()>{};
        });
    target = std::move(found);
}

Task<void> RefreshWslAsync(State<std::vector<std::string>> target) {
    auto found = co_await AwaitCallback<std::vector<std::string>>(
        [](CallbackCompletion<std::vector<std::string>> done) mutable {
            std::thread([done = std::move(done)]() mutable {
                done.Complete(pt::DiscoverWslDistros());
            }).detach();
            return std::function<void()>{};
        });
    target = std::move(found);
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
            return pt::ValidateSerialConfig(BuildSerialConfigFromForm(f)).ok;
        case ps::SessionProtocol::Telnet:
        case ps::SessionProtocol::RawTcp:
        case ps::SessionProtocol::TlsTcp:
            return pt::ValidateTcpConfig(BuildTcpConfigFromForm(f)).ok;
        case ps::SessionProtocol::UnixSocket:
            return pt::ValidateUnixSocketConfig(BuildUnixConfigFromForm(f)).ok;
        case ps::SessionProtocol::Container:
            return pt::ValidateContainerConfig(BuildContainerConfigFromForm(f)).ok;
        case ps::SessionProtocol::Wsl:
            return pt::ValidateWslConfig(BuildWslConfigFromForm(f)).ok;
        case ps::SessionProtocol::Sftp:
        case ps::SessionProtocol::Ssh:
            return !f.host.text.empty() && !f.username.text.empty();
    }
    return false;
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
    const State<std::vector<pt::SerialPortInfo>> serial_ports = UseState(std::vector<pt::SerialPortInfo>{});
    const State<std::vector<pt::ContainerInfo>> containers = UseState(std::vector<pt::ContainerInfo>{});
    const State<std::vector<std::string>> wsl_distros = UseState(std::vector<std::string>{});
    struct DraftTunnelForm {
        pssh::TunnelKind kind = pssh::TunnelKind::LocalForward;
        TextEditingValue listen_port{.text = "8080"};
        TextEditingValue target_host{.text = "127.0.0.1"};
        TextEditingValue target_port{.text = "80"};
    };
    const State<DraftTunnelForm> draft_tunnel = UseState(DraftTunnelForm{});
    const DraftTunnelForm& tun_draft = draft_tunnel;

    const QuickConnectForm& form = form_state;
    const ps::SessionProtocol proto = form.protocol;

    Lifecycle([proto, tasks, serial_ports, containers, wsl_distros] {
        if (proto == ps::SessionProtocol::Serial) {
            serial_ports = pt::DiscoverSerialPorts();
        } else if (proto == ps::SessionProtocol::Container) {
            tasks.Launch([containers]() -> Task<void> { co_await RefreshContainersAsync(containers); });
        } else if (proto == ps::SessionProtocol::Wsl) {
            tasks.Launch([wsl_distros]() -> Task<void> { co_await RefreshWslAsync(wsl_distros); });
        }
        return [] {};
    }, proto);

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

    View ssh_fields = Column {
        proto == ps::SessionProtocol::Sftp
            ? View(Text(app::strings::sftp_only_hint)
                       .Style({Font::System(12.0F), colors.primary}))
            : View{},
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
        Divider(),
        Text(app::strings::tunnels_title, TextRole::Label),
        saved_tunnel_views.empty()
            ? View{}
            : Column(std::move(saved_tunnel_views)).With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        Flow {
            Chip(app::strings::tunnel_kind_local, tun_draft.kind == pssh::TunnelKind::LocalForward)
                .OnChanged([draft_tunnel](bool on) {
                    if (on) draft_tunnel.Update([](DraftTunnelForm& d) { d.kind = pssh::TunnelKind::LocalForward; });
                }),
            Chip(app::strings::tunnel_kind_socks5, tun_draft.kind == pssh::TunnelKind::DynamicSocks5)
                .OnChanged([draft_tunnel](bool on) {
                    if (on) draft_tunnel.Update([](DraftTunnelForm& d) { d.kind = pssh::TunnelKind::DynamicSocks5; });
                }),
        }.With(Spacing(4.0F)),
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
                .OnClick([form_state, draft_tunnel] {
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
                    if (!pssh::ValidateTunnelRule(rule).ok) return;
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
                        f.container_name.text = c.name;
                        if (f.name.text.empty()) f.name.text = c.name;
                    });
                }));
    }
    View container_fields = Column {
        Flow {
            Chip("Docker", form.container_runtime == pt::ContainerRuntime::Docker)
                .OnChanged([form_state](bool on) {
                    if (on) form_state.Update([](QuickConnectForm& f) { f.container_runtime = pt::ContainerRuntime::Docker; });
                }),
            Chip("Podman", form.container_runtime == pt::ContainerRuntime::Podman)
                .OnChanged([form_state](bool on) {
                    if (on) form_state.Update([](QuickConnectForm& f) { f.container_runtime = pt::ContainerRuntime::Podman; });
                }),
        }.With(Spacing(4.0F)),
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
                        f.wsl_distro.text = distro;
                        if (f.name.text.empty()) f.name.text = distro;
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

    auto select_protocol = [form_state, show_required_error](ps::SessionProtocol next_p, std::string_view default_port) {
        show_required_error = false;
        form_state.Update([next_p, default_port](QuickConnectForm& f) {
            f.protocol = next_p;
            if (!default_port.empty()) {
                f.tcp_port.text = std::string(default_port);
                f.tcp_local_echo = (next_p == ps::SessionProtocol::RawTcp);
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
            Chip(app::images::icon_connect, app::strings::proto_ssh, proto == ps::SessionProtocol::Ssh)
                .OnChanged([select_protocol](bool on) { if (on) select_protocol(ps::SessionProtocol::Ssh, {}); }),
            Chip(app::images::icon_sftp, app::strings::proto_sftp, proto == ps::SessionProtocol::Sftp)
                .OnChanged([select_protocol](bool on) { if (on) select_protocol(ps::SessionProtocol::Sftp, {}); }),
            Chip(app::images::icon_serial, app::strings::proto_serial, proto == ps::SessionProtocol::Serial)
                .OnChanged([select_protocol](bool on) { if (on) select_protocol(ps::SessionProtocol::Serial, {}); }),
            Chip(app::images::icon_network, app::strings::proto_telnet, proto == ps::SessionProtocol::Telnet)
                .OnChanged([select_protocol](bool on) { if (on) select_protocol(ps::SessionProtocol::Telnet, "23"); }),
            Chip(app::images::icon_network, app::strings::proto_tcp, proto == ps::SessionProtocol::RawTcp)
                .OnChanged([select_protocol](bool on) { if (on) select_protocol(ps::SessionProtocol::RawTcp, "9000"); }),
            Chip(app::images::icon_lock, app::strings::proto_tls, proto == ps::SessionProtocol::TlsTcp)
                .OnChanged([select_protocol](bool on) { if (on) select_protocol(ps::SessionProtocol::TlsTcp, "443"); }),
            Chip(app::images::icon_socket, app::strings::proto_unix, proto == ps::SessionProtocol::UnixSocket)
                .OnChanged([select_protocol](bool on) { if (on) select_protocol(ps::SessionProtocol::UnixSocket, {}); }),
            Chip(app::images::icon_container, app::strings::proto_container, proto == ps::SessionProtocol::Container)
                .OnChanged([select_protocol](bool on) { if (on) select_protocol(ps::SessionProtocol::Container, {}); }),
            Chip(app::images::icon_terminal, app::strings::proto_wsl, proto == ps::SessionProtocol::Wsl)
                .OnChanged([select_protocol](bool on) { if (on) select_protocol(ps::SessionProtocol::Wsl, {}); }),
        }.With(Spacing(4.0F)),
        ScrollView(
            Column {
                std::move(body_fields),
                std::move(name_group_row),
            }.With(Spacing(theme.spacing.small), CrossAlign(CrossAxisAlignment::Stretch)))
            .With(Grow(1.0F), ScrollBar{}),
        show_required_error.Get()
            ? View(Text(ValidationErrorFor(proto)).Style({Font::System(12.0F), colors.error}))
            : View{},
        Divider(),
        Flow {
            Button(app::strings::sftp_cancel).OnClick([ctx] { (void)ctx.Dismiss(); }),
            Chip(app::images::icon_save, app::strings::action_save_host, false)
                .OnChanged([ctx, form_state, show_required_error, on_save_host](bool) {
                    const QuickConnectForm f = form_state.Get();
                    if (!ValidateDialogForm(f)) {
                        show_required_error = true;
                        return;
                    }
                    if (on_save_host) on_save_host(BuildSavedHost(f));
                    (void)ctx.Dismiss();
                }),
            Chip(app::images::icon_connect, app::strings::action_ssh_connect, true)
                .OnChanged([ctx, form_state, saved_hosts, show_required_error, on_connect](bool) {
                    const QuickConnectForm f = form_state.Get();
                    if (!ValidateDialogForm(f)) {
                        show_required_error = true;
                        return;
                    }
                    if (on_connect) on_connect(BuildConnectRequest(f, saved_hosts.Get()));
                    (void)ctx.Dismiss();
                }),
        }.With(Spacing(theme.spacing.small)),
    }.With(
        Frame{
            .width = is_compact ? 336.0F : 480.0F,
            .height = is_compact ? 450.0F : 550.0F,
            .max_width = 540.0F,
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

} // namespace paniterm::ui
