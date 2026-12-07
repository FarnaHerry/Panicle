import std;
import mcpplibs.mtest;
import paniterm.cli;
import paniterm.single_instance;

using namespace mcpplibs::mtest;
namespace ps = paniterm::session;

UTest single_instance_debug_detection{"Single-instance bypass matches debug build and --debug flags", [] {
#if defined(NDEBUG)
    expect(eq(ps::IsDebugBuild(), false));
#else
    expect(eq(ps::IsDebugBuild(), true));
#endif

    const char* argv_plain[] = {"paniterm"};
    const auto base = ps::ShouldBypassSingleInstance(1, argv_plain);
    expect(eq(base, ps::IsDebugBuild()));

    const char* argv_debug[] = {"paniterm", "--debug"};
    expect(eq(ps::ShouldBypassSingleInstance(2, argv_debug), true));

    const char* argv_multi[] = {"paniterm", "--allow-multiple"};
    expect(eq(ps::ShouldBypassSingleInstance(2, argv_multi), true));

    expect(eq(paniterm::cli::TryRunCli(2, argv_debug).has_value(), false));
    expect(eq(paniterm::cli::TryRunCli(2, argv_multi).has_value(), false));
}};

UTest single_instance_lock_and_activate{"SingleInstanceGuard enforces single lock, sends activate, and releases cleanly", [] {
    const auto dir = std::filesystem::temp_directory_path() / "paniterm_test_single_instance";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    const auto lock_a = dir / "a.lock";
    const auto lock_b = dir / "b.lock";

    std::mutex act_mu;
    std::condition_variable act_cv;
    int activations = 0;
    ps::SingleInstanceGuard guard1;
    const auto r1 = guard1.TryAcquire({
        .lock_path = lock_a,
        .enable_activation_server = true,
        .on_activate = [&] {
            {
                std::lock_guard lock(act_mu);
                ++activations;
            }
            act_cv.notify_all();
        },
    });
    expect(eq(r1 == ps::InstanceAcquireResult::Acquired, true));
    expect(eq(guard1.IsOwning(), true));
    expect(gt(guard1.ActivationPort(), static_cast<std::uint16_t>(0)));

    ps::SingleInstanceGuard guard2;
    const auto r2 = guard2.TryAcquire({
        .lock_path = lock_a,
        .enable_activation_server = true,
    });
    expect(eq(r2 == ps::InstanceAcquireResult::AlreadyRunning, true));
    expect(eq(guard2.IsOwning(), false));
    expect(eq(guard2.LastActivationForwarded(), true));

    {
        std::unique_lock lock(act_mu);
        expect(act_cv.wait_for(lock, std::chrono::seconds(2), [&] { return activations >= 1; }));
    }

    // Different lock path succeeds concurrently.
    ps::SingleInstanceGuard guard_other;
    const auto r_other = guard_other.TryAcquire({
        .lock_path = lock_b,
        .enable_activation_server = false,
    });
    expect(eq(r_other == ps::InstanceAcquireResult::Acquired, true));
    expect(eq(guard_other.IsOwning(), true));
    guard_other.Release();

    // After primary releases, a new instance acquires lock_a immediately.
    guard1.Release();
    expect(eq(guard1.IsOwning(), false));

    ps::SingleInstanceGuard guard3;
    const auto r3 = guard3.TryAcquire({
        .lock_path = lock_a,
        .enable_activation_server = false,
    });
    expect(eq(r3 == ps::InstanceAcquireResult::Acquired, true));
    expect(eq(guard3.IsOwning(), true));
    guard3.Release();

    std::filesystem::remove_all(dir, ec);
}};
