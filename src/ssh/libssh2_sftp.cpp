module;

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif
#include <libssh2.h>
#include <libssh2_sftp.h>

module paniterm.ssh.state;

import std;
import asio;
import mcpplibs.os;
import huxerui;
import huxerui.terminal;
import paniterm.ssh;

namespace paniterm::ssh::detail {

namespace ht = huxerui::terminal;

namespace {

constexpr std::size_t kSftpChunkBytes = 32 * 1024;
std::atomic<std::uint64_t> g_part_seq{1};

inline LIBSSH2_SESSION* Raw(OpaqueSession* s) noexcept { return reinterpret_cast<LIBSSH2_SESSION*>(s); }
inline LIBSSH2_SFTP* Raw(OpaqueSftp* s) noexcept { return reinterpret_cast<LIBSSH2_SFTP*>(s); }
inline OpaqueSftp* Wrap(LIBSSH2_SFTP* s) noexcept { return reinterpret_cast<OpaqueSftp*>(s); }

ht::TerminalError MakeSftpError(
    ht::TerminalErrorCode code,
    std::string_view prefix,
    const std::shared_ptr<SshConnectionState>& state) {
    std::string detail = LastSessionError(state->session);
    if (state->sftp != nullptr) {
        const unsigned long sftp_err = libssh2_sftp_last_error(Raw(state->sftp));
        if (sftp_err != 0) {
            detail += " (sftp code " + std::to_string(sftp_err) + ")";
        }
    }
    return ht::TerminalError{
        .code = code,
        .message = std::string(prefix) + ": " + detail,
    };
}

bool EnsureSftpSubsystem(const std::shared_ptr<SshConnectionState>& state, std::string& error_out) {
    if (state->sftp != nullptr) return true;
    if (state->session == nullptr || state->session_closed || state->sftp_closed) {
        error_out = "SSH session is closed";
        return false;
    }
    LIBSSH2_SFTP* handle = libssh2_sftp_init(Raw(state->session));
    if (handle != nullptr) {
        state->sftp = Wrap(handle);
        return true;
    }
    if (libssh2_session_last_errno(Raw(state->session)) == LIBSSH2_ERROR_EAGAIN) {
        return false;
    }
    error_out = "Failed to initialize SFTP subsystem: " + LastSessionError(state->session);
    return false;
}

template <class T>
huxerui::Task<ht::TerminalResult<T>> RunSftpStep(
    const std::shared_ptr<SshConnectionState>& state,
    std::function<bool(const std::shared_ptr<SshConnectionState>&, huxerui::CallbackCompletion<ht::TerminalResult<T>>&)> step,
    std::function<void(const std::shared_ptr<SshConnectionState>&)> on_abort = {}) {
    co_return co_await huxerui::AwaitCallback<ht::TerminalResult<T>>(
        [state, step = std::move(step), on_abort = std::move(on_abort)](
            huxerui::CallbackCompletion<ht::TerminalResult<T>> done) mutable {
            state->PostToWorkerOrRunStopped(
                [state, step = std::move(step), on_abort = std::move(on_abort),
                 done = std::move(done)](bool running) mutable {
                    if (!running || state->session_closed.load(std::memory_order_acquire) ||
                        state->sftp_closed || state->session == nullptr) {
                        if (running && on_abort) on_abort(state);
                        done.Complete(ht::TerminalResult<T>::Failure({
                            .code = ht::TerminalErrorCode::Closed,
                            .message = "SFTP session is closed",
                        }));
                        return;
                    }
                    auto shared_done =
                        std::make_shared<huxerui::CallbackCompletion<ht::TerminalResult<T>>>(std::move(done));
                    auto shared_step = std::make_shared<decltype(step)>(std::move(step));
                    auto shared_abort = std::make_shared<decltype(on_abort)>(std::move(on_abort));
                    auto settled = std::make_shared<std::atomic<bool>>(false);

                    QueuedSftpTask task;
                    task.run = [state, shared_step, shared_done, shared_abort, settled]() -> bool {
                        if (settled->load(std::memory_order_acquire)) return true;
                        if (state->session_closed.load(std::memory_order_acquire) ||
                            state->sftp_closed || state->session == nullptr) {
                            if (!settled->exchange(true, std::memory_order_acq_rel)) {
                                if (*shared_abort) (*shared_abort)(state);
                                shared_done->Complete(ht::TerminalResult<T>::Failure({
                                    .code = ht::TerminalErrorCode::Closed,
                                    .message = "SFTP session is closed",
                                }));
                            }
                            return true;
                        }
                        std::string init_err;
                        if (!EnsureSftpSubsystem(state, init_err)) {
                            if (!init_err.empty()) {
                                if (!settled->exchange(true, std::memory_order_acq_rel)) {
                                    if (*shared_abort) (*shared_abort)(state);
                                    shared_done->Complete(ht::TerminalResult<T>::Failure({
                                        .code = ht::TerminalErrorCode::IoFailed,
                                        .message = std::move(init_err),
                                    }));
                                }
                                return true;
                            }
                            return false;
                        }
                        const bool finished = (*shared_step)(state, *shared_done);
                        if (finished) {
                            settled->store(true, std::memory_order_release);
                        }
                        return finished;
                    };
                    task.fail = [state, shared_done, shared_abort, settled](ht::TerminalError err) {
                        if (!settled->exchange(true, std::memory_order_acq_rel)) {
                            if (*shared_abort) (*shared_abort)(state);
                            shared_done->Complete(ht::TerminalResult<T>::Failure(std::move(err)));
                        }
                    };
                    state->sftp_tasks.push_back(std::move(task));
                    state->Pump();
                });
            return std::function<void()>{};
        });
}

SftpEntryKind ClassifyAttrs(const LIBSSH2_SFTP_ATTRIBUTES& attrs) {
    if ((attrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) == 0) return SftpEntryKind::Other;
    if (LIBSSH2_SFTP_S_ISDIR(attrs.permissions)) return SftpEntryKind::Directory;
    if (LIBSSH2_SFTP_S_ISREG(attrs.permissions)) return SftpEntryKind::File;
    if (LIBSSH2_SFTP_S_ISLNK(attrs.permissions)) return SftpEntryKind::Symlink;
    return SftpEntryKind::Other;
}

class Libssh2SftpClient final : public SftpClient {
public:
    explicit Libssh2SftpClient(std::shared_ptr<SshConnectionState> state) : state_(std::move(state)) {}

