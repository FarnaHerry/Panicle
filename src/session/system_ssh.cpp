module paniterm.system_ssh;

import std;
import mcpplibs.os;
import paniterm.ssh;

namespace paniterm::session {

namespace pssh = paniterm::ssh;

namespace {

char AsciiLowerChar(unsigned char ch) noexcept {
    if (ch >= 'A' && ch <= 'Z') {
        return static_cast<char>(ch + ('a' - 'A'));
    }
    return static_cast<char>(ch);
}

std::string AsciiLower(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const unsigned char ch : text) {
        out.push_back(AsciiLowerChar(ch));
    }
    return out;
}

bool ContainsAsciiInsensitive(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) return true;
    const auto it = std::search(
        haystack.begin(), haystack.end(), needle.begin(), needle.end(),
        [](char a, char b) {
            return AsciiLowerChar(static_cast<unsigned char>(a)) ==
                   AsciiLowerChar(static_cast<unsigned char>(b));
        });
    return it != haystack.end();
}

std::string_view TrimAscii(std::string_view sv) noexcept {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r')) {
        sv.remove_suffix(1);
    }
    return sv;
}

std::optional<std::uint16_t> ParsePortNumber(std::string_view text) noexcept {
    text = TrimAscii(text);
    if (text.empty()) return std::nullopt;
    unsigned long value = 0;
    for (const char ch : text) {
        if (ch < '0' || ch > '9') return std::nullopt;
        value = value * 10UL + static_cast<unsigned long>(ch - '0');
        if (value > 65535UL) return std::nullopt;
    }
    if (value == 0UL) return std::nullopt;
    return static_cast<std::uint16_t>(value);
}

bool HasWildcards(std::string_view pattern) noexcept {
    return pattern.find('*') != std::string_view::npos ||
           pattern.find('?') != std::string_view::npos;
}

bool WildcardMatch(std::string_view pattern, std::string_view text) {
    std::size_t pi = 0;
    std::size_t ti = 0;
    std::size_t star_p = std::string_view::npos;
    std::size_t star_t = 0;
    while (ti < text.size()) {
        if (pi < pattern.size() && (pattern[pi] == '?' || pattern[pi] == text[ti])) {
            ++pi;
            ++ti;
        } else if (pi < pattern.size() && pattern[pi] == '*') {
            star_p = pi++;
            star_t = ti;
        } else if (star_p != std::string_view::npos) {
            pi = star_p + 1;
            ti = ++star_t;
        } else {
            return false;
        }
    }
    while (pi < pattern.size() && pattern[pi] == '*') ++pi;
    return pi == pattern.size();
}

bool MatchHostStanzaPatterns(const std::vector<std::string>& patterns, std::string_view target) {
    bool positive = false;
    for (const auto& pat : patterns) {
        if (pat.empty()) continue;
        if (pat.front() == '!') {
            if (WildcardMatch(std::string_view(pat).substr(1), target)) {
                return false;
            }
        } else if (WildcardMatch(pat, target)) {
            positive = true;
        }
    }
    return positive;
}

