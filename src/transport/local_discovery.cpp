module;

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

module paniterm.transport;

import std;
import mcpplibs.os;

namespace paniterm::transport {

namespace {

std::string_view TrimAscii(std::string_view text) noexcept {
    while (!text.empty() &&
           (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' ||
            text.front() == '\n' || text.front() == '\0')) {
        text.remove_prefix(1);
    }
    while (!text.empty() &&
           (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' ||
            text.back() == '\n' || text.back() == '\0')) {
        text.remove_suffix(1);
    }
    return text;
}

// 带超时上限捕获外部探测子进程输出，防止 docker/podman/wsl 卡死拖垮探测线程
std::vector<std::byte> RunProcessCaptureBytes(const char* command, int timeout_ms = 3000) {
    constexpr std::size_t kMaxOutputBytes = 2ULL * 1024ULL * 1024ULL;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(500, timeout_ms));
#if defined(_WIN32)
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE read_pipe = nullptr;
    HANDLE write_pipe = nullptr;
    if (!::CreatePipe(&read_pipe, &write_pipe, &sa, 0)) return {};
    ::SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = write_pipe;
    si.hStdError = write_pipe;
    si.hStdInput = ::GetStdHandle(STD_INPUT_HANDLE);

    HANDLE job = ::CreateJobObjectW(nullptr, nullptr);
    if (job != nullptr) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        ::SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
    }

    PROCESS_INFORMATION pi{};
    std::string cmdline = std::string("cmd.exe /C ") + command;
    const BOOL ok = ::CreateProcessA(
        nullptr, cmdline.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi);
    ::CloseHandle(write_pipe);
    if (!ok) {
        if (job != nullptr) ::CloseHandle(job);
        ::CloseHandle(read_pipe);
        return {};
    }
    if (job != nullptr) {
        (void)::AssignProcessToJobObject(job, pi.hProcess);
    }
    ::ResumeThread(pi.hThread);

    std::vector<std::byte> out;
    std::array<std::byte, 4096> buf{};
    bool timed_out = false;
    while (true) {
        if (std::chrono::steady_clock::now() >= deadline) {
            timed_out = true;
            if (job != nullptr) ::TerminateJobObject(job, 1);
            ::TerminateProcess(pi.hProcess, 1);
            ::WaitForSingleObject(pi.hProcess, 500);
            break;
        }
        DWORD avail = 0;
        if (::PeekNamedPipe(read_pipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
            DWORD got = 0;
            const DWORD want = static_cast<DWORD>(std::min<std::size_t>(avail, buf.size()));
            if (::ReadFile(read_pipe, buf.data(), want, &got, nullptr) && got > 0) {
                const std::size_t room = out.size() < kMaxOutputBytes ? (kMaxOutputBytes - out.size()) : 0;
                const std::size_t keep = std::min<std::size_t>(room, got);
                out.insert(out.end(), buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(keep));
                continue;
            }
        }
        const DWORD wait_rc = ::WaitForSingleObject(pi.hProcess, 25);
        if (wait_rc == WAIT_OBJECT_0) {
            DWORD got = 0;
            while (::PeekNamedPipe(read_pipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0 &&
                   ::ReadFile(read_pipe, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr) && got > 0) {
                const std::size_t room = out.size() < kMaxOutputBytes ? (kMaxOutputBytes - out.size()) : 0;
                const std::size_t keep = std::min<std::size_t>(room, got);
                out.insert(out.end(), buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(keep));
            }
            break;
        }
    }

    DWORD exit_code = 1;
    ::GetExitCodeProcess(pi.hProcess, &exit_code);
    ::CloseHandle(read_pipe);
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    if (job != nullptr) ::CloseHandle(job);
    if (timed_out || exit_code != 0) return {};
    return out;
#else
    int pipefd[2]{-1, -1};
    if (::pipe(pipefd) != 0) return {};
    (void)::fcntl(pipefd[0], F_SETFD, FD_CLOEXEC);
    (void)::fcntl(pipefd[1], F_SETFD, FD_CLOEXEC);
    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        return {};
    }
    if (pid == 0) {
        (void)::setpgid(0, 0);
        ::dup2(pipefd[1], STDOUT_FILENO);
        const int devnull = ::open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            ::dup2(devnull, STDIN_FILENO);
            ::dup2(devnull, STDERR_FILENO);
            ::close(devnull);
        }
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        ::execl("/bin/sh", "sh", "-c", command, static_cast<char*>(nullptr));
        ::_exit(127);
    }

