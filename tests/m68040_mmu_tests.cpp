#include "m68040_mmu.hpp"

#include <cstring>
#include <iostream>
#include <vector>

namespace {

int failures = 0;

#define CHECK(expression)                                                    \
    do {                                                                     \
        if (!(expression)) {                                                 \
            std::cerr << __FILE__ << ':' << __LINE__                         \
                      << ": check failed: " #expression << '\n';             \
            ++failures;                                                      \
        }                                                                    \
    } while (false)

class TestMemory final : public m68040::PhysicalMemory {
public:
    explicit TestMemory(std::size_t size = 0x10000)
        : bytes_(size, 0) {}

    bool readBytes(std::uint32_t physicalAddress,
                   std::uint8_t* destination,
                   std::size_t length) override {
        const std::uint64_t begin = physicalAddress;
        const std::uint64_t end = begin + length;
        if (destination == nullptr ||
            end > static_cast<std::uint64_t>(bytes_.size())) {
            return false;
        }
        std::memcpy(destination, bytes_.data() + physicalAddress, length);
        return true;
    }

    void write8(std::uint32_t address, std::uint8_t value) {
        bytes_.at(address) = value;
    }

    void write16BigEndian(std::uint32_t address, std::uint16_t value) {
        bytes_.at(address) = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
        bytes_.at(address + 1) =
            static_cast<std::uint8_t>(value & 0xFFu);
    }

