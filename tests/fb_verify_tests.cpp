#include "fb_verify/fb_verify.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <vector>

namespace {

struct TableHandle {
    std::size_t vtable = 0;
    std::size_t table = 0;
    std::vector<std::size_t> field_positions{};
};

class TestBuffer {
public:
    explicit TestBuffer(std::string_view file_identifier = {}) {
        bytes.resize(8, 0);
        if (!file_identifier.empty()) {
            for (std::size_t index = 0; index < 4; ++index) {
                bytes[4 + index] = static_cast<std::uint8_t>(file_identifier[index]);
            }
        }
    }

    std::size_t allocate(std::size_t count, std::size_t alignment) {
        std::size_t position = bytes.size();
        position = (position + alignment - 1) & ~(alignment - 1);
        bytes.resize(position + count, 0);
        return position;
    }

    void put_u8(std::size_t position, std::uint8_t value) {
        bytes.at(position) = value;
    }

    void put_u16(std::size_t position, std::uint16_t value) {
        bytes.at(position) = static_cast<std::uint8_t>(value & 0xffU);
        bytes.at(position + 1) = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
    }

    void put_u32(std::size_t position, std::uint32_t value) {
        bytes.at(position) = static_cast<std::uint8_t>(value & 0xffU);
        bytes.at(position + 1) = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
        bytes.at(position + 2) = static_cast<std::uint8_t>((value >> 16U) & 0xffU);
        bytes.at(position + 3) = static_cast<std::uint8_t>((value >> 24U) & 0xffU);
    }

    void put_i32(std::size_t position, std::int32_t value) {
        put_u32(position, static_cast<std::uint32_t>(value));
    }

    void patch_reference(std::size_t field_position, std::size_t target) {
        const std::size_t delta = target - field_position;
        put_u32(field_position, static_cast<std::uint32_t>(delta));
    }

    TableHandle append_table(const std::vector<std::uint16_t>& field_offsets,
                             std::uint16_t inline_size) {
        const std::size_t vtable_size = 4 + field_offsets.size() * 2;
        const std::size_t vtable = allocate(vtable_size, 2);
        put_u16(vtable, static_cast<std::uint16_t>(vtable_size));
        put_u16(vtable + 2, inline_size);
        for (std::size_t slot = 0; slot < field_offsets.size(); ++slot) {
            put_u16(vtable + 4 + slot * 2, field_offsets[slot]);
        }

        const std::size_t table = allocate(inline_size, 8);
        put_i32(table, static_cast<std::int32_t>(table - vtable));

        TableHandle handle;
        handle.vtable = vtable;
        handle.table = table;
        for (std::uint16_t offset : field_offsets) {
            handle.field_positions.push_back(offset == 0 ? 0 : table + offset);
        }
        return handle;
    }

    std::size_t append_string(std::string_view value) {
        const std::size_t position = allocate(value.size() + 5, 4);
        put_u32(position, static_cast<std::uint32_t>(value.size()));
        for (std::size_t index = 0; index < value.size(); ++index) {
            bytes.at(position + 4 + index) = static_cast<std::uint8_t>(value[index]);
        }
        bytes.at(position + 4 + value.size()) = 0;
        return position;
    }

    std::size_t append_u32_vector(std::uint32_t count,
                                  const std::vector<std::uint32_t>& values) {
        const std::size_t position = allocate(4 + count * 4, 4);
        put_u32(position, count);
        for (std::size_t index = 0; index < values.size(); ++index) {
            put_u32(position + 4 + index * 4, values[index]);
        }
        return position;
    }

    const std::uint8_t* data() const { return bytes.data(); }
    std::size_t size() const { return bytes.size(); }

    std::vector<std::uint8_t> bytes;
};

fb_verify::FbField field(std::string_view name, std::uint16_t slot,
                         fb_verify::FbType type) {
    fb_verify::FbField result;
    result.name = name;
    result.slot = slot;
    result.type = type;
    return result;
}

fb_verify::FbVerificationResult verify(const TestBuffer& buffer,
                                       const fb_verify::FbSchema& schema,
                                       const fb_verify::FbVerifyPolicy& policy = {}) {
    return fb_verify::verify_flatbuffer(buffer.data(), buffer.size(), schema, policy);
}

int failures = 0;

#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__,      \
                         __LINE__, #condition);                                 \
            ++failures;                                                         \
            return false;                                                       \
        }                                                                       \
    } while (false)

