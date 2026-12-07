#include "srmmu/srmmu.hpp"

#include <algorithm>
#include <cstring>
#include <numeric>
#include <map>
#include <utility>

namespace srmmu {
namespace {

struct WrapRange {
    std::uint32_t address;
    std::uint32_t length;
};

std::vector<WrapRange> splitAtAddressWrap(std::uint32_t address,
                                         std::uint32_t length) {
    if (length == 0) {
        return {};
    }

    const std::uint64_t begin = address;
    const std::uint64_t end = begin + static_cast<std::uint64_t>(length);
    if (end <= kVirtualAddressSpaceSize) {
        return {{address, length}};
    }

    const std::uint32_t firstLength =
        static_cast<std::uint32_t>(kVirtualAddressSpaceSize - begin);
    const std::uint32_t secondLength =
        static_cast<std::uint32_t>(end - kVirtualAddressSpaceSize);
    return {{address, firstLength}, {0, secondLength}};
}

AccessCategory categoryFromOperation(AccessOperation operation,
                                      bool supervisor) noexcept {
    if (operation == AccessOperation::Write) {
        return supervisor ? AccessCategory::SupervisorWrite
                          : AccessCategory::UserWrite;
    }
    if (operation == AccessOperation::Execute) {
        return supervisor ? AccessCategory::SupervisorExecute
                          : AccessCategory::UserExecute;
    }
    return supervisor ? AccessCategory::SupervisorRead
                      : AccessCategory::UserRead;
}

bool intervalsOverlap(std::uint32_t firstBase, std::uint32_t firstSize,
                       std::uint32_t secondBase,
                       std::uint32_t secondSize) noexcept {
    const std::uint64_t firstEnd =
        static_cast<std::uint64_t>(firstBase) + firstSize;
    const std::uint64_t secondEnd =
        static_cast<std::uint64_t>(secondBase) + secondSize;
    return std::max<std::uint64_t>(firstBase, secondBase) <
           std::min(firstEnd, secondEnd);
}

TranslationResult makePermissionFailure(std::uint8_t asi,
                                        const PermissionDecision& decision,
                                        WalkLevel terminalLevel,
                                        std::uint32_t virtualAddress) {
    TranslationResult result;
    result.ok = false;
    result.fault = makeFault(asi, decision.category, decision.fault,
                             WalkLevel::ContextTable, virtualAddress);
    result.fault.level = terminalLevel;
    return result;
}

}  // namespace

std::uint8_t readBe8(const std::uint8_t* data) noexcept {
    return data[0];
}

std::uint16_t readBe16(const std::uint8_t* data) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data[0]) << 8) | data[1]);
}

std::uint32_t readBe32(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 24) |
           (static_cast<std::uint32_t>(data[1]) << 16) |
           (static_cast<std::uint32_t>(data[2]) << 8) |
           static_cast<std::uint32_t>(data[3]);
}

void writeBe32(std::uint8_t* data, std::uint32_t value) noexcept {
    data[0] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
    data[1] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    data[2] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    data[3] = static_cast<std::uint8_t>(value & 0xFFu);
}

std::uint32_t encodeShiftedPointer(std::uint32_t physicalAddress) noexcept {
    return static_cast<std::uint32_t>(
        (static_cast<std::uint64_t>(physicalAddress >> 4) & 0xFFFFFFF0ULL));
}

std::uint32_t decodeShiftedPointer(std::uint32_t encodedPointer) noexcept {
    return static_cast<std::uint32_t>(
        ((static_cast<std::uint64_t>(encodedPointer) & 0xFFFFFFF0ULL) << 4) &
        0xFFFFFFFFULL);
}

std::uint32_t encodePteWord(std::uint32_t physicalBase, std::uint8_t acc,
                            std::uint32_t attributeBits) noexcept {
    std::uint32_t word =
        static_cast<std::uint32_t>((physicalBase >> 4) & 0xFFFFFF00u);
    word |= (static_cast<std::uint32_t>(acc) & 0x7u)
            << kSfsrFaultTypeShift;
    word |= static_cast<std::uint32_t>(EntryType::PageTableEntry);
    word |= attributeBits;
    return word;
}

