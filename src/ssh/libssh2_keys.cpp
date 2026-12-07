module;

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include <libssh2.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/ecp.h>
#include <mbedtls/entropy.h>
#include <mbedtls/pk.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/sha256.h>

module paniterm.ssh;

import std;
import mcpplibs.os;
import huxerui.terminal;
import paniterm.ssh.state;

namespace paniterm::ssh {

namespace {

namespace ht = huxerui::terminal;

std::vector<std::byte> Base64Decode(std::string_view input) {
    static constexpr int kInvalid = -1;
    std::array<int, 256> table{};
    table.fill(kInvalid);
    for (int i = 0; i < 26; ++i) {
        table[static_cast<std::size_t>('A' + i)] = i;
        table[static_cast<std::size_t>('a' + i)] = 26 + i;
    }
    for (int i = 0; i < 10; ++i) {
        table[static_cast<std::size_t>('0' + i)] = 52 + i;
    }
    table[static_cast<std::size_t>('+')] = 62;
    table[static_cast<std::size_t>('/')] = 63;

    std::vector<std::byte> out;
    int val = 0;
    int valb = -8;
    for (const unsigned char c : input) {
        if (c == '=') break;
        const int d = table[c];
        if (d == kInvalid) continue;
        val = (val << 6) + d;
        valb += 6;
        if (valb >= 0) {
            out.push_back(static_cast<std::byte>((val >> valb) & 0xFF));
            valb -= 8;
        }
    }
    return out;
}

void AppendSshString(std::vector<std::byte>& buf, std::span<const std::byte> data) {
    const auto len = static_cast<std::uint32_t>(data.size());
    buf.push_back(static_cast<std::byte>((len >> 24) & 0xFF));
    buf.push_back(static_cast<std::byte>((len >> 16) & 0xFF));
    buf.push_back(static_cast<std::byte>((len >> 8) & 0xFF));
    buf.push_back(static_cast<std::byte>(len & 0xFF));
    buf.insert(buf.end(), data.begin(), data.end());
}

void AppendSshString(std::vector<std::byte>& buf, std::string_view text) {
    AppendSshString(buf, std::as_bytes(std::span{text.data(), text.size()}));
}

struct ParsedPublicLine {
    std::string key_type;
    std::string blob_b64;
    std::string comment;
};

ParsedPublicLine ParsePublicLine(std::string_view line) {
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r' || line.back() == ' ')) {
        line.remove_suffix(1);
    }
    while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) {
        line.remove_prefix(1);
    }
    ParsedPublicLine parsed;
    if (line.empty() || line.front() == '#') return parsed;
    const auto sp1 = line.find_first_of(" \t");
    if (sp1 == std::string_view::npos) return parsed;
    parsed.key_type = std::string(line.substr(0, sp1));
    std::string_view rest = line.substr(sp1 + 1);
    while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) rest.remove_prefix(1);
    const auto sp2 = rest.find_first_of(" \t");
    if (sp2 == std::string_view::npos) {
        parsed.blob_b64 = std::string(rest);
        return parsed;
    }
    parsed.blob_b64 = std::string(rest.substr(0, sp2));
    rest = rest.substr(sp2 + 1);
    while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) rest.remove_prefix(1);
    parsed.comment = std::string(rest);
    return parsed;
}

bool LooksLikePrivateKeyName(std::string_view stem) {
    return stem.starts_with("id_") || stem.ends_with(".pem") || stem.ends_with(".key");
}

std::string SanitizeKeyComment(std::string_view comment) {
    std::string out;
    out.reserve(comment.size());
    for (const char ch : comment) {
        if (ch == '\r' || ch == '\n' || ch == '\0') continue;
        out.push_back(ch);
    }
    return out;
}

// 写入私钥文件并在 POSIX 上直接以 0600 创建，消除落盘后改权限的时间窗口
bool WritePrivateKeyFileExclusive(const std::filesystem::path& path, std::string_view content) {
#ifndef _WIN32
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    std::size_t offset = 0;
    while (offset < content.size()) {
        const ssize_t n = ::write(fd, content.data() + offset, content.size() - offset);
        if (n < 0) {
            if (errno == EINTR) continue;
            (void)::close(fd);
            std::error_code ec;
            std::filesystem::remove(path, ec);
            return false;
        }
        offset += static_cast<std::size_t>(n);
    }
    if (::close(fd) != 0) {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        return false;
    }
    return true;
#else
    if (!mcpplibs::os::fs::write_atomic(path, content).has_value()) {
        return false;
    }
    std::error_code ec;
    std::filesystem::permissions(
        path,
        std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
        std::filesystem::perm_options::replace,
        ec);
    return true;
#endif
}

