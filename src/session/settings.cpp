module panicle.settings;

import std;
import mcpplibs.os;
import nlohmann.json;

namespace panicle::session {

namespace {

std::string_view ThemeToString(ThemePreference pref) noexcept {
    switch (pref) {
        case ThemePreference::System: return "system";
        case ThemePreference::Light: return "light";
        case ThemePreference::Dark: return "dark";
    }
    return "system";
}

ThemePreference ParseTheme(std::string_view value) noexcept {
    if (value == "light") return ThemePreference::Light;
    if (value == "dark") return ThemePreference::Dark;
    return ThemePreference::System;
}

std::string NormalizeLanguage(std::string_view lang) {
    if (lang == "en" || lang == "zh") return std::string(lang);
    return {};
}

} // namespace

std::filesystem::path DefaultSettingsFilePath() {
    if (const auto cfg = mcpplibs::os::dirs::config(); cfg.has_value() && !cfg->empty()) {
        return *cfg / "panicle" / "settings.json";
    }
    if (const auto home = mcpplibs::os::dirs::home(); home.has_value() && !home->empty()) {
        return *home / ".config" / "panicle" / "settings.json";
    }
    return mcpplibs::os::dirs::temp() / "panicle" / "settings.json";
}

AppSettings LoadAppSettings(const std::filesystem::path& path) {
    AppSettings out;
    const auto raw = mcpplibs::os::fs::read(path);
    if (!raw.has_value()) {
        return out;
    }
    const auto doc = nlohmann::json::parse(raw->begin(), raw->end(), nullptr, false);
    if (!doc.is_object()) {
        return out;
    }
    if (doc.contains("theme") && doc["theme"].is_string()) {
        out.theme = ParseTheme(doc["theme"].get<std::string>());
    }
    if (doc.contains("language") && doc["language"].is_string()) {
        out.language = NormalizeLanguage(doc["language"].get<std::string>());
    }
    return out;
}

bool SaveAppSettings(const AppSettings& settings, const std::filesystem::path& path) {
    nlohmann::json root = nlohmann::json::object();
    root["version"] = 1;
    root["theme"] = std::string(ThemeToString(settings.theme));
    root["language"] = NormalizeLanguage(settings.language);

    std::error_code ec;
    const auto parent = path.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
    }
    return mcpplibs::os::fs::write_atomic(path, root.dump(2) + "\n").has_value();
}

} // namespace panicle::session
