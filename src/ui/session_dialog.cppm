export module paniterm.ui.session_dialog;

import std;
import mcpplibs.os;
import huxerui;
import app.resources;
import paniterm.log;
import paniterm.ssh;
import paniterm.hosts;
import paniterm.credentials;
import paniterm.transport;
import paniterm.ui.connect;
import paniterm.ui.connect_types;
import paniterm.ui.icons;
import paniterm.ui.kit;
import paniterm.ui.palette;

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
    IconGlyph icon;
    std::string_view default_port;
};

Color ProtoAccentColor(ps::SessionProtocol p, const ColorScheme& colors, const PanitermPalette& pal) noexcept {
    switch (p) {
        case ps::SessionProtocol::Ssh: return colors.primary;
        case ps::SessionProtocol::Sftp: return pal.accent_cyan;
        case ps::SessionProtocol::Serial: return pal.warning;
        case ps::SessionProtocol::TlsTcp: return pal.accent_violet;
        case ps::SessionProtocol::Container: return pal.accent_cyan;
        case ps::SessionProtocol::Wsl: return pal.success;
        default: return colors.secondary;
    }
}

std::vector<ProtoChoice> VisibleProtoChoices(ps::SessionProtocol current_proto) {
    std::vector<ProtoChoice> choices{
        {ps::SessionProtocol::Ssh, app::strings::proto_ssh, IconGlyph::Connect, {}},
        {ps::SessionProtocol::Sftp, app::strings::proto_sftp, IconGlyph::Sftp, {}},
        {ps::SessionProtocol::Serial, app::strings::proto_serial, IconGlyph::Serial, {}},
        {ps::SessionProtocol::Telnet, app::strings::proto_telnet, IconGlyph::Network, "23"},
        {ps::SessionProtocol::RawTcp, app::strings::proto_tcp, IconGlyph::Network, "9000"},
        {ps::SessionProtocol::TlsTcp, app::strings::proto_tls, IconGlyph::Lock, "443"},
        {ps::SessionProtocol::UnixSocket, app::strings::proto_unix, IconGlyph::Socket, {}},
        {ps::SessionProtocol::Container, app::strings::proto_container, IconGlyph::Container, {}},
    };
    if constexpr (mcpplibs::os::is_windows) {
        choices.push_back({ps::SessionProtocol::Wsl, app::strings::proto_wsl, IconGlyph::Terminal, {}});
    } else if (current_proto == ps::SessionProtocol::Wsl) {
        choices.push_back({ps::SessionProtocol::Wsl, app::strings::proto_wsl, IconGlyph::Terminal, {}});
    }
    return choices;
}