struct ParsedKnownHostLine {
    bool is_entry = false;
    std::string host_pattern;
    std::string key_type;
    std::string key_b64;
};

ParsedKnownHostLine ParseKnownHostLine(std::string_view raw_line) {
    std::string_view line = raw_line;
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
        line.remove_suffix(1);
    }
    while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) {
        line.remove_prefix(1);
    }
    if (line.empty() || line.front() == '#') return {};

    auto next_field = [](std::string_view& rest) -> std::string_view {
        while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) {
            rest.remove_prefix(1);
        }
        if (rest.empty()) return {};
        const auto sp = rest.find_first_of(" \t");
        if (sp == std::string_view::npos) {
            const auto tok = rest;
            rest = {};
            return tok;
        }
        const auto tok = rest.substr(0, sp);
        rest = rest.substr(sp + 1);
        return tok;
    };

    std::string_view rest = line;
    std::string_view first = next_field(rest);
    if (first.empty()) return {};
    // 跳过 @cert-authority / @revoked 等特殊标记行，保留原行不作为普通主机条目误删
    if (first.front() == '@') return {};

    const std::string_view key_type = next_field(rest);
    const std::string_view key_b64 = next_field(rest);
    if (key_type.empty() || key_b64.empty()) return {};

    return ParsedKnownHostLine{
        .is_entry = true,
        .host_pattern = first.starts_with("|1|") ? std::string("<hashed>") : std::string(first),
        .key_type = std::string(key_type),
        .key_b64 = std::string(key_b64),
    };
}

std::vector<std::string> SplitLinesPreservingNewlines(std::string_view content) {
    std::vector<std::string> lines;
    std::size_t pos = 0;
    while (pos < content.size()) {
        const auto nl = content.find('\n', pos);
        if (nl == std::string_view::npos) {
            lines.emplace_back(content.substr(pos));
            break;
        }
        lines.emplace_back(content.substr(pos, nl - pos + 1));
        pos = nl + 1;
    }
    return lines;
}

bool RewriteKnownHostsFile(
    const std::filesystem::path& known_hosts_path,
    const std::vector<std::string>& lines) {
    std::string joined;
    for (const auto& l : lines) joined += l;
    if (!mcpplibs::os::fs::write_atomic(known_hosts_path, joined).has_value()) {
        return false;
    }
#ifndef _WIN32
    (void)::chmod(known_hosts_path.c_str(), 0600);
#endif
    return true;
}

} // namespace

void SecureClearString(std::string& value) noexcept {
    if (!value.empty()) {
        mbedtls_platform_zeroize(value.data(), value.size());
    }
    value.clear();
}

std::filesystem::path DefaultSshDir() {
    if (const auto home = mcpplibs::os::dirs::home(); home.has_value() && !home->empty()) {
        return *home / ".ssh";
    }
    if (const auto cfg = mcpplibs::os::dirs::config(); cfg.has_value() && !cfg->empty()) {
        return *cfg / "paniterm" / "ssh";
    }
    return mcpplibs::os::dirs::temp() / "paniterm" / "ssh";
}

std::string ComputeOpenSshPublicFingerprint(std::string_view public_key_line) {
    const ParsedPublicLine parsed = ParsePublicLine(public_key_line);
    if (parsed.key_type.empty() || parsed.blob_b64.empty()) return {};
    const std::vector<std::byte> blob = Base64Decode(parsed.blob_b64);
    if (blob.empty()) return {};

    unsigned char digest[32]{};
    if (mbedtls_sha256(reinterpret_cast<const unsigned char*>(blob.data()), blob.size(), digest, 0) != 0) {
        return {};
    }
    std::string b64 = Base64Encode(std::as_bytes(std::span{digest}));
    while (!b64.empty() && b64.back() == '=') b64.pop_back();
    return "SHA256:" + b64;
}

