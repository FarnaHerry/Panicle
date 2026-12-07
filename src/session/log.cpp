module;

#include <cstdio>
#include <ctime>
#ifndef _WIN32
#include <sys/stat.h>
#endif

module paniterm.log;

import std;
import mcpplibs.os;

namespace paniterm::log {

namespace {

std::tm ToLocalTm(std::time_t raw) noexcept {
    std::tm out{};
#ifdef _WIN32
    ::localtime_s(&out, &raw);
#else
    ::localtime_r(&raw, &out);
#endif
    return out;
}

std::string FormatDay(std::chrono::system_clock::time_point tp) {
    const std::time_t sec = std::chrono::system_clock::to_time_t(tp);
    const std::tm tm = ToLocalTm(sec);
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    return std::string(buf);
}

std::string FormatTimestamp(std::chrono::system_clock::time_point tp) {
    const std::time_t sec = std::chrono::system_clock::to_time_t(tp);
    const std::tm tm = ToLocalTm(sec);
    const auto ms_total = std::chrono::duration_cast<std::chrono::milliseconds>(tp.time_since_epoch()).count();
    long long ms = ms_total % 1000;
    if (ms < 0) ms += 1000;
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d.%03lld",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec, ms);
    return std::string(buf);
}

std::string SanitizeSingleLine(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char ch : text) {
        if (ch == '\r' || ch == '\n') {
            out.push_back(' ');
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

std::filesystem::path MakePartPath(
    const std::filesystem::path& dir,
    const std::string& day,
    std::uint32_t part) {
    if (part == 0) {
        return dir / ("paniterm-" + day + ".log");
    }
    return dir / ("paniterm-" + day + "." + std::to_string(part) + ".log");
}

std::optional<std::uint32_t> ParsePartNumber(std::string_view filename, std::string_view day) {
    const std::string prefix = "paniterm-" + std::string(day);
    if (!filename.starts_with(prefix) || !filename.ends_with(".log")) {
        return std::nullopt;
    }
    const std::string_view mid = filename.substr(prefix.size(), filename.size() - prefix.size() - 4);
    if (mid.empty()) {
        return 0U;
    }
    if (!mid.starts_with('.')) {
        return std::nullopt;
    }
    const std::string_view num_str = mid.substr(1);
    if (num_str.empty()) {
        return std::nullopt;
    }
    std::uint32_t part = 0;
    for (const char ch : num_str) {
        if (ch < '0' || ch > '9') return std::nullopt;
        const std::uint32_t digit = static_cast<std::uint32_t>(ch - '0');
        if (part > (std::numeric_limits<std::uint32_t>::max() - digit) / 10U) {
            return std::nullopt;
        }
        part = part * 10U + digit;
    }
    return part == 0U ? std::nullopt : std::optional<std::uint32_t>(part);
}

} // namespace

std::filesystem::path DefaultLogsDirectory() {
    if (const auto st = mcpplibs::os::dirs::state(); st.has_value() && !st->empty()) {
        return *st / "paniterm" / "logs";
    }
    if (const auto data = mcpplibs::os::dirs::data(); data.has_value() && !data->empty()) {
        return *data / "paniterm" / "logs";
    }
    if (const auto cfg = mcpplibs::os::dirs::config(); cfg.has_value() && !cfg->empty()) {
        return *cfg / "paniterm" / "logs";
    }
    return mcpplibs::os::dirs::temp() / "paniterm" / "logs";
}

std::string_view LogLevelToString(LogLevel level) noexcept {
    switch (level) {
        case LogLevel::Off: return "off";
        case LogLevel::Error: return "error";
        case LogLevel::Warn: return "warn";
        case LogLevel::Info: return "info";
        case LogLevel::Debug: return "debug";
    }
    return "info";
}

LogLevel ParseLogLevel(std::string_view text) noexcept {
    if (text == "off") return LogLevel::Off;
    if (text == "error") return LogLevel::Error;
    if (text == "warn") return LogLevel::Warn;
    if (text == "debug") return LogLevel::Debug;
    return LogLevel::Info;
}

struct Logger::Impl {
    mutable std::mutex mutex;
    LogConfig config;
    ClockFn clock;
    std::atomic<LogLevel> min_level{LogLevel::Info};
    std::atomic<std::uintmax_t> max_file_bytes{5ULL * 1024ULL * 1024ULL};

    std::ofstream stream;
    std::string current_day;
    std::uint32_t current_part = 0;
    std::filesystem::path current_path;
    std::uintmax_t current_bytes = 0;

    std::chrono::system_clock::time_point Now() const {
        return clock ? clock() : std::chrono::system_clock::now();
    }

    bool OpenPartLocked(const std::filesystem::path& path, const std::string& day, std::uint32_t part) {
        std::error_code ec;
        if (!config.directory.empty()) {
            std::filesystem::create_directories(config.directory, ec);
        }
        stream.close();
        stream.clear();
        stream.open(path, std::ios::binary | std::ios::app);
        if (!stream.is_open()) {
            current_path.clear();
            current_bytes = 0;
            return false;
        }
#ifndef _WIN32
        ::chmod(path.c_str(), 0600);
#endif
        const std::uintmax_t existing = std::filesystem::file_size(path, ec);
        current_bytes = ec ? 0 : existing;
        current_day = day;
        current_part = part;
        current_path = path;
        return true;
    }

    std::uint32_t FindResumePartLocked(const std::string& day, std::uintmax_t line_bytes, std::uintmax_t limit) const {
        std::uint32_t highest = 0;
        bool found_any = false;
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(config.directory, ec)) {
            if (ec) break;
            if (!entry.is_regular_file(ec)) continue;
            const std::string name = mcpplibs::os::fs::utf8(entry.path().filename());
            const auto part = ParsePartNumber(name, day);
            if (!part.has_value()) continue;
            if (!found_any || *part > highest) {
                highest = *part;
                found_any = true;
            }
        }
        if (!found_any) return 0;

        const std::filesystem::path candidate = MakePartPath(config.directory, day, highest);
        const std::uintmax_t existing = std::filesystem::file_size(candidate, ec);
        if (!ec && limit > 0 && existing > 0 && existing + line_bytes > limit) {
            return highest + 1;
        }
        return highest;
    }

    bool EnsureTargetLocked(const std::string& day, std::uintmax_t line_bytes) {
        if (config.directory.empty()) {
            config.directory = DefaultLogsDirectory();
        }
        const std::uintmax_t limit = max_file_bytes.load(std::memory_order_acquire);
        if (!stream.is_open() || current_day != day) {
            std::error_code ec;
            std::filesystem::create_directories(config.directory, ec);
            const std::uint32_t part = FindResumePartLocked(day, line_bytes, limit);
            return OpenPartLocked(MakePartPath(config.directory, day, part), day, part);
        }
        if (limit > 0 && current_bytes > 0 && current_bytes + line_bytes > limit) {
            const std::uint32_t next_part = current_part + 1;
            return OpenPartLocked(MakePartPath(config.directory, day, next_part), day, next_part);
        }
        return true;
    }
};

Logger::Logger() : Logger(LogConfig{}) {}

Logger::Logger(LogConfig config, ClockFn clock)
    : impl_(std::make_unique<Impl>()) {
    impl_->clock = std::move(clock);
    Configure(std::move(config));
}

Logger::~Logger() = default;

void Logger::Configure(LogConfig config) {
    if (config.directory.empty()) {
        config.directory = DefaultLogsDirectory();
    }
    std::lock_guard lock(impl_->mutex);
    const bool dir_changed = impl_->config.directory != config.directory;
    impl_->config = std::move(config);
    impl_->min_level.store(impl_->config.min_level, std::memory_order_release);
    impl_->max_file_bytes.store(impl_->config.max_file_bytes, std::memory_order_release);
    if (dir_changed) {
        impl_->stream.close();
        impl_->current_day.clear();
        impl_->current_part = 0;
        impl_->current_path.clear();
        impl_->current_bytes = 0;
    }
}

void Logger::SetMinLevel(LogLevel level) noexcept {
    impl_->min_level.store(level, std::memory_order_release);
}

void Logger::SetMaxFileBytes(std::uintmax_t max_bytes) noexcept {
    impl_->max_file_bytes.store(max_bytes, std::memory_order_release);
}

LogLevel Logger::MinLevel() const noexcept {
    return impl_->min_level.load(std::memory_order_acquire);
}

std::uintmax_t Logger::MaxFileBytes() const noexcept {
    return impl_->max_file_bytes.load(std::memory_order_acquire);
}

std::filesystem::path Logger::Directory() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->config.directory;
}

std::filesystem::path Logger::CurrentFilePath() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->current_path;
}

