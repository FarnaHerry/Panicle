export module panicle.ui.connect;

import std;
import mcpplibs.os;
import huxerui;
import app.resources;
import panicle.ssh;
import panicle.hosts;

using namespace huxerui;
namespace pssh = panicle::ssh;
namespace ps = panicle::session;

namespace panicle::ui {

export struct QuickConnectForm {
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
};

export struct ConnectRequest {
    pssh::HostConfig config;
    std::string default_remote_dir;
    std::string jump_error;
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

export ConnectRequest BuildConnectRequest(
    const QuickConnectForm& form,
    const std::vector<ps::SavedHost>& all_hosts) {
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
        .config = std::move(cfg),
        .default_remote_dir = form.default_remote_dir.text,
        .jump_error = std::move(jump_err),
    };
}

export ConnectRequest BuildConnectRequestFromSaved(
    const ps::SavedHost& h,
    const QuickConnectForm& secret_source,
    const std::vector<ps::SavedHost>& all_hosts) {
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
        .config = std::move(cfg),
        .default_remote_dir = h.default_remote_dir,
        .jump_error = std::move(jump_err),
    };
}

void LoadHostIntoForm(State<QuickConnectForm> form_state, const ps::SavedHost& h) {
    form_state.Update([h](QuickConnectForm& f) {
        f.name.text = h.name;
        f.group.text = h.group;
        f.host.text = h.host;
        f.port.text = std::to_string(h.port);
        f.username.text = h.username;
        f.auth = h.auth;
        f.private_key_path.text = h.private_key_path;
        f.default_remote_dir.text = h.default_remote_dir;
        f.jump_host_id = h.jump_host_id;
    });
}

export Task<bool> ConfirmHostKeyAsync(DialogHandle dialogs, pssh::HostKeyChallenge challenge) {
    co_return co_await AwaitCallback<bool>(
        [dialogs, challenge = std::move(challenge)](CallbackCompletion<bool> done) {
            auto settled = std::make_shared<std::atomic<bool>>(false);
            auto finish = [settled, done = std::move(done)](bool accepted) mutable {
                if (!settled->exchange(true)) {
                    done.Complete(accepted);
                }
            };
            auto layer_id = std::make_shared<LayerId>();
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

            *layer_id = dialogs.Show(
                title,
                message,
                app::strings::hostkey_trust,
                app::strings::hostkey_reject,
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
                if (!settled->exchange(true)) {
                    (void)dialogs.Dismiss(*layer_id);
                }
            };
        });
}

