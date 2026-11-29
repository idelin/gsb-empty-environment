#include "aaudit/hfa.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace aaudit {
namespace {

constexpr std::size_t kTableSetHeaderBaseSize = 14;
constexpr std::size_t kMinimumHeaderSize = 16;
constexpr std::size_t kTableHeaderSize = 12;

bool has_bytes(std::size_t size, std::size_t offset, std::size_t count) noexcept {
    return offset <= size && count <= size - offset;
}

bool all_zero(ByteView input, std::size_t begin, std::size_t end) noexcept {
    for (std::size_t i = begin; i < end; ++i) {
        if (input[i] != 0U) {
            return false;
        }
    }
    return true;
}

std::uint32_t read_element(ByteView input, std::size_t offset, ElementWidth width,
                           Endian endian) noexcept {
    if (width == ElementWidth::U8) {
        return input[offset];
    }
    if (width == ElementWidth::U16) {
        return read_u16(input, offset, endian);
    }
    return read_u32(input, offset, endian);
}

}  // namespace

ElementWidth element_width_from_flags(std::uint16_t flags, bool& ok) noexcept {
    switch (flags) {
    case YYTD_DATA8:
    case 8U:
        ok = true;
        return ElementWidth::U8;
    case YYTD_DATA16:
    case 16U:
        ok = true;
        return ElementWidth::U16;
    case YYTD_DATA32:
    case 32U:
        ok = true;
        return ElementWidth::U32;
    default:
        ok = false;
        return ElementWidth::U8;
    }
}

bool valid_permission_mask(std::uint32_t mask, std::uint32_t allowed) noexcept {
    return (mask & ~allowed) == 0U;
}

