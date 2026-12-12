export module paniterm.ui.kit;

import std;
import huxerui;
import app.resources;
import paniterm.ui.icons;
import paniterm.ui.palette;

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
    Ghost,
};

export enum class IconButtonSize {
    Compact,
    Toolbar,
    Field,
};

export struct GlyphSegmentItem {
    std::optional<IconGlyph> icon;
    StringVariant label;
};

export struct DropdownOption {
    std::optional<IconGlyph> icon;
    std::optional<Color> icon_color;
    std::string label;
    std::string key;
};

Color WithColorAlpha(Color c, float alpha) noexcept {
    c.alpha = alpha;
    return c;
}

// 用 VirtualList 替代 ScrollView，滚动偏移在布局阶段通过 node.offset 应用而不触发
// children_transform，从而规避 HuxerUI Linux 端 gtk_snapshot_transform_matrix 在 GTK4 Cairo 下涂洋红的缺陷
export View ScrollPane(View content, float estimated_extent = 480.0F) {
    auto shared = std::make_shared<View>(std::move(content));
    return VirtualList(std::size_t{1}, [shared](std::size_t) -> View {
        View item = *shared;
        return std::move(item).Key("scroll_body");
    })
        .EstimatedItemExtent(estimated_extent)
        .CacheExtent(10000.0F)
        .With(
            CrossAlign(CrossAxisAlignment::Stretch),
            ScrollBar{},
            ScrollPhysics{.overscroll_enabled = false});
}

// 水平方向无 children_transform 滚动容器，供标签栏等横向滚动区域使用
export View HorizontalScrollPane(View content, float estimated_extent = 480.0F) {
    auto shared = std::make_shared<View>(std::move(content));
    return VirtualList(std::size_t{1}, [shared](std::size_t) -> View {
        View item = *shared;
        return std::move(item).Key("hscroll_body");
    })
        .ScrollAxis(Axis::Horizontal)
        .EstimatedItemExtent(estimated_extent)
        .CacheExtent(10000.0F)
        .With(
            CrossAlign(CrossAxisAlignment::Center),
            ScrollBar{},
            ScrollPhysics{.overscroll_enabled = false});
}

// 统一的无外部 SVG 依赖图标按钮，覆盖紧凑行内、工具栏与表单附属三种规格
[[huxerui::composable]]
export View IconActionButton(
    IconGlyph glyph,
    StringResource label,
    std::function<void()> on_click,
    IconButtonSize size = IconButtonSize::Toolbar,
    bool active = false,
    bool enabled = true,
    bool danger = false) {
    const ThemeSpec& theme = UseTheme();
    const ColorScheme& colors = theme.colors;
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    const std::string label_str = UseString(label);

    float box_size = 30.0F;
    float icon_size = 15.5F;
    float radius = 6.0F;
    if (size == IconButtonSize::Compact) {
        box_size = 22.0F;
        icon_size = 12.5F;
        radius = 5.0F;
    } else if (size == IconButtonSize::Field) {
        box_size = 36.0F;
        icon_size = 15.5F;
        radius = theme.shapes.small;
    }

    Color fg = active ? colors.on_primary_container : colors.on_surface_variant;
    if (!enabled) {
        fg = WithColorAlpha(colors.on_surface_variant, 0.34F);
    }

    Color bg = Color::Transparent();
    Color border_col = Color::Transparent();
    if (active) {
        bg = colors.primary_container;
        border_col = WithColorAlpha(colors.primary, 0.38F);
    } else if (size == IconButtonSize::Field) {
        bg = colors.surface_container;
        border_col = pal.border_default;
    }

    const Color hover_fill = danger
        ? WithColorAlpha(colors.error, 0.16F)
        : (active ? WithColorAlpha(colors.primary, 0.14F) : WithColorAlpha(colors.on_surface, 0.08F));
    const Color press_fill = danger
        ? WithColorAlpha(colors.error, 0.24F)
        : WithColorAlpha(colors.on_surface, 0.14F);

    return Row {
        GlyphIcon(glyph, icon_size, fg),
    }.With(
        Frame{.width = box_size, .height = box_size},
        MainAlign(MainAxisAlignment::Center),
        CrossAlign(CrossAxisAlignment::Center),
        CornerRadius(radius),
        Background(bg),
        Border{border_col, border_col.alpha > 0.0F ? 1.0F : 0.0F},
        Indication{
            .geometry = IndicationGeometry{.clip_corner_radii = CornerRadii{radius}},
            .hover = IndicationLayer{
                .fill = hover_fill,
                .placement = IndicationPlacement::BehindContent,
                .enter = TweenSpec{.duration = 0.12, .easing = Easing::EaseOut},
                .exit = TweenSpec{.duration = 0.18, .easing = Easing::EaseOut},
            },
            .press = IndicationLayer{
                .fill = press_fill,
                .placement = IndicationPlacement::BehindContent,
                .enter = TweenSpec{.duration = 0.06, .easing = Easing::EaseOut},
                .exit = TweenSpec{.duration = 0.14, .easing = Easing::EaseOut},
            },
        },
        Enabled(enabled),
        Focusable(enabled),
        Tooltip(label),
        Semantics{.role = SemanticRole::Button, .label = label_str})
     .OnClick(std::move(on_click));
}

