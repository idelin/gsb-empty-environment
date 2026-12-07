#include "sqlite_guard/sqlite_guard.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;
using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                                          \
    do {                                                                                         \
        ++g_checks;                                                                              \
        if (!(condition)) {                                                                      \
            ++g_failures;                                                                        \
            std::cerr << "CHECK failed at " << __FILE__ << ':' << __LINE__ << ": " #condition    \
                      << '\n';                                                                   \
        }                                                                                        \
    } while (0)

struct TestCase {
    const char* name;
    void (*function)();
};

std::vector<TestCase> g_test_cases;

struct TestRegistrar {
    TestRegistrar(const char* name, void (*function)()) {
        g_test_cases.push_back({name, function});
    }
};

#define TEST_CASE(name)                                                                           \
    static void name();                                                                          \
    static TestRegistrar g_registrar_##name(#name, name);                                        \
    static void name()

void dump_report(const sqlite_guard::Report& report) {
    std::cerr << "report safe=" << report.safe << " issues=" << report.issues.size() << '\n';
    for (const sqlite_guard::Issue& issue : report.issues) {
        std::cerr << "  " << issue.code_name << " page=" << issue.page
                  << " offset=" << issue.offset << " detail=" << issue.detail << ' '
                  << issue.message << '\n';
    }
}

void write_u16(Bytes& buffer, std::size_t offset, u16 value) {
    buffer[offset] = static_cast<u8>(value >> 8);
    buffer[offset + 1] = static_cast<u8>(value);
}

void write_u32(Bytes& buffer, std::size_t offset, u32 value) {
    buffer[offset] = static_cast<u8>(value >> 24);
    buffer[offset + 1] = static_cast<u8>(value >> 16);
    buffer[offset + 2] = static_cast<u8>(value >> 8);
    buffer[offset + 3] = static_cast<u8>(value);
}

u16 read_u16(const Bytes& buffer, std::size_t offset) {
    return static_cast<u16>((u16(buffer[offset]) << 8) | buffer[offset + 1]);
}

std::size_t encode_varint_at(Bytes& buffer, std::size_t offset, u64 value) {
    if (value < 0x80U) {
        buffer[offset] = static_cast<u8>(value);
        return 1;
    }
    if (value <= (1ULL << 56) - 1U) {
        u8 groups[8] = {};
        int count = 0;
        u64 current = value;
        while (current != 0) {
            groups[count++] = static_cast<u8>(current & 0x7FU);
            current >>= 7;
        }
        for (int i = 0; i < count; ++i) {
            u8 group = groups[count - 1 - i];
            buffer[offset + static_cast<std::size_t>(i)] =
                static_cast<u8>(i == count - 1 ? group : group | 0x80U);
        }
        return static_cast<std::size_t>(count);
    }

    const u64 high = value >> 8;
    for (int i = 0; i < 8; ++i) {
        const int shift = 7 * (7 - i);
        const u8 group = static_cast<u8>((high >> shift) & 0x7FU);
        buffer[offset + static_cast<std::size_t>(i)] = static_cast<u8>(group | 0x80U);
    }
    buffer[offset + 8] = static_cast<u8>(value & 0xFFU);
    return 9;
}

Bytes varint_bytes(u64 value) {
    Bytes result(9, 0);
    result.resize(encode_varint_at(result, 0, value));
    return result;
}

std::size_t varint_length(u64 value) {
    return varint_bytes(value).size();
}

struct RecordValue {
    enum class Type { Null, Integer, Text, Blob };
    Type type = Type::Null;
    u64 int_value = 0;
    std::string text_value;

    static RecordValue null() { return RecordValue{}; }
    static RecordValue integer(u64 value) {
        RecordValue result;
        result.type = Type::Integer;
        result.int_value = value;
        return result;
    }
    static RecordValue text(std::string value) {
        RecordValue result;
        result.type = Type::Text;
        result.text_value = std::move(value);
        return result;
    }
    static RecordValue blob(std::string value) {
        RecordValue result;
        result.type = Type::Blob;
        result.text_value = std::move(value);
        return result;
    }
};

