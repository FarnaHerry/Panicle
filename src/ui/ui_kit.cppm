export module paniterm.ui.kit;

import std;
import huxerui;
import app.resources;

using namespace huxerui;

namespace paniterm::ui {

export enum class DialogSize {
    Compact,
    Form,
    Wide,
    Large,
};

export enum class ActionTone {
    Secondary,
    Primary,
    Danger,
};

Color WithColorAlpha(Color c, float alpha) noexcept {
    c.alpha = alpha;
    return c;
}

[[huxerui::composable]]
export View DialogCard(View content, std::optional<EdgeInsets> padding = std::nullopt) {
    const ThemeSpec& theme = UseTheme();
    const ColorScheme& colors = theme.colors;
    const bool dark = theme.brightness == ThemeBrightness::Dark;
    View body = content;
    return Column {
        body,
    }.With(
        Padding(padding.value_or(EdgeInsets::All(20.0F))),
        CrossAlign(CrossAxisAlignment::Stretch),
        Background(colors.surface_container_high),
        CornerRadius(theme.shapes.large),
        Border{WithColorAlpha(colors.outline, dark ? 0.28F : 0.18F), 1.0F},
        Shadow{Color::Rgb(0, 0, 0, dark ? 0.42F : 0.20F), {0.0F, 6.0F}, 24.0F, 0.0F},
        ClipChildren());
}

[[huxerui::composable]]
export View DialogHeader(
    StringVariant title,
    std::function<void()> on_close = {},
    View extra_actions = {}) {
    const ThemeSpec& theme = UseTheme();
    return Row {
        Text(std::move(title))
            .Style({Font::System(17.5F).WithWeight(FontWeight::SemiBold), theme.colors.on_surface})
            .LineLimit(1)
            .With(Grow(1.0F)),
        extra_actions ? View(extra_actions) : View{},
        on_close
            ? View(IconButton(app::images::icon_close, app::strings::action_close)
                       .With(Tooltip(app::strings::action_close))
                       .OnClick(std::move(on_close)))
            : View{},
    }.With(
        Frame{.min_height = 36.0F},
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center));
}

[[huxerui::composable]]
export View ActionButton(
    StringVariant label,
    std::function<void()> on_click,
    ActionTone tone = ActionTone::Secondary,
    bool enabled = true) {
    const ThemeSpec& theme = UseTheme();
    const ColorScheme& colors = theme.colors;
    ButtonStyle style = UseEnvironment<ButtonStyle>();
    style.minimum_height = 34.0F;
    style.padding = EdgeInsets::Symmetric(14.0F, 7.0F);
    style.corner_radii = CornerRadii{theme.shapes.small};

    if (tone == ActionTone::Primary) {
        style.background = colors.primary;
        style.label_style = TextStyle{Font::System(13.5F).WithWeight(FontWeight::Medium), colors.on_primary};
        style.disabled_background = WithColorAlpha(colors.primary, theme.interactions.disabled_opacity);
        style.disabled_label = WithColorAlpha(colors.on_primary, theme.interactions.disabled_opacity);
    } else if (tone == ActionTone::Danger) {
        const Color on_err = theme.brightness == ThemeBrightness::Dark
            ? Color::Rgb(42, 8, 8)
            : Color::White();
        style.background = colors.error;
        style.label_style = TextStyle{Font::System(13.5F).WithWeight(FontWeight::Medium), on_err};
        style.disabled_background = WithColorAlpha(colors.error, theme.interactions.disabled_opacity);
        style.disabled_label = WithColorAlpha(on_err, theme.interactions.disabled_opacity);
    } else {
        style.background = Color::Transparent();
        style.label_style = TextStyle{Font::System(13.5F), colors.on_surface};
        style.disabled_background = Color::Transparent();
        style.disabled_label = WithColorAlpha(colors.on_surface, theme.interactions.disabled_opacity);
        style.indication = Indication{
            .hover = IndicationLayer{.fill = WithColorAlpha(colors.on_surface, 0.06F)},
            .press = IndicationLayer{.fill = WithColorAlpha(colors.on_surface, 0.12F)},
        };
    }

    const bool outlined = tone == ActionTone::Secondary;
    const Color outline = WithColorAlpha(colors.outline, enabled ? 0.42F : 0.20F);
    return ProvideEnvironment(
        style,
        Button(std::move(label))
            .OnClick(std::move(on_click))
            .With(
                Enabled(enabled),
                CornerRadius(theme.shapes.small),
                Border{outlined ? outline : Color::Transparent(), outlined ? 1.0F : 0.0F}));
}

