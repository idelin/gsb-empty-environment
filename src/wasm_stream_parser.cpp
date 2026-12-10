#include "wasm_stream/wasm_stream_parser.hpp"

#include <array>
#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

namespace wasm_stream {

std::string_view error_code_name(ErrorCode code) {
    switch (code) {
        case ErrorCode::None: return "none";
        case ErrorCode::TruncatedHeader: return "truncated_header";
        case ErrorCode::InvalidMagic: return "invalid_magic";
        case ErrorCode::UnsupportedVersion: return "unsupported_version";
        case ErrorCode::TruncatedSectionHeader: return "truncated_section_header";
        case ErrorCode::InvalidSectionId: return "invalid_section_id";
        case ErrorCode::SectionOrder: return "section_order";
        case ErrorCode::DuplicateSection: return "duplicate_section";
        case ErrorCode::TruncatedLeb128: return "truncated_leb128";
        case ErrorCode::Leb128TooLong: return "leb128_too_long";
        case ErrorCode::Leb128Overflow: return "leb128_overflow";
        case ErrorCode::Leb128NonCanonical: return "leb128_non_canonical";
        case ErrorCode::SectionBudgetOverflow: return "section_budget_overflow";
        case ErrorCode::TruncatedSectionPayload: return "truncated_section_payload";
        case ErrorCode::UnexpectedTrailingBytes: return "unexpected_trailing_bytes";
        case ErrorCode::InvalidTypeForm: return "invalid_type_form";
        case ErrorCode::InvalidValueType: return "invalid_value_type";
        case ErrorCode::InvalidLimitsFlags: return "invalid_limits_flags";
        case ErrorCode::InvalidImportKind: return "invalid_import_kind";
        case ErrorCode::InvalidExportKind: return "invalid_export_kind";
        case ErrorCode::InvalidMutability: return "invalid_mutability";
        case ErrorCode::TruncatedString: return "truncated_string";
        case ErrorCode::InvalidUtf8: return "invalid_utf8";
        case ErrorCode::MalformedExpression: return "malformed_expression";
        case ErrorCode::UnsupportedSection: return "unsupported_section";
        case ErrorCode::ParserFailed: return "parser_failed";
    }
    return "unknown";
}

namespace {

constexpr std::array<std::uint8_t, 8> kWebAssemblyHeader = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};

enum class LebKind { Unsigned32, Signed32, Signed64 };

struct LebDecoder {
    std::array<std::uint8_t, 10> bytes{};
    std::uint8_t count = 0;
    std::uint64_t bits = 0;
    std::size_t start = 0;
    bool active = false;

    void begin(std::size_t offset) {
        bytes.fill(0);
        count = 0;
        bits = 0;
        start = offset;
        active = true;
    }
};

struct LebAdvance {
    enum class Status { NeedMore, Ok, Error };
    Status status = Status::NeedMore;
    ErrorCode code = ErrorCode::None;
    std::size_t error_offset = 0;
    std::uint64_t unsigned_value = 0;
    std::int64_t signed_value = 0;
};

int minimal_unsigned32_bytes(std::uint32_t value) {
    for (int length = 1; length < 5; ++length) {
        const std::uint64_t limit = (std::uint64_t{1} << (7 * length)) - 1;
        if (static_cast<std::uint64_t>(value) <= limit) {
            return length;
        }
    }
    return 5;
}

int minimal_signed32_bytes(std::int32_t value) {
    const std::int64_t current = static_cast<std::int64_t>(value);
    for (int length = 1; length < 5; ++length) {
        const std::int64_t bound = std::int64_t{1} << (7 * length - 1);
        if (current >= -bound && current <= bound - 1) {
            return length;
        }
    }
    return 5;
}

int minimal_signed64_bytes(std::int64_t value) {
    for (int length = 1; length < 10; ++length) {
        const std::int64_t bound = std::int64_t{1} << (7 * length - 1);
        if (value >= -bound && value <= bound - 1) {
            return length;
        }
    }
    return 10;
}

LebAdvance advance_leb(LebDecoder& decoder, std::uint8_t byte, std::size_t offset,
                       LebKind kind) {
    if (!decoder.active) {
        decoder.begin(offset);
    }

    const int max_bytes = kind == LebKind::Signed64 ? 10 : 5;
    if (decoder.count >= max_bytes) {
        return {LebAdvance::Status::Error, ErrorCode::Leb128TooLong, offset};
    }

    const int index = decoder.count;
    decoder.bytes[index] = byte;
    ++decoder.count;

    const std::uint64_t payload = static_cast<std::uint64_t>(byte & 0x7F);
    if (index < 9) {
        decoder.bits |= payload << (7 * index);
    } else {
        decoder.bits |= (payload & std::uint64_t{1}) << 63;
    }

    if ((byte & 0x80) != 0) {
        if (decoder.count == max_bytes) {
            return {LebAdvance::Status::Error, ErrorCode::Leb128TooLong, offset};
        }
        return {};
    }

    decoder.active = false;
    LebAdvance result;
    result.status = LebAdvance::Status::Ok;

    if (kind == LebKind::Unsigned32) {
        const std::uint64_t value = decoder.bits;
        if (value > std::numeric_limits<std::uint32_t>::max()) {
            return {LebAdvance::Status::Error, ErrorCode::Leb128Overflow, decoder.start};
        }
        const std::uint32_t decoded = static_cast<std::uint32_t>(value);
        if (static_cast<int>(decoder.count) != minimal_unsigned32_bytes(decoded)) {
            return {LebAdvance::Status::Error, ErrorCode::Leb128NonCanonical, decoder.start};
        }
        result.unsigned_value = decoded;
        return result;
    }

    if (kind == LebKind::Signed32) {
        const int length = decoder.count;
        std::uint64_t extended = decoder.bits;
        const int sign_bit = 7 * length - 1;
        if ((decoder.bits & (std::uint64_t{1} << sign_bit)) != 0) {
            extended |= ~((std::uint64_t{1} << (7 * length)) - 1);
        }
        const std::int64_t decoded64 = static_cast<std::int64_t>(extended);
        if (decoded64 < std::numeric_limits<std::int32_t>::min() ||
            decoded64 > std::numeric_limits<std::int32_t>::max()) {
            return {LebAdvance::Status::Error, ErrorCode::Leb128Overflow, decoder.start};
        }
        const std::int32_t decoded = static_cast<std::int32_t>(decoded64);
        if (length != minimal_signed32_bytes(decoded)) {
            return {LebAdvance::Status::Error, ErrorCode::Leb128NonCanonical, decoder.start};
        }
        result.signed_value = decoded64;
        return result;
    }

    const int length = decoder.count;
    if (length == 10) {
        const std::uint8_t final_payload = decoder.bytes[9] & 0x7F;
        if (final_payload != 0x00 && final_payload != 0x7F) {
            return {LebAdvance::Status::Error, ErrorCode::Leb128Overflow, decoder.start};
        }
    } else {
        const int sign_bit = 7 * length - 1;
        if ((decoder.bits & (std::uint64_t{1} << sign_bit)) != 0) {
            decoder.bits |= ~((std::uint64_t{1} << (7 * length)) - 1);
        }
    }

    const std::int64_t decoded = static_cast<std::int64_t>(decoder.bits);
    if (length != minimal_signed64_bytes(decoded)) {
        return {LebAdvance::Status::Error, ErrorCode::Leb128NonCanonical, decoder.start};
    }
    result.signed_value = decoded;
    return result;
}

bool is_numeric_value_type(std::uint8_t type) {
    return type == static_cast<std::uint8_t>(ValueTypeCode::I32) ||
           type == static_cast<std::uint8_t>(ValueTypeCode::I64) ||
           type == static_cast<std::uint8_t>(ValueTypeCode::F32) ||
           type == static_cast<std::uint8_t>(ValueTypeCode::F64);
}

bool is_utf8(std::string_view text) {
    std::size_t index = 0;
    while (index < text.size()) {
        const auto byte = static_cast<std::uint8_t>(text[index]);
        if (byte < 0x80) {
            ++index;
            continue;
        }

        std::size_t extra = 0;
        std::uint32_t codepoint = 0;
        if ((byte & 0xE0) == 0xC0) {
            if (byte < 0xC2) return false;
            extra = 1;
            codepoint = byte & 0x1F;
        } else if ((byte & 0xF0) == 0xE0) {
            extra = 2;
            codepoint = byte & 0x0F;
        } else if ((byte & 0xF8) == 0xF0) {
            extra = 3;
            codepoint = byte & 0x07;
        } else {
            return false;
        }

        if (index + extra >= text.size()) return false;
        for (std::size_t offset = 1; offset <= extra; ++offset) {
            const auto continuation = static_cast<std::uint8_t>(text[index + offset]);
            if ((continuation & 0xC0) != 0x80) return false;
            codepoint = (codepoint << 6) | (continuation & 0x3F);
        }

        if (extra == 2 && codepoint < 0x800) return false;
        if (extra == 3 && codepoint < 0x10000) return false;
        if (codepoint > 0x10FFFF || (codepoint >= 0xD800 && codepoint <= 0xDFFF)) {
            return false;
        }
        index += extra + 1;
    }
    return true;
}

}  // namespace

