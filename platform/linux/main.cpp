import huxerui;
import paniterm.cli;
import paniterm.single_instance;

int main(int argc, char** argv) {
    if (const auto exit_code = paniterm::cli::TryRunCli(argc, argv)) {
        return *exit_code;
    }
    paniterm::session::SingleInstanceGuard single_instance;
    if (!paniterm::session::PrepareGuiSingleInstance(argc, argv, single_instance)) {
        return 0;
    }
    return huxerui::RunApplication();
}
