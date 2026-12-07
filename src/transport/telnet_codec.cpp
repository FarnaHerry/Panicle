module paniterm.transport;

import std;
import huxerui.terminal;

namespace paniterm::transport {

namespace ht = huxerui::terminal;

namespace {

constexpr std::byte kIac{255};
constexpr std::byte kDont{254};
constexpr std::byte kDo{253};
constexpr std::byte kWont{252};
constexpr std::byte kWill{251};
constexpr std::byte kSb{250};
constexpr std::byte kSe{240};
constexpr std::byte kOptEcho{1};
constexpr std::byte kOptSga{3};
constexpr std::byte kOptTtype{24};
constexpr std::byte kOptNaws{31};

void AppendIacCmd(std::vector<std::byte>& out, std::byte cmd, std::byte opt) {
    out.push_back(kIac);
    out.push_back(cmd);
    out.push_back(opt);
}

} // namespace

TelnetCodec::TelnetCodec(ht::TerminalSize initial_size) : size_(initial_size) {}

std::vector<std::byte> TelnetCodec::ProcessInbound(
    std::span<const std::byte> data,
    std::vector<std::byte>& reply_out) {
    std::vector<std::byte> out;
    out.reserve(data.size());

    for (const std::byte b : data) {
        switch (state_) {
            case State::Data:
                if (b == kIac) {
                    state_ = State::Iac;
                } else {
                    out.push_back(b);
                }
                break;
            case State::Iac:
                if (b == kIac) {
                    out.push_back(kIac);
                    state_ = State::Data;
                } else if (b == kWill || b == kWont || b == kDo || b == kDont) {
                    cmd_ = b;
                    state_ = State::Command;
                } else if (b == kSb) {
                    sb_buf_.clear();
                    state_ = State::Subneg;
                } else {
                    state_ = State::Data;
                }
                break;
            case State::Command: {
                const auto opt = static_cast<std::size_t>(b);
                if (cmd_ == kDo) {
                    if (b == kOptSga || b == kOptTtype) {
                        local_refused_[opt] = false;
                        if (!local_enabled_[opt]) {
                            local_enabled_[opt] = true;
                            AppendIacCmd(reply_out, kWill, b);
                        }
                    } else if (b == kOptNaws) {
                        local_refused_[opt] = false;
                        if (!local_enabled_[opt]) {
                            local_enabled_[opt] = true;
                            AppendIacCmd(reply_out, kWill, kOptNaws);
                            naws_enabled_ = true;
                            const auto naws = EncodeResize(size_);
                            reply_out.insert(reply_out.end(), naws.begin(), naws.end());
                        }
                    } else if (!local_refused_[opt]) {
                        local_refused_[opt] = true;
                        AppendIacCmd(reply_out, kWont, b);
                    }
                } else if (cmd_ == kDont) {
                    local_refused_[opt] = false;
                    if (local_enabled_[opt]) {
                        local_enabled_[opt] = false;
                        if (b == kOptNaws) naws_enabled_ = false;
                        AppendIacCmd(reply_out, kWont, b);
                    } else if (b == kOptNaws) {
                        naws_enabled_ = false;
                    }
                } else if (cmd_ == kWill) {
                    if (b == kOptEcho) {
                        remote_refused_[opt] = false;
                        server_echo_ = true;
                        if (!remote_enabled_[opt]) {
                            remote_enabled_[opt] = true;
                            AppendIacCmd(reply_out, kDo, kOptEcho);
                        }
                    } else if (b == kOptSga) {
                        remote_refused_[opt] = false;
                        if (!remote_enabled_[opt]) {
                            remote_enabled_[opt] = true;
                            AppendIacCmd(reply_out, kDo, kOptSga);
                        }
                    } else if (!remote_refused_[opt]) {
                        remote_refused_[opt] = true;
                        AppendIacCmd(reply_out, kDont, b);
                    }
                } else if (cmd_ == kWont) {
                    remote_refused_[opt] = false;
                    if (remote_enabled_[opt]) {
                        remote_enabled_[opt] = false;
                        if (b == kOptEcho) server_echo_ = false;
                        AppendIacCmd(reply_out, kDont, b);
                    } else if (b == kOptEcho) {
                        server_echo_ = false;
                    }
                }
                state_ = State::Data;
                break;
            }
            case State::Subneg:
                if (b == kIac) {
                    state_ = State::SubnegIac;
                } else if (sb_buf_.size() < 256) {
                    sb_buf_.push_back(b);
                }
                break;
            case State::SubnegIac:
                if (b == kIac) {
                    if (sb_buf_.size() < 256) sb_buf_.push_back(kIac);
                    state_ = State::Subneg;
                } else if (b == kSe) {
                    if (sb_buf_.size() >= 2 && sb_buf_[0] == kOptTtype && sb_buf_[1] == std::byte{1}) {
                        static constexpr std::string_view kTerm = "xterm-256color";
                        reply_out.push_back(kIac);
                        reply_out.push_back(kSb);
                        reply_out.push_back(kOptTtype);
                        reply_out.push_back(std::byte{0});
                        for (char ch : kTerm) reply_out.push_back(static_cast<std::byte>(ch));
                        reply_out.push_back(kIac);
                        reply_out.push_back(kSe);
                    }
                    sb_buf_.clear();
                    state_ = State::Data;
                } else {
                    sb_buf_.clear();
                    state_ = State::Data;
                }
                break;
        }
    }
    return out;
}

std::vector<std::byte> TelnetCodec::EncodeOutbound(std::span<const std::byte> data) const {
    std::vector<std::byte> out;
    out.reserve(data.size() + 8);
    for (const std::byte b : data) {
        out.push_back(b);
        if (b == kIac) out.push_back(kIac);
    }
    return out;
}

std::vector<std::byte> TelnetCodec::EncodeResize(ht::TerminalSize size) {
    size_ = size;
    if (!naws_enabled_) return {};
    const std::uint16_t w = static_cast<std::uint16_t>(std::clamp(size.columns, 1, 65535));
    const std::uint16_t h = static_cast<std::uint16_t>(std::clamp(size.rows, 1, 65535));
    std::vector<std::byte> out;
    out.reserve(9);
    out.push_back(kIac);
    out.push_back(kSb);
    out.push_back(kOptNaws);
    auto push_escaped = [&](std::uint8_t byte) {
        const std::byte b{byte};
        out.push_back(b);
        if (b == kIac) out.push_back(kIac);
    };
    push_escaped(static_cast<std::uint8_t>((w >> 8U) & 0xFFU));
    push_escaped(static_cast<std::uint8_t>(w & 0xFFU));
    push_escaped(static_cast<std::uint8_t>((h >> 8U) & 0xFFU));
    push_escaped(static_cast<std::uint8_t>(h & 0xFFU));
    out.push_back(kIac);
    out.push_back(kSe);
    return out;
}

} // namespace paniterm::transport
