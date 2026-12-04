#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "dwarf_line/leb128.hpp"

namespace dwarf_line {

enum class Endianness {
    Little,
    Big,
};

enum class DwForm : std::uint8_t {
    Addr = 0x01,
    Block2 = 0x03,
    Block4 = 0x04,
    Data2 = 0x05,
    Data4 = 0x06,
    Data8 = 0x07,
    String = 0x08,
    Block = 0x09,
    Block1 = 0x0A,
    Data1 = 0x0B,
    Flag = 0x0C,
    SData = 0x0D,
    Strp = 0x0E,
    UData = 0x0F,
    RefAddr = 0x10,
    Ref1 = 0x11,
    Ref2 = 0x12,
    Ref4 = 0x13,
    Ref8 = 0x14,
    RefUData = 0x15,
    Indirect = 0x16,
    SecOffset = 0x17,
    ExprLoc = 0x18,
    FlagPresent = 0x19,
    Strx = 0x1A,
    Addrx = 0x1B,
    RefSup4 = 0x1C,
    StrpSup = 0x1D,
    Data16 = 0x1E,
    LineStrp = 0x1F,
    RefSig8 = 0x20,
    ImplicitConst = 0x21,
    LocListx = 0x22,
    RngListx = 0x23,
    RefSup8 = 0x24,
};

inline constexpr std::uint64_t DW_LNCT_PATH = 0x01;
inline constexpr std::uint64_t DW_LNCT_DIRECTORY_INDEX = 0x02;
inline constexpr std::uint64_t DW_LNCT_TIMESTAMP = 0x03;
inline constexpr std::uint64_t DW_LNCT_SIZE = 0x04;
inline constexpr std::uint64_t DW_LNCT_MD5 = 0x05;

inline constexpr std::uint8_t DW_LNS_COPY = 0x01;
inline constexpr std::uint8_t DW_LNS_ADVANCE_PC = 0x02;
inline constexpr std::uint8_t DW_LNS_ADVANCE_LINE = 0x03;
inline constexpr std::uint8_t DW_LNS_SET_FILE = 0x04;
inline constexpr std::uint8_t DW_LNS_SET_COLUMN = 0x05;
inline constexpr std::uint8_t DW_LNS_NEGATE_STMT = 0x06;
inline constexpr std::uint8_t DW_LNS_SET_BASIC_BLOCK = 0x07;
inline constexpr std::uint8_t DW_LNS_CONST_ADD_PC = 0x08;
inline constexpr std::uint8_t DW_LNS_FIXED_ADVANCE_PC = 0x09;
inline constexpr std::uint8_t DW_LNS_SET_PROLOGUE_END = 0x0A;
inline constexpr std::uint8_t DW_LNS_SET_EPILOGUE_BEGIN = 0x0B;
inline constexpr std::uint8_t DW_LNS_SET_ISA = 0x0C;

inline constexpr std::uint8_t DW_LNE_END_SEQUENCE = 0x01;
inline constexpr std::uint8_t DW_LNE_SET_ADDRESS = 0x02;
inline constexpr std::uint8_t DW_LNE_DEFINE_FILE = 0x03;
inline constexpr std::uint8_t DW_LNE_SET_DISCRIMINATOR = 0x04;

struct StringView {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
};

enum class FileIndexMode {
    /// Use DWARF v5 zero-based indexing when possible, with a one-based fallback.
    Auto,
    ZeroBased,
    OneBased,
};

struct ParseOptions {
    Endianness endian = Endianness::Little;
    StringView debug_line_str{};
    StringView debug_str{};
    FileIndexMode file_index_mode = FileIndexMode::Auto;
};

struct FormatDescriptor {
    std::uint64_t content_type = 0;
    DwForm form = DwForm::String;
};

struct FormValue {
    DwForm form = DwForm::String;
    std::uint64_t uvalue = 0;
    std::int64_t svalue = 0;
    std::string string_value;
    std::vector<std::uint8_t> bytes;
    std::array<std::uint8_t, 16> data16{};
};

struct FormField {
    std::uint64_t content_type = 0;
    FormValue value;
};

struct DirectoryEntry {
    std::string path;
    std::vector<FormField> fields;
};

struct FileEntry {
    std::string path;
    std::uint64_t directory_index = 0;
    std::uint64_t timestamp = 0;
    std::uint64_t size = 0;
    std::array<std::uint8_t, 16> md5{};
    bool has_md5 = false;
    std::vector<FormField> fields;
};

struct LineHeader {
    bool dwarf64 = false;
    std::uint16_t version = 5;
    std::uint8_t address_size = 8;
    std::uint8_t segment_selector_size = 0;
    std::uint64_t header_length = 0;
    std::uint8_t minimum_instruction_length = 1;
    std::uint8_t maximum_operations_per_instruction = 1;
    std::uint8_t default_is_stmt = 1;
    std::int8_t line_base = -5;
    std::uint8_t line_range = 14;
    std::uint8_t opcode_base = 13;
    std::vector<std::uint8_t> standard_opcode_lengths = {
        0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1};

