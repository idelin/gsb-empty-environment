#ifndef AAUDIT_HFA_HPP
#define AAUDIT_HFA_HPP

#include "aaudit/common.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace aaudit {

inline constexpr std::uint32_t kYythMagic = 0x1B5E783DU;

inline constexpr std::uint32_t AA_MAY_EXEC = 1U << 0U;
inline constexpr std::uint32_t AA_MAY_WRITE = 1U << 1U;
inline constexpr std::uint32_t AA_MAY_READ = 1U << 2U;
inline constexpr std::uint32_t AA_MAY_APPEND = 1U << 3U;
inline constexpr std::uint32_t AA_MAY_LINK = 1U << 4U;
inline constexpr std::uint32_t AA_MAY_LOCK = 1U << 5U;
inline constexpr std::uint32_t AA_MAY_MMAP = 1U << 6U;
inline constexpr std::uint32_t AA_MAY_CREATE = 1U << 7U;
inline constexpr std::uint32_t AA_MAY_DELETE = 1U << 8U;
inline constexpr std::uint32_t AA_MAY_RENAME = 1U << 9U;
inline constexpr std::uint32_t AA_MAY_CHMOD = 1U << 10U;
inline constexpr std::uint32_t AA_MAY_CHOWN = 1U << 11U;
inline constexpr std::uint32_t AA_MAY_OPEN = 1U << 12U;
inline constexpr std::uint32_t AA_MAY_GETATTR = 1U << 13U;
inline constexpr std::uint32_t AA_MAY_SETATTR = 1U << 14U;

// UX is represented as a synthetic accept-table bit for static policy audit.
inline constexpr std::uint32_t AA_EXEC_UX = 1U << 15U;
inline constexpr std::uint32_t AA_UX = AA_EXEC_UX;
inline constexpr std::uint32_t AA_MAY_UNCONFINED_EXEC = AA_EXEC_UX;

inline constexpr std::uint32_t kAllPermissionBits = 0x0000FFFFU;
inline constexpr std::uint32_t kMayExec = AA_MAY_EXEC;
inline constexpr std::uint32_t kMayWrite = AA_MAY_WRITE;
inline constexpr std::uint32_t kExecUx = AA_EXEC_UX;

inline constexpr std::uint16_t YYTD_DATA8 = 1U;
inline constexpr std::uint16_t YYTD_DATA16 = 2U;
inline constexpr std::uint16_t YYTD_DATA32 = 4U;

enum class HfaTableId : std::uint16_t {
    Accept = 1,
    Base = 2,
    Chk = 3,
    Def = 4,
    Nxt = 5,
    Ec = 6,
    Accept2 = 7,
};

enum class ElementWidth : std::uint8_t {
    U8 = 1,
    U16 = 2,
    U32 = 4,
};

struct HfaTable {
    HfaTableId id = HfaTableId::Accept;
    std::uint16_t raw_id = 0;
    std::uint16_t flags = 0;
    ElementWidth width = ElementWidth::U8;
    std::uint32_t high_count = 0;
    std::uint32_t low_count = 0;
    std::vector<std::uint32_t> elements;

    std::size_t element_count() const noexcept { return elements.size(); }
};

struct HfaTableSet {
    std::uint32_t header_size = 0;
    std::uint32_t stream_size = 0;
    std::uint16_t flags = 0;
    std::string version;
    std::array<std::optional<HfaTable>, 7> tables{};

    const HfaTable* table(HfaTableId id) const noexcept {
        const std::size_t index = static_cast<std::size_t>(id) - 1U;
        if (index >= tables.size() || !tables[index].has_value()) {
            return nullptr;
        }
        return &tables[index].value();
    }

    HfaTable* table(HfaTableId id) noexcept {
        const std::size_t index = static_cast<std::size_t>(id) - 1U;
        if (index >= tables.size() || !tables[index].has_value()) {
            return nullptr;
        }
        return &tables[index].value();
    }
};

struct HfaParseOptions {
    Endian endian = Endian::Big;
    bool require_exact_stream_size = true;
    bool require_pointer_alignment = false;
    bool require_zero_alignment_padding = true;
    std::size_t alignment = 8;
};

struct HfaValidationOptions {
    bool reject_out_of_range_probes = true;
    bool reject_invalid_chk_entries = false;
    bool reject_invalid_unused_next_entries = false;
    bool require_root_default_zero = true;
    std::uint32_t max_states = 1U << 20U;
    std::uint32_t max_transitions = 1U << 24U;
    std::uint32_t allowed_permissions = kAllPermissionBits;
};

struct Hfa {
    std::uint32_t num_states = 0;
    std::uint32_t num_trans = 0;
    std::vector<std::uint32_t> accept;
    std::vector<std::uint32_t> accept2;
    std::vector<std::uint32_t> base;
    std::vector<std::uint32_t> chk;
    std::vector<std::uint32_t> def;
    std::vector<std::uint32_t> nxt;
    std::array<std::uint8_t, 256> ec{};
    bool has_accept2 = false;

    std::uint32_t permissions(std::uint32_t state) const noexcept {
        if (state >= num_states || state >= accept.size()) {
            return 0;
        }
        std::uint32_t result = accept[state];
        if (has_accept2 && state < accept2.size()) {
            result |= accept2[state];
        }
        return result;
    }

    std::uint32_t transition(std::uint32_t state, std::uint8_t byte) const noexcept {
        if (state >= num_states || state >= base.size() || state >= def.size() ||
            chk.size() < num_trans || nxt.size() < num_trans) {
            return 0;
        }
        const std::uint64_t index64 =
            static_cast<std::uint64_t>(base[state]) +
            static_cast<std::uint64_t>(ec[byte]);
        if (index64 >= static_cast<std::uint64_t>(num_trans)) {
            return def[state];
        }
        const std::uint32_t index = static_cast<std::uint32_t>(index64);
        if (chk[index] == state) {
            return nxt[index];
        }
        return def[state];
    }

    bool has_explicit_transition(std::uint32_t state,
                                 std::uint8_t byte) const noexcept {
        if (state >= num_states || state >= base.size() ||
            chk.size() < num_trans || nxt.size() < num_trans) {
            return false;
        }
        const std::uint64_t index64 =
            static_cast<std::uint64_t>(base[state]) +
            static_cast<std::uint64_t>(ec[byte]);
        if (index64 >= static_cast<std::uint64_t>(num_trans)) {
            return false;
        }
        return chk[static_cast<std::uint32_t>(index64)] == state;
    }
};

ElementWidth element_width_from_flags(std::uint16_t flags, bool& ok) noexcept;

Status parse_hfa_table_set(ByteView input, const HfaParseOptions& options,
                           HfaTableSet& table_set);

Status validate_hfa_table_set(const HfaTableSet& table_set,
                              const HfaValidationOptions& options, Hfa& hfa);

Status parse_hfa(ByteView input, const HfaParseOptions& parse_options,
                 const HfaValidationOptions& validation_options, Hfa& hfa);

bool valid_permission_mask(std::uint32_t mask, std::uint32_t allowed) noexcept;

}  // namespace aaudit

#endif
