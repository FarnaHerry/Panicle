#pragma once

import std;
import paniterm.credentials;
import paniterm.hosts;
import paniterm.log;

namespace paniterm::test {

struct CredentialStoreFixture {
    paniterm::log::LogConfig previous = paniterm::log::GlobalLogger().Configuration();
    std::filesystem::path dir = std::filesystem::temp_directory_path() / paniterm::session::MakeUniqueHostId();
    std::filesystem::path file = paniterm::session::CredentialsPathForHostsFile(dir / "hosts.json");

    // 解析或认证失败的告警也写到本例私有目录
    CredentialStoreFixture() { paniterm::log::InitializeLogging({.directory = dir / "logs"}); }
    // 只清理本例建立的凭据、主密钥与日志
    ~CredentialStoreFixture() {
        paniterm::log::InitializeLogging(std::move(previous));
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

} // namespace paniterm::test