Bytes encode_record(const std::vector<RecordValue>& values) {
    Bytes serial_bytes;
    std::vector<Bytes> bodies;

    for (const RecordValue& value : values) {
        u64 serial = 0;
        Bytes body;
        if (value.type == RecordValue::Type::Null) {
            serial = 0;
        } else if (value.type == RecordValue::Type::Integer) {
            const u64 number = value.int_value;
            if (number == 0) {
                serial = 8;
            } else if (number == 1) {
                serial = 9;
            } else if (number <= 0x7FU) {
                serial = 1;
                body.push_back(static_cast<u8>(number));
            } else if (number <= 0xFFFFU) {
                serial = 2;
                body.resize(2);
                write_u16(body, 0, static_cast<u16>(number));
            } else if (number <= 0xFFFFFFU) {
                serial = 3;
                body.resize(3);
                body[0] = static_cast<u8>(number >> 16);
                body[1] = static_cast<u8>(number >> 8);
                body[2] = static_cast<u8>(number);
            } else if (number <= 0xFFFFFFFFU) {
                serial = 4;
                body.resize(4);
                write_u32(body, 0, static_cast<u32>(number));
            } else if (number <= 0xFFFFFFFFFFULL) {
                serial = 5;
                body.resize(6);
                for (int i = 0; i < 6; ++i) {
                    body[i] = static_cast<u8>(number >> (40 - 8 * i));
                }
            } else {
                serial = 6;
                body.resize(8);
                for (int i = 0; i < 8; ++i) {
                    body[i] = static_cast<u8>(number >> (56 - 8 * i));
                }
            }
        } else if (value.type == RecordValue::Type::Text) {
            serial = 13U + 2ULL * value.text_value.size();
            body.assign(value.text_value.begin(), value.text_value.end());
        } else {
            serial = 12U + 2ULL * value.text_value.size();
            body.assign(value.text_value.begin(), value.text_value.end());
        }

        Bytes encoded_serial = varint_bytes(serial);
        serial_bytes.insert(serial_bytes.end(), encoded_serial.begin(), encoded_serial.end());
        bodies.push_back(std::move(body));
    }

    std::size_t header_length_varint_size = varint_length(1U + serial_bytes.size());
    u64 header_length = static_cast<u64>(header_length_varint_size) + serial_bytes.size();
    while (varint_length(header_length) != header_length_varint_size) {
        header_length_varint_size = varint_length(header_length);
        header_length = static_cast<u64>(header_length_varint_size) + serial_bytes.size();
    }

    Bytes record;
    Bytes length_bytes = varint_bytes(header_length);
    record.insert(record.end(), length_bytes.begin(), length_bytes.end());
    record.insert(record.end(), serial_bytes.begin(), serial_bytes.end());
    for (const Bytes& body : bodies) {
        record.insert(record.end(), body.begin(), body.end());
    }
    return record;
}

Bytes table_leaf_cell(const Bytes& record, u64 rowid) {
    Bytes cell;
    Bytes length = varint_bytes(record.size());
    Bytes row = varint_bytes(rowid);
    cell.insert(cell.end(), length.begin(), length.end());
    cell.insert(cell.end(), row.begin(), row.end());
    cell.insert(cell.end(), record.begin(), record.end());
    return cell;
}

Bytes index_leaf_cell(const Bytes& record) {
    Bytes cell;
    Bytes length = varint_bytes(record.size());
    cell.insert(cell.end(), length.begin(), length.end());
    cell.insert(cell.end(), record.begin(), record.end());
    return cell;
}

struct DbBuilder {
    Bytes data;
    u32 page_size;
    u8 reserved;
    u32 page_count;

    DbBuilder(u32 pageSize = 4096, u8 reservedBytes = 0, u32 pages = 2)
        : data(static_cast<std::size_t>(pages) * pageSize, 0),
          page_size(pageSize), reserved(reservedBytes), page_count(pages) {
        write_file_header();
    }

    u64 usable_size() const { return static_cast<u64>(page_size) - reserved; }
    size_t page_base(u32 page) const { return static_cast<size_t>(page - 1U) * page_size; }
    size_t btree_header_offset(u32 page) const { return page == 1 ? 100U : 0U; }

    void write_file_header() {
        std::memcpy(data.data(), sqlite_guard::kSqliteMagic,
                    sizeof(sqlite_guard::kSqliteMagic));
        write_u16(data, 16, page_size == 65536 ? 1U : static_cast<u16>(page_size));
        data[18] = 1;
        data[19] = 1;
        data[20] = reserved;
        data[21] = 64;
        data[22] = 32;
        data[23] = 32;
        write_u32(data, 24, 1);
        write_u32(data, 28, page_count);
        write_u32(data, 32, 0);
        write_u32(data, 36, 0);
        write_u32(data, 40, 1);
        write_u32(data, 44, 4);
        write_u32(data, 56, 1);
        write_u32(data, 92, 1);
        write_u32(data, 96, 3054000);
    }

