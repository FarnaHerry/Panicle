module;

#include <cstdio>
#include <ctime>
#ifndef _WIN32
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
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

struct ParsedLogFile {
    std::string day;
    std::uint32_t part = 0;
    std::filesystem::path path;
};

std::optional<ParsedLogFile> ParseAnyLogFile(const std::filesystem::path& path) {
    const std::string name = mcpplibs::os::fs::utf8(path.filename());
    if (!name.starts_with("paniterm-") || !name.ends_with(".log") || name.size() < 23) {
        return std::nullopt;
    }
    const std::string_view day(name.data() + 9, 10);
    for (std::size_t i = 0; i < 10; ++i) {
        if (i == 4 || i == 7) {
            if (day[i] != '-') return std::nullopt;
        } else if (day[i] < '0' || day[i] > '9') {
            return std::nullopt;
        }
    }
    const auto part = ParsePartNumber(name, day);
    if (!part.has_value()) return std::nullopt;
    return ParsedLogFile{.day = std::string(day), .part = *part, .path = path};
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

#ifdef _WIN32
    std::ofstream stream;
#else
    int fd = -1;
#endif
    std::string current_day;
    std::uint32_t current_part = 0;
    std::filesystem::path current_path;
    std::uintmax_t current_bytes = 0;

    ~Impl() {
        CloseFileLocked();
    }

    void CloseFileLocked() noexcept {
#ifdef _WIN32
        stream.close();
        stream.clear();
#else
        if (fd >= 0) {
            (void)::close(fd);
            fd = -1;
        }
#endif
    }

    bool IsOpenLocked() const noexcept {
#ifdef _WIN32
        return stream.is_open();
#else
        return fd >= 0;
#endif
    }

    std::chrono::system_clock::time_point Now() const {
        return clock ? clock() : std::chrono::system_clock::now();
    }

    void PruneOldLogsLocked() const {
        if (config.max_retained_files == 0 || config.directory.empty()) return;
        std::vector<ParsedLogFile> files;
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(config.directory, ec)) {
            if (ec) break;
            std::error_code entry_ec;
            if (!entry.is_regular_file(entry_ec) || entry_ec) continue;
            if (auto parsed = ParseAnyLogFile(entry.path()); parsed.has_value()) {
                files.push_back(std::move(*parsed));
            }
        }
        if (files.size() <= config.max_retained_files) return;
        std::ranges::sort(files, [](const ParsedLogFile& a, const ParsedLogFile& b) {
            if (a.day != b.day) return a.day > b.day;
            return a.part > b.part;
        });
        for (std::size_t i = config.max_retained_files; i < files.size(); ++i) {
            if (files[i].path == current_path) continue;
            std::error_code rm_ec;
            std::filesystem::remove(files[i].path, rm_ec);
        }
    }

    bool OpenPartLocked(const std::filesystem::path& path, const std::string& day, std::uint32_t part) {
        std::error_code ec;
        if (!config.directory.empty()) {
            const bool created = std::filesystem::create_directories(config.directory, ec);
#ifndef _WIN32
            if (created) {
                (void)::chmod(config.directory.c_str(), 0700);
            }
#else
            (void)created;
#endif
        }
        CloseFileLocked();
#ifdef _WIN32
        stream.open(path, std::ios::binary | std::ios::app);
        if (!stream.is_open()) {
            current_path.clear();
            current_bytes = 0;
            return false;
        }
        const std::uintmax_t existing = std::filesystem::file_size(path, ec);
        current_bytes = ec ? 0 : existing;
#else
        // 原子以 0600 权限创建日志文件，消除默认 umask 竞态窗口
        const int new_fd = ::open(path.c_str(), O_CREAT | O_WRONLY | O_APPEND | O_CLOEXEC, 0600);
        if (new_fd < 0) {
            current_path.clear();
            current_bytes = 0;
            return false;
        }
        (void)::fchmod(new_fd, 0600);
        fd = new_fd;
        struct stat st{};
        current_bytes = (::fstat(fd, &st) == 0 && st.st_size > 0)
            ? static_cast<std::uintmax_t>(st.st_size)
            : 0;
#endif
        current_day = day;
        current_part = part;
        current_path = path;
        PruneOldLogsLocked();
        return true;
    }

    std::uint32_t FindResumePartLocked(const std::string& day, std::uintmax_t line_bytes, std::uintmax_t limit) const {
        std::uint32_t highest = 0;
        bool found_any = false;
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(config.directory, ec)) {
            if (ec) break;
            std::error_code entry_ec;
            if (!entry.is_regular_file(entry_ec) || entry_ec) continue;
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
        if (!IsOpenLocked() || current_day != day) {
            std::error_code ec;
            const bool created = std::filesystem::create_directories(config.directory, ec);
#ifndef _WIN32
            if (created) (void)::chmod(config.directory.c_str(), 0700);
#else
            (void)created;
#endif
            const std::uint32_t part = FindResumePartLocked(day, line_bytes, limit);
            return OpenPartLocked(MakePartPath(config.directory, day, part), day, part);
        }
#ifndef _WIN32
        struct stat st{};
        if (::fstat(fd, &st) == 0 && st.st_size >= 0) {
            current_bytes = static_cast<std::uintmax_t>(st.st_size);
        }
#else
        std::error_code sz_ec;
        const std::uintmax_t actual_sz = std::filesystem::file_size(current_path, sz_ec);
        if (!sz_ec) current_bytes = std::max(current_bytes, actual_sz);
#endif
        if (limit > 0 && current_bytes > 0 && current_bytes + line_bytes > limit) {
            const std::uint32_t next_part = current_part + 1;
            return OpenPartLocked(MakePartPath(config.directory, day, next_part), day, next_part);
        }
        return true;
    }

    void AppendLineLocked(const std::string& line) {
#ifdef _WIN32
        stream.write(line.data(), static_cast<std::streamsize>(line.size()));
        if (stream.good()) {
            current_bytes += line.size();
            stream.flush();
        }
#else
        if (fd < 0) return;
        int lrc = 0;
        do {
            lrc = ::flock(fd, LOCK_EX);
        } while (lrc < 0 && errno == EINTR);
        std::size_t written = 0;
        while (written < line.size()) {
            const ssize_t n = ::write(fd, line.data() + written, line.size() - written);
            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            written += static_cast<std::size_t>(n);
        }
        if (written > 0) current_bytes += written;
        if (lrc == 0) {
            (void)::flock(fd, LOCK_UN);
        }
#endif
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
        impl_->CloseFileLocked();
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

// 取得包含动态级别和轮转阈值的完整快照，便于恢复临时日志设置
LogConfig Logger::Configuration() const {
    std::lock_guard lock(impl_->mutex);
    auto config = impl_->config;
    config.min_level = MinLevel();
    config.max_file_bytes = MaxFileBytes();
    return config;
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
        impl_->AppendLineLocked(line);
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
