export module paniterm.ui.home_form;

import std;
import huxerui;
import app.resources;
import paniterm.hosts;
import paniterm.settings;
import paniterm.ssh;
import paniterm.ui.connect;
import paniterm.ui.connect_types;
import paniterm.ui.icons;
import paniterm.ui.kit;
import paniterm.ui.palette;

using namespace huxerui;
namespace ps = paniterm::session;
namespace pssh = paniterm::ssh;

namespace paniterm::ui {

namespace {

struct OsChoiceItem {
    const char* kind;
    const char* label;
};

constexpr std::array<OsChoiceItem, 8> kOsChoices{{
    {"", ""},
    {"debian", "Debian"},
    {"ubuntu", "Ubuntu"},
    {"centos", "CentOS"},
    {"rocky", "Rocky Linux"},
    {"alpine", "Alpine Linux"},
    {"arch", "Arch Linux"},
    {"linux", "Linux"},
}};

QuickConnectForm MakeEmptyRemoteForm(const ps::AppSettings& settings) {
    return QuickConnectForm{
        .protocol = ps::SessionProtocol::Ssh,
        .host = TextEditingValue{},
        .port = TextEditingValue::FromText(std::to_string(settings.default_port)),
        .username = TextEditingValue::FromText(settings.default_username),
        .auth = pssh::AuthMethod::Auto,
        .remember_credentials = true,
        .default_remote_dir = TextEditingValue::FromText(settings.default_sftp_dir),
    };
}

[[huxerui::composable]]
View OverviewStatTile(
    std::string count_text,
    StringResource label,
    Color value_color) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const ColorScheme& colors = theme.colors;
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    return Column {
        Text(std::move(count_text))
            .Style({fonts.Mono(16.0F).WithWeight(FontWeight::SemiBold), value_color})
            .LineLimit(1),
        Text(label)
            .Style({fonts.Ui(10.5F), pal.text_muted})
            .LineLimit(1),
    }.With(
        Grow(1.0F),
        Padding(EdgeInsets::Symmetric(8.0F, 8.0F)),
        Spacing(2.0F),
        CrossAlign(CrossAxisAlignment::Center),
        CornerRadius(7.0F),
        Background(colors.surface_container),
        Border{pal.border_subtle, 1.0F});
}

} // namespace

export struct HomeFormCallbacks {
    std::function<void(ConnectRequest)> on_connect;
    std::function<bool(const SavedSessionSubmission&)> on_save_host;
    std::function<void(std::function<void(std::string)>)> on_pick_key;
    std::function<void(QuickConnectForm)> on_open_advanced;
    std::function<void()> on_refresh_latency;
};