    ~Libssh2SftpClient() override {
        if (state_) {
            std::weak_ptr<SshConnectionState> weak = state_;
            (void)state_->PostToWorker([weak] {
                if (const auto s = weak.lock()) s->BeginSftpCloseOnWorker();
            });
        }
    }

    huxerui::Task<ht::TerminalResult<std::string>> RealPathAsync(std::string path) override {
        const std::string target = path.empty() ? std::string(".") : std::move(path);
        co_return co_await RunSftpStep<std::string>(
            state_,
            [target](const std::shared_ptr<SshConnectionState>& state,
                     huxerui::CallbackCompletion<ht::TerminalResult<std::string>>& done) -> bool {
                std::array<char, 4096> buf{};
                const int rc = libssh2_sftp_realpath(
                    Raw(state->sftp), target.c_str(), buf.data(), static_cast<unsigned int>(buf.size() - 1));
                if (rc == LIBSSH2_ERROR_EAGAIN) return false;
                if (rc < 0) {
                    done.Complete(ht::TerminalResult<std::string>::Failure(
                        MakeSftpError(ht::TerminalErrorCode::IoFailed, "SFTP realpath failed", state)));
                    return true;
                }
                done.Complete(ht::TerminalResult<std::string>::Success(
                    std::string(buf.data(), static_cast<std::size_t>(rc))));
                return true;
            });
    }

