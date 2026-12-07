#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace mc88200 {

inline constexpr std::uint32_t kPageSize = 4096U;
inline constexpr std::uint32_t kBlockSize = 512U * 1024U;
inline constexpr std::uint32_t kPageOffsetBits = 12U;
inline constexpr std::uint32_t kPageIndexBits = 10U;
inline constexpr std::uint32_t kSegmentIndexBits = 10U;
inline constexpr std::uint32_t kSegmentTableEntries = 1U << kSegmentIndexBits;
inline constexpr std::uint32_t kPageTableEntries = 1U << kPageIndexBits;
inline constexpr std::uint32_t kNoIndex = 0xFFFFFFFFU;

enum class AccessKind {
    Read,
    Write,
};

enum class AccessLevel {
    User,
    Supervisor,
};

enum class AddressSpace {
    Supervisor,
    User,
};

enum class TranslationPath {
    None,
    Identity,
    Batc,
    PageTable,
};

enum class FaultCode {
    None,
    InvalidRequest,
    AddressWrap,
    BatcMultiHit,
    SupervisorProtection,
    WriteProtection,
    SegmentDescriptorMissing,
    SegmentInvalid,
    PageDescriptorMissing,
    PageInvalid,
    RegisterWriteDenied,
};

[[nodiscard]] const char* toString(FaultCode code) noexcept;
[[nodiscard]] const char* toString(TranslationPath path) noexcept;

struct Fault {
    FaultCode code = FaultCode::None;
    std::uint32_t address = 0;
    std::uint64_t length = 0;
    std::vector<std::uint32_t> batcIndices;

    [[nodiscard]] bool occurred() const noexcept { return code != FaultCode::None; }
};

// Bit assignments for the 32-bit SCTR and SAPR/UAPR words:
//   bit 0: TE, bit 1: CI, bit 2: G, bit 3: WT.
struct SystemControl {
    bool translationEnabled = true;
    bool cacheInhibit = false;
    bool global = false;
    bool writeThrough = false;
};

struct AreaPointer {
    std::uint32_t segmentTableBase = 0;
    bool translationEnabled = true;
    bool cacheInhibit = false;
    bool global = false;
    bool writeThrough = false;

    [[nodiscard]] std::uint32_t segmentTableAddress() const noexcept {
        return segmentTableBase & 0xFFFFF000U;
    }
};

struct BatcEntry {
    std::uint32_t logicalBlockBase = 0;
    std::uint32_t physicalBlockBase = 0;
    bool supervisorProtect = false;
    bool writeProtect = false;
    bool valid = false;
    bool hardwiredIo = false;

    [[nodiscard]] std::uint32_t logicalBlockAddress() const noexcept {
        return logicalBlockBase & ~(kBlockSize - 1U);
    }

    [[nodiscard]] std::uint32_t physicalBlockAddress() const noexcept {
        return physicalBlockBase & ~(kBlockSize - 1U);
    }
};

// Descriptor bit assignments (all descriptors are 32-bit big-endian words):
//   bits 31..12: base address, bit 0: V, bit 1: WP, bit 2: SP,
//   bit 3: CI, bit 4: G, bit 5: WT.
struct SegmentDescriptor {
    std::uint32_t pageTableBase = 0;
    bool valid = false;
    bool supervisorProtect = false;
    bool writeProtect = false;
    bool cacheInhibit = false;
    bool global = false;
    bool writeThrough = false;

    [[nodiscard]] std::uint32_t pageTableAddress() const noexcept {
        return pageTableBase & 0xFFFFF000U;
    }
};

struct PageDescriptor {
    std::uint32_t physicalPageBase = 0;
    bool valid = false;
    bool supervisorProtect = false;
    bool writeProtect = false;
    bool cacheInhibit = false;
    bool global = false;
    bool writeThrough = false;

    [[nodiscard]] std::uint32_t physicalPageAddress() const noexcept {
        return physicalPageBase & 0xFFFFF000U;
    }
};

// Sparse two-level descriptor image keyed by the byte address of each 32-bit
// table entry. This models table fetches from physical memory without forcing
// callers to materialize the full 4 MB page-table address space.
class TranslationTables {
public:
    [[nodiscard]] static std::uint32_t segmentDescriptorAddress(
        std::uint32_t segmentTableBase,
        std::uint32_t segmentIndex) noexcept;
    [[nodiscard]] static std::uint32_t pageDescriptorAddress(
        std::uint32_t pageTableBase,
        std::uint32_t pageIndex) noexcept;