Status parse_hfa_table_set(ByteView input, const HfaParseOptions& options,
                           HfaTableSet& table_set) {
    table_set = HfaTableSet{};

    if (input.size() < kMinimumHeaderSize) {
        return Status::failure(ErrorCode::HfaTooSmall, input.size(),
                               "HFA table set is smaller than its minimum header");
    }
    if (options.require_pointer_alignment && options.alignment > 1U) {
        const auto address = reinterpret_cast<std::uintptr_t>(input.data());
        if (address % options.alignment != 0U) {
            return Status::failure(ErrorCode::HfaMisaligned, 0,
                                   "HFA table set pointer is not aligned");
        }
    }

    const std::uint32_t magic = read_u32(input, 0, options.endian);
    if (magic != kYythMagic) {
        return Status::failure(ErrorCode::HfaBadMagic, 0,
                               "HFA table set magic is not 0x1B5E783D");
    }

    const std::uint32_t header_size = read_u32(input, 4, options.endian);
    const std::uint32_t stream_size = read_u32(input, 8, options.endian);
    const std::uint16_t set_flags = read_u16(input, 12, options.endian);

    if (header_size < kMinimumHeaderSize || header_size > input.size()) {
        return Status::failure(ErrorCode::HfaBadHeaderSize, 4,
                               "HFA header size is outside the blob");
    }
    if (options.alignment > 1U &&
        (header_size % options.alignment != 0U ||
         stream_size % options.alignment != 0U)) {
        return Status::failure(ErrorCode::HfaMisaligned, 4,
                               "HFA header or stream size is not aligned");
    }
    if (options.require_exact_stream_size &&
        static_cast<std::size_t>(stream_size) != input.size()) {
        return Status::failure(ErrorCode::HfaSizeMismatch, 8,
                               "HFA stream size does not match the blob length");
    }
    if (stream_size < header_size || stream_size > input.size()) {
        return Status::failure(ErrorCode::HfaSizeMismatch, 8,
                               "HFA stream size is outside the blob");
    }

    const std::size_t version_begin = kTableSetHeaderBaseSize;
    std::size_t version_end = header_size;
    while (version_end > version_begin && input[version_end - 1U] == 0U) {
        --version_end;
    }
    const auto* version_begin_ptr =
        reinterpret_cast<const char*>(input.data() + version_begin);
    table_set.version.assign(version_begin_ptr, version_end - version_begin);
    table_set.header_size = header_size;
    table_set.stream_size = stream_size;
    table_set.flags = set_flags;

    std::size_t position = header_size;
    const std::size_t stream_end = stream_size;
    while (position < stream_end) {
        if (options.alignment > 1U && position % options.alignment != 0U) {
            return Status::failure(ErrorCode::HfaMisaligned, position,
                                   "HFA table header is not aligned");
        }
        if (!has_bytes(stream_end, position, kTableHeaderSize)) {
            return Status::failure(ErrorCode::HfaBadTableHeader, position,
                                   "truncated HFA table header");
        }

        const std::uint16_t raw_id = read_u16(input, position, options.endian);
        const std::uint16_t table_flags =
            read_u16(input, position + 2U, options.endian);
        const std::uint32_t high_count =
            read_u32(input, position + 4U, options.endian);
        const std::uint32_t low_count =
            read_u32(input, position + 8U, options.endian);

        if (raw_id < static_cast<std::uint16_t>(HfaTableId::Accept) ||
            raw_id > static_cast<std::uint16_t>(HfaTableId::Accept2)) {
            return Status::failure(ErrorCode::HfaUnknownTable, position,
                                   "unknown HFA table id " + std::to_string(raw_id));
        }

        const HfaTableId id = static_cast<HfaTableId>(raw_id);
        const std::size_t table_index = static_cast<std::size_t>(id) - 1U;
        if (table_set.tables[table_index].has_value()) {
            return Status::failure(ErrorCode::HfaDuplicateTable, position,
                                   "duplicate HFA table id " + std::to_string(raw_id));
        }

        bool width_ok = false;
        const ElementWidth width =
            element_width_from_flags(table_flags, width_ok);
        if (!width_ok) {
            return Status::failure(ErrorCode::HfaUnsupportedWidth, position,
                                   "unsupported HFA table width flags");
        }

        std::uint64_t element_count64 = static_cast<std::uint64_t>(low_count);
        if (high_count != 0U) {
            if (low_count != 0U &&
                static_cast<std::uint64_t>(high_count) >
                    std::numeric_limits<std::uint64_t>::max() /
                        static_cast<std::uint64_t>(low_count)) {
                return Status::failure(ErrorCode::HfaBadLength, position,
                                       "HFA table element count overflows");
            }
            element_count64 =
                static_cast<std::uint64_t>(high_count) *
                static_cast<std::uint64_t>(low_count);
        }
        const std::uint64_t element_width64 =
            static_cast<std::uint64_t>(static_cast<std::uint8_t>(width));
        if (element_count64 >
            std::numeric_limits<std::uint64_t>::max() / element_width64) {
            return Status::failure(ErrorCode::HfaBadLength, position,
                                   "HFA table byte length overflows");
        }
        const std::uint64_t data_size64 = element_count64 * element_width64;
        if (data_size64 >
            static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
            return Status::failure(ErrorCode::HfaBadLength, position,
                                   "HFA table data length overflows size_t");
        }
        const std::size_t element_count =
            static_cast<std::size_t>(element_count64);
        const std::size_t data_size = static_cast<std::size_t>(data_size64);
        const std::size_t data_begin = position + kTableHeaderSize;
        if (!has_bytes(stream_end, data_begin, data_size)) {
            return Status::failure(ErrorCode::HfaBadLength, data_begin,
                                   "HFA table data extends beyond the stream");
        }

        HfaTable table;
        table.id = id;
        table.raw_id = raw_id;
        table.flags = table_flags;
        table.width = width;
        table.high_count = high_count;
        table.low_count = low_count;
        table.elements.reserve(element_count);
        const std::size_t element_width =
            static_cast<std::size_t>(static_cast<std::uint8_t>(width));
        for (std::size_t i = 0; i < element_count; ++i) {
            table.elements.push_back(
                read_element(input, data_begin + (i * element_width), width,
                             options.endian));
        }

        const std::size_t data_end = data_begin + data_size;
        std::size_t next_position = data_end;
        if (options.alignment > 1U) {
            if (data_end >
                std::numeric_limits<std::size_t>::max() -
                    (options.alignment - 1U)) {
                return Status::failure(ErrorCode::HfaBadLength, data_end,
                                       "HFA alignment calculation overflows");
            }
            next_position = align_up(data_end, options.alignment);
        }
        if (next_position > stream_end) {
            return Status::failure(ErrorCode::HfaBadLength, data_end,
                                   "HFA alignment padding extends beyond the stream");
        }
        if (options.require_zero_alignment_padding &&
            !all_zero(input, data_end, next_position)) {
            return Status::failure(ErrorCode::HfaMisaligned, data_end,
                                   "HFA alignment padding is not zero");
        }

        table_set.tables[table_index] = std::move(table);
        position = next_position;
    }

    if (position != stream_end) {
        return Status::failure(ErrorCode::HfaSizeMismatch, position,
                               "HFA tables do not end at the declared stream size");
    }
    return Status::success();
}

