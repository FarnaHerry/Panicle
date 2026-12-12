export module paniterm.ui.local_launch;

import std;
import mcpplibs.os;
import huxerui;
import DeviceIO;
import app.resources;
import paniterm.log;
import paniterm.transport;
import paniterm.ui.icons;
import paniterm.ui.kit;
import paniterm.ui.palette;

using namespace huxerui;
namespace pt = paniterm::transport;
namespace plog = paniterm::log;

namespace paniterm::ui {

namespace {

Color LocalLaunchAlpha(Color c, float alpha) noexcept {
    c.alpha = alpha;
    return c;
}

struct SerialDialogDraft {
    TextEditingValue port_name;
    std::uint32_t baud_rate = 115200;
    std::uint8_t data_bits = 8;
    pt::SerialStopBits stop_bits = pt::SerialStopBits::One;
    pt::SerialParity parity = pt::SerialParity::None;
    bool local_echo = false;
    bool crlf = false;
    bool invalid = false;
};

struct ContainerDialogDraft {
    pt::ContainerRuntime runtime = pt::ContainerRuntime::Docker;
    TextEditingValue container_name;
    TextEditingValue shell = TextEditingValue::FromText("/bin/sh");
    bool invalid = false;
};

struct WslDialogDraft {
    TextEditingValue distro;
    TextEditingValue login_account;
    bool invalid = false;
};

[[huxerui::composable]]
View PopupMenuRow(
    IconGlyph icon,
    std::string title,
    std::function<void()> on_click,
    std::optional<std::string> trailing_badge = std::nullopt,
    bool mono = false,
    std::optional<Color> icon_color = std::nullopt) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const ColorScheme& colors = theme.colors;
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    const Color ic = icon_color.value_or(colors.on_surface_variant);

    std::vector<View> items;
    items.push_back(GlyphIcon(icon, 14.5F, ic));
    items.push_back(
        Text(title)
            .Style({mono ? fonts.Mono(12.5F) : fonts.Ui(12.5F).WithWeight(FontWeight::Medium),
                    colors.on_surface})
            .LineLimit(1)
            .With(Grow(1.0F)));
    if (trailing_badge.has_value() && !trailing_badge->empty()) {
        items.push_back(ProtocolBadge(*trailing_badge, pal.accent_text, pal.accent_soft));
    }

    const bool dark = theme.brightness == ThemeBrightness::Dark;
    return Row(std::move(items))
        .With(
            Frame{.min_height = 34.0F},
            Padding(EdgeInsets::Symmetric(11.0F, 6.0F)),
            Spacing(8.0F),
            CrossAlign(CrossAxisAlignment::Center),
            CornerRadius(8.0F),
            Indication{
                .geometry = IndicationGeometry{.clip_corner_radii = CornerRadii{8.0F}},
                .hover = IndicationLayer{
                    .fill = LocalLaunchAlpha(colors.primary, dark ? 0.18F : 0.11F),
                    .border = Border{LocalLaunchAlpha(colors.primary, dark ? 0.34F : 0.24F), 1.0F},
                    .corner_radii = CornerRadii{8.0F},
                    .placement = IndicationPlacement::BehindContent,
                    .enter = TweenSpec{.duration = 0.12, .easing = Easing::EaseOut},
                    .exit = TweenSpec{.duration = 0.18, .easing = Easing::EaseOut},
                },
                .press = IndicationLayer{
                    .fill = LocalLaunchAlpha(colors.primary, dark ? 0.28F : 0.18F),
                    .border = Border{LocalLaunchAlpha(colors.primary, dark ? 0.48F : 0.34F), 1.0F},
                    .corner_radii = CornerRadii{8.0F},
                    .placement = IndicationPlacement::BehindContent,
                    .enter = TweenSpec{.duration = 0.06, .easing = Easing::EaseOut},
                    .exit = TweenSpec{.duration = 0.14, .easing = Easing::EaseOut},
                },
            },
            Focusable(true),
            Semantics{.role = SemanticRole::Button, .label = std::move(title)})
        .OnClick(std::move(on_click));
}

[[huxerui::composable]]
View LocalTerminalPopupContent(
    PopupContext ctx,
    std::vector<pt::LocalShellInfo> shells,
    std::function<void(std::string)> on_open_shell,
    std::function<void()> on_open_container,
    std::function<void()> on_open_serial,
    std::function<void()> on_open_wsl,
    std::function<void()> on_open_other_protocol) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const ColorScheme& colors = theme.colors;
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    const bool dark = theme.brightness == ThemeBrightness::Dark;
    const std::string default_tag = UseString(app::strings::local_menu_default);
    const std::string container_label = UseString(app::strings::local_menu_container);
    const std::string serial_label = UseString(app::strings::local_menu_serial);
    const std::string wsl_label = UseString(app::strings::local_menu_wsl);
    const std::string other_label = UseString(app::strings::local_menu_other_proto);

