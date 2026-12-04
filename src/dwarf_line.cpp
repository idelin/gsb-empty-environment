#include "dwarf_line/dwarf_line.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <utility>

namespace dwarf_line {

namespace {

std::uint64_t checked_add(std::uint64_t lhs, std::uint64_t rhs) {
    if (lhs > std::numeric_limits<std::uint64_t>::max() - rhs) {
        throw DwarfLineError("DWARF line arithmetic overflow in addition");
    }
    return lhs + rhs;
}

std::uint64_t checked_mul(std::uint64_t lhs, std::uint64_t rhs) {
    if (rhs != 0 && lhs > std::numeric_limits<std::uint64_t>::max() / rhs) {
        throw DwarfLineError("DWARF line arithmetic overflow in multiplication");
    }
    return lhs * rhs;
}

void write_fixed(std::vector<std::uint8_t>& output, std::uint64_t value,
                 std::size_t byte_count, Endianness endian) {
    if (byte_count == 0 || byte_count > 8) {
        throw DwarfLineError("invalid fixed-width integer size");
    }
    for (std::size_t index = 0; index < byte_count; ++index) {
        const unsigned shift = endian == Endianness::Little
                                   ? static_cast<unsigned>(8U * index)
                                   : static_cast<unsigned>(8U * (byte_count - 1 - index));
        output.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFU));
    }
}

void patch_fixed(std::vector<std::uint8_t>& output, std::size_t position,
                 std::uint64_t value, std::size_t byte_count, Endianness endian) {
    if (position + byte_count > output.size()) {
        throw DwarfLineError("internal fixed-width patch is out of bounds");
    }
    for (std::size_t index = 0; index < byte_count; ++index) {
        const unsigned shift = endian == Endianness::Little
                                   ? static_cast<unsigned>(8U * index)
                                   : static_cast<unsigned>(8U * (byte_count - 1 - index));
        output[position + index] =
            static_cast<std::uint8_t>((value >> shift) & 0xFFU);
    }
}

std::uint64_t read_fixed(const std::uint8_t* data, std::size_t byte_count,
                         Endianness endian) {
    if (byte_count == 0 || byte_count > 8) {
        throw DwarfLineError("invalid fixed-width integer size");
    }
    std::uint64_t value = 0;
    if (endian == Endianness::Little) {
        for (std::size_t index = 0; index < byte_count; ++index) {
            value |= static_cast<std::uint64_t>(data[index]) << (8U * index);
        }
    } else {
        for (std::size_t index = 0; index < byte_count; ++index) {
            value = (value << 8) | static_cast<std::uint64_t>(data[index]);
        }
    }
    return value;
}

void write_uleb(std::vector<std::uint8_t>& output, std::uint64_t value) {
    const std::vector<std::uint8_t> encoded = encode_uleb128(value);
    output.insert(output.end(), encoded.begin(), encoded.end());
}

void write_sleb(std::vector<std::uint8_t>& output, std::int64_t value) {
    const std::vector<std::uint8_t> encoded = encode_sleb128(value);
    output.insert(output.end(), encoded.begin(), encoded.end());
}

std::string read_c_string_at(StringView section, std::uint64_t offset) {
    if (section.data == nullptr || offset >= section.size) {
        throw DwarfLineError("DW_FORM string offset is outside its string section");
    }
    std::size_t end = static_cast<std::size_t>(offset);
    while (end < section.size && section.data[end] != 0) {
        ++end;
    }
    if (end == section.size) {
        throw DwarfLineError("DW_FORM string is not NUL-terminated");
    }
    return std::string(reinterpret_cast<const char*>(section.data + offset),
                       end - static_cast<std::size_t>(offset));
}

std::string join_path(const std::string& directory, const std::string& name) {
    if (name.empty()) {
        return directory;
    }
    if (!name.empty() && name[0] == '/') {
        return name;
    }
    if (directory.empty()) {
        return name;
    }
    if (directory.back() == '/') {
        return directory + name;
    }
    return directory + "/" + name;
}

class Reader {
public:
    Reader(const std::uint8_t* base, std::size_t end, std::size_t position,
           Endianness endian)
        : base_(base), end_(end), position_(position), endian_(endian) {
        if (base == nullptr && end != 0) {
            throw DwarfLineError("reader has a null base pointer");
        }
        if (position > end) {
            throw DwarfLineError("reader initial position is outside its bound");
        }
    }

    Reader(const std::vector<std::uint8_t>& data, std::size_t position,
           Endianness endian)
        : Reader(data.data(), data.size(), position, endian) {}

    std::size_t position() const noexcept { return position_; }
    std::size_t limit() const noexcept { return end_; }
    std::size_t remaining() const noexcept { return end_ - position_; }

    void seek(std::size_t position) {
        if (position > end_) {
            throw DwarfLineError("reader seek is outside its bound");
        }
        position_ = position;
    }

    std::uint8_t u8() {
        require(1);
        return base_[position_++];
    }

    std::uint16_t u16() {
        require(2);
        const std::uint16_t value = static_cast<std::uint16_t>(
            read_fixed(base_ + position_, 2, endian_));
        position_ += 2;
        return value;
    }

    std::uint32_t u32() {
        require(4);
        const std::uint32_t value = static_cast<std::uint32_t>(
            read_fixed(base_ + position_, 4, endian_));
        position_ += 4;
        return value;
    }

    std::uint64_t u64() {
        require(8);
        const std::uint64_t value = read_fixed(base_ + position_, 8, endian_);
        position_ += 8;
        return value;
    }

    std::uint64_t address(std::uint8_t byte_count) {
        if (byte_count == 0 || byte_count > 8) {
            throw DwarfLineError("invalid DWARF address size");
        }
        require(byte_count);
        const std::uint64_t value = read_fixed(base_ + position_, byte_count, endian_);
        position_ += byte_count;
        return value;
    }

