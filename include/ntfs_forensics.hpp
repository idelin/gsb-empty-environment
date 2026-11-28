#ifndef NTFS_FORENSICS_HPP
#define NTFS_FORENSICS_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace ntfs_forensics {

constexpr std::uint32_t kAttributeEnd = 0xFFFFFFFFU;
constexpr std::uint32_t kAttributeStandardInformation = 0x10U;
constexpr std::uint32_t kAttributeAttributeList = 0x20U;
constexpr std::uint32_t kAttributeFileName = 0x30U;
constexpr std::uint32_t kAttributeObjectId = 0x40U;
constexpr std::uint32_t kAttributeSecurityDescriptor = 0x50U;
constexpr std::uint32_t kAttributeVolumeName = 0x60U;
constexpr std::uint32_t kAttributeVolumeInformation = 0x70U;
constexpr std::uint32_t kAttributeData = 0x80U;
constexpr std::uint32_t kAttributeIndexRoot = 0x90U;
constexpr std::uint32_t kAttributeIndexAllocation = 0xA0U;
constexpr std::uint32_t kAttributeBitmap = 0xB0U;
constexpr std::uint32_t kAttributeReparsePoint = 0xC0U;
constexpr std::uint32_t kAttributeEaInformation = 0xD0U;
constexpr std::uint32_t kAttributeEa = 0xE0U;
constexpr std::uint32_t kAttributePropertySet = 0xF0U;
constexpr std::uint32_t kAttributeLoggedUtilityStream = 0x100U;

constexpr std::uint32_t kFileAttributeDirectory = 0x10000000U;

struct ByteView {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;

    ByteView() = default;
    ByteView(const std::uint8_t* bytes, std::size_t byte_count) noexcept
        : data(bytes), size(byte_count) {}
    explicit ByteView(const std::vector<std::uint8_t>& bytes) noexcept
        : data(bytes.data()), size(bytes.size()) {}

    const std::uint8_t* begin() const noexcept { return data; }
    const std::uint8_t* end() const noexcept {
        return data == nullptr ? nullptr : data + size;
    }
    bool empty() const noexcept { return size == 0; }
};

enum class StatusCode {
    Ok = 0,
    EmptyImage,
    TruncatedImage,
    BootSectorTooSmall,
    InvalidOemId,
    InvalidBytesPerSector,
    InvalidSectorsPerCluster,
    InvalidTotalSectors,
    VolumeExceedsImage,
    InvalidMftCluster,
    InvalidMftMirrorCluster,
    InvalidClustersPerFileRecord,
    ArithmeticOverflow,
    MftOutOfBounds,
    InvalidRecordSignature,
    InvalidRecordHeader,
    InvalidBytesAllocated,
    InvalidBytesInUse,
    InvalidFirstAttributeOffset,
    FixupOutOfBounds,
    FixupCountMismatch,
    FixupSignatureMismatch,
    AttributeOutOfBounds,
    AttributeMisaligned,
    AttributeLengthInvalid,
    AttributeHeaderInvalid,
    MissingAttributeTerminator,
    ResidentValueOutOfBounds,
    NonResidentHeaderInvalid,
    AttributeNameOutOfBounds,
    RunlistOutOfBounds,
    RunlistFieldTooWide,
    RunlistInvalidField,
    RunlistMathOverflow,
    RunlistNegativeLcn,
    RunlistClusterOutOfBounds,
    RunlistVcnMismatch,
    MftDataStreamMissing,
    MftRecordOutOfBounds,
    RecordLimitExceeded,
    FileOpenFailed,
    FileReadFailed
};

struct Error {
    StatusCode code = StatusCode::Ok;
    std::string message;
    std::uint64_t offset = 0;
};

template <typename T>
class Result {
public:
    static Result success(T value) {
        Result result;
        result.value_.emplace(std::move(value));
        return result;
    }

