#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace vmx::ept {

using PhysicalAddress = std::uint64_t;
using GuestPhysicalAddress = std::uint64_t;
using VmId = std::uint64_t;

inline constexpr VmId kNoVm = std::numeric_limits<VmId>::max();

enum class MemoryType : std::uint8_t {
    uc = 0,
    wc = 1,
    reserved_2 = 2,
    reserved_3 = 3,
    wt = 4,
    wp = 5,
    wb = 6,
    reserved_7 = 7,
};

enum class PageWalkLength : std::uint8_t {
    four_level = 3,
    five_level = 4,
};

enum class TableLevel : std::uint8_t {
    pt = 1,
    pd = 2,
    pdpt = 3,
    pml4 = 4,
    pml5 = 5,
};

enum class HpaKind : std::uint8_t {
    private_ram,
    shared_readonly,
    hypervisor_sensitive,
    vmcs,
    mmio,
};

enum class ErrorCode : std::uint16_t {
    invalid_hardware_profile,
    eptp_memory_type,
    eptp_page_walk_length,
    eptp_reserved_bits,
    entry_invalid_emt,
    entry_write_only,
    entry_execute_only_unsupported,
    entry_ps_misplaced,
    entry_large_page_misaligned,
    entry_large_page_out_of_range,
    entry_child_restores_write,
    entry_child_restores_execute,
    entry_child_restores_user_execute,
    leaf_wx_violation,
    table_read_failed,
    page_table_cycle,
    hpa_unknown,
    hpa_range_not_fully_owned,
    shared_readonly_write,
    shared_readonly_unauthorized,
    hypervisor_sensitive_mapping,
    vmcs_sensitive_mapping,
    cross_vm_write_alias,
    cross_vm_read_alias,
    large_page_hpa_overrun,
    duplicate_vm_id,
};

inline std::string_view to_string(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::invalid_hardware_profile:
        return "invalid hardware profile";
    case ErrorCode::eptp_memory_type:
        return "EPTP memory type is not UC or WB";
    case ErrorCode::eptp_page_walk_length:
        return "EPTP page-walk length is not 4-level or 5-level";
    case ErrorCode::eptp_reserved_bits:
        return "EPTP reserved bits are set";
    case ErrorCode::entry_invalid_emt:
        return "EPT entry uses a reserved memory type";
    case ErrorCode::entry_write_only:
        return "EPT entry is write-only";
    case ErrorCode::entry_execute_only_unsupported:
        return "execute-only EPT entry is not supported";
    case ErrorCode::entry_ps_misplaced:
        return "EPT large-page bit is at an invalid level";
    case ErrorCode::entry_large_page_misaligned:
        return "EPT large-page physical address is misaligned";
    case ErrorCode::entry_large_page_out_of_range:
        return "EPT large-page physical range exceeds MAXPHYADDR";
    case ErrorCode::entry_child_restores_write:
        return "child EPT entry restores a write permission revoked by an ancestor";
    case ErrorCode::entry_child_restores_execute:
        return "child EPT entry restores an execute permission revoked by an ancestor";
    case ErrorCode::entry_child_restores_user_execute:
        return "child EPT entry restores user execute revoked by an ancestor";
    case ErrorCode::leaf_wx_violation:
        return "effective leaf permissions violate W XOR X";
    case ErrorCode::table_read_failed:
        return "EPT page-table read failed";
    case ErrorCode::page_table_cycle:
        return "EPT page-table cycle detected";
    case ErrorCode::hpa_unknown:
        return "mapped HPA is absent from the ownership table";
    case ErrorCode::hpa_range_not_fully_owned:
        return "mapped HPA range is not fully covered by one authorization";
    case ErrorCode::shared_readonly_write:
        return "writable mapping of a read-only shared HPA";
    case ErrorCode::shared_readonly_unauthorized:
        return "read-only shared HPA is not authorized for this VM";
    case ErrorCode::hypervisor_sensitive_mapping:
        return "mapping targets a hypervisor-sensitive HPA";
    case ErrorCode::vmcs_sensitive_mapping:
        return "mapping targets a VMCS-sensitive HPA";
    case ErrorCode::cross_vm_write_alias:
        return "writable cross-VM HPA alias";
    case ErrorCode::cross_vm_read_alias:
        return "unauthorized cross-VM HPA read alias";
    case ErrorCode::large_page_hpa_overrun:
        return "large-page HPA range overruns an ownership boundary";
    case ErrorCode::duplicate_vm_id:
        return "duplicate VM identifier";
    }
    return "unknown EPT validation error";
}