    std::vector<View> rows;
    rows.push_back(
        Text(app::strings::local_menu_header)
            .Style({fonts.Ui(11.5F).WithWeight(FontWeight::Medium), pal.text_muted})
            .With(Padding(EdgeInsets::Symmetric(10.0F, 6.0F))));
    rows.push_back(Divider());

    if (shells.empty()) {
        rows.push_back(PopupMenuRow(
            IconGlyph::Terminal,
            UseString(app::strings::action_local_shell),
            [ctx, on_open_shell] {
                (void)ctx.Dismiss();
                if (on_open_shell) on_open_shell({});
            },
            std::nullopt,
            false,
            colors.primary));
    } else {
        for (const auto& shell : shells) {
            const std::string display = mcpplibs::os::is_windows ? shell.name : shell.path;
            rows.push_back(
                PopupMenuRow(
                    IconGlyph::Terminal,
                    display,
                    [ctx, on_open_shell, p = shell.path] {
                        (void)ctx.Dismiss();
                        if (on_open_shell) on_open_shell(p);
                    },
                    shell.is_default ? std::optional<std::string>(default_tag) : std::nullopt,
                    !mcpplibs::os::is_windows,
                    shell.is_default ? std::optional<Color>(colors.primary) : std::nullopt)
                    .Key("shell:" + shell.path));
        }
    }

    rows.push_back(Divider());
    rows.push_back(
        PopupMenuRow(
            IconGlyph::Container,
            container_label,
            [ctx, on_open_container] {
                (void)ctx.Dismiss();
                if (on_open_container) on_open_container();
            },
            std::nullopt,
            false,
            pal.accent_cyan)
            .Key("local_container"));
    rows.push_back(
        PopupMenuRow(
            IconGlyph::Serial,
            serial_label,
            [ctx, on_open_serial] {
                (void)ctx.Dismiss();
                if (on_open_serial) on_open_serial();
            },
            std::nullopt,
            false,
            pal.warning)
            .Key("local_serial"));
    if constexpr (mcpplibs::os::is_windows) {
        if (on_open_wsl) {
            rows.push_back(
                PopupMenuRow(
                    IconGlyph::Terminal,
                    wsl_label,
                    [ctx, on_open_wsl] {
                        (void)ctx.Dismiss();
                        on_open_wsl();
                    },
                    std::nullopt,
                    false,
                    pal.success)
                    .Key("local_wsl"));
        }
    }
    if (on_open_other_protocol) {
        rows.push_back(Divider());
        rows.push_back(
            PopupMenuRow(
                IconGlyph::Network,
                other_label,
                [ctx, on_open_other_protocol] {
                    (void)ctx.Dismiss();
                    on_open_other_protocol();
                })
                .Key("local_other"));
    }

    return Column(std::move(rows)).With(
        Frame{.min_width = 236.0F, .max_width = 300.0F},
        Padding(EdgeInsets::All(5.0F)),
        Spacing(2.0F),
        CrossAlign(CrossAxisAlignment::Stretch),
        CornerRadius(theme.shapes.medium),
        Background(dark ? colors.surface_container_high : Color::White()),
        Border{pal.border_default, 1.0F},
        Shadow{Color::Rgb(0, 0, 0, dark ? 0.52F : 0.16F), {0.0F, 8.0F}, 24.0F, 0.0F},
        ClipChildren());
}

