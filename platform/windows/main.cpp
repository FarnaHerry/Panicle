#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

import std;
import huxerui;
import paniterm.cli;
import paniterm.log;
import paniterm.settings;
import paniterm.single_instance;

namespace {

struct WindowIconInstaller {
    HWINEVENTHOOK hook = nullptr;
    inline static HICON big_icon = nullptr;
    inline static HICON small_icon = nullptr;

    static void ApplyToWindow(HWND hwnd) noexcept {
        if (hwnd == nullptr || !IsWindow(hwnd)) return;
        const LONG_PTR ex_style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        if ((ex_style & WS_EX_TOOLWINDOW) != 0) return;
        if (GetAncestor(hwnd, GA_ROOT) != hwnd) return;
        if (big_icon != nullptr) {
            SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(big_icon));
            SetClassLongPtrW(hwnd, GCLP_HICON, reinterpret_cast<LONG_PTR>(big_icon));
        }
        if (small_icon != nullptr) {
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(small_icon));
            SetClassLongPtrW(hwnd, GCLP_HICONSM, reinterpret_cast<LONG_PTR>(small_icon));
        }
    }

    static void CALLBACK OnWinEvent(
        HWINEVENTHOOK,
        DWORD event,
        HWND hwnd,
        LONG id_object,
        LONG id_child,
        DWORD,
        DWORD) noexcept {
        if (id_object == OBJID_WINDOW && id_child == CHILDID_SELF &&
            (event == EVENT_OBJECT_CREATE || event == EVENT_OBJECT_SHOW)) {
            ApplyToWindow(hwnd);
        }
    }

    WindowIconInstaller() noexcept {
        wchar_t exe_path[MAX_PATH]{};
        if (GetModuleFileNameW(nullptr, exe_path, MAX_PATH) > 0) {
            ExtractIconExW(exe_path, 0, &big_icon, &small_icon, 1);
        }
        if (big_icon != nullptr || small_icon != nullptr) {
            hook = SetWinEventHook(
                EVENT_OBJECT_CREATE,
                EVENT_OBJECT_SHOW,
                nullptr,
                OnWinEvent,
                GetCurrentProcessId(),
                GetCurrentThreadId(),
                WINEVENT_OUTOFCONTEXT);
        }
    }

    ~WindowIconInstaller() {
        if (hook != nullptr) {
            UnhookWinEvent(hook);
            hook = nullptr;
        }
        if (big_icon != nullptr) {
            DestroyIcon(big_icon);
            big_icon = nullptr;
        }
        if (small_icon != nullptr) {
            DestroyIcon(small_icon);
            small_icon = nullptr;
        }
    }
};

} // namespace

int main(int argc, char** argv) {
    const auto startup_settings = paniterm::session::LoadAppSettings();
    paniterm::log::InitializeLogging(paniterm::log::LogConfig{
        .max_file_bytes = static_cast<std::uintmax_t>(startup_settings.log_max_file_mb) * 1024ULL * 1024ULL,
        .min_level = startup_settings.log_level,
    });
    if (const auto exit_code = paniterm::cli::TryRunCli(argc, argv)) {
        return *exit_code;
    }
    paniterm::session::SingleInstanceGuard single_instance;
    if (!paniterm::session::PrepareGuiSingleInstance(argc, argv, single_instance)) {
        return 0;
    }
    paniterm::log::LogInfo("app", "Paniterm GUI starting on Windows");
    const WindowIconInstaller window_icons;
    return huxerui::RunApplication();
}