    void resize_pages(u32 pages) {
        page_count = pages;
        data.resize(static_cast<size_t>(pages) * page_size, 0);
        write_u32(data, 28, pages);
    }

    void set_freelist(u32 trunk, u32 count) {
        write_u32(data, 32, trunk);
        write_u32(data, 36, count);
    }

    static u16 header_length_for(u8 type) {
        return (type == 0x02 || type == 0x05) ? 12U : 8U;
    }

    void write_btree_header(u32 page, u8 type, u16 first_freeblock, u16 cell_count,
                            u16 content_start_raw, u8 fragmented = 0,
                            u32 right_child = 0) {
        const size_t header = page_base(page) + btree_header_offset(page);
        data[header] = type;
        write_u16(data, header + 1, first_freeblock);
        write_u16(data, header + 3, cell_count);
        write_u16(data, header + 5, content_start_raw);
        data[header + 7] = fragmented;
        if (header_length_for(type) == 12U) {
            write_u32(data, header + 8, right_child);
        }
    }

    void write_cell_pointer(u32 page, u32 index, u16 offset) {
        const size_t header = page_base(page) + btree_header_offset(page);
        const u8 type = data[header];
        const size_t position = header + header_length_for(type) + 2U * index;
        write_u16(data, position, offset);
    }

    u16 place_cell_at_end(u32 page, const Bytes& cell, u64& high_water) {
        high_water -= cell.size();
        const u16 offset = static_cast<u16>(high_water);
        std::copy(cell.begin(), cell.end(), data.begin() + page_base(page) + offset);
        return offset;
    }

    void write_page_bytes(u32 page, u16 offset, const Bytes& bytes) {
        std::copy(bytes.begin(), bytes.end(),
                  data.begin() + page_base(page) + offset);
    }

    void write_page_u32(u32 page, u16 offset, u32 value) {
        write_u32(data, page_base(page) + offset, value);
    }

    void write_page_u16(u32 page, u16 offset, u16 value) {
        write_u16(data, page_base(page) + offset, value);
    }
};

sqlite_guard::ScanOptions no_schema_options() {
    sqlite_guard::ScanOptions options;
    options.parse_sqlite_schema = false;
    options.check_reachability = false;
    return options;
}

DbBuilder make_legal_database(u8 reserved = 0) {
    DbBuilder db(4096, reserved, 3);

    const Bytes table_schema = encode_record({
        RecordValue::text("table"), RecordValue::text("t"), RecordValue::text("t"),
        RecordValue::integer(2),
        RecordValue::text("CREATE TABLE t(id INTEGER PRIMARY KEY, name TEXT)")});
    const Bytes index_schema = encode_record({
        RecordValue::text("index"), RecordValue::text("idx_name"), RecordValue::text("t"),
        RecordValue::integer(3),
        RecordValue::text("CREATE INDEX idx_name ON t(name)")});
    const Bytes schema_table_cell = table_leaf_cell(table_schema, 1);
    const Bytes schema_index_cell = table_leaf_cell(index_schema, 2);

    u64 high = db.usable_size();
    const u16 schema_table_offset = db.place_cell_at_end(1, schema_table_cell, high);
    const u16 schema_index_offset = db.place_cell_at_end(1, schema_index_cell, high);
    db.write_btree_header(1, 0x0D, 0, 2, static_cast<u16>(high));
    db.write_cell_pointer(1, 0, schema_table_offset);
    db.write_cell_pointer(1, 1, schema_index_offset);

    const Bytes table_record = encode_record({RecordValue::null(), RecordValue::text("ok")});
    const Bytes table_cell = table_leaf_cell(table_record, 1);
    high = db.usable_size();
    const u16 table_offset = db.place_cell_at_end(2, table_cell, high);
    db.write_btree_header(2, 0x0D, 0, 1, table_offset);
    db.write_cell_pointer(2, 0, table_offset);

    const Bytes index_record =
        encode_record({RecordValue::text("alpha"), RecordValue::integer(1)});
    const Bytes index_cell = index_leaf_cell(index_record);
    high = db.usable_size();
    const u16 index_offset = db.place_cell_at_end(3, index_cell, high);
    db.write_btree_header(3, 0x0A, 0, 1, index_offset);
    db.write_cell_pointer(3, 0, index_offset);

    return db;
}

