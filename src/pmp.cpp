#include "gsb/pmp.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace gsb::pmp {
namespace {

constexpr Permissions kNoPermissions{false, false, false};
constexpr Permissions kAllPermissions{true, true, true};

constexpr Permissions read_only() noexcept {
    return Permissions{true, false, false};
}

constexpr Permissions read_write() noexcept {
    return Permissions{true, true, false};
}

constexpr Permissions read_execute() noexcept {
    return Permissions{true, false, true};
}

constexpr Permissions read_write_execute() noexcept {
    return Permissions{true, true, true};
}

constexpr Permissions execute_only() noexcept {
    return Permissions{false, false, true};
}

constexpr bool permits(Permissions permissions, AccessType access) noexcept {
    switch (access) {
    case AccessType::Read:
        return permissions.read;
    case AccessType::Write:
        return permissions.write;
    case AccessType::Execute:
        return permissions.execute;
    }
    return false;
}

std::uint8_t count_trailing_ones(std::uint64_t value) noexcept {
    std::uint8_t count = 0U;
    while ((value & 1ULL) != 0ULL) {
        ++count;
        value >>= 1U;
        if (count == 64U) {
            break;
        }
    }
    return count;
}

bool is_executable_locked_rule(std::uint8_t cfg) noexcept {
    const bool locked = (cfg & kPmpL) != 0U;
    const bool read = (cfg & kPmpR) != 0U;
    const bool write = (cfg & kPmpW) != 0U;
    const bool execute = (cfg & kPmpX) != 0U;
    if (!locked) {
        return false;
    }
    // Under MML=1, LRWX 1010/1011 are shared executable rules even though
    // their raw X bit is the S/U capability bit. LRWX=1111 is shared
    // read-only and is therefore not restricted by Smepmp rule 4b.
    return (!read && write) || (!write && execute);
}

struct Endpoint {
    std::uint64_t value = 0U;
    bool top = false;
};

bool endpoint_equal(const Endpoint& lhs, const Endpoint& rhs) noexcept {
    return lhs.top == rhs.top && lhs.value == rhs.value;
}

bool endpoint_less(const Endpoint& lhs, const Endpoint& rhs) noexcept {
    if (lhs.top != rhs.top) {
        return !lhs.top;
    }
    return lhs.value < rhs.value;
}

void add_endpoint(
    std::array<Endpoint, kMaxAuditSegments>& endpoints,
    std::size_t& count,
    Endpoint endpoint) noexcept {
    for (std::size_t i = 0U; i < count; ++i) {
        if (endpoint_equal(endpoints[i], endpoint)) {
            return;
        }
    }
    if (count < endpoints.size()) {
        endpoints[count] = endpoint;
        ++count;
    }
}

void sort_endpoints(
    std::array<Endpoint, kMaxAuditSegments>& endpoints,
    std::size_t count) noexcept {
    for (std::size_t i = 1U; i < count; ++i) {
        const Endpoint key = endpoints[i];
        std::size_t j = i;
        while (j > 0U && endpoint_less(key, endpoints[j - 1U])) {
            endpoints[j] = endpoints[j - 1U];
            --j;
        }
        endpoints[j] = key;
    }
}

bool ranges_intersect(const AddressRange& lhs, const AddressRange& rhs) noexcept {
    if (lhs.empty() || rhs.empty()) {
        return false;
    }
    if (lhs.end_is_top) {
        if (rhs.end_is_top) {
            return true;
        }
        return rhs.end > lhs.begin;
    }
    if (rhs.end_is_top) {
        return lhs.end > rhs.begin;
    }
    return lhs.begin < rhs.end && rhs.begin < lhs.end;
}

AddressRange full_space() noexcept {
    return AddressRange::full();
}

bool range_is_sane(const AddressRange& range) noexcept {
    if (range.empty()) {
        return false;
    }
    return range.end_is_top || range.begin < range.end;
}

}  // namespace

