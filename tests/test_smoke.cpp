import mcpplibs.mtest;
import paniterm.ssh;

using namespace mcpplibs::mtest;

UTest smoke{"paniterm links libssh2 and reports version", [] {
    const auto ver = paniterm::ssh::Libssh2Version();
    expect(!ver.empty());
}};
