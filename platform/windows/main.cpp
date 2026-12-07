import std;
import huxerui;
import paniterm.cli;
import paniterm.log;
import paniterm.settings;
import paniterm.single_instance;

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
    return huxerui::RunApplication();
}