void PmpConfig::clear() noexcept {
    cfg.fill(0U);
    addr.fill(0ULL);
    mseccfg = Mseccfg{};
}

bool PmpConfig::set_entry(
    std::size_t index,
    std::uint8_t cfg_value,
    std::uint64_t addr_value) noexcept {
    if (index >= kMaxPmpEntries) {
        return false;
    }
    cfg[index] = cfg_value;
    addr[index] = addr_value;
    return true;
}

bool PmpConfig::any_locked_entry() const noexcept {
    for (const std::uint8_t value : cfg) {
        if ((value & kPmpL) != 0U) {
            return true;
        }
    }
    return false;
}

WriteStatus PmpConfig::write_pmpcfg(
    std::size_t index,
    std::uint8_t value) noexcept {
    if (index >= kMaxPmpEntries) {
        return WriteStatus::OutOfRange;
    }
    if ((cfg[index] & kPmpL) != 0U && !mseccfg.rlb) {
        return WriteStatus::IgnoredLocked;
    }
    if ((value & kPmpReservedMask) != 0U) {
        return WriteStatus::InvalidReservedBits;
    }
    if (!mseccfg.mml &&
        (value & kPmpW) != 0U &&
        (value & kPmpR) == 0U) {
        return WriteStatus::InvalidReservedEncoding;
    }
    if (mseccfg.mml && !mseccfg.rlb && is_executable_locked_rule(value)) {
        return WriteStatus::IgnoredExecutableLockedRule;
    }
    cfg[index] = value;
    return WriteStatus::Applied;
}

WriteStatus PmpConfig::write_pmpaddr(
    std::size_t index,
    std::uint64_t value) noexcept {
    if (index >= kMaxPmpEntries) {
        return WriteStatus::OutOfRange;
    }
    if ((cfg[index] & kPmpL) != 0U && !mseccfg.rlb) {
        return WriteStatus::IgnoredLocked;
    }
    addr[index] = value;
    return WriteStatus::Applied;
}

WriteStatus PmpConfig::write_mseccfg(std::uint64_t value) noexcept {
    const Mseccfg desired = Mseccfg::from_bits(value);
    Mseccfg updated = mseccfg;
    bool rejected = false;

    if (mseccfg.mml && !desired.mml) {
        rejected = true;
    } else {
        updated.mml = desired.mml;
    }
    if (mseccfg.mmwp && !desired.mmwp) {
        rejected = true;
    } else {
        updated.mmwp = desired.mmwp;
    }
    if (!mseccfg.rlb && desired.rlb && any_locked_entry()) {
        rejected = true;
    } else {
        updated.rlb = desired.rlb;
    }

    if (updated.bits() == mseccfg.bits()) {
        return rejected ? WriteStatus::IgnoredSticky : WriteStatus::Applied;
    }
    mseccfg = updated;
    return rejected ? WriteStatus::PartiallyApplied : WriteStatus::Applied;
}

AddressMode decode_address_mode(std::uint8_t cfg) noexcept {
    const std::uint8_t encoded =
        static_cast<std::uint8_t>((cfg & kPmpAMask) >> 3U);
    return static_cast<AddressMode>(encoded);
}