// 标题栏图文主动作按钮，使高频操作直接可辨识
[[huxerui::composable]]
export View ToolbarPillButton(
    IconGlyph glyph,
    StringResource label,
    std::function<void()> on_click,
    bool accent = false,
    bool active = false,
    bool enabled = true) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const ColorScheme& colors = theme.colors;
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    const std::string label_str = UseString(label);

    const bool highlighted = accent || active;
    Color fg = highlighted ? colors.on_primary_container : colors.on_surface;
    if (!enabled) {
        fg = WithColorAlpha(colors.on_surface_variant, 0.38F);
    }
    const Color bg = highlighted ? colors.primary_container : colors.surface_container_high;
    const Color border_col = highlighted ? WithColorAlpha(colors.primary, 0.40F) : pal.border_default;

    return Row {
        GlyphIcon(glyph, 14.0F, fg),
        Text(label).Style({fonts.Ui(12.5F).WithWeight(FontWeight::Medium), fg}),
    }.With(
        Frame{.min_height = 28.0F},
        Padding(EdgeInsets::Symmetric(10.0F, 4.0F)),
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center),
        CornerRadius(theme.shapes.small),
        Background(bg),
        Border{border_col, 1.0F},
        Indication{
            .geometry = IndicationGeometry{.clip_corner_radii = CornerRadii{theme.shapes.small}},
            .hover = IndicationLayer{
                .fill = highlighted ? WithColorAlpha(colors.primary, 0.14F) : WithColorAlpha(colors.on_surface, 0.07F),
                .placement = IndicationPlacement::BehindContent,
            },
            .press = IndicationLayer{
                .fill = WithColorAlpha(colors.on_surface, 0.14F),
                .placement = IndicationPlacement::BehindContent,
            },
        },
        Enabled(enabled),
        Focusable(enabled),
        Tooltip(label),
        Semantics{.role = SemanticRole::Button, .label = label_str})
     .OnClick(std::move(on_click));
}

[[huxerui::composable]]
export View ToolbarActionButton(
    IconGlyph glyph,
    StringResource label,
    std::function<void()> on_click,
    bool active = false,
    bool enabled = true) {
    return IconActionButton(glyph, label, std::move(on_click), IconButtonSize::Toolbar, active, enabled, false);
}