struct HardwareProfile {
    std::uint8_t max_phy_addr = 52;
    bool execute_only_supported = false;
    bool mbec_enabled = false;
};

struct ValidationPolicy {
    bool enforce_wx = true;
    bool require_known_hpa = true;
};

constexpr std::uint64_t low_bits(unsigned count) noexcept {
    return count >= 64U ? std::numeric_limits<std::uint64_t>::max()
                        : (std::uint64_t{1} << count) - std::uint64_t{1};
}

constexpr std::uint64_t bit(unsigned index) noexcept {
    return std::uint64_t{1} << index;
}

inline std::uint64_t read_le64(const std::uint8_t* bytes) noexcept {
    std::uint64_t value = 0;
    for (unsigned index = 0; index < 8U; ++index) {
        value |= static_cast<std::uint64_t>(bytes[index]) << (index * 8U);
    }
    return value;
}

inline void write_le64(std::uint8_t* bytes, std::uint64_t value) noexcept {
    for (unsigned index = 0; index < 8U; ++index) {
        bytes[index] = static_cast<std::uint8_t>((value >> (index * 8U)) & 0xFFU);
    }
}

constexpr unsigned table_shift(TableLevel level) noexcept {
    switch (level) {
    case TableLevel::pt:
        return 12U;
    case TableLevel::pd:
        return 21U;
    case TableLevel::pdpt:
        return 30U;
    case TableLevel::pml4:
        return 39U;
    case TableLevel::pml5:
        return 48U;
    }
    return 12U;
}

constexpr TableLevel next_level(TableLevel level) noexcept {
    switch (level) {
    case TableLevel::pml5:
        return TableLevel::pml4;
    case TableLevel::pml4:
        return TableLevel::pdpt;
    case TableLevel::pdpt:
        return TableLevel::pd;
    case TableLevel::pd:
        return TableLevel::pt;
    case TableLevel::pt:
        return TableLevel::pt;
    }
    return TableLevel::pt;
}

inline bool valid_hardware_profile(const HardwareProfile& hardware) noexcept {
    return hardware.max_phy_addr >= 12U && hardware.max_phy_addr <= 52U;
}

inline std::uint64_t physical_address_mask(const HardwareProfile& hardware) noexcept {
    if (!valid_hardware_profile(hardware)) {
        return std::uint64_t{0};
    }
    return low_bits(hardware.max_phy_addr) & ~low_bits(12U);
}

struct Violation {
    ErrorCode code = ErrorCode::invalid_hardware_profile;
    VmId vm_id = kNoVm;
    unsigned level = 0;
    GuestPhysicalAddress gpa = 0;
    PhysicalAddress hpa = 0;
    std::uint64_t entry = 0;
    std::string detail;
};

class ValidationReport {
public:
    bool ok() const noexcept { return violations_.empty(); }

    const std::vector<Violation>& violations() const noexcept { return violations_; }

    std::size_t size() const noexcept { return violations_.size(); }

    void clear() noexcept { violations_.clear(); }

    bool contains(ErrorCode code) const noexcept {
        return std::any_of(violations_.begin(), violations_.end(),
                           [code](const Violation& item) { return item.code == code; });
    }

    void add(ErrorCode code, VmId vm_id = kNoVm, unsigned level = 0,
             GuestPhysicalAddress gpa = 0, PhysicalAddress hpa = 0,
             std::uint64_t entry = 0, std::string detail = {}) {
        violations_.push_back(Violation{code, vm_id, level, gpa, hpa, entry, std::move(detail)});
    }

    void append(const ValidationReport& other) {
        violations_.insert(violations_.end(), other.violations_.begin(), other.violations_.end());
    }

private:
    std::vector<Violation> violations_;
};

struct Eptp {
    std::uint64_t raw = 0;
    MemoryType memory_type = MemoryType::uc;
    PageWalkLength page_walk_length = PageWalkLength::four_level;
    std::uint8_t encoded_walk_length = 3;
    bool ad_enabled = false;
    bool sss = false;
    PhysicalAddress root_hpa = 0;

