module;

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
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

std::string KnownHostKeyTypeName(int typemask) {
    switch (typemask & LIBSSH2_KNOWNHOST_KEY_MASK) {
        case LIBSSH2_KNOWNHOST_KEY_RSA1: return "rsa1";
        case LIBSSH2_KNOWNHOST_KEY_SSHRSA: return "ssh-rsa";
        case LIBSSH2_KNOWNHOST_KEY_SSHDSS: return "ssh-dss";
        case LIBSSH2_KNOWNHOST_KEY_ECDSA_256: return "ecdsa-sha2-nistp256";
        case LIBSSH2_KNOWNHOST_KEY_ECDSA_384: return "ecdsa-sha2-nistp384";
        case LIBSSH2_KNOWNHOST_KEY_ECDSA_521: return "ecdsa-sha2-nistp521";
        case LIBSSH2_KNOWNHOST_KEY_ED25519: return "ssh-ed25519";
        default: return "unknown";
    }
}

bool LooksLikePrivateKeyName(std::string_view stem) {
    return stem.starts_with("id_") || stem.ends_with(".pem") || stem.ends_with(".key");
}

} // namespace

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
    if (!comment.empty()) {
        pub_line += " ";
        pub_line += comment;
    }

    std::filesystem::create_directories(ssh_dir, ec);
    const std::string pem_text(reinterpret_cast<const char*>(pem_buf.data()));
    mbedtls_platform_zeroize(pem_buf.data(), pem_buf.size());
    cleanup();

    if (!mcpplibs::os::fs::write_atomic(priv_path, pem_text).has_value() ||
        !mcpplibs::os::fs::write_atomic(pub_path, pub_line + "\n").has_value()) {
        std::filesystem::remove(priv_path, ec);
        std::filesystem::remove(pub_path, ec);
        return Result::Failure({
            .code = ht::TerminalErrorCode::IoFailed,
            .message = "Failed to write generated SSH key files",
        });
    }

    std::filesystem::permissions(
        priv_path,
        std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
        std::filesystem::perm_options::replace,
        ec);

    return Result::Success(SshKeyEntry{
        .name = std::string(filename),
        .private_path = priv_path,
        .public_path = pub_path,
        .has_private = true,
        .has_public = true,
        .key_type = "ecdsa-sha2-nistp256",
        .fingerprint = ComputeOpenSshPublicFingerprint(pub_line),
        .comment = std::string(comment),
        .public_key_line = std::move(pub_line),
    });
}

std::vector<KnownHostEntry> ListKnownHosts(const std::filesystem::path& known_hosts_path) {
    std::vector<KnownHostEntry> out;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(known_hosts_path, ec)) return out;

    detail::EnsureLibssh2Init();
    LIBSSH2_SESSION* session = libssh2_session_init();
    if (session == nullptr) return out;
    LIBSSH2_KNOWNHOSTS* hosts = libssh2_knownhost_init(session);
    if (hosts == nullptr) {
        libssh2_session_free(session);
        return out;
    }

    const std::string kh_utf8 = mcpplibs::os::fs::utf8(known_hosts_path);
    if (libssh2_knownhost_readfile(hosts, kh_utf8.c_str(), LIBSSH2_KNOWNHOST_FILE_OPENSSH) >= 0) {
        struct libssh2_knownhost* store = nullptr;
        struct libssh2_knownhost* prev = nullptr;
        std::size_t idx = 0;
        while (libssh2_knownhost_get(hosts, &store, prev) == 0 && store != nullptr) {
            std::string key_prefix = store->key != nullptr ? std::string(store->key) : std::string();
            if (key_prefix.size() > 24) {
                key_prefix = key_prefix.substr(0, 24) + "...";
            }
            out.push_back(KnownHostEntry{
                .index = idx++,
                .host_pattern = store->name != nullptr ? std::string(store->name) : std::string("<hashed>"),
                .key_type = KnownHostKeyTypeName(store->typemask),
                .key_prefix = std::move(key_prefix),
            });
            prev = store;
        }
    }

    libssh2_knownhost_free(hosts);
    libssh2_session_free(session);
    return out;
}

bool RemoveKnownHostEntry(std::size_t index, const std::filesystem::path& known_hosts_path) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(known_hosts_path, ec)) return false;

    detail::EnsureLibssh2Init();
    LIBSSH2_SESSION* session = libssh2_session_init();
    if (session == nullptr) return false;
    LIBSSH2_KNOWNHOSTS* hosts = libssh2_knownhost_init(session);
    if (hosts == nullptr) {
        libssh2_session_free(session);
        return false;
    }

    const std::string kh_utf8 = mcpplibs::os::fs::utf8(known_hosts_path);
    bool removed = false;
    if (libssh2_knownhost_readfile(hosts, kh_utf8.c_str(), LIBSSH2_KNOWNHOST_FILE_OPENSSH) >= 0) {
        struct libssh2_knownhost* store = nullptr;
        struct libssh2_knownhost* prev = nullptr;
        std::size_t cur = 0;
        while (libssh2_knownhost_get(hosts, &store, prev) == 0 && store != nullptr) {
            if (cur == index) {
                if (libssh2_knownhost_del(hosts, store) == 0) {
                    removed = (libssh2_knownhost_writefile(
                                   hosts, kh_utf8.c_str(), LIBSSH2_KNOWNHOST_FILE_OPENSSH) == 0);
                }
                break;
            }
            ++cur;
            prev = store;
        }
    }

    libssh2_knownhost_free(hosts);
    libssh2_session_free(session);
    return removed;
}

} // namespace paniterm::ssh
