export module paniterm.ui.settings;

import std;
import mcpplibs.os;
import huxerui;
import app.resources;
import paniterm.hosts;
import paniterm.settings;
import paniterm.ssh;

using namespace huxerui;
namespace ps = paniterm::session;
namespace pssh = paniterm::ssh;

namespace paniterm::ui {

namespace {

View SwatchPill(Color fill) {
    return Stack {}
        .With(Frame{.width = 22.0F, .height = 22.0F}, CornerRadius(11.0F), Background(fill));
}

View SectionCard(const ThemeSpec& theme, std::vector<View> children) {
    return Column(std::move(children))
        .With(
            Padding(theme.spacing.large),
            Spacing(theme.spacing.small),
            CrossAlign(CrossAxisAlignment::Stretch),
            CornerRadius(theme.shapes.medium),
            Background(theme.colors.surface_container_low));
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
    (void)ps::SaveAppSettings(next);
}

} // namespace

[[huxerui::composable]]
export View SettingsPage(
    State<ps::AppSettings> settings_state,
    std::function<void()> on_back,
    std::function<void()> on_open_keys) {
    const ThemeSpec& theme = UseTheme();
    const ColorScheme& colors = theme.colors;
    const bool is_compact = UseViewportClass() == ViewportClass::Compact;
    const ApplicationHandle application = UseApplication();
    const bool tray_available = application.SystemTray().IsAvailable();
    const ps::AppSettings& cur = settings_state;

    const State<TextEditingValue> user_input = UseState(TextEditingValue{.text = cur.default_username});
    const State<TextEditingValue> port_input =
        UseState(TextEditingValue{.text = std::to_string(cur.default_port)});
    const State<TextEditingValue> sftp_input = UseState(TextEditingValue{.text = cur.default_sftp_dir});

    auto apply_defaults_reset = [settings_state, user_input, port_input, sftp_input] {
        const ps::AppSettings defaults;
        settings_state = defaults;
        (void)ps::SaveAppSettings(defaults);
        user_input.Update([&defaults](TextEditingValue& v) { v.text = defaults.default_username; });
        port_input.Update([&defaults](TextEditingValue& v) { v.text = std::to_string(defaults.default_port); });
        sftp_input.Update([&defaults](TextEditingValue& v) { v.text = defaults.default_sftp_dir; });
    };

    std::vector<View> appearance_items;
    appearance_items.push_back(Text(app::strings::settings_appearance_title, TextRole::Title));
    appearance_items.push_back(Row {
        SwatchPill(colors.primary),
        SwatchPill(colors.primary_container),
        SwatchPill(colors.tertiary_container),
        SwatchPill(colors.surface_container_highest),
        Text(app::strings::settings_theme_name)
            .Style({Font::System(13.0F).WithWeight(FontWeight::Medium), colors.on_surface})
            .With(Grow(1.0F)),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)));
    appearance_items.push_back(Text(app::strings::settings_color_mode, TextRole::Label));
    appearance_items.push_back(Flow {
        Chip(app::images::icon_theme_system, app::strings::appearance_system, cur.theme == ps::ThemePreference::System)
            .OnChanged([settings_state](bool on) {
                if (on) UpdateAndSave(settings_state, [](ps::AppSettings& s) { s.theme = ps::ThemePreference::System; });
            }),
        Chip(app::images::icon_sun, app::strings::appearance_light, cur.theme == ps::ThemePreference::Light)
            .OnChanged([settings_state](bool on) {
                if (on) UpdateAndSave(settings_state, [](ps::AppSettings& s) { s.theme = ps::ThemePreference::Light; });
            }),
        Chip(app::images::icon_moon, app::strings::appearance_dark, cur.theme == ps::ThemePreference::Dark)
            .OnChanged([settings_state](bool on) {
                if (on) UpdateAndSave(settings_state, [](ps::AppSettings& s) { s.theme = ps::ThemePreference::Dark; });
            }),
    }.With(Spacing(theme.spacing.small)));
    appearance_items.push_back(Row {
        Text(app::strings::settings_terminal_font_size, TextRole::Label).With(Grow(1.0F)),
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
    }.With(Spacing(theme.spacing.small), CrossAlign(CrossAxisAlignment::Center)));
    appearance_items.push_back(
        Row {
            Text(app::strings::settings_terminal_preview)
                .Style({Font::Monospace(static_cast<float>(cur.terminal_font_size)), colors.on_surface}),
        }.With(
            Padding(EdgeInsets::Symmetric(12.0F, 8.0F)),
            CornerRadius(theme.shapes.small),
            Background(colors.surface)));