    bool setSegment(std::uint32_t segmentTableBase,
                    std::uint32_t segmentIndex,
                    const SegmentDescriptor& descriptor);
    bool setPage(std::uint32_t pageTableBase,
                 std::uint32_t pageIndex,
                 const PageDescriptor& descriptor);
    bool setSegmentAtAddress(std::uint32_t descriptorAddress,
                             const SegmentDescriptor& descriptor);
    bool setPageAtAddress(std::uint32_t descriptorAddress,
                          const PageDescriptor& descriptor);

    [[nodiscard]] const SegmentDescriptor* findSegment(
        std::uint32_t descriptorAddress) const noexcept;
    [[nodiscard]] const PageDescriptor* findPage(
        std::uint32_t descriptorAddress) const noexcept;

    [[nodiscard]] std::size_t segmentEntryCount() const noexcept {
        return segments_.size();
    }
    [[nodiscard]] std::size_t pageEntryCount() const noexcept { return pages_.size(); }

private:
    std::map<std::uint32_t, SegmentDescriptor> segments_;
    std::map<std::uint32_t, PageDescriptor> pages_;
};

struct CmmuState {
    SystemControl sctr{};
    AreaPointer sapr{};
    AreaPointer uapr{};
    std::array<BatcEntry, 10> batcEntries{};
    TranslationTables tables{};

    CmmuState() noexcept;

    [[nodiscard]] AreaPointer& area(AddressSpace space) noexcept;
    [[nodiscard]] const AreaPointer& area(AddressSpace space) const noexcept;
};

struct AccessRequest {
    std::uint32_t address = 0;
    std::uint64_t length = 1;
    AccessKind kind = AccessKind::Read;
    AccessLevel level = AccessLevel::User;
};

struct AccessSegment {
    std::uint32_t address = 0;
    std::uint64_t length = 0;
    std::uint32_t physicalAddress = 0;
    TranslationPath path = TranslationPath::None;
    std::uint32_t batcIndex = kNoIndex;
    std::uint32_t segmentIndex = kNoIndex;
    std::uint32_t pageIndex = kNoIndex;
    bool effectiveSupervisorProtect = false;
    bool effectiveWriteProtect = false;
    bool effectiveCacheInhibit = false;
    bool effectiveGlobal = false;
    bool effectiveWriteThrough = false;
};

struct AccessResult {
    bool allowed = true;
    Fault fault{};
    std::vector<AccessSegment> segments;
    std::uint64_t bytesChecked = 0;
};

struct RegisterWriteResult {
    bool accepted = true;
    FaultCode code = FaultCode::None;
    std::string message;
};

class StateDecodeError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class Cmmu {
public:
    Cmmu() = default;
    explicit Cmmu(CmmuState state);

    [[nodiscard]] static CmmuState decodeState(const std::vector<std::uint8_t>& bytes);
    [[nodiscard]] static CmmuState decodeState(const std::uint8_t* bytes, std::size_t size);
    [[nodiscard]] static Cmmu fromBinary(const std::vector<std::uint8_t>& bytes);
    [[nodiscard]] static Cmmu fromBinary(const std::uint8_t* bytes, std::size_t size);

    [[nodiscard]] const CmmuState& state() const noexcept { return state_; }

    [[nodiscard]] AccessResult access(const AccessRequest& request) const;
    [[nodiscard]] AccessResult access(AccessKind kind,
                                      AccessLevel level,
                                      std::uint32_t address,
                                      std::uint64_t length = 1) const;

    // User-mode writes to SCTR, SAPR, UAPR and BWP0-BWP7 are always rejected.
    // This is intentionally stricter than "only reject writes that weaken
    // protections": allowing a user to replace a root pointer or BWP base can
    // bypass protection by redirecting a mapping. BATC8-BATC9 are hardwired
    // and cannot be changed even by supervisor software.
    RegisterWriteResult writeSctr(AccessLevel level, const SystemControl& value);
    RegisterWriteResult writeAreaPointer(AccessLevel level,
                                          AddressSpace target,
                                          const AreaPointer& value);
    RegisterWriteResult writeBwp(AccessLevel level,
                                  std::size_t index,
                                  const BatcEntry& value);

private:
    AccessResult checkSegment(const AccessRequest& request,
                              std::uint32_t address,
                              std::uint64_t length) const;
    Fault checkBatc(const AccessRequest& request,
                    std::uint32_t address,
                    std::uint64_t length,
                    AccessSegment& segment) const;
    Fault checkPageTable(const AccessRequest& request,
                         std::uint32_t address,
                         std::uint64_t length,
                         AccessSegment& segment) const;

    CmmuState state_{};
};

}  // namespace mc88200
