export module paniterm.ui.keys;

import std;
import mcpplibs.os;
import huxerui;
import app.resources;
import paniterm.ssh;

using namespace huxerui;
namespace pssh = paniterm::ssh;

namespace paniterm::ui {

namespace {

[[huxerui::composable]]
View KeyManagerDialogContent(
    DialogContext ctx,
    std::function<void(std::string)> on_select_private_key) {
    const ThemeSpec& theme = UseTheme();
    const ColorScheme& colors = theme.colors;
    const ApplicationHandle application = UseApplication();

    const State<int> tab_index = UseState(0);
    const State<std::vector<pssh::SshKeyEntry>> keys = UseState(pssh::DiscoverSshKeys());
    const State<std::vector<pssh::KnownHostEntry>> known_hosts = UseState(pssh::ListKnownHosts());
    const State<TextEditingValue> filename_input = UseState(TextEditingValue{.text = "id_ecdsa_paniterm"});
    const State<TextEditingValue> comment_input = UseState(TextEditingValue{.text = "paniterm"});
    const State<std::string> feedback = UseState(std::string{});
    const State<bool> feedback_error = UseState(false);

    const int active_tab = tab_index.Get();
    const std::vector<pssh::SshKeyEntry>& key_list = keys;
    const std::vector<pssh::KnownHostEntry>& host_list = known_hosts;
    const std::string& status_msg = feedback;

    std::vector<View> list_rows;
    if (active_tab == 0) {
        if (key_list.empty()) {
            list_rows.push_back(
                Text(app::strings::keys_empty)
                    .Style({Font::System(12.0F), colors.on_surface_variant}));
        } else {
            for (const auto& entry : key_list) {
                const std::string meta =
                    (entry.key_type.empty() ? std::string("unknown") : entry.key_type) +
                    (entry.fingerprint.empty() ? std::string() : ("  |  " + entry.fingerprint));
                const std::string priv_utf8 = mcpplibs::os::fs::utf8(entry.private_path);

                list_rows.push_back(Column {
                    Row {
                        Text(entry.name)
                            .Style({Font::System(13.0F).WithWeight(FontWeight::SemiBold), colors.on_surface})
                            .With(Grow(1.0F)),
                        entry.has_private
                            ? Text(app::strings::keys_has_private)
                                  .Style({Font::System(11.0F), colors.primary})
                            : Text(app::strings::keys_pub_only)
                                  .Style({Font::System(11.0F), colors.on_surface_variant}),
                    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
                    Text(meta)
                        .Style({Font::Monospace(11.0F), colors.on_surface_variant})
                        .LineLimit(1),
                    Row {
                        entry.has_private && on_select_private_key
                            ? View(Chip(app::images::icon_key, app::strings::keys_use, false)
                                       .OnChanged([ctx, on_select_private_key, priv_utf8](bool) {
                                           on_select_private_key(priv_utf8);
                                           (void)ctx.Dismiss();
                                       }))
                            : View{},
                        !entry.public_key_line.empty()
                            ? View(Chip(app::images::icon_copy, app::strings::keys_copy_pub, false)
                                       .OnChanged([application, feedback, feedback_error, pub = entry.public_key_line](bool) {
                                           if (auto cb = application.Clipboard()) {
                                               (void)cb->WriteText(pub);
                                           }
                                           feedback_error = false;
                                           feedback = "COPIED";
                                       }))
                            : View{},
                    }.With(Spacing(6.0F)),
                }
                    .With(Padding(8.0F), Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch),
                          CornerRadius(6.0F), Background(colors.surface_container_low))
                    .Key("key:" + entry.name));
            }
        }
    } else {
        if (host_list.empty()) {
            list_rows.push_back(
                Text(app::strings::known_hosts_empty)
                    .Style({Font::System(12.0F), colors.on_surface_variant}));
        } else {
            for (const auto& kh : host_list) {
                list_rows.push_back(Row {
                    Column {
                        Text(kh.host_pattern)
                            .Style({Font::System(13.0F).WithWeight(FontWeight::SemiBold), colors.on_surface})
                            .LineLimit(1),
                        Text(kh.key_type + "  " + kh.key_prefix)
                            .Style({Font::Monospace(11.0F), colors.on_surface_variant})
                            .LineLimit(1),
                    }.With(Grow(1.0F), Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)),
                    IconButton(app::images::icon_delete, app::strings::known_hosts_remove)
                        .With(Tooltip(app::strings::known_hosts_remove))
                        .OnClick([known_hosts, feedback, feedback_error, idx = kh.index] {
                            if (pssh::RemoveKnownHostEntry(idx)) {
                                feedback_error = false;
                                feedback = std::string{};
                                known_hosts = pssh::ListKnownHosts();
                            } else {
                                feedback_error = true;
                                feedback = "Failed to remove known_hosts entry";
                            }
                        }),
                }
                    .With(Padding(8.0F), Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center),
                          CornerRadius(6.0F), Background(colors.surface_container_low))
                    .Key("kh:" + std::to_string(kh.index) + ":" + kh.host_pattern));
            }
        }
    }