TEST_CASE(varint_supports_one_to_nine_bytes) {
    const u64 values[] = {0, 1, 127, 128, 16383, 16384, 20005, 40012,
                           (1ULL << 56) - 1, UINT64_MAX};
    for (u64 value : values) {
        Bytes encoded(16, 0);
        const std::size_t length = encode_varint_at(encoded, 0, value);
        u64 decoded = 0;
        std::size_t consumed = 0;
        CHECK(sqlite_guard::read_varint(encoded.data(), length, decoded, consumed));
        CHECK(consumed == length);
        CHECK(decoded == value);
    }

    const Bytes truncated{0x81, 0x9C};
    u64 value = 0;
    std::size_t consumed = 0;
    CHECK(!sqlite_guard::read_varint(truncated.data(), truncated.size(), value, consumed));

    const Bytes nine_bytes(9, 0xFF);
    CHECK(sqlite_guard::read_varint(nine_bytes.data(), nine_bytes.size(), value, consumed));
    CHECK(consumed == 9);
    CHECK(value == UINT64_MAX);
}

TEST_CASE(legal_minimal_table_and_index_is_accepted) {
    DbBuilder db = make_legal_database();
    const sqlite_guard::Report report = sqlite_guard::scan(db.data);
    if (!report.safe) dump_report(report);
    CHECK(report.safe);
    CHECK(report.header.page_size == 4096);
    CHECK(report.header.usable_size == 4096);
    CHECK(report.schema_roots.size() == 2);
    CHECK(report.has_code(sqlite_guard::IssueCode::None) == false);
}

TEST_CASE(legal_database_with_reserved_bytes_is_accepted) {
    DbBuilder db = make_legal_database(12);
    const sqlite_guard::Report report = sqlite_guard::scan(db.data);
    if (!report.safe) dump_report(report);
    CHECK(report.safe);
    CHECK(report.header.reserved_bytes == 12);
    CHECK(report.header.usable_size == 4084);
}

TEST_CASE(page_size_encoding_one_means_65536_and_zero_content_boundary) {
    DbBuilder db(65536, 0, 2);
    const Bytes schema_record = encode_record({
        RecordValue::text("table"), RecordValue::text("big"), RecordValue::text("big"),
        RecordValue::integer(2), RecordValue::text("CREATE TABLE big(x)")});
    const Bytes schema_cell = table_leaf_cell(schema_record, 1);
    u64 high = db.usable_size();
    const u16 schema_offset = db.place_cell_at_end(1, schema_cell, high);
    db.write_btree_header(1, 0x0D, 0, 1, schema_offset);
    db.write_cell_pointer(1, 0, schema_offset);
    db.write_btree_header(2, 0x0D, 0, 0, 0);

    const sqlite_guard::Report report = sqlite_guard::scan(db.data);
    if (!report.safe) dump_report(report);
    CHECK(report.safe);
    CHECK(report.header.page_size == 65536);
    CHECK(report.header.usable_size == 65536);
}

TEST_CASE(header_truncation_magic_and_page_size_are_detected) {
    Bytes short_file(99, 0);
    sqlite_guard::Report short_report = sqlite_guard::scan(short_file);
    CHECK(!short_report.safe);
    CHECK(short_report.has_code(sqlite_guard::IssueCode::HeaderTruncated));

    DbBuilder magic_db = make_legal_database();
    magic_db.data[0] = 'X';
    sqlite_guard::Report magic_report = sqlite_guard::scan(magic_db.data);
    CHECK(!magic_report.safe);
    CHECK(magic_report.has_code(sqlite_guard::IssueCode::BadMagic));

    DbBuilder zero_size_db = make_legal_database();
    write_u16(zero_size_db.data, 16, 0);
    sqlite_guard::Report zero_report = sqlite_guard::scan(zero_size_db.data);
    CHECK(zero_report.has_code(sqlite_guard::IssueCode::UnsupportedPageSize));

    DbBuilder small_size_db = make_legal_database();
    write_u16(small_size_db.data, 16, 256);
    sqlite_guard::Report small_report = sqlite_guard::scan(small_size_db.data);
    CHECK(small_report.has_code(sqlite_guard::IssueCode::UnsupportedPageSize));
}

TEST_CASE(zero_cell_content_area_is_out_of_bounds_for_small_page) {
    DbBuilder db = make_legal_database();
    write_u16(db.data, db.page_base(2) + 5, 0);
    const sqlite_guard::Report report = sqlite_guard::scan(db.data);
    CHECK(report.has_code(sqlite_guard::IssueCode::CellContentAreaOutOfBounds));
}

TEST_CASE(cell_pointer_into_header_is_rejected) {
    DbBuilder db = make_legal_database();
    db.write_cell_pointer(2, 0, 8);
    const sqlite_guard::Report report = sqlite_guard::scan(db.data);
    CHECK(report.has_code(sqlite_guard::IssueCode::CellPointerOutOfRange));
}