    static Result failure(StatusCode code, std::string message,
                          std::uint64_t offset = 0) {
        Result result;
        result.error_.code = code;
        result.error_.message = std::move(message);
        result.error_.offset = offset;
        return result;
    }

    static Result failure(Error error) {
        Result result;
        result.error_ = std::move(error);
        return result;
    }

    bool ok() const noexcept { return value_.has_value(); }
    explicit operator bool() const noexcept { return ok(); }

    T& value() & { return value_.value(); }
    const T& value() const& { return value_.value(); }
    T&& value() && { return std::move(value_.value()); }

    T& operator*() & { return value_.value(); }
    const T& operator*() const& { return value_.value(); }
    T* operator->() { return &value_.value(); }
    const T* operator->() const { return &value_.value(); }

    const Error& error() const noexcept { return error_; }

private:
    std::optional<T> value_;
    Error error_;
};

struct BootSector {
    std::uint16_t bytes_per_sector = 0;
    std::uint8_t sectors_per_cluster = 0;
    std::uint64_t total_sectors = 0;
    std::uint64_t mft_cluster = 0;
    std::uint64_t mft_mirror_cluster = 0;
    std::int8_t clusters_per_file_record = 0;
    std::uint32_t mft_record_size = 0;
    std::uint32_t cluster_size = 0;
    std::uint64_t volume_size = 0;
    std::uint64_t mft_offset = 0;
    std::uint64_t mft_mirror_offset = 0;
};

struct DataRun {
    std::uint64_t vcn = 0;
    std::int64_t lcn = -1;
    std::uint64_t cluster_count = 0;

    bool sparse() const noexcept { return lcn < 0; }
    std::uint64_t end_lcn_exclusive() const noexcept;
};

struct Runlist {
    std::uint64_t start_vcn = 0;
    std::uint64_t last_vcn = 0;
    std::uint64_t cluster_count = 0;
    std::vector<DataRun> runs;

    bool empty() const noexcept { return runs.empty(); }
};

std::string utf16le_to_utf8(const std::uint16_t* code_units,
                            std::size_t code_unit_count);

struct Attribute {
    std::uint32_t type = 0;
    std::uint32_t length = 0;
    std::uint64_t record_offset = 0;
    bool non_resident = false;
    std::uint8_t name_length = 0;
    std::uint16_t name_offset = 0;
    std::uint16_t flags = 0;
    std::uint16_t attribute_id = 0;
    std::string name;
    std::u16string name_utf16;
    std::vector<std::uint8_t> resident_value;
    std::uint64_t start_vcn = 0;
    std::uint64_t last_vcn = 0;
    std::uint64_t allocated_size = 0;
    std::uint64_t real_size = 0;
    std::uint64_t initialized_size = 0;
    Runlist runlist;

    bool unnamed() const noexcept { return name_length == 0; }
};

struct FileName {
    std::uint64_t parent_record = 0;
    std::uint16_t parent_sequence = 0;
    std::uint32_t flags = 0;
    std::string name;
    std::u16string name_utf16;

    bool is_directory() const noexcept {
        return (flags & kFileAttributeDirectory) != 0U;
    }
};

struct DataStream {
    std::string name;
    std::u16string name_utf16;
    bool non_resident = false;
    std::uint64_t allocated_size = 0;
    std::uint64_t real_size = 0;
    std::vector<DataRun> runs;
    std::uint64_t cluster_count = 0;

    bool named() const noexcept { return !name_utf16.empty(); }
    bool has_allocated_clusters() const noexcept;
    std::uint64_t first_lcn() const;
    std::uint64_t last_lcn_inclusive() const;
};

struct MftRecord {
    std::uint64_t number = 0;
    std::uint64_t image_offset = 0;
    std::uint32_t sequence = 0;
    std::uint16_t link_count = 0;
    std::uint16_t flags = 0;
    std::uint32_t bytes_in_use = 0;
    std::uint32_t bytes_allocated = 0;
    std::uint64_t base_record = 0;
    bool in_use = false;
    bool directory = false;
    std::vector<Attribute> attributes;
    std::vector<FileName> file_names;
    std::vector<DataStream> data_streams;