DecodedRegion decode_region(
    const PmpConfig& config,
    std::size_t index) noexcept {
    DecodedRegion decoded{};
    if (index >= kMaxPmpEntries) {
        decoded.status = DecodeStatus::AddressOverflow;
        return decoded;
    }

    decoded.mode = decode_address_mode(config.cfg[index]);
    const std::uint64_t encoded_address = config.addr[index];

    switch (decoded.mode) {
    case AddressMode::Off:
        decoded.status = DecodeStatus::Off;
        return decoded;

    case AddressMode::Tor: {
        const std::uint64_t previous =
            index == 0U ? 0ULL : config.addr[index - 1U];
        if (previous == encoded_address) {
            decoded.status = DecodeStatus::TorZeroWidth;
            return decoded;
        }
        if (previous > encoded_address) {
            decoded.status = DecodeStatus::TorReversed;
            return decoded;
        }
        if (encoded_address > (UINT64_MAX / 4ULL)) {
            decoded.status = DecodeStatus::AddressOverflow;
            return decoded;
        }
        decoded.status = DecodeStatus::Ok;
        decoded.range = AddressRange::make(
            previous * 4ULL,
            encoded_address * 4ULL);
        return decoded;
    }

    case AddressMode::Na4: {
        if (encoded_address > (UINT64_MAX / 4ULL)) {
            decoded.status = DecodeStatus::AddressOverflow;
            return decoded;
        }
        const std::uint64_t begin = encoded_address * 4ULL;
        decoded.status = DecodeStatus::Ok;
        if (encoded_address == (UINT64_MAX / 4ULL)) {
            decoded.range = AddressRange{begin, 0ULL, true};
        } else {
            decoded.range = AddressRange::make(begin, begin + 4ULL);
        }
        return decoded;
    }

    case AddressMode::Napot: {
        const std::uint8_t trailing_ones =
            count_trailing_ones(encoded_address);

        // The encoded all-ones value denotes the entire implemented address
        // space. Clamp explicitly so no shift by 64 (or wider) is attempted.
        if (trailing_ones == 64U) {
            decoded.status = DecodeStatus::Ok;
            decoded.range = full_space();
            decoded.saturated_to_full_space = true;
            return decoded;
        }

        if (trailing_ones >= 61U) {
            const std::uint64_t clear_mask =
                ~((1ULL << trailing_ones) - 1ULL);
            const std::uint64_t base_encoded =
                encoded_address & clear_mask;
            if (base_encoded != 0ULL) {
                decoded.status = DecodeStatus::AddressOverflow;
                return decoded;
            }
            decoded.status = DecodeStatus::Ok;
            decoded.range = full_space();
            decoded.saturated_to_full_space = true;
            return decoded;
        }

        const std::uint8_t size_shift =
            static_cast<std::uint8_t>(trailing_ones + 3U);
        const std::uint64_t size = 1ULL << size_shift;
        const std::uint64_t low_mask =
            (1ULL << trailing_ones) - 1ULL;
        const std::uint64_t base_encoded = encoded_address & ~low_mask;
        if (base_encoded > (UINT64_MAX / 4ULL)) {
            decoded.status = DecodeStatus::AddressOverflow;
            return decoded;
        }
        const std::uint64_t begin = base_encoded * 4ULL;
        const std::uint64_t maximum_begin =
            (UINT64_MAX - size) + 1ULL;
        if (begin > maximum_begin) {
            decoded.status = DecodeStatus::AddressOverflow;
            return decoded;
        }

        decoded.status = DecodeStatus::Ok;
        if (begin == maximum_begin) {
            decoded.range = AddressRange{begin, 0ULL, true};
        } else {
            decoded.range = AddressRange::make(begin, begin + size);
        }
        return decoded;
    }
    }

    decoded.status = DecodeStatus::Off;
    return decoded;
}

