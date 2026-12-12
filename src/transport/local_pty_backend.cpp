module;

#if (defined(__linux__) && !defined(__ANDROID__)) || defined(__APPLE__)
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <util.h>
#else
#include <pty.h>
#endif
extern char** environ;
#endif

module paniterm.transport;

import std;
import huxerui;
import huxerui.terminal;

namespace paniterm::transport {

namespace ht = huxerui::terminal;

#if (defined(__linux__) && !defined(__ANDROID__)) || defined(__APPLE__)

namespace {

using namespace std::chrono_literals;

struct FdGuard {
    int fd = -1;
    ~FdGuard() {
        if (fd >= 0) ::close(fd);
    }
    FdGuard() = default;
    FdGuard(const FdGuard&) = delete;
    FdGuard& operator=(const FdGuard&) = delete;
};

winsize ToWinsize(ht::TerminalSize size) noexcept {
    return winsize{
        .ws_row = static_cast<unsigned short>(std::clamp(size.rows, 1, 65535)),
        .ws_col = static_cast<unsigned short>(std::clamp(size.columns, 1, 65535)),
        .ws_xpixel = 0,
        .ws_ypixel = 0,
    };
}

ht::TerminalError MakeErrnoError(ht::TerminalErrorCode code, std::string op, int err = errno) {
    return ht::TerminalError{
        .code = code,
        .message = std::move(op) + ": " + std::strerror(err),
    };
}

struct LocalPtyProcess {
    FdGuard master;
    pid_t child = -1;
    std::atomic<bool> closing{false};
    std::mutex child_mutex;
    std::optional<ht::TerminalExit> exit;

    ~LocalPtyProcess() { Shutdown(); }

    std::optional<ht::TerminalExit> Reap(bool wait) {
        std::lock_guard lock(child_mutex);
        if (child <= 0) return exit;
        int status = 0;
        pid_t rc = 0;
        do {
            rc = ::waitpid(child, &status, wait ? 0 : WNOHANG);
        } while (rc < 0 && errno == EINTR);
        if (rc == 0) return std::nullopt;
        child = -1;
        if (rc > 0 && WIFEXITED(status)) {
            exit = ht::TerminalExit{ht::TerminalExitReason::Exited, WEXITSTATUS(status)};
        } else if (rc > 0 && WIFSIGNALED(status)) {
            exit = ht::TerminalExit{ht::TerminalExitReason::Signaled, WTERMSIG(status)};
        } else {
            exit = ht::TerminalExit{ht::TerminalExitReason::Disconnected, std::nullopt};
        }
        return exit;
    }

    void Shutdown() {
        if (closing.exchange(true, std::memory_order_acq_rel)) return;
        if (master.fd >= 0) {
            const pid_t fg = ::tcgetpgrp(master.fd);
            if (fg > 0 && fg != ::getpgrp()) ::kill(-fg, SIGHUP);
        }
        {
            std::lock_guard lock(child_mutex);
            if (child > 0) {
                ::kill(-child, SIGKILL);
                ::kill(child, SIGKILL);
            }
        }
        (void)Reap(true);
    }
};

class LocalPtyBackend final : public ht::TerminalBackend {
public:
    explicit LocalPtyBackend(std::shared_ptr<LocalPtyProcess> proc) : proc_(std::move(proc)) {}

    huxerui::Task<ht::TerminalResult<ht::TerminalRead>> ReadAsync(std::size_t maximum_bytes) override {
        using Result = ht::TerminalResult<ht::TerminalRead>;
        huxerui::Bytes bytes(std::max<std::size_t>(1, maximum_bytes));
        while (!proc_->closing.load(std::memory_order_acquire)) {
            const ssize_t n = ::read(proc_->master.fd, bytes.data(), bytes.size());
            if (n > 0) {
                bytes.resize(static_cast<std::size_t>(n));
                co_return Result::Success(std::move(bytes));
            }
            const int err = errno;
            if (n == 0 || err == EIO || err == EAGAIN || err == EWOULDBLOCK) {
                if (auto exited = proc_->Reap(false)) {
                    co_return Result::Success(*exited);
                }
            } else if (err != EINTR) {
                co_return Result::Failure(MakeErrnoError(ht::TerminalErrorCode::IoFailed, "Could not read local PTY", err));
            }
            co_await huxerui::Delay(8ms);
        }
        co_return Result::Failure({
            .code = ht::TerminalErrorCode::Closed,
            .message = "Local PTY closed",
        });
    }