    huxerui::Task<ht::TerminalResult<std::vector<SftpEntry>>> ListDirAsync(std::string path) override {
        const std::string dir_path = path.empty() ? std::string(".") : std::move(path);
        struct ListState {
            LIBSSH2_SFTP_HANDLE* handle = nullptr;
            bool closing = false;
            std::optional<ht::TerminalError> failed_err;
            std::vector<SftpEntry> entries;
        };
        auto ls = std::make_shared<ListState>();
        co_return co_await RunSftpStep<std::vector<SftpEntry>>(
            state_,
            [dir_path, ls](
                const std::shared_ptr<SshConnectionState>& state,
                huxerui::CallbackCompletion<ht::TerminalResult<std::vector<SftpEntry>>>& done) -> bool {
                if (ls->handle == nullptr && !ls->closing) {
                    ls->handle = libssh2_sftp_opendir(Raw(state->sftp), dir_path.c_str());
                    if (ls->handle == nullptr) {
                        if (libssh2_session_last_errno(Raw(state->session)) == LIBSSH2_ERROR_EAGAIN) return false;
                        done.Complete(ht::TerminalResult<std::vector<SftpEntry>>::Failure(
                            MakeSftpError(ht::TerminalErrorCode::IoFailed, "SFTP opendir failed", state)));
                        return true;
                    }
                }
                if (!ls->closing) {
                    std::array<char, 1024> name_buf{};
                    LIBSSH2_SFTP_ATTRIBUTES attrs{};
                    for (;;) {
                        const int rc = libssh2_sftp_readdir_ex(
                            ls->handle, name_buf.data(), name_buf.size(), nullptr, 0, &attrs);
                        if (rc == LIBSSH2_ERROR_EAGAIN) return false;
                        if (rc < 0) {
                            // 先捕获真实 SFTP 错误再走非阻塞 closedir，防止 closedir 清零 last_errno
                            ls->failed_err = MakeSftpError(
                                ht::TerminalErrorCode::IoFailed, "SFTP readdir failed", state);
                            ls->closing = true;
                            break;
                        }
                        if (rc == 0) {
                            ls->closing = true;
                            break;
                        }
                        const std::string name(name_buf.data(), static_cast<std::size_t>(rc));
                        if (name == "." || name == "..") continue;
                        ls->entries.push_back(SftpEntry{
                            .name = name,
                            .full_path = JoinRemotePath(dir_path, name),
                            .kind = ClassifyAttrs(attrs),
                            .size = (attrs.flags & LIBSSH2_SFTP_ATTR_SIZE) ? attrs.filesize : 0,
                            .mtime = (attrs.flags & LIBSSH2_SFTP_ATTR_ACMODTIME) ? attrs.mtime : 0,
                            .permissions = (attrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS)
                                               ? static_cast<std::uint32_t>(attrs.permissions)
                                               : 0,
                        });
                    }
                }
                if (ls->handle != nullptr) {
                    const int close_rc = libssh2_sftp_closedir(ls->handle);
                    if (close_rc == LIBSSH2_ERROR_EAGAIN) return false;
                    ls->handle = nullptr;
                }
                if (ls->failed_err.has_value()) {
                    done.Complete(ht::TerminalResult<std::vector<SftpEntry>>::Failure(std::move(*ls->failed_err)));
                    return true;
                }
                std::ranges::sort(ls->entries, [](const SftpEntry& a, const SftpEntry& b) {
                    const bool a_dir = (a.kind == SftpEntryKind::Directory);
                    const bool b_dir = (b.kind == SftpEntryKind::Directory);
                    if (a_dir != b_dir) return a_dir;
                    return a.name < b.name;
                });
                done.Complete(ht::TerminalResult<std::vector<SftpEntry>>::Success(std::move(ls->entries)));
                return true;
            },
            [ls](const std::shared_ptr<SshConnectionState>& state) {
                if (ls->handle != nullptr && state->sftp != nullptr) {
                    (void)libssh2_sftp_closedir(ls->handle);
                }
                ls->handle = nullptr;
            });
    }

