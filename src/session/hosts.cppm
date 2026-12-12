export module paniterm.hosts;

import std;
import paniterm.ssh;
import paniterm.transport;

namespace paniterm::session {

export enum class SessionProtocol {
    Ssh,
    Sftp,
    Serial,
    Telnet,
    RawTcp,
    TlsTcp,
    UnixSocket,
    Container,
    Wsl,
};

export struct SavedHost {
    std::string id;
    SessionProtocol protocol = SessionProtocol::Ssh;
    std::string name;
    std::string group;
    std::string host;
    std::uint16_t port = 22;
    std::string username;
    paniterm::ssh::AuthMethod auth = paniterm::ssh::AuthMethod::Auto;
    std::string private_key_path;
    std::string default_remote_dir;
    std::string jump_host_id;
    std::vector<paniterm::ssh::SshTunnelRule> tunnels;
    std::optional<paniterm::transport::SerialConfig> serial_config;
    std::optional<paniterm::transport::TcpConfig> tcp_config;
    std::optional<paniterm::transport::UnixSocketConfig> unix_socket_config;
    std::optional<paniterm::transport::ContainerConfig> container_config;
    std::optional<paniterm::transport::WslConfig> wsl_config;
    std::string os_kind;
    std::string os_label;
    std::int64_t last_connected_ms = 0;

    bool operator==(const SavedHost&) const = default;
};

export struct OsIdentity {
    std::string kind;
    std::string label;

    bool operator==(const OsIdentity&) const = default;
};

export struct JumpChainResult {
    bool ok = false;
    std::vector<SavedHost> hops;
    std::string error;
};

export struct LoadHostsResult {
    std::vector<SavedHost> hosts;
    bool file_missing = false;
    bool parse_failed = false;
    std::string error;
};

export std::filesystem::path DefaultHostsFilePath();

export LoadHostsResult LoadSavedHostsDetailed(const std::filesystem::path& path = DefaultHostsFilePath());

export std::vector<SavedHost> LoadSavedHosts(const std::filesystem::path& path = DefaultHostsFilePath());

export bool SaveHostsToFile(
    const std::vector<SavedHost>& hosts,
    const std::filesystem::path& path = DefaultHostsFilePath());

export std::string MakeUniqueHostId();
export std::string MakeHostId(std::string_view host, std::uint16_t port, std::string_view username);
export std::string MakeSftpHostId(std::string_view host, std::uint16_t port, std::string_view username);
export std::string MakeSerialHostId(std::string_view port_name);
export std::string MakeTcpHostId(SessionProtocol protocol, std::string_view host, std::uint16_t port);
export std::string MakeUnixSocketHostId(std::string_view socket_path);
export std::string MakeContainerHostId(
    paniterm::transport::ContainerRuntime runtime,
    std::string_view container_name);
export std::string MakeWslHostId(std::string_view distro);

export std::vector<std::string> ListHostGroups(const std::vector<SavedHost>& hosts);

export bool HostMatchesFilter(
    const SavedHost& host,
    std::string_view query,
    std::string_view group_filter = {});

export JumpChainResult ResolveJumpChain(
    const std::vector<SavedHost>& hosts,
    std::string_view first_jump_id,
    std::string_view target_host_id = {});

export std::string NormalizeOsKind(std::string_view text);

export OsIdentity DetectOsFromSshBanner(std::string_view banner);

} // namespace paniterm::session
