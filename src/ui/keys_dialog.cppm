export module paniterm.ui.keys;

import std;
import mcpplibs.os;
import huxerui;
import app.resources;
import paniterm.log;
import paniterm.settings;
import paniterm.ssh;
import paniterm.ui.icons;
import paniterm.ui.kit;
import paniterm.ui.palette;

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
    std::function<void()> on_known_hosts_changed) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const ColorScheme& colors = theme.colors;
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    const ApplicationHandle application = UseApplication();
    const DialogHandle dialogs = UseDialog();
    const TaskScope tasks = UseTaskScope();
    const ToastHandle toast = UseToast();
    const bool is_compact = UseViewportClass() == ViewportClass::Compact;

    const State<int> tab_index = UseState(0);
    const State<bool> generating = UseState(false);
    const State<std::vector<pssh::SshKeyEntry>> keys = UseState(std::vector<pssh::SshKeyEntry>{});
    const State<std::vector<pssh::KnownHostEntry>> known_hosts = UseState(std::vector<pssh::KnownHostEntry>{});
    const State<TextEditingValue> filename_input = UseState(TextEditingValue::FromText("id_ecdsa_paniterm"));
    const State<TextEditingValue> comment_input = UseState(TextEditingValue::FromText("paniterm"));

    auto reload_keys = [tasks, keys] {
        tasks.Launch([keys]() -> Task<void> {
            keys = co_await RunWorker([] { return pssh::DiscoverSshKeys(); });
        });
    };
    auto reload_known_hosts = [tasks, known_hosts] {
        tasks.Launch([known_hosts]() -> Task<void> {
            known_hosts = co_await RunWorker([] { return pssh::ListKnownHosts(); });
        });
    };

    Lifecycle([reload_keys, reload_known_hosts] {
        reload_keys();
        reload_known_hosts();
        return [] {};
    });

    const int active_tab = tab_index.Get();
    const std::vector<pssh::SshKeyEntry>& key_list = keys;
    const std::vector<pssh::KnownHostEntry>& host_list = known_hosts;

    std::vector<View> list_rows;
    if (active_tab == 0) {
        if (key_list.empty()) {
            list_rows.push_back(
                Text(app::strings::keys_empty)
                    .Style({fonts.Ui(12.5F), colors.on_surface_variant})
                    .With(Padding(EdgeInsets::Symmetric(4.0F, 8.0F))));
        } else {
            const std::string has_priv_txt = UseString(app::strings::keys_has_private);
            const std::string pub_only_txt = UseString(app::strings::keys_pub_only);
            for (const auto& entry : key_list) {
                const std::string meta =
                    (entry.key_type.empty() ? std::string("unknown") : entry.key_type) +
                    (entry.fingerprint.empty() ? std::string() : ("  ·  " + entry.fingerprint));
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
                        GlyphIcon(IconGlyph::Key, 14.5F, entry.has_private ? colors.primary : colors.on_surface_variant),
                        Text(entry.name)
                            .Style({fonts.Ui(13.0F).WithWeight(FontWeight::SemiBold), colors.on_surface})
                            .With(Grow(1.0F)),
                        entry.has_private
                            ? ProtocolBadge(has_priv_txt, pal.success, pal.success_container)
                            : ProtocolBadge(pub_only_txt, colors.on_surface_variant, colors.surface_container_high),
                    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
                    Text(meta)
                        .Style({fonts.Mono(11.0F), colors.on_surface_variant})
                        .LineLimit(1),
                    row_actions.empty()
                        ? View{}
                        : Flow(std::move(row_actions)).With(Spacing(8.0F)),
                }
                    .With(Padding(12.0F), Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch),
                          CornerRadius(theme.shapes.medium), Background(colors.surface_container),
                          Border{pal.border_subtle, 1.0F})
                    .Key("key:" + entry.name));
            }
        }
    } else {
        if (host_list.empty()) {
            list_rows.push_back(
                Text(app::strings::known_hosts_empty)
                    .Style({fonts.Ui(12.5F), colors.on_surface_variant})
                    .With(Padding(EdgeInsets::Symmetric(4.0F, 8.0F))));
        } else {
            for (const auto& kh : host_list) {
                const std::string detail_text = kh.key_type + "  " +
                    (kh.sha256_fingerprint.empty() ? kh.key_prefix : kh.sha256_fingerprint);
                list_rows.push_back(Row {
                    GlyphIcon(IconGlyph::Shield, 15.0F, colors.primary),
                    Column {
                        Text(kh.host_pattern)
                            .Style({fonts.Ui(13.0F).WithWeight(FontWeight::SemiBold), colors.on_surface})
                            .LineLimit(1),
                        Text(detail_text)
                            .Style({fonts.Mono(11.0F), colors.on_surface_variant})
                            .LineLimit(1),
                    }.With(Grow(1.0F), Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)),
                    IconActionButton(
                        IconGlyph::Delete,
                        app::strings::known_hosts_remove,
                        [dialogs, tasks, reload_known_hosts, toast, on_known_hosts_changed,
                         pattern = kh.host_pattern,
                         key_type = kh.key_type,
                         fp = kh.sha256_fingerprint] {
                            ShowConfirmDialog(
                                dialogs,
                                app::strings::confirm_remove_known_host_title,
                                StringVariant::Format(app::strings::confirm_remove_known_host_body, pattern),
                                app::strings::known_hosts_remove,
                                app::strings::action_cancel,
                                [tasks, reload_known_hosts, toast, pattern, key_type, fp, on_known_hosts_changed] {
                                    tasks.Launch([reload_known_hosts, toast, pattern, key_type, fp,
                                                  on_known_hosts_changed]() -> Task<void> {
                                        const bool ok = co_await RunWorker([pattern, key_type, fp] {
                                            return pssh::RemoveKnownHostEntryMatching(pattern, key_type, fp);
                                        });
                                        if (ok) {
                                            plog::LogInfo("keys", "Removed known_hosts entry: " + pattern);
                                            reload_known_hosts();
                                            if (on_known_hosts_changed) on_known_hosts_changed();
                                            toast.Show(app::strings::toast_known_host_removed);
                                        } else {
                                            plog::LogError("keys", "Failed to remove known_hosts entry: " + pattern);
                                            toast.Show(app::strings::toast_known_host_remove_failed);
                                        }
                                    });
                                },
                                true);
                        },
                        IconButtonSize::Compact,
                        false,
                        true,
                        true),
                }
                    .With(Padding(11.0F), Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center),
                          CornerRadius(theme.shapes.medium), Background(colors.surface_container),
                          Border{pal.border_subtle, 1.0F})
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
            [tasks, filename_input, comment_input, generating, reload_keys, toast] {
                if (generating.Get()) return;
                const std::string name = filename_input.Get().text;
                const std::string comment = comment_input.Get().text;
                generating = true;
                tasks.Launch([generating, reload_keys, toast, name, comment]() -> Task<void> {
                    const auto res = co_await RunWorker([name, comment] {
                        return pssh::GenerateEcdsaKeyPair(pssh::DefaultSshDir(), name, comment);
                    });
                    generating = false;
                    if (!res.Succeeded()) {
                        plog::LogError("keys", "Key generation failed (" + name + "): " + res.Error().message);
                        toast.Show(StringVariant(res.Error().message));
                        co_return;
                    }
                    plog::LogInfo("keys", "Generated ECDSA key pair: " + name + " (" + res.Value().fingerprint + ")");
                    reload_keys();
                    toast.Show(StringVariant::Format(app::strings::toast_key_generated, res.Value().fingerprint));
                });
            },
            ActionTone::Primary,
            !generating.Get());

        generate_block = Column {
            FormFieldLabel(app::strings::keys_generate_title),
            is_compact
                ? View(Column {
                      filename_field,
                      Row {
                          std::move(comment_field).With(Grow(1.0F)),
                          generate_btn,
                      }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
                  }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)))
                : View(Row {
                      std::move(filename_field).With(Grow(1.0F)),
                      std::move(comment_field).With(Grow(1.0F)),
                      generate_btn,
                  }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center))),
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch));
    }

    return Column {
        Row {
            GlyphSegmentedBar(
                std::vector<GlyphSegmentItem>{
                    {.icon = IconGlyph::Key, .label = app::strings::keys_tab_keys},
                    {.icon = IconGlyph::Shield, .label = app::strings::keys_tab_known_hosts},
                },
                static_cast<std::size_t>(active_tab),
                [tab_index, reload_keys, reload_known_hosts](std::size_t idx) {
                    tab_index = static_cast<int>(idx);
                    if (idx == 1) reload_known_hosts();
                    else reload_keys();
                })
                .With(Grow(1.0F)),
            IconActionButton(
                IconGlyph::Refresh,
                app::strings::discover_refresh,
                [active_tab, reload_keys, reload_known_hosts] {
                    if (active_tab == 1) reload_known_hosts();
                    else reload_keys();
                },
                IconButtonSize::Field),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
        generate_block,
        ScrollPane(
            Column(std::move(list_rows)).With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)),
            360.0F)
            .With(Grow(1.0F)),
    }.With(
        Grow(1.0F),
        Spacing(12.0F),
        CrossAlign(CrossAxisAlignment::Stretch));
}

} // namespace

export void ShowKeyManagerDialog(
    const DialogHandle& dialogs,
    std::function<void(std::string)> on_select_private_key,
    std::function<void()> on_known_hosts_changed = {}) {
    dialogs.Show(
        [on_select_private_key = std::move(on_select_private_key),
         on_known_hosts_changed = std::move(on_known_hosts_changed)](DialogContext ctx) -> View {
            return DialogScaffold(
                DialogHeader(app::strings::keys_title, [ctx] { (void)ctx.Dismiss(); }, {}, IconGlyph::Key),
                KeyManagerBody(
                    [ctx] { (void)ctx.Dismiss(); },
                    on_select_private_key,
                    on_known_hosts_changed),
                {},
                DialogSize::Wide,
                510.0F);
        },
        DialogOptions{
            .dismiss_on_outside_press = true,
            .dismiss_on_cancel = true,
        });
}

} // namespace paniterm::ui