    static bool decode(std::uint64_t raw_value, const HardwareProfile& hardware,
                       Eptp& result, ValidationReport* report = nullptr,
                       VmId vm_id = kNoVm) {
        result = Eptp{};
        result.raw = raw_value;
        result.memory_type = static_cast<MemoryType>(raw_value & low_bits(3U));
        result.encoded_walk_length =
            static_cast<std::uint8_t>((raw_value >> 3U) & low_bits(3U));
        result.page_walk_length = static_cast<PageWalkLength>(result.encoded_walk_length);
        result.ad_enabled = (raw_value & bit(6U)) != 0;
        result.sss = (raw_value & bit(7U)) != 0;
        result.root_hpa = raw_value & physical_address_mask(hardware);

        bool valid = true;
        if (!valid_hardware_profile(hardware)) {
            valid = false;
            if (report != nullptr) {
                report->add(ErrorCode::invalid_hardware_profile, vm_id);
            }
        }

        const std::uint64_t memory_type = raw_value & low_bits(3U);
        if (memory_type != static_cast<std::uint64_t>(MemoryType::uc) &&
            memory_type != static_cast<std::uint64_t>(MemoryType::wb)) {
            valid = false;
            if (report != nullptr) {
                report->add(ErrorCode::eptp_memory_type, vm_id, 0, 0, 0, raw_value);
            }
        }

        if (result.encoded_walk_length !=
                static_cast<std::uint8_t>(PageWalkLength::four_level) &&
            result.encoded_walk_length !=
                static_cast<std::uint8_t>(PageWalkLength::five_level)) {
            valid = false;
            if (report != nullptr) {
                report->add(ErrorCode::eptp_page_walk_length, vm_id, 0, 0, 0, raw_value);
            }
        }

        const std::uint64_t reserved_low = bit(11U) | bit(10U) | bit(9U) | bit(8U);
        const std::uint64_t reserved_high =
            valid_hardware_profile(hardware) ? ~low_bits(hardware.max_phy_addr)
                                             : std::uint64_t{0};
        if ((raw_value & (reserved_low | reserved_high)) != 0) {
            valid = false;
            if (report != nullptr) {
                report->add(ErrorCode::eptp_reserved_bits, vm_id, 0, 0, 0, raw_value);
            }
        }

        return valid;
    }

    static bool decode_le(const std::uint8_t* bytes, const HardwareProfile& hardware,
                          Eptp& result, ValidationReport* report = nullptr,
                          VmId vm_id = kNoVm) {
        return decode(read_le64(bytes), hardware, result, report, vm_id);
    }

    bool five_level() const noexcept {
        return page_walk_length == PageWalkLength::five_level;
    }
};

struct EptEntry {
    std::uint64_t raw = 0;
    bool read = false;
    bool write = false;
    bool execute = false;
    bool execute_user = false;
    bool ignore_pat = false;
    bool large_page = false;
    bool accessed = false;
    bool dirty = false;
    bool suppress_ve = false;
    MemoryType memory_type = MemoryType::uc;
    PhysicalAddress physical_address = 0;

    static EptEntry decode(std::uint64_t raw_value, const HardwareProfile& hardware) {
        EptEntry entry;
        entry.raw = raw_value;
        entry.read = (raw_value & bit(0U)) != 0;
        entry.write = (raw_value & bit(1U)) != 0;
        entry.execute = (raw_value & bit(2U)) != 0;
        entry.memory_type = static_cast<MemoryType>((raw_value >> 3U) & low_bits(3U));
        entry.ignore_pat = (raw_value & bit(6U)) != 0;
        entry.large_page = (raw_value & bit(7U)) != 0;
        entry.accessed = (raw_value & bit(8U)) != 0;
        entry.dirty = (raw_value & bit(9U)) != 0;
        entry.execute_user = (raw_value & bit(10U)) != 0;
        entry.physical_address = raw_value & physical_address_mask(hardware);
        entry.suppress_ve = (raw_value & bit(63U)) != 0;
        return entry;
    }

    static EptEntry decode_le(const std::uint8_t* bytes,
                              const HardwareProfile& hardware) {
        return decode(read_le64(bytes), hardware);
    }

    bool present() const noexcept { return read || write || execute; }

    bool present(bool mbec_enabled) const noexcept {
        return present() || (mbec_enabled && execute_user);
    }
};

inline EptEntry decode_ept_entry(std::uint64_t raw, const HardwareProfile& hardware) {
    return EptEntry::decode(raw, hardware);
}