std::uint32_t encodePtdWord(std::uint32_t tablePhysicalBase) noexcept {
    return encodeShiftedPointer(tablePhysicalBase) |
           static_cast<std::uint32_t>(EntryType::PageTableDescriptor);
}

EntryType entryType(std::uint32_t entryWord) noexcept {
    return static_cast<EntryType>(entryWord & 0x3u);
}

std::uint8_t accessCode(std::uint32_t pteWord) noexcept {
    return static_cast<std::uint8_t>((pteWord >> 2) & 0x7u);
}

std::uint32_t ptePhysicalBase(std::uint32_t pteWord) noexcept {
    return static_cast<std::uint32_t>(
        ((static_cast<std::uint64_t>(pteWord & 0xFFFFFF00u) << 4) &
         0xFFFFFFFFULL));
}

std::uint32_t ptdTableBase(std::uint32_t ptdWord) noexcept {
    return decodeShiftedPointer(ptdWord);
}

bool isNaturallyAligned(std::uint32_t address,
                        std::uint32_t alignment) noexcept {
    return alignment != 0 && (address & (alignment - 1u)) == 0;
}

std::uint32_t RegisterSnapshot::contextTablePhysicalBase() const noexcept {
    return decodeShiftedPointer(ctpr);
}

RegisterSnapshot RegisterSnapshot::fromBigEndianWords(
    const std::uint8_t* words, std::size_t byteCount) {
    RegisterSnapshot snapshot;
    if (words == nullptr || byteCount < 20) {
        return snapshot;
    }
    snapshot.cr = readBe32(words + 0);
    snapshot.ctpr = readBe32(words + 4);
    snapshot.ctx = readBe32(words + 8);
    snapshot.sfsr = readBe32(words + 12);
    snapshot.sfar = readBe32(words + 16);
    return snapshot;
}

MemoryImage::MemoryImage(std::vector<std::uint8_t> bytes,
                         std::uint32_t base)
    : bytes_(std::move(bytes)), base_(base) {}

bool MemoryImage::readBytes(std::uint32_t physicalAddress,
                           std::uint8_t* output,
                           std::size_t length) const {
    if (length == 0) {
        return true;
    }
    if (output == nullptr) {
        return false;
    }

    const std::uint64_t address = physicalAddress;
    const std::uint64_t end = address + static_cast<std::uint64_t>(length);
    const std::uint64_t imageBase = base_;
    const std::uint64_t imageEnd = imageBase + bytes_.size();
    if (address < imageBase || end > imageEnd) {
        return false;
    }

    const std::size_t offset =
        static_cast<std::size_t>(address - imageBase);
    std::memcpy(output, bytes_.data() + offset, length);
    return true;
}

bool MemoryImage::readBe32(std::uint32_t physicalAddress,
                            std::uint32_t& value) const {
    std::uint8_t bytes[4] = {};
    if (!readBytes(physicalAddress, bytes, sizeof(bytes))) {
        return false;
    }
    value = srmmu::readBe32(bytes);
    return true;
}

RequestClassification classifyRequest(std::uint8_t asi,
                                     AccessOperation operation,
                                     bool supervisorMode) noexcept {
    RequestClassification classification;
    classification.asi = asi;

    switch (asi) {
    case kAsiUserInstruction:
        classification.recognized = true;
        classification.supervisor = false;
        classification.category = AccessCategory::UserExecute;
        break;
    case kAsiSupervisorInstruction:
        classification.recognized = true;
        classification.supervisor = true;
        classification.category = AccessCategory::SupervisorExecute;
        break;
    case kAsiUserData:
        classification.recognized = true;
        classification.supervisor = false;
        classification.category =
            operation == AccessOperation::Write ? AccessCategory::UserWrite
                                                : AccessCategory::UserRead;
        break;
    case kAsiSupervisorData:
        classification.recognized = true;
        classification.supervisor = true;
        classification.category =
            operation == AccessOperation::Write
                ? AccessCategory::SupervisorWrite
                : AccessCategory::SupervisorRead;
        break;
    case kAsiLeonBypass:
        classification.recognized = true;
        classification.bypassAsi = true;
        classification.supervisor = supervisorMode;
        classification.category =
            categoryFromOperation(operation, supervisorMode);
        break;
    default:
        classification.recognized = false;
        classification.supervisor = supervisorMode;
        classification.category =
            categoryFromOperation(operation, supervisorMode);
        break;
    }
    return classification;
}

