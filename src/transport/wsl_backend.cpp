module;

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

module paniterm.transport;

import std;
import huxerui;
import huxerui.terminal;

namespace paniterm::transport {

namespace ht = huxerui::terminal;

namespace {

void AppendWin32CommandToken(std::string& out, std::string_view token) {
    if (!out.empty()) out.push_back(' ');
    const bool needs_quotes =
        token.empty() ||
        token.find_first_of(" \t\"") != std::string_view::npos;
    if (!needs_quotes) {
        out.append(token);
        return;
    }
    out.push_back('"');
    std::size_t slashes = 0;
    for (const char ch : token) {
        if (ch == '\\') {
            ++slashes;
            continue;
        }
        if (ch == '"') {
            out.append(slashes * 2 + 1, '\\');
            out.push_back('"');
        } else {
            out.append(slashes, '\\');
            out.push_back(ch);
        }
        slashes = 0;
    }
    out.append(slashes * 2, '\\');
    out.push_back('"');
}

bool HasInvalidControlChars(std::string_view text) noexcept {
    for (const char ch : text) {
        if (ch == '\0' || ch == '\r' || ch == '\n') return true;
    }
    return false;
}

#ifdef _WIN32

using namespace std::chrono_literals;

class WinHandle {
public:
    WinHandle() = default;
    explicit WinHandle(HANDLE handle) : handle_(handle) {}
    WinHandle(WinHandle&& other) noexcept
        : handle_(std::exchange(other.handle_, nullptr)) {}
    WinHandle& operator=(WinHandle&& other) noexcept {
        if (this != &other) {
            Reset();
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }
    WinHandle(const WinHandle&) = delete;
    WinHandle& operator=(const WinHandle&) = delete;
    ~WinHandle() { Reset(); }

    HANDLE Get() const noexcept { return handle_; }

    void Reset() noexcept {
        if (handle_ != nullptr) {
            CloseHandle(std::exchange(handle_, nullptr));
        }
    }

private:
    HANDLE handle_ = nullptr;
};

std::pair<WinHandle, WinHandle> CreateAnonymousPipePair() {
    HANDLE read_handle = nullptr;
    HANDLE write_handle = nullptr;
    if (!CreatePipe(&read_handle, &write_handle, nullptr, 0)) {
        throw std::system_error(
            static_cast<int>(GetLastError()),
            std::system_category(),
            "CreatePipe");
    }
    return {WinHandle(read_handle), WinHandle(write_handle)};
}

std::wstring Utf8ToWide(std::string_view text) {
    if (text.empty()) return {};
    const int length = MultiByteToWideChar(
        CP_UTF8,
        MB_ERR_INVALID_CHARS,
        text.data(),
        static_cast<int>(text.size()),
        nullptr,
        0);
    if (length <= 0) {
        throw std::invalid_argument("Invalid UTF-8 in WSL configuration");
    }
    std::wstring result(static_cast<std::size_t>(length), L'\0');
    if (MultiByteToWideChar(
            CP_UTF8,
            MB_ERR_INVALID_CHARS,
            text.data(),
            static_cast<int>(text.size()),
            result.data(),
            length) <= 0) {
        throw std::invalid_argument("Invalid UTF-8 in WSL configuration");
    }
    return result;
}

struct PseudoConsoleApi {
    using CreateFn = HRESULT (WINAPI*)(COORD, HANDLE, HANDLE, DWORD, HPCON*);
    using ResizeFn = HRESULT (WINAPI*)(HPCON, COORD);
    using CloseFn = void (WINAPI*)(HPCON);

    PseudoConsoleApi() noexcept {
        const HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
        if (kernel == nullptr) return;
        create = reinterpret_cast<CreateFn>(GetProcAddress(kernel, "CreatePseudoConsole"));
        resize = reinterpret_cast<ResizeFn>(GetProcAddress(kernel, "ResizePseudoConsole"));
        close = reinterpret_cast<CloseFn>(GetProcAddress(kernel, "ClosePseudoConsole"));
    }

