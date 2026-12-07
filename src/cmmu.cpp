#include "mc88200/cmmu.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <sstream>
#include <utility>

namespace mc88200 {
namespace {

constexpr std::uint32_t kPageMask = kPageSize - 1U;
constexpr std::uint32_t kBlockMask = kBlockSize - 1U;
constexpr std::uint32_t kPageFrameMask = 0xFFFFF000U;
constexpr std::uint64_t kAddressSpaceSize = 0x100000000ULL;

constexpr std::uint16_t kStreamVersion = 1U;
constexpr std::uint32_t kStreamMagic = 0x4D433838U;  // "MC88"
constexpr std::size_t kHeaderSize = 188U;
constexpr std::size_t kBatcRecordSize = 16U;
constexpr std::size_t kDescriptorRecordSize = 8U;

constexpr std::uint32_t kTeBit = 1U << 0;
constexpr std::uint32_t kCiBit = 1U << 1;
constexpr std::uint32_t kGlobalBit = 1U << 2;
constexpr std::uint32_t kWriteThroughBit = 1U << 3;

constexpr std::uint32_t kBatcValidBit = 1U << 0;
constexpr std::uint32_t kBatcSupervisorBit = 1U << 1;
constexpr std::uint32_t kBatcWriteProtectBit = 1U << 2;

constexpr std::uint32_t kDescriptorValidBit = 1U << 0;
constexpr std::uint32_t kDescriptorWriteProtectBit = 1U << 1;
constexpr std::uint32_t kDescriptorSupervisorBit = 1U << 2;
constexpr std::uint32_t kDescriptorCiBit = 1U << 3;
constexpr std::uint32_t kDescriptorGlobalBit = 1U << 4;
constexpr std::uint32_t kDescriptorWriteThroughBit = 1U << 5;

[[nodiscard]] std::uint16_t readU16(const std::uint8_t* bytes,
                                   std::size_t offset) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(bytes[offset]) << 8U) |
        static_cast<std::uint16_t>(bytes[offset + 1U]));
}

[[nodiscard]] std::uint32_t readU32(const std::uint8_t* bytes,
                                   std::size_t offset) noexcept {
    return (static_cast<std::uint32_t>(bytes[offset]) << 24U) |
           (static_cast<std::uint32_t>(bytes[offset + 1U]) << 16U) |
           (static_cast<std::uint32_t>(bytes[offset + 2U]) << 8U) |
           static_cast<std::uint32_t>(bytes[offset + 3U]);
}

[[noreturn]] void decodeFailure(const std::string& message) {
    throw StateDecodeError("MC88200 state stream: " + message);
}

[[nodiscard]] SystemControl decodeControlWord(std::uint32_t word) noexcept {
    SystemControl control;
    control.translationEnabled = (word & kTeBit) != 0;
    control.cacheInhibit = (word & kCiBit) != 0;
    control.global = (word & kGlobalBit) != 0;
    control.writeThrough = (word & kWriteThroughBit) != 0;
    return control;
}

[[nodiscard]] AreaPointer decodeAreaPointer(std::uint32_t word) noexcept {
    AreaPointer area;
    area.segmentTableBase = word & kPageFrameMask;
    area.translationEnabled = (word & kTeBit) != 0;
    area.cacheInhibit = (word & kCiBit) != 0;
    area.global = (word & kGlobalBit) != 0;
    area.writeThrough = (word & kWriteThroughBit) != 0;
    return area;
}

[[nodiscard]] SegmentDescriptor decodeSegmentDescriptor(
    std::uint32_t word) noexcept {
    SegmentDescriptor descriptor;
    descriptor.pageTableBase = word & kPageFrameMask;
    descriptor.valid = (word & kDescriptorValidBit) != 0;
    descriptor.writeProtect = (word & kDescriptorWriteProtectBit) != 0;
    descriptor.supervisorProtect =
        (word & kDescriptorSupervisorBit) != 0;
    descriptor.cacheInhibit = (word & kDescriptorCiBit) != 0;
    descriptor.global = (word & kDescriptorGlobalBit) != 0;
    descriptor.writeThrough = (word & kDescriptorWriteThroughBit) != 0;
    return descriptor;
}

