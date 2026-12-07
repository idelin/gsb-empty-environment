// Minimal embedded integration sketch: one arbitrator instance is shared by
// the SPE bus decoder and the MFC DMA scheduler. The demo drives the required
// lifecycle and attack checks without depending on an actual Cell simulator.

#include "cell/isolation/isolation_arbitrator.hpp"

#include <cstdint>
#include <iostream>

using namespace cell::isolation;

namespace {

constexpr std::uint32_t kContext = 0x1000;
constexpr std::uint8_t kClass = 7;
constexpr std::uint64_t kEa = 0x0000000100001000ULL;

bool expectRejected(const TransactionResult& result, FaultCode expected,
                    const char* operation) {
    if (result.accepted || result.fault != expected) {
        std::cerr << "FAIL: " << operation << " accepted/fault="
                  << fault_name(result.fault) << '\n';
        return false;
    }
    std::cout << "BLOCKED " << operation << " -> " << fault_name(expected)
              << '\n';
    return true;
}

} // namespace

int main() {
    IsolationArbitrator arbitrator;

    MfcSr1Write trusted_sr1{};
    trusted_sr1.value = kDefaultSr1PrivilegeBit | kDefaultSr1IsolationBit;
    trusted_sr1.writer = BusMaster::MfcEngine;
    trusted_sr1.trusted_privileged_write_path = true;
    if (!arbitrator.write_mfc_sr1(trusted_sr1)) {
        return 1;
    }

    SlbEntry segment{};
    segment.valid = true;
    segment.effective_segment_id = kEa >> 28;
    segment.translated_base = 0x200000000ULL;
    segment.context_id = kContext;
    segment.class_id = kClass;
    segment.readable = true;
    segment.writable = true;
    if (!arbitrator.install_slb_entry(segment)) {
        return 1;
    }

    std::uint8_t secret[64]{};
    for (std::size_t i = 0; i < sizeof(secret); ++i) {
        secret[i] = static_cast<std::uint8_t>(i ^ 0x5A);
    }
    if (!arbitrator.write_local_store_bytes(0, secret, sizeof(secret),
                                            BusMaster::SpeCore)) {
        return 1;
    }

    if (!arbitrator.begin_isolation(kContext, kClass, true) ||
        !arbitrator.complete_isolation_load()) {
        return 1;
    }

    BusAccessRequest ppe_read{};
    ppe_read.master = BusMaster::Ppe;
    ppe_read.access = BusAccessKind::Read;
    ppe_read.local_store_address = 0;
    ppe_read.size = sizeof(secret);
    if (!expectRejected(arbitrator.arbitrate_bus_access(ppe_read),
                        FaultCode::ExternalLocalStoreProbe, "PPE LS peek")) {
        return 1;
    }

    MfcSr1Write forged{};
    forged.value = kDefaultSr1PrivilegeBit;
    forged.writer = BusMaster::Ppe;
    if (!expectRejected(arbitrator.write_mfc_sr1(forged),
                        FaultCode::ForgedMfcSr1Privilege, "forged MFC_SR1")) {
        return 1;
    }

    DmaCommand cross_dma{};
    cross_dma.effective_address = kEa;
    cross_dma.local_store_address = 0x100;
    cross_dma.size = 64;
    cross_dma.tag = 2;
    cross_dma.opcode = 0x40;
    cross_dma.direction = DmaDirection::LoadToLocalStore;
    cross_dma.queue = DmaQueueKind::Spu;
    cross_dma.source = BusMaster::SpeCore;
    cross_dma.context_id = kContext + 1;
    cross_dma.class_id = kClass;
    if (!expectRejected(arbitrator.submit_dma_command(cross_dma),
                        FaultCode::CrossContextDma, "cross-context DMA")) {
        return 1;
    }

    DmaCommand valid_dma = cross_dma;
    valid_dma.context_id = kContext;
    AcceptedDmaCommand accepted{};
    if (!arbitrator.submit_dma_command(valid_dma, &accepted)) {
        std::cerr << "valid DMA was rejected\n";
        return 1;
    }
    std::cout << "ACCEPTED DMA ticket=" << accepted.ticket
              << " translated=0x" << std::hex
              << accepted.translation.translated_address << std::dec << '\n';
    if (!arbitrator.pop_dma_command(DmaQueueKind::Spu)) {
        return 1;
    }

    if (!expectRejected(arbitrator.complete_exit_isolation(),
                        FaultCode::ScrubSkipped, "skip scrub exit")) {
        return 1;
    }
    if (!arbitrator.request_exit_isolation() ||
        !arbitrator.perform_full_scrub() ||
        !arbitrator.complete_exit_isolation()) {
        return 1;
    }
    if (!arbitrator.local_store_is_all_zero() ||
        arbitrator.snapshot().state != IsolationState::Normal) {
        std::cerr << "exit scrub verification failed\n";
        return 1;
    }

    std::cout << "integration demo completed; fault latch first="
              << fault_name(arbitrator.first_fault().code) << '\n';
    return 0;
}
