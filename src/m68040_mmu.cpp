#include "m68040_mmu.hpp"

#include <algorithm>

namespace m68040 {

namespace {

constexpr std::uint64_t kAddressSpaceSize = 0x100000000ull;

bool rangeFits(std::uint32_t base, std::uint32_t length) noexcept {
    return static_cast<std::uint64_t>(base) +
               static_cast<std::uint64_t>(length) <=
           kAddressSpaceSize;
}

bool isWriteAccess(AccessType access) noexcept {
    return access == AccessType::DataWrite ||
           access == AccessType::DataReadModifyWrite;
}

bool isInstructionFetch(AccessType access) noexcept {
    return access == AccessType::InstructionFetch;
}

bool transparentRegisterMatches(std::uint32_t ttr,
                                std::uint32_t logicalAddress,
                                Privilege privilege) noexcept {
    if ((ttr & bits::kTtrEnable) == 0) {
        return false;
    }

    const std::uint8_t logicalBase =
        static_cast<std::uint8_t>((logicalAddress & bits::kTtrLogicalBaseMask) >>
                                  24);
    const std::uint8_t base =
        static_cast<std::uint8_t>((ttr & bits::kTtrLogicalBaseMask) >> 24);
    const std::uint8_t mask =
        static_cast<std::uint8_t>((ttr & bits::kTtrLogicalMaskMask) >> 16);
    if (((base ^ logicalBase) & static_cast<std::uint8_t>(~mask)) != 0) {
        return false;
    }

    const std::uint8_t supervisorField =
        static_cast<std::uint8_t>((ttr & bits::kTtrSupervisorFieldMask) >> 13);
    switch (supervisorField) {
        case 0:
            return privilege == Privilege::User;
        case 1:
            return privilege == Privilege::Supervisor;
        default:
            return true;
    }
}

AccessClass transparentAccessClass(std::uint32_t ttr) noexcept {
    const std::uint8_t supervisorField =
        static_cast<std::uint8_t>((ttr & bits::kTtrSupervisorFieldMask) >> 13);
    switch (supervisorField) {
        case 0:
            return AccessClass::UserOnly;
        case 1:
            return AccessClass::SupervisorOnly;
        default:
            return AccessClass::UserAndSupervisor;
    }
}

TranslationResult makeFault(FaultCode code,
                            std::uint32_t logicalAddress,
                            std::uint32_t descriptorAddress = 0) noexcept {
    TranslationResult result;
    result.fault = code;
    result.faultAddress = logicalAddress;
    result.faultDescriptorAddress = descriptorAddress;
    return result;
}

DescriptorType descriptorType(std::uint32_t descriptor) noexcept {
    return static_cast<DescriptorType>(descriptor & bits::kDescriptorTypeMask);
}

std::uint32_t readDescriptor(PhysicalMemory& memory,
                             std::uint32_t address,
                             bool& ok) noexcept {
    std::uint8_t bytes[4] = {0, 0, 0, 0};
    ok = memory.readBytes(address, bytes, sizeof(bytes));
    if (!ok) {
        return 0;
    }
    return M68040Mmu::decodeBigEndian32(bytes);
}

}  // namespace

const char* faultName(FaultCode code) noexcept {
    switch (code) {
        case FaultCode::None:
            return "none";
        case FaultCode::InvalidAccessSize:
            return "invalid access size";
        case FaultCode::AccessCrossesTooManyPages:
            return "access crosses more than two pages";
        case FaultCode::LogicalAddressOverflow:
            return "logical address range wraps";
        case FaultCode::TranslationTableMisaligned:
            return "translation table misaligned";
        case FaultCode::TranslationTableOutOfBounds:
            return "translation table out of bounds";
        case FaultCode::DescriptorReadError:
            return "descriptor read error";
        case FaultCode::InvalidRootDescriptor:
            return "invalid root descriptor";
        case FaultCode::InvalidPointerDescriptor:
            return "invalid pointer descriptor";
        case FaultCode::InvalidPageDescriptor:
            return "invalid page descriptor";
        case FaultCode::UpperLevelIndirect:
            return "indirect descriptor at upper level";
        case FaultCode::IndirectChain:
            return "chained indirect page descriptor";
        case FaultCode::IndirectDescriptorMisaligned:
            return "indirect descriptor misaligned";
        case FaultCode::IndirectDescriptorOutOfBounds:
            return "indirect descriptor out of bounds";
        case FaultCode::PageDescriptorMisaligned:
            return "page descriptor misaligned";
        case FaultCode::PhysicalAddressOverflow:
            return "physical address overflow";
        case FaultCode::SupervisorOnly:
            return "supervisor-only page";
        case FaultCode::WriteProtected:
            return "write-protected page";
        case FaultCode::TransparentWriteProtected:
            return "write-protected transparent region";
    }
    return "unknown fault";
}

std::uint16_t M68040Mmu::decodeBigEndian16(const std::uint8_t* bytes) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(bytes[0]) << 8) |
        static_cast<std::uint16_t>(bytes[1]));
}