[[nodiscard]] PageDescriptor decodePageDescriptor(
    std::uint32_t word) noexcept {
    PageDescriptor descriptor;
    descriptor.physicalPageBase = word & kPageFrameMask;
    descriptor.valid = (word & kDescriptorValidBit) != 0;
    descriptor.writeProtect = (word & kDescriptorWriteProtectBit) != 0;
    descriptor.supervisorProtect =
        (word & kDescriptorSupervisorBit) != 0;
    descriptor.cacheInhibit = (word & kDescriptorCiBit) != 0;
    descriptor.global = (word & kDescriptorGlobalBit) != 0;
    descriptor.writeThrough = (word & kDescriptorWriteThroughBit) != 0;
    return descriptor;
}

[[nodiscard]] RegisterWriteResult denyWrite(std::string message) {
    RegisterWriteResult result;
    result.accepted = false;
    result.code = FaultCode::RegisterWriteDenied;
    result.message = std::move(message);
    return result;
}

[[nodiscard]] Fault makeFault(FaultCode code,
                              std::uint32_t address,
                              std::uint64_t length) {
    Fault fault;
    fault.code = code;
    fault.address = address;
    fault.length = length;
    return fault;
}

[[nodiscard]] bool isSupervisorOnlyBatc(std::size_t index,
                                        const BatcEntry& entry) noexcept {
    return entry.supervisorProtect || entry.hardwiredIo || index >= 8U;
}

}  // namespace

const char* toString(FaultCode code) noexcept {
    switch (code) {
        case FaultCode::None:
            return "none";
        case FaultCode::InvalidRequest:
            return "invalid request";
        case FaultCode::AddressWrap:
            return "32-bit address wrap";
        case FaultCode::BatcMultiHit:
            return "BATC multi-hit conflict";
        case FaultCode::SupervisorProtection:
            return "supervisor protection violation";
        case FaultCode::WriteProtection:
            return "write protection violation";
        case FaultCode::SegmentDescriptorMissing:
            return "segment descriptor missing";
        case FaultCode::SegmentInvalid:
            return "segment descriptor invalid";
        case FaultCode::PageDescriptorMissing:
            return "page descriptor missing";
        case FaultCode::PageInvalid:
            return "page descriptor invalid";
        case FaultCode::RegisterWriteDenied:
            return "register write denied";
    }
    return "unknown fault";
}

const char* toString(TranslationPath path) noexcept {
    switch (path) {
        case TranslationPath::None:
            return "none";
        case TranslationPath::Identity:
            return "identity";
        case TranslationPath::Batc:
            return "BATC";
        case TranslationPath::PageTable:
            return "page table";
    }
    return "unknown path";
}

std::uint32_t TranslationTables::segmentDescriptorAddress(
    std::uint32_t segmentTableBase,
    std::uint32_t segmentIndex) noexcept {
    return (segmentTableBase & kPageFrameMask) +
           (segmentIndex * sizeof(std::uint32_t));
}

std::uint32_t TranslationTables::pageDescriptorAddress(
    std::uint32_t pageTableBase,
    std::uint32_t pageIndex) noexcept {
    return (pageTableBase & kPageFrameMask) +
           (pageIndex * sizeof(std::uint32_t));
}

bool TranslationTables::setSegment(std::uint32_t segmentTableBase,
                                   std::uint32_t segmentIndex,
                                   const SegmentDescriptor& descriptor) {
    if (segmentIndex >= kSegmentTableEntries) {
        return false;
    }
    segments_[segmentDescriptorAddress(segmentTableBase, segmentIndex)] =
        descriptor;
    return true;
}

