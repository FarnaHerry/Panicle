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
        if (entry.contains("group") && entry["group"].is_string()) {
            item.group = entry["group"].get<std::string>();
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
        if (entry.contains("default_remote_dir") && entry["default_remote_dir"].is_string()) {
            item.default_remote_dir = entry["default_remote_dir"].get<std::string>();
        }
        if (entry.contains("jump_host_id") && entry["jump_host_id"].is_string()) {
            item.jump_host_id = entry["jump_host_id"].get<std::string>();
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
        if (!h.group.empty()) obj["group"] = h.group;
        obj["host"] = h.host;
        obj["port"] = h.port;
        obj["username"] = h.username;
        obj["auth"] = std::string(AuthToString(h.auth));
        if (!h.private_key_path.empty()) {
            obj["private_key_path"] = h.private_key_path;
        }
        if (!h.default_remote_dir.empty()) {
            obj["default_remote_dir"] = h.default_remote_dir;
        }
        if (!h.jump_host_id.empty()) {
            obj["jump_host_id"] = h.jump_host_id;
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

namespace {

bool ContainsCaseInsensitive(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) return true;
    const auto to_lower = [](unsigned char ch) noexcept {
        return (ch >= 'A' && ch <= 'Z') ? static_cast<unsigned char>(ch + ('a' - 'A')) : ch;
    };
    const auto it = std::search(
        haystack.begin(), haystack.end(), needle.begin(), needle.end(),
        [&](char a, char b) {
            return to_lower(static_cast<unsigned char>(a)) == to_lower(static_cast<unsigned char>(b));
        });
    return it != haystack.end();
}

} // namespace

std::vector<std::string> ListHostGroups(const std::vector<SavedHost>& hosts) {
    std::vector<std::string> groups;
    for (const auto& h : hosts) {
        if (!h.group.empty() && std::ranges::find(groups, h.group) == groups.end()) {
            groups.push_back(h.group);
        }
    }
    std::ranges::sort(groups);
    return groups;
}

bool HostMatchesFilter(
    const SavedHost& host,
    std::string_view query,
    std::string_view group_filter) {
    if (!group_filter.empty() && host.group != group_filter) return false;
    if (query.empty()) return true;
    return ContainsCaseInsensitive(host.name, query) ||
           ContainsCaseInsensitive(host.host, query) ||
           ContainsCaseInsensitive(host.username, query) ||
           ContainsCaseInsensitive(host.group, query);
}

JumpChainResult ResolveJumpChain(
    const std::vector<SavedHost>& hosts,
    std::string_view first_jump_id,
    std::string_view target_host_id) {
    JumpChainResult result;
    if (first_jump_id.empty()) {
        result.ok = true;
        return result;
    }

    std::vector<SavedHost> reversed;
    std::vector<std::string> visited;
    if (!target_host_id.empty()) {
        visited.emplace_back(target_host_id);
    }

    std::string cursor(first_jump_id);
    while (!cursor.empty()) {
        if (std::ranges::find(visited, cursor) != visited.end()) {
            result.error = "Cycle detected in SSH jump host chain at: " + cursor;
            return result;
        }
        const auto it = std::ranges::find(hosts, cursor, &SavedHost::id);
        if (it == hosts.end()) {
            result.error = "Jump host not found: " + cursor;
            return result;
        }
        visited.push_back(cursor);
        reversed.push_back(*it);
        cursor = it->jump_host_id;
    }

    std::ranges::reverse(reversed);
    result.ok = true;
    result.hops = std::move(reversed);
    return result;
}

} // namespace panicle::session
