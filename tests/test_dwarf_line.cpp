#include "dwarf_line/dwarf_line.hpp"

#include <cstdint>
#include <cstdio>
#include <exception>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

int g_check_count = 0;

class TestFailure : public std::runtime_error {
public:
    explicit TestFailure(const std::string& message) : std::runtime_error(message) {}
};

#define CHECK(condition)                                                                          \
    do {                                                                                           \
        ++g_check_count;                                                                           \
        if (!(condition)) {                                                                       \
            throw TestFailure(std::string("CHECK failed: ") + #condition + " at " + __FILE__ +      \
                              ":" + std::to_string(__LINE__));                                    \
        }                                                                                          \
    } while (false)

template <typename Actual, typename Expected>
void check_equal_impl(const Actual& actual, const Expected& expected,
                       const char* file, int line, const char* actual_text,
                       const char* expected_text) {
    ++g_check_count;
    if (!(actual == expected)) {
        throw TestFailure(std::string("CHECK_EQ failed: ") + actual_text + " != " +
                          expected_text + " at " + file + ":" + std::to_string(line));
    }
}

#define CHECK_EQ(actual, expected)                                                                 \
    check_equal_impl((actual), (expected), __FILE__, __LINE__, #actual, #expected)

using TestFunction = void (*)();

void run_test(const char* name, TestFunction test, int& failures) {
    try {
        test();
        std::printf("[PASS] %s\n", name);
    } catch (const std::exception& error) {
        ++failures;
        std::printf("[FAIL] %s: %s\n", name, error.what());
    }
}

template <typename Function>
void expect_throws(Function&& function, const char* label) {
    try {
        function();
    } catch (const std::exception& error) {
        std::printf("  intercepted malformed input (%s): %s\n", label, error.what());
        return;
    }
    throw TestFailure(std::string("expected exception for malformed input: ") + label);
}

dwarf_line::LineHeader make_rich_header() {
    dwarf_line::LineHeader header;
    header.address_size = 8;
    header.minimum_instruction_length = 1;
    header.maximum_operations_per_instruction = 1;
    header.default_is_stmt = 1;
    header.line_base = -5;
    header.line_range = 14;
    header.opcode_base = 13;

    header.directory_format = {
        dwarf_line::FormatDescriptor{dwarf_line::DW_LNCT_PATH,
                                      dwarf_line::DwForm::String}};
    dwarf_line::DirectoryEntry directory;
    directory.path = "src";
    header.directories.push_back(directory);

    header.file_format = {
        dwarf_line::FormatDescriptor{dwarf_line::DW_LNCT_PATH,
                                      dwarf_line::DwForm::String},
        dwarf_line::FormatDescriptor{dwarf_line::DW_LNCT_DIRECTORY_INDEX,
                                      dwarf_line::DwForm::UData},
        dwarf_line::FormatDescriptor{dwarf_line::DW_LNCT_TIMESTAMP,
                                      dwarf_line::DwForm::UData},
        dwarf_line::FormatDescriptor{dwarf_line::DW_LNCT_SIZE,
                                      dwarf_line::DwForm::UData},
        dwarf_line::FormatDescriptor{dwarf_line::DW_LNCT_MD5,
                                      dwarf_line::DwForm::Data16},
    };

    dwarf_line::FileEntry file;
    file.path = "main.cpp";
    file.directory_index = 0;
    file.timestamp = 12345;
    file.size = 678;
    file.has_md5 = true;
    for (std::size_t index = 0; index < file.md5.size(); ++index) {
        file.md5[index] = static_cast<std::uint8_t>(index + 1U);
    }
    header.files.push_back(file);
    return header;
}

dwarf_line::LineHeader make_vliw_header() {
    dwarf_line::LineHeader header;
    header.address_size = 8;
    header.minimum_instruction_length = 4;
    header.maximum_operations_per_instruction = 4;
    header.default_is_stmt = 1;
    header.line_base = -5;
    header.line_range = 14;
    header.opcode_base = 13;

    header.directory_format = {
        dwarf_line::FormatDescriptor{dwarf_line::DW_LNCT_PATH,
                                      dwarf_line::DwForm::String}};
    dwarf_line::DirectoryEntry directory;
    directory.path = "./vliw";
    header.directories.push_back(directory);

    header.file_format = {
        dwarf_line::FormatDescriptor{dwarf_line::DW_LNCT_PATH,
                                      dwarf_line::DwForm::String},
        dwarf_line::FormatDescriptor{dwarf_line::DW_LNCT_DIRECTORY_INDEX,
                                      dwarf_line::DwForm::UData},
    };
    dwarf_line::FileEntry file;
    file.path = "vliw.c";
    file.directory_index = 0;
    header.files.push_back(file);
    return header;
}

void test_leb128() {
    const std::vector<std::uint64_t> unsigned_values = {
        0, 1, 127, 128, 16383, 16384, 0x7FFFFFFFFFFFFFFFULL,
        std::numeric_limits<std::uint64_t>::max()};
    for (std::uint64_t value : unsigned_values) {
        const std::vector<std::uint8_t> encoded = dwarf_line::encode_uleb128(value);
        const dwarf_line::Uleb128Value decoded =
            dwarf_line::decode_uleb128(encoded.data(), encoded.size());
        CHECK_EQ(decoded.value, value);
        CHECK_EQ(decoded.encoded_length, encoded.size());
    }

    const std::vector<std::int64_t> signed_values = {
        0, 1, -1, 63, -64, 64, -65, 127, -128, 128, -129,
        std::numeric_limits<std::int64_t>::max(),
        std::numeric_limits<std::int64_t>::min()};
    for (std::int64_t value : signed_values) {
        const std::vector<std::uint8_t> encoded = dwarf_line::encode_sleb128(value);
        const dwarf_line::Sleb128Value decoded =
            dwarf_line::decode_sleb128(encoded.data(), encoded.size());
        CHECK_EQ(decoded.value, value);
        CHECK_EQ(decoded.encoded_length, encoded.size());
    }

    CHECK((dwarf_line::encode_uleb128(128) == std::vector<std::uint8_t>{0x80, 0x01}));
    CHECK((dwarf_line::encode_uleb128(
               std::numeric_limits<std::uint64_t>::max()) ==
           std::vector<std::uint8_t>{0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                     0xFF, 0xFF, 0xFF, 0xFF, 0x01}));
    CHECK((dwarf_line::encode_sleb128(-1) == std::vector<std::uint8_t>{0x7F}));
    CHECK((dwarf_line::encode_sleb128(-64) == std::vector<std::uint8_t>{0x40}));

    expect_throws([] {
        const std::vector<std::uint8_t> truncated{0x80};
        (void)dwarf_line::decode_uleb128(truncated.data(), truncated.size());
    }, "truncated ULEB128");

    expect_throws([] {
        const std::vector<std::uint8_t> truncated{0x80};
        (void)dwarf_line::decode_sleb128(truncated.data(), truncated.size());
    }, "truncated SLEB128");

    expect_throws([] {
        std::vector<std::uint8_t> overflow(9, 0x80);
        overflow.push_back(0x02);
        (void)dwarf_line::decode_uleb128(overflow.data(), overflow.size());
    }, "ULEB128 uint64 overflow");

    expect_throws([] {
        std::vector<std::uint8_t> overflow(9, 0x80);
        overflow.push_back(0x02);
        (void)dwarf_line::decode_sleb128(overflow.data(), overflow.size());
    }, "SLEB128 int64 overflow");
}

void test_header_v5_forms_and_dwarf64() {
    dwarf_line::LineHeader header = make_rich_header();
    dwarf_line::LineProgramEncoder encoder(header);
    encoder.emit_set_address(0x1234);
    encoder.emit_set_file(0);
    encoder.emit_advance_line(4);
    encoder.emit_copy();
    encoder.emit_end_sequence();
    const std::vector<std::uint8_t> bytes = encoder.finish();

    const dwarf_line::DebugLine debug_line = dwarf_line::parse_debug_line(bytes);
    CHECK_EQ(debug_line.units.size(), std::size_t{1});
    const dwarf_line::LineUnit& unit = debug_line.units.front();
    CHECK_EQ(unit.header.version, std::uint16_t{5});
    CHECK(!unit.header.dwarf64);
    CHECK_EQ(unit.header.address_size, std::uint8_t{8});
    CHECK_EQ(unit.header.segment_selector_size, std::uint8_t{0});
    CHECK_EQ(unit.header.minimum_instruction_length, std::uint8_t{1});
    CHECK_EQ(unit.header.maximum_operations_per_instruction, std::uint8_t{1});
    CHECK_EQ(unit.header.default_is_stmt, std::uint8_t{1});
    CHECK_EQ(static_cast<int>(unit.header.line_base), -5);
    CHECK_EQ(unit.header.line_range, std::uint8_t{14});
    CHECK_EQ(unit.header.opcode_base, std::uint8_t{13});
    CHECK_EQ(unit.header.standard_opcode_lengths.size(), std::size_t{12});
    CHECK_EQ(unit.header.standard_opcode_lengths[0], std::uint8_t{0});
    CHECK_EQ(unit.header.standard_opcode_lengths[1], std::uint8_t{1});
    CHECK_EQ(unit.header.standard_opcode_lengths[8], std::uint8_t{1});
    CHECK_EQ(unit.header.standard_opcode_lengths[9], std::uint8_t{0});
    CHECK_EQ(unit.header.standard_opcode_lengths[10], std::uint8_t{0});
    CHECK_EQ(unit.header.standard_opcode_lengths[11], std::uint8_t{1});

    CHECK_EQ(unit.header.directory_format.size(), std::size_t{1});
    CHECK_EQ(unit.header.directory_format[0].content_type,
             dwarf_line::DW_LNCT_PATH);
    CHECK(unit.header.directory_format[0].form == dwarf_line::DwForm::String);
    CHECK_EQ(unit.header.directories.size(), std::size_t{1});
    CHECK_EQ(unit.header.directories[0].path, std::string("src"));

    CHECK_EQ(unit.header.file_format.size(), std::size_t{5});
    CHECK_EQ(unit.header.files.size(), std::size_t{1});
    const dwarf_line::FileEntry& file = unit.header.files[0];
    CHECK_EQ(file.path, std::string("main.cpp"));
    CHECK_EQ(file.directory_index, std::uint64_t{0});
    CHECK_EQ(file.timestamp, std::uint64_t{12345});
    CHECK_EQ(file.size, std::uint64_t{678});
    CHECK(file.has_md5);
    for (std::size_t index = 0; index < file.md5.size(); ++index) {
        CHECK_EQ(file.md5[index], static_cast<std::uint8_t>(index + 1U));
    }

    CHECK_EQ(unit.sequences.size(), std::size_t{1});
    CHECK_EQ(unit.sequences[0].rows.size(), std::size_t{2});
    const dwarf_line::LineRow& row = unit.sequences[0].rows[0];
    CHECK_EQ(row.address, std::uint64_t{0x1234});
    CHECK_EQ(row.line, std::uint64_t{5});
    CHECK_EQ(row.file, std::uint64_t{0});
    CHECK_EQ(row.resolved_file_index, std::uint64_t{0});
    CHECK_EQ(row.source_path, std::string("src/main.cpp"));
    CHECK(row.is_stmt);
    CHECK(!row.end_sequence);
    CHECK(unit.sequences[0].rows[1].end_sequence);

    dwarf_line::LineHeader header64 = make_rich_header();
    header64.dwarf64 = true;
    dwarf_line::LineProgramEncoder encoder64(header64);
    const std::uint64_t huge_address = 0xABCDEF0123456789ULL;
    encoder64.emit_set_address(huge_address);
    encoder64.emit_copy();
    encoder64.emit_advance_pc(1);
    encoder64.emit_end_sequence();
    const std::vector<std::uint8_t> bytes64 = encoder64.finish();
    CHECK_EQ(bytes64[0], std::uint8_t{0xFF});
    CHECK_EQ(bytes64[1], std::uint8_t{0xFF});
    CHECK_EQ(bytes64[2], std::uint8_t{0xFF});
    CHECK_EQ(bytes64[3], std::uint8_t{0xFF});

    const dwarf_line::DebugLine debug64 = dwarf_line::parse_debug_line(bytes64);
    CHECK(debug64.units.front().header.dwarf64);
    CHECK_EQ(debug64.units.front().sequences[0].rows[0].address, huge_address);
    const auto located = debug64.lookup(huge_address);
    CHECK(located.has_value());
    CHECK_EQ(located->row.line, std::uint64_t{1});
    CHECK(!debug64.lookup(huge_address + 1).has_value());
}

void test_all_opcodes_and_register_reset() {
    dwarf_line::LineHeader header = make_rich_header();
    dwarf_line::LineProgramEncoder encoder(header);

    encoder.emit_set_address(0x1000);
    encoder.emit_set_file(0);
    encoder.emit_set_column(7);
    encoder.emit_set_isa(9);
    encoder.emit_set_discriminator(11);
    encoder.emit_negate_stmt();
    encoder.emit_set_basic_block();
    encoder.emit_set_prologue_end();
    encoder.emit_set_epilogue_begin();
    encoder.emit_copy();

    encoder.emit_set_discriminator(22);
    encoder.emit_copy();

    encoder.emit_negate_stmt();
    encoder.emit_const_add_pc();
    encoder.emit_copy();

    encoder.emit_fixed_advance_pc(0x0010);
    encoder.emit_copy();

    encoder.emit_advance_pc(2);
    encoder.emit_advance_line(3);
    encoder.emit_copy();
    encoder.emit_advance_pc(1);
    encoder.emit_end_sequence();

    const dwarf_line::DebugLine debug_line =
        dwarf_line::parse_debug_line(encoder.finish());
    const auto& rows = debug_line.units.front().sequences.front().rows;
    CHECK_EQ(rows.size(), std::size_t{6});

    const dwarf_line::LineRow& first = rows[0];
    CHECK_EQ(first.address, std::uint64_t{0x1000});
    CHECK_EQ(first.column, std::uint64_t{7});
    CHECK_EQ(first.file, std::uint64_t{0});
    CHECK_EQ(first.isa, std::uint64_t{9});
    CHECK_EQ(first.discriminator, std::uint64_t{11});
    CHECK(!first.is_stmt);
    CHECK(first.basic_block);
    CHECK(first.prologue_end);
    CHECK(first.epilogue_begin);

    const dwarf_line::LineRow& second = rows[1];
    CHECK_EQ(second.discriminator, std::uint64_t{22});
    CHECK(!second.basic_block);
    CHECK(!second.prologue_end);
    CHECK(!second.epilogue_begin);
    CHECK(!second.is_stmt);

    const dwarf_line::LineRow& third = rows[2];
    CHECK_EQ(third.address, std::uint64_t{0x1011});
    CHECK(third.is_stmt);

    const dwarf_line::LineRow& fourth = rows[3];
    CHECK_EQ(fourth.address, std::uint64_t{0x1021});

    const dwarf_line::LineRow& fifth = rows[4];
    CHECK_EQ(fifth.address, std::uint64_t{0x1023});
    CHECK_EQ(fifth.line, std::uint64_t{4});

    CHECK(rows[5].end_sequence);
    CHECK_EQ(rows[5].address, std::uint64_t{0x1024});

    const auto located = debug_line.lookup(0x1023);
    CHECK(located.has_value());
    CHECK_EQ(located->row.line, std::uint64_t{4});
    CHECK_EQ(located->range_end, std::uint64_t{0x1024});
    CHECK(!debug_line.lookup(0x1024).has_value());
}

void test_big_endian_roundtrip() {
    dwarf_line::LineHeader header = make_rich_header();
    dwarf_line::LineProgramEncoder encoder(header, dwarf_line::Endianness::Big);
    const std::uint64_t address = 0x1122334455667788ULL;
    encoder.emit_set_address(address);
    encoder.emit_set_file(0);
    encoder.emit_advance_line(2);
    encoder.emit_copy();
    encoder.emit_advance_pc(1);
    encoder.emit_end_sequence();

    const std::vector<std::uint8_t> bytes = encoder.finish();
    CHECK_EQ(bytes[0], std::uint8_t{0x00});
    CHECK_EQ(bytes[1], std::uint8_t{0x00});
    CHECK_EQ(bytes[2], std::uint8_t{0x00});
    CHECK(bytes[3] != 0);

    dwarf_line::ParseOptions options;
    options.endian = dwarf_line::Endianness::Big;
    const dwarf_line::DebugLine debug_line = dwarf_line::parse_debug_line(bytes, options);
    CHECK_EQ(debug_line.units.size(), std::size_t{1});
    const auto& rows = debug_line.units.front().sequences.front().rows;
    CHECK_EQ(rows[0].address, address);
    CHECK_EQ(rows[0].line, std::uint64_t{3});
    const auto located = debug_line.lookup(address);
    CHECK(located.has_value());
    CHECK_EQ(located->row.line, std::uint64_t{3});
    CHECK(!debug_line.lookup(address + 1).has_value());
}

void test_negative_line_increments_and_boundaries() {
    dwarf_line::LineHeader header = make_rich_header();
    dwarf_line::LineProgramEncoder encoder(header);

    encoder.emit_set_address(0x2000);
    encoder.emit_set_file(0);
    encoder.emit_advance_line(10);
    encoder.emit_copy();

    encoder.emit_advance_line(-3);
    encoder.emit_set_column(42);
    encoder.emit_copy();

    encoder.emit_special(-2, 1);
    encoder.emit_advance_line(-1);
    encoder.emit_copy();

    encoder.emit_advance_pc(1);
    encoder.emit_end_sequence();

    const dwarf_line::DebugLine debug_line =
        dwarf_line::parse_debug_line(encoder.finish());
    const auto& rows = debug_line.units.front().sequences.front().rows;
    CHECK_EQ(rows.size(), std::size_t{5});

    CHECK_EQ(rows[0].line, std::uint64_t{11});
    CHECK_EQ(rows[0].address, std::uint64_t{0x2000});
    CHECK_EQ(rows[0].column, std::uint64_t{0});

    CHECK_EQ(rows[1].line, std::uint64_t{8});
    CHECK_EQ(rows[1].column, std::uint64_t{42});
    CHECK_EQ(rows[1].address, std::uint64_t{0x2000});

    CHECK_EQ(rows[2].line, std::uint64_t{6});
    CHECK_EQ(rows[2].address, std::uint64_t{0x2001});
    CHECK_EQ(rows[2].column, std::uint64_t{42});

    CHECK_EQ(rows[3].line, std::uint64_t{5});
    CHECK_EQ(rows[3].address, std::uint64_t{0x2001});

    CHECK(rows[4].end_sequence);
    CHECK_EQ(rows[4].address, std::uint64_t{0x2002});

    const auto at_same_address = debug_line.lookup(0x2000);
    CHECK(at_same_address.has_value());
    CHECK_EQ(at_same_address->row.line, std::uint64_t{8});
    CHECK_EQ(at_same_address->row.column, std::uint64_t{42});

    const auto at_last_instruction = debug_line.lookup(0x2001);
    CHECK(at_last_instruction.has_value());
    CHECK_EQ(at_last_instruction->row.line, std::uint64_t{5});
    CHECK_EQ(at_last_instruction->range_end, std::uint64_t{0x2002});

    CHECK(!debug_line.lookup(0x1FFF).has_value());
    CHECK(!debug_line.lookup(0x2002).has_value());
    CHECK(!debug_line.lookup(0x2003).has_value());
}

void test_vliw_operation_index() {
    dwarf_line::LineHeader header = make_vliw_header();
    dwarf_line::LineProgramEncoder encoder(header);

    encoder.emit_set_address(0x3000);
    encoder.emit_set_file(0);
    encoder.emit_special(1, 0);
    for (int slot = 0; slot < 3; ++slot) {
        encoder.emit_special(1, 1);
    }
    encoder.emit_special(1, 1);
    encoder.emit_special(1, 1);
    encoder.emit_advance_pc(3);
    encoder.emit_end_sequence();

    const dwarf_line::DebugLine debug_line =
        dwarf_line::parse_debug_line(encoder.finish());
    const auto& rows = debug_line.units.front().sequences.front().rows;
    CHECK_EQ(rows.size(), std::size_t{7});

    const std::uint64_t expected_addresses[6] = {
        0x3000, 0x3000, 0x3000, 0x3000, 0x3004, 0x3004};
    const std::uint64_t expected_op_indexes[6] = {0, 1, 2, 3, 0, 1};
    const std::uint64_t expected_lines[6] = {2, 3, 4, 5, 6, 7};
    for (std::size_t index = 0; index < 6; ++index) {
        CHECK_EQ(rows[index].address, expected_addresses[index]);
        CHECK_EQ(rows[index].op_index, expected_op_indexes[index]);
        CHECK_EQ(rows[index].line, expected_lines[index]);
        CHECK_EQ(rows[index].source_path, std::string("./vliw/vliw.c"));
    }
    CHECK(rows[6].end_sequence);
    CHECK_EQ(rows[6].address, std::uint64_t{0x3008});
    CHECK_EQ(rows[6].op_index, std::uint64_t{0});

    const auto slot_one = debug_line.lookup_operation(0x3000, 1);
    CHECK(slot_one.has_value());
    CHECK_EQ(slot_one->row.line, std::uint64_t{3});
    CHECK_EQ(slot_one->row.op_index, std::uint64_t{1});

    const auto last_slot = debug_line.lookup_operation(0x3000, 3);
    CHECK(last_slot.has_value());
    CHECK_EQ(last_slot->row.line, std::uint64_t{5});

    const auto next_bundle = debug_line.lookup_operation(0x3004, 0);
    CHECK(next_bundle.has_value());
    CHECK_EQ(next_bundle->row.line, std::uint64_t{6});

    CHECK(!debug_line.lookup_operation(0x3008, 0).has_value());

    const auto bundle_base_lookup = debug_line.lookup(0x3000);
    CHECK(bundle_base_lookup.has_value());
    CHECK_EQ(bundle_base_lookup->range_begin, std::uint64_t{0x3000});
    CHECK_EQ(bundle_base_lookup->range_end, std::uint64_t{0x3004});
    CHECK_EQ(bundle_base_lookup->row.op_index, std::uint64_t{3});

    CHECK(debug_line.lookup(0x3007).has_value());
    CHECK_EQ(debug_line.lookup(0x3007)->row.line, std::uint64_t{7});
    CHECK(!debug_line.lookup(0x3008).has_value());
}

std::vector<std::uint8_t> build_multi_unit_section() {
    dwarf_line::LineHeader header_a = make_rich_header();
    header_a.files.front().path = "a.c";
    header_a.directories.front().path = "dir-a";
    dwarf_line::LineProgramEncoder encoder_a(header_a);
    encoder_a.emit_set_address(0x1000);
    encoder_a.emit_set_file(0);
    encoder_a.emit_advance_line(9);
    encoder_a.emit_copy();
    encoder_a.emit_advance_pc(0x10);
    encoder_a.emit_advance_line(1);
    encoder_a.emit_copy();
    encoder_a.emit_advance_pc(1);
    encoder_a.emit_end_sequence();

    encoder_a.emit_set_file(0);
    encoder_a.emit_set_address(0x5000);
    encoder_a.emit_advance_line(19);
    encoder_a.emit_copy();
    encoder_a.emit_advance_pc(2);
    encoder_a.emit_end_sequence();
    const std::vector<std::uint8_t> unit_a = encoder_a.finish();

    dwarf_line::LineHeader header_b = make_rich_header();
    header_b.files.front().path = "b.c";
    header_b.directories.front().path = "dir-b";
    dwarf_line::LineProgramEncoder encoder_b(header_b);
    encoder_b.emit_set_address(0x3000);
    encoder_b.emit_set_file(0);
    encoder_b.emit_advance_line(19);
    encoder_b.emit_copy();
    encoder_b.emit_advance_pc(8);
    encoder_b.emit_advance_line(1);
    encoder_b.emit_copy();
    encoder_b.emit_advance_pc(1);
    encoder_b.emit_end_sequence();
    const std::vector<std::uint8_t> unit_b = encoder_b.finish();

    std::vector<std::uint8_t> combined;
    combined.insert(combined.end(), unit_a.begin(), unit_a.end());
    combined.insert(combined.end(), unit_b.begin(), unit_b.end());
    return combined;
}

void test_multi_unit_holes_and_log_lookup() {
    const std::vector<std::uint8_t> section = build_multi_unit_section();
    const dwarf_line::DebugLine debug_line = dwarf_line::parse_debug_line(section);

    CHECK_EQ(debug_line.units.size(), std::size_t{2});
    CHECK_EQ(debug_line.units[0].sequences.size(), std::size_t{2});
    CHECK_EQ(debug_line.units[1].sequences.size(), std::size_t{1});
    CHECK_EQ(debug_line.mappings.size(), std::size_t{5});

    const auto a_start = debug_line.lookup(0x1000);
    CHECK(a_start.has_value());
    CHECK_EQ(a_start->row.source_path, std::string("dir-a/a.c"));
    CHECK_EQ(a_start->row.line, std::uint64_t{10});

    CHECK_EQ(debug_line.lookup(0x100F)->row.line, std::uint64_t{10});
    const auto a_next = debug_line.lookup(0x1010);
    CHECK(a_next.has_value());
    CHECK_EQ(a_next->row.line, std::uint64_t{11});
    CHECK(!debug_line.lookup(0x1011).has_value());

    CHECK(!debug_line.lookup(0x1FFF).has_value());
    CHECK(!debug_line.lookup(0x2000).has_value());
    CHECK(!debug_line.lookup(0x2FFF).has_value());

    const auto b_start = debug_line.lookup(0x3000);
    CHECK(b_start.has_value());
    CHECK_EQ(b_start->row.source_path, std::string("dir-b/b.c"));
    CHECK_EQ(b_start->row.line, std::uint64_t{20});
    CHECK_EQ(debug_line.lookup(0x3007)->row.line, std::uint64_t{20});
    CHECK_EQ(debug_line.lookup(0x3008)->row.line, std::uint64_t{21});
    CHECK(!debug_line.lookup(0x3009).has_value());

    CHECK(!debug_line.lookup(0x4FFF).has_value());
    const auto a_second = debug_line.lookup(0x5000);
    CHECK(a_second.has_value());
    CHECK_EQ(a_second->row.source_path, std::string("dir-a/a.c"));
    CHECK_EQ(a_second->row.line, std::uint64_t{20});
    CHECK_EQ(debug_line.lookup(0x5001)->row.line, std::uint64_t{20});
    CHECK(!debug_line.lookup(0x5002).has_value());
}

void test_malformed_streams_are_rejected() {
    const dwarf_line::LineHeader good_header = make_rich_header();
    dwarf_line::LineProgramEncoder good_encoder(good_header);
    good_encoder.emit_set_address(0x1000);
    good_encoder.emit_copy();
    good_encoder.emit_advance_pc(1);
    good_encoder.emit_end_sequence();
    const std::vector<std::uint8_t> good = good_encoder.finish();

    expect_throws([] {
        const std::vector<std::uint8_t> empty;
        (void)dwarf_line::parse_debug_line(empty);
    }, "empty section");

    expect_throws([] {
        const std::vector<std::uint8_t> bad_length{0x10, 0x00, 0x00, 0x00};
        (void)dwarf_line::parse_debug_line(bad_length);
    }, "initial length beyond input");

    expect_throws([&] {
        std::vector<std::uint8_t> truncated = good;
        truncated.resize(truncated.size() - 3);
        (void)dwarf_line::parse_debug_line(truncated);
    }, "truncated unit");

    expect_throws([&] {
        dwarf_line::LineHeader bad_version = make_rich_header();
        bad_version.version = 4;
        dwarf_line::LineProgramEncoder encoder(bad_version);
        encoder.emit_end_sequence();
        (void)dwarf_line::parse_debug_line(encoder.finish());
    }, "unsupported DWARF version");

    expect_throws([&] {
        std::vector<std::uint8_t> bad_range = good;
        bad_range[16] = 0;  // line_range in the fixed v5 header prefix.
        (void)dwarf_line::parse_debug_line(bad_range);
    }, "zero line_range");

    expect_throws([&] {
        std::vector<std::uint8_t> bad_min_length = good;
        bad_min_length[12] = 0;  // minimum_instruction_length.
        (void)dwarf_line::parse_debug_line(bad_min_length);
    }, "zero minimum instruction length");

    expect_throws([] {
        dwarf_line::LineHeader header = make_rich_header();
        dwarf_line::LineProgramEncoder encoder(header);
        encoder.append_program_byte(dwarf_line::DW_LNS_ADVANCE_LINE);
        encoder.append_program_byte(0x80);
        (void)dwarf_line::parse_debug_line(encoder.finish());
    }, "truncated program SLEB128");

    expect_throws([] {
        dwarf_line::LineHeader header = make_rich_header();
        dwarf_line::LineProgramEncoder encoder(header);
        encoder.append_program_byte(dwarf_line::DW_LNS_SET_FILE);
        std::vector<std::uint8_t> overflow_uleb(9, 0x80);
        overflow_uleb.push_back(0x02);
        for (std::uint8_t byte : overflow_uleb) {
            encoder.append_program_byte(byte);
        }
        (void)dwarf_line::parse_debug_line(encoder.finish());
    }, "program ULEB128 overflow");

    expect_throws([] {
        dwarf_line::LineHeader header = make_rich_header();
        dwarf_line::LineProgramEncoder encoder(header);
        encoder.append_program_byte(0x00);
        encoder.append_program_byte(0x05);
        encoder.append_program_byte(dwarf_line::DW_LNE_END_SEQUENCE);
        (void)dwarf_line::parse_debug_line(encoder.finish());
    }, "extended opcode length outside unit");

    expect_throws([] {
        dwarf_line::LineHeader header = make_rich_header();
        header.minimum_instruction_length = 2;
        dwarf_line::LineProgramEncoder encoder(header);
        encoder.emit_set_address(0x1000);
        encoder.emit_advance_pc(std::numeric_limits<std::uint64_t>::max());
        (void)dwarf_line::parse_debug_line(encoder.finish());
    }, "address arithmetic overflow");

    const std::vector<std::uint8_t> multi = build_multi_unit_section();
    expect_throws([&] {
        std::vector<std::uint8_t> damaged_second = multi;
        damaged_second.resize(damaged_second.size() - 20);
        (void)dwarf_line::parse_debug_line(damaged_second);
    }, "truncated second compilation unit");
}

}  // namespace

int main() {
    int failures = 0;
    run_test("leb128_codec", test_leb128, failures);
    run_test("dwarf5_header_forms_and_dwarf64", test_header_v5_forms_and_dwarf64,
             failures);
    run_test("all_opcodes_and_register_state", test_all_opcodes_and_register_reset,
             failures);
    run_test("big_endian_roundtrip", test_big_endian_roundtrip, failures);
    run_test("negative_line_increments", test_negative_line_increments_and_boundaries,
             failures);
    run_test("vliw_op_index", test_vliw_operation_index, failures);
    run_test("multi_unit_holes_lookup", test_multi_unit_holes_and_log_lookup,
             failures);
    run_test("malformed_streams", test_malformed_streams_are_rejected, failures);

    std::printf("Total checks: %d, failures: %d\n", g_check_count, failures);
    return failures == 0 ? 0 : 1;
}