// Tokenize an OpenSSH config line into keyword + arguments while stripping unquoted # comments.
std::vector<std::string> TokenizeConfigLine(std::string_view line) {
    std::vector<std::string> tokens;
    std::size_t i = 0;
    const std::size_t n = line.size();
    while (i < n) {
        while (i < n && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r')) ++i;
        if (i >= n || line[i] == '#') break;
        std::string cur;
        bool in_quote = false;
        bool pushed_eq_key = false;
        while (i < n) {
            const char ch = line[i];
            if (in_quote) {
                if (ch == '"') {
                    in_quote = false;
                    ++i;
                } else {
                    cur.push_back(ch);
                    ++i;
                }
                continue;
            }
            if (ch == '"') {
                in_quote = true;
                ++i;
                continue;
            }
            if (ch == '#') {
                i = n;
                break;
            }
            if (ch == ' ' || ch == '\t' || ch == '\r') {
                break;
            }
            if (ch == '=' && tokens.empty() && !pushed_eq_key && !cur.empty()) {
                tokens.push_back(std::move(cur));
                cur.clear();
                pushed_eq_key = true;
                ++i;
                while (i < n && (line[i] == ' ' || line[i] == '\t')) ++i;
                continue;
            }
            cur.push_back(ch);
            ++i;
        }
        if (!cur.empty() || pushed_eq_key) {
            tokens.push_back(std::move(cur));
        }
    }
    return tokens;
}

std::filesystem::path ResolveHomeDir(const std::filesystem::path& explicit_home,
                                     const std::filesystem::path& ssh_dir) {
    if (!explicit_home.empty()) return explicit_home;
    if (!ssh_dir.empty() && ssh_dir.filename() == ".ssh" && ssh_dir.has_parent_path()) {
        return ssh_dir.parent_path();
    }
    if (const auto home = mcpplibs::os::dirs::home(); home.has_value() && !home->empty()) {
        return *home;
    }
    return {};
}

std::filesystem::path ExpandConfigPath(std::string_view raw,
                                       const std::filesystem::path& base_dir,
                                       const std::filesystem::path& home_dir) {
    if (raw.empty()) return {};
    if (raw == "~" && !home_dir.empty()) {
        return home_dir;
    }
    if ((raw.starts_with("~/") || raw.starts_with("~\\")) && !home_dir.empty()) {
        return home_dir / mcpplibs::os::fs::from_utf8(raw.substr(2));
    }
    std::filesystem::path p = mcpplibs::os::fs::from_utf8(raw);
    if (p.is_relative() && !base_dir.empty()) {
        return base_dir / p;
    }
    return p;
}

std::string ExpandIdentityTokens(
    std::string_view raw,
    const std::filesystem::path& home_dir,
    std::string_view host_name,
    std::uint16_t port,
    std::string_view account_name) {
    std::string expanded;
    expanded.reserve(raw.size() + 32);
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '%' && i + 1 < raw.size()) {
            const char spec = raw[i + 1];
            if (spec == 'd' && !home_dir.empty()) {
                expanded += mcpplibs::os::fs::utf8(home_dir);
                ++i;
                continue;
            }
            if (spec == 'h' && !host_name.empty()) {
                expanded += host_name;
                ++i;
                continue;
            }
            if (spec == 'p') {
                expanded += std::to_string(port);
                ++i;
                continue;
            }
            if (spec == 'r' && !account_name.empty()) {
                expanded += account_name;
                ++i;
                continue;
            }
            if (spec == '%') {
                expanded.push_back('%');
                ++i;
                continue;
            }
        }
        expanded.push_back(raw[i]);
    }
    if ((expanded.starts_with("~/") || expanded.starts_with("~\\")) && !home_dir.empty()) {
        return mcpplibs::os::fs::utf8(home_dir / mcpplibs::os::fs::from_utf8(expanded.substr(2)));
    }
    return expanded;
}

struct ConfigStanza {
    bool is_match = false;
    std::vector<std::string> patterns;
    std::string hostname;
    std::optional<std::uint16_t> port;
    std::string account;
    std::vector<std::string> identity_files;
    std::string proxy_jump;
};