// 内嵌轨道分段选择器：底层 Canvas 驱动 200ms 缓出滑动胶囊高亮，切换平滑且规避 GTK4 矩阵回退
[[huxerui::composable]]
export View GlyphSegmentedBar(
    std::vector<GlyphSegmentItem> items,
    std::size_t selected_index,
    std::function<void(std::size_t)> on_changed) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const ColorScheme& colors = theme.colors;
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    const bool dark = theme.brightness == ThemeBrightness::Dark;
    const bool is_compact = UseViewportClass() == ViewportClass::Compact;
    const std::size_t count = items.size();
    const std::size_t clamped_idx = count == 0 ? 0U : std::min(selected_index, count - 1U);
    const State<float> anim_pos = UseState(static_cast<float>(clamped_idx));
    const TaskScope tasks = UseTaskScope();

    Lifecycle([anim_pos, tasks, target = static_cast<float>(clamped_idx)] {
        const float start = anim_pos.Get();
        if (std::abs(target - start) < 0.001F) {
            anim_pos = target;
            return std::function<void()>([] {});
        }
        auto alive = std::make_shared<std::atomic<bool>>(true);
        TaskHandle handle = tasks.Launch([alive, anim_pos, start, target]() -> Task<void> {
            constexpr double duration_ms = 200.0;
            const auto t0 = std::chrono::steady_clock::now();
            while (alive->load(std::memory_order_acquire)) {
                co_await Delay(std::chrono::milliseconds(16));
                if (!alive->load(std::memory_order_acquire)) co_return;
                const double elapsed = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - t0).count();
                const float u = static_cast<float>(std::clamp(elapsed / duration_ms, 0.0, 1.0));
                const float inv = 1.0F - u;
                const float eased = 1.0F - inv * inv * inv;
                anim_pos = start + (target - start) * eased;
                if (u >= 1.0F) break;
            }
        });
        return std::function<void()>([alive, handle]() mutable {
            alive->store(false, std::memory_order_release);
            handle.Cancel();
        });
    }, clamped_idx);

    std::vector<View> cells;
    cells.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const bool selected = i == clamped_idx;
        const Color fg = selected ? colors.on_primary_container : colors.on_surface_variant;
        const std::string label_str = UseString(items[i].label);

        std::vector<View> inner;
        if (items[i].icon.has_value()) {
            inner.push_back(GlyphIcon(*items[i].icon, 13.5F, fg));
        }
        inner.push_back(
            Text(std::move(items[i].label))
                .Style({fonts.Ui(is_compact ? 11.5F : 12.5F)
                            .WithWeight(selected ? FontWeight::SemiBold : FontWeight::Regular),
                        fg})
                .LineLimit(1));

        cells.push_back(
            Row(std::move(inner))
                .With(
                    Grow(1.0F),
                    Frame{.min_height = 28.0F},
                    Padding(is_compact ? EdgeInsets::Symmetric(4.0F, 4.0F) : EdgeInsets::Symmetric(8.0F, 4.0F)),
                    Spacing(is_compact ? 4.0F : 6.0F),
                    MainAlign(MainAxisAlignment::Center),
                    CrossAlign(CrossAxisAlignment::Center),
                    CornerRadius(6.0F),
                    Background(Color::Transparent()),
                    Indication{
                        .geometry = IndicationGeometry{.clip_corner_radii = CornerRadii{6.0F}},
                        .hover = IndicationLayer{
                            .fill = selected ? Color::Transparent() : WithColorAlpha(colors.on_surface, 0.06F),
                            .placement = IndicationPlacement::BehindContent,
                            .enter = TweenSpec{.duration = 0.12, .easing = Easing::EaseOut},
                            .exit = TweenSpec{.duration = 0.18, .easing = Easing::EaseOut},
                        },
                        .press = IndicationLayer{
                            .fill = WithColorAlpha(colors.on_surface, 0.12F),
                            .placement = IndicationPlacement::BehindContent,
                            .enter = TweenSpec{.duration = 0.06, .easing = Easing::EaseOut},
                            .exit = TweenSpec{.duration = 0.14, .easing = Easing::EaseOut},
                        },
                    },
                    Focusable(true),
                    Semantics{.role = SemanticRole::Button, .label = label_str, .selected = selected})
                .OnClick([on_changed, i] {
                    if (on_changed) on_changed(i);
                })
                .Key(static_cast<int>(i)));
    }

    const float pos_val = anim_pos.Get();
    const Color pill_bg = colors.primary_container;
    const Color pill_border = WithColorAlpha(colors.primary, dark ? 0.50F : 0.38F);

    return Stack {
        Canvas([pos_val, count, pill_bg, pill_border](PaintContext& ctx, Size size) {
            if (count == 0 || size.width <= 0.0F || size.height <= 0.0F) return;
            constexpr float gap = 3.0F;
            const float slot_w =
                (size.width - gap * static_cast<float>(count - 1U)) / static_cast<float>(count);
            if (slot_w <= 1.0F) return;
            const float pos = std::clamp(pos_val, 0.0F, static_cast<float>(count - 1U));
            const Rect pill{pos * (slot_w + gap), 0.0F, slot_w, size.height};
            ctx.DrawRect(pill, pill_bg, CornerRadii{6.0F});
            ctx.DrawBorder(pill, pill_border, StrokeStyle{.width = 1.0F}, CornerRadii{6.0F});
        }),
        Row(std::move(cells)).With(Spacing(3.0F), CrossAlign(CrossAxisAlignment::Center)),
    }.With(
        Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch),
        Padding(EdgeInsets::All(3.0F)),
        CornerRadius(theme.shapes.small + 1.0F),
        Background(pal.input_bg),
        Border{pal.border_default, 1.0F});
}

