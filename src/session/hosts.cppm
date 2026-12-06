export module panicle.hosts;

import std;
import panicle.ssh;

namespace panicle::session {

export struct SavedHost {
    std::string id;
    std::string name;
    std::string host;
    std::uint16_t port = 22;
    std::string username;
    panicle::ssh::AuthMethod auth = panicle::ssh::AuthMethod::Auto;
    std::string private_key_path;

    bool operator==(const SavedHost&) const = default;
};

export std::filesystem::path DefaultHostsFilePath();

export std::vector<SavedHost> LoadSavedHosts(const std::filesystem::path& path = DefaultHostsFilePath());

export bool SaveHostsToFile(
    const std::vector<SavedHost>& hosts,
    const std::filesystem::path& path = DefaultHostsFilePath());

export std::string MakeHostId(std::string_view host, std::uint16_t port, std::string_view username);

} // namespace panicle::session
