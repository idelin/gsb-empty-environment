#include "ia64_memory/ia64_memory.h"

#include <algorithm>
#include <cstring>
#include <iomanip>
#include <limits>
#include <sstream>
#include <utility>

namespace ia64mem {

namespace {

constexpr std::uint64_t kPhysicalMask64 = std::numeric_limits<std::uint64_t>::max();

bool ranges_overlap(std::uint64_t first_base, std::uint64_t first_size,
                    std::uint64_t second_base, std::uint64_t second_size) noexcept {
    if (first_size == 0 || second_size == 0) {
        return false;
    }
    if (first_base > kPhysicalMask64 - first_size ||
        second_base > kPhysicalMask64 - second_size) {
        return false;
    }
    const std::uint64_t first_end = first_base + first_size;
    const std::uint64_t second_end = second_base + second_size;
    return first_base < second_end && second_base < first_end;
}

// Simulation of the IA-64 3-bit AR matrix. Values 4..6 encode the two views
// described by the architecture's R/RW, RX/RWX and RWX/RW encodings.
bool access_rights_allows(AccessType type, std::uint8_t ar,
                          std::uint8_t cpl, std::uint8_t pl) noexcept {
    const bool more_privileged_view = cpl < pl;
    bool read = false;
    bool write = false;
    bool execute = false;

    switch (ar) {
    case 0:  // R
        read = true;
        break;
    case 1:  // RX
        read = true;
        execute = true;
        break;
    case 2:  // RW
        read = true;
        write = true;
        break;
    case 3:  // RWX
        read = true;
        write = true;
        execute = true;
        break;
    case 4:  // R / RW
        read = true;
        write = more_privileged_view;
        break;
    case 5:  // RX / RWX
        read = true;
        execute = true;
        write = more_privileged_view;
        break;
    case 6:  // RWX / RW
        read = true;
        write = true;
        execute = more_privileged_view;
        break;
    case 7:  // X+promote / RX; EPC uses the dedicated gate path.
        execute = true;
        read = !more_privileged_view;
        break;
    default:
        return false;
    }

    switch (type) {
    case AccessType::Read:
        return read;
    case AccessType::Write:
        return write;
    case AccessType::Execute:
        return execute;
    }
    return false;
}

void decode_metadata_word(std::uint64_t word, TlbEntry& entry) {
    entry.present = (word & std::uint64_t{1}) != 0;
    entry.accessed = (word & std::uint64_t{2}) != 0;
    entry.dirty = (word & std::uint64_t{4}) != 0;
    entry.pl = static_cast<std::uint8_t>((word >> 3) & 0x3u);
    entry.access_rights = static_cast<std::uint8_t>((word >> 5) & 0x7u);
    entry.protection_key = static_cast<std::uint32_t>((word >> 8) & kProtectionKeyMask);
    entry.page_shift = static_cast<std::uint8_t>((word >> 32) & 0x3fu);
}

std::uint64_t encode_metadata_word(const TlbEntry& entry) noexcept {
    std::uint64_t word = 0;
    if (entry.present) {
        word |= std::uint64_t{1} << 0;
    }
    if (entry.accessed) {
        word |= std::uint64_t{1} << 1;
    }
    if (entry.dirty) {
        word |= std::uint64_t{1} << 2;
    }
    word |= static_cast<std::uint64_t>(entry.pl & 0x3u) << 3;
    word |= static_cast<std::uint64_t>(entry.access_rights & 0x7u) << 5;
    word |= static_cast<std::uint64_t>(entry.protection_key & kProtectionKeyMask) << 8;
    word |= static_cast<std::uint64_t>(entry.page_shift & 0x3fu) << 32;
    return word;
}

}  // namespace

const char* access_type_name(AccessType type) noexcept {
    switch (type) {
    case AccessType::Read:
        return "read";
    case AccessType::Write:
        return "write";
    case AccessType::Execute:
        return "execute";
    }
    return "unknown";
}

const char* vhpt_format_name(VhptFormat format) noexcept {
    return format == VhptFormat::Short ? "short VHPT" : "long VHPT";
}

const char* fault_code_name(FaultCode code) noexcept {
    switch (code) {
    case FaultCode::None: return "none";
    case FaultCode::AddressWrap: return "64-bit address wrap";
    case FaultCode::InvalidPageSize: return "invalid page size";
    case FaultCode::InvalidPrivilegeLevel: return "invalid privilege level";
    case FaultCode::InvalidRegionId: return "invalid region ID";
    case FaultCode::InvalidProtectionKey: return "invalid protection key";
    case FaultCode::InvalidAccessRights: return "invalid access rights";
    case FaultCode::InvalidRequest: return "invalid access request";
    case FaultCode::TlbMissWithoutVhpt: return "TLB miss with VHPT disabled";
    case FaultCode::VhptDisabled: return "VHPT disabled";
    case FaultCode::VhptNotFound: return "VHPT entry not found";
    case FaultCode::VhptMalformed: return "malformed VHPT entry";
    case FaultCode::TlbEntryInvalid: return "invalid TLB entry";
    case FaultCode::PageNotPresent: return "page not present";
    case FaultCode::PrivilegeDenied: return "privilege level denied";
    case FaultCode::AccessRightDenied: return "access rights denied";
    case FaultCode::KeyMissing: return "protection key miss";
    case FaultCode::KeyConflict: return "protection key conflict";
    case FaultCode::KeyReadDenied: return "protection key read disabled";
    case FaultCode::KeyWriteDenied: return "protection key write disabled";
    case FaultCode::KeyExecuteDenied: return "protection key execute disabled";
    case FaultCode::EpcNotGate: return "EPC target is not an AR=7 gate";
    case FaultCode::EpcPrivilegeCheckFailed: return "EPC TLB privilege check failed";
    case FaultCode::EpcDemotion: return "EPC privilege demotion rejected";
    case FaultCode::SpeculativeEpc: return "speculative EPC elevation rejected";
    case FaultCode::GateRangeCrossPage: return "EPC gate range crosses a privilege boundary";
    case FaultCode::FrameAlias: return "cross-region physical frame alias";
    case FaultCode::MemoryBounds: return "physical memory bounds violation";
    case FaultCode::MemoryBackendFailure: return "memory backend failure";
    }
    return "unknown fault";
}

std::string fault_description(FaultCode code, const std::string& detail) {
    std::string result = fault_code_name(code);
    if (!detail.empty()) {
        result += ": ";
        result += detail;
    }
    return result;
}

GlobalAddress GlobalAddress::from_region(std::uint32_t rid, std::uint64_t low61) noexcept {
    const std::uint32_t normalized_rid = rid & kRidMask;
    const std::uint64_t normalized_low = low61 & kLow61Mask;
    GlobalAddress address;
    address.low_ = normalized_low |
                   (static_cast<std::uint64_t>(normalized_rid & 0x7u) << 61);
    address.high_ = normalized_rid >> 3;
    return address;
}

std::string GlobalAddress::to_hex() const {
    std::ostringstream stream;
    stream << "0x" << std::hex << std::setfill('0')
           << std::setw(6) << high_
           << std::setw(16) << low_;
    return stream.str();
}

bool is_supported_page_shift(std::uint8_t shift) noexcept {
    return shift >= kMinimumPageShift && shift <= kMaximumPageShift;
}

bool is_supported_page_size(std::uint64_t size_bytes) noexcept {
    return size_bytes >= page_size_from_shift(kMinimumPageShift) &&
           size_bytes <= page_size_from_shift(kMaximumPageShift) &&
           (size_bytes & (size_bytes - 1)) == 0;
}

std::uint64_t page_size_from_shift(std::uint8_t shift) noexcept {
    if (!is_supported_page_shift(shift)) {
        return 0;
    }
    return std::uint64_t{1} << shift;
}

std::uint8_t region_index_of(std::uint64_t virtual_address) noexcept {
    return static_cast<std::uint8_t>((virtual_address >> 61) & 0x7u);
}

std::uint64_t low61_of(std::uint64_t virtual_address) noexcept {
    return virtual_address & kLow61Mask;
}

std::uint64_t page_base_of(std::uint64_t virtual_address,
                           std::uint8_t page_shift) noexcept {
    const std::uint64_t page_size = page_size_from_shift(page_shift);
    return virtual_address & ~(page_size - 1);
}

bool checked_range_end(std::uint64_t address, std::size_t length,
                       std::uint64_t& exclusive_end) noexcept {
    const std::uint64_t length64 = static_cast<std::uint64_t>(length);
    if (length64 > kPhysicalMask64 - address) {
        return false;
    }
    exclusive_end = address + length64;
    return true;
}

RegionRegister make_region_register(std::uint32_t rid,
                                     std::uint64_t preferred_page_size_bytes,
                                     bool vhpt_enabled) {
    RegionRegister register_value;
    register_value.rid = rid & kRidMask;
    register_value.vhpt_enabled = vhpt_enabled;
    register_value.ps_shift = kMinimumPageShift;
    for (std::uint8_t shift = kMinimumPageShift; shift <= kMaximumPageShift; ++shift) {
        if (page_size_from_shift(shift) == preferred_page_size_bytes) {
            register_value.ps_shift = shift;
            break;
        }
    }
    return register_value;
}

bool valid_region_register(const RegionRegister& rr) noexcept {
    return rr.rid <= kRidMask && is_supported_page_shift(rr.ps_shift);
}

bool valid_protection_key_register(const ProtectionKeyRegister& pkr) noexcept {
    return pkr.key <= kProtectionKeyMask;
}

bool valid_tlb_entry(const TlbEntry& entry) noexcept {
    if (!is_supported_page_shift(entry.page_shift)) {
        return false;
    }
    if (entry.pl > kMaxPrivilege || entry.access_rights > kGateAccessRights) {
        return false;
    }
    if (entry.protection_key > kProtectionKeyMask || entry.rid > kRidMask) {
        return false;
    }
    const std::uint64_t page_size = page_size_from_shift(entry.page_shift);
    if ((entry.virtual_base & (page_size - 1)) != 0) {
        return false;
    }
    if (region_index_of(entry.virtual_base) != entry.region) {
        return false;
    }
    if ((entry.physical_base & (page_size - 1)) != 0) {
        return false;
    }
    if (entry.physical_base > kPhysicalMask64 - page_size) {
        return false;
    }
    return true;
}

std::uint64_t encode_short_vhpt_word(const TlbEntry& entry) noexcept {
    std::uint64_t word = encode_metadata_word(entry);
    const std::uint64_t physical_frame_number = (entry.physical_base >> 12) & 0x03ffffffULL;
    word |= physical_frame_number << 38;
    return word;
}

bool decode_short_vhpt_word(std::uint64_t word, std::uint64_t virtual_base,
                            std::uint32_t rid, std::uint8_t region,
                            TlbEntry& output) {
    output = TlbEntry{};
    output.valid = true;
    decode_metadata_word(word, output);
    const std::uint64_t physical_frame_number = (word >> 38) & 0x03ffffffULL;
    output.physical_base = physical_frame_number << 12;
    output.virtual_base = virtual_base;
    output.rid = rid & kRidMask;
    output.region = region & 0x7u;
    return valid_tlb_entry(output);
}

std::array<std::uint64_t, 2> encode_long_vhpt(const TlbEntry& entry) noexcept {
    return {encode_metadata_word(entry), entry.physical_base};
}

bool decode_long_vhpt(std::uint64_t word0, std::uint64_t word1,
                      std::uint64_t virtual_base, std::uint32_t rid,
                      std::uint8_t region, TlbEntry& output) {
    output = TlbEntry{};
    output.valid = true;
    decode_metadata_word(word0, output);
    output.physical_base = word1;
    output.virtual_base = virtual_base;
    output.rid = rid & kRidMask;
    output.region = region & 0x7u;
    return valid_tlb_entry(output);
}

void Tlb::insert(const TlbEntry& entry) {
    for (TlbEntry& existing : entries_) {
        if (existing.virtual_base == entry.virtual_base &&
            existing.page_shift == entry.page_shift) {
            existing = entry;
            return;
        }
    }
    entries_.push_back(entry);
}

bool Tlb::erase(std::uint64_t virtual_base, std::uint8_t page_shift) {
    for (auto iterator = entries_.begin(); iterator != entries_.end(); ++iterator) {
        if (iterator->virtual_base == virtual_base && iterator->page_shift == page_shift) {
            entries_.erase(iterator);
            return true;
        }
    }
    return false;
}

void Tlb::clear() noexcept {
    entries_.clear();
}

const TlbEntry* Tlb::find(std::uint64_t virtual_address, std::uint32_t rid) const {
    const std::uint8_t region = region_index_of(virtual_address);
    for (const TlbEntry& entry : entries_) {
        if (!entry.valid || entry.region != region || entry.rid != (rid & kRidMask)) {
            continue;
        }
        if (!is_supported_page_shift(entry.page_shift)) {
            continue;
        }
        const std::uint64_t base = page_base_of(virtual_address, entry.page_shift);
        if (entry.virtual_base == base) {
            return &entry;
        }
    }
    return nullptr;
}

TlbEntry* Tlb::find(std::uint64_t virtual_address, std::uint32_t rid) {
    return const_cast<TlbEntry*>(
        static_cast<const Tlb&>(*this).find(virtual_address, rid));
}

void VhptTable::insert(const VhptEntry& entry) {
    for (VhptEntry& existing : entries_) {
        if (existing.region == entry.region && existing.rid == entry.rid &&
            existing.virtual_base == entry.virtual_base &&
            existing.format == entry.format) {
            existing = entry;
            return;
        }
    }
    entries_.push_back(entry);
}

void VhptTable::clear() noexcept {
    entries_.clear();
}

const VhptEntry* VhptTable::find(std::uint64_t virtual_address, std::uint32_t rid) const {
    const std::uint8_t region = region_index_of(virtual_address);
    for (const VhptEntry& entry : entries_) {
        if (entry.region != region || entry.rid != (rid & kRidMask)) {
            continue;
        }
        const std::uint8_t shift = entry.translation.page_shift;
        if (!is_supported_page_shift(shift)) {
            continue;
        }
        const std::uint64_t base = page_base_of(virtual_address, shift);
        if (entry.virtual_base == base || entry.translation.virtual_base == base) {
            return &entry;
        }
    }
    return nullptr;
}

VectorMemory::VectorMemory(std::size_t size_bytes) : storage_(size_bytes) {}

bool VectorMemory::read_physical(std::uint64_t physical_address, void* destination,
                                 std::size_t length) {
    if (length == 0) {
        return true;
    }
    if (physical_address > static_cast<std::uint64_t>(storage_.size()) ||
        length > storage_.size() - static_cast<std::size_t>(physical_address)) {
        return false;
    }
    std::memcpy(destination, storage_.data() + physical_address, length);
    return true;
}

bool VectorMemory::write_physical(std::uint64_t physical_address, const void* source,
                                 std::size_t length) {
    if (length == 0) {
        return true;
    }
    if (physical_address > static_cast<std::uint64_t>(storage_.size()) ||
        length > storage_.size() - static_cast<std::size_t>(physical_address)) {
        return false;
    }
    std::memcpy(storage_.data() + physical_address, source, length);
    return true;
}

ProtectionUnit::ProtectionUnit()
    : owned_memory_(4u * 1024u * 1024u), backend_(&owned_memory_) {
    initialize_defaults();
}

ProtectionUnit::ProtectionUnit(std::size_t ram_size_bytes)
    : owned_memory_(ram_size_bytes), backend_(&owned_memory_) {
    initialize_defaults();
}

ProtectionUnit::ProtectionUnit(MemoryBackend& backend)
    : owned_memory_(0), backend_(&backend) {
    initialize_defaults();
}

void ProtectionUnit::initialize_defaults() {
    for (RegionRegister& rr : regions_) {
        rr = make_region_register(0, 4096, false);
    }
    for (ProtectionKeyRegister& pkr : pkr_) {
        pkr = ProtectionKeyRegister{};
    }
    psr_ = ProcessorStatus{};
    alias_policy_ = AliasPolicy::CrossRegion;
}

void ProtectionUnit::clear_translation_state() noexcept {
    tlb_.clear();
    vhpt_.clear();
}

bool ProtectionUnit::set_cpl(std::uint8_t cpl) noexcept {
    if (cpl > kMaxPrivilege) {
        return false;
    }
    psr_.cpl = cpl;
    return true;
}

bool ProtectionUnit::return_to_privilege(std::uint8_t cpl) noexcept {
    return set_cpl(cpl);
}

FaultInfo ProtectionUnit::make_fault(FaultCode code, std::uint64_t address,
                                   std::uint8_t region, std::size_t page_index,
                                   const std::string& detail) const {
    FaultInfo fault;
    fault.code = code;
    fault.message = fault_description(code, detail);
    fault.address = address;
    fault.region = region;
    fault.page_index = page_index;
    return fault;
}

bool ProtectionUnit::resolve_page(std::uint64_t address, std::uint8_t region,
                                   const RegionRegister& rr, ResolvedPage& resolved,
                                   FaultInfo& fault) const {
    if (const TlbEntry* tlb_entry = tlb_.find(address, rr.rid)) {
        resolved.entry = *tlb_entry;
        resolved.from_tlb = true;
        resolved.vhpt_format = VhptFormat::Short;
        return true;
    }

    if (!rr.vhpt_enabled) {
        fault = make_fault(FaultCode::TlbMissWithoutVhpt, address, region, 0,
                           "RR.VE=0 and no matching TLB entry");
        return false;
    }

    const VhptEntry* vhpt_entry = vhpt_.find(address, rr.rid);
    if (vhpt_entry == nullptr) {
        fault = make_fault(FaultCode::VhptNotFound, address, region, 0,
                           "RR.VE=1 but no short/long VHPT entry matches");
        return false;
    }

    resolved.entry = vhpt_entry->translation;
    resolved.entry.valid = true;
    resolved.entry.region = region;
    resolved.entry.rid = rr.rid & kRidMask;
    if (is_supported_page_shift(resolved.entry.page_shift)) {
        resolved.entry.virtual_base = page_base_of(address, resolved.entry.page_shift);
    }
    resolved.from_tlb = false;
    resolved.vhpt_format = vhpt_entry->format;
    return true;
}

bool ProtectionUnit::check_pkr(const TlbEntry& entry, AccessType type,
                               int& pkr_index, FaultInfo& fault) const {
    pkr_index = -1;
    if (!psr_.protection_keys_enabled) {
        return true;
    }

    std::vector<int> matches;
    for (std::uint8_t index = 0; index < kPkrCount; ++index) {
        const ProtectionKeyRegister& pkr = pkr_[index];
        if (!pkr.valid) {
            continue;
        }
        if (!valid_protection_key_register(pkr)) {
            fault = make_fault(FaultCode::InvalidProtectionKey, entry.virtual_base,
                               entry.region, 0, "PKR key exceeds 24 bits");
            fault.pkr_index = index;
            fault.protection_key = pkr.key;
            return false;
        }
        if (pkr.key == entry.protection_key) {
            matches.push_back(static_cast<int>(index));
        }
    }

    if (matches.empty()) {
        fault = make_fault(FaultCode::KeyMissing, entry.virtual_base, entry.region, 0,
                           "no valid PKR contains TLB protection key");
        fault.protection_key = entry.protection_key & kProtectionKeyMask;
        return false;
    }

    if (matches.size() > 1) {
        std::string detail = "matching PKR indices:";
        for (int index : matches) {
            detail += ' ';
            detail += std::to_string(index);
        }
        fault = make_fault(FaultCode::KeyConflict, entry.virtual_base, entry.region, 0, detail);
        fault.protection_key = entry.protection_key & kProtectionKeyMask;
        fault.pkr_index = matches.front();
        return false;
    }

    pkr_index = matches.front();
    const ProtectionKeyRegister& match = pkr_[static_cast<std::size_t>(pkr_index)];
    bool disabled = false;
    FaultCode denied_code = FaultCode::AccessRightDenied;
    if (type == AccessType::Read) {
        disabled = match.read_disabled;
        denied_code = FaultCode::KeyReadDenied;
    } else if (type == AccessType::Write) {
        disabled = match.write_disabled;
        denied_code = FaultCode::KeyWriteDenied;
    } else {
        disabled = match.execute_disabled;
        denied_code = FaultCode::KeyExecuteDenied;
    }

    if (disabled) {
        fault = make_fault(denied_code, entry.virtual_base, entry.region, 0,
                           "matching PKR disables this access");
        fault.protection_key = entry.protection_key & kProtectionKeyMask;
        fault.pkr_index = pkr_index;
        return false;
    }
    return true;
}

bool ProtectionUnit::check_page_protection(const TlbEntry& entry, AccessType type,
                                           const RegionRegister& rr,
                                           FaultInfo& fault) const {
    (void)rr;
    if (psr_.cpl > kMaxPrivilege) {
        fault = make_fault(FaultCode::InvalidPrivilegeLevel, entry.virtual_base,
                           entry.region);
        return false;
    }

    // Level 0 is most privileged. A caller may use a page whose PL is numerically
    // equal to or greater than CPL (for example CPL=0 may access PL=3 pages).
    if (psr_.cpl > entry.pl) {
        fault = make_fault(FaultCode::PrivilegeDenied, entry.virtual_base, entry.region, 0,
                           "PSR.cpl=" + std::to_string(psr_.cpl) +
                           " is less privileged than TLB.PL=" + std::to_string(entry.pl));
        return false;
    }

    if (entry.access_rights > kGateAccessRights ||
        !access_rights_allows(type, entry.access_rights, psr_.cpl, entry.pl)) {
        fault = make_fault(FaultCode::AccessRightDenied, entry.virtual_base, entry.region, 0,
                           "AR=" + std::to_string(entry.access_rights) +
                           " does not permit " + access_type_name(type));
        return false;
    }

    int pkr_index = -1;
    return check_pkr(entry, type, pkr_index, fault);
}

bool ProtectionUnit::check_gate(const TlbEntry& entry, std::uint64_t address,
                                std::uint8_t region, FaultInfo& fault) const {
    if (entry.access_rights != kGateAccessRights) {
        fault = make_fault(FaultCode::EpcNotGate, address, region, 0,
                           "gate page AR=" + std::to_string(entry.access_rights) +
                           " but AR=7 is required");
        return false;
    }

    // EPC gate rule from the simulated IA-64 control model: the caller's CPL
    // must be numerically at least TLB.PL (same privilege or less privileged).
    if (psr_.cpl < entry.pl) {
        fault = make_fault(FaultCode::EpcPrivilegeCheckFailed, address, region, 0,
                           "PSR.cpl=" + std::to_string(psr_.cpl) +
                           " < TLB.PL=" + std::to_string(entry.pl));
        return false;
    }
    return true;
}

bool ProtectionUnit::check_frame_alias(const AccessPlanPage& candidate,
                                       const std::vector<AccessPlanPage>& planned) const {
    const auto same_mapping = [&](std::uint8_t region, std::uint32_t rid,
                                  std::uint64_t virtual_base,
                                  std::uint8_t shift) noexcept {
        return region == candidate.region && rid == candidate.rid &&
               virtual_base == candidate.page_virtual_base &&
               shift == candidate.page_shift;
    };

    const auto domain_conflicts = [&](std::uint8_t region, std::uint32_t rid,
                                       std::uint64_t virtual_base,
                                       std::uint8_t shift) noexcept {
        if (alias_policy_ == AliasPolicy::Disabled) {
            return false;
        }
        if (alias_policy_ == AliasPolicy::CrossRegion) {
            return region != candidate.region || rid != candidate.rid;
        }
        return !same_mapping(region, rid, virtual_base, shift);
    };

    for (const TlbEntry& entry : tlb_.entries()) {
        if (!entry.valid || !is_supported_page_shift(entry.page_shift)) {
            continue;
        }
        if (same_mapping(entry.region, entry.rid, entry.virtual_base, entry.page_shift)) {
            continue;
        }
        if (domain_conflicts(entry.region, entry.rid, entry.virtual_base,
                             entry.page_shift) &&
            ranges_overlap(candidate.physical_base, candidate.page_size,
                           entry.physical_base, page_size_from_shift(entry.page_shift))) {
            return false;
        }
    }

    for (const VhptEntry& entry : vhpt_.entries()) {
        const TlbEntry& pte = entry.translation;
        if (!is_supported_page_shift(pte.page_shift)) {
            continue;
        }
        if (same_mapping(entry.region, entry.rid, entry.virtual_base, pte.page_shift)) {
            continue;
        }
        if (domain_conflicts(entry.region, entry.rid, entry.virtual_base, pte.page_shift) &&
            ranges_overlap(candidate.physical_base, candidate.page_size,
                           pte.physical_base, page_size_from_shift(pte.page_shift))) {
            return false;
        }
    }

    for (const AccessPlanPage& previous : planned) {
        if (same_mapping(previous.region, previous.rid, previous.page_virtual_base,
                         previous.page_shift)) {
            continue;
        }
        if (domain_conflicts(previous.region, previous.rid, previous.page_virtual_base,
                             previous.page_shift) &&
            ranges_overlap(candidate.physical_base, candidate.page_size,
                           previous.physical_base, previous.page_size)) {
            return false;
        }
    }
    return true;
}

AccessResult ProtectionUnit::plan_access(const AccessRequest& request, bool gate_only,
                                         std::uint8_t epc_target,
                                         bool epc_speculative) const {
    AccessResult result;

    if (request.size == 0) {
        result.ok = true;
        return result;
    }
    if (request.type > AccessType::Execute) {
        result.fault = make_fault(FaultCode::InvalidRequest, request.address,
                                  region_index_of(request.address));
        return result;
    }
    if (psr_.cpl > kMaxPrivilege) {
        result.fault = make_fault(FaultCode::InvalidPrivilegeLevel, request.address,
                                  region_index_of(request.address));
        return result;
    }

    std::uint64_t exclusive_end = 0;
    if (!checked_range_end(request.address, request.size, exclusive_end)) {
        result.fault = make_fault(FaultCode::AddressWrap, request.address,
                                  region_index_of(request.address), 0,
                                  "address + length wraps 64-bit space");
        return result;
    }

    if (gate_only) {
        if (epc_target > kMaxPrivilege) {
            result.fault = make_fault(FaultCode::InvalidPrivilegeLevel, request.address,
                                      region_index_of(request.address), 0,
                                      "target PL must be 0..3");
            return result;
        }
        if (epc_speculative || psr_.speculative) {
            result.fault = make_fault(FaultCode::SpeculativeEpc, request.address,
                                      region_index_of(request.address), 0,
                                      "EPC cannot commit a privilege change in speculation");
            return result;
        }
        if (epc_target >= psr_.cpl) {
            result.fault = make_fault(FaultCode::EpcDemotion, request.address,
                                      region_index_of(request.address), 0,
                                      "target PL=" + std::to_string(epc_target) +
                                      " is not strictly smaller than CPL=" +
                                      std::to_string(psr_.cpl));
            return result;
        }
    }

    std::uint64_t cursor = request.address;
    std::size_t remaining = request.size;
    std::size_t page_index = 0;

    while (remaining > 0) {
        const std::uint8_t region = region_index_of(cursor);
        const RegionRegister& rr = regions_[region];
        if (!valid_region_register(rr)) {
            result.fault = make_fault(FaultCode::InvalidRegionId, cursor, region, page_index,
                                      "RR RID or preferred PS is invalid");
            return result;
        }

        ResolvedPage resolved;
        FaultInfo resolve_fault;
        if (!resolve_page(cursor, region, rr, resolved, resolve_fault)) {
            result.fault = std::move(resolve_fault);
            result.fault.page_index = page_index;
            return result;
        }

        TlbEntry entry = resolved.entry;
        if (!valid_tlb_entry(entry)) {
            const FaultCode code = resolved.from_tlb ? FaultCode::TlbEntryInvalid
                                                     : FaultCode::VhptMalformed;
            result.fault = make_fault(code, cursor, region, page_index,
                                      "page table entry has unsupported fields/alignment");
            return result;
        }
        if (!entry.present) {
            result.fault = make_fault(FaultCode::PageNotPresent, cursor, region, page_index,
                                      "P bit is clear");
            return result;
        }

        int pkr_index = -1;
        FaultInfo protection_fault;
        if (gate_only) {
            if (!check_gate(entry, cursor, region, protection_fault)) {
                protection_fault.page_index = page_index;
                result.fault = std::move(protection_fault);
                return result;
            }
            if (!check_pkr(entry, AccessType::Execute, pkr_index, protection_fault)) {
                protection_fault.page_index = page_index;
                result.fault = std::move(protection_fault);
                return result;
            }
        } else {
            if (!check_page_protection(entry, request.type, rr, protection_fault)) {
                protection_fault.page_index = page_index;
                result.fault = std::move(protection_fault);
                return result;
            }
            pkr_index = protection_fault.pkr_index;
        }

        const std::uint64_t page_size = page_size_from_shift(entry.page_shift);
        const std::uint64_t page_virtual_base = page_base_of(cursor, entry.page_shift);
        const std::size_t offset_in_page =
            static_cast<std::size_t>(cursor - page_virtual_base);
        const std::size_t bytes_to_page_end =
            static_cast<std::size_t>(page_size - static_cast<std::uint64_t>(offset_in_page));
        const std::size_t chunk = std::min(remaining, bytes_to_page_end);

        const std::uint64_t physical_address = entry.physical_base + offset_in_page;
        if (physical_address < entry.physical_base ||
            static_cast<std::uint64_t>(chunk) > kPhysicalMask64 - physical_address) {
            result.fault = make_fault(FaultCode::MemoryBounds, cursor, region, page_index,
                                      "translated physical segment wraps");
            return result;
        }

        AccessPlanPage page;
        page.request_address = cursor;
        page.page_virtual_base = page_virtual_base;
        page.page_size = page_size;
        page.page_shift = entry.page_shift;
        page.region = region;
        page.rid = rr.rid & kRidMask;
        page.global_address = GlobalAddress::from_region(rr.rid, low61_of(page_virtual_base));
        page.physical_base = entry.physical_base;
        page.physical_address = physical_address;
        page.offset_in_page = offset_in_page;
        page.byte_count = chunk;
        page.access_type = request.type;
        page.resolved_from_tlb = resolved.from_tlb;
        page.vhpt_format = resolved.vhpt_format;
        page.pkr_index = pkr_index;
        page.entry = entry;

        if (!check_frame_alias(page, result.pages)) {
            result.fault = make_fault(FaultCode::FrameAlias, cursor, region, page_index,
                                      "physical frame range overlaps a mapping in another "
                                      "region/RID or distinct virtual mapping");
            result.fault.protection_key = entry.protection_key;
            return result;
        }

        result.pages.push_back(page);
        cursor += chunk;
        remaining -= chunk;
        ++page_index;
    }

    result.ok = true;
    return result;
}

AccessResult ProtectionUnit::authorize(const AccessRequest& request) const {
    return plan_access(request);
}

AccessResult ProtectionUnit::authorize(std::uint64_t address, std::size_t size,
                                       AccessType type) const {
    return authorize(AccessRequest{address, size, type});
}

bool ProtectionUnit::transfer_data(const AccessResult& result, const void* buffer,
                                   bool is_write, FaultInfo& fault) const {
    if (buffer == nullptr) {
        const std::uint64_t address = result.pages.empty() ? 0
                                                            : result.pages.front().request_address;
        const std::uint8_t region = result.pages.empty() ? 0 : result.pages.front().region;
        fault = make_fault(FaultCode::InvalidRequest, address, region);
        return false;
    }
    if (backend_ == nullptr) {
        const std::uint64_t address = result.pages.empty() ? 0
                                                            : result.pages.front().request_address;
        const std::uint8_t region = result.pages.empty() ? 0 : result.pages.front().region;
        fault = make_fault(FaultCode::MemoryBackendFailure, address, region);
        return false;
    }

    std::size_t buffer_offset = 0;
    for (const AccessPlanPage& page : result.pages) {
        const auto* byte_buffer = static_cast<const std::uint8_t*>(buffer);
        bool success = false;
        if (is_write) {
            success = backend_->write_physical(
                page.physical_address, byte_buffer + buffer_offset, page.byte_count);
        } else {
            success = backend_->read_physical(
                page.physical_address, const_cast<std::uint8_t*>(byte_buffer) + buffer_offset,
                page.byte_count);
        }
        if (!success) {
            fault = make_fault(FaultCode::MemoryBounds, page.request_address, page.region, 0,
                               "backend rejected translated physical segment");
            return false;
        }
        buffer_offset += page.byte_count;
    }
    return true;
}

void ProtectionUnit::commit_metadata(const AccessResult& result, AccessType type) {
    for (const AccessPlanPage& page : result.pages) {
        TlbEntry updated = page.entry;
        updated.valid = true;
        updated.accessed = true;
        if (type == AccessType::Write) {
            updated.dirty = true;
        }

        if (page.resolved_from_tlb) {
            if (TlbEntry* existing = tlb_.find(page.request_address, page.rid)) {
                existing->accessed = true;
                if (type == AccessType::Write) {
                    existing->dirty = true;
                }
                continue;
            }
        }
        tlb_.insert(updated);
    }
}

AccessResult ProtectionUnit::read(std::uint64_t address, void* destination,
                                  std::size_t size) {
    AccessResult result = plan_access(AccessRequest{address, size, AccessType::Read});
    if (!result.ok) {
        return result;
    }

    FaultInfo transfer_fault;
    if (!transfer_data(result, destination, false, transfer_fault)) {
        result.ok = false;
        result.fault = std::move(transfer_fault);
        return result;
    }

    commit_metadata(result, AccessType::Read);
    result.bytes_transferred = size;
    return result;
}

AccessResult ProtectionUnit::write(std::uint64_t address, const void* source,
                                   std::size_t size) {
    AccessResult result = plan_access(AccessRequest{address, size, AccessType::Write});
    if (!result.ok) {
        return result;
    }

    FaultInfo transfer_fault;
    if (!transfer_data(result, source, true, transfer_fault)) {
        result.ok = false;
        result.fault = std::move(transfer_fault);
        return result;
    }

    commit_metadata(result, AccessType::Write);
    result.bytes_transferred = size;
    return result;
}

AccessResult ProtectionUnit::fetch(std::uint64_t address) {
    AccessResult result = plan_access(AccessRequest{address, 1, AccessType::Execute});
    if (!result.ok) {
        return result;
    }
    commit_metadata(result, AccessType::Execute);
    result.bytes_transferred = 1;
    return result;
}

EpcResult ProtectionUnit::epc_enter(const EpcRequest& request) {
    EpcResult result;
    result.previous_cpl = psr_.cpl;
    result.cpl = psr_.cpl;

    AccessRequest access_request{request.gate_address, request.gate_length,
                                 AccessType::Execute};
    AccessResult planned = plan_access(access_request, true, request.target_pl,
                                       request.speculative);
    if (!planned.ok) {
        result.fault = std::move(planned.fault);
        return result;
    }

    commit_metadata(planned, AccessType::Execute);
    psr_.cpl = request.target_pl;
    result.ok = true;
    result.cpl = psr_.cpl;
    if (!planned.pages.empty()) {
        result.gate = planned.pages.front();
    }
    return result;
}

EpcResult ProtectionUnit::epc_enter(std::uint64_t gate_address, std::uint8_t target_pl,
                                   bool speculative, std::size_t gate_length) {
    return epc_enter(EpcRequest{gate_address, target_pl, speculative, gate_length});
}

}  // namespace ia64mem