// 自定义下拉选择器，以 Popup + Canvas 箭头替代 HuxerUI Select 内置矢量箭头，避免 GTK4 Cairo 粉色回退
[[huxerui::composable]]
export View DropdownSelect(
    std::vector<DropdownOption> options,
    std::size_t selected_index,
    std::function<void(std::size_t)> on_changed,
    std::optional<StringResource> accessible_label = std::nullopt,
    float popup_min_width = 220.0F) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const ColorScheme& colors = theme.colors;
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    const bool dark = theme.brightness == ThemeBrightness::Dark;
    const PopupHandle popup = UsePopup();
    const ViewHandle anchor = UseViewHandle();

    const std::size_t safe_idx =
        options.empty() ? 0U : std::min(selected_index, options.size() - 1U);
    const std::string current_label = options.empty() ? std::string{} : options[safe_idx].label;
    const std::string semantics_label = accessible_label.has_value() ? UseString(*accessible_label) : current_label;

    std::vector<View> trigger_children;
    if (!options.empty() && options[safe_idx].icon.has_value()) {
        const Color icon_col = options[safe_idx].icon_color.value_or(colors.primary);
        trigger_children.push_back(GlyphIcon(*options[safe_idx].icon, 15.0F, icon_col));
    }
    trigger_children.push_back(
        Text(current_label)
            .Style({fonts.Ui(13.0F).WithWeight(FontWeight::Medium), colors.on_surface})
            .LineLimit(1)
            .With(Grow(1.0F)));
    trigger_children.push_back(GlyphIcon(IconGlyph::ChevronDown, 14.0F, colors.on_surface_variant));

    return Row(std::move(trigger_children))
        .With(
            anchor,
            Frame{.min_height = 36.0F},
            Padding(EdgeInsets::Symmetric(11.0F, 7.0F)),
            Spacing(8.0F),
            CrossAlign(CrossAxisAlignment::Center),
            CornerRadius(theme.shapes.small),
            Background(pal.input_bg),
            Border{pal.border_default, 1.0F},
            Indication{
                .geometry = IndicationGeometry{.clip_corner_radii = CornerRadii{theme.shapes.small}},
                .hover = IndicationLayer{
                    .fill = WithColorAlpha(colors.on_surface, 0.05F),
                    .placement = IndicationPlacement::BehindContent,
                },
                .press = IndicationLayer{
                    .fill = WithColorAlpha(colors.on_surface, 0.10F),
                    .placement = IndicationPlacement::BehindContent,
                },
            },
            Focusable(true),
            Semantics{.role = SemanticRole::Button, .label = semantics_label})
        .OnClick([popup, anchor, options = std::move(options), safe_idx, on_changed,
                  colors, pal, dark, popup_min_width, radius = theme.shapes.medium, fonts]() {
            if (options.empty()) return;
            popup.Show(
                anchor,
                [options, safe_idx, on_changed, colors, pal, dark, popup_min_width, radius, fonts](
                    PopupContext ctx) -> View {
                    std::vector<View> rows;
                    rows.reserve(options.size());
                    for (std::size_t i = 0; i < options.size(); ++i) {
                        const bool is_sel = i == safe_idx;
                        const Color fg = is_sel ? colors.on_primary_container : colors.on_surface;
                        std::vector<View> row_items;
                        if (options[i].icon.has_value()) {
                            const Color ic = is_sel
                                ? colors.on_primary_container
                                : options[i].icon_color.value_or(colors.on_surface_variant);
                            row_items.push_back(GlyphIcon(*options[i].icon, 14.5F, ic));
                        }
                        row_items.push_back(
                            Text(options[i].label)
                                .Style({fonts.Ui(13.0F).WithWeight(is_sel ? FontWeight::Medium : FontWeight::Regular), fg})
                                .LineLimit(1)
                                .With(Grow(1.0F)));
                        if (is_sel) {
                            row_items.push_back(GlyphIcon(IconGlyph::Check, 13.5F, colors.primary));
                        }
                        rows.push_back(
                            Row(std::move(row_items))
                                .With(
                                    Frame{.min_height = 34.0F},
                                    Padding(EdgeInsets::Symmetric(11.0F, 6.0F)),
                                    Spacing(8.0F),
                                    CrossAlign(CrossAxisAlignment::Center),
                                    CornerRadius(8.0F),
                                    Background(is_sel ? colors.primary_container : Color::Transparent()),
                                    Indication{
                                        .geometry = IndicationGeometry{.clip_corner_radii = CornerRadii{8.0F}},
                                        .hover = IndicationLayer{
                                            .fill = is_sel ? Color::Transparent() : WithColorAlpha(colors.primary, dark ? 0.16F : 0.10F),
                                            .border = is_sel ? std::optional<Border>{} : std::optional<Border>{Border{WithColorAlpha(colors.primary, dark ? 0.30F : 0.22F), 1.0F}},
                                            .corner_radii = CornerRadii{8.0F},
                                            .placement = IndicationPlacement::BehindContent,
                                            .enter = TweenSpec{.duration = 0.12, .easing = Easing::EaseOut},
                                            .exit = TweenSpec{.duration = 0.18, .easing = Easing::EaseOut},
                                        },
                                        .press = IndicationLayer{
                                            .fill = WithColorAlpha(colors.primary, dark ? 0.26F : 0.16F),
                                            .corner_radii = CornerRadii{8.0F},
                                            .placement = IndicationPlacement::BehindContent,
                                            .enter = TweenSpec{.duration = 0.06, .easing = Easing::EaseOut},
                                            .exit = TweenSpec{.duration = 0.14, .easing = Easing::EaseOut},
                                        },
                                    },
                                    Semantics{.role = SemanticRole::Button, .label = options[i].label, .selected = is_sel})
                                .OnClick([ctx, on_changed, i] {
                                    (void)ctx.Dismiss();
                                    if (on_changed) on_changed(i);
                                })
                                .Key(options[i].key.empty() ? std::to_string(i) : options[i].key));
                    }
                    return Column {
                        ScrollPane(
                            Column(std::move(rows))
                                .With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)),
                            240.0F)
                            .With(Frame{.max_height = 280.0F}),
                    }.With(
                        Frame{.min_width = popup_min_width, .max_width = 420.0F},
                        Padding(EdgeInsets::All(5.0F)),
                        CrossAlign(CrossAxisAlignment::Stretch),
                        CornerRadius(radius),
                        Background(dark ? colors.surface_container_high : Color::White()),
                        Border{pal.border_default, 1.0F},
                        Shadow{Color::Rgb(0, 0, 0, dark ? 0.50F : 0.16F), {0.0F, 6.0F}, 22.0F, 0.0F},
                        ClipChildren());
                },
                PopupOptions{
                    .placement = AnchorPlacement{AnchorSide::Below, AnchorAlignment::Start},
                    .gap = 4.0F,
                    .dismiss_on_outside_press = true,
                    .dismiss_on_cancel = true,
                });
        });
}