    const FileName* primary_file_name() const noexcept;
};

enum class FindingKind {
    NamedAlternateDataStream,
    CrossLinkedClusters,
    DirectoryCycle,
    OrphanParent
};

enum class Severity {
    Info,
    Low,
    Medium,
    High,
    Critical
};

struct Finding {
    FindingKind kind = FindingKind::OrphanParent;
    Severity severity = Severity::Info;
    std::string message;
    std::uint64_t mft_number = 0;
    std::uint64_t related_mft_number = 0;
    std::string stream_name;
    std::uint64_t first_cluster = 0;
    std::uint64_t cluster_count = 0;
};

struct ClusterOverlap {
    std::uint64_t first_mft_number = 0;
    std::uint64_t second_mft_number = 0;
    std::string first_stream_name;
    std::string second_stream_name;
    std::uint64_t first_lcn = 0;
    std::uint64_t second_lcn = 0;
    std::uint64_t first_cluster_count = 0;
    std::uint64_t second_cluster_count = 0;
    std::uint64_t overlap_first_lcn = 0;
    std::uint64_t overlap_cluster_count = 0;
};

struct DirectoryCycle {
    std::vector<std::uint64_t> mft_numbers;
};

struct NamedDataStreamFinding {
    std::uint64_t mft_number = 0;
    std::string file_name;
    std::string stream_name;
    std::u16string stream_name_utf16;
    bool zone_identifier = false;
    bool non_resident = false;
    bool has_allocated_clusters = false;
    std::uint64_t first_lcn = 0;
    std::uint64_t last_lcn_inclusive = 0;
    std::uint64_t cluster_count = 0;
    std::vector<DataRun> runs;
};

struct AnalysisOptions {
    bool parse_deleted_records = true;
    bool audit_cluster_overlap = true;
    bool audit_directory_cycles = true;
    bool detect_named_streams = true;
    bool follow_mft_runlist = true;
    bool fallback_contiguous_scan = true;
    std::uint64_t max_mft_records = 1048576;
};

struct AnalysisReport {
    BootSector boot;
    std::vector<MftRecord> records;
    std::vector<NamedDataStreamFinding> named_data_streams;
    std::vector<ClusterOverlap> cluster_overlaps;
    std::vector<DirectoryCycle> directory_cycles;
    std::vector<Finding> findings;

    bool has_findings() const noexcept { return !findings.empty(); }
    bool has_critical_findings() const noexcept;
};

Result<BootSector> parse_boot_sector(ByteView image);
Result<BootSector> parse_boot_sector(const std::vector<std::uint8_t>& image);

Result<Runlist> decode_runlist(ByteView runlist, std::uint64_t total_sectors);
Result<Runlist> decode_runlist(
    const std::vector<std::uint8_t>& runlist,
    std::uint64_t total_sectors);
Result<Runlist> decode_runlist(ByteView runlist, std::uint64_t start_vcn,
                               std::uint64_t last_vcn,
                               std::uint64_t total_sectors);

Result<MftRecord> parse_mft_record(ByteView record_bytes,
                                   const BootSector& boot,
                                   std::uint64_t record_number = 0,
                                   std::uint64_t image_offset = 0);
Result<MftRecord> parse_mft_record(
    const std::vector<std::uint8_t>& record_bytes,
    const BootSector& boot, std::uint64_t record_number = 0,
    std::uint64_t image_offset = 0);

Result<AnalysisReport> analyze_image(
    ByteView image, const AnalysisOptions& options = AnalysisOptions{});
Result<AnalysisReport> analyze_image(
    const std::vector<std::uint8_t>& image,
    const AnalysisOptions& options = AnalysisOptions{});
Result<AnalysisReport> analyze_file(
    const std::string& path,
    const AnalysisOptions& options = AnalysisOptions{});

}

namespace ntfs = ntfs_forensics;

#endif
