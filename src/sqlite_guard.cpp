#include "sqlite_guard/sqlite_guard.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace sqlite_guard {

const char* issue_code_name(IssueCode code) {
    switch (code) {
        case IssueCode::None: return "NONE";
        case IssueCode::InputTooShort: return "INPUT_TOO_SHORT";
        case IssueCode::HeaderTruncated: return "HEADER_TRUNCATED";
        case IssueCode::BadMagic: return "BAD_MAGIC";
        case IssueCode::UnsupportedPageSize: return "UNSUPPORTED_PAGE_SIZE";
        case IssueCode::BadReservedBytes: return "BAD_RESERVED_BYTES";
        case IssueCode::BadHeaderField: return "BAD_HEADER_FIELD";
        case IssueCode::PageCountMismatch: return "PAGE_COUNT_MISMATCH";
        case IssueCode::FileTruncated: return "FILE_TRUNCATED";
        case IssueCode::TrailingBytes: return "TRAILING_BYTES";
        case IssueCode::InvalidPageNumber: return "INVALID_PAGE_NUMBER";
        case IssueCode::UnknownPageType: return "UNKNOWN_PAGE_TYPE";
        case IssueCode::PageHeaderTruncated: return "PAGE_HEADER_TRUNCATED";
        case IssueCode::CellPointerArrayTooLarge: return "CELL_POINTER_ARRAY_TOO_LARGE";
        case IssueCode::CellPointerOutOfRange: return "CELL_POINTER_OUT_OF_RANGE";
        case IssueCode::DuplicateCellPointer: return "DUPLICATE_CELL_POINTER";
        case IssueCode::VarintTruncated: return "VARINT_TRUNCATED";
        case IssueCode::VarintOverflow: return "VARINT_OVERFLOW";
        case IssueCode::CellTruncated: return "CELL_TRUNCATED";
        case IssueCode::PayloadLengthInvalid: return "PAYLOAD_LENGTH_INVALID";
        case IssueCode::PayloadSplitInvalid: return "PAYLOAD_SPLIT_INVALID";
        case IssueCode::CellRegionOverlap: return "CELL_REGION_OVERLAP";
        case IssueCode::CellContentAreaOutOfBounds: return "CELL_CONTENT_AREA_OUT_OF_BOUNDS";
        case IssueCode::CellContentAreaOrder: return "CELL_CONTENT_AREA_ORDER";
        case IssueCode::FreeblockTruncated: return "FREEBLOCK_TRUNCATED";
        case IssueCode::FreeblockOutOfRange: return "FREEBLOCK_OUT_OF_RANGE";
        case IssueCode::FreeblockSizeInvalid: return "FREEBLOCK_SIZE_INVALID";
        case IssueCode::FreeblockCycle: return "FREEBLOCK_CYCLE";
        case IssueCode::FreeblockOverlap: return "FREEBLOCK_OVERLAP";
        case IssueCode::FreelistHeaderMismatch: return "FREELIST_HEADER_MISMATCH";
        case IssueCode::FreelistInvalidPage: return "FREELIST_INVALID_PAGE";
        case IssueCode::FreelistTrunkCycle: return "FREELIST_TRUNK_CYCLE";
        case IssueCode::FreelistCountMismatch: return "FREELIST_COUNT_MISMATCH";
        case IssueCode::FreelistDuplicatePage: return "FREELIST_DUPLICATE_PAGE";
        case IssueCode::BtreeChildInvalidPage: return "BTREE_CHILD_INVALID_PAGE";
        case IssueCode::BtreeChildWrongType: return "BTREE_CHILD_WRONG_TYPE";
        case IssueCode::BtreeChildCycle: return "BTREE_CHILD_CYCLE";
        case IssueCode::BtreeRootInvalid: return "BTREE_ROOT_INVALID";
        case IssueCode::UnreachableBtreePage: return "UNREACHABLE_BTREE_PAGE";
        case IssueCode::AliasChildPage: return "ALIAS_CHILD_PAGE";
        case IssueCode::AliasOverflowPage: return "ALIAS_OVERFLOW_PAGE";
        case IssueCode::PageRoleConflict: return "PAGE_ROLE_CONFLICT";
        case IssueCode::OverflowChainInvalidPage: return "OVERFLOW_CHAIN_INVALID_PAGE";
        case IssueCode::OverflowChainCycle: return "OVERFLOW_CHAIN_CYCLE";
        case IssueCode::OverflowChainLengthMismatch: return "OVERFLOW_CHAIN_LENGTH_MISMATCH";
        case IssueCode::SchemaRecordInvalid: return "SCHEMA_RECORD_INVALID";
        case IssueCode::InternalLimit: return "INTERNAL_LIMIT";
    }
    return "UNKNOWN_ISSUE";
}

bool Report::has_code(IssueCode code) const {
    for (const Issue& issue : issues) {
        if (issue.code == code) return true;
    }
    return false;
}

std::size_t Report::count_code(IssueCode code) const {
    std::size_t count = 0;
    for (const Issue& issue : issues) {
        if (issue.code == code) ++count;
    }
    return count;
}

std::string Report::summary() const {
    std::ostringstream out;
    if (safe) {
        out << "safe SQLite image: " << header.page_size << " byte pages, "
            << header.declared_page_count << " declared pages";
    } else {
        out << "unsafe SQLite image: " << issues.size() << " finding(s)";
    }
    return out.str();
}

bool read_varint(const std::uint8_t* data, std::size_t available,
                 std::uint64_t& value, std::size_t& consumed) {
    value = 0;
    for (int i = 0; i < 8; ++i) {
        if (static_cast<std::size_t>(i) >= available) {
            consumed = static_cast<std::size_t>(i);
            return false;
        }
        std::uint8_t byte = data[i];
        value = (value << 7) | static_cast<std::uint64_t>(byte & 0x7FU);
        if ((byte & 0x80U) == 0) {
            consumed = static_cast<std::size_t>(i) + 1;
            return true;
        }
    }
    if (available < 9) {
        consumed = 8;
        return false;
    }
    value = (value << 8) | static_cast<std::uint64_t>(data[8]);
    consumed = 9;
    return true;
}