std::uint32_t M68040Mmu::decodeBigEndian32(const std::uint8_t* bytes) noexcept {
    return (static_cast<std::uint32_t>(bytes[0]) << 24) |
           (static_cast<std::uint32_t>(bytes[1]) << 16) |
           (static_cast<std::uint32_t>(bytes[2]) << 8) |
           static_cast<std::uint32_t>(bytes[3]);
}

bool M68040Mmu::setTcFromBigEndian(const std::uint8_t* bytes,
                                   std::size_t byteCount) noexcept {
    if (bytes == nullptr || byteCount != 2) {
        return false;
    }
    tc_ = decodeBigEndian16(bytes);
    return true;
}

bool M68040Mmu::setSrpFromBigEndian(const std::uint8_t* bytes,
                                    std::size_t byteCount) noexcept {
    if (bytes == nullptr || byteCount != 4) {
        return false;
    }
    srp_ = decodeBigEndian32(bytes);
    return true;
}

bool M68040Mmu::setUrpFromBigEndian(const std::uint8_t* bytes,
                                    std::size_t byteCount) noexcept {
    if (bytes == nullptr || byteCount != 4) {
        return false;
    }
    urp_ = decodeBigEndian32(bytes);
    return true;
}

bool M68040Mmu::setItt0FromBigEndian(const std::uint8_t* bytes,
                                     std::size_t byteCount) noexcept {
    if (bytes == nullptr || byteCount != 4) {
        return false;
    }
    itt0_ = decodeBigEndian32(bytes);
    return true;
}

bool M68040Mmu::setItt1FromBigEndian(const std::uint8_t* bytes,
                                     std::size_t byteCount) noexcept {
    if (bytes == nullptr || byteCount != 4) {
        return false;
    }
    itt1_ = decodeBigEndian32(bytes);
    return true;
}

bool M68040Mmu::setDtt0FromBigEndian(const std::uint8_t* bytes,
                                     std::size_t byteCount) noexcept {
    if (bytes == nullptr || byteCount != 4) {
        return false;
    }
    dtt0_ = decodeBigEndian32(bytes);
    return true;
}

bool M68040Mmu::setDtt1FromBigEndian(const std::uint8_t* bytes,
                                     std::size_t byteCount) noexcept {
    if (bytes == nullptr || byteCount != 4) {
        return false;
    }
    dtt1_ = decodeBigEndian32(bytes);
    return true;
}

TranslationResult M68040Mmu::translate(std::uint32_t logicalAddress,
                                       AccessType access,
                                       Privilege privilege,
                                       std::uint32_t byteCount) const {
    if (byteCount == 0) {
        return makeFault(FaultCode::InvalidAccessSize, logicalAddress);
    }
    if (!rangeFits(logicalAddress, byteCount)) {
        return makeFault(FaultCode::LogicalAddressOverflow, logicalAddress);
    }

    const std::uint32_t pageSizeValue = pageSize();
    std::array<PageSegment, 2> pending{};
    std::size_t pendingCount = 0;
    std::uint32_t current = logicalAddress;
    std::uint32_t remaining = byteCount;

    while (remaining != 0 && pendingCount < pending.size()) {
        const TranslationResult single =
            translateSingle(current, access, privilege);
        if (!single.ok) {
            TranslationResult fault = single;
            fault.faultAddress = current;
            fault.segmentCount = 0;
            return fault;
        }

        const std::uint32_t offset = current & (pageSizeValue - 1u);
        const std::uint32_t segmentLength =
            std::min(remaining, pageSizeValue - offset);
        pending[pendingCount].logicalAddress = current;
        pending[pendingCount].physicalAddress = single.physicalAddress;
        pending[pendingCount].length = segmentLength;
        pending[pendingCount].attributes = single.attributes;
        ++pendingCount;

        current += segmentLength;
        remaining -= segmentLength;
    }

    if (remaining != 0) {
        return makeFault(FaultCode::AccessCrossesTooManyPages,
                         logicalAddress);
    }

    TranslationResult result;
    result.ok = true;
    result.physicalAddress = pending[0].physicalAddress;
    result.attributes = pending[0].attributes;
    result.segments = pending;
    result.segmentCount = pendingCount;
    return result;
}

