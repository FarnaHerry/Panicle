#include <cstdlib>

import std;
import huxerui;
import paniterm.cli;
import paniterm.log;
import paniterm.settings;
import paniterm.single_instance;

extern "C" void g_set_prgname(const char* program_name);
extern "C" void g_set_application_name(const char* application_name);

namespace {

std::filesystem::path ExecutablePath() {
    std::error_code ec;
    return std::filesystem::read_symlink("/proc/self/exe", ec);
}

bool HasBundledGtk() {
    std::error_code ec;
    const auto exe = ExecutablePath();
    if (exe.empty()) {
        return false;
    }
    return std::filesystem::exists(exe.parent_path().parent_path() / "lib" / "libgtk-4.so.1", ec);
}

void PrependBundledXdgDataDir() {
    std::error_code ec;
    const auto exe = ExecutablePath();
    if (exe.empty()) return;
    const auto prefix_share = exe.parent_path().parent_path() / "share";
    if (!std::filesystem::exists(prefix_share / "icons" / "hicolor" / "scalable" / "apps" / "paniterm.svg", ec)) {
        return;
    }
    const char* current = std::getenv("XDG_DATA_DIRS");
    const std::string share_str = prefix_share.string();
    std::string updated = share_str;
    if (current != nullptr && *current != '\0') {
        if (std::string_view(current).find(share_str) != std::string_view::npos) return;
        updated.push_back(':');
        updated.append(current);
    } else {
        updated.append(":/usr/local/share:/usr/share");
    }
    ::setenv("XDG_DATA_DIRS", updated.c_str(), 1);
}

void ConfigureLinuxRuntimeEnvironment() {
    PrependBundledXdgDataDir();
    const char* backend = std::getenv("GDK_BACKEND");
    const char* display = std::getenv("DISPLAY");
    if (HasBundledGtk() &&
        (backend == nullptr || *backend == '\0') &&
        display != nullptr && *display != '\0') {
        ::setenv("GDK_BACKEND", "x11,wayland", 0);
    }

    const char* gio_dir = std::getenv("GIO_MODULE_DIR");
    if (gio_dir == nullptr || *gio_dir == '\0') {
        std::error_code ec;
        for (const char* candidate : {
                 "/usr/lib/x86_64-linux-gnu/gio/modules",
                 "/usr/lib64/gio/modules",
             }) {
            if (std::filesystem::is_directory(candidate, ec)) {
                ::setenv("GIO_MODULE_DIR", candidate, 0);
                break;
            }
        }
    }
}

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
    paniterm::log::LogInfo("app", "Paniterm GUI starting on Linux");
    ::g_set_prgname("paniterm");
    ::g_set_application_name("Paniterm");
    ConfigureLinuxRuntimeEnvironment();
    return huxerui::RunApplication();
}
