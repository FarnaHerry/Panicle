export module paniterm.ui.sftp;

import std;
import huxerui;
import app.resources;
import paniterm.ssh;
import paniterm.workspace;

using namespace huxerui;
namespace pssh = paniterm::ssh;
namespace ps = paniterm::session;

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

struct SftpBrowserState {
    std::string current_path = ".";
    std::vector<pssh::SftpEntry> entries;
    bool loading = false;
    std::string error;
    std::uint64_t next_transfer_id = 1;
    std::vector<TransferItem> transfers;
};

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
    State<SftpBrowserState> state,
    State<TextEditingValue> path_input,
    const TaskScope& tasks,
    std::string target_path) {
    if (!sftp) return;
    state.Update([](SftpBrowserState& s) {
        s.loading = true;
        s.error.clear();
    });
    tasks.Launch([sftp, state, path_input, target_path = std::move(target_path)]() mutable -> Task<void> {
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
        if (!list_res.Succeeded()) {
            state.Update([err = list_res.Error().message](SftpBrowserState& s) {
                s.loading = false;
                s.error = err;
            });
            co_return;
        }
        path_input.Update([resolved](TextEditingValue& v) { v.text = resolved; });
        state.Update([resolved, entries = std::move(list_res).Value()](SftpBrowserState& s) mutable {
            s.loading = false;
            s.error.clear();
            s.current_path = std::move(resolved);
            s.entries = std::move(entries);
        });
    });
}

void StartUploadFiles(
    const std::shared_ptr<pssh::SftpClient>& sftp,
    State<SftpBrowserState> state,
    State<TextEditingValue> path_input,
    const TaskScope& app_tasks,
    std::vector<FileReference> files) {
    if (!sftp || files.empty()) return;
    const std::string remote_dir = state.Get().current_path;
    for (const auto& file_ref : files) {
        if (file_ref.Type() != FileType::File) continue;
        const std::string name = file_ref.Name();
        if (!pssh::IsSafeSingleSegmentName(name)) continue;

        auto cancel_flag = std::make_shared<std::atomic<bool>>(false);
        std::uint64_t tid = 0;
        const std::uint64_t total = file_ref.Size().value_or(0);
        state.Update([&tid, name, total, cancel_flag](SftpBrowserState& s) {
            tid = s.next_transfer_id++;
            s.transfers.push_back(TransferItem{
                .id = tid,
                .name = name,
                .upload = true,
                .transferred = 0,
                .total = total,
                .finished = false,
                .cancel_flag = cancel_flag,
            });
        });

        const std::string remote_path = pssh::JoinRemotePath(remote_dir, name);
        app_tasks.Launch([sftp, state, path_input, file_ref, remote_path, remote_dir, tid, cancel_flag]() -> Task<void> {
            auto res = co_await sftp->UploadFileAsync(
                file_ref,
                remote_path,
                [state, tid](pssh::TransferProgress p) {
                    state.Update([tid, p](SftpBrowserState& s) {
                        for (auto& item : s.transfers) {
                            if (item.id == tid) {
                                item.transferred = p.transferred;
                                if (p.total > 0) item.total = p.total;
                                break;
                            }
                        }
                    });
                },
                cancel_flag);
            state.Update([tid, &res](SftpBrowserState& s) {
                for (auto& item : s.transfers) {
                    if (item.id != tid) continue;
                    item.finished = true;
                    if (res.Succeeded()) {
                        item.transferred = res.Value();
                        if (item.total == 0) item.total = res.Value();
                    } else {
                        item.error = res.Error().message;
                    }
                    break;
                }
            });
            if (res.Succeeded() && state.Get().current_path == remote_dir) {
                auto list_res = co_await sftp->ListDirAsync(remote_dir);
                if (list_res.Succeeded()) {
                    state.Update([entries = std::move(list_res).Value()](SftpBrowserState& s) mutable {
                        s.entries = std::move(entries);
                    });
                }
            }
        });
    }
}