PayloadSplit payload_split(PageKind kind, std::uint64_t usable_size,
                           std::uint64_t payload_size) {
    PayloadSplit result;
    if (usable_size < 64) {
        result.local_bytes = payload_size;
        result.maximum_local = usable_size;
        return result;
    }

    const std::uint64_t u = usable_size;
    std::uint64_t minimum_local = ((u - 12U) * 32U) / 255U;
    minimum_local = minimum_local >= 23U ? minimum_local - 23U : 0U;

    std::uint64_t maximum_local;
    if (kind == PageKind::LeafTable || kind == PageKind::InteriorTable) {
        maximum_local = u - 35U;
    } else {
        maximum_local = ((u - 12U) * 64U) / 255U;
        maximum_local = maximum_local >= 23U ? maximum_local - 23U : 0U;
    }

    result.minimum_local = minimum_local;
    result.maximum_local = maximum_local;

    if (payload_size <= maximum_local) {
        result.local_bytes = payload_size;
        return result;
    }

    const std::uint64_t overflow_capacity = u - 4U;
    const std::uint64_t candidate =
        minimum_local + (payload_size - minimum_local) % overflow_capacity;
    const std::uint64_t local = candidate <= maximum_local ? candidate : minimum_local;

    result.local_bytes = local;
    result.has_overflow = local < payload_size;
    return result;
}

namespace {

using std::uint8_t;
using std::uint16_t;
using std::uint32_t;
using std::uint64_t;

enum IntervalRole {
    kRoleFileHeader = 0,
    kRolePageHeader = 1,
    kRolePointerArray = 2,
    kRoleCell = 3,
    kRoleFreeblock = 4,
};

struct Interval {
    uint64_t start;
    uint64_t end;
    int role;
    uint32_t owner;
};

struct ChildEdge {
    uint32_t child;
    uint32_t offset;
    bool right_most;
};

struct OverflowRef {
    uint32_t page;
    uint32_t cell_offset;
    uint64_t payload_size;
    uint64_t local_size;
    uint64_t remaining;
    uint32_t first_page;
};

struct CellInfo {
    uint32_t offset = 0;
    uint8_t type = 0;
    uint64_t end = 0;
    uint64_t payload_size = 0;
    uint64_t local_size = 0;
    uint64_t payload_start = 0;
    uint64_t payload_varint_length = 0;
    uint64_t rowid_varint_length = 0;
    uint32_t child_page = 0;
    bool has_overflow = false;
    uint32_t first_overflow = 0;
    bool parsed = false;
};

struct PageInfo {
    uint32_t number = 0;
    size_t base = 0;
    size_t header_offset = 0;
    uint8_t type = 0;
    uint16_t header_length = 0;
    uint16_t cell_count = 0;
    uint16_t first_freeblock = 0;
    uint16_t content_start_raw = 0;
    uint32_t content_start = 0;
    uint8_t fragmented_free_bytes = 0;
    uint32_t right_child = 0;
    bool header_parsed = false;

    std::vector<uint16_t> pointers;
    std::vector<Interval> intervals;
    std::vector<ChildEdge> children;
    std::vector<OverflowRef> overflows;
    std::vector<CellInfo> cells;
};

struct OverflowChain {
    uint32_t first_page = 0;
    uint32_t owner_page = 0;
    uint32_t owner_cell = 0;
    uint64_t expected_pages = 0;
    std::vector<uint32_t> pages;
    bool cycle = false;
    bool length_mismatch = false;
};

struct RecordValue {
    uint64_t integer = 0;
    std::string text;
    bool is_text = false;
    bool is_null = false;
};

uint16_t load_be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t load_be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

bool is_power_of_two(uint32_t value) {
    return value != 0 && (value & (value - 1U)) == 0;
}

uint64_t serial_byte_length(uint64_t serial) {
    static const uint8_t kIntegerLengths[7] = {0, 1, 2, 3, 4, 6, 8};
    if (serial <= 6) return kIntegerLengths[serial];
    if (serial == 7 || serial == 8 || serial == 9) return serial == 7 ? 8U : 0U;
    if (serial >= 12) return (serial - 12U) / 2U;
    return std::numeric_limits<uint64_t>::max();
}

bool decode_record(const std::vector<uint8_t>& record, std::vector<RecordValue>& values) {
    uint64_t header_length = 0;
    size_t header_length_used = 0;
    if (!read_varint(record.data(), record.size(), header_length, header_length_used)) {
        return false;
    }
    if (header_length < header_length_used || header_length > record.size()) {
        return false;
    }

    size_t position = header_length_used;
    std::vector<uint64_t> serials;
    while (position < header_length) {
        uint64_t serial = 0;
        size_t used = 0;
        if (!read_varint(record.data() + position,
                         static_cast<size_t>(header_length - position),
                         serial, used)) {
            return false;
        }
        serials.push_back(serial);
        position += used;
    }
    if (position != header_length) return false;

    size_t body_position = static_cast<size_t>(header_length);
    for (uint64_t serial : serials) {
        const uint64_t length = serial_byte_length(serial);
        if (length == std::numeric_limits<uint64_t>::max() ||
            length > record.size() - body_position) {
            return false;
        }
        const uint8_t* body = record.data() + body_position;
        RecordValue value;

        if (serial == 0) {
            value.is_null = true;
        } else if (serial <= 6) {
            uint64_t decoded = 0;
            for (uint64_t i = 0; i < length; ++i) {
                decoded = (decoded << 8) | body[i];
            }
            if (length < 8 && (body[0] & 0x80U) != 0) {
                decoded |= ~0ULL << (8U * length);
            }
            value.integer = decoded;
        } else if (serial == 7) {
            value.integer = 0;
        } else if (serial == 8) {
            value.integer = 0;
        } else if (serial == 9) {
            value.integer = 1;
        } else {
            value.is_text = (serial & 1U) != 0;
            value.text.assign(reinterpret_cast<const char*>(body),
                              static_cast<size_t>(length));
        }

        values.push_back(std::move(value));
        body_position += static_cast<size_t>(length);
    }
    return true;
}

uint64_t expected_overflow_pages(uint64_t remaining, uint64_t capacity) {
    if (remaining == 0) return 0;
    return remaining / capacity + (remaining % capacity != 0 ? 1U : 0U);
}

class Scanner {
public:
    Scanner(const uint8_t* data, size_t size, ScanOptions options)
        : data_(data), size_(size), options_(std::move(options)) {}

