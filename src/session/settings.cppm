export module panicle.settings;

import std;

namespace panicle::session {

export enum class ThemePreference {
    System,
    Light,
    Dark,
};

export struct AppSettings {
    ThemePreference theme = ThemePreference::System;
    std::string language;

    bool operator==(const AppSettings&) const = default;
};

export std::filesystem::path DefaultSettingsFilePath();

export AppSettings LoadAppSettings(const std::filesystem::path& path = DefaultSettingsFilePath());

export bool SaveAppSettings(
    const AppSettings& settings,
    const std::filesystem::path& path = DefaultSettingsFilePath());

} // namespace panicle::session