    std::string c_string() {
        std::string result;
        while (true) {
            if (position_ >= end_) {
                throw DwarfLineError("truncated NUL-terminated string");
            }
            const char character = static_cast<char>(base_[position_++]);
            if (character == '\0') {
                return result;
            }
            result.push_back(character);
        }
    }

    std::vector<std::uint8_t> bytes(std::size_t count) {
        require(count);
        std::vector<std::uint8_t> result(base_ + position_,
                                         base_ + position_ + count);
        position_ += count;
        return result;
    }

    Uleb128Value uleb() {
        const Uleb128Value decoded = decode_uleb128(base_, end_, position_);
        position_ += decoded.encoded_length;
        return decoded;
    }

    Sleb128Value sleb() {
        const Sleb128Value decoded = decode_sleb128(base_, end_, position_);
        position_ += decoded.encoded_length;
        return decoded;
    }

    Reader subreader(std::size_t length) const {
        if (length > remaining()) {
            throw DwarfLineError("subreader length exceeds remaining input");
        }
        return Reader(base_, position_ + length, position_, endian_);
    }

private:
    void require(std::size_t count) const {
        if (count > end_ - position_) {
            throw DwarfLineError("truncated DWARF line data");
        }
    }

    const std::uint8_t* base_;
    std::size_t end_;
    std::size_t position_;
    Endianness endian_;
};

DwForm read_form_code(Reader& reader) {
    const std::uint64_t code = reader.uleb().value;
    if (code > 0xFFU) {
        throw DwarfLineError("DWARF form code does not fit in a byte");
    }
    return static_cast<DwForm>(static_cast<std::uint8_t>(code));
}

std::uint64_t read_offset(Reader& reader, bool dwarf64) {
    return dwarf64 ? reader.u64() : static_cast<std::uint64_t>(reader.u32());
}

FormValue read_form_value(Reader& reader, DwForm form, const LineHeader& header,
                          const ParseOptions& options) {
    FormValue value;
    value.form = form;

    switch (form) {
    case DwForm::String:
        value.string_value = reader.c_string();
        break;
    case DwForm::UData:
        value.uvalue = reader.uleb().value;
        break;
    case DwForm::SData:
        value.svalue = reader.sleb().value;
        break;
    case DwForm::Data1:
    case DwForm::Flag:
        value.uvalue = reader.u8();
        break;
    case DwForm::Data2:
        value.uvalue = reader.u16();
        break;
    case DwForm::Data4:
        value.uvalue = reader.u32();
        break;
    case DwForm::Data8:
        value.uvalue = reader.u64();
        break;
    case DwForm::Data16: {
        value.bytes = reader.bytes(16);
        std::copy(value.bytes.begin(), value.bytes.end(), value.data16.begin());
        break;
    }
    case DwForm::Block1: {
        const std::uint8_t length = reader.u8();
        value.bytes = reader.bytes(length);
        break;
    }
    case DwForm::Block2: {
        const std::uint16_t length = reader.u16();
        value.bytes = reader.bytes(length);
        break;
    }
    case DwForm::Block4: {
        const std::uint32_t length = reader.u32();
        value.bytes = reader.bytes(length);
        break;
    }
    case DwForm::Block:
    case DwForm::ExprLoc: {
        const std::uint64_t length = reader.uleb().value;
        if (length > reader.remaining()) {
            throw DwarfLineError("DW_FORM block length exceeds input");
        }
        value.bytes = reader.bytes(static_cast<std::size_t>(length));
        break;
    }
    case DwForm::Addr:
        value.uvalue = reader.address(header.address_size);
        break;
    case DwForm::Strp:
    case DwForm::StrpSup:
        value.uvalue = read_offset(reader, header.dwarf64);
        if (options.debug_str.data != nullptr) {
            value.string_value = read_c_string_at(options.debug_str, value.uvalue);
        }
        break;
    case DwForm::LineStrp:
        value.uvalue = read_offset(reader, header.dwarf64);
        if (options.debug_line_str.data != nullptr) {
            value.string_value =
                read_c_string_at(options.debug_line_str, value.uvalue);
        }
        break;
    case DwForm::SecOffset:
    case DwForm::RefAddr:
        value.uvalue = read_offset(reader, header.dwarf64);
        break;
    case DwForm::FlagPresent:
        value.uvalue = 1;
        break;
    default:
        throw DwarfLineError("unsupported DWARF line header form");
    }

    return value;
}

std::vector<FormField> parse_form_fields(Reader& reader,
                                         const std::vector<FormatDescriptor>& format,
                                         const LineHeader& header,
                                         const ParseOptions& options) {
    std::vector<FormField> fields;
    fields.reserve(format.size());
    for (const FormatDescriptor& descriptor : format) {
        FormValue value = read_form_value(reader, descriptor.form, header, options);
        fields.push_back(FormField{descriptor.content_type, std::move(value)});
    }
    return fields;
}

std::string path_from_fields(const std::vector<FormField>& fields) {
    for (const FormField& field : fields) {
        if (field.content_type == DW_LNCT_PATH) {
            return field.value.string_value;
        }
    }
    return {};
}

struct ResolvedFile {
    const FileEntry* entry = nullptr;
    std::uint64_t index = 0;
};

ResolvedFile resolve_file(const LineHeader& header, std::uint64_t raw_index,
                          FileIndexMode mode) {
    const std::size_t count = header.files.size();
    const auto zero_based = [&]() -> ResolvedFile {
        if (raw_index < count) {
            return ResolvedFile{&header.files[static_cast<std::size_t>(raw_index)],
                                raw_index};
        }
        throw DwarfLineError("line file register index is outside the file table");
    };

    const auto one_based = [&]() -> ResolvedFile {
        if (raw_index != 0 && raw_index - 1U < count) {
            const std::size_t index = static_cast<std::size_t>(raw_index - 1U);
            return ResolvedFile{&header.files[index], raw_index};
        }
        throw DwarfLineError("one-based line file index is outside the file table");
    };

    if (mode == FileIndexMode::ZeroBased) {
        return zero_based();
    }
    if (mode == FileIndexMode::OneBased) {
        return one_based();
    }

    if (raw_index < count) {
        return zero_based();
    }
    return one_based();
}