    Report run() {
        report_.header.input_size = size_;
        if (size_ < 100) {
            add_issue(IssueCode::HeaderTruncated, 0, size_,
                      "SQLite header requires 100 bytes", size_);
            return report_;
        }

        report_.header.complete = true;
        if (std::memcmp(data_, kSqliteMagic, sizeof(kSqliteMagic)) != 0) {
            add_issue(IssueCode::BadMagic, 1, 0, "missing SQLite format 3 magic");
            return report_;
        }
        report_.header.magic_valid = true;

        const uint16_t encoded_page_size = load_be16(data_ + 16);
        report_.header.page_size_encoded = encoded_page_size;
        uint32_t page_size = 0;
        if (encoded_page_size == 1) {
            page_size = 65536;
        } else if (encoded_page_size >= 512 && encoded_page_size <= 32768 &&
                   is_power_of_two(encoded_page_size)) {
            page_size = encoded_page_size;
        }
        if (page_size == 0) {
            add_issue(IssueCode::UnsupportedPageSize, 1, 16,
                      "page size must be a power of two from 512 through 32768, "
                      "or encoded value 1 for 65536",
                      encoded_page_size);
            return report_;
        }

        page_size_ = page_size;
        reserved_bytes_ = data_[20];
        usable_size_ = page_size_ - reserved_bytes_;
        report_.header.page_size = page_size_;
        report_.header.reserved_bytes = reserved_bytes_;
        report_.header.usable_size = usable_size_;

        if (data_[21] != 64 || data_[22] != 32 || data_[23] != 32) {
            add_issue(IssueCode::BadHeaderField, 1, 21,
                      "embedded payload fraction bytes must be 64, 32, and 32");
        }

        report_.header.file_change_counter = load_be32(data_ + 24);
        declared_pages_ = load_be32(data_ + 28);
        free_trunk_ = load_be32(data_ + 32);
        free_count_ = load_be32(data_ + 36);
        report_.header.declared_page_count = declared_pages_;
        report_.header.freelist_trunk = free_trunk_;
        report_.header.freelist_count = free_count_;
        report_.header.schema_cookie = load_be32(data_ + 40);
        report_.header.schema_format = load_be32(data_ + 44);
        report_.header.text_encoding = load_be32(data_ + 56);

        if (report_.header.schema_format < 1 || report_.header.schema_format > 4) {
            add_issue(IssueCode::BadHeaderField, 1, 44, "unsupported schema format number",
                      report_.header.schema_format);
        }
        if (report_.header.text_encoding < 1 || report_.header.text_encoding > 3) {
            add_issue(IssueCode::BadHeaderField, 1, 56, "unsupported text encoding",
                      report_.header.text_encoding);
        }
        if (declared_pages_ == 0) {
            add_issue(IssueCode::PageCountMismatch, 1, 28, "declared page count is zero");
        }

        full_pages_ = static_cast<uint64_t>(size_) / page_size_;
        report_.header.actual_full_page_count = full_pages_;
        const uint64_t required_bytes = uint64_t(declared_pages_) * page_size_;
        if (static_cast<uint64_t>(size_) < required_bytes) {
            add_issue(IssueCode::FileTruncated, declared_pages_, size_,
                      "file is shorter than declared page count", required_bytes);
        } else if (static_cast<uint64_t>(size_) > required_bytes) {
            add_issue(IssueCode::PageCountMismatch, 1, 28,
                      "file size does not match declared page count", required_bytes);
        }
        if (size_ % page_size_ != 0) {
            add_issue(IssueCode::TrailingBytes, static_cast<uint32_t>(full_pages_ + 1),
                      full_pages_ * page_size_, "partial trailing page");
        }
        if (declared_pages_ != 0) {
            if (free_trunk_ != 0 && free_trunk_ > declared_pages_) {
                add_issue(IssueCode::InvalidPageNumber, free_trunk_, 32,
                          "freelist trunk page is beyond declared page count");
            }
            if (free_count_ > declared_pages_) {
                add_issue(IssueCode::InvalidPageNumber, 1, 36,
                          "freelist page count exceeds declared page count", free_count_);
            }
        }
        if ((free_trunk_ == 0) != (free_count_ == 0)) {
            add_issue(IssueCode::FreelistHeaderMismatch, 1, 32,
                      "freelist trunk and count must both be zero or both nonzero");
        }

        pages_.resize(static_cast<size_t>(full_pages_) + 1);
        for (uint32_t page = 1; page <= full_pages_ && page < pages_.size(); ++page) {
            pages_[page].number = page;
            pages_[page].base = page_base(page);
        }

        analyze_pages();
        traverse_overflow_chains();
        traverse_freelist();
        classify_pages();
        parse_schema_roots();
        analyze_topology();

        report_.btree_page_count = btree_pages_.size();
        report_.overflow_page_count = overflow_pages_.size();
        report_.freelist_page_count = freelist_pages_.size();
        report_.safe = report_.issues.empty();
        return report_;
    }

private:
    const uint8_t* data_;
    size_t size_;
    ScanOptions options_;
    Report report_;