TEST_CASE(duplicate_cell_pointer_creates_overlap) {
    DbBuilder db = make_legal_database();
    db.write_btree_header(2, 0x0D, 0, 2, read_u16(db.data, db.page_base(2) + 5));
    db.write_cell_pointer(2, 0, read_u16(db.data, db.page_base(2) + 8));
    db.write_cell_pointer(2, 1, read_u16(db.data, db.page_base(2) + 8));
    const sqlite_guard::Report report = sqlite_guard::scan(db.data);
    CHECK(report.has_code(sqlite_guard::IssueCode::DuplicateCellPointer));
    CHECK(report.has_code(sqlite_guard::IssueCode::CellRegionOverlap));
}

TEST_CASE(declared_payload_past_usable_end_is_rejected) {
    DbBuilder db = make_legal_database();
    const u16 cell_offset = read_u16(db.data, db.page_base(2) + 8);
    db.data[db.page_base(2) + cell_offset] = 0x10;
    const sqlite_guard::Report report = sqlite_guard::scan(db.data);
    CHECK(report.has_code(sqlite_guard::IssueCode::CellTruncated) ||
          report.has_code(sqlite_guard::IssueCode::PayloadLengthInvalid));
}

TEST_CASE(freeblock_cycle_and_overlap_are_detected) {
    DbBuilder cycle_db = make_legal_database();
    cycle_db.write_btree_header(2, 0x0D, 100, 1,
                                 read_u16(cycle_db.data, cycle_db.page_base(2) + 5));
    cycle_db.write_page_u16(2, 100, 100);
    cycle_db.write_page_u16(2, 102, 16);
    sqlite_guard::Report cycle_report = sqlite_guard::scan(cycle_db.data);
    CHECK(cycle_report.has_code(sqlite_guard::IssueCode::FreeblockCycle));

    DbBuilder overlap_db = make_legal_database();
    const u16 cell_offset = read_u16(overlap_db.data, overlap_db.page_base(2) + 8);
    overlap_db.write_btree_header(2, 0x0D, cell_offset, 1, cell_offset);
    overlap_db.write_page_u16(2, cell_offset, 0);
    overlap_db.write_page_u16(2, static_cast<u16>(cell_offset + 2), 7);
    sqlite_guard::Report overlap_report = sqlite_guard::scan(overlap_db.data);
    CHECK(overlap_report.has_code(sqlite_guard::IssueCode::CellRegionOverlap));

    DbBuilder bounds_db = make_legal_database();
    bounds_db.write_btree_header(2, 0x0D, 4090, 1,
                                 read_u16(bounds_db.data, bounds_db.page_base(2) + 5));
    bounds_db.write_page_u16(2, 4090, 0);
    bounds_db.write_page_u16(2, 4092, 100);
    sqlite_guard::Report bounds_report = sqlite_guard::scan(bounds_db.data);
    CHECK(bounds_report.has_code(sqlite_guard::IssueCode::FreeblockOutOfRange));
}

TEST_CASE(table_and_index_child_cycles_are_detected) {
    DbBuilder table_cycle(512, 0, 3);
    table_cycle.write_btree_header(1, 0x0D, 0, 0, 512);
    table_cycle.write_btree_header(2, 0x05, 0, 1, 64);
    table_cycle.write_cell_pointer(2, 0, 64);
    table_cycle.write_page_u32(2, 64, 3);
    table_cycle.data[table_cycle.page_base(2) + 68] = 1;
    table_cycle.write_btree_header(3, 0x05, 0, 1, 64);
    table_cycle.write_cell_pointer(3, 0, 64);
    table_cycle.write_page_u32(3, 64, 2);
    table_cycle.data[table_cycle.page_base(3) + 68] = 1;
    sqlite_guard::Report table_report =
        sqlite_guard::scan(table_cycle.data, no_schema_options());
    CHECK(table_report.has_code(sqlite_guard::IssueCode::BtreeChildCycle));

    DbBuilder self_cycle(512, 0, 2);
    self_cycle.write_btree_header(1, 0x0D, 0, 0, 512);
    self_cycle.write_btree_header(2, 0x05, 0, 1, 64);
    self_cycle.write_cell_pointer(2, 0, 64);
    self_cycle.write_page_u32(2, 64, 2);
    self_cycle.data[self_cycle.page_base(2) + 68] = 1;
    sqlite_guard::Report self_report =
        sqlite_guard::scan(self_cycle.data, no_schema_options());
    CHECK(self_report.has_code(sqlite_guard::IssueCode::BtreeChildCycle));

    DbBuilder index_cycle(512, 0, 3);
    index_cycle.write_btree_header(1, 0x0D, 0, 0, 512);
    index_cycle.write_btree_header(2, 0x02, 0, 1, 64);
    index_cycle.write_cell_pointer(2, 0, 64);
    index_cycle.write_page_u32(2, 64, 3);
    index_cycle.data[index_cycle.page_base(2) + 68] = 1;
    index_cycle.data[index_cycle.page_base(2) + 69] = 0;
    index_cycle.write_btree_header(3, 0x02, 0, 1, 64);
    index_cycle.write_cell_pointer(3, 0, 64);
    index_cycle.write_page_u32(3, 64, 2);
    index_cycle.data[index_cycle.page_base(3) + 68] = 1;
    index_cycle.data[index_cycle.page_base(3) + 69] = 0;
    sqlite_guard::Report index_report =
        sqlite_guard::scan(index_cycle.data, no_schema_options());
    CHECK(index_report.has_code(sqlite_guard::IssueCode::BtreeChildCycle));
}