struct MachineState {
    std::uint64_t address = 0;
    std::uint64_t op_index = 0;
    std::uint64_t file = 1;
    std::uint64_t line = 1;
    std::uint64_t column = 0;
    bool is_stmt = false;
    bool basic_block = false;
    bool prologue_end = false;
    bool epilogue_begin = false;
    std::uint64_t isa = 0;
    std::uint64_t discriminator = 0;
};

void reset_machine(MachineState& state, const LineHeader& header) {
    state = MachineState{};
    state.is_stmt = header.default_is_stmt != 0;
}

void advance_line_register(MachineState& state, std::int64_t delta) {
    if (delta >= 0) {
        state.line = checked_add(state.line, static_cast<std::uint64_t>(delta));
        return;
    }

    std::uint64_t magnitude;
    if (delta == std::numeric_limits<std::int64_t>::min()) {
        magnitude = std::uint64_t{1} << 63;
    } else {
        magnitude = static_cast<std::uint64_t>(-delta);
    }
    if (state.line < magnitude) {
        throw DwarfLineError("line register would become negative");
    }
    state.line -= magnitude;
}

void advance_operation(MachineState& state, const LineHeader& header,
                      std::uint64_t operation_advance) {
    const std::uint64_t total_operations =
        checked_add(state.op_index, operation_advance);
    const std::uint64_t max_operations =
        static_cast<std::uint64_t>(header.maximum_operations_per_instruction);
    const std::uint64_t complete_instructions =
        total_operations / max_operations;
    state.op_index = total_operations % max_operations;
    const std::uint64_t address_delta = checked_mul(
        static_cast<std::uint64_t>(header.minimum_instruction_length),
        complete_instructions);
    state.address = checked_add(state.address, address_delta);
}

LineRow snapshot_row(const MachineState& state, const LineHeader& header,
                     std::size_t sequence_index, std::size_t row_index,
                     FileIndexMode file_mode) {
    LineRow row;
    row.address = state.address;
    row.op_index = state.op_index;
    row.file = state.file;
    row.line = state.line;
    row.column = state.column;
    row.is_stmt = state.is_stmt;
    row.basic_block = state.basic_block;
    row.prologue_end = state.prologue_end;
    row.epilogue_begin = state.epilogue_begin;
    row.isa = state.isa;
    row.discriminator = state.discriminator;
    row.sequence_index = sequence_index;
    row.row_index = row_index;

    const ResolvedFile resolved = resolve_file(header, state.file, file_mode);
    row.resolved_file_index = resolved.index;
    if (resolved.entry != nullptr) {
        row.file_path = resolved.entry->path;
        row.md5 = resolved.entry->md5;
        row.has_md5 = resolved.entry->has_md5;
        const std::uint64_t directory_index = resolved.entry->directory_index;
        if (directory_index < header.directories.size()) {
            row.directory_path =
                header.directories[static_cast<std::size_t>(directory_index)].path;
        }
        row.source_path = join_path(row.directory_path, row.file_path);
    }

    return row;
}

void parse_define_file(Reader& reader, LineHeader& header) {
    FileEntry entry;
    entry.path = reader.c_string();
    entry.directory_index = reader.uleb().value;
    entry.timestamp = reader.uleb().value;
    entry.size = reader.uleb().value;
    header.files.push_back(std::move(entry));
}

