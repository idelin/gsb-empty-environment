// Internal shared machinery for the Split and Packed guards. Not part of the
// public API.

#pragma once

#include "vsafe/GpaMemoryMap.hpp"
#include "vsafe/VirtqueuePolicy.hpp"
#include "vsafe/VsafeCommon.hpp"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace vsafe::detail {

// Bit-per-descriptor re-entry guard used to detect NEXT cycles.
class VisitedBitmap {
public:
    explicit VisitedBitmap(uint32_t count)
        : words_((static_cast<size_t>(count) + 63u) / 64u, 0) {}

    // Returns true if `index` was already visited; otherwise marks it.
    bool testAndSet(uint32_t index) {
        const size_t word = static_cast<size_t>(index >> 6);
        const uint64_t mask = uint64_t{1} << (index & 63u);
        if ((words_[word] & mask) != 0) {
            return true;
        }
        words_[word] |= mask;
        return false;
    }

private:
    std::vector<uint64_t> words_;
};

inline std::string hexU64(uint64_t value) {
    static const char digits[] = "0123456789abcdef";
    std::string out = "0x";
    out.reserve(18);
    for (int i = 60; i >= 0; i -= 4) {
        out.push_back(digits[(value >> i) & 0xFu]);
    }
    return out;
}

// Validates and records one data segment in flattened chain order, enforcing
// 64-bit overflow safety, GPA authorization and the read-before-write order.
class SegmentAuditor {
public:
    SegmentAuditor(const GpaMemoryMap& memory, const VirtqueuePolicy& policy,
                   ChainReport& report)
        : memory_(memory), policy_(policy), report_(report) {}

    GuardError audit(uint64_t gpa, uint32_t length, bool deviceWritable,
                     uint32_t descriptorIndex, uint8_t depth) {
        uint64_t end = 0;
        if (!GpaMemoryMap::addNoOverflow(gpa, uint64_t(length), end)) {
            return reject(GuardError::SegmentOverflow,
                          "segment addr+len wraps 64-bit address space: addr=0x" +
                              hexU64(gpa) + " len=" + std::to_string(length));
        }

        if (!memory_.contains(gpa, length, /*requireWrite=*/false)) {
            return reject(GuardError::SegmentGpaDenied,
                          "segment range [" + hexU64(gpa) + ", " + hexU64(end) +
                              ") is not backed by an authorized readable GPA region");
        }

        if (deviceWritable && !memory_.contains(gpa, length, /*requireWrite=*/true)) {
            return reject(GuardError::SegmentWriteDenied,
                          "device-writable segment [" + hexU64(gpa) + ", " + hexU64(end) +
                              ") lacks write permission in the GPA map");
        }

        if (policy_.enforceReadBeforeWrite) {
            if (deviceWritable) {
                writableSeen_ = true;
            } else if (writableSeen_) {
                return reject(GuardError::ReadWriteOrderViolation,
                              "device-readable segment at GPA " + hexU64(gpa) +
                                  " appears after a device-writable segment; all "
                                  "readable elements must precede writable elements");
            }
        }

        report_.segments.push_back(
            DmaSegment{gpa, length, deviceWritable, depth, descriptorIndex});
        return GuardError::Ok;
    }

private:
    GuardError reject(GuardError code, std::string message) {
        report_.error = code;
        report_.message = std::move(message);
        return code;
    }

    const GpaMemoryMap& memory_;
    const VirtqueuePolicy& policy_;
    ChainReport& report_;
    bool writableSeen_ = false;
};

struct Zone {
    uint64_t gpa;
    uint64_t span;
    uint32_t alignment;
    bool requireWrite;   // access the device needs for this zone
    const char* name;
};

// Validates alignment, GPA containment/access and pairwise non-overlap of the
// queue layout zones. Returns Ok or fills `report` with the first violation.
inline GuardError validateZones(const GpaMemoryMap& memory,
                                const VirtqueuePolicy& policy,
                                const Zone* zones, size_t zoneCount,
                                ChainReport& report) {
    for (size_t i = 0; i < zoneCount; ++i) {
        const Zone& zone = zones[i];
        if (zone.alignment != 0 && (zone.gpa % zone.alignment) != 0) {
            report.error = GuardError::BadAlignment;
            report.message = std::string(zone.name) + " base GPA " + hexU64(zone.gpa) +
                             " is not " + std::to_string(zone.alignment) +
                             "-byte aligned";
            return report.error;
        }

        uint64_t end = 0;
        if (!GpaMemoryMap::addNoOverflow(zone.gpa, zone.span, end)) {
            report.error = GuardError::RegionOutOfGpa;
            report.message = std::string(zone.name) + " span overflows GPA space";
            return report.error;
        }

        const bool needWrite = zone.requireWrite && policy.checkLayoutAccess;
        if (!memory.contains(zone.gpa, zone.span, needWrite)) {
            // Distinguish missing mapping from insufficient permission.
            const bool readable = memory.contains(zone.gpa, zone.span, false);
            report.error = (needWrite && readable)
                               ? GuardError::RegionAccessDenied
                               : GuardError::RegionOutOfGpa;
            report.message = std::string(zone.name) + " range [" + hexU64(zone.gpa) +
                             ", " + hexU64(end) +
                             ") is not within an authorized GPA region" +
                             (zone.requireWrite ? " with write access" : "");
            return report.error;
        }
    }

    for (size_t i = 0; i < zoneCount; ++i) {
        for (size_t j = i + 1; j < zoneCount; ++j) {
            const Zone& a = zones[i];
            const Zone& b = zones[j];
            uint64_t aEnd = a.gpa + a.span; // spans are small and checked above
            uint64_t bEnd = b.gpa + b.span;
            if (a.gpa < bEnd && b.gpa < aEnd) {
                report.error = GuardError::RegionsOverlap;
                report.message = std::string("queue zones overlap: ") + a.name +
                                 " and " + b.name;
                return report.error;
            }
        }
    }

    return GuardError::Ok;
}

} // namespace vsafe::detail
