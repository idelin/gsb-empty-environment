#ifndef AMDVI_VERIFIER_HPP
#define AMDVI_VERIFIER_HPP

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace amdvi {

// Stable numeric codes for every architectural or policy violation. The values
// are part of the public interface and must never be renumbered.
enum class ErrorCode : int {
    Ok = 0,
    DteNotPresent = 1,
    DteReservedBitSet = 2,
    DteInvalidMode = 3,
    DteInvalidFlagCombination = 4,
    DteRootNotAligned = 5,
    DteRootOutOfRange = 6,
    DteIrtNotAligned = 7,
    DteIrtOutOfRange = 8,
    DteGuestVirtualizationBlocked = 9,
    DteInterruptPassthrough = 10,
    DteInterruptRemapDisabled = 11,
    DteDomainNotAllowed = 12,
    DteDomainAliasConflict = 13,
    TableReadFault = 14,
    PteReadFault = 15,
    PteReservedBitSet = 16,
    PteInvalidNextLevel = 17,
    PteTablePointerNotAligned = 18,
    PtePointerOutOfRange = 19,
    PteSelfLoop = 20,
    PteCrossLevelAlias = 21,
    PteInvalidLargePage = 22,
    PteLargePageAlignment = 23,
    DmaRangeOverflow = 24,
    DmaOwnerViolation = 25,
    DmaWriteProhibited = 26,
    DmaNoPermission = 27,
    WalkLimitExceeded = 28,
    IrteReadFault = 29,
    IrteReservedBitSet = 30,
    IrteRemapDisabled = 31,
    IrteInvalidIntType = 32,
    IrtePassThroughFlag = 33,
    IrteSysMgtFlag = 34,
    IrteDestinationViolation = 35,
    IrteVectorViolation = 36,
    IrteGuestPointerNotAligned = 37,
    IrteGuestPointerOutOfRange = 38,
    IrteGuestOwnerViolation = 39,
    InvalidParameter = 40,
};

const char* errorName(ErrorCode code);

struct PhysicalRange {
    uint64_t base = 0;
    uint64_t limit = 0; // inclusive
    bool readable = false;
    bool writable = false;
};

// One element of a page-table walk path recorded on a diagnostic.
struct PathEntry {
    uint64_t tableAddress = 0; // physical address of the containing table
    unsigned index = 0;        // PTE index inside that table
    unsigned level = 0;        // level of the table (1..7)
    uint64_t entryValue = 0;   // raw 64-bit PTE
};

struct Diagnostic {
    ErrorCode code = ErrorCode::Ok;
    uint16_t deviceId = 0;
    uint64_t domainId = 0;
    unsigned irteIndex = 0;
    PhysicalRange range;
    std::vector<PathEntry> path;
    std::string message;
};

struct VectorWindow {
    uint8_t first = 0;
    uint8_t last = 255; // inclusive
};

// Per-device tenant security policy.
struct DevicePolicy {
    uint32_t tenantId = 0;
    std::vector<uint32_t> allowedDomainIds;
    // Physical ranges the tenant owns. DMA outside these ranges is rejected.
    std::vector<PhysicalRange> ownedRanges;
    // Subset of owned ranges that must never be write-covered by DMA.
    std::vector<PhysicalRange> writeProhibitedRanges;
    std::vector<uint32_t> allowedApicIds;
    std::vector<VectorWindow> allowedVectors;
    unsigned irteCount = 256;
    bool requireTranslation = true;
    bool requireInterruptRemap = true;
    bool allowGuestVirtualization = false;
    bool allowVapicIrte = false;
    bool vapicGuestOwned = false; // enforce ownership over the GA target page
};

struct Config {
    unsigned maxPhyAddrBits = 48; // host MAXPHYADDR (supported: 12..52)
    unsigned maxPteVisits = 200000;
    bool checkIgnoredBits = false;
    bool requireRemapForAllDevices = true;
};

// Abstract host physical memory so the library never owns allocation policy.
class IPhysicalMemory {
public:
    virtual ~IPhysicalMemory() = default;
    // Read exactly size bytes starting at physical address address into dst.
    virtual bool read(uint64_t address, void* dst, std::size_t size) const = 0;
};

// Simple memory image made of disjoint, fully resident physical blocks.
class FlatMemoryImage final : public IPhysicalMemory {
public:
    struct Block {
        uint64_t address;
        std::vector<uint8_t> bytes;
    };

    FlatMemoryImage() = default;
    explicit FlatMemoryImage(std::vector<Block> blocks);
    void addBlock(uint64_t address, std::vector<uint8_t> bytes);
    bool read(uint64_t address, void* dst, std::size_t size) const override;
    const std::vector<Block>& blocks() const { return blocks_; }

private:
    std::vector<Block> blocks_;
};

// Bit-packed ownership bitmap: bit i set means 4 KiB frame i is tenant-owned.
struct BitmapView {
    const uint8_t* data = nullptr;
    std::size_t byteLength = 0;
    uint64_t baseAddress = 0;
    unsigned pageShift = 12;
};

// Expand an ownership bitmap into sorted, merged 4 KiB (or larger) ranges.
std::vector<PhysicalRange> bitmapToRanges(const BitmapView& bitmap);

struct DeviceReport {
    uint16_t deviceId = 0;
    uint32_t domainId = 0;
    std::vector<PhysicalRange> reachableRanges; // merged deterministic view
    std::vector<Diagnostic> diagnostics;
};

struct VerificationReport {
    std::vector<DeviceReport> devices;
    const std::vector<Diagnostic>& allDiagnostics() const;
    bool ok() const;

private:
    friend class Verifier;
    mutable std::vector<Diagnostic> cachedDiagnostics_;
};

// Image locating the 256-bit DTE array in host physical memory.
struct DeviceTableImage {
    uint64_t address = 0;
    std::size_t entryCount = 0;
};

class Verifier {
public:
    Verifier(const IPhysicalMemory& memory,
             const std::map<uint16_t, DevicePolicy>& policies,
             Config config = Config{});

    VerificationReport verify(const DeviceTableImage& deviceTable) const;

private:
    const IPhysicalMemory& memory_;
    const std::map<uint16_t, DevicePolicy>& policies_;
    Config config_;
};

} // namespace amdvi

#endif