void run_line_program(const std::vector<std::uint8_t>& section,
                      std::size_t program_start, std::size_t unit_end,
                      const ParseOptions& options, LineUnit& unit) {
    LineHeader& header = unit.header;
    MachineState state;
    state.is_stmt = header.default_is_stmt != 0;

    std::vector<LineRow> current_rows;
    Reader program(section.data(), unit_end, program_start, options.endian);

    auto emit_row = [&](bool is_end_sequence) {
        const std::size_t row_index = current_rows.size();
        LineRow row = snapshot_row(state, header, unit.sequences.size(), row_index,
                                   options.file_index_mode);
        row.end_sequence = is_end_sequence;
        current_rows.push_back(std::move(row));

        if (is_end_sequence) {
            LineSequence sequence;
            sequence.rows = std::move(current_rows);
            unit.sequences.push_back(std::move(sequence));
            reset_machine(state, header);
        } else {
            state.basic_block = false;
            state.prologue_end = false;
            state.epilogue_begin = false;
            state.discriminator = 0;
        }
    };

    while (program.position() < program.limit()) {
        const std::uint8_t opcode = program.u8();

        if (opcode == 0) {
            const std::uint64_t extended_length = program.uleb().value;
            const std::size_t payload_start = program.position();
            const std::uint64_t payload_end_value =
                checked_add(static_cast<std::uint64_t>(payload_start),
                            extended_length);
            if (payload_end_value > static_cast<std::uint64_t>(unit_end)) {
                throw DwarfLineError("extended line opcode length exceeds unit");
            }
            const std::size_t payload_end =
                static_cast<std::size_t>(payload_end_value);

            Reader payload(section.data(), payload_end, payload_start,
                           options.endian);
            const std::uint8_t extended_opcode = payload.u8();

            switch (extended_opcode) {
            case DW_LNE_END_SEQUENCE:
                if (payload.remaining() != 0) {
                    throw DwarfLineError("DW_LNE_end_sequence has trailing operands");
                }
                emit_row(true);
                break;
            case DW_LNE_SET_ADDRESS:
                state.address = payload.address(header.address_size);
                state.op_index = 0;
                break;
            case DW_LNE_SET_DISCRIMINATOR:
                state.discriminator = payload.uleb().value;
                break;
            case DW_LNE_DEFINE_FILE:
                parse_define_file(payload, header);
                break;
            default:
                // The length prefix makes unknown extended opcodes skippable.
                break;
            }

            program.seek(payload_end);
            continue;
        }

        if (opcode < header.opcode_base) {
            switch (opcode) {
            case DW_LNS_COPY:
                emit_row(false);
                break;
            case DW_LNS_ADVANCE_PC:
                advance_operation(state, header, program.uleb().value);
                break;
            case DW_LNS_ADVANCE_LINE:
                advance_line_register(state, program.sleb().value);
                break;
            case DW_LNS_SET_FILE:
                state.file = program.uleb().value;
                break;
            case DW_LNS_SET_COLUMN:
                state.column = program.uleb().value;
                break;
            case DW_LNS_NEGATE_STMT:
                state.is_stmt = !state.is_stmt;
                break;
            case DW_LNS_SET_BASIC_BLOCK:
                state.basic_block = true;
                break;
            case DW_LNS_CONST_ADD_PC: {
                const std::uint64_t adjusted =
                    static_cast<std::uint64_t>(255U - header.opcode_base);
                const std::uint64_t operation_advance =
                    adjusted / header.line_range;
                advance_operation(state, header, operation_advance);
                break;
            }
            case DW_LNS_FIXED_ADVANCE_PC:
                state.address = checked_add(state.address, program.u16());
                break;
            case DW_LNS_SET_PROLOGUE_END:
                state.prologue_end = true;
                break;
            case DW_LNS_SET_EPILOGUE_BEGIN:
                state.epilogue_begin = true;
                break;
            case DW_LNS_SET_ISA:
                state.isa = program.uleb().value;
                break;
            default: {
                const std::size_t table_index =
                    static_cast<std::size_t>(opcode) - 1U;
                if (table_index >= header.standard_opcode_lengths.size()) {
                    throw DwarfLineError("standard opcode is missing its length entry");
                }
                const std::uint8_t operand_count =
                    header.standard_opcode_lengths[table_index];
                for (std::uint8_t index = 0; index < operand_count; ++index) {
                    (void)program.uleb();
                }
                break;
            }
            }
            continue;
        }

        const std::uint64_t adjusted_opcode =
            static_cast<std::uint64_t>(opcode) -
            static_cast<std::uint64_t>(header.opcode_base);
        const std::uint64_t operation_advance =
            adjusted_opcode / static_cast<std::uint64_t>(header.line_range);
        const int line_delta =
            static_cast<int>(header.line_base) +
            static_cast<int>(adjusted_opcode %
                             static_cast<std::uint64_t>(header.line_range));

        advance_operation(state, header, operation_advance);
        advance_line_register(state, line_delta);
        emit_row(false);
    }

    if (!current_rows.empty()) {
        throw DwarfLineError("line program ends without DW_LNE_end_sequence");
    }
}