std::vector<SshKeyEntry> DiscoverSshKeys(const std::filesystem::path& ssh_dir) {
    std::vector<SshKeyEntry> entries;
    std::error_code ec;
    if (!std::filesystem::is_directory(ssh_dir, ec)) return entries;

    std::vector<std::string> base_names;
    for (const auto& dir_entry : std::filesystem::directory_iterator(ssh_dir, ec)) {
        if (!dir_entry.is_regular_file(ec)) continue;
        const std::filesystem::path path = dir_entry.path();
        const std::string fname = mcpplibs::os::fs::utf8(path.filename());
        if (fname == "known_hosts" || fname == "known_hosts.old" || fname == "config" ||
            fname == "authorized_keys" || fname.starts_with(".")) {
            continue;
        }
        if (fname.ends_with(".pub")) {
            const std::string base = fname.substr(0, fname.size() - 4);
            if (!base.empty() && std::ranges::find(base_names, base) == base_names.end()) {
                base_names.push_back(base);
            }
        } else if (LooksLikePrivateKeyName(fname)) {
            if (std::ranges::find(base_names, fname) == base_names.end()) {
                base_names.push_back(fname);
            }
        }
    }

    std::ranges::sort(base_names);
    for (const auto& base : base_names) {
        SshKeyEntry item;
        item.name = base;
        item.private_path = ssh_dir / mcpplibs::os::fs::from_utf8(base);
        item.public_path = ssh_dir / mcpplibs::os::fs::from_utf8(base + ".pub");
        item.has_private = std::filesystem::is_regular_file(item.private_path, ec);
        item.has_public = std::filesystem::is_regular_file(item.public_path, ec);
        if (item.has_public) {
            if (const auto raw_pub = mcpplibs::os::fs::read(item.public_path); raw_pub.has_value()) {
                item.public_key_line = *raw_pub;
                while (!item.public_key_line.empty() &&
                       (item.public_key_line.back() == '\n' || item.public_key_line.back() == '\r')) {
                    item.public_key_line.pop_back();
                }
                const ParsedPublicLine parsed = ParsePublicLine(item.public_key_line);
                item.key_type = parsed.key_type;
                item.comment = parsed.comment;
                item.fingerprint = ComputeOpenSshPublicFingerprint(item.public_key_line);
            }
        }
        entries.push_back(std::move(item));
    }
    return entries;
}

ht::TerminalResult<SshKeyEntry> GenerateEcdsaKeyPair(
    const std::filesystem::path& ssh_dir,
    std::string_view filename,
    std::string_view comment) {
    using Result = ht::TerminalResult<SshKeyEntry>;
    if (!IsSafeSingleSegmentName(filename)) {
        return Result::Failure({
            .code = ht::TerminalErrorCode::InvalidConfiguration,
            .message = "Key filename must be a safe single filename without path separators",
        });
    }

    const std::string clean_comment = SanitizeKeyComment(comment);
    const std::filesystem::path priv_path = ssh_dir / mcpplibs::os::fs::from_utf8(filename);
    const std::filesystem::path pub_path = ssh_dir / mcpplibs::os::fs::from_utf8(std::string(filename) + ".pub");
    std::error_code ec;
    if (std::filesystem::exists(priv_path, ec) || std::filesystem::exists(pub_path, ec)) {
        return Result::Failure({
            .code = ht::TerminalErrorCode::StartFailed,
            .message = "Key file already exists: " + mcpplibs::os::fs::utf8(priv_path),
        });
    }

    mbedtls_pk_context pk;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context ctr_drbg;
    mbedtls_ecp_group grp;
    mbedtls_mpi priv_d;
    mbedtls_ecp_point pub_q;

    mbedtls_pk_init(&pk);
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&ctr_drbg);
    mbedtls_ecp_group_init(&grp);
    mbedtls_mpi_init(&priv_d);
    mbedtls_ecp_point_init(&pub_q);

    auto cleanup = [&] {
        mbedtls_ecp_point_free(&pub_q);
        mbedtls_mpi_free(&priv_d);
        mbedtls_ecp_group_free(&grp);
        mbedtls_ctr_drbg_free(&ctr_drbg);
        mbedtls_entropy_free(&entropy);
        mbedtls_pk_free(&pk);
    };

    const char* pers = "paniterm-ecdsa-keygen";
    if (mbedtls_ctr_drbg_seed(
            &ctr_drbg,
            mbedtls_entropy_func,
            &entropy,
            reinterpret_cast<const unsigned char*>(pers),
            std::strlen(pers)) != 0 ||
        mbedtls_pk_setup(&pk, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) != 0 ||
        mbedtls_ecp_gen_key(
            MBEDTLS_ECP_DP_SECP256R1,
            mbedtls_pk_ec(pk),
            mbedtls_ctr_drbg_random,
            &ctr_drbg) != 0) {
        cleanup();
        return Result::Failure({
            .code = ht::TerminalErrorCode::IoFailed,
            .message = "Failed to generate ECDSA P-256 key pair",
        });
    }

    std::array<unsigned char, 2048> pem_buf{};
    if (mbedtls_pk_write_key_pem(&pk, pem_buf.data(), pem_buf.size()) != 0) {
        mbedtls_platform_zeroize(pem_buf.data(), pem_buf.size());
        cleanup();
        return Result::Failure({
            .code = ht::TerminalErrorCode::IoFailed,
            .message = "Failed to encode private key PEM",
        });
    }

    unsigned char point_buf[128]{};
    std::size_t point_len = 0;
    if (mbedtls_ecp_export(mbedtls_pk_ec(pk), &grp, &priv_d, &pub_q) != 0 ||
        mbedtls_ecp_point_write_binary(
            &grp, &pub_q, MBEDTLS_ECP_PF_UNCOMPRESSED, &point_len, point_buf, sizeof(point_buf)) != 0) {
        mbedtls_platform_zeroize(pem_buf.data(), pem_buf.size());
        cleanup();
        return Result::Failure({
            .code = ht::TerminalErrorCode::IoFailed,
            .message = "Failed to export public ECDSA point",
        });
    }

    std::vector<std::byte> wire;
    AppendSshString(wire, "ecdsa-sha2-nistp256");
    AppendSshString(wire, "nistp256");
    AppendSshString(wire, std::as_bytes(std::span{point_buf, point_len}));

    std::string pub_line = "ecdsa-sha2-nistp256 " + Base64Encode(wire);
    if (!clean_comment.empty()) {
        pub_line += " ";
        pub_line += clean_comment;
    }

    const bool dir_existed = std::filesystem::exists(ssh_dir, ec);
    std::filesystem::create_directories(ssh_dir, ec);
