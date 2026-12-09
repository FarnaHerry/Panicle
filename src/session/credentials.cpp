module;

#include <mbedtls/base64.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/gcm.h>
#include <mbedtls/platform_util.h>
#ifndef _WIN32
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <unistd.h>
#endif

module paniterm.credentials;

import std;
import mcpplibs.os;
import nlohmann.json;
import paniterm.hosts;
import paniterm.log;
import paniterm.ssh;

namespace paniterm::session {

namespace fs = std::filesystem;
namespace disk = mcpplibs::os::fs;
using Json = nlohmann::json;

namespace {

struct Key {
    std::array<unsigned char, 32> bytes{};
    // 即使加密或读盘失败也擦除主密钥
    ~Key() { mbedtls_platform_zeroize(bytes.data(), bytes.size()); }
};

struct Plaintext {
    std::string bytes;
    // 认证失败时同样擦除解密工作区
    ~Plaintext() { ssh::SecureClearString(bytes); }
};

struct Cipher {
    mbedtls_gcm_context ctx;
    // 初始化一次记录操作使用的 GCM 上下文
    Cipher() { mbedtls_gcm_init(&ctx); }
    // 释放并清零密钥调度表
    ~Cipher() { mbedtls_gcm_free(&ctx); }
};

// 分别从系统熵播种，为主密钥和每次写入的 nonce 取随机字节
bool RandomBytes(std::span<unsigned char> output) {
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context rng;
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&rng);
    const bool ok = mbedtls_ctr_drbg_seed(&rng, mbedtls_entropy_func, &entropy, nullptr, 0) == 0 &&
                    mbedtls_ctr_drbg_random(&rng, output.data(), output.size()) == 0;
    mbedtls_ctr_drbg_free(&rng);
    mbedtls_entropy_free(&entropy);
    return ok;
}

// 在目标目录独占创建临时文件，写入完成后才发布最终文件名
bool WritePrivate(const fs::path& path, std::string_view bytes, bool replace = true) {
#ifdef _WIN32
    (void)replace;
    return disk::write_atomic(path, bytes).has_value();
#else
    auto tmp = path;
    tmp += "." + MakeUniqueHostId() + ".tmp";
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    while (!bytes.empty()) {
        const auto n = ::write(fd, bytes.data(), bytes.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        bytes.remove_prefix(static_cast<std::size_t>(n));
    }
    const bool flushed = bytes.empty() && ::fsync(fd) == 0;
    const bool closed = ::close(fd) == 0;
    const bool published = flushed && closed && (replace ? ::rename(tmp.c_str(), path.c_str()) == 0
                                                         : ::link(tmp.c_str(), path.c_str()) == 0);
    if ((!replace || !published) && ::unlink(tmp.c_str()) != 0)
        log::LogWarn("credentials", "Could not remove temporary credentials file");
    if (!published) return false;
    const auto parent = path.has_parent_path() ? path.parent_path() : fs::path(".");
    const int dir = ::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    // 文件名已发布，目录同步失败只影响断电持久性
    if (dir < 0) {
        if (errno != EINVAL && errno != EROFS)
            log::LogWarn("credentials", "Could not open credentials directory for sync");
    } else {
        if (::fsync(dir) < 0 && errno != EINVAL && errno != EROFS)
            log::LogWarn("credentials", "Could not sync credentials directory");
        if (::close(dir) < 0 && errno != EINVAL && errno != EROFS)
            log::LogWarn("credentials", "Could not close credentials directory");
    }
    return true;
#endif
}

// 仅读取定长主密钥，仅持写锁的更新方可为尚无记录的库创建缺失的密钥
bool OpenKey(const fs::path& path, bool allow_create, Key& key) {
    auto key_path = path;
    key_path.replace_extension(".key");
    std::error_code ec;
    if (fs::exists(key_path, ec)) {
        std::ifstream in;
        in.rdbuf()->pubsetbuf(nullptr, 0);
        in.open(key_path, std::ios::binary);
        return in.read(reinterpret_cast<char*>(key.bytes.data()), key.bytes.size()) &&
               in.peek() == std::char_traits<char>::eof() && !in.bad();
    }
    return !ec && allow_create && RandomBytes(key.bytes) &&
           WritePrivate(key_path, {reinterpret_cast<const char*>(key.bytes.data()), key.bytes.size()}, false);
}

constexpr std::size_t nonce_size = 12;
constexpr std::size_t tag_size = 16;
constexpr std::size_t header_size = nonce_size + tag_size;

// 以字节长度界定字符串，独立版本前缀使旧版仅绑定 ID 的标签无法复用
std::string EndpointAad(CredentialTarget target) {
    return std::format("paniterm.credentials.v2:{}:{}:{}:{}:{}:{}:{}",
                       target.id.size(), target.id, target.host.size(), target.host,
                       target.port, target.username.size(), target.username);
}

// 先按密码字节数分帧，避免序列化明文时在 JSON 树中留下字符串副本
std::optional<std::string> Encrypt(const Key& key, CredentialTarget target,
                                   std::string_view password, std::string_view passphrase) {
    const auto prefix = std::to_string(password.size()) + ":";
    Plaintext plain;
    plain.bytes.reserve(prefix.size() + password.size() + passphrase.size());
    plain.bytes.append(prefix).append(password).append(passphrase);
    std::vector<unsigned char> packet(header_size + plain.bytes.size());
    const auto aad = EndpointAad(target);
    Cipher cipher;
    if (!RandomBytes(std::span(packet).first(nonce_size)) ||
        mbedtls_gcm_setkey(&cipher.ctx, MBEDTLS_CIPHER_ID_AES, key.bytes.data(), 256) != 0 ||
        mbedtls_gcm_crypt_and_tag(&cipher.ctx, MBEDTLS_GCM_ENCRYPT, plain.bytes.size(),
            packet.data(), nonce_size, reinterpret_cast<const unsigned char*>(aad.data()), aad.size(),
            reinterpret_cast<const unsigned char*>(plain.bytes.data()), packet.data() + header_size,
            tag_size, packet.data() + nonce_size) != 0) return std::nullopt;
    std::string encoded(4 * ((packet.size() + 2) / 3) + 1, '\0');
    std::size_t length = 0;
    if (mbedtls_base64_encode(reinterpret_cast<unsigned char*>(encoded.data()), encoded.size(), &length,
                              packet.data(), packet.size()) != 0) return std::nullopt;
    encoded.resize(length);
    return encoded;
}

// 校验版本、主机标识和密文的认证标签后，才向调用方交付两个明文字段
bool Decrypt(const Key& key, CredentialTarget target, const std::string& encoded, HostSecret& result) {
    std::vector<unsigned char> packet(encoded.size());
    std::size_t length = 0;
    if (mbedtls_base64_decode(packet.data(), packet.size(), &length,
            reinterpret_cast<const unsigned char*>(encoded.data()), encoded.size()) != 0 ||
        length <= header_size) return false;
    const auto aad = EndpointAad(target);
    Cipher cipher;
    Plaintext plain;
    plain.bytes.resize(length - header_size);
    if (mbedtls_gcm_setkey(&cipher.ctx, MBEDTLS_CIPHER_ID_AES, key.bytes.data(), 256) != 0 ||
        mbedtls_gcm_auth_decrypt(&cipher.ctx, plain.bytes.size(), packet.data(), nonce_size,
            reinterpret_cast<const unsigned char*>(aad.data()), aad.size(), packet.data() + nonce_size,
            tag_size, packet.data() + header_size, reinterpret_cast<unsigned char*>(plain.bytes.data())) != 0)
        return false;
    const auto sep = plain.bytes.find(':');
    if (sep == std::string::npos) return false;
    std::size_t size = 0;
    const char* end = plain.bytes.data() + sep;
    const auto parsed = std::from_chars(plain.bytes.data(), end, size);
    if (parsed.ec != std::errc{} || parsed.ptr != end || size > plain.bytes.size() - sep - 1) return false;
    result.password.assign(plain.bytes, sep + 1, size);
    result.passphrase.assign(plain.bytes, sep + 1 + size);
    return true;
}

// 只检查封包形状和长度，端点认证留给实际解密操作
bool ValidRecord(const Json& entry) {
    if (!entry.is_string()) return false;
    const auto& text = entry.get_ref<const std::string&>();
    std::size_t size = 0;
    return mbedtls_base64_decode(nullptr, 0, &size, reinterpret_cast<const unsigned char*>(text.data()),
                                 text.size()) == MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL && size > header_size;
}

// 确认记录映射的外层结构，损坏库备份后仍可保留其中完整的条目
bool HasRecords(const Json& doc) {
    return doc.is_object() && doc.contains("version") && doc["version"] == 1 &&
           doc.contains("records") && doc["records"].is_object();
}

// 写入前检查所有记录，防止覆盖格式损坏的密文
bool ValidStore(const Json& doc) {
    return HasRecords(doc) && std::ranges::all_of(doc["records"], ValidRecord);
}

// 在同一把文件锁内完成读改写，避免 GUI 和 CLI 同时修改不同条目时丢失更新
bool Update(CredentialTarget target, const HostSecret* secret, const fs::path& path, RetainSecretField retain) {
    std::error_code ec;
    if (!secret && !fs::exists(path, ec)) return !ec;
    if (!path.parent_path().empty()) fs::create_directories(path.parent_path(), ec);
    if (ec) return false;
    auto lock_path = path;
    lock_path += ".lock";
    auto guard = disk::lock::acquire(lock_path, disk::lock::kind::exclusive, true);
    if (!guard) return false;
    Json doc = {{"version", 1}, {"records", Json::object()}};
    if (fs::exists(path, ec)) {
        auto raw = disk::read(path);
        if (!raw) return false;
        auto parsed = Json::parse(*raw, nullptr, false);
        if (ValidStore(parsed)) doc = std::move(parsed);
        else {
            auto backup = path;
            backup += ".corrupt";
            if (!WritePrivate(backup, *raw)) return false;
            log::LogWarn("credentials", "Backed up malformed credentials file");
            if (!secret) return false;
            if (HasRecords(parsed)) {
                const auto& records = parsed["records"];
                for (auto it = records.begin(); it != records.end(); ++it) {
                    if (ValidRecord(*it)) doc["records"][it.key()] = *it;
                }
            }
        }
    } else if (ec) return false;
    auto& records = doc["records"];
    if (secret) {
        Key key;
        if (!OpenKey(path, records.empty(), key)) return false;
        // 在写锁内读取另一字段，避免覆盖打开编辑弹窗之后保存的值
        struct PriorSecret : HostSecret {
            // 擦除解密结果，包括加密失败时的临时副本
            ~PriorSecret() { SecureClearHostSecret(*this); }
        } prior;
        const auto it = records.find(std::string(target.id));
        if (retain != RetainSecretField::None && it != records.end() &&
            !Decrypt(key, target, it->get_ref<const std::string&>(), prior)) return false;
        auto encoded = Encrypt(key, target, retain == RetainSecretField::Password ? prior.password : secret->password,
                               retain == RetainSecretField::Passphrase ? prior.passphrase : secret->passphrase);
        if (!encoded) return false;
        records[std::string(target.id)] = std::move(*encoded);
    } else if (!records.erase(std::string(target.id))) return true;
    return WritePrivate(path, doc.dump());
}

} // namespace

// 擦除调用方持有的两个明文缓冲区
void SecureClearHostSecret(HostSecret& secret) noexcept {
    ssh::SecureClearString(secret.password);
    ssh::SecureClearString(secret.passphrase);
}

// 凭据跟随当前主机文件目录，兼容相对路径和 CLI 的独立配置
fs::path CredentialsPathForHostsFile(const fs::path& hosts_path) {
    if (hosts_path.filename() == "hosts.json") return hosts_path.parent_path() / "credentials.json";
    auto name = hosts_path.filename();
    name += ".credentials.json";
    return hosts_path.parent_path() / name;
}

// 桌面客户端与默认 CLI 使用同一个凭据库
fs::path DefaultCredentialsFilePath() {
    return CredentialsPathForHostsFile(DefaultHostsFilePath());
}

// 写入认证密文，空凭据沿用幂等删除语义
bool SaveHostSecret(CredentialTarget target, const HostSecret& secret, const fs::path& path, RetainSecretField retain) {
    return Update(target, secret.Empty() ? nullptr : &secret, path, retain);
}

// 删除指定主机条目，格式损坏或读写失败时保留原库
bool DeleteHostSecret(std::string_view id, const fs::path& path) {
    return Update({.id = id}, nullptr, path, RetainSecretField::None);
}

// 缺失条目属于正常情况，读取、解析或认证失败只记录脱敏告警
LoadHostSecretResult LoadHostSecretDetailed(CredentialTarget target, const fs::path& path) {
    std::error_code ec;
    if (!fs::exists(path, ec) && !ec) return {};
    if (auto raw = disk::read(path)) {
        const auto doc = Json::parse(*raw, nullptr, false);
        if (HasRecords(doc)) {
            const auto& records = doc["records"];
            const auto it = records.find(std::string(target.id));
            if (it == records.end()) return {};
            Key key;
            LoadHostSecretResult result{.status = LoadSecretStatus::Ok};
            if (ValidRecord(*it) && OpenKey(path, false, key) &&
                Decrypt(key, target, it->get_ref<const std::string&>(), result.secret))
                return result;
        }
    }
    log::LogWarn("credentials", "Could not read or authenticate saved credentials");
    return {.status = LoadSecretStatus::Failed};
}

// 连接方只使用成功认证的凭据，编辑方通过详细结果处理失败
std::optional<HostSecret> LoadHostSecret(CredentialTarget target, const fs::path& path) {
    auto result = LoadHostSecretDetailed(target, path);
    if (result.status != LoadSecretStatus::Ok) return std::nullopt;
    return std::move(result.secret);
}

// 把解密结果补入本次连接，随即清除临时副本
void FillSavedCredentials(CredentialTarget target, std::string& password, std::string& passphrase,
                          const fs::path& path, bool include_passphrase) {
    if (target.id.empty() || (!password.empty() && (!include_passphrase || !passphrase.empty()))) return;
    if (auto secret = LoadHostSecret(target, path)) {
        if (password.empty()) password = secret->password;
        if (include_passphrase && passphrase.empty()) passphrase = secret->passphrase;
        SecureClearHostSecret(*secret);
    }
}

// 先落盘主机清单，删密失败时恢复原清单，分别报告恢复失败的情况
std::expected<std::vector<SavedHost>, std::string> RemoveSavedHost(
    const std::vector<SavedHost>& previous, std::string_view id, const fs::path& hosts_path) {
    auto remaining = previous;
    std::erase_if(remaining, [id](const SavedHost& host) { return host.id == id; });
    if (!SaveHostsToFile(remaining, hosts_path)) return std::unexpected("Failed to save hosts file");
    if (!DeleteHostSecret(id, CredentialsPathForHostsFile(hosts_path))) {
        if (!SaveHostsToFile(previous, hosts_path))
            return std::unexpected("Failed to delete credentials and restore hosts file");
        return std::unexpected("Failed to delete credentials; restored hosts file");
    }
    return remaining;
}

} // namespace paniterm::session