LineUnit parse_unit(const std::vector<std::uint8_t>& section,
                    std::size_t& offset, const ParseOptions& options) {
    if (offset >= section.size()) {
        throw DwarfLineError("no DWARF line unit remains in the section");
    }
    if (section.size() - offset < 4) {
        throw DwarfLineError("truncated DWARF initial length field");
    }

    Reader initial(section.data(), section.size(), offset, options.endian);
    const std::uint32_t length_marker = initial.u32();

    bool dwarf64 = false;
    std::uint64_t unit_length = 0;
    std::size_t initial_length_size = 4;

    if (length_marker == 0xFFFFFFFFU) {
        dwarf64 = true;
        if (initial.remaining() < 8) {
            throw DwarfLineError("truncated 64-bit DWARF initial length");
        }
        unit_length = initial.u64();
        initial_length_size = 12;
    } else {
        unit_length = static_cast<std::uint64_t>(length_marker);
    }

    std::uint64_t unit_end_value =
        checked_add(static_cast<std::uint64_t>(offset),
                    static_cast<std::uint64_t>(initial_length_size));
    unit_end_value = checked_add(unit_end_value, unit_length);
    if (unit_end_value > static_cast<std::uint64_t>(section.size())) {
        throw DwarfLineError("DWARF line unit length extends past section end");
    }
    const std::size_t unit_end = static_cast<std::size_t>(unit_end_value);
    const std::size_t body_start = offset + initial_length_size;

    Reader prefix(section.data(), unit_end, body_start, options.endian);
    LineHeader header;
    header.dwarf64 = dwarf64;
    header.version = prefix.u16();
    header.address_size = prefix.u8();
    header.segment_selector_size = prefix.u8();
    header.header_length = dwarf64 ? prefix.u64()
                                   : static_cast<std::uint64_t>(prefix.u32());

    if (header.version != 5) {
        throw DwarfLineError("this library parses DWARF version 5 line tables");
    }
    if (header.address_size == 0 || header.address_size > 8) {
        throw DwarfLineError("invalid DWARF v5 address_size");
    }

    const std::size_t header_content_start = prefix.position();
    if (header.header_length >
        static_cast<std::uint64_t>(unit_end - header_content_start)) {
        throw DwarfLineError("DWARF header_length extends past the line unit");
    }
    const std::size_t header_end =
        header_content_start + static_cast<std::size_t>(header.header_length);

    Reader header_reader(section.data(), header_end, header_content_start,
                         options.endian);

    header.minimum_instruction_length = header_reader.u8();
    header.maximum_operations_per_instruction = header_reader.u8();
    header.default_is_stmt = header_reader.u8();
    const std::uint8_t line_base_byte = header_reader.u8();
    std::int8_t line_base{};
    std::memcpy(&line_base, &line_base_byte, sizeof(line_base));
    header.line_base = line_base;
    header.line_range = header_reader.u8();
    header.opcode_base = header_reader.u8();

    if (header.minimum_instruction_length == 0) {
        throw DwarfLineError("minimum_instruction_length must be nonzero");
    }
    if (header.maximum_operations_per_instruction == 0) {
        throw DwarfLineError("maximum_operations_per_instruction must be nonzero");
    }
    if (header.line_range == 0) {
        throw DwarfLineError("line_range must be nonzero");
    }
    if (header.opcode_base == 0) {
        throw DwarfLineError("opcode_base must be nonzero");
    }

    const std::size_t standard_length_count =
        static_cast<std::size_t>(header.opcode_base) - 1U;
    header.standard_opcode_lengths.resize(standard_length_count);
    for (std::uint8_t& length : header.standard_opcode_lengths) {
        length = header_reader.u8();
    }

    const std::uint64_t directory_format_count = header_reader.uleb().value;
    if (directory_format_count > header_reader.remaining() / 2U) {
        throw DwarfLineError("directory_entry_format_count is implausibly large");
    }
    header.directory_format.reserve(static_cast<std::size_t>(directory_format_count));
    for (std::uint64_t index = 0; index < directory_format_count; ++index) {
        const std::uint64_t content_type = header_reader.uleb().value;
        const DwForm form = read_form_code(header_reader);
        header.directory_format.push_back(FormatDescriptor{content_type, form});
    }

    const std::uint64_t directory_count = header_reader.uleb().value;
    header.directories.reserve(static_cast<std::size_t>(
        std::min<std::uint64_t>(directory_count, header_reader.remaining())));
    for (std::uint64_t index = 0; index < directory_count; ++index) {
        std::vector<FormField> fields =
            parse_form_fields(header_reader, header.directory_format, header,
                             options);
        DirectoryEntry directory;
        directory.fields = std::move(fields);
        directory.path = path_from_fields(directory.fields);
        header.directories.push_back(std::move(directory));
    }

    const std::uint64_t file_format_count = header_reader.uleb().value;
    if (file_format_count > header_reader.remaining() / 2U) {
        throw DwarfLineError("file_name_entry_format_count is implausibly large");
    }
    header.file_format.reserve(static_cast<std::size_t>(file_format_count));
    for (std::uint64_t index = 0; index < file_format_count; ++index) {
        const std::uint64_t content_type = header_reader.uleb().value;
        const DwForm form = read_form_code(header_reader);
        header.file_format.push_back(FormatDescriptor{content_type, form});
    }

    const std::uint64_t file_count = header_reader.uleb().value;
    header.files.reserve(static_cast<std::size_t>(
        std::min<std::uint64_t>(file_count, header_reader.remaining())));
    for (std::uint64_t index = 0; index < file_count; ++index) {
        std::vector<FormField> fields =
            parse_form_fields(header_reader, header.file_format, header, options);
        FileEntry file;
        file.fields = std::move(fields);
        file.path = path_from_fields(file.fields);

        for (const FormField& field : file.fields) {
            switch (field.content_type) {
            case DW_LNCT_DIRECTORY_INDEX:
                file.directory_index = field.value.uvalue;
                break;
            case DW_LNCT_TIMESTAMP:
                file.timestamp = field.value.uvalue;
                break;
            case DW_LNCT_SIZE:
                file.size = field.value.uvalue;
                break;
            case DW_LNCT_MD5:
                if (field.value.form == DwForm::Data16) {
                    file.md5 = field.value.data16;
                    file.has_md5 = true;
                } else if (field.value.bytes.size() == 16) {
                    std::copy(field.value.bytes.begin(), field.value.bytes.end(),
                              file.md5.begin());
                    file.has_md5 = true;
                }
                break;
            default:
                break;
            }
        }

        header.files.push_back(std::move(file));
    }

    if (header_reader.position() != header_end) {
        throw DwarfLineError("DWARF v5 header_length does not match parsed header");
    }

    LineUnit unit;
    unit.header = std::move(header);
    run_line_program(section, header_end, unit_end, options, unit);

    offset = unit_end;
    return unit;
}

void build_index(DebugLine& debug_line) {
    std::uint64_t order = 0;
    for (std::size_t unit_index = 0; unit_index < debug_line.units.size();
         ++unit_index) {
        for (std::size_t sequence_index = 0;
             sequence_index < debug_line.units[unit_index].sequences.size();
             ++sequence_index) {
            const LineSequence& sequence =
                debug_line.units[unit_index].sequences[sequence_index];

            for (std::size_t row_index = 0; row_index < sequence.rows.size();
                 ++row_index) {
                const LineRow& row = sequence.rows[row_index];
                if (row.end_sequence) {
                    continue;
                }

                MappingEntry mapping;
                mapping.begin = row.address;
                mapping.order = order;
                mapping.unit_index = unit_index;
                mapping.sequence_index = sequence_index;
                mapping.row_index = row_index;
                mapping.end = row_index + 1U < sequence.rows.size()
                                  ? sequence.rows[row_index + 1].address
                                  : row.address;
                debug_line.mappings.push_back(mapping);

                OperationPoint operation;
                operation.address = row.address;
                operation.op_index = row.op_index;
                operation.range_end = mapping.end;
                operation.unit_index = unit_index;
                operation.sequence_index = sequence_index;
                operation.row_index = row_index;
                operation.order = order;
                debug_line.operation_index.push_back(operation);

                ++order;
            }
        }
    }

    std::sort(debug_line.mappings.begin(), debug_line.mappings.end(),
              [](const MappingEntry& lhs, const MappingEntry& rhs) {
                  if (lhs.begin != rhs.begin) {
                      return lhs.begin < rhs.begin;
                  }
                  return lhs.order < rhs.order;
              });

    std::sort(debug_line.operation_index.begin(), debug_line.operation_index.end(),
              [](const OperationPoint& lhs, const OperationPoint& rhs) {
                  if (lhs.address != rhs.address) {
                      return lhs.address < rhs.address;
                  }
                  if (lhs.op_index != rhs.op_index) {
                      return lhs.op_index < rhs.op_index;
                  }
                  return lhs.order < rhs.order;
              });
}