void ReadConfigFileRecursive(
    const std::filesystem::path& file_path,
    const std::filesystem::path& ssh_dir,
    const std::filesystem::path& home_dir,
    int depth,
    std::vector<std::string>& seen_canonical,
    std::vector<ConfigStanza>& stanzas) {
    if (depth > 4) return;
    std::error_code ec;
    const auto canon_p = std::filesystem::weakly_canonical(file_path, ec);
    const std::string canon_key = mcpplibs::os::fs::utf8(ec ? file_path : canon_p);
    if (std::ranges::find(seen_canonical, canon_key) != seen_canonical.end()) return;
    seen_canonical.push_back(canon_key);

    const auto raw = mcpplibs::os::fs::read(file_path);
    if (!raw.has_value()) return;

    ConfigStanza current;
    current.patterns = {"*"};
    bool has_pending = false;

    const auto flush_current = [&] {
        if (!has_pending) return;
        stanzas.push_back(std::move(current));
        current = ConfigStanza{};
        has_pending = false;
    };

    std::size_t pos = 0;
    while (pos <= raw->size()) {
        const std::size_t nl = raw->find('\n', pos);
        const std::string_view line = (nl == std::string_view::npos)
            ? std::string_view(*raw).substr(pos)
            : std::string_view(*raw).substr(pos, nl - pos);
        pos = (nl == std::string_view::npos) ? raw->size() + 1 : nl + 1;

        const auto tokens = TokenizeConfigLine(line);
        if (tokens.empty()) continue;

        const std::string key = AsciiLower(tokens[0]);
        if (key == "include") {
            for (std::size_t ti = 1; ti < tokens.size(); ++ti) {
                const std::string_view pat_tok = tokens[ti];
                const auto resolved = ExpandConfigPath(pat_tok, ssh_dir, home_dir);
                const std::string name_utf8 = mcpplibs::os::fs::utf8(resolved.filename());
                if (HasWildcards(name_utf8)) {
                    const auto parent = resolved.parent_path();
                    std::vector<std::filesystem::path> matched;
                    std::error_code dir_ec;
                    for (const auto& entry : std::filesystem::directory_iterator(parent, dir_ec)) {
                        if (dir_ec) break;
                        std::error_code file_ec;
                        if (!entry.is_regular_file(file_ec)) continue;
                        const std::string entry_name = mcpplibs::os::fs::utf8(entry.path().filename());
                        if (WildcardMatch(name_utf8, entry_name)) {
                            matched.push_back(entry.path());
                        }
                    }
                    std::ranges::sort(matched);
                    for (const auto& m : matched) {
                        ReadConfigFileRecursive(m, ssh_dir, home_dir, depth + 1, seen_canonical, stanzas);
                    }
                } else {
                    ReadConfigFileRecursive(resolved, ssh_dir, home_dir, depth + 1, seen_canonical, stanzas);
                }
            }
            continue;
        }
        if (key == "host") {
            flush_current();
            current.is_match = false;
            current.patterns.assign(tokens.begin() + 1, tokens.end());
            has_pending = !current.patterns.empty();
            continue;
        }
        if (key == "match") {
            flush_current();
            current.is_match = true;
            has_pending = true;
            continue;
        }
        if (current.is_match) {
            continue;
        }
        has_pending = true;
        if (tokens.size() < 2) continue;
        if (key == "hostname" && current.hostname.empty()) {
            current.hostname = tokens[1];
        } else if (key == "port" && !current.port.has_value()) {
            current.port = ParsePortNumber(tokens[1]);
        } else if (key == "user" && current.account.empty()) {
            current.account = tokens[1];
        } else if (key == "identityfile") {
            current.identity_files.push_back(tokens[1]);
        } else if (key == "proxyjump" && current.proxy_jump.empty()) {
            std::string joined = tokens[1];
            for (std::size_t ti = 2; ti < tokens.size(); ++ti) {
                joined.push_back(',');
                joined += tokens[ti];
            }
            current.proxy_jump = std::move(joined);
        }
    }
    flush_current();
}

struct HopSpec {
    std::string account;
    std::string target;
    std::optional<std::uint16_t> port;
};

std::optional<HopSpec> ParseProxyJumpToken(std::string_view token) {
    token = TrimAscii(token);
    if (token.empty() || AsciiLower(token) == "none") return std::nullopt;
    HopSpec spec;
    const auto at = token.rfind('@');
    if (at != std::string_view::npos) {
        spec.account = std::string(token.substr(0, at));
        token = token.substr(at + 1);
    }
    if (token.empty()) return std::nullopt;
    if (token.front() == '[') {
        const auto close = token.find(']');
        if (close == std::string_view::npos) return std::nullopt;
        spec.target = std::string(token.substr(1, close - 1));
        if (close + 1 < token.size() && token[close + 1] == ':') {
            spec.port = ParsePortNumber(token.substr(close + 2));
            if (!spec.port.has_value()) return std::nullopt;
        }
    } else {
        const auto colon = token.rfind(':');
        if (colon != std::string_view::npos && token.find(':') == colon) {
            spec.target = std::string(token.substr(0, colon));
            spec.port = ParsePortNumber(token.substr(colon + 1));
            if (!spec.port.has_value()) return std::nullopt;
        } else {
            spec.target = std::string(token);
        }
    }
    if (spec.target.empty()) return std::nullopt;
    return spec;
}

