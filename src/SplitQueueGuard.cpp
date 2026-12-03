#include "vsafe/SplitQueueGuard.hpp"

#include "GuardDetail.hpp"

#include "vsafe/GpaMemoryMap.hpp"

namespace vsafe {

SplitQueueGuard::SplitQueueGuard() = default;

SplitQueueGuard::SplitQueueGuard(const GpaMemoryMap& memory,
                                 VirtqueuePolicy policy)
    : memory_(&memory), policy_(policy) {}

void SplitQueueGuard::setMemory(const GpaMemoryMap& memory) {
    memory_ = &memory;
}

void SplitQueueGuard::setPolicy(VirtqueuePolicy policy) {
    policy_ = policy;
}

const VirtqueuePolicy& SplitQueueGuard::policy() const {
    return policy_;
}

bool SplitQueueGuard::readAvailIndex(const SplitQueueConfig& config,
                                     uint16_t& availIndex) const {
    if (memory_ == nullptr) {
        return false;
    }
    // struct virtq_avail { le16 flags; le16 idx; ... };
    return memory_->readLe16(config.availableRingGpa + 2u, availIndex);
}

GuardError SplitQueueGuard::checkGeometry(const SplitQueueConfig& config,
                                          ChainReport& report) const {
    if (memory_ == nullptr) {
        report = failure(GuardError::NotConfigured,
                         "SplitQueueGuard has no GpaMemoryMap attached");
        return GuardError::NotConfigured;
    }
    if (!policy_.valid()) {
        report = failure(GuardError::InvalidArgument, "VirtqueuePolicy is invalid");
        return GuardError::InvalidArgument;
    }

    const uint32_t q = config.queueSize;
    if (q == 0 || q > policy_.maxQueueSize ||
        (policy_.splitRequirePowerOfTwo && !isPowerOfTwo(q))) {
        report.error = GuardError::InvalidQueueSize;
        report.message = "Split queue_size=" + std::to_string(q) +
                         " must be a power of two in [1, " +
                         std::to_string(policy_.maxQueueSize) + "]";
        return report.error;
    }

    const uint64_t descSpan = splitDescriptorSpan(q);
    const uint64_t availSpan = splitAvailableSpan(q, policy_.includeEventFieldsInSpan);
    const uint64_t usedSpan = splitUsedSpan(q, policy_.includeEventFieldsInSpan);

    const detail::Zone zones[] = {
        {config.descriptorTableGpa, descSpan, policy_.splitDescriptorAlignment,
         /*requireWrite=*/false, "Descriptor Table"},
        {config.availableRingGpa, availSpan, policy_.splitAvailableAlignment,
         /*requireWrite=*/false, "Available Ring"},
        {config.usedRingGpa, usedSpan, policy_.splitUsedAlignment,
         /*requireWrite=*/true, "Used Ring"},
    };

    return detail::validateZones(*memory_, policy_, zones,
                                sizeof(zones) / sizeof(zones[0]), report);
}

ChainReport SplitQueueGuard::validateLayout(const SplitQueueConfig& config) const {
    ChainReport report;
    checkGeometry(config, report);
    return report;
}

ChainReport SplitQueueGuard::verifyChainHead(const SplitQueueConfig& config,
                                              uint16_t headIndex) const {
    ChainReport report;
    GuardError error = checkGeometry(config, report);
    if (error != GuardError::Ok) {
        return report;
    }
    if (headIndex >= config.queueSize) {
        report.error = GuardError::HeadIndexOutOfRange;
        report.message = "Split chain head index " + std::to_string(headIndex) +
                         " >= queue_size " + std::to_string(config.queueSize);
        return report;
    }
    return runChainWalk(config, headIndex);
}

ChainReport SplitQueueGuard::verifyAvailChain(const SplitQueueConfig& config,
                                              uint32_t availIdx,
                                              uint32_t lastAvailIdx) const {
    ChainReport report;
    GuardError error = checkGeometry(config, report);
    if (error != GuardError::Ok) {
        return report;
    }

    // virtq_avail.idx is a wrapping le16 counter and the backend cursor is in
    // the same domain. The modular 2^16 delta is the number of entries queued.
    const uint32_t availRaw = static_cast<uint16_t>(availIdx);
    const uint32_t lastRaw = static_cast<uint16_t>(lastAvailIdx);
    const uint32_t pending = (availRaw + 0x10000u - lastRaw) & 0xFFFFu;

    if (pending > config.queueSize) {
        report.error = GuardError::AvailCountExceeded;
        report.message = "avail_idx - last_avail_idx = " +
                         std::to_string(pending) +
                         " exceeds queue_size " +
                         std::to_string(config.queueSize);
        return report;
    }

    // q is a power of two dividing 65536, so the avail ring slot is low bits.
    const uint32_t slot = lastRaw & (config.queueSize - 1u);
    const uint64_t headGpa = config.availableRingGpa + 4u + uint64_t(slot) * 2u;
    uint8_t headRaw[sizeof(uint16_t)] = {};
    if (!memory_->read(headGpa, headRaw, sizeof(headRaw))) {
        report.error = GuardError::ReadFault;
        report.message = "failed to read avail ring entry at " +
                         detail::hexU64(headGpa);
        return report;
    }
    const uint16_t head = le16Decode(headRaw);
    if (head >= config.queueSize) {
        report.error = GuardError::HeadIndexOutOfRange;
        report.message = "avail ring head index " + std::to_string(head) +
                         " >= queue_size " + std::to_string(config.queueSize);
        return report;
    }

    return runChainWalk(config, head);
}

ChainReport SplitQueueGuard::verifyNextAvailable(const SplitQueueConfig& config,
                                                uint32_t lastAvailIdx) const {
    uint16_t availIndex = 0;
    if (!readAvailIndex(config, availIndex)) {
        ChainReport report;
        report.error = GuardError::ReadFault;
        report.message = "failed to read virtq_avail.idx at GPA " +
                         detail::hexU64(config.availableRingGpa + 2u);
        return report;
    }
    return verifyAvailChain(config, availIndex, lastAvailIdx);
}

ChainReport SplitQueueGuard::runChainWalk(const SplitQueueConfig& config,
                                          uint16_t headIndex) const {
    ChainReport report;
    detail::SegmentAuditor auditor(*memory_, policy_, report);
    GuardError error = walkTable(config.descriptorTableGpa, config.queueSize,
                                 config.queueSize, headIndex,
                                 /*insideIndirectTable=*/false, /*depth=*/0,
                                 auditor, report);
    if (error != GuardError::Ok) {
        return report;
    }
    return report;
}

GuardError SplitQueueGuard::walkTable(uint64_t tableGpa, uint32_t tableCount,
                                     uint32_t mainQueueSize,
                                     uint32_t startIndex,
                                     bool insideIndirectTable, uint8_t depth,
                                     detail::SegmentAuditor& auditor,
                                     ChainReport& report) const {
    detail::VisitedBitmap visited(tableCount);
    uint32_t index = startIndex;
    uint32_t steps = 0;

    while (true) {
        if (index >= tableCount) {
            report.error = GuardError::DescriptorIndexOutOfRange;
            report.message = "descriptor index " + std::to_string(index) +
                             " outside table of " + std::to_string(tableCount) +
                             " entries (table at " + detail::hexU64(tableGpa) + ")";
            return report.error;
        }
        if (visited.testAndSet(index)) {
            report.error = GuardError::ChainLoop;
            report.message = "NEXT chain revisits descriptor index " +
                             std::to_string(index) + " (cycle detected)";
            return report.error;
        }
        ++steps;
        if (steps > tableCount) {
            report.error = GuardError::ChainTooLong;
            report.message = "chain exceeded " + std::to_string(tableCount) +
                             " descriptors";
            return report.error;
        }

        const uint64_t descriptorGpa =
            tableGpa + uint64_t(index) * 16u; // bounded: index < tableCount <= 32768
        uint8_t raw[16] = {};
        if (!memory_->read(descriptorGpa, raw, sizeof(raw))) {
            report.error = GuardError::ReadFault;
            report.message = "failed to read descriptor at GPA " +
                              detail::hexU64(descriptorGpa);
            return report.error;
        }
        ++report.descriptorsChecked;

        const uint64_t addr = le64Decode(raw + 0);
        const uint32_t length = le32Decode(raw + 8);
        const uint16_t flags = le16Decode(raw + 12);
        const uint16_t next = le16Decode(raw + 14);

        const bool hasNext = (flags & split_desc::F_NEXT) != 0;
        const bool deviceWritable = (flags & split_desc::F_WRITE) != 0;
        const bool isIndirect = (flags & split_desc::F_INDIRECT) != 0;

        // Rule 2: an indirect table must not itself contain INDIRECT.
        if (isIndirect && insideIndirectTable) {
            report.error = GuardError::IndirectNested;
            report.message = "INDIRECT descriptor at index " +
                             std::to_string(index) +
                             " inside an indirect table; nested indirect tables "
                             "are forbidden";
            return report.error;
        }

        if (isIndirect) {
            if (hasNext) {
                report.error = GuardError::IndirectNextForbidden;
                report.message = "INDIRECT descriptor at index " +
                                 std::to_string(index) +
                                 " must not set NEXT";
                return report.error;
            }
            if (deviceWritable) {
                report.error = GuardError::IndirectWriteForbidden;
                report.message = "INDIRECT descriptor at index " +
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
                report.message = "indirect table length " +
                                 std::to_string(length) +
                                 " at index " + std::to_string(index) +
                                 " must be non-zero and a multiple of 16";
                return report.error;
            }
            const uint32_t innerCount = length / 16u;
            if (innerCount > mainQueueSize ||
                innerCount > policy_.maxQueueSize) {
                report.error = GuardError::IndirectBadLength;
                report.message = "indirect table has " +
                                 std::to_string(innerCount) +
                                 " descriptors but queue_size is " +
                                 std::to_string(mainQueueSize);
                return report.error;
            }

            uint64_t tableEnd = 0;
            if (!GpaMemoryMap::addNoOverflow(addr, uint64_t(length), tableEnd)) {
                report.error = GuardError::SegmentOverflow;
                report.message = "indirect table addr+len wraps 64-bit: addr=" +
                                  detail::hexU64(addr) + " len=" +
                                  std::to_string(length);
                return report.error;
            }
            if (!memory_->contains(addr, length, /*requireWrite=*/false)) {
                report.error = GuardError::IndirectTableUnreadable;
                report.message = "indirect table [" + detail::hexU64(addr) + ", " +
                                 detail::hexU64(tableEnd) +
                                 ") at descriptor index " +
                                 std::to_string(index) +
                                 " is not in an authorized readable GPA region";
                return report.error;
            }

            ++report.indirectTablesExpanded;
            // The indirect table is itself a Split descriptor chain starting at
            // index 0; its inner NEXT fields index within the inner table.
            return walkTable(addr, innerCount, mainQueueSize, /*startIndex=*/0,
                             /*insideIndirectTable=*/true,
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
        if (next >= tableCount) {
            report.error = GuardError::DescriptorIndexOutOfRange;
            report.message = "NEXT index " + std::to_string(next) +
                             " at descriptor " + std::to_string(index) +
                             " >= table count " + std::to_string(tableCount);
            return report.error;
        }
        index = next;
    }
}

} // namespace vsafe
