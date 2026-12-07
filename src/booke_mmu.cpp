#include "gsb/booke_mmu.hpp"

#include <limits>
#include <sstream>
#include <utility>

namespace gsb::booke {

const char* fault_code_name(FaultCode code) noexcept {
    switch (code) {
        case FaultCode::Ok: return "Ok";
        case FaultCode::InvalidMasIndex: return "InvalidMasIndex";
        case FaultCode::InvalidTsize: return "InvalidTsize";
        case FaultCode::MisalignedEffectivePage: return "MisalignedEffectivePage";
        case FaultCode::MisalignedRealPage: return "MisalignedRealPage";
        case FaultCode::AddressOutOfRange: return "AddressOutOfRange";
        case FaultCode::OverlappingTlbEntry: return "OverlappingTlbEntry";
        case FaultCode::MachineCheckConflict: return "MachineCheckConflict";
        case FaultCode::IprotProtected: return "IprotProtected";
        case FaultCode::TlbCapacityExceeded: return "TlbCapacityExceeded";
        case FaultCode::TlbMiss: return "TlbMiss";
        case FaultCode::PermissionDenied: return "PermissionDenied";
        case FaultCode::ExternalEprForgery: return "ExternalEprForgery";
        case FaultCode::ExternalEgsForgery: return "ExternalEgsForgery";
        case FaultCode::ExternalContextInvalid: return "ExternalContextInvalid";
        case FaultCode::InvalidArgument: return "InvalidArgument";
    }
    return "UnknownFault";
}

std::string TlbContext::to_string() const {
    std::ostringstream stream;
    stream << "lpId=" << lpid << " tgs=" << (tgs ? 1 : 0)
           << " ts=" << (ts ? 1 : 0) << " tid=" << tid;
    return stream.str();
}

std::uint32_t TlbPermissions::to_mas3_bits() const noexcept {
    std::uint32_t bits = 0;
    if (ux) bits |= MasRegisters::MAS3_UX;
    if (sx) bits |= MasRegisters::MAS3_SX;
    if (uw) bits |= MasRegisters::MAS3_UW;
    if (sw) bits |= MasRegisters::MAS3_SW;
    if (ur) bits |= MasRegisters::MAS3_UR;
    if (sr) bits |= MasRegisters::MAS3_SR;
    return bits;
}

TlbPermissions TlbPermissions::from_mas3(std::uint32_t mas3) noexcept {
    TlbPermissions permissions;
    permissions.ux = (mas3 & MasRegisters::MAS3_UX) != 0;
    permissions.sx = (mas3 & MasRegisters::MAS3_SX) != 0;
    permissions.uw = (mas3 & MasRegisters::MAS3_UW) != 0;
    permissions.sw = (mas3 & MasRegisters::MAS3_SW) != 0;
    permissions.ur = (mas3 & MasRegisters::MAS3_UR) != 0;
    permissions.sr = (mas3 & MasRegisters::MAS3_SR) != 0;
    return permissions;
}

bool TlbPermissions::allows(AccessKind access, bool user_mode) const noexcept {
    if (access == AccessKind::Fetch) {
        return user_mode ? ux : sx;
    }
    if (access == AccessKind::Load) {
        return user_mode ? ur : sr;
    }
    return user_mode ? uw : sw;
}

bool TlbPermissions::any_granted() const noexcept {
    return ux || sx || uw || sw || ur || sr;
}

TlbContext Tlb1Entry::context() const noexcept {
    return TlbContext{lpid, tgs, ts, tid};
}

std::uint64_t Tlb1Entry::page_bytes() const noexcept {
    return page_size_bytes(tsize);
}

std::uint64_t Tlb1Entry::effective_end_exclusive() const noexcept {
    return epn + page_bytes();
}

bool Tlb1Entry::contains_effective_address(std::uint64_t effective_address) const noexcept {
    const std::uint64_t size = page_bytes();
    return size != 0 && effective_address >= epn && effective_address < epn + size;
}

bool Tlb1Entry::overlaps_effective_range(std::uint64_t begin, std::uint64_t end) const noexcept {
    const std::uint64_t page_end = effective_end_exclusive();
    return epn < end && begin < page_end;
}

bool Tlb1Entry::overlaps_same_context(const Tlb1Entry& other) const noexcept {
    return context().exact_match(other.context()) &&
           overlaps_effective_range(other.epn, other.effective_end_exclusive());
}

MmuStatus Tlb1Entry::validate_geometry() const {
    if (!is_valid_tsize(tsize)) {
        return MmuStatus::failure(
            FaultCode::InvalidTsize,
            "TSIZE must be a 4-bit PowerPC encoding in [1,11] for 4 KiB..4 GiB");
    }

    const std::uint64_t size = page_size_bytes(tsize);
    if (epn > std::numeric_limits<std::uint32_t>::max()) {
        return MmuStatus::failure(FaultCode::AddressOutOfRange,
                                  "EPN base exceeds the 32-bit effective address register");
    }
    if (!is_aligned(epn, size)) {
        return MmuStatus::failure(
            FaultCode::MisalignedEffectivePage,
            "EPN 0x" + std::to_string(epn) + " is not aligned to TSIZE page size " +
                std::to_string(size));
    }
    if (!is_aligned(rpn, size)) {
        return MmuStatus::failure(
            FaultCode::MisalignedRealPage,
            "RPN 0x" + std::to_string(rpn) + " is not aligned to TSIZE page size " +
                std::to_string(size));
    }
    if (rpn > kPhysicalAddressMask36) {
        return MmuStatus::failure(FaultCode::AddressOutOfRange,
                                  "RPN exceeds the modeled 36-bit e500mc real address range");
    }
    if (user_attributes > 0x0FU) {
        return MmuStatus::failure(FaultCode::InvalidArgument,
                                  "MAS3 U0:U3 user attributes must fit in four bits");
    }
    return MmuStatus::success();
}

std::uint32_t Tlb1Entry::mas1_word() const noexcept {
    std::uint32_t word = 0;
    if (valid) word |= MasRegisters::MAS1_VALID;
    if (iprot) word |= MasRegisters::MAS1_IPROT;
    word |= (static_cast<std::uint32_t>(tid) & 0xFFU) << MasRegisters::MAS1_TID_SHIFT;
    if (ts) word |= MasRegisters::MAS1_TS;
    word |= (static_cast<std::uint32_t>(tsize) & 0x0FU) << MasRegisters::MAS1_TSIZE_SHIFT;
    return word;
}

std::uint32_t Tlb1Entry::mas2_word() const noexcept {
    return (static_cast<std::uint32_t>(epn) & MasRegisters::MAS2_EPN_MASK) |
           (mas2_attributes & MasRegisters::MAS2_ATTRIBUTE_MASK);
}

std::uint32_t Tlb1Entry::mas3_word() const noexcept {
    std::uint32_t word = static_cast<std::uint32_t>(rpn) & MasRegisters::MAS3_RPN_MASK;
    word |= permissions.to_mas3_bits();
    word |= (static_cast<std::uint32_t>(user_attributes) & 0x0FU) *
            MasRegisters::MAS3_UATTR_SHIFT;
    return word;
}

std::uint32_t Tlb1Entry::mas7_word() const noexcept {
    return static_cast<std::uint32_t>(rpn >> 32) & MasRegisters::MAS7_RPN_HIGH_MASK;
}

std::uint32_t Tlb1Entry::mas8_word() const noexcept {
    std::uint32_t word = (static_cast<std::uint32_t>(lpid) & 0xFFU) <<
                        MasRegisters::MAS8_LPID_SHIFT;
    if (tgs) word |= MasRegisters::MAS8_TGS;
    return word;
}

Tlb1Entry Tlb1Entry::from_mas_words(std::uint32_t mas1,
                                     std::uint32_t mas2,
                                     std::uint32_t mas3,
                                     std::uint32_t mas7,
                                     std::uint32_t mas8) {
    Tlb1Entry entry;
    entry.valid = (mas1 & MasRegisters::MAS1_VALID) != 0;
    entry.iprot = (mas1 & MasRegisters::MAS1_IPROT) != 0;
    entry.tid = (mas1 & MasRegisters::MAS1_TID_MASK) >> MasRegisters::MAS1_TID_SHIFT;
    entry.ts = (mas1 & MasRegisters::MAS1_TS) != 0;
    entry.tsize = static_cast<std::uint8_t>(
        (mas1 & MasRegisters::MAS1_TSIZE_MASK) >> MasRegisters::MAS1_TSIZE_SHIFT);
    entry.epn = mas2 & MasRegisters::MAS2_EPN_MASK;
    entry.permissions = TlbPermissions::from_mas3(mas3);
    entry.user_attributes = static_cast<std::uint8_t>(
        (mas3 & MasRegisters::MAS3_UATTR_MASK) >> MasRegisters::MAS3_UATTR_SHIFT);
    entry.rpn = (static_cast<std::uint64_t>(mas3) & MasRegisters::MAS3_RPN_MASK) |
                ((static_cast<std::uint64_t>(mas7) & MasRegisters::MAS7_RPN_HIGH_MASK) << 32);
    entry.lpid = (mas8 & MasRegisters::MAS8_LPID_MASK) >> MasRegisters::MAS8_LPID_SHIFT;
    entry.tgs = (mas8 & MasRegisters::MAS8_TGS) != 0;
    entry.mas2_attributes = mas2 & MasRegisters::MAS2_ATTRIBUTE_MASK;
    return entry;
}

std::uint32_t Mas4Defaults::to_word() const noexcept {
    std::uint32_t word = (static_cast<std::uint32_t>(tsize) & 0x0FU) <<
                         MasRegisters::MAS1_TSIZE_SHIFT;
    if (x0) word |= 0x00000001U;
    if (x1) word |= 0x00000002U;
    if (write_through) word |= 0x00000008U;
    if (cache_inhibit) word |= 0x00000010U;
    if (memory_coherent) word |= 0x00000020U;
    if (guarded) word |= 0x00000040U;
    if (big_endian) word |= 0x00000080U;
    if (indirect) word |= 0x00008000U;
    return word;
}

Mas4Defaults Mas4Defaults::from_word(std::uint32_t word) noexcept {
    Mas4Defaults defaults;
    defaults.tsize = static_cast<std::uint8_t>(
        (word & MasRegisters::MAS1_TSIZE_MASK) >> MasRegisters::MAS1_TSIZE_SHIFT);
    defaults.x0 = (word & 0x00000001U) != 0;
    defaults.x1 = (word & 0x00000002U) != 0;
    defaults.write_through = (word & 0x00000008U) != 0;
    defaults.cache_inhibit = (word & 0x00000010U) != 0;
    defaults.memory_coherent = (word & 0x00000020U) != 0;
    defaults.guarded = (word & 0x00000040U) != 0;
    defaults.big_endian = (word & 0x00000080U) != 0;
    defaults.indirect = (word & 0x00008000U) != 0;
    return defaults;
}

std::uint32_t MasRegisters::read(std::size_t index) const {
    return index < words_.size() ? words_[index] : 0U;
}

MmuStatus MasRegisters::write(std::size_t index, std::uint32_t value) {
    if (index >= words_.size()) {
        return MmuStatus::failure(FaultCode::InvalidMasIndex,
                                  "MAS index must be in [0,8]");
    }
    words_[index] = value;
    return MmuStatus::success();
}

std::uint32_t MasRegisters::operator[](std::size_t index) const {
    return read(index);
}

void MasRegisters::reset() noexcept {
    words_.fill(0);
}

TlbNumber MasRegisters::mas0_tlb_select() const noexcept {
    const std::uint32_t select = (words_[0] & MAS0_TLBSEL_MASK) >> MAS0_TLBSEL_SHIFT;
    return select == 1U ? TlbNumber::Tlb1 : TlbNumber::Tlb0;
}

std::size_t MasRegisters::mas0_entry_select() const noexcept {
    return static_cast<std::size_t>((words_[0] & MAS0_ESEL_MASK) >> MAS0_ESEL_SHIFT);
}

void MasRegisters::set_mas0(TlbNumber tlb, std::size_t entry_select) noexcept {
    words_[0] &= ~(MAS0_TLBSEL_MASK | MAS0_ESEL_MASK);
    words_[0] |= (static_cast<std::uint32_t>(tlb) << MAS0_TLBSEL_SHIFT) & MAS0_TLBSEL_MASK;
    words_[0] |= (static_cast<std::uint32_t>(entry_select) << MAS0_ESEL_SHIFT) &
                 MAS0_ESEL_MASK;
}

void MasRegisters::load_entry(const Tlb1Entry& entry, std::size_t tlb1_index) {
    set_mas0(TlbNumber::Tlb1, tlb1_index);
    words_[1] = entry.mas1_word();
    words_[2] = entry.mas2_word();
    words_[3] = entry.mas3_word();
    words_[7] = entry.mas7_word();
    words_[8] = entry.mas8_word();

    words_[5] = (entry.tgs ? MAS5_SGS : 0U) |
                ((static_cast<std::uint32_t>(entry.lpid) & 0xFFU) << MAS5_SLPID_SHIFT);
    words_[6] = (entry.ts ? MAS6_SAS : 0U) |
                (static_cast<std::uint32_t>(entry.tid) & MAS6_SPID0_MASK);
}

Tlb1Entry MasRegisters::decode_tlb1_entry() const {
    return Tlb1Entry::from_mas_words(words_[1], words_[2], words_[3], words_[7], words_[8]);
}

TlbContext MasRegisters::mas5_search_context() const noexcept {
    return TlbContext{
        (words_[5] & MAS5_SLPID_MASK) >> MAS5_SLPID_SHIFT,
        (words_[5] & MAS5_SGS) != 0,
        false,
        0,
    };
}

TlbContext MasRegisters::mas6_search_context() const noexcept {
    return TlbContext{
        0,
        false,
        (words_[6] & MAS6_SAS) != 0,
        words_[6] & MAS6_SPID0_MASK,
    };
}

Mas4Defaults MasRegisters::mas4_defaults() const noexcept {
    return Mas4Defaults::from_word(words_[4]);
}

void MasRegisters::set_mas4_defaults(const Mas4Defaults& defaults) noexcept {
    words_[4] = defaults.to_word();
}

void MachineCheckRecord::clear() noexcept {
    pending = false;
    cause = FaultCode::Ok;
    entry_index = static_cast<std::size_t>(-1);
    conflict_index = static_cast<std::size_t>(-1);
    detail.clear();
}

Tlb1Controller::Tlb1Controller(std::size_t capacity) : slots_(capacity) {}

std::size_t Tlb1Controller::capacity() const noexcept {
    return slots_.size();
}

std::size_t Tlb1Controller::slot_count() const noexcept {
    return slots_.size();
}

bool Tlb1Controller::occupied(std::size_t index) const noexcept {
    return index < slots_.size() && slots_[index].has_value();
}

const Tlb1Entry* Tlb1Controller::entry_at(std::size_t index) const noexcept {
    if (!occupied(index)) {
        return nullptr;
    }
    return &*slots_[index];
}

std::vector<Tlb1Entry> Tlb1Controller::snapshot_valid() const {
    std::vector<Tlb1Entry> result;
    for (const auto& slot : slots_) {
        if (slot.has_value() && slot->valid) {
            result.push_back(*slot);
        }
    }
    return result;
}

const MachineCheckRecord& Tlb1Controller::machine_check() const noexcept {
    return machine_check_;
}

void Tlb1Controller::clear_machine_check() noexcept {
    machine_check_.clear();
}

void Tlb1Controller::clear() {
    for (auto& slot : slots_) {
        slot.reset();
    }
    machine_check_.clear();
}

MmuStatus Tlb1Controller::validate_candidate(const Tlb1Entry& candidate) const {
    return candidate.validate_geometry();
}

bool Tlb1Controller::conflicts_with_slot(const Tlb1Entry& candidate,
                                         std::size_t /*candidate_slot*/,
                                         const Tlb1Entry& existing) const {
    return candidate.valid && existing.valid && candidate.overlaps_same_context(existing);
}

MmuStatus Tlb1Controller::find_overlap(const Tlb1Entry& candidate,
                                      std::size_t* conflict_index) const {
    if (conflict_index != nullptr) {
        *conflict_index = static_cast<std::size_t>(-1);
    }
    if (!candidate.valid) {
        return MmuStatus::success();
    }
    for (std::size_t index = 0; index < slots_.size(); ++index) {
        if (!slots_[index].has_value() || !slots_[index]->valid) {
            continue;
        }
        if (conflicts_with_slot(candidate, static_cast<std::size_t>(-1), *slots_[index])) {
            if (conflict_index != nullptr) {
                *conflict_index = index;
            }
            return MmuStatus::failure(FaultCode::OverlappingTlbEntry,
                                      "TLB1 entries overlap in the same LPID/TGS/TS/TID space",
                                      static_cast<std::size_t>(-1), index);
        }
    }
    return MmuStatus::success();
}

void Tlb1Controller::report_machine_check(const MmuStatus& status,
                                         std::size_t entry_index,
                                         std::size_t conflict_index) {
    machine_check_.pending = true;
    machine_check_.cause = status.code;
    machine_check_.entry_index = entry_index;
    machine_check_.conflict_index = conflict_index;
    machine_check_.detail = status.message;
}

MmuStatus Tlb1Controller::write_entry(std::size_t index, const Tlb1Entry& entry) {
    if (index >= slots_.size()) {
        return MmuStatus::failure(FaultCode::InvalidArgument,
                                  "TLB1 ESEL index is outside the configured TLB1 capacity",
                                  index);
    }

    MmuStatus geometry = entry.validate_geometry();
    if (!geometry.ok()) {
        geometry.entry_index = index;
        return geometry;
    }

    if (slots_[index].has_value() && slots_[index]->iprot) {
        return MmuStatus::failure(
            FaultCode::IprotProtected,
            "IPROT=1 TLB1 entry at ESEL " + std::to_string(index) +
                " is resident and cannot be overwritten or evicted",
            index);
    }

    if (entry.valid) {
        for (std::size_t other = 0; other < slots_.size(); ++other) {
            if (other == index || !slots_[other].has_value() || !slots_[other]->valid) {
                continue;
            }
            if (entry.overlaps_same_context(*slots_[other])) {
                MmuStatus conflict = MmuStatus::failure(
                    FaultCode::MachineCheckConflict,
                    "Hardware multi-hit/Machine Check: new ESEL " + std::to_string(index) +
                        " overlaps ESEL " + std::to_string(other) +
                        " in the same (LPID,TGS,TS,TID) address space",
                    index, other);
                report_machine_check(conflict, index, other);
                return conflict;
            }
        }
    }

    slots_[index] = entry;
    return MmuStatus::success();
}

MmuStatus Tlb1Controller::install_entry(const Tlb1Entry& entry,
                                       std::size_t* installed_index) {
    MmuStatus geometry = entry.validate_geometry();
    if (!geometry.ok()) {
        return geometry;
    }

    std::size_t conflict = static_cast<std::size_t>(-1);
    MmuStatus overlap = find_overlap(entry, &conflict);
    if (!overlap.ok()) {
        MmuStatus machine_check = MmuStatus::failure(
            FaultCode::MachineCheckConflict, overlap.message,
            static_cast<std::size_t>(-1), conflict);
        report_machine_check(machine_check, static_cast<std::size_t>(-1), conflict);
        return machine_check;
    }

    for (std::size_t index = 0; index < slots_.size(); ++index) {
        if (!slots_[index].has_value()) {
            MmuStatus written = write_entry(index, entry);
            if (!written.ok()) {
                return written;
            }
            if (installed_index != nullptr) {
                *installed_index = index;
            }
            return MmuStatus::success();
        }
    }

    return MmuStatus::failure(FaultCode::TlbCapacityExceeded,
                              "TLB1 has no free ESEL slot",
                              static_cast<std::size_t>(-1));
}

MmuStatus Tlb1Controller::write_from_mas(MasRegisters& mas) {
    const std::uint32_t mas0 = mas[0];
    const std::uint32_t tlb_select =
        (mas0 & MasRegisters::MAS0_TLBSEL_MASK) >> MasRegisters::MAS0_TLBSEL_SHIFT;
    if (tlb_select != 1U) {
        return MmuStatus::failure(FaultCode::InvalidArgument,
                                  "tlbwe requires MAS0[TLBSEL]=1 for the modeled TLB1");
    }

    const std::size_t index = mas.mas0_entry_select();
    if (index >= slots_.size()) {
        return MmuStatus::failure(FaultCode::InvalidArgument,
                                  "MAS0[ESEL] exceeds TLB1 capacity", index);
    }

    Tlb1Entry entry = mas.decode_tlb1_entry();
    return write_entry(index, entry);
}

MmuStatus Tlb1Controller::read_to_mas(std::size_t index, MasRegisters& mas) const {
    const Tlb1Entry* entry = entry_at(index);
    if (entry == nullptr) {
        return MmuStatus::failure(FaultCode::TlbMiss,
                                  "TLB1 ESEL does not contain a readable entry", index);
    }
    mas.load_entry(*entry, index);
    return MmuStatus::success();
}

InvalidationResult Tlb1Controller::invalidate(const InvalidationRequest& request) {
    InvalidationResult result;
    result.status = MmuStatus::success();

    for (std::size_t index = 0; index < slots_.size(); ++index) {
        if (!slots_[index].has_value()) {
            continue;
        }
        const Tlb1Entry& entry = *slots_[index];
        ++result.examined;

        bool matches = false;
        switch (request.mode) {
            case InvalidationRequest::Mode::All:
                matches = true;
                break;
            case InvalidationRequest::Mode::ByContext:
                matches = entry.context().exact_match(request.context);
                break;
            case InvalidationRequest::Mode::ByEffectiveAddress:
                matches = entry.context().exact_match(request.context) &&
                          entry.contains_effective_address(request.effective_address);
                break;
        }

        if (!matches) {
            continue;
        }
        if (entry.iprot) {
            ++result.protected_by_iprot;
            result.protected_indices.push_back(index);
            continue;
        }

        slots_[index].reset();
        ++result.invalidated;
        result.invalidated_indices.push_back(index);
    }

    return result;
}

std::vector<std::size_t> Tlb1Controller::find_matches(
    const TlbContext& context, std::uint64_t effective_address) const {
    std::vector<std::size_t> matches;
    for (std::size_t index = 0; index < slots_.size(); ++index) {
        if (!slots_[index].has_value() || !slots_[index]->valid) {
            continue;
        }
        const Tlb1Entry& entry = *slots_[index];
        if (entry.context().translation_match(context) &&
            entry.contains_effective_address(effective_address)) {
            matches.push_back(index);
        }
    }
    return matches;
}

TranslationResult Tlb1Controller::translate(const TlbContext& context,
                                            std::uint64_t effective_address,
                                            AccessKind access,
                                            bool user_mode) const {
    TranslationResult result;
    std::vector<std::size_t> matches = find_matches(context, effective_address);
    if (matches.empty()) {
        result.status = MmuStatus::failure(FaultCode::TlbMiss,
                                           "No valid TLB1 entry matches the translation context",
                                           static_cast<std::size_t>(-1));
        return result;
    }

    if (matches.size() > 1U) {
        result.status = MmuStatus::failure(
            FaultCode::MachineCheckConflict,
            "Multiple TLB1 entries match one effective address; hardware reports a Machine Check",
            matches.front(), matches.back());
        result.entry_index = matches.front();
        result.entry = &*slots_[matches.front()];
        return result;
    }

    const std::size_t index = matches.front();
    const Tlb1Entry& entry = *slots_[index];
    result.entry_index = index;
    result.entry = &entry;

    if (!entry.permissions.allows(access, user_mode)) {
        result.status = MmuStatus::failure(
            FaultCode::PermissionDenied,
            "TLB1 permission bits reject the requested access", index);
        return result;
    }

    const std::uint64_t offset = effective_address - entry.epn;
    result.physical_address = entry.rpn + offset;
    result.status = MmuStatus::success();
    return result;
}

MsrState MsrState::from_raw(std::uint32_t value) noexcept {
    constexpr std::uint32_t MSR_PR_MASK = 0x00004000U;
    constexpr std::uint32_t MSR_IS_MASK = 0x04000000U;
    constexpr std::uint32_t MSR_DS_MASK = 0x08000000U;
    constexpr std::uint32_t MSR_GS_MASK = 0x10000000U;

    MsrState state;
    state.raw = value;
    state.pr = (value & MSR_PR_MASK) != 0;
    state.is = (value & MSR_IS_MASK) != 0;
    state.ds = (value & MSR_DS_MASK) != 0;
    state.gs = (value & MSR_GS_MASK) != 0;
    return state;
}

ExternalPidContext ExternalPidContext::from_raw(std::uint32_t value) noexcept {
    ExternalPidContext context;
    context.raw = value;
    context.epr = (value & EPR_BIT) != 0;
    context.eas = (value & EAS_BIT) != 0;
    context.egs = (value & EGS_BIT) != 0;
    context.elpid = static_cast<std::uint8_t>((value & ELPID_MASK) >> ELPID_SHIFT);
    context.epid = static_cast<std::uint16_t>((value & EPID_MASK) >> EPID_SHIFT);
    return context;
}

std::uint32_t ExternalPidContext::to_raw() const noexcept {
    std::uint32_t value = 0;
    if (epr) value |= EPR_BIT;
    if (eas) value |= EAS_BIT;
    if (egs) value |= EGS_BIT;
    value |= (static_cast<std::uint32_t>(elpid) << ELPID_SHIFT) & ELPID_MASK;
    value |= static_cast<std::uint32_t>(epid) & EPID_MASK;
    return value;
}

TlbContext ExternalPidContext::translation_context() const noexcept {
    return TlbContext{elpid, egs, eas, epid};
}

const ExternalPidContext& ExternalPidRegisters::for_access(AccessKind access) const noexcept {
    if (access == AccessKind::Store) {
        return epsc;
    }
    return eplc;
}

AccessDecision AccessDecision::deny(MmuStatus status) {
    AccessDecision decision;
    decision.status = std::move(status);
    decision.allowed = false;
    return decision;
}

ExternalPidAdjudicator::ExternalPidAdjudicator(const Tlb1Controller& tlb1) : tlb1_(tlb1) {}

MmuStatus ExternalPidAdjudicator::check_credential(
    const MsrState& cpu, const ExternalPidContext& epc) const {
    if (cpu.pr && !epc.epr) {
        return MmuStatus::failure(
            FaultCode::ExternalEprForgery,
            "User-mode execution (MSR.PR=1) cannot use EPLC/EPSC.EPR=0 to claim supervisor privilege");
    }
    if (cpu.gs && !epc.egs) {
        return MmuStatus::failure(
            FaultCode::ExternalEgsForgery,
            "Guest execution (MSR.GS=1) cannot use EPLC/EPSC.EGS=0 to claim hypervisor context");
    }
    return MmuStatus::success();
}

AccessDecision ExternalPidAdjudicator::adjudicate(const ExternalAccessRequest& request) const {
    MmuStatus credential = check_credential(request.cpu, request.context);
    if (!credential.ok()) {
        return AccessDecision::deny(std::move(credential));
    }

    const TlbContext context = request.context.translation_context();
    const bool user_mode = request.context.effective_user_mode();
    TranslationResult translation = tlb1_.translate(
        context, request.effective_address, request.access, user_mode);

    AccessDecision decision;
    decision.status = translation.status;
    decision.entry_index = translation.entry_index;
    decision.entry = translation.entry;
    decision.physical_address = translation.physical_address;
    decision.allowed = translation.status.ok();
    return decision;
}

AccessDecision ExternalPidAdjudicator::adjudicate_register(
    std::uint64_t effective_address,
    AccessKind access,
    const MsrState& cpu,
    const ExternalPidRegisters& registers) const {
    return adjudicate(ExternalAccessRequest{
        cpu,
        registers.for_access(access),
        access,
        effective_address,
    });
}

BookeMmu::BookeMmu()
    : tlb1_(kTlb1DefaultCapacity), adjudicator_(tlb1_) {}

BookeMmu::BookeMmu(std::size_t tlb1_capacity)
    : tlb1_(tlb1_capacity), adjudicator_(tlb1_) {}

MmuStatus BookeMmu::write_mas(std::size_t index, std::uint32_t value) {
    return mas_.write(index, value);
}

std::uint32_t BookeMmu::read_mas(std::size_t index) const {
    return mas_[index];
}

MmuStatus BookeMmu::tlbwe() {
    return tlb1_.write_from_mas(mas_);
}

MmuStatus BookeMmu::tlbre(std::size_t index) {
    return tlb1_.read_to_mas(index, mas_);
}

InvalidationResult BookeMmu::tlbia() {
    InvalidationRequest request;
    request.mode = InvalidationRequest::Mode::All;
    return tlb1_.invalidate(request);
}

InvalidationResult BookeMmu::tlbivax(const TlbContext& context,
                                     std::uint64_t effective_address) {
    InvalidationRequest request;
    request.mode = InvalidationRequest::Mode::ByEffectiveAddress;
    request.context = context;
    request.effective_address = effective_address;
    return tlb1_.invalidate(request);
}

InvalidationResult BookeMmu::tlbilx_context(const TlbContext& context) {
    InvalidationRequest request;
    request.mode = InvalidationRequest::Mode::ByContext;
    request.context = context;
    return tlb1_.invalidate(request);
}

AccessDecision BookeMmu::adjudicate_external(const ExternalAccessRequest& request) const {
    return adjudicator_.adjudicate(request);
}

AccessDecision BookeMmu::adjudicate_external_instruction(
    std::uint64_t effective_address, AccessKind access, const MsrState& cpu) const {
    return adjudicator_.adjudicate_register(
        effective_address, access, cpu, external_pid_);
}

} // namespace gsb::booke
