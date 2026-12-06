import huxerui;
import panicle.cli;
import panicle.single_instance;

int main(int argc, char** argv) {
    if (const auto exit_code = panicle::cli::TryRunCli(argc, argv)) {
        return *exit_code;
    }
    panicle::session::SingleInstanceGuard single_instance;
    if (!panicle::session::PrepareGuiSingleInstance(argc, argv, single_instance)) {
        return 0;
    }
    return huxerui::RunApplication();
}