struct WasmStreamParser::State {
    enum class TopPhase { Header, SectionId, SectionSize, Payload };

    enum class PayloadPhase {
        None,
        Done,
        CustomNameLength,
        StringBytes,
        CustomSkip,
        TypeCount,
        TypeForm,
        TypeParamCount,
        TypeParamType,
        TypeResultCount,
        TypeResultType,
        ImportCount,
        ImportModuleLength,
        ImportFieldLength,
        ImportKind,
        ImportFuncType,
        ImportGlobalType,
        ImportGlobalMut,
        TableCount,
        TableElem,
        LimitsFlags,
        LimitsMin,
        LimitsMax,
        MemoryCount,
        MemoryLimitsFlags,
        GlobalCount,
        GlobalType,
        GlobalMut,
        GlobalExpr,
        ExportCount,
        ExportNameLength,
        ExportKind,
        ExportIndex,
        FunctionCount,
        FunctionType,
        StartIndex,
        ElementCount,
        ElementExpr,
        ElementIndexCount,
        ElementIndex,
        CodeCount,
        CodeBodySize,
        CodeLocalCount,
        CodeLocalGroupCount,
        CodeLocalType,
        CodeInstructions,
        DataCount,
        DataExpr,
        DataLength,
        DataSkip
    };

    enum class StringTarget { None, Custom, ImportModule, ImportField, Export };
    enum class LimitsTarget { None, ImportTable, ImportMemory, Table, Memory };
    enum class ExpressionPhase { Opcode, I32, I64, Fixed32, Fixed64, GlobalGet };

    std::vector<Event> events;
    std::optional<ParseError> error;
    std::uint64_t sequence = 0;
    std::size_t offset = 0;
    bool failed = false;

    TopPhase top = TopPhase::Header;
    std::array<std::uint8_t, 8> header{};
    std::size_t header_count = 0;

    LebDecoder leb;
    std::uint8_t section_id = 0;
    std::size_t section_id_offset = 0;
    SectionInfo current_section;
    std::size_t payload_remaining = 0;
    std::size_t section_end = 0;
    bool seen_known_section[12]{};
    std::uint8_t last_known_section_id = 0;
    std::uint32_t imported_function_count = 0;

    PayloadPhase phase = PayloadPhase::None;
    std::uint32_t count = 0;
    std::uint32_t index = 0;
    std::size_t entry_start = 0;

    std::uint32_t list_count = 0;
    std::uint32_t list_index = 0;
    std::vector<std::uint8_t> value_types;
    std::vector<std::uint32_t> indices;
    std::vector<CodeLocalGroupInfo> local_groups;

    std::string name;
    StringTarget string_target = StringTarget::None;
    std::size_t string_field_start = 0;
    std::size_t string_data_start = 0;
    std::size_t string_remaining = 0;
    std::size_t skip_remaining = 0;

    TypeSignatureInfo type_signature;
    ImportInfo import_info;
    ExportInfo export_info;
    LimitsInfo limits;
    LimitsTarget limits_target = LimitsTarget::None;
    std::uint8_t element_type = 0;
    std::uint8_t value_type = 0;
    std::uint8_t mutability = 0;
    std::size_t entry_header_end = 0;

    ExpressionPhase expression_phase = ExpressionPhase::Opcode;
    std::size_t expression_start = 0;
    std::int64_t expression_value = 0;
    std::uint8_t fixed_remaining = 0;

    std::size_t element_header_end = 0;

    std::uint32_t body_size = 0;
    std::size_t code_entry_start = 0;
    std::size_t code_header_end = 0;
    std::size_t body_content_start = 0;
    std::size_t body_end = 0;
    std::size_t body_remaining = 0;
    std::uint32_t code_local_decl_count = 0;
    std::uint32_t code_local_groups_seen = 0;
    std::uint32_t code_current_group_count = 0;

    std::uint32_t data_size = 0;
    std::size_t data_content_start = 0;
    std::size_t data_end = 0;
};

