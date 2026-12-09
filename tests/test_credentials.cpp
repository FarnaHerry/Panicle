#include "credential_store_fixture.hpp"

import std;
import mcpplibs.mtest;
import mcpplibs.os;
import nlohmann.json;
import paniterm.credentials;
import paniterm.hosts;
import paniterm.ssh;
import paniterm.workspace;
import paniterm.ui.launcher;
import paniterm.ui.connect;
import paniterm.ui.connect_types;
import paniterm.log;

using namespace mcpplibs::mtest;
namespace ps = paniterm::session;
namespace fs = std::filesystem;
namespace disk = mcpplibs::os::fs;

namespace {

// 为记录键构造稳定端点，不同测试仅改变正在验证的字段
ps::CredentialTarget Target(std::string_view id) {
    return {id, "server.test", 2222, "alice"};
}


} // namespace

UTest credential_round_trip{"Credentials round-trip privately with a fresh nonce on each update", [] {
    paniterm::test::CredentialStoreFixture store;
    const ps::HostSecret secret{"test:密碼", "separate test passphrase"};
    expect(ps::CredentialsPathForHostsFile("other-hosts.json") == fs::path("other-hosts.json.credentials.json"));
    expect(!ps::LoadHostSecret(Target("a"), store.file));
    expect(ps::SaveHostSecret(Target("a"), secret, store.file));
    const auto first = disk::read(store.file).value();
    expect(first.find(secret.password) == std::string::npos);
    expect(first.find(secret.passphrase) == std::string::npos);
    expect(ps::LoadHostSecret(Target("a"), store.file) == secret);
    if constexpr (!mcpplibs::os::is_windows) {
        expect(fs::status(store.file).permissions() == (fs::perms::owner_read | fs::perms::owner_write));
        expect(fs::status(store.dir / "credentials.key").permissions() ==
               (fs::perms::owner_read | fs::perms::owner_write));
    }
    expect(ps::SaveHostSecret(Target("a"), secret, store.file));
    expect(disk::read(store.file).value() != first);
    expect(ps::LoadHostSecret(Target("a"), store.file) == secret);
}};

UTest credential_authentication{"Substituted host ID, modified tag and modified ciphertext fail authentication", [] {
    paniterm::test::CredentialStoreFixture store;
    const ps::HostSecret secret{"test password", "private key passphrase"};
    expect(ps::SaveHostSecret(Target("original"), secret, store.file));
    auto doc = nlohmann::json::parse(disk::read(store.file).value());
    const auto original = doc["records"]["original"].get<std::string>();
    doc["records"]["other"] = original;
    expect(disk::write(store.file, doc.dump()).has_value());
    expect(!ps::LoadHostSecret(Target("other"), store.file));
    expect(ps::LoadHostSecret(Target("original"), store.file) == secret);

    // 第 16 个 Base64 偏移对应标签起始字节，第 40 个偏移落在密文内
    for (const std::size_t offset : {16U, 40U}) {
        auto changed = original;
        changed.at(offset) = changed.at(offset) == 'A' ? 'B' : 'A';
        doc["records"]["original"] = changed;
        expect(disk::write(store.file, doc.dump()).has_value());
        expect(!ps::LoadHostSecret(Target("original"), store.file));
    }
}};

UTest credential_remove{"Empty save and repeated deletion remove only the selected host", [] {
    paniterm::test::CredentialStoreFixture store;
    expect(ps::DeleteHostSecret("a", store.file));
    expect(!fs::exists(store.file));
    const ps::HostSecret other{"", "key only"};
    expect(ps::SaveHostSecret(Target("a"), {"password only", ""}, store.file));
    expect(ps::SaveHostSecret(Target("b"), other, store.file));
    expect(ps::SaveHostSecret(Target("a"), {}, store.file));
    expect(!ps::LoadHostSecret(Target("a"), store.file));
    expect(ps::DeleteHostSecret("a", store.file));
    expect(ps::LoadHostSecret(Target("b"), store.file) == other);
}};

UTest credential_corruption{"A malformed store survives failed deletion and is backed up before replacement", [] {
    paniterm::test::CredentialStoreFixture store;
    fs::create_directories(store.dir);
    expect(disk::write(store.file, "{broken").has_value());
    expect(!ps::LoadHostSecret(Target("a"), store.file));
    expect(!ps::DeleteHostSecret("a", store.file));
    expect(disk::read(store.file).value() == "{broken");
    const ps::HostSecret secret{"new password", ""};
    expect(ps::SaveHostSecret(Target("a"), secret, store.file));
    expect(disk::read(store.dir / "credentials.json.corrupt").value() == "{broken");
    expect(ps::LoadHostSecret(Target("a"), store.file) == secret);
}};