    huxerui::Task<ht::TerminalResult<void>> WriteAsync(huxerui::Bytes bytes) override {
        using Result = ht::TerminalResult<void>;
        std::size_t offset = 0;
        while (offset < bytes.size() && !proc_->closing.load(std::memory_order_acquire)) {
            const ssize_t n = ::write(proc_->master.fd, bytes.data() + offset, bytes.size() - offset);
            if (n > 0) {
                offset += static_cast<std::size_t>(n);
            } else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                co_return Result::Failure(MakeErrnoError(ht::TerminalErrorCode::IoFailed, "Could not write local PTY"));
            } else {
                co_await huxerui::Delay(8ms);
            }
        }
        co_return offset == bytes.size()
            ? Result::Success()
            : Result::Failure({.code = ht::TerminalErrorCode::Closed, .message = "Local PTY closed"});
    }

    huxerui::Task<ht::TerminalResult<void>> ResizeAsync(ht::TerminalSize size) override {
        if (proc_->closing.load(std::memory_order_acquire)) {
            co_return ht::TerminalResult<void>::Failure({
                .code = ht::TerminalErrorCode::Closed,
                .message = "Local PTY closed",
            });
        }
        winsize ws = ToWinsize(size);
        if (::ioctl(proc_->master.fd, TIOCSWINSZ, &ws) < 0) {
            co_return ht::TerminalResult<void>::Failure(
                MakeErrnoError(ht::TerminalErrorCode::IoFailed, "Could not resize local PTY"));
        }
        co_return ht::TerminalResult<void>::Success();
    }