#ifndef _WIN32
    if (!dir_existed) {
        (void)::chmod(ssh_dir.c_str(), 0700);
    }
#else
    (void)dir_existed;
#endif

    std::string pem_text(reinterpret_cast<const char*>(pem_buf.data()));
    mbedtls_platform_zeroize(pem_buf.data(), pem_buf.size());
    cleanup();

    const bool wrote_priv = WritePrivateKeyFileExclusive(priv_path, pem_text);
    SecureClearString(pem_text);
    const bool wrote_pub = wrote_priv && mcpplibs::os::fs::write_atomic(pub_path, pub_line + "\n").has_value();
    if (!wrote_priv || !wrote_pub) {
        std::filesystem::remove(priv_path, ec);
        std::filesystem::remove(pub_path, ec);
        return Result::Failure({
            .code = ht::TerminalErrorCode::IoFailed,
            .message = "Failed to write generated SSH key files",
        });
    }

    return Result::Success(SshKeyEntry{
        .name = std::string(filename),
        .private_path = priv_path,
        .public_path = pub_path,
        .has_private = true,
        .has_public = true,
        .key_type = "ecdsa-sha2-nistp256",
        .fingerprint = ComputeOpenSshPublicFingerprint(pub_line),
        .comment = clean_comment,
        .public_key_line = std::move(pub_line),
    });
}

std::vector<KnownHostEntry> ListKnownHosts(const std::filesystem::path& known_hosts_path) {
    std::vector<KnownHostEntry> out;
    const auto raw = mcpplibs::os::fs::read(known_hosts_path);
    if (!raw.has_value()) return out;

    const auto lines = SplitLinesPreservingNewlines(*raw);
    std::size_t idx = 0;
    for (const auto& line : lines) {
        const auto parsed = ParseKnownHostLine(line);
        if (!parsed.is_entry) continue;
        std::string key_prefix = parsed.key_b64;
        if (key_prefix.size() > 24) {
            key_prefix = key_prefix.substr(0, 24) + "...";
        }
        const std::string fp = ComputeOpenSshPublicFingerprint(parsed.key_type + " " + parsed.key_b64);
        out.push_back(KnownHostEntry{
            .index = idx++,
            .host_pattern = parsed.host_pattern,
            .key_type = parsed.key_type,
            .key_prefix = std::move(key_prefix),
            .sha256_fingerprint = fp,
        });
    }
    return out;
}

