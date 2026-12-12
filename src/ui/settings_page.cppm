export module paniterm.ui.settings;

import std;
import mcpplibs.os;
import huxerui;
import app.resources;
import paniterm.hosts;
import paniterm.log;
import paniterm.settings;
import paniterm.ssh;
import paniterm.transport;
import paniterm.ui.icons;
import paniterm.ui.kit;
import paniterm.ui.palette;

using namespace huxerui;
namespace ps = paniterm::session;
namespace pssh = paniterm::ssh;
namespace pt = paniterm::transport;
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
    pt::SetGlobalTerminalCursorStyle(next.terminal_cursor_style);
    plog::ConfigureLogging(
        next.log_level,
        static_cast<std::uintmax_t>(next.log_max_file_mb) * 1024ULL * 1024ULL);
    (void)ps::SaveAppSettings(next);
}

struct UiFontPickerState {
    TextEditingValue custom_input;
    bool custom_open = false;
    std::vector<std::string> choices;
    std::string auto_family;
};

[[huxerui::composable]]
View CategoryNavItem(
    IconGlyph icon,
    StringResource label,
    bool selected,
    std::function<void()> on_select) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const ColorScheme& colors = theme.colors;
    const std::string label_str = UseString(label);
    const Color fg = selected ? colors.on_primary_container : colors.on_surface_variant;
    return Row {
        GlyphIcon(icon, 15.0F, selected ? colors.primary : colors.on_surface_variant),
        Text(label)
            .Style({fonts.Ui(13.0F).WithWeight(selected ? FontWeight::SemiBold : FontWeight::Regular), fg})
            .LineLimit(1)
            .With(Grow(1.0F)),
    }.With(
        Padding(EdgeInsets::Symmetric(11.0F, 9.0F)),
        Spacing(9.0F),
        CrossAlign(CrossAxisAlignment::Center),
        CornerRadius(theme.shapes.small),
        Background(selected ? colors.primary_container : Color::Transparent()),
        Border{selected ? SettingsAlpha(colors.primary, 0.36F) : Color::Transparent(), selected ? 1.0F : 0.0F},
        Indication{
            .geometry = IndicationGeometry{.clip_corner_radii = CornerRadii{theme.shapes.small}},
            .hover = IndicationLayer{
                .fill = selected ? Color::Transparent() : SettingsAlpha(colors.on_surface, 0.06F),
                .placement = IndicationPlacement::BehindContent,
                .enter = TweenSpec{.duration = 0.12, .easing = Easing::EaseOut},
                .exit = TweenSpec{.duration = 0.18, .easing = Easing::EaseOut},
            },
            .press = IndicationLayer{
                .fill = SettingsAlpha(colors.on_surface, 0.12F),
                .placement = IndicationPlacement::BehindContent,
                .enter = TweenSpec{.duration = 0.06, .easing = Easing::EaseOut},
                .exit = TweenSpec{.duration = 0.14, .easing = Easing::EaseOut},
            },
        },
        Focusable(true),
        Semantics{.role = SemanticRole::Button, .label = label_str, .selected = selected})
     .OnClick(std::move(on_select));
}

