module;

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#include <asio/buffer.hpp>
#include <asio/io_context.hpp>
#include <asio/ip/tcp.hpp>
#include <asio/post.hpp>
#include <asio/read_until.hpp>
#include <asio/steady_timer.hpp>
#include <asio/write.hpp>

module paniterm.single_instance;

import std;
import mcpplibs.os;
import paniterm.log;

namespace paniterm::session {

namespace {

std::mutex g_active_mutex;
SingleInstanceGuard* g_active_guard = nullptr;
std::function<void()> g_activation_handler;
bool g_pending_activation = false;

std::string ReadEnvString(const char* name) {
    if (name == nullptr) return {};
#ifdef _WIN32
    DWORD len = ::GetEnvironmentVariableA(name, nullptr, 0);
    if (len == 0) return {};
    std::string value(len, '\0');
    const DWORD copied = ::GetEnvironmentVariableA(name, value.data(), len);
    if (copied == 0) return {};
    value.resize(copied);
    return value;
#else
    const char* val = std::getenv(name);
    return val != nullptr ? std::string(val) : std::string{};
#endif
}

bool IsTruthyFlag(std::string_view value) noexcept {
    return value == "1" || value == "true" || value == "TRUE" ||
           value == "yes" || value == "YES" || value == "on" || value == "ON";
}

std::uint64_t Fnv1a64(std::string_view text) noexcept {
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char ch : text) {
        hash ^= ch;
        hash *= 1099511628211ULL;
    }
    return hash;
}

std::string HexEncodeU64(std::uint64_t value) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(16, '0');
    for (int i = 15; i >= 0; --i) {
        out[static_cast<std::size_t>(i)] = kHex[value & 0x0FULL];
        value >>= 4U;
    }
    return out;
}

std::string GenerateNonceHex() {
    std::random_device rd;
    const std::uint64_t hi = static_cast<std::uint64_t>(rd());
    const std::uint64_t lo = static_cast<std::uint64_t>(rd());
    return HexEncodeU64((hi << 32U) ^ lo ^ static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count()));
}

std::uint64_t CurrentProcessId() noexcept {
#ifdef _WIN32
    return static_cast<std::uint64_t>(::GetCurrentProcessId());
#else
    return static_cast<std::uint64_t>(::getpid());
#endif
}

struct InstanceEndpointInfo {
    std::uint64_t pid = 0;
    std::uint16_t port = 0;
    std::string token;
};

std::string FormatEndpointInfo(std::uint64_t pid, std::uint16_t port, std::string_view token) {
    std::string out;
    out += "pid=" + std::to_string(pid) + "\n";
    out += "port=" + std::to_string(port) + "\n";
    out += "token=" + std::string(token) + "\n";
    return out;
}

InstanceEndpointInfo ParseEndpointInfo(std::string_view text) {
    InstanceEndpointInfo info;
    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t end = text.find('\n', pos);
        if (end == std::string_view::npos) end = text.size();
        std::string_view line = text.substr(pos, end - pos);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        pos = end + 1;

        const std::size_t eq = line.find('=');
        if (eq == std::string_view::npos) continue;
        const std::string_view key = line.substr(0, eq);
        const std::string_view val = line.substr(eq + 1);
        if (key == "pid") {
            std::uint64_t v = 0;
            const auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), v);
            if (ec == std::errc{} && ptr == val.data() + val.size()) info.pid = v;
        } else if (key == "port") {
            std::uint32_t v = 0;
            const auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), v);
            if (ec == std::errc{} && ptr == val.data() + val.size() && v <= 65535U) {
                info.port = static_cast<std::uint16_t>(v);
            }
        } else if (key == "token") {
            info.token.assign(val);
        }
    }
    return info;
}

InstanceEndpointInfo ReadEndpointInfoFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return ParseEndpointInfo(content);
}