bool permissionAllowed(std::uint8_t acc, AccessCategory category) noexcept {
    static constexpr bool kMatrix[8][6] = {
        {true, true, false, false, false, false},
        {true, true, false, false, true, true},
        {true, true, true, true, false, false},
        {true, true, true, true, true, true},
        {false, false, true, true, false, false},
        {true, true, false, false, false, true},
        {false, true, false, true, false, false},
        {false, true, false, true, false, true},
    };
    return kMatrix[acc & 0x7u][static_cast<std::size_t>(category)];
}

PermissionDecision evaluatePermission(std::uint8_t acc, std::uint8_t asi,
                                     AccessOperation operation,
                                     bool supervisorMode) noexcept {
    const RequestClassification classification =
        classifyRequest(asi, operation, supervisorMode);
    PermissionDecision decision;
    decision.category = classification.category;

    if (!classification.recognized) {
        decision.allowed = false;
        decision.fault = FaultType::IllegalAsi;
        return decision;
    }

    decision.allowed = permissionAllowed(acc, classification.category);
    if (decision.allowed) {
        decision.fault = FaultType::None;
        return decision;
    }

    const bool userCategory =
        classification.category == AccessCategory::UserRead ||
        classification.category == AccessCategory::UserExecute ||
        classification.category == AccessCategory::UserWrite;
    decision.fault = (userCategory && (acc & 0x7u) >= 6)
                         ? FaultType::PrivilegeViolation
                         : FaultType::AccessProtection;
    return decision;
}

FaultInfo makeFault(std::uint8_t asi, AccessCategory category, FaultType type,
                    WalkLevel level, std::uint32_t virtualAddress) noexcept {
    FaultInfo fault;
    fault.valid = true;
    fault.asi = asi;
    fault.category = category;
    fault.type = type;
    fault.level = level;
    fault.virtualAddress = virtualAddress;
    fault.encodedFaultField =
        (static_cast<std::uint32_t>(level) & 0x3u) << kSfsrLevelShift |
        (static_cast<std::uint32_t>(type) & 0x7u)
            << kSfsrFaultTypeShift;
    fault.sfsr = buildSfsr(fault, false);
    return fault;
}

std::uint32_t buildSfsr(const FaultInfo& fault, bool overwrite) noexcept {
    std::uint32_t sfsr = kSfsrFaultValid;
    if (overwrite) {
        sfsr |= kSfsrOverwrite;
    }
    sfsr |= (static_cast<std::uint32_t>(fault.category) & 0x7u)
            << kSfsrAccessTypeShift;
    sfsr |= fault.encodedFaultField &
            (kSfsrLevelMask | kSfsrFaultTypeMask);
    sfsr |= (static_cast<std::uint32_t>(fault.asi) & 0xFFu)
            << kSfsrAsiShift;
    return sfsr;
}

const char* faultTypeName(FaultType type) noexcept {
    switch (type) {
    case FaultType::None:
        return "none";
    case FaultType::InvalidEntry:
        return "invalid-entry";
    case FaultType::AccessProtection:
        return "access-protection";
    case FaultType::PrivilegeViolation:
        return "privilege-violation";
    case FaultType::Translation:
        return "translation";
    case FaultType::BusError:
        return "bus-error";
    case FaultType::IllegalAsi:
        return "illegal-asi";
    }
    return "unknown";
}

const char* accessCategoryName(AccessCategory category) noexcept {
    switch (category) {
    case AccessCategory::UserRead:
        return "user-read";
    case AccessCategory::SupervisorRead:
        return "supervisor-read";
    case AccessCategory::UserExecute:
        return "user-execute";
    case AccessCategory::SupervisorExecute:
        return "supervisor-execute";
    case AccessCategory::UserWrite:
        return "user-write";
    case AccessCategory::SupervisorWrite:
        return "supervisor-write";
    }
    return "unknown";
}

