export module paniterm.ui.settings;

import std;
import mcpplibs.os;
import huxerui;
import app.resources;
import paniterm.hosts;
import paniterm.log;
import paniterm.settings;
import paniterm.ssh;
import paniterm.ui.kit;

using namespace huxerui;
namespace ps = paniterm::session;
namespace pssh = paniterm::ssh;
namespace plog = paniterm::log;

namespace paniterm::ui {

namespace {

Color SettingsAlpha(Color c, float alpha) noexcept {
    c.alpha = alpha;
    return c;
}

std::uint16_t ParsePort(std::string_view text, std::uint16_t fallback) {
    if (text.empty()) return fallback;
    unsigned long value = 0;
    for (const char ch : text) {
        if (ch < '0' || ch > '9') return fallback;
        value = value * 10 + static_cast<unsigned long>(ch - '0');
        if (value > 65535) return fallback;
    }
    return value == 0 ? fallback : static_cast<std::uint16_t>(value);
}

void UpdateAndSave(
    State<ps::AppSettings> settings_state,
    std::function<void(ps::AppSettings&)> mutator) {
    ps::AppSettings next = settings_state.Get();
    mutator(next);
    next = ps::NormalizeAppSettings(std::move(next));
    settings_state = next;
    plog::ConfigureLogging(
        next.log_level,
        static_cast<std::uintmax_t>(next.log_max_file_mb) * 1024ULL * 1024ULL);
    (void)ps::SaveAppSettings(next);
}

[[huxerui::composable]]
View CategoryNavItem(
    StringResource label,
    bool selected,
    std::function<void()> on_select) {
    const ThemeSpec& theme = UseTheme();
    const ColorScheme& colors = theme.colors;
    const std::string label_str = UseString(label);
    return Row {
        Text(label)
            .Style({Font::System(13.0F).WithWeight(selected ? FontWeight::SemiBold : FontWeight::Regular),
                    selected ? colors.on_primary_container : colors.on_surface_variant})
            .LineLimit(1)
            .With(Grow(1.0F)),
    }.With(
        Padding(EdgeInsets::Symmetric(12.0F, 9.0F)),
        CornerRadius(theme.shapes.small),
        Background(selected ? colors.primary_container : Color::Transparent()),
        Indication{
            .geometry = IndicationGeometry{.clip_corner_radii = CornerRadii{theme.shapes.small}},
            .hover = IndicationLayer{
                .fill = selected ? Color::Transparent() : SettingsAlpha(colors.on_surface, 0.06F),
                .placement = IndicationPlacement::BehindContent,
            },
            .press = IndicationLayer{
                .fill = SettingsAlpha(colors.on_surface, 0.12F),
                .placement = IndicationPlacement::BehindContent,
            },
        },
        Focusable(true),
        Semantics{.role = SemanticRole::Button, .label = label_str, .selected = selected})
     .OnClick(std::move(on_select));
}

[[huxerui::composable]]
View ShortcutItemRow(StringResource action_label, std::string keys) {
    const ThemeSpec& theme = UseTheme();
    const ColorScheme& colors = theme.colors;
    return Row {
        Text(action_label)
            .Style({Font::System(13.0F), colors.on_surface})
            .With(Grow(1.0F)),
        Row {
            Text(std::move(keys))
                .Style({Font::Monospace(11.5F).WithWeight(FontWeight::Medium), colors.on_secondary_container}),
        }.With(
            Padding(EdgeInsets::Symmetric(8.0F, 3.0F)),
            CornerRadius(6.0F),
            Background(colors.secondary_container)),
    }.With(
        Frame{.min_height = 38.0F},
        Padding(EdgeInsets::Symmetric(14.0F, 6.0F)),
        Spacing(12.0F),
        CrossAlign(CrossAxisAlignment::Center));
}

[[huxerui::composable]]
View PathCopyRow(
    StringResource label,
    const std::filesystem::path& path,
    const ApplicationHandle& application,
    const ToastHandle& toast) {
    const ThemeSpec& theme = UseTheme();
    const ColorScheme& colors = theme.colors;
    const std::string utf8_path = mcpplibs::os::fs::utf8(path);
    return Row {
        Column {
            Text(label).Style({Font::System(12.0F), colors.on_surface_variant}),
            Text(utf8_path)
                .Style({Font::Monospace(11.5F), colors.on_surface})
                .LineLimit(1),
        }.With(Grow(1.0F), Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        IconButton(app::images::icon_copy, app::strings::action_copy)
            .With(Tooltip(app::strings::action_copy))
            .OnClick([application, toast, utf8_path] {
                if (auto cb = application.Clipboard()) {
                    (void)cb->WriteText(utf8_path);
                    toast.Show(app::strings::toast_copied);
                }
            }),
    }.With(
        Frame{.min_height = 48.0F},
        Padding(EdgeInsets::Symmetric(14.0F, 6.0F)),
        Spacing(8.0F),
        CrossAlign(CrossAxisAlignment::Center));
}

} // namespace

[[huxerui::composable]]
export View SettingsDialogContent(
    DialogContext ctx,
    State<ps::AppSettings> settings_state,
    std::function<void()> on_open_keys,
    std::function<void()> on_close_notify = {}) {
    const ThemeSpec& theme = UseTheme();
    const ColorScheme& colors = theme.colors;
    const bool is_compact = UseViewportClass() == ViewportClass::Compact;
    const ApplicationHandle application = UseApplication();
    const DialogHandle dialogs = UseDialog();
    const ToastHandle toast = UseToast();
    const bool tray_available = application.SystemTray().IsAvailable();
    const ps::AppSettings& cur = settings_state;

    const State<std::size_t> category = UseState(std::size_t{0});
    const State<TextEditingValue> user_input = UseState(TextEditingValue::FromText(cur.default_username));
    const State<TextEditingValue> port_input =
        UseState(TextEditingValue::FromText(std::to_string(cur.default_port)));
    const State<TextEditingValue> sftp_input = UseState(TextEditingValue::FromText(cur.default_sftp_dir));

    auto apply_defaults_reset = [settings_state, user_input, port_input, sftp_input, toast] {
        const ps::AppSettings defaults;
        settings_state = defaults;
        plog::ConfigureLogging(
            defaults.log_level,
            static_cast<std::uintmax_t>(defaults.log_max_file_mb) * 1024ULL * 1024ULL);
        (void)ps::SaveAppSettings(defaults);
        user_input = TextEditingValue::FromText(defaults.default_username);
        port_input = TextEditingValue::FromText(std::to_string(defaults.default_port));
        sftp_input = TextEditingValue::FromText(defaults.default_sftp_dir);
        plog::LogInfo("settings", "Reset application settings to defaults");
        toast.Show(app::strings::toast_settings_reset);
    };
    auto request_defaults_reset = [dialogs, apply_defaults_reset] {
        ShowConfirmDialog(
            dialogs,
            app::strings::confirm_reset_settings_title,
            app::strings::confirm_reset_settings_body,
            app::strings::settings_reset,
            app::strings::action_cancel,
            apply_defaults_reset,
            true);
    };
    auto dismiss_dialog = [ctx, on_close_notify] {
        (void)ctx.Dismiss();
        if (on_close_notify) on_close_notify();
    };

    const std::size_t active_cat = category.Get();
    View right_content;

    if (active_cat == 0) {
        const std::size_t theme_idx = cur.theme == ps::ThemePreference::Light
            ? 1U
            : (cur.theme == ps::ThemePreference::Dark ? 2U : 0U);
        const std::size_t lang_idx = cur.language == "en"
            ? 1U
            : (cur.language == "zh" ? 2U : 0U);

        std::vector<View> appearance_rows;
        appearance_rows.push_back(SettingRow(
            app::strings::settings_color_mode,
            SegmentedButton(
                std::vector<SegmentedButtonItem>{
                    SegmentedButtonItem(app::images::icon_theme_system, app::strings::appearance_system),
                    SegmentedButtonItem(app::images::icon_sun, app::strings::appearance_light),
                    SegmentedButtonItem(app::images::icon_moon, app::strings::appearance_dark),
                },
                theme_idx)
                .OnChanged([settings_state](std::size_t idx) {
                    UpdateAndSave(settings_state, [idx](ps::AppSettings& s) {
                        if (idx == 1U) s.theme = ps::ThemePreference::Light;
                        else if (idx == 2U) s.theme = ps::ThemePreference::Dark;
                        else s.theme = ps::ThemePreference::System;
                    });
                })));
        appearance_rows.push_back(SettingRow(
            app::strings::settings_terminal_font_size,
            Row {
                IconButton(app::images::icon_remove, app::strings::settings_font_decrease)
                    .With(Tooltip(app::strings::settings_font_decrease))
                    .OnClick([settings_state] {
                        UpdateAndSave(settings_state, [](ps::AppSettings& s) { s.terminal_font_size -= 1; });
                    }),
                Text(std::to_string(cur.terminal_font_size) + " px")
                    .Style({Font::Monospace(13.0F).WithWeight(FontWeight::SemiBold), colors.on_surface}),
                IconButton(app::images::icon_add, app::strings::settings_font_increase)
                    .With(Tooltip(app::strings::settings_font_increase))
                    .OnClick([settings_state] {
                        UpdateAndSave(settings_state, [](ps::AppSettings& s) { s.terminal_font_size += 1; });
                    }),
            }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center))));
        appearance_rows.push_back(
            Row {
                Text(app::strings::settings_terminal_preview)
                    .Style({Font::Monospace(static_cast<float>(cur.terminal_font_size)), colors.on_surface})
                    .LineLimit(1),
            }.With(
                Padding(EdgeInsets::Symmetric(14.0F, 10.0F)),
                Background(colors.surface)));