[[huxerui::composable]]
View SerialTerminalDialogContent(
    DialogContext ctx,
    std::function<void(pt::SerialConfig)> on_connect) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const ColorScheme& colors = theme.colors;
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    const TaskScope tasks = UseTaskScope();
    const auto serial_svc = UseService<huxerui::deviceio::Serial>();

    const State<SerialDialogDraft> draft_state = UseState(SerialDialogDraft{});
    const State<std::vector<pt::SerialPortInfo>> ports = UseState(std::vector<pt::SerialPortInfo>{});
    const State<bool> scanning = UseState(true);

    auto refresh_ports = [tasks, serial_svc, ports, scanning, draft_state] {
        scanning = true;
        tasks.Launch([serial_svc, ports, scanning, draft_state]() -> Task<void> {
            auto res = co_await pt::DiscoverSerialPortsAsync(serial_svc);
            scanning = false;
            if (res.Succeeded()) {
                auto found = std::move(res).Value();
                if (!found.empty() && draft_state.Get().port_name.text.empty()) {
                    const std::string first_path = found.front().path;
                    draft_state.Update([first_path](SerialDialogDraft& d) {
                        if (d.port_name.text.empty()) {
                            d.port_name = TextEditingValue::FromText(first_path);
                        }
                    });
                }
                ports = std::move(found);
            } else {
                plog::LogWarn("transport", "Serial enumeration failed: " + res.Error().message);
                ports = std::vector<pt::SerialPortInfo>{};
            }
        });
    };

    Lifecycle([refresh_ports] {
        refresh_ports();
        return [] {};
    });

    const SerialDialogDraft& draft = draft_state;
    const std::vector<pt::SerialPortInfo>& port_list = ports;

    static constexpr std::array<std::uint32_t, 8> kBaudRates{
        9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600,
    };
    std::vector<DropdownOption> baud_opts;
    std::size_t baud_idx = 4U;
    for (std::size_t i = 0; i < kBaudRates.size(); ++i) {
        if (kBaudRates[i] == draft.baud_rate) baud_idx = i;
        baud_opts.push_back(DropdownOption{
            .label = std::to_string(kBaudRates[i]),
            .key = "baud_" + std::to_string(kBaudRates[i]),
        });
    }

    static constexpr std::array<std::uint8_t, 4> kDataBits{8, 7, 6, 5};
    std::vector<DropdownOption> data_opts;
    std::size_t data_idx = 0U;
    for (std::size_t i = 0; i < kDataBits.size(); ++i) {
        if (kDataBits[i] == draft.data_bits) data_idx = i;
        data_opts.push_back(DropdownOption{
            .label = std::to_string(static_cast<int>(kDataBits[i])),
            .key = "db_" + std::to_string(static_cast<int>(kDataBits[i])),
        });
    }

    // 遵循 Lib-DeviceIO 能力边界：仅暴露 1 / 2 两种停止位，不提供 1.5 与流控
    std::vector<DropdownOption> stop_opts{
        {.label = "1", .key = "stop_1"},
        {.label = "2", .key = "stop_2"},
    };
    const std::size_t stop_idx = draft.stop_bits == pt::SerialStopBits::Two ? 1U : 0U;

    std::vector<DropdownOption> parity_opts{
        {.label = UseString(app::strings::serial_parity_none), .key = "par_none"},
        {.label = UseString(app::strings::serial_parity_odd), .key = "par_odd"},
        {.label = UseString(app::strings::serial_parity_even), .key = "par_even"},
    };
    const std::size_t parity_idx = draft.parity == pt::SerialParity::Odd
        ? 1U
        : (draft.parity == pt::SerialParity::Even ? 2U : 0U);

    std::vector<View> port_chips;
    for (const auto& info : port_list) {
        const bool selected = draft.port_name.text == info.path;
        port_chips.push_back(
            Chip(info.label.empty() ? info.path : info.label, selected)
                .OnChanged([draft_state, p = info.path](bool on) {
                    if (on) {
                        draft_state.Update([p](SerialDialogDraft& d) {
                            d.port_name = TextEditingValue::FromText(p);
                            d.invalid = false;
                        });
                    }
                })
                .Key("sp:" + info.path));
    }

    auto submit = [ctx, draft_state, on_connect] {
        const SerialDialogDraft cur = draft_state.Get();
        pt::SerialConfig cfg{
            .port_name = cur.port_name.text,
            .baud_rate = cur.baud_rate,
            .data_bits = cur.data_bits,
            .parity = cur.parity,
            .stop_bits = cur.stop_bits,
            .flow_control = pt::SerialFlowControl::None,
            .local_echo = cur.local_echo,
            .crlf = cur.crlf,
        };
        if (!pt::ValidateSerialConfig(cfg).ok) {
            draft_state.Update([](SerialDialogDraft& d) { d.invalid = true; });
            return;
        }
        (void)ctx.Dismiss();
        if (on_connect) on_connect(std::move(cfg));
    };

    View body = Column {
        FormFieldLabel(app::strings::field_serial_port),
        Row {
            TextField(draft.port_name)
                .Placeholder(app::strings::field_serial_port)
                .Variant(TextFieldVariant::Outlined)
                .OnChanged([draft_state](const TextEditingValue& v) {
                    draft_state.Update([v](SerialDialogDraft& d) {
                        d.port_name = v;
                        d.invalid = false;
                    });
                })
                .OnSubmitted(submit)
                .With(Grow(1.0F)),
            IconActionButton(
                IconGlyph::Refresh,
                app::strings::serial_refresh_ports,
                refresh_ports,
                IconButtonSize::Field),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
        !port_chips.empty()
            ? View(Flow(std::move(port_chips)).With(Spacing(6.0F)))
            : (!scanning.Get()
                   ? View(Text(app::strings::serial_manual_hint)
                              .Style({fonts.Ui(11.5F), pal.warning}))
                   : View{}),
        FormFieldLabel(app::strings::field_serial_baud),
        DropdownSelect(
            std::move(baud_opts),
            baud_idx,
            [draft_state](std::size_t idx) {
                if (idx >= kBaudRates.size()) return;
                draft_state.Update([b = kBaudRates[idx]](SerialDialogDraft& d) { d.baud_rate = b; });
            },
            app::strings::field_serial_baud,
            240.0F),
        Row {
            Column {
                FormFieldLabel(app::strings::field_serial_databits),
                DropdownSelect(
                    std::move(data_opts),
                    data_idx,
                    [draft_state](std::size_t idx) {
                        if (idx >= kDataBits.size()) return;
                        draft_state.Update([db = kDataBits[idx]](SerialDialogDraft& d) { d.data_bits = db; });
                    },
                    app::strings::field_serial_databits,
                    140.0F),
            }.With(Grow(1.0F), Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)),
            Column {
                FormFieldLabel(app::strings::field_serial_stopbits),
                DropdownSelect(
                    std::move(stop_opts),
                    stop_idx,
                    [draft_state](std::size_t idx) {
                        draft_state.Update([idx](SerialDialogDraft& d) {
                            d.stop_bits = idx == 1U ? pt::SerialStopBits::Two : pt::SerialStopBits::One;
                        });
                    },
                    app::strings::field_serial_stopbits,
                    140.0F),
            }.With(Grow(1.0F), Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        }.With(Spacing(10.0F)),
        FormFieldLabel(app::strings::field_serial_parity),
        DropdownSelect(
            std::move(parity_opts),
            parity_idx,
            [draft_state](std::size_t idx) {
                draft_state.Update([idx](SerialDialogDraft& d) {
                    if (idx == 1U) d.parity = pt::SerialParity::Odd;
                    else if (idx == 2U) d.parity = pt::SerialParity::Even;
                    else d.parity = pt::SerialParity::None;
                });
            },
            app::strings::field_serial_parity,
            240.0F),
        Row {
            Row {
                Switch(draft.local_echo).OnChanged([draft_state](bool on) {
                    draft_state.Update([on](SerialDialogDraft& d) { d.local_echo = on; });
                }),
                Text(app::strings::serial_local_echo)
                    .Style({fonts.Ui(12.5F), colors.on_surface}),
            }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
            Row {
                Switch(draft.crlf).OnChanged([draft_state](bool on) {
                    draft_state.Update([on](SerialDialogDraft& d) { d.crlf = on; });
                }),
                Text(app::strings::serial_crlf)
                    .Style({fonts.Ui(12.5F), colors.on_surface}),
            }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
        }.With(Padding(EdgeInsets{.top = 4.0F}), Spacing(16.0F), CrossAlign(CrossAxisAlignment::Center)),
        draft.invalid
            ? View(Text(app::strings::session_serial_required)
                       .Style({fonts.Ui(12.0F), colors.error}))
            : View{},
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));

    return DialogScaffold(
        DialogHeader(
            app::strings::serial_dialog_title,
            [ctx] { (void)ctx.Dismiss(); },
            {},
            IconGlyph::Serial),
        std::move(body),
        DialogActionsBar({
            ActionButton(app::strings::action_cancel, [ctx] { (void)ctx.Dismiss(); }, ActionTone::Ghost),
            ActionButton(app::strings::action_ssh_connect, submit, ActionTone::Primary),
        }),
        DialogSize::Form);
}