bool TryNotifyExistingInstance(const std::filesystem::path& lock_path) {
    InstanceEndpointInfo info;
    for (int attempt = 0; attempt < 5; ++attempt) {
        info = ReadEndpointInfoFile(lock_path);
        if (info.port != 0 && !info.token.empty()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (info.port == 0 || info.token.empty()) return false;

    asio::io_context io;
    asio::ip::tcp::socket sock(io);
    asio::steady_timer timer(io, std::chrono::milliseconds(400));
    bool activated = false;
    bool finished = false;

    timer.async_wait([&](const std::error_code& ec) {
        if (!ec && !finished) {
            std::error_code close_ec;
            sock.close(close_ec);
        }
    });

    const asio::ip::tcp::endpoint ep(asio::ip::make_address_v4("127.0.0.1"), info.port);
    const std::string request = "ACTIVATE " + info.token + "\n";
    auto reply_buf = std::make_shared<std::string>();

    sock.async_connect(ep, [&](const std::error_code& ec) {
        if (ec) {
            finished = true;
            timer.cancel();
            return;
        }
        asio::async_write(sock, asio::buffer(request), [&](const std::error_code& wec, std::size_t) {
            if (wec) {
                finished = true;
                timer.cancel();
                return;
            }
            asio::async_read_until(
                sock,
                asio::dynamic_buffer(*reply_buf, 64),
                '\n',
                [&](const std::error_code& rec, std::size_t) {
                    if (!rec && reply_buf->starts_with("OK")) {
                        activated = true;
                    }
                    finished = true;
                    timer.cancel();
                });
        });
    });

    io.run();
    return activated;
}

#ifdef _WIN32
std::wstring BuildWindowsMutexName(const std::filesystem::path& lock_path) {
    std::error_code ec;
    auto normalized = std::filesystem::weakly_canonical(lock_path, ec);
    if (ec || normalized.empty()) normalized = lock_path.lexically_normal();
    const std::u8string u8 = normalized.u8string();
    const std::string_view bytes(reinterpret_cast<const char*>(u8.data()), u8.size());
    const std::string hex = HexEncodeU64(Fnv1a64(bytes));
    std::wstring name = L"Local\\io.github.paniterm.paniterm.instance.";
    for (char ch : hex) name.push_back(static_cast<wchar_t>(ch));
    return name;
}
#endif

} // namespace

struct SingleInstanceGuard::Impl {
    std::filesystem::path lock_path;
    bool owning = false;
    bool activation_forwarded = false;
    std::string last_error;

#ifdef _WIN32
    HANDLE mutex_handle = nullptr;
#else
    int lock_fd = -1;
#endif

    std::string token;
    std::atomic<std::uint16_t> activation_port{0};
    std::mutex cb_mutex;
    std::function<void()> on_activate;

    std::unique_ptr<asio::io_context> io;
    std::unique_ptr<asio::ip::tcp::acceptor> acceptor;
    std::thread server_thread;

    ~Impl() { StopAndRelease(); }

    void DispatchActivate() {
        std::function<void()> local_cb;
        {
            std::lock_guard lock(cb_mutex);
            local_cb = on_activate;
        }
        if (local_cb) {
            local_cb();
            return;
        }

        std::function<void()> global_cb;
        {
            std::lock_guard lock(g_active_mutex);
            if (g_activation_handler) {
                global_cb = g_activation_handler;
            } else {
                g_pending_activation = true;
            }
        }
        if (global_cb) global_cb();
    }

    void StartAccept() {
        if (!acceptor || !acceptor->is_open()) return;
        auto sock = std::make_shared<asio::ip::tcp::socket>(*io);
        acceptor->async_accept(*sock, [this, sock](const std::error_code& ec) {
            if (ec) return;
            auto buf = std::make_shared<std::string>();
            auto timer = std::make_shared<asio::steady_timer>(*io, std::chrono::milliseconds(1000));
            timer->async_wait([sock](const std::error_code& tec) {
                if (!tec) {
                    std::error_code close_ec;
                    sock->close(close_ec);
                }
            });
            asio::async_read_until(
                *sock,
                asio::dynamic_buffer(*buf, 128),
                '\n',
                [this, sock, buf, timer](const std::error_code& rec, std::size_t n) {
                    if (!rec && n > 0) {
                        std::string_view line(buf->data(), n);
                        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
                            line.remove_suffix(1);
                        }
                        if (line == ("ACTIVATE " + token)) {
                            DispatchActivate();
                            auto ok = std::make_shared<std::string>("OK\n");
                            asio::async_write(
                                *sock,
                                asio::buffer(*ok),
                                [sock, ok, timer](const std::error_code&, std::size_t) {
                                    timer->cancel();
                                });
                            return;
                        }
                    }
                    timer->cancel();
                });
            StartAccept();
        });
    }

    void StartActivationServer() {
        try {
            io = std::make_unique<asio::io_context>();
            acceptor = std::make_unique<asio::ip::tcp::acceptor>(
                *io,
                asio::ip::tcp::endpoint(asio::ip::make_address_v4("127.0.0.1"), 0));
            const auto ep = acceptor->local_endpoint();
            activation_port.store(ep.port(), std::memory_order_release);
            token = GenerateNonceHex();
            StartAccept();
            server_thread = std::thread([this] {
                try {
                    (void)io->run();
                } catch (...) {
                }
            });
        } catch (...) {
            activation_port.store(0, std::memory_order_release);
            acceptor.reset();
            io.reset();
        }
    }

    void StopAndRelease() noexcept {
        if (io) {
            asio::post(*io, [this] {
                if (acceptor) {
                    std::error_code ec;
                    acceptor->close(ec);
                }
                io->stop();
            });
        }
        if (server_thread.joinable()) server_thread.join();
        acceptor.reset();
        io.reset();
        activation_port.store(0, std::memory_order_release);

#ifdef _WIN32
        if (mutex_handle != nullptr) {
            ::CloseHandle(mutex_handle);
            mutex_handle = nullptr;
        }
#else
        if (lock_fd >= 0) {
            (void)::flock(lock_fd, LOCK_UN);
            (void)::close(lock_fd);
            lock_fd = -1;
        }
#endif
        owning = false;
    }
};