SrmmuWalker::SrmmuWalker(const MemoryImage& memory) noexcept
    : memory_(memory) {}

bool SrmmuWalker::readEntry(std::uint32_t address,
                            std::uint32_t& word) const {
    return memory_.readBe32(address, word);
}

TranslationResult SrmmuWalker::fail(std::uint8_t asi,
                                     AccessCategory category, FaultType type,
                                     WalkLevel level,
                                     std::uint32_t virtualAddress) const {
    TranslationResult result;
    result.ok = false;
    result.fault = makeFault(asi, category, type, level, virtualAddress);
    return result;
}

TranslationResult SrmmuWalker::translate(const RegisterSnapshot& registers,
                                         std::uint32_t virtualAddress,
                                         std::uint8_t asi,
                                         AccessOperation operation,
                                         bool supervisorMode) const {
    return translateContext(registers.contextNumber(), registers,
                            virtualAddress, asi, operation, supervisorMode);
}

TranslationResult SrmmuWalker::translateContext(
    std::uint8_t context, const RegisterSnapshot& registers,
    std::uint32_t virtualAddress, std::uint8_t asi,
    AccessOperation operation, bool supervisorMode) const {
    return walk(context, registers, virtualAddress, asi, operation,
                supervisorMode);
}

TranslationResult SrmmuWalker::walk(
    std::uint8_t context, const RegisterSnapshot& registers,
    std::uint32_t virtualAddress, std::uint8_t asi,
    AccessOperation operation, bool supervisorMode) const {
    const RequestClassification request =
        classifyRequest(asi, operation, supervisorMode);
    if (!request.recognized || request.bypassAsi) {
        return fail(asi, request.category, FaultType::IllegalAsi,
                    WalkLevel::ContextTable, virtualAddress);
    }

    const std::uint32_t contextTableBase =
        registers.contextTablePhysicalBase();
    const std::uint32_t contextEntryAddress =
        contextTableBase + static_cast<std::uint32_t>(context) * 4u;

    std::uint32_t contextWord = 0;
    if (!readEntry(contextEntryAddress, contextWord)) {
        return fail(asi, request.category, FaultType::Translation,
                    WalkLevel::ContextTable, virtualAddress);
    }
    if (entryType(contextWord) != EntryType::PageTableDescriptor) {
        const FaultType faultType =
            entryType(contextWord) == EntryType::Invalid
                ? FaultType::InvalidEntry
                : FaultType::Translation;
        return fail(asi, request.category, faultType,
                    WalkLevel::ContextTable, virtualAddress);
    }

    const std::uint32_t level1Table = ptdTableBase(contextWord);
    const std::uint32_t level1Index = (virtualAddress >> 24) & 0xFFu;
    const std::uint32_t level1Address =
        level1Table + level1Index * 4u;

    std::uint32_t level1Word = 0;
    if (!readEntry(level1Address, level1Word)) {
        return fail(asi, request.category, FaultType::Translation,
                    WalkLevel::Level1, virtualAddress);
    }

    const EntryType level1Type = entryType(level1Word);
    if (level1Type == EntryType::Invalid) {
        return fail(asi, request.category, FaultType::InvalidEntry,
                    WalkLevel::Level1, virtualAddress);
    }
    if (level1Type == EntryType::Reserved) {
        return fail(asi, request.category, FaultType::Translation,
                    WalkLevel::Level1, virtualAddress);
    }
    if (level1Type == EntryType::PageTableEntry) {
        const std::uint32_t physicalBase = ptePhysicalBase(level1Word);
        if (!isNaturallyAligned(physicalBase, kPageSize16MiB)) {
            return fail(asi, request.category, FaultType::Translation,
                        WalkLevel::Level1, virtualAddress);
        }
        const PermissionDecision permission =
            evaluatePermission(accessCode(level1Word), asi, operation,
                               supervisorMode);
        if (!permission.allowed) {
            return makePermissionFailure(asi, permission,
                                         WalkLevel::Level1, virtualAddress);
        }
        TranslationResult result;
        result.ok = true;
        result.mapping.virtualPageBase =
            virtualAddress & ~(kPageSize16MiB - 1u);
        result.mapping.physicalBase = physicalBase;
        result.mapping.pageSize = kPageSize16MiB;
        result.mapping.acc = accessCode(level1Word);
        result.mapping.entryWord = level1Word;
        result.mapping.terminalLevel = WalkLevel::Level1;
        return result;
    }

    const std::uint32_t level2Table = ptdTableBase(level1Word);
    const std::uint32_t level2Index = (virtualAddress >> 18) & 0x3Fu;
    const std::uint32_t level2Address =
        level2Table + level2Index * 4u;

    std::uint32_t level2Word = 0;
    if (!readEntry(level2Address, level2Word)) {
        return fail(asi, request.category, FaultType::Translation,
                    WalkLevel::Level2, virtualAddress);
    }

    const EntryType level2Type = entryType(level2Word);
    if (level2Type == EntryType::Invalid) {
        return fail(asi, request.category, FaultType::InvalidEntry,
                    WalkLevel::Level2, virtualAddress);
    }
    if (level2Type == EntryType::Reserved) {
        return fail(asi, request.category, FaultType::Translation,
                    WalkLevel::Level2, virtualAddress);
    }
    if (level2Type == EntryType::PageTableEntry) {
        const std::uint32_t physicalBase = ptePhysicalBase(level2Word);
        if (!isNaturallyAligned(physicalBase, kPageSize256KiB)) {
            return fail(asi, request.category, FaultType::Translation,
                        WalkLevel::Level2, virtualAddress);
        }
        const PermissionDecision permission =
            evaluatePermission(accessCode(level2Word), asi, operation,
                               supervisorMode);
        if (!permission.allowed) {
            return makePermissionFailure(asi, permission,
                                         WalkLevel::Level2, virtualAddress);
        }
        TranslationResult result;
        result.ok = true;
        result.mapping.virtualPageBase =
            virtualAddress & ~(kPageSize256KiB - 1u);
        result.mapping.physicalBase = physicalBase;
        result.mapping.pageSize = kPageSize256KiB;
        result.mapping.acc = accessCode(level2Word);
        result.mapping.entryWord = level2Word;
        result.mapping.terminalLevel = WalkLevel::Level2;
        return result;
    }

    const std::uint32_t level3Table = ptdTableBase(level2Word);
    const std::uint32_t level3Index = (virtualAddress >> 12) & 0x3Fu;
    const std::uint32_t level3Address =
        level3Table + level3Index * 4u;

    std::uint32_t level3Word = 0;
    if (!readEntry(level3Address, level3Word)) {
        return fail(asi, request.category, FaultType::Translation,
                    WalkLevel::Level3, virtualAddress);
    }

    const EntryType level3Type = entryType(level3Word);
    if (level3Type != EntryType::PageTableEntry) {
        const FaultType faultType =
            level3Type == EntryType::Invalid ? FaultType::InvalidEntry
                                             : FaultType::Translation;
        return fail(asi, request.category, faultType, WalkLevel::Level3,
                    virtualAddress);
    }

    const std::uint32_t physicalBase = ptePhysicalBase(level3Word);
    if (!isNaturallyAligned(physicalBase, kPageSize4KiB)) {
        return fail(asi, request.category, FaultType::Translation,
                    WalkLevel::Level3, virtualAddress);
    }

    const PermissionDecision permission =
        evaluatePermission(accessCode(level3Word), asi, operation,
                           supervisorMode);
    if (!permission.allowed) {
        return makePermissionFailure(asi, permission,
                                     WalkLevel::Level3, virtualAddress);
    }

    TranslationResult result;
    result.ok = true;
    result.mapping.virtualPageBase = virtualAddress & ~(kPageSize4KiB - 1u);
    result.mapping.physicalBase = physicalBase;
    result.mapping.pageSize = kPageSize4KiB;
    result.mapping.acc = accessCode(level3Word);
    result.mapping.entryWord = level3Word;
    result.mapping.terminalLevel = WalkLevel::Level3;
    return result;
}