    huxerui::Task<ht::TerminalResult<void>> MkdirAsync(std::string path) override {
        co_return co_await RunSftpStep<void>(
            state_,
            [path = std::move(path)](
                const std::shared_ptr<SshConnectionState>& state,
                huxerui::CallbackCompletion<ht::TerminalResult<void>>& done) -> bool {
                const int rc = libssh2_sftp_mkdir(Raw(state->sftp), path.c_str(), 0755);
                if (rc == LIBSSH2_ERROR_EAGAIN) return false;
                if (rc != 0) {
                    done.Complete(ht::TerminalResult<void>::Failure(
                        MakeSftpError(ht::TerminalErrorCode::IoFailed, "SFTP mkdir failed", state)));
                    return true;
                }
                done.Complete(ht::TerminalResult<void>::Success());
                return true;
            });
    }

    huxerui::Task<ht::TerminalResult<void>> RenameAsync(std::string old_path, std::string new_path) override {
        co_return co_await RunSftpStep<void>(
            state_,
            [old_path = std::move(old_path), new_path = std::move(new_path)](
                const std::shared_ptr<SshConnectionState>& state,
                huxerui::CallbackCompletion<ht::TerminalResult<void>>& done) -> bool {
                const int rc = libssh2_sftp_rename(Raw(state->sftp), old_path.c_str(), new_path.c_str());
                if (rc == LIBSSH2_ERROR_EAGAIN) return false;
                if (rc != 0) {
                    done.Complete(ht::TerminalResult<void>::Failure(
                        MakeSftpError(ht::TerminalErrorCode::IoFailed, "SFTP rename failed", state)));
                    return true;
                }
                done.Complete(ht::TerminalResult<void>::Success());
                return true;
            });
    }

    huxerui::Task<ht::TerminalResult<void>> RemoveAsync(std::string path, bool is_directory) override {
        co_return co_await RunSftpStep<void>(
            state_,
            [path = std::move(path), is_directory](
                const std::shared_ptr<SshConnectionState>& state,
                huxerui::CallbackCompletion<ht::TerminalResult<void>>& done) -> bool {
                const int rc = is_directory
                                   ? libssh2_sftp_rmdir(Raw(state->sftp), path.c_str())
                                   : libssh2_sftp_unlink(Raw(state->sftp), path.c_str());
                if (rc == LIBSSH2_ERROR_EAGAIN) return false;
                if (rc != 0) {
                    done.Complete(ht::TerminalResult<void>::Failure(
                        MakeSftpError(ht::TerminalErrorCode::IoFailed, "SFTP delete failed", state)));
                    return true;
                }
                done.Complete(ht::TerminalResult<void>::Success());
                return true;
            });
    }

    huxerui::Task<ht::TerminalResult<std::uint64_t>> UploadFileAsync(
        huxerui::FileReference local_file,
        std::string remote_path,
        TransferProgressFn on_progress,
        std::shared_ptr<std::atomic<bool>> cancel_flag) override {
        using Return = ht::TerminalResult<std::uint64_t>;
        auto stream_res = co_await local_file.OpenReadAsync();
        if (!stream_res.Succeeded()) {
            co_return Return::Failure({
                .code = ht::TerminalErrorCode::IoFailed,
                .message = "Failed to open local file: " + stream_res.Error().message,
            });
        }
        co_return co_await UploadStreamAsync(
            std::move(stream_res).Value(),
            local_file.Size().value_or(0),
            std::move(remote_path),
            std::move(on_progress),
            std::move(cancel_flag));
    }

    huxerui::Task<ht::TerminalResult<std::uint64_t>> UploadLocalPathAsync(
        std::string local_path,
        std::string remote_path,
        TransferProgressFn on_progress,
        std::shared_ptr<std::atomic<bool>> cancel_flag) override {
        using Return = ht::TerminalResult<std::uint64_t>;
        const huxerui::File local_file(local_path);
        auto stream_res = co_await local_file.OpenReadAsync();
        if (!stream_res.Succeeded()) {
            co_return Return::Failure({
                .code = ht::TerminalErrorCode::IoFailed,
                .message = "Failed to open local file: " + stream_res.Error().message,
            });
        }
        std::error_code sz_ec;
        const std::uint64_t sz = std::filesystem::file_size(mcpplibs::os::fs::from_utf8(local_path), sz_ec);
        co_return co_await UploadStreamAsync(
            std::move(stream_res).Value(),
            sz_ec ? 0ULL : sz,
            std::move(remote_path),
            std::move(on_progress),
            std::move(cancel_flag));
    }

