// Shared test fixtures: an in-memory fake GPA bus and Virtio ring builders.

#pragma once

#include "vsafe/vsafe.hpp"

#include <cstdint>
#include <cstring>
#include <functional>
#include <vector>

namespace vsafe_test {

struct BackingSegment {
    uint64_t base = 0;
    std::vector<uint8_t> bytes;
    vsafe::GpaAccess access = vsafe::GpaAccess::ReadWrite;
};

// A GpaMemoryMap backed by host byte buffers, with the read callback wired to
// memcpy from the matching segment. Also acts as the guest memory image that
// tests mutate to forge descriptors.
class FakeGuest {
public:
    vsafe::GpaMemoryMap map;
    std::vector<BackingSegment> segments;
    bool globalReadFault = false;
    std::function<bool(uint64_t gpa, uint64_t length)> readFaultHook;

    FakeGuest() {
        map.setReadCallback(
            [this](uint64_t gpa, void* dst, uint64_t length) -> bool {
                if (globalReadFault) {
                    return false;
                }
                if (readFaultHook && readFaultHook(gpa, length)) {
                    return false;
                }
                for (BackingSegment& segment : segments) {
                    const uint64_t end = segment.base + segment.bytes.size();
                    if (gpa >= segment.base && gpa + length <= end) {
                        std::memcpy(dst, segment.bytes.data() + (gpa - segment.base),
                                    static_cast<size_t>(length));
                        return true;
                    }
                }
                return false;
            });
    }

    // Adds a zero-initialized backed interval and registers it as legal GPA.
    uint64_t addRam(uint64_t base, size_t size,
                    vsafe::GpaAccess access = vsafe::GpaAccess::ReadWrite) {
        BackingSegment segment;
        segment.base = base;
        segment.bytes.assign(size, 0);
        segment.access = access;
        segments.push_back(std::move(segment));
        map.addRegion(base, size, access);
        return base;
    }

    uint8_t* ptr(uint64_t gpa) {
        for (BackingSegment& segment : segments) {
            if (gpa >= segment.base && gpa < segment.base + segment.bytes.size()) {
                return segment.bytes.data() + (gpa - segment.base);
            }
        }
        return nullptr;
    }

    void writeBytes(uint64_t gpa, const void* src, size_t length) {
        uint8_t* dst = ptr(gpa);
        std::memcpy(dst, src, length);
    }

    void fill(uint64_t gpa, uint8_t value, size_t length) {
        std::memset(ptr(gpa), value, length);
    }

    void put16(uint64_t gpa, uint16_t value) {
        uint8_t raw[2];
        vsafe::le16Encode(raw, value);
        writeBytes(gpa, raw, sizeof(raw));
    }
    void put32(uint64_t gpa, uint32_t value) {
        uint8_t raw[4];
        vsafe::le32Encode(raw, value);
        writeBytes(gpa, raw, sizeof(raw));
    }
    void put64(uint64_t gpa, uint64_t value) {
        uint8_t raw[8];
        vsafe::le64Encode(raw, value);
        writeBytes(gpa, raw, sizeof(raw));
    }

    // Writes a Split virtq_desc (16 bytes).
    void putSplitDesc(uint64_t tableGpa, uint32_t index, uint64_t addr,
                      uint32_t length, uint16_t flags, uint16_t next) {
        uint8_t raw[16];
        vsafe::le64Encode(raw + 0, addr);
        vsafe::le32Encode(raw + 8, length);
        vsafe::le16Encode(raw + 12, flags);
        vsafe::le16Encode(raw + 14, next);
        writeBytes(tableGpa + uint64_t(index) * 16u, raw, sizeof(raw));
    }

    // Writes a Packed virtq_packed_desc (16 bytes): addr, len, id, flags.
    void putPackedDesc(uint64_t tableGpa, uint32_t index, uint64_t addr,
                       uint32_t length, uint16_t id, uint16_t flags) {
        uint8_t raw[16];
        vsafe::le64Encode(raw + 0, addr);
        vsafe::le32Encode(raw + 8, length);
        vsafe::le16Encode(raw + 12, id);
        vsafe::le16Encode(raw + 14, flags);
        writeBytes(tableGpa + uint64_t(index) * 16u, raw, sizeof(raw));
    }

    // Writes virtq_avail header (flags=0, idx) and the ring entries.
    void putSplitAvail(const vsafe::SplitQueueConfig& config, uint16_t availIdx,
                       const std::vector<uint16_t>& ring) {
        put16(config.availableRingGpa + 0, 0);
        put16(config.availableRingGpa + 2, availIdx);
        for (size_t i = 0; i < ring.size(); ++i) {
            put16(config.availableRingGpa + 4u + uint64_t(i) * 2u, ring[i]);
        }
    }

    // Writes a packed event suppression structure (off_wrap, flags).
    void putPackedEvent(uint64_t gpa, uint16_t offWrap, uint16_t flags) {
        put16(gpa + 0, offWrap);
        put16(gpa + 2, flags);
    }
};

// Standard Split bed: one large RW RAM image with non-overlapping, correctly
// aligned zones and scratch buffers / indirect tables.
struct SplitTestBed {
    FakeGuest guest;
    vsafe::VirtqueuePolicy policy;
    vsafe::SplitQueueConfig cfg;
    vsafe::SplitQueueGuard guard;

    static constexpr uint64_t kRamBase = 0x1000'0000ull;
    static constexpr size_t kRamSize = 0x20'0000ull; // 2 MiB

    uint64_t readBuf = 0;
    uint64_t writeBuf = 0;
    uint64_t indirectA = 0;
    uint64_t indirectB = 0;

    explicit SplitTestBed(uint16_t queueSize = 8)
        : guard(guest.map, policy) {
        guest.addRam(kRamBase, kRamSize);
        cfg.queueSize = queueSize;
        cfg.descriptorTableGpa = kRamBase + 0x00000ull;
        cfg.availableRingGpa = kRamBase + 0x10000ull;
        cfg.usedRingGpa = kRamBase + 0x20000ull;
        readBuf = kRamBase + 0x30000ull;
        writeBuf = kRamBase + 0x31000ull;
        indirectA = kRamBase + 0x40000ull;
        indirectB = kRamBase + 0x41000ull;
    }
};

// Standard Packed bed.
struct PackedTestBed {
    FakeGuest guest;
    vsafe::VirtqueuePolicy policy;
    vsafe::PackedQueueConfig cfg;
    vsafe::PackedQueueGuard guard;

    static constexpr uint64_t kRamBase = 0x2000'0000ull;
    static constexpr size_t kRamSize = 0x20'0000ull;

    uint64_t readBuf = 0;
    uint64_t writeBuf = 0;
    uint64_t indirectA = 0;
    uint64_t indirectB = 0;

    explicit PackedTestBed(uint16_t queueSize = 8)
        : guard(guest.map, policy) {
        guest.addRam(kRamBase, kRamSize);
        cfg.queueSize = queueSize;
        cfg.descriptorTableGpa = kRamBase + 0x00000ull;
        cfg.driverEventGpa = kRamBase + 0x10000ull;
        cfg.deviceEventGpa = kRamBase + 0x10010ull;
        readBuf = kRamBase + 0x30000ull;
        writeBuf = kRamBase + 0x31000ull;
        indirectA = kRamBase + 0x40000ull;
        indirectB = kRamBase + 0x41000ull;
        guest.putPackedEvent(cfg.driverEventGpa, 0, 0);
        guest.putPackedEvent(cfg.deviceEventGpa, 0, 0);
    }
};

} // namespace vsafe_test
