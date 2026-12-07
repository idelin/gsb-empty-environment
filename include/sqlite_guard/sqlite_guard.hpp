#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace sqlite_guard {

inline constexpr std::uint8_t kSqliteMagic[16] = {
    'S', 'Q', 'L', 'i', 't', 'e', ' ', 'f', 'o', 'r', 'm', 'a', 't', ' ', '3', '\0'};

enum class PageKind : std::uint8_t {
    Unknown = 0,
    InteriorIndex = 0x02,
    InteriorTable = 0x05,
    LeafIndex = 0x0A,
    LeafTable = 0x0D,
};

enum class IssueCode : std::uint32_t {
    None = 0,
    InputTooShort,
    HeaderTruncated,
    BadMagic,
    UnsupportedPageSize,
    BadReservedBytes,
    BadHeaderField,
    PageCountMismatch,
    FileTruncated,
    TrailingBytes,
    InvalidPageNumber,
    UnknownPageType,
    PageHeaderTruncated,
    CellPointerArrayTooLarge,
    CellPointerOutOfRange,
    DuplicateCellPointer,
    VarintTruncated,
    VarintOverflow,
    CellTruncated,
    PayloadLengthInvalid,
    PayloadSplitInvalid,
    CellRegionOverlap,
    CellContentAreaOutOfBounds,
    CellContentAreaOrder,
    FreeblockTruncated,
    FreeblockOutOfRange,
    FreeblockSizeInvalid,
    FreeblockCycle,
    FreeblockOverlap,
    FreelistHeaderMismatch,
    FreelistInvalidPage,
    FreelistTrunkCycle,
    FreelistCountMismatch,
    FreelistDuplicatePage,
    BtreeChildInvalidPage,
    BtreeChildWrongType,
    BtreeChildCycle,
    BtreeRootInvalid,
    UnreachableBtreePage,
    AliasChildPage,
    AliasOverflowPage,
    PageRoleConflict,
    OverflowChainInvalidPage,
    OverflowChainCycle,
    OverflowChainLengthMismatch,
    SchemaRecordInvalid,
    InternalLimit,
};

struct Issue {
    IssueCode code = IssueCode::None;
    std::string code_name;
    std::string message;
    std::uint32_t page = 0;
    std::uint64_t offset = 0;
    std::uint64_t detail = 0;
};

struct HeaderInfo {
    bool complete = false;
    bool magic_valid = false;
    std::uint16_t page_size_encoded = 0;
    std::uint32_t page_size = 0;
    std::uint8_t reserved_bytes = 0;
    std::uint32_t usable_size = 0;
    std::uint32_t file_change_counter = 0;
    std::uint32_t declared_page_count = 0;
    std::uint64_t actual_full_page_count = 0;
    std::uint32_t freelist_trunk = 0;
    std::uint32_t freelist_count = 0;
    std::uint32_t schema_cookie = 0;
    std::uint32_t schema_format = 0;
    std::uint32_t text_encoding = 0;
    std::size_t input_size = 0;
};

struct ScanOptions {
    bool parse_sqlite_schema = true;
    bool check_reachability = true;
};

struct PayloadSplit {
    std::uint64_t local_bytes = 0;
    bool has_overflow = false;
    std::uint64_t minimum_local = 0;
    std::uint64_t maximum_local = 0;
};

struct Report {
    bool safe = false;
    std::vector<Issue> issues;
    HeaderInfo header;
    std::vector<std::uint32_t> schema_roots;
    std::uint64_t btree_page_count = 0;
    std::uint64_t overflow_page_count = 0;
    std::uint64_t freelist_page_count = 0;

    bool has_code(IssueCode code) const;
    std::size_t count_code(IssueCode code) const;
    std::string summary() const;
};

const char* issue_code_name(IssueCode code);

bool read_varint(const std::uint8_t* data, std::size_t available,
                 std::uint64_t& value, std::size_t& consumed);

PayloadSplit payload_split(PageKind kind, std::uint64_t usable_size,
                           std::uint64_t payload_size);

Report scan(const std::uint8_t* data, std::size_t size,
            const ScanOptions& options = ScanOptions{});

Report scan(const std::vector<std::uint8_t>& data,
            const ScanOptions& options = ScanOptions{});

Report scan_file(const std::string& path,
                const ScanOptions& options = ScanOptions{});

}  // namespace sqlite_guard