LookupResult result_from_mapping(const DebugLine& debug_line,
                                 const MappingEntry& mapping) {
    LookupResult result;
    result.row = debug_line.units[mapping.unit_index]
                     .sequences[mapping.sequence_index]
                     .rows[mapping.row_index];
    result.range_begin = mapping.begin;
    result.range_end = mapping.end;
    return result;
}

void append_form_value(std::vector<std::uint8_t>& output,
                      const FormValue& value, DwForm form,
                      const LineHeader& header, Endianness endian) {
    switch (form) {
    case DwForm::String:
        output.insert(output.end(), value.string_value.begin(),
                     value.string_value.end());
        output.push_back(0);
        break;
    case DwForm::UData:
        write_uleb(output, value.uvalue);
        break;
    case DwForm::SData:
        write_sleb(output, value.svalue);
        break;
    case DwForm::Data1:
    case DwForm::Flag:
        if (value.uvalue > 0xFFU) {
            throw DwarfLineError("form value does not fit DW_FORM_data1");
        }
        output.push_back(static_cast<std::uint8_t>(value.uvalue));
        break;
    case DwForm::Data2:
        if (value.uvalue > 0xFFFFU) {
            throw DwarfLineError("form value does not fit DW_FORM_data2");
        }
        write_fixed(output, value.uvalue, 2, endian);
        break;
    case DwForm::Data4:
        if (value.uvalue > 0xFFFFFFFFU) {
            throw DwarfLineError("form value does not fit DW_FORM_data4");
        }
        write_fixed(output, value.uvalue, 4, endian);
        break;
    case DwForm::Data8:
        write_fixed(output, value.uvalue, 8, endian);
        break;
    case DwForm::Data16:
        if (value.bytes.size() == 16) {
            output.insert(output.end(), value.bytes.begin(), value.bytes.end());
        } else {
            output.insert(output.end(), value.data16.begin(), value.data16.end());
        }
        break;
    case DwForm::Addr:
        write_fixed(output, value.uvalue, header.address_size, endian);
        break;
    case DwForm::Strp:
    case DwForm::LineStrp:
    case DwForm::SecOffset:
    case DwForm::RefAddr:
        write_fixed(output, value.uvalue, header.dwarf64 ? 8U : 4U, endian);
        break;
    case DwForm::Block1:
        if (value.bytes.size() > 0xFFU) {
            throw DwarfLineError("block is too large for DW_FORM_block1");
        }
        output.push_back(static_cast<std::uint8_t>(value.bytes.size()));
        output.insert(output.end(), value.bytes.begin(), value.bytes.end());
        break;
    case DwForm::Block2:
        if (value.bytes.size() > 0xFFFFU) {
            throw DwarfLineError("block is too large for DW_FORM_block2");
        }
        write_fixed(output, value.bytes.size(), 2, endian);
        output.insert(output.end(), value.bytes.begin(), value.bytes.end());
        break;
    case DwForm::Block4:
        write_fixed(output, value.bytes.size(), 4, endian);
        output.insert(output.end(), value.bytes.begin(), value.bytes.end());
        break;
    case DwForm::Block:
    case DwForm::ExprLoc:
        write_uleb(output, value.bytes.size());
        output.insert(output.end(), value.bytes.begin(), value.bytes.end());
        break;
    case DwForm::FlagPresent:
        break;
    default:
        throw DwarfLineError("encoder does not support the requested DWARF form");
    }
}

}  // namespace

LineHeader make_default_line_header() {
    return LineHeader{};
}

DebugLine parse_debug_line(const std::vector<std::uint8_t>& section,
                          const ParseOptions& options) {
    DebugLine debug_line;
    if (section.empty()) {
        throw DwarfLineError("empty DWARF .debug_line section");
    }
    std::size_t offset = 0;
    while (offset < section.size()) {
        LineUnit unit = parse_unit(section, offset, options);
        const std::size_t unit_index = debug_line.units.size();
        for (LineSequence& sequence : unit.sequences) {
            for (LineRow& row : sequence.rows) {
                row.unit_index = unit_index;
            }
        }
        debug_line.units.push_back(std::move(unit));
    }
    build_index(debug_line);
    return debug_line;
}

std::optional<LookupResult> DebugLine::lookup(std::uint64_t address) const {
    const auto it = std::upper_bound(
        mappings.begin(), mappings.end(), address,
        [](std::uint64_t value, const MappingEntry& entry) {
            return value < entry.begin;
        });
    if (it == mappings.begin()) {
        return std::nullopt;
    }
    const MappingEntry& candidate = *std::prev(it);
    if (address < candidate.begin || address >= candidate.end) {
        return std::nullopt;
    }
    return result_from_mapping(*this, candidate);
}

std::optional<LookupResult> DebugLine::lookup_operation(
    std::uint64_t address, std::uint64_t op_index) const {
    OperationPoint key;
    key.address = address;
    key.op_index = op_index;
    const auto it = std::lower_bound(
        operation_index.begin(), operation_index.end(), key,
        [](const OperationPoint& lhs, const OperationPoint& rhs) {
            if (lhs.address != rhs.address) {
                return lhs.address < rhs.address;
            }
            if (lhs.op_index != rhs.op_index) {
                return lhs.op_index < rhs.op_index;
            }
            return lhs.order < rhs.order;
        });
    if (it == operation_index.end() || it->address != address ||
        it->op_index != op_index) {
        return std::nullopt;
    }

    LookupResult result;
    result.row = units[it->unit_index].sequences[it->sequence_index]
                     .rows[it->row_index];
    result.range_begin = it->address;
    result.range_end = it->range_end;
    return result;
}

