module;

#include <cstdio>

module paniterm.transport;

import std;
import mcpplibs.os;

namespace paniterm::transport {

namespace {

std::string_view TrimAscii(std::string_view text) noexcept {
    while (!text.empty() &&
           (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' ||
            text.front() == '\n' || text.front() == '\0')) {
        text.remove_prefix(1);
    }
    while (!text.empty() &&
           (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' ||
            text.back() == '\n' || text.back() == '\0')) {
        text.remove_suffix(1);
    }
    return text;
}

std::vector<std::byte> RunProcessCaptureBytes(const char* command) {
#if defined(_WIN32)
    FILE* pipe = _popen(command, "rb");
#else
    FILE* pipe = popen(command, "r");
#endif
    if (!pipe) return {};
    std::vector<std::byte> out;
    std::array<std::byte, 4096> buf{};
    while (true) {
        const std::size_t n = std::fread(buf.data(), 1, buf.size(), pipe);
        if (n > 0) {
            out.insert(out.end(), buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(n));
        }
        if (n < buf.size()) break;
    }
#if defined(_WIN32)
    const int rc = _pclose(pipe);
#else
    const int rc = pclose(pipe);
#endif
    if (rc != 0) return {};
    return out;
}

void AppendUtf8CodePoint(std::string& out, std::uint32_t cp) {
    if (cp == 0 || cp == 0xFEFFU) return;
    if (cp <= 0x7FU) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFU) {
        out.push_back(static_cast<char>(0xC0U | ((cp >> 6U) & 0x1FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else if (cp <= 0xFFFFU) {
        out.push_back(static_cast<char>(0xE0U | ((cp >> 12U) & 0x0FU)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else {
        out.push_back(static_cast<char>(0xF0U | ((cp >> 18U) & 0x07U)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    }
}

std::string DecodeUtf16LeOrUtf8(std::span<const std::byte> raw_bytes) {
    if (raw_bytes.empty()) return {};
    const bool has_bom = raw_bytes.size() >= 2 &&
        static_cast<unsigned char>(raw_bytes[0]) == 0xFFU &&
        static_cast<unsigned char>(raw_bytes[1]) == 0xFEU;
    bool has_nul_odd = false;
    if (!has_bom && raw_bytes.size() >= 2) {
        for (std::size_t i = 1; i < raw_bytes.size(); i += 2) {
            if (raw_bytes[i] == std::byte{0}) {
                has_nul_odd = true;
                break;
            }
        }
    }
    if (!has_bom && !has_nul_odd) {
        std::string text;
        text.reserve(raw_bytes.size());
        for (const std::byte b : raw_bytes) {
            if (b != std::byte{0}) text.push_back(static_cast<char>(b));
        }
        return text;
    }

    std::size_t offset = has_bom ? 2 : 0;
    std::string out;
    out.reserve(raw_bytes.size() / 2);
    while (offset + 1 < raw_bytes.size()) {
        const std::uint16_t lo = static_cast<unsigned char>(raw_bytes[offset]);
        const std::uint16_t hi = static_cast<unsigned char>(raw_bytes[offset + 1]);
        const std::uint16_t unit = static_cast<std::uint16_t>(lo | (hi << 8U));
        offset += 2;
        if (unit >= 0xD800U && unit <= 0xDBFFU && offset + 1 < raw_bytes.size()) {
            const std::uint16_t lo2 = static_cast<unsigned char>(raw_bytes[offset]);
            const std::uint16_t hi2 = static_cast<unsigned char>(raw_bytes[offset + 1]);
            const std::uint16_t trail = static_cast<std::uint16_t>(lo2 | (hi2 << 8U));
            if (trail >= 0xDC00U && trail <= 0xDFFFU) {
                offset += 2;
                const std::uint32_t cp = 0x10000U + (((unit - 0xD800U) << 10U) | (trail - 0xDC00U));
                AppendUtf8CodePoint(out, cp);
                continue;
            }
        }
        AppendUtf8CodePoint(out, unit);
    }
    return out;
}

} // namespace

ValidationResult ValidateContainerConfig(const ContainerConfig& config) {
    if (config.container_name.empty()) {
        return {.ok = false, .error = "Container name or ID is required"};
    }
    return {.ok = true};
}

ValidationResult ValidateWslConfig(const WslConfig& config) {
    if (config.distro.empty()) {
        return {.ok = false, .error = "WSL distribution name is required"};
    }
    return {.ok = true};
}

std::vector<ContainerInfo> ParseContainerPsOutput(
    ContainerRuntime runtime,
    std::string_view stdout_text) {
    std::vector<ContainerInfo> out;
    std::size_t start = 0;
    while (start <= stdout_text.size()) {
        const std::size_t nl = stdout_text.find('\n', start);
        const std::string_view raw_line =
            nl == std::string_view::npos
                ? stdout_text.substr(start)
                : stdout_text.substr(start, nl - start);
        const std::string_view line = TrimAscii(raw_line);
        if (!line.empty()) {
            std::vector<std::string_view> cols;
            std::size_t pos = 0;
            while (pos <= line.size()) {
                const std::size_t tab = line.find('\t', pos);
                if (tab == std::string_view::npos) {
                    cols.push_back(TrimAscii(line.substr(pos)));
                    break;
                }
                cols.push_back(TrimAscii(line.substr(pos, tab - pos)));
                pos = tab + 1;
            }
            if (cols.size() >= 2 && !cols[1].empty()) {
                out.push_back(ContainerInfo{
                    .runtime = runtime,
                    .id = std::string(cols[0]),
                    .name = std::string(cols[1]),
                    .image = cols.size() >= 3 ? std::string(cols[2]) : std::string{},
                    .status = cols.size() >= 4 ? std::string(cols[3]) : std::string{},
                });
            }
        }
        if (nl == std::string_view::npos) break;
        start = nl + 1;
    }
    return out;
}

std::vector<std::string> ParseWslListOutput(std::span<const std::byte> raw_bytes) {
    const std::string text = DecodeUtf16LeOrUtf8(raw_bytes);
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t nl = text.find('\n', start);
        const std::string_view raw_line =
            nl == std::string_view::npos
                ? std::string_view(text).substr(start)
                : std::string_view(text).substr(start, nl - start);
        const std::string_view trimmed = TrimAscii(raw_line);
        if (!trimmed.empty()) {
            out.emplace_back(trimmed);
        }
        if (nl == std::string_view::npos) break;
        start = nl + 1;
    }
    return out;
}

std::vector<ContainerInfo> DiscoverContainers() {
    std::vector<ContainerInfo> result;
    const auto collect = [&result](ContainerRuntime rt, const char* cmd) {
        const auto bytes = RunProcessCaptureBytes(cmd);
        if (bytes.empty()) return;
        const std::string text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        auto items = ParseContainerPsOutput(rt, text);
        result.insert(result.end(), std::make_move_iterator(items.begin()), std::make_move_iterator(items.end()));
    };
#if defined(_WIN32)
    collect(
        ContainerRuntime::Docker,
        "docker ps --format \"{{.ID}}\\t{{.Names}}\\t{{.Image}}\\t{{.Status}}\" 2>nul");
    collect(
        ContainerRuntime::Podman,
        "podman ps --format \"{{.ID}}\\t{{.Names}}\\t{{.Image}}\\t{{.Status}}\" 2>nul");
#else
    collect(
        ContainerRuntime::Docker,
        "sh -c 'command -v docker >/dev/null 2>&1 && docker ps --format \"{{.ID}}\\t{{.Names}}\\t{{.Image}}\\t{{.Status}}\"' 2>/dev/null");
    collect(
        ContainerRuntime::Podman,
        "sh -c 'command -v podman >/dev/null 2>&1 && podman ps --format \"{{.ID}}\\t{{.Names}}\\t{{.Image}}\\t{{.Status}}\"' 2>/dev/null");
#endif
    return result;
}

std::vector<std::string> DiscoverWslDistros() {
    if constexpr (!mcpplibs::os::is_windows) {
        return {};
    } else {
        const auto bytes = RunProcessCaptureBytes("wsl.exe -l -q 2>nul");
        return ParseWslListOutput(bytes);
    }
}

CommandLaunchSpec BuildContainerExecSpec(const ContainerConfig& config) {
    const std::string runtime_bin =
        config.runtime == ContainerRuntime::Podman ? "podman" : "docker";
    const std::string shell_cmd = config.shell.empty() ? std::string("/bin/sh") : config.shell;
    return CommandLaunchSpec{
        .executable = runtime_bin,
        .arguments = {"exec", "-it", config.container_name, shell_cmd},
    };
}

CommandLaunchSpec BuildWslLaunchSpec(const WslConfig& config) {
    CommandLaunchSpec spec{
        .executable = "wsl.exe",
        .arguments = {"-d", config.distro},
    };
    if (!config.login_account.empty()) {
        spec.arguments.emplace_back("-u");
        spec.arguments.push_back(config.login_account);
    }
    return spec;
}

} // namespace paniterm::transport