    uint32_t page_size_ = 0;
    uint32_t usable_size_ = 0;
    uint8_t reserved_bytes_ = 0;
    uint32_t declared_pages_ = 0;
    uint32_t free_trunk_ = 0;
    uint32_t free_count_ = 0;
    uint64_t full_pages_ = 0;

    std::vector<PageInfo> pages_;
    std::unordered_set<uint32_t> btree_pages_;
    std::unordered_set<uint32_t> overflow_pages_;
    std::unordered_set<uint32_t> freelist_pages_;
    std::unordered_set<uint32_t> root_pages_;
    std::unordered_map<uint32_t, PageKind> root_family_;
    std::unordered_map<uint32_t, std::vector<uint32_t>> child_parents_;
    std::unordered_map<uint64_t, size_t> chain_by_owner_;
    std::vector<OverflowChain> chains_;

    void add_issue(IssueCode code, uint32_t page, uint64_t offset,
                  const std::string& message, uint64_t detail = 0) {
        Issue issue;
        issue.code = code;
        issue.code_name = issue_code_name(code);
        issue.message = message;
        issue.page = page;
        issue.offset = offset;
        issue.detail = detail;
        report_.issues.push_back(std::move(issue));
    }

    bool page_exists(uint32_t page) const {
        return page != 0 && static_cast<uint64_t>(page) <= full_pages_;
    }

    size_t page_base(uint32_t page) const {
        return static_cast<size_t>(static_cast<uint64_t>(page - 1U) * page_size_);
    }

    bool page_u16(uint32_t page, uint64_t offset, uint16_t& value) const {
        if (!page_exists(page) || offset + 2U > usable_size_) return false;
        value = load_be16(data_ + page_base(page) + static_cast<size_t>(offset));
        return true;
    }

    bool page_u32(uint32_t page, uint64_t offset, uint32_t& value) const {
        if (!page_exists(page) || offset + 4U > usable_size_) return false;
        value = load_be32(data_ + page_base(page) + static_cast<size_t>(offset));
        return true;
    }

    bool page_varint(PageInfo& page, uint64_t offset, uint64_t& value, size_t& consumed) const {
        if (offset >= usable_size_) return false;
        const size_t available = static_cast<size_t>(usable_size_ - offset);
        return read_varint(data_ + page.base + static_cast<size_t>(offset),
                           available, value, consumed);
    }

    void analyze_pages() {
        for (size_t index = 1; index < pages_.size(); ++index) {
            analyze_page(static_cast<uint32_t>(index));
        }
    }

    void analyze_page(uint32_t page_number) {
        PageInfo& page = pages_[page_number];
        const size_t btree_header_offset = page_number == 1 ? 100U : 0U;
        page.header_offset = btree_header_offset;
        page.type = data_[page.base + btree_header_offset];

        if (page.type != static_cast<uint8_t>(PageKind::InteriorIndex) &&
            page.type != static_cast<uint8_t>(PageKind::InteriorTable) &&
            page.type != static_cast<uint8_t>(PageKind::LeafIndex) &&
            page.type != static_cast<uint8_t>(PageKind::LeafTable)) {
            return;
        }
        btree_pages_.insert(page_number);

        page.header_length = (page.type == static_cast<uint8_t>(PageKind::InteriorIndex) ||
                              page.type == static_cast<uint8_t>(PageKind::InteriorTable))
                                 ? 12U : 8U;
        if (btree_header_offset + page.header_length > usable_size_) {
            add_issue(IssueCode::PageHeaderTruncated, page_number, btree_header_offset,
                      "B-tree page header crosses usable page boundary");
            return;
        }

        page_u16(page_number, btree_header_offset + 1U, page.first_freeblock);
        page_u16(page_number, btree_header_offset + 3U, page.cell_count);
        page_u16(page_number, btree_header_offset + 5U, page.content_start_raw);
        page.fragmented_free_bytes =
            data_[page.base + btree_header_offset + 7U];
        if (page.header_length == 12U) {
            page_u32(page_number, btree_header_offset + 8U, page.right_child);
        }
        page.header_parsed = true;

        const uint64_t pointer_array_end =
            uint64_t(btree_header_offset) + page.header_length +
            uint64_t(2U) * page.cell_count;
        if (pointer_array_end > usable_size_) {
            add_issue(IssueCode::CellPointerArrayTooLarge, page_number,
                      btree_header_offset + 3U,
                      "cell pointer array exceeds usable size", pointer_array_end);
        }

        if (page_number == 1) {
            page.intervals.push_back({0, 100, kRoleFileHeader, page_number});
        }
        page.intervals.push_back({
            btree_header_offset, btree_header_offset + page.header_length,
            kRolePageHeader, page_number});
        page.intervals.push_back({
            btree_header_offset + page.header_length, pointer_array_end,
            kRolePointerArray, page_number});

        page.content_start = page.content_start_raw == 0 ? 65536U : page.content_start_raw;
        if (page.content_start > usable_size_) {
            add_issue(IssueCode::CellContentAreaOutOfBounds, page_number,
                      btree_header_offset + 5U,
                      "cell content area start crosses usable size", page.content_start);
        }
        if (pointer_array_end <= usable_size_ && page.content_start < pointer_array_end) {
            add_issue(IssueCode::CellContentAreaOrder, page_number,
                      btree_header_offset + 5U,
                      "cell content area starts before cell pointer array ends");
        }

        std::unordered_set<uint16_t> seen_pointers;
        for (uint32_t cell_index = 0; cell_index < page.cell_count; ++cell_index) {
            const uint64_t pointer_position =
                uint64_t(btree_header_offset) + page.header_length + 2ULL * cell_index;
            uint16_t offset = 0;
            if (!page_u16(page_number, pointer_position, offset)) {
                add_issue(IssueCode::CellPointerOutOfRange, page_number,
                          pointer_position, "cell pointer entry is truncated");
                continue;
            }
            page.pointers.push_back(offset);

            if (offset == 0 || uint64_t(offset) < pointer_array_end ||
                uint64_t(offset) >= usable_size_) {
                add_issue(IssueCode::CellPointerOutOfRange, page_number, offset,
                          "cell pointer lies outside the usable cell region");
                continue;
            }
            if (!seen_pointers.insert(offset).second) {
                add_issue(IssueCode::DuplicateCellPointer, page_number, offset,
                          "two cell pointer entries reference the same offset");
            }

            parse_cell(page, offset);
        }

        parse_freeblocks(page);
        check_intervals(page);
    }

