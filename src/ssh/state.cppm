export module paniterm.ssh.state;

import std;
import asio;
import huxerui;
import huxerui.terminal;
import paniterm.ssh;

namespace paniterm::ssh::detail {

export struct OpaqueSession;
export struct OpaqueChannel;
export struct OpaqueSftp;

export struct JumpTunnel {
    virtual ~JumpTunnel() = default;
    virtual void CloseSync() = 0;
};

export struct ActiveTunnelChannel {
    virtual ~ActiveTunnelChannel() = default;
    virtual int Pump() = 0;
    virtual void CloseSync() = 0;
    virtual bool WantsSessionRead() const noexcept = 0;
    virtual bool IsClosed() const noexcept = 0;
};

export struct ActiveExecChannel {
    virtual ~ActiveExecChannel() = default;
    virtual int Pump() = 0;
    virtual void CloseSync(const huxerui::terminal::TerminalError& err) = 0;
    virtual bool WantsSessionRead() const noexcept = 0;
    virtual bool IsClosed() const noexcept = 0;
};

export struct QueuedSftpTask {
    std::function<bool()> run;
    std::function<void(huxerui::terminal::TerminalError)> fail;
};

export struct QueuedTunnelOpenTask {
    std::function<bool()> run;
    std::function<void()> cancel;
};

export struct QueuedSessionOpenTask {
    std::function<bool()> run;
    std::function<void(huxerui::terminal::TerminalError)> fail;
};

export using WorkGuard = decltype(asio::make_work_guard(std::declval<asio::io_context&>()));

export struct PendingRead {
    std::uint64_t id = 0;
    std::size_t max_bytes = 0;
    huxerui::CallbackCompletion<huxerui::terminal::TerminalResult<huxerui::terminal::TerminalRead>> done;
};

export struct PendingWrite {
    huxerui::Bytes bytes;
    std::size_t offset = 0;
    huxerui::CallbackCompletion<huxerui::terminal::TerminalResult<void>> done;
};

export struct PendingResize {
    huxerui::terminal::TerminalSize size;
    huxerui::CallbackCompletion<huxerui::terminal::TerminalResult<void>> done;
};

export struct TerminalChannelSlot {
    std::uint64_t id = 0;
    OpaqueChannel* channel = nullptr;
    bool closed = false;
    std::optional<PendingRead> pending_read;
    std::deque<PendingWrite> pending_writes;
    std::optional<PendingResize> pending_resize;
};

export enum class OpenChannelOwner {
    None,
    SftpInit,
    Tunnel,
    Session,
};

export struct SshConnectionState : public std::enable_shared_from_this<SshConnectionState> {
    asio::io_context io;
    std::optional<WorkGuard> work;
    asio::ip::tcp::socket sock;
    asio::steady_timer connect_timer;
    OpaqueSession* session = nullptr;
    // 握手建连后暂存的首个交互式终端通道，由首个 Libssh2Backend 领养进 terminal_channels
    OpaqueChannel* channel = nullptr;
    OpaqueSftp* sftp = nullptr;
    std::thread worker;

    std::mutex worker_mutex;
    std::condition_variable worker_cv;
    bool worker_exited = false;
    bool accepting_posts = true;

    std::atomic<bool> cancelled{false};
    std::atomic<bool> session_closed{false};
    bool terminal_closed = false;
    bool sftp_closed = false;
    bool controller_closed = false;
    bool wait_read_armed = false;
    bool wait_write_armed = false;
    // libssh2 共享 session->open_state，仅允许单个建通道任务持有该状态机直到非 EAGAIN 完成
    OpenChannelOwner open_channel_owner = OpenChannelOwner::None;
    std::uint64_t next_read_id = 1;
    std::uint64_t next_channel_slot_id = 1;

    std::vector<std::shared_ptr<TerminalChannelSlot>> terminal_channels;
    std::deque<QueuedSftpTask> sftp_tasks;
    std::deque<QueuedTunnelOpenTask> tunnel_open_tasks;
    std::deque<QueuedSessionOpenTask> session_open_tasks;
    std::vector<std::shared_ptr<ActiveTunnelChannel>> forward_channels;
    std::vector<std::shared_ptr<ActiveExecChannel>> exec_channels;
    std::size_t active_tunnel_listeners = 0;
    std::function<void(bool)> on_tunnels_shutdown;
    std::vector<std::shared_ptr<JumpTunnel>> jump_tunnels;

    SshConnectionState();
    ~SshConnectionState();

    void StartWorker();

    template <class Fn>
    bool PostToWorker(Fn&& fn) {
        std::lock_guard lock(worker_mutex);
        if (!accepting_posts || worker_exited || io.stopped()) {
            return false;
        }
        asio::post(io, std::forward<Fn>(fn));
        return true;
    }

    template <class Fn>
    void PostToWorkerOrRunStopped(Fn&& fn) {
        {
            std::lock_guard lock(worker_mutex);
            if (accepting_posts && !worker_exited && !io.stopped()) {
                asio::post(io, [task = std::forward<Fn>(fn)]() mutable { task(true); });
                return;
            }
        }
        fn(false);
    }

    void ShutdownSync();
    void CloseAllResourcesOnWorker(const huxerui::terminal::TerminalError& err);
    void FreeChannel();
    void FreeChannelHandle(OpaqueChannel*& handle);
    void FreeSftp();
    void FreeSessionAndSocket();
    void SettlePendingSlot(TerminalChannelSlot& slot, const huxerui::terminal::TerminalError& err);
    void SettleAllTerminalSlots(const huxerui::terminal::TerminalError& err);
    void FailQueuedSftpTasks(const huxerui::terminal::TerminalError& err);
    void FailQueuedSessionOpenTasks(const huxerui::terminal::TerminalError& err);
    void CancelQueuedTunnelTasks();
    void CloseTerminalSlotOnWorker(const std::shared_ptr<TerminalChannelSlot>& slot);
    void BeginSftpCloseOnWorker();
    void BeginControllerCloseOnWorker();
    void MaybeCloseSessionIfIdle();
    void FailAll(huxerui::terminal::TerminalErrorCode code, std::string message);
    void ArmSocketWaits(int extra_block_dirs = 0);
    void Pump();
};

export void EnsureLibssh2Init();
export std::string LastSessionError(OpaqueSession* session);
export asio::awaitable<asio::error_code> WaitSessionIo(asio::ip::tcp::socket& sock, OpaqueSession* session);
export std::unique_ptr<huxerui::terminal::TerminalBackend> MakeLibssh2TerminalBackend(std::shared_ptr<SshConnectionState> state);
export std::unique_ptr<huxerui::terminal::TerminalBackend> MakeLibssh2TerminalBackendForSlot(
    std::shared_ptr<SshConnectionState> state,
    std::shared_ptr<TerminalChannelSlot> slot);
export std::shared_ptr<SftpClient> MakeLibssh2SftpClient(std::shared_ptr<SshConnectionState> state);
export std::shared_ptr<SshTunnelManager> MakeLibssh2TunnelManager(std::shared_ptr<SshConnectionState> state);
export std::shared_ptr<SshSessionController> MakeLibssh2SessionController(std::shared_ptr<SshConnectionState> state);
export asio::awaitable<std::string> OpenJumpTunnelChannel(
    std::shared_ptr<SshConnectionState> state,
    std::string next_host,
    std::uint16_t next_port);

} // namespace paniterm::ssh::detail