bool TranslationTables::setPage(std::uint32_t pageTableBase,
                                std::uint32_t pageIndex,
                                const PageDescriptor& descriptor) {
    if (pageIndex >= kPageTableEntries) {
        return false;
    }
    pages_[pageDescriptorAddress(pageTableBase, pageIndex)] = descriptor;
    return true;
}

bool TranslationTables::setSegmentAtAddress(
    std::uint32_t descriptorAddress,
    const SegmentDescriptor& descriptor) {
    if ((descriptorAddress & 0x3U) != 0U) {
        return false;
    }
    segments_[descriptorAddress] = descriptor;
    return true;
}

bool TranslationTables::setPageAtAddress(
    std::uint32_t descriptorAddress,
    const PageDescriptor& descriptor) {
    if ((descriptorAddress & 0x3U) != 0U) {
        return false;
    }
    pages_[descriptorAddress] = descriptor;
    return true;
}

const SegmentDescriptor* TranslationTables::findSegment(
    std::uint32_t descriptorAddress) const noexcept {
    const auto iterator = segments_.find(descriptorAddress);
    return iterator == segments_.end() ? nullptr : &iterator->second;
}

const PageDescriptor* TranslationTables::findPage(
    std::uint32_t descriptorAddress) const noexcept {
    const auto iterator = pages_.find(descriptorAddress);
    return iterator == pages_.end() ? nullptr : &iterator->second;
}

CmmuState::CmmuState() noexcept {
    batcEntries[8].hardwiredIo = true;
    batcEntries[9].hardwiredIo = true;
}

AreaPointer& CmmuState::area(AddressSpace space) noexcept {
    return space == AddressSpace::Supervisor ? sapr : uapr;
}

const AreaPointer& CmmuState::area(AddressSpace space) const noexcept {
    return space == AddressSpace::Supervisor ? sapr : uapr;
}

Cmmu::Cmmu(CmmuState state) : state_(std::move(state)) {}

CmmuState Cmmu::decodeState(const std::vector<std::uint8_t>& bytes) {
    return decodeState(bytes.data(), bytes.size());
}

CmmuState Cmmu::decodeState(const std::uint8_t* bytes, std::size_t size) {
    if (bytes == nullptr) {
        decodeFailure("null input");
    }
    if (size < kHeaderSize) {
        decodeFailure("truncated header");
    }
    if (readU32(bytes, 0U) != kStreamMagic) {
        decodeFailure("bad magic");
    }
    if (readU16(bytes, 4U) != kStreamVersion) {
        decodeFailure("unsupported version");
    }
    const std::uint32_t declaredSize = readU32(bytes, 8U);
    if (static_cast<std::uint64_t>(declaredSize) !=
        static_cast<std::uint64_t>(size)) {
        decodeFailure("declared size does not match input");
    }

    CmmuState state;
    state.sctr = decodeControlWord(readU32(bytes, 12U));
    state.sapr = decodeAreaPointer(readU32(bytes, 16U));
    state.uapr = decodeAreaPointer(readU32(bytes, 20U));

    std::size_t offset = 24U;
    for (std::size_t index = 0; index < state.batcEntries.size(); ++index) {
        BatcEntry entry;
        entry.logicalBlockBase = readU32(bytes, offset);
        entry.physicalBlockBase = readU32(bytes, offset + 4U);
        const std::uint32_t flags = readU32(bytes, offset + 8U);
        entry.valid = (flags & kBatcValidBit) != 0;
        entry.supervisorProtect = (flags & kBatcSupervisorBit) != 0;
        entry.writeProtect = (flags & kBatcWriteProtectBit) != 0;
        entry.hardwiredIo = index >= 8U;
        state.batcEntries[index] = entry;
        offset += kBatcRecordSize;
    }

    const std::uint32_t segmentCount = readU32(bytes, offset);
    offset += sizeof(std::uint32_t);
    if (segmentCount >
        (size - offset) / kDescriptorRecordSize) {
        decodeFailure("segment record count exceeds stream size");
    }
    for (std::uint32_t index = 0; index < segmentCount; ++index) {
        const std::uint32_t address = readU32(bytes, offset);
        const std::uint32_t word = readU32(bytes, offset + 4U);
        offset += kDescriptorRecordSize;
        if ((address & 0x3U) != 0U) {
            decodeFailure("unaligned segment descriptor address");
        }
        if (state.tables.findSegment(address) != nullptr) {
            decodeFailure("duplicate segment descriptor address");
        }
        state.tables.setSegmentAtAddress(
            address, decodeSegmentDescriptor(word));
    }

    if (offset + sizeof(std::uint32_t) > size) {
        decodeFailure("missing page record count");
    }
    const std::uint32_t pageCount = readU32(bytes, offset);
    offset += sizeof(std::uint32_t);
    if (pageCount > (size - offset) / kDescriptorRecordSize) {
        decodeFailure("page record count exceeds stream size");
    }
    for (std::uint32_t index = 0; index < pageCount; ++index) {
        const std::uint32_t address = readU32(bytes, offset);
        const std::uint32_t word = readU32(bytes, offset + 4U);
        offset += kDescriptorRecordSize;
        if ((address & 0x3U) != 0U) {
            decodeFailure("unaligned page descriptor address");
        }
        if (state.tables.findPage(address) != nullptr) {
            decodeFailure("duplicate page descriptor address");
        }
        state.tables.setPageAtAddress(address, decodePageDescriptor(word));
    }

    if (offset != size) {
        decodeFailure("trailing bytes after page records");
    }
    return state;
}