[[huxerui::composable]]
export View FormFieldLabel(StringVariant label) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    return Text(std::move(label))
        .Style({fonts.Ui(11.5F).WithWeight(FontWeight::Medium), theme.colors.on_surface_variant})
        .With(Padding(EdgeInsets{.left = 2.0F}));
}

[[huxerui::composable]]
export View FormSectionHeader(StringVariant title) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    return Text(std::move(title))
        .Style({fonts.Ui(11.5F).WithWeight(FontWeight::SemiBold), theme.colors.on_surface_variant})
        .With(Padding(EdgeInsets{.top = 6.0F, .bottom = 1.0F, .left = 2.0F}));
}

[[huxerui::composable]]
export View ProtocolBadge(std::string text, Color fg, Color bg) {
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    return Row {
        Text(std::move(text))
            .Style({fonts.Mono(10.0F).WithWeight(FontWeight::SemiBold), fg})
            .LineLimit(1),
    }.With(
        Padding(EdgeInsets::Symmetric(6.0F, 2.0F)),
        CornerRadius(4.5F),
        Background(bg));
}

[[huxerui::composable]]
export View DialogCard(View content, std::optional<EdgeInsets> padding = std::nullopt) {
    const ThemeSpec& theme = UseTheme();
    const ColorScheme& colors = theme.colors;
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    const bool dark = theme.brightness == ThemeBrightness::Dark;
    View body = content;
    return Column {
        body,
    }.With(
        Padding(padding.value_or(EdgeInsets::All(20.0F))),
        CrossAlign(CrossAxisAlignment::Stretch),
        Background(colors.surface_container_high),
        CornerRadius(theme.shapes.large),
        Border{pal.border_default, 1.0F},
        Shadow{Color::Rgb(0, 0, 0, dark ? 0.56F : 0.20F), {0.0F, 10.0F}, 32.0F, 0.0F},
        ClipChildren());
}