void expect_code(const fb_verify::FbVerificationResult& result,
                 fb_verify::FbErrorCode code, const char* test_name) {
    if (result.findings.empty()) {
        std::fprintf(stderr, "%s: expected %s, but verification succeeded\n", test_name,
                     fb_verify::fb_error_code_name(code));
        ++failures;
        return;
    }
    if (result.findings.front().code != code) {
        std::fprintf(stderr, "%s: expected %s, got %s (%s)\n", test_name,
                     fb_verify::fb_error_code_name(code),
                     fb_verify::fb_error_code_name(result.findings.front().code),
                     result.findings.front().message.c_str());
        ++failures;
    }
}

bool test_valid_nested_buffer() {
    TestBuffer buffer("FBT1");

    fb_verify::FbSchema schema;
    schema.name = "Gateway";
    schema.has_file_identifier = true;
    schema.file_identifier = {{'F', 'B', 'T', '1'}};
    schema.root_table = 0;
    schema.tables.resize(2);
    schema.structs.push_back({"Pair", 16, 8});

    fb_verify::FbTable& root = schema.tables[0];
    root.name = "Envelope";
    root.fields.push_back(field("id", 0, fb_verify::make_scalar(
                                             fb_verify::FbScalarType::Int32)));
    root.fields.push_back(field("name", 1, fb_verify::make_string()));
    root.fields.push_back(field("next", 2, fb_verify::make_table(1)));
    root.fields.push_back(field("scores", 3, fb_verify::make_vector_of_scalar(
                                                 fb_verify::FbScalarType::UInt32)));
    root.fields.push_back(field("pair", 4, fb_verify::make_struct(0)));

    fb_verify::FbTable& child = schema.tables[1];
    child.name = "Child";
    child.fields.push_back(field("id", 0, fb_verify::make_scalar(
                                             fb_verify::FbScalarType::Int32)));
    child.fields.push_back(field("label", 1, fb_verify::make_string()));

    const TableHandle root_table = buffer.append_table({4, 8, 12, 16, 24}, 40);
    buffer.put_u32(0, static_cast<std::uint32_t>(root_table.table));

    const TableHandle child_table = buffer.append_table({4, 8}, 12);
    const std::size_t child_string = buffer.append_string("child");
    const std::size_t root_string = buffer.append_string("gateway");
    const std::size_t scores =
        buffer.append_u32_vector(3, {10, 20, 30});
    const std::size_t pair = buffer.allocate(16, 8);
    buffer.put_u32(pair, 0x11223344U);
    buffer.put_u32(pair + 4, 0x55667788U);

    buffer.patch_reference(root_table.field_positions[1], root_string);
    buffer.patch_reference(root_table.field_positions[2], child_table.table);
    buffer.patch_reference(root_table.field_positions[3], scores);
    buffer.patch_reference(child_table.field_positions[1], child_string);

    const fb_verify::FbVerificationResult result = verify(buffer, schema);
    CHECK(result.ok());
    CHECK(result.stats.node_visits >= 5);
    CHECK(result.stats.bytes_verified > 0);
    return true;
}

bool test_valid_union() {
    TestBuffer buffer;

    fb_verify::FbSchema schema;
    schema.root_table = 0;
    schema.tables.resize(2);
    fb_verify::FbUnion union_type;
    union_type.name = "payload";
    union_type.type_slot = 0;
    union_type.value_slot = 1;
    union_type.variants.push_back({1, 1});
    schema.tables[0].unions.push_back(union_type);
    schema.tables[1].name = "Payload";

    const TableHandle root = buffer.append_table({4, 8}, 12);
    buffer.put_u32(0, static_cast<std::uint32_t>(root.table));
    buffer.put_u8(root.field_positions[0], 1);
    const TableHandle payload = buffer.append_table({}, 4);
    buffer.patch_reference(root.field_positions[1], payload.table);

    const fb_verify::FbVerificationResult result = verify(buffer, schema);
    CHECK(result.ok());
    return true;
}

