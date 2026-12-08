export module paniterm.ui.connect_types;

import std;
import huxerui;
import paniterm.ssh;
import paniterm.hosts;
import paniterm.transport;

namespace pssh = paniterm::ssh;
namespace ps = paniterm::session;
namespace pt = paniterm::transport;

namespace paniterm::ui {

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
    huxerui::TextEditingValue passphrase;
    huxerui::TextEditingValue password;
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

export struct ConnectRequest {
    ps::SessionProtocol protocol = ps::SessionProtocol::Ssh;
    pssh::HostConfig config;
    std::string default_remote_dir;
    std::string jump_error;
    pt::SerialConfig serial_config;
    pt::TcpConfig tcp_config;
    pt::UnixSocketConfig unix_socket_config;
    pt::ContainerConfig container_config;
    pt::WslConfig wsl_config;
};

} // namespace paniterm::ui
