export module paniterm.cli.runner;

import std;
import huxerui;

namespace paniterm::cli {

namespace detail {

class HeadlessCliRuntime final : public huxerui::Runtime {
public:
    HeadlessCliRuntime()
        : huxerui::Runtime([this](std::function<void()> cb) {
              {
                  std::lock_guard lock(mutex_);
                  callbacks_.push_back(std::move(cb));
              }
              cv_.notify_all();
          }) {}

    void Wakeup() { cv_.notify_all(); }

    void OnRuntimeStopped() override {}

    int RunTask(std::function<huxerui::Task<int>(const huxerui::TaskScope&)> fn) {
        std::atomic<bool> finished{false};
        int result = 1;
        const huxerui::Application app{
            []() -> huxerui::View { return huxerui::Spacer(); },
            {
                .application_hooks = {
                    [&](huxerui::ApplicationContext&) {
                        const huxerui::TaskScope scope = huxerui::UseApplicationTaskScope();
                        scope.Launch([&, scope]() -> huxerui::Task<void> {
                            try {
                                result = co_await fn(scope);
                            } catch (const std::exception& e) {
                                std::cerr << "error [internal]: " << e.what() << "\n";
                                result = 1;
                            } catch (...) {
                                std::cerr << "error [internal]: unhandled CLI task exception\n";
                                result = 1;
                            }
                            finished.store(true, std::memory_order_release);
                            Wakeup();
                        });
                    },
                },
            },
        };

        InitializeApplication(app);
        while (!finished.load(std::memory_order_acquire)) {
            std::function<void()> cb;
            {
                std::unique_lock lock(mutex_);
                cv_.wait(lock, [this, &finished] {
                    return !callbacks_.empty() || finished.load(std::memory_order_acquire);
                });
                if (callbacks_.empty()) continue;
                cb = std::move(callbacks_.front());
                callbacks_.pop_front();
            }
            if (cb) cb();
        }
        RequestShutdown();
        Retire();
        return result;
    }

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> callbacks_;
};

} // namespace detail

export int RunCliTaskSync(std::function<huxerui::Task<int>(const huxerui::TaskScope&)> fn) {
    detail::HeadlessCliRuntime rt;
    return rt.RunTask(std::move(fn));
}

} // namespace paniterm::cli