TranslationResult M68040Mmu::translateSingle(std::uint32_t logicalAddress,
                                             AccessType access,
                                             Privilege privilege) const {
    const bool instructionFetch = isInstructionFetch(access);
    const bool write = isWriteAccess(access);

    const std::array<std::uint32_t, 2> transparentRegisters = {
        instructionFetch ? itt0_ : dtt0_,
        instructionFetch ? itt1_ : dtt1_};

    for (const std::uint32_t ttr : transparentRegisters) {
        if (!transparentRegisterMatches(ttr, logicalAddress, privilege)) {
            continue;
        }

        TranslationAttributes attributes;
        attributes.cacheMode = static_cast<CacheMode>(
            (ttr & bits::kTtrCacheModeMask) >> 5);
        attributes.accessClass = transparentAccessClass(ttr);
        attributes.writeProtected =
            (ttr & bits::kTtrWriteProtect) != 0;
        attributes.source = TranslationSource::Transparent;

        if (write && attributes.writeProtected) {
            TranslationResult fault = makeFault(
                FaultCode::TransparentWriteProtected, logicalAddress);
            fault.attributes = attributes;
            return fault;
        }

        TranslationResult result;
        result.ok = true;
        result.physicalAddress = logicalAddress;
        result.attributes = attributes;
        return result;
    }

    // On the M68040, disabling paged translation leaves TTRs active. A miss
    // in all selected TTRs becomes an identity mapping.
    if (!pagingEnabled()) {
        TranslationResult result;
        result.ok = true;
        result.physicalAddress = logicalAddress;
        result.attributes.source = TranslationSource::DefaultIdentity;
        return result;
    }

    const std::uint32_t rootPointer =
        privilege == Privilege::Supervisor ? srp_ : urp_;
    if ((rootPointer & (bits::kRootTableAlignment - 1u)) != 0) {
        return makeFault(FaultCode::TranslationTableMisaligned,
                         logicalAddress, rootPointer);
    }
    if (!rangeFits(rootPointer, bits::kRootTableBytes)) {
        return makeFault(FaultCode::TranslationTableOutOfBounds,
                         logicalAddress, rootPointer);
    }

    const std::uint32_t rootIndex = (logicalAddress >> 25) & 0x7Fu;
    const std::uint64_t rootEntryAddress =
        static_cast<std::uint64_t>(rootPointer) +
        static_cast<std::uint64_t>(rootIndex) * sizeof(std::uint32_t);
    if (rootEntryAddress + sizeof(std::uint32_t) > kAddressSpaceSize) {
        return makeFault(FaultCode::TranslationTableOutOfBounds,
                         logicalAddress,
                         static_cast<std::uint32_t>(rootEntryAddress));
    }

    bool readOk = false;
    const std::uint32_t rootDescriptor =
        readDescriptor(*memory_, static_cast<std::uint32_t>(rootEntryAddress),
                       readOk);
    if (!readOk) {
        return makeFault(FaultCode::DescriptorReadError, logicalAddress,
                         static_cast<std::uint32_t>(rootEntryAddress));
    }
    if (descriptorType(rootDescriptor) == DescriptorType::Invalid) {
        return makeFault(FaultCode::InvalidRootDescriptor, logicalAddress,
                         static_cast<std::uint32_t>(rootEntryAddress));
    }
    if (descriptorType(rootDescriptor) == DescriptorType::Indirect) {
        return makeFault(FaultCode::UpperLevelIndirect, logicalAddress,
                         static_cast<std::uint32_t>(rootEntryAddress));
    }

    bool writeProtected =
        (rootDescriptor & bits::kTableDescriptorWriteProtect) != 0;

    const std::uint32_t pointerBase =
        rootDescriptor & bits::kTableDescriptorAddressMask;
    if ((pointerBase & (bits::kPointerTableAlignment - 1u)) != 0) {
        return makeFault(FaultCode::TranslationTableMisaligned,
                         logicalAddress, pointerBase);
    }
    if (!rangeFits(pointerBase, bits::kPointerTableBytes)) {
        return makeFault(FaultCode::TranslationTableOutOfBounds,
                         logicalAddress, pointerBase);
    }

    const std::uint32_t pointerIndex = (logicalAddress >> 18) & 0x7Fu;
    const std::uint64_t pointerEntryAddress =
        static_cast<std::uint64_t>(pointerBase) +
        static_cast<std::uint64_t>(pointerIndex) * sizeof(std::uint32_t);
    if (pointerEntryAddress + sizeof(std::uint32_t) > kAddressSpaceSize) {
        return makeFault(FaultCode::TranslationTableOutOfBounds,
                         logicalAddress,
                         static_cast<std::uint32_t>(pointerEntryAddress));
    }

    const std::uint32_t pointerDescriptor =
        readDescriptor(*memory_,
                       static_cast<std::uint32_t>(pointerEntryAddress),
                       readOk);
    if (!readOk) {
        return makeFault(FaultCode::DescriptorReadError, logicalAddress,
                         static_cast<std::uint32_t>(pointerEntryAddress));
    }
    if (descriptorType(pointerDescriptor) == DescriptorType::Invalid) {
        return makeFault(FaultCode::InvalidPointerDescriptor, logicalAddress,
                         static_cast<std::uint32_t>(pointerEntryAddress));
    }
    if (descriptorType(pointerDescriptor) == DescriptorType::Indirect) {
        return makeFault(FaultCode::UpperLevelIndirect, logicalAddress,
                         static_cast<std::uint32_t>(pointerEntryAddress));
    }

    writeProtected =
        writeProtected ||
        ((pointerDescriptor & bits::kTableDescriptorWriteProtect) != 0);

    const std::uint32_t pageTableBase =
        pointerDescriptor & bits::kTableDescriptorAddressMask;
    if ((pageTableBase & (bits::kPageTableAlignment - 1u)) != 0) {
        return makeFault(FaultCode::TranslationTableMisaligned,
                         logicalAddress, pageTableBase);
    }
    if (!rangeFits(pageTableBase, bits::kPageTableBytes)) {
        return makeFault(FaultCode::TranslationTableOutOfBounds,
                         logicalAddress, pageTableBase);
    }

    const bool eightKPages =
        (tc_ & bits::kTcPage8K) != 0;
    const std::uint32_t pageIndex =
        eightKPages ? ((logicalAddress >> 13) & 0x1Fu)
                    : ((logicalAddress >> 12) & 0x3Fu);
    const std::uint64_t pageEntryAddress =
        static_cast<std::uint64_t>(pageTableBase) +
        static_cast<std::uint64_t>(pageIndex) * sizeof(std::uint32_t);
    if (pageEntryAddress + sizeof(std::uint32_t) > kAddressSpaceSize) {
        return makeFault(FaultCode::TranslationTableOutOfBounds,
                         logicalAddress,
                         static_cast<std::uint32_t>(pageEntryAddress));
    }

    std::uint32_t pageDescriptor =
        readDescriptor(*memory_, static_cast<std::uint32_t>(pageEntryAddress),
                       readOk);
    if (!readOk) {
        return makeFault(FaultCode::DescriptorReadError, logicalAddress,
                         static_cast<std::uint32_t>(pageEntryAddress));
    }

    if (descriptorType(pageDescriptor) == DescriptorType::Invalid) {
        return makeFault(FaultCode::InvalidPageDescriptor, logicalAddress,
                         static_cast<std::uint32_t>(pageEntryAddress));
    }

    if (descriptorType(pageDescriptor) == DescriptorType::Indirect) {
        const std::uint32_t indirectAddress =
            pageDescriptor & bits::kIndirectAddressMask;
        if ((indirectAddress & (sizeof(std::uint32_t) - 1u)) != 0) {
            return makeFault(FaultCode::IndirectDescriptorMisaligned,
                             logicalAddress, indirectAddress);
        }
        if (!rangeFits(indirectAddress, sizeof(std::uint32_t))) {
            return makeFault(FaultCode::IndirectDescriptorOutOfBounds,
                             logicalAddress, indirectAddress);
        }

        std::uint8_t targetBytes[4] = {0, 0, 0, 0};
        const bool targetReadOk =
            memory_->readBytes(indirectAddress, targetBytes,
                               sizeof(targetBytes));
        if (!targetReadOk) {
            return makeFault(FaultCode::DescriptorReadError, logicalAddress,
                             indirectAddress);
        }

        const std::uint32_t targetDescriptor =
            decodeBigEndian32(targetBytes);

        if (descriptorType(targetDescriptor) == DescriptorType::Indirect) {
            return makeFault(FaultCode::IndirectChain, logicalAddress,
                             indirectAddress);
        }
        if (descriptorType(targetDescriptor) == DescriptorType::Invalid) {
            return makeFault(FaultCode::InvalidPageDescriptor, logicalAddress,
                             indirectAddress);
        }
        pageDescriptor = targetDescriptor;
    }

    const std::uint32_t physicalBase =
        pageDescriptor &
        (eightKPages ? bits::kPage8KPhysicalAddressMask
                     : bits::kPage4KPhysicalAddressMask);
    const std::uint32_t pageSizeValue = eightKPages ? 8192u : 4096u;
    if ((physicalBase & (pageSizeValue - 1u)) != 0) {
        return makeFault(FaultCode::PageDescriptorMisaligned, logicalAddress,
                         static_cast<std::uint32_t>(pageEntryAddress));
    }
    if (!rangeFits(physicalBase, pageSizeValue)) {
        return makeFault(FaultCode::PhysicalAddressOverflow, logicalAddress,
                         physicalBase);
    }

    TranslationAttributes attributes;
    if (eightKPages) {
        attributes.cacheMode = static_cast<CacheMode>(
            (pageDescriptor & bits::kPage8KCacheModeMask) >> 6);
        attributes.global =
            (pageDescriptor & bits::kPage8KGlobal) != 0;
        attributes.accessClass =
            (pageDescriptor & bits::kPage8KSupervisor) != 0
                ? AccessClass::SupervisorOnly
                : AccessClass::UserAndSupervisor;
        attributes.writeProtected =
            writeProtected ||
            ((pageDescriptor & bits::kPage8KWriteProtect) != 0);
        attributes.used =
            (pageDescriptor & bits::kPage8KUsed) != 0;
        attributes.modified =
            (pageDescriptor & bits::kPage8KModified) != 0;
    } else {
        attributes.cacheMode = static_cast<CacheMode>(
            (pageDescriptor & bits::kPage4KCacheModeMask) >> 5);
        attributes.global =
            (pageDescriptor & bits::kPage4KGlobal) != 0;
        attributes.accessClass =
            (pageDescriptor & bits::kPage4KSupervisor) != 0
                ? AccessClass::SupervisorOnly
                : AccessClass::UserAndSupervisor;
        attributes.writeProtected =
            writeProtected ||
            ((pageDescriptor & bits::kPage4KWriteProtect) != 0);
        attributes.used =
            (pageDescriptor & bits::kPage4KUsed) != 0;
        attributes.modified =
            (pageDescriptor & bits::kPage4KModified) != 0;
    }
    attributes.source = TranslationSource::Paged;

    const bool supervisorOnly =
        attributes.accessClass == AccessClass::SupervisorOnly;
    if (privilege == Privilege::User && supervisorOnly) {
        TranslationResult fault = makeFault(
            FaultCode::SupervisorOnly, logicalAddress,
            static_cast<std::uint32_t>(pageEntryAddress));
        fault.attributes = attributes;
        return fault;
    }
    if (write && attributes.writeProtected) {
        TranslationResult fault = makeFault(
            FaultCode::WriteProtected, logicalAddress,
            static_cast<std::uint32_t>(pageEntryAddress));
        fault.attributes = attributes;
        return fault;
    }

    const std::uint32_t pageOffset = logicalAddress & (pageSizeValue - 1u);
    const std::uint64_t physicalAddress =
        static_cast<std::uint64_t>(physicalBase) + pageOffset;
    if (physicalAddress >= kAddressSpaceSize) {
        return makeFault(FaultCode::PhysicalAddressOverflow, logicalAddress,
                         physicalBase);
    }

    TranslationResult result;
    result.ok = true;
    result.physicalAddress = static_cast<std::uint32_t>(physicalAddress);
    result.attributes = attributes;
    return result;
}

}  // namespace m68040