const SystemSshHost* FindConfigHostByAlias(
    const std::vector<SystemSshHost>& hosts,
    std::string_view alias) {
    for (const auto& item : hosts) {
        if (item.from_config && item.alias == alias) {
            return &item;
        }
    }
    return nullptr;
}

void AppendResolvedJumpChain(
    const std::vector<SystemSshHost>& config_hosts,
    std::string_view proxy_jump,
    const std::filesystem::path& known_hosts_path,
    int depth,
    std::vector<std::string>& visited_aliases,
    std::vector<pssh::JumpHopConfig>& out) {
    if (depth > 8 || proxy_jump.empty() || AsciiLower(TrimAscii(proxy_jump)) == "none") return;

    std::size_t pos = 0;
    while (pos <= proxy_jump.size()) {
        const std::size_t comma = proxy_jump.find(',', pos);
        const std::string_view token = (comma == std::string_view::npos)
            ? proxy_jump.substr(pos)
            : proxy_jump.substr(pos, comma - pos);
        pos = (comma == std::string_view::npos) ? proxy_jump.size() + 1 : comma + 1;

        const auto parsed = ParseProxyJumpToken(token);
        if (!parsed.has_value()) continue;

        const SystemSshHost* matched = FindConfigHostByAlias(config_hosts, parsed->target);
        if (matched != nullptr) {
            if (std::ranges::find(visited_aliases, matched->alias) != visited_aliases.end()) {
                continue;
            }
            visited_aliases.push_back(matched->alias);
            if (!matched->proxy_jump.empty()) {
                AppendResolvedJumpChain(
                    config_hosts, matched->proxy_jump, known_hosts_path, depth + 1, visited_aliases, out);
            }
            out.push_back(pssh::JumpHopConfig{
                .host = matched->host,
                .port = parsed->port.value_or(matched->port),
                .username = parsed->account.empty() ? matched->username : parsed->account,
                .auth = pssh::AuthMethod::Auto,
                .private_key_path = matched->private_key_path,
                .known_hosts_path = known_hosts_path,
            });
            visited_aliases.pop_back();
        } else {
            out.push_back(pssh::JumpHopConfig{
                .host = parsed->target,
                .port = parsed->port.value_or(22),
                .username = parsed->account,
                .auth = pssh::AuthMethod::Auto,
                .known_hosts_path = known_hosts_path,
            });
        }
    }
}

std::string ChoosePreferredIdentityFile(
    const std::vector<std::string>& candidates,
    const std::filesystem::path& home_dir,
    std::string_view host_name,
    std::uint16_t port,
    std::string_view account_name) {
    std::string first_expanded;
    for (const auto& raw : candidates) {
        std::string resolved = ExpandIdentityTokens(raw, home_dir, host_name, port, account_name);
        if (resolved.empty()) continue;
        if (first_expanded.empty()) first_expanded = resolved;
        std::error_code ec;
        if (std::filesystem::is_regular_file(mcpplibs::os::fs::from_utf8(resolved), ec)) {
            return resolved;
        }
    }
    return first_expanded;
}

std::string MakeEndpointKey(std::string_view host, std::uint16_t port) {
    return AsciiLower(host) + ":" + std::to_string(port);
}

bool IsHashedKnownHostPattern(std::string_view pattern) noexcept {
    return pattern == "<hashed>" || pattern.starts_with("|1|");
}

bool KnownHostEntryMatchesTarget(
    const pssh::KnownHostEntry& kh,
    std::string_view host,
    std::uint16_t port,
    std::string_view alias) {
    if (IsHashedKnownHostPattern(kh.host_pattern)) return false;
    const std::string target_key = MakeEndpointKey(host, port);
    const std::string alias_key = alias.empty() ? std::string{} : MakeEndpointKey(alias, port);
    std::size_t pos = 0;
    while (pos <= kh.host_pattern.size()) {
        const std::size_t comma = kh.host_pattern.find(',', pos);
        const std::string_view tok = (comma == std::string_view::npos)
            ? std::string_view(kh.host_pattern).substr(pos)
            : std::string_view(kh.host_pattern).substr(pos, comma - pos);
        pos = (comma == std::string_view::npos) ? kh.host_pattern.size() + 1 : comma + 1;
        std::string kh_host;
        std::uint16_t kh_port = 22;
        if (!ParseKnownHostEndpoint(tok, kh_host, kh_port)) continue;
        const std::string key = MakeEndpointKey(kh_host, kh_port);
        if (key == target_key || (!alias_key.empty() && key == alias_key)) {
            return true;
        }
    }
    return false;
}

} // namespace

