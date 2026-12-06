export module paniterm.ui.theme;

import std;
import huxerui;
import huxerui.terminal;

using namespace huxerui;
namespace ht = huxerui::terminal;

namespace paniterm::ui {

// Paniterm botanical palette: deep sage-pine teal + warm oat amber accents
// paired with warm stone paper (Light) or obsidian slate (Dark).
export ThemeSpec BuildPanitermThemeSpec(ThemeBrightness brightness) {
    if (brightness == ThemeBrightness::Dark) {
        ThemeSpec spec = MaterialDarkThemeSpec();
        spec.colors.primary = Color::Rgb(98, 206, 178);
        spec.colors.on_primary = Color::Rgb(8, 48, 39);
        spec.colors.primary_container = Color::Rgb(23, 82, 69);
        spec.colors.on_primary_container = Color::Rgb(186, 244, 228);

        spec.colors.secondary = Color::Rgb(166, 184, 177);
        spec.colors.on_secondary = Color::Rgb(22, 34, 30);
        spec.colors.secondary_container = Color::Rgb(46, 61, 56);
        spec.colors.on_secondary_container = Color::Rgb(212, 228, 222);

        spec.colors.tertiary_container = Color::Rgb(78, 58, 24);
        spec.colors.on_tertiary_container = Color::Rgb(248, 222, 166);

        spec.colors.background = Color::Rgb(17, 21, 19);
        spec.colors.surface = Color::Rgb(21, 26, 24);
        spec.colors.surface_container_low = Color::Rgb(24, 30, 27);
        spec.colors.surface_container = Color::Rgb(29, 36, 33);
        spec.colors.surface_container_high = Color::Rgb(36, 44, 40);
        spec.colors.surface_container_highest = Color::Rgb(44, 54, 49);

        spec.colors.on_surface = Color::Rgb(232, 237, 234);
        spec.colors.on_surface_variant = Color::Rgb(168, 179, 173);
        spec.colors.outline = Color::Rgb(118, 130, 124);
        spec.colors.inverse_surface = Color::Rgb(232, 237, 234);
        spec.colors.inverse_on_surface = Color::Rgb(26, 32, 29);
        spec.colors.error = Color::Rgb(242, 130, 130);

        spec.shapes.small = 8.0F;
        spec.shapes.medium = 12.0F;
        spec.interactions.focus_ring = FocusRing{spec.colors.primary, 2.0F, 2.0F};
        spec.brightness = ThemeBrightness::Dark;
        return spec;
    }

    ThemeSpec spec = MaterialLightThemeSpec();
    spec.colors.primary = Color::Rgb(30, 108, 92);
    spec.colors.on_primary = Color::White();
    spec.colors.primary_container = Color::Rgb(208, 237, 228);
    spec.colors.on_primary_container = Color::Rgb(11, 56, 47);

    spec.colors.secondary = Color::Rgb(78, 97, 92);
    spec.colors.on_secondary = Color::White();
    spec.colors.secondary_container = Color::Rgb(220, 230, 226);
    spec.colors.on_secondary_container = Color::Rgb(24, 38, 34);

    spec.colors.tertiary_container = Color::Rgb(248, 232, 198);
    spec.colors.on_tertiary_container = Color::Rgb(89, 58, 12);

    spec.colors.background = Color::Rgb(245, 246, 242);
    spec.colors.surface = Color::Rgb(252, 252, 249);
    spec.colors.surface_container_low = Color::Rgb(248, 249, 245);
    spec.colors.surface_container = Color::Rgb(240, 242, 236);
    spec.colors.surface_container_high = Color::Rgb(233, 236, 229);
    spec.colors.surface_container_highest = Color::Rgb(225, 229, 221);

    spec.colors.on_surface = Color::Rgb(26, 32, 29);
    spec.colors.on_surface_variant = Color::Rgb(76, 88, 82);
    spec.colors.outline = Color::Rgb(112, 124, 118);
    spec.colors.inverse_surface = Color::Rgb(26, 32, 29);
    spec.colors.inverse_on_surface = Color::White();
    spec.colors.error = Color::Rgb(186, 42, 47);

    spec.shapes.small = 8.0F;
    spec.shapes.medium = 12.0F;
    spec.interactions.focus_ring = FocusRing{spec.colors.primary, 2.0F, 2.0F};
    spec.brightness = ThemeBrightness::Light;
    return spec;
}

export ht::TerminalStyle BuildPanitermTerminalStyle(const ThemeSpec& theme, int font_size) {
    const float clamped = static_cast<float>(std::clamp(font_size, 10, 24));
    ht::TerminalStyle style{
        .font = Font::Monospace(clamped),
        .line_height_scale = 1.24F,
        .foreground = theme.colors.on_surface,
        .background = theme.colors.surface,
        .cursor = theme.colors.primary,
        .selection = theme.colors.primary_container,
    };

    if (theme.brightness == ThemeBrightness::Dark) {
        style.ansi = std::array<Color, 16>{
            Color::Rgb(34, 42, 38),
            Color::Rgb(224, 108, 117),
            Color::Rgb(118, 201, 149),
            Color::Rgb(230, 192, 123),
            Color::Rgb(103, 176, 232),
            Color::Rgb(198, 148, 221),
            Color::Rgb(98, 206, 178),
            Color::Rgb(215, 224, 219),
            Color::Rgb(102, 118, 110),
            Color::Rgb(242, 130, 138),
            Color::Rgb(144, 224, 173),
            Color::Rgb(245, 214, 148),
            Color::Rgb(135, 198, 245),
            Color::Rgb(218, 173, 238),
            Color::Rgb(134, 228, 204),
            Color::Rgb(240, 245, 242),
        };
    } else {
        style.ansi = std::array<Color, 16>{
            Color::Rgb(34, 42, 38),
            Color::Rgb(186, 42, 47),
            Color::Rgb(30, 108, 92),
            Color::Rgb(154, 102, 18),
            Color::Rgb(34, 98, 168),
            Color::Rgb(130, 68, 152),
            Color::Rgb(22, 122, 118),
            Color::Rgb(216, 222, 218),
            Color::Rgb(92, 106, 99),
            Color::Rgb(208, 60, 66),
            Color::Rgb(42, 134, 114),
            Color::Rgb(178, 120, 28),
            Color::Rgb(48, 120, 196),
            Color::Rgb(156, 88, 178),
            Color::Rgb(30, 146, 142),
            Color::Rgb(252, 252, 249),
        };
    }
    return style;
}

export DrawerStyle BuildPanitermDrawerStyle(const ThemeSpec& theme, ViewportClass viewport) {
    DrawerStyle style = DrawerStyle::Default();
    style.background = theme.colors.surface_container_low;
    style.scrim = Color::Rgb(0, 0, 0, theme.brightness == ThemeBrightness::Dark ? 0.56F : 0.34F);
    style.preferred_width = viewport == ViewportClass::Expanded ? 316.0F : 292.0F;
    style.minimum_width = 240.0F;
    style.minimum_content_width = 360.0F;
    style.corner_radius = theme.shapes.medium;
    return style;
}

} // namespace paniterm::ui