UTest credential_missing_key{"Losing the key does not overwrite existing ciphertext or generate a substitute", [] {
    paniterm::test::CredentialStoreFixture store;
    expect(ps::SaveHostSecret(Target("a"), {"password", ""}, store.file));
    const auto before = disk::read(store.file).value();
    fs::remove(store.dir / "credentials.key");
    expect(ps::LoadHostSecretDetailed(Target("a"), store.file).status == ps::LoadSecretStatus::Failed);
    expect(ps::LoadHostSecretDetailed(Target("missing"), store.file).status == ps::LoadSecretStatus::NotFound);
    expect(!ps::SaveHostSecret(Target("b"), {"replacement", ""}, store.file));
    expect(disk::read(store.file).value() == before);
    expect(!fs::exists(store.dir / "credentials.key"));
}};

UTest credential_reconnect{"Tab reloads current credentials only for matching target and jump endpoints", [] {
    paniterm::test::CredentialStoreFixture store;
    const auto hosts = store.dir / "hosts.json";
    ps::SavedHost host{.id = "target", .host = "target.test", .username = "alice"};
    ps::SavedHost jump{.id = "jump", .host = "edge.test", .username = "bob"};
    const ps::SessionTab tab{
        .saved_host_id = host.id, .ssh_jump_host_ids = {jump.id},
        .ssh_config = paniterm::ssh::HostConfig{
            .host = host.host, .username = host.username,
            .jump_hosts = {{.host = jump.host, .username = jump.username}}},
    };
    const auto reload = [&] {
        auto cfg = *tab.ssh_config;
        paniterm::ui::RestoreTabCredentials(tab, cfg, store.file);
        return cfg;
    };
    expect(ps::SaveHostSecret(ps::TargetForHost(jump), {"jump password", "jump key"}, store.file));
    expect(reload().password.empty());
    expect(ps::SaveHostSecret(ps::TargetForHost(host), {"target password", "target key"}, store.file));
    auto cfg = reload();
    expect(cfg.password == "target password" && cfg.passphrase == "target key");
    expect(cfg.jump_hosts.at(0).password == "jump password" && cfg.jump_hosts.at(0).passphrase == "jump key");
    expect(tab.ssh_config->password.empty() && tab.ssh_config->jump_hosts.at(0).password.empty());
    expect(!fs::exists(hosts));

    host.host = "replacement.test";
    expect(ps::SaveHostSecret(ps::TargetForHost(host), {"different password", ""}, store.file));
    cfg = reload();
    expect(cfg.password.empty() && cfg.passphrase.empty());
    expect(cfg.jump_hosts.at(0).password == "jump password");

    host.host = "target.test";
    jump.username = "replacement";
    expect(ps::SaveHostSecret(ps::TargetForHost(host), {"restored", ""}, store.file));
    expect(ps::SaveHostSecret(ps::TargetForHost(jump), {"different jump", ""}, store.file));
    cfg = reload();
    expect(cfg.password == "restored" && cfg.jump_hosts.at(0).password.empty());
    cfg.jump_hosts.clear();
    paniterm::ui::RestoreTabCredentials(tab, cfg, store.file);
    expect(cfg.jump_hosts.empty());
}};

UTest credential_endpoint{"Every endpoint field is authenticated with unambiguous boundaries", [] {
    paniterm::test::CredentialStoreFixture store;
    const ps::CredentialTarget target{"a:", "b:c", 2222, "d"};
    expect(ps::SaveHostSecret(target, {"private", ""}, store.file));
    for (const ps::CredentialTarget changed : {
             ps::CredentialTarget{"a:", "b", 2222, "c:d"}, {"a:", "b:c", 22, "d"}, {"a:", "b:c", 2222, "e"}}) {
        expect(ps::LoadHostSecretDetailed(changed, store.file).status == ps::LoadSecretStatus::Failed);
    }
    expect(ps::LoadHostSecretDetailed(target, store.file).status == ps::LoadSecretStatus::Ok);
}};

