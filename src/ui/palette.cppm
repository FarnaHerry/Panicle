export module paniterm.ui.palette;

import std;
import mcpplibs.os;
import huxerui;
import paniterm.settings;

using namespace huxerui;

namespace paniterm::ui {

// 供主题定义与各 UI 模块共享的扩展语义色，独立成轻量模块避免与 ThemeDefinition 产生跨 BMI 合并
export struct PanitermPalette {
    Color terminal_bg;
    Color chrome_bg;
    Color panel_bg;
    Color surface_hover;
    Color input_bg;
    Color icon_well;
    Color border_subtle;
    Color border_default;
    Color border_strong;
    Color text_muted;
    Color accent_soft;
    Color accent_border;
    Color accent_text;
    Color success;
    Color success_container;
    Color warning;
    Color warning_container;
    Color danger_container;
    Color accent_cyan;
    Color accent_violet;
};

// 全应用统一字体配置：经由根 Environment 下发，确保常规界面、等宽数据与终端画布共享单一解析来源
export struct PanitermFonts {
    FontFamily ui = FontFamily::System();
    FontFamily mono = FontFamily::Monospace();

    static PanitermFonts Default() { return {}; }
    bool operator==(const PanitermFonts&) const = default;

    [[nodiscard]] Font Ui(float size) const { return Font::FromFamily(ui, size); }
    [[nodiscard]] Font Mono(float size) const { return Font::FromFamily(mono, size); }
};

// 根据平台与用户配置解析界面字体：优先采用显式配置，自动模式使用单一系统界面族名
export Font PanitermUiFont(float size, std::string_view configured_family = {}) {
    const std::string resolved =
        paniterm::session::ResolveUiFontFamily(configured_family);
    if (!resolved.empty()) {
        return Font::FromFamily(FontFamily::Named(resolved), size);
    }
    return Font::System(size);
}

// 根据平台与用户配置解析终端与等宽字体：自动模式优先匹配支持 Nerd Font / Powerline 的单一已安装字体
export Font PanitermMonospaceFont(float size, std::string_view configured_family = {}) {
    const std::string resolved =
        paniterm::session::ResolveTerminalFontFamily(configured_family);
    if (!resolved.empty()) {
        return Font::FromFamily(FontFamily::Named(resolved), size);
    }
    return Font::Monospace(size);
}

// 从应用设置构建主窗口与所有子窗口共享的统一字体对
export PanitermFonts ResolvePanitermFonts(const paniterm::session::AppSettings& settings) {
    const std::string ui_name = paniterm::session::ResolveUiFontFamily(settings.ui_font_family);
    const std::string mono_name = paniterm::session::ResolveTerminalFontFamily(settings.terminal_font_family);
    return PanitermFonts{
        .ui = ui_name.empty() ? FontFamily::System() : FontFamily::Named(ui_name),
        .mono = mono_name.empty() ? FontFamily::Monospace() : FontFamily::Named(mono_name),
    };
}

// Paniterm 视觉系统：Obsidian Graphite（深色中性石墨）与 Daylight Slate（浅色纯净纸面）
export PanitermPalette BuildPanitermPalette(ThemeBrightness brightness) noexcept {
    if (brightness == ThemeBrightness::Dark) {
        return PanitermPalette{
            .terminal_bg = Color::Rgb(12, 13, 16),
            .chrome_bg = Color::Rgb(18, 20, 24),
            .panel_bg = Color::Rgb(20, 23, 29),
            .surface_hover = Color::Rgb(28, 33, 43),
            .input_bg = Color::Rgb(15, 17, 22),
            .icon_well = Color::Rgb(255, 255, 255, 0.045F),
            .border_subtle = Color::Rgb(255, 255, 255, 0.072F),
            .border_default = Color::Rgb(255, 255, 255, 0.12F),
            .border_strong = Color::Rgb(255, 255, 255, 0.22F),
            .text_muted = Color::Rgb(123, 133, 151),
            .accent_soft = Color::Rgb(76, 141, 255, 0.14F),
            .accent_border = Color::Rgb(76, 141, 255, 0.38F),
            .accent_text = Color::Rgb(140, 182, 255),
            .success = Color::Rgb(62, 207, 142),
            .success_container = Color::Rgb(62, 207, 142, 0.12F),
            .warning = Color::Rgb(229, 169, 60),
            .warning_container = Color::Rgb(229, 169, 60, 0.13F),
            .danger_container = Color::Rgb(239, 107, 120, 0.15F),
            .accent_cyan = Color::Rgb(89, 206, 220),
            .accent_violet = Color::Rgb(164, 138, 245),
        };
    }
    return PanitermPalette{
        .terminal_bg = Color::White(),
        .chrome_bg = Color::Rgb(239, 241, 245),
        .panel_bg = Color::Rgb(244, 246, 249),
        .surface_hover = Color::Rgb(245, 247, 250),
        .input_bg = Color::White(),
        .icon_well = Color::Rgb(15, 23, 42, 0.04F),
        .border_subtle = Color::Rgb(15, 23, 42, 0.085F),
        .border_default = Color::Rgb(15, 23, 42, 0.14F),
        .border_strong = Color::Rgb(15, 23, 42, 0.25F),
        .text_muted = Color::Rgb(98, 109, 128),
        .accent_soft = Color::Rgb(37, 99, 235, 0.10F),
        .accent_border = Color::Rgb(37, 99, 235, 0.30F),
        .accent_text = Color::Rgb(29, 78, 216),
        .success = Color::Rgb(22, 134, 82),
        .success_container = Color::Rgb(22, 134, 82, 0.10F),
        .warning = Color::Rgb(180, 107, 11),
        .warning_container = Color::Rgb(180, 107, 11, 0.10F),
        .danger_container = Color::Rgb(220, 38, 38, 0.10F),
        .accent_cyan = Color::Rgb(14, 116, 144),
        .accent_violet = Color::Rgb(109, 74, 214),
    };
}

} // namespace paniterm::ui