std::vector<LookupResult> DebugLine::lookup_all(std::uint64_t address) const {
    std::vector<LookupResult> results;
    for (const MappingEntry& mapping : mappings) {
        if (address >= mapping.begin && address < mapping.end) {
            results.push_back(result_from_mapping(*this, mapping));
        }
    }
    return results;
}

LineProgramEncoder::LineProgramEncoder(LineHeader header, Endianness endian)
    : header_(std::move(header)), endian_(endian) {}

const LineHeader& LineProgramEncoder::header() const noexcept {
    return header_;
}

const std::vector<std::uint8_t>& LineProgramEncoder::program_bytes() const
    noexcept {
    return program_;
}

void LineProgramEncoder::append_program_byte(std::uint8_t value) {
    program_.push_back(value);
}

void LineProgramEncoder::append_uleb(std::uint64_t value) {
    write_uleb(program_, value);
}

void LineProgramEncoder::append_sleb(std::int64_t value) {
    write_sleb(program_, value);
}

void LineProgramEncoder::emit_copy() {
    program_.push_back(DW_LNS_COPY);
}

void LineProgramEncoder::emit_advance_pc(std::uint64_t operation_advance) {
    program_.push_back(DW_LNS_ADVANCE_PC);
    append_uleb(operation_advance);
}

void LineProgramEncoder::emit_advance_line(std::int64_t line_delta) {
    program_.push_back(DW_LNS_ADVANCE_LINE);
    append_sleb(line_delta);
}

void LineProgramEncoder::emit_set_file(std::uint64_t file_index) {
    program_.push_back(DW_LNS_SET_FILE);
    append_uleb(file_index);
}

void LineProgramEncoder::emit_set_column(std::uint64_t column) {
    program_.push_back(DW_LNS_SET_COLUMN);
    append_uleb(column);
}

void LineProgramEncoder::emit_negate_stmt() {
    program_.push_back(DW_LNS_NEGATE_STMT);
}

void LineProgramEncoder::emit_set_basic_block() {
    program_.push_back(DW_LNS_SET_BASIC_BLOCK);
}

void LineProgramEncoder::emit_const_add_pc() {
    program_.push_back(DW_LNS_CONST_ADD_PC);
}

void LineProgramEncoder::emit_fixed_advance_pc(std::uint16_t address_delta) {
    program_.push_back(DW_LNS_FIXED_ADVANCE_PC);
    write_fixed(program_, address_delta, 2, endian_);
}

void LineProgramEncoder::emit_set_prologue_end() {
    program_.push_back(DW_LNS_SET_PROLOGUE_END);
}

void LineProgramEncoder::emit_set_epilogue_begin() {
    program_.push_back(DW_LNS_SET_EPILOGUE_BEGIN);
}

void LineProgramEncoder::emit_set_isa(std::uint64_t isa) {
    program_.push_back(DW_LNS_SET_ISA);
    append_uleb(isa);
}

std::uint8_t LineProgramEncoder::encode_special_opcode(
    int line_delta, std::uint64_t operation_advance) const {
    const int residue = line_delta - static_cast<int>(header_.line_base);
    if (residue < 0 ||
        residue >= static_cast<int>(header_.line_range)) {
        throw DwarfLineError("special opcode line delta is outside line_base/line_range");
    }
    const std::uint64_t adjusted =
        static_cast<std::uint64_t>(residue) +
        static_cast<std::uint64_t>(header_.line_range) * operation_advance;
    const std::uint64_t maximum_adjusted =
        255U - static_cast<std::uint64_t>(header_.opcode_base);
    if (adjusted > maximum_adjusted) {
        throw DwarfLineError("special opcode advance does not fit in one byte");
    }
    const std::uint64_t opcode =
        static_cast<std::uint64_t>(header_.opcode_base) + adjusted;
    return static_cast<std::uint8_t>(opcode);
}

void LineProgramEncoder::emit_special(int line_delta,
                                      std::uint64_t operation_advance) {
    program_.push_back(encode_special_opcode(line_delta, operation_advance));
}

void LineProgramEncoder::emit_raw_special(std::uint8_t opcode) {
    if (opcode < header_.opcode_base) {
        throw DwarfLineError("raw opcode is not a special opcode");
    }
    program_.push_back(opcode);
}

void LineProgramEncoder::append_fixed(std::vector<std::uint8_t>& output,
                                      std::uint64_t value,
                                      std::size_t byte_count) const {
    write_fixed(output, value, byte_count, endian_);
}

void LineProgramEncoder::append_extended(
    std::uint8_t extended_opcode,
    const std::vector<std::uint8_t>& arguments) {
    program_.push_back(0);
    std::vector<std::uint8_t> payload;
    payload.push_back(extended_opcode);
    payload.insert(payload.end(), arguments.begin(), arguments.end());
    write_uleb(program_, static_cast<std::uint64_t>(payload.size()));
    program_.insert(program_.end(), payload.begin(), payload.end());
}

void LineProgramEncoder::emit_set_address(std::uint64_t address) {
    std::vector<std::uint8_t> arguments;
    write_fixed(arguments, address, header_.address_size, endian_);
    append_extended(DW_LNE_SET_ADDRESS, arguments);
}

void LineProgramEncoder::emit_set_discriminator(std::uint64_t discriminator) {
    std::vector<std::uint8_t> arguments = encode_uleb128(discriminator);
    append_extended(DW_LNE_SET_DISCRIMINATOR, arguments);
}

void LineProgramEncoder::emit_end_sequence() {
    append_extended(DW_LNE_END_SEQUENCE, {});
}