inline EptEntry decode_ept_entry_le(const std::uint8_t* bytes,
                                    const HardwareProfile& hardware) {
    return EptEntry::decode_le(bytes, hardware);
}

struct Permissions {
    bool read = false;
    bool write = false;
    bool execute = false;
    bool user_execute = false;

    bool executable() const noexcept { return execute || user_execute; }
};

struct Mapping {
    VmId vm_id = kNoVm;
    GuestPhysicalAddress gpa = 0;
    PhysicalAddress hpa = 0;
    std::uint64_t size = 0;
    TableLevel leaf_level = TableLevel::pt;
    bool large_page = false;
    Permissions permissions;
    EptEntry leaf_entry;
};

struct WalkStats {
    std::uint64_t tables_read = 0;
    std::uint64_t entries_read = 0;
    std::uint64_t leaf_mappings = 0;
};

struct EptWalkResult {
    ValidationReport report;
    std::vector<Mapping> mappings;
    WalkStats stats;
};

using PhysicalReader = std::function<bool(PhysicalAddress, std::uint64_t&)>;
using MappingVisitor = std::function<bool(const Mapping&)>;

class EptValidator {
public:
    explicit EptValidator(HardwareProfile hardware = {},
                          ValidationPolicy policy = {})
        : hardware_(hardware), policy_(policy) {}

    const HardwareProfile& hardware() const noexcept { return hardware_; }

    const ValidationPolicy& policy() const noexcept { return policy_; }

    EptWalkResult validate(std::uint64_t eptp_raw, const PhysicalReader& reader,
                           VmId vm_id = kNoVm,
                           const MappingVisitor& visitor = {}) const {
        EptWalkResult result;
        if (!valid_hardware_profile(hardware_)) {
            result.report.add(ErrorCode::invalid_hardware_profile, vm_id);
            return result;
        }
        if (!reader) {
            result.report.add(ErrorCode::table_read_failed, vm_id);
            return result;
        }

        Eptp eptp;
        if (!Eptp::decode(eptp_raw, hardware_, eptp, &result.report, vm_id)) {
            return result;
        }

        WalkState state{reader, vm_id, result, visitor, false, {}};
        state.path.push_back(eptp.root_hpa);
        const TableLevel root_level = eptp.five_level() ? TableLevel::pml5 : TableLevel::pml4;
        walk_table(eptp.root_hpa, root_level, 0, Permissions{true, true, true, true}, state);
        return result;
    }

    EptWalkResult validate_le(const std::uint8_t* eptp_bytes, const PhysicalReader& reader,
                              VmId vm_id = kNoVm,
                              const MappingVisitor& visitor = {}) const {
        return validate(read_le64(eptp_bytes), reader, vm_id, visitor);
    }

private:
    struct WalkState {
        const PhysicalReader& reader;
        VmId vm_id;
        EptWalkResult& result;
        const MappingVisitor& visitor;
        bool stopped;
        std::vector<PhysicalAddress> path;
    };

    static Permissions entry_permissions(const EptEntry& entry,
                                         const HardwareProfile& hardware) noexcept {
        return Permissions{entry.read, entry.write, entry.execute,
                           hardware.mbec_enabled && entry.execute_user};
    }

    static Permissions intersect_permissions(const Permissions& parent,
                                             const Permissions& child) noexcept {
        return Permissions{parent.read && child.read, parent.write && child.write,
                           parent.execute && child.execute,
                           parent.user_execute && child.user_execute};
    }