[[huxerui::composable]]
export View DialogHeader(
    StringVariant title,
    std::function<void()> on_close = {},
    View extra_actions = {},
    std::optional<IconGlyph> leading_icon = std::nullopt) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const ColorScheme& colors = theme.colors;
    std::vector<View> row;
    if (leading_icon.has_value()) {
        row.push_back(
            Row {
                GlyphIcon(*leading_icon, 15.0F, colors.primary),
            }.With(
                Frame{.width = 28.0F, .height = 28.0F},
                MainAlign(MainAxisAlignment::Center),
                CrossAlign(CrossAxisAlignment::Center),
                CornerRadius(7.0F),
                Background(colors.primary_container)));
    }
    row.push_back(
        Text(std::move(title))
            .Style({fonts.Ui(16.0F).WithWeight(FontWeight::SemiBold), colors.on_surface})
            .LineLimit(1)
            .With(Grow(1.0F)));
    if (extra_actions) {
        row.push_back(std::move(extra_actions));
    }
    if (on_close) {
        row.push_back(
            IconActionButton(IconGlyph::Close, app::strings::action_close, std::move(on_close), IconButtonSize::Toolbar));
    }
    return Row(std::move(row)).With(
        Frame{.min_height = 32.0F},
        Spacing(10.0F),
        CrossAlign(CrossAxisAlignment::Center));
}