    huxerui::Task<ht::TerminalResult<void>> CloseAsync() override {
        co_return co_await huxerui::RunWorker([proc = proc_] {
            proc->Shutdown();
            return ht::TerminalResult<void>::Success();
        });
    }

private:
    std::shared_ptr<LocalPtyProcess> proc_;
};

std::vector<std::string> ResolveExecutableCandidates(
    std::string executable,
    const std::map<std::string, std::string>& env_map) {
    if (executable.find('/') != std::string::npos) {
        return {std::move(executable)};
    }
    const auto it = env_map.find("PATH");
    std::string_view dirs = it == env_map.end() ? "/usr/bin:/bin" : std::string_view(it->second);
    std::vector<std::string> candidates;
    while (true) {
        const std::size_t sep = dirs.find(':');
        const std::string_view dir = dirs.substr(0, sep);
        candidates.push_back(dir.empty() ? executable : (std::string(dir) + '/' + executable));
        if (sep == std::string_view::npos) break;
        dirs.remove_prefix(sep + 1);
    }
    return candidates;
}

ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>> SpawnLocalPty(
    ht::TerminalShellOptions shell,
    ht::TerminalSize initial_size) {
    using Result = ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>;
    if (shell.executable.empty()) {
        return Result::Failure({
            .code = ht::TerminalErrorCode::InvalidConfiguration,
            .message = "Local shell executable cannot be empty",
        });
    }

    std::map<std::string, std::string> env_map;
    for (char** item = environ; item != nullptr && *item != nullptr; ++item) {
        const std::string_view entry(*item);
        if (const std::size_t eq = entry.find('='); eq != std::string_view::npos) {
            env_map.emplace(entry.substr(0, eq), entry.substr(eq + 1));
        }
    }
    env_map.insert_or_assign("TERM", "xterm-256color");
    for (auto& [k, v] : shell.environment) {
        env_map.insert_or_assign(k, std::move(v));
    }

    const std::string exe = shell.executable.string();
    const auto candidates = ResolveExecutableCandidates(exe, env_map);
    const std::string cwd = shell.working_directory ? shell.working_directory->string() : std::string{};

    std::vector<char*> argv;
    argv.push_back(const_cast<char*>(exe.c_str()));
    for (auto& arg : shell.arguments) argv.push_back(arg.data());
    argv.push_back(nullptr);

    std::vector<std::string> env_entries;
    env_entries.reserve(env_map.size());
    for (const auto& [k, v] : env_map) env_entries.push_back(k + '=' + v);
    std::vector<char*> envp;
    envp.reserve(env_entries.size() + 1);
    for (auto& entry : env_entries) envp.push_back(entry.data());
    envp.push_back(nullptr);

    FdGuard err_read;
    FdGuard err_write;
    int pipe_fds[2] = {-1, -1};
#ifdef __APPLE__
    if (::pipe(pipe_fds) != 0) {
#else
    if (::pipe2(pipe_fds, O_CLOEXEC) != 0) {
#endif
        return Result::Failure(MakeErrnoError(ht::TerminalErrorCode::StartFailed, "Could not create status pipe"));
    }
    err_read.fd = pipe_fds[0];
    err_write.fd = pipe_fds[1];
#ifdef __APPLE__
    if (::fcntl(err_read.fd, F_SETFD, FD_CLOEXEC) < 0 || ::fcntl(err_write.fd, F_SETFD, FD_CLOEXEC) < 0) {
        return Result::Failure(MakeErrnoError(ht::TerminalErrorCode::StartFailed, "Could not configure status pipe"));
    }
#endif

    auto proc = std::make_shared<LocalPtyProcess>();
    winsize ws = ToWinsize(initial_size);
    const pid_t child = ::forkpty(&proc->master.fd, nullptr, nullptr, &ws);
    if (child == 0) {
        ::close(err_read.fd);
        int fail_errno = 0;
        if (!cwd.empty() && ::chdir(cwd.c_str()) != 0) {
            fail_errno = errno;
        } else {
            for (const auto& path : candidates) {
                ::execve(path.c_str(), argv.data(), envp.data());
                if (!fail_errno || errno != ENOENT) fail_errno = errno;
            }
        }
        const auto ignored = ::write(err_write.fd, &fail_errno, sizeof(fail_errno));
        (void)ignored;
        ::_exit(127);
    }
    if (child < 0) {
        return Result::Failure(MakeErrnoError(ht::TerminalErrorCode::StartFailed, "Could not open local PTY"));
    }
    proc->child = child;
    ::close(std::exchange(err_write.fd, -1));

    int fail_errno = 0;
    ssize_t n = 0;
    do {
        n = ::read(err_read.fd, &fail_errno, sizeof(fail_errno));
    } while (n < 0 && errno == EINTR);
    if (n != 0) {
        return Result::Failure(MakeErrnoError(
            ht::TerminalErrorCode::StartFailed,
            "Could not start local shell",
            n > 0 ? fail_errno : errno));
    }
    if (::fcntl(proc->master.fd, F_SETFD, FD_CLOEXEC) < 0 ||
        ::fcntl(proc->master.fd, F_SETFL, O_NONBLOCK) < 0) {
        return Result::Failure(MakeErrnoError(ht::TerminalErrorCode::StartFailed, "Could not configure local PTY"));
    }
    return Result::Success(std::make_unique<LocalPtyBackend>(std::move(proc)));
}

} // namespace

huxerui::Task<ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>>
ConnectLocalPtyAsync(ht::TerminalShellOptions shell, ht::TerminalSize initial_size) {
    co_return co_await huxerui::RunWorker(SpawnLocalPty, std::move(shell), initial_size);
}

#else

huxerui::Task<ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>>
ConnectLocalPtyAsync(ht::TerminalShellOptions, ht::TerminalSize) {
    co_return ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>::Failure({
        .code = ht::TerminalErrorCode::Unsupported,
        .message = "Custom local PTY backend is only used on POSIX platforms",
    });
}

#endif

} // namespace paniterm::transport