namespace {

using State = WasmStreamParser::State;

Event& append_event(State& state, EventKind kind, std::size_t offset,
                   std::size_t end_offset) {
    Event event;
    event.sequence = state.sequence++;
    event.kind = kind;
    event.offset = offset;
    event.end_offset = end_offset;
    state.events.push_back(std::move(event));
    return state.events.back();
}

void set_error(State& state, ErrorCode code, std::size_t offset, std::size_t end_offset,
               std::string message) {
    if (state.failed) return;
    state.failed = true;
    state.error = ParseError{code, offset, end_offset, std::move(message)};
}

Event& append_entry_event(State& state, std::uint8_t section_id, std::uint32_t index,
                          std::size_t start, std::size_t end) {
    Event& event = append_event(state, EventKind::Entry, start, end);
    event.section_id = section_id;
    event.index = index;
    event.entry.section_id = section_id;
    event.entry.index = index;
    event.entry.start_offset = start;
    event.entry.end_offset = end;
    return event;
}

void append_count_event(State& state, std::uint32_t count, std::size_t leb_start) {
    Event& event = append_event(state, EventKind::SectionCount, leb_start, state.offset);
    event.section_id = state.section_id;
    event.count = count;
    event.value = count;
}

void advance_vector_entry(State& state, State::PayloadPhase next_phase) {
    ++state.index;
    if (state.index == state.count) {
        state.phase = State::PayloadPhase::Done;
    } else {
        state.entry_start = state.offset;
        state.phase = next_phase;
    }
}

bool complete_string(State& state);
bool complete_limits(State& state);
bool complete_expression(State& state, std::size_t end_offset);
bool complete_element_entry(State& state);
bool finish_data_skip(State& state);
bool finish_code_body(State& state);
bool dispatch_payload(State& state, std::uint8_t byte, std::size_t offset);
bool complete_section(State& state);

bool complete_string(State& state) {
    if (state.string_target == State::StringTarget::Custom) {
        Event& event = append_event(state, EventKind::CustomName,
                                    state.string_data_start, state.offset);
        event.section_id = 0;
        event.name = state.name;
        event.value = static_cast<std::uint32_t>(state.name.size());
        state.name.clear();
        state.string_target = State::StringTarget::None;
        state.phase = State::PayloadPhase::CustomSkip;
        state.skip_remaining = state.payload_remaining;
        if (state.skip_remaining == 0) {
            state.phase = State::PayloadPhase::Done;
        }
        return true;
    }

    if (state.string_target == State::StringTarget::ImportModule) {
        state.import_info.module_name = state.name;
        state.name.clear();
        state.string_target = State::StringTarget::None;
        state.phase = State::PayloadPhase::ImportFieldLength;
        return true;
    }

    if (state.string_target == State::StringTarget::ImportField) {
        state.import_info.field_name = state.name;
        state.name.clear();
        state.string_target = State::StringTarget::None;
        state.phase = State::PayloadPhase::ImportKind;
        return true;
    }

    if (state.string_target == State::StringTarget::Export) {
        state.export_info.name = state.name;
        state.name.clear();
        state.string_target = State::StringTarget::None;
        state.phase = State::PayloadPhase::ExportKind;
        return true;
    }

    set_error(state, ErrorCode::ParserFailed, state.offset, state.offset,
              "string completion without target");
    return false;
}

bool emit_import_entry(State& state) {
    Event& event = append_entry_event(state, 2, state.index, state.entry_start, state.offset);
    event.entry.header_end_offset = state.offset;
    event.entry.import = state.import_info;
    if (state.import_info.kind == 0) {
        ++state.imported_function_count;
    }
    state.import_info = ImportInfo{};
    advance_vector_entry(state, State::PayloadPhase::ImportModuleLength);
    return true;
}

bool complete_limits(State& state) {
    const std::size_t end = state.offset;
    if (state.limits_target == State::LimitsTarget::ImportTable) {
        state.import_info.kind = 1;
        state.import_info.element_type = state.element_type;
        state.import_info.limits = state.limits;
        return emit_import_entry(state);
    }
    if (state.limits_target == State::LimitsTarget::ImportMemory) {
        state.import_info.kind = 2;
        state.import_info.limits = state.limits;
        return emit_import_entry(state);
    }
    if (state.limits_target == State::LimitsTarget::Table) {
        Event& event = append_entry_event(state, 4, state.index, state.entry_start, end);
        event.entry.header_end_offset = end;
        event.entry.value_type = state.element_type;
        event.entry.limits = state.limits;
        advance_vector_entry(state, State::PayloadPhase::TableElem);
        return true;
    }
    if (state.limits_target == State::LimitsTarget::Memory) {
        Event& event = append_entry_event(state, 5, state.index, state.entry_start, end);
        event.entry.header_end_offset = end;
        event.entry.limits = state.limits;
        advance_vector_entry(state, State::PayloadPhase::MemoryLimitsFlags);
        return true;
    }
    set_error(state, ErrorCode::ParserFailed, end, end, "limits completion without target");
    return false;
}

bool complete_type_entry(State& state) {
    Event& event = append_entry_event(state, 1, state.index, state.entry_start, state.offset);
    event.entry.header_end_offset = state.offset;
    event.entry.type = state.type_signature;
    event.entry.count = static_cast<std::uint32_t>(state.type_signature.results.size());
    state.type_signature = TypeSignatureInfo{};
    advance_vector_entry(state, State::PayloadPhase::TypeForm);
    return true;
}

bool complete_element_entry(State& state) {
    Event& event = append_entry_event(state, 9, state.index, state.entry_start, state.offset);
    event.entry.header_end_offset = state.element_header_end;
    event.entry.count = state.list_count;
    event.entry.value = static_cast<std::uint32_t>(state.expression_value);
    event.entry.indices = state.indices;
    state.indices.clear();
    advance_vector_entry(state, State::PayloadPhase::ElementExpr);
    return true;
}

bool finish_data_skip(State& state) {
    if (state.index == state.count) {
        state.phase = State::PayloadPhase::Done;
    } else {
        state.entry_start = state.offset;
        state.phase = State::PayloadPhase::DataExpr;
    }
    return true;
}

bool finish_code_body(State& state) {
    Event& event = append_entry_event(state, 10, state.index, state.code_entry_start,
                                      state.body_end);
    event.entry.header_end_offset = state.code_header_end;
    event.entry.body_size = state.body_size;
    event.entry.payload_start_offset = state.body_content_start;
    event.entry.payload_end_offset = state.body_end;
    event.entry.local_groups = state.local_groups;
    state.local_groups.clear();
    ++state.index;
    if (state.index == state.count) {
        state.phase = State::PayloadPhase::Done;
    } else {
        state.phase = State::PayloadPhase::CodeBodySize;
    }
    return true;
}

bool complete_expression(State& state, std::size_t) {
    const std::size_t end = state.offset;
    if (state.phase == State::PayloadPhase::GlobalExpr) {
        Event& event = append_entry_event(state, 6, state.index, state.entry_start, end);
        event.entry.header_end_offset = state.entry_header_end;
        event.entry.payload_start_offset = state.expression_start;
        event.entry.payload_end_offset = end;
        event.entry.value = static_cast<std::uint32_t>(state.expression_value);
        event.entry.value_type = state.value_type;
        event.entry.mutability = state.mutability;
        advance_vector_entry(state, State::PayloadPhase::GlobalType);
        return true;
    }
    if (state.phase == State::PayloadPhase::ElementExpr) {
        state.phase = State::PayloadPhase::ElementIndexCount;
        state.list_count = 0;
        state.list_index = 0;
        state.indices.clear();
        return true;
    }
    if (state.phase == State::PayloadPhase::DataExpr) {
        state.phase = State::PayloadPhase::DataLength;
        return true;
    }
    set_error(state, ErrorCode::MalformedExpression, end, end, "expression outside known section");
    return false;
}

bool handle_expression_byte(State& state, std::uint8_t byte, std::size_t offset) {
    switch (state.expression_phase) {
        case State::ExpressionPhase::Opcode:
            if (byte == 0x0B) {
                state.expression_phase = State::ExpressionPhase::Opcode;
                return complete_expression(state, offset);
            }
            if (byte == 0x41) {
                state.expression_phase = State::ExpressionPhase::I32;
                state.leb.begin(offset);
                return true;
            }
            if (byte == 0x42) {
                state.expression_phase = State::ExpressionPhase::I64;
                state.leb.begin(offset);
                return true;
            }
            if (byte == 0x43) {
                state.expression_phase = State::ExpressionPhase::Fixed32;
                state.fixed_remaining = 4;
                return true;
            }
            if (byte == 0x44) {
                state.expression_phase = State::ExpressionPhase::Fixed64;
                state.fixed_remaining = 8;
                return true;
            }
            if (byte == 0x23) {
                state.expression_phase = State::ExpressionPhase::GlobalGet;
                state.leb.begin(offset);
                return true;
            }
            set_error(state, ErrorCode::MalformedExpression, offset, offset + 1,
                      "unsupported constant-expression opcode");
            return false;

        case State::ExpressionPhase::I32: {
            const LebAdvance advance = advance_leb(state.leb, byte, offset, LebKind::Signed32);
            if (advance.status == LebAdvance::Status::Error) {
                set_error(state, advance.code, advance.error_offset, state.offset,
                          "invalid signed LEB128 in i32.const");
                return false;
            }
            if (advance.status == LebAdvance::Status::Ok) {
                state.expression_value = advance.signed_value;
                state.expression_phase = State::ExpressionPhase::Opcode;
            }
            return true;
        }

        case State::ExpressionPhase::I64: {
            const LebAdvance advance = advance_leb(state.leb, byte, offset, LebKind::Signed64);
            if (advance.status == LebAdvance::Status::Error) {
                set_error(state, advance.code, advance.error_offset, state.offset,
                          "invalid signed LEB128 in i64.const");
                return false;
            }
            if (advance.status == LebAdvance::Status::Ok) {
                state.expression_value = advance.signed_value;
                state.expression_phase = State::ExpressionPhase::Opcode;
            }
            return true;
        }

        case State::ExpressionPhase::GlobalGet: {
            const LebAdvance advance = advance_leb(state.leb, byte, offset, LebKind::Unsigned32);
            if (advance.status == LebAdvance::Status::Error) {
                set_error(state, advance.code, advance.error_offset, state.offset,
                          "invalid LEB128 in global.get");
                return false;
            }
            if (advance.status == LebAdvance::Status::Ok) {
                state.expression_value = static_cast<std::int64_t>(advance.unsigned_value);
                state.expression_phase = State::ExpressionPhase::Opcode;
            }
            return true;
        }

        case State::ExpressionPhase::Fixed32:
        case State::ExpressionPhase::Fixed64:
            --state.fixed_remaining;
            if (state.fixed_remaining == 0) {
                state.expression_phase = State::ExpressionPhase::Opcode;
            }
            return true;
    }
    set_error(state, ErrorCode::MalformedExpression, offset, offset + 1, "bad expression state");
    return false;
}

bool read_payload_leb(State& state, std::uint8_t byte, std::size_t offset, LebKind kind,
                      std::uint64_t& value) {
    const LebAdvance advance = advance_leb(state.leb, byte, offset, kind);
    if (advance.status == LebAdvance::Status::Error) {
        set_error(state, advance.code, advance.error_offset, state.offset,
                  "invalid LEB128 encoding");
        return false;
    }
    if (advance.status == LebAdvance::Status::NeedMore) {
        return true;
    }
    value = advance.unsigned_value;
    return true;
}

bool dispatch_payload(State& state, std::uint8_t byte, std::size_t offset) {
    using Phase = State::PayloadPhase;

    if (state.phase == Phase::Done) {
        set_error(state, ErrorCode::UnexpectedTrailingBytes, offset, offset + 1,
                  "bytes remain after declared section entries");
        return false;
    }

    switch (state.phase) {
        case Phase::Done:
            set_error(state, ErrorCode::UnexpectedTrailingBytes, offset, offset + 1,
                      "bytes remain after declared section entries");
            return false;

        case Phase::CustomNameLength: {
            std::uint64_t length = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, length)) return false;
            if (state.leb.active) return true;
            if (length > state.payload_remaining) {
                set_error(state, ErrorCode::SectionBudgetOverflow, state.leb.start, state.offset,
                          "custom name length exceeds section payload");
                return false;
            }
            state.string_target = State::StringTarget::Custom;
            state.string_field_start = state.leb.start;
            state.string_data_start = state.offset;
            state.name.clear();
            state.string_remaining = static_cast<std::size_t>(length);
            state.phase = Phase::StringBytes;
            if (length == 0) return complete_string(state);
            return true;
        }