    void write32BigEndian(std::uint32_t address, std::uint32_t value) {
        bytes_.at(address) = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
        bytes_.at(address + 1) =
            static_cast<std::uint8_t>((value >> 16) & 0xFFu);
        bytes_.at(address + 2) =
            static_cast<std::uint8_t>((value >> 8) & 0xFFu);
        bytes_.at(address + 3) =
            static_cast<std::uint8_t>(value & 0xFFu);
    }

private:
    std::vector<std::uint8_t> bytes_;
};

constexpr std::uint32_t kRootTable = 0x1000;
constexpr std::uint32_t kPointerTable = 0x2000;
constexpr std::uint32_t kPageTable4K = 0x3000;
constexpr std::uint32_t kPageTable8K = 0x5000;

std::uint32_t tableDescriptor(
    std::uint32_t pointerTable,
    bool writeProtect = false,
    m68040::DescriptorType type = m68040::DescriptorType::ResidentAlternate) {
    return (pointerTable & m68040::bits::kTableDescriptorAddressMask) |
           (writeProtect ? m68040::bits::kTableDescriptorWriteProtect : 0u) |
           static_cast<std::uint32_t>(type);
}

std::uint32_t pageDescriptor4K(
    std::uint32_t physicalPage,
    std::uint32_t flags = 0,
    m68040::DescriptorType type = m68040::DescriptorType::ResidentAlternate) {
    return (physicalPage & m68040::bits::kPage4KPhysicalAddressMask) |
           flags | static_cast<std::uint32_t>(type);
}

std::uint32_t pageDescriptor8K(
    std::uint32_t physicalPage,
    std::uint32_t flags = 0,
    m68040::DescriptorType type = m68040::DescriptorType::ResidentAlternate) {
    return (physicalPage & m68040::bits::kPage8KPhysicalAddressMask) |
           flags | static_cast<std::uint32_t>(type);
}

std::uint32_t transparentTranslation(std::uint8_t base,
                                     std::uint8_t mask,
                                     bool enable,
                                     std::uint8_t supervisorField,
                                     m68040::CacheMode cacheMode,
                                     bool writeProtect) {
    return (static_cast<std::uint32_t>(base) << 24) |
           (static_cast<std::uint32_t>(mask) << 16) |
           (enable ? m68040::bits::kTtrEnable : 0u) |
           (static_cast<std::uint32_t>(supervisorField & 0x3u) << 13) |
           (static_cast<std::uint32_t>(cacheMode) << 5) |
           (writeProtect ? m68040::bits::kTtrWriteProtect : 0u);
}

void install4KMapping(TestMemory& memory,
                      std::uint32_t logicalAddress,
                      std::uint32_t physicalPage,
                      std::uint32_t pageFlags,
                      bool rootWriteProtect = false,
                      bool pointerWriteProtect = false) {
    const std::uint32_t rootIndex = (logicalAddress >> 25) & 0x7Fu;
    const std::uint32_t pointerIndex = (logicalAddress >> 18) & 0x7Fu;
    const std::uint32_t pageIndex = (logicalAddress >> 12) & 0x3Fu;

    memory.write32BigEndian(
        kRootTable + rootIndex * 4u,
        tableDescriptor(kPointerTable, rootWriteProtect));
    memory.write32BigEndian(
        kPointerTable + pointerIndex * 4u,
        tableDescriptor(kPageTable4K, pointerWriteProtect,
                        m68040::DescriptorType::Resident));
    memory.write32BigEndian(
        kPageTable4K + pageIndex * 4u,
        pageDescriptor4K(physicalPage, pageFlags,
                         m68040::DescriptorType::Resident));
}

void checkFault(const m68040::TranslationResult& result,
                m68040::FaultCode code,
                std::uint32_t logicalAddress) {
    CHECK(!result.ok);
    CHECK(result.fault == code);
    CHECK(result.faultAddress == logicalAddress);
    CHECK(result.segmentCount == 0);
    CHECK(result.physicalAddress == 0);
    CHECK(std::strlen(m68040::faultName(result.fault)) != 0);
}

void testBigEndianConfiguration() {
    TestMemory memory;
    m68040::M68040Mmu mmu(memory);

    const std::uint8_t tc4K[] = {0x80, 0x00};
    const std::uint8_t tc8K[] = {0xC0, 0x00};
    CHECK(mmu.setTcFromBigEndian(tc4K, sizeof(tc4K)));
    CHECK(mmu.tc() == 0x8000u);
    CHECK(mmu.pagingEnabled());
    CHECK(mmu.pageSize() == 4096u);

    CHECK(mmu.setTcFromBigEndian(tc8K, sizeof(tc8K)));
    CHECK(mmu.tc() == 0xC000u);
    CHECK(mmu.pageSize() == 8192u);

    const std::uint8_t srp[] = {0x00, 0x00, 0x10, 0x00};
    const std::uint8_t urp[] = {0x00, 0x00, 0x20, 0x00};
    const std::uint8_t ttr[] = {0x10, 0x01, 0xA3, 0x45};
    const std::uint8_t oneByte[] = {0x80};
    CHECK(mmu.setSrpFromBigEndian(srp, sizeof(srp)));
    CHECK(mmu.srp() == 0x00001000u);
    CHECK(mmu.setUrpFromBigEndian(urp, sizeof(urp)));
    CHECK(mmu.urp() == 0x00002000u);
    CHECK(mmu.setItt0FromBigEndian(ttr, sizeof(ttr)));
    CHECK(mmu.itt0() == 0x1001A345u);
    CHECK(!mmu.setTcFromBigEndian(nullptr, 2));
    CHECK(!mmu.setDtt0FromBigEndian(oneByte, sizeof(oneByte)));
    CHECK(mmu.decodeBigEndian16(tc4K) == 0x8000u);
    CHECK(mmu.decodeBigEndian32(ttr) == 0x1001A345u);
}

void test4KPageTranslation() {
    TestMemory memory;
    m68040::M68040Mmu mmu(memory);
    const std::uint32_t logicalAddress = 0x0246A345u;
    const std::uint32_t pageFlags =
        m68040::bits::kPage4KGlobal |
        (static_cast<std::uint32_t>(m68040::CacheMode::CachableCopyBack) << 5) |
        m68040::bits::kPage4KModified |
        m68040::bits::kPage4KUsed;

    install4KMapping(memory, logicalAddress, 0x00004000u, pageFlags);
    mmu.setTc(0x8000u);
    mmu.setSrp(kRootTable);
    mmu.setUrp(kRootTable);

    const m68040::TranslationResult result = mmu.translate(
        logicalAddress, m68040::AccessType::DataRead, m68040::Privilege::User);
    CHECK(result.ok);
    CHECK(result.physicalAddress == 0x00004345u);
    CHECK(result.segmentCount == 1);
    CHECK(result.segments[0].logicalAddress == logicalAddress);
    CHECK(result.segments[0].physicalAddress == 0x00004345u);
    CHECK(result.segments[0].length == 1);
    CHECK(result.attributes.source == m68040::TranslationSource::Paged);
    CHECK(result.attributes.cacheMode ==
          m68040::CacheMode::CachableCopyBack);
    CHECK(result.attributes.global);
    CHECK(result.attributes.used);
    CHECK(result.attributes.modified);
    CHECK(!result.attributes.writeProtected);
    CHECK(result.attributes.accessClass ==
          m68040::AccessClass::UserAndSupervisor);
}

void test8KPageTranslation() {
    TestMemory memory;
    m68040::M68040Mmu mmu(memory);
    const std::uint32_t logicalAddress = 0x0246A345u;
    const std::uint32_t rootIndex = (logicalAddress >> 25) & 0x7Fu;
    const std::uint32_t pointerIndex = (logicalAddress >> 18) & 0x7Fu;
    const std::uint32_t pageIndex = (logicalAddress >> 13) & 0x1Fu;
    const std::uint32_t pageFlags =
        m68040::bits::kPage8KGlobal |
        (static_cast<std::uint32_t>(m68040::CacheMode::NonCachableSerialized)
         << 6) |
        m68040::bits::kPage8KModified |
        m68040::bits::kPage8KUsed;

    memory.write32BigEndian(
        kRootTable + rootIndex * 4u,
        tableDescriptor(kPointerTable));
    memory.write32BigEndian(
        kPointerTable + pointerIndex * 4u,
        tableDescriptor(kPageTable8K));
    memory.write32BigEndian(
        kPageTable8K + pageIndex * 4u,
        pageDescriptor8K(0x00006000u, pageFlags));

    mmu.setTc(0xC000u);
    mmu.setSrp(kRootTable);
    mmu.setUrp(kRootTable);

    const m68040::TranslationResult result = mmu.translate(
        logicalAddress,
        m68040::AccessType::InstructionFetch,
        m68040::Privilege::Supervisor);
    CHECK(result.ok);
    CHECK(result.physicalAddress == 0x00006345u);
    CHECK(result.segmentCount == 1);
    CHECK(result.attributes.cacheMode ==
          m68040::CacheMode::NonCachableSerialized);
    CHECK(result.attributes.global);
    CHECK(result.attributes.used);
    CHECK(result.attributes.modified);

    memory.write32BigEndian(
        kPageTable8K + pageIndex * 4u,
        pageDescriptor8K(
            0x00006000u,
            pageFlags | m68040::bits::kPage8KWriteProtect));
    const m68040::TranslationResult protectedWrite = mmu.translate(
        logicalAddress,
        m68040::AccessType::DataWrite,
        m68040::Privilege::Supervisor);
    checkFault(protectedWrite, m68040::FaultCode::WriteProtected,
               logicalAddress);

    memory.write32BigEndian(
        kPageTable8K + pageIndex * 4u,
        pageDescriptor8K(
            0x00006000u,
            pageFlags | m68040::bits::kPage8KSupervisor));
    const m68040::TranslationResult userAccess = mmu.translate(
        logicalAddress,
        m68040::AccessType::DataRead,
        m68040::Privilege::User);
    checkFault(userAccess, m68040::FaultCode::SupervisorOnly,
               logicalAddress);
}

void testTransparentTranslationPriority() {
    TestMemory memory;
    m68040::M68040Mmu mmu(memory);
    mmu.setTc(0x8000u);
    mmu.setSrp(kRootTable);
    mmu.setUrp(kRootTable);

    mmu.setItt0(transparentTranslation(
        0x10, 0x00, true, 0x3, m68040::CacheMode::CachableCopyBack, false));
    mmu.setDtt0(transparentTranslation(
        0x30, 0x00, true, 0x3, m68040::CacheMode::CachableWriteThrough, false));

    const m68040::TranslationResult fetch = mmu.translate(
        0x10001234u,
        m68040::AccessType::InstructionFetch,
        m68040::Privilege::User);
    CHECK(fetch.ok);
    CHECK(fetch.physicalAddress == 0x10001234u);
    CHECK(fetch.attributes.source ==
          m68040::TranslationSource::Transparent);
    CHECK(fetch.attributes.cacheMode ==
          m68040::CacheMode::CachableCopyBack);

    const m68040::TranslationResult dataAtItRange = mmu.translate(
        0x10001234u,
        m68040::AccessType::DataRead,
        m68040::Privilege::User);
    checkFault(dataAtItRange, m68040::FaultCode::InvalidRootDescriptor,
               0x10001234u);

    const m68040::TranslationResult data = mmu.translate(
        0x30001234u,
        m68040::AccessType::DataRead,
        m68040::Privilege::User);
    CHECK(data.ok);
    CHECK(data.physicalAddress == 0x30001234u);
    CHECK(data.attributes.source == m68040::TranslationSource::Transparent);

    const m68040::TranslationResult fetchAtDtRange = mmu.translate(
        0x30001234u,
        m68040::AccessType::InstructionFetch,
        m68040::Privilege::User);
    checkFault(fetchAtDtRange, m68040::FaultCode::InvalidRootDescriptor,
               0x30001234u);

    mmu.setDtt0(transparentTranslation(
        0x40, 0x00, true, 0x3, m68040::CacheMode::CachableWriteThrough, false));
    mmu.setDtt1(transparentTranslation(
        0x40, 0x00, true, 0x3, m68040::CacheMode::CachableWriteThrough, true));
    const m68040::TranslationResult firstMatchWins = mmu.translate(
        0x40000000u,
        m68040::AccessType::DataWrite,
        m68040::Privilege::User);
    CHECK(firstMatchWins.ok);

    mmu.setDtt0(0);
    const m68040::TranslationResult secondMatch = mmu.translate(
        0x40000000u,
        m68040::AccessType::DataWrite,
        m68040::Privilege::User);
    checkFault(secondMatch,
               m68040::FaultCode::TransparentWriteProtected,
               0x40000000u);

    mmu.setDtt1(0);
    mmu.setDtt0(transparentTranslation(
        0x50, 0x00, true, 0x1, m68040::CacheMode::CachableWriteThrough, false));
    const m68040::TranslationResult supervisorHit = mmu.translate(
        0x50000000u,
        m68040::AccessType::DataRead,
        m68040::Privilege::Supervisor);
    CHECK(supervisorHit.ok);
    CHECK(supervisorHit.attributes.accessClass ==
          m68040::AccessClass::SupervisorOnly);
    const m68040::TranslationResult userMiss = mmu.translate(
        0x50000000u,
        m68040::AccessType::DataRead,
        m68040::Privilege::User);
    checkFault(userMiss, m68040::FaultCode::InvalidRootDescriptor,
               0x50000000u);

    mmu.setDtt0(transparentTranslation(
        0x60, 0x0F, true, 0x3, m68040::CacheMode::CachableWriteThrough, false));
    const m68040::TranslationResult masked = mmu.translate(
        0x6F000000u,
        m68040::AccessType::DataRead,
        m68040::Privilege::User);
    CHECK(masked.ok);
    CHECK(masked.physicalAddress == 0x6F000000u);

    mmu.setDtt0(transparentTranslation(
        0x70, 0x00, true, 0x3, m68040::CacheMode::CachableWriteThrough, true));
    const m68040::TranslationResult protectedRead = mmu.translate(
        0x70000000u,
        m68040::AccessType::DataRead,
        m68040::Privilege::User);
    CHECK(protectedRead.ok);
    CHECK(protectedRead.attributes.writeProtected);
    const m68040::TranslationResult protectedWrite = mmu.translate(
        0x70000000u,
        m68040::AccessType::DataWrite,
        m68040::Privilege::User);
    checkFault(protectedWrite,
               m68040::FaultCode::TransparentWriteProtected,
               0x70000000u);
}

void testParentWriteProtectInheritance() {
    TestMemory memory;
    m68040::M68040Mmu mmu(memory);
    const std::uint32_t logicalAddress = 0x0246A345u;
    mmu.setTc(0x8000u);
    mmu.setSrp(kRootTable);
    mmu.setUrp(kRootTable);

    install4KMapping(memory, logicalAddress, 0x00004000u, 0,
                     true, false);
    const m68040::TranslationResult rootProtectedRead = mmu.translate(
        logicalAddress,
        m68040::AccessType::DataRead,
        m68040::Privilege::Supervisor);
    CHECK(rootProtectedRead.ok);
    CHECK(rootProtectedRead.attributes.writeProtected);
    const m68040::TranslationResult rootProtectedWrite = mmu.translate(
        logicalAddress,
        m68040::AccessType::DataWrite,
        m68040::Privilege::Supervisor);
    checkFault(rootProtectedWrite,
               m68040::FaultCode::WriteProtected,
               logicalAddress);

    install4KMapping(memory, logicalAddress, 0x00004000u, 0,
                     false, true);
    const m68040::TranslationResult pointerProtectedWrite = mmu.translate(
        logicalAddress,
        m68040::AccessType::DataReadModifyWrite,
        m68040::Privilege::Supervisor);
    checkFault(pointerProtectedWrite,
               m68040::FaultCode::WriteProtected,
               logicalAddress);

    install4KMapping(memory, logicalAddress, 0x00004000u,
                     m68040::bits::kPage4KWriteProtect, false, false);
    const m68040::TranslationResult pageProtectedWrite = mmu.translate(
        logicalAddress,
        m68040::AccessType::DataWrite,
        m68040::Privilege::Supervisor);
    checkFault(pageProtectedWrite,
               m68040::FaultCode::WriteProtected,
               logicalAddress);

    install4KMapping(memory, logicalAddress, 0x00004000u, 0, false, false);
    const m68040::TranslationResult writable = mmu.translate(
        logicalAddress,
        m68040::AccessType::DataWrite,
        m68040::Privilege::Supervisor);
    CHECK(writable.ok);
    CHECK(writable.physicalAddress == 0x00004345u);
    CHECK(!writable.attributes.writeProtected);
}

void testIndirectDescriptors() {
    TestMemory memory(0x8000);
    m68040::M68040Mmu mmu(memory);
    mmu.setTc(0x8000u);
    mmu.setSrp(kRootTable);
    mmu.setUrp(kRootTable);

    memory.write32BigEndian(kRootTable,
                            tableDescriptor(kPointerTable));
    memory.write32BigEndian(kPointerTable,
                            tableDescriptor(kPageTable4K));
    memory.write32BigEndian(kPageTable4K, 0);
    const m68040::TranslationResult invalidPage = mmu.translate(
        0x00000345u,
        m68040::AccessType::DataRead,
        m68040::Privilege::Supervisor);
    checkFault(invalidPage, m68040::FaultCode::InvalidPageDescriptor,
               0x00000345u);

    memory.write32BigEndian(
        kPageTable4K,
        (0x5000u & m68040::bits::kIndirectAddressMask) |
            static_cast<std::uint32_t>(m68040::DescriptorType::Indirect));
    memory.write32BigEndian(0x5000u, pageDescriptor4K(0x00007000u));

    const m68040::TranslationResult onceIndirect = mmu.translate(
        0x00000345u,
        m68040::AccessType::DataRead,
        m68040::Privilege::Supervisor);
    CHECK(onceIndirect.ok);
    CHECK(onceIndirect.physicalAddress == 0x00007345u);

    memory.write32BigEndian(
        0x5000u,
        (0x6000u & m68040::bits::kIndirectAddressMask) |
            static_cast<std::uint32_t>(m68040::DescriptorType::Indirect));
    const m68040::TranslationResult chain = mmu.translate(
        0x00000345u,
        m68040::AccessType::DataRead,
        m68040::Privilege::Supervisor);
    checkFault(chain, m68040::FaultCode::IndirectChain, 0x00000345u);
    CHECK(chain.faultDescriptorAddress == 0x5000u);

    memory.write32BigEndian(
        kPointerTable,
        tableDescriptor(0x4000u, false, m68040::DescriptorType::Indirect));
    const m68040::TranslationResult upperLevel = mmu.translate(
        0x00000345u,
        m68040::AccessType::DataRead,
        m68040::Privilege::Supervisor);
    checkFault(upperLevel, m68040::FaultCode::UpperLevelIndirect, 0x00000345u);

    memory.write32BigEndian(kPointerTable, tableDescriptor(kPageTable4K));
    memory.write32BigEndian(
        kPageTable4K,
        (0x8000u & m68040::bits::kIndirectAddressMask) |
            static_cast<std::uint32_t>(m68040::DescriptorType::Indirect));
    const m68040::TranslationResult unreadableTarget = mmu.translate(
        0x00000345u,
        m68040::AccessType::DataRead,
        m68040::Privilege::Supervisor);
    checkFault(unreadableTarget, m68040::FaultCode::DescriptorReadError,
               0x00000345u);
}

void testCrossPageAtomicChecks() {
    TestMemory memory;
    m68040::M68040Mmu mmu(memory);
    const std::uint32_t crossingAddress = 0x00001FFEu;
    mmu.setTc(0x8000u);
    mmu.setSrp(kRootTable);
    mmu.setUrp(kRootTable);

    install4KMapping(memory, 0x00001000u, 0x00004000u, 0);
    install4KMapping(memory, 0x00002000u, 0x00005000u,
                     m68040::bits::kPage4KSupervisor);
    const m68040::TranslationResult supervisorViolation = mmu.translate(
        crossingAddress,
        m68040::AccessType::DataRead,
        m68040::Privilege::User,
        4);
    checkFault(supervisorViolation, m68040::FaultCode::SupervisorOnly,
               0x00002000u);

    install4KMapping(memory, 0x00002000u, 0x00005000u,
                     m68040::bits::kPage4KWriteProtect);
    const m68040::TranslationResult writeViolation = mmu.translate(
        crossingAddress,
        m68040::AccessType::DataWrite,
        m68040::Privilege::User,
        4);
    checkFault(writeViolation, m68040::FaultCode::WriteProtected,
               0x00002000u);

    install4KMapping(memory, 0x00002000u, 0x00005000u, 0);
    const m68040::TranslationResult success = mmu.translate(
        crossingAddress,
        m68040::AccessType::DataRead,
        m68040::Privilege::User,
        4);
    CHECK(success.ok);
    CHECK(success.physicalAddress == 0x00004FFEu);
    CHECK(success.segmentCount == 2);
    CHECK(success.segments[0].logicalAddress == 0x00001FFEu);
    CHECK(success.segments[0].physicalAddress == 0x00004FFEu);
    CHECK(success.segments[0].length == 2);
    CHECK(success.segments[1].logicalAddress == 0x00002000u);
    CHECK(success.segments[1].physicalAddress == 0x00005000u);
    CHECK(success.segments[1].length == 2);
}

void testAlignmentAndDisabledTranslation() {
    TestMemory memory;
    m68040::M68040Mmu mmu(memory);
    mmu.setTc(0x8000u);
    mmu.setSrp(0x1008u);
    mmu.setUrp(0x1008u);

    const m68040::TranslationResult misaligned = mmu.translate(
        0x00000000u,
        m68040::AccessType::DataRead,
        m68040::Privilege::Supervisor);
    checkFault(misaligned, m68040::FaultCode::TranslationTableMisaligned,
               0x00000000u);
    CHECK(misaligned.faultDescriptorAddress == 0x1008u);

    mmu.setSrp(kRootTable);
    const m68040::TranslationResult invalidRoot = mmu.translate(
        0x00000000u,
        m68040::AccessType::DataRead,
        m68040::Privilege::Supervisor);
    checkFault(invalidRoot, m68040::FaultCode::InvalidRootDescriptor,
               0x00000000u);

    mmu.setTc(0);
    const m68040::TranslationResult identity = mmu.translate(
        0x12345678u,
        m68040::AccessType::DataRead,
        m68040::Privilege::Supervisor);
    CHECK(identity.ok);
    CHECK(identity.physicalAddress == 0x12345678u);
    CHECK(identity.attributes.source ==
          m68040::TranslationSource::DefaultIdentity);

    mmu.setDtt0(transparentTranslation(
        0x70, 0x00, true, 0x3, m68040::CacheMode::CachableWriteThrough, true));
    const m68040::TranslationResult transparentWhileDisabledRead =
        mmu.translate(0x70000000u, m68040::AccessType::DataRead,
                      m68040::Privilege::User);
    CHECK(transparentWhileDisabledRead.ok);
    CHECK(transparentWhileDisabledRead.attributes.source ==
          m68040::TranslationSource::Transparent);
    const m68040::TranslationResult transparentWhileDisabledWrite =
        mmu.translate(0x70000000u, m68040::AccessType::DataWrite,
                      m68040::Privilege::User);
    checkFault(transparentWhileDisabledWrite,
               m68040::FaultCode::TransparentWriteProtected,
               0x70000000u);

    const m68040::TranslationResult zeroSize = mmu.translate(
        0x00000000u,
        m68040::AccessType::DataRead,
        m68040::Privilege::User,
        0);
    checkFault(zeroSize, m68040::FaultCode::InvalidAccessSize, 0x00000000u);

    const m68040::TranslationResult wrappedRange = mmu.translate(
        0xFFFFFFFEu,
        m68040::AccessType::DataRead,
        m68040::Privilege::User,
        4);
    checkFault(wrappedRange, m68040::FaultCode::LogicalAddressOverflow,
               0xFFFFFFFEu);
}

}  // namespace

int main() {
    testBigEndianConfiguration();
    test4KPageTranslation();
    test8KPageTranslation();
    testTransparentTranslationPriority();
    testParentWriteProtectInheritance();
    testIndirectDescriptors();
    testCrossPageAtomicChecks();
    testAlignmentAndDisabledTranslation();

    if (failures != 0) {
        std::cerr << failures << " test checks failed\n";
        return 1;
    }
    std::cout << "all M68040 MMU tests passed\n";
    return 0;
}