    CreateFn create = nullptr;
    ResizeFn resize = nullptr;
    CloseFn close = nullptr;
};

COORD ToConPtyCoord(ht::TerminalSize size) noexcept {
    const std::size_t cols = std::clamp<std::size_t>(size.columns, 1, 32767);
    const std::size_t rows = std::clamp<std::size_t>(size.rows, 1, 32767);
    return {static_cast<SHORT>(cols), static_cast<SHORT>(rows)};
}

struct WslProcessState {
    PseudoConsoleApi api;
    HPCON console = nullptr;
    WinHandle input;
    WinHandle output;
    WinHandle child;
    std::atomic<bool> closing{false};
    std::mutex console_mutex;
    std::mutex output_mutex;

    ~WslProcessState() {
        Shutdown();
    }

    void Shutdown() {
        closing.store(true, std::memory_order_release);
        std::lock_guard console_lock(console_mutex);
        if (console == nullptr) return;
        if (child.Get() != nullptr && WaitForSingleObject(child.Get(), 0) == WAIT_TIMEOUT) {
            TerminateProcess(child.Get(), 1);
        }
        {
            std::lock_guard output_lock(output_mutex);
        }
        // 旧版 ConPTY 在输出管道读空前可能在 ClosePseudoConsole 处阻塞
        std::jthread drain([this] {
            char scratch[4096];
            DWORD count = 0;
            while (ReadFile(output.Get(), scratch, sizeof(scratch), &count, nullptr) && count > 0) {}
        });
        api.close(std::exchange(console, nullptr));
        drain.join();
        if (child.Get() != nullptr) {
            WaitForSingleObject(child.Get(), INFINITE);
        }
    }
};

class WslConPtyBackend final : public ht::TerminalBackend {
public:
    explicit WslConPtyBackend(std::shared_ptr<WslProcessState> process)
        : process_(std::move(process)) {}

    huxerui::Task<ht::TerminalResult<ht::TerminalRead>> ReadAsync(std::size_t maximum_bytes) override {
        using Result = ht::TerminalResult<ht::TerminalRead>;
        bool exited_without_output = false;
        const std::size_t limit = std::max<std::size_t>(1, maximum_bytes);
        while (!process_->closing.load(std::memory_order_acquire)) {
            {
                std::lock_guard lock(process_->output_mutex);
                if (process_->closing.load(std::memory_order_acquire)) break;
                DWORD available = 0;
                const bool exited =
                    process_->child.Get() != nullptr &&
                    WaitForSingleObject(process_->child.Get(), 0) == WAIT_OBJECT_0;
                if (!PeekNamedPipe(process_->output.Get(), nullptr, 0, nullptr, &available, nullptr)) {
                    if (GetLastError() != ERROR_BROKEN_PIPE) {
                        co_return Result::Failure(ht::TerminalError{
                            .code = ht::TerminalErrorCode::IoFailed,
                            .message = "Could not inspect WSL output pipe",
                        });
                    }
                    if (exited) co_return BuildExit();
                } else if (available > 0) {
                    const std::size_t to_read = std::min<std::size_t>(limit, available);
                    huxerui::Bytes bytes(to_read);
                    DWORD count = 0;
                    if (!ReadFile(
                            process_->output.Get(),
                            bytes.data(),
                            static_cast<DWORD>(bytes.size()),
                            &count,
                            nullptr)) {
                        co_return Result::Failure(ht::TerminalError{
                            .code = ht::TerminalErrorCode::IoFailed,
                            .message = "Could not read WSL output",
                        });
                    }
                    if (count > 0) {
                        bytes.resize(count);
                        co_return Result::Success(std::move(bytes));
                    }
                } else if (exited && exited_without_output) {
                    co_return BuildExit();
                }
                exited_without_output = exited;
            }
            // 子进程退出后 ConPTY 仍可能异步刷新最后一帧输出
            co_await huxerui::Delay(exited_without_output ? 20ms : 8ms);
        }
        co_return Result::Failure(ht::TerminalError{
            .code = ht::TerminalErrorCode::Closed,
            .message = "WSL session is closed",
        });
    }