        case Phase::StringBytes: {
            state.name.push_back(static_cast<char>(byte));
            --state.string_remaining;
            if (state.string_remaining != 0) return true;
            if (!is_utf8(state.name)) {
                set_error(state, ErrorCode::InvalidUtf8, state.string_data_start, state.offset,
                          "section name is not valid UTF-8");
                return false;
            }
            return complete_string(state);
        }

        case Phase::CustomSkip:
            --state.skip_remaining;
            if (state.skip_remaining == 0) state.phase = Phase::Done;
            return true;

        case Phase::TypeCount: {
            std::uint64_t count = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, count)) return false;
            if (state.leb.active) return true;
            state.count = static_cast<std::uint32_t>(count);
            state.index = 0;
            state.entry_start = state.offset;
            append_count_event(state, state.count, state.leb.start);
            state.phase = state.count == 0 ? Phase::Done : Phase::TypeForm;
            return true;
        }

        case Phase::TypeForm:
            if (byte != 0x60) {
                set_error(state, ErrorCode::InvalidTypeForm, offset, offset + 1,
                          "only WebAssembly function type form 0x60 is supported");
                return false;
            }
            state.type_signature = TypeSignatureInfo{};
            state.type_signature.form = byte;
            state.phase = Phase::TypeParamCount;
            return true;

        case Phase::TypeParamCount: {
            std::uint64_t count = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, count)) return false;
            if (state.leb.active) return true;
            state.type_signature.parameters.clear();
            state.list_count = static_cast<std::uint32_t>(count);
            state.list_index = 0;
            state.phase = state.list_count == 0 ? Phase::TypeResultCount : Phase::TypeParamType;
            return true;
        }

        case Phase::TypeParamType:
            if (!is_numeric_value_type(byte)) {
                set_error(state, ErrorCode::InvalidValueType, offset, offset + 1,
                          "invalid function parameter value type");
                return false;
            }
            state.type_signature.parameters.push_back(byte);
            ++state.list_index;
            if (state.list_index == state.list_count) state.phase = Phase::TypeResultCount;
            return true;

        case Phase::TypeResultCount: {
            std::uint64_t count = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, count)) return false;
            if (state.leb.active) return true;
            state.type_signature.results.clear();
            state.list_count = static_cast<std::uint32_t>(count);
            state.list_index = 0;
            if (state.list_count == 0) return complete_type_entry(state);
            state.phase = Phase::TypeResultType;
            return true;
        }

        case Phase::TypeResultType:
            if (!is_numeric_value_type(byte)) {
                set_error(state, ErrorCode::InvalidValueType, offset, offset + 1,
                          "invalid function result value type");
                return false;
            }
            state.type_signature.results.push_back(byte);
            ++state.list_index;
            if (state.list_index == state.list_count) return complete_type_entry(state);
            return true;

        case Phase::ImportCount: {
            std::uint64_t count = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, count)) return false;
            if (state.leb.active) return true;
            state.count = static_cast<std::uint32_t>(count);
            state.index = 0;
            state.entry_start = state.offset;
            append_count_event(state, state.count, state.leb.start);
            state.phase = state.count == 0 ? Phase::Done : Phase::ImportModuleLength;
            return true;
        }

        case Phase::ImportModuleLength: {
            std::uint64_t length = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, length)) return false;
            if (state.leb.active) return true;
            if (length > state.payload_remaining) {
                set_error(state, ErrorCode::SectionBudgetOverflow, state.leb.start, state.offset,
                          "import module name length exceeds section payload");
                return false;
            }
            state.string_target = State::StringTarget::ImportModule;
            state.string_field_start = state.leb.start;
            state.string_data_start = state.offset;
            state.name.clear();
            state.string_remaining = static_cast<std::size_t>(length);
            state.phase = Phase::StringBytes;
            if (length == 0) return complete_string(state);
            return true;
        }

        case Phase::ImportFieldLength: {
            std::uint64_t length = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, length)) return false;
            if (state.leb.active) return true;
            if (length > state.payload_remaining) {
                set_error(state, ErrorCode::SectionBudgetOverflow, state.leb.start, state.offset,
                          "import field name length exceeds section payload");
                return false;
            }
            state.string_target = State::StringTarget::ImportField;
            state.string_field_start = state.leb.start;
            state.string_data_start = state.offset;
            state.name.clear();
            state.string_remaining = static_cast<std::size_t>(length);
            state.phase = Phase::StringBytes;
            if (length == 0) return complete_string(state);
            return true;
        }

        case Phase::ImportKind:
            if (byte > 3) {
                set_error(state, ErrorCode::InvalidImportKind, offset, offset + 1,
                          "invalid import kind");
                return false;
            }
            state.import_info.kind = byte;
            if (byte == 0) {
                state.phase = Phase::ImportFuncType;
            } else if (byte == 1) {
                state.phase = Phase::TableElem;
            } else if (byte == 2) {
                state.limits = LimitsInfo{};
                state.limits_target = State::LimitsTarget::ImportMemory;
                state.phase = Phase::LimitsFlags;
            } else {
                state.phase = Phase::ImportGlobalType;
            }
            return true;

        case Phase::ImportFuncType: {
            std::uint64_t type_index = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, type_index)) return false;
            if (state.leb.active) return true;
            state.import_info.type_index = static_cast<std::uint32_t>(type_index);
            return emit_import_entry(state);
        }

        case Phase::ImportGlobalType:
            if (!is_numeric_value_type(byte)) {
                set_error(state, ErrorCode::InvalidValueType, offset, offset + 1,
                          "invalid imported global value type");
                return false;
            }
            state.import_info.value_type = byte;
            state.phase = Phase::ImportGlobalMut;
            return true;

        case Phase::ImportGlobalMut:
            if (byte > 1) {
                set_error(state, ErrorCode::InvalidMutability, offset, offset + 1,
                          "invalid global mutability");
                return false;
            }
            state.import_info.mutability = byte;
            return emit_import_entry(state);

        case Phase::TableCount: {
            std::uint64_t count = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, count)) return false;
            if (state.leb.active) return true;
            state.count = static_cast<std::uint32_t>(count);
            state.index = 0;
            state.entry_start = state.offset;
            append_count_event(state, state.count, state.leb.start);
            state.phase = state.count == 0 ? Phase::Done : Phase::TableElem;
            return true;
        }

        case Phase::TableElem:
            if (byte != static_cast<std::uint8_t>(ValueTypeCode::Funcref)) {
                set_error(state, ErrorCode::InvalidValueType, offset, offset + 1,
                          "MVP table element type must be funcref 0x70");
                return false;
            }
            state.element_type = byte;
            state.limits = LimitsInfo{};
            state.limits_target = state.section_id == 4
                                      ? State::LimitsTarget::Table
                                      : State::LimitsTarget::ImportTable;
            state.phase = Phase::LimitsFlags;
            return true;

        case Phase::MemoryCount: {
            std::uint64_t count = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, count)) return false;
            if (state.leb.active) return true;
            state.count = static_cast<std::uint32_t>(count);
            state.index = 0;
            state.entry_start = state.offset;
            append_count_event(state, state.count, state.leb.start);
            state.phase = state.count == 0 ? Phase::Done : Phase::MemoryLimitsFlags;
            return true;
        }

        case Phase::LimitsFlags:
            if ((byte & static_cast<std::uint8_t>(~0x01)) != 0) {
                set_error(state, ErrorCode::InvalidLimitsFlags, offset, offset + 1,
                          "MVP limits flags may only contain the maximum-present bit");
                return false;
            }
            state.limits.flags = byte;
            state.phase = Phase::LimitsMin;
            return true;

        case Phase::LimitsMin: {
            std::uint64_t minimum = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, minimum)) return false;
            if (state.leb.active) return true;
            state.limits.minimum = static_cast<std::uint32_t>(minimum);
            if ((state.limits.flags & 0x01) == 0) return complete_limits(state);
            state.phase = Phase::LimitsMax;
            return true;
        }

        case Phase::LimitsMax: {
            std::uint64_t maximum = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, maximum)) return false;
            if (state.leb.active) return true;
            state.limits.maximum = static_cast<std::uint32_t>(maximum);
            return complete_limits(state);
        }

        case Phase::MemoryLimitsFlags:
            if ((byte & static_cast<std::uint8_t>(~0x01)) != 0) {
                set_error(state, ErrorCode::InvalidLimitsFlags, offset, offset + 1,
                          "MVP memory limits flags may only contain the maximum-present bit");
                return false;
            }
            state.limits = LimitsInfo{};
            state.limits.flags = byte;
            state.limits_target = State::LimitsTarget::Memory;
            state.phase = Phase::LimitsMin;
            return true;

        case Phase::GlobalCount: {
            std::uint64_t count = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, count)) return false;
            if (state.leb.active) return true;
            state.count = static_cast<std::uint32_t>(count);
            state.index = 0;
            state.entry_start = state.offset;
            append_count_event(state, state.count, state.leb.start);
            state.phase = state.count == 0 ? Phase::Done : Phase::GlobalType;
            return true;
        }

        case Phase::GlobalType:
            if (!is_numeric_value_type(byte)) {
                set_error(state, ErrorCode::InvalidValueType, offset, offset + 1,
                          "invalid global value type");
                return false;
            }
            state.value_type = byte;
            state.phase = Phase::GlobalMut;
            return true;

        case Phase::GlobalMut:
            if (byte > 1) {
                set_error(state, ErrorCode::InvalidMutability, offset, offset + 1,
                          "invalid global mutability");
                return false;
            }
            state.mutability = byte;
            state.entry_header_end = state.offset;
            state.expression_phase = State::ExpressionPhase::Opcode;
            state.expression_value = 0;
            state.expression_start = state.offset;
            state.phase = Phase::GlobalExpr;
            return true;

        case Phase::GlobalExpr:
        case Phase::ElementExpr:
        case Phase::DataExpr:
            return handle_expression_byte(state, byte, offset);

        case Phase::ExportCount: {
            std::uint64_t count = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, count)) return false;
            if (state.leb.active) return true;
            state.count = static_cast<std::uint32_t>(count);
            state.index = 0;
            state.entry_start = state.offset;
            append_count_event(state, state.count, state.leb.start);
            state.phase = state.count == 0 ? Phase::Done : Phase::ExportNameLength;
            return true;
        }

        case Phase::ExportNameLength: {
            std::uint64_t length = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, length)) return false;
            if (state.leb.active) return true;
            if (length > state.payload_remaining) {
                set_error(state, ErrorCode::SectionBudgetOverflow, state.leb.start, state.offset,
                          "export name length exceeds section payload");
                return false;
            }
            state.string_target = State::StringTarget::Export;
            state.string_field_start = state.leb.start;
            state.string_data_start = state.offset;
            state.name.clear();
            state.string_remaining = static_cast<std::size_t>(length);
            state.phase = Phase::StringBytes;
            if (length == 0) return complete_string(state);
            return true;
        }

        case Phase::ExportKind:
            if (byte > 3) {
                set_error(state, ErrorCode::InvalidExportKind, offset, offset + 1,
                          "invalid export kind");
                return false;
            }
            state.export_info.kind = byte;
            state.phase = Phase::ExportIndex;
            return true;

        case Phase::ExportIndex: {
            std::uint64_t index = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, index)) return false;
            if (state.leb.active) return true;
            state.export_info.index = static_cast<std::uint32_t>(index);
            Event& event = append_entry_event(state, 7, state.index, state.entry_start, state.offset);
            event.entry.header_end_offset = state.offset;
            event.entry.export_ = state.export_info;
            state.export_info = ExportInfo{};
            advance_vector_entry(state, Phase::ExportNameLength);
            return true;
        }

        case Phase::FunctionCount: {
            std::uint64_t count = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, count)) return false;
            if (state.leb.active) return true;
            state.count = static_cast<std::uint32_t>(count);
            state.index = 0;
            state.entry_start = state.offset;
            append_count_event(state, state.count, state.leb.start);
            state.phase = Phase::FunctionType;
            return true;
        }

        case Phase::FunctionType: {
            std::uint64_t type_index = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, type_index)) return false;
            if (state.leb.active) return true;
            Event& event = append_entry_event(state, 3, state.index, state.entry_start, state.offset);
            event.entry.header_end_offset = state.offset;
            event.entry.value = static_cast<std::uint32_t>(type_index);
            advance_vector_entry(state, Phase::FunctionType);
            return true;
        }

        case Phase::StartIndex: {
            std::uint64_t function_index = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, function_index)) return false;
            if (state.leb.active) return true;
            Event& event = append_entry_event(state, 8, 0, state.leb.start, state.offset);
            event.entry.header_end_offset = state.offset;
            event.entry.value = static_cast<std::uint32_t>(function_index);
            state.phase = Phase::Done;
            return true;
        }

        case Phase::ElementCount: {
            std::uint64_t count = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, count)) return false;
            if (state.leb.active) return true;
            state.count = static_cast<std::uint32_t>(count);
            state.index = 0;
            state.entry_start = state.offset;
            append_count_event(state, state.count, state.leb.start);
            state.expression_phase = State::ExpressionPhase::Opcode;
            state.expression_value = 0;
            state.expression_start = state.offset;
            state.phase = state.count == 0 ? Phase::Done : Phase::ElementExpr;
            return true;
        }

        case Phase::ElementIndexCount: {
            std::uint64_t count = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, count)) return false;
            if (state.leb.active) return true;
            state.list_count = static_cast<std::uint32_t>(count);
            state.list_index = 0;
            state.indices.clear();
            state.element_header_end = state.offset;
            if (state.list_count == 0) return complete_element_entry(state);
            state.phase = Phase::ElementIndex;
            return true;
        }

        case Phase::ElementIndex: {
            std::uint64_t function_index = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, function_index)) return false;
            if (state.leb.active) return true;
            state.indices.push_back(static_cast<std::uint32_t>(function_index));
            ++state.list_index;
            if (state.list_index == state.list_count) return complete_element_entry(state);
            return true;
        }

        case Phase::CodeCount: {
            std::uint64_t count = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, count)) return false;
            if (state.leb.active) return true;
            state.count = static_cast<std::uint32_t>(count);
            state.index = 0;
            state.entry_start = state.offset;
            append_count_event(state, state.count, state.leb.start);
            state.phase = state.count == 0 ? Phase::Done : Phase::CodeBodySize;
            return true;
        }

        case Phase::CodeBodySize: {
            std::uint64_t body_size = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, body_size)) return false;
            if (state.leb.active) return true;
            if (body_size > state.payload_remaining) {
                set_error(state, ErrorCode::SectionBudgetOverflow, state.leb.start, state.offset,
                          "code body size exceeds section payload budget");
                return false;
            }
            if (body_size == 0) {
                set_error(state, ErrorCode::SectionBudgetOverflow, state.leb.start, state.offset,
                          "code body must contain its local declaration count");
                return false;
            }
            state.body_size = static_cast<std::uint32_t>(body_size);
            state.code_entry_start = state.leb.start;
            state.body_content_start = state.offset;
            state.body_end = state.offset + static_cast<std::size_t>(body_size);
            state.body_remaining = static_cast<std::size_t>(body_size);
            state.local_groups.clear();
            state.code_local_decl_count = 0;
            state.code_local_groups_seen = 0;
            state.code_current_group_count = 0;
            state.phase = Phase::CodeLocalCount;
            return true;
        }

        case Phase::CodeLocalCount: {
            std::uint64_t local_group_count = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, local_group_count)) return false;
            if (state.leb.active) return true;
            state.code_local_decl_count = static_cast<std::uint32_t>(local_group_count);
            state.code_local_groups_seen = 0;
            state.local_groups.clear();
            state.code_header_end = state.offset;
            if (state.code_local_decl_count == 0) {
                state.phase = Phase::CodeInstructions;
                state.skip_remaining = state.body_remaining;
                if (state.skip_remaining == 0) return finish_code_body(state);
                return true;
            }
            state.phase = Phase::CodeLocalGroupCount;
            return true;
        }

        case Phase::CodeLocalGroupCount: {
            std::uint64_t group_count = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, group_count)) return false;
            if (state.leb.active) return true;
            state.code_current_group_count = static_cast<std::uint32_t>(group_count);
            state.phase = Phase::CodeLocalType;
            return true;
        }

        case Phase::CodeLocalType:
            if (!is_numeric_value_type(byte)) {
                set_error(state, ErrorCode::InvalidValueType, offset, offset + 1,
                          "invalid code local value type");
                return false;
            }
            state.local_groups.push_back(
                CodeLocalGroupInfo{state.code_current_group_count, byte});
            ++state.code_local_groups_seen;
            state.code_header_end = state.offset;
            if (state.code_local_groups_seen == state.code_local_decl_count) {
                state.phase = Phase::CodeInstructions;
                state.skip_remaining = state.body_remaining;
                if (state.skip_remaining == 0) return finish_code_body(state);
            } else {
                state.phase = Phase::CodeLocalGroupCount;
            }
            return true;

        case Phase::CodeInstructions:
            --state.skip_remaining;
            if (state.skip_remaining == 0) return finish_code_body(state);
            return true;

        case Phase::DataCount: {
            std::uint64_t count = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, count)) return false;
            if (state.leb.active) return true;
            state.count = static_cast<std::uint32_t>(count);
            state.index = 0;
            state.entry_start = state.offset;
            append_count_event(state, state.count, state.leb.start);
            state.expression_phase = State::ExpressionPhase::Opcode;
            state.expression_value = 0;
            state.expression_start = state.offset;
            state.phase = state.count == 0 ? Phase::Done : Phase::DataExpr;
            return true;
        }

        case Phase::DataLength: {
            std::uint64_t length = 0;
            if (!read_payload_leb(state, byte, offset, LebKind::Unsigned32, length)) return false;
            if (state.leb.active) return true;
            if (length > state.payload_remaining) {
                set_error(state, ErrorCode::SectionBudgetOverflow, state.leb.start, state.offset,
                          "data byte length exceeds section payload budget");
                return false;
            }
            state.data_size = static_cast<std::uint32_t>(length);
            state.data_content_start = state.offset;
            state.data_end = state.offset + static_cast<std::size_t>(length);
            Event& event = append_entry_event(state, 11, state.index, state.entry_start,
                                              state.data_end);
            event.entry.header_end_offset = state.offset;
            event.entry.value = static_cast<std::uint32_t>(state.expression_value);
            event.entry.data_size = state.data_size;
            event.entry.payload_start_offset = state.data_content_start;
            event.entry.payload_end_offset = state.data_end;
            ++state.index;
            state.phase = Phase::DataSkip;
            state.skip_remaining = static_cast<std::size_t>(length);
            if (state.skip_remaining == 0) return finish_data_skip(state);
            return true;
        }

        case Phase::DataSkip:
            --state.skip_remaining;
            if (state.skip_remaining == 0) return finish_data_skip(state);
            return true;

        case Phase::None:
            set_error(state, ErrorCode::ParserFailed, offset, offset + 1,
                      "payload byte before section initialization");
            return false;
    }

    set_error(state, ErrorCode::ParserFailed, offset, offset + 1, "unhandled payload phase");
    return false;
}

