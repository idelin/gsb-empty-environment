#include "parisc20/protection.hpp"

namespace parisc20 {

namespace {

unsigned numeric(PrivilegeLevel pl) noexcept {
    return static_cast<unsigned>(pl);
}

bool valid_privilege(PrivilegeLevel pl) noexcept {
    return numeric(pl) <= kMaxPrivilegeLevel;
}

bool valid_access(AccessType access) noexcept {
    return static_cast<unsigned>(access) <=
           static_cast<unsigned>(AccessType::Execute);
}

// The low two bits of an AR type encode the r/w/x permission count:
// n = type & 3 yields a mask of (1 << n) - 1, i.e. 0, R, RW or RWX. The
// gateway distinction lives entirely in the high bit (type >= 4).
std::uint8_t permission_mask(std::uint8_t type) noexcept {
    return static_cast<std::uint8_t>((1u << (type & 0x3u)) - 1u);
}

} // namespace

// ---------------------------------------------------------------------------
// GlobalVirtualAddress
// ---------------------------------------------------------------------------

std::uint64_t GlobalVirtualAddress::to_canonical() const noexcept {
    constexpr std::uint64_t kOffsetBits = 34;
    constexpr std::uint64_t kOffsetMask = (1ull << kOffsetBits) - 1ull;
    constexpr std::uint32_t kSpaceMask = (1u << 30) - 1u;
    return ((static_cast<std::uint64_t>(space_id & kSpaceMask))
            << kOffsetBits) |
           (offset & kOffsetMask);
}

// ---------------------------------------------------------------------------
// AccessRights
// ---------------------------------------------------------------------------

std::uint8_t AccessRights::encode() const noexcept {
    return static_cast<std::uint8_t>(((type & 0x7u) << 4) |
                                     ((pl1 & 0x3u) << 2) | (pl2 & 0x3u));
}

AccessRights AccessRights::decode(std::uint8_t raw) noexcept {
    return AccessRights{static_cast<std::uint8_t>((raw >> 4) & 0x7u),
                        static_cast<std::uint8_t>((raw >> 2) & 0x3u),
                        static_cast<std::uint8_t>(raw & 0x3u)};
}

bool AccessRights::valid() const noexcept {
    return type <= 7 && pl1 <= kMaxPrivilegeLevel &&
           pl2 <= kMaxPrivilegeLevel && pl1 <= pl2;
}

bool AccessRights::permits(AccessType access) const noexcept {
    const std::uint8_t mask = permission_mask(type);
    switch (access) {
    case AccessType::Read:
        return (mask & 0x1u) != 0;
    case AccessType::Write:
        return (mask & 0x2u) != 0;
    case AccessType::Execute:
        return (mask & 0x4u) != 0;
    }
    return false;
}

// ---------------------------------------------------------------------------
// TlbEntry
// ---------------------------------------------------------------------------

bool TlbEntry::covers(const GlobalVirtualAddress& gva) const noexcept {
    if (gva.space_id != space_id || page_size == 0 ||
        gva.offset < page_base) {
        return false;
    }
    // Overflow-safe equivalent of (offset - page_base) < page_size.
    return gva.offset < (page_base + page_size) ||
           (page_base + page_size) < page_base;
}

// ---------------------------------------------------------------------------
// SpaceUnit
// ---------------------------------------------------------------------------

void SpaceUnit::set_space_register(unsigned index, std::uint32_t value) {
    if (index < kSpaceRegisterCount) {
        space_registers_[index] = value;
    }
}

std::uint32_t SpaceUnit::space_register(unsigned index) const {
    return index < kSpaceRegisterCount ? space_registers_[index] : 0;
}

TrapCode SpaceUnit::mtsp(unsigned index, std::uint32_t value,
                         PrivilegeLevel current_pl) {
    if (index >= kSpaceRegisterCount) {
        return TrapCode::InvalidSpaceRegister;
    }
    if (!valid_privilege(current_pl)) {
        return TrapCode::InvalidPrivilegeLevel;
    }
    // SR5..SR7 are kernel-only: any non-zero privilege level is rejected.
    if (index >= 5 && numeric(current_pl) != kMinPrivilegeLevel) {
        return TrapCode::PrivilegedSrWrite;
    }
    space_registers_[index] = value;
    return TrapCode::Ok;
}

TrapCode SpaceUnit::select(std::uint64_t offset, bool has_explicit_space,
                           unsigned explicit_space,
                           unsigned& selected_sr) const {
    if (has_explicit_space) {
        if (explicit_space >= kSpaceRegisterCount) {
            return TrapCode::InvalidSpaceRegister;
        }
        selected_sr = explicit_space;
        return TrapCode::Ok;
    }
    // Implicit selection uses the two most significant offset bits, which can
    // only name SR0..SR3.
    selected_sr = static_cast<unsigned>((offset >> 62) & 0x3u);
    return TrapCode::Ok;
}

TrapCode SpaceUnit::synthesize(std::uint64_t offset, bool has_explicit_space,
                               unsigned explicit_space,
                               GlobalVirtualAddress& gva) const {
    unsigned selected_sr = 0;
    const TrapCode trap =
        select(offset, has_explicit_space, explicit_space, selected_sr);
    if (trap != TrapCode::Ok) {
        return trap;
    }
    gva.space_id = space_registers_[selected_sr];
    gva.offset = offset;
    return TrapCode::Ok;
}

// ---------------------------------------------------------------------------
// ProtectionUnit
// ---------------------------------------------------------------------------

void ProtectionUnit::set_pid(unsigned one_based_index, const PidSlot& slot) {
    if (one_based_index >= 1 && one_based_index <= kPidSlotCount) {
        pids_[one_based_index - 1] =
            PidSlot{slot.aid & kAidMask, slot.write_disable};
    }
}

const PidSlot& ProtectionUnit::pid(unsigned one_based_index) const {
    static const PidSlot kEmpty;
    if (one_based_index >= 1 && one_based_index <= kPidSlotCount) {
        return pids_[one_based_index - 1];
    }
    return kEmpty;
}

void ProtectionUnit::install_tlb(const TlbEntry& entry) {
    TlbEntry masked = entry;
    masked.aid &= kAidMask;
    tlb_.push_back(masked);
}

const TlbEntry* ProtectionUnit::lookup(
    const GlobalVirtualAddress& gva) const {
    for (const TlbEntry& entry : tlb_) {
        if (entry.covers(gva)) {
            return &entry;
        }
    }
    return nullptr;
}

AccessResult ProtectionUnit::evaluate_pid(const TlbEntry& entry,
                                          AccessType access) const {
    // AID zero marks a public page: the PID array is not consulted.
    if (entry.aid == 0) {
        return AccessResult{TrapCode::Ok, 0};
    }
    for (unsigned i = 0; i < kPidSlotCount; ++i) {
        if (pids_[i].aid == entry.aid) {
            const unsigned slot_number = i + 1;
            if (access == AccessType::Write && pids_[i].write_disable) {
                return AccessResult{TrapCode::WriteDisabled,
                                    static_cast<std::uint8_t>(slot_number)};
            }
            return AccessResult{TrapCode::Ok,
                                static_cast<std::uint8_t>(slot_number)};
        }
    }
    return AccessResult{TrapCode::AidMismatch, 0};
}

AccessResult ProtectionUnit::check(const GlobalVirtualAddress& gva,
                                   AccessType access,
                                   PrivilegeLevel current_pl) const {
    if (!valid_privilege(current_pl)) {
        return AccessResult{TrapCode::InvalidPrivilegeLevel, 0};
    }
    if (!valid_access(access)) {
        return AccessResult{TrapCode::InvalidAccessType, 0};
    }

    const TlbEntry* entry = lookup(gva);
    if (entry == nullptr) {
        return AccessResult{TrapCode::TlbMiss, 0};
    }
    if (!entry->rights.valid()) {
        return AccessResult{TrapCode::InvalidAccessRights, 0};
    }

    // Privilege window for ordinary data accesses and fetches.
    if (numeric(current_pl) > entry->rights.pl2) {
        return AccessResult{TrapCode::PrivilegeViolation, 0};
    }

    // Gateway pages may only be entered through the GATEWAY instruction.
    if (entry->rights.is_gateway()) {
        return AccessResult{TrapCode::GatewayOnNormalAccess, 0};
    }

    if (!entry->rights.permits(access)) {
        switch (access) {
        case AccessType::Read:
            return AccessResult{TrapCode::TypeNotReadable, 0};
        case AccessType::Write:
            return AccessResult{TrapCode::TypeNotWritable, 0};
        case AccessType::Execute:
            return AccessResult{TrapCode::TypeNotExecutable, 0};
        }
    }

    if (psw_p_) {
        return evaluate_pid(*entry, access);
    }
    return AccessResult{TrapCode::Ok, 0};
}

TrapCode ProtectionUnit::gateway_enter(const GlobalVirtualAddress& gva,
                                       PrivilegeLevel current_pl,
                                       PrivilegeLevel& target_pl) const {
    if (!valid_privilege(current_pl)) {
        return TrapCode::InvalidPrivilegeLevel;
    }
    const TlbEntry* entry = lookup(gva);
    if (entry == nullptr) {
        return TrapCode::TlbMiss;
    }
    if (!entry->rights.valid()) {
        return TrapCode::InvalidAccessRights;
    }
    if (!entry->rights.is_gateway()) {
        return TrapCode::GatewayNotType4_7;
    }

    const unsigned current = numeric(current_pl);
    // Controlled elevation requires PL2 >= current_PL >= PL1.
    if (current < entry->rights.pl1 || current > entry->rights.pl2) {
        return TrapCode::GatewayPlWindowViolation;
    }
    target_pl = static_cast<PrivilegeLevel>(entry->rights.pl1);
    return TrapCode::Ok;
}

TrapCode ProtectionUnit::ordinary_transfer(
    const GlobalVirtualAddress& gva, PrivilegeLevel current_pl) const {
    if (!valid_privilege(current_pl)) {
        return TrapCode::InvalidPrivilegeLevel;
    }
    const TlbEntry* entry = lookup(gva);
    if (entry == nullptr) {
        return TrapCode::TlbMiss;
    }
    if (!entry->rights.valid()) {
        return TrapCode::InvalidAccessRights;
    }

    // A plain branch/fetch must never ride a gateway page to higher privilege.
    if (entry->rights.is_gateway()) {
        return TrapCode::GatewayOnNormalAccess;
    }
    if (numeric(current_pl) > entry->rights.pl2) {
        return TrapCode::PrivilegeViolation;
    }
    if (!entry->rights.permits(AccessType::Execute)) {
        return TrapCode::TypeNotExecutable;
    }
    return TrapCode::Ok;
}

} // namespace parisc20