    void parse_cell(PageInfo& page, uint16_t offset) {
        CellInfo cell;
        cell.offset = offset;
        cell.type = page.type;
        const uint32_t page_number = page.number;
        uint64_t cursor = offset;

        if (page.type == static_cast<uint8_t>(PageKind::InteriorTable)) {
            uint32_t child = 0;
            if (!page_u32(page_number, cursor, child)) {
                add_issue(IssueCode::CellTruncated, page_number, cursor,
                          "interior table child pointer is truncated");
                return;
            }
            cursor += 4;
            uint64_t rowid = 0;
            size_t rowid_length = 0;
            if (!page_varint(page, cursor, rowid, rowid_length)) {
                add_issue(IssueCode::VarintTruncated, page_number, cursor,
                          "table interior rowid varint is truncated");
                return;
            }
            cursor += static_cast<uint64_t>(rowid_length);
            cell.parsed = true;
            cell.end = cursor;
            cell.child_page = child;
            cell.rowid_varint_length = rowid_length;
            page.children.push_back({child, offset, false});
            page.cells.push_back(cell);
            page.intervals.push_back({offset, cursor, kRoleCell, page_number});
            return;
        }

        if (page.type == static_cast<uint8_t>(PageKind::InteriorIndex)) {
            uint32_t child = 0;
            if (!page_u32(page_number, cursor, child)) {
                add_issue(IssueCode::CellTruncated, page_number, cursor,
                          "interior index child pointer is truncated");
                return;
            }
            cursor += 4;
            cell.child_page = child;
            page.children.push_back({child, offset, false});
        }

        uint64_t payload_size = 0;
        size_t payload_varint_length = 0;
        if (!page_varint(page, cursor, payload_size, payload_varint_length)) {
            add_issue(IssueCode::VarintTruncated, page_number, cursor,
                      "cell payload length varint is truncated");
            return;
        }
        cursor += static_cast<uint64_t>(payload_varint_length);
        cell.payload_size = payload_size;
        cell.payload_varint_length = payload_varint_length;

        if (page.type == static_cast<uint8_t>(PageKind::LeafTable)) {
            uint64_t rowid = 0;
            size_t rowid_length = 0;
            if (!page_varint(page, cursor, rowid, rowid_length)) {
                add_issue(IssueCode::VarintTruncated, page_number, cursor,
                          "table leaf rowid varint is truncated");
                return;
            }
            cursor += static_cast<uint64_t>(rowid_length);
            cell.rowid_varint_length = rowid_length;
        }

        cell.payload_start = cursor;
        const PageKind split_kind =
            page.type == static_cast<uint8_t>(PageKind::LeafTable)
                ? PageKind::LeafTable
                : PageKind::LeafIndex;
        const PayloadSplit split = payload_split(split_kind, usable_size_, payload_size);
        cell.local_size = split.local_bytes;

        const uint64_t local_end = cursor + split.local_bytes;
        if (local_end > usable_size_) {
            add_issue(IssueCode::PayloadLengthInvalid, page_number, cursor,
                      "local payload prefix crosses usable page boundary",
                      payload_size);
            return;
        }

        if (split.has_overflow) {
            const uint64_t overflow_pointer_offset = local_end;
            uint32_t first_overflow = 0;
            if (!page_u32(page_number, overflow_pointer_offset, first_overflow)) {
                add_issue(IssueCode::CellTruncated, page_number, overflow_pointer_offset,
                          "overflow page pointer is truncated");
                return;
            }
            const uint64_t cell_end = overflow_pointer_offset + 4U;
            if (cell_end > usable_size_) {
                add_issue(IssueCode::CellTruncated, page_number, overflow_pointer_offset,
                          "overflow pointer crosses usable page boundary");
                return;
            }
            cell.has_overflow = true;
            cell.first_overflow = first_overflow;
            cell.end = cell_end;
            cell.parsed = true;
            page.overflows.push_back({
                page_number, offset, payload_size, split.local_bytes,
                payload_size - split.local_bytes, first_overflow});
        } else {
            const uint64_t cell_end = cursor + payload_size;
            if (cell_end > usable_size_) {
                add_issue(IssueCode::CellTruncated, page_number, cursor,
                          "declared payload crosses usable page boundary", payload_size);
                return;
            }
            cell.end = cell_end;
            cell.parsed = true;
        }

        page.cells.push_back(cell);
        page.intervals.push_back({offset, cell.end, kRoleCell, page_number});
    }

    void parse_freeblocks(PageInfo& page) {
        uint32_t freeblock_offset = page.first_freeblock;
        std::unordered_set<uint32_t> seen;
        while (freeblock_offset != 0) {
            if (!seen.insert(freeblock_offset).second) {
                add_issue(IssueCode::FreeblockCycle, page.number, freeblock_offset,
                          "freeblock linked list contains a cycle");
                return;
            }

            uint16_t next_offset = 0;
            uint16_t block_size = 0;
            if (!page_u16(page.number, freeblock_offset, next_offset) ||
                !page_u16(page.number, freeblock_offset + 2U, block_size)) {
                add_issue(IssueCode::FreeblockTruncated, page.number, freeblock_offset,
                          "freeblock header is truncated");
                return;
            }
            if (block_size < 4U) {
                add_issue(IssueCode::FreeblockSizeInvalid, page.number, freeblock_offset,
                          "freeblock size is smaller than its four-byte header", block_size);
                return;
            }
            const uint64_t end = uint64_t(freeblock_offset) + block_size;
            if (end > usable_size_) {
                add_issue(IssueCode::FreeblockOutOfRange, page.number, freeblock_offset,
                          "freeblock interval crosses usable size", end);
                return;
            }

            page.intervals.push_back({freeblock_offset, end, kRoleFreeblock, page.number});
            if (next_offset == 0) return;
            freeblock_offset = next_offset;
        }
    }

