module paniterm.settings;

import std;
import mcpplibs.os;
import nlohmann.json;

namespace paniterm::session {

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

std::string NormalizeFontFamily(std::string_view family) {
    while (!family.empty() &&
           (family.front() == ' ' || family.front() == '\t' ||
            family.front() == '\r' || family.front() == '\n')) {
        family.remove_prefix(1);
    }
    while (!family.empty() &&
           (family.back() == ' ' || family.back() == '\t' ||
            family.back() == '\r' || family.back() == '\n')) {
        family.remove_suffix(1);
    }
    std::string clean;
    clean.reserve(family.size());
    for (const char ch : family) {
        if (ch == '\0' || ch == '\r' || ch == '\n') continue;
        clean.push_back(ch);
    }
    return clean;
}

} // namespace

std::string_view TerminalCursorStyleToString(TerminalCursorStyle style) noexcept {
    switch (style) {
        case TerminalCursorStyle::Bar: return "bar";
        case TerminalCursorStyle::Block: return "block";
        case TerminalCursorStyle::Underline: return "underline";
    }
    return "bar";
}

TerminalCursorStyle ParseTerminalCursorStyle(std::string_view value) noexcept {
    if (value == "block") return TerminalCursorStyle::Block;
    if (value == "underline") return TerminalCursorStyle::Underline;
    return TerminalCursorStyle::Bar;
}

// 映射到标准 VT DECSCUSR 序列：6=竖线、2=方块、4=下划线
std::string_view TerminalCursorEscapeSequence(TerminalCursorStyle style) noexcept {
    switch (style) {
        case TerminalCursorStyle::Bar: return "\x1b[6 q";
        case TerminalCursorStyle::Block: return "\x1b[2 q";
        case TerminalCursorStyle::Underline: return "\x1b[4 q";
    }
    return "\x1b[6 q";
}

AppSettings NormalizeAppSettings(AppSettings settings) {
    settings.language = NormalizeLanguage(settings.language);
    settings.ui_font_family = NormalizeFontFamily(settings.ui_font_family);
    settings.terminal_font_size = std::clamp(settings.terminal_font_size, 10, 24);
    settings.terminal_font_family = NormalizeFontFamily(settings.terminal_font_family);
    if (settings.default_username.empty()) settings.default_username = "root";
    if (settings.default_port == 0) settings.default_port = 22;
    settings.connect_timeout_ms = std::clamp(settings.connect_timeout_ms, 2000, 60'000);
    if (settings.default_sftp_dir.empty()) settings.default_sftp_dir = ".";
    settings.log_max_file_mb = std::clamp(settings.log_max_file_mb, 1, 100);
    return settings;
}

std::filesystem::path DefaultSettingsFilePath() {
    if (const auto cfg = mcpplibs::os::dirs::config(); cfg.has_value() && !cfg->empty()) {
        return *cfg / "paniterm" / "settings.json";
    }
    if (const auto home = mcpplibs::os::dirs::home(); home.has_value() && !home->empty()) {
        return *home / ".config" / "paniterm" / "settings.json";
    }
    return mcpplibs::os::dirs::temp() / "paniterm" / "settings.json";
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
        out.language = doc["language"].get<std::string>();
    }
    if (doc.contains("ui_font_family") && doc["ui_font_family"].is_string()) {
        out.ui_font_family = doc["ui_font_family"].get<std::string>();
    }
    if (doc.contains("terminal_font_size") && doc["terminal_font_size"].is_number_integer()) {
        out.terminal_font_size = doc["terminal_font_size"].get<int>();
    }
    if (doc.contains("terminal_font_family") && doc["terminal_font_family"].is_string()) {
        out.terminal_font_family = doc["terminal_font_family"].get<std::string>();
    }
    if (doc.contains("terminal_cursor_style") && doc["terminal_cursor_style"].is_string()) {
        out.terminal_cursor_style = ParseTerminalCursorStyle(doc["terminal_cursor_style"].get<std::string>());
    }
    if (doc.contains("terminal_cursor_blink") && doc["terminal_cursor_blink"].is_boolean()) {
        out.terminal_cursor_blink = doc["terminal_cursor_blink"].get<bool>();
    }
    if (doc.contains("default_username") && doc["default_username"].is_string()) {
        out.default_username = doc["default_username"].get<std::string>();
    }
    if (doc.contains("default_port") && doc["default_port"].is_number_integer()) {
        const int p = doc["default_port"].get<int>();
        if (p > 0 && p <= 65535) out.default_port = static_cast<std::uint16_t>(p);
    }
    if (doc.contains("connect_timeout_ms") && doc["connect_timeout_ms"].is_number_integer()) {
        out.connect_timeout_ms = doc["connect_timeout_ms"].get<int>();
    }
    if (doc.contains("default_sftp_dir") && doc["default_sftp_dir"].is_string()) {
        out.default_sftp_dir = doc["default_sftp_dir"].get<std::string>();
    }
    if (doc.contains("close_to_tray") && doc["close_to_tray"].is_boolean()) {
        out.close_to_tray = doc["close_to_tray"].get<bool>();
    }
    if (doc.contains("log_level") && doc["log_level"].is_string()) {
        out.log_level = paniterm::log::ParseLogLevel(doc["log_level"].get<std::string>());
    }
    if (doc.contains("log_max_file_mb") && doc["log_max_file_mb"].is_number_integer()) {
        out.log_max_file_mb = doc["log_max_file_mb"].get<int>();
    }
    return NormalizeAppSettings(std::move(out));
}

bool SaveAppSettings(const AppSettings& settings, const std::filesystem::path& path) {
    const AppSettings clean = NormalizeAppSettings(settings);
    nlohmann::json root = nlohmann::json::object();
    root["version"] = 1;
    root["theme"] = std::string(ThemeToString(clean.theme));
    root["language"] = clean.language;
    root["ui_font_family"] = clean.ui_font_family;
    root["terminal_font_size"] = clean.terminal_font_size;
    root["terminal_font_family"] = clean.terminal_font_family;
    root["terminal_cursor_style"] = std::string(TerminalCursorStyleToString(clean.terminal_cursor_style));
    root["terminal_cursor_blink"] = clean.terminal_cursor_blink;
    root["default_username"] = clean.default_username;
    root["default_port"] = clean.default_port;
    root["connect_timeout_ms"] = clean.connect_timeout_ms;
    root["default_sftp_dir"] = clean.default_sftp_dir;
    root["close_to_tray"] = clean.close_to_tray;
    root["log_level"] = std::string(paniterm::log::LogLevelToString(clean.log_level));
    root["log_max_file_mb"] = clean.log_max_file_mb;

    std::error_code ec;
    const auto parent = path.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
    }
    return mcpplibs::os::fs::write_atomic(path, root.dump(2) + "\n").has_value();
}

} // namespace paniterm::session
