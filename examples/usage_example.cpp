// Minimal end-to-end usage of the vsafe library.
//
// In a real VMM/vhost backend the GpaMemoryMap read callback would translate
// GPAs through the process memory / vhost memory regions; here we back it with
// a host vector to keep the example self-contained.

#include "vsafe/vsafe.hpp"

#include <cstring>
#include <iostream>
#include <vector>

namespace {

constexpr uint64_t kRamBase = 0x1000'0000ull;
constexpr size_t kRamSize = 0x20'0000ull;

class GuestRam {
public:
    std::vector<uint8_t> storage;
    vsafe::GpaMemoryMap map;

    GuestRam() {
        storage.assign(kRamSize, 0);
        map.addRegion(kRamBase, kRamSize, vsafe::GpaAccess::ReadWrite);
        map.setReadCallback([this](uint64_t gpa, void* dst, uint64_t len) {
            if (gpa < kRamBase || gpa + len > kRamBase + storage.size()) {
                return false;
            }
            std::memcpy(dst, storage.data() + (gpa - kRamBase), len);
            return true;
        });
    }

    void putDesc(uint64_t gpa, uint64_t addr, uint32_t len, uint16_t flags,
                 uint16_t next) {
        uint8_t raw[16];
        vsafe::le64Encode(raw, addr);
        vsafe::le32Encode(raw + 8, len);
        vsafe::le16Encode(raw + 12, flags);
        vsafe::le16Encode(raw + 14, next);
        std::memcpy(storage.data() + (gpa - kRamBase), raw, sizeof(raw));
    }

    void put16(uint64_t gpa, uint16_t value) {
        uint8_t raw[2];
        vsafe::le16Encode(raw, value);
        std::memcpy(storage.data() + (gpa - kRamBase), raw, sizeof(raw));
    }
};

void printSegments(const vsafe::ChainReport& report) {
    std::cout << "  verdict: " << vsafe::toString(report.error) << "\n";
    if (!report.ok()) {
        std::cout << "  reason : " << report.message << "\n";
        return;
    }
    for (const vsafe::DmaSegment& segment : report.segments) {
        std::cout << "  DMA gpa=0x" << std::hex << segment.gpa << std::dec
                  << " len=" << segment.length
                  << (segment.deviceWritable ? " device-write" : " device-read")
                  << " depth=" << static_cast<int>(segment.depth) << "\n";
    }
}

} // namespace

int main() {
    GuestRam ram;

    // ---- Split queue: q=8, zones at fixed GPAs -------------------------
    vsafe::SplitQueueConfig split{};
    split.queueSize = 8;
    split.descriptorTableGpa = kRamBase + 0x0000;
    split.availableRingGpa = kRamBase + 0x1000;
    split.usedRingGpa = kRamBase + 0x2000;

    const uint64_t readBuffer = kRamBase + 0x3000;
    const uint64_t writeBuffer = kRamBase + 0x4000;

    // desc[0]: readable 64B, NEXT -> desc[1]; desc[1]: writable 128B, end.
    ram.putDesc(split.descriptorTableGpa + 0 * 16, readBuffer, 64,
                vsafe::split_desc::F_NEXT, 1);
    ram.putDesc(split.descriptorTableGpa + 1 * 16, writeBuffer, 128,
                vsafe::split_desc::F_WRITE, 0);
    ram.put16(split.availableRingGpa + 2, 1); // avail.idx = 1
    ram.put16(split.availableRingGpa + 4, 0); // ring[0] = head 0

    vsafe::SplitQueueGuard splitGuard(ram.map);
    std::cout << "Split legal chain:\n";
    vsafe::ChainReport ok = splitGuard.verifyAvailChain(split, /*availIdx=*/1,
                                                        /*lastAvailIdx=*/0);
    printSegments(ok);
    if (!ok.ok()) {
        return 1;
    }

    // ---- Attack: craft a NEXT ring 0 -> 1 -> 0 --------------------------
    ram.putDesc(split.descriptorTableGpa + 0 * 16, readBuffer, 64,
                vsafe::split_desc::F_NEXT, 1);
    ram.putDesc(split.descriptorTableGpa + 1 * 16, readBuffer, 64,
                vsafe::split_desc::F_NEXT, 0);
    std::cout << "Split NEXT ring attack:\n";
    vsafe::ChainReport attack = splitGuard.verifyChainHead(split, 0);
    printSegments(attack);
    if (attack.ok() || attack.error != vsafe::GuardError::ChainLoop) {
        std::cerr << "expected ChainLoop rejection\n";
        return 1;
    }

    // ---- Packed queue: wrap=1 legal chain --------------------------------
    vsafe::PackedQueueConfig packed{};
    packed.queueSize = 8;
    packed.descriptorTableGpa = kRamBase + 0x5000;
    packed.driverEventGpa = kRamBase + 0x9000;
    packed.deviceEventGpa = kRamBase + 0x9004;

    const uint16_t wrapBits = vsafe::PackedQueueGuard::wrapBitsFor(1);
    auto putPacked = [&](uint32_t index, uint64_t addr, uint32_t len,
                         uint16_t flags) {
        uint8_t raw[16];
        vsafe::le64Encode(raw, addr);
        vsafe::le32Encode(raw + 8, len);
        vsafe::le16Encode(raw + 12, 1); // id
        vsafe::le16Encode(raw + 14, flags);
        std::memcpy(ram.storage.data() +
                        (packed.descriptorTableGpa + uint64_t(index) * 16 -
                         kRamBase),
                    raw, sizeof(raw));
    };
    putPacked(0, readBuffer, 32, wrapBits | vsafe::packed_desc::F_NEXT);
    putPacked(1, writeBuffer, 64, wrapBits | vsafe::packed_desc::F_WRITE);

    vsafe::PackedQueueGuard packedGuard(ram.map);
    std::cout << "Packed legal chain (wrap=1):\n";
    vsafe::ChainReport packedOk = packedGuard.verifyChain(packed, 0, 1);
    printSegments(packedOk);
    if (!packedOk.ok()) {
        return 1;
    }

    // ---- Attack: forged Packed wrap bits ---------------------------------
    putPacked(0, readBuffer, 32, 0); // AVAIL/USED both clear under wrap=1
    std::cout << "Packed wrap forgery:\n";
    vsafe::ChainReport wrapAttack = packedGuard.verifyChain(packed, 0, 1);
    printSegments(wrapAttack);
    if (wrapAttack.ok() ||
        wrapAttack.error != vsafe::GuardError::PackedWrapMismatch) {
        std::cerr << "expected PackedWrapMismatch rejection\n";
        return 1;
    }

    std::cout << "\nAll example checks passed.\n";
    return 0;
}
