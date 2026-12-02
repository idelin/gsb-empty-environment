#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace udfinspect {

enum class UdfSeverity : unsigned char {
    Info = 0,
    Warning = 1,
    High = 2,
    Critical = 3,
};

enum class UdfFindingCode : unsigned int {
    None = 0,
    ImageTruncated,
    ImageTooLarge,
    ReadFailed,
    TagTruncated,
    TagChecksumMismatch,
    TagCrcMismatch,
    TagCrcLengthOutOfSector,
    TagLocationMismatch,
    DescriptorLengthInvalid,
    AnchorNotFound,
    AnchorInvalid,
    AnchorPointerOutOfBounds,
    VdsRangeOutOfBounds,
    RequiredDescriptorMissing,
    LogicalBlockSizeInvalid,
    PartitionRangeOutOfBounds,
    PartitionOverlap,
    PartitionMapMalformed,
    PartitionMapMissingPartition,
    SparingTableInvalid,
    SparingEntryOutOfBounds,
    SparingCycle,
    IcbTagInvalid,
    IcbStrategyUnsupported,
    AllocationDescriptorLength,
    AllocationDescriptorBounds,
    AdChainCycle,
    AdChainDepth,
    AllocationLengthExceeded,
    PhysicalBlockOverlap,
    FidBounds,
    FidEncodingInvalid,
    FidPathTraversal,
    DirectoryCycle,
    EaHeaderBounds,
    EaLocationOrder,
    EaRecordLength,
    EaOverflow,
};

const char* udfFindingCodeName(UdfFindingCode code);
const char* udfSeverityName(UdfSeverity severity);

struct UdfFinding {
    UdfSeverity severity = UdfSeverity::Critical;
    UdfFindingCode code = UdfFindingCode::None;
    std::string codeName;
    std::string message;
    std::uint64_t block = 0xFFFFFFFFFFFFFFFFULL;
    std::uint64_t offset = 0xFFFFFFFFFFFFFFFFULL;
    std::map<std::string, std::string> attributes;
};

struct UdfPolicy {
    std::size_t maxImageBytes = 64U * 1024U * 1024U;
    std::uint32_t maxAdChainDepth = 32;
    std::uint32_t maxDirectoryDepth = 64;
    std::uint32_t maxEaRecords = 1024;
    std::uint64_t maxInformationLength = (1ULL << 40);
    bool strictAllocationLength = true;
    bool validateRedundantAnchors = true;
};

struct UdfReport {
    bool validUdf = false;
    bool inspectionComplete = false;
    std::uint64_t imageSize = 0;
    std::uint32_t logicalBlockSize = 0;
    std::uint64_t logicalBlockCount = 0;
    std::uint32_t anchorBlock = 0xFFFFFFFFU;
    std::vector<UdfFinding> findings;
    UdfPolicy policy;
    std::map<std::string, std::string> metadata;

    bool hasCode(UdfFindingCode code) const;
    std::size_t countSeverity(UdfSeverity severity) const;
    bool accepted() const;
    std::string toText() const;
};

class UdfInspector {
public:
    UdfInspector();
    explicit UdfInspector(UdfPolicy policy);

    UdfReport inspect(const std::vector<std::uint8_t>& image) const;
    UdfReport inspect(const std::uint8_t* data, std::size_t size) const;
    UdfReport inspectFile(const std::string& path) const;

    static std::uint16_t crc16Ccitt(const std::uint8_t* data,
                                    std::size_t length,
                                    std::uint16_t initial = 0);
    static std::uint8_t descriptorTagChecksum(const std::uint8_t tag[16]);

private:
    UdfPolicy policy_;
};

} // namespace udfinspect

using UdfInspector = udfinspect::UdfInspector;
using UdfFinding = udfinspect::UdfFinding;
using UdfPolicy = udfinspect::UdfPolicy;
using UdfReport = udfinspect::UdfReport;
using UdfFindingCode = udfinspect::UdfFindingCode;
using UdfSeverity = udfinspect::UdfSeverity;