SrmmuEngine::SrmmuEngine(const MemoryImage& memory,
                         RegisterSnapshot registers) noexcept
    : memory_(memory), registers_(std::move(registers)) {}

void SrmmuEngine::clearFaultStatus() noexcept {
    registers_.sfsr = 0;
    registers_.sfar = 0;
    lastFault_ = FaultInfo{};
}

void SrmmuEngine::latchFault(const FaultInfo& fault) {
    FaultInfo latched = fault;
    const bool overwrite = registers_.sfsr != 0;
    latched.sfsr = buildSfsr(latched, overwrite);
    registers_.sfsr = latched.sfsr;
    registers_.sfar = latched.virtualAddress;
    lastFault_ = latched;
}

AccessOutcome SrmmuEngine::accessBypass(const MemoryRequest& request) const {
    AccessOutcome outcome;
    outcome.allowed = true;
    for (const WrapRange& range : splitAtAddressWrap(request.address,
                                                     request.length)) {
        ResolvedSegment segment;
        segment.virtualAddress = range.address;
        segment.length = range.length;
        segment.physicalAddress = range.address;
        outcome.segments.push_back(segment);
    }
    return outcome;
}

AccessOutcome SrmmuEngine::access(const MemoryRequest& request) {
    AccessOutcome outcome;
    const RequestClassification classification =
        classifyRequest(request.asi, request.operation, request.supervisor);

    if (classification.bypassAsi) {
        if (!classification.supervisor) {
            const FaultInfo fault =
                makeFault(request.asi, classification.category,
                         FaultType::PrivilegeViolation,
                         WalkLevel::ContextTable, request.address);
            latchFault(fault);
            outcome.allowed = false;
            outcome.fault = lastFault_;
            outcome.sfsr = registers_.sfsr;
            outcome.sfar = registers_.sfar;
            return outcome;
        }
        return accessBypass(request);
    }

    if (!classification.recognized) {
        const FaultInfo fault =
            makeFault(request.asi, classification.category,
                      FaultType::IllegalAsi, WalkLevel::ContextTable,
                      request.address);
        latchFault(fault);
        outcome.allowed = false;
        outcome.fault = lastFault_;
        outcome.sfsr = registers_.sfsr;
        outcome.sfar = registers_.sfar;
        return outcome;
    }

    if (!registers_.mmuEnabled()) {
        outcome.allowed = true;
        outcome.mmuDisabled = true;
        for (const WrapRange& range : splitAtAddressWrap(request.address,
                                                         request.length)) {
            ResolvedSegment segment;
            segment.virtualAddress = range.address;
            segment.length = range.length;
            segment.physicalAddress = range.address;
            outcome.segments.push_back(segment);
        }
        return outcome;
    }

    const SrmmuWalker walker(memory_);
    for (const WrapRange& range : splitAtAddressWrap(request.address,
                                                     request.length)) {
        std::uint64_t cursor = range.address;
        const std::uint64_t rangeEnd =
            static_cast<std::uint64_t>(range.address) + range.length;

        while (cursor < rangeEnd) {
            const std::uint32_t virtualAddress =
                static_cast<std::uint32_t>(cursor);
            const TranslationResult translation = walker.translate(
                registers_, virtualAddress, request.asi, request.operation,
                request.supervisor);

            if (!translation.ok) {
                latchFault(translation.fault);
                outcome.allowed = false;
                outcome.fault = lastFault_;
                outcome.sfsr = registers_.sfsr;
                outcome.sfar = registers_.sfar;
                return outcome;
            }

            const Mapping& mapping = translation.mapping;
            const std::uint64_t pageEnd =
                static_cast<std::uint64_t>(mapping.virtualPageBase) +
                mapping.pageSize;
            const std::uint64_t segmentEnd = std::min(rangeEnd, pageEnd);
            const std::uint32_t segmentLength =
                static_cast<std::uint32_t>(segmentEnd - cursor);
            const std::uint32_t pageOffset =
                virtualAddress - mapping.virtualPageBase;

            ResolvedSegment segment;
            segment.virtualAddress = virtualAddress;
            segment.length = segmentLength;
            segment.physicalAddress = mapping.physicalBase + pageOffset;
            segment.mapping = mapping;
            outcome.segments.push_back(segment);
            cursor = segmentEnd;
        }
    }

    outcome.allowed = true;
    return outcome;
}