Cmmu Cmmu::fromBinary(const std::vector<std::uint8_t>& bytes) {
    return Cmmu(decodeState(bytes));
}

Cmmu Cmmu::fromBinary(const std::uint8_t* bytes, std::size_t size) {
    return Cmmu(decodeState(bytes, size));
}

AccessResult Cmmu::access(AccessKind kind,
                          AccessLevel level,
                          std::uint32_t address,
                          std::uint64_t length) const {
    AccessRequest request;
    request.address = address;
    request.length = length;
    request.kind = kind;
    request.level = level;
    return access(request);
}

AccessResult Cmmu::access(const AccessRequest& request) const {
    AccessResult result;
    result.allowed = false;

    if (request.length == 0U) {
        result.fault =
            makeFault(FaultCode::InvalidRequest, request.address, 0U);
        return result;
    }

    const std::uint64_t end =
        static_cast<std::uint64_t>(request.address) + request.length;
    if (end > kAddressSpaceSize) {
        result.fault =
            makeFault(FaultCode::AddressWrap, request.address, request.length);
        return result;
    }

    std::uint64_t cursor = request.address;
    while (cursor < end) {
        const std::uint64_t nextPage =
            ((cursor >> kPageOffsetBits) + 1U) << kPageOffsetBits;
        const std::uint64_t nextBlock =
            ((cursor >> 19U) + 1U) << 19U;
        const std::uint64_t segmentEnd =
            std::min(end, std::min(nextPage, nextBlock));
        const std::uint64_t segmentLength = segmentEnd - cursor;
        const AccessResult segmentResult =
            checkSegment(request,
                         static_cast<std::uint32_t>(cursor),
                         segmentLength);
        result.bytesChecked += segmentLength;
        if (!segmentResult.allowed) {
            result.allowed = false;
            result.fault = segmentResult.fault;
            if (!segmentResult.segments.empty()) {
                result.segments.push_back(segmentResult.segments.front());
            }
            return result;
        }
        if (!segmentResult.segments.empty()) {
            result.segments.push_back(segmentResult.segments.front());
        }
        cursor = segmentEnd;
    }

    result.allowed = true;
    return result;
}