    huxerui::Task<ht::TerminalResult<std::uint64_t>> UploadStreamAsync(
        huxerui::AsyncInputStream input,
        std::uint64_t total_size,
        std::string remote_path,
        TransferProgressFn on_progress,
        std::shared_ptr<std::atomic<bool>> cancel_flag) {
        using Return = ht::TerminalResult<std::uint64_t>;
        auto handle_res = co_await OpenRemoteFileAsync(
            remote_path, LIBSSH2_FXF_WRITE | LIBSSH2_FXF_CREAT | LIBSSH2_FXF_TRUNC, 0644);
        if (!handle_res.Succeeded()) {
            co_return Return::Failure(std::move(handle_res).Error());
        }
        LIBSSH2_SFTP_HANDLE* handle = handle_res.Value();

        std::uint64_t uploaded = 0;
        std::optional<ht::TerminalError> failure;
        while (true) {
            if (cancel_flag && cancel_flag->load(std::memory_order_acquire)) {
                failure = ht::TerminalError{.code = ht::TerminalErrorCode::Closed, .message = "Upload cancelled"};
                break;
            }
            auto chunk_res = co_await input.ReadAsync(kSftpChunkBytes);
            if (!chunk_res.Succeeded()) {
                failure = ht::TerminalError{
                    .code = ht::TerminalErrorCode::IoFailed,
                    .message = "Local read failed: " + chunk_res.Error().message,
                };
                break;
            }
            huxerui::Bytes chunk = std::move(chunk_res).Value();
            if (chunk.empty()) break;

            const std::size_t chunk_len = chunk.size();
            auto write_res = co_await WriteRemoteChunkAsync(handle, std::move(chunk));
            if (!write_res.Succeeded()) {
                failure = std::move(write_res).Error();
                break;
            }
            uploaded += chunk_len;
            if (on_progress) {
                on_progress(TransferProgress{.transferred = uploaded, .total = total_size});
            }
        }

        auto close_res = co_await CloseRemoteFileAsync(handle);
        if (failure) {
            co_return Return::Failure(*failure);
        }
        if (!close_res.Succeeded()) {
            co_return Return::Failure(std::move(close_res).Error());
        }
        co_return Return::Success(uploaded);
    }