    bool validate_entry(const EptEntry& entry, TableLevel level,
                        std::uint64_t gpa, WalkState& state) const {
        bool valid = true;
        const std::uint64_t entry_value = entry.raw;

        if (entry.write && !entry.read) {
            valid = false;
            state.result.report.add(ErrorCode::entry_write_only, state.vm_id,
                                    static_cast<unsigned>(level), gpa,
                                    entry.physical_address, entry_value);
        }

        if (entry.memory_type == MemoryType::reserved_2 ||
            entry.memory_type == MemoryType::reserved_3 ||
            entry.memory_type == MemoryType::reserved_7) {
            valid = false;
            state.result.report.add(ErrorCode::entry_invalid_emt, state.vm_id,
                                    static_cast<unsigned>(level), gpa,
                                    entry.physical_address, entry_value);
        }

        if (entry.large_page && level != TableLevel::pd &&
            level != TableLevel::pdpt) {
            valid = false;
            state.result.report.add(ErrorCode::entry_ps_misplaced, state.vm_id,
                                    static_cast<unsigned>(level), gpa,
                                    entry.physical_address, entry_value);
        }

        const bool user_execute = hardware_.mbec_enabled && entry.execute_user;
        const bool execute_requested = entry.execute || user_execute;
        if (!entry.read && !entry.write && execute_requested &&
            !hardware_.execute_only_supported) {
            valid = false;
            state.result.report.add(ErrorCode::entry_execute_only_unsupported,
                                    state.vm_id, static_cast<unsigned>(level), gpa,
                                    entry.physical_address, entry_value);
        }

        if (entry.large_page && level == TableLevel::pdpt &&
            (entry.physical_address & low_bits(30U)) != 0) {
            valid = false;
            state.result.report.add(ErrorCode::entry_large_page_misaligned,
                                    state.vm_id, static_cast<unsigned>(level), gpa,
                                    entry.physical_address, entry_value);
        }

        if (entry.large_page && level == TableLevel::pd &&
            (entry.physical_address & low_bits(21U)) != 0) {
            valid = false;
            state.result.report.add(ErrorCode::entry_large_page_misaligned,
                                    state.vm_id, static_cast<unsigned>(level), gpa,
                                    entry.physical_address, entry_value);
        }

        return valid;
    }

    void walk_table(PhysicalAddress table_hpa, TableLevel level,
                    GuestPhysicalAddress gpa_prefix, Permissions inherited,
                    WalkState& state) const {
        if (state.stopped) {
            return;
        }
        ++state.result.stats.tables_read;

        const unsigned shift = table_shift(level);
        for (std::uint64_t index = 0; index < 512U; ++index) {
            if (state.stopped) {
                return;
            }
            const PhysicalAddress entry_hpa = table_hpa + index * 8U;
            std::uint64_t raw = 0;
            ++state.result.stats.entries_read;
            if (!state.reader(entry_hpa, raw)) {
                state.result.report.add(ErrorCode::table_read_failed, state.vm_id,
                                        static_cast<unsigned>(level),
                                        gpa_prefix | (index << shift), entry_hpa, 0);
                continue;
            }
            if (raw == 0) {
                continue;
            }

            const EptEntry entry = EptEntry::decode(raw, hardware_);
            const GuestPhysicalAddress gpa = gpa_prefix | (index << shift);
            if (!validate_entry(entry, level, gpa, state)) {
                continue;
            }
            if (!entry.present(hardware_.mbec_enabled)) {
                continue;
            }

            if (entry.write && !inherited.write) {
                state.result.report.add(ErrorCode::entry_child_restores_write,
                                        state.vm_id, static_cast<unsigned>(level),
                                        gpa, entry.physical_address, raw);
            }
            if (entry.execute && !inherited.execute) {
                state.result.report.add(ErrorCode::entry_child_restores_execute,
                                        state.vm_id, static_cast<unsigned>(level),
                                        gpa, entry.physical_address, raw);
            }
            if (hardware_.mbec_enabled && entry.execute_user &&
                !inherited.user_execute) {
                state.result.report.add(ErrorCode::entry_child_restores_user_execute,
                                        state.vm_id, static_cast<unsigned>(level),
                                        gpa, entry.physical_address, raw);
            }

            const Permissions effective =
                intersect_permissions(inherited, entry_permissions(entry, hardware_));
            const bool leaf =
                level == TableLevel::pt ||
                (entry.large_page &&
                 (level == TableLevel::pd || level == TableLevel::pdpt));

            if (leaf) {
                const std::uint64_t page_size = std::uint64_t{1} << shift;
                const PhysicalAddress hpa = entry.physical_address;
                const std::uint64_t max_address = low_bits(hardware_.max_phy_addr);
                const std::uint64_t last_page_byte = page_size - 1U;
                if (hpa > max_address - last_page_byte) {
                    state.result.report.add(
                        ErrorCode::entry_large_page_out_of_range, state.vm_id,
                        static_cast<unsigned>(level), gpa, hpa, raw);
                }
                if (policy_.enforce_wx && effective.write &&
                    (effective.execute || effective.user_execute)) {
                    state.result.report.add(ErrorCode::leaf_wx_violation, state.vm_id,
                                            static_cast<unsigned>(level), gpa, hpa, raw);
                }

                Mapping mapping;
                mapping.vm_id = state.vm_id;
                mapping.gpa = gpa;
                mapping.hpa = hpa;
                mapping.size = page_size;
                mapping.leaf_level = level;
                mapping.large_page = entry.large_page;
                mapping.permissions = effective;
                mapping.leaf_entry = entry;
                state.result.mappings.push_back(mapping);
                ++state.result.stats.leaf_mappings;
                if (state.visitor && !state.visitor(mapping)) {
                    state.stopped = true;
                    return;
                }
                continue;
            }

            const PhysicalAddress child_table = entry.physical_address;
            if (std::find(state.path.begin(), state.path.end(), child_table) !=
                state.path.end()) {
                state.result.report.add(ErrorCode::page_table_cycle, state.vm_id,
                                        static_cast<unsigned>(level), gpa, child_table,
                                        raw);
                continue;
            }

            state.path.push_back(child_table);
            walk_table(child_table, next_level(level), gpa, effective, state);
            state.path.pop_back();
        }
    }