    void check_intervals(PageInfo& page) {
        std::sort(page.intervals.begin(), page.intervals.end(),
                  [](const Interval& left, const Interval& right) {
                      if (left.start != right.start) return left.start < right.start;
                      return left.end < right.end;
                  });
        for (size_t i = 1; i < page.intervals.size(); ++i) {
            const Interval& previous = page.intervals[i - 1];
            const Interval& current = page.intervals[i];
            if (current.start < previous.end) {
                add_issue(IssueCode::CellRegionOverlap, page.number, current.start,
                          "page regions overlap: role " +
                              std::to_string(previous.role) + " ends at " +
                              std::to_string(previous.end) + ", role " +
                              std::to_string(current.role) + " starts at " +
                              std::to_string(current.start),
                          previous.end - current.start);
            }
        }
    }

    void traverse_overflow_chains() {
        std::unordered_map<uint32_t, uint32_t> first_owner;
        std::unordered_map<uint32_t, size_t> page_chain;
        const uint64_t capacity = uint64_t(usable_size_) - 4U;

        for (size_t index = 1; index < pages_.size(); ++index) {
            PageInfo& page = pages_[index];
            for (const OverflowRef& ref : page.overflows) {
                const uint64_t owner_key =
                    (uint64_t(ref.page) << 32) | uint64_t(ref.cell_offset);
                chain_by_owner_[owner_key] = chains_.size();
                chains_.push_back(OverflowChain{});
                OverflowChain& chain = chains_.back();
                chain.first_page = ref.first_page;
                chain.owner_page = ref.page;
                chain.owner_cell = ref.cell_offset;
                chain.expected_pages = expected_overflow_pages(ref.remaining, capacity);

                auto owner_it = first_owner.find(ref.first_page);
                if (owner_it != first_owner.end() &&
                    owner_it->second != (ref.page << 16 | ref.cell_offset)) {
                    add_issue(IssueCode::AliasOverflowPage, ref.first_page, 0,
                              "overflow first page is shared by multiple cells");
                }
                first_owner[ref.first_page] = (ref.page << 16) | ref.cell_offset;

                if (!page_exists(ref.first_page) || ref.first_page == 1U) {
                    add_issue(IssueCode::OverflowChainInvalidPage, ref.page,
                              ref.cell_offset, "overflow first page is invalid",
                              ref.first_page);
                } else {
                    uint32_t current = ref.first_page;
                    std::unordered_set<uint32_t> path;
                    while (current != 0) {
                        if (!page_exists(current)) {
                            add_issue(IssueCode::OverflowChainInvalidPage, ref.page,
                                      ref.cell_offset, "overflow chain references missing page",
                                      current);
                            break;
                        }
                        if (!path.insert(current).second) {
                            chain.cycle = true;
                            add_issue(IssueCode::OverflowChainCycle, current, 0,
                                      "overflow page chain contains a cycle");
                            break;
                        }

                        auto claimed = page_chain.find(current);
                        if (claimed != page_chain.end() && claimed->second != chains_.size() - 1) {
                            add_issue(IssueCode::AliasOverflowPage, current, 0,
                                      "overflow page belongs to multiple chains");
                        }
                        if (btree_pages_.count(current) != 0) {
                            add_issue(IssueCode::PageRoleConflict, current, 0,
                                      "overflow page is also a B-tree page");
                        }

                        overflow_pages_.insert(current);
                        page_chain[current] = chains_.size() - 1;
                        chain.pages.push_back(current);

                        uint32_t next = 0;
                        if (!page_u32(current, 0, next)) {
                            add_issue(IssueCode::OverflowChainInvalidPage, current, 0,
                                      "overflow next-page pointer is truncated");
                            break;
                        }
                        if (next == 0) break;
                        current = next;
                    }
                }

                if (!chain.cycle && chain.pages.size() != chain.expected_pages) {
                    chain.length_mismatch = true;
                    add_issue(IssueCode::OverflowChainLengthMismatch, ref.page,
                              ref.cell_offset,
                              "overflow chain page count does not match payload length",
                              (uint64_t(chain.pages.size()) << 32) | chain.expected_pages);
                }
            }
        }
    }

    void traverse_freelist() {
        if (free_trunk_ == 0) return;

        uint32_t current = free_trunk_;
        std::unordered_set<uint32_t> trunk_path;
        uint64_t counted_pages = 0;

        while (current != 0) {
            if (!page_exists(current)) {
                add_issue(IssueCode::FreelistInvalidPage, current, 0,
                          "freelist trunk page is missing");
                return;
            }
            if (!trunk_path.insert(current).second) {
                add_issue(IssueCode::FreelistTrunkCycle, current, 0,
                          "freelist trunk chain contains a cycle");
                break;
            }
            if (freelist_pages_.count(current) != 0) {
                add_issue(IssueCode::FreelistDuplicatePage, current, 0,
                          "freelist trunk page is referenced more than once");
            }
            freelist_pages_.insert(current);
            ++counted_pages;

            uint32_t leaf_count = 0;
            if (!page_u32(current, 4, leaf_count)) {
                add_issue(IssueCode::FreelistInvalidPage, current, 4,
                          "freelist leaf count is truncated");
                return;
            }
            const uint64_t array_end = 8ULL + 4ULL * leaf_count;
            if (array_end > usable_size_) {
                add_issue(IssueCode::FreelistInvalidPage, current, 4,
                          "freelist leaf array exceeds usable size", array_end);
                return;
            }

            for (uint32_t i = 0; i < leaf_count; ++i) {
                uint32_t leaf = 0;
                const uint64_t entry_offset = 8ULL + 4ULL * i;
                if (!page_u32(current, entry_offset, leaf)) {
                    add_issue(IssueCode::FreelistInvalidPage, current, entry_offset,
                              "freelist leaf page entry is truncated");
                    continue;
                }
                if (!page_exists(leaf)) {
                    add_issue(IssueCode::FreelistInvalidPage, leaf, 0,
                              "freelist leaf page is missing");
                    continue;
                }
                if (freelist_pages_.count(leaf) != 0) {
                    add_issue(IssueCode::FreelistDuplicatePage, leaf, entry_offset,
                              "freelist page is referenced by multiple trunk entries");
                }
                freelist_pages_.insert(leaf);
                ++counted_pages;
            }

            uint32_t next_trunk = 0;
            if (!page_u32(current, 0, next_trunk)) {
                add_issue(IssueCode::FreelistInvalidPage, current, 0,
                          "freelist next-trunk pointer is truncated");
                return;
            }
            if (next_trunk == 0) break;
            current = next_trunk;
        }

        if (counted_pages != free_count_) {
            add_issue(IssueCode::FreelistCountMismatch, free_trunk_, 36,
                      "traversed freelist page count does not match header count",
                      (counted_pages << 32) | free_count_);
        }
    }

