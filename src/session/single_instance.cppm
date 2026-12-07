export module paniterm.single_instance;

import std;

namespace paniterm::session {

export enum class InstanceAcquireResult {
    Acquired,
    AlreadyRunning,
    Error,
};

export struct SingleInstanceOptions {
    std::filesystem::path lock_path;
    bool enable_activation_server = true;
    std::function<void()> on_activate;
};

export bool IsDebugBuild() noexcept;

export bool ShouldBypassSingleInstance(
    int argc,
    const char* const* argv) noexcept;

export std::filesystem::path DefaultInstanceLockPath();

export class SingleInstanceGuard {
public:
    SingleInstanceGuard() noexcept;
    ~SingleInstanceGuard();

    SingleInstanceGuard(const SingleInstanceGuard&) = delete;
    SingleInstanceGuard& operator=(const SingleInstanceGuard&) = delete;
    SingleInstanceGuard(SingleInstanceGuard&& other) noexcept;
    SingleInstanceGuard& operator=(SingleInstanceGuard&& other) noexcept;

    InstanceAcquireResult TryAcquire(SingleInstanceOptions options = {});
    void SetActivationCallback(std::function<void()> on_activate);
    void Release() noexcept;

    [[nodiscard]] bool IsOwning() const noexcept;
    [[nodiscard]] bool LastActivationForwarded() const noexcept;
    [[nodiscard]] std::uint16_t ActivationPort() const noexcept;
    [[nodiscard]] std::string LastError() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

export void SetSingleInstanceActivationHandler(std::function<void()> handler);
export void ClearSingleInstanceActivationHandler() noexcept;

export bool PrepareGuiSingleInstance(
    int argc,
    const char* const* argv,
    SingleInstanceGuard& guard);

} // namespace paniterm::session
