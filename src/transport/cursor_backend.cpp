module paniterm.transport;

import std;
import huxerui;
import huxerui.terminal;
import paniterm.settings;

namespace paniterm::transport {

namespace ht = huxerui::terminal;
namespace ps = paniterm::session;

namespace {

constexpr std::string_view kResetSeqWithZero = "\x1b[0 q";
constexpr std::string_view kResetSeqBare = "\x1b[ q";

bool IsStrictResetPrefix(std::string_view rem) noexcept {
    if (rem.empty()) return false;
    const bool p0 = rem.size() < kResetSeqWithZero.size() && kResetSeqWithZero.starts_with(rem);
    const bool p1 = rem.size() < kResetSeqBare.size() && kResetSeqBare.starts_with(rem);
    return p0 || p1;
}

huxerui::Bytes ToBytes(std::string_view text) {
    huxerui::Bytes out(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        out[i] = static_cast<std::byte>(static_cast<unsigned char>(text[i]));
    }
    return out;
}

struct CursorObserver {
    virtual ~CursorObserver() = default;
    virtual void OnCursorStyleChanged(ps::TerminalCursorStyle style, std::uint64_t generation) = 0;
};

struct CursorModeHub {
    std::mutex mutex;
    ps::TerminalCursorStyle style = ps::TerminalCursorStyle::Bar;
    std::uint64_t generation = 1;
    std::vector<std::weak_ptr<CursorObserver>> observers;
};

CursorModeHub& GlobalCursorHub() {
    static CursorModeHub hub;
    return hub;
}

std::pair<ps::TerminalCursorStyle, std::uint64_t> RegisterCursorObserver(
    const std::shared_ptr<CursorObserver>& observer) {
    auto& hub = GlobalCursorHub();
    std::lock_guard lock(hub.mutex);
    std::erase_if(hub.observers, [](const std::weak_ptr<CursorObserver>& w) { return w.expired(); });
    hub.observers.push_back(observer);
    return {hub.style, hub.generation};
}

// 包装底层 TerminalBackend：首帧注入全局光标模式并在设置变更时实时推送 DECSCUSR 序列
class CursorModeBackend final : public ht::TerminalBackend {
public:
    CursorModeBackend(
        std::unique_ptr<ht::TerminalBackend> inner,
        huxerui::TaskScope tasks)
        : state_(std::make_shared<BridgeState>(std::move(inner), std::move(tasks))) {
        const auto [style, gen] = RegisterCursorObserver(state_);
        std::lock_guard lock(state_->mutex);
        state_->latest_style = style;
        state_->latest_gen = gen;
    }

    ~CursorModeBackend() override {
        if (state_) {
            state_->MarkClosed();
        }
    }

    huxerui::Task<ht::TerminalResult<ht::TerminalRead>> ReadAsync(std::size_t maximum_bytes) override {
        auto state = state_;
        co_return co_await huxerui::AwaitCallback<ht::TerminalResult<ht::TerminalRead>>(
            [state, maximum_bytes](huxerui::CallbackCompletion<ht::TerminalResult<ht::TerminalRead>> done) mutable
                -> std::function<void()> {
                const std::size_t cap = std::max<std::size_t>(1, maximum_bytes);
                std::optional<ht::TerminalResult<ht::TerminalRead>> immediate;
                bool start_inner = false;
                std::size_t inner_cap = cap;
                {
                    std::lock_guard lock(state->mutex);
                    if (state->waiting_done.has_value()) {
                        auto prev = std::move(*state->waiting_done);
                        state->waiting_done.reset();
                        prev.Complete(ht::TerminalResult<ht::TerminalRead>::Failure({
                            .code = ht::TerminalErrorCode::Closed,
                            .message = "Superseded by newer read request",
                        }));
                    }
                    state->waiting_max_bytes = cap;
                    immediate = state->PopReadyResultLocked(cap);
                    if (!immediate.has_value()) {
                        state->waiting_done.emplace(std::move(done));
                        if (!state->inner_read_in_flight && !state->closed && !state->terminal_end.has_value()) {
                            state->inner_read_in_flight = true;
                            start_inner = true;
                            // 预留 16 字节余量避免 `\x1b[ q` 重写为 5 字节时超出上限
                            inner_cap = cap > 32 ? (cap - 16) : cap;
                        }
                    }
                }

                if (immediate.has_value()) {
                    done.Complete(std::move(*immediate));
                    return std::function<void()>{};
                }

                if (start_inner) {
                    state->StartInnerRead(inner_cap);
                }

                std::weak_ptr<BridgeState> weak = state;
                return [weak] {
                    if (const auto s = weak.lock()) {
                        std::lock_guard lock(s->mutex);
                        s->waiting_done.reset();
                    }
                };
            });
    }

    huxerui::Task<ht::TerminalResult<void>> WriteAsync(huxerui::Bytes bytes) override {
        auto inner = state_->inner;
        if (!inner) {
            co_return ht::TerminalResult<void>::Failure({
                .code = ht::TerminalErrorCode::Closed,
                .message = "Terminal backend is closed",
            });
        }
        co_return co_await inner->WriteAsync(std::move(bytes));
    }