bool RemoveKnownHostEntry(std::size_t index, const std::filesystem::path& known_hosts_path) {
    const auto raw = mcpplibs::os::fs::read(known_hosts_path);
    if (!raw.has_value()) return false;

    auto lines = SplitLinesPreservingNewlines(*raw);
    std::size_t cur = 0;
    bool removed = false;
    std::vector<std::string> kept;
    kept.reserve(lines.size());
    for (auto& line : lines) {
        const auto parsed = ParseKnownHostLine(line);
        if (parsed.is_entry) {
            if (!removed && cur == index) {
                removed = true;
                ++cur;
                continue;
            }
            ++cur;
        }
        kept.push_back(std::move(line));
    }
    if (!removed) return false;
    return RewriteKnownHostsFile(known_hosts_path, kept);
}

bool RemoveKnownHostEntryMatching(
    std::string_view host_pattern,
    std::string_view key_type,
    std::string_view sha256_fingerprint,
    const std::filesystem::path& known_hosts_path) {
    const auto raw = mcpplibs::os::fs::read(known_hosts_path);
    if (!raw.has_value()) return false;

    auto lines = SplitLinesPreservingNewlines(*raw);
    bool removed = false;
    std::vector<std::string> kept;
    kept.reserve(lines.size());
    for (auto& line : lines) {
        const auto parsed = ParseKnownHostLine(line);
        if (parsed.is_entry && !removed) {
            const std::string fp = ComputeOpenSshPublicFingerprint(parsed.key_type + " " + parsed.key_b64);
            const bool match_host = (parsed.host_pattern == host_pattern);
            const bool match_type = key_type.empty() || (parsed.key_type == key_type);
            const bool match_fp = sha256_fingerprint.empty() || (fp == sha256_fingerprint);
            if (match_host && match_type && match_fp) {
                removed = true;
                continue;
            }
        }
        kept.push_back(std::move(line));
    }
    if (!removed) return false;
    return RewriteKnownHostsFile(known_hosts_path, kept);
}

namespace detail {

namespace {

std::string KnownHostKeyTypeLabel(int key_type) {
    switch (key_type) {
        case LIBSSH2_HOSTKEY_TYPE_RSA: return "ssh-rsa";
        case LIBSSH2_HOSTKEY_TYPE_DSS: return "ssh-dss";
        case LIBSSH2_HOSTKEY_TYPE_ECDSA_256: return "ecdsa-sha2-nistp256";
        case LIBSSH2_HOSTKEY_TYPE_ECDSA_384: return "ecdsa-sha2-nistp384";
        case LIBSSH2_HOSTKEY_TYPE_ECDSA_521: return "ecdsa-sha2-nistp521";
        case LIBSSH2_HOSTKEY_TYPE_ED25519: return "ssh-ed25519";
        default: return "unknown";
    }
}

std::string FormatKnownHostPattern(std::string_view host, std::uint16_t port) {
    if (port == 22) return std::string(host);
    return "[" + std::string(host) + "]:" + std::to_string(port);
}

} // namespace

// 仅移除与当前主机冲突的旧行并原子追加新行，完整保留原文件注释、证书与非兼容密钥行
std::string SaveTrustedHostKey(OpaqueSession* opaque_session, const JumpHopConfig& config) {
    auto* session = reinterpret_cast<LIBSSH2_SESSION*>(opaque_session);
    if (session == nullptr) return "missing SSH session";

    std::size_t hk_len = 0;
    int hk_type = 0;
    const char* hk_ptr = libssh2_session_hostkey(session, &hk_len, &hk_type);
    if (hk_ptr == nullptr || hk_len == 0) return "missing server host key";

    const std::filesystem::path kh_path =
        config.known_hosts_path.empty() ? DefaultKnownHostsPath() : config.known_hosts_path;
    std::error_code ec;
    if (!kh_path.parent_path().empty()) {
        std::filesystem::create_directories(kh_path.parent_path(), ec);
    }

    std::string out_content;
    if (const auto existing = mcpplibs::os::fs::read(kh_path); existing.has_value()) {
        std::size_t pos = 0;
        while (pos < existing->size()) {
            const auto nl = existing->find('\n', pos);
            const std::string_view raw_line = (nl == std::string::npos)
                ? std::string_view(*existing).substr(pos)
                : std::string_view(*existing).substr(pos, nl - pos + 1);
            pos = (nl == std::string::npos) ? existing->size() : (nl + 1);

            bool is_conflicting = false;
            if (LIBSSH2_KNOWNHOSTS* probe = libssh2_knownhost_init(session)) {
                if (libssh2_knownhost_readline(
                        probe, raw_line.data(), raw_line.size(), LIBSSH2_KNOWNHOST_FILE_OPENSSH) == 0) {
                    const int check = libssh2_knownhost_checkp(
                        probe, config.host.c_str(), static_cast<int>(config.port), hk_ptr, hk_len,
                        LIBSSH2_KNOWNHOST_TYPE_PLAIN | LIBSSH2_KNOWNHOST_KEYENC_RAW, nullptr);
                    if (check == LIBSSH2_KNOWNHOST_CHECK_MISMATCH || check == LIBSSH2_KNOWNHOST_CHECK_MATCH) {
                        is_conflicting = true;
                    }
                }
                libssh2_knownhost_free(probe);
            }
            if (!is_conflicting) {
                out_content.append(raw_line);
            }
        }
        if (!out_content.empty() && out_content.back() != '\n') {
            out_content.push_back('\n');
        }
    }

    const std::string host_entry = FormatKnownHostPattern(config.host, config.port);
    const std::string key_b64 = Base64Encode(
        std::span<const std::byte>{reinterpret_cast<const std::byte*>(hk_ptr), hk_len});
    out_content += host_entry + " " + KnownHostKeyTypeLabel(hk_type) + " " + key_b64 + "\n";

    if (!mcpplibs::os::fs::write_atomic(kh_path, out_content).has_value()) {
        return "failed to persist known_hosts entry";
    }
#ifndef _WIN32
    (void)::chmod(kh_path.c_str(), 0600);
#endif
    return {};
}

} // namespace detail