// 主页左侧内联添加/编辑远程主机面板 + 底部主机与延迟概览卡片（顶部 48px 栏与右侧工具栏严格齐平）
[[huxerui::composable]]
export View HomeHostFormPanel(
    State<QuickConnectForm> form_state,
    State<std::vector<ps::SavedHost>> saved_hosts,
    const LatencyMap& latency,
    const ps::AppSettings& settings,
    HomeFormCallbacks callbacks) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const ColorScheme& colors = theme.colors;
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    const State<bool> form_invalid = UseState(false);

    const QuickConnectForm& form = form_state;
    const bool is_editing = !form.editing_host_id.empty();
    const std::vector<ps::SavedHost>& hosts = saved_hosts;

    std::size_t remote_total = 0;
    std::size_t remote_online = 0;
    std::size_t remote_offline = 0;
    for (const auto& h : hosts) {
        if (h.protocol != ps::SessionProtocol::Ssh && h.protocol != ps::SessionProtocol::Sftp) continue;
        ++remote_total;
        if (const auto rtt = latency.Lookup(h.host, h.port); rtt.has_value()) {
            if (*rtt >= 0) ++remote_online;
            else ++remote_offline;
        }
    }

    auto reset_form = [form_state, form_invalid, settings] {
        form_state = MakeEmptyRemoteForm(settings);
        form_invalid = false;
    };

    auto validate_and_submit = [form_state, form_invalid, saved_hosts, callbacks, settings](bool and_connect) {
        const QuickConnectForm cur = form_state.Get();
        if (cur.host.text.empty() || cur.username.text.empty() || ParsePortOrDefault(cur.port.text, 0) == 0) {
            form_invalid = true;
            return;
        }
        form_invalid = false;
        const SavedSessionSubmission submission = BuildSessionSubmission(cur);
        const bool saved_ok = callbacks.on_save_host ? callbacks.on_save_host(submission) : true;
        if (and_connect && callbacks.on_connect) {
            QuickConnectForm connect_form = cur;
            connect_form.editing_host_id = submission.host.id;
            connect_form.original_host = submission.host;
            auto req = BuildConnectRequest(connect_form, saved_hosts.Get());
            req.display_title = submission.host.name;
            callbacks.on_connect(std::move(req));
        }
        if (saved_ok) {
            form_state = MakeEmptyRemoteForm(settings);
        }
    };

    const std::size_t auth_idx = form.auth == pssh::AuthMethod::PublicKey
        ? 1U
        : (form.auth == pssh::AuthMethod::Password ? 2U : 0U);

    std::vector<DropdownOption> os_opts;
    os_opts.reserve(kOsChoices.size());
    std::size_t os_idx = 0U;
    for (std::size_t i = 0; i < kOsChoices.size(); ++i) {
        if (form.os_kind == kOsChoices[i].kind) os_idx = i;
        os_opts.push_back(DropdownOption{
            .label = i == 0U ? UseString(app::strings::os_auto_detect) : std::string(kOsChoices[i].label),
            .key = "os_" + std::to_string(i),
        });
    }

    const bool show_password_field =
        form.auth == pssh::AuthMethod::Auto ||
        form.auth == pssh::AuthMethod::Password ||
        form.auth == pssh::AuthMethod::KeyboardInteractive;
    const bool show_key_field =
        form.auth == pssh::AuthMethod::Auto || form.auth == pssh::AuthMethod::PublicKey;

    View form_fields = Column {
        FormFieldLabel(app::strings::field_name),
        TextField(form.name)
            .Placeholder(app::strings::field_name)
            .Variant(TextFieldVariant::Outlined)
            .OnChanged([form_state](const TextEditingValue& v) {
                form_state.Update([v](QuickConnectForm& f) { f.name = v; });
            }),
        Row {
            Column {
                FormFieldLabel(app::strings::field_host),
                TextField(form.host)
                    .Placeholder("192.168.1.10")
                    .Variant(TextFieldVariant::Outlined)
                    .OnChanged([form_state, form_invalid](const TextEditingValue& v) {
                        form_invalid = false;
                        form_state.Update([v](QuickConnectForm& f) { f.host = v; });
                    }),
            }.With(Grow(1.0F), Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)),
            Column {
                FormFieldLabel(app::strings::field_port),
                TextField(form.port)
                    .Placeholder("22")
                    .Variant(TextFieldVariant::Outlined)
                    .OnChanged([form_state, form_invalid](const TextEditingValue& v) {
                        form_invalid = false;
                        form_state.Update([v](QuickConnectForm& f) { f.port = v; });
                    }),
            }.With(Frame{.width = 74.0F}, Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        }.With(Spacing(8.0F)),
        Row {
            Column {
                FormFieldLabel(app::strings::field_user),
                TextField(form.username)
                    .Placeholder("root")
                    .Variant(TextFieldVariant::Outlined)
                    .OnChanged([form_state, form_invalid](const TextEditingValue& v) {
                        form_invalid = false;
                        form_state.Update([v](QuickConnectForm& f) { f.username = v; });
                    }),
            }.With(Grow(1.0F), Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)),
            Column {
                FormFieldLabel(app::strings::field_group),
                TextField(form.group)
                    .Placeholder(app::strings::home_ungrouped)
                    .Variant(TextFieldVariant::Outlined)
                    .OnChanged([form_state](const TextEditingValue& v) {
                        form_state.Update([v](QuickConnectForm& f) { f.group = v; });
                    }),
            }.With(Grow(1.0F), Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        }.With(Spacing(8.0F)),
        FormFieldLabel(app::strings::field_os_kind),
        DropdownSelect(
            std::move(os_opts),
            os_idx,
            [form_state](std::size_t idx) {
                if (idx >= kOsChoices.size()) return;
                form_state.Update([idx](QuickConnectForm& f) {
                    f.os_kind = kOsChoices[idx].kind;
                    f.os_label = kOsChoices[idx].label;
                });
            },
            app::strings::field_os_kind,
            220.0F),
        FormSectionHeader(app::strings::session_section_auth),
        GlyphSegmentedBar(
            std::vector<GlyphSegmentItem>{
                {.label = app::strings::auth_auto},
                {.label = app::strings::auth_key},
                {.label = app::strings::auth_password},
            },
            auth_idx,
            [form_state](std::size_t idx) {
                form_state.Update([idx](QuickConnectForm& f) {
                    if (idx == 1U) f.auth = pssh::AuthMethod::PublicKey;
                    else if (idx == 2U) f.auth = pssh::AuthMethod::Password;
                    else f.auth = pssh::AuthMethod::Auto;
                });
            }),
        show_password_field
            ? View(Column {
                  FormFieldLabel(app::strings::field_password),
                  TextField(form.password)
                      .Placeholder(form.has_saved_password
                                       ? app::strings::field_password_saved
                                       : app::strings::field_password)
                      .Variant(TextFieldVariant::Outlined)
                      .Secure(true)
                      .OnChanged([form_state](const TextEditingValue& v) {
                          form_state.Update([v](QuickConnectForm& f) { f.password = v; });
                      }),
              }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)))
            : View{},
        show_key_field
            ? View(Column {
                  FormFieldLabel(app::strings::field_key_path),
                  Row {
                      TextField(form.private_key_path)
                          .Placeholder("~/.ssh/id_ecdsa")
                          .Variant(TextFieldVariant::Outlined)
                          .OnChanged([form_state](const TextEditingValue& v) {
                              form_state.Update([v](QuickConnectForm& f) { f.private_key_path = v; });
                          })
                          .With(Grow(1.0F)),
                      callbacks.on_pick_key
                          ? IconActionButton(
                                IconGlyph::Key,
                                app::strings::action_keys,
                                [on_pick_key = callbacks.on_pick_key, form_state] {
                                    on_pick_key([form_state](std::string picked) {
                                        form_state.Update([picked](QuickConnectForm& f) {
                                            f.private_key_path = TextEditingValue::FromText(picked);
                                        });
                                    });
                                },
                                IconButtonSize::Field)
                          : View{},
                  }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
                  !form.private_key_path.text.empty()
                      ? View(TextField(form.passphrase)
                                 .Placeholder(form.has_saved_passphrase
                                                  ? app::strings::field_passphrase_saved
                                                  : app::strings::field_passphrase)
                                 .Variant(TextFieldVariant::Outlined)
                                 .Secure(true)
                                 .OnChanged([form_state](const TextEditingValue& v) {
                                     form_state.Update([v](QuickConnectForm& f) { f.passphrase = v; });
                                 }))
                      : View{},
              }.With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Stretch)))
            : View{},
        Row {
            Switch(form.remember_credentials).OnChanged([form_state](bool on) {
                form_state.Update([on](QuickConnectForm& f) { f.remember_credentials = on; });
            }),
            Text(app::strings::field_remember_credentials)
                .Style({fonts.Ui(11.5F), colors.on_surface_variant})
                .LineLimit(1)
                .With(Grow(1.0F)),
        }.With(Padding(EdgeInsets{.top = 2.0F}), Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
        callbacks.on_open_advanced
            ? View(CompactToolButton(
                       app::strings::home_advanced_more,
                       [on_open_advanced = callbacks.on_open_advanced, form_state] {
                           on_open_advanced(form_state.Get());
                       },
                       IconGlyph::Network)
                       .With(Frame{.min_height = 28.0F}))
            : View{},
        form_invalid.Get()
            ? View(Text(app::strings::session_form_required)
                       .Style({fonts.Ui(11.5F), colors.error}))
            : View{},
        Row {
            ActionButton(app::strings::home_save_only, [validate_and_submit] { validate_and_submit(false); }, ActionTone::Secondary)
                .With(Grow(1.0F)),
            ActionButton(app::strings::home_save_connect, [validate_and_submit] { validate_and_submit(true); }, ActionTone::Primary)
                .With(Grow(1.0F)),
        }.With(Padding(EdgeInsets{.top = 4.0F}), Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
    }.With(Padding(EdgeInsets::All(12.0F)), Spacing(7.0F), CrossAlign(CrossAxisAlignment::Stretch));

    View overview_card = Column {
        Row {
            GlyphIcon(IconGlyph::Pulse, 13.5F, colors.primary),
            Text(app::strings::home_overview_title)
                .Style({fonts.Ui(11.5F).WithWeight(FontWeight::SemiBold), colors.on_surface})
                .LineLimit(1)
                .With(Grow(1.0F)),
            callbacks.on_refresh_latency
                ? IconActionButton(
                      IconGlyph::Refresh,
                      app::strings::home_probe_latency,
                      callbacks.on_refresh_latency,
                      IconButtonSize::Compact)
                : View{},
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
        Row {
            OverviewStatTile(std::to_string(remote_total), app::strings::home_stat_total, colors.on_surface),
            OverviewStatTile(std::to_string(remote_online), app::strings::home_stat_online, pal.success),
            OverviewStatTile(
                std::to_string(remote_offline),
                app::strings::home_stat_offline,
                remote_offline > 0 ? colors.error : pal.text_muted),
        }.With(Spacing(6.0F)),
    }.With(
        Padding(EdgeInsets::All(12.0F)),
        Spacing(8.0F),
        CrossAlign(CrossAxisAlignment::Stretch),
        Background(pal.panel_bg));

    return Column {
        Row {
            GlyphIcon(is_editing ? IconGlyph::Edit : IconGlyph::Add, 14.0F, colors.primary),
            Text(is_editing ? app::strings::home_edit_host_title : app::strings::home_add_host_title)
                .Style({fonts.Ui(13.0F).WithWeight(FontWeight::SemiBold), colors.on_surface})
                .LineLimit(1)
                .With(Grow(1.0F)),
            CompactToolButton(
                is_editing ? app::strings::action_cancel : app::strings::home_clear_form,
                reset_form),
        }.With(
            Frame{.height = 48.0F},
            Padding(EdgeInsets::Symmetric(12.0F, 0.0F)),
            Spacing(8.0F),
            CrossAlign(CrossAxisAlignment::Center),
            Background(pal.panel_bg)),
        Divider(),
        ScrollPane(std::move(form_fields), 520.0F).With(Grow(1.0F)),
        Divider(),
        std::move(overview_card),
    }.With(
        Grow(1.0F),
        CrossAlign(CrossAxisAlignment::Stretch),
        Background(pal.panel_bg));
}

} // namespace paniterm::ui
