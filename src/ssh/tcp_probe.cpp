module paniterm.ssh;

import std;
import asio;

namespace paniterm::ssh {

// 通过短超时 TCP 握手探测远端端口往返延迟，供后台工作线程调用，严禁在 UI 线程直接阻塞执行
LatencyProbeResult ProbeTcpLatency(std::string_view host, std::uint16_t port, int timeout_ms) {
    if (host.empty() || port == 0) {
        return {};
    }
    const int clamped_timeout = std::clamp(timeout_ms, 200, 10'000);
    try {
        asio::io_context io;
        asio::ip::tcp::resolver resolver(io);
        asio::ip::tcp::socket sock(io);
        asio::steady_timer timer(io);

        LatencyProbeResult result{};
        bool finished = false;
        std::chrono::steady_clock::time_point connect_started{};

        timer.expires_after(std::chrono::milliseconds(clamped_timeout));
        timer.async_wait([&](asio::error_code ec) {
            if (ec == asio::error::operation_aborted || finished) return;
            finished = true;
            resolver.cancel();
            asio::error_code close_ec;
            sock.close(close_ec);
        });

        const std::string host_copy(host);
        const std::string port_str = std::to_string(port);
        resolver.async_resolve(
            host_copy,
            port_str,
            [&](asio::error_code ec, const asio::ip::tcp::resolver::results_type& endpoints) {
                if (finished) return;
                if (ec) {
                    finished = true;
                    timer.cancel();
                    return;
                }
                connect_started = std::chrono::steady_clock::now();
                asio::async_connect(
                    sock,
                    endpoints,
                    [&](asio::error_code connect_ec, const asio::ip::tcp::endpoint&) {
                        if (finished) return;
                        finished = true;
                        timer.cancel();
                        if (!connect_ec) {
                            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - connect_started).count();
                            result.reachable = true;
                            result.rtt_ms = static_cast<int>(std::max<std::int64_t>(1, elapsed));
                        }
                        asio::error_code close_ec;
                        sock.close(close_ec);
                    });
            });

        io.run();
        return result;
    } catch (...) {
        return {};
    }
}

namespace {

std::string_view TrimView(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' ||
                             text.front() == '\r' || text.front() == '\n')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' ||
                             text.back() == '\r' || text.back() == '\n')) {
        text.remove_suffix(1);
    }
    return text;
}

std::string UnquoteOsValue(std::string_view value) {
    value = TrimView(value);
    if (value.size() >= 2 &&
        ((value.front() == '"' && value.back() == '"') ||
         (value.front() == '\'' && value.back() == '\''))) {
        value.remove_prefix(1);
        value.remove_suffix(1);
    }
    return std::string(TrimView(value));
}

std::string LowerAscii(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (unsigned char ch : text) {
        out.push_back(static_cast<char>(std::tolower(ch)));
    }
    return out;
}

std::string ClassifyOsKind(std::string_view os_id, std::string_view pretty_name) {
    const std::string combined = LowerAscii(os_id) + " " + LowerAscii(pretty_name);
    if (combined.find("ubuntu") != std::string::npos) return "ubuntu";
    if (combined.find("debian") != std::string::npos) return "debian";
    if (combined.find("rocky") != std::string::npos) return "rocky";
    if (combined.find("centos") != std::string::npos) return "centos";
    if (combined.find("alpine") != std::string::npos) return "alpine";
    if (combined.find("arch") != std::string::npos) return "arch";
    if (!TrimView(os_id).empty() || !TrimView(pretty_name).empty()) return "linux";
    return {};
}

std::string BuildConciseOsLabel(
    std::string_view os_kind,
    std::string_view version_id,
    std::string_view pretty_name,
    std::string_view os_name) {
    if (os_kind == "debian") {
        return version_id.empty() ? "Debian" : ("Debian " + std::string(version_id));
    }
    if (os_kind == "ubuntu") {
        return version_id.empty() ? "Ubuntu" : ("Ubuntu " + std::string(version_id));
    }
    if (os_kind == "centos") {
        return version_id.empty() ? "CentOS" : ("CentOS " + std::string(version_id));
    }
    if (os_kind == "rocky") {
        return version_id.empty() ? "Rocky Linux" : ("Rocky " + std::string(version_id));
    }
    if (os_kind == "alpine") {
        return version_id.empty() ? "Alpine Linux" : ("Alpine " + std::string(version_id));
    }
    if (os_kind == "arch") {
        return "Arch Linux";
    }
    if (!pretty_name.empty()) {
        return std::string(pretty_name);
    }
    if (!os_name.empty()) {
        return version_id.empty()
            ? std::string(os_name)
            : (std::string(os_name) + " " + std::string(version_id));
    }
    return {};
}

} // namespace