bool payload_phase_complete(const State& state) {
    return state.phase == State::PayloadPhase::Done;
}

bool complete_section(State& state) {
    if (state.failed) return false;
    if (state.leb.active) {
        set_error(state, ErrorCode::TruncatedLeb128, state.leb.start, state.offset,
                  "truncated LEB128 at section boundary");
        return false;
    }
    if (!payload_phase_complete(state)) {
        ErrorCode code = ErrorCode::TruncatedSectionPayload;
        if (state.section_id != 0 && state.index < state.count) {
            code = ErrorCode::SectionBudgetOverflow;
        }
        set_error(state, code, state.entry_start, state.section_end,
                  "section payload ended before its declared structure was complete");
        return false;
    }

    Event& event = append_event(state, EventKind::SectionEnd, state.section_end, state.section_end);
    event.section_id = state.section_id;
    event.count = state.count;
    event.section = state.current_section;
    state.top = State::TopPhase::SectionId;
    state.phase = State::PayloadPhase::None;
    return true;
}

bool accept_header_byte(State& state, std::uint8_t byte, std::size_t offset) {
    if (state.header_count >= kWebAssemblyHeader.size()) {
        set_error(state, ErrorCode::ParserFailed, offset, offset + 1, "header overflow");
        return false;
    }
    state.header[state.header_count] = byte;
    if (byte != kWebAssemblyHeader[state.header_count]) {
        const bool magic_error = state.header_count < 4;
        set_error(state,
                  magic_error ? ErrorCode::InvalidMagic : ErrorCode::UnsupportedVersion,
                  offset, offset + 1,
                  magic_error ? "invalid WebAssembly magic number"
                              : "unsupported WebAssembly binary version (expected 1)");
        return false;
    }
    ++state.header_count;
    if (state.header_count == kWebAssemblyHeader.size()) {
        Event& event = append_event(state, EventKind::ModuleHeader, 0, 8);
        event.module_header.version = 1;
        event.module_header.magic_offset = 0;
        event.module_header.version_offset = 4;
        event.module_header.end_offset = 8;
        state.top = State::TopPhase::SectionId;
    }
    return true;
}

