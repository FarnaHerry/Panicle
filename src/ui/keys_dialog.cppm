export module paniterm.ui.keys;

import std;
import mcpplibs.os;
import huxerui;
import app.resources;
import paniterm.log;
import paniterm.settings;
import paniterm.ssh;
import paniterm.ui.kit;
import paniterm.ui.windows;

using namespace huxerui;
namespace pssh = paniterm::ssh;
namespace ps = paniterm::session;
namespace plog = paniterm::log;

namespace paniterm::ui {

namespace {

[[huxerui::composable]]
View KeyManagerBody(
    std::function<void()> on_close,
    std::function<void(std::string)> on_select_private_key,
    bool standalone_window) {
    const ThemeSpec& theme = UseTheme();
    const ColorScheme& colors = theme.colors;
    const ApplicationHandle application = UseApplication();
    const ToastHandle toast = UseToast();
    const bool is_compact = UseViewportClass() == ViewportClass::Compact;

    const State<int> tab_index = UseState(0);
    const State<std::vector<pssh::SshKeyEntry>> keys = UseState(pssh::DiscoverSshKeys());
    const State<std::vector<pssh::KnownHostEntry>> known_hosts = UseState(pssh::ListKnownHosts());
    const State<TextEditingValue> filename_input = UseState(TextEditingValue{.text = "id_ecdsa_paniterm"});
    const State<TextEditingValue> comment_input = UseState(TextEditingValue{.text = "paniterm"});

    const int active_tab = tab_index.Get();
    const std::vector<pssh::SshKeyEntry>& key_list = keys;
    const std::vector<pssh::KnownHostEntry>& host_list = known_hosts;

    std::vector<View> list_rows;
    if (active_tab == 0) {
        if (key_list.empty()) {
            list_rows.push_back(
                Text(app::strings::keys_empty)
                    .Style({Font::System(12.5F), colors.on_surface_variant}));
        } else {
            for (const auto& entry : key_list) {
                const std::string meta =
                    (entry.key_type.empty() ? std::string("unknown") : entry.key_type) +
                    (entry.fingerprint.empty() ? std::string() : ("  |  " + entry.fingerprint));
                const std::string priv_utf8 = mcpplibs::os::fs::utf8(entry.private_path);

                std::vector<View> row_actions;
                if (entry.has_private && on_select_private_key) {
                    row_actions.push_back(
                        ActionButton(
                            app::strings::keys_use,
                            [on_close, on_select_private_key, priv_utf8] {
                                on_select_private_key(priv_utf8);
                                if (on_close) on_close();
                            },
                            ActionTone::Primary));
                }
                if (!entry.public_key_line.empty()) {
                    row_actions.push_back(
                        ActionButton(
                            app::strings::keys_copy_pub,
                            [application, toast, pub = entry.public_key_line] {
                                if (auto cb = application.Clipboard()) {
                                    (void)cb->WriteText(pub);
                                    toast.Show(app::strings::toast_copied);
                                }
                            },
                            ActionTone::Secondary));
                }

                list_rows.push_back(Column {
                    Row {
                        Text(entry.name)
                            .Style({Font::System(13.0F).WithWeight(FontWeight::SemiBold), colors.on_surface})
                            .With(Grow(1.0F)),
                        entry.has_private
                            ? Text(app::strings::keys_has_private)
                                  .Style({Font::System(11.5F), colors.primary})
                            : Text(app::strings::keys_pub_only)
                                  .Style({Font::System(11.5F), colors.on_surface_variant}),
                    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
                    Text(meta)
                        .Style({Font::Monospace(11.0F), colors.on_surface_variant})
                        .LineLimit(1),
                    row_actions.empty()
                        ? View{}
                        : Flow(std::move(row_actions)).With(Spacing(8.0F)),
                }
                    .With(Padding(10.0F), Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch),
                          CornerRadius(theme.shapes.small), Background(colors.surface_container))
                    .Key("key:" + entry.name));
            }
        }
    } else {
        if (host_list.empty()) {
            list_rows.push_back(
                Text(app::strings::known_hosts_empty)
                    .Style({Font::System(12.5F), colors.on_surface_variant}));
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
                        .OnClick([known_hosts, toast, idx = kh.index, pattern = kh.host_pattern] {
                            if (pssh::RemoveKnownHostEntry(idx)) {
                                plog::LogInfo("keys", "Removed known_hosts entry: " + pattern);
                                known_hosts = pssh::ListKnownHosts();
                                toast.Show(app::strings::toast_known_host_removed);
                            } else {
                                plog::LogError("keys", "Failed to remove known_hosts entry: " + pattern);
                                toast.Show(app::strings::toast_known_host_remove_failed);
                            }
                        }),
                }
                    .With(Padding(10.0F), Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center),
                          CornerRadius(theme.shapes.small), Background(colors.surface_container))
                    .Key("kh:" + std::to_string(kh.index) + ":" + kh.host_pattern));
            }
        }
    }

    View generate_block = View{};
    if (active_tab == 0) {
        View filename_field = TextField(filename_input.Get())
            .Placeholder(app::strings::keys_filename)
            .Variant(TextFieldVariant::Outlined)
            .OnChanged([filename_input](const TextEditingValue& v) { filename_input = v; });
        View comment_field = TextField(comment_input.Get())
            .Placeholder(app::strings::keys_comment)
            .Variant(TextFieldVariant::Outlined)
            .OnChanged([comment_input](const TextEditingValue& v) { comment_input = v; });
        View generate_btn = ActionButton(
            app::strings::keys_generate_btn,
            [filename_input, comment_input, keys, toast] {
                const std::string name = filename_input.Get().text;
                const auto res = pssh::GenerateEcdsaKeyPair(
                    pssh::DefaultSshDir(),
                    name,
                    comment_input.Get().text);
                if (!res.Succeeded()) {
                    plog::LogError("keys", "Key generation failed (" + name + "): " + res.Error().message);
                    toast.Show(StringVariant(res.Error().message));
                    return;
                }
                plog::LogInfo("keys", "Generated ECDSA key pair: " + name + " (" + res.Value().fingerprint + ")");
                keys = pssh::DiscoverSshKeys();
                toast.Show(StringVariant::Format(app::strings::toast_key_generated, res.Value().fingerprint));
            },
            ActionTone::Primary);

        generate_block = Column {
            Text(app::strings::keys_generate_title, TextRole::Label),
            is_compact
                ? View(Column {
                      filename_field,
                      Row {
                          std::move(comment_field).With(Grow(1.0F)),
                          generate_btn,
                      }.With(Spacing(theme.spacing.small), CrossAlign(CrossAxisAlignment::Center)),
                  }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)))
                : View(Row {
                      std::move(filename_field).With(Grow(1.0F)),
                      std::move(comment_field).With(Grow(1.0F)),
                      generate_btn,
                  }.With(Spacing(theme.spacing.small), CrossAlign(CrossAxisAlignment::Center))),
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch));
    }

    return Column {
        standalone_window
            ? Row {
                  Text(app::strings::keys_title)
                      .Style({Font::System(17.5F).WithWeight(FontWeight::SemiBold), colors.on_surface})
                      .With(Grow(1.0F)),
              }.With(CrossAlign(CrossAxisAlignment::Center))
            : View{},
        SegmentedButton(
            std::vector<SegmentedButtonItem>{
                SegmentedButtonItem(app::images::icon_key, app::strings::keys_tab_keys),
                SegmentedButtonItem(app::images::icon_shield, app::strings::keys_tab_known_hosts),
            },
            static_cast<std::size_t>(active_tab))
            .OnChanged([tab_index, known_hosts](std::size_t idx) {
                tab_index = static_cast<int>(idx);
                if (idx == 1) {
                    known_hosts = pssh::ListKnownHosts();
                }
            }),
        generate_block,
        ScrollView(
            Column(std::move(list_rows)).With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)))
            .With(Grow(1.0F), ScrollBar{}),
    }.With(
        standalone_window ? Grow(1.0F) : Grow(1.0F),
        standalone_window ? Padding(EdgeInsets::All(20.0F)) : Padding(EdgeInsets::All(0.0F)),
        Spacing(theme.spacing.small + 4.0F),
        CrossAlign(CrossAxisAlignment::Stretch));
}

} // namespace

