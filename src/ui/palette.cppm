export module paniterm.ui.palette;

import std;
import mcpplibs.os;
import huxerui;

using namespace huxerui;

namespace paniterm::ui {

// 供主题定义与各 UI 模块共享的扩展语义色，独立成轻量模块避免与 ThemeDefinition 产生跨 BMI 合并
export struct PanitermPalette {
    Color terminal_bg;
    Color input_bg;
    Color border_subtle;
    Color border_default;
    Color border_strong;
    Color success;
    Color success_container;
    Color warning;
    Color warning_container;
    Color danger_container;
    Color accent_cyan;
    Color accent_violet;
};

// Linux 上 Pango 支持逗号分隔的字体优先级列表，避免内置 fontconfig 把 monospace 误落入无图标的 CJK 字体
export Font PanitermMonospaceFont(float size) {
    if constexpr (mcpplibs::os::is_linux) {
        return Font::FromFamily(
            FontFamily::Named(
                "JetBrainsMono Nerd Font Mono, JetBrainsMono Nerd Font, "
                "FiraCode Nerd Font Mono, Hack Nerd Font Mono, MesloLGS NF, "
                "JetBrains Mono, Adwaita Mono, DejaVu Sans Mono, monospace"),
            size);
    }
    return Font::Monospace(size);
}

export PanitermPalette BuildPanitermPalette(ThemeBrightness brightness) noexcept {
    if (brightness == ThemeBrightness::Dark) {
        return PanitermPalette{
            .terminal_bg = Color::Rgb(11, 14, 19),
            .input_bg = Color::Rgb(14, 18, 25),
            .border_subtle = Color::Rgb(255, 255, 255, 0.07F),
            .border_default = Color::Rgb(255, 255, 255, 0.13F),
            .border_strong = Color::Rgb(255, 255, 255, 0.24F),
            .success = Color::Rgb(62, 207, 142),
            .success_container = Color::Rgb(19, 54, 39),
            .warning = Color::Rgb(240, 180, 76),
            .warning_container = Color::Rgb(61, 44, 18),
            .danger_container = Color::Rgb(68, 25, 31),
            .accent_cyan = Color::Rgb(68, 198, 214),
            .accent_violet = Color::Rgb(164, 138, 245),
        };
    }
    return PanitermPalette{
        .terminal_bg = Color::Rgb(252, 253, 255),
        .input_bg = Color::White(),
        .border_subtle = Color::Rgb(15, 23, 42, 0.08F),
        .border_default = Color::Rgb(15, 23, 42, 0.15F),
        .border_strong = Color::Rgb(15, 23, 42, 0.28F),
        .success = Color::Rgb(21, 128, 78),
        .success_container = Color::Rgb(220, 247, 234),
        .warning = Color::Rgb(180, 110, 12),
        .warning_container = Color::Rgb(254, 243, 218),
        .danger_container = Color::Rgb(254, 226, 226),
        .accent_cyan = Color::Rgb(14, 134, 152),
        .accent_violet = Color::Rgb(109, 74, 214),
    };
}

} // namespace paniterm::ui
