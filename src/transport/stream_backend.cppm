export module paniterm.transport.detail;

import std;
import huxerui;
import huxerui.terminal;

namespace paniterm::transport::detail {

namespace ht = huxerui::terminal;

export struct StreamLineOptions {
    bool local_echo = false;
    bool crlf = false;
};

export std::error_code StreamEofError() noexcept;

export class ByteStreamAdapter {
public:
    virtual ~ByteStreamAdapter() = default;

    virtual void PostTask(std::function<void()> task) = 0;

    virtual void AsyncReadSome(
        std::span<std::byte> buffer,
        std::function<void(std::error_code, std::size_t)> on_done) = 0;

    virtual void AsyncWrite(
        std::span<const std::byte> data,
        std::function<void(std::error_code, std::size_t)> on_done) = 0;

    virtual std::vector<std::byte> TransformInbound(std::span<const std::byte> data) {
        return {data.begin(), data.end()};
    }

    virtual std::vector<std::byte> TransformOutbound(std::span<const std::byte> data) {
        return {data.begin(), data.end()};
    }

    virtual bool ShouldLocalEcho(bool configured_local_echo) const noexcept {
        return configured_local_echo;
    }

    virtual void OnResize(ht::TerminalSize) {}

    virtual void CloseSync() = 0;
};

export std::vector<std::byte> ApplyCrlfOutbound(std::span<const std::byte> data, bool crlf);
export std::vector<std::byte> BuildLocalEchoBytes(std::span<const std::byte> raw_tx);

export std::unique_ptr<ht::TerminalBackend> CreateStreamTerminalBackend(
    std::unique_ptr<ByteStreamAdapter> adapter,
    StreamLineOptions options = {});

} // namespace paniterm::transport::detail