    ::close(pipefd[1]);
    const int flags = ::fcntl(pipefd[0], F_GETFL, 0);
    if (flags >= 0) {
        (void)::fcntl(pipefd[0], F_SETFL, flags | O_NONBLOCK);
    }

    std::vector<std::byte> out;
    std::array<std::byte, 4096> buf{};
    bool timed_out = false;
    bool eof = false;
    while (!eof) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            timed_out = true;
            break;
        }
        const int rem_ms = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        struct pollfd pfd{};
        pfd.fd = pipefd[0];
        pfd.events = POLLIN;
        const int prc = ::poll(&pfd, 1, std::max(1, rem_ms));
        if (prc == 0) {
            timed_out = true;
            break;
        }
        if (prc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        while (true) {
            if (std::chrono::steady_clock::now() >= deadline) {
                timed_out = true;
                break;
            }
            const ssize_t n = ::read(pipefd[0], buf.data(), buf.size());
            if (n > 0) {
                const std::size_t room = out.size() < kMaxOutputBytes ? (kMaxOutputBytes - out.size()) : 0;
                const std::size_t keep = std::min<std::size_t>(room, static_cast<std::size_t>(n));
                out.insert(out.end(), buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(keep));
                continue;
            }
            if (n == 0) {
                eof = true;
                break;
            }
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            eof = true;
            break;
        }
        if (timed_out) break;
    }
    ::close(pipefd[0]);

    int status = 0;
    if (timed_out) {
        (void)::kill(-pid, SIGKILL);
        (void)::kill(pid, SIGKILL);
        while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        return {};
    }
    while (true) {
        const pid_t w = ::waitpid(pid, &status, WNOHANG);
        if (w == pid) break;
        if (w < 0) {
            if (errno == EINTR) continue;
            return {};
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            (void)::kill(-pid, SIGKILL);
            (void)::kill(pid, SIGKILL);
            while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            return {};
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return {};
    return out;
#endif
}

void AppendUtf8CodePoint(std::string& out, std::uint32_t cp) {
    if (cp == 0 || cp == 0xFEFFU) return;
    if (cp <= 0x7FU) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFU) {
        out.push_back(static_cast<char>(0xC0U | ((cp >> 6U) & 0x1FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else if (cp <= 0xFFFFU) {
        out.push_back(static_cast<char>(0xE0U | ((cp >> 12U) & 0x0FU)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else {
        out.push_back(static_cast<char>(0xF0U | ((cp >> 18U) & 0x07U)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    }
}

std::string DecodeUtf16LeOrUtf8(std::span<const std::byte> raw_bytes) {
    if (raw_bytes.empty()) return {};
    const bool has_bom = raw_bytes.size() >= 2 &&
        static_cast<unsigned char>(raw_bytes[0]) == 0xFFU &&
        static_cast<unsigned char>(raw_bytes[1]) == 0xFEU;
    bool has_nul_odd = false;
    if (!has_bom && raw_bytes.size() >= 2) {
        for (std::size_t i = 1; i < raw_bytes.size(); i += 2) {
            if (raw_bytes[i] == std::byte{0}) {
                has_nul_odd = true;
                break;
            }
        }
    }
    if (!has_bom && !has_nul_odd) {
        std::string text;
        text.reserve(raw_bytes.size());
        for (const std::byte b : raw_bytes) {
            if (b != std::byte{0}) text.push_back(static_cast<char>(b));
        }
        return text;
    }

    std::size_t offset = has_bom ? 2 : 0;
    std::string out;
    out.reserve(raw_bytes.size() / 2);
    while (offset + 1 < raw_bytes.size()) {
        const std::uint16_t lo = static_cast<unsigned char>(raw_bytes[offset]);
        const std::uint16_t hi = static_cast<unsigned char>(raw_bytes[offset + 1]);
        const std::uint16_t unit = static_cast<std::uint16_t>(lo | (hi << 8U));
        offset += 2;
        if (unit >= 0xD800U && unit <= 0xDBFFU && offset + 1 < raw_bytes.size()) {
            const std::uint16_t lo2 = static_cast<unsigned char>(raw_bytes[offset]);
            const std::uint16_t hi2 = static_cast<unsigned char>(raw_bytes[offset + 1]);
            const std::uint16_t trail = static_cast<std::uint16_t>(lo2 | (hi2 << 8U));
            if (trail >= 0xDC00U && trail <= 0xDFFFU) {
                offset += 2;
                const std::uint32_t cp = 0x10000U + (((unit - 0xD800U) << 10U) | (trail - 0xDC00U));
                AppendUtf8CodePoint(out, cp);
                continue;
            }
        }
        AppendUtf8CodePoint(out, unit);
    }
    return out;
}

} // namespace

ValidationResult ValidateContainerConfig(const ContainerConfig& config) {
    if (config.container_name.empty()) {
        return {.ok = false, .error = "Container name or ID is required"};
    }
    return {.ok = true};
}

ValidationResult ValidateWslConfig(const WslConfig& config) {
    if (config.distro.empty()) {
        return {.ok = false, .error = "WSL distribution name is required"};
    }
    return {.ok = true};
}

std::vector<ContainerInfo> ParseContainerPsOutput(
    ContainerRuntime runtime,
    std::string_view stdout_text) {
    std::vector<ContainerInfo> out;
    std::size_t start = 0;
    while (start <= stdout_text.size()) {
        const std::size_t nl = stdout_text.find('\n', start);
        const std::string_view raw_line =
            nl == std::string_view::npos
                ? stdout_text.substr(start)
                : stdout_text.substr(start, nl - start);
        const std::string_view line = TrimAscii(raw_line);
        if (!line.empty()) {
            std::vector<std::string_view> cols;
            std::size_t pos = 0;
            while (pos <= line.size()) {
                const std::size_t tab = line.find('\t', pos);
                if (tab == std::string_view::npos) {
                    cols.push_back(TrimAscii(line.substr(pos)));
                    break;
                }
                cols.push_back(TrimAscii(line.substr(pos, tab - pos)));
                pos = tab + 1;
            }
            if (cols.size() >= 2 && !cols[1].empty()) {
                out.push_back(ContainerInfo{
                    .runtime = runtime,
                    .id = std::string(cols[0]),
                    .name = std::string(cols[1]),
                    .image = cols.size() >= 3 ? std::string(cols[2]) : std::string{},
                    .status = cols.size() >= 4 ? std::string(cols[3]) : std::string{},
                });
            }
        }
        if (nl == std::string_view::npos) break;
        start = nl + 1;
    }
    return out;
}

std::vector<std::string> ParseWslListOutput(std::span<const std::byte> raw_bytes) {
    const std::string text = DecodeUtf16LeOrUtf8(raw_bytes);
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t nl = text.find('\n', start);
        const std::string_view raw_line =
            nl == std::string_view::npos
                ? std::string_view(text).substr(start)
                : std::string_view(text).substr(start, nl - start);
        const std::string_view trimmed = TrimAscii(raw_line);
        if (!trimmed.empty()) {
            out.emplace_back(trimmed);
        }
        if (nl == std::string_view::npos) break;
        start = nl + 1;
    }
    return out;
}

std::vector<ContainerInfo> DiscoverContainers() {
    std::vector<ContainerInfo> result;
    const auto collect = [&result](ContainerRuntime rt, const char* cmd) {
        const auto bytes = RunProcessCaptureBytes(cmd);
        if (bytes.empty()) return;
        const std::string text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        auto items = ParseContainerPsOutput(rt, text);
        result.insert(result.end(), std::make_move_iterator(items.begin()), std::make_move_iterator(items.end()));
    };
#if defined(_WIN32)
    collect(
        ContainerRuntime::Docker,
        "docker ps --format \"{{.ID}}\\t{{.Names}}\\t{{.Image}}\\t{{.Status}}\" 2>nul");
    collect(
        ContainerRuntime::Podman,
        "podman ps --format \"{{.ID}}\\t{{.Names}}\\t{{.Image}}\\t{{.Status}}\" 2>nul");
#else
    collect(
        ContainerRuntime::Docker,
        "command -v docker >/dev/null 2>&1 && docker ps --format \"{{.ID}}\\t{{.Names}}\\t{{.Image}}\\t{{.Status}}\"");
    collect(
        ContainerRuntime::Podman,
        "command -v podman >/dev/null 2>&1 && podman ps --format \"{{.ID}}\\t{{.Names}}\\t{{.Image}}\\t{{.Status}}\"");
#endif
    return result;
}

std::vector<std::string> DiscoverWslDistros() {
    if constexpr (!mcpplibs::os::is_windows) {
        return {};
    } else {
        const auto bytes = RunProcessCaptureBytes("wsl.exe -l -q 2>nul");
        return ParseWslListOutput(bytes);
    }
}

// 枚举本机可用交互式 Shell 供本地终端菜单直接启动，默认项优先取当前环境 SHELL
std::vector<LocalShellInfo> DiscoverLocalShells() {
    std::vector<LocalShellInfo> out;
    std::unordered_set<std::string> seen_paths;
    std::unordered_set<std::string> seen_names;

    auto add_if_exists = [&](const std::string& display_path, const std::string& label, bool is_def) {
        if (display_path.empty() || seen_paths.contains(display_path)) return;
        std::error_code ec;
        const auto fs_path = mcpplibs::os::fs::from_utf8(display_path);
        if (!std::filesystem::is_regular_file(fs_path, ec)) return;
        std::string canonical_key = display_path;
        if (const auto canon = std::filesystem::weakly_canonical(fs_path, ec); !ec && !canon.empty()) {
            canonical_key = mcpplibs::os::fs::utf8(canon);
        }
        if (seen_paths.contains(canonical_key)) return;
        if (!label.empty() && seen_names.contains(label)) return;
        seen_paths.insert(display_path);
        seen_paths.insert(canonical_key);
        if (!label.empty()) seen_names.insert(label);
        out.push_back(LocalShellInfo{
            .name = label.empty() ? display_path : label,
            .path = display_path,
            .is_default = is_def,
        });
    };

    if constexpr (mcpplibs::os::is_windows) {
        const auto find_on_path = [](const char* exe_name) -> std::string {
            for (const auto& dir : mcpplibs::os::env::search_path()) {
                std::error_code ec;
                const auto candidate = dir / exe_name;
                if (std::filesystem::is_regular_file(candidate, ec)) {
                    return mcpplibs::os::fs::utf8(candidate);
                }
            }
            return {};
        };
        if (const std::string pwsh = find_on_path("pwsh.exe"); !pwsh.empty()) {
            add_if_exists(pwsh, "PowerShell 7 (pwsh)", true);
        }
        if (const std::string ps = find_on_path("powershell.exe"); !ps.empty()) {
            add_if_exists(ps, "Windows PowerShell", out.empty());
        }
        if (const std::string cmd = find_on_path("cmd.exe"); !cmd.empty()) {
            add_if_exists(cmd, "Command Prompt (cmd)", out.empty());
        }
        return out;
    } else {
        std::string env_shell;
        if (const auto v = mcpplibs::os::env::get("SHELL"); v.has_value() && !v->empty()) {
            env_shell = *v;
            const auto base = mcpplibs::os::fs::utf8(mcpplibs::os::fs::from_utf8(env_shell).filename());
            add_if_exists(env_shell, base.empty() ? env_shell : base, true);
        }
        const std::array<std::pair<const char*, const char*>, 9> candidates{{
            {"/bin/fish", "fish"},
            {"/usr/bin/fish", "fish"},
            {"/opt/homebrew/bin/fish", "fish"},
            {"/bin/zsh", "zsh"},
            {"/usr/bin/zsh", "zsh"},
            {"/bin/bash", "bash"},
            {"/usr/bin/bash", "bash"},
            {"/bin/sh", "sh"},
            {"/usr/bin/nu", "nu"},
        }};
        for (const auto& [path, name] : candidates) {
            add_if_exists(path, name, out.empty());
        }
        return out;
    }
}

CommandLaunchSpec BuildContainerExecSpec(const ContainerConfig& config) {
    const std::string runtime_bin =
        config.runtime == ContainerRuntime::Podman ? "podman" : "docker";
    CommandLaunchSpec spec{
        .executable = runtime_bin,
        .arguments = {"exec", "-it", config.container_name},
    };
    // 按空白拆分容器 shell 命令及其参数，支持如 "/bin/sh -l"
    std::string cur;
    bool in_single = false;
    bool in_double = false;
    for (const char ch : config.shell) {
        if (ch == '\'' && !in_double) {
            in_single = !in_single;
            continue;
        }
        if (ch == '"' && !in_single) {
            in_double = !in_double;
            continue;
        }
        if (!in_single && !in_double && (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n')) {
            if (!cur.empty()) {
                spec.arguments.push_back(std::move(cur));
                cur.clear();
            }
            continue;
        }
        cur.push_back(ch);
    }
    if (!cur.empty()) {
        spec.arguments.push_back(std::move(cur));
    }
    if (spec.arguments.size() == 3) {
        spec.arguments.emplace_back("/bin/sh");
    }
    return spec;
}

CommandLaunchSpec BuildWslLaunchSpec(const WslConfig& config) {
    CommandLaunchSpec spec{
        .executable = "wsl.exe",
        .arguments = {"-d", config.distro},
    };
    if (!config.login_account.empty()) {
        spec.arguments.emplace_back("-u");
        spec.arguments.push_back(config.login_account);
    }
    return spec;
}

} // namespace paniterm::transport