TEST_CASE(shared_child_page_alias_is_detected) {
    DbBuilder db(512, 0, 4);
    db.write_btree_header(1, 0x0D, 0, 0, 512);
    for (u32 parent = 2; parent <= 3; ++parent) {
        db.write_btree_header(parent, 0x05, 0, 1, 64);
        db.write_cell_pointer(parent, 0, 64);
        db.write_page_u32(parent, 64, 4);
        db.data[db.page_base(parent) + 68] = 1;
    }
    db.write_btree_header(4, 0x0D, 0, 0, 512);
    const sqlite_guard::Report report =
        sqlite_guard::scan(db.data, no_schema_options());
    CHECK(report.has_code(sqlite_guard::IssueCode::AliasChildPage));
}

TEST_CASE(freelist_trunk_cycle_count_and_legal_chain) {
    DbBuilder cycle_db(512, 0, 3);
    cycle_db.write_btree_header(1, 0x0D, 0, 0, 512);
    cycle_db.set_freelist(2, 2);
    cycle_db.write_page_u32(2, 0, 2);
    cycle_db.write_page_u32(2, 4, 0);
    sqlite_guard::Report cycle_report =
        sqlite_guard::scan(cycle_db.data, no_schema_options());
    CHECK(cycle_report.has_code(sqlite_guard::IssueCode::FreelistTrunkCycle));
    CHECK(cycle_report.has_code(sqlite_guard::IssueCode::FreelistCountMismatch));

    DbBuilder legal_db(512, 0, 4);
    legal_db.write_btree_header(1, 0x0D, 0, 0, 512);
    legal_db.set_freelist(2, 3);
    legal_db.write_page_u32(2, 0, 3);
    legal_db.write_page_u32(2, 4, 1);
    legal_db.write_page_u32(2, 8, 4);
    legal_db.write_page_u32(3, 0, 0);
    legal_db.write_page_u32(3, 4, 0);
    sqlite_guard::Report legal_report =
        sqlite_guard::scan(legal_db.data, no_schema_options());
    if (!legal_report.safe) dump_report(legal_report);
    CHECK(legal_report.safe);
    CHECK(legal_report.freelist_page_count == 3);
}

struct OverflowFixture {
    DbBuilder db;
    u32 cell_page;
    u16 cell_offset;
    u64 payload_size;
    u64 local_size;
    u64 remaining;
    u32 first_overflow;
    u32 chain_pages;

    OverflowFixture(bool index_page, u32 chainCount)
        : db(512, 0, 2 + chainCount),
          cell_page(2),
          cell_offset(0),
          payload_size(2000),
          local_size(0),
          remaining(0),
          first_overflow(3),
          chain_pages(chainCount) {
        const u32 type = index_page ? 0x0A : 0x0D;
        const sqlite_guard::PageKind kind =
            index_page ? sqlite_guard::PageKind::LeafIndex
                      : sqlite_guard::PageKind::LeafTable;
        const sqlite_guard::PayloadSplit split =
            sqlite_guard::payload_split(kind, db.usable_size(), payload_size);
        local_size = split.local_bytes;
        remaining = payload_size - local_size;

        db.write_btree_header(1, 0x0D, 0, 0, 512);

        Bytes cell;
        Bytes length = varint_bytes(payload_size);
        cell.insert(cell.end(), length.begin(), length.end());
        if (!index_page) {
            Bytes rowid = varint_bytes(1);
            cell.insert(cell.end(), rowid.begin(), rowid.end());
        }
        cell.insert(cell.end(), static_cast<size_t>(local_size), 0);
        Bytes pointer(4, 0);
        write_u32(pointer, 0, first_overflow);
        cell.insert(cell.end(), pointer.begin(), pointer.end());

        const u64 cell_span = cell.size();
        cell_offset = static_cast<u16>(db.usable_size() - cell_span);
        db.write_btree_header(cell_page, static_cast<u8>(type), 0, 1, cell_offset);
        db.write_cell_pointer(cell_page, 0, cell_offset);
        db.write_page_bytes(cell_page, cell_offset, cell);

        for (u32 i = 0; i < chainCount; ++i) {
            const u32 page = first_overflow + i;
            const u32 next = i + 1 < chainCount ? page + 1 : 0;
            db.write_page_u32(page, 0, next);
        }
    }
};