[[huxerui::composable]]
View ContainerTerminalDialogContent(
    DialogContext ctx,
    std::function<void(pt::ContainerConfig)> on_connect) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const ColorScheme& colors = theme.colors;
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    const TaskScope tasks = UseTaskScope();

    const State<ContainerDialogDraft> draft_state = UseState(ContainerDialogDraft{});
    const State<std::vector<pt::ContainerInfo>> containers = UseState(std::vector<pt::ContainerInfo>{});
    const State<bool> loading = UseState(true);

    auto refresh = [tasks, containers, loading] {
        loading = true;
        tasks.Launch([containers, loading]() -> Task<void> {
            containers = co_await RunWorker(pt::DiscoverContainers);
            loading = false;
        });
    };

    Lifecycle([refresh] {
        refresh();
        return [] {};
    });

    const ContainerDialogDraft& draft = draft_state;
    const std::vector<pt::ContainerInfo>& list = containers;

    auto submit = [ctx, draft_state, on_connect] {
        const ContainerDialogDraft cur = draft_state.Get();
        pt::ContainerConfig cfg{
            .runtime = cur.runtime,
            .container_name = cur.container_name.text,
            .shell = cur.shell.text.empty() ? std::string("/bin/sh") : cur.shell.text,
        };
        if (!pt::ValidateContainerConfig(cfg).ok) {
            draft_state.Update([](ContainerDialogDraft& d) { d.invalid = true; });
            return;
        }
        (void)ctx.Dismiss();
        if (on_connect) on_connect(std::move(cfg));
    };

    std::vector<View> container_rows;
    for (const auto& info : list) {
        const bool selected =
            draft.container_name.text == info.name && draft.runtime == info.runtime;
        const std::string rt_label = info.runtime == pt::ContainerRuntime::Podman ? "Podman" : "Docker";
        const std::string meta = info.image + (info.status.empty() ? std::string{} : ("  ·  " + info.status));
        container_rows.push_back(
            Row {
                GlyphIcon(IconGlyph::Container, 15.0F, pal.accent_cyan),
                Column {
                    Row {
                        Text(info.name)
                            .Style({fonts.Ui(12.5F).WithWeight(FontWeight::SemiBold), colors.on_surface})
                            .LineLimit(1)
                            .With(Grow(1.0F)),
                        ProtocolBadge(rt_label, pal.accent_cyan, LocalLaunchAlpha(pal.accent_cyan, 0.14F)),
                    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
                    Text(meta)
                        .Style({fonts.Mono(11.0F), pal.text_muted})
                        .LineLimit(1),
                }.With(Grow(1.0F), Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)),
                CompactToolButton(
                    app::strings::action_ssh_connect,
                    [ctx, on_connect, info, shell = draft.shell.text] {
                        (void)ctx.Dismiss();
                        if (on_connect) {
                            on_connect(pt::ContainerConfig{
                                .runtime = info.runtime,
                                .container_name = info.name,
                                .shell = shell.empty() ? std::string("/bin/sh") : shell,
                            });
                        }
                    }),
            }.With(
                Padding(EdgeInsets::Symmetric(10.0F, 8.0F)),
                Spacing(10.0F),
                CrossAlign(CrossAxisAlignment::Center),
                CornerRadius(8.0F),
                Background(selected ? pal.accent_soft : colors.surface_container),
                Border{selected ? pal.accent_border : pal.border_subtle, 1.0F})
             .OnClick([draft_state, info] {
                 draft_state.Update([info](ContainerDialogDraft& d) {
                     d.runtime = info.runtime;
                     d.container_name = TextEditingValue::FromText(info.name);
                     d.invalid = false;
                 });
             })
             .Key(rt_label + ":" + info.id + ":" + info.name));
    }

    View body = Column {
        Row {
            GlyphSegmentedBar(
                std::vector<GlyphSegmentItem>{
                    {.label = "Docker"},
                    {.label = "Podman"},
                },
                draft.runtime == pt::ContainerRuntime::Podman ? 1U : 0U,
                [draft_state](std::size_t idx) {
                    draft_state.Update([idx](ContainerDialogDraft& d) {
                        d.runtime = idx == 1U ? pt::ContainerRuntime::Podman : pt::ContainerRuntime::Docker;
                    });
                })
                .With(Grow(1.0F)),
            IconActionButton(
                IconGlyph::Refresh,
                app::strings::discover_refresh,
                refresh,
                IconButtonSize::Field),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
        !container_rows.empty()
            ? ScrollPane(
                  Column(std::move(container_rows)).With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)),
                  180.0F)
                  .With(Frame{.height = 176.0F})
            : View(Text(loading.Get() ? app::strings::status_opening : app::strings::no_containers)
                       .Style({fonts.Ui(12.0F), pal.text_muted})
                       .With(Padding(EdgeInsets::Symmetric(6.0F, 10.0F)))),
        FormFieldLabel(app::strings::field_container_name),
        TextField(draft.container_name)
            .Placeholder(app::strings::field_container_name)
            .Variant(TextFieldVariant::Outlined)
            .OnChanged([draft_state](const TextEditingValue& v) {
                draft_state.Update([v](ContainerDialogDraft& d) {
                    d.container_name = v;
                    d.invalid = false;
                });
            })
            .OnSubmitted(submit),
        FormFieldLabel(app::strings::field_container_shell),
        TextField(draft.shell)
            .Placeholder(app::strings::field_container_shell)
            .Variant(TextFieldVariant::Outlined)
            .OnChanged([draft_state](const TextEditingValue& v) {
                draft_state.Update([v](ContainerDialogDraft& d) { d.shell = v; });
            })
            .OnSubmitted(submit),
        draft.invalid
            ? View(Text(app::strings::session_container_required)
                       .Style({fonts.Ui(12.0F), colors.error}))
            : View{},
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));

    return DialogScaffold(
        DialogHeader(
            app::strings::container_dialog_title,
            [ctx] { (void)ctx.Dismiss(); },
            {},
            IconGlyph::Container),
        std::move(body),
        DialogActionsBar({
            ActionButton(app::strings::action_cancel, [ctx] { (void)ctx.Dismiss(); }, ActionTone::Ghost),
            ActionButton(app::strings::action_ssh_connect, submit, ActionTone::Primary),
        }),
        DialogSize::Form);
}

