export module paniterm.ui.sftp;

import std;
import huxerui;
import app.resources;
import paniterm.log;
import paniterm.ssh;
import paniterm.workspace;
import paniterm.ui.icons;
import paniterm.ui.kit;
import paniterm.ui.palette;

using namespace huxerui;
namespace pssh = paniterm::ssh;
namespace ps = paniterm::session;
namespace plog = paniterm::log;

namespace paniterm::ui {

export struct TransferItem {
    std::uint64_t id = 0;
    std::string name;
    bool upload = true;
    std::uint64_t transferred = 0;
    std::uint64_t total = 0;
    bool finished = false;
    std::string error;
    std::shared_ptr<std::atomic<bool>> cancel_flag;
};

// 按标签页常驻的 SFTP 视图状态，使收起/重开侧边抽屉时保留目录与传输队列并避免悬垂 State
export struct SftpBrowserStore {
    bool initialized = false;
    std::string current_path = ".";
    std::vector<pssh::SftpEntry> entries;
    bool loading = false;
    std::string error;
    std::uint64_t request_gen = 0;
    std::uint64_t next_transfer_id = 1;
    std::vector<TransferItem> transfers;
    std::function<void()> on_notify;
    std::function<void(const std::string&)> on_path_sync;

    void Notify() const {
        if (on_notify) on_notify();
    }

    void SyncPathInput(const std::string& path) const {
        if (on_path_sync) on_path_sync(path);
    }
};

export struct SftpStoreRegistry {
    std::unordered_map<ps::TabId, std::shared_ptr<SftpBrowserStore>> stores;

    std::shared_ptr<SftpBrowserStore> GetOrCreate(ps::TabId tab_id) {
        auto& slot = stores[tab_id];
        if (!slot) slot = std::make_shared<SftpBrowserStore>();
        return slot;
    }

    void Remove(ps::TabId tab_id) {
        if (const auto it = stores.find(tab_id); it != stores.end()) {
            for (const auto& t : it->second->transfers) {
                if (!t.finished && t.cancel_flag) {
                    t.cancel_flag->store(true, std::memory_order_release);
                }
            }
            it->second->on_notify = {};
            it->second->on_path_sync = {};
            stores.erase(it);
        }
    }