    huxerui::Task<ht::TerminalResult<std::uint64_t>> DownloadFileAsync(
        std::string remote_path,
        huxerui::File local_file,
        std::uint64_t expected_size,
        TransferProgressFn on_progress,
        std::shared_ptr<std::atomic<bool>> cancel_flag) override {
        using Return = ht::TerminalResult<std::uint64_t>;
        const std::uint64_t seq = g_part_seq.fetch_add(1, std::memory_order_relaxed);
        const huxerui::File part_file(local_file.Path() + ".paniterm." + std::to_string(seq) + ".part");
        auto out_res = co_await part_file.OpenWriteAsync(huxerui::FileWriteMode::Truncate);
        if (!out_res.Succeeded()) {
            co_return Return::Failure({
                .code = ht::TerminalErrorCode::IoFailed,
                .message = "Failed to open destination file: " + out_res.Error().message,
            });
        }
        huxerui::AsyncOutputStream output = std::move(out_res).Value();

        auto handle_res = co_await OpenRemoteFileAsync(remote_path, LIBSSH2_FXF_READ, 0);
        if (!handle_res.Succeeded()) {
            (void)co_await output.CloseAsync();
            (void)part_file.Delete();
            co_return Return::Failure(std::move(handle_res).Error());
        }
        LIBSSH2_SFTP_HANDLE* handle = handle_res.Value();

        std::uint64_t downloaded = 0;
        std::optional<ht::TerminalError> failure;
        while (true) {
            if (cancel_flag && cancel_flag->load(std::memory_order_acquire)) {
                failure = ht::TerminalError{.code = ht::TerminalErrorCode::Closed, .message = "Download cancelled"};
                break;
            }
            auto chunk_res = co_await ReadRemoteChunkAsync(handle, kSftpChunkBytes);
            if (!chunk_res.Succeeded()) {
                failure = std::move(chunk_res).Error();
                break;
            }
            huxerui::Bytes chunk = std::move(chunk_res).Value();
            if (chunk.empty()) break;

            const std::size_t chunk_len = chunk.size();
            auto write_res = co_await output.WriteAsync(std::move(chunk));
            if (!write_res.Succeeded()) {
                failure = ht::TerminalError{
                    .code = ht::TerminalErrorCode::IoFailed,
                    .message = "Local write failed: " + write_res.Error().message,
                };
                break;
            }
            downloaded += chunk_len;
            if (on_progress) {
                on_progress(TransferProgress{.transferred = downloaded, .total = expected_size});
            }
        }

        auto remote_close = co_await CloseRemoteFileAsync(handle);
        auto local_close = co_await output.CloseAsync();
        if (failure) {
            (void)part_file.Delete();
            co_return Return::Failure(*failure);
        }
        if (!remote_close.Succeeded()) {
            (void)part_file.Delete();
            co_return Return::Failure(std::move(remote_close).Error());
        }
        if (!local_close.Succeeded()) {
            (void)part_file.Delete();
            co_return Return::Failure({
                .code = ht::TerminalErrorCode::IoFailed,
                .message = "Failed to finalize local file: " + local_close.Error().message,
            });
        }
        if (!part_file.MoveTo(local_file, true)) {
            (void)part_file.Delete();
            co_return Return::Failure({
                .code = ht::TerminalErrorCode::IoFailed,
                .message = "Failed to move temporary download to destination",
            });
        }
        co_return Return::Success(downloaded);
    }

    huxerui::Task<ht::TerminalResult<void>> CloseAsync() override {
        auto state = state_;
        if (!state) co_return ht::TerminalResult<void>::Success();
        co_return co_await huxerui::AwaitCallback<ht::TerminalResult<void>>(
            [state](huxerui::CallbackCompletion<ht::TerminalResult<void>> done) {
                state->PostToWorkerOrRunStopped([state, done = std::move(done)](bool running) mutable {
                    if (running) state->BeginSftpCloseOnWorker();
                    done.Complete(ht::TerminalResult<void>::Success());
                });
                return std::function<void()>{};
            });
    }

private:
    huxerui::Task<ht::TerminalResult<LIBSSH2_SFTP_HANDLE*>> OpenRemoteFileAsync(
        std::string path, unsigned long flags, long mode) {
        co_return co_await RunSftpStep<LIBSSH2_SFTP_HANDLE*>(
            state_,
            [path = std::move(path), flags, mode](
                const std::shared_ptr<SshConnectionState>& state,
                huxerui::CallbackCompletion<ht::TerminalResult<LIBSSH2_SFTP_HANDLE*>>& done) -> bool {
                LIBSSH2_SFTP_HANDLE* h = libssh2_sftp_open_ex(
                    Raw(state->sftp), path.c_str(), static_cast<unsigned int>(path.size()),
                    flags, mode, LIBSSH2_SFTP_OPENFILE);
                if (h == nullptr) {
                    if (libssh2_session_last_errno(Raw(state->session)) == LIBSSH2_ERROR_EAGAIN) return false;
                    done.Complete(ht::TerminalResult<LIBSSH2_SFTP_HANDLE*>::Failure(
                        MakeSftpError(ht::TerminalErrorCode::IoFailed, "SFTP open failed", state)));
                    return true;
                }
                done.Complete(ht::TerminalResult<LIBSSH2_SFTP_HANDLE*>::Success(h));
                return true;
            });
    }