bool ParseKnownHostEndpoint(
    std::string_view token,
    std::string& host_out,
    std::uint16_t& port_out) {
    token = TrimAscii(token);
    if (token.empty()) return false;
    if (token.front() == '!' || token.front() == '@' || IsHashedKnownHostPattern(token)) {
        return false;
    }
    if (HasWildcards(token)) return false;

    if (token.front() == '[') {
        const auto close = token.find(']');
        if (close == std::string_view::npos) return false;
        const std::string_view host = TrimAscii(token.substr(1, close - 1));
        if (host.empty()) return false;
        std::uint16_t port = 22;
        if (close + 1 < token.size()) {
            if (token[close + 1] != ':') return false;
            const auto parsed_port = ParsePortNumber(token.substr(close + 2));
            if (!parsed_port.has_value()) return false;
            port = *parsed_port;
        }
        host_out = std::string(host);
        port_out = port;
        return true;
    }

    host_out = std::string(token);
    port_out = 22;
    return true;
}

SystemSshDiscovery DiscoverSystemSshHosts(
    const std::filesystem::path& ssh_dir,
    const std::filesystem::path& known_hosts_path,
    const std::filesystem::path& explicit_home_dir) {
    SystemSshDiscovery result;
    const std::filesystem::path effective_ssh_dir =
        ssh_dir.empty() ? pssh::DefaultSshDir() : ssh_dir;
    const std::filesystem::path effective_known_hosts =
        known_hosts_path.empty() ? pssh::DefaultKnownHostsPath() : known_hosts_path;
    const std::filesystem::path home_dir = ResolveHomeDir(explicit_home_dir, effective_ssh_dir);

    std::vector<ConfigStanza> stanzas;
    std::vector<std::string> seen_files;
    ReadConfigFileRecursive(
        effective_ssh_dir / "config", effective_ssh_dir, home_dir, 0, seen_files, stanzas);

    std::vector<std::string> aliases;
    for (const auto& stanza : stanzas) {
        if (stanza.is_match) continue;
        for (const auto& pat : stanza.patterns) {
            if (pat.empty() || pat.front() == '!' || HasWildcards(pat)) continue;
            if (std::ranges::find(aliases, pat) == aliases.end()) {
                aliases.push_back(pat);
            }
        }
    }

    std::vector<SystemSshHost> config_hosts;
    config_hosts.reserve(aliases.size());
    for (const auto& alias : aliases) {
        std::string hostname;
        std::optional<std::uint16_t> port;
        std::string account;
        std::vector<std::string> id_files;
        std::string proxy_jump;
        for (const auto& stanza : stanzas) {
            if (stanza.is_match || !MatchHostStanzaPatterns(stanza.patterns, alias)) continue;
            if (hostname.empty() && !stanza.hostname.empty()) hostname = stanza.hostname;
            if (!port.has_value() && stanza.port.has_value()) port = stanza.port;
            if (account.empty() && !stanza.account.empty()) account = stanza.account;
            for (const auto& idf : stanza.identity_files) {
                id_files.push_back(idf);
            }
            if (proxy_jump.empty() && !stanza.proxy_jump.empty()) proxy_jump = stanza.proxy_jump;
        }
        const std::string resolved_host = hostname.empty() ? alias : hostname;
        const std::uint16_t resolved_port = port.value_or(22);
        const std::string resolved_key =
            ChoosePreferredIdentityFile(id_files, home_dir, resolved_host, resolved_port, account);
        config_hosts.push_back(SystemSshHost{
            .id = "sys:cfg:" + alias,
            .alias = alias,
            .host = resolved_host,
            .port = resolved_port,
            .username = std::move(account),
            .private_key_path = resolved_key,
            .proxy_jump = (AsciiLower(TrimAscii(proxy_jump)) == "none") ? std::string{} : std::move(proxy_jump),
            .from_config = true,
        });
    }

    for (auto& entry : config_hosts) {
        if (!entry.proxy_jump.empty()) {
            std::vector<std::string> visited{entry.alias};
            AppendResolvedJumpChain(
                config_hosts, entry.proxy_jump, effective_known_hosts, 0, visited, entry.jump_hops);
        }
    }

    const std::vector<pssh::KnownHostEntry> kh_entries = pssh::ListKnownHosts(effective_known_hosts);
    for (const auto& kh : kh_entries) {
        if (IsHashedKnownHostPattern(kh.host_pattern)) {
            ++result.hashed_known_hosts_count;
            continue;
        }
        for (auto& cfg : config_hosts) {
            if (KnownHostEntryMatchesTarget(kh, cfg.host, cfg.port, cfg.alias)) {
                cfg.from_known_hosts = true;
                cfg.trusted = true;
                if (cfg.known_host_pattern.empty()) cfg.known_host_pattern = kh.host_pattern;
                if (cfg.key_type.empty()) cfg.key_type = kh.key_type;
                if (cfg.sha256_fingerprint.empty()) cfg.sha256_fingerprint = kh.sha256_fingerprint;
            }
        }
    }

    std::vector<std::string> covered_endpoints;
    for (const auto& cfg : config_hosts) {
        covered_endpoints.push_back(MakeEndpointKey(cfg.host, cfg.port));
        if (!cfg.alias.empty()) {
            covered_endpoints.push_back(MakeEndpointKey(cfg.alias, cfg.port));
        }
        result.hosts.push_back(cfg);
    }

    for (const auto& kh : kh_entries) {
        if (IsHashedKnownHostPattern(kh.host_pattern)) continue;
        std::size_t pos = 0;
        while (pos <= kh.host_pattern.size()) {
            const std::size_t comma = kh.host_pattern.find(',', pos);
            const std::string_view tok = (comma == std::string_view::npos)
                ? std::string_view(kh.host_pattern).substr(pos)
                : std::string_view(kh.host_pattern).substr(pos, comma - pos);
            pos = (comma == std::string_view::npos) ? kh.host_pattern.size() + 1 : comma + 1;

            std::string kh_host;
            std::uint16_t kh_port = 22;
            if (!ParseKnownHostEndpoint(tok, kh_host, kh_port)) continue;
            const std::string key = MakeEndpointKey(kh_host, kh_port);
            if (std::ranges::find(covered_endpoints, key) != covered_endpoints.end()) continue;
            covered_endpoints.push_back(key);
            result.hosts.push_back(SystemSshHost{
                .id = "sys:kh:" + key,
                .host = std::move(kh_host),
                .port = kh_port,
                .from_known_hosts = true,
                .trusted = true,
                .known_host_pattern = kh.host_pattern,
                .key_type = kh.key_type,
                .sha256_fingerprint = kh.sha256_fingerprint,
            });
        }
    }

    return result;
}

