export module paniterm.settings;

import std;
import paniterm.log;

namespace paniterm::session {

export enum class ThemePreference {
    System,
    Light,
    Dark,
};

export struct TerminalFontChoice {
    std::string family;
    bool has_powerline_glyphs = false;

    bool operator==(const TerminalFontChoice&) const = default;
};

export struct AppSettings {
    ThemePreference theme = ThemePreference::System;
    std::string language;
    int terminal_font_size = 14;
    std::string terminal_font_family;
    std::string default_username = "root";
    std::uint16_t default_port = 22;
    int connect_timeout_ms = 10'000;
    std::string default_sftp_dir = ".";
    bool close_to_tray = true;
    paniterm::log::LogLevel log_level = paniterm::log::LogLevel::Info;
    int log_max_file_mb = 5;

    bool operator==(const AppSettings&) const = default;
};

export std::vector<TerminalFontChoice> DiscoverTerminalFonts();

export std::string ResolveAutoTerminalFontFamily();

export std::string ResolveTerminalFontFamily(std::string_view configured_family);

export AppSettings NormalizeAppSettings(AppSettings settings);

export std::filesystem::path DefaultSettingsFilePath();

export AppSettings LoadAppSettings(const std::filesystem::path& path = DefaultSettingsFilePath());

export bool SaveAppSettings(
    const AppSettings& settings,
    const std::filesystem::path& path = DefaultSettingsFilePath());

} // namespace paniterm::session