RegisterWriteResult SrmmuEngine::writeMmuRegister(
    std::uint8_t registerOffset, std::uint32_t value, bool supervisor) {
    RegisterWriteResult result;
    switch (registerOffset) {
    case 0x00:
        result.oldValue = registers_.cr;
        break;
    case 0x04:
        result.oldValue = registers_.ctpr;
        break;
    case 0x08:
        result.oldValue = registers_.ctx;
        break;
    case 0x0C:
        result.oldValue = registers_.sfsr;
        break;
    case 0x10:
        result.oldValue = registers_.sfar;
        break;
    default:
        return result;
    }

    if (!supervisor) {
        const FaultInfo fault =
            makeFault(kAsiSrmmuRegisters, AccessCategory::UserWrite,
                       FaultType::PrivilegeViolation,
                       WalkLevel::ContextTable, registerOffset);
        latchFault(fault);
        result.accepted = false;
        result.newValue = result.oldValue;
        result.fault = lastFault_;
        return result;
    }

    switch (registerOffset) {
    case 0x00:
        registers_.cr = value;
        break;
    case 0x04:
        registers_.ctpr = value;
        break;
    case 0x08:
        registers_.ctx = value;
        break;
    case 0x0C:
        registers_.sfsr = value;
        break;
    case 0x10:
        registers_.sfar = value;
        break;
    }

    result.accepted = true;
    result.newValue = value;
    return result;
}