bool SystemSshHostMatchesFilter(
    const SystemSshHost& entry,
    std::string_view query) {
    if (query.empty()) return true;
    return ContainsAsciiInsensitive(entry.alias, query) ||
           ContainsAsciiInsensitive(entry.host, query) ||
           ContainsAsciiInsensitive(entry.username, query) ||
           ContainsAsciiInsensitive(entry.proxy_jump, query) ||
           ContainsAsciiInsensitive(entry.known_host_pattern, query) ||
           ContainsAsciiInsensitive(entry.key_type, query);
}

bool RemoveTrustedSystemSshHost(
    const SystemSshHost& entry,
    const std::filesystem::path& known_hosts_path) {
    const std::filesystem::path path =
        known_hosts_path.empty() ? pssh::DefaultKnownHostsPath() : known_hosts_path;
    const auto all = pssh::ListKnownHosts(path);
    bool removed_any = false;
    for (const auto& kh : all) {
        const bool direct_pattern =
            !entry.known_host_pattern.empty() && kh.host_pattern == entry.known_host_pattern;
        const bool endpoint_match = KnownHostEntryMatchesTarget(kh, entry.host, entry.port, entry.alias);
        if (direct_pattern || endpoint_match) {
            if (pssh::RemoveKnownHostEntryMatching(kh.host_pattern, kh.key_type, kh.sha256_fingerprint, path)) {
                removed_any = true;
            }
        }
    }
    return removed_any;
}

} // namespace paniterm::session