    huxerui::Task<ht::TerminalResult<huxerui::Bytes>> ReadRemoteChunkAsync(
        LIBSSH2_SFTP_HANDLE* handle, std::size_t max_bytes) {
        co_return co_await RunSftpStep<huxerui::Bytes>(
            state_,
            [handle, max_bytes](
                const std::shared_ptr<SshConnectionState>& state,
                huxerui::CallbackCompletion<ht::TerminalResult<huxerui::Bytes>>& done) -> bool {
                huxerui::Bytes buf(max_bytes);
                const ssize_t rc = libssh2_sftp_read(
                    handle, reinterpret_cast<char*>(buf.data()), buf.size());
                if (rc == LIBSSH2_ERROR_EAGAIN) return false;
                if (rc < 0) {
                    done.Complete(ht::TerminalResult<huxerui::Bytes>::Failure(
                        MakeSftpError(ht::TerminalErrorCode::IoFailed, "SFTP read failed", state)));
                    return true;
                }
                buf.resize(static_cast<std::size_t>(rc));
                done.Complete(ht::TerminalResult<huxerui::Bytes>::Success(std::move(buf)));
                return true;
            });
    }

    huxerui::Task<ht::TerminalResult<void>> WriteRemoteChunkAsync(
        LIBSSH2_SFTP_HANDLE* handle, huxerui::Bytes data) {
        struct WriteState {
            huxerui::Bytes bytes;
            std::size_t offset = 0;
        };
        auto ws = std::make_shared<WriteState>(WriteState{.bytes = std::move(data), .offset = 0});
        co_return co_await RunSftpStep<void>(
            state_,
            [handle, ws](
                const std::shared_ptr<SshConnectionState>& state,
                huxerui::CallbackCompletion<ht::TerminalResult<void>>& done) -> bool {
                int zero_spins = 0;
                while (ws->offset < ws->bytes.size()) {
                    const ssize_t rc = libssh2_sftp_write(
                        handle,
                        reinterpret_cast<const char*>(ws->bytes.data() + ws->offset),
                        ws->bytes.size() - ws->offset);
                    if (rc == LIBSSH2_ERROR_EAGAIN) return false;
                    if (rc < 0) {
                        done.Complete(ht::TerminalResult<void>::Failure(
                            MakeSftpError(ht::TerminalErrorCode::IoFailed, "SFTP write failed", state)));
                        return true;
                    }
                    if (rc == 0) {
                        // 非阻塞小窗口下 libssh2_sftp_write 合法返回 0，要求同缓冲重试
                        if (libssh2_session_block_directions(Raw(state->session)) != 0) {
                            return false;
                        }
                        if (++zero_spins >= 64) {
                            std::weak_ptr<SshConnectionState> weak = state;
                            (void)state->PostToWorker([weak] {
                                if (const auto s = weak.lock()) s->Pump();
                            });
                            return false;
                        }
                        continue;
                    }
                    zero_spins = 0;
                    ws->offset += static_cast<std::size_t>(rc);
                }
                done.Complete(ht::TerminalResult<void>::Success());
                return true;
            });
    }

    huxerui::Task<ht::TerminalResult<void>> CloseRemoteFileAsync(LIBSSH2_SFTP_HANDLE* handle) {
        co_return co_await RunSftpStep<void>(
            state_,
            [handle](
                const std::shared_ptr<SshConnectionState>& state,
                huxerui::CallbackCompletion<ht::TerminalResult<void>>& done) -> bool {
                const int rc = libssh2_sftp_close_handle(handle);
                if (rc == LIBSSH2_ERROR_EAGAIN) return false;
                if (rc != 0) {
                    done.Complete(ht::TerminalResult<void>::Failure(
                        MakeSftpError(ht::TerminalErrorCode::IoFailed, "SFTP close handle failed", state)));
                    return true;
                }
                done.Complete(ht::TerminalResult<void>::Success());
                return true;
            });
    }

    std::shared_ptr<SshConnectionState> state_;
};

} // namespace

std::shared_ptr<SftpClient> MakeLibssh2SftpClient(std::shared_ptr<SshConnectionState> state) {
    return std::make_shared<Libssh2SftpClient>(std::move(state));
}

} // namespace paniterm::ssh::detail
