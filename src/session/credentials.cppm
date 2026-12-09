export module paniterm.credentials;

import std;
import paniterm.hosts;

namespace paniterm::session {

export struct CredentialTarget {
    std::string_view id;
    std::string_view host;
    std::uint16_t port = 22;
    std::string_view username;

    bool operator==(const CredentialTarget&) const = default;
};

// 仅借用主机配置中的字段，调用方维持主机对象的生命周期
export CredentialTarget TargetForHost(const SavedHost& host) noexcept {
    return {host.id, host.host, host.port, host.username};
}

export struct HostSecret {
    std::string password;
    std::string passphrase;

    // 两项均为空表示删除已有记录
    bool Empty() const noexcept { return password.empty() && passphrase.empty(); }
    bool operator==(const HostSecret&) const = default;
};

export void SecureClearHostSecret(HostSecret& secret) noexcept;
export std::filesystem::path CredentialsPathForHostsFile(const std::filesystem::path& hosts_path);
export std::filesystem::path DefaultCredentialsFilePath();

export enum class LoadSecretStatus { Ok, NotFound, Failed };

export struct LoadHostSecretResult {
    LoadSecretStatus status = LoadSecretStatus::NotFound;
    HostSecret secret;
};

export LoadHostSecretResult LoadHostSecretDetailed(CredentialTarget target,
                                                  const std::filesystem::path& path = DefaultCredentialsFilePath());

// 单字段编辑时，在同一次加锁写入中保留另一字段的最新值
export enum class RetainSecretField { None, Password, Passphrase };

export bool SaveHostSecret(CredentialTarget target, const HostSecret& secret,
                           const std::filesystem::path& path = DefaultCredentialsFilePath(),
                           RetainSecretField retain = RetainSecretField::None);
export bool DeleteHostSecret(std::string_view id, const std::filesystem::path& path = DefaultCredentialsFilePath());
export std::optional<HostSecret> LoadHostSecret(CredentialTarget target,
                                               const std::filesystem::path& path = DefaultCredentialsFilePath());
// 只补全空字段，保留本次连接已显式提供的认证信息
export void FillSavedCredentials(CredentialTarget target, std::string& password, std::string& passphrase,
                                 const std::filesystem::path& path = DefaultCredentialsFilePath(),
                                 bool include_passphrase = true);

export std::expected<std::vector<SavedHost>, std::string> RemoveSavedHost(
    const std::vector<SavedHost>& previous, std::string_view id,
    const std::filesystem::path& hosts_path = DefaultHostsFilePath());

} // namespace paniterm::session