    huxerui::Task<ht::TerminalResult<void>> WriteAsync(huxerui::Bytes bytes) override {
        return huxerui::RunWorker([process = process_, bytes = std::move(bytes)]() {
            using Result = ht::TerminalResult<void>;
            std::size_t offset = 0;
            while (offset < bytes.size() && !process->closing.load(std::memory_order_acquire)) {
                DWORD count = 0;
                if (!WriteFile(
                        process->input.Get(),
                        bytes.data() + offset,
                        static_cast<DWORD>(bytes.size() - offset),
                        &count,
                        nullptr) ||
                    count == 0) {
                    return Result::Failure(ht::TerminalError{
                        .code = ht::TerminalErrorCode::IoFailed,
                        .message = "Could not write WSL input",
                    });
                }
                offset += count;
            }
            return offset == bytes.size()
                ? Result::Success()
                : Result::Failure(ht::TerminalError{
                      .code = ht::TerminalErrorCode::Closed,
                      .message = "WSL session is closed",
                  });
        });
    }

    huxerui::Task<ht::TerminalResult<void>> ResizeAsync(ht::TerminalSize size) override {
        return huxerui::RunWorker([process = process_, size]() {
            std::lock_guard lock(process->console_mutex);
            if (process->closing.load(std::memory_order_acquire) || process->console == nullptr) {
                return ht::TerminalResult<void>::Failure(ht::TerminalError{
                    .code = ht::TerminalErrorCode::Closed,
                    .message = "WSL session is closed",
                });
            }
            if (FAILED(process->api.resize(process->console, ToConPtyCoord(size)))) {
                return ht::TerminalResult<void>::Failure(ht::TerminalError{
                    .code = ht::TerminalErrorCode::IoFailed,
                    .message = "Could not resize WSL pseudoconsole",
                });
            }
            return ht::TerminalResult<void>::Success();
        });
    }

    huxerui::Task<ht::TerminalResult<void>> CloseAsync() override {
        return huxerui::RunWorker([process = process_]() {
            process->Shutdown();
            return ht::TerminalResult<void>::Success();
        });
    }

private:
    ht::TerminalResult<ht::TerminalRead> BuildExit() const {
        DWORD code = 0;
        if (process_->child.Get() == nullptr || !GetExitCodeProcess(process_->child.Get(), &code)) {
            return ht::TerminalResult<ht::TerminalRead>::Failure(ht::TerminalError{
                .code = ht::TerminalErrorCode::IoFailed,
                .message = "Could not read WSL exit code",
            });
        }
        return ht::TerminalResult<ht::TerminalRead>::Success(
            ht::TerminalExit{ht::TerminalExitReason::Exited, static_cast<int>(code)});
    }

    std::shared_ptr<WslProcessState> process_;
};

ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>> StartWslConPtySync(
    const WslConfig& config,
    ht::TerminalSize initial_size) {
    using Result = ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>;
    try {
        auto process = std::make_shared<WslProcessState>();
        if (process->api.create == nullptr || process->api.resize == nullptr || process->api.close == nullptr) {
            return Result::Failure(ht::TerminalError{
                .code = ht::TerminalErrorCode::Unsupported,
                .message = "ConPTY is unavailable on this Windows version",
            });
        }

        std::wstring command = Utf8ToWide(FormatWslCommandLine(config));
        auto [console_input, input] = CreateAnonymousPipePair();
        auto [output, console_output] = CreateAnonymousPipePair();
        process->input = std::move(input);
        process->output = std::move(output);

        const HRESULT opened = process->api.create(
            ToConPtyCoord(initial_size),
            console_input.Get(),
            console_output.Get(),
            0,
            &process->console);
        if (FAILED(opened)) {
            throw std::system_error(
                static_cast<int>(opened),
                std::system_category(),
                "CreatePseudoConsole");
        }
        console_input.Reset();
        console_output.Reset();

        SIZE_T attr_bytes = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_bytes);
        std::vector<std::byte> storage(attr_bytes);
        auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!InitializeProcThreadAttributeList(attributes, 1, 0, &attr_bytes)) {
            throw std::system_error(
                static_cast<int>(GetLastError()),
                std::system_category(),
                "InitializeProcThreadAttributeList");
        }
        std::unique_ptr<
            std::remove_pointer_t<LPPROC_THREAD_ATTRIBUTE_LIST>,
            decltype(&DeleteProcThreadAttributeList)>
            cleanup(attributes, DeleteProcThreadAttributeList);

