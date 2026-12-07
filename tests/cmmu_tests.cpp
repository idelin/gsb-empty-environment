#include "mc88200/cmmu.hpp"

#include <array>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

using namespace mc88200;

namespace {

int failures = 0;
int checks = 0;

void check(bool condition, const char* expression, const char* file, int line) {
    ++checks;
    if (!condition) {
        ++failures;
        std::cerr << file << ':' << line << ": check failed: " << expression
                  << '\n';
    }
}

#define CHECK(expression) check((expression), #expression, __FILE__, __LINE__)

class ByteWriter {
public:
    void u16(std::uint16_t value) {
        bytes_.push_back(static_cast<std::uint8_t>(value >> 8U));
        bytes_.push_back(static_cast<std::uint8_t>(value));
    }

    void u32(std::uint32_t value) {
        bytes_.push_back(static_cast<std::uint8_t>(value >> 24U));
        bytes_.push_back(static_cast<std::uint8_t>(value >> 16U));
        bytes_.push_back(static_cast<std::uint8_t>(value >> 8U));
        bytes_.push_back(static_cast<std::uint8_t>(value));
    }

    void patchU32(std::size_t offset, std::uint32_t value) {
        bytes_[offset] = static_cast<std::uint8_t>(value >> 24U);
        bytes_[offset + 1U] = static_cast<std::uint8_t>(value >> 16U);
        bytes_[offset + 2U] = static_cast<std::uint8_t>(value >> 8U);
        bytes_[offset + 3U] = static_cast<std::uint8_t>(value);
    }

    [[nodiscard]] const std::vector<std::uint8_t>& bytes() const {
        return bytes_;
    }