TEST_CASE(canonical_table_overflow_chain_matches_formula) {
    OverflowFixture fixture(false, 3);
    const sqlite_guard::Report report =
        sqlite_guard::scan(fixture.db.data, no_schema_options());
    if (!report.safe) dump_report(report);
    CHECK(report.safe);
    CHECK(fixture.local_size == 476);
    CHECK(fixture.remaining == 1524);
    CHECK(report.has_code(sqlite_guard::IssueCode::OverflowChainLengthMismatch) == false);
}

TEST_CASE(canonical_index_overflow_chain_uses_index_formula) {
    OverflowFixture fixture(true, 4);
    const sqlite_guard::Report report =
        sqlite_guard::scan(fixture.db.data, no_schema_options());
    if (!report.safe) dump_report(report);
    CHECK(report.safe);
    CHECK(fixture.local_size == 39);
    CHECK(fixture.remaining == 1961);
}

TEST_CASE(overflow_chain_length_mismatch_and_cycle_are_detected) {
    OverflowFixture mismatch(false, 2);
    sqlite_guard::Report mismatch_report =
        sqlite_guard::scan(mismatch.db.data, no_schema_options());
    CHECK(mismatch_report.has_code(
        sqlite_guard::IssueCode::OverflowChainLengthMismatch));

    OverflowFixture cycle(false, 2);
    cycle.db.write_page_u32(3, 0, 4);
    cycle.db.write_page_u32(4, 0, 3);
    sqlite_guard::Report cycle_report =
        sqlite_guard::scan(cycle.db.data, no_schema_options());
    CHECK(cycle_report.has_code(sqlite_guard::IssueCode::OverflowChainCycle));
}

TEST_CASE(shared_overflow_first_page_alias_is_detected) {
    OverflowFixture first(false, 2);
    DbBuilder& db = first.db;
    db.resize_pages(5);
    const u32 second_cell_page = 5;
    const u16 offset = first.cell_offset;

    Bytes cell;
    Bytes length = varint_bytes(first.payload_size);
    Bytes rowid = varint_bytes(1);
    cell.insert(cell.end(), length.begin(), length.end());
    cell.insert(cell.end(), rowid.begin(), rowid.end());
    cell.insert(cell.end(), static_cast<size_t>(first.local_size), 0);
    Bytes pointer(4, 0);
    write_u32(pointer, 0, first.first_overflow);
    cell.insert(cell.end(), pointer.begin(), pointer.end());

    db.write_btree_header(second_cell_page, 0x0D, 0, 1, offset);
    db.write_cell_pointer(second_cell_page, 0, offset);
    db.write_page_bytes(second_cell_page, offset, cell);

    const sqlite_guard::Report report =
        sqlite_guard::scan(db.data, no_schema_options());
    CHECK(report.has_code(sqlite_guard::IssueCode::AliasOverflowPage));
}

TEST_CASE(nine_byte_payload_length_does_not_crash) {
    DbBuilder db(512, 0, 2);
    db.write_btree_header(1, 0x0D, 0, 0, 512);
    const u16 offset = 64;
    db.write_btree_header(2, 0x0D, 0, 1, offset);
    db.write_cell_pointer(2, 0, offset);
    Bytes huge = varint_bytes(UINT64_MAX);
    CHECK(huge.size() == 9);
    db.write_page_bytes(2, offset, huge);
    const sqlite_guard::Report report =
        sqlite_guard::scan(db.data, no_schema_options());
    CHECK(!report.issues.empty());
}

TEST_CASE(unknown_page_type_is_detected) {
    DbBuilder db(512, 0, 2);
    db.write_btree_header(1, 0x0D, 0, 0, 512);
    const sqlite_guard::Report report = sqlite_guard::scan(db.data);
    CHECK(report.has_code(sqlite_guard::IssueCode::UnknownPageType));
}

