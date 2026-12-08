export module paniterm.system_ssh;

import std;
import paniterm.ssh;

namespace paniterm::session {

export struct SystemSshHost {
    std::string id;
    std::string alias;
    std::string host;
    std::uint16_t port = 22;
    std::string username;
    std::string private_key_path;
    std::string proxy_jump;
    std::vector<paniterm::ssh::JumpHopConfig> jump_hops;
    bool from_config = false;
    bool from_known_hosts = false;
    bool trusted = false;
    std::string known_host_pattern;
    std::string key_type;
    std::string sha256_fingerprint;

    bool operator==(const SystemSshHost&) const = default;
};

export struct SystemSshDiscovery {
    std::vector<SystemSshHost> hosts;
    std::size_t hashed_known_hosts_count = 0;

    bool operator==(const SystemSshDiscovery&) const = default;
};

export bool ParseKnownHostEndpoint(
    std::string_view token,
    std::string& host_out,
    std::uint16_t& port_out);

export SystemSshDiscovery DiscoverSystemSshHosts(
    const std::filesystem::path& ssh_dir = paniterm::ssh::DefaultSshDir(),
    const std::filesystem::path& known_hosts_path = paniterm::ssh::DefaultKnownHostsPath(),
    const std::filesystem::path& home_dir = {});

export bool SystemSshHostMatchesFilter(
    const SystemSshHost& entry,
    std::string_view query);

export bool RemoveTrustedSystemSshHost(
    const SystemSshHost& entry,
    const std::filesystem::path& known_hosts_path = paniterm::ssh::DefaultKnownHostsPath());

} // namespace paniterm::session