bool accept_section_id_byte(State& state, std::uint8_t byte, std::size_t offset) {
    state.section_id = byte;
    state.section_id_offset = offset;

    if (byte > 11) {
        set_error(state, ErrorCode::UnsupportedSection, offset, offset + 1,
                  "section id is outside the MVP + Multi-Value section set");
        return false;
    }
    if (byte != 0) {
        if (state.seen_known_section[byte]) {
            set_error(state, ErrorCode::DuplicateSection, offset, offset + 1,
                      "known WebAssembly section appears more than once");
            return false;
        }
        if (byte < state.last_known_section_id) {
            set_error(state, ErrorCode::SectionOrder, offset, offset + 1,
                      "known section ids must be non-decreasing; custom section 0 may appear anywhere");
            return false;
        }
        state.last_known_section_id = byte;
        state.seen_known_section[byte] = true;
    }

    state.leb.begin(offset);
    state.top = State::TopPhase::SectionSize;
    return true;
}

bool accept_section_size_byte(State& state, std::uint8_t byte, std::size_t offset) {
    const LebAdvance advance = advance_leb(state.leb, byte, offset, LebKind::Unsigned32);
    if (advance.status == LebAdvance::Status::Error) {
        set_error(state, advance.code, advance.error_offset, state.offset,
                  "invalid section size LEB128");
        return false;
    }
    if (advance.status == LebAdvance::Status::NeedMore) return true;

    const std::uint32_t size = static_cast<std::uint32_t>(advance.unsigned_value);
    state.current_section = SectionInfo{};
    state.current_section.id = state.section_id;
    state.current_section.id_offset = state.section_id_offset;
    state.current_section.size_offset = state.leb.start;
    state.current_section.size_encoding_length = state.leb.count;
    state.current_section.declared_size = size;
    state.current_section.payload_offset = state.offset;
    state.current_section.end_offset = state.offset + static_cast<std::size_t>(size);
    state.section_id_offset = state.section_id_offset;
    state.payload_remaining = size;
    state.section_end = state.current_section.end_offset;

    Event& header_event = append_event(state, EventKind::SectionHeader,
                                       state.section_id_offset, state.section_end);
    header_event.section_id = state.section_id;
    header_event.section = state.current_section;

    state.count = 0;
    state.index = 0;
    state.entry_start = state.current_section.payload_offset;
    state.phase = State::PayloadPhase::None;
    state.string_target = State::StringTarget::None;
    state.limits_target = State::LimitsTarget::None;
    state.expression_phase = State::ExpressionPhase::Opcode;
    state.local_groups.clear();
    state.indices.clear();
    state.value_types.clear();
    state.name.clear();

    switch (state.section_id) {
        case 0: state.phase = State::PayloadPhase::CustomNameLength; break;
        case 1: state.phase = State::PayloadPhase::TypeCount; break;
        case 2: state.phase = State::PayloadPhase::ImportCount; break;
        case 3: state.phase = State::PayloadPhase::FunctionCount; break;
        case 4: state.phase = State::PayloadPhase::TableCount; break;
        case 5: state.phase = State::PayloadPhase::MemoryCount; break;
        case 6: state.phase = State::PayloadPhase::GlobalCount; break;
        case 7: state.phase = State::PayloadPhase::ExportCount; break;
        case 8: state.phase = State::PayloadPhase::StartIndex; break;
        case 9: state.phase = State::PayloadPhase::ElementCount; break;
        case 10: state.phase = State::PayloadPhase::CodeCount; break;
        case 11: state.phase = State::PayloadPhase::DataCount; break;
        default:
            set_error(state, ErrorCode::UnsupportedSection, state.section_id_offset,
                      state.section_id_offset + 1, "unsupported section id");
            return false;
    }

    state.top = State::TopPhase::Payload;
    if (state.payload_remaining == 0) {
        return complete_section(state);
    }
    return true;
}