[[huxerui::composable]]
View WslTerminalDialogContent(
    DialogContext ctx,
    std::function<void(pt::WslConfig)> on_connect) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const ColorScheme& colors = theme.colors;
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    const TaskScope tasks = UseTaskScope();

    const State<WslDialogDraft> draft_state = UseState(WslDialogDraft{});
    const State<std::vector<std::string>> distros = UseState(std::vector<std::string>{});

    auto refresh = [tasks, distros] {
        tasks.Launch([distros]() -> Task<void> {
            distros = co_await RunWorker(pt::DiscoverWslDistros);
        });
    };
    Lifecycle([refresh] {
        refresh();
        return [] {};
    });

    const WslDialogDraft& draft = draft_state;
    std::vector<View> chips;
    for (const auto& d : distros.Get()) {
        chips.push_back(
            Chip(d, draft.distro.text == d)
                .OnChanged([draft_state, d](bool on) {
                    if (on) {
                        draft_state.Update([d](WslDialogDraft& s) {
                            s.distro = TextEditingValue::FromText(d);
                            s.invalid = false;
                        });
                    }
                })
                .Key("wsl:" + d));
    }

    auto submit = [ctx, draft_state, on_connect] {
        const WslDialogDraft cur = draft_state.Get();
        pt::WslConfig cfg{.distro = cur.distro.text, .login_account = cur.login_account.text};
        if (!pt::ValidateWslConfig(cfg).ok) {
            draft_state.Update([](WslDialogDraft& s) { s.invalid = true; });
            return;
        }
        (void)ctx.Dismiss();
        if (on_connect) on_connect(std::move(cfg));
    };

    return DialogScaffold(
        DialogHeader(app::strings::wsl_dialog_title, [ctx] { (void)ctx.Dismiss(); }, {}, IconGlyph::Terminal),
        Column {
            !chips.empty()
                ? View(Flow(std::move(chips)).With(Spacing(6.0F)))
                : View(Text(app::strings::no_wsl_distros).Style({fonts.Ui(12.0F), pal.text_muted})),
            FormFieldLabel(app::strings::field_wsl_distro),
            TextField(draft.distro)
                .Placeholder(app::strings::field_wsl_distro)
                .Variant(TextFieldVariant::Outlined)
                .OnChanged([draft_state](const TextEditingValue& v) {
                    draft_state.Update([v](WslDialogDraft& s) {
                        s.distro = v;
                        s.invalid = false;
                    });
                })
                .OnSubmitted(submit),
            FormFieldLabel(app::strings::field_wsl_user),
            TextField(draft.login_account)
                .Placeholder(app::strings::field_wsl_user)
                .Variant(TextFieldVariant::Outlined)
                .OnChanged([draft_state](const TextEditingValue& v) {
                    draft_state.Update([v](WslDialogDraft& s) { s.login_account = v; });
                })
                .OnSubmitted(submit),
            draft.invalid
                ? View(Text(app::strings::session_wsl_required).Style({fonts.Ui(12.0F), colors.error}))
                : View{},
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        DialogActionsBar({
            ActionButton(app::strings::action_cancel, [ctx] { (void)ctx.Dismiss(); }, ActionTone::Ghost),
            ActionButton(app::strings::action_ssh_connect, submit, ActionTone::Primary),
        }),
        DialogSize::Compact);
}

} // namespace