void StartDownloadEntry(
    const std::shared_ptr<pssh::SftpClient>& sftp,
    State<SftpBrowserState> state,
    const std::shared_ptr<FilePicker>& picker,
    const ApplicationHandle& application,
    const TaskScope& app_tasks,
    pssh::SftpEntry entry) {
    if (!sftp || !pssh::IsSafeSingleSegmentName(entry.name)) return;
    auto cancel_flag = std::make_shared<std::atomic<bool>>(false);
    std::uint64_t tid = 0;
    state.Update([&tid, &entry, cancel_flag](SftpBrowserState& s) {
        tid = s.next_transfer_id++;
        s.transfers.push_back(TransferItem{
            .id = tid,
            .name = entry.name,
            .upload = false,
            .transferred = 0,
            .total = entry.size,
            .finished = false,
            .cancel_flag = cancel_flag,
        });
    });

    app_tasks.Launch([sftp, state, picker, application, entry = std::move(entry), tid, cancel_flag]() -> Task<void> {
        const AppDirectories dirs = application.Directories();
        (void)co_await dirs.temporary_directory.CreateDirectoriesAsync();
        const File temp_file = dirs.temporary_directory.Child("paniterm-sftp-" + std::to_string(tid) + "-" + entry.name);

        auto res = co_await sftp->DownloadFileAsync(
            entry.full_path,
            temp_file,
            entry.size,
            [state, tid](pssh::TransferProgress p) {
                state.Update([tid, p](SftpBrowserState& s) {
                    for (auto& item : s.transfers) {
                        if (item.id == tid) {
                            item.transferred = p.transferred;
                            if (p.total > 0) item.total = p.total;
                            break;
                        }
                    }
                });
            },
            cancel_flag);

        if (!res.Succeeded()) {
            (void)temp_file.Delete();
            state.Update([tid, err = res.Error().message](SftpBrowserState& s) {
                for (auto& item : s.transfers) {
                    if (item.id == tid) {
                        item.finished = true;
                        item.error = err;
                        break;
                    }
                }
            });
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

        state.Update([tid, saved, bytes = res.Value()](SftpBrowserState& s) {
            for (auto& item : s.transfers) {
                if (item.id != tid) continue;
                item.finished = true;
                item.transferred = bytes;
                if (!saved) item.error = "ERR_SAVE_FAILED";
                break;
            }
        });
    });
}

[[huxerui::composable]]
View NewFolderDialogContent(
    DialogContext ctx,
    const std::shared_ptr<pssh::SftpClient>& sftp,
    State<SftpBrowserState> state,
    const TaskScope& tasks) {
    const ThemeSpec& theme = UseTheme();
    const State<TextEditingValue> name_input = UseState(TextEditingValue{});
    const std::string current_dir = state.Get().current_path;
    return Column {
        Text(app::strings::sftp_mkdir, TextRole::Title),
        TextField(name_input)
            .Placeholder(app::strings::sftp_folder_name)
            .Variant(TextFieldVariant::Outlined)
            .OnChanged([name_input](const TextEditingValue& v) mutable { name_input = v; }),
        Row {
            Spacer().With(Grow(1.0F)),
            Button(app::strings::sftp_cancel).OnClick([ctx] { (void)ctx.Dismiss(); }),
            Button(app::strings::sftp_mkdir).OnClick([ctx, sftp, state, tasks, name_input, current_dir] {
                const std::string name = name_input.Get().text;
                if (!pssh::IsSafeSingleSegmentName(name)) return;
                (void)ctx.Dismiss();
                const std::string full = pssh::JoinRemotePath(current_dir, name);
                tasks.Launch([sftp, state, full, current_dir]() -> Task<void> {
                    auto mk_res = co_await sftp->MkdirAsync(full);
                    if (!mk_res.Succeeded()) {
                        state.Update([err = mk_res.Error().message](SftpBrowserState& s) { s.error = err; });
                        co_return;
                    }
                    auto list_res = co_await sftp->ListDirAsync(current_dir);
                    if (list_res.Succeeded()) {
                        state.Update([entries = std::move(list_res).Value()](SftpBrowserState& s) mutable {
                            s.entries = std::move(entries);
                        });
                    }
                });
            }),
        }.With(Spacing(theme.spacing.small)),
    }.With(Padding(theme.spacing.large), Spacing(theme.spacing.medium), CrossAlign(CrossAxisAlignment::Stretch));
}

void PromptNewFolder(
    const DialogHandle& dialogs,
    const std::shared_ptr<pssh::SftpClient>& sftp,
    State<SftpBrowserState> state,
    const TaskScope& tasks) {
    if (!sftp) return;
    dialogs.Show([sftp, state, tasks](DialogContext ctx) -> View {
        return NewFolderDialogContent(ctx, sftp, state, tasks);
    });
}

[[huxerui::composable]]
export View SftpPanel(
    ps::TabId tab_id,
    std::shared_ptr<pssh::SftpClient> sftp,
    std::string initial_path = ".") {
    const ThemeSpec& theme = UseTheme();
    const ColorScheme& colors = theme.colors;
    const State<SftpBrowserState> state = UseState(SftpBrowserState{});
    const State<TextEditingValue> path_input = UseState(TextEditingValue{.text = "."});
    const TaskScope tasks = UseTaskScope();
    const TaskScope app_tasks = UseApplicationTaskScope();
    const DialogHandle dialogs = UseDialog();
    const ApplicationHandle application = UseApplication();
    const std::shared_ptr<FilePicker> picker = UseService<FilePicker>();

    Lifecycle([sftp, state, path_input, tasks, start_dir = std::move(initial_path)] {
        RefreshRemoteDir(
            sftp, state, path_input, tasks, start_dir.empty() ? std::string(".") : start_dir);
        return [] {};
    }, tab_id);

    const SftpBrowserState& cur = state;

    std::vector<View> entry_rows;
    for (const auto& entry : cur.entries) {
        const bool is_dir = entry.kind == pssh::SftpEntryKind::Directory;
        const bool is_file = entry.kind == pssh::SftpEntryKind::File;
        const std::string tag = is_dir ? "[DIR]" : (is_file ? FormatByteSize(entry.size) : "[LNK]");
        entry_rows.push_back(Row {
            Button(entry.name)
                .OnClick([is_dir, sftp, state, path_input, tasks, full = entry.full_path] {
                    if (is_dir) RefreshRemoteDir(sftp, state, path_input, tasks, full);
                })
                .With(Grow(1.0F)),
            Text(tag).Style({Font::Monospace(11.0F), colors.on_surface_variant}),
            is_file
                ? View(IconButton(app::images::icon_download, app::strings::sftp_download)
                           .With(Tooltip(app::strings::sftp_download))
                           .OnClick([sftp, state, picker, application, app_tasks, entry] {
                               StartDownloadEntry(sftp, state, picker, application, app_tasks, entry);
                           }))
                : View{},
            IconButton(app::images::icon_delete, app::strings::action_delete)
                .With(Tooltip(app::strings::action_delete))
                .OnClick([dialogs, sftp, state, tasks, entry, current_dir = cur.current_path] {
                    dialogs.Show(
                        app::strings::action_delete,
                        entry.full_path,
                        app::strings::action_delete,
                        app::strings::sftp_cancel,
                        [sftp, state, tasks, entry, current_dir] {
                            tasks.Launch([sftp, state, entry, current_dir]() -> Task<void> {
                                auto rm_res = co_await sftp->RemoveAsync(
                                    entry.full_path, entry.kind == pssh::SftpEntryKind::Directory);
                                if (!rm_res.Succeeded()) {
                                    state.Update([err = rm_res.Error().message](SftpBrowserState& s) {
                                        s.error = err;
                                    });
                                    co_return;
                                }
                                auto list_res = co_await sftp->ListDirAsync(current_dir);
                                if (list_res.Succeeded()) {
                                    state.Update([entries = std::move(list_res).Value()](SftpBrowserState& s) mutable {
                                        s.entries = std::move(entries);
                                    });
                                }
                            });
                        });
                }),
        }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)).Key(entry.full_path));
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

        transfer_rows.push_back(Row {
            Text(std::string(t.upload ? "↑ " : "↓ ") + t.name).LineLimit(1).With(Grow(1.0F)),
            Text(std::move(status_text))
                .Style({Font::Monospace(11.0F), t.error.empty() ? colors.on_surface_variant : colors.error}),
            (!t.finished && t.cancel_flag)
                ? View(IconButton(app::images::icon_close, app::strings::sftp_cancel)
                           .With(Tooltip(app::strings::sftp_cancel))
                           .OnClick([flag = t.cancel_flag] {
                               flag->store(true, std::memory_order_release);
                           }))
                : View{},
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)).Key(t.id));
    }

    return Column {
        Row {
            Text(app::strings::sftp_title, TextRole::Title).With(Grow(1.0F)),
            IconButton(app::images::icon_up, app::strings::sftp_up)
                .With(Tooltip(app::strings::sftp_up))
                .OnClick([sftp, state, path_input, tasks, cur_path = cur.current_path] {
                    RefreshRemoteDir(sftp, state, path_input, tasks, pssh::ParentRemotePath(cur_path));
                }),
            IconButton(app::images::icon_refresh, app::strings::sftp_refresh)
                .With(Tooltip(app::strings::sftp_refresh))
                .OnClick([sftp, state, path_input, tasks, cur_path = cur.current_path] {
                    RefreshRemoteDir(sftp, state, path_input, tasks, cur_path);
                }),
        }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)),
        Row {
            TextField(path_input.Get())
                .Variant(TextFieldVariant::Outlined)
                .OnChanged([path_input](const TextEditingValue& v) mutable { path_input = v; })
                .OnSubmitted([sftp, state, path_input, tasks]() {
                    RefreshRemoteDir(sftp, state, path_input, tasks, path_input.Get().text);
                })
                .With(Grow(1.0F)),
        },
        Flow {
            Chip(app::images::icon_upload, app::strings::sftp_upload, false)
                .OnChanged([picker, sftp, state, path_input, app_tasks, tasks](bool) {
                    if (!picker || !picker->CanOpenFiles()) return;
                    tasks.Launch([picker, sftp, state, path_input, app_tasks]() -> Task<void> {
                        auto picked = co_await picker->OpenFilesAsync();
                        StartUploadFiles(sftp, state, path_input, app_tasks, std::move(picked));
                    });
                }),
            Chip(app::images::icon_folder_add, app::strings::sftp_mkdir, false)
                .OnChanged([dialogs, sftp, state, tasks](bool) {
                    PromptNewFolder(dialogs, sftp, state, tasks);
                }),
        }.With(Spacing(theme.spacing.small)),
        !cur.error.empty()
            ? View(Text(cur.error).Style({Font::System(12.0F), colors.error}))
            : View{},
        Text(app::strings::sftp_drop_hint)
            .Style({Font::System(11.0F), colors.on_surface_variant}),
        ScrollView(Column(std::move(entry_rows)).With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)))
            .With(Grow(1.0F), ScrollBar{}),
        Divider(),
        Row {
            Text(app::strings::sftp_transfers, TextRole::Label).With(Grow(1.0F)),
            IconButton(app::images::icon_delete, app::strings::sftp_clear_done)
                .With(Tooltip(app::strings::sftp_clear_done))
                .OnClick([state] {
                    state.Update([](SftpBrowserState& s) {
                        std::erase_if(s.transfers, [](const TransferItem& item) { return item.finished; });
                    });
                }),
        }.With(CrossAlign(CrossAxisAlignment::Center)),
        ScrollView(Column(std::move(transfer_rows)).With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)))
            .With(Frame{.height = 120.0F}, ScrollBar{}),
    }
        .With(
            Grow(1.0F),
            Padding(theme.spacing.medium),
            Spacing(theme.spacing.small),
            CrossAlign(CrossAxisAlignment::Stretch),
            Background(colors.surface_container_low),
            FileDropTarget::Accepts())
        .On<FileDropEvents::Dropped>([sftp, state, path_input, app_tasks](
                                         const std::vector<FileReference>& files, const FileDropEvent&) {
            StartUploadFiles(sftp, state, path_input, app_tasks, files);
        });
}

} // namespace paniterm::ui
