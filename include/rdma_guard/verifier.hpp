#pragma once

#include "rdma_guard/memory_registry.hpp"
#include "rdma_guard/qp_table.hpp"
#include "rdma_guard/types.hpp"
#include "rdma_guard/wire.hpp"

#include <cstdint>
#include <mutex>
#include <unordered_map>

namespace rdma_guard {

// Embeddable RoCEv2 memory-access security verifier.
//
// Per frame the pipeline is:
//   1. parse UDP/BTH/RETH (fail closed on truncation / port / length);
//   2. resolve the destination QP and its operational state;
//   3. for RETH-bearing memory opcodes, resolve R_Key -> MR, verify the
//      explicit QP<->R_Key binding and the intersecting access mask;
//   4. verify [VA, VA+length) inside the registered MR (overflow safe) and
//      atomic alignment;
//   5. correlate multi-packet write chains with the authorized first packet;
//   6. run the 24-bit PSN sliding window (commit only on full approval).
//
// Registration and verification are serialized by an internal mutex, so a
// single instance can be shared across NIC completion/parser threads. The
// per-packet hot path is O(1) apart from small bitmap compaction and the
// bounded transfer-chain lookup.
class SecurityVerifier {
public:
    explicit SecurityVerifier(VerifierConfig config = VerifierConfig{});

    // QP / policy management. Returns false on invalid/duplicate input.
    bool addQp(const QpDescriptor& descriptor);
    bool removeQp(uint32_t qp_number);
    bool setQpState(uint32_t qp_number, QpState state);
    bool setQpAccessMask(uint32_t qp_number, uint32_t access_mask);
    bool setQpInitialPsn(uint32_t qp_number, uint32_t initial_psn);

    // Memory region / R_Key management. Returns the assigned R_Key (0 = failure).
    uint32_t registerMemoryRegion(const MrDescriptor& descriptor);
    bool removeMemoryRegion(uint32_t rkey);
    bool bindRkeyToQp(uint32_t rkey, uint32_t qp_number);
    bool unbindRkeyFromQp(uint32_t rkey, uint32_t qp_number);

    // Verify a frame. `RoceV2Udp`: frame starts at the UDP header;
    // `Bth`: frame starts at the BTH (no UDP port/length checks).
    Verdict verifyFrame(const uint8_t* frame, size_t length,
                        FrameFormat format = FrameFormat::RoceV2Udp);

    Verdict verifyRoceV2(const uint8_t* udp_frame, size_t length) {
        return verifyFrame(udp_frame, length, FrameFormat::RoceV2Udp);
    }

    Verdict verifyBthFrame(const uint8_t* bth_frame, size_t length) {
        return verifyFrame(bth_frame, length, FrameFormat::Bth);
    }

    Stats getStats() const;
    void resetStats();

    const VerifierConfig& config() const noexcept { return config_; }
    size_t qpCount() const;
    size_t mrCount() const;

    // Snapshot of active transfer chains (diagnostics/tests).
    size_t activeTransferCount() const;

private:
    struct TransferState {
        uint32_t start_psn = 0;
        uint32_t next_psn = 0;
        uint32_t rkey = 0;
        uint64_t virtual_address = 0;
        uint32_t total_length = 0;
    };

    using TransferMap = std::unordered_map<uint32_t, TransferState>;  // key: start PSN

    Verdict evaluateLocked(const uint8_t* frame, size_t length,
                           FrameFormat format);
    void recordLocked(const Verdict& verdict);
    void sweepTransfersLocked(QpContext& qp);

    VerifierConfig config_;
    QpTable qps_;
    MemoryRegistry mrs_;
    std::unordered_map<uint32_t, TransferMap> transfers_by_qp_;
    Stats stats_;
    mutable std::mutex mutex_;
};

}  // namespace rdma_guard