bool test_valid_vector_of_strings() {
    TestBuffer buffer;
    fb_verify::FbSchema schema;
    schema.root_table = 0;
    schema.tables.resize(1);
    schema.tables[0].fields.push_back(
        field("labels", 0, fb_verify::make_vector_of_string()));

    const TableHandle root = buffer.append_table({4}, 8);
    buffer.put_u32(0, static_cast<std::uint32_t>(root.table));
    const std::size_t vector = buffer.allocate(12, 4);
    buffer.put_u32(vector, 2);
    const std::size_t first = buffer.append_string("alpha");
    const std::size_t second = buffer.append_string("beta");
    buffer.patch_reference(vector + 4, first);
    buffer.patch_reference(vector + 8, second);
    buffer.patch_reference(root.field_positions[0], vector);

    const auto result = verify(buffer, schema);
    CHECK(result.ok());
    return true;
}

bool test_vtable_offset_underflow() {
    TestBuffer buffer;
    fb_verify::FbSchema schema;
    schema.root_table = 0;
    schema.tables.resize(1);
    const TableHandle table = buffer.append_table({}, 4);
    buffer.put_u32(0, static_cast<std::uint32_t>(table.table));
    buffer.put_i32(table.table,
                   static_cast<std::int32_t>(table.table + table.vtable));

    const auto result = verify(buffer, schema);
    expect_code(result, fb_verify::FbErrorCode::VtableOffsetUnderflow,
                "vtable_offset_underflow");
    return true;
}

bool test_odd_vtable_size() {
    TestBuffer buffer;
    fb_verify::FbSchema schema;
    schema.root_table = 0;
    schema.tables.resize(1);
    const TableHandle table = buffer.append_table({}, 4);
    buffer.put_u32(0, static_cast<std::uint32_t>(table.table));
    buffer.put_u16(table.vtable, 5);

    const auto result = verify(buffer, schema);
    expect_code(result, fb_verify::FbErrorCode::InvalidVtableSize,
                "odd_vtable_size");
    return true;
}

bool test_invalid_table_inline_size() {
    TestBuffer buffer;
    fb_verify::FbSchema schema;
    schema.root_table = 0;
    schema.tables.resize(1);
    const TableHandle table = buffer.append_table({}, 4);
    buffer.put_u32(0, static_cast<std::uint32_t>(table.table));
    buffer.put_u16(table.vtable + 2, 2);

    const auto result = verify(buffer, schema);
    expect_code(result, fb_verify::FbErrorCode::InvalidTableInlineSize,
                "invalid_table_inline_size");
    return true;
}

bool test_table_mutual_reference_rejected() {
    TestBuffer buffer;
    fb_verify::FbSchema schema;
    schema.root_table = 0;
    schema.tables.resize(2);
    schema.tables[0].fields.push_back(field("other", 0, fb_verify::make_table(1)));
    schema.tables[1].fields.push_back(field("back", 0, fb_verify::make_table(0)));

    const TableHandle first = buffer.append_table({4}, 8);
    buffer.put_u32(0, static_cast<std::uint32_t>(first.table));
    const TableHandle second = buffer.append_table({4}, 8);
    buffer.patch_reference(first.field_positions[0], second.table);

    (void)second;
    // A 32-bit offset that wraps back to first.table. Safe 64-bit arithmetic must
    // reject the reference instead of following the forged cycle.
    buffer.put_u32(static_cast<std::size_t>(second.table) + 4,
                   static_cast<std::uint32_t>(first.table -
                                              (second.table + 4)));

    const auto result = verify(buffer, schema);
    expect_code(result, fb_verify::FbErrorCode::ReferenceOutOfRange,
                "table_mutual_reference");
    return true;
}