void LineProgramEncoder::append_header_form(
    std::vector<std::uint8_t>& output, const FormatDescriptor& descriptor,
    const DirectoryEntry* directory, const FileEntry* file) const {
    const std::vector<FormField>* fields =
        directory != nullptr ? &directory->fields : &file->fields;
    const FormField* matching = nullptr;
    for (const FormField& field : *fields) {
        if (field.content_type == descriptor.content_type) {
            matching = &field;
            break;
        }
    }

    FormValue value;
    value.form = descriptor.form;
    if (matching != nullptr) {
        value = matching->value;
        value.form = descriptor.form;
    } else if (descriptor.content_type == DW_LNCT_PATH) {
        value.form = DwForm::String;
        value.string_value = directory != nullptr ? directory->path : file->path;
    } else if (descriptor.content_type == DW_LNCT_DIRECTORY_INDEX) {
        value.uvalue = file != nullptr ? file->directory_index : 0;
    } else if (descriptor.content_type == DW_LNCT_TIMESTAMP) {
        value.uvalue = file != nullptr ? file->timestamp : 0;
    } else if (descriptor.content_type == DW_LNCT_SIZE) {
        value.uvalue = file != nullptr ? file->size : 0;
    } else if (descriptor.content_type == DW_LNCT_MD5) {
        value.form = DwForm::Data16;
        if (file != nullptr) {
            value.data16 = file->md5;
            if (file->has_md5) {
                value.bytes.assign(file->md5.begin(), file->md5.end());
            }
        }
    } else {
        throw DwarfLineError("cannot encode an unspecified header content field");
    }

    append_form_value(output, value, descriptor.form, header_, endian_);
}

std::vector<std::uint8_t> LineProgramEncoder::build_header() const {
    if (header_.minimum_instruction_length == 0 ||
        header_.maximum_operations_per_instruction == 0 ||
        header_.line_range == 0 || header_.opcode_base == 0 ||
        header_.address_size == 0 || header_.address_size > 8) {
        throw DwarfLineError("invalid line header parameters");
    }
    const std::size_t expected_lengths =
        static_cast<std::size_t>(header_.opcode_base) - 1U;
    if (header_.standard_opcode_lengths.size() != expected_lengths) {
        throw DwarfLineError("standard opcode length table size is inconsistent");
    }

    std::vector<std::uint8_t> content;
    content.reserve(256);
    content.push_back(header_.minimum_instruction_length);
    content.push_back(header_.maximum_operations_per_instruction);
    content.push_back(header_.default_is_stmt);
    content.push_back(static_cast<std::uint8_t>(header_.line_base));
    content.push_back(header_.line_range);
    content.push_back(header_.opcode_base);
    content.insert(content.end(), header_.standard_opcode_lengths.begin(),
                   header_.standard_opcode_lengths.end());

    write_uleb(content, header_.directory_format.size());
    for (const FormatDescriptor& descriptor : header_.directory_format) {
        write_uleb(content, descriptor.content_type);
        write_uleb(content, static_cast<std::uint64_t>(
                                 static_cast<std::uint8_t>(descriptor.form)));
    }
    write_uleb(content, header_.directories.size());
    for (const DirectoryEntry& directory : header_.directories) {
        for (const FormatDescriptor& descriptor : header_.directory_format) {
            append_header_form(content, descriptor, &directory, nullptr);
        }
    }

    write_uleb(content, header_.file_format.size());
    for (const FormatDescriptor& descriptor : header_.file_format) {
        write_uleb(content, descriptor.content_type);
        write_uleb(content, static_cast<std::uint64_t>(
                                 static_cast<std::uint8_t>(descriptor.form)));
    }
    write_uleb(content, header_.files.size());
    for (const FileEntry& file : header_.files) {
        for (const FormatDescriptor& descriptor : header_.file_format) {
            append_header_form(content, descriptor, nullptr, &file);
        }
    }

    return content;
}

std::vector<std::uint8_t> LineProgramEncoder::finish() {
    const std::vector<std::uint8_t> header_content = build_header();
    std::vector<std::uint8_t> output;

    const bool dwarf64 = header_.dwarf64;
    if (dwarf64) {
        write_fixed(output, 0xFFFFFFFFU, 4, endian_);
        const std::size_t length_patch = output.size();
        write_fixed(output, 0, 8, endian_);
        const std::size_t body_start = output.size();

        write_fixed(output, header_.version, 2, endian_);
        output.push_back(header_.address_size);
        output.push_back(header_.segment_selector_size);
        write_fixed(output, header_content.size(), 8, endian_);
        output.insert(output.end(), header_content.begin(), header_content.end());
        output.insert(output.end(), program_.begin(), program_.end());

        const std::uint64_t unit_length =
            static_cast<std::uint64_t>(output.size() - body_start);
        patch_fixed(output, length_patch, unit_length, 8, endian_);
    } else {
        const std::size_t length_patch = output.size();
        write_fixed(output, 0, 4, endian_);
        const std::size_t body_start = output.size();

        write_fixed(output, header_.version, 2, endian_);
        output.push_back(header_.address_size);
        output.push_back(header_.segment_selector_size);
        if (header_content.size() > std::numeric_limits<std::uint32_t>::max()) {
            throw DwarfLineError("32-bit DWARF header is too large");
        }
        write_fixed(output, header_content.size(), 4, endian_);
        output.insert(output.end(), header_content.begin(), header_content.end());
        output.insert(output.end(), program_.begin(), program_.end());

        const std::uint64_t unit_length =
            static_cast<std::uint64_t>(output.size() - body_start);
        if (unit_length > std::numeric_limits<std::uint32_t>::max()) {
            throw DwarfLineError("32-bit DWARF unit length is too large");
        }
        patch_fixed(output, length_patch, unit_length, 4, endian_);
    }

    return output;
}

}  // namespace dwarf_line