AccessResult Cmmu::checkSegment(const AccessRequest& request,
                                std::uint32_t address,
                                std::uint64_t length) const {
    AccessResult result;
    result.allowed = false;

    const AreaPointer& area =
        state_.area(request.level == AccessLevel::Supervisor
                         ? AddressSpace::Supervisor
                         : AddressSpace::User);

    AccessSegment segment;
    segment.address = address;
    segment.length = length;

    if (!state_.sctr.translationEnabled || !area.translationEnabled) {
        segment.path = TranslationPath::Identity;
        segment.physicalAddress = address;
        segment.effectiveCacheInhibit =
            state_.sctr.cacheInhibit || area.cacheInhibit;
        segment.effectiveGlobal = state_.sctr.global || area.global;
        segment.effectiveWriteThrough =
            state_.sctr.writeThrough || area.writeThrough;
        result.allowed = true;
        result.segments.push_back(segment);
        return result;
    }

    const Fault batcFault = checkBatc(request, address, length, segment);
    if (batcFault.occurred()) {
        result.fault = batcFault;
        if (segment.path == TranslationPath::Batc) {
            result.segments.push_back(segment);
        }
        return result;
    }
    if (segment.path == TranslationPath::Batc) {
        result.allowed = true;
        result.segments.push_back(segment);
        return result;
    }

    const Fault pageFault = checkPageTable(request, address, length, segment);
    if (pageFault.occurred()) {
        result.fault = pageFault;
        if (segment.path == TranslationPath::PageTable) {
            result.segments.push_back(segment);
        }
        return result;
    }

    result.allowed = true;
    result.segments.push_back(segment);
    return result;
}

Fault Cmmu::checkBatc(const AccessRequest& request,
                      std::uint32_t address,
                      std::uint64_t length,
                      AccessSegment& segment) const {
    std::array<std::uint32_t, 10> matches{};
    std::size_t matchCount = 0;
    const std::uint32_t logicalBlock = address & ~kBlockMask;

    for (std::size_t index = 0; index < state_.batcEntries.size(); ++index) {
        const BatcEntry& entry = state_.batcEntries[index];
        if (entry.valid && entry.logicalBlockAddress() == logicalBlock) {
            matches[matchCount++] = static_cast<std::uint32_t>(index);
        }
    }

    if (matchCount == 0U) {
        return Fault{};
    }
    if (matchCount > 1U) {
        Fault fault =
            makeFault(FaultCode::BatcMultiHit, address, length);
        fault.batcIndices.assign(matches.begin(),
                                 matches.begin() +
                                     static_cast<std::ptrdiff_t>(matchCount));
        return fault;
    }

    const std::uint32_t index = matches[0];
    const BatcEntry& entry = state_.batcEntries[index];
    const AreaPointer& area =
        state_.area(request.level == AccessLevel::Supervisor
                         ? AddressSpace::Supervisor
                         : AddressSpace::User);

    segment.path = TranslationPath::Batc;
    segment.batcIndex = index;
    segment.physicalAddress =
        entry.physicalBlockAddress() | (address & kBlockMask);
    segment.effectiveSupervisorProtect =
        isSupervisorOnlyBatc(index, entry);
    segment.effectiveWriteProtect = entry.writeProtect;
    segment.effectiveCacheInhibit =
        state_.sctr.cacheInhibit || area.cacheInhibit;
    segment.effectiveGlobal = state_.sctr.global || area.global;
    segment.effectiveWriteThrough =
        state_.sctr.writeThrough || area.writeThrough;

    if (request.level == AccessLevel::User &&
        segment.effectiveSupervisorProtect) {
        return makeFault(FaultCode::SupervisorProtection, address, length);
    }
    if (request.kind == AccessKind::Write &&
        segment.effectiveWriteProtect) {
        return makeFault(FaultCode::WriteProtection, address, length);
    }
    return Fault{};
}