        std::vector<View> behavior_rows;
        behavior_rows.push_back(SettingRow(
            app::strings::settings_language_title,
            SegmentedButton(
                std::vector<StringVariant>{
                    app::strings::language_system,
                    app::strings::language_en,
                    app::strings::language_zh,
                },
                lang_idx)
                .OnChanged([settings_state](std::size_t idx) {
                    UpdateAndSave(settings_state, [idx](ps::AppSettings& s) {
                        if (idx == 1U) s.language = "en";
                        else if (idx == 2U) s.language = "zh";
                        else s.language.clear();
                    });
                })));
        behavior_rows.push_back(SettingSwitchRow(
            tray_available ? app::strings::settings_close_to_tray : app::strings::settings_tray_unavailable,
            cur.close_to_tray && tray_available,
            [settings_state](bool on) {
                UpdateAndSave(settings_state, [on](ps::AppSettings& s) { s.close_to_tray = on; });
            },
            tray_available));

        right_content = Column {
            SettingSectionGroup(app::strings::settings_appearance_title, std::move(appearance_rows)),
            SettingSectionGroup(app::strings::settings_tray_title, std::move(behavior_rows)),
        }.With(Spacing(16.0F), CrossAlign(CrossAxisAlignment::Stretch));
    } else if (active_cat == 1) {
        const std::size_t timeout_idx = cur.connect_timeout_ms <= 5000
            ? 0U
            : (cur.connect_timeout_ms <= 10000 ? 1U : (cur.connect_timeout_ms <= 15000 ? 2U : 3U));
        const bool custom_timeout =
            cur.connect_timeout_ms != 5000 && cur.connect_timeout_ms != 10000 &&
            cur.connect_timeout_ms != 15000 && cur.connect_timeout_ms != 30000;

        std::vector<View> conn_rows;
        conn_rows.push_back(SettingRow(
            app::strings::settings_default_user,
            TextField(user_input.Get())
                .Variant(TextFieldVariant::Outlined)
                .OnChanged([user_input, settings_state](const TextEditingValue& v) {
                    user_input.Update([&v](TextEditingValue& sv) { sv = v; });
                    if (!v.text.empty()) {
                        UpdateAndSave(settings_state, [u = v.text](ps::AppSettings& s) { s.default_username = u; });
                    }
                })
                .With(is_compact ? Frame{} : Frame{.width = 200.0F})));
        conn_rows.push_back(SettingRow(
            app::strings::settings_default_port,
            TextField(port_input.Get())
                .Variant(TextFieldVariant::Outlined)
                .OnChanged([port_input, settings_state](const TextEditingValue& v) {
                    port_input.Update([&v](TextEditingValue& sv) { sv = v; });
                    const std::uint16_t parsed = ParsePort(v.text, 0);
                    if (parsed != 0) {
                        UpdateAndSave(settings_state, [parsed](ps::AppSettings& s) { s.default_port = parsed; });
                    }
                })
                .With(is_compact ? Frame{} : Frame{.width = 120.0F})));
        conn_rows.push_back(SettingRow(
            app::strings::settings_connect_timeout,
            Row {
                custom_timeout
                    ? View(Text(std::to_string(cur.connect_timeout_ms) + " ms")
                               .Style({Font::Monospace(11.5F), colors.on_surface_variant}))
                    : View{},
                SegmentedButton(
                    std::vector<StringVariant>{"5 s", "10 s", "15 s", "30 s"},
                    timeout_idx)
                    .OnChanged([settings_state](std::size_t idx) {
                        const int ms = idx == 0U ? 5000 : (idx == 2U ? 15000 : (idx == 3U ? 30000 : 10000));
                        UpdateAndSave(settings_state, [ms](ps::AppSettings& s) { s.connect_timeout_ms = ms; });
                    }),
            }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center))));
        conn_rows.push_back(SettingRow(
            app::strings::settings_default_sftp_dir,
            TextField(sftp_input.Get())
                .Variant(TextFieldVariant::Outlined)
                .OnChanged([sftp_input, settings_state](const TextEditingValue& v) {
                    sftp_input.Update([&v](TextEditingValue& sv) { sv = v; });
                    if (!v.text.empty()) {
                        UpdateAndSave(settings_state, [d = v.text](ps::AppSettings& s) { s.default_sftp_dir = d; });
                    }
                })
                .With(is_compact ? Frame{} : Frame{.width = 220.0F})));

        right_content = Column {
            SettingSectionGroup(app::strings::settings_connection_title, std::move(conn_rows)),
        }.With(Spacing(16.0F), CrossAlign(CrossAxisAlignment::Stretch));
    } else if (active_cat == 2) {
        struct LogLevelChoice {
            plog::LogLevel level;
            StringResource label;
        };
        const std::array<LogLevelChoice, 5> level_choices{{
            {plog::LogLevel::Off, app::strings::log_level_off},
            {plog::LogLevel::Error, app::strings::log_level_error},
            {plog::LogLevel::Warn, app::strings::log_level_warn},
            {plog::LogLevel::Info, app::strings::log_level_info},
            {plog::LogLevel::Debug, app::strings::log_level_debug},
        }};
        std::size_t level_idx = 3U;
        for (std::size_t i = 0; i < level_choices.size(); ++i) {
            if (level_choices[i].level == cur.log_level) {
                level_idx = i;
                break;
            }
        }
        const std::size_t log_size_idx = cur.log_max_file_mb <= 2
            ? 0U
            : (cur.log_max_file_mb <= 5 ? 1U : (cur.log_max_file_mb <= 10 ? 2U : 3U));
        const bool custom_log_size =
            cur.log_max_file_mb != 2 && cur.log_max_file_mb != 5 &&
            cur.log_max_file_mb != 10 && cur.log_max_file_mb != 50;

        std::vector<View> sec_rows;
        sec_rows.push_back(SettingRow(
            app::strings::settings_security_title,
            ActionButton(
                app::strings::settings_open_keys_mgr,
                [dismiss_dialog, on_open_keys] {
                    dismiss_dialog();
                    if (on_open_keys) on_open_keys();
                },
                ActionTone::Secondary)));

        std::vector<View> log_rows;
        log_rows.push_back(SettingRow(
            app::strings::settings_log_level,
            Select(
                std::vector<LogLevelChoice>(level_choices.begin(), level_choices.end()),
                level_idx,
                [](const LogLevelChoice& item) {
                    const std::string lbl = UseString(item.label);
                    return Text(lbl).Key(static_cast<int>(item.level));
                })
                .OnChanged([settings_state, level_choices](std::size_t idx) {
                    if (idx >= level_choices.size()) return;
                    const auto lv = level_choices[idx].level;
                    UpdateAndSave(settings_state, [lv](ps::AppSettings& s) { s.log_level = lv; });
                })));
        log_rows.push_back(SettingRow(
            app::strings::settings_log_max_size,
            Row {
                custom_log_size
                    ? View(Text(std::to_string(cur.log_max_file_mb) + " MB")
                               .Style({Font::Monospace(11.5F), colors.on_surface_variant}))
                    : View{},
                SegmentedButton(
                    std::vector<StringVariant>{"2 MB", "5 MB", "10 MB", "50 MB"},
                    log_size_idx)
                    .OnChanged([settings_state](std::size_t idx) {
                        const int mb = idx == 0U ? 2 : (idx == 2U ? 10 : (idx == 3U ? 50 : 5));
                        UpdateAndSave(settings_state, [mb](ps::AppSettings& s) { s.log_max_file_mb = mb; });
                    }),
            }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center))));

        std::vector<View> path_rows;
        path_rows.push_back(PathCopyRow(app::strings::settings_path_logs, plog::DefaultLogsDirectory(), application, toast));
        path_rows.push_back(PathCopyRow(app::strings::settings_path_settings, ps::DefaultSettingsFilePath(), application, toast));
        path_rows.push_back(PathCopyRow(app::strings::settings_path_hosts, ps::DefaultHostsFilePath(), application, toast));
        path_rows.push_back(PathCopyRow(app::strings::settings_path_known_hosts, pssh::DefaultKnownHostsPath(), application, toast));
        path_rows.push_back(PathCopyRow(app::strings::settings_path_ssh_dir, pssh::DefaultSshDir(), application, toast));

        right_content = Column {
            SettingSectionGroup(app::strings::settings_security_title, std::move(sec_rows)),
            SettingSectionGroup(app::strings::settings_log_title, std::move(log_rows)),
            SettingSectionGroup(app::strings::settings_paths_title, std::move(path_rows)),
        }.With(Spacing(16.0F), CrossAlign(CrossAxisAlignment::Stretch));
    } else {
        const std::string mod = mcpplibs::os::is_macos ? "Cmd" : "Ctrl";
        const std::string jump_mod = mcpplibs::os::is_macos ? "Cmd" : "Alt";
        std::vector<View> shortcut_rows;
        shortcut_rows.push_back(ShortcutItemRow(app::strings::settings_shortcuts_new_shell, mod + "+Shift+T"));
        shortcut_rows.push_back(ShortcutItemRow(app::strings::settings_shortcuts_new_session, mod + "+Shift+N"));
        shortcut_rows.push_back(ShortcutItemRow(app::strings::settings_shortcuts_close_tab, mod + "+Shift+W"));
        shortcut_rows.push_back(ShortcutItemRow(app::strings::settings_shortcuts_switch_tab, "Ctrl+Tab / " + jump_mod + "+1..9"));
        shortcut_rows.push_back(ShortcutItemRow(app::strings::settings_shortcuts_move_tab, mod + "+Shift+←/→"));
        shortcut_rows.push_back(ShortcutItemRow(app::strings::settings_shortcuts_toggle_sftp, mod + "+Shift+E"));
        shortcut_rows.push_back(ShortcutItemRow(app::strings::settings_shortcuts_dup_tab, mod + "+Shift+D"));
        shortcut_rows.push_back(ShortcutItemRow(app::strings::settings_shortcuts_reconnect, mod + "+Shift+R"));
        shortcut_rows.push_back(ShortcutItemRow(app::strings::settings_shortcuts_keys, mod + "+Shift+K"));
        shortcut_rows.push_back(ShortcutItemRow(app::strings::settings_shortcuts_settings, mod + "+,"));
        shortcut_rows.push_back(ShortcutItemRow(app::strings::settings_shortcuts_font_in, mod + "+="));
        shortcut_rows.push_back(ShortcutItemRow(app::strings::settings_shortcuts_font_out, mod + "+-"));
        shortcut_rows.push_back(ShortcutItemRow(app::strings::settings_shortcuts_font_reset, mod + "+0"));

        std::vector<View> about_rows;
        about_rows.push_back(
            Column {
                Text(app::strings::settings_about_body)
                    .Style({Font::System(13.0F), colors.on_surface}),
                Text("Paniterm v0.2.3  ·  libssh2 " + pssh::Libssh2Version())
                    .Style({Font::Monospace(12.0F), colors.on_surface_variant}),
            }.With(Padding(EdgeInsets::Symmetric(14.0F, 12.0F)), Spacing(4.0F),
                   CrossAlign(CrossAxisAlignment::Stretch)));

        right_content = Column {
            SettingSectionGroup(app::strings::settings_shortcuts_title, std::move(shortcut_rows)),
            SettingSectionGroup(app::strings::settings_about_title, std::move(about_rows)),
        }.With(Spacing(16.0F), CrossAlign(CrossAxisAlignment::Stretch));
    }

    View body_view;
    if (is_compact) {
        body_view = Column {
            SegmentedButton(
                std::vector<StringVariant>{
                    app::strings::settings_cat_general,
                    app::strings::settings_cat_connection,
                    app::strings::settings_cat_security,
                    app::strings::settings_cat_shortcuts,
                },
                active_cat)
                .OnChanged([category](std::size_t idx) { category = idx; }),
            ScrollView(right_content)
                .With(Grow(1.0F), ScrollBar{}),
        }.With(Grow(1.0F), Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch));
    } else {
        View nav_rail = Column {
            CategoryNavItem(app::strings::settings_cat_general, active_cat == 0U, [category] { category = 0U; }).Key("cat0"),
            CategoryNavItem(app::strings::settings_cat_connection, active_cat == 1U, [category] { category = 1U; }).Key("cat1"),
            CategoryNavItem(app::strings::settings_cat_security, active_cat == 2U, [category] { category = 2U; }).Key("cat2"),
            CategoryNavItem(app::strings::settings_cat_shortcuts, active_cat == 3U, [category] { category = 3U; }).Key("cat3"),
            Spacer().With(Grow(1.0F)),
        }.With(Frame{.width = 168.0F}, Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch));

        body_view = Row {
            std::move(nav_rail),
            Divider(Axis::Vertical),
            ScrollView(
                Column {
                    right_content,
                }.With(Padding(EdgeInsets::Symmetric(4.0F, 0.0F)),
                       CrossAlign(CrossAxisAlignment::Stretch)))
                .With(Grow(1.0F), ScrollBar{}),
        }.With(Grow(1.0F), Spacing(14.0F), CrossAlign(CrossAxisAlignment::Stretch));
    }

    return DialogScaffold(
        DialogHeader(
            app::strings::settings_title,
            dismiss_dialog,
            ActionButton(app::strings::settings_reset, request_defaults_reset, ActionTone::Secondary)),
        std::move(body_view),
        {},
        DialogSize::Large,
        560.0F);
}

export LayerId ShowSettingsDialog(
    const DialogHandle& dialogs,
    State<ps::AppSettings> settings_state,
    std::function<void()> on_open_keys,
    std::function<void()> on_closed = {}) {
    auto fired = std::make_shared<std::atomic<bool>>(false);
    auto notify_once = [fired, on_closed = std::move(on_closed)] {
        if (!fired->exchange(true, std::memory_order_acq_rel) && on_closed) {
            on_closed();
        }
    };
    auto layer_id = std::make_shared<LayerId>();
    *layer_id = dialogs.Show(
        [settings_state,
         on_open_keys = std::move(on_open_keys),
         notify_once](DialogContext ctx) -> View {
            return SettingsDialogContent(ctx, settings_state, on_open_keys, notify_once);
        },
        DialogOptions{
            .dismiss_on_outside_press = true,
            .dismiss_on_cancel = true,
            .on_dismiss_request = [dialogs, layer_id, notify_once] {
                (void)dialogs.Dismiss(*layer_id);
                notify_once();
            },
        });
    return *layer_id;
}

} // namespace paniterm::ui
