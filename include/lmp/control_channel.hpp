// Control channel (LMP CC) keep-alive and identity state machine.
//
// Implements the hardened RFC 4204 §12.4 Hello rules:
//  * TxSeqNum is a nonzero u32; increment across 0xFFFFFFFF skips 0 and
//    wraps directly to 1 (the sequence space is 1..0xFFFFFFFF, size
//    2^32-1).
//  * The receiver keeps a ring window and rejects duplicates (replays),
//    regressions and jumps outside the window.
//  * CCDown / Config state transitions are only reachable after the
//    controller has verified the integrity object and matched the bound
//    (Local_CC_ID, Remote_CC_ID, authorized Node_ID) tuple.
//  * MESSAGE_ID of Config/LinkSummary requests is strictly monotonic.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "lmp/wire.hpp"

namespace lmp {

enum class CcState : uint8_t {
    Init = 0,       // binding registered, no Config exchange yet
    Configured = 1, // Config/ConfigAck completed
    Up = 2,         // Hello keep-alive current
    Down = 3,       // CCDown flag received or dead interval elapsed
};

const char* ccStateString(CcState state);

enum class HelloVerdict : uint8_t {
    Accepted = 0,
    ZeroTxSeq,
    ReplayOrRegression,
    OutsideWindow,
};

const char* helloVerdictString(HelloVerdict verdict);

// Per-channel binding from the local controller's perspective.
struct ChannelBinding {
    uint32_t local_cc_id = 0;        // this node's CC_ID
    uint32_t remote_cc_id = 0;       // peer's CC_ID (carried as sender Local)
    uint32_t authorized_node_id = 0; // authorized peer NODE_ID (u32 profile)
    uint32_t auth_key_id = 1;        // Class-250 Key ID shared with the peer
    uint32_t hello_interval_ms = 1000;
    uint32_t hello_dead_interval_ms = 3000;
    uint32_t seq_window = 64;        // ring acceptance window (< 2^31)
};

// Sender-side skip-zero sequence generator plus receiver-side ring checker.
class HelloSeqWindow {
public:
    explicit HelloSeqWindow(uint32_t window = 64);

    // RFC-hardened increment: never returns 0; 0xFFFFFFFF wraps to 1.
    static uint32_t advanceTx(uint32_t current);

    // Sender generator state. `take()` returns the current value and advances
    // the generator using advanceTx.
    uint32_t currentTx() const { return tx_current_; }
    void setCurrentTx(uint32_t seq);
    uint32_t takeTx();

    // Receiver check. Updates the baseline only when the sequence is accepted.
    HelloVerdict check(uint32_t tx_seq);

    bool hasBaseline() const { return have_baseline_; }
    uint32_t lastAccepted() const { return last_accepted_; }
    void resetReceiver(uint32_t baseline = 0);

    uint32_t window() const { return window_; }

private:
    uint32_t window_;
    uint32_t tx_current_ = 1;
    bool have_baseline_ = false;
    uint32_t last_accepted_ = 0;
};

struct HelloResult {
    bool accepted = false;
    HelloVerdict verdict = HelloVerdict::ZeroTxSeq;
    uint32_t tx_seq = 0;
    uint32_t rcv_seq = 0;
    bool cc_down_flag = false;
    CcState state = CcState::Init;
};

// One control channel bound to a single authorized peer.
class ControlChannel {
public:
    explicit ControlChannel(ChannelBinding binding);

    const ChannelBinding& binding() const { return binding_; }
    CcState state() const { return state_; }
    uint64_t lastHelloRecvMs() const { return last_hello_recv_ms_; }
    uint32_t lastMessageId() const { return last_message_id_; }
    const wire::ConfigParameters& negotiatedConfig() const {
        return negotiated_;
    }
    HelloSeqWindow& seqWindow() { return seq_window_; }
    const HelloSeqWindow& seqWindow() const { return seq_window_; }

    // Apply a successful Config negotiation. `offered` is the peer's CONFIG
    // parameter block; negotiation takes the conservative minimum of each
    // interval against the local binding defaults.
    void applyConfig(const wire::ConfigParameters& offered, uint64_t now_ms);

    // Monotonic MESSAGE_ID guard for Config/LinkSummary requests.
    bool acceptMessageId(uint32_t message_id);

    // Process an authenticated, identity-matched Hello.
    HelloResult onHello(const wire::ParsedMessage& message, uint64_t now_ms);

    // Mark the channel down/up explicitly (e.g. local failure detection).
    void markDown(uint64_t now_ms);
    void markUp(uint64_t now_ms);

    // Logical-clock liveness sweep; transitions Up -> Down after the dead
    // interval with no accepted Hello. Returns the resulting up-ness.
    bool evaluateLiveness(uint64_t now_ms);

private:
    ChannelBinding binding_;
    CcState state_ = CcState::Init;
    HelloSeqWindow seq_window_;
    uint32_t last_message_id_ = 0;
    uint64_t last_hello_recv_ms_ = 0;
    wire::ConfigParameters negotiated_;
};

// Registry of control channels. Lookup uses the strict binding tuple.
class ControlChannelRegistry {
public:
    void add(ChannelBinding binding);

    // Match the packet's sender CC_ID (C-Type Local) and peer NODE_ID.
    ControlChannel* findByIdentity(uint32_t sender_cc_id, uint32_t node_id);
    const ControlChannel* findByIdentity(uint32_t sender_cc_id,
                                        uint32_t node_id) const;

    ControlChannel* findByLocalCcId(uint32_t local_cc_id);

    std::vector<ControlChannel>& channels() { return channels_; }
    const std::vector<ControlChannel>& channels() const { return channels_; }

private:
    std::vector<ControlChannel> channels_;
};

} // namespace lmp