bool IsDebugBuild() noexcept {
#if defined(NDEBUG)
    return false;
#else
    return true;
#endif
}

bool ShouldBypassSingleInstance(int argc, const char* const* argv) noexcept {
    if (argv != nullptr && argc > 1) {
        for (int i = 1; i < argc; ++i) {
            if (argv[i] == nullptr) continue;
            const std::string_view arg(argv[i]);
            if (arg == "--debug" || arg == "--allow-multiple") {
                return true;
            }
        }
    }
    if (IsTruthyFlag(ReadEnvString("PANITERM_ALLOW_MULTIPLE")) ||
        IsTruthyFlag(ReadEnvString("PANITERM_DEBUG"))) {
        return true;
    }
    if (IsTruthyFlag(ReadEnvString("PANITERM_SINGLE_INSTANCE"))) {
        return false;
    }
    return IsDebugBuild();
}

std::filesystem::path DefaultInstanceLockPath() {
#ifdef _WIN32
    if (const auto cfg = mcpplibs::os::dirs::config(); cfg.has_value() && !cfg->empty()) {
        return *cfg / "paniterm" / "instance.lock";
    }
    return mcpplibs::os::dirs::temp() / "paniterm-instance.lock";
#else
#if defined(__linux__)
    const std::string xdg_runtime = ReadEnvString("XDG_RUNTIME_DIR");
    if (!xdg_runtime.empty()) {
        std::error_code ec;
        const std::filesystem::path dir(xdg_runtime);
        if (std::filesystem::is_directory(dir, ec)) {
            return dir / "paniterm-instance.lock";
        }
    }
#endif
    const std::string uid_suffix = "-" + std::to_string(static_cast<unsigned long long>(::getuid()));
    if (const auto cfg = mcpplibs::os::dirs::config(); cfg.has_value() && !cfg->empty()) {
        return *cfg / "paniterm" / ("instance" + uid_suffix + ".lock");
    }
    return mcpplibs::os::dirs::temp() / ("paniterm" + uid_suffix + "-instance.lock");
#endif
}

SingleInstanceGuard::SingleInstanceGuard() noexcept = default;
SingleInstanceGuard::~SingleInstanceGuard() { Release(); }

SingleInstanceGuard::SingleInstanceGuard(SingleInstanceGuard&& other) noexcept
    : impl_(std::move(other.impl_)) {
    std::lock_guard lock(g_active_mutex);
    if (g_active_guard == &other) g_active_guard = this;
}

SingleInstanceGuard& SingleInstanceGuard::operator=(SingleInstanceGuard&& other) noexcept {
    if (this == &other) return *this;
    Release();
    impl_ = std::move(other.impl_);
    std::lock_guard lock(g_active_mutex);
    if (g_active_guard == &other) g_active_guard = this;
    return *this;
}