bool accept_payload_byte(State& state, std::uint8_t byte, std::size_t offset) {
    const State::PayloadPhase previous_phase = state.phase;
    const bool code_body_byte =
        state.section_id == 10 &&
        (previous_phase == State::PayloadPhase::CodeLocalCount ||
         previous_phase == State::PayloadPhase::CodeLocalGroupCount ||
         previous_phase == State::PayloadPhase::CodeLocalType ||
         previous_phase == State::PayloadPhase::CodeInstructions);

    --state.payload_remaining;
    if (code_body_byte) {
        --state.body_remaining;
    }

    if (!dispatch_payload(state, byte, offset)) return false;
    if (state.failed) return false;

    if (state.section_id == 10 && state.body_remaining == 0 &&
        (state.phase == State::PayloadPhase::CodeLocalCount ||
         state.phase == State::PayloadPhase::CodeLocalGroupCount ||
         state.phase == State::PayloadPhase::CodeLocalType)) {
        set_error(state, ErrorCode::SectionBudgetOverflow, state.code_entry_start,
                  state.body_end, "code local declaration exceeds its body budget");
        return false;
    }

    if (state.payload_remaining == 0) {
        return complete_section(state);
    }
    return true;
}

bool accept_byte(State& state, std::uint8_t byte, std::size_t offset) {
    switch (state.top) {
        case State::TopPhase::Header:
            return accept_header_byte(state, byte, offset);
        case State::TopPhase::SectionId:
            return accept_section_id_byte(state, byte, offset);
        case State::TopPhase::SectionSize:
            return accept_section_size_byte(state, byte, offset);
        case State::TopPhase::Payload:
            return accept_payload_byte(state, byte, offset);
    }
    set_error(state, ErrorCode::ParserFailed, offset, offset + 1, "unknown parser phase");
    return false;
}

}  // namespace

