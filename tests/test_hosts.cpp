import std;
import mcpplibs.mtest;
import panicle.hosts;
import panicle.ssh;

using namespace mcpplibs::mtest;
namespace ps = panicle::session;
namespace pssh = panicle::ssh;

UTest hosts_round_trip{"SavedHost round-trips via temp JSON file without storing secrets", [] {
    const auto dir = std::filesystem::temp_directory_path() / "panicle_test_hosts";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    const auto file = dir / "hosts.json";

    const std::vector<ps::SavedHost> input{
        {
            .id = ps::MakeHostId("10.0.0.10", 2222, "deploy"),
            .name = "Prod Bastion",
            .host = "10.0.0.10",
            .port = 2222,
            .username = "deploy",
            .auth = pssh::AuthMethod::PublicKey,
            .private_key_path = "/tmp/fake_key",
        },
    };
    expect(ps::SaveHostsToFile(input, file));

    const auto loaded = ps::LoadSavedHosts(file);
    expect(eq(loaded.size(), std::size_t{1}));
    expect(loaded[0] == input[0]);

    std::ifstream in(file);
    const std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    expect(raw.find("password") == std::string::npos);
    expect(raw.find("passphrase") == std::string::npos);

    std::filesystem::remove_all(dir, ec);
}};

UTest hosts_handles_missing_and_corrupt{"LoadSavedHosts handles missing and corrupt files safely", [] {
    const auto dir = std::filesystem::temp_directory_path() / "panicle_test_hosts_bad";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);

    expect(ps::LoadSavedHosts(dir / "missing.json").empty());

    const auto bad = dir / "corrupt.json";
    {
        std::ofstream out(bad);
        out << "{ not valid json";
    }
    expect(ps::LoadSavedHosts(bad).empty());

    std::filesystem::remove_all(dir, ec);
}};