TEST_CASE(overflowed_schema_record_still_discovers_root) {
    std::string sql = "CREATE TABLE large(x TEXT) -- ";
    sql.append(3000U - sql.size(), 'A');
    const Bytes schema_record = encode_record({
        RecordValue::text("table"), RecordValue::text("large"),
        RecordValue::text("large"), RecordValue::integer(2),
        RecordValue::text(sql)});

    const sqlite_guard::PayloadSplit split =
        sqlite_guard::payload_split(sqlite_guard::PageKind::LeafTable, 512,
                                   schema_record.size());
    const u64 remaining = schema_record.size() - split.local_bytes;
    const u64 overflow_capacity = 512U - 4U;
    const u32 chain_count = static_cast<u32>(
        remaining / overflow_capacity + (remaining % overflow_capacity != 0 ? 1U : 0U));

    DbBuilder db(512, 0, 2 + chain_count);
    const Bytes payload_length = varint_bytes(schema_record.size());
    const Bytes rowid = varint_bytes(1);
    Bytes cell;
    cell.insert(cell.end(), payload_length.begin(), payload_length.end());
    cell.insert(cell.end(), rowid.begin(), rowid.end());
    cell.insert(cell.end(), schema_record.begin(),
                schema_record.begin() + static_cast<std::ptrdiff_t>(split.local_bytes));
    Bytes overflow_pointer(4, 0);
    write_u32(overflow_pointer, 0, 3);
    cell.insert(cell.end(), overflow_pointer.begin(), overflow_pointer.end());

    const u16 cell_offset = static_cast<u16>(db.usable_size() - cell.size());
    db.write_btree_header(1, 0x0D, 0, 1, cell_offset);
    db.write_cell_pointer(1, 0, cell_offset);
    db.write_page_bytes(1, cell_offset, cell);
    db.write_btree_header(2, 0x0D, 0, 0, 512);

    for (u32 i = 0; i < chain_count; ++i) {
        const u32 page = 3 + i;
        db.write_page_u32(page, 0, i + 1 < chain_count ? page + 1U : 0U);
    }

    const sqlite_guard::Report report = sqlite_guard::scan(db.data);
    if (!report.safe) dump_report(report);
    CHECK(report.safe);
    CHECK(report.schema_roots.size() == 1);
    CHECK(report.schema_roots[0] == 2);
}

TEST_CASE(cell_varint_truncated_at_usable_boundary_is_detected) {
    DbBuilder db(512, 0, 2);
    db.write_btree_header(1, 0x0D, 0, 0, 512);
    const u16 offset = 510;
    db.write_btree_header(2, 0x0D, 0, 1, offset);
    db.write_cell_pointer(2, 0, offset);
    db.data[db.page_base(2) + offset] = 0x81;
    db.data[db.page_base(2) + offset + 1] = 0x80;
    const sqlite_guard::Report report =
        sqlite_guard::scan(db.data, no_schema_options());
    CHECK(report.has_code(sqlite_guard::IssueCode::VarintTruncated));
}

TEST_CASE(file_shorter_than_declared_page_count_is_detected) {
    DbBuilder db = make_legal_database();
    db.data.resize(8192 + 128);
    const sqlite_guard::Report report = sqlite_guard::scan(db.data);
    CHECK(report.has_code(sqlite_guard::IssueCode::FileTruncated));
}

TEST_CASE(legal_non_overlapping_freeblock_chain_is_accepted) {
    DbBuilder db(512, 0, 2);
    db.write_btree_header(1, 0x0D, 0, 0, 512);

    const u16 cell_offset = 505;
    const Bytes cell{0x05, 0x01, 0x03, 0x00, 0x11, 0x6F, 0x6B};
    db.write_btree_header(2, 0x0D, 100, 1, cell_offset);
    db.write_cell_pointer(2, 0, cell_offset);
    db.write_page_bytes(2, cell_offset, cell);

    db.write_page_u16(2, 100, 160);
    db.write_page_u16(2, 102, 40);
    db.write_page_u16(2, 160, 0);
    db.write_page_u16(2, 162, 64);

    const sqlite_guard::Report report =
        sqlite_guard::scan(db.data, no_schema_options());
    if (!report.safe) dump_report(report);
    CHECK(report.safe);
}

}  // namespace

int main() {
    for (const TestCase& test : g_test_cases) {
        std::cout << "[ RUN      ] " << test.name << '\n';
        test.function();
        std::cout << "[       OK ] " << test.name << '\n';
    }
    std::cout << g_checks << " assertions, " << g_failures << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
