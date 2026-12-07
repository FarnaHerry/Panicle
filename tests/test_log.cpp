#ifndef _WIN32
#include <sys/stat.h>
#endif

import std;
import mcpplibs.mtest;
import paniterm.log;

using namespace mcpplibs::mtest;
namespace plog = paniterm::log;

namespace {

std::chrono::system_clock::time_point MakeUtcTime(int year, int month, int day, int hour = 12) {
    std::tm tm{};
    tm.tm_year = year - 1900;
    tm.tm_mon = month - 1;
    tm.tm_mday = day;
    tm.tm_hour = hour;
    tm.tm_min = 0;
    tm.tm_sec = 0;
    tm.tm_isdst = -1;
    return std::chrono::system_clock::from_time_t(std::mktime(&tm));
}

std::string ReadAll(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

} // namespace

UTest log_daily_and_size_rolling{"Logger creates logs dir, rolls by size within a day, and switches on new day", [] {
    const auto base = std::filesystem::temp_directory_path() / "paniterm_test_logs_roll";
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    const auto logs_dir = base / "logs";

    auto current_tp = std::make_shared<std::chrono::system_clock::time_point>(MakeUtcTime(2026, 12, 7, 10));
    {
        plog::Logger logger(
            plog::LogConfig{
                .directory = logs_dir,
                .max_file_bytes = 120,
                .min_level = plog::LogLevel::Info,
            },
            [current_tp] { return *current_tp; });

        // First two lines should roll once size exceeds 120 bytes.
        logger.Info("ssh", "01234567890123456789012345678901234567890123456789");
        const auto first_path = logger.CurrentFilePath();
        expect(eq(first_path.filename().string(), std::string("paniterm-2026-12-07.log")));

        logger.Info("ssh", "abcdefghijklmnopqrstuvwxyz0123456789abcdefghijklmnopqrstuvwxyz");
        const auto second_path = logger.CurrentFilePath();
        expect(eq(second_path.filename().string(), std::string("paniterm-2026-12-07.1.log")));

        logger.Info("sftp", "another-line-that-rolls-to-part-2-for-today-0123456789abcdef");
        const auto third_path = logger.CurrentFilePath();
        expect(eq(third_path.filename().string(), std::string("paniterm-2026-12-07.2.log")));

        // Debug should be ignored when min_level is Info.
        logger.Debug("ssh", "debug-should-not-appear");
        expect(ReadAll(third_path).find("debug-should-not-appear") == std::string::npos);

        // Next day switches back to unnumbered daily file.
        *current_tp = MakeUtcTime(2026, 12, 8, 9);
        logger.Warn("app", "next-day-entry");
        expect(eq(logger.CurrentFilePath().filename().string(), std::string("paniterm-2026-12-08.log")));
    }

    // Reopening on 2026-12-07 resumes or advances past full parts cleanly.
    {
        plog::Logger reopened(
            plog::LogConfig{
                .directory = logs_dir,
                .max_file_bytes = 120,
                .min_level = plog::LogLevel::Info,
            },
            [] { return MakeUtcTime(2026, 12, 7, 23); });
        reopened.Error("tunnel", "reopened-session-error-message-exceeding-limit-check-0123456789");
        expect(eq(reopened.CurrentFilePath().filename().string(), std::string("paniterm-2026-12-07.3.log")));
    }

    std::filesystem::remove_all(base, ec);
}};

UTest log_thread_safety{"Logger handles concurrent writes without interleaving lines", [] {
    const auto logs_dir = std::filesystem::temp_directory_path() / "paniterm_test_logs_mt";
    std::error_code ec;
    std::filesystem::remove_all(logs_dir, ec);

    {
        plog::Logger logger(
            plog::LogConfig{
                .directory = logs_dir,
                .max_file_bytes = 1024 * 1024,
                .min_level = plog::LogLevel::Debug,
            },
            [] { return MakeUtcTime(2026, 12, 7, 14); });

        std::vector<std::thread> workers;
        for (int t = 0; t < 4; ++t) {
            workers.emplace_back([&logger, t] {
                for (int i = 0; i < 25; ++i) {
                    logger.Info("worker", "thread=" + std::to_string(t) + " seq=" + std::to_string(i));
                }
            });
        }
        for (auto& w : workers) {
            w.join();
        }
    }

    const std::string content = ReadAll(logs_dir / "paniterm-2026-12-07.log");
    std::size_t lines = 0;
    for (const char ch : content) {
        if (ch == '\n') ++lines;
    }
    expect(eq(lines, std::size_t{100}));

    std::filesystem::remove_all(logs_dir, ec);
}};

UTest log_retention_and_permissions{"Logger prunes old rotated files and creates 0600 files on POSIX", [] {
    const auto suffix = std::to_string(
        static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto logs_dir = std::filesystem::temp_directory_path() / ("paniterm_test_logs_retain_" + suffix);
    std::error_code ec;
    std::filesystem::remove_all(logs_dir, ec);

    {
        plog::Logger logger(
            plog::LogConfig{
                .directory = logs_dir,
                .max_file_bytes = 80,
                .min_level = plog::LogLevel::Info,
                .max_retained_files = 2,
            },
            [] { return MakeUtcTime(2026, 12, 7, 16); });
        for (int i = 0; i < 6; ++i) {
            logger.Info("retain", "0123456789abcdefghijklmnopqrstuvwxyz0123456789-" + std::to_string(i));
        }
#ifndef _WIN32
        struct stat st{};
        expect(eq(::stat(logger.CurrentFilePath().c_str(), &st), 0));
        expect(eq(static_cast<unsigned int>(st.st_mode & 0777U), 0600U));
#endif
    }

    std::size_t count = 0;
    for (const auto& entry : std::filesystem::directory_iterator(logs_dir, ec)) {
        if (entry.is_regular_file(ec)) ++count;
    }
    expect(eq(count, std::size_t{2}));
    std::filesystem::remove_all(logs_dir, ec);
}};