    const bool is_compact = UseViewportClass() == ViewportClass::Compact;
    View feedback_view = View{};
    if (status_msg == "COPIED") {
        feedback_view = Text(app::strings::keys_copied).Style({Font::System(12.0F), colors.primary});
    } else if (!status_msg.empty()) {
        feedback_view = Text(status_msg).Style({Font::System(12.0F), feedback_error.Get() ? colors.error : colors.primary});
    }

    return Column {
        Row {
            Text(app::strings::keys_title, TextRole::Title).With(Grow(1.0F)),
            IconButton(app::images::icon_close, app::strings::keys_close)
                .With(Tooltip(app::strings::keys_close))
                .OnClick([ctx] { (void)ctx.Dismiss(); }),
        }.With(CrossAlign(CrossAxisAlignment::Center)),
        Flow {
            Chip(app::images::icon_key, app::strings::keys_tab_keys, active_tab == 0).OnChanged([tab_index](bool on) {
                if (on) tab_index = 0;
            }),
            Chip(app::images::icon_shield, app::strings::keys_tab_known_hosts, active_tab == 1).OnChanged([tab_index, known_hosts](bool on) {
                if (on) {
                    tab_index = 1;
                    known_hosts = pssh::ListKnownHosts();
                }
            }),
        }.With(Spacing(theme.spacing.small)),
        active_tab == 0
            ? [&]() -> View {
                  View filename_field = TextField(filename_input.Get())
                      .Placeholder(app::strings::keys_filename)
                      .Variant(TextFieldVariant::Outlined)
                      .OnChanged([filename_input](const TextEditingValue& v) { filename_input = v; });
                  View comment_field = TextField(comment_input.Get())
                      .Placeholder(app::strings::keys_comment)
                      .Variant(TextFieldVariant::Outlined)
                      .OnChanged([comment_input](const TextEditingValue& v) { comment_input = v; });
                  View generate_btn = Button(app::strings::keys_generate_btn)
                      .OnClick([filename_input, comment_input, keys, feedback, feedback_error] {
                          const auto res = pssh::GenerateEcdsaKeyPair(
                              pssh::DefaultSshDir(),
                              filename_input.Get().text,
                              comment_input.Get().text);
                          if (!res.Succeeded()) {
                              feedback_error = true;
                              feedback = res.Error().message;
                              return;
                          }
                          feedback_error = false;
                          feedback = res.Value().fingerprint;
                          keys = pssh::DiscoverSshKeys();
                      });
                  return Column {
                      Text(app::strings::keys_compat_hint)
                          .Style({Font::System(11.0F), colors.on_surface_variant}),
                      Text(app::strings::keys_generate_title, TextRole::Label),
                      is_compact
                          ? View(Column {
                                std::move(filename_field),
                                Row {
                                    std::move(comment_field).With(Grow(1.0F)),
                                    std::move(generate_btn),
                                }.With(Spacing(theme.spacing.small), CrossAlign(CrossAxisAlignment::Center)),
                            }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)))
                          : View(Row {
                                std::move(filename_field).With(Grow(1.0F)),
                                std::move(comment_field).With(Grow(1.0F)),
                                std::move(generate_btn),
                            }.With(Spacing(theme.spacing.small), CrossAlign(CrossAxisAlignment::Center))),
                  }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch));
              }()
            : View{},
        std::move(feedback_view),
        ScrollView(
            Column(std::move(list_rows)).With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)))
            .With(Grow(1.0F), ScrollBar{}),
    }.With(
        Frame{
            .width = is_compact ? 336.0F : 560.0F,
            .height = is_compact ? 420.0F : 480.0F,
            .max_width = 580.0F,
        },
        Padding(is_compact ? theme.spacing.medium : theme.spacing.large),
        Spacing(theme.spacing.small),
        CrossAlign(CrossAxisAlignment::Stretch));
}

} // namespace

export void ShowKeyManagerDialog(
    const DialogHandle& dialogs,
    std::function<void(std::string)> on_select_private_key) {
    dialogs.Show([on_select_private_key = std::move(on_select_private_key)](DialogContext ctx) -> View {
        return KeyManagerDialogContent(ctx, on_select_private_key);
    });
}

} // namespace paniterm::ui