        if (!UpdateProcThreadAttribute(
                attributes,
                0,
                PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
                process->console,
                sizeof(HPCON),
                nullptr,
                nullptr)) {
            throw std::system_error(
                static_cast<int>(GetLastError()),
                std::system_category(),
                "UpdateProcThreadAttribute");
        }

        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        // 保持标准句柄为空，避免宿主进程重定向句柄绕过 ConPTY
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.lpAttributeList = attributes;

        PROCESS_INFORMATION child{};
        if (!CreateProcessW(
                nullptr,
                command.data(),
                nullptr,
                nullptr,
                FALSE,
                EXTENDED_STARTUPINFO_PRESENT,
                nullptr,
                nullptr,
                &startup.StartupInfo,
                &child)) {
            throw std::system_error(
                static_cast<int>(GetLastError()),
                std::system_category(),
                "CreateProcessW");
        }
        process->child = WinHandle(child.hProcess);
        CloseHandle(child.hThread);
        return Result::Success(std::make_unique<WslConPtyBackend>(std::move(process)));
    } catch (const std::invalid_argument& error) {
        return Result::Failure(ht::TerminalError{
            .code = ht::TerminalErrorCode::InvalidConfiguration,
            .message = error.what(),
        });
    } catch (const std::system_error& error) {
        return Result::Failure(ht::TerminalError{
            .code = ht::TerminalErrorCode::StartFailed,
            .message = error.what(),
        });
    }
}

#endif // _WIN32

} // namespace

std::string FormatWslCommandLine(const WslConfig& config) {
    // wsl.exe 的 WslMain 使用不剥离引号的 ParseArgument(CommandLine) 解析 -d / -u，
    // 必须按未加引号的开关令牌构造 Win32 命令行，否则会被当作默认发行版 shell 命令执行。
    std::string cmd = "wsl.exe";
    AppendWin32CommandToken(cmd, "-d");
    AppendWin32CommandToken(cmd, config.distro);
    if (!config.login_account.empty()) {
        AppendWin32CommandToken(cmd, "-u");
        AppendWin32CommandToken(cmd, config.login_account);
    }
    return cmd;
}

huxerui::Task<ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>> ConnectWslAsync(
    WslConfig config,
    ht::TerminalSize initial_size) {
    using Result = ht::TerminalResult<std::unique_ptr<ht::TerminalBackend>>;
    const auto valid = ValidateWslConfig(config);
    if (!valid.ok) {
        co_return Result::Failure(ht::TerminalError{
            .code = ht::TerminalErrorCode::InvalidConfiguration,
            .message = valid.error,
        });
    }
    if (HasInvalidControlChars(config.distro) || HasInvalidControlChars(config.login_account)) {
        co_return Result::Failure(ht::TerminalError{
            .code = ht::TerminalErrorCode::InvalidConfiguration,
            .message = "WSL configuration contains invalid control characters",
        });
    }
#ifdef _WIN32
    co_return co_await huxerui::RunWorker(StartWslConPtySync, std::move(config), initial_size);
#else
    (void)initial_size;
    co_return Result::Failure(ht::TerminalError{
        .code = ht::TerminalErrorCode::Unsupported,
        .message = "WSL sessions are only supported on Windows",
    });
#endif
}

} // namespace paniterm::transport