    huxerui::Task<ht::TerminalResult<void>> ResizeAsync(ht::TerminalSize size) override {
        auto inner = state_->inner;
        if (!inner) {
            co_return ht::TerminalResult<void>::Failure({
                .code = ht::TerminalErrorCode::Closed,
                .message = "Terminal backend is closed",
            });
        }
        co_return co_await inner->ResizeAsync(size);
    }

    huxerui::Task<ht::TerminalResult<void>> CloseAsync() override {
        state_->MarkClosed();
        auto inner = state_->inner;
        if (!inner) co_return ht::TerminalResult<void>::Success();
        co_return co_await inner->CloseAsync();
    }

private:
    struct BridgeState final : public CursorObserver, public std::enable_shared_from_this<BridgeState> {
        BridgeState(std::unique_ptr<ht::TerminalBackend> inner_backend, huxerui::TaskScope task_scope)
            : inner(std::move(inner_backend)), tasks(std::move(task_scope)) {}

        std::shared_ptr<ht::TerminalBackend> inner;
        huxerui::TaskScope tasks;
        std::mutex mutex;
        ps::TerminalCursorStyle latest_style = ps::TerminalCursorStyle::Bar;
        std::uint64_t latest_gen = 1;
        std::uint64_t applied_gen = 0;
        bool closed = false;
        bool inner_read_in_flight = false;
        std::optional<huxerui::TaskHandle> inner_read_handle;
        std::string pending_tail;
        std::deque<std::byte> pending_output;
        std::optional<ht::TerminalResult<ht::TerminalRead>> terminal_end;
        std::optional<huxerui::CallbackCompletion<ht::TerminalResult<ht::TerminalRead>>> waiting_done;
        std::size_t waiting_max_bytes = 0;

        std::optional<ht::TerminalResult<ht::TerminalRead>> PopReadyResultLocked(std::size_t max_bytes) {
            if (closed) {
                return ht::TerminalResult<ht::TerminalRead>::Failure({
                    .code = ht::TerminalErrorCode::Closed,
                    .message = "Terminal backend is closed",
                });
            }
            if (applied_gen != latest_gen) {
                const std::string_view seq = ps::TerminalCursorEscapeSequence(latest_style);
                if (max_bytes >= seq.size()) {
                    applied_gen = latest_gen;
                    return ht::TerminalResult<ht::TerminalRead>::Success(ToBytes(seq));
                }
            }
            if (!pending_output.empty()) {
                const std::size_t take = std::min(max_bytes, pending_output.size());
                huxerui::Bytes out(take);
                for (std::size_t i = 0; i < take; ++i) {
                    out[i] = pending_output.front();
                    pending_output.pop_front();
                }
                return ht::TerminalResult<ht::TerminalRead>::Success(std::move(out));
            }
            if (terminal_end.has_value()) {
                auto end_res = std::move(*terminal_end);
                terminal_end.reset();
                return end_res;
            }
            return std::nullopt;
        }

        void DeliverIfReady() {
            std::optional<huxerui::CallbackCompletion<ht::TerminalResult<ht::TerminalRead>>> cb;
            std::optional<ht::TerminalResult<ht::TerminalRead>> payload;
            {
                std::lock_guard lock(mutex);
                if (!waiting_done.has_value()) return;
                payload = PopReadyResultLocked(waiting_max_bytes);
                if (!payload.has_value()) return;
                cb = std::move(waiting_done);
                waiting_done.reset();
            }
            if (cb.has_value() && payload.has_value()) {
                cb->Complete(std::move(*payload));
            }
        }

        void OnCursorStyleChanged(ps::TerminalCursorStyle style, std::uint64_t generation) override {
            {
                std::lock_guard lock(mutex);
                latest_style = style;
                latest_gen = generation;
            }
            DeliverIfReady();
        }