// 在锚点下方弹出本地终端菜单，统一收敛本机 Shell、容器终端与串口终端入口
export void ShowLocalTerminalPopup(
    const PopupHandle& popup,
    const ViewHandle& anchor,
    std::vector<pt::LocalShellInfo> shells,
    std::function<void(std::string)> on_open_shell,
    std::function<void()> on_open_container,
    std::function<void()> on_open_serial,
    std::function<void()> on_open_wsl = {},
    std::function<void()> on_open_other_protocol = {}) {
    popup.Show(
        anchor,
        [shells = std::move(shells),
         on_open_shell = std::move(on_open_shell),
         on_open_container = std::move(on_open_container),
         on_open_serial = std::move(on_open_serial),
         on_open_wsl = std::move(on_open_wsl),
         on_open_other_protocol = std::move(on_open_other_protocol)](PopupContext ctx) -> View {
            return LocalTerminalPopupContent(
                ctx,
                shells,
                on_open_shell,
                on_open_container,
                on_open_serial,
                on_open_wsl,
                on_open_other_protocol);
        },
        PopupOptions{
            .placement = AnchorPlacement{AnchorSide::Below, AnchorAlignment::End},
            .gap = 5.0F,
            .dismiss_on_outside_press = true,
            .dismiss_on_cancel = true,
        });
}