EffectivePermissions evaluate_permissions(
    std::uint8_t cfg,
    const Mseccfg& mseccfg) noexcept {
    EffectivePermissions result{};

    const bool locked = (cfg & kPmpL) != 0U;
    const bool read = (cfg & kPmpR) != 0U;
    const bool write = (cfg & kPmpW) != 0U;
    const bool execute = (cfg & kPmpX) != 0U;
    const Permissions raw_permissions{read, write, execute};

    if (!mseccfg.mml) {
        result.machine = locked ? raw_permissions : kAllPermissions;
        result.supervisor_user = raw_permissions;
        result.reserved_encoding = !read && write;
        return result;
    }

    const std::uint8_t truth_index = static_cast<std::uint8_t>(
        (locked ? 8U : 0U) |
        (read ? 4U : 0U) |
        (write ? 2U : 0U) |
        (execute ? 1U : 0U));

    switch (truth_index) {
    case 0U:   // 0000
        break;
    case 1U:   // 0001
        result.supervisor_user = execute_only();
        break;
    case 2U:   // 0010
        result.machine = read_write();
        result.supervisor_user = read_only();
        break;
    case 3U:   // 0011
        result.machine = read_write();
        result.supervisor_user = read_write();
        result.shared_writable = true;
        break;
    case 4U:   // 0100
        result.supervisor_user = read_only();
        break;
    case 5U:   // 0101
        result.supervisor_user = read_execute();
        break;
    case 6U:   // 0110
        result.supervisor_user = read_write();
        break;
    case 7U:   // 0111
        result.supervisor_user = read_write_execute();
        break;
    case 8U:   // 1000
        break;
    case 9U:   // 1001
        result.machine = execute_only();
        break;
    case 10U:  // 1010
        result.machine = execute_only();
        result.supervisor_user = execute_only();
        result.shared_executable = true;
        break;
    case 11U:  // 1011
        result.machine = read_execute();
        result.supervisor_user = execute_only();
        result.shared_executable = true;
        break;
    case 12U:  // 1100
        result.machine = read_only();
        break;
    case 13U:  // 1101
        result.machine = read_execute();
        break;
    case 14U:  // 1110
        result.machine = read_write();
        break;
    case 15U:  // 1111
        result.machine = read_only();
        result.supervisor_user = read_only();
        break;
    default:
        break;
    }

    return result;
}

const char* to_string(IssueKind kind) noexcept {
    switch (kind) {
    case IssueKind::ReservedConfigBits:
        return "reserved pmpcfg bits are set";
    case IssueKind::ReservedWriteWithoutRead:
        return "R=0,W=1 is reserved while MML=0";
    case IssueKind::TorZeroWidth:
        return "TOR range has equal base and top";
    case IssueKind::TorReversed:
        return "TOR range is reversed";
    case IssueKind::AddressOverflow:
        return "PMP address encoding overflows the address space";
    case IssueKind::SharedWritableRegion:
        return "MML=1 shared region is writable by M and S/U";
    case IssueKind::SharedExecutableRegion:
        return "MML=1 shared region is executable by M and S/U";
    case IssueKind::ShadowedLockedRegion:
        return "unlocked high-priority entry shadows a locked region";
    case IssueKind::FirmwareCodeUnprotected:
        return "M-mode firmware code has no matching PMP entry";
    case IssueKind::FirmwareCodeNotLocked:
        return "M-mode firmware code entry is not locked";
    case IssueKind::FirmwareCodeNotReadOnlyExecutable:
        return "M-mode firmware code is not read-only executable";
    case IssueKind::FirmwareCodeExposedToLowerPrivilege:
        return "M-mode firmware code is writable or executable by S/U";
    case IssueKind::SecretRegionNotLocked:
        return "secret region entry is not locked";
    case IssueKind::SecretExposedToLowerPrivilege:
        return "secret region is accessible to S/U";
    case IssueKind::DefaultAllowGap:
        return "unmatched region is allowed by the M-mode default policy";
    case IssueKind::RlbEnabled:
        return "RLB is enabled, allowing locked entries to be modified";
    }
    return "unknown issue";
}

const char* to_string(WriteStatus status) noexcept {
    switch (status) {
    case WriteStatus::Applied:
        return "applied";
    case WriteStatus::PartiallyApplied:
        return "partially applied; a sticky field was ignored";
    case WriteStatus::OutOfRange:
        return "out of range";
    case WriteStatus::InvalidReservedBits:
        return "reserved pmpcfg bits are set";
    case WriteStatus::InvalidReservedEncoding:
        return "R=0,W=1 is reserved while MML=0";
    case WriteStatus::IgnoredLocked:
        return "write ignored because the entry is locked";
    case WriteStatus::IgnoredExecutableLockedRule:
        return "MML=1 executable locked rule requires RLB";
    case WriteStatus::IgnoredSticky:
        return "write ignored by sticky mseccfg semantics";
    }
    return "unknown status";
}