    HardwareProfile hardware_;
    ValidationPolicy policy_;
};

struct HpaRegion {
    PhysicalAddress base = 0;
    std::uint64_t size = 0;
    HpaKind kind = HpaKind::mmio;
    VmId owner = kNoVm;
    VmId grantee = kNoVm;
};

class HpaOwnership {
public:
    bool add_private_ram(VmId vm_id, PhysicalAddress base, std::uint64_t size) {
        return add_region(HpaRegion{base, size, HpaKind::private_ram, vm_id, kNoVm});
    }

    bool add_shared_readonly(VmId vm_id, PhysicalAddress base, std::uint64_t size) {
        return add_region(HpaRegion{base, size, HpaKind::shared_readonly, kNoVm, vm_id});
    }

    bool add_hypervisor_sensitive(PhysicalAddress base, std::uint64_t size) {
        return add_region(HpaRegion{base, size, HpaKind::hypervisor_sensitive, kNoVm, kNoVm});
    }

    bool add_vmcs(VmId vm_id, PhysicalAddress base, std::uint64_t size) {
        return add_region(HpaRegion{base, size, HpaKind::vmcs, vm_id, kNoVm});
    }

    bool add_mmio(VmId vm_id, PhysicalAddress base, std::uint64_t size) {
        return add_region(HpaRegion{base, size, HpaKind::mmio, vm_id, kNoVm});
    }

    bool add_region(const HpaRegion& region) {
        if (region.size == 0 ||
            region.base > std::numeric_limits<PhysicalAddress>::max() - region.size) {
            return false;
        }
        if ((region.kind == HpaKind::private_ram ||
             region.kind == HpaKind::shared_readonly ||
             region.kind == HpaKind::vmcs) &&
            region.owner == kNoVm && region.grantee == kNoVm) {
            return false;
        }
        regions_.push_back(region);
        return true;
    }

    const std::vector<HpaRegion>& regions() const noexcept { return regions_; }

private:
    std::vector<HpaRegion> regions_;
};

struct VmEpt {
    VmId vm_id = kNoVm;
    std::uint64_t eptp = 0;
    PhysicalReader read;
};

struct MultiVmResult {
    ValidationReport report;
    std::vector<Mapping> mappings;
    WalkStats stats;
};

class MultiVmValidator {
public:
    explicit MultiVmValidator(HardwareProfile hardware = {},
                              ValidationPolicy policy = {})
        : hardware_(hardware), policy_(policy) {}

    MultiVmResult validate(const std::vector<VmEpt>& vms, const HpaOwnership& ownership,
                           const MappingVisitor& visitor = {}) const {
        MultiVmResult result;
        EptValidator validator(hardware_, policy_);

        for (std::size_t index = 0; index < vms.size(); ++index) {
            const VmEpt& vm = vms[index];
            for (std::size_t prior = 0; prior < index; ++prior) {
                if (vms[prior].vm_id == vm.vm_id) {
                    result.report.add(ErrorCode::duplicate_vm_id, vm.vm_id);
                }
            }

            EptWalkResult walk = validator.validate(vm.eptp, vm.read, vm.vm_id, visitor);
            result.report.append(walk.report);
            result.mappings.insert(result.mappings.end(), walk.mappings.begin(),
                                   walk.mappings.end());
            result.stats.tables_read += walk.stats.tables_read;
            result.stats.entries_read += walk.stats.entries_read;
            result.stats.leaf_mappings += walk.stats.leaf_mappings;
        }

        for (const Mapping& mapping : result.mappings) {
            check_mapping_ownership(mapping, ownership, policy_, result.report);
        }
        check_writable_aliases(result.mappings, result.report);
        return result;
    }

private:
    static std::uint64_t range_end(PhysicalAddress base, std::uint64_t size) noexcept {
        return base + size;
    }