[[huxerui::composable]]
export View DialogActionsBar(std::vector<View> actions) {
    return Flow(std::move(actions))
        .With(
            Spacing(8.0F),
            MainAlign(MainAxisAlignment::End),
            CrossAlign(CrossAxisAlignment::Center));
}

[[huxerui::composable]]
export View DialogScaffold(
    View header,
    View body,
    View actions = {},
    DialogSize size = DialogSize::Form,
    std::optional<float> fixed_height = std::nullopt) {
    const ThemeSpec& theme = UseTheme();
    const bool is_compact = UseViewportClass() == ViewportClass::Compact;
    float target_width = 480.0F;
    switch (size) {
        case DialogSize::Compact: target_width = 360.0F; break;
        case DialogSize::Form:    target_width = 500.0F; break;
        case DialogSize::Wide:    target_width = 580.0F; break;
        case DialogSize::Large:   target_width = 740.0F; break;
    }
    if (is_compact) {
        target_width = 340.0F;
    }

    Frame frame{.width = target_width, .max_height = is_compact ? 540.0F : 640.0F};
    if (fixed_height.has_value()) {
        frame.height = *fixed_height;
    }

    std::vector<View> parts;
    if (header) {
        parts.push_back(header);
    }
    if (body) {
        parts.push_back(body);
    }
    if (actions) {
        parts.push_back(Divider());
        parts.push_back(actions);
    }

    return DialogCard(
        Column(std::move(parts))
            .With(
                frame,
                Spacing(theme.spacing.small + 4.0F),
                CrossAlign(CrossAxisAlignment::Stretch)),
        EdgeInsets::All(is_compact ? 16.0F : 20.0F));
}

[[huxerui::composable]]
View ConfirmDialogContent(
    DialogContext ctx,
    StringVariant title,
    StringVariant message,
    StringVariant confirm_label,
    StringVariant cancel_label,
    std::function<void()> on_confirm,
    bool danger) {
    const ThemeSpec& theme = UseTheme();
    return DialogScaffold(
        DialogHeader(std::move(title), [ctx] { (void)ctx.Dismiss(); }),
        Text(std::move(message)).Style({Font::System(13.5F), theme.colors.on_surface_variant}),
        DialogActionsBar({
            ActionButton(std::move(cancel_label), [ctx] { (void)ctx.Dismiss(); }, ActionTone::Secondary),
            ActionButton(
                std::move(confirm_label),
                [ctx, on_confirm = std::move(on_confirm)] {
                    (void)ctx.Dismiss();
                    if (on_confirm) on_confirm();
                },
                danger ? ActionTone::Danger : ActionTone::Primary),
        }),
        DialogSize::Compact);
}

export void ShowConfirmDialog(
    const DialogHandle& dialogs,
    StringVariant title,
    StringVariant message,
    StringVariant confirm_label,
    StringVariant cancel_label,
    std::function<void()> on_confirm,
    bool danger = false) {
    dialogs.Show(
        [title = std::move(title),
         message = std::move(message),
         confirm_label = std::move(confirm_label),
         cancel_label = std::move(cancel_label),
         on_confirm = std::move(on_confirm),
         danger](DialogContext ctx) -> View {
            return ConfirmDialogContent(
                ctx, title, message, confirm_label, cancel_label, on_confirm, danger);
        },
        DialogOptions{.dismiss_on_outside_press = false});
}