const char* to_string(AccessDecision decision) noexcept {
    switch (decision) {
    case AccessDecision::Allowed:
        return "allowed";
    case AccessDecision::DeniedNoMatch:
        return "denied because no entry matched";
    case AccessDecision::DeniedPermission:
        return "denied by matching entry permissions";
    case AccessDecision::InvalidPolicy:
        return "denied because the policy encoding is invalid";
    }
    return "unknown decision";
}

bool ProtectedLayout::add_firmware_code(AddressRange range) noexcept {
    if (!range_is_sane(range) ||
        firmware_code_count >= firmware_code.size()) {
        return false;
    }
    firmware_code[firmware_code_count] = range;
    ++firmware_code_count;
    return true;
}

bool ProtectedLayout::add_secret_data(AddressRange range) noexcept {
    if (!range_is_sane(range) || secret_data_count >= secret_data.size()) {
        return false;
    }
    secret_data[secret_data_count] = range;
    ++secret_data_count;
    return true;
}

void AuditReport::add_issue(const AuditIssue& issue) noexcept {
    if (issue_count_ >= issues_.size()) {
        truncated_ = true;
        return;
    }
    issues_[issue_count_] = issue;
    ++issue_count_;
}

void AuditReport::add_segment(const SegmentAudit& segment) noexcept {
    if (segment_count_ >= segments_.size()) {
        truncated_ = true;
        return;
    }
    segments_[segment_count_] = segment;
    ++segment_count_;
}

bool AuditReport::has(IssueKind kind) const noexcept {
    return count(kind) != 0U;
}

std::size_t AuditReport::count(IssueKind kind) const noexcept {
    std::size_t result = 0U;
    for (std::size_t i = 0U; i < issue_count_; ++i) {
        if (issues_[i].kind == kind) {
            ++result;
        }
    }
    return result;
}

Auditor::Auditor(const PmpConfig& config) noexcept : config_(config) {}

AccessCheck Auditor::check_access(
    std::uint64_t address,
    Privilege privilege,
    AccessType access) const noexcept {
    for (std::size_t i = 0U; i < kMaxPmpEntries; ++i) {
        const DecodedRegion region = decode_region(config_, i);
        if (!region.valid() || !region.range.contains(address)) {
            continue;
        }

        const EffectivePermissions permissions =
            evaluate_permissions(config_.cfg[i], config_.mseccfg);
        AccessCheck result{};
        result.matched = true;
        result.entry = static_cast<std::uint8_t>(i);
        if (permissions.reserved_encoding ||
            (config_.cfg[i] & kPmpReservedMask) != 0U) {
            result.decision = AccessDecision::InvalidPolicy;
            return result;
        }

        const Permissions selected =
            privilege == Privilege::Machine
                ? permissions.machine
                : permissions.supervisor_user;
        result.decision = permits(selected, access)
                              ? AccessDecision::Allowed
                              : AccessDecision::DeniedPermission;
        return result;
    }

    AccessCheck result{};
    result.matched = false;
    result.entry = kNoEntry;
    if (privilege == Privilege::Machine && !config_.mseccfg.mmwp) {
        result.decision = AccessDecision::Allowed;
    } else {
        result.decision = AccessDecision::DeniedNoMatch;
    }
    return result;
}

