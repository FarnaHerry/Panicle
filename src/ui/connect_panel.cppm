export module panicle.ui.connect;

import std;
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
    TextEditingValue host{.text = "127.0.0.1"};
    TextEditingValue port{.text = "22"};
    TextEditingValue username{.text = "root"};
    pssh::AuthMethod auth = pssh::AuthMethod::Auto;
    TextEditingValue private_key_path;
    TextEditingValue passphrase;
    TextEditingValue password;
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

export pssh::HostConfig BuildHostConfig(const QuickConnectForm& form) {
    return pssh::HostConfig{
        .host = form.host.text,
        .port = ParsePortOrDefault(form.port.text),
        .username = form.username.text,
        .auth = form.auth,
        .private_key_path = form.private_key_path.text,
        .passphrase = form.passphrase.text,
        .password = form.password.text,
    };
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
            const std::string message =
                (challenge.mismatch
                     ? "The host key for " + challenge.host + ":" + std::to_string(challenge.port) +
                           " does NOT match known_hosts!\n\n"
                     : "First connection to " + challenge.host + ":" + std::to_string(challenge.port) +
                           ".\n\n") +
                "Key type: " + challenge.key_type + "\n" +
                "Fingerprint: " + challenge.sha256_fingerprint;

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
    std::function<void(pssh::HostConfig)> on_connect,
    std::function<void(ps::SavedHost)> on_save_host,
    std::function<void(std::string)> on_delete_host) {
    const ThemeSpec& theme = UseTheme();
    const QuickConnectForm& form = form_state;
    const std::vector<ps::SavedHost>& hosts = saved_hosts;

    std::vector<View> host_rows;
    if (hosts.empty()) {
        host_rows.push_back(
            Text(app::strings::empty_saved_hosts)
                .Style({Font::System(12.0F), theme.colors.on_surface_variant}));
    } else {
        for (const auto& h : hosts) {
            host_rows.push_back(Row {
                Button(h.name.empty() ? (h.username + "@" + h.host) : h.name)
                    .OnClick([form_state, h, on_connect] {
                        form_state.Update([h](QuickConnectForm& f) {
                            f.name.text = h.name;
                            f.host.text = h.host;
                            f.port.text = std::to_string(h.port);
                            f.username.text = h.username;
                            f.auth = h.auth;
                            f.private_key_path.text = h.private_key_path;
                        });
                        on_connect(pssh::HostConfig{
                            .host = h.host,
                            .port = h.port,
                            .username = h.username,
                            .auth = h.auth,
                            .private_key_path = h.private_key_path,
                            .passphrase = form_state.Get().passphrase.text,
                            .password = form_state.Get().password.text,
                        });
                    })
                    .With(Grow(1.0F)),
                Button("x").OnClick([on_delete_host, id = h.id] { on_delete_host(id); }),
            }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)).Key(h.id));
        }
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
        TextField(form.private_key_path)
            .Placeholder(app::strings::field_key_path)
            .Variant(TextFieldVariant::Outlined)
            .OnChanged([form_state](const TextEditingValue& v) {
                form_state.Update([v](QuickConnectForm& f) { f.private_key_path = v; });
            }),
        TextField(form.passphrase)
            .Placeholder(app::strings::field_passphrase)
            .Variant(TextFieldVariant::Outlined)
            .Secure(true)
            .OnChanged([form_state](const TextEditingValue& v) {
                form_state.Update([v](QuickConnectForm& f) { f.passphrase = v; });
            }),
        TextField(form.name)
            .Placeholder(app::strings::field_name)
            .Variant(TextFieldVariant::Outlined)
            .OnChanged([form_state](const TextEditingValue& v) {
                form_state.Update([v](QuickConnectForm& f) { f.name = v; });
            }),
        Row {
            Button(app::strings::action_ssh_connect)
                .OnClick([form_state, on_connect] { on_connect(BuildHostConfig(form_state.Get())); })
                .With(Grow(1.0F)),
            Button(app::strings::action_save_host)
                .OnClick([form_state, on_save_host] {
                    const QuickConnectForm f = form_state.Get();
                    const std::uint16_t port = ParsePortOrDefault(f.port.text);
                    if (f.host.text.empty() || f.username.text.empty()) return;
                    on_save_host(ps::SavedHost{
                        .id = ps::MakeHostId(f.host.text, port, f.username.text),
                        .name = f.name.text.empty() ? (f.username.text + "@" + f.host.text) : f.name.text,
                        .host = f.host.text,
                        .port = port,
                        .username = f.username.text,
                        .auth = f.auth,
                        .private_key_path = f.private_key_path.text,
                    });
                }),
        }.With(Spacing(theme.spacing.small)),
        Divider(),
        Text(app::strings::section_saved_hosts, TextRole::Title),
        Column(std::move(host_rows)).With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    }.With(Padding(theme.spacing.medium), Spacing(theme.spacing.small), CrossAlign(CrossAxisAlignment::Stretch)))
        .With(Frame{.width = 290.0F}, ScrollBar{}, Background(theme.colors.surface_container_low));
}

} // namespace panicle::ui