bool IsSafeSingleSegmentName(std::string_view name) {
    if (name.empty() || name == "." || name == "..") return false;
    for (const char ch : name) {
        if (ch == '\0' || ch == '/' || ch == '\\') return false;
    }
    return true;
}

std::string JoinRemotePath(std::string_view base, std::string_view child) {
    if (child.empty()) return std::string(base);
    if (child.front() == '/') return std::string(child);
    if (base.empty() || base == ".") return std::string(child);
    std::string result(base);
    while (result.size() > 1 && result.back() == '/') {
        result.pop_back();
    }
    if (result.back() != '/') result.push_back('/');
    result.append(child);
    return result;
}

std::string ParentRemotePath(std::string_view path) {
    if (path.empty() || path == "/") return "/";
    if (path == ".") return "..";
    std::string trimmed(path);
    while (trimmed.size() > 1 && trimmed.back() == '/') {
        trimmed.pop_back();
    }
    const auto slash = trimmed.rfind('/');
    if (slash == std::string::npos) return ".";
    if (slash == 0) return "/";
    return trimmed.substr(0, slash);
}

std::string Libssh2Version() {
    detail::EnsureLibssh2Init();
    const char* ver = libssh2_version(0);
    return ver != nullptr ? std::string(ver) : std::string("unknown");
}

std::filesystem::path DefaultKnownHostsPath() {
    if (const auto home = mcpplibs::os::dirs::home(); home.has_value() && !home->empty()) {
        return *home / ".ssh" / "known_hosts";
    }
    if (const auto cfg = mcpplibs::os::dirs::config(); cfg.has_value() && !cfg->empty()) {
        return *cfg / "paniterm" / "known_hosts";
    }
    return mcpplibs::os::dirs::temp() / "paniterm" / "known_hosts";
}

std::string Base64Encode(std::span<const std::byte> data) {
    static constexpr char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);
    for (std::size_t i = 0; i < data.size(); i += 3) {
        const auto b0 = static_cast<unsigned int>(data[i]);
        const bool has1 = (i + 1) < data.size();
        const bool has2 = (i + 2) < data.size();
        const auto b1 = has1 ? static_cast<unsigned int>(data[i + 1]) : 0U;
        const auto b2 = has2 ? static_cast<unsigned int>(data[i + 2]) : 0U;
        const unsigned int triple = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kAlphabet[(triple >> 18) & 0x3F]);
        out.push_back(kAlphabet[(triple >> 12) & 0x3F]);
        out.push_back(has1 ? kAlphabet[(triple >> 6) & 0x3F] : '=');
        out.push_back(has2 ? kAlphabet[triple & 0x3F] : '=');
    }
    return out;
}

} // namespace paniterm::ssh