    [[nodiscard]] std::vector<std::uint8_t>& bytes() { return bytes_; }

private:
    std::vector<std::uint8_t> bytes_;
};

constexpr std::uint32_t kTe = 1U << 0;
constexpr std::uint32_t kCi = 1U << 1;
constexpr std::uint32_t kGlobal = 1U << 2;
constexpr std::uint32_t kBatcValid = 1U << 0;
constexpr std::uint32_t kBatcSp = 1U << 1;
constexpr std::uint32_t kBatcWp = 1U << 2;
constexpr std::uint32_t kDescValid = 1U << 0;
constexpr std::uint32_t kDescWp = 1U << 1;
constexpr std::uint32_t kDescCi = 1U << 3;
constexpr std::uint32_t kDescGlobal = 1U << 4;

struct PageRecord {
    std::uint32_t address;
    std::uint32_t descriptor;
};

std::vector<std::uint8_t> makeBinaryState() {
    ByteWriter writer;
    writer.u32(0x4D433838U);  // "MC88"
    writer.u16(1U);
    writer.u16(0U);
    writer.u32(0U);  // patched with the total size
    writer.u32(kTe | kCi);  // SCTR
    writer.u32(0x00002000U | kTe | kGlobal);  // SAPR
    writer.u32(0x00003000U | kTe);  // UAPR

    for (std::size_t index = 0; index < 10; ++index) {
        if (index == 0) {
            writer.u32(0x00100000U);
            writer.u32(0x00200000U);
            writer.u32(kBatcValid | kBatcSp | kBatcWp);
        } else {
            writer.u32(0U);
            writer.u32(0U);
            writer.u32(0U);
        }
        writer.u32(0U);
    }

    const PageRecord segments[] = {
        {0x00003000U,
         static_cast<std::uint32_t>(0x00004000U | kDescValid | kDescWp |
                                    kDescCi)},
    };
    writer.u32(static_cast<std::uint32_t>(std::size(segments)));
    for (const PageRecord& segment : segments) {
        writer.u32(segment.address);
        writer.u32(segment.descriptor);
    }

    const PageRecord pages[] = {
        {0x00004004U,
         static_cast<std::uint32_t>(0x00500000U | kDescValid | kDescGlobal)},
    };
    writer.u32(static_cast<std::uint32_t>(std::size(pages)));
    for (const PageRecord& page : pages) {
        writer.u32(page.address);
        writer.u32(page.descriptor);
    }

    writer.patchU32(8U, static_cast<std::uint32_t>(writer.bytes().size()));
    return writer.bytes();
}

BatcEntry batc(std::uint32_t lba,
               std::uint32_t pba,
               bool valid = true,
               bool supervisorProtect = false,
               bool writeProtect = false) {
    BatcEntry entry;
    entry.logicalBlockBase = lba;
    entry.physicalBlockBase = pba;
    entry.valid = valid;
    entry.supervisorProtect = supervisorProtect;
    entry.writeProtect = writeProtect;
    return entry;
}

SegmentDescriptor segment(std::uint32_t pageTableBase,
                          bool valid = true,
                          bool supervisorProtect = false,
                          bool writeProtect = false) {
    SegmentDescriptor descriptor;
    descriptor.pageTableBase = pageTableBase;
    descriptor.valid = valid;
    descriptor.supervisorProtect = supervisorProtect;
    descriptor.writeProtect = writeProtect;
    return descriptor;
}

PageDescriptor page(std::uint32_t physicalPageBase,
                    bool valid = true,
                    bool supervisorProtect = false,
                    bool writeProtect = false) {
    PageDescriptor descriptor;
    descriptor.physicalPageBase = physicalPageBase;
    descriptor.valid = valid;
    descriptor.supervisorProtect = supervisorProtect;
    descriptor.writeProtect = writeProtect;
    return descriptor;
}

void installPage(CmmuState& state,
                 AddressSpace space,
                 std::uint32_t segmentIndex,
                 std::uint32_t pageIndex,
                 std::uint32_t root,
                 std::uint32_t pageTable,
                 const SegmentDescriptor& segmentDescriptor,
                 const PageDescriptor& pageDescriptor) {
    state.area(space).segmentTableBase = root;
    state.tables.setSegment(root, segmentIndex, segmentDescriptor);
    state.tables.setPage(pageTable, pageIndex, pageDescriptor);
}

void testBinaryDecodeAndPageTranslation() {
    const std::vector<std::uint8_t> bytes = makeBinaryState();
    const CmmuState state = Cmmu::decodeState(bytes);

    CHECK(state.sctr.translationEnabled);
    CHECK(state.sctr.cacheInhibit);
    CHECK(state.sapr.segmentTableAddress() == 0x00002000U);
    CHECK(state.sapr.translationEnabled);
    CHECK(state.sapr.global);
    CHECK(state.uapr.segmentTableAddress() == 0x00003000U);
    CHECK(state.uapr.translationEnabled);

    CHECK(state.batcEntries[0].valid);
    CHECK(state.batcEntries[0].logicalBlockAddress() == 0x00100000U);
    CHECK(state.batcEntries[0].physicalBlockAddress() == 0x00200000U);
    CHECK(state.batcEntries[0].supervisorProtect);
    CHECK(state.batcEntries[0].writeProtect);
    CHECK(state.batcEntries[8].hardwiredIo);
    CHECK(state.batcEntries[9].hardwiredIo);

    const SegmentDescriptor* segmentDescriptor =
        state.tables.findSegment(0x00003000U);
    CHECK(segmentDescriptor != nullptr);
    if (segmentDescriptor != nullptr) {
        CHECK(segmentDescriptor->valid);
        CHECK(segmentDescriptor->writeProtect);
        CHECK(segmentDescriptor->cacheInhibit);
        CHECK(segmentDescriptor->pageTableAddress() == 0x00004000U);
    }

    const PageDescriptor* pageDescriptor =
        state.tables.findPage(0x00004004U);
    CHECK(pageDescriptor != nullptr);
    if (pageDescriptor != nullptr) {
        CHECK(pageDescriptor->valid);
        CHECK(pageDescriptor->global);
        CHECK(pageDescriptor->physicalPageAddress() == 0x00500000U);
    }

    const Cmmu cmmu(state);
    const AccessResult result =
        cmmu.access(AccessKind::Read, AccessLevel::User, 0x00001000U, 4U);
    CHECK(result.allowed);
    CHECK(result.segments.size() == 1U);
    if (!result.segments.empty()) {
        CHECK(result.segments[0].path == TranslationPath::PageTable);
        CHECK(result.segments[0].segmentIndex == 0U);
        CHECK(result.segments[0].pageIndex == 1U);
        CHECK(result.segments[0].physicalAddress == 0x00500000U);
        CHECK(result.segments[0].effectiveWriteProtect);
        CHECK(result.segments[0].effectiveCacheInhibit);
    }
}

void testBatcPrecedenceAndMultiHit() {
    CmmuState state;
    state.batcEntries[0] =
        batc(0x00000000U, 0x00200000U, true, false, false);

    Cmmu cmmu(state);
    const AccessResult result =
        cmmu.access(AccessKind::Read, AccessLevel::User, 0x00000100U, 16U);
    CHECK(result.allowed);
    CHECK(result.segments.size() == 1U);
    if (!result.segments.empty()) {
        CHECK(result.segments[0].path == TranslationPath::Batc);
        CHECK(result.segments[0].batcIndex == 0U);
        CHECK(result.segments[0].physicalAddress == 0x00200100U);
    }

    state.batcEntries[1] =
        batc(0x00000000U, 0x00400000U, true, false, false);
    installPage(state, AddressSpace::User, 0U, 0U, 0x00001000U, 0x00002000U,
                segment(0x00002000U), page(0x00600000U));
    Cmmu conflicted(state);
    const AccessResult conflict =
        conflicted.access(AccessKind::Read, AccessLevel::User, 0x00000100U, 4U);
    CHECK(!conflict.allowed);
    CHECK(conflict.fault.code == FaultCode::BatcMultiHit);
    CHECK(conflict.fault.batcIndices == std::vector<std::uint32_t>({0U, 1U}));
    CHECK(conflict.segments.empty());
}

void testPageSpWpInheritance() {
    {
        CmmuState state;
        installPage(state, AddressSpace::User, 0U, 0U, 0x00001000U,
                    0x00002000U, segment(0x00002000U, true, false, false),
                    page(0x00300000U, true, true, false));
        installPage(state, AddressSpace::Supervisor, 0U, 0U, 0x00001000U,
                    0x00002000U, segment(0x00002000U, true, false, false),
                    page(0x00300000U, true, true, false));
        Cmmu cmmu(state);
        const AccessResult denied =
            cmmu.access(AccessKind::Read, AccessLevel::User, 0U, 4U);
        CHECK(!denied.allowed);
        CHECK(denied.fault.code == FaultCode::SupervisorProtection);
        CHECK(denied.segments.size() == 1U);
        if (!denied.segments.empty()) {
            CHECK(denied.segments[0].effectiveSupervisorProtect);
        }

        const AccessResult supervisor =
            cmmu.access(AccessKind::Read, AccessLevel::Supervisor, 0U, 4U);
        CHECK(supervisor.allowed);
    }

    {
        CmmuState state;
        installPage(state, AddressSpace::User, 0U, 0U, 0x00001000U,
                    0x00002000U, segment(0x00002000U, true, true, false),
                    page(0x00300000U, true, false, false));
        Cmmu cmmu(state);
        const AccessResult denied =
            cmmu.access(AccessKind::Read, AccessLevel::User, 0U, 4U);
        CHECK(!denied.allowed);
        CHECK(denied.fault.code == FaultCode::SupervisorProtection);
    }

    {
        CmmuState state;
        installPage(state, AddressSpace::User, 0U, 0U, 0x00001000U,
                    0x00002000U, segment(0x00002000U, true, false, false),
                    page(0x00300000U, true, false, true));
        installPage(state, AddressSpace::Supervisor, 0U, 0U, 0x00001000U,
                    0x00002000U, segment(0x00002000U, true, false, false),
                    page(0x00300000U, true, false, true));
        Cmmu cmmu(state);
        const AccessResult read =
            cmmu.access(AccessKind::Read, AccessLevel::User, 0U, 4U);
        CHECK(read.allowed);

        const AccessResult write =
            cmmu.access(AccessKind::Write, AccessLevel::Supervisor, 0U, 4U);
        CHECK(!write.allowed);
        CHECK(write.fault.code == FaultCode::WriteProtection);
        CHECK(write.segments.size() == 1U);
        if (!write.segments.empty()) {
            CHECK(write.segments[0].effectiveWriteProtect);
        }
    }

    {
        CmmuState state;
        installPage(state, AddressSpace::User, 0U, 0U, 0x00001000U,
                    0x00002000U, segment(0x00002000U, true, false, true),
                    page(0x00300000U, true, false, false));
        Cmmu cmmu(state);
        const AccessResult write =
            cmmu.access(AccessKind::Write, AccessLevel::User, 0U, 4U);
        CHECK(!write.allowed);
        CHECK(write.fault.code == FaultCode::WriteProtection);
    }
}

void testBatcProtection() {
    {
        CmmuState state;
        state.batcEntries[0] =
            batc(0x00000000U, 0x00200000U, true, true, false);
        Cmmu cmmu(state);

        const AccessResult user =
            cmmu.access(AccessKind::Read, AccessLevel::User, 0x100U, 4U);
        CHECK(!user.allowed);
        CHECK(user.fault.code == FaultCode::SupervisorProtection);

        const AccessResult supervisor =
            cmmu.access(AccessKind::Read, AccessLevel::Supervisor, 0x100U, 4U);
        CHECK(supervisor.allowed);
    }

    {
        CmmuState state;
        state.batcEntries[8] =
            batc(0x00000000U, 0x00200000U, true, false, false);
        Cmmu cmmu(state);

        const AccessResult user =
            cmmu.access(AccessKind::Read, AccessLevel::User, 0x100U, 4U);
        CHECK(!user.allowed);
        CHECK(user.fault.code == FaultCode::SupervisorProtection);
        CHECK(user.segments.size() == 1U);
        if (!user.segments.empty()) {
            CHECK(user.segments[0].effectiveSupervisorProtect);
        }
    }

    {
        CmmuState state;
        state.batcEntries[0] =
            batc(0x00000000U, 0x00200000U, true, false, true);
        Cmmu cmmu(state);
        const AccessResult read =
            cmmu.access(AccessKind::Read, AccessLevel::User, 0x100U, 4U);
        CHECK(read.allowed);
        const AccessResult write =
            cmmu.access(AccessKind::Write, AccessLevel::Supervisor, 0x100U, 4U);
        CHECK(!write.allowed);
        CHECK(write.fault.code == FaultCode::WriteProtection);
    }
}

void testBurstCrossesPageBoundary() {
    CmmuState state;
    installPage(state, AddressSpace::User, 0U, 0U, 0x00001000U, 0x00002000U,
                segment(0x00002000U), page(0x00300000U));
    installPage(state, AddressSpace::User, 0U, 1U, 0x00001000U, 0x00002000U,
                segment(0x00002000U),
                page(0x00300000U, true, true, false));
    Cmmu cmmu(state);

    const AccessResult result =
        cmmu.access(AccessKind::Read, AccessLevel::User, 0x00000FF0U, 0x20U);
    CHECK(!result.allowed);
    CHECK(result.fault.code == FaultCode::SupervisorProtection);
    CHECK(result.fault.address == 0x00001000U);
    CHECK(result.fault.length == 0x10U);
    CHECK(result.bytesChecked == 0x20U);
    CHECK(result.segments.size() == 2U);
    if (result.segments.size() == 2U) {
        CHECK(result.segments[0].address == 0x00000FF0U);
        CHECK(result.segments[0].length == 0x10U);
        CHECK(result.segments[0].path == TranslationPath::PageTable);
        CHECK(result.segments[1].address == 0x00001000U);
        CHECK(result.segments[1].pageIndex == 1U);
    }
}

void testBurstCrossesBatcBlockBoundary() {
    CmmuState state;
    state.batcEntries[0] =
        batc(0x00000000U, 0x00200000U, true, false, false);
    installPage(state, AddressSpace::User, 0U, 128U, 0x00003000U,
                0x00004000U, segment(0x00004000U),
                page(0x00500000U, true, true, false));
    Cmmu cmmu(state);

    const AccessResult result =
        cmmu.access(AccessKind::Read, AccessLevel::User, 0x0007FFF0U, 0x20U);
    CHECK(!result.allowed);
    CHECK(result.fault.code == FaultCode::SupervisorProtection);
    CHECK(result.fault.address == 0x00080000U);
    CHECK(result.segments.size() == 2U);
    if (result.segments.size() == 2U) {
        CHECK(result.segments[0].path == TranslationPath::Batc);
        CHECK(result.segments[0].physicalAddress == 0x0027FFF0U);
        CHECK(result.segments[1].path == TranslationPath::PageTable);
        CHECK(result.segments[1].pageIndex == 128U);
    }
}

void testAddressWrapRejection() {
    CmmuState state;
    installPage(state, AddressSpace::User, 1023U, 1023U, 0x00001000U,
                0x00002000U, segment(0x00002000U),
                page(0xFFFFF000U));
    Cmmu cmmu(state);

    const AccessResult wrapped =
        cmmu.access(AccessKind::Read, AccessLevel::User, 0xFFFFFFF0U, 32U);
    CHECK(!wrapped.allowed);
    CHECK(wrapped.fault.code == FaultCode::AddressWrap);
    CHECK(wrapped.bytesChecked == 0U);
    CHECK(wrapped.segments.empty());

    const AccessResult endingAtTop =
        cmmu.access(AccessKind::Read, AccessLevel::User, 0xFFFFFFF0U, 16U);
    CHECK(endingAtTop.allowed);
    CHECK(endingAtTop.segments.size() == 1U);
    if (!endingAtTop.segments.empty()) {
        CHECK(endingAtTop.segments[0].physicalAddress == 0xFFFFFFF0U);
    }
}

void testUserRegisterWritesAreIntercepted() {
    CmmuState state;
    state.batcEntries[0] =
        batc(0x00000000U, 0x00200000U, true, true, true);
    Cmmu cmmu(state);

    const SystemControl unsafeControl;
    SystemControl unsafe = unsafeControl;
    unsafe.translationEnabled = false;
    const RegisterWriteResult sctrWrite =
        cmmu.writeSctr(AccessLevel::User, unsafe);
    CHECK(!sctrWrite.accepted);
    CHECK(sctrWrite.code == FaultCode::RegisterWriteDenied);
    CHECK(cmmu.state().sctr.translationEnabled);

    AreaPointer unsafeArea;
    unsafeArea.segmentTableBase = 0xDEAD0000U;
    unsafeArea.translationEnabled = false;
    const RegisterWriteResult saprWrite =
        cmmu.writeAreaPointer(AccessLevel::User, AddressSpace::Supervisor,
                              unsafeArea);
    CHECK(!saprWrite.accepted);
    CHECK(cmmu.state().sapr.translationEnabled);
    CHECK(cmmu.state().sapr.segmentTableBase == 0U);

    const RegisterWriteResult uaprWrite =
        cmmu.writeAreaPointer(AccessLevel::User, AddressSpace::User, unsafeArea);
    CHECK(!uaprWrite.accepted);

    BatcEntry relaxed =
        batc(0x00000000U, 0x00200000U, true, false, false);
    const RegisterWriteResult bwpWrite =
        cmmu.writeBwp(AccessLevel::User, 0U, relaxed);
    CHECK(!bwpWrite.accepted);
    CHECK(cmmu.state().batcEntries[0].supervisorProtect);
    CHECK(cmmu.state().batcEntries[0].writeProtect);

    const RegisterWriteResult supervisorBwp =
        cmmu.writeBwp(AccessLevel::Supervisor, 2U, relaxed);
    CHECK(supervisorBwp.accepted);
    CHECK(cmmu.state().batcEntries[2].valid);
    CHECK(!cmmu.state().batcEntries[2].hardwiredIo);

    const RegisterWriteResult hardwiredBwp =
        cmmu.writeBwp(AccessLevel::Supervisor, 8U, relaxed);
    CHECK(!hardwiredBwp.accepted);
}

void testInvalidAndMissingDescriptors() {
    {
        CmmuState state;
        installPage(state, AddressSpace::User, 0U, 0U, 0x00001000U,
                    0x00002000U, segment(0x00002000U, false),
                    page(0x00300000U));
        Cmmu cmmu(state);
        const AccessResult result =
            cmmu.access(AccessKind::Read, AccessLevel::User, 0U, 4U);
        CHECK(!result.allowed);
        CHECK(result.fault.code == FaultCode::SegmentInvalid);
    }

    {
        CmmuState state;
        installPage(state, AddressSpace::User, 0U, 0U, 0x00001000U,
                    0x00002000U, segment(0x00002000U),
                    page(0x00300000U, false));
        Cmmu cmmu(state);
        const AccessResult result =
            cmmu.access(AccessKind::Read, AccessLevel::User, 0U, 4U);
        CHECK(!result.allowed);
        CHECK(result.fault.code == FaultCode::PageInvalid);
    }

    {
        CmmuState state;
        Cmmu cmmu(state);
        const AccessResult result =
            cmmu.access(AccessKind::Read, AccessLevel::User, 0U, 4U);
        CHECK(!result.allowed);
        CHECK(result.fault.code == FaultCode::SegmentDescriptorMissing);
    }
}

void runTest(const std::string& name, void (*test)()) {
    const int before = failures;
    test();
    std::cout << (failures == before ? "[PASS] " : "[FAIL] ") << name
              << '\n';
}

}  // namespace

int main() {
    runTest("big-endian decode and page translation",
            testBinaryDecodeAndPageTranslation);
    runTest("BATC precedence and multi-hit conflict",
            testBatcPrecedenceAndMultiHit);
    runTest("segment/page SP and WP inheritance", testPageSpWpInheritance);
    runTest("BATC supervisor, hardwired I/O and write protection",
            testBatcProtection);
    runTest("burst crossing a 4 KiB page boundary",
            testBurstCrossesPageBoundary);
    runTest("burst crossing a 512 KiB BATC block boundary",
            testBurstCrossesBatcBlockBoundary);
    runTest("32-bit address wrap rejection", testAddressWrapRejection);
    runTest("user control-register writes are intercepted",
            testUserRegisterWritesAreIntercepted);
    runTest("invalid and missing page-table descriptors",
            testInvalidAndMissingDescriptors);

    std::cout << checks << " checks, " << failures << " failures\n";
    return failures == 0 ? 0 : 1;
}