void Logger::Write(LogLevel level, std::string_view category, std::string_view message) noexcept {
    if (level == LogLevel::Off) return;
    const LogLevel min_lv = impl_->min_level.load(std::memory_order_acquire);
    if (min_lv == LogLevel::Off || static_cast<int>(level) > static_cast<int>(min_lv)) {
        return;
    }

    try {
        const auto now = impl_->Now();
        const std::string day = FormatDay(now);
        std::string line;
        line.reserve(message.size() + category.size() + 48);
        line += FormatTimestamp(now);
        line += " [";
        switch (level) {
            case LogLevel::Error: line += "ERROR"; break;
            case LogLevel::Warn:  line += "WARN"; break;
            case LogLevel::Info:  line += "INFO"; break;
            case LogLevel::Debug: line += "DEBUG"; break;
            case LogLevel::Off:   break;
        }
        line += "] ";
        if (!category.empty()) {
            line += '[';
            line += SanitizeSingleLine(category);
            line += "] ";
        }
        line += SanitizeSingleLine(message);
        line += '\n';

        std::lock_guard lock(impl_->mutex);
        if (!impl_->EnsureTargetLocked(day, line.size())) {
            return;
        }
        impl_->stream.write(line.data(), static_cast<std::streamsize>(line.size()));
        if (impl_->stream.good()) {
            impl_->current_bytes += line.size();
            impl_->stream.flush();
        }
    } catch (...) {
        // Logging failures must never propagate exceptions into callers.
    }
}

Logger& GlobalLogger() {
    static Logger instance;
    return instance;
}

void InitializeLogging(LogConfig config) {
    GlobalLogger().Configure(std::move(config));
}

void ConfigureLogging(LogLevel min_level, std::uintmax_t max_file_bytes) noexcept {
    GlobalLogger().SetMinLevel(min_level);
    GlobalLogger().SetMaxFileBytes(max_file_bytes);
}

std::filesystem::path CurrentLogFilePath() {
    return GlobalLogger().CurrentFilePath();
}

void LogError(std::string_view category, std::string_view message) noexcept {
    GlobalLogger().Error(category, message);
}

void LogWarn(std::string_view category, std::string_view message) noexcept {
    GlobalLogger().Warn(category, message);
}

void LogInfo(std::string_view category, std::string_view message) noexcept {
    GlobalLogger().Info(category, message);
}

void LogDebug(std::string_view category, std::string_view message) noexcept {
    GlobalLogger().Debug(category, message);
}

} // namespace paniterm::log