    static bool overlaps(PhysicalAddress first_base, std::uint64_t first_size,
                         PhysicalAddress second_base, std::uint64_t second_size) noexcept {
        return first_base < range_end(second_base, second_size) &&
               second_base < range_end(first_base, first_size);
    }

    static void check_mapping_ownership(const Mapping& mapping,
                                        const HpaOwnership& ownership,
                                        const ValidationPolicy& policy,
                                        ValidationReport& report) {
        const PhysicalAddress range_begin = mapping.hpa;
        const std::uint64_t range_size = mapping.size;
        const PhysicalAddress range_last = range_end(range_begin, range_size);
        std::vector<PhysicalAddress> boundaries;
        boundaries.push_back(range_begin);
        boundaries.push_back(range_last);
        for (const HpaRegion& region : ownership.regions()) {
            if (!overlaps(range_begin, range_size, region.base, region.size)) {
                continue;
            }
            boundaries.push_back(std::max(range_begin, region.base));
            boundaries.push_back(std::min(range_last, range_end(region.base, region.size)));
        }
        std::sort(boundaries.begin(), boundaries.end());
        boundaries.erase(std::unique(boundaries.begin(), boundaries.end()),
                         boundaries.end());

        bool saw_region = false;
        bool foreign_region = false;
        bool sensitive_region = false;
        bool covered = true;
        bool reported_cross_write = false;
        bool reported_cross_read = false;
        bool reported_shared_write = false;
        bool reported_shared_unauthorized = false;
        bool reported_hypervisor = false;
        bool reported_vmcs = false;
        bool reported_unknown = false;

        for (std::size_t index = 0; index + 1U < boundaries.size(); ++index) {
            const PhysicalAddress segment_begin = boundaries[index];
            const PhysicalAddress segment_end = boundaries[index + 1U];
            if (segment_begin == segment_end) {
                continue;
            }

            bool private_owner = false;
            bool shared_owner = false;
            bool mmio_owner = false;
            bool foreign_private = false;
            bool foreign_shared = false;
            bool foreign_mmio = false;
            bool hypervisor = false;
            bool vmcs = false;
            bool has_region = false;

            for (const HpaRegion& region : ownership.regions()) {
                const PhysicalAddress region_end = range_end(region.base, region.size);
                if (region.base > segment_begin || region_end < segment_end) {
                    continue;
                }
                has_region = true;
                switch (region.kind) {
                case HpaKind::private_ram:
                    if (region.owner == mapping.vm_id) {
                        private_owner = true;
                    } else {
                        foreign_private = true;
                    }
                    break;
                case HpaKind::shared_readonly:
                    if (region.grantee == mapping.vm_id) {
                        shared_owner = true;
                    } else {
                        foreign_shared = true;
                    }
                    break;
                case HpaKind::hypervisor_sensitive:
                    hypervisor = true;
                    break;
                case HpaKind::vmcs:
                    vmcs = true;
                    break;
                case HpaKind::mmio:
                    if (region.owner == mapping.vm_id || region.owner == kNoVm) {
                        mmio_owner = true;
                    } else {
                        foreign_mmio = true;
                    }
                    break;
                }
            }

            saw_region = saw_region || has_region;
            if (!has_region) {
                covered = false;
                if (policy.require_known_hpa && !reported_unknown) {
                    report.add(ErrorCode::hpa_unknown, mapping.vm_id,
                               static_cast<unsigned>(mapping.leaf_level), mapping.gpa,
                               segment_begin, mapping.leaf_entry.raw);
                    reported_unknown = true;
                }
                continue;
            }

            if (hypervisor && !reported_hypervisor) {
                report.add(ErrorCode::hypervisor_sensitive_mapping, mapping.vm_id,
                           static_cast<unsigned>(mapping.leaf_level), mapping.gpa,
                           segment_begin, mapping.leaf_entry.raw);
                reported_hypervisor = true;
                sensitive_region = true;
            }
            if (vmcs && !reported_vmcs) {
                report.add(ErrorCode::vmcs_sensitive_mapping, mapping.vm_id,
                           static_cast<unsigned>(mapping.leaf_level), mapping.gpa,
                           segment_begin, mapping.leaf_entry.raw);
                reported_vmcs = true;
                sensitive_region = true;
            }

            const bool authorized =
                private_owner || mmio_owner || (shared_owner && !mapping.permissions.write);
            if (!authorized) {
                covered = false;
                if (shared_owner && mapping.permissions.write) {
                    if (!reported_shared_write) {
                        report.add(ErrorCode::shared_readonly_write, mapping.vm_id,
                                   static_cast<unsigned>(mapping.leaf_level),
                                   mapping.gpa, segment_begin, mapping.leaf_entry.raw);
                        reported_shared_write = true;
                    }
                }
                if (foreign_shared) {
                    foreign_region = true;
                    if (!reported_shared_unauthorized) {
                        report.add(ErrorCode::shared_readonly_unauthorized,
                                   mapping.vm_id,
                                   static_cast<unsigned>(mapping.leaf_level),
                                   mapping.gpa, segment_begin, mapping.leaf_entry.raw);
                        reported_shared_unauthorized = true;
                    }
                }
                if (foreign_private || foreign_mmio) {
                    foreign_region = true;
                    if (mapping.permissions.write && !reported_cross_write) {
                        report.add(ErrorCode::cross_vm_write_alias, mapping.vm_id,
                                   static_cast<unsigned>(mapping.leaf_level),
                                   mapping.gpa, segment_begin, mapping.leaf_entry.raw);
                        reported_cross_write = true;
                    } else if (!mapping.permissions.write && !reported_cross_read) {
                        report.add(ErrorCode::cross_vm_read_alias, mapping.vm_id,
                                   static_cast<unsigned>(mapping.leaf_level),
                                   mapping.gpa, segment_begin, mapping.leaf_entry.raw);
                        reported_cross_read = true;
                    }
                }
            } else if (hypervisor || vmcs) {
                covered = false;
            }
        }

        if (!covered) {
            if (saw_region && !reported_unknown && !reported_cross_write &&
                !reported_cross_read && !reported_shared_write &&
                !reported_shared_unauthorized && !reported_hypervisor &&
                !reported_vmcs) {
                report.add(ErrorCode::hpa_range_not_fully_owned, mapping.vm_id,
                           static_cast<unsigned>(mapping.leaf_level), mapping.gpa,
                           mapping.hpa, mapping.leaf_entry.raw);
            }
        }

        if (mapping.large_page && (!covered || foreign_region || sensitive_region)) {
            report.add(ErrorCode::large_page_hpa_overrun, mapping.vm_id,
                       static_cast<unsigned>(mapping.leaf_level), mapping.gpa,
                       mapping.hpa, mapping.leaf_entry.raw);
        }
    }

