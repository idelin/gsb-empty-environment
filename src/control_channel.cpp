#include "lmp/control_channel.hpp"

#include <algorithm>
#include <cstdint>
#include <utility>

namespace lmp {

namespace {

constexpr int64_t kSeqSpace = 0x100000000LL - 1LL; // 2^32 - 1 usable values

uint16_t clampU16(uint32_t value) {
    return static_cast<uint16_t>(value > 0xFFFFU ? 0xFFFFU : value);
}

} // namespace

const char* ccStateString(CcState state) {
    switch (state) {
    case CcState::Init: return "Init";
    case CcState::Configured: return "Configured";
    case CcState::Up: return "Up";
    case CcState::Down: return "Down";
    }
    return "Unknown";
}

const char* helloVerdictString(HelloVerdict verdict) {
    switch (verdict) {
    case HelloVerdict::Accepted: return "accepted";
    case HelloVerdict::ZeroTxSeq: return "zero TxSeqNum";
    case HelloVerdict::ReplayOrRegression: return "replay or regression";
    case HelloVerdict::OutsideWindow: return "outside ring window";
    }
    return "unknown";
}

HelloSeqWindow::HelloSeqWindow(uint32_t window)
    : window_(window == 0U ? 1U : window) {}

uint32_t HelloSeqWindow::advanceTx(uint32_t current) {
    // The hardened sequence space omits 0: 0xFFFFFFFF wraps to 1.
    if (current == 0xFFFFFFFFU) {
        return 1U;
    }
    return current + 1U;
}

void HelloSeqWindow::setCurrentTx(uint32_t seq) {
    tx_current_ = (seq == 0U) ? 1U : seq;
}

uint32_t HelloSeqWindow::takeTx() {
    const uint32_t value = tx_current_;
    tx_current_ = advanceTx(tx_current_);
    return value;
}

HelloVerdict HelloSeqWindow::check(uint32_t tx_seq) {
    if (tx_seq == 0U) {
        return HelloVerdict::ZeroTxSeq;
    }
    if (!have_baseline_) {
        have_baseline_ = true;
        last_accepted_ = tx_seq;
        return HelloVerdict::Accepted;
    }

    // Map the 1..0xFFFFFFFF space onto ring indices 0..M-1 where
    // M = 2^32 - 1 and index(seq) = seq - 1.
    const int64_t index_last = static_cast<int64_t>(last_accepted_) - 1;
    const int64_t index_seq = static_cast<int64_t>(tx_seq) - 1;
    const int64_t raw_diff = index_seq - index_last;

    uint64_t forward_distance;
    if (raw_diff >= 0) {
        forward_distance = static_cast<uint64_t>(raw_diff);
    } else {
        forward_distance = static_cast<uint64_t>(kSeqSpace + raw_diff);
    }

    if (forward_distance == 0U) {
        return HelloVerdict::ReplayOrRegression; // exact duplicate
    }
    if (forward_distance <= static_cast<uint64_t>(window_)) {
        last_accepted_ = tx_seq;
        return HelloVerdict::Accepted;
    }
    // Distances in the backward half of the ring are regressions/replays.
    if (forward_distance > static_cast<uint64_t>(kSeqSpace / 2)) {
        return HelloVerdict::ReplayOrRegression;
    }
    return HelloVerdict::OutsideWindow;
}

void HelloSeqWindow::resetReceiver(uint32_t baseline) {
    if (baseline == 0U) {
        have_baseline_ = false;
        last_accepted_ = 0;
    } else {
        have_baseline_ = true;
        last_accepted_ = baseline;
    }
}

ControlChannel::ControlChannel(ChannelBinding binding)
    : binding_(std::move(binding)), seq_window_(binding_.seq_window) {
    negotiated_.hello_interval_ms =
        clampU16(std::min<uint32_t>(binding_.hello_interval_ms, 0xFFFFU));
    negotiated_.hello_dead_interval_ms =
        clampU16(std::min<uint32_t>(binding_.hello_dead_interval_ms, 0xFFFFU));
}

void ControlChannel::applyConfig(const wire::ConfigParameters& offered,
                                 uint64_t now_ms) {
    wire::ConfigParameters negotiated;
    negotiated.hello_interval_ms = clampU16(
        std::min<uint32_t>(binding_.hello_interval_ms,
                           static_cast<uint32_t>(offered.hello_interval_ms)));
    negotiated.hello_dead_interval_ms = clampU16(
        std::min<uint32_t>(binding_.hello_dead_interval_ms,
                           static_cast<uint32_t>(offered.hello_dead_interval_ms)));
    negotiated.verify_interval_ms = offered.verify_interval_ms;
    negotiated.reserved = offered.reserved;
    negotiated.reserved2 = offered.reserved2;
    negotiated_ = negotiated;
    state_ = CcState::Configured;
    last_hello_recv_ms_ = now_ms;
}

bool ControlChannel::acceptMessageId(uint32_t message_id) {
    if (message_id == 0U || message_id <= last_message_id_) {
        return false;
    }
    last_message_id_ = message_id;
    return true;
}

HelloResult ControlChannel::onHello(const wire::ParsedMessage& message,
                                   uint64_t now_ms) {
    HelloResult result;
    result.tx_seq = message.hello.tx_seq;
    result.rcv_seq = message.hello.rcv_seq;
    result.cc_down_flag =
        (message.header.flags & wire::kFlagCcDown) != 0;

    const HelloVerdict verdict = seq_window_.check(message.hello.tx_seq);
    result.verdict = verdict;
    if (verdict != HelloVerdict::Accepted) {
        result.state = state_;
        return result;
    }

    last_hello_recv_ms_ = now_ms;
    if (result.cc_down_flag) {
        state_ = CcState::Down;
    } else {
        state_ = CcState::Up;
    }
    result.accepted = true;
    result.state = state_;
    return result;
}

void ControlChannel::markDown(uint64_t now_ms) {
    (void)now_ms;
    state_ = CcState::Down;
}

void ControlChannel::markUp(uint64_t now_ms) {
    last_hello_recv_ms_ = now_ms;
    state_ = CcState::Up;
}

bool ControlChannel::evaluateLiveness(uint64_t now_ms) {
    if (state_ == CcState::Up) {
        if (now_ms >= last_hello_recv_ms_ &&
            now_ms - last_hello_recv_ms_ >
                static_cast<uint64_t>(negotiated_.hello_dead_interval_ms)) {
            state_ = CcState::Down;
        }
    }
    return state_ != CcState::Down;
}

void ControlChannelRegistry::add(ChannelBinding binding) {
    channels_.emplace_back(std::move(binding));
}

ControlChannel* ControlChannelRegistry::findByIdentity(
    uint32_t sender_cc_id, uint32_t node_id) {
    for (ControlChannel& channel : channels_) {
        const ChannelBinding& binding = channel.binding();
        if (binding.remote_cc_id == sender_cc_id &&
            binding.authorized_node_id == node_id) {
            return &channel;
        }
    }
    return nullptr;
}

const ControlChannel* ControlChannelRegistry::findByIdentity(
    uint32_t sender_cc_id, uint32_t node_id) const {
    for (const ControlChannel& channel : channels_) {
        const ChannelBinding& binding = channel.binding();
        if (binding.remote_cc_id == sender_cc_id &&
            binding.authorized_node_id == node_id) {
            return &channel;
        }
    }
    return nullptr;
}

ControlChannel* ControlChannelRegistry::findByLocalCcId(uint32_t local_cc_id) {
    for (ControlChannel& channel : channels_) {
        if (channel.binding().local_cc_id == local_cc_id) {
            return &channel;
        }
    }
    return nullptr;
}

} // namespace lmp
