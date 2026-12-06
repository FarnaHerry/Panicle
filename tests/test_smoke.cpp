import mcpplibs.mtest;
import panicle.ssh;

using namespace mcpplibs::mtest;

UTest smoke{"panicle links libssh2 and reports version", [] {
    const auto ver = panicle::ssh::Libssh2Version();
    expect(!ver.empty());
}};