AuditReport Auditor::audit(const ProtectedLayout& layout) const noexcept {
    AuditReport report{};
    std::array<DecodedRegion, kMaxPmpEntries> regions{};

    for (std::size_t i = 0U; i < kMaxPmpEntries; ++i) {
        const std::uint8_t cfg = config_.cfg[i];
        regions[i] = decode_region(config_, i);
        const std::uint8_t index = static_cast<std::uint8_t>(i);

        if ((cfg & kPmpReservedMask) != 0U) {
            report.add_issue(AuditIssue{
                IssueKind::ReservedConfigBits,
                Severity::Error,
                index,
                kNoEntry,
                AddressRange{},
            });
        }
        if (!config_.mseccfg.mml &&
            (cfg & kPmpW) != 0U &&
            (cfg & kPmpR) == 0U) {
            report.add_issue(AuditIssue{
                IssueKind::ReservedWriteWithoutRead,
                Severity::Error,
                index,
                kNoEntry,
                AddressRange{},
            });
        }

        switch (regions[i].status) {
        case DecodeStatus::TorZeroWidth:
            report.add_issue(AuditIssue{
                IssueKind::TorZeroWidth,
                Severity::Error,
                index,
                kNoEntry,
                AddressRange{},
            });
            break;
        case DecodeStatus::TorReversed:
            report.add_issue(AuditIssue{
                IssueKind::TorReversed,
                Severity::Error,
                index,
                kNoEntry,
                AddressRange{},
            });
            break;
        case DecodeStatus::AddressOverflow:
            report.add_issue(AuditIssue{
                IssueKind::AddressOverflow,
                Severity::Error,
                index,
                kNoEntry,
                AddressRange{},
            });
            break;
        case DecodeStatus::Ok:
        case DecodeStatus::Off:
            break;
        }

        if (regions[i].valid()) {
            const EffectivePermissions permissions =
                evaluate_permissions(cfg, config_.mseccfg);
            if (permissions.shared_writable) {
                report.add_issue(AuditIssue{
                    IssueKind::SharedWritableRegion,
                    Severity::Error,
                    index,
                    kNoEntry,
                    regions[i].range,
                });
            }
            if (permissions.shared_executable) {
                report.add_issue(AuditIssue{
                    IssueKind::SharedExecutableRegion,
                    Severity::Error,
                    index,
                    kNoEntry,
                    regions[i].range,
                });
            }
        }
    }

    if (config_.mseccfg.rlb) {
        report.add_issue(AuditIssue{
            IssueKind::RlbEnabled,
            Severity::Warning,
            kNoEntry,
            kNoEntry,
            AddressRange{},
        });
    }

    std::array<Endpoint, kMaxAuditSegments> endpoints{};
    std::size_t endpoint_count = 0U;
    add_endpoint(endpoints, endpoint_count, Endpoint{0ULL, false});
    add_endpoint(endpoints, endpoint_count, Endpoint{0ULL, true});
    for (const DecodedRegion& region : regions) {
        if (!region.valid()) {
            continue;
        }
        add_endpoint(
            endpoints,
            endpoint_count,
            Endpoint{region.range.begin, false});
        add_endpoint(
            endpoints,
            endpoint_count,
            Endpoint{region.range.end, region.range.end_is_top});
    }
    sort_endpoints(endpoints, endpoint_count);

    std::array<std::array<bool, kMaxPmpEntries>, kMaxPmpEntries>
        shadow_reported{};

    for (std::size_t point = 0U;
         point + 1U < endpoint_count;
         ++point) {
        const Endpoint& begin = endpoints[point];
        const Endpoint& end = endpoints[point + 1U];
        if (!begin.top && !end.top && begin.value == end.value) {
            continue;
        }

        SegmentAudit segment{};
        segment.range = AddressRange{
            begin.value,
            end.top ? 0ULL : end.value,
            end.top};

        std::size_t winner = kMaxPmpEntries;
        for (std::size_t i = 0U; i < kMaxPmpEntries; ++i) {
            if (regions[i].valid() &&
                regions[i].range.contains(begin.value)) {
                winner = i;
                break;
            }
        }

        if (winner == kMaxPmpEntries) {
            segment.matched = false;
            segment.entry = kNoEntry;
            segment.permissions.machine =
                config_.mseccfg.mmwp ? kNoPermissions : kAllPermissions;
            segment.permissions.supervisor_user = kNoPermissions;
            if (!config_.mseccfg.mmwp) {
                report.add_issue(AuditIssue{
                    IssueKind::DefaultAllowGap,
                    Severity::Error,
                    kNoEntry,
                    kNoEntry,
                    segment.range,
                });
            }
        } else {
            segment.matched = true;
            segment.entry = static_cast<std::uint8_t>(winner);
            segment.permissions =
                evaluate_permissions(
                    config_.cfg[winner],
                    config_.mseccfg);

            if ((config_.cfg[winner] & kPmpL) == 0U) {
                for (std::size_t victim = winner + 1U;
                     victim < kMaxPmpEntries;
                     ++victim) {
                    if (!regions[victim].valid() ||
                        (config_.cfg[victim] & kPmpL) == 0U ||
                        !regions[victim].range.contains(begin.value)) {
                        continue;
                    }
                    if (!shadow_reported[winner][victim]) {
                        shadow_reported[winner][victim] = true;
                        report.add_issue(AuditIssue{
                            IssueKind::ShadowedLockedRegion,
                            Severity::Error,
                            static_cast<std::uint8_t>(winner),
                            static_cast<std::uint8_t>(victim),
                            segment.range,
                        });
                    }
                }
            }
        }

        report.add_segment(segment);

        for (std::size_t fw = 0U;
             fw < layout.firmware_code_count;
             ++fw) {
            if (!ranges_intersect(
                    layout.firmware_code[fw],
                    segment.range)) {
                continue;
            }
            if (winner == kMaxPmpEntries) {
                report.add_issue(AuditIssue{
                    IssueKind::FirmwareCodeUnprotected,
                    Severity::Error,
                    kNoEntry,
                    kNoEntry,
                    segment.range,
                });
                continue;
            }

            const std::uint8_t cfg = config_.cfg[winner];
            if ((cfg & kPmpL) == 0U) {
                report.add_issue(AuditIssue{
                    IssueKind::FirmwareCodeNotLocked,
                    Severity::Error,
                    segment.entry,
                    kNoEntry,
                    segment.range,
                });
            }

            const Permissions& machine = segment.permissions.machine;
            if (!(machine.read && machine.execute && !machine.write)) {
                report.add_issue(AuditIssue{
                    IssueKind::FirmwareCodeNotReadOnlyExecutable,
                    Severity::Error,
                    segment.entry,
                    kNoEntry,
                    segment.range,
                });
            }

            const Permissions& lower =
                segment.permissions.supervisor_user;
            if (lower.write || lower.execute) {
                report.add_issue(AuditIssue{
                    IssueKind::FirmwareCodeExposedToLowerPrivilege,
                    Severity::Error,
                    segment.entry,
                    kNoEntry,
                    segment.range,
                });
            }
        }

        for (std::size_t secret = 0U;
             secret < layout.secret_data_count;
             ++secret) {
            if (!ranges_intersect(
                    layout.secret_data[secret],
                    segment.range) ||
                winner == kMaxPmpEntries) {
                continue;
            }

            if ((config_.cfg[winner] & kPmpL) == 0U) {
                report.add_issue(AuditIssue{
                    IssueKind::SecretRegionNotLocked,
                    Severity::Error,
                    segment.entry,
                    kNoEntry,
                    segment.range,
                });
            }
            if (segment.permissions.supervisor_user.any()) {
                report.add_issue(AuditIssue{
                    IssueKind::SecretExposedToLowerPrivilege,
                    Severity::Error,
                    segment.entry,
                    kNoEntry,
                    segment.range,
                });
            }
        }
    }

    return report;
}

}  // namespace gsb::pmp