Status validate_hfa_table_set(const HfaTableSet& table_set,
                              const HfaValidationOptions& options, Hfa& hfa) {
    hfa = Hfa{};

    for (HfaTableId id : {HfaTableId::Accept, HfaTableId::Base, HfaTableId::Chk,
                          HfaTableId::Def, HfaTableId::Nxt, HfaTableId::Ec}) {
        if (table_set.table(id) == nullptr) {
            return Status::failure(ErrorCode::HfaMissingTable,
                                   static_cast<std::size_t>(id),
                                   "required HFA table is missing");
        }
    }
    const HfaTable& accept_table = *table_set.table(HfaTableId::Accept);
    const HfaTable& base_table = *table_set.table(HfaTableId::Base);
    const HfaTable& chk_table = *table_set.table(HfaTableId::Chk);
    const HfaTable& def_table = *table_set.table(HfaTableId::Def);
    const HfaTable& nxt_table = *table_set.table(HfaTableId::Nxt);
    const HfaTable& ec_table = *table_set.table(HfaTableId::Ec);
    const HfaTable* accept2_table = table_set.table(HfaTableId::Accept2);

    if (base_table.elements.empty() || nxt_table.elements.empty()) {
        return Status::failure(ErrorCode::HfaBadLength, 0,
                               "HFA must contain at least one state and transition");
    }
    if (base_table.elements.size() >
            static_cast<std::size_t>(options.max_states) ||
        nxt_table.elements.size() >
            static_cast<std::size_t>(options.max_transitions)) {
        return Status::failure(ErrorCode::HfaBadLength, 0,
                               "HFA state or transition count exceeds configured limit");
    }

    const std::size_t state_count = base_table.elements.size();
    const std::size_t transition_count = nxt_table.elements.size();
    if (def_table.elements.size() != state_count ||
        accept_table.elements.size() != state_count) {
        return Status::failure(ErrorCode::HfaBadLength, 0,
                               "base, def, and accept table lengths must equal num_states");
    }
    if (chk_table.elements.size() != transition_count) {
        return Status::failure(ErrorCode::HfaBadLength, 0,
                               "chk and nxt table lengths must equal num_trans");
    }
    if (accept2_table != nullptr &&
        accept2_table->elements.size() != state_count) {
        return Status::failure(ErrorCode::HfaBadLength, 0,
                               "accept2 table length must equal num_states");
    }

    if (ec_table.width != ElementWidth::U8 ||
        ec_table.elements.size() != 256U) {
        return Status::failure(ErrorCode::HfaEcInvalid, 0,
                               "ec table must contain exactly 256 byte mappings");
    }

    hfa.num_states = static_cast<std::uint32_t>(state_count);
    hfa.num_trans = static_cast<std::uint32_t>(transition_count);
    hfa.accept = accept_table.elements;
    hfa.base = base_table.elements;
    hfa.chk = chk_table.elements;
    hfa.def = def_table.elements;
    hfa.nxt = nxt_table.elements;
    hfa.has_accept2 = accept2_table != nullptr;
    if (hfa.has_accept2) {
        hfa.accept2 = accept2_table->elements;
    }

    std::uint8_t max_class = 0;
    for (std::size_t i = 0; i < hfa.ec.size(); ++i) {
        const std::uint8_t mapped =
            static_cast<std::uint8_t>(ec_table.elements[i]);
        hfa.ec[i] = mapped;
        max_class = std::max(max_class, mapped);
    }
    if (static_cast<std::uint32_t>(max_class) >= hfa.num_trans) {
        return Status::failure(ErrorCode::HfaEcInvalid, 0,
                               "ec contains a class outside the transition table");
    }

    for (std::size_t state = 0; state < hfa.num_states; ++state) {
        if (!valid_permission_mask(hfa.accept[state],
                                   options.allowed_permissions)) {
            return Status::failure(ErrorCode::HfaReservedPermissionBit, state,
                                   "accept table uses reserved permission bits");
        }
        if (hfa.has_accept2 &&
            !valid_permission_mask(hfa.accept2[state],
                                   options.allowed_permissions)) {
            return Status::failure(ErrorCode::HfaReservedPermissionBit, state,
                                   "accept2 table uses reserved permission bits");
        }
        if (hfa.def[state] >= hfa.num_states) {
            return Status::failure(ErrorCode::HfaDefOutOfRange, state,
                                   "def state is outside num_states");
        }
    }

    if (options.require_root_default_zero && hfa.def[0] != 0U) {
        return Status::failure(ErrorCode::HfaRootDefaultNotSelf, 0,
                               "root state default transition must stay at state 0");
    }

    std::vector<std::uint8_t> colors(hfa.num_states, 0U);
    std::vector<std::uint32_t> path;
    path.reserve(hfa.num_states);
    for (std::uint32_t start = 0; start < hfa.num_states; ++start) {
        if (colors[start] == 2U) {
            continue;
        }
        path.clear();
        std::uint32_t cursor = start;
        while (cursor != 0U && colors[cursor] == 0U) {
            colors[cursor] = 1U;
            path.push_back(cursor);
            cursor = hfa.def[cursor];
        }
        if (cursor != 0U && colors[cursor] == 1U) {
            return Status::failure(ErrorCode::HfaDefCycle, cursor,
                                   "def fallback chain contains a cycle");
        }
        for (std::uint32_t state : path) {
            colors[state] = 2U;
        }
    }

    std::array<bool, 256> class_seen{};
    for (std::uint8_t mapped : hfa.ec) {
        if (!class_seen[mapped]) {
            class_seen[mapped] = true;
        }
    }
    std::vector<std::uint8_t> classes;
    classes.reserve(static_cast<std::size_t>(max_class) + 1U);
    for (std::size_t i = 0; i <= static_cast<std::size_t>(max_class); ++i) {
        if (class_seen[i]) {
            classes.push_back(static_cast<std::uint8_t>(i));
        }
    }

    for (std::size_t state = 0; state < hfa.num_states; ++state) {
        if (static_cast<std::uint64_t>(hfa.base[state]) +
                static_cast<std::uint64_t>(max_class) >
            static_cast<std::uint64_t>(
                std::numeric_limits<std::uint32_t>::max())) {
            return Status::failure(ErrorCode::HfaTransitionOverflow, state,
                                   "base[state] + ec overflows 32 bits");
        }
        for (std::uint8_t equivalence_class : classes) {
            const std::uint64_t index64 =
                static_cast<std::uint64_t>(hfa.base[state]) +
                static_cast<std::uint64_t>(equivalence_class);
            if (index64 > static_cast<std::uint64_t>(
                               std::numeric_limits<std::uint32_t>::max())) {
                return Status::failure(ErrorCode::HfaTransitionOverflow, state,
                                       "base[state] + ec overflows 32 bits");
            }
            const std::uint32_t index = static_cast<std::uint32_t>(index64);
            if (index >= hfa.num_trans) {
                if (options.reject_out_of_range_probes) {
                    return Status::failure(ErrorCode::HfaTransitionOutOfRange,
                                           state,
                                           "base[state] + ec indexes past num_trans");
                }
                continue;
            }
            if (options.reject_invalid_chk_entries &&
                hfa.chk[index] >= hfa.num_states) {
                return Status::failure(ErrorCode::HfaChkOutOfRange, index,
                                       "chk entry is not a valid state");
            }
            if (hfa.chk[index] == state) {
                if (hfa.nxt[index] >= hfa.num_states) {
                    return Status::failure(ErrorCode::HfaNextOutOfRange, index,
                                           "nxt entry is not a valid state");
                }
            }
        }
    }

    if (options.reject_invalid_unused_next_entries) {
        for (std::size_t index = 0; index < hfa.nxt.size(); ++index) {
            if (hfa.nxt[index] >= hfa.num_states) {
                return Status::failure(ErrorCode::HfaNextOutOfRange, index,
                                       "unused nxt entry is not a valid state");
            }
        }
    }

    return Status::success();
}

Status parse_hfa(ByteView input, const HfaParseOptions& parse_options,
                 const HfaValidationOptions& validation_options, Hfa& hfa) {
    HfaTableSet table_set;
    const Status parse_status = parse_hfa_table_set(input, parse_options, table_set);
    if (!parse_status.ok()) {
        return parse_status;
    }
    return validate_hfa_table_set(table_set, validation_options, hfa);
}

}  // namespace aaudit