export void ShowSerialTerminalDialog(
    const DialogHandle& dialogs,
    std::function<void(pt::SerialConfig)> on_connect) {
    dialogs.Show(
        [on_connect = std::move(on_connect)](DialogContext ctx) -> View {
            return SerialTerminalDialogContent(ctx, on_connect);
        },
        DialogOptions{
            .dismiss_on_outside_press = false,
            .dismiss_on_cancel = true,
        });
}

export void ShowContainerTerminalDialog(
    const DialogHandle& dialogs,
    std::function<void(pt::ContainerConfig)> on_connect) {
    dialogs.Show(
        [on_connect = std::move(on_connect)](DialogContext ctx) -> View {
            return ContainerTerminalDialogContent(ctx, on_connect);
        },
        DialogOptions{
            .dismiss_on_outside_press = false,
            .dismiss_on_cancel = true,
        });
}

export void ShowWslTerminalDialog(
    const DialogHandle& dialogs,
    std::function<void(pt::WslConfig)> on_connect) {
    dialogs.Show(
        [on_connect = std::move(on_connect)](DialogContext ctx) -> View {
            return WslTerminalDialogContent(ctx, on_connect);
        },
        DialogOptions{
            .dismiss_on_outside_press = false,
            .dismiss_on_cancel = true,
        });
}

} // namespace paniterm::ui