    void classify_pages() {
        for (size_t index = 1; index < pages_.size(); ++index) {
            const uint32_t page = static_cast<uint32_t>(index);
            const PageInfo& info = pages_[index];
            if (info.type != 0) {
                if (overflow_pages_.count(page) != 0 || freelist_pages_.count(page) != 0) {
                    add_issue(IssueCode::PageRoleConflict, page, 0,
                              "page has both B-tree and free/overflow roles");
                }
            } else if (overflow_pages_.count(page) == 0 &&
                       freelist_pages_.count(page) == 0) {
                add_issue(IssueCode::UnknownPageType, page, 0,
                          "page is not a recognized B-tree, overflow, or freelist page",
                          info.type);
            }
        }
    }

    void parse_schema_roots() {
        if (!options_.parse_sqlite_schema || pages_.size() < 2) return;
        const PageInfo& schema_page = pages_[1];
        if (schema_page.type != static_cast<uint8_t>(PageKind::LeafTable)) return;

        root_pages_.insert(1);
        for (const CellInfo& cell : schema_page.cells) {
            if (!cell.parsed) continue;
            std::vector<uint8_t> record;
            const uint64_t local_bytes = std::min(cell.local_size, cell.payload_size);
            record.insert(record.end(),
                          data_ + schema_page.base + cell.payload_start,
                          data_ + schema_page.base + cell.payload_start +
                              static_cast<size_t>(local_bytes));

            if (cell.has_overflow) {
                const uint64_t owner_key =
                    (uint64_t(1U) << 32) | uint64_t(cell.offset);
                auto chain_it = chain_by_owner_.find(owner_key);
                if (chain_it != chain_by_owner_.end()) {
                    const OverflowChain& chain = chains_[chain_it->second];
                    const uint64_t capacity = uint64_t(usable_size_) - 4U;
                    for (uint32_t overflow_page : chain.pages) {
                        const uint64_t received = record.size();
                        if (received >= cell.payload_size) break;
                        const uint64_t take =
                            std::min(capacity, cell.payload_size - received);
                        record.insert(record.end(),
                                      data_ + page_base(overflow_page) + 4U,
                                      data_ + page_base(overflow_page) + 4U +
                                          static_cast<size_t>(take));
                    }
                }
            }

            std::vector<RecordValue> values;
            if (!decode_record(record, values) || values.size() < 4 ||
                !values[0].is_text || values[3].integer == 0) {
                add_issue(IssueCode::SchemaRecordInvalid, 1, cell.offset,
                          "sqlite_master record cannot be decoded for root discovery");
                continue;
            }

            const std::string& type = values[0].text;
            const uint32_t root = static_cast<uint32_t>(values[3].integer);
            if (type == "table") {
                if (root_pages_.insert(root).second) {
                    report_.schema_roots.push_back(root);
                    root_family_[root] = PageKind::LeafTable;
                }
            } else if (type == "index") {
                if (root_pages_.insert(root).second) {
                    report_.schema_roots.push_back(root);
                    root_family_[root] = PageKind::LeafIndex;
                }
            }
        }
    }

