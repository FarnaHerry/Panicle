export module paniterm.ui.system_ssh;

import std;
import huxerui;
import app.resources;
import paniterm.log;
import paniterm.hosts;
import paniterm.ssh;
import paniterm.system_ssh;
import paniterm.ui.connect_types;
import paniterm.ui.icons;
import paniterm.ui.kit;
import paniterm.ui.palette;

using namespace huxerui;
namespace pssh = paniterm::ssh;
namespace ps = paniterm::session;
namespace plog = paniterm::log;

namespace paniterm::ui {

namespace {

Color SysSshAlpha(Color c, float alpha) noexcept {
    c.alpha = alpha;
    return c;
}

std::string ResolveUserOrDefault(const ps::SystemSshHost& entry, std::string_view default_username) {
    if (!entry.username.empty()) return entry.username;
    if (!default_username.empty()) return std::string(default_username);
    return "root";
}

std::string SystemHostTitle(const ps::SystemSshHost& entry) {
    if (!entry.alias.empty()) return entry.alias;
    if (entry.port != 22) return entry.host + ":" + std::to_string(entry.port);
    return entry.host;
}

std::string SystemHostSubtitle(const ps::SystemSshHost& entry, std::string_view default_username) {
    const std::string user = ResolveUserOrDefault(entry, default_username);
    std::string out = user + "@" + entry.host + ":" + std::to_string(entry.port);
    if (!entry.proxy_jump.empty()) {
        out += " · via " + entry.proxy_jump;
    }
    if (!entry.key_type.empty()) {
        out += " · " + entry.key_type;
    }
    return out;
}

} // namespace

export ConnectRequest BuildConnectRequestFromSystemSsh(
    const ps::SystemSshHost& entry,
    std::string_view default_username,
    bool open_sftp = false) {
    return ConnectRequest{
        .protocol = open_sftp ? ps::SessionProtocol::Sftp : ps::SessionProtocol::Ssh,
        .config = pssh::HostConfig{
            .host = entry.host,
            .port = entry.port,
            .username = ResolveUserOrDefault(entry, default_username),
            .auth = pssh::AuthMethod::Auto,
            .private_key_path = entry.private_key_path,
            .open_terminal_channel = !open_sftp,
            .jump_hosts = entry.jump_hops,
        },
    };
}

export ps::SavedHost BuildSavedHostFromSystemSsh(
    const ps::SystemSshHost& entry,
    std::string_view default_username) {
    const std::string user = ResolveUserOrDefault(entry, default_username);
    return ps::SavedHost{
        .id = ps::MakeUniqueHostId(),
        .protocol = ps::SessionProtocol::Ssh,
        .name = SystemHostTitle(entry),
        .host = entry.host,
        .port = entry.port,
        .username = user,
        .auth = entry.private_key_path.empty() ? pssh::AuthMethod::Auto : pssh::AuthMethod::PublicKey,
        .private_key_path = entry.private_key_path,
    };
}

export QuickConnectForm FormFromSystemSsh(
    const ps::SystemSshHost& entry,
    std::string_view default_username) {
    const std::string user = ResolveUserOrDefault(entry, default_username);
    return QuickConnectForm{
        .protocol = ps::SessionProtocol::Ssh,
        .name = TextEditingValue::FromText(SystemHostTitle(entry)),
        .host = TextEditingValue::FromText(entry.host),
        .port = TextEditingValue::FromText(std::to_string(entry.port)),
        .username = TextEditingValue::FromText(user),
        .auth = entry.private_key_path.empty() ? pssh::AuthMethod::Auto : pssh::AuthMethod::PublicKey,
        .private_key_path = TextEditingValue::FromText(entry.private_key_path),
    };
}

// 展示系统 SSH 配置，交由工作区保存所选条目并反馈结果
[[huxerui::composable]]
export View SystemSshSection(
    ps::SystemSshDiscovery discovery,
    std::string search_text,
    std::string default_username,
    std::function<void(ConnectRequest)> on_connect,
    std::function<void(ps::SavedHost)> on_save_host,
    std::function<void(QuickConnectForm)> on_edit_and_connect,
    std::function<void()> on_open_keys,
    std::function<void()> on_refresh) {
    const ThemeSpec& theme = UseTheme();
    const PanitermFonts& fonts = UseEnvironment<PanitermFonts>();
    const ColorScheme& colors = theme.colors;
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    const ApplicationHandle application = UseApplication();
    const DialogHandle dialogs = UseDialog();
    const ToastHandle toast = UseToast();
    const MenuHandle menu = UseMenu();
    const TaskScope tasks = UseTaskScope();
    const State<bool> expanded = UseState(true);

    std::vector<View> rows;
    for (const auto& entry : discovery.hosts) {
        if (!ps::SystemSshHostMatchesFilter(entry, search_text)) continue;
        const std::string title = SystemHostTitle(entry);
        const std::string subtitle = SystemHostSubtitle(entry, default_username);
        const std::string source_badge = !entry.proxy_jump.empty()
            ? std::string("JUMP")
            : (entry.from_config ? std::string("CFG") : std::string("SSH"));
        const Color accent = entry.trusted ? pal.success : colors.primary;

        auto launch = [entry, default_username, on_connect](bool open_sftp) {
            if (on_connect) {
                on_connect(BuildConnectRequestFromSystemSsh(entry, default_username, open_sftp));
            }
        };
        auto save_session = [entry, default_username, on_save_host] {
            if (on_save_host) {
                on_save_host(BuildSavedHostFromSystemSsh(entry, default_username));
            }
        };
        auto edit_session = [entry, default_username, on_edit_and_connect] {
            if (on_edit_and_connect) {
                on_edit_and_connect(FormFromSystemSsh(entry, default_username));
            }
        };
        auto remove_trust = [dialogs, tasks, toast, on_refresh, entry, title] {
            const std::string target_label =
                !entry.known_host_pattern.empty() ? entry.known_host_pattern : title;
            ShowConfirmDialog(
                dialogs,
                app::strings::confirm_remove_known_host_title,
                StringVariant::Format(app::strings::confirm_untrust_host_body, target_label),
                app::strings::known_hosts_remove,
                app::strings::action_cancel,
                [tasks, toast, on_refresh, entry, target_label] {
                    tasks.Launch([toast, on_refresh, entry, target_label]() -> Task<void> {
                        const bool ok = co_await RunWorker([entry] {
                            return ps::RemoveTrustedSystemSshHost(entry);
                        });
                        if (ok) {
                            plog::LogInfo("ssh", "Removed known_hosts trust for " + target_label);
                            if (on_refresh) on_refresh();
                            toast.Show(app::strings::toast_known_host_removed);
                        } else {
                            plog::LogError("ssh", "Failed to remove known_hosts trust for " + target_label);
                            toast.Show(app::strings::toast_known_host_remove_failed);
                        }
                    });
                },
                true);
        };

        rows.push_back(
            Row {
                Row {
                    GlyphIcon(entry.trusted ? IconGlyph::Shield : IconGlyph::Connect, 13.5F, accent),
                    Text(title)
                        .Style({fonts.Ui(12.5F).WithWeight(FontWeight::Medium), colors.on_surface})
                        .LineLimit(1)
                        .With(Grow(1.0F)),
                    ProtocolBadge(
                        entry.trusted ? ("✓ " + source_badge) : source_badge,
                        entry.trusted ? pal.success : accent,
                        entry.trusted ? pal.success_container : SysSshAlpha(accent, 0.13F)),
                }
                    .With(
                        Grow(1.0F),
                        Padding(EdgeInsets::Symmetric(6.0F, 3.0F)),
                        Spacing(7.0F),
                        CrossAlign(CrossAxisAlignment::Center),
                        CornerRadius(6.0F),
                        Tooltip(subtitle),
                        Indication{
                            .geometry = IndicationGeometry{.clip_corner_radii = CornerRadii{6.0F}},
                            .hover = IndicationLayer{
                                .fill = SysSshAlpha(colors.on_surface, 0.05F),
                                .placement = IndicationPlacement::BehindContent,
                            },
                            .press = IndicationLayer{
                                .fill = SysSshAlpha(colors.on_surface, 0.10F),
                                .placement = IndicationPlacement::BehindContent,
                            },
                        })
                    .OnClick([launch] { launch(false); }),
                Row {
                    IconActionButton(
                        IconGlyph::Add,
                        app::strings::system_ssh_save_session,
                        save_session,
                        IconButtonSize::Compact),
                    entry.trusted
                        ? IconActionButton(
                              IconGlyph::Delete,
                              app::strings::system_ssh_remove_trust,
                              remove_trust,
                              IconButtonSize::Compact,
                              false,
                              true,
                              true)
                        : IconActionButton(
                              IconGlyph::Edit,
                              app::strings::system_ssh_edit_save,
                              edit_session,
                              IconButtonSize::Compact),
                }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Center)),
            }
                .With(
                    Padding(EdgeInsets{.top = 3.0F, .right = 4.0F, .bottom = 3.0F, .left = 2.0F}),
                    Spacing(2.0F),
                    CrossAlign(CrossAxisAlignment::Center),
                    CornerRadius(7.0F),
                    Background(colors.surface_container),
                    Border{pal.border_subtle, 1.0F})
                .On<ViewEvents::ContextMenuRequested>(
                    [menu, application, toast, launch, save_session, edit_session, remove_trust,
                     on_open_keys, entry](Point pos) {
                        std::vector<MenuEntry> entries;
                        entries.emplace_back(MenuItem(app::strings::action_ssh_connect, [launch] { launch(false); }));
                        entries.emplace_back(MenuItem(app::strings::system_ssh_open_sftp, [launch] { launch(true); }));
                        entries.emplace_back(MenuItem(app::strings::system_ssh_edit_save, edit_session));
                        entries.emplace_back(MenuItem(app::strings::system_ssh_save_session, save_session));
                        entries.emplace_back(MenuSection{});
                        if (entry.trusted && !entry.sha256_fingerprint.empty()) {
                            entries.emplace_back(
                                MenuItem(app::strings::system_ssh_copy_fp,
                                         [application, toast, fp = entry.sha256_fingerprint] {
                                             if (auto cb = application.Clipboard()) {
                                                 (void)cb->WriteText(fp);
                                                 toast.Show(app::strings::toast_copied);
                                             }
                                         }));
                        }
                        if (entry.trusted) {
                            entries.emplace_back(MenuItem(app::strings::system_ssh_remove_trust, remove_trust));
                        }
                        if (on_open_keys) {
                            entries.emplace_back(MenuItem(app::strings::system_ssh_open_keys, on_open_keys));
                        }
                        menu.ShowAt(pos, std::move(entries));
                    })
                .Key(entry.id));
    }

    const bool is_expanded = expanded.Get();
    View body = View{};
    if (is_expanded) {
        std::vector<View> items = std::move(rows);
        if (items.empty()) {
            items.push_back(
                Text(app::strings::empty_system_ssh)
                    .Style({fonts.Ui(11.5F), colors.on_surface_variant})
                    .With(Padding(EdgeInsets::Symmetric(4.0F, 6.0F))));
        }
        if (discovery.hashed_known_hosts_count > 0) {
            View hashed_banner = Row {
                GlyphIcon(IconGlyph::Shield, 12.5F, colors.on_surface_variant),
                Text(StringVariant::Format(
                         app::strings::system_ssh_hashed_fmt,
                         std::to_string(discovery.hashed_known_hosts_count)))
                    .Style({fonts.Ui(11.0F), colors.on_surface_variant})
                    .With(Grow(1.0F)),
            }.With(
                Padding(EdgeInsets::Symmetric(8.0F, 6.0F)),
                Spacing(6.0F),
                CrossAlign(CrossAxisAlignment::Center),
                CornerRadius(7.0F),
                Background(colors.surface_container),
                Border{pal.border_subtle, 1.0F},
                Indication{
                    .geometry = IndicationGeometry{.clip_corner_radii = CornerRadii{7.0F}},
                    .hover = IndicationLayer{
                        .fill = SysSshAlpha(colors.on_surface, 0.05F),
                        .placement = IndicationPlacement::BehindContent,
                    },
                });
            if (on_open_keys) {
                hashed_banner = std::move(hashed_banner).OnClick(on_open_keys);
            }
            items.push_back(std::move(hashed_banner));
        }
        body = Column(std::move(items))
                   .With(
                       Padding(EdgeInsets{.left = 14.0F}),
                       Spacing(4.0F),
                       CrossAlign(CrossAxisAlignment::Stretch));
    }

    return Column {
        Row {
            Row {
                GlyphIcon(
                    is_expanded ? IconGlyph::ChevronDown : IconGlyph::ChevronRight,
                    14.0F,
                    colors.on_surface_variant),
                Text(app::strings::section_system_ssh)
                    .Style({fonts.Ui(12.5F).WithWeight(FontWeight::SemiBold), colors.on_surface})
                    .LineLimit(1)
                    .With(Grow(1.0F)),
                !discovery.hosts.empty()
                    ? ProtocolBadge(
                          std::to_string(discovery.hosts.size()),
                          colors.on_surface_variant,
                          colors.surface_container_high)
                    : View{},
            }
                .With(
                    Grow(1.0F),
                    Padding(EdgeInsets::Symmetric(4.0F, 4.0F)),
                    Spacing(6.0F),
                    CrossAlign(CrossAxisAlignment::Center),
                    CornerRadius(6.0F),
                    Indication{
                        .geometry = IndicationGeometry{.clip_corner_radii = CornerRadii{6.0F}},
                        .hover = IndicationLayer{
                            .fill = SysSshAlpha(colors.on_surface, 0.05F),
                            .placement = IndicationPlacement::BehindContent,
                        },
                    })
                .OnClick([expanded] { expanded = !expanded.Get(); }),
            on_refresh
                ? IconActionButton(
                      IconGlyph::Refresh,
                      app::strings::discover_refresh,
                      on_refresh,
                      IconButtonSize::Compact)
                : View{},
        }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)),
        std::move(body),
    }.With(
        Padding(EdgeInsets{.top = 6.0F}),
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Stretch));
}

} // namespace paniterm::ui
