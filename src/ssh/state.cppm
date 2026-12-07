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

export struct QueuedSftpTask {
    std::function<bool()> run;
    std::function<void(huxerui::terminal::TerminalError)> fail;
};

export struct QueuedTunnelOpenTask {
    std::function<bool()> run;
    std::function<void()> cancel;
};

export using WorkGuard = decltype(asio::make_work_guard(std::declval<asio::io_context&>()));

export struct PendingRead {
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

export struct SshConnectionState : public std::enable_shared_from_this<SshConnectionState> {
    asio::io_context io;
    std::optional<WorkGuard> work;
    asio::ip::tcp::socket sock;
    asio::steady_timer connect_timer;
    OpaqueSession* session = nullptr;
    OpaqueChannel* channel = nullptr;
    OpaqueSftp* sftp = nullptr;
    std::thread worker;

    std::mutex worker_mutex;
    std::condition_variable worker_cv;
    bool worker_exited = false;

    std::atomic<bool> cancelled{false};
    std::atomic<bool> session_closed_atomic{false};
    bool terminal_closed = false;
    bool sftp_closed = false;
    bool session_closed = false;
    bool wait_read_armed = false;
    bool wait_write_armed = false;

    std::optional<PendingRead> pending_read;
    std::deque<PendingWrite> pending_writes;
    std::optional<PendingResize> pending_resize;
    std::optional<huxerui::CallbackCompletion<huxerui::terminal::TerminalResult<void>>> pending_terminal_close;
    std::optional<huxerui::CallbackCompletion<huxerui::terminal::TerminalResult<void>>> pending_sftp_close;
    std::deque<QueuedSftpTask> sftp_tasks;
    std::deque<QueuedTunnelOpenTask> tunnel_open_tasks;
    std::vector<std::shared_ptr<ActiveTunnelChannel>> forward_channels;
    std::size_t active_tunnel_listeners = 0;
    std::function<void()> on_tunnels_shutdown;
    std::vector<std::shared_ptr<JumpTunnel>> jump_tunnels;

    SshConnectionState();
    ~SshConnectionState();

    void StartWorker();
    void ShutdownSync();
    void FreeChannel();
    void FreeSftp();
    void FreeSessionAndSocket();
    void SettlePendingTerminalAsClosed(std::string_view reason);
    void FailQueuedSftpTasks(const huxerui::terminal::TerminalError& err);
    void CancelQueuedTunnelTasks();
    void BeginTerminalCloseOnWorker();
    void BeginSftpCloseOnWorker();
    void MaybeCloseSessionIfIdle();
    void FailAll(huxerui::terminal::TerminalErrorCode code, std::string message);
    void ArmSocketWaits(int extra_block_dirs = 0);
    void Pump();
};

export void EnsureLibssh2Init();
export std::string LastSessionError(OpaqueSession* session);
export asio::awaitable<asio::error_code> WaitSessionIo(asio::ip::tcp::socket& sock, OpaqueSession* session);
export std::unique_ptr<huxerui::terminal::TerminalBackend> MakeLibssh2TerminalBackend(std::shared_ptr<SshConnectionState> state);
export std::shared_ptr<SftpClient> MakeLibssh2SftpClient(std::shared_ptr<SshConnectionState> state);
export std::shared_ptr<SshTunnelManager> MakeLibssh2TunnelManager(std::shared_ptr<SshConnectionState> state);
export asio::awaitable<std::string> OpenJumpTunnelChannel(
    std::shared_ptr<SshConnectionState> state,
    std::string next_host,
    std::uint16_t next_port);

} // namespace paniterm::ssh::detail