[[huxerui::composable]]
View ShortcutItemRow(StringResource action_label, std::string keys) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const ColorScheme& colors = theme.colors;
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    return Row {
        Text(action_label)
            .Style({fonts.Ui(13.0F), colors.on_surface})
            .With(Grow(1.0F)),
        Row {
            Text(std::move(keys))
                .Style({fonts.Mono(11.5F).WithWeight(FontWeight::Medium), colors.on_secondary_container}),
        }.With(
            Padding(EdgeInsets::Symmetric(8.0F, 3.0F)),
            CornerRadius(5.5F),
            Background(colors.surface_container_highest),
            Border{pal.border_subtle, 1.0F}),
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
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const ColorScheme& colors = theme.colors;
    const std::string utf8_path = mcpplibs::os::fs::utf8(path);
    return Row {
        Column {
            Text(label).Style({fonts.Ui(11.5F), colors.on_surface_variant}),
            Text(utf8_path)
                .Style({fonts.Mono(11.5F), colors.on_surface})
                .LineLimit(1),
        }.With(Grow(1.0F), Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        IconActionButton(
            IconGlyph::Copy,
            app::strings::action_copy,
            [application, toast, utf8_path] {
                if (auto cb = application.Clipboard()) {
                    (void)cb->WriteText(utf8_path);
                    toast.Show(app::strings::toast_copied);
                }
            },
            IconButtonSize::Toolbar),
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
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const ColorScheme& colors = theme.colors;
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    const ViewportClass viewport = UseViewportClass();
    const bool is_compact = viewport == ViewportClass::Compact;
    const bool use_top_nav = viewport != ViewportClass::Expanded;
    const ApplicationHandle application = UseApplication();
    const DialogHandle dialogs = UseDialog();
    const ToastHandle toast = UseToast();
    const TaskScope tasks = UseTaskScope();
    const bool tray_available = application.SystemTray().IsAvailable();
    const ps::AppSettings& cur = settings_state;

    const State<std::size_t> category = UseState(std::size_t{0});
    const State<TextEditingValue> user_input = UseState(TextEditingValue::FromText(cur.default_username));
    const State<TextEditingValue> port_input =
        UseState(TextEditingValue::FromText(std::to_string(cur.default_port)));
    const State<TextEditingValue> sftp_input = UseState(TextEditingValue::FromText(cur.default_sftp_dir));
    const State<TextEditingValue> font_input = UseState(TextEditingValue::FromText(cur.terminal_font_family));
    const State<bool> custom_font_open = UseState(false);
    const State<std::vector<ps::TerminalFontChoice>> font_choices =
        UseState(std::vector<ps::TerminalFontChoice>{});
    const State<std::string> auto_font_family = UseState(std::string{});
    const State<UiFontPickerState> ui_font_state = UseState(UiFontPickerState{
        .custom_input = TextEditingValue::FromText(cur.ui_font_family),
    });

    Lifecycle([tasks, font_choices, auto_font_family, ui_font_state] {
        tasks.Launch([font_choices, auto_font_family, ui_font_state]() -> Task<void> {
            auto discovered = co_await RunWorker([] {
                return std::tuple{
                    ps::DiscoverTerminalFonts(),
                    ps::ResolveAutoTerminalFontFamily(),
                    ps::DiscoverUiFonts(),
                    ps::ResolveAutoUiFontFamily(),
                };
            });
            font_choices = std::move(std::get<0>(discovered));
            auto_font_family = std::move(std::get<1>(discovered));
            ui_font_state.Update([choices = std::move(std::get<2>(discovered)),
                                  auto_ui = std::move(std::get<3>(discovered))](UiFontPickerState& st) mutable {
                st.choices = std::move(choices);
                st.auto_family = std::move(auto_ui);
            });
        });
        return [] {};
    }, true);

    auto apply_defaults_reset = [settings_state, user_input, port_input, sftp_input, font_input, custom_font_open,
                                 ui_font_state, toast] {
        const ps::AppSettings defaults;
        settings_state = defaults;
        pt::SetGlobalTerminalCursorStyle(defaults.terminal_cursor_style);
        plog::ConfigureLogging(
            defaults.log_level,
            static_cast<std::uintmax_t>(defaults.log_max_file_mb) * 1024ULL * 1024ULL);
        (void)ps::SaveAppSettings(defaults);
        user_input = TextEditingValue::FromText(defaults.default_username);
        port_input = TextEditingValue::FromText(std::to_string(defaults.default_port));
        sftp_input = TextEditingValue::FromText(defaults.default_sftp_dir);
        font_input = TextEditingValue::FromText(defaults.terminal_font_family);
        custom_font_open = false;
        ui_font_state.Update([](UiFontPickerState& st) {
            st.custom_input = TextEditingValue::FromText("");
            st.custom_open = false;
        });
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
        const std::size_t cursor_idx = cur.terminal_cursor_style == ps::TerminalCursorStyle::Block
            ? 1U
            : (cur.terminal_cursor_style == ps::TerminalCursorStyle::Underline ? 2U : 0U);

        std::vector<View> appearance_rows;
        appearance_rows.push_back(SettingRow(
            app::strings::settings_color_mode,
            GlyphSegmentedBar(
                std::vector<GlyphSegmentItem>{
                    {.icon = IconGlyph::Monitor, .label = app::strings::appearance_system},
                    {.icon = IconGlyph::Sun, .label = app::strings::appearance_light},
                    {.icon = IconGlyph::Moon, .label = app::strings::appearance_dark},
                },
                theme_idx,
                [settings_state](std::size_t idx) {
                    UpdateAndSave(settings_state, [idx](ps::AppSettings& s) {
                        if (idx == 1U) s.theme = ps::ThemePreference::Light;
                        else if (idx == 2U) s.theme = ps::ThemePreference::Dark;
                        else s.theme = ps::ThemePreference::System;
                    });
                })
                .With(is_compact ? Frame{} : Frame{.width = 270.0F})));
        appearance_rows.push_back(SettingRow(
            app::strings::settings_terminal_font_size,
            Row {
                IconActionButton(
                    IconGlyph::Remove,
                    app::strings::settings_font_decrease,
                    [settings_state] {
                        UpdateAndSave(settings_state, [](ps::AppSettings& s) { s.terminal_font_size -= 1; });
                    },
                    IconButtonSize::Toolbar),
                Text(std::to_string(cur.terminal_font_size) + " px")
                    .Style({fonts.Mono(13.0F).WithWeight(FontWeight::SemiBold), colors.on_surface})
                    .With(Padding(EdgeInsets::Symmetric(6.0F, 0.0F))),
                IconActionButton(
                    IconGlyph::Add,
                    app::strings::settings_font_increase,
                    [settings_state] {
                        UpdateAndSave(settings_state, [](ps::AppSettings& s) { s.terminal_font_size += 1; });
                    },
                    IconButtonSize::Toolbar),
            }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center))));
        appearance_rows.push_back(SettingRow(
            app::strings::settings_cursor_style,
            GlyphSegmentedBar(
                std::vector<GlyphSegmentItem>{
                    {.label = app::strings::cursor_style_bar},
                    {.label = app::strings::cursor_style_block},
                    {.label = app::strings::cursor_style_underline},
                },
                cursor_idx,
                [settings_state](std::size_t idx) {
                    UpdateAndSave(settings_state, [idx](ps::AppSettings& s) {
                        if (idx == 1U) s.terminal_cursor_style = ps::TerminalCursorStyle::Block;
                        else if (idx == 2U) s.terminal_cursor_style = ps::TerminalCursorStyle::Underline;
                        else s.terminal_cursor_style = ps::TerminalCursorStyle::Bar;
                    });
                })
                .With(is_compact ? Frame{} : Frame{.width = 246.0F})));
        appearance_rows.push_back(SettingSwitchRow(
            app::strings::settings_cursor_blink,
            cur.terminal_cursor_blink,
            [settings_state](bool on) {
                UpdateAndSave(settings_state, [on](ps::AppSettings& s) { s.terminal_cursor_blink = on; });
            }));
        const UiFontPickerState& ui_picker = ui_font_state;
        const std::string custom_font_label = UseString(app::strings::settings_font_custom);
        const std::string ui_auto_label = !ui_picker.auto_family.empty()
            ? UseString(StringVariant::Format(app::strings::settings_font_auto_fmt, ui_picker.auto_family))
            : UseString(app::strings::settings_ui_font_auto);
        std::vector<DropdownOption> ui_font_options;
        ui_font_options.reserve(ui_picker.choices.size() + 2U);
        ui_font_options.push_back(DropdownOption{
            .key = "uifont:__auto",
            .label = ui_auto_label,
            .icon = IconGlyph::Monitor,
            .icon_color = colors.on_surface_variant,
        });
        std::optional<std::size_t> matched_ui_idx;
        for (std::size_t i = 0; i < ui_picker.choices.size(); ++i) {
            const std::string& fam = ui_picker.choices[i];
            if (!cur.ui_font_family.empty() && cur.ui_font_family == fam) {
                matched_ui_idx = 1U + i;
            }
            ui_font_options.push_back(DropdownOption{
                .key = "uifont:" + fam,
                .label = fam,
                .icon = IconGlyph::Monitor,
                .icon_color = colors.on_surface_variant,
            });
        }
        const std::size_t ui_custom_idx = ui_font_options.size();
        ui_font_options.push_back(DropdownOption{
            .key = "uifont:__custom",
            .label = custom_font_label,
            .icon = IconGlyph::Edit,
            .icon_color = colors.on_surface_variant,
        });
        const std::size_t selected_ui_idx = ui_picker.custom_open
            ? ui_custom_idx
            : (cur.ui_font_family.empty() ? 0U : matched_ui_idx.value_or(ui_custom_idx));
        const bool show_custom_ui_row =
            ui_picker.custom_open || (!cur.ui_font_family.empty() && !matched_ui_idx.has_value());

        appearance_rows.push_back(SettingRow(
            app::strings::settings_ui_font_family,
            DropdownSelect(
                std::move(ui_font_options),
                selected_ui_idx,
                [settings_state, ui_font_state](std::size_t idx) {
                    const auto list = ui_font_state.Get().choices;
                    if (idx == 0U) {
                        ui_font_state.Update([](UiFontPickerState& st) {
                            st.custom_open = false;
                            st.custom_input = TextEditingValue::FromText("");
                        });
                        UpdateAndSave(settings_state, [](ps::AppSettings& s) { s.ui_font_family.clear(); });
                    } else if (idx <= list.size()) {
                        const std::string chosen = list[idx - 1U];
                        ui_font_state.Update([chosen](UiFontPickerState& st) {
                            st.custom_open = false;
                            st.custom_input = TextEditingValue::FromText(chosen);
                        });
                        UpdateAndSave(settings_state, [chosen](ps::AppSettings& s) { s.ui_font_family = chosen; });
                    } else {
                        ui_font_state.Update([](UiFontPickerState& st) { st.custom_open = true; });
                    }
                },
                app::strings::settings_ui_font_family,
                280.0F)
                .With(is_compact ? Frame{} : Frame{.width = 270.0F})));
        if (show_custom_ui_row) {
            auto apply_custom_ui_font = [settings_state, ui_font_state] {
                const std::string value = ui_font_state.Get().custom_input.text;
                UpdateAndSave(settings_state, [value](ps::AppSettings& s) { s.ui_font_family = value; });
                ui_font_state.Update([](UiFontPickerState& st) { st.custom_open = false; });
            };
            appearance_rows.push_back(
                Row {
                    TextField(ui_picker.custom_input)
                        .Variant(TextFieldVariant::Outlined)
                        .Placeholder(app::strings::settings_ui_font_custom_placeholder)
                        .OnChanged([ui_font_state](const TextEditingValue& v) {
                            ui_font_state.Update([v](UiFontPickerState& st) { st.custom_input = v; });
                        })
                        .OnSubmitted(apply_custom_ui_font)
                        .With(Grow(1.0F)),
                    ActionButton(app::strings::settings_font_apply, apply_custom_ui_font, ActionTone::Secondary),
                }.With(
                    Padding(EdgeInsets::Symmetric(14.0F, 8.0F)),
                    Spacing(8.0F),
                    CrossAlign(CrossAxisAlignment::Center)));
        }
        const std::vector<ps::TerminalFontChoice>& discovered_fonts = font_choices.Get();
        const std::string& resolved_auto = auto_font_family.Get();
        const std::string auto_label = (!resolved_auto.empty() && resolved_auto.find(',') == std::string::npos)
            ? UseString(StringVariant::Format(app::strings::settings_font_auto_fmt, resolved_auto))
            : UseString(app::strings::settings_font_auto);
        const std::string nerd_badge = UseString(app::strings::settings_font_nerd_badge);

        std::vector<DropdownOption> font_dropdown_options;
        font_dropdown_options.reserve(discovered_fonts.size() + 2U);
        font_dropdown_options.push_back(DropdownOption{
            .key = "font:__auto",
            .label = auto_label,
            .icon = IconGlyph::Terminal,
            .icon_color = !resolved_auto.empty() ? pal.success : colors.on_surface_variant,
        });
        std::optional<std::size_t> matched_font_idx;
        for (std::size_t i = 0; i < discovered_fonts.size(); ++i) {
            const auto& fc = discovered_fonts[i];
            if (!cur.terminal_font_family.empty() && cur.terminal_font_family == fc.family) {
                matched_font_idx = 1U + i;
            }
            font_dropdown_options.push_back(DropdownOption{
                .key = "font:" + fc.family,
                .label = fc.has_powerline_glyphs ? (fc.family + " · " + nerd_badge) : fc.family,
                .icon = IconGlyph::Terminal,
                .icon_color = fc.has_powerline_glyphs ? pal.success : colors.on_surface_variant,
            });
        }
        const std::size_t custom_idx = font_dropdown_options.size();
        font_dropdown_options.push_back(DropdownOption{
            .key = "font:__custom",
            .label = custom_font_label,
            .icon = IconGlyph::Edit,
            .icon_color = colors.on_surface_variant,
        });
        const std::size_t selected_font_idx = custom_font_open.Get()
            ? custom_idx
            : (cur.terminal_font_family.empty() ? 0U : matched_font_idx.value_or(custom_idx));
        const bool show_custom_font_row =
            custom_font_open.Get() || (!cur.terminal_font_family.empty() && !matched_font_idx.has_value());
        const bool active_has_powerline = cur.terminal_font_family.empty()
            ? !resolved_auto.empty()
            : (matched_font_idx.has_value() && discovered_fonts[*matched_font_idx - 1U].has_powerline_glyphs);

        appearance_rows.push_back(SettingRow(
            app::strings::settings_terminal_font_family,
            DropdownSelect(
                std::move(font_dropdown_options),
                selected_font_idx,
                [settings_state, font_choices, font_input, custom_font_open](std::size_t idx) {
                    const auto& list = font_choices.Get();
                    if (idx == 0U) {
                        custom_font_open = false;
                        font_input = TextEditingValue::FromText("");
                        UpdateAndSave(settings_state, [](ps::AppSettings& s) { s.terminal_font_family.clear(); });
                    } else if (idx <= list.size()) {
                        const std::string chosen = list[idx - 1U].family;
                        custom_font_open = false;
                        font_input = TextEditingValue::FromText(chosen);
                        UpdateAndSave(settings_state, [chosen](ps::AppSettings& s) { s.terminal_font_family = chosen; });
                    } else {
                        custom_font_open = true;
                    }
                },
                app::strings::settings_terminal_font_family,
                280.0F)
                .With(is_compact ? Frame{} : Frame{.width = 270.0F})));
        if (show_custom_font_row) {
            auto apply_custom_font = [settings_state, font_input, custom_font_open] {
                const std::string value = font_input.Get().text;
                UpdateAndSave(settings_state, [value](ps::AppSettings& s) { s.terminal_font_family = value; });
                custom_font_open = false;
            };
            appearance_rows.push_back(
                Row {
                    TextField(font_input.Get())
                        .Variant(TextFieldVariant::Outlined)
                        .Placeholder(app::strings::settings_font_custom_placeholder)
                        .OnChanged([font_input](const TextEditingValue& v) {
                            font_input.Update([&v](TextEditingValue& sv) { sv = v; });
                        })
                        .OnSubmitted(apply_custom_font)
                        .With(Grow(1.0F)),
                    ActionButton(app::strings::settings_font_apply, apply_custom_font, ActionTone::Secondary),
                }.With(
                    Padding(EdgeInsets::Symmetric(14.0F, 8.0F)),
                    Spacing(8.0F),
                    CrossAlign(CrossAxisAlignment::Center)));
        }
        View cursor_preview;
        const float preview_h = static_cast<float>(cur.terminal_font_size);
        if (cur.terminal_cursor_style == ps::TerminalCursorStyle::Block) {
            cursor_preview = Row {}.With(
                Frame{.width = 7.0F, .height = preview_h},
                Background(SettingsAlpha(colors.primary, 0.65F)));
        } else if (cur.terminal_cursor_style == ps::TerminalCursorStyle::Underline) {
            cursor_preview = Column {
                Spacer().With(Grow(1.0F)),
                Row {}.With(Frame{.width = 7.0F, .height = 2.0F}, Background(colors.primary)),
            }.With(Frame{.width = 7.0F, .height = preview_h});
        } else {
            cursor_preview = Row {}.With(
                Frame{.width = 2.0F, .height = preview_h},
                Background(colors.primary));
        }

        appearance_rows.push_back(
            Column {
                Row {
                    StatusDot(pal.success, 7.0F),
                    Text(app::strings::settings_terminal_preview)
                        .Style({fonts.Mono(static_cast<float>(cur.terminal_font_size)),
                                colors.on_surface})
                        .LineLimit(1)
                        .With(Grow(1.0F)),
                }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
                Row {
                    Text("\xEE\x82\xB6 user@host \xEE\x82\xB0 ~/paniterm \xEE\x82\xB4 ")
                        .Style({fonts.Mono(static_cast<float>(cur.terminal_font_size)),
                                colors.primary})
                        .LineLimit(1),
                    std::move(cursor_preview),
                }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Center)),
                !active_has_powerline
                    ? View(Text(app::strings::settings_font_nerd_hint)
                               .Style({fonts.Ui(11.5F), pal.warning}))
                    : View{},
            }.With(
                Padding(EdgeInsets::Symmetric(14.0F, 12.0F)),
                Spacing(6.0F),
                CrossAlign(CrossAxisAlignment::Stretch),
                Background(pal.terminal_bg)));

        std::vector<View> behavior_rows;
        behavior_rows.push_back(SettingRow(
            app::strings::settings_language_title,
            GlyphSegmentedBar(
                std::vector<GlyphSegmentItem>{
                    {.label = app::strings::language_system},
                    {.label = app::strings::language_en},
                    {.label = app::strings::language_zh},
                },
                lang_idx,
                [settings_state](std::size_t idx) {
                    UpdateAndSave(settings_state, [idx](ps::AppSettings& s) {
                        if (idx == 1U) s.language = "en";
                        else if (idx == 2U) s.language = "zh";
                        else s.language.clear();
                    });
                })
                .With(is_compact ? Frame{} : Frame{.width = 246.0F})));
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
                               .Style({fonts.Mono(11.5F), colors.on_surface_variant}))
                    : View{},
                GlyphSegmentedBar(
                    std::vector<GlyphSegmentItem>{
                        {.label = "5 s"}, {.label = "10 s"}, {.label = "15 s"}, {.label = "30 s"},
                    },
                    timeout_idx,
                    [settings_state](std::size_t idx) {
                        const int ms = idx == 0U ? 5000 : (idx == 2U ? 15000 : (idx == 3U ? 30000 : 10000));
                        UpdateAndSave(settings_state, [ms](ps::AppSettings& s) { s.connect_timeout_ms = ms; });
                    })
                    .With(is_compact ? Frame{} : Frame{.width = 232.0F}),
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
        std::vector<DropdownOption> level_dropdown_options;
        level_dropdown_options.reserve(level_choices.size());
        std::size_t level_idx = 3U;
        for (std::size_t i = 0; i < level_choices.size(); ++i) {
            if (level_choices[i].level == cur.log_level) {
                level_idx = i;
            }
            level_dropdown_options.push_back(DropdownOption{
                .label = UseString(level_choices[i].label),
                .key = "lvl_" + std::to_string(static_cast<int>(level_choices[i].level)),
            });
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
            DropdownSelect(
                std::move(level_dropdown_options),
                level_idx,
                [settings_state, level_choices](std::size_t idx) {
                    if (idx >= level_choices.size()) return;
                    const auto lv = level_choices[idx].level;
                    UpdateAndSave(settings_state, [lv](ps::AppSettings& s) { s.log_level = lv; });
                },
                app::strings::settings_log_level,
                160.0F)
                .With(is_compact ? Frame{} : Frame{.width = 160.0F})));
        log_rows.push_back(SettingRow(
            app::strings::settings_log_max_size,
            Row {
                custom_log_size
                    ? View(Text(std::to_string(cur.log_max_file_mb) + " MB")
                               .Style({fonts.Mono(11.5F), colors.on_surface_variant}))
                    : View{},
                GlyphSegmentedBar(
                    std::vector<GlyphSegmentItem>{
                        {.label = "2 MB"}, {.label = "5 MB"}, {.label = "10 MB"}, {.label = "50 MB"},
                    },
                    log_size_idx,
                    [settings_state](std::size_t idx) {
                        const int mb = idx == 0U ? 2 : (idx == 2U ? 10 : (idx == 3U ? 50 : 5));
                        UpdateAndSave(settings_state, [mb](ps::AppSettings& s) { s.log_max_file_mb = mb; });
                    })
                    .With(is_compact ? Frame{} : Frame{.width = 248.0F}),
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
            Row {
                Image(app::images::app_icon)
                    .Fit(ImageFit::Contain)
                    .With(Frame{.width = 40.0F, .height = 40.0F}),
                Column {
                    Text(app::strings::settings_about_body)
                        .Style({fonts.Ui(13.0F), colors.on_surface}),
                    Text("Paniterm v0.2.7  ·  libssh2 " + pssh::Libssh2Version())
                        .Style({fonts.Mono(11.5F), colors.on_surface_variant}),
                }.With(Grow(1.0F), Spacing(3.0F), CrossAlign(CrossAxisAlignment::Stretch)),
            }.With(Padding(EdgeInsets::Symmetric(14.0F, 12.0F)), Spacing(12.0F),
                   CrossAlign(CrossAxisAlignment::Center)));

        right_content = Column {
            SettingSectionGroup(app::strings::settings_shortcuts_title, std::move(shortcut_rows)),
            SettingSectionGroup(app::strings::settings_about_title, std::move(about_rows)),
        }.With(Spacing(16.0F), CrossAlign(CrossAxisAlignment::Stretch));
    }

    auto switch_category = [category](std::size_t idx) {
        if (category.Get() == idx) return;
        category = idx;
    };

    View body_view;
    if (use_top_nav) {
        body_view = Column {
            GlyphSegmentedBar(
                std::vector<GlyphSegmentItem>{
                    {.label = app::strings::settings_cat_general},
                    {.label = app::strings::settings_cat_connection},
                    {.label = app::strings::settings_cat_security},
                    {.label = app::strings::settings_cat_shortcuts},
                },
                active_cat,
                switch_category),
            ScrollPane(right_content, 520.0F)
                .With(Grow(1.0F)),
        }.With(Grow(1.0F), Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch));
    } else {
        View nav_rail = Column {
            CategoryNavItem(IconGlyph::Sun, app::strings::settings_cat_general, active_cat == 0U, [switch_category] { switch_category(0U); }).Key("cat0"),
            CategoryNavItem(IconGlyph::Connect, app::strings::settings_cat_connection, active_cat == 1U, [switch_category] { switch_category(1U); }).Key("cat1"),
            CategoryNavItem(IconGlyph::Shield, app::strings::settings_cat_security, active_cat == 2U, [switch_category] { switch_category(2U); }).Key("cat2"),
            CategoryNavItem(IconGlyph::Terminal, app::strings::settings_cat_shortcuts, active_cat == 3U, [switch_category] { switch_category(3U); }).Key("cat3"),
            Spacer().With(Grow(1.0F)),
        }.With(Frame{.width = 176.0F}, Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch));

        body_view = Row {
            std::move(nav_rail),
            Divider(Axis::Vertical),
            ScrollPane(
                Column {
                    right_content,
                }.With(Padding(EdgeInsets::Symmetric(4.0F, 0.0F)),
                       CrossAlign(CrossAxisAlignment::Stretch)),
                520.0F)
                .With(Grow(1.0F)),
        }.With(Grow(1.0F), Spacing(14.0F), CrossAlign(CrossAxisAlignment::Stretch));
    }

    return DialogScaffold(
        DialogHeader(
            app::strings::settings_title,
            dismiss_dialog,
            ActionButton(app::strings::settings_reset, request_defaults_reset, ActionTone::Ghost),
            IconGlyph::Settings),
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
