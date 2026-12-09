export module paniterm.ui.connect_types;

import std;
import huxerui;
import paniterm.ssh;
import paniterm.hosts;
import paniterm.credentials;
import paniterm.transport;

namespace pssh = paniterm::ssh;
namespace ps = paniterm::session;
namespace pt = paniterm::transport;

namespace paniterm::ui {

// HuxerUI 更新状态时会复制编辑值，每个副本在覆盖和析构时都擦除自己的文本
export struct SecretEditingValue : huxerui::TextEditingValue {
    // 保留选区和输入法组合状态，先擦除原有的秘密
    SecretEditingValue& operator=(const huxerui::TextEditingValue& value) {
        if (this != &value) {
            pssh::SecureClearString(text);
            huxerui::TextEditingValue::operator=(value);
        }
        return *this;
    }
    // 从框架临时编辑值接收文本后，擦除其持有的明文
    SecretEditingValue& operator=(huxerui::TextEditingValue&& value) {
        operator=(value);
        pssh::SecureClearString(value.text);
        return *this;
    }
    // 状态单元之间赋值同样经过安全覆盖
    SecretEditingValue& operator=(const SecretEditingValue& other) {
        return operator=(static_cast<const huxerui::TextEditingValue&>(other));
    }
    // 释放编辑值时清零其缓冲区
    ~SecretEditingValue() { pssh::SecureClearString(text); }
};

export struct QuickConnectForm {
    std::string editing_host_id;
    ps::SessionProtocol protocol = ps::SessionProtocol::Ssh;
    huxerui::TextEditingValue name;
    huxerui::TextEditingValue group;
    huxerui::TextEditingValue host = huxerui::TextEditingValue::FromText("127.0.0.1");
    huxerui::TextEditingValue port = huxerui::TextEditingValue::FromText("22");
    huxerui::TextEditingValue username = huxerui::TextEditingValue::FromText("root");
    pssh::AuthMethod auth = pssh::AuthMethod::Auto;
    huxerui::TextEditingValue private_key_path;
    SecretEditingValue passphrase;
    SecretEditingValue password;
    std::optional<ps::SavedHost> original_host;
    bool has_saved_password = false;
    bool has_saved_passphrase = false;
    bool saved_secret_unreadable = false;
    bool remember_credentials = true;
    huxerui::TextEditingValue default_remote_dir;
    std::string jump_host_id;
    std::vector<pssh::SshTunnelRule> tunnels;
    huxerui::TextEditingValue serial_port;
    std::uint32_t serial_baud = 115200;
    huxerui::TextEditingValue serial_baud_input = huxerui::TextEditingValue::FromText("115200");
    std::uint8_t serial_data_bits = 8;
    pt::SerialParity serial_parity = pt::SerialParity::None;
    pt::SerialStopBits serial_stop_bits = pt::SerialStopBits::One;
    pt::SerialFlowControl serial_flow = pt::SerialFlowControl::None;
    bool serial_local_echo = false;
    bool serial_crlf = false;
    huxerui::TextEditingValue tcp_host = huxerui::TextEditingValue::FromText("127.0.0.1");
    huxerui::TextEditingValue tcp_port = huxerui::TextEditingValue::FromText("23");
    bool tcp_local_echo = false;
    bool tcp_crlf = true;
    bool tcp_strict_tls = true;
    huxerui::TextEditingValue unix_socket_path = huxerui::TextEditingValue::FromText("/run/docker.sock");
    bool unix_local_echo = false;
    bool unix_crlf = true;
    pt::ContainerRuntime container_runtime = pt::ContainerRuntime::Docker;
    huxerui::TextEditingValue container_name;
    huxerui::TextEditingValue container_shell = huxerui::TextEditingValue::FromText("/bin/sh");
    huxerui::TextEditingValue wsl_distro;
    huxerui::TextEditingValue wsl_user;
};

export enum class CredentialChange { Preserve, Save, Delete };

export struct SavedSessionSubmission {
    ps::SavedHost host;
    CredentialChange credentials = CredentialChange::Delete;
    ps::HostSecret secret;

    ps::RetainSecretField retain = ps::RetainSecretField::None;

    // 未编辑凭据时跳过磁盘写入，单字段更新交由凭据库合并
    bool WriteCredentials(const std::filesystem::path& path = ps::DefaultCredentialsFilePath()) const {
        if (credentials == CredentialChange::Preserve) return true;
        if (credentials == CredentialChange::Save) return ps::SaveHostSecret(ps::TargetForHost(host), secret, path, retain);
        return ps::DeleteHostSecret(host.id, path);
    }
};

export struct ConnectRequest {
    ps::SessionProtocol protocol = ps::SessionProtocol::Ssh;
    std::string saved_host_id;
    std::vector<std::string> ssh_jump_host_ids;
    pssh::HostConfig config;
    std::string default_remote_dir;
    std::string jump_error;
    std::string unresolved_jump_host_id;
    pt::SerialConfig serial_config;
    pt::TcpConfig tcp_config;
    pt::UnixSocketConfig unix_socket_config;
    pt::ContainerConfig container_config;
    pt::WslConfig wsl_config;
};

} // namespace paniterm::ui