// 生成兼容 POSIX sh 的只读一次性远端系统信息探针，不改动远端状态且避免交互式 shell 初始化开销
std::string BuildRemoteSystemInfoProbeCommand() {
    return
        "sh -c '"
        "printf \"KERNEL=%s\\n\" \"$(uname -r 2>/dev/null)\"; "
        "if [ -r /etc/os-release ]; then "
        "  while IFS= read -r l; do "
        "    case \"$l\" in "
        "      ID=*|VERSION_ID=*|PRETTY_NAME=*|NAME=*) printf \"OS_%s\\n\" \"$l\" ;; "
        "    esac; "
        "  done < /etc/os-release; "
        "elif [ -r /etc/centos-release ]; then "
        "  printf \"OS_PRETTY_NAME=%s\\n\" \"$(head -n 1 /etc/centos-release 2>/dev/null)\"; "
        "elif [ -r /etc/redhat-release ]; then "
        "  printf \"OS_PRETTY_NAME=%s\\n\" \"$(head -n 1 /etc/redhat-release 2>/dev/null)\"; "
        "fi; "
        "tz=\"\"; "
        "if [ -r /etc/timezone ]; then "
        "  tz=$(head -n 1 /etc/timezone 2>/dev/null | tr -d \"\\r\\n\"); "
        "fi; "
        "if [ -z \"$tz\" ] && [ -L /etc/localtime ]; then "
        "  link=$(readlink /etc/localtime 2>/dev/null); "
        "  case \"$link\" in *zoneinfo/*) tz=${link#*zoneinfo/} ;; esac; "
        "fi; "
        "if [ -z \"$tz\" ] && command -v timedatectl >/dev/null 2>&1; then "
        "  tz=$(timedatectl show -p Timezone --value 2>/dev/null | tr -d \"\\r\\n\"); "
        "fi; "
        "if [ -z \"$tz\" ]; then "
        "  tz=$(date +%Z 2>/dev/null | tr -d \"\\r\\n\"); "
        "fi; "
        "printf \"TZ=%s\\n\" \"$tz\"; "
        "if [ -r /proc/uptime ]; then "
        "  read -r up _ < /proc/uptime; "
        "  printf \"UPTIME=%s\\n\" \"$up\"; "
        "fi"
        "'";
}

// 解析远端探针标准输出为结构化系统信息，缺省字段留空以便 UI 降级展示
RemoteSystemInfo ParseRemoteSystemInfoOutput(std::string_view stdout_text) {
    RemoteSystemInfo info{};
    std::string os_id;
    std::string os_version_id;
    std::string os_pretty_name;
    std::string os_name;

    std::size_t pos = 0;
    while (pos < stdout_text.size()) {
        std::size_t end = stdout_text.find('\n', pos);
        if (end == std::string_view::npos) end = stdout_text.size();
        const std::string_view line = TrimView(stdout_text.substr(pos, end - pos));
        pos = end + 1;
        if (line.empty()) continue;

        const std::size_t eq = line.find('=');
        if (eq == std::string_view::npos || eq == 0) continue;
        const std::string_view key = TrimView(line.substr(0, eq));
        const std::string value = UnquoteOsValue(line.substr(eq + 1));
        if (value.empty()) continue;

        if (key == "KERNEL") {
            info.kernel_version = value;
        } else if (key == "TZ") {
            info.timezone = value;
        } else if (key == "UPTIME") {
            try {
                std::size_t parsed = 0;
                const double seconds = std::stod(value, &parsed);
                if (parsed > 0 && std::isfinite(seconds) && seconds >= 0.0) {
                    info.uptime_seconds = seconds;
                }
            } catch (...) {
            }
        } else if (key == "OS_ID") {
            os_id = value;
        } else if (key == "OS_VERSION_ID") {
            os_version_id = value;
        } else if (key == "OS_PRETTY_NAME") {
            os_pretty_name = value;
        } else if (key == "OS_NAME") {
            os_name = value;
        }
    }

    info.os_kind = ClassifyOsKind(os_id, os_pretty_name.empty() ? os_name : os_pretty_name);
    info.os_label = BuildConciseOsLabel(info.os_kind, os_version_id, os_pretty_name, os_name);
    return info;
}

// 将远端运行秒数格式化为紧凑可读时长（中文：206天 8小时；英文：206d 8h）
std::string FormatUptimeSeconds(double seconds, bool zh_locale) {
    if (!std::isfinite(seconds) || seconds < 0.0) {
        return {};
    }
    const auto total_minutes = static_cast<std::uint64_t>(seconds / 60.0);
    const std::uint64_t days = total_minutes / (24ULL * 60ULL);
    const std::uint64_t hours = (total_minutes % (24ULL * 60ULL)) / 60ULL;
    const std::uint64_t minutes = total_minutes % 60ULL;

    if (zh_locale) {
        if (days > 0) {
            return std::to_string(days) + "天 " + std::to_string(hours) + "小时";
        }
        if (hours > 0) {
            return std::to_string(hours) + "小时 " + std::to_string(minutes) + "分钟";
        }
        if (total_minutes == 0) {
            return "< 1分钟";
        }
        return std::to_string(minutes) + "分钟";
    }

    if (days > 0) {
        return std::to_string(days) + "d " + std::to_string(hours) + "h";
    }
    if (hours > 0) {
        return std::to_string(hours) + "h " + std::to_string(minutes) + "m";
    }
    if (total_minutes == 0) {
        return "< 1m";
    }
    return std::to_string(minutes) + "m";
}

} // namespace paniterm::ssh