InstanceAcquireResult SingleInstanceGuard::TryAcquire(SingleInstanceOptions options) {
    Release();

    auto impl = std::make_unique<Impl>();
    impl->lock_path = options.lock_path.empty() ? DefaultInstanceLockPath() : std::move(options.lock_path);
    impl->on_activate = std::move(options.on_activate);

    std::error_code ec;
    if (!impl->lock_path.parent_path().empty()) {
        std::filesystem::create_directories(impl->lock_path.parent_path(), ec);
    }

#ifdef _WIN32
    const std::wstring mutex_name = BuildWindowsMutexName(impl->lock_path);
    HANDLE h = ::CreateMutexW(nullptr, FALSE, mutex_name.c_str());
    if (h == nullptr) {
        impl->last_error = "CreateMutexW failed with error " + std::to_string(::GetLastError());
        impl_ = std::move(impl);
        return InstanceAcquireResult::Error;
    }
    if (::GetLastError() == ERROR_ALREADY_EXISTS) {
        ::CloseHandle(h);
        if (options.enable_activation_server) {
            impl->activation_forwarded = TryNotifyExistingInstance(impl->lock_path);
        }
        impl_ = std::move(impl);
        return InstanceAcquireResult::AlreadyRunning;
    }
    impl->mutex_handle = h;
    impl->owning = true;
    if (options.enable_activation_server) {
        impl->StartActivationServer();
    }
    {
        std::ofstream out(impl->lock_path, std::ios::binary | std::ios::trunc);
        if (out) {
            const std::string info = FormatEndpointInfo(
                CurrentProcessId(),
                impl->activation_port.load(std::memory_order_acquire),
                impl->token);
            out.write(info.data(), static_cast<std::streamsize>(info.size()));
            out.flush();
        }
    }
#else
    const int fd = ::open(impl->lock_path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0) {
        impl->last_error = "open(" + impl->lock_path.string() + ") failed: " + std::strerror(errno);
        impl_ = std::move(impl);
        return InstanceAcquireResult::Error;
    }
    int rc = 0;
    do {
        rc = ::flock(fd, LOCK_EX | LOCK_NB);
    } while (rc < 0 && errno == EINTR);

    if (rc < 0) {
        const int err = errno;
        (void)::close(fd);
        if (err == EWOULDBLOCK || err == EAGAIN) {
            if (options.enable_activation_server) {
                impl->activation_forwarded = TryNotifyExistingInstance(impl->lock_path);
            }
            impl_ = std::move(impl);
            return InstanceAcquireResult::AlreadyRunning;
        }
        impl->last_error = "flock(" + impl->lock_path.string() + ") failed: " + std::strerror(err);
        impl_ = std::move(impl);
        return InstanceAcquireResult::Error;
    }

    impl->lock_fd = fd;
    impl->owning = true;
    if (options.enable_activation_server) {
        impl->StartActivationServer();
    }
    {
        const std::string info = FormatEndpointInfo(
            CurrentProcessId(),
            impl->activation_port.load(std::memory_order_acquire),
            impl->token);
        if (::ftruncate(fd, 0) == 0) {
            (void)::lseek(fd, 0, SEEK_SET);
            std::size_t written = 0;
            while (written < info.size()) {
                const ssize_t n = ::write(fd, info.data() + written, info.size() - written);
                if (n < 0) {
                    if (errno == EINTR) continue;
                    break;
                }
                written += static_cast<std::size_t>(n);
            }
        }
    }
#endif

    impl_ = std::move(impl);
    {
        std::lock_guard lock(g_active_mutex);
        g_active_guard = this;
    }
    return InstanceAcquireResult::Acquired;
}

void SingleInstanceGuard::SetActivationCallback(std::function<void()> on_activate) {
    if (!impl_) return;
    std::lock_guard lock(impl_->cb_mutex);
    impl_->on_activate = std::move(on_activate);
}

void SingleInstanceGuard::Release() noexcept {
    {
        std::lock_guard lock(g_active_mutex);
        if (g_active_guard == this) {
            g_active_guard = nullptr;
            g_activation_handler = {};
            g_pending_activation = false;
        }
    }
    if (impl_) {
        impl_->StopAndRelease();
        impl_.reset();
    }
}

bool SingleInstanceGuard::IsOwning() const noexcept {
    return impl_ && impl_->owning;
}

bool SingleInstanceGuard::LastActivationForwarded() const noexcept {
    return impl_ && impl_->activation_forwarded;
}

std::uint16_t SingleInstanceGuard::ActivationPort() const noexcept {
    return impl_ ? impl_->activation_port.load(std::memory_order_acquire) : 0;
}

std::string SingleInstanceGuard::LastError() const {
    return impl_ ? impl_->last_error : std::string{};
}

void SetSingleInstanceActivationHandler(std::function<void()> handler) {
    std::function<void()> pending_cb;
    {
        std::lock_guard lock(g_active_mutex);
        g_activation_handler = std::move(handler);
        if (g_pending_activation && g_activation_handler) {
            g_pending_activation = false;
            pending_cb = g_activation_handler;
        }
    }
    if (pending_cb) pending_cb();
}

void ClearSingleInstanceActivationHandler() noexcept {
    std::lock_guard lock(g_active_mutex);
    g_activation_handler = {};
    g_pending_activation = false;
}

bool PrepareGuiSingleInstance(
    int argc,
    const char* const* argv,
    SingleInstanceGuard& guard) {
    if (ShouldBypassSingleInstance(argc, argv)) {
        return true;
    }
    const auto status = guard.TryAcquire();
    if (status == InstanceAcquireResult::AlreadyRunning) {
        if (guard.LastActivationForwarded()) {
            paniterm::log::LogInfo("instance", "Forwarded activation to existing Paniterm instance");
        } else {
            paniterm::log::LogWarn(
                "instance", "Existing Paniterm instance detected, but activation notification failed");
        }
        std::cerr << "Paniterm is already running." << '\n';
        return false;
    }
    if (status == InstanceAcquireResult::Error) {
        paniterm::log::LogWarn("instance", "Single-instance lock unavailable: " + guard.LastError());
        std::cerr << "Warning: single-instance lock unavailable ("
                  << guard.LastError() << "); continuing anyway." << '\n';
    }
    return true;
}

} // namespace paniterm::session