    void Clear() {
        for (auto& [_, store] : stores) {
            if (!store) continue;
            for (const auto& t : store->transfers) {
                if (!t.finished && t.cancel_flag) {
                    t.cancel_flag->store(true, std::memory_order_release);
                }
            }
            store->on_notify = {};
            store->on_path_sync = {};
        }
        stores.clear();
    }
};

std::atomic<std::uint64_t> g_sftp_download_seq{1};

std::string SafeErrorText(const std::string& msg) {
    return msg.empty() ? std::string("SFTP operation failed") : msg;
}

Color SftpAlpha(Color c, float alpha) noexcept {
    c.alpha = alpha;
    return c;
}

std::string FormatByteSize(std::uint64_t bytes) {
    if (bytes < 1024) return std::to_string(bytes) + " B";
    if (bytes < 1024ULL * 1024) return std::to_string(bytes / 1024) + " KB";
    if (bytes < 1024ULL * 1024 * 1024) {
        return std::to_string(bytes / (1024ULL * 1024)) + " MB";
    }
    return std::to_string(bytes / (1024ULL * 1024 * 1024)) + " GB";
}

void RefreshRemoteDir(
    const std::shared_ptr<pssh::SftpClient>& sftp,
    const std::shared_ptr<SftpBrowserStore>& store,
    const TaskScope& tasks,
    std::string target_path) {
    if (!sftp || !store) return;
    const std::uint64_t gen = ++store->request_gen;
    store->initialized = true;
    store->loading = true;
    store->error.clear();
    store->Notify();

    tasks.Launch([sftp, store, gen, target_path = std::move(target_path)]() mutable -> Task<void> {
        std::string resolved = target_path;
        if (resolved.empty() || resolved == ".") {
            auto real_res = co_await sftp->RealPathAsync(".");
            if (real_res.Succeeded() && !real_res.Value().empty()) {
                resolved = std::move(real_res).Value();
            } else {
                resolved = "/";
            }
        }
        auto list_res = co_await sftp->ListDirAsync(resolved);
        if (store->request_gen != gen) {
            co_return;
        }
        if (!list_res.Succeeded()) {
            plog::LogError("sftp", "ListDir failed for " + resolved + ": " + list_res.Error().message);
            store->loading = false;
            store->error = list_res.Error().message;
            store->Notify();
            co_return;
        }
        store->loading = false;
        store->error.clear();
        store->current_path = resolved;
        store->entries = std::move(list_res).Value();
        store->SyncPathInput(resolved);
        store->Notify();
    });
}

void StartUploadFiles(
    const std::shared_ptr<pssh::SftpClient>& sftp,
    const std::shared_ptr<SftpBrowserStore>& store,
    const TaskScope& app_tasks,
    const WindowHandle& window,
    const ToastHandle& toast,
    std::vector<FileReference> files) {
    if (!sftp || !store || files.empty()) return;
    const std::string remote_dir = store->current_path;
    for (const auto& file_ref : files) {
        if (file_ref.Type() != FileType::File) continue;
        const std::string name = file_ref.Name();
        if (!pssh::IsSafeSingleSegmentName(name)) continue;

        auto cancel_flag = std::make_shared<std::atomic<bool>>(false);
        const std::uint64_t tid = store->next_transfer_id++;
        const std::uint64_t total = file_ref.Size().value_or(0);
        store->transfers.push_back(TransferItem{
            .id = tid,
            .name = name,
            .upload = true,
            .transferred = 0,
            .total = total,
            .finished = false,
            .cancel_flag = cancel_flag,
        });
        store->Notify();

        const std::string remote_path = pssh::JoinRemotePath(remote_dir, name);
        plog::LogInfo("sftp", "Uploading " + name + " -> " + remote_path);
        app_tasks.Launch([sftp, store, window, toast, file_ref, remote_path, remote_dir, name, tid, cancel_flag]() -> Task<void> {
            auto res = co_await sftp->UploadFileAsync(
                file_ref,
                remote_path,
                [store, tid](pssh::TransferProgress p) {
                    for (auto& item : store->transfers) {
                        if (item.id == tid) {
                            item.transferred = p.transferred;
                            if (p.total > 0) item.total = p.total;
                            break;
                        }
                    }
                    store->Notify();
                },
                cancel_flag);
            for (auto& item : store->transfers) {
                if (item.id != tid) continue;
                item.finished = true;
                if (res.Succeeded()) {
                    item.transferred = res.Value();
                    if (item.total == 0) item.total = res.Value();
                } else {
                    item.error = SafeErrorText(res.Error().message);
                }
                break;
            }
            store->Notify();
            if (!res.Succeeded()) {
                const std::string err_msg = SafeErrorText(res.Error().message);
                plog::LogError("sftp", "Upload failed for " + remote_path + ": " + err_msg);
                if (window.IsOpen() && !cancel_flag->load(std::memory_order_acquire)) {
                    toast.Show(StringVariant(err_msg));
                }
                co_return;
            }
            plog::LogInfo("sftp", "Upload complete for " + remote_path);
            if (window.IsOpen()) {
                toast.Show(StringVariant::Format(app::strings::toast_sftp_upload_done, name));
            }
            if (store->current_path == remote_dir) {
                const std::uint64_t gen = ++store->request_gen;
                auto list_res = co_await sftp->ListDirAsync(remote_dir);
                if (list_res.Succeeded() && store->request_gen == gen && store->current_path == remote_dir) {
                    store->entries = std::move(list_res).Value();
                    store->Notify();
                }
            }
        });
    }
}

void StartDownloadEntry(
    const std::shared_ptr<pssh::SftpClient>& sftp,
    const std::shared_ptr<SftpBrowserStore>& store,
    const std::shared_ptr<FilePicker>& picker,
    const ApplicationHandle& application,
    const TaskScope& app_tasks,
    const WindowHandle& window,
    const ToastHandle& toast,
    pssh::SftpEntry entry) {
    if (!sftp || !store || !pssh::IsSafeSingleSegmentName(entry.name)) return;
    auto cancel_flag = std::make_shared<std::atomic<bool>>(false);
    const std::uint64_t tid = store->next_transfer_id++;
    const std::uint64_t temp_seq = g_sftp_download_seq.fetch_add(1, std::memory_order_relaxed);
    store->transfers.push_back(TransferItem{
        .id = tid,
        .name = entry.name,
        .upload = false,
        .transferred = 0,
        .total = entry.size,
        .finished = false,
        .cancel_flag = cancel_flag,
    });
    store->Notify();

    plog::LogInfo("sftp", "Downloading " + entry.full_path);
    app_tasks.Launch([sftp, store, picker, application, window, toast, entry = std::move(entry), tid, temp_seq, cancel_flag]() -> Task<void> {
        const AppDirectories dirs = application.Directories();
        (void)co_await dirs.temporary_directory.CreateDirectoriesAsync();
        const File temp_file = dirs.temporary_directory.Child(
            "paniterm-sftp-" + std::to_string(temp_seq) + "-" + entry.name);

        auto res = co_await sftp->DownloadFileAsync(
            entry.full_path,
            temp_file,
            entry.size,
            [store, tid](pssh::TransferProgress p) {
                for (auto& item : store->transfers) {
                    if (item.id == tid) {
                        item.transferred = p.transferred;
                        if (p.total > 0) item.total = p.total;
                        break;
                    }
                }
                store->Notify();
            },
            cancel_flag);

        if (!res.Succeeded()) {
            (void)temp_file.Delete();
            const std::string err_msg = SafeErrorText(res.Error().message);
            plog::LogError("sftp", "Download failed for " + entry.full_path + ": " + err_msg);
            if (window.IsOpen() && !cancel_flag->load(std::memory_order_acquire)) {
                toast.Show(StringVariant(err_msg));
            }
            for (auto& item : store->transfers) {
                if (item.id == tid) {
                    item.finished = true;
                    item.error = err_msg;
                    break;
                }
            }
            store->Notify();
            co_return;
        }

        if (!window.IsOpen() || cancel_flag->load(std::memory_order_acquire)) {
            (void)temp_file.Delete();
            for (auto& item : store->transfers) {
                if (item.id == tid) {
                    item.finished = true;
                    item.error = "Cancelled";
                    break;
                }
            }
            store->Notify();
            co_return;
        }

        bool saved = false;
        if (picker && picker->CanSaveFiles()) {
            saved = co_await picker->SaveFileAsync(
                temp_file,
                SaveFileOptions{.suggested_name = entry.name});
        } else {
            const File downloads_dir = dirs.data_directory.Child("downloads");
            (void)co_await downloads_dir.CreateDirectoriesAsync();
            saved = temp_file.MoveTo(downloads_dir.Child(entry.name), true);
        }
        (void)temp_file.Delete();

        if (!saved) {
            plog::LogWarn("sftp", "Save cancelled or failed for " + entry.full_path);
            if (window.IsOpen()) {
                toast.Show(app::strings::toast_sftp_save_failed);
            }
        } else {
            plog::LogInfo("sftp", "Download saved for " + entry.full_path);
        }

        for (auto& item : store->transfers) {
            if (item.id != tid) continue;
            item.finished = true;
            item.transferred = res.Value();
            if (!saved) item.error = "ERR_SAVE_FAILED";
            break;
        }
        store->Notify();
    });
}

[[huxerui::composable]]
View NewFolderDialogContent(
    DialogContext ctx,
    const std::shared_ptr<pssh::SftpClient>& sftp,
    const std::shared_ptr<SftpBrowserStore>& store,
    const TaskScope& tasks,
    const ToastHandle& toast,
    std::string target_dir) {
    const State<TextEditingValue> name_input = UseState(TextEditingValue{});
    const State<bool> invalid_name = UseState(false);
    auto submit = [ctx, sftp, store, tasks, toast, name_input, invalid_name, target_dir] {
        const std::string name = name_input.Get().text;
        if (!pssh::IsSafeSingleSegmentName(name)) {
            invalid_name = true;
            return;
        }
        (void)ctx.Dismiss();
        const std::string full = pssh::JoinRemotePath(target_dir, name);
        tasks.Launch([sftp, store, tasks, toast, full, target_dir]() -> Task<void> {
            auto mk_res = co_await sftp->MkdirAsync(full);
            if (!mk_res.Succeeded()) {
                const std::string err_msg = SafeErrorText(mk_res.Error().message);
                plog::LogError("sftp", "Mkdir failed for " + full + ": " + err_msg);
                toast.Show(StringVariant(err_msg));
                store->error = err_msg;
                store->Notify();
                co_return;
            }
            plog::LogInfo("sftp", "Created remote directory " + full);
            toast.Show(app::strings::toast_sftp_dir_created);
            if (store->current_path == target_dir) {
                RefreshRemoteDir(sftp, store, tasks, target_dir);
            }
        });
    };

    return DialogScaffold(
        DialogHeader(app::strings::sftp_mkdir, [ctx] { (void)ctx.Dismiss(); }, {}, IconGlyph::Folder),
        Column {
            TextField(name_input.Get())
                .Placeholder(app::strings::sftp_folder_name)
                .Variant(TextFieldVariant::Outlined)
                .OnChanged([name_input, invalid_name](const TextEditingValue& v) {
                    invalid_name = false;
                    name_input = v;
                })
                .OnSubmitted(submit),
            invalid_name.Get()
                ? View(Text(app::strings::sftp_invalid_name)
                           .Style({Font::System(12.0F), UseTheme().colors.error}))
                : View{},
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        DialogActionsBar({
            ActionButton(app::strings::action_cancel, [ctx] { (void)ctx.Dismiss(); }, ActionTone::Ghost),
            ActionButton(app::strings::sftp_mkdir, submit, ActionTone::Primary),
        }),
        DialogSize::Compact);
}

[[huxerui::composable]]
View RenameEntryDialogContent(
    DialogContext ctx,
    const std::shared_ptr<pssh::SftpClient>& sftp,
    const std::shared_ptr<SftpBrowserStore>& store,
    const TaskScope& tasks,
    const ToastHandle& toast,
    pssh::SftpEntry entry) {
    const State<TextEditingValue> name_input = UseState(TextEditingValue::FromText(entry.name));
    const State<bool> invalid_name = UseState(false);
    // 重命名目标父目录固定取原路径的父目录，防止后台目录刷新引发跨目录移动
    const std::string parent_dir = pssh::ParentRemotePath(entry.full_path);
    auto submit = [ctx, sftp, store, tasks, toast, name_input, invalid_name, entry, parent_dir] {
        const std::string next_name = name_input.Get().text;
        if (!pssh::IsSafeSingleSegmentName(next_name)) {
            invalid_name = true;
            return;
        }
        if (next_name == entry.name) {
            (void)ctx.Dismiss();
            return;
        }
        (void)ctx.Dismiss();
        const std::string target = pssh::JoinRemotePath(parent_dir, next_name);
        tasks.Launch([sftp, store, tasks, toast, old_path = entry.full_path, target, parent_dir]() -> Task<void> {
            auto mv_res = co_await sftp->RenameAsync(old_path, target);
            if (!mv_res.Succeeded()) {
                const std::string err_msg = SafeErrorText(mv_res.Error().message);
                plog::LogError("sftp", "Rename failed for " + old_path + ": " + err_msg);
                toast.Show(StringVariant(err_msg));
                store->error = err_msg;
                store->Notify();
                co_return;
            }
            plog::LogInfo("sftp", "Renamed " + old_path + " -> " + target);
            toast.Show(app::strings::toast_sftp_renamed);
            if (store->current_path == parent_dir) {
                RefreshRemoteDir(sftp, store, tasks, parent_dir);
            }
        });
    };

    return DialogScaffold(
        DialogHeader(app::strings::sftp_rename, [ctx] { (void)ctx.Dismiss(); }, {}, IconGlyph::Edit),
        Column {
            TextField(name_input.Get())
                .Placeholder(app::strings::sftp_rename_placeholder)
                .Variant(TextFieldVariant::Outlined)
                .OnChanged([name_input, invalid_name](const TextEditingValue& v) {
                    invalid_name = false;
                    name_input = v;
                })
                .OnSubmitted(submit),
            invalid_name.Get()
                ? View(Text(app::strings::sftp_invalid_name)
                           .Style({Font::System(12.0F), UseTheme().colors.error}))
                : View{},
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        DialogActionsBar({
            ActionButton(app::strings::action_cancel, [ctx] { (void)ctx.Dismiss(); }, ActionTone::Ghost),
            ActionButton(app::strings::sftp_rename, submit, ActionTone::Primary),
        }),
        DialogSize::Compact);
}

void PromptNewFolder(
    const DialogHandle& dialogs,
    const std::shared_ptr<pssh::SftpClient>& sftp,
    const std::shared_ptr<SftpBrowserStore>& store,
    const TaskScope& tasks,
    const ToastHandle& toast) {
    if (!sftp || !store) return;
    const std::string target_dir = store->current_path;
    dialogs.Show([sftp, store, tasks, toast, target_dir](DialogContext ctx) -> View {
        return NewFolderDialogContent(ctx, sftp, store, tasks, toast, target_dir);
    });
}

void PromptRenameEntry(
    const DialogHandle& dialogs,
    const std::shared_ptr<pssh::SftpClient>& sftp,
    const std::shared_ptr<SftpBrowserStore>& store,
    const TaskScope& tasks,
    const ToastHandle& toast,
    pssh::SftpEntry entry) {
    if (!sftp || !store) return;
    dialogs.Show([sftp, store, tasks, toast, entry = std::move(entry)](DialogContext ctx) -> View {
        return RenameEntryDialogContent(ctx, sftp, store, tasks, toast, entry);
    });
}

[[huxerui::composable]]
export View SftpPanel(
    ps::TabId tab_id,
    std::shared_ptr<pssh::SftpClient> sftp,
    std::string initial_path = ".") {
    const ThemeSpec& theme = UseTheme();
    const ColorScheme& colors = theme.colors;
    const PanitermPalette pal = BuildPanitermPalette(theme.brightness);
    const auto registry = UseService<SftpStoreRegistry>();
    const std::shared_ptr<SftpBrowserStore> store = registry->GetOrCreate(tab_id);
    const State<std::uint64_t> rev = UseState(std::uint64_t{0});
    const State<TextEditingValue> path_input =
        UseState(TextEditingValue::FromText(store->current_path.empty() ? std::string(".") : store->current_path));
    const TaskScope tasks = UseTaskScope();
    const TaskScope app_tasks = UseApplicationTaskScope();
    const WindowHandle window = UseWindow();
    const DialogHandle dialogs = UseDialog();
    const ToastHandle toast = UseToast();
    const ApplicationHandle application = UseApplication();
    const std::shared_ptr<FilePicker> picker = UseService<FilePicker>();

    (void)rev.Get();

    Lifecycle([sftp, store, rev, path_input, tasks, start_dir = std::move(initial_path)] {
        store->on_notify = [rev] {
            rev.Update([](std::uint64_t& n) { ++n; });
        };
        store->on_path_sync = [path_input](const std::string& p) {
            path_input = TextEditingValue::FromText(p);
        };
        if (!store->initialized || store->loading) {
            const std::string target = store->initialized
                ? store->current_path
                : (start_dir.empty() ? std::string(".") : start_dir);
            RefreshRemoteDir(sftp, store, tasks, target);
        } else {
            path_input = TextEditingValue::FromText(store->current_path);
        }
        return [store] {
            store->loading = false;
            store->on_notify = {};
            store->on_path_sync = {};
        };
    }, tab_id);

    const SftpBrowserStore& cur = *store;

    std::vector<View> entry_rows;
    for (const auto& entry : cur.entries) {
        const bool is_dir = entry.kind == pssh::SftpEntryKind::Directory;
        const bool is_file = entry.kind == pssh::SftpEntryKind::File;
        const bool is_link = entry.kind == pssh::SftpEntryKind::Symlink;
        const StringVariant badge = is_dir
            ? StringVariant(app::strings::sftp_dir_badge)
            : (is_file ? StringVariant(FormatByteSize(entry.size))
                       : StringVariant(app::strings::sftp_link_badge));

        View row_label = Row {
            GlyphIcon(
                is_dir ? IconGlyph::Folder : IconGlyph::File,
                15.0F,
                is_dir ? colors.primary : (is_link ? pal.accent_cyan : colors.on_surface_variant)),
            Text(entry.name)
                .Style({Font::System(12.5F).WithWeight(is_dir ? FontWeight::Medium : FontWeight::Regular),
                        colors.on_surface})
                .LineLimit(1)
                .With(Grow(1.0F)),
            Text(badge)
                .Style({Font::Monospace(10.5F), colors.on_surface_variant}),
        }.With(
            Grow(1.0F),
            Padding(EdgeInsets::Symmetric(8.0F, 6.0F)),
            Spacing(8.0F),
            CrossAlign(CrossAxisAlignment::Center),
            CornerRadius(6.0F),
            Indication{
                .geometry = IndicationGeometry{.clip_corner_radii = CornerRadii{6.0F}},
                .hover = IndicationLayer{
                    .fill = SftpAlpha(colors.on_surface, 0.06F),
                    .placement = IndicationPlacement::BehindContent,
                },
                .press = IndicationLayer{
                    .fill = SftpAlpha(colors.on_surface, 0.12F),
                    .placement = IndicationPlacement::BehindContent,
                },
            });
        if (is_dir || is_link) {
            row_label = std::move(row_label).OnClick(
                [sftp, store, tasks, full = entry.full_path] {
                    RefreshRemoteDir(sftp, store, tasks, full);
                });
        }

        entry_rows.push_back(Row {
            std::move(row_label),
            (is_file || is_link)
                ? IconActionButton(
                      IconGlyph::Download,
                      app::strings::sftp_download,
                      [sftp, store, picker, application, app_tasks, window, toast, entry] {
                          StartDownloadEntry(sftp, store, picker, application, app_tasks, window, toast, entry);
                      },
                      IconButtonSize::Compact)
                : View{},
            IconActionButton(
                IconGlyph::Edit,
                app::strings::sftp_rename,
                [dialogs, sftp, store, tasks, toast, entry] {
                    PromptRenameEntry(dialogs, sftp, store, tasks, toast, entry);
                },
                IconButtonSize::Compact),
            IconActionButton(
                IconGlyph::Delete,
                app::strings::action_delete,
                [dialogs, sftp, store, tasks, toast, entry, current_dir = cur.current_path] {
                    ShowConfirmDialog(
                        dialogs,
                        app::strings::confirm_delete_remote_title,
                        entry.full_path,
                        app::strings::action_delete,
                        app::strings::action_cancel,
                        [sftp, store, tasks, toast, entry, current_dir] {
                            tasks.Launch([sftp, store, tasks, toast, entry, current_dir]() -> Task<void> {
                                auto rm_res = co_await sftp->RemoveAsync(
                                    entry.full_path, entry.kind == pssh::SftpEntryKind::Directory);
                                if (!rm_res.Succeeded()) {
                                    const std::string err_msg = SafeErrorText(rm_res.Error().message);
                                    plog::LogError("sftp", "Remove failed for " + entry.full_path + ": " + err_msg);
                                    toast.Show(StringVariant(err_msg));
                                    store->error = err_msg;
                                    store->Notify();
                                    co_return;
                                }
                                plog::LogInfo("sftp", "Removed remote entry " + entry.full_path);
                                toast.Show(app::strings::toast_sftp_deleted);
                                if (store->current_path == current_dir) {
                                    RefreshRemoteDir(sftp, store, tasks, current_dir);
                                }
                            });
                        },
                        true);
                },
                IconButtonSize::Compact,
                false,
                true,
                true),
        }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Center)).Key(entry.full_path));
    }

    std::vector<View> transfer_rows;
    for (const auto& t : cur.transfers) {
        StringVariant status_text;
        if (t.error == "ERR_SAVE_FAILED") {
            status_text = StringVariant(app::strings::sftp_save_failed);
        } else if (!t.error.empty()) {
            status_text = StringVariant(t.error);
        } else if (t.finished) {
            status_text = StringVariant::Format(app::strings::sftp_done_fmt, FormatByteSize(t.transferred));
        } else if (t.total > 0) {
            status_text = StringVariant(FormatByteSize(t.transferred) + " / " + FormatByteSize(t.total));
        } else {
            status_text = StringVariant(FormatByteSize(t.transferred));
        }

        const Color dir_col = !t.error.empty()
            ? colors.error
            : (t.finished ? pal.success : colors.primary);

        transfer_rows.push_back(Row {
            GlyphIcon(t.upload ? IconGlyph::Upload : IconGlyph::Download, 13.0F, dir_col),
            Text(t.name)
                .Style({Font::System(12.0F), colors.on_surface})
                .LineLimit(1)
                .With(Grow(1.0F)),
            Text(std::move(status_text))
                .Style({Font::Monospace(10.5F), t.error.empty() ? colors.on_surface_variant : colors.error}),
            (!t.finished && t.cancel_flag)
                ? IconActionButton(
                      IconGlyph::Close,
                      app::strings::sftp_cancel,
                      [flag = t.cancel_flag] {
                          flag->store(true, std::memory_order_release);
                      },
                      IconButtonSize::Compact)
                : View{},
        }.With(
            Padding(EdgeInsets::Symmetric(8.0F, 5.0F)),
            Spacing(6.0F),
            CrossAlign(CrossAxisAlignment::Center),
            CornerRadius(6.0F),
            Background(colors.surface_container))
         .Key(t.id));
    }

    return Column {
        Row {
            GlyphIcon(IconGlyph::Sftp, 15.0F, pal.accent_cyan),
            Text(app::strings::sftp_title)
                .Style({Font::System(13.5F).WithWeight(FontWeight::SemiBold), colors.on_surface})
                .With(Grow(1.0F)),
            IconActionButton(
                IconGlyph::Up,
                app::strings::sftp_up,
                [sftp, store, tasks, cur_path = cur.current_path] {
                    RefreshRemoteDir(sftp, store, tasks, pssh::ParentRemotePath(cur_path));
                },
                IconButtonSize::Compact),
            IconActionButton(
                IconGlyph::Refresh,
                app::strings::sftp_refresh,
                [sftp, store, tasks, cur_path = cur.current_path] {
                    RefreshRemoteDir(sftp, store, tasks, cur_path);
                },
                IconButtonSize::Compact),
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
        Row {
            TextField(path_input.Get())
                .Variant(TextFieldVariant::Outlined)
                .OnChanged([path_input](const TextEditingValue& v) mutable { path_input = v; })
                .OnSubmitted([sftp, store, path_input, tasks]() {
                    RefreshRemoteDir(sftp, store, tasks, path_input.Get().text);
                })
                .With(Grow(1.0F)),
        },
        Flow {
            ActionButton(
                app::strings::sftp_upload,
                [picker, sftp, store, app_tasks, tasks, window, toast] {
                    if (!picker || !picker->CanOpenFiles()) return;
                    tasks.Launch([picker, sftp, store, app_tasks, window, toast]() -> Task<void> {
                        auto picked = co_await picker->OpenFilesAsync();
                        StartUploadFiles(sftp, store, app_tasks, window, toast, std::move(picked));
                    });
                },
                ActionTone::Primary),
            ActionButton(
                app::strings::sftp_mkdir,
                [dialogs, sftp, store, tasks, toast] {
                    PromptNewFolder(dialogs, sftp, store, tasks, toast);
                },
                ActionTone::Secondary),
        }.With(Spacing(8.0F)),
        !cur.error.empty()
            ? View(Text(cur.error).Style({Font::System(12.0F), colors.error}))
            : View{},
        Text(app::strings::sftp_drop_hint)
            .Style({Font::System(11.0F), colors.on_surface_variant}),
        ScrollPane(
            Column(std::move(entry_rows)).With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)),
            400.0F)
            .With(Grow(1.0F)),
        Divider(),
        Row {
            Text(app::strings::sftp_transfers)
                .Style({Font::System(11.5F).WithWeight(FontWeight::SemiBold), colors.on_surface_variant})
                .With(Grow(1.0F)),
            IconActionButton(
                IconGlyph::Delete,
                app::strings::sftp_clear_done,
                [store] {
                    std::erase_if(store->transfers, [](const TransferItem& item) { return item.finished; });
                    store->Notify();
                },
                IconButtonSize::Compact),
        }.With(CrossAlign(CrossAxisAlignment::Center)),
        ScrollPane(
            Column(std::move(transfer_rows)).With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)),
            120.0F)
            .With(Frame{.height = 120.0F}),
    }
        .With(
            Grow(1.0F),
            Padding(EdgeInsets::All(12.0F)),
            Spacing(8.0F),
            CrossAlign(CrossAxisAlignment::Stretch),
            Background(colors.surface_container_low),
            FileDropTarget::Accepts())
        .On<FileDropEvents::Dropped>([sftp, store, app_tasks, window, toast](
                                         const std::vector<FileReference>& files, const FileDropEvent&) {
            StartUploadFiles(sftp, store, app_tasks, window, toast, files);
        });
}

} // namespace paniterm::ui