UTest credential_list_isolation{"Adjacent host lists use independent stores and keys", [] {
    paniterm::test::CredentialStoreFixture store;
    const auto staging = ps::CredentialsPathForHostsFile(store.dir / "team.json");
    const auto prod = ps::CredentialsPathForHostsFile(store.dir / "team.conf");
    expect(staging == store.dir / "team.json.credentials.json");
    expect(prod == store.dir / "team.conf.credentials.json");
    expect(ps::SaveHostSecret(Target("same"), {"staging", ""}, staging));
    expect(ps::SaveHostSecret(Target("same"), {"prod", ""}, prod));
    expect(ps::LoadHostSecret(Target("same"), staging)->password == "staging");
    expect(ps::LoadHostSecret(Target("same"), prod)->password == "prod");
    expect(disk::read(store.dir / "team.json.credentials.key").value() !=
           disk::read(store.dir / "team.conf.credentials.key").value());
    expect(!fs::exists(store.file));
}};

UTest credential_invalid_packet{"Invalid Base64 and truncated packets survive deletion and are backed up before repair", [] {
    paniterm::test::CredentialStoreFixture store;
    expect(ps::SaveHostSecret(Target("healthy"), {"healthy", ""}, store.file));
    for (const auto* invalid : {"AA==", "invalid ! base64"}) {
        auto doc = nlohmann::json::parse(disk::read(store.file).value());
        doc["records"]["broken"] = invalid;
        const auto damaged = doc.dump();
        expect(disk::write(store.file, damaged).has_value());
        const auto healthy = ps::LoadHostSecretDetailed(Target("healthy"), store.file);
        expect(healthy.status == ps::LoadSecretStatus::Ok && healthy.secret.password == "healthy");
        expect(ps::LoadHostSecretDetailed(Target("broken"), store.file).status == ps::LoadSecretStatus::Failed);
        expect(ps::LoadHostSecretDetailed(Target("missing"), store.file).status == ps::LoadSecretStatus::NotFound);
        expect(!ps::DeleteHostSecret("broken", store.file));
        expect(disk::read(store.file).value() == damaged);
        expect(ps::SaveHostSecret(Target("broken"), {"repaired", ""}, store.file));
        expect(disk::read(store.dir / "credentials.json.corrupt").value() == damaged);
        expect(ps::LoadHostSecret(Target("healthy"), store.file)->password == "healthy");
    }
}};

UTest credential_removal_failure{"A failed host write leaves credentials intact and a failed deletion restores the list", [] {
    paniterm::test::CredentialStoreFixture store;
    const auto hosts = store.dir / "hosts.json";
    const ps::SavedHost host{.id = "saved", .name = "Saved", .host = "server.test", .username = "alice"};
    const std::vector previous{host};
    const ps::HostSecret secret{"password", "passphrase"};
    expect(ps::SaveHostSecret(ps::TargetForHost(host), secret, store.file));
    // 仅占用主机清单的目标文件名，使原子替换失败；同目录凭据库仍可正常写入
    fs::create_directory(hosts);
    expect(!ps::RemoveSavedHost(previous, host.id, hosts));
    expect(ps::LoadHostSecret(ps::TargetForHost(host), store.file) == secret);
    fs::remove(hosts);
    expect(ps::SaveHostsToFile(previous, hosts));
    expect(disk::write(store.file, "{broken").has_value());
    expect(!ps::RemoveSavedHost(previous, host.id, hosts));
    expect(ps::LoadSavedHosts(hosts) == previous);
    expect(disk::read(store.file).value() == "{broken");
}};

UTest credential_editor_failure{"Editing an unreadable credential preserves ciphertext until the endpoint or intent changes", [] {
    paniterm::test::CredentialStoreFixture store;
    ps::SavedHost host{.id = "saved", .host = "server.test", .username = "alice"};
    expect(ps::SaveHostSecret(ps::TargetForHost(host), {"original", ""}, store.file));
    const auto before = disk::read(store.file).value();
    fs::remove(store.dir / "credentials.key");
    auto form = paniterm::ui::FormFromSavedHost(host, store.file);
    expect(form.saved_secret_unreadable && form.password.text.empty());
    form.name.text = "renamed";
    auto submission = paniterm::ui::BuildSessionSubmission(form);
    expect(submission.credentials == paniterm::ui::CredentialChange::Preserve);
    expect(submission.WriteCredentials(store.file));
    expect(disk::read(store.file).value() == before);

    form.port.text = "2222";
    expect(paniterm::ui::BuildSessionSubmission(form).credentials == paniterm::ui::CredentialChange::Delete);
    form.port.text = "22";
    form.remember_credentials = false;
    submission = paniterm::ui::BuildSessionSubmission(form);
    expect(submission.credentials == paniterm::ui::CredentialChange::Delete);
    expect(submission.WriteCredentials(store.file));
    expect(ps::LoadHostSecretDetailed(ps::TargetForHost(host), store.file).status == ps::LoadSecretStatus::NotFound);
}};