[[huxerui::composable]]
export View ToolbarActionButton(
    ImageVariant icon,
    StringResource label,
    std::function<void()> on_click,
    bool active = false,
    bool enabled = true) {
    const ThemeSpec& theme = UseTheme();
    IconButtonStyle style = UseEnvironment<IconButtonStyle>();
    style.icon_size = 18.0F;
    style.minimum_interactive_size = 32.0F;
    style.state_layer_size = 28.0F;
    style.corner_radius = theme.shapes.small;
    style.foreground = active ? theme.colors.primary : theme.colors.on_surface_variant;
    style.disabled_foreground = WithColorAlpha(theme.colors.on_surface_variant, 0.36F);

    View btn = ProvideEnvironment(
        style,
        IconButton(std::move(icon), label)
            .With(Enabled(enabled), Tooltip(label))
            .OnClick(std::move(on_click)));

    if (!active) {
        return btn;
    }
    return Row {
        btn,
    }.With(
        CornerRadius(theme.shapes.small),
        Background(theme.colors.primary_container));
}

[[huxerui::composable]]
export View SettingRow(StringVariant label, View control) {
    const ThemeSpec& theme = UseTheme();
    const bool is_compact = UseViewportClass() == ViewportClass::Compact;
    if (is_compact) {
        return Column {
            Text(std::move(label))
                .Style({Font::System(13.5F).WithWeight(FontWeight::Medium), theme.colors.on_surface}),
            control,
        }.With(
            Padding(EdgeInsets::Symmetric(14.0F, 10.0F)),
            Spacing(8.0F),
            CrossAlign(CrossAxisAlignment::Stretch));
    }
    return Row {
        Text(std::move(label))
            .Style({Font::System(13.5F), theme.colors.on_surface})
            .With(Grow(1.0F)),
        control,
    }.With(
        Frame{.min_height = 46.0F},
        Padding(EdgeInsets::Symmetric(14.0F, 8.0F)),
        Spacing(12.0F),
        CrossAlign(CrossAxisAlignment::Center));
}

[[huxerui::composable]]
export View SettingSwitchRow(
    StringVariant label,
    bool checked,
    std::function<void(bool)> on_changed,
    bool enabled = true) {
    const ThemeSpec& theme = UseTheme();
    return Row {
        Text(std::move(label))
            .Style({Font::System(13.5F),
                    enabled ? theme.colors.on_surface
                            : WithColorAlpha(theme.colors.on_surface, theme.interactions.disabled_opacity)})
            .With(Grow(1.0F)),
        Switch(checked)
            .With(Enabled(enabled))
            .OnChanged(std::move(on_changed)),
    }.With(
        Frame{.min_height = 46.0F},
        Padding(EdgeInsets::Symmetric(14.0F, 6.0F)),
        Spacing(12.0F),
        CrossAlign(CrossAxisAlignment::Center));
}

[[huxerui::composable]]
export View SettingSectionGroup(StringVariant title, std::vector<View> rows) {
    const ThemeSpec& theme = UseTheme();
    std::vector<View> card_children;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (i > 0) {
            card_children.push_back(Divider());
        }
        card_children.push_back(std::move(rows[i]));
    }
    return Column {
        Text(std::move(title))
            .Style({Font::System(12.0F).WithWeight(FontWeight::SemiBold), theme.colors.on_surface_variant})
            .With(Padding(EdgeInsets{.left = 4.0F})),
        Column(std::move(card_children))
            .With(
                CornerRadius(theme.shapes.medium),
                Background(theme.colors.surface_container_low),
                Border{WithColorAlpha(theme.colors.outline, 0.14F), 1.0F},
                CrossAlign(CrossAxisAlignment::Stretch),
                ClipChildren()),
    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

} // namespace paniterm::ui