        void StartInnerRead(std::size_t read_cap) {
            auto self = shared_from_this();
            auto backend = inner;
            if (!backend) {
                {
                    std::lock_guard lock(mutex);
                    inner_read_in_flight = false;
                    terminal_end = ht::TerminalResult<ht::TerminalRead>::Failure({
                        .code = ht::TerminalErrorCode::Closed,
                        .message = "Terminal backend is closed",
                    });
                }
                DeliverIfReady();
                return;
            }
            try {
                auto handle = tasks.Launch([self, backend, read_cap]() -> huxerui::Task<void> {
                    auto res = co_await backend->ReadAsync(read_cap);
                    {
                        std::lock_guard lock(self->mutex);
                        self->inner_read_in_flight = false;
                        self->inner_read_handle.reset();
                        if (res.Succeeded()) {
                            if (const auto* bytes = std::get_if<huxerui::Bytes>(&res.Value())) {
                                const std::string_view raw_sv(
                                    reinterpret_cast<const char*>(bytes->data()),
                                    bytes->size());
                                const std::string rewritten =
                                    RewriteDefaultCursorReset(raw_sv, self->latest_style, self->pending_tail);
                                for (const char ch : rewritten) {
                                    self->pending_output.push_back(
                                        static_cast<std::byte>(static_cast<unsigned char>(ch)));
                                }
                            } else {
                                // 对端退出前先冲刷残留尾部字节，避免丢失末尾数据
                                for (const char ch : self->pending_tail) {
                                    self->pending_output.push_back(
                                        static_cast<std::byte>(static_cast<unsigned char>(ch)));
                                }
                                self->pending_tail.clear();
                                self->terminal_end.emplace(std::move(res));
                            }
                        } else {
                            self->pending_tail.clear();
                            self->terminal_end.emplace(std::move(res));
                        }
                    }
                    self->DeliverIfReady();
                });
                std::lock_guard lock(mutex);
                if (inner_read_in_flight && !closed) {
                    inner_read_handle.emplace(std::move(handle));
                } else {
                    handle.Cancel();
                }
            } catch (...) {
                {
                    std::lock_guard lock(mutex);
                    inner_read_in_flight = false;
                    closed = true;
                }
                DeliverIfReady();
            }
        }

        void MarkClosed() {
            std::optional<huxerui::TaskHandle> cancel_inner;
            std::optional<huxerui::CallbackCompletion<ht::TerminalResult<ht::TerminalRead>>> pending_cb;
            {
                std::lock_guard lock(mutex);
                closed = true;
                inner_read_in_flight = false;
                if (inner_read_handle.has_value()) {
                    cancel_inner = std::move(inner_read_handle);
                    inner_read_handle.reset();
                }
                if (waiting_done.has_value()) {
                    pending_cb = std::move(waiting_done);
                    waiting_done.reset();
                }
            }
            if (cancel_inner.has_value()) cancel_inner->Cancel();
            if (pending_cb.has_value()) {
                pending_cb->Complete(ht::TerminalResult<ht::TerminalRead>::Failure({
                    .code = ht::TerminalErrorCode::Closed,
                    .message = "Terminal backend is closed",
                }));
            }
        }
    };

    std::shared_ptr<BridgeState> state_;
};

} // namespace

void SetGlobalTerminalCursorStyle(ps::TerminalCursorStyle style) {
    std::vector<std::shared_ptr<CursorObserver>> live;
    std::uint64_t next_gen = 0;
    {
        auto& hub = GlobalCursorHub();
        std::lock_guard lock(hub.mutex);
        hub.style = style;
        ++hub.generation;
        next_gen = hub.generation;
        std::erase_if(hub.observers, [](const std::weak_ptr<CursorObserver>& w) { return w.expired(); });
        live.reserve(hub.observers.size());
        for (const auto& weak : hub.observers) {
            if (auto locked = weak.lock()) live.push_back(std::move(locked));
        }
    }
    for (const auto& obs : live) {
        obs->OnCursorStyleChanged(style, next_gen);
    }
}

ps::TerminalCursorStyle GetGlobalTerminalCursorStyle() noexcept {
    auto& hub = GlobalCursorHub();
    std::lock_guard lock(hub.mutex);
    return hub.style;
}

// 将远端程序退出全屏时发出的默认光标重置序列（\x1b[0 q / \x1b[ q）改写为用户配置的光标模式，保留显式 1..6 形态切换
std::string RewriteDefaultCursorReset(
    std::string_view chunk,
    ps::TerminalCursorStyle default_style,
    std::string& pending_tail) {
    if (pending_tail.empty() && chunk.find('\x1b') == std::string_view::npos) {
        return std::string(chunk);
    }

    std::string combined;
    combined.reserve(pending_tail.size() + chunk.size());
    combined.append(pending_tail);
    combined.append(chunk);
    pending_tail.clear();

    const std::string_view replacement = ps::TerminalCursorEscapeSequence(default_style);
    std::string out;
    out.reserve(combined.size());

    std::size_t i = 0;
    while (i < combined.size()) {
        if (combined[i] != '\x1b') {
            out.push_back(combined[i]);
            ++i;
            continue;
        }
        const std::string_view rem(combined.data() + i, combined.size() - i);
        if (rem.starts_with(kResetSeqWithZero)) {
            out.append(replacement);
            i += kResetSeqWithZero.size();
        } else if (rem.starts_with(kResetSeqBare)) {
            out.append(replacement);
            i += kResetSeqBare.size();
        } else if (IsStrictResetPrefix(rem)) {
            pending_tail.assign(rem);
            break;
        } else {
            out.push_back('\x1b');
            ++i;
        }
    }
    return out;
}

std::unique_ptr<ht::TerminalBackend> WrapTerminalBackendWithCursorMode(
    std::unique_ptr<ht::TerminalBackend> inner,
    huxerui::TaskScope tasks) {
    if (!inner) return nullptr;
    return std::make_unique<CursorModeBackend>(std::move(inner), std::move(tasks));
}

} // namespace paniterm::transport
