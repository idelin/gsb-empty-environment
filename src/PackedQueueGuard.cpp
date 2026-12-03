#include "vsafe/PackedQueueGuard.hpp"

#include "GuardDetail.hpp"

#include "vsafe/GpaMemoryMap.hpp"

namespace vsafe {

PackedQueueGuard::PackedQueueGuard() = default;

PackedQueueGuard::PackedQueueGuard(const GpaMemoryMap& memory,
                                   VirtqueuePolicy policy)
    : memory_(&memory), policy_(policy) {}

void PackedQueueGuard::setMemory(const GpaMemoryMap& memory) {
    memory_ = &memory;
}

void PackedQueueGuard::setPolicy(VirtqueuePolicy policy) {
    policy_ = policy;
}

const VirtqueuePolicy& PackedQueueGuard::policy() const {
    return policy_;
}

uint16_t PackedQueueGuard::wrapBitsFor(uint32_t driverWrapCounter) {
    // Generation wrap == 1: AVAIL=1, USED=0.
    // Generation wrap == 0: AVAIL=0, USED=1 (inverse polarity).
    return driverWrapCounter != 0 ? packed_desc::F_AVAIL
                                  : packed_desc::F_USED;
}

GuardError PackedQueueGuard::checkWrapBits(uint16_t flags,
                                           uint32_t driverWrapCounter) {
    const uint16_t avail = static_cast<uint16_t>(flags & packed_desc::F_AVAIL);
    const uint16_t used = static_cast<uint16_t>(flags & packed_desc::F_USED);

    const uint16_t expectedAvail =
        (driverWrapCounter != 0) ? packed_desc::F_AVAIL : 0;
    const uint16_t forbiddenUsed =
        (driverWrapCounter != 0) ? packed_desc::F_USED : 0;

    // Rule 3: AVAIL == wrap and USED != wrap (the two bits must be opposite).
    if (avail != expectedAvail) {
        return GuardError::PackedWrapMismatch;
    }
    if (used == forbiddenUsed) {
        return GuardError::PackedWrapMismatch;
    }
    return GuardError::Ok;
}

bool PackedQueueGuard::readDescriptor(const PackedQueueConfig& config,
                                     uint16_t index,
                                     PackedDescriptor& out) const {
    if (memory_ == nullptr || index >= config.queueSize) {
        return false;
    }
    uint8_t raw[16] = {};
    const uint64_t gpa = config.descriptorTableGpa + uint64_t(index) * 16u;
    if (!memory_->read(gpa, raw, sizeof(raw))) {
        return false;
    }
    out.addr = le64Decode(raw + 0);
    out.len = le32Decode(raw + 8);
    out.id = le16Decode(raw + 12);
    out.flags = le16Decode(raw + 14);
    return true;
}

GuardError PackedQueueGuard::checkGeometry(const PackedQueueConfig& config,
                                           ChainReport& report) const {
    if (memory_ == nullptr) {
        report = failure(GuardError::NotConfigured,
                         "PackedQueueGuard has no GpaMemoryMap attached");
        return GuardError::NotConfigured;
    }
    if (!policy_.valid()) {
        report = failure(GuardError::InvalidArgument, "VirtqueuePolicy is invalid");
        return GuardError::InvalidArgument;
    }

    const uint32_t q = config.queueSize;
    if (q == 0 || q > policy_.maxQueueSize) {
        report.error = GuardError::InvalidQueueSize;
        report.message = "Packed queue_size=" + std::to_string(q) +
                         " must be in [1, " +
                         std::to_string(policy_.maxQueueSize) + "]";
        return report.error;
    }

    const detail::Zone zones[] = {
        {config.descriptorTableGpa, packedDescriptorSpan(q),
         policy_.packedDescriptorAlignment, /*requireWrite=*/false,
         "Packed Descriptor Ring"},
        {config.driverEventGpa, packedEventSpan(),
         policy_.packedEventAlignment, /*requireWrite=*/false,
         "Driver Event Suppression"},
        {config.deviceEventGpa, packedEventSpan(),
         policy_.packedEventAlignment, /*requireWrite=*/true,
         "Device Event Suppression"},
    };

    return detail::validateZones(*memory_, policy_, zones,
                                sizeof(zones) / sizeof(zones[0]), report);
}

ChainReport PackedQueueGuard::validateLayout(
        const PackedQueueConfig& config) const {
    ChainReport report;
    checkGeometry(config, report);
    return report;
}

ChainReport PackedQueueGuard::verifyChain(const PackedQueueConfig& config,
                                          uint16_t headIndex,
                                          uint32_t driverWrapCounter) const {
    ChainReport report;
    GuardError error = checkGeometry(config, report);
    if (error != GuardError::Ok) {
        return report;
    }
    if (driverWrapCounter > 1u) {
        report.error = GuardError::InvalidArgument;
        report.message = "driver_wrap_counter must be 0 or 1, got " +
                         std::to_string(driverWrapCounter);
        return report;
    }
    if (headIndex >= config.queueSize) {
        report.error = GuardError::HeadIndexOutOfRange;
        report.message = "Packed chain head index " +
                         std::to_string(headIndex) +
                         " >= queue_size " + std::to_string(config.queueSize);
        return report;
    }
    return runChainWalk(config, headIndex, driverWrapCounter);
}

ChainReport PackedQueueGuard::runChainWalk(const PackedQueueConfig& config,
                                           uint16_t headIndex,
                                           uint32_t wrap) const {
    ChainReport report;
    detail::SegmentAuditor auditor(*memory_, policy_, report);
    GuardError error = walkPackedTable(
        config.descriptorTableGpa, config.queueSize, config.queueSize,
        headIndex, wrap, /*checkWrap=*/true, /*insideIndirectTable=*/false,
        /*depth=*/0, auditor, report);
    if (error != GuardError::Ok) {
        return report;
    }
    return report;
}

GuardError PackedQueueGuard::walkPackedTable(
        uint64_t tableGpa, uint32_t tableCount, uint32_t mainQueueSize,
        uint32_t startIndex, uint32_t wrap, bool checkWrap,
        bool insideIndirectTable, uint8_t depth,
        detail::SegmentAuditor& auditor, ChainReport& report) const {
    detail::VisitedBitmap visited(tableCount);
    uint32_t index = startIndex;
    uint32_t steps = 0;

    while (true) {
        if (index >= tableCount) {
            report.error = GuardError::DescriptorIndexOutOfRange;
            report.message = "packed descriptor index " + std::to_string(index) +
                             " outside table of " + std::to_string(tableCount);
            return report.error;
        }
        if (visited.testAndSet(index)) {
            report.error = GuardError::ChainLoop;
            report.message = "Packed contiguous chain revisits descriptor index " +
                             std::to_string(index) + " (cycle detected)";
            return report.error;
        }
        ++steps;
        if (steps > tableCount) {
            report.error = GuardError::ChainTooLong;
            report.message = "Packed chain exceeded " +
                             std::to_string(tableCount) + " descriptors";
            return report.error;
        }

        uint8_t raw[16] = {};
        const uint64_t descriptorGpa = tableGpa + uint64_t(index) * 16u;
        if (!memory_->read(descriptorGpa, raw, sizeof(raw))) {
            report.error = GuardError::ReadFault;
            report.message = "failed to read packed descriptor at GPA " +
                             detail::hexU64(descriptorGpa);
            return report.error;
        }
        ++report.descriptorsChecked;

        const uint64_t addr = le64Decode(raw + 0);
        const uint32_t length = le32Decode(raw + 8);
        const uint16_t id = le16Decode(raw + 12);
        const uint16_t flags = le16Decode(raw + 14);
        (void)id;

        if (checkWrap && policy_.strictPackedWrap) {
            GuardError wrapError = checkWrapBits(flags, wrap);
            if (wrapError != GuardError::Ok) {
                report.error = GuardError::PackedWrapMismatch;
                report.message = "Packed descriptor at index " +
                                 std::to_string(index) + " flags=" +
                                 detail::hexU64(static_cast<uint64_t>(flags)) +
                                 " fail wrap check for driver_wrap_counter=" +
                                 std::to_string(wrap) +
                                 " (require AVAIL==" + std::to_string(wrap) +
                                 " and USED!=" + std::to_string(wrap) + ")";
                return report.error;
            }
        }

        const bool hasNext = (flags & packed_desc::F_NEXT) != 0;
        const bool deviceWritable = (flags & packed_desc::F_WRITE) != 0;
        const bool isIndirect = (flags & packed_desc::F_INDIRECT) != 0;

        if (isIndirect && insideIndirectTable) {
            report.error = GuardError::IndirectNested;
            report.message = "Packed INDIRECT descriptor at index " +
                             std::to_string(index) +
                             " inside an indirect table; nesting is forbidden";
            return report.error;
        }

        if (isIndirect) {
            if (hasNext) {
                report.error = GuardError::IndirectNextForbidden;
                report.message = "Packed INDIRECT descriptor at index " +
                                 std::to_string(index) +
                                 " must not set NEXT";
                return report.error;
            }
            if (deviceWritable) {
                report.error = GuardError::IndirectWriteForbidden;
                report.message = "Packed INDIRECT descriptor at index " +
                                 std::to_string(index) +
                                 " must not set WRITE";
                return report.error;
            }
            if (!policy_.allowIndirect) {
                report.error = GuardError::IndirectNotAllowed;
                report.message = "indirect descriptors are disabled by policy";
                return report.error;
            }
            if (length == 0 || (length % 16u) != 0) {
                report.error = GuardError::IndirectBadLength;
                report.message = "Packed indirect table length " +
                                 std::to_string(length) +
                                 " at index " + std::to_string(index) +
                                 " must be non-zero and a multiple of 16";
                return report.error;
            }
            const uint32_t innerCount = length / 16u;
            if (innerCount > mainQueueSize ||
                innerCount > policy_.maxQueueSize) {
                report.error = GuardError::IndirectBadLength;
                report.message = "Packed indirect table has " +
                                 std::to_string(innerCount) +
                                 " descriptors but queue_size is " +
                                 std::to_string(mainQueueSize);
                return report.error;
            }

            uint64_t tableEnd = 0;
            if (!GpaMemoryMap::addNoOverflow(addr, uint64_t(length), tableEnd)) {
                report.error = GuardError::SegmentOverflow;
                report.message = "Packed indirect table addr+len wraps 64-bit";
                return report.error;
            }
            if (!memory_->contains(addr, length, /*requireWrite=*/false)) {
                report.error = GuardError::IndirectTableUnreadable;
                report.message = "Packed indirect table [" +
                                 detail::hexU64(addr) + ", " +
                                 detail::hexU64(tableEnd) +
                                 ") is not in an authorized readable GPA region";
                return report.error;
            }

            ++report.indirectTablesExpanded;
            // Inner packed table entries are plain packed descriptors (their
            // AVAIL/USED wrap bits are not ring coordination state).
            return walkPackedTable(
                addr, innerCount, mainQueueSize, /*startIndex=*/0, wrap,
                /*checkWrap=*/false, /*insideIndirectTable=*/true,
                static_cast<uint8_t>(depth + 1), auditor, report);
        }

        const GuardError segmentError =
            auditor.audit(addr, length, deviceWritable, index, depth);
        if (segmentError != GuardError::Ok) {
            return segmentError;
        }

        if (!hasNext) {
            return GuardError::Ok;
        }

        // Packed chaining is contiguous within the table.
        index = (index + 1u) % tableCount;
    }
}

} // namespace vsafe