[[huxerui::composable]]
export View ActionButton(
    StringVariant label,
    std::function<void()> on_click,
    ActionTone tone = ActionTone::Secondary,
    bool enabled = true) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const ColorScheme& colors = theme.colors;
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    const bool dark = theme.brightness == ThemeBrightness::Dark;
    ButtonStyle style = UseEnvironment<ButtonStyle>();
    style.minimum_height = 34.0F;
    style.padding = EdgeInsets::Symmetric(14.0F, 7.0F);
    style.corner_radii = CornerRadii{theme.shapes.small};

    Color border_col = Color::Transparent();
    if (tone == ActionTone::Primary) {
        style.background = colors.primary;
        style.label_style = TextStyle{fonts.Ui(13.0F).WithWeight(FontWeight::SemiBold), colors.on_primary};
        style.disabled_background = WithColorAlpha(colors.primary, 0.36F);
        style.disabled_label = WithColorAlpha(colors.on_primary, 0.50F);
        style.indication = Indication{
            .geometry = IndicationGeometry{.clip_corner_radii = CornerRadii{theme.shapes.small}},
            .hover = IndicationLayer{.fill = WithColorAlpha(Color::White(), dark ? 0.14F : 0.12F)},
            .press = IndicationLayer{.fill = WithColorAlpha(Color::Black(), 0.14F)},
        };
    } else if (tone == ActionTone::Danger) {
        const Color on_err = dark ? Color::Rgb(34, 8, 10) : Color::White();
        style.background = colors.error;
        style.label_style = TextStyle{fonts.Ui(13.0F).WithWeight(FontWeight::SemiBold), on_err};
        style.disabled_background = WithColorAlpha(colors.error, 0.36F);
        style.disabled_label = WithColorAlpha(on_err, 0.50F);
    } else if (tone == ActionTone::Ghost) {
        style.background = Color::Transparent();
        style.label_style = TextStyle{fonts.Ui(13.0F).WithWeight(FontWeight::Medium), colors.on_surface_variant};
        style.disabled_background = Color::Transparent();
        style.disabled_label = WithColorAlpha(colors.on_surface_variant, 0.38F);
        style.indication = Indication{
            .geometry = IndicationGeometry{.clip_corner_radii = CornerRadii{theme.shapes.small}},
            .hover = IndicationLayer{.fill = WithColorAlpha(colors.on_surface, 0.07F)},
            .press = IndicationLayer{.fill = WithColorAlpha(colors.on_surface, 0.13F)},
        };
    } else {
        style.background = dark ? colors.surface_container : colors.surface_container_low;
        style.label_style = TextStyle{fonts.Ui(13.0F).WithWeight(FontWeight::Medium), colors.on_surface};
        style.disabled_background = WithColorAlpha(colors.on_surface, 0.04F);
        style.disabled_label = WithColorAlpha(colors.on_surface, 0.36F);
        style.indication = Indication{
            .geometry = IndicationGeometry{.clip_corner_radii = CornerRadii{theme.shapes.small}},
            .hover = IndicationLayer{.fill = WithColorAlpha(colors.on_surface, 0.07F)},
            .press = IndicationLayer{.fill = WithColorAlpha(colors.on_surface, 0.13F)},
        };
        border_col = enabled ? pal.border_default : pal.border_subtle;
    }

    return ProvideEnvironment(
        style,
        Button(std::move(label))
            .OnClick(std::move(on_click))
            .With(
                Enabled(enabled),
                CornerRadius(theme.shapes.small),
                Border{border_col, border_col.alpha > 0.0F ? 1.0F : 0.0F}));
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
    const ViewportClass viewport = UseViewportClass();
    const bool is_compact = viewport == ViewportClass::Compact;
    float target_width = 500.0F;
    if (is_compact) {
        switch (size) {
            case DialogSize::Compact: target_width = 360.0F; break;
            case DialogSize::Form:    target_width = 400.0F; break;
            case DialogSize::Wide:    target_width = 460.0F; break;
            case DialogSize::Large:   target_width = 480.0F; break;
        }
    } else if (viewport == ViewportClass::Medium) {
        switch (size) {
            case DialogSize::Compact: target_width = 380.0F; break;
            case DialogSize::Form:    target_width = 480.0F; break;
            case DialogSize::Wide:    target_width = 520.0F; break;
            case DialogSize::Large:   target_width = 620.0F; break;
        }
    } else {
        switch (size) {
            case DialogSize::Compact: target_width = 380.0F; break;
            case DialogSize::Form:    target_width = 520.0F; break;
            case DialogSize::Wide:    target_width = 580.0F; break;
            case DialogSize::Large:   target_width = 760.0F; break;
        }
    }

    Frame frame{.width = target_width, .max_height = is_compact ? 540.0F : 660.0F};
    if (fixed_height.has_value()) {
        frame.height = *fixed_height;
    }

    std::vector<View> parts;
    if (header) {
        parts.push_back(header);
        parts.push_back(Divider());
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
                Spacing(12.0F),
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
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    return DialogScaffold(
        DialogHeader(
            std::move(title),
            [ctx] { (void)ctx.Dismiss(); },
            {},
            danger ? std::optional<IconGlyph>{IconGlyph::Shield} : std::nullopt),
        Text(std::move(message)).Style({fonts.Ui(13.0F), theme.colors.on_surface_variant}),
        DialogActionsBar({
            ActionButton(std::move(cancel_label), [ctx] { (void)ctx.Dismiss(); }, ActionTone::Ghost),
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
export View SettingRow(StringVariant label, View control) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const bool is_compact = UseViewportClass() == ViewportClass::Compact;
    if (is_compact) {
        return Column {
            Text(std::move(label))
                .Style({fonts.Ui(13.0F).WithWeight(FontWeight::Medium), theme.colors.on_surface}),
            control,
        }.With(
            Padding(EdgeInsets::Symmetric(14.0F, 10.0F)),
            Spacing(8.0F),
            CrossAlign(CrossAxisAlignment::Stretch));
    }
    return Row {
        Text(std::move(label))
            .Style({fonts.Ui(13.0F), theme.colors.on_surface})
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
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    return Row {
        Text(std::move(label))
            .Style({fonts.Ui(13.0F),
                    enabled ? theme.colors.on_surface
                            : WithColorAlpha(theme.colors.on_surface, 0.38F)})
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
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    std::vector<View> card_children;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (i > 0) {
            card_children.push_back(Divider());
        }
        card_children.push_back(std::move(rows[i]));
    }
    return Column {
        Text(std::move(title))
            .Style({fonts.Ui(11.5F).WithWeight(FontWeight::SemiBold), theme.colors.on_surface_variant})
            .With(Padding(EdgeInsets{.left = 4.0F})),
        Column(std::move(card_children))
            .With(
                CornerRadius(theme.shapes.medium),
                Background(theme.colors.surface_container),
                Border{pal.border_subtle, 1.0F},
                CrossAlign(CrossAxisAlignment::Stretch),
                ClipChildren()),
    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

// 渲染官方发行版栅格图标，未识别具体发行版时统一回退到官方 Linux 企鹅图标
export View OsLogoIcon(std::string_view os_kind, float size = 18.0F) {
    ImageResource res = app::images::os_linux;
    if (os_kind == "debian") res = app::images::os_debian;
    else if (os_kind == "ubuntu") res = app::images::os_ubuntu;
    else if (os_kind == "centos") res = app::images::os_centos;
    else if (os_kind == "rocky") res = app::images::os_rocky;
    else if (os_kind == "alpine") res = app::images::os_alpine;
    else if (os_kind == "arch") res = app::images::os_arch;
    return Image(res)
        .Fit(ImageFit::Contain)
        .With(Frame{.width = size, .height = size});
}

// 解析卡片左下角与列表操作系统列的纯文字系统名称，不附带额外图标
export std::string OsDisplayLabel(std::string_view os_kind, std::string_view os_label) {
    if (!os_label.empty()) return std::string(os_label);
    if (os_kind == "debian") return "Debian";
    if (os_kind == "ubuntu") return "Ubuntu";
    if (os_kind == "centos") return "CentOS";
    if (os_kind == "rocky") return "Rocky Linux";
    if (os_kind == "alpine") return "Alpine Linux";
    if (os_kind == "arch") return "Arch Linux";
    return "Linux";
}

// 渲染实时延迟状态圆点与毫秒读数：绿色(<80ms)、琥珀(80-200ms)、红色(>200ms 或超时)
[[huxerui::composable]]
export View LatencyBadge(std::optional<int> rtt_ms, bool probing = false) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const ColorScheme& colors = theme.colors;
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);

    if (probing && !rtt_ms.has_value()) {
        return Row {
            StatusDot(pal.text_muted, 6.0F),
            Text(app::strings::latency_probing)
                .Style({fonts.Mono(11.5F), pal.text_muted})
                .LineLimit(1),
        }.With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Center));
    }
    if (!rtt_ms.has_value()) {
        return Text("—")
            .Style({fonts.Mono(11.5F), pal.text_muted})
            .LineLimit(1);
    }
    const int ms = *rtt_ms;
    if (ms < 0) {
        return Row {
            StatusDot(colors.error, 6.0F),
            Text(app::strings::latency_timeout)
                .Style({fonts.Ui(11.5F).WithWeight(FontWeight::Medium), colors.error})
                .LineLimit(1),
        }.With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Center));
    }
    const Color col = ms < 80 ? pal.success : (ms <= 200 ? pal.warning : colors.error);
    return Row {
        StatusDot(col, 6.0F),
        Text(std::to_string(ms) + " ms")
            .Style({fonts.Mono(11.5F).WithWeight(FontWeight::Medium), col})
            .LineLimit(1),
    }.With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Center));
}