    std::vector<View> language_items;
    language_items.push_back(Text(app::strings::settings_language_title, TextRole::Title));
    language_items.push_back(
        Text(app::strings::settings_language_hint)
            .Style({Font::System(12.5F), colors.on_surface_variant}));
    language_items.push_back(Flow {
        Chip(app::strings::language_system, cur.language.empty())
            .OnChanged([settings_state](bool on) {
                if (on) UpdateAndSave(settings_state, [](ps::AppSettings& s) { s.language.clear(); });
            }),
        Chip(app::strings::language_en, cur.language == "en")
            .OnChanged([settings_state](bool on) {
                if (on) UpdateAndSave(settings_state, [](ps::AppSettings& s) { s.language = "en"; });
            }),
        Chip(app::strings::language_zh, cur.language == "zh")
            .OnChanged([settings_state](bool on) {
                if (on) UpdateAndSave(settings_state, [](ps::AppSettings& s) { s.language = "zh"; });
            }),
    }.With(Spacing(theme.spacing.small)));

    std::vector<View> conn_items;
    conn_items.push_back(Text(app::strings::settings_connection_title, TextRole::Title));
    View user_field_col = Column {
        Text(app::strings::settings_default_user, TextRole::Label),
        TextField(user_input.Get())
            .Variant(TextFieldVariant::Outlined)
            .OnChanged([user_input, settings_state](const TextEditingValue& v) {
                user_input.Update([&v](TextEditingValue& state_v) { state_v = v; });
                if (!v.text.empty()) {
                    UpdateAndSave(settings_state, [u = v.text](ps::AppSettings& s) { s.default_username = u; });
                }
            }),
    }.With(Grow(1.0F), Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch));
    View port_field_col = Column {
        Text(app::strings::settings_default_port, TextRole::Label),
        TextField(port_input.Get())
            .Variant(TextFieldVariant::Outlined)
            .OnChanged([port_input, settings_state](const TextEditingValue& v) {
                port_input.Update([&v](TextEditingValue& state_v) { state_v = v; });
                const std::uint16_t parsed = ParsePort(v.text, 0);
                if (parsed != 0) {
                    UpdateAndSave(settings_state, [parsed](ps::AppSettings& s) { s.default_port = parsed; });
                }
            }),
    }.With(is_compact ? Frame{} : Frame{.width = 140.0F}, Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch));
    conn_items.push_back(
        is_compact
            ? View(Column {std::move(user_field_col), std::move(port_field_col)}
                       .With(Spacing(theme.spacing.small), CrossAlign(CrossAxisAlignment::Stretch)))
            : View(Row {std::move(user_field_col), std::move(port_field_col)}
                       .With(Spacing(theme.spacing.medium))));
    conn_items.push_back(Text(app::strings::settings_connect_timeout, TextRole::Label));
    conn_items.push_back(Flow {
        Chip("5 s", cur.connect_timeout_ms == 5000).OnChanged([settings_state](bool on) {
            if (on) UpdateAndSave(settings_state, [](ps::AppSettings& s) { s.connect_timeout_ms = 5000; });
        }),
        Chip("10 s", cur.connect_timeout_ms == 10000).OnChanged([settings_state](bool on) {
            if (on) UpdateAndSave(settings_state, [](ps::AppSettings& s) { s.connect_timeout_ms = 10000; });
        }),
        Chip("15 s", cur.connect_timeout_ms == 15000).OnChanged([settings_state](bool on) {
            if (on) UpdateAndSave(settings_state, [](ps::AppSettings& s) { s.connect_timeout_ms = 15000; });
        }),
        Chip("30 s", cur.connect_timeout_ms == 30000).OnChanged([settings_state](bool on) {
            if (on) UpdateAndSave(settings_state, [](ps::AppSettings& s) { s.connect_timeout_ms = 30000; });
        }),
    }.With(Spacing(theme.spacing.small)));
    conn_items.push_back(Text(app::strings::settings_default_sftp_dir, TextRole::Label));
    conn_items.push_back(
        TextField(sftp_input.Get())
            .Variant(TextFieldVariant::Outlined)
            .OnChanged([sftp_input, settings_state](const TextEditingValue& v) {
                sftp_input.Update([&v](TextEditingValue& state_v) { state_v = v; });
                if (!v.text.empty()) {
                    UpdateAndSave(settings_state, [d = v.text](ps::AppSettings& s) { s.default_sftp_dir = d; });
                }
            }));

    std::vector<View> tray_items;
    tray_items.push_back(Text(app::strings::settings_tray_title, TextRole::Title));
    tray_items.push_back(
        Switch(app::strings::settings_close_to_tray, cur.close_to_tray)
            .OnChanged([settings_state](bool on) {
                UpdateAndSave(settings_state, [on](ps::AppSettings& s) { s.close_to_tray = on; });
            }));
    tray_items.push_back(
        Text(tray_available ? app::strings::settings_tray_available : app::strings::settings_tray_unavailable)
            .Style({Font::System(12.0F), colors.on_surface_variant}));

    std::vector<View> security_items;
    security_items.push_back(Text(app::strings::settings_security_title, TextRole::Title));
    security_items.push_back(
        Text(app::strings::settings_hostkey_policy_note)
            .Style({Font::System(12.5F), colors.on_surface_variant}));
    security_items.push_back(Row {
        Chip(app::images::icon_key, app::strings::settings_open_keys_mgr, false).OnChanged([on_open_keys](bool) {
            if (on_open_keys) on_open_keys();
        }),
    });

    auto path_row = [&colors, is_compact](StringResource label, const std::filesystem::path& path) -> View {
        if (is_compact) {
            return Column {
                Text(label).Style({Font::System(12.0F), colors.on_surface_variant}),
                Text(mcpplibs::os::fs::utf8(path))
                    .Style({Font::Monospace(11.5F), colors.on_surface}),
            }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch));
        }
        return Row {
            Text(label).Style({Font::System(12.5F), colors.on_surface_variant}).With(Frame{.width = 160.0F}),
            Text(mcpplibs::os::fs::utf8(path))
                .Style({Font::Monospace(11.5F), colors.on_surface})
                .With(Grow(1.0F)),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
    };

    std::vector<View> path_items;
    path_items.push_back(Text(app::strings::settings_paths_title, TextRole::Title));
    path_items.push_back(path_row(app::strings::settings_path_settings, ps::DefaultSettingsFilePath()));
    path_items.push_back(path_row(app::strings::settings_path_hosts, ps::DefaultHostsFilePath()));
    path_items.push_back(path_row(app::strings::settings_path_known_hosts, pssh::DefaultKnownHostsPath()));
    path_items.push_back(path_row(app::strings::settings_path_ssh_dir, pssh::DefaultSshDir()));

    std::vector<View> shortcuts_items;
    shortcuts_items.push_back(Text(app::strings::settings_shortcuts_title, TextRole::Title));
    shortcuts_items.push_back(
        Text(app::strings::settings_shortcuts_tabs)
            .Style({Font::Monospace(11.5F), colors.on_surface_variant}));
    shortcuts_items.push_back(
        Text(app::strings::settings_shortcuts_workspace)
            .Style({Font::Monospace(11.5F), colors.on_surface_variant}));
    shortcuts_items.push_back(
        Text(app::strings::settings_shortcuts_font)
            .Style({Font::Monospace(11.5F), colors.on_surface_variant}));

    std::vector<View> about_items;
    about_items.push_back(Text(app::strings::settings_about_title, TextRole::Title));
    about_items.push_back(
        Text(app::strings::settings_about_body)
            .Style({Font::System(12.5F), colors.on_surface_variant}));
    about_items.push_back(
        Text("libssh2 " + pssh::Libssh2Version())
            .Style({Font::Monospace(12.0F), colors.on_surface_variant}));

    View header_actions = Flow {
        Chip(app::images::icon_refresh, app::strings::settings_reset, false)
            .OnChanged([apply_defaults_reset](bool) { apply_defaults_reset(); }),
        Chip(app::images::icon_back, app::strings::action_back, false).OnChanged([on_back](bool) {
            if (on_back) on_back();
        }),
    }.With(Spacing(theme.spacing.small));

    View header_title = Column {
        Text(app::strings::settings_title)
            .Style({Font::System(22.0F).WithWeight(FontWeight::SemiBold), colors.on_surface}),
        Text(app::strings::settings_subtitle)
            .Style({Font::System(13.0F), colors.on_surface_variant}),
    }.With(Grow(1.0F), Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch));

    return ScrollView(
        Column {
            Column {
                is_compact
                    ? View(Column {
                          std::move(header_title),
                          std::move(header_actions),
                      }.With(Spacing(theme.spacing.small), CrossAlign(CrossAxisAlignment::Stretch)))
                    : View(Row {
                          std::move(header_title),
                          std::move(header_actions),
                      }.With(Spacing(theme.spacing.small), CrossAlign(CrossAxisAlignment::Center))),
                SectionCard(theme, std::move(appearance_items)),
                SectionCard(theme, std::move(language_items)),
                SectionCard(theme, std::move(conn_items)),
                SectionCard(theme, std::move(tray_items)),
                SectionCard(theme, std::move(security_items)),
                SectionCard(theme, std::move(path_items)),
                SectionCard(theme, std::move(shortcuts_items)),
                SectionCard(theme, std::move(about_items)),
            }.With(
                Frame{.max_width = 760.0F},
                Padding(is_compact ? theme.spacing.medium : theme.spacing.large),
                Spacing(theme.spacing.medium),
                CrossAlign(CrossAxisAlignment::Stretch)),
        }.With(CrossAlign(CrossAxisAlignment::Center)))
        .With(Grow(1.0F), ScrollBar{}, Background(colors.background));
}

} // namespace paniterm::ui