[[huxerui::composable]]
export View ConnectSidebar(
    State<QuickConnectForm> form_state,
    State<std::vector<ps::SavedHost>> saved_hosts,
    std::function<void(ConnectRequest)> on_connect,
    std::function<void(ps::SavedHost)> on_save_host,
    std::function<void(std::string)> on_delete_host,
    std::function<void()> on_open_keys) {
    const ThemeSpec& theme = UseTheme();
    const TaskScope tasks = UseTaskScope();
    const std::shared_ptr<FilePicker> picker = UseService<FilePicker>();
    const State<TextEditingValue> search_input = UseState(TextEditingValue{});
    const State<std::string> group_filter = UseState(std::string{});

    const QuickConnectForm& form = form_state;
    const std::vector<ps::SavedHost>& hosts = saved_hosts;
    const std::string active_group = group_filter.Get();
    const std::string search_text = search_input.Get().text;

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
        if (h.id == form_target_id) continue;
        if (h.id == form.jump_host_id) selected_jump_idx = jump_options.size();
        const std::string display = h.name.empty() ? (h.username + "@" + h.host) : h.name;
        jump_options.push_back({.id = h.id, .label = display + " (" + h.host + ")"});
    }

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
        std::string sub = h.username + "@" + h.host + ":" + std::to_string(h.port);
        if (!h.group.empty()) sub = "[" + h.group + "] " + sub;
        if (!h.jump_host_id.empty()) sub += "  -> jump";

        host_rows.push_back(Column {
            Row {
                Button(h.name.empty() ? (h.username + "@" + h.host) : h.name)
                    .OnClick([form_state, saved_hosts, h, on_connect] {
                        LoadHostIntoForm(form_state, h);
                        on_connect(BuildConnectRequestFromSaved(h, form_state.Get(), saved_hosts.Get()));
                    })
                    .With(Grow(1.0F)),
                Button(app::strings::action_edit)
                    .OnClick([form_state, h] { LoadHostIntoForm(form_state, h); }),
                Button("×")
                    .With(Tooltip(app::strings::action_delete))
                    .OnClick([on_delete_host, id = h.id] { on_delete_host(id); }),
            }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)),
            Text(sub)
                .Style({Font::Monospace(10.5F), theme.colors.on_surface_variant})
                .LineLimit(1),
        }
            .With(Padding(4.0F), Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch),
                  CornerRadius(6.0F), Background(theme.colors.surface_container))
            .Key(h.id));
    }

    if (host_rows.empty()) {
        host_rows.push_back(
            Text(app::strings::empty_saved_hosts)
                .Style({Font::System(12.0F), theme.colors.on_surface_variant}));
    }

    return ScrollView(Column {
        Text(app::strings::section_quick_connect, TextRole::Title),
        TextField(form.host)
            .Placeholder(app::strings::field_host)
            .Variant(TextFieldVariant::Outlined)
            .OnChanged([form_state](const TextEditingValue& v) {
                form_state.Update([v](QuickConnectForm& f) { f.host = v; });
            }),
        Row {
            TextField(form.username)
                .Placeholder(app::strings::field_user)
                .Variant(TextFieldVariant::Outlined)
                .OnChanged([form_state](const TextEditingValue& v) {
                    form_state.Update([v](QuickConnectForm& f) { f.username = v; });
                })
                .With(Grow(1.0F)),
            TextField(form.port)
                .Placeholder(app::strings::field_port)
                .Variant(TextFieldVariant::Outlined)
                .OnChanged([form_state](const TextEditingValue& v) {
                    form_state.Update([v](QuickConnectForm& f) { f.port = v; });
                })
                .With(Frame{.width = 76.0F}),
        }.With(Spacing(theme.spacing.small)),
        Flow {
            Chip(app::strings::auth_auto, form.auth == pssh::AuthMethod::Auto)
                .OnChanged([form_state](bool on) {
                    if (on) form_state.Update([](QuickConnectForm& f) { f.auth = pssh::AuthMethod::Auto; });
                }),
            Chip(app::strings::auth_key, form.auth == pssh::AuthMethod::PublicKey)
                .OnChanged([form_state](bool on) {
                    if (on) form_state.Update([](QuickConnectForm& f) { f.auth = pssh::AuthMethod::PublicKey; });
                }),
            Chip(app::strings::auth_password, form.auth == pssh::AuthMethod::Password)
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
            Button("...")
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
            Button(app::strings::action_keys)
                .OnClick([on_open_keys] {
                    if (on_open_keys) on_open_keys();
                }),
        }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)),
        TextField(form.passphrase)
            .Placeholder(app::strings::field_passphrase)
            .Variant(TextFieldVariant::Outlined)
            .Secure(true)
            .OnChanged([form_state](const TextEditingValue& v) {
                form_state.Update([v](QuickConnectForm& f) { f.passphrase = v; });
            }),
        Row {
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
        }.With(Spacing(theme.spacing.small)),
        TextField(form.default_remote_dir)
            .Placeholder(app::strings::field_remote_dir)
            .Variant(TextFieldVariant::Outlined)
            .OnChanged([form_state](const TextEditingValue& v) {
                form_state.Update([v](QuickConnectForm& f) { f.default_remote_dir = v; });
            }),
        Text(app::strings::field_jump_host)
            .Style({Font::System(11.5F), theme.colors.on_surface_variant}),
        Select(jump_options, selected_jump_idx, [](const JumpOption& opt) {
            return Text(opt.label).LineLimit(1).Key(opt.id.empty() ? std::string("__none__") : opt.id);
        })
            .Label(app::strings::field_jump_host)
            .OnChanged([form_state, jump_options](std::size_t idx) {
                if (idx >= jump_options.size()) return;
                const std::string chosen = jump_options[idx].id;
                form_state.Update([chosen](QuickConnectForm& f) { f.jump_host_id = chosen; });
            }),
        Row {
            Button(app::strings::action_ssh_connect)
                .OnClick([form_state, saved_hosts, on_connect] {
                    on_connect(BuildConnectRequest(form_state.Get(), saved_hosts.Get()));
                })
                .With(Grow(1.0F)),
            Button(app::strings::action_save_host)
                .OnClick([form_state, on_save_host] {
                    const QuickConnectForm f = form_state.Get();
                    const std::uint16_t port = ParsePortOrDefault(f.port.text);
                    if (f.host.text.empty() || f.username.text.empty()) return;
                    on_save_host(ps::SavedHost{
                        .id = ps::MakeHostId(f.host.text, port, f.username.text),
                        .name = f.name.text.empty() ? (f.username.text + "@" + f.host.text) : f.name.text,
                        .group = f.group.text,
                        .host = f.host.text,
                        .port = port,
                        .username = f.username.text,
                        .auth = f.auth,
                        .private_key_path = f.private_key_path.text,
                        .default_remote_dir = f.default_remote_dir.text,
                        .jump_host_id = f.jump_host_id,
                    });
                }),
        }.With(Spacing(theme.spacing.small)),
        Divider(),
        Text(app::strings::section_saved_hosts, TextRole::Title),
        TextField(search_input.Get())
            .Placeholder(app::strings::field_search)
            .Variant(TextFieldVariant::Outlined)
            .OnChanged([search_input](const TextEditingValue& v) {
                search_input.Update([v](TextEditingValue& cur) { cur = v; });
            }),
        !group_chips.empty()
            ? Flow(std::move(group_chips)).With(Spacing(4.0F))
            : View{},
        Column(std::move(host_rows)).With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    }.With(Padding(theme.spacing.medium), Spacing(theme.spacing.small), CrossAlign(CrossAxisAlignment::Stretch)))
        .With(Frame{.width = 320.0F}, ScrollBar{}, Background(theme.colors.surface_container_low));
}

} // namespace panicle::ui