WasmStreamParser::WasmStreamParser() : state_(new State()) {}

WasmStreamParser::~WasmStreamParser() {
    delete state_;
}

WasmStreamParser::WasmStreamParser(WasmStreamParser&& other) noexcept : state_(other.state_) {
    other.state_ = nullptr;
}

WasmStreamParser& WasmStreamParser::operator=(WasmStreamParser&& other) noexcept {
    if (this != &other) {
        delete state_;
        state_ = other.state_;
        other.state_ = nullptr;
    }
    return *this;
}

FeedResult WasmStreamParser::feed(std::span<const std::uint8_t> chunk) {
    return feed(chunk.data(), chunk.size());
}

FeedResult WasmStreamParser::feed(const void* data, std::size_t size) {
    FeedResult result;
    if (state_ == nullptr) {
        result.error = ParseError{ErrorCode::ParserFailed, 0, 0, "moved-from parser"};
        return result;
    }

    State& state = *state_;
    if (state.failed) {
        result.error = state.error;
        return result;
    }

    state.events.clear();
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    for (std::size_t index = 0; index < size; ++index) {
        const std::size_t offset = state.offset++;
        if (!accept_byte(state, bytes[index], offset)) {
            break;
        }
    }

    result.events = std::move(state.events);
    result.error = state.error;
    return result;
}

FeedResult WasmStreamParser::finish() {
    FeedResult result;
    if (state_ == nullptr) {
        result.error = ParseError{ErrorCode::ParserFailed, 0, 0, "moved-from parser"};
        return result;
    }

    State& state = *state_;
    if (state.failed) {
        result.error = state.error;
        return result;
    }

    state.events.clear();
    if (state.top == State::TopPhase::Header && state.header_count < 8) {
        set_error(state, ErrorCode::TruncatedHeader, state.offset, 8,
                  "truncated 8-byte WebAssembly header");
    } else if (state.top == State::TopPhase::SectionSize) {
        set_error(state, ErrorCode::TruncatedLeb128, state.leb.start, state.offset,
                  "truncated section size LEB128");
    } else if (state.top == State::TopPhase::Payload && state.payload_remaining > 0) {
        if (state.leb.active) {
            set_error(state, ErrorCode::TruncatedLeb128, state.leb.start, state.offset,
                      "truncated LEB128 inside section payload");
        } else {
            set_error(state, ErrorCode::TruncatedSectionPayload, state.offset,
                      state.section_end, "truncated section payload");
        }
    } else if (state.top == State::TopPhase::Header) {
        set_error(state, ErrorCode::TruncatedHeader, state.offset, 8,
                  "truncated WebAssembly header");
    } else {
        Event& event = append_event(state, EventKind::StreamEnd, state.offset, state.offset);
        event.section_id = 0xFF;
    }

    result.events = std::move(state.events);
    result.error = state.error;
    return result;
}

const std::optional<ParseError>& WasmStreamParser::error() const noexcept {
    static const std::optional<ParseError> empty;
    return state_ ? state_->error : empty;
}

bool WasmStreamParser::failed() const noexcept {
    return state_ != nullptr && state_->failed;
}

std::size_t WasmStreamParser::bytes_seen() const noexcept {
    return state_ ? state_->offset : 0;
}

ParseTrace parse_wasm_stream(std::span<const std::uint8_t> bytes) {
    return parse_wasm_stream(bytes.data(), bytes.size());
}

ParseTrace parse_wasm_stream(const void* bytes, std::size_t size) {
    WasmStreamParser parser;
    ParseTrace trace;
    FeedResult fed = parser.feed(bytes, size);
    trace.events = std::move(fed.events);
    trace.error = fed.error;
    if (!trace.error.has_value()) {
        FeedResult ended = parser.finish();
        trace.events.insert(trace.events.end(),
                            std::make_move_iterator(ended.events.begin()),
                            std::make_move_iterator(ended.events.end()));
        trace.error = ended.error;
    }
    return trace;
}

}  // namespace wasm_stream