bool AuditReport::hasExclusiveCrossContextAlias() const noexcept {
    for (const PhysicalAlias& alias : aliases) {
        if (alias.touchesExclusivePage) {
            return true;
        }
    }
    return false;
}

AuditReport auditCrossContextAliases(const MemoryImage& memory,
                                     const RegisterSnapshot& registers,
                                     const AuditOptions& options) {
    AuditReport report;
    std::vector<std::uint8_t> contexts = options.contexts;
    if (contexts.empty()) {
        contexts.reserve(256);
        for (unsigned context = 0; context < 256; ++context) {
            contexts.push_back(static_cast<std::uint8_t>(context));
        }
    }

    const std::uint32_t contextTableBase =
        registers.contextTablePhysicalBase();

    for (std::uint8_t context : contexts) {
        std::uint32_t contextWord = 0;
        const std::uint32_t contextAddress =
            contextTableBase + static_cast<std::uint32_t>(context) * 4u;
        if (!memory.readBe32(contextAddress, contextWord) ||
            entryType(contextWord) != EntryType::PageTableDescriptor) {
            continue;
        }

        const std::uint32_t level1Table = ptdTableBase(contextWord);
        for (unsigned index1 = 0; index1 < 256; ++index1) {
            std::uint32_t level1Word = 0;
            const std::uint32_t level1Address =
                level1Table + static_cast<std::uint32_t>(index1) * 4u;
            if (!memory.readBe32(level1Address, level1Word)) {
                continue;
            }

            if (entryType(level1Word) == EntryType::PageTableEntry) {
                PhysicalOwner owner;
                owner.context = context;
                owner.virtualAddress = index1 << 24;
                owner.level = WalkLevel::Level1;
                owner.physicalBase = ptePhysicalBase(level1Word);
                owner.size = kPageSize16MiB;
                owner.acc = accessCode(level1Word);
                report.mappings.push_back(owner);
                continue;
            }
            if (entryType(level1Word) != EntryType::PageTableDescriptor) {
                continue;
            }

            const std::uint32_t level2Table = ptdTableBase(level1Word);
            for (unsigned index2 = 0; index2 < 64; ++index2) {
                std::uint32_t level2Word = 0;
                const std::uint32_t level2Address =
                    level2Table + static_cast<std::uint32_t>(index2) * 4u;
                if (!memory.readBe32(level2Address, level2Word)) {
                    continue;
                }

                if (entryType(level2Word) == EntryType::PageTableEntry) {
                    PhysicalOwner owner;
                    owner.context = context;
                    owner.virtualAddress =
                        (index1 << 24) | (index2 << 18);
                    owner.level = WalkLevel::Level2;
                    owner.physicalBase = ptePhysicalBase(level2Word);
                    owner.size = kPageSize256KiB;
                    owner.acc = accessCode(level2Word);
                    report.mappings.push_back(owner);
                    continue;
                }
                if (entryType(level2Word) !=
                    EntryType::PageTableDescriptor) {
                    continue;
                }

                const std::uint32_t level3Table = ptdTableBase(level2Word);
                for (unsigned index3 = 0; index3 < 64; ++index3) {
                    std::uint32_t level3Word = 0;
                    const std::uint32_t level3Address =
                        level3Table +
                        static_cast<std::uint32_t>(index3) * 4u;
                    if (!memory.readBe32(level3Address, level3Word)) {
                        continue;
                    }
                    if (entryType(level3Word) !=
                        EntryType::PageTableEntry) {
                        continue;
                    }

                    PhysicalOwner owner;
                    owner.context = context;
                    owner.virtualAddress =
                        (index1 << 24) | (index2 << 18) | (index3 << 12);
                    owner.level = WalkLevel::Level3;
                    owner.physicalBase = ptePhysicalBase(level3Word);
                    owner.size = kPageSize4KiB;
                    owner.acc = accessCode(level3Word);
                    report.mappings.push_back(owner);
                }
            }
        }
    }

    const std::size_t recordCount = report.mappings.size();
    std::vector<std::size_t> parent(recordCount);
    std::iota(parent.begin(), parent.end(), 0);

    auto findRoot = [&parent](std::size_t index) {
        std::size_t root = index;
        while (parent[root] != root) {
            root = parent[root];
        }
        while (parent[index] != index) {
            const std::size_t next = parent[index];
            parent[index] = root;
            index = next;
        }
        return root;
    };
    auto unite = [&findRoot, &parent](std::size_t first,
                                       std::size_t second) {
        const std::size_t firstRoot = findRoot(first);
        const std::size_t secondRoot = findRoot(second);
        if (firstRoot != secondRoot) {
            parent[secondRoot] = firstRoot;
        }
    };

    for (std::size_t first = 0; first < recordCount; ++first) {
        for (std::size_t second = first + 1; second < recordCount;
             ++second) {
            const PhysicalOwner& left = report.mappings[first];
            const PhysicalOwner& right = report.mappings[second];
            if (left.context == right.context) {
                continue;
            }
            if (intervalsOverlap(left.physicalBase, left.size,
                                right.physicalBase, right.size)) {
                unite(first, second);
            }
        }
    }

    std::map<std::size_t, std::vector<std::size_t>> groups;
    for (std::size_t index = 0; index < recordCount; ++index) {
        groups[findRoot(index)].push_back(index);
    }

    for (const auto& entry : groups) {
        const std::vector<std::size_t>& indices = entry.second;
        bool crossContext = false;
        for (std::size_t index : indices) {
            for (std::size_t other : indices) {
                if (report.mappings[index].context !=
                    report.mappings[other].context) {
                    crossContext = true;
                    break;
                }
            }
            if (crossContext) {
                break;
            }
        }
        if (!crossContext) {
            continue;
        }

        PhysicalAlias alias;
        alias.physicalStart = 0xFFFFFFFFu;
        alias.physicalEnd = 0;
        for (std::size_t index : indices) {
            const PhysicalOwner& owner = report.mappings[index];
            alias.owners.push_back(owner);
            alias.physicalStart = std::min(alias.physicalStart,
                                            owner.physicalBase);
            alias.physicalEnd = std::max(
                alias.physicalEnd,
                static_cast<std::uint32_t>(
                    static_cast<std::uint64_t>(owner.physicalBase) +
                    owner.size));

            for (std::uint32_t exclusivePage : options.exclusivePhysicalPages) {
                const std::uint32_t exclusiveBase =
                    exclusivePage & ~(kPageSize4KiB - 1u);
                if (intervalsOverlap(owner.physicalBase, owner.size,
                                     exclusiveBase, kPageSize4KiB)) {
                    alias.touchesExclusivePage = true;
                }
            }
        }
        report.aliases.push_back(std::move(alias));
    }

    return report;
}

}  // namespace srmmu