UTest credential_editor_preserve{"An untouched SSH or SFTP editor keeps concurrent updates and never prefills secrets", [] {
    paniterm::test::CredentialStoreFixture store;
    for (auto protocol : {ps::SessionProtocol::Ssh, ps::SessionProtocol::Sftp}) {
        ps::SavedHost host{.id = "saved", .protocol = protocol, .host = "server.test", .username = "alice",
                           .private_key_path = "key-a"};
        const auto target = ps::TargetForHost(host);
        expect(ps::SaveHostSecret(target, {"old password", "old passphrase"}, store.file));
        auto form = paniterm::ui::FormFromSavedHost(host, store.file);
        expect(form.has_saved_password && form.has_saved_passphrase && !form.saved_secret_unreadable);
        expect(form.password.text.empty() && form.passphrase.text.empty());

        form.name.text = "renamed";
        auto submission = paniterm::ui::BuildSessionSubmission(form);
        expect(submission.credentials == paniterm::ui::CredentialChange::Preserve && submission.secret.Empty());
        const ps::HostSecret latest{"rotated password", "rotated passphrase"};
        expect(ps::SaveHostSecret(target, latest, store.file));
        const auto before = disk::read(store.file).value();
        expect(submission.WriteCredentials(store.file));
        expect(disk::read(store.file).value() == before);
        auto req = paniterm::ui::BuildConnectRequest(form, {}, store.file);
        expect(req.config.password == latest.password && req.config.passphrase == latest.passphrase);
        expect(form.password.text.empty() && form.passphrase.text.empty());

        form.private_key_path.text = "key-b";
        req = paniterm::ui::BuildConnectRequest(form, {}, store.file);
        expect(req.config.password == latest.password && req.config.passphrase.empty());
        form.private_key_path.text = host.private_key_path;
        form.password.text = "new password";
        submission = paniterm::ui::BuildSessionSubmission(form);
        expect(submission.credentials == paniterm::ui::CredentialChange::Save);
        expect(ps::SaveHostSecret(target, {"rotated again", "newest passphrase"}, store.file));
        expect(submission.WriteCredentials(store.file));
        expect(ps::LoadHostSecret(target, store.file) == ps::HostSecret{"new password", "newest passphrase"});

        form.private_key_path.text = "key-b";
        expect(paniterm::ui::BuildSessionSubmission(form).WriteCredentials(store.file));
        expect(ps::LoadHostSecret(target, store.file) == ps::HostSecret{"new password", ""});
        form.password.text.clear();
        form.passphrase.text = "new key passphrase";
        expect(paniterm::ui::BuildSessionSubmission(form).WriteCredentials(store.file));
        expect(ps::LoadHostSecret(target, store.file) == ps::HostSecret{"new password", "new key passphrase"});
    }
}};

UTest credential_editor_endpoint{"Changing address, port or login cannot forward or rebind the original secret", [] {
    paniterm::test::CredentialStoreFixture store;
    const ps::SavedHost host{.id = "saved", .host = "server.test", .username = "alice"};
    for (auto field : {&paniterm::ui::QuickConnectForm::host, &paniterm::ui::QuickConnectForm::port,
                       &paniterm::ui::QuickConnectForm::username}) {
        expect(ps::SaveHostSecret(ps::TargetForHost(host), {"old password", "old passphrase"}, store.file));
        auto form = paniterm::ui::FormFromSavedHost(host, store.file);
        (form.*field).text = "2222";
        expect(!paniterm::ui::SameSavedEndpoint(form));
        const auto req = paniterm::ui::BuildConnectRequest(form, {}, store.file);
        expect(req.config.password.empty() && req.config.passphrase.empty());
        const auto removal = paniterm::ui::BuildSessionSubmission(form);
        expect(removal.credentials == paniterm::ui::CredentialChange::Delete);
        form.password.text = "different password";
        const auto change = paniterm::ui::BuildSessionSubmission(form);
        expect(change.WriteCredentials(store.file));
        expect(ps::LoadHostSecret(ps::TargetForHost(change.host), store.file) ==
               ps::HostSecret{"different password", ""});
        expect(removal.WriteCredentials(store.file));
        expect(ps::LoadHostSecretDetailed(ps::TargetForHost(change.host), store.file).status ==
               ps::LoadSecretStatus::NotFound);
    }
}};