// 编辑多协议会话，提交保存时独立传递主机信息与凭据选择
[[huxerui::composable]]
View SessionDialogContent(
    DialogContext ctx,
    bool is_edit,
    State<QuickConnectForm> form_state,
    State<std::vector<ps::SavedHost>> saved_hosts,
    std::function<void(ConnectRequest)> on_connect,
    std::function<bool(const SavedSessionSubmission&)> on_save_host,
    std::function<void(std::function<void(std::string)>)> on_pick_key) {
    const ThemeSpec& theme = UseTheme();
    const ColorScheme& colors = theme.colors;
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    const bool is_compact = UseViewportClass() == ViewportClass::Compact;
    const TaskScope tasks = UseTaskScope();
    const ToastHandle toast = UseToast();
    const std::shared_ptr<FilePicker> picker = UseService<FilePicker>();
    Lifecycle([form_state] {
        return [form_state] {
            form_state.Update([](QuickConnectForm& f) {
                pssh::SecureClearString(f.password.text);
                pssh::SecureClearString(f.passphrase.text);
            });
        };
    });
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

    std::vector<std::string> jump_ids;
    std::vector<DropdownOption> jump_dropdown_options;
    jump_ids.push_back({});
    jump_dropdown_options.push_back(DropdownOption{
        .icon = IconGlyph::Connect,
        .icon_color = colors.on_surface_variant,
        .label = UseString(app::strings::jump_none),
        .key = "__none__",
    });
    std::size_t selected_jump_idx = 0;
    for (const auto& h : hosts) {
        if (h.protocol != ps::SessionProtocol::Ssh || h.id == form_target_id) continue;
        if (h.id == form.jump_host_id) selected_jump_idx = jump_ids.size();
        const std::string display = h.name.empty() ? (h.username + "@" + h.host) : h.name;
        jump_ids.push_back(h.id);
        jump_dropdown_options.push_back(DropdownOption{
            .icon = IconGlyph::Connect,
            .icon_color = colors.primary,
            .label = display + " (" + h.host + ")",
            .key = h.id,
        });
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
                IconActionButton(
                    IconGlyph::Delete,
                    app::strings::action_delete,
                    [form_state, id = rule.id] {
                        form_state.Update([&](QuickConnectForm& f) {
                            std::erase_if(f.tunnels, [&](const pssh::SshTunnelRule& t) { return t.id == id; });
                        });
                    },
                    IconButtonSize::Compact,
                    false,
                    true,
                    true),
            }.With(
                Padding(EdgeInsets::Symmetric(10.0F, 6.0F)),
                Spacing(6.0F),
                CrossAlign(CrossAxisAlignment::Center),
                CornerRadius(7.0F),
                Background(colors.surface_container),
                Border{pal.border_subtle, 1.0F})
             .Key("tun:" + rule.id));
    }

    const std::size_t auth_idx = form.auth == pssh::AuthMethod::PublicKey
        ? 1U
        : (form.auth == pssh::AuthMethod::Password
               ? 2U
               : (form.auth == pssh::AuthMethod::KeyboardInteractive ? 3U : 0U));

    View user_name_row = is_compact
        ? View(Column {user_field, name_field}.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)))
        : View(Row {std::move(user_field).With(Grow(1.0F)), std::move(name_field).With(Grow(1.0F))}.With(Spacing(8.0F)));

    const bool show_saved = form.remember_credentials && SameSavedEndpoint(form);
    View password_field = TextField(form.password)
        .Placeholder(show_saved && (form.has_saved_password || form.saved_secret_unreadable)
                         ? app::strings::field_password_saved : app::strings::field_password)
        .Variant(TextFieldVariant::Outlined)
        .Secure(true)
        .OnChanged([form_state](const TextEditingValue& v) {
            form_state.Update([&v](QuickConnectForm& f) {
                f.password = v;
            });
        });
    View passphrase_field = TextField(form.passphrase)
        .Placeholder(show_saved && form.has_saved_passphrase && form.original_host->private_key_path == form.private_key_path.text
                         ? app::strings::field_passphrase_saved : app::strings::field_passphrase)
        .Variant(TextFieldVariant::Outlined)
        .Secure(true)
        .OnChanged([form_state](const TextEditingValue& v) {
            form_state.Update([&v](QuickConnectForm& f) {
                f.passphrase = v;
            });
        });
    View secrets_row = is_compact
        ? View(Column {password_field, passphrase_field}.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)))
        : View(Row {std::move(password_field).With(Grow(1.0F)), std::move(passphrase_field).With(Grow(1.0F))}.With(Spacing(8.0F)));

    View remote_dir_field = TextField(form.default_remote_dir)
        .Placeholder(app::strings::field_remote_dir)
        .Variant(TextFieldVariant::Outlined)
        .OnChanged([form_state](const TextEditingValue& v) {
            form_state.Update([v](QuickConnectForm& f) { f.default_remote_dir = v; });
        });
    View group_sftp_row = is_compact
        ? View(Column {group_field, remote_dir_field}.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)))
        : View(Row {std::move(group_field).With(Grow(1.0F)), std::move(remote_dir_field).With(Grow(1.0F))}.With(Spacing(8.0F)));

    View ssh_fields = Column {
        FormSectionHeader(app::strings::session_section_connection),
        Row {
            TextField(form.host)
                .Placeholder(app::strings::field_host)
                .Variant(TextFieldVariant::Outlined)
                .OnChanged([form_state, show_required_error](const TextEditingValue& v) {
                    show_required_error = false;
                    form_state.Update([v](QuickConnectForm& f) { f.host = v; });
                })
                .With(Grow(1.0F)),
            std::move(port_field).With(Frame{.width = 88.0F}),
        }.With(Spacing(8.0F)),
        std::move(user_name_row),
        FormSectionHeader(app::strings::session_section_auth),
        GlyphSegmentedBar(
            std::vector<GlyphSegmentItem>{
                {.icon = std::nullopt, .label = app::strings::auth_auto},
                {.icon = IconGlyph::Key, .label = app::strings::auth_key},
                {.icon = IconGlyph::Lock, .label = app::strings::auth_password},
                {.icon = std::nullopt, .label = app::strings::auth_kbdint},
            },
            auth_idx,
            [form_state](std::size_t idx) {
                form_state.Update([idx](QuickConnectForm& f) {
                    if (idx == 1U) f.auth = pssh::AuthMethod::PublicKey;
                    else if (idx == 2U) f.auth = pssh::AuthMethod::Password;
                    else if (idx == 3U) f.auth = pssh::AuthMethod::KeyboardInteractive;
                    else f.auth = pssh::AuthMethod::Auto;
                });
            }),
        Row {
            TextField(form.private_key_path)
                .Placeholder(app::strings::field_key_path)
                .Variant(TextFieldVariant::Outlined)
                .OnChanged([form_state](const TextEditingValue& v) {
                    form_state.Update([v](QuickConnectForm& f) { f.private_key_path = v; });
                })
                .With(Grow(1.0F)),
            IconActionButton(
                IconGlyph::Folder,
                app::strings::action_browse,
                [picker, tasks, form_state] {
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
                },
                IconButtonSize::Field),
            IconActionButton(
                IconGlyph::Key,
                app::strings::action_keys,
                [on_pick_key, form_state] {
                    if (!on_pick_key) return;
                    on_pick_key([form_state](std::string path) {
                        form_state.Update([path = std::move(path)](QuickConnectForm& f) {
                            f.private_key_path = TextEditingValue::FromText(path);
                        });
                    });
                },
                IconButtonSize::Field),
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
        std::move(secrets_row),
        Switch(app::strings::field_remember_credentials, form.remember_credentials)
            .OnChanged([form_state](bool on) {
                form_state.Update([on](QuickConnectForm& f) {
                    f.remember_credentials = on;
                });
            }),
        Divider().With(Padding(EdgeInsets::Symmetric(0.0F, 4.0F))),
        FormSectionHeader(app::strings::session_section_advanced),
        std::move(group_sftp_row),
        FormFieldLabel(app::strings::field_jump_host),
        DropdownSelect(
            std::move(jump_dropdown_options),
            selected_jump_idx,
            [form_state, jump_ids](std::size_t idx) {
                if (idx >= jump_ids.size()) return;
                const std::string chosen = jump_ids[idx];
                form_state.Update([chosen](QuickConnectForm& f) { f.jump_host_id = chosen; });
            },
            app::strings::field_jump_host,
            320.0F),
        FormFieldLabel(app::strings::tunnels_title),
        saved_tunnel_views.empty()
            ? View{}
            : Column(std::move(saved_tunnel_views)).With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        GlyphSegmentedBar(
            std::vector<GlyphSegmentItem>{
                {.icon = std::nullopt, .label = app::strings::tunnel_kind_local},
                {.icon = std::nullopt, .label = app::strings::tunnel_kind_socks5},
            },
            tun_draft.kind == pssh::TunnelKind::LocalForward ? std::size_t{0} : std::size_t{1},
            [draft_tunnel](std::size_t idx) {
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
            IconActionButton(
                IconGlyph::Add,
                app::strings::tunnel_add,
                [form_state, draft_tunnel, toast] {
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
                },
                IconButtonSize::Field),
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));

    View extra_name_group_row = is_compact
        ? View(Column {
              TextField(form.name)
                  .Placeholder(app::strings::field_name)
                  .Variant(TextFieldVariant::Outlined)
                  .OnChanged([form_state](const TextEditingValue& v) {
                      form_state.Update([v](QuickConnectForm& f) { f.name = v; });
                  }),
              TextField(form.group)
                  .Placeholder(app::strings::field_group)
                  .Variant(TextFieldVariant::Outlined)
                  .OnChanged([form_state](const TextEditingValue& v) {
                      form_state.Update([v](QuickConnectForm& f) { f.group = v; });
                  }),
          }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)))
        : View(Row {
              TextField(form.name)
                  .Placeholder(app::strings::field_name)
                  .Variant(TextFieldVariant::Outlined)
                  .OnChanged([form_state](const TextEditingValue& v) {
                      form_state.Update([v](QuickConnectForm& f) { f.name = v; });
                  })
                  .With(Grow(1.0F)),
              TextField(form.group)
                  .Placeholder(app::strings::field_group)
                  .Variant(TextFieldVariant::Outlined)
                  .OnChanged([form_state](const TextEditingValue& v) {
                      form_state.Update([v](QuickConnectForm& f) { f.group = v; });
                  })
                  .With(Grow(1.0F)),
          }.With(Spacing(8.0F)));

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
        FormSectionHeader(app::strings::session_section_connection),
        Row {
            TextField(form.serial_port)
                .Placeholder(app::strings::field_serial_port)
                .Variant(TextFieldVariant::Outlined)
                .OnChanged([form_state, show_required_error](const TextEditingValue& v) {
                    show_required_error = false;
                    form_state.Update([v](QuickConnectForm& f) { f.serial_port = v; });
                })
                .With(Grow(1.0F)),
            IconActionButton(
                IconGlyph::Refresh,
                app::strings::serial_refresh_ports,
                [tasks, serial_ports] {
                    tasks.Launch([serial_ports]() -> Task<void> { co_await RefreshSerialPortsAsync(serial_ports); });
                },
                IconButtonSize::Field),
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
        port_chips.empty()
            ? View(Text(app::strings::serial_no_ports)
                       .Style({Font::System(11.5F), colors.on_surface_variant}))
            : Flow(std::move(port_chips)).With(Spacing(5.0F)),
        FormFieldLabel(app::strings::field_serial_baud),
        Flow(std::move(baud_chips)).With(Spacing(5.0F)),
        TextField(form.serial_baud_input)
            .Placeholder(app::strings::field_serial_custom_baud)
            .Variant(TextFieldVariant::Outlined)
            .OnChanged([form_state](const TextEditingValue& v) {
                form_state.Update([v](QuickConnectForm& f) {
                    f.serial_baud_input = v;
                    f.serial_baud = ParsePositiveBaud(v.text).value_or(0);
                });
            }),
        FormFieldLabel(app::strings::field_serial_databits),
        GlyphSegmentedBar(
            std::vector<GlyphSegmentItem>{
                {.label = "5"}, {.label = "6"}, {.label = "7"}, {.label = "8"},
            },
            databits_idx,
            [form_state](std::size_t idx) {
                form_state.Update([idx](QuickConnectForm& f) {
                    f.serial_data_bits = static_cast<std::uint8_t>(std::min<std::size_t>(idx, 3U) + 5U);
                });
            }),
        FormFieldLabel(app::strings::field_serial_stopbits),
        GlyphSegmentedBar(
            std::vector<GlyphSegmentItem>{
                {.label = "1"}, {.label = "1.5"}, {.label = "2"},
            },
            stopbits_idx,
            [form_state](std::size_t idx) {
                form_state.Update([idx](QuickConnectForm& f) {
                    if (idx == 1U) f.serial_stop_bits = pt::SerialStopBits::OnePointFive;
                    else if (idx == 2U) f.serial_stop_bits = pt::SerialStopBits::Two;
                    else f.serial_stop_bits = pt::SerialStopBits::One;
                });
            }),
        FormFieldLabel(app::strings::field_serial_parity),
        GlyphSegmentedBar(
            std::vector<GlyphSegmentItem>{
                {.label = app::strings::serial_parity_none},
                {.label = app::strings::serial_parity_odd},
                {.label = app::strings::serial_parity_even},
            },
            parity_idx,
            [form_state](std::size_t idx) {
                form_state.Update([idx](QuickConnectForm& f) {
                    if (idx == 1U) f.serial_parity = pt::SerialParity::Odd;
                    else if (idx == 2U) f.serial_parity = pt::SerialParity::Even;
                    else f.serial_parity = pt::SerialParity::None;
                });
            }),
        FormFieldLabel(app::strings::field_serial_flow),
        GlyphSegmentedBar(
            std::vector<GlyphSegmentItem>{
                {.label = app::strings::serial_flow_none},
                {.label = app::strings::serial_flow_sw},
                {.label = app::strings::serial_flow_hw},
            },
            flow_idx,
            [form_state](std::size_t idx) {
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
        extra_name_group_row,
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));

    View tcp_fields = Column {
        FormSectionHeader(app::strings::session_section_connection),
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
        }.With(Spacing(8.0F)),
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
        extra_name_group_row,
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));

    View unix_fields = Column {
        FormSectionHeader(app::strings::session_section_connection),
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
        extra_name_group_row,
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));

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
        FormSectionHeader(app::strings::session_section_connection),
        GlyphSegmentedBar(
            std::vector<GlyphSegmentItem>{
                {.icon = IconGlyph::Container, .label = "Docker"},
                {.icon = IconGlyph::Container, .label = "Podman"},
            },
            form.container_runtime == pt::ContainerRuntime::Podman ? std::size_t{1} : std::size_t{0},
            [form_state](std::size_t idx) {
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
            IconActionButton(
                IconGlyph::Refresh,
                app::strings::discover_refresh,
                [tasks, containers] {
                    tasks.Launch([containers]() -> Task<void> { co_await RefreshContainersAsync(containers); });
                },
                IconButtonSize::Field),
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
        container_chips.empty()
            ? View(Text(app::strings::no_containers)
                       .Style({Font::System(11.5F), colors.on_surface_variant}))
            : Flow(std::move(container_chips)).With(Spacing(5.0F)),
        TextField(form.container_shell)
            .Placeholder(app::strings::field_container_shell)
            .Variant(TextFieldVariant::Outlined)
            .OnChanged([form_state](const TextEditingValue& v) {
                form_state.Update([v](QuickConnectForm& f) { f.container_shell = v; });
            }),
        extra_name_group_row,
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));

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
        FormSectionHeader(app::strings::session_section_connection),
        Row {
            TextField(form.wsl_distro)
                .Placeholder(app::strings::field_wsl_distro)
                .Variant(TextFieldVariant::Outlined)
                .OnChanged([form_state, show_required_error](const TextEditingValue& v) {
                    show_required_error = false;
                    form_state.Update([v](QuickConnectForm& f) { f.wsl_distro = v; });
                })
                .With(Grow(1.0F)),
            IconActionButton(
                IconGlyph::Refresh,
                app::strings::discover_refresh,
                [tasks, wsl_distros] {
                    tasks.Launch([wsl_distros]() -> Task<void> { co_await RefreshWslAsync(wsl_distros); });
                },
                IconButtonSize::Field),
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
        wsl_chips.empty()
            ? View(Text(app::strings::no_wsl_distros)
                       .Style({Font::System(11.5F), colors.on_surface_variant}))
            : Flow(std::move(wsl_chips)).With(Spacing(5.0F)),
        TextField(form.wsl_user)
            .Placeholder(app::strings::field_wsl_user)
            .Variant(TextFieldVariant::Outlined)
            .OnChanged([form_state](const TextEditingValue& v) {
                form_state.Update([v](QuickConnectForm& f) { f.wsl_user = v; });
            }),
        extra_name_group_row,
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));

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
    std::vector<DropdownOption> proto_dropdown_options;
    proto_dropdown_options.reserve(proto_choices.size());
    std::size_t proto_idx = 0;
    IconGlyph header_glyph = IconGlyph::Connect;
    for (std::size_t i = 0; i < proto_choices.size(); ++i) {
        if (proto_choices[i].proto == proto) {
            proto_idx = i;
            header_glyph = proto_choices[i].icon;
        }
        proto_dropdown_options.push_back(DropdownOption{
            .icon = proto_choices[i].icon,
            .icon_color = ProtoAccentColor(proto_choices[i].proto, colors, pal),
            .label = UseString(proto_choices[i].label),
            .key = "proto_" + std::to_string(static_cast<int>(proto_choices[i].proto)),
        });
    }

    View body_content = Column {
        FormFieldLabel(app::strings::session_section_protocol),
        DropdownSelect(
            std::move(proto_dropdown_options),
            proto_idx,
            [form_state, show_required_error, proto_choices](std::size_t idx) {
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
            },
            app::strings::session_section_protocol,
            260.0F),
        ScrollPane(
            Column {
                std::move(body_fields),
            }.With(Padding(EdgeInsets{.right = 4.0F, .bottom = 6.0F}),
                   CrossAlign(CrossAxisAlignment::Stretch)),
            560.0F)
            .With(Grow(1.0F)),
        show_required_error.Get()
            ? View(Text(ValidationErrorFor(proto)).Style({Font::System(12.0F), colors.error}))
            : View{},
    }.With(Grow(1.0F), Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch));

    return DialogScaffold(
        DialogHeader(
            is_edit ? app::strings::dialog_edit_session : app::strings::dialog_add_session,
            [ctx] { (void)ctx.Dismiss(); },
            {},
            header_glyph),
        std::move(body_content),
        DialogActionsBar({
            ActionButton(app::strings::action_cancel, [ctx] { (void)ctx.Dismiss(); }, ActionTone::Ghost),
            ActionButton(
                app::strings::action_save_host,
                [ctx, form_state, show_required_error, on_save_host] {
                    const QuickConnectForm& f = form_state.Get();
                    if (!ValidateDialogForm(f)) {
                        show_required_error = true;
                        return;
                    }
                    auto submission = BuildSessionSubmission(f);
                    const bool saved = on_save_host && on_save_host(submission);
                    ps::SecureClearHostSecret(submission.secret);
                    if (saved) (void)ctx.Dismiss();
                    else form_state.Update([&](QuickConnectForm& draft) {
                        draft.editing_host_id = submission.host.id;
                    });
                },
                ActionTone::Secondary),
            ActionButton(
                app::strings::action_ssh_connect,
                [ctx, form_state, saved_hosts, show_required_error, on_connect] {
                    const QuickConnectForm& f = form_state.Get();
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
        590.0F);
}

// 打开会话表单，持久化失败时保留输入以便重试
export void ShowSessionDialog(
    const DialogHandle& dialogs,
    QuickConnectForm initial_form,
    bool is_edit,
    State<std::vector<ps::SavedHost>> saved_hosts,
    std::function<void(ConnectRequest)> on_connect,
    std::function<bool(const SavedSessionSubmission&)> on_save_host,
    std::function<void(std::function<void(std::string)>)> on_pick_key) {
    const State<QuickConnectForm> form_state(std::move(initial_form));
    dialogs.Show(
        [is_edit, form_state, saved_hosts,
         on_connect = std::move(on_connect),
         on_save_host = std::move(on_save_host),
         on_pick_key = std::move(on_pick_key)](DialogContext ctx) -> View {
            return SessionDialogContent(
                ctx,
                is_edit,
                form_state,
                saved_hosts,
                on_connect,
                on_save_host,
                on_pick_key);
        },
        DialogOptions{.dismiss_on_outside_press = false});
}

// 以会话配置和凭据占位提示初始化编辑弹窗
export void ShowEditSessionDialog(
    const DialogHandle& dialogs,
    const ps::SavedHost& host,
    State<std::vector<ps::SavedHost>> saved_hosts,
    std::function<void(ConnectRequest)> on_connect,
    std::function<bool(const SavedSessionSubmission&)> on_save_host,
    std::function<void(std::function<void(std::string)>)> on_pick_key) {
    ShowSessionDialog(
        dialogs,
        FormFromSavedHost(host),
        true,
        std::move(saved_hosts),
        std::move(on_connect),
        std::move(on_save_host),
        std::move(on_pick_key));
}

} // namespace paniterm::ui
