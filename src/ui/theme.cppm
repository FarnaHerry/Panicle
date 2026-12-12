export module paniterm.ui.theme;

import std;
import huxerui;
import huxerui.terminal;
import paniterm.ui.palette;

using namespace huxerui;
namespace ht = huxerui::terminal;

namespace paniterm::ui {

Color AlphaOf(Color c, float alpha) noexcept {
    c.alpha = alpha;
    return c;
}

// Paniterm 视觉系统：Obsidian Graphite（深色中性石墨）与 Daylight Slate（浅色纯净纸面）
export ThemeSpec BuildPanitermThemeSpec(
    ThemeBrightness brightness,
    const PanitermFonts& fonts = PanitermFonts::Default()) {
    if (brightness == ThemeBrightness::Dark) {
        ThemeSpec spec = FlatDarkThemeSpec();
        spec.colors.primary = Color::Rgb(76, 141, 255);
        spec.colors.on_primary = Color::Rgb(7, 19, 38);
        spec.colors.primary_container = Color::Rgb(24, 38, 62);
        spec.colors.on_primary_container = Color::Rgb(140, 182, 255);

        spec.colors.secondary = Color::Rgb(154, 164, 181);
        spec.colors.on_secondary = Color::Rgb(15, 19, 26);
        spec.colors.secondary_container = Color::Rgb(30, 35, 45);
        spec.colors.on_secondary_container = Color::Rgb(216, 222, 233);

        spec.colors.tertiary_container = Color::Rgb(54, 42, 20);
        spec.colors.on_tertiary_container = Color::Rgb(229, 169, 60);

        spec.colors.background = Color::Rgb(12, 13, 16);
        spec.colors.surface = Color::Rgb(18, 20, 24);
        spec.colors.surface_container_low = Color::Rgb(20, 23, 29);
        spec.colors.surface_container = Color::Rgb(23, 27, 34);
        spec.colors.surface_container_high = Color::Rgb(30, 35, 45);
        spec.colors.surface_container_highest = Color::Rgb(38, 44, 56);

        spec.colors.on_surface = Color::Rgb(232, 235, 240);
        spec.colors.on_surface_variant = Color::Rgb(154, 164, 181);
        spec.colors.outline = Color::Rgb(56, 63, 77);
        spec.colors.inverse_surface = Color::Rgb(232, 235, 240);
        spec.colors.inverse_on_surface = Color::Rgb(18, 20, 24);
        spec.colors.scrim = Color::Rgb(6, 7, 10, 0.62F);
        spec.colors.error = Color::Rgb(239, 107, 120);

        spec.typography.family = fonts.ui;
        spec.typography.body_large = 14.0F;
        spec.typography.body_medium = 13.0F;
        spec.typography.body_small = 11.5F;
        spec.typography.label_large = 12.5F;
        spec.typography.title_large = 16.5F;
        spec.shapes.extra_small = 4.0F;
        spec.shapes.small = 7.0F;
        spec.shapes.medium = 10.0F;
        spec.shapes.large = 12.0F;
        spec.interactions.focus_ring = FocusRing{spec.colors.primary, 1.5F, 2.0F};
        spec.brightness = ThemeBrightness::Dark;
        return spec;
    }

    ThemeSpec spec = FlatLightThemeSpec();
    spec.colors.primary = Color::Rgb(37, 99, 235);
    spec.colors.on_primary = Color::White();
    spec.colors.primary_container = Color::Rgb(224, 236, 255);
    spec.colors.on_primary_container = Color::Rgb(29, 78, 216);

    spec.colors.secondary = Color::Rgb(77, 87, 104);
    spec.colors.on_secondary = Color::White();
    spec.colors.secondary_container = Color::Rgb(232, 236, 242);
    spec.colors.on_secondary_container = Color::Rgb(20, 23, 31);

    spec.colors.tertiary_container = Color::Rgb(254, 243, 218);
    spec.colors.on_tertiary_container = Color::Rgb(180, 107, 11);

    spec.colors.background = Color::Rgb(248, 249, 251);
    spec.colors.surface = Color::Rgb(239, 241, 245);
    spec.colors.surface_container_low = Color::Rgb(244, 246, 249);
    spec.colors.surface_container = Color::White();
    spec.colors.surface_container_high = Color::White();
    spec.colors.surface_container_highest = Color::Rgb(232, 236, 242);

    spec.colors.on_surface = Color::Rgb(20, 23, 31);
    spec.colors.on_surface_variant = Color::Rgb(77, 87, 104);
    spec.colors.outline = Color::Rgb(196, 203, 216);
    spec.colors.inverse_surface = Color::Rgb(20, 23, 31);
    spec.colors.inverse_on_surface = Color::White();
    spec.colors.scrim = Color::Rgb(15, 23, 42, 0.34F);
    spec.colors.error = Color::Rgb(220, 38, 38);

    spec.typography.family = fonts.ui;
    spec.typography.body_large = 14.0F;
    spec.typography.body_medium = 13.0F;
    spec.typography.body_small = 11.5F;
    spec.typography.label_large = 12.5F;
    spec.typography.title_large = 16.5F;
    spec.shapes.extra_small = 4.0F;
    spec.shapes.small = 7.0F;
    spec.shapes.medium = 10.0F;
    spec.shapes.large = 12.0F;
    spec.interactions.focus_ring = FocusRing{spec.colors.primary, 1.5F, 2.0F};
    spec.brightness = ThemeBrightness::Light;
    return spec;
}

export ThemeDefinition BuildPanitermThemeDefinition(
    ThemeBrightness brightness,
    const PanitermFonts& fonts = PanitermFonts::Default()) {
    const ThemeSpec spec = BuildPanitermThemeSpec(brightness, fonts);
    const PanitermPalette pal = BuildPanitermPalette(brightness);
    const bool dark = brightness == ThemeBrightness::Dark;
    ThemeDefinition def = FlatThemeDefinition(spec);

    def.Set(DividerStyle{
        .color = pal.border_subtle,
        .thickness = 1.0F,
    });

    def.Set(ButtonStyle{
        .background = spec.colors.primary,
        .label_style = TextStyle{fonts.Ui(13.0F).WithWeight(FontWeight::Medium), spec.colors.on_primary},
        .disabled_background = AlphaOf(spec.colors.on_surface, 0.08F),
        .disabled_label = AlphaOf(spec.colors.on_surface, 0.36F),
        .padding = EdgeInsets::Symmetric(14.0F, 7.0F),
        .minimum_width = 0.0F,
        .minimum_height = 34.0F,
        .corner_radii = CornerRadii{spec.shapes.small},
        .indication = Indication{
            .geometry = IndicationGeometry{.clip_corner_radii = CornerRadii{spec.shapes.small}},
            .hover = IndicationLayer{.fill = AlphaOf(Color::White(), dark ? 0.12F : 0.10F)},
            .press = IndicationLayer{.fill = AlphaOf(Color::Black(), 0.14F)},
        },
    });

    const TextFieldVariantStyle standard_tf{
        .background = Color::Transparent(),
        .disabled_background = Color::Transparent(),
        .border = Color::Transparent(),
        .hovered_border = Color::Transparent(),
        .focused_border = Color::Transparent(),
        .disabled_border = Color::Transparent(),
        .corner_radii = CornerRadii{spec.shapes.small},
        .minimum_height = 26.0F,
    };
    const TextFieldVariantStyle outlined_tf{
        .background = pal.input_bg,
        .disabled_background = AlphaOf(pal.input_bg, 0.55F),
        .border = pal.border_default,
        .hovered_border = pal.border_strong,
        .focused_border = spec.colors.primary,
        .disabled_border = pal.border_subtle,
        .corner_radii = CornerRadii{spec.shapes.small},
        .minimum_height = 32.0F,
    };
    const TextFieldVariantStyle filled_tf{
        .background = pal.input_bg,
        .disabled_background = AlphaOf(pal.input_bg, 0.55F),
        .border = pal.border_subtle,
        .hovered_border = pal.border_default,
        .focused_border = spec.colors.primary,
        .disabled_border = pal.border_subtle,
        .corner_radii = CornerRadii{spec.shapes.small},
        .minimum_height = 32.0F,
    };
    def.Set(TextFieldStyle{
        .variant = TextFieldVariant::Outlined,
        .show_label = true,
        .standard = standard_tf,
        .filled = filled_tf,
        .outlined = outlined_tf,
        .text_style = TextStyle{fonts.Ui(13.0F), spec.colors.on_surface},
        .label_style = TextStyle{fonts.Ui(12.5F), spec.colors.on_surface_variant},
        .floating_label_style = TextStyle{fonts.Ui(11.0F).WithWeight(FontWeight::Medium), spec.colors.on_surface_variant},
        .placeholder_style = TextStyle{fonts.Ui(13.0F), AlphaOf(spec.colors.on_surface_variant, 0.68F)},
        .disabled_text = AlphaOf(spec.colors.on_surface, 0.38F),
        .focused_label = spec.colors.primary,
        .disabled_label = AlphaOf(spec.colors.on_surface_variant, 0.38F),
        .error_label = spec.colors.error,
        .disabled_placeholder = AlphaOf(spec.colors.on_surface_variant, 0.32F),
        .disabled_supporting_text = AlphaOf(spec.colors.on_surface_variant, 0.38F),
        .leading_icon = spec.colors.on_surface_variant,
        .focused_leading_icon = spec.colors.primary,
        .disabled_leading_icon = AlphaOf(spec.colors.on_surface_variant, 0.36F),
        .error_leading_icon = spec.colors.error,
        .trailing_icon = spec.colors.on_surface_variant,
        .focused_trailing_icon = spec.colors.primary,
        .disabled_trailing_icon = AlphaOf(spec.colors.on_surface_variant, 0.36F),
        .error_trailing_icon = spec.colors.error,
        .selection = AlphaOf(spec.colors.primary, 0.28F),
        .caret = spec.colors.primary,
        .error_caret = spec.colors.error,
        .composition = spec.colors.primary,
        .caret_width = 1.75F,
        .border_width = 1.0F,
        .focused_border_width = 1.5F,
        .padding = EdgeInsets::Symmetric(10.0F, 5.0F),
        .leading_icon_size = 16.0F,
        .trailing_icon_size = 16.0F,
        .icon_spacing = 8.0F,
        .label_spacing = 4.0F,
        .label_cutout_padding = 4.0F,
        .label_animation_duration = 0.12,
        .caret_blink_interval = 0.5,
        .validation_error = spec.colors.error,
        .validation_border_width = 1.0F,
        .focused_validation_border_width = 1.5F,
        .validation_text_style = TextStyle{fonts.Ui(11.5F), spec.colors.error},
        .validation_spacing = 4.0F,
    });

    def.Set(SegmentedButtonStyle{
        .background = pal.input_bg,
        .selected_background = spec.colors.primary_container,
        .label_style = TextStyle{fonts.Ui(12.5F), spec.colors.on_surface_variant},
        .selected_label = spec.colors.on_primary_container,
        .border = Border{pal.border_default, 1.0F},
        .selected_border = Border{AlphaOf(spec.colors.primary, dark ? 0.55F : 0.45F), 1.0F},
        .padding = EdgeInsets::Symmetric(12.0F, 6.0F),
        .icon_size = 14.0F,
        .icon_spacing = 6.0F,
        .minimum_segment_width = 40.0F,
        .minimum_height = 32.0F,
        .corner_radii = CornerRadii{spec.shapes.small},
        .indication = Indication{
            .hover = IndicationLayer{.fill = AlphaOf(spec.colors.on_surface, 0.06F)},
            .press = IndicationLayer{.fill = AlphaOf(spec.colors.on_surface, 0.12F)},
        },
        .selected_indication = Indication{
            .hover = IndicationLayer{.fill = AlphaOf(spec.colors.primary, 0.10F)},
            .press = IndicationLayer{.fill = AlphaOf(spec.colors.primary, 0.16F)},
        },
    });

    def.Set(ChipStyle{
        .background = spec.colors.surface_container,
        .selected_background = spec.colors.primary_container,
        .label_style = TextStyle{fonts.Ui(12.0F).WithWeight(FontWeight::Medium), spec.colors.on_surface_variant},
        .selected_label = spec.colors.on_primary_container,
        .disabled_background = AlphaOf(spec.colors.on_surface, 0.05F),
        .disabled_selected_background = AlphaOf(spec.colors.primary, 0.12F),
        .disabled_label = AlphaOf(spec.colors.on_surface_variant, 0.38F),
        .disabled_selected_label = AlphaOf(spec.colors.on_primary_container, 0.38F),
        .border = Border{pal.border_default, 1.0F},
        .selected_border = Border{AlphaOf(spec.colors.primary, 0.48F), 1.0F},
        .disabled_border = Border{pal.border_subtle, 1.0F},
        .disabled_selected_border = Border{pal.border_subtle, 1.0F},
        .padding = EdgeInsets::Symmetric(10.0F, 4.0F),
        .icon_size = 14.0F,
        .icon_spacing = 6.0F,
        .minimum_height = 26.0F,
        .corner_radii = CornerRadii{6.0F},
        .indication = Indication{
            .geometry = IndicationGeometry{.clip_corner_radii = CornerRadii{6.0F}},
            .hover = IndicationLayer{.fill = AlphaOf(spec.colors.on_surface, 0.06F)},
            .press = IndicationLayer{.fill = AlphaOf(spec.colors.on_surface, 0.12F)},
        },
        .selected_indication = Indication{
            .geometry = IndicationGeometry{.clip_corner_radii = CornerRadii{6.0F}},
            .hover = IndicationLayer{.fill = AlphaOf(spec.colors.primary, 0.10F)},
            .press = IndicationLayer{.fill = AlphaOf(spec.colors.primary, 0.16F)},
        },
    });

    def.Set(SwitchStyle{
        .width = 38.0F,
        .height = 22.0F,
        .minimum_interactive_height = 24.0F,
        .state_layer_size = 22.0F,
        .unchecked_track = dark ? Color::Rgb(42, 51, 66) : Color::Rgb(203, 213, 225),
        .checked_track = spec.colors.primary,
        .unchecked_track_border = pal.border_default,
        .checked_track_border = Color::Transparent(),
        .unchecked_thumb = dark ? Color::Rgb(203, 213, 225) : Color::White(),
        .checked_thumb = Color::White(),
        .disabled_unchecked_track = AlphaOf(spec.colors.on_surface, 0.08F),
        .disabled_checked_track = AlphaOf(spec.colors.primary, 0.30F),
        .disabled_unchecked_track_border = pal.border_subtle,
        .disabled_checked_track_border = Color::Transparent(),
        .disabled_unchecked_thumb = AlphaOf(spec.colors.on_surface, 0.32F),
        .disabled_checked_thumb = AlphaOf(Color::White(), 0.55F),
        .unchecked_thumb_radius = 6.5F,
        .checked_thumb_radius = 8.0F,
        .track_border_width = 1.0F,
        .corner_radius = 11.0F,
        .animation_duration = 0.24,
    });

    def.Set(ScrollBarStyle{
        .thickness = 5.0F,
        .minimum_thumb_extent = 28.0F,
        .margin = 2.0F,
        .corner_radius = 2.5F,
        .fade_in_duration = 0.12F,
        .fade_out_delay = 0.65F,
        .fade_out_duration = 0.22F,
        .track_color = Color::Transparent(),
        .thumb_color = AlphaOf(spec.colors.on_surface_variant, dark ? 0.34F : 0.38F),
    });

    def.Set(TooltipStyle{
        .background = dark ? Color::Rgb(34, 42, 56, 0.96F) : Color::Rgb(17, 24, 39, 0.94F),
        .text_style = TextStyle{fonts.Ui(12.0F), Color::Rgb(241, 245, 249)},
        .padding = EdgeInsets::Symmetric(9.0F, 5.0F),
        .shadow = Shadow{Color::Rgb(0, 0, 0, dark ? 0.36F : 0.18F), {0.0F, 3.0F}, 10.0F, 0.0F},
        .corner_radii = CornerRadii{6.0F},
        .minimum_height = 24.0F,
        .maximum_width = 280.0F,
        .placement = AnchorPlacement{AnchorSide::Below, AnchorAlignment::Center},
        .gap = 6.0F,
        .viewport_margin = 8.0F,
        .hover_delay = 0.42,
        .exit_delay = 0.08,
        .long_press_delay = 0.5,
        .touch_show_duration = 1.5,
    });

    def.Set(ToastStyle{
        .background = dark ? Color::Rgb(36, 45, 60) : spec.colors.inverse_surface,
        .text_style = TextStyle{fonts.Ui(12.5F).WithWeight(FontWeight::Medium),
                                dark ? spec.colors.on_surface : spec.colors.inverse_on_surface},
        .padding = EdgeInsets::Symmetric(14.0F, 9.0F),
        .shadow = Shadow{Color::Rgb(0, 0, 0, dark ? 0.42F : 0.20F), {0.0F, 4.0F}, 16.0F, 0.0F},
        .corner_radii = CornerRadii{spec.shapes.small},
        .minimum_height = 36.0F,
        .maximum_width = 460.0F,
        .viewport_padding = EdgeInsets{16.0F, 16.0F, 36.0F, 16.0F},
        .placement = VerticalPlacement::Bottom,
        // 避免缩放/位移动画触发 HuxerUI Linux 端 gtk_snapshot_transform_matrix 在 GTK4 Cairo 下的洋红回退
        .motion = PresentationMotion{
            .initial_scale = 1.0F,
            .slide_distance = 0.0F,
            .enter = TweenSpec{.duration = spec.motion.fast},
            .exit = TweenSpec{.duration = spec.motion.fast},
        },
    });

    def.Set(DialogStyle{
        .scrim = spec.colors.scrim,
        .background = spec.colors.surface_container_high,
        .shadow = Shadow{Color::Rgb(0, 0, 0, dark ? 0.54F : 0.20F), {0.0F, 10.0F}, 32.0F, 0.0F},
        .title_style = TextStyle{fonts.Ui(16.5F).WithWeight(FontWeight::SemiBold), spec.colors.on_surface},
        .message_style = TextStyle{fonts.Ui(13.0F), spec.colors.on_surface_variant},
        .positive_action_style = TextStyle{fonts.Ui(13.0F).WithWeight(FontWeight::Medium), spec.colors.on_primary},
        .negative_action_style = TextStyle{fonts.Ui(13.0F), spec.colors.on_surface},
        .positive_action_background = spec.colors.primary,
        .negative_action_background = Color::Transparent(),
        .positive_action_indication = Indication{
            .hover = IndicationLayer{.fill = AlphaOf(Color::White(), 0.12F)},
            .press = IndicationLayer{.fill = AlphaOf(Color::Black(), 0.14F)},
        },
        .negative_action_indication = Indication{
            .hover = IndicationLayer{.fill = AlphaOf(spec.colors.on_surface, 0.06F)},
            .press = IndicationLayer{.fill = AlphaOf(spec.colors.on_surface, 0.12F)},
        },
        .action_separator_color = Color::Transparent(),
        .content_padding = EdgeInsets::All(20.0F),
        .action_padding = EdgeInsets::Symmetric(14.0F, 7.0F),
        .content_spacing = 12.0F,
        .action_spacing = 8.0F,
        .action_separator_thickness = 0.0F,
        .action_corner_radii = CornerRadii{spec.shapes.small},
        .minimum_action_height = 34.0F,
        .corner_radii = CornerRadii{spec.shapes.large},
        .minimum_width = 340.0F,
        .maximum_width = 500.0F,
        .viewport_margin = 20.0F,
        .placement = VerticalPlacement::Center,
        .content_alignment = HorizontalAlignment::Start,
        .action_layout = Axis::Horizontal,
        .action_alignment = HorizontalAlignment::End,
        .motion = PresentationMotion{
            .initial_scale = 1.0F,
            .slide_distance = 0.0F,
            .enter = TweenSpec{.duration = spec.motion.fast},
            .exit = TweenSpec{.duration = spec.motion.fast},
        },
    });

    def.Set(MenuStyle{
        .background = dark ? spec.colors.surface_container_high : Color::White(),
        .foreground = spec.colors.on_surface,
        .icon_tint = spec.colors.on_surface_variant,
        .item_indication = Indication{
            .geometry = IndicationGeometry{.clip_corner_radii = CornerRadii{9.0F}},
            .hover = IndicationLayer{
                .fill = AlphaOf(spec.colors.primary, dark ? 0.22F : 0.12F),
                .placement = IndicationPlacement::BehindContent,
                .enter = TweenSpec{.duration = 0.12, .easing = Easing::EaseOut},
                .exit = TweenSpec{.duration = 0.18, .easing = Easing::EaseOut},
            },
            .press = IndicationLayer{
                .fill = AlphaOf(spec.colors.primary, dark ? 0.32F : 0.20F),
                .placement = IndicationPlacement::BehindContent,
                .enter = TweenSpec{.duration = 0.06, .easing = Easing::EaseOut},
                .exit = TweenSpec{.duration = 0.14, .easing = Easing::EaseOut},
            },
        },
        .separator_color = pal.border_subtle,
        .separator_mode = MenuSeparatorMode::BetweenSections,
        .separator_thickness = 1.0F,
        .separator_padding = EdgeInsets::Symmetric(8.0F, 4.0F),
        .content_padding = EdgeInsets::All(6.0F),
        .item_padding = EdgeInsets::Symmetric(12.0F, 7.0F),
        .item_content_spacing = 8.0F,
        .icon_size = 15.0F,
        .shadow = Shadow{Color::Rgb(0, 0, 0, dark ? 0.48F : 0.16F), {0.0F, 6.0F}, 20.0F, 0.0F},
        .corner_radii = CornerRadii{12.0F},
        .minimum_width = 176.0F,
        .minimum_item_height = 34.0F,
        .motion = PresentationMotion{
            .initial_scale = 1.0F,
            .slide_distance = 0.0F,
            .enter = TweenSpec{.duration = spec.motion.fast},
            .exit = TweenSpec{.duration = spec.motion.fast},
        },
    });

    return def;
}

export ht::TerminalStyle BuildPanitermTerminalStyle(
    const ThemeSpec& theme,
    const PanitermFonts& fonts,
    int font_size,
    bool cursor_visible = true) {
    const float clamped = static_cast<float>(std::clamp(font_size, 10, 24));
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    // 等宽/Nerd 字体自身行盒高度通常已在 1.25~1.35em，保持 1.0F 可避免 Lib-Terminal 光标矩形被二次拉高
    ht::TerminalStyle style{
        .font = fonts.Mono(clamped),
        .line_height_scale = 1.0F,
        .foreground = theme.colors.on_surface,
        .background = pal.terminal_bg,
        .cursor = cursor_visible ? theme.colors.primary : Color::Transparent(),
        .selection = AlphaOf(theme.colors.primary, theme.brightness == ThemeBrightness::Dark ? 0.30F : 0.22F),
    };

    if (theme.brightness == ThemeBrightness::Dark) {
        style.ansi = std::array<Color, 16>{
            Color::Rgb(30, 36, 48),
            Color::Rgb(242, 109, 120),
            Color::Rgb(79, 209, 139),
            Color::Rgb(240, 190, 96),
            Color::Rgb(92, 168, 255),
            Color::Rgb(186, 146, 248),
            Color::Rgb(74, 204, 218),
            Color::Rgb(216, 224, 236),
            Color::Rgb(94, 108, 132),
            Color::Rgb(252, 138, 148),
            Color::Rgb(118, 229, 169),
            Color::Rgb(250, 212, 134),
            Color::Rgb(132, 192, 255),
            Color::Rgb(208, 176, 255),
            Color::Rgb(116, 224, 236),
            Color::Rgb(244, 247, 252),
        };
    } else {
        style.ansi = std::array<Color, 16>{
            Color::Rgb(24, 32, 46),
            Color::Rgb(204, 42, 54),
            Color::Rgb(20, 126, 78),
            Color::Rgb(166, 104, 10),
            Color::Rgb(33, 94, 214),
            Color::Rgb(126, 66, 198),
            Color::Rgb(12, 126, 144),
            Color::Rgb(214, 221, 232),
            Color::Rgb(100, 114, 136),
            Color::Rgb(224, 62, 74),
            Color::Rgb(28, 152, 96),
            Color::Rgb(194, 124, 18),
            Color::Rgb(52, 118, 236),
            Color::Rgb(150, 90, 218),
            Color::Rgb(18, 150, 170),
            Color::Rgb(252, 253, 255),
        };
    }
    return style;
}

export DrawerStyle BuildPanitermDrawerStyle(const ThemeSpec& theme, ViewportClass viewport) {
    DrawerStyle style = DrawerStyle::Default();
    style.background = theme.colors.surface_container_low;
    style.scrim = theme.colors.scrim;
    style.preferred_width = viewport == ViewportClass::Expanded ? 320.0F : 280.0F;
    style.minimum_width = 240.0F;
    style.minimum_content_width = 340.0F;
    style.corner_radius = theme.shapes.medium;
    style.motion = std::nullopt;
    return style;
}

} // namespace paniterm::ui