    std::vector<FormatDescriptor> directory_format;
    std::vector<DirectoryEntry> directories;
    std::vector<FormatDescriptor> file_format;
    std::vector<FileEntry> files;
};

LineHeader make_default_line_header();

struct LineRow {
    std::uint64_t address = 0;
    std::uint64_t op_index = 0;
    std::uint64_t file = 1;
    std::uint64_t line = 1;
    std::uint64_t column = 0;
    bool is_stmt = false;
    bool basic_block = false;
    bool end_sequence = false;
    bool prologue_end = false;
    bool epilogue_begin = false;
    std::uint64_t isa = 0;
    std::uint64_t discriminator = 0;

    std::uint64_t resolved_file_index = 0;
    std::string file_path;
    std::string directory_path;
    std::string source_path;
    std::array<std::uint8_t, 16> md5{};
    bool has_md5 = false;

    std::size_t unit_index = 0;
    std::size_t sequence_index = 0;
    std::size_t row_index = 0;
};

struct LineSequence {
    std::vector<LineRow> rows;
};

struct LineUnit {
    LineHeader header;
    std::vector<LineSequence> sequences;
};

struct MappingEntry {
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
    std::size_t unit_index = 0;
    std::size_t sequence_index = 0;
    std::size_t row_index = 0;
    std::uint64_t order = 0;
};

struct OperationPoint {
    std::uint64_t address = 0;
    std::uint64_t op_index = 0;
    std::uint64_t range_end = 0;
    std::size_t unit_index = 0;
    std::size_t sequence_index = 0;
    std::size_t row_index = 0;
    std::uint64_t order = 0;
};

struct LookupResult {
    LineRow row;
    std::uint64_t range_begin = 0;
    std::uint64_t range_end = 0;
};

struct DebugLine {
    std::vector<LineUnit> units;
    std::vector<MappingEntry> mappings;
    std::vector<OperationPoint> operation_index;

    /// O(log N) interval lookup for a conventional byte PC.
    std::optional<LookupResult> lookup(std::uint64_t address) const;

    /// O(log N) exact lookup for the DWARF (address, op_index) operation pointer.
    std::optional<LookupResult> lookup_operation(std::uint64_t address,
                                                 std::uint64_t op_index) const;

    /// Returns every mapping whose half-open interval contains address.
    std::vector<LookupResult> lookup_all(std::uint64_t address) const;
};

DebugLine parse_debug_line(const std::vector<std::uint8_t>& section,
                           const ParseOptions& options = ParseOptions{});

class LineProgramEncoder {
public:
    LineProgramEncoder(LineHeader header, Endianness endian = Endianness::Little);

    const LineHeader& header() const noexcept;
    const std::vector<std::uint8_t>& program_bytes() const noexcept;

    std::vector<std::uint8_t> finish();

    void append_program_byte(std::uint8_t value);
    void append_uleb(std::uint64_t value);
    void append_sleb(std::int64_t value);

    void emit_copy();
    void emit_advance_pc(std::uint64_t operation_advance);
    void emit_advance_line(std::int64_t line_delta);
    void emit_set_file(std::uint64_t file_index);
    void emit_set_column(std::uint64_t column);
    void emit_negate_stmt();
    void emit_set_basic_block();
    void emit_const_add_pc();
    void emit_fixed_advance_pc(std::uint16_t address_delta);
    void emit_set_prologue_end();
    void emit_set_epilogue_begin();
    void emit_set_isa(std::uint64_t isa);

    std::uint8_t encode_special_opcode(int line_delta,
                                       std::uint64_t operation_advance) const;
    void emit_special(int line_delta, std::uint64_t operation_advance);
    void emit_raw_special(std::uint8_t opcode);

    void emit_set_address(std::uint64_t address);
    void emit_set_discriminator(std::uint64_t discriminator);
    void emit_end_sequence();

private:
    void append_fixed(std::vector<std::uint8_t>& output, std::uint64_t value,
                      std::size_t byte_count) const;
    void append_extended(std::uint8_t extended_opcode,
                         const std::vector<std::uint8_t>& arguments);
    void append_header_form(std::vector<std::uint8_t>& output,
                            const FormatDescriptor& descriptor,
                            const DirectoryEntry* directory,
                            const FileEntry* file) const;
    std::vector<std::uint8_t> build_header() const;

    LineHeader header_;
    Endianness endian_;
    std::vector<std::uint8_t> program_;
};

}  // namespace dwarf_line
