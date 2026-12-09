export module paniterm.log;

import std;

namespace paniterm::log {

export enum class LogLevel {
    Off = 0,
    Error = 1,
    Warn = 2,
    Info = 3,
    Debug = 4,
};

export struct LogConfig {
    std::filesystem::path directory;
    std::uintmax_t max_file_bytes = 5ULL * 1024ULL * 1024ULL;
    LogLevel min_level = LogLevel::Info;
    std::size_t max_retained_files = 30;
};

export std::filesystem::path DefaultLogsDirectory();

export std::string_view LogLevelToString(LogLevel level) noexcept;
export LogLevel ParseLogLevel(std::string_view text) noexcept;

export class Logger {
public:
    using ClockFn = std::function<std::chrono::system_clock::time_point()>;

    Logger();
    explicit Logger(LogConfig config, ClockFn clock = {});
    ~Logger();

    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;

    void Configure(LogConfig config);
    void SetMinLevel(LogLevel level) noexcept;
    void SetMaxFileBytes(std::uintmax_t max_bytes) noexcept;

    [[nodiscard]] LogConfig Configuration() const;
    [[nodiscard]] LogLevel MinLevel() const noexcept;
    [[nodiscard]] std::uintmax_t MaxFileBytes() const noexcept;
    [[nodiscard]] std::filesystem::path Directory() const;
    [[nodiscard]] std::filesystem::path CurrentFilePath() const;

    void Write(LogLevel level, std::string_view category, std::string_view message) noexcept;

    void Error(std::string_view category, std::string_view message) noexcept {
        Write(LogLevel::Error, category, message);
    }
    void Warn(std::string_view category, std::string_view message) noexcept {
        Write(LogLevel::Warn, category, message);
    }
    void Info(std::string_view category, std::string_view message) noexcept {
        Write(LogLevel::Info, category, message);
    }
    void Debug(std::string_view category, std::string_view message) noexcept {
        Write(LogLevel::Debug, category, message);
    }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

export Logger& GlobalLogger();

export void InitializeLogging(LogConfig config = {});
export void ConfigureLogging(LogLevel min_level, std::uintmax_t max_file_bytes) noexcept;
export std::filesystem::path CurrentLogFilePath();

export void LogError(std::string_view category, std::string_view message) noexcept;
export void LogWarn(std::string_view category, std::string_view message) noexcept;
export void LogInfo(std::string_view category, std::string_view message) noexcept;
export void LogDebug(std::string_view category, std::string_view message) noexcept;

} // namespace paniterm::log