bool test_diamond_dag_budget() {
    TestBuffer buffer;
    fb_verify::FbSchema schema;
    schema.root_table = 0;
    schema.tables.resize(1);
    schema.tables[0].fields.push_back(field("left", 0, fb_verify::make_table(0)));
    schema.tables[0].fields.push_back(field("right", 1, fb_verify::make_table(0)));

    constexpr std::size_t kLevels = 26;
    std::vector<TableHandle> levels;
    levels.reserve(kLevels);
    for (std::size_t level = 0; level < kLevels; ++level) {
        if (level + 1 == kLevels) {
            levels.push_back(buffer.append_table({0, 0}, 4));
        } else {
            levels.push_back(buffer.append_table({4, 8}, 12));
        }
    }
    buffer.put_u32(0, static_cast<std::uint32_t>(levels.front().table));
    for (std::size_t level = 0; level + 1 < levels.size(); ++level) {
        buffer.patch_reference(levels[level].field_positions[0],
                               levels[level + 1].table);
        buffer.patch_reference(levels[level].field_positions[1],
                               levels[level + 1].table);
    }

    const auto result = verify(buffer, schema);
    expect_code(result, fb_verify::FbErrorCode::NodeBudgetExceeded,
                "diamond_dag_node_budget");
    return true;
}

bool test_byte_budget() {
    TestBuffer buffer;
    fb_verify::FbSchema schema;
    schema.root_table = 0;
    schema.tables.resize(1);
    schema.tables[0].fields.push_back(field("next", 0, fb_verify::make_table(0)));

    constexpr std::size_t kLevels = 8;
    std::vector<TableHandle> levels;
    for (std::size_t level = 0; level < kLevels; ++level) {
        levels.push_back(level + 1 == kLevels
                             ? buffer.append_table({0}, 4)
                             : buffer.append_table({4}, 8));
    }
    buffer.put_u32(0, static_cast<std::uint32_t>(levels.front().table));
    for (std::size_t level = 0; level + 1 < levels.size(); ++level) {
        buffer.patch_reference(levels[level].field_positions[0],
                               levels[level + 1].table);
    }

    fb_verify::FbVerifyPolicy policy;
    policy.max_nodes = 0;
    policy.max_verified_bytes = 20;
    const auto result = verify(buffer, schema, policy);
    expect_code(result, fb_verify::FbErrorCode::ByteBudgetExceeded,
                "byte_budget");
    return true;
}

bool test_vector_length_overflow() {
    TestBuffer buffer;
    fb_verify::FbSchema schema;
    schema.root_table = 0;
    schema.tables.resize(1);
    schema.tables[0].fields.push_back(field(
        "values", 0,
        fb_verify::make_vector_of_scalar(fb_verify::FbScalarType::UInt32)));

    const TableHandle root = buffer.append_table({4}, 8);
    buffer.put_u32(0, static_cast<std::uint32_t>(root.table));
    const std::size_t vector = buffer.allocate(12, 4);
    buffer.put_u32(vector, 0x40000001U);
    buffer.patch_reference(root.field_positions[0], vector);

    const auto result = verify(buffer, schema);
    expect_code(result, fb_verify::FbErrorCode::VectorSizeOverflow,
                "vector_length_0x40000001");
    return true;
}

bool test_string_missing_terminator() {
    TestBuffer buffer;
    fb_verify::FbSchema schema;
    schema.root_table = 0;
    schema.tables.resize(1);
    schema.tables[0].fields.push_back(field("name", 0, fb_verify::make_string()));

    const TableHandle root = buffer.append_table({4}, 8);
    buffer.put_u32(0, static_cast<std::uint32_t>(root.table));
    const std::size_t string = buffer.append_string("abc");
    buffer.patch_reference(root.field_positions[0], string);
    buffer.put_u8(string + 4 + 3, static_cast<std::uint8_t>('X'));

    const auto result = verify(buffer, schema);
    expect_code(result, fb_verify::FbErrorCode::StringMissingTerminator,
                "string_missing_nul");
    return true;
}

