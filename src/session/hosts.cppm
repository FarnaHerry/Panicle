export module panicle.hosts;

import std;
import panicle.ssh;

namespace panicle::session {

export struct SavedHost {
    std::string id;
    std::string name;
    std::string group;
    std::string host;
    std::uint16_t port = 22;
    std::string username;
    panicle::ssh::AuthMethod auth = panicle::ssh::AuthMethod::Auto;
    std::string private_key_path;
    std::string default_remote_dir;
    std::string jump_host_id;

    bool operator==(const SavedHost&) const = default;
};

export struct JumpChainResult {
    bool ok = false;
    std::vector<SavedHost> hops;
    std::string error;
};

export std::filesystem::path DefaultHostsFilePath();

export std::vector<SavedHost> LoadSavedHosts(const std::filesystem::path& path = DefaultHostsFilePath());

export bool SaveHostsToFile(
    const std::vector<SavedHost>& hosts,
    const std::filesystem::path& path = DefaultHostsFilePath());

export std::string MakeHostId(std::string_view host, std::uint16_t port, std::string_view username);

export std::vector<std::string> ListHostGroups(const std::vector<SavedHost>& hosts);

export bool HostMatchesFilter(
    const SavedHost& host,
    std::string_view query,
    std::string_view group_filter = {});

export JumpChainResult ResolveJumpChain(
    const std::vector<SavedHost>& hosts,
    std::string_view first_jump_id,
    std::string_view target_host_id = {});

} // namespace panicle::session
