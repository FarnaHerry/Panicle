#include <cstdlib>

import std;
import huxerui;
import paniterm.cli;
import paniterm.log;
import paniterm.settings;
import paniterm.single_instance;

extern "C" void g_set_prgname(const char* program_name);

namespace {

bool HasBundledGtk() {
    std::error_code ec;
    const auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (ec || exe.empty()) {
        return false;
    }
    return std::filesystem::exists(exe.parent_path().parent_path() / "lib" / "libgtk-4.so.1", ec);
}

void ConfigureLinuxRuntimeEnvironment() {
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
    ConfigureLinuxRuntimeEnvironment();
    return huxerui::RunApplication();
}
