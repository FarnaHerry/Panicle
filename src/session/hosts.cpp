module panicle.hosts;

import std;
import mcpplibs.os;
import nlohmann.json;
import panicle.ssh;

namespace panicle::session {

namespace {

std::string_view AuthToString(panicle::ssh::AuthMethod auth) noexcept {
    switch (auth) {
        case panicle::ssh::AuthMethod::Auto: return "auto";
        case panicle::ssh::AuthMethod::PublicKey: return "publickey";
        case panicle::ssh::AuthMethod::Password: return "password";
        case panicle::ssh::AuthMethod::KeyboardInteractive: return "keyboard-interactive";
    }
    return "auto";
}

panicle::ssh::AuthMethod ParseAuth(std::string_view text) noexcept {
    if (text == "publickey") return panicle::ssh::AuthMethod::PublicKey;
    if (text == "password") return panicle::ssh::AuthMethod::Password;
    if (text == "keyboard-interactive") return panicle::ssh::AuthMethod::KeyboardInteractive;
    return panicle::ssh::AuthMethod::Auto;
}

} // namespace

std::filesystem::path DefaultHostsFilePath() {
    if (const auto cfg = mcpplibs::os::dirs::config(); cfg.has_value() && !cfg->empty()) {
        return *cfg / "panicle" / "hosts.json";
    }
    if (const auto home = mcpplibs::os::dirs::home(); home.has_value() && !home->empty()) {
        return *home / ".config" / "panicle" / "hosts.json";
    }
    return mcpplibs::os::dirs::temp() / "panicle" / "hosts.json";
}

std::string MakeHostId(std::string_view host, std::uint16_t port, std::string_view username) {
    return std::string(username) + "@" + std::string(host) + ":" + std::to_string(port);
}

std::vector<SavedHost> LoadSavedHosts(const std::filesystem::path& path) {
    const auto raw = mcpplibs::os::fs::read(path);
    if (!raw.has_value()) {
        return {};
    }
    const auto doc = nlohmann::json::parse(raw->begin(), raw->end(), nullptr, false);
    if (!doc.is_object() || !doc.contains("hosts") || !doc["hosts"].is_array()) {
        return {};
    }
    std::vector<SavedHost> out;
    for (const auto& entry : doc["hosts"]) {
        if (!entry.is_object()) continue;
        SavedHost item;
        if (entry.contains("id") && entry["id"].is_string()) {
            item.id = entry["id"].get<std::string>();
        }
        if (entry.contains("name") && entry["name"].is_string()) {
            item.name = entry["name"].get<std::string>();
        }
        if (entry.contains("host") && entry["host"].is_string()) {
            item.host = entry["host"].get<std::string>();
        }
        if (entry.contains("port") && entry["port"].is_number_integer()) {
            const int p = entry["port"].get<int>();
            if (p > 0 && p <= 65535) {
                item.port = static_cast<std::uint16_t>(p);
            }
        }
        if (entry.contains("username") && entry["username"].is_string()) {
            item.username = entry["username"].get<std::string>();
        }
        if (entry.contains("auth") && entry["auth"].is_string()) {
            item.auth = ParseAuth(entry["auth"].get<std::string>());
        }
        if (entry.contains("private_key_path") && entry["private_key_path"].is_string()) {
            item.private_key_path = entry["private_key_path"].get<std::string>();
        }
        if (item.host.empty() || item.username.empty()) continue;
        if (item.id.empty()) item.id = MakeHostId(item.host, item.port, item.username);
        if (item.name.empty()) item.name = item.username + "@" + item.host;
        out.push_back(std::move(item));
    }
    return out;
}

bool SaveHostsToFile(const std::vector<SavedHost>& hosts, const std::filesystem::path& path) {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& h : hosts) {
        nlohmann::json obj = nlohmann::json::object();
        obj["id"] = h.id.empty() ? MakeHostId(h.host, h.port, h.username) : h.id;
        obj["name"] = h.name.empty() ? (h.username + "@" + h.host) : h.name;
        obj["host"] = h.host;
        obj["port"] = h.port;
        obj["username"] = h.username;
        obj["auth"] = std::string(AuthToString(h.auth));
        if (!h.private_key_path.empty()) {
            obj["private_key_path"] = h.private_key_path;
        }
        arr.push_back(std::move(obj));
    }
    nlohmann::json root = nlohmann::json::object();
    root["version"] = 1;
    root["hosts"] = std::move(arr);

    std::error_code ec;
    const auto parent = path.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
    }
    return mcpplibs::os::fs::write_atomic(path, root.dump(2) + "\n").has_value();
}

} // namespace panicle::session
