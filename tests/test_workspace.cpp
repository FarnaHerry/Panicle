import std;
import mcpplibs.mtest;
import panicle.workspace;

using namespace mcpplibs::mtest;
namespace ps = panicle::session;

UTest workspace_tab_lifecycle{"WorkspaceTabs append, switch active, and remove correctly", [] {
    ps::WorkspaceTabs ws;
    const auto first = ws.AppendTab(ps::SessionKind::Console, "Console 1");
    const auto second = ws.AppendTab(ps::SessionKind::Ssh, "alice@host");
    expect(ws.active == second);
    expect(ws.ActiveTab() != nullptr);
    expect(eq(ws.ActiveTab()->title, std::string("alice@host")));

    (void)ws.RemoveTab(second);
    expect(ws.active == first);
    expect(eq(ws.tabs.size(), std::size_t{1}));

    (void)ws.RemoveTab(first);
    expect(!ws.active.has_value());
    expect(ws.tabs.empty());
}};