// 紧凑型文字/图文按钮，供列表操作列与会话子工具栏保持 26px 对齐高度
[[huxerui::composable]]
export View CompactToolButton(
    StringVariant label,
    std::function<void()> on_click,
    std::optional<IconGlyph> glyph = std::nullopt,
    bool active = false,
    bool enabled = true) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const ColorScheme& colors = theme.colors;
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    const std::string label_str = UseString(label);

    Color fg = active ? pal.accent_text : colors.on_surface_variant;
    if (!enabled) fg = WithColorAlpha(colors.on_surface_variant, 0.36F);
    const Color bg = active ? pal.accent_soft : Color::Transparent();
    const Color border_col = active ? pal.accent_border : pal.border_default;

    std::vector<View> items;
    if (glyph.has_value()) {
        items.push_back(GlyphIcon(*glyph, 13.0F, fg));
    }
    items.push_back(
        Text(std::move(label))
            .Style({fonts.Ui(11.5F).WithWeight(FontWeight::Medium), fg})
            .LineLimit(1));

    // 不可设置 MainAlign(Center)：HuxerUI 中非 Start 主轴对齐的 Row 会占满父容器剩余宽度，导致工具栏按钮被拉满并挤掉同排控件
    return Row(std::move(items))
        .With(
            Frame{.height = 26.0F},
            Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
            Spacing(5.0F),
            CrossAlign(CrossAxisAlignment::Center),
            CornerRadius(6.0F),
            Background(bg),
            Border{border_col, 1.0F},
            Indication{
                .geometry = IndicationGeometry{.clip_corner_radii = CornerRadii{6.0F}},
                .hover = IndicationLayer{
                    .fill = active ? WithColorAlpha(colors.primary, 0.14F) : WithColorAlpha(colors.on_surface, 0.06F),
                    .placement = IndicationPlacement::BehindContent,
                },
                .press = IndicationLayer{
                    .fill = WithColorAlpha(colors.on_surface, 0.12F),
                    .placement = IndicationPlacement::BehindContent,
                },
            },
            Enabled(enabled),
            Focusable(enabled),
            Semantics{.role = SemanticRole::Button, .label = label_str, .selected = active})
        .OnClick(std::move(on_click));
}

} // namespace paniterm::ui