    void analyze_topology() {
        std::vector<std::vector<uint32_t>> graph(pages_.size());

        for (size_t index = 1; index < pages_.size(); ++index) {
            PageInfo& page = pages_[index];
            for (const ChildEdge& edge : page.children) {
                if (!page_exists(edge.child)) {
                    add_issue(IssueCode::BtreeChildInvalidPage, page.number, edge.offset,
                              "B-tree child page number is outside available image",
                              edge.child);
                    continue;
                }
                child_parents_[edge.child].push_back(page.number);
                graph[page.number].push_back(edge.child);

                const uint8_t parent_type = page.type;
                const uint8_t child_type = pages_[edge.child].type;
                bool type_matches = false;
                if (parent_type == static_cast<uint8_t>(PageKind::InteriorTable)) {
                    type_matches = child_type == static_cast<uint8_t>(PageKind::InteriorTable) ||
                                   child_type == static_cast<uint8_t>(PageKind::LeafTable);
                } else if (parent_type == static_cast<uint8_t>(PageKind::InteriorIndex)) {
                    type_matches = child_type == static_cast<uint8_t>(PageKind::InteriorIndex) ||
                                   child_type == static_cast<uint8_t>(PageKind::LeafIndex);
                }
                if (!type_matches) {
                    add_issue(IssueCode::BtreeChildWrongType, page.number, edge.offset,
                              "child page type does not match parent B-tree family",
                              child_type);
                }
            }

            if (page.header_parsed && page.header_length == 12U) {
                const ChildEdge right_edge{page.right_child,
                                           static_cast<uint32_t>(page.header_offset + 8U),
                                           true};
                if (!page_exists(right_edge.child)) {
                    add_issue(IssueCode::BtreeChildInvalidPage, page.number,
                              right_edge.offset, "right-most child page is invalid",
                              right_edge.child);
                } else {
                    child_parents_[right_edge.child].push_back(page.number);
                    graph[page.number].push_back(right_edge.child);
                    const uint8_t parent_type = page.type;
                    const uint8_t child_type = pages_[right_edge.child].type;
                    bool type_matches = false;
                    if (parent_type == static_cast<uint8_t>(PageKind::InteriorTable)) {
                        type_matches = child_type == static_cast<uint8_t>(PageKind::InteriorTable) ||
                                       child_type == static_cast<uint8_t>(PageKind::LeafTable);
                    } else if (parent_type == static_cast<uint8_t>(PageKind::InteriorIndex)) {
                        type_matches = child_type == static_cast<uint8_t>(PageKind::InteriorIndex) ||
                                       child_type == static_cast<uint8_t>(PageKind::LeafIndex);
                    }
                    if (!type_matches) {
                        add_issue(IssueCode::BtreeChildWrongType, page.number,
                                  right_edge.offset,
                                  "right-most child type does not match B-tree family",
                                  child_type);
                    }
                }
            }
        }

        for (const auto& entry : child_parents_) {
            const uint32_t child = entry.first;
            const std::vector<uint32_t>& parents = entry.second;
            std::unordered_set<uint32_t> distinct_parents(parents.begin(), parents.end());
            if (distinct_parents.size() > 1U) {
                add_issue(IssueCode::AliasChildPage, child, 0,
                          "same B-tree child page is referenced by multiple parents");
            } else if (parents.size() > 1U) {
                add_issue(IssueCode::AliasChildPage, child, 0,
                          "same B-tree child page is referenced repeatedly by one page");
            }
            if (root_pages_.count(child) != 0) {
                add_issue(IssueCode::AliasChildPage, child, 0,
                          "schema root page is also referenced as a child");
            }
        }

        std::vector<uint8_t> color(pages_.size(), 0);
        std::vector<size_t> next_edge(pages_.size(), 0);
        std::vector<uint32_t> stack;
        for (size_t start = 1; start < pages_.size(); ++start) {
            if (pages_[start].type == 0 || color[start] != 0) continue;
            color[start] = 1;
            stack.push_back(static_cast<uint32_t>(start));
            while (!stack.empty()) {
                const uint32_t current = stack.back();
                if (next_edge[current] < graph[current].size()) {
                    const uint32_t child = graph[current][next_edge[current]++];
                    if (child >= pages_.size()) continue;
                    if (color[child] == 0) {
                        color[child] = 1;
                        stack.push_back(child);
                    } else if (color[child] == 1) {
                        add_issue(IssueCode::BtreeChildCycle, child, 0,
                                  "B-tree child pointer graph contains a cycle");
                    }
                } else {
                    color[current] = 2;
                    stack.pop_back();
                }
            }
        }

        for (uint32_t root : report_.schema_roots) {
            if (!page_exists(root)) {
                add_issue(IssueCode::BtreeRootInvalid, root, 0,
                          "schema root page is missing");
                continue;
            }
            const uint8_t type = pages_[root].type;
            const PageKind family = root_family_[root];
            const bool matches =
                family == PageKind::LeafTable
                    ? (type == static_cast<uint8_t>(PageKind::LeafTable) ||
                       type == static_cast<uint8_t>(PageKind::InteriorTable))
                    : (type == static_cast<uint8_t>(PageKind::LeafIndex) ||
                       type == static_cast<uint8_t>(PageKind::InteriorIndex));
            if (!matches) {
                add_issue(IssueCode::BtreeRootInvalid, root, 0,
                          "schema root page type does not match its sqlite_master entry",
                          type);
            }
        }

        if (options_.check_reachability && options_.parse_sqlite_schema) {
            std::vector<uint8_t> reachable(pages_.size(), 0);
            std::vector<uint32_t> queue;
            for (uint32_t root : root_pages_) {
                if (page_exists(root) && root < pages_.size() && !reachable[root]) {
                    reachable[root] = 1;
                    queue.push_back(root);
                }
            }
            for (size_t head = 0; head < queue.size(); ++head) {
                const uint32_t current = queue[head];
                for (uint32_t child : graph[current]) {
                    if (child < pages_.size() && !reachable[child]) {
                        reachable[child] = 1;
                        queue.push_back(child);
                    }
                }
            }
            for (size_t index = 1; index < pages_.size(); ++index) {
                if (pages_[index].type != 0 && !reachable[index]) {
                    add_issue(IssueCode::UnreachableBtreePage,
                              static_cast<uint32_t>(index), 0,
                              "B-tree page is not reachable from page 1 or sqlite_master roots");
                }
            }
        }
    }
};

}  // namespace

Report scan(const uint8_t* data, std::size_t size, const ScanOptions& options) {
    Scanner scanner(data, size, options);
    return scanner.run();
}

Report scan(const std::vector<uint8_t>& data, const ScanOptions& options) {
    return scan(data.data(), data.size(), options);
}

Report scan_file(const std::string& path, const ScanOptions& options) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        Report report;
        report.safe = false;
        Issue issue;
        issue.code = IssueCode::InputTooShort;
        issue.code_name = issue_code_name(issue.code);
        issue.message = "cannot open input file: " + path;
        report.issues.push_back(std::move(issue));
        return report;
    }
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(input)),
                              std::istreambuf_iterator<char>());
    if (input.bad()) {
        Report report;
        report.safe = false;
        Issue issue;
        issue.code = IssueCode::InputTooShort;
        issue.code_name = issue_code_name(issue.code);
        issue.message = "failed while reading input file: " + path;
        report.issues.push_back(std::move(issue));
        return report;
    }
    return scan(data, options);
}

}  // namespace sqlite_guard