bool test_union_mismatch() {
    TestBuffer buffer;
    fb_verify::FbSchema schema;
    schema.root_table = 0;
    schema.tables.resize(2);
    fb_verify::FbUnion union_type;
    union_type.name = "payload";
    union_type.type_slot = 0;
    union_type.value_slot = 1;
    union_type.variants.push_back({1, 1});
    schema.tables[0].unions.push_back(union_type);

    const TableHandle root = buffer.append_table({4, 0}, 8);
    buffer.put_u32(0, static_cast<std::uint32_t>(root.table));
    buffer.put_u8(root.field_positions[0], 1);

    const auto result = verify(buffer, schema);
    expect_code(result, fb_verify::FbErrorCode::UnionMismatch, "union_mismatch");
    return true;
}

bool test_file_identifier_mismatch() {
    TestBuffer buffer("FBT1");
    fb_verify::FbSchema schema;
    schema.has_file_identifier = true;
    schema.file_identifier = {{'X', 'X', 'X', 'X'}};
    schema.root_table = 0;
    schema.tables.resize(1);
    const TableHandle root = buffer.append_table({}, 4);
    buffer.put_u32(0, static_cast<std::uint32_t>(root.table));

    const auto result = verify(buffer, schema);
    expect_code(result, fb_verify::FbErrorCode::FileIdentifierMismatch,
                "file_identifier_mismatch");
    return true;
}

bool test_root_offset_misaligned() {
    TestBuffer buffer;
    fb_verify::FbSchema schema;
    schema.root_table = 0;
    schema.tables.resize(1);
    const TableHandle root = buffer.append_table({}, 4);
    buffer.put_u32(0, static_cast<std::uint32_t>(root.table + 2));
    buffer.allocate(8, 4);

    const auto result = verify(buffer, schema);
    expect_code(result, fb_verify::FbErrorCode::RootOffsetMisaligned,
                "root_offset_misaligned");
    return true;
}

bool test_field_misaligned() {
    TestBuffer buffer;
    fb_verify::FbSchema schema;
    schema.root_table = 0;
    schema.tables.resize(1);
    schema.tables[0].fields.push_back(
        field("wide", 0, fb_verify::make_scalar(fb_verify::FbScalarType::Int64)));

    const TableHandle root = buffer.append_table({4}, 12);
    buffer.put_u32(0, static_cast<std::uint32_t>(root.table));

    const auto result = verify(buffer, schema);
    expect_code(result, fb_verify::FbErrorCode::FieldMisaligned,
                "field_misaligned");
    return true;
}

struct TestCase {
    const char* name;
    bool (*run)();
};

} // namespace

int main() {
    const std::array<TestCase, 15> tests{{
        {"valid_nested_buffer", test_valid_nested_buffer},
        {"valid_union", test_valid_union},
        {"valid_vector_of_strings", test_valid_vector_of_strings},
        {"vtable_offset_underflow", test_vtable_offset_underflow},
        {"odd_vtable_size", test_odd_vtable_size},
        {"invalid_table_inline_size", test_invalid_table_inline_size},
        {"table_mutual_reference", test_table_mutual_reference_rejected},
        {"diamond_dag_budget", test_diamond_dag_budget},
        {"byte_budget", test_byte_budget},
        {"vector_length_overflow", test_vector_length_overflow},
        {"string_missing_terminator", test_string_missing_terminator},
        {"union_mismatch", test_union_mismatch},
        {"file_identifier_mismatch", test_file_identifier_mismatch},
        {"root_offset_misaligned", test_root_offset_misaligned},
        {"field_misaligned", test_field_misaligned},
    }};

    for (const TestCase& test : tests) {
        std::printf("[ RUN      ] %s\n", test.name);
        if (test.run()) {
            std::printf("[       OK ] %s\n", test.name);
        } else {
            std::printf("[  FAILED  ] %s\n", test.name);
        }
    }
    if (failures != 0) {
        std::fprintf(stderr, "%d test assertion(s) failed\n", failures);
        return 1;
    }
    std::printf("All tests passed\n");
    return 0;
}