Fault Cmmu::checkPageTable(const AccessRequest& request,
                           std::uint32_t address,
                           std::uint64_t length,
                           AccessSegment& segment) const {
    const AddressSpace space =
        request.level == AccessLevel::Supervisor ? AddressSpace::Supervisor
                                                  : AddressSpace::User;
    const AreaPointer& area = state_.area(space);

    const std::uint32_t segmentIndex =
        (address >> 22U) & ((1U << kSegmentIndexBits) - 1U);
    const std::uint32_t pageIndex =
        (address >> kPageOffsetBits) & ((1U << kPageIndexBits) - 1U);
    const std::uint32_t segmentAddress =
        TranslationTables::segmentDescriptorAddress(
            area.segmentTableAddress(), segmentIndex);

    const SegmentDescriptor* segmentDescriptor =
        state_.tables.findSegment(segmentAddress);
    if (segmentDescriptor == nullptr) {
        return makeFault(FaultCode::SegmentDescriptorMissing, address, length);
    }
    if (!segmentDescriptor->valid) {
        return makeFault(FaultCode::SegmentInvalid, address, length);
    }

    const std::uint32_t pageAddress =
        TranslationTables::pageDescriptorAddress(
            segmentDescriptor->pageTableAddress(), pageIndex);
    const PageDescriptor* pageDescriptor =
        state_.tables.findPage(pageAddress);
    if (pageDescriptor == nullptr) {
        return makeFault(FaultCode::PageDescriptorMissing, address, length);
    }
    if (!pageDescriptor->valid) {
        return makeFault(FaultCode::PageInvalid, address, length);
    }

    segment.path = TranslationPath::PageTable;
    segment.segmentIndex = segmentIndex;
    segment.pageIndex = pageIndex;
    segment.physicalAddress =
        pageDescriptor->physicalPageAddress() | (address & kPageMask);

    segment.effectiveSupervisorProtect =
        segmentDescriptor->supervisorProtect ||
        pageDescriptor->supervisorProtect;
    segment.effectiveWriteProtect =
        segmentDescriptor->writeProtect || pageDescriptor->writeProtect;
    segment.effectiveCacheInhibit =
        state_.sctr.cacheInhibit || area.cacheInhibit ||
        segmentDescriptor->cacheInhibit || pageDescriptor->cacheInhibit;
    segment.effectiveGlobal =
        state_.sctr.global || area.global || segmentDescriptor->global ||
        pageDescriptor->global;
    segment.effectiveWriteThrough =
        state_.sctr.writeThrough || area.writeThrough ||
        segmentDescriptor->writeThrough || pageDescriptor->writeThrough;

    if (request.level == AccessLevel::User &&
        segment.effectiveSupervisorProtect) {
        return makeFault(FaultCode::SupervisorProtection, address, length);
    }
    if (request.kind == AccessKind::Write &&
        segment.effectiveWriteProtect) {
        return makeFault(FaultCode::WriteProtection, address, length);
    }
    return Fault{};
}

RegisterWriteResult Cmmu::writeSctr(AccessLevel level,
                                    const SystemControl& value) {
    if (level == AccessLevel::User) {
        return denyWrite(
            "user mode may not write SCTR (translation/protection control)");
    }
    state_.sctr = value;
    return RegisterWriteResult{};
}

RegisterWriteResult Cmmu::writeAreaPointer(AccessLevel level,
                                           AddressSpace target,
                                           const AreaPointer& value) {
    if (level == AccessLevel::User) {
        return denyWrite(
            "user mode may not write SAPR/UAPR (area pointer control)");
    }
    state_.area(target) = value;
    return RegisterWriteResult{};
}

RegisterWriteResult Cmmu::writeBwp(AccessLevel level,
                                   std::size_t index,
                                   const BatcEntry& value) {
    if (index >= state_.batcEntries.size()) {
        return denyWrite("BWP index out of range");
    }
    if (index >= 8U) {
        return denyWrite("BATC8-BATC9 are hardwired I/O entries");
    }
    if (level == AccessLevel::User) {
        return denyWrite(
            "user mode may not write BWP0-BWP7 (translation/protection control)");
    }

    BatcEntry next = value;
    next.hardwiredIo = false;
    state_.batcEntries[index] = next;
    return RegisterWriteResult{};
}

}  // namespace mc88200