export void ShowKeyManagerDialog(
    const DialogHandle& dialogs,
    std::function<void(std::string)> on_select_private_key) {
    dialogs.Show([on_select_private_key = std::move(on_select_private_key)](DialogContext ctx) -> View {
        return DialogScaffold(
            DialogHeader(app::strings::keys_title, [ctx] { (void)ctx.Dismiss(); }),
            KeyManagerBody([ctx] { (void)ctx.Dismiss(); }, on_select_private_key, false),
            {},
            DialogSize::Wide,
            490.0F);
    });
}

export void OpenKeyManagerWindow(
    const ApplicationHandle& application,
    const DialogHandle& fallback_dialogs,
    const std::shared_ptr<ToolWindowRegistry>& registry,
    State<ps::AppSettings> settings_state,
    std::string window_title) {
    if (!application.SupportsMultipleWindows() || !registry) {
        ShowKeyManagerDialog(fallback_dialogs, {});
        return;
    }
    registry->OpenOrFocus(
        application,
        "keys",
        settings_state,
        WindowOptions{
            .title = window_title.empty() ? std::string("SSH Keys & Known Hosts") : std::move(window_title),
            .initial_size = {580.0F, 520.0F},
            .minimum_size = Size{420.0F, 400.0F},
        },
        [](WindowHandle win) -> View {
            return KeyManagerBody([win] { win.Close(); }, {}, true);
        });
}

} // namespace paniterm::ui