    static void check_writable_aliases(const std::vector<Mapping>& mappings,
                                       ValidationReport& report) {
        struct WriteRange {
            PhysicalAddress begin;
            PhysicalAddress end;
            VmId vm_id;
            const Mapping* mapping;
        };
        std::vector<WriteRange> writes;
        for (const Mapping& mapping : mappings) {
            if (mapping.permissions.write) {
                writes.push_back(WriteRange{mapping.hpa,
                                            range_end(mapping.hpa, mapping.size),
                                            mapping.vm_id, &mapping});
            }
        }
        std::sort(writes.begin(), writes.end(),
                  [](const WriteRange& left, const WriteRange& right) {
                      return left.begin < right.begin;
                  });

        for (std::size_t first = 0; first < writes.size(); ++first) {
            for (std::size_t second = first + 1; second < writes.size(); ++second) {
                if (writes[second].begin >= writes[first].end) {
                    break;
                }
                if (writes[first].vm_id == writes[second].vm_id) {
                    continue;
                }
                const PhysicalAddress overlap_begin =
                    std::max(writes[first].begin, writes[second].begin);
                report.add(ErrorCode::cross_vm_write_alias, writes[second].vm_id,
                           static_cast<unsigned>(writes[second].mapping->leaf_level),
                           writes[second].mapping->gpa, overlap_begin,
                           writes[second].mapping->leaf_entry.raw);
            }
        }
    }

    HardwareProfile hardware_;
    ValidationPolicy policy_;
};

}  // namespace vmx::ept

namespace ept_guard = vmx::ept;
