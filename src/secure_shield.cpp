#include "arc/secure_shield.hpp"

#include <algorithm>
#include <sstream>
#include <utility>

namespace arc::secure_shield {

// ---------------------------------------------------------------------------
// String helpers
// ---------------------------------------------------------------------------

const char* toString(AccessKind kind) noexcept {
    switch (kind) {
    case AccessKind::Read:    return "read";
    case AccessKind::Write:   return "write";
    case AccessKind::Execute: return "execute";
    }
    return "unknown";
}

const char* toString(Privilege privilege) noexcept {
    return privilege == Privilege::Kernel ? "kernel" : "user";
}

const char* toString(SecurityState state) noexcept {
    return state == SecurityState::Secure ? "secure (SSC=1)" : "normal (SSC=0)";
}

const char* toString(ConfigError error) noexcept {
    switch (error) {
    case ConfigError::None:                    return "none";
    case ConfigError::RegionCountOutOfRange:   return "region count exceeds 16";
    case ConfigError::SizeNotPowerOfTwo:       return "region size is not a power of two";
    case ConfigError::SizeBelowMinimum:        return "region size is smaller than 32 bytes";
    case ConfigError::SizeAboveMaximum:        return "region size exceeds 4 GiB";
    case ConfigError::SizeCodeReserved:        return "RDP size code is reserved (28..31)";
    case ConfigError::BaseNot32ByteAligned:    return "region base is not 32-byte aligned";
    case ConfigError::BaseNotNaturallyAligned: return "region base is not aligned to its size";
    case ConfigError::AddressRangeOverflow:    return "region range exceeds the 4 GiB address space";
    }
    return "unknown";
}

const char* toString(DenyReason reason) noexcept {
    switch (reason) {
    case DenyReason::None:                     return "none";
    case DenyReason::InvalidConfiguration:    return "invalid MPU configuration";
    case DenyReason::AddressRangeError:        return "access address/width out of range";
    case DenyReason::PermissionDenied:        return "MPU permission denied by winning region";
    case DenyReason::BackgroundPermissionDenied:
                                               return "MPU_EN background permission denied";
    case DenyReason::SecureRegionInNormalState:
                                               return "normal state (SSC=0) access to S=1 secure region";
    case DenyReason::SecureRegisterWriteDenied:
                                               return "normal state write to AUX_SEC_STAT rejected";
    case DenyReason::SecureMidSegmentJump:    return "jump into secure segment without registered gateway";
    case DenyReason::GatewayNotRegistered:      return "secure entry gateway is not registered";
    case DenyReason::GatewayAlignment:         return "gateway address is not instruction aligned";
    case DenyReason::InstructionAlignment:     return "jump target is not 2-byte aligned";
    case DenyReason::UnalignedBoundaryCrossing:
                                               return "unaligned access crosses a secure region boundary";
    case DenyReason::ReturnTrap:                return "secure-to-normal return trapped by NSRT";
    case DenyReason::StateTransitionDenied:    return "security state transition not permitted";
    }
    return "unknown";
}

// ---------------------------------------------------------------------------
// PermissionBits codecs
// ---------------------------------------------------------------------------

std::uint32_t PermissionBits::toRdpBits() const noexcept {
    std::uint32_t bits = 0;
    if (kr) bits |= reg::RDP_KR;
    if (kw) bits |= reg::RDP_KW;
    if (ke) bits |= reg::RDP_KE;
    if (ur) bits |= reg::RDP_UR;
    if (uw) bits |= reg::RDP_UW;
    if (ue) bits |= reg::RDP_UE;
    return bits;
}

PermissionBits PermissionBits::fromRdpBits(std::uint32_t rdp) noexcept {
    return PermissionBits{
        (rdp & reg::RDP_KR) != 0,
        (rdp & reg::RDP_KW) != 0,
        (rdp & reg::RDP_KE) != 0,
        (rdp & reg::RDP_UR) != 0,
        (rdp & reg::RDP_UW) != 0,
        (rdp & reg::RDP_UE) != 0,
    };
}

std::uint32_t PermissionBits::toMpuEnBits() const noexcept {
    std::uint32_t bits = 0;
    if (kr) bits |= reg::MPU_EN_KR;
    if (kw) bits |= reg::MPU_EN_KW;
    if (ke) bits |= reg::MPU_EN_KE;
    if (ur) bits |= reg::MPU_EN_UR;
    if (uw) bits |= reg::MPU_EN_UW;
    if (ue) bits |= reg::MPU_EN_UE;
    return bits;
}

PermissionBits PermissionBits::fromMpuEnBits(std::uint32_t mpu_en) noexcept {
    return PermissionBits{
        (mpu_en & reg::MPU_EN_KR) != 0,
        (mpu_en & reg::MPU_EN_KW) != 0,
        (mpu_en & reg::MPU_EN_KE) != 0,
        (mpu_en & reg::MPU_EN_UR) != 0,
        (mpu_en & reg::MPU_EN_UW) != 0,
        (mpu_en & reg::MPU_EN_UE) != 0,
    };
}

std::ostream& operator<<(std::ostream& out, const PermissionBits& bits) {
    out << "KR=" << (bits.kr ? '1' : '0')
        << " KW=" << (bits.kw ? '1' : '0')
        << " KE=" << (bits.ke ? '1' : '0')
        << " UR=" << (bits.ur ? '1' : '0')
        << " UW=" << (bits.uw ? '1' : '0')
        << " UE=" << (bits.ue ? '1' : '0');
    return out;
}

// ---------------------------------------------------------------------------
// SecureStat
// ---------------------------------------------------------------------------

SecureStat SecureStat::fromRaw(std::uint32_t raw) noexcept {
    return SecureStat{
        (raw & reg::SEC_STAT_SSC) != 0,
        (raw & reg::SEC_STAT_NSRT) != 0,
        (raw & reg::SEC_STAT_NSRU) != 0,
        (raw & reg::SEC_STAT_IRM) != 0,
        (raw & reg::SEC_STAT_SUE) != 0,
        (raw & reg::SEC_STAT_NIC) != 0,
    };
}

std::uint32_t SecureStat::toRaw() const noexcept {
    std::uint32_t raw = 0;
    if (ssc) raw |= reg::SEC_STAT_SSC;
    if (nsrt) raw |= reg::SEC_STAT_NSRT;
    if (nsru) raw |= reg::SEC_STAT_NSRU;
    if (irm) raw |= reg::SEC_STAT_IRM;
    if (sue) raw |= reg::SEC_STAT_SUE;
    if (nic) raw |= reg::SEC_STAT_NIC;
    return raw;
}

// ---------------------------------------------------------------------------
// Size encoding
// ---------------------------------------------------------------------------

std::optional<std::uint32_t> encodeSizeCode(std::uint64_t size_bytes) noexcept {
    if (size_bytes < MIN_REGION_BYTES || size_bytes > MAX_REGION_BYTES) {
        return std::nullopt;
    }
    if ((size_bytes & (size_bytes - 1)) != 0) {
        return std::nullopt; // not a power of two
    }
    unsigned shift = 0;
    while ((std::uint64_t{1} << shift) != size_bytes) {
        ++shift;
    }
    // size = 2^shift with shift in [5, 32] -> code = shift - 5 in [0, 27].
    return static_cast<std::uint32_t>(shift - 5U);
}

std::optional<std::uint64_t> decodeSizeCode(std::uint32_t size_code) noexcept {
    if (size_code > MAX_SIZE_CODE) {
        return std::nullopt;
    }
    return std::uint64_t{1} << (size_code + 5U);
}

std::optional<std::uint32_t> Region::sizeCode() const noexcept {
    return encodeSizeCode(size_bytes);
}

// ---------------------------------------------------------------------------
// Register decoding and validation
// ---------------------------------------------------------------------------

Region decodeRegionRegisters(std::uint32_t rdb, std::uint32_t rdp) noexcept {
    Region region;
    region.enabled = (rdb & reg::RDB_ENABLE) != 0;
    region.base = rdb & reg::RDB_BASE_MASK;

    const std::uint32_t size_code = rdp & reg::RDP_SIZE_CODE_MASK;
    const auto decoded_size = decodeSizeCode(size_code);
    region.size_bytes = decoded_size.value_or(0); // reserved code -> invalid size

    region.perm = PermissionBits::fromRdpBits(rdp);
    region.secure = (rdp & reg::RDP_SECURE) != 0;
    return region;
}

ConfigError validateRegion(const Region& region) noexcept {
    if (region.size_bytes == 0) {
        return ConfigError::SizeNotPowerOfTwo;
    }
    if ((region.size_bytes & (region.size_bytes - 1)) != 0) {
        return ConfigError::SizeNotPowerOfTwo;
    }
    if (region.size_bytes < MIN_REGION_BYTES) {
        return ConfigError::SizeBelowMinimum;
    }
    if (region.size_bytes > MAX_REGION_BYTES) {
        return ConfigError::SizeAboveMaximum;
    }
    if (region.end() > ADDRESS_SPACE_BYTES) {
        return ConfigError::AddressRangeOverflow;
    }
    if ((region.base & reg::RDB_32B_ALIGN_MASK) != 0) {
        return ConfigError::BaseNot32ByteAligned;
    }
    if (static_cast<std::uint64_t>(region.base) % region.size_bytes != 0) {
        return ConfigError::BaseNotNaturallyAligned;
    }
    return ConfigError::None;
}

namespace {

std::string regionIssueMessage(std::size_t index, const Region& region, ConfigError error) {
    std::ostringstream out;
    out << "MPU_RDB" << index << "/MPU_RDP" << index << ": " << toString(error);
    out << " (base=0x" << std::hex << region.base << std::dec
        << ", size=" << region.size_bytes << " bytes"
        << (region.enabled ? ", E=1" : ", E=0")
        << (region.secure ? ", S=1" : ", S=0") << ")";
    return out.str();
}

} // namespace

ConfigReport parseRegisterImage(const RegisterImage& image) {
    ConfigReport report;

    std::uint32_t count = image.region_count;
    if (count > MAX_REGIONS) {
        report.issues.push_back(ConfigIssue{
            -1, ConfigError::RegionCountOutOfRange,
            "register image declares more than 16 MPU region pairs"});
        count = static_cast<std::uint32_t>(MAX_REGIONS);
    }
    report.config.region_count = count;

    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t rdp = image.rdp[i];
        const std::uint32_t size_code = rdp & reg::RDP_SIZE_CODE_MASK;
        Region region = decodeRegionRegisters(image.rdb[i], rdp);
        region.index = i;
        report.config.regions[i] = region;

        if (size_code > MAX_SIZE_CODE) {
            report.issues.push_back(ConfigIssue{
                static_cast<std::int32_t>(i), ConfigError::SizeCodeReserved,
                regionIssueMessage(i, region, ConfigError::SizeCodeReserved)});
            continue;
        }

        const ConfigError error = validateRegion(region);
        if (error != ConfigError::None) {
            report.issues.push_back(ConfigIssue{
                static_cast<std::int32_t>(i), error,
                regionIssueMessage(i, region, error)});
        }
    }

    report.config.background = PermissionBits::fromMpuEnBits(image.mpu_en);
    report.config.mpu_enabled = (image.mpu_en & reg::MPU_EN_ENABLE) != 0;
    report.config.sec_stat = SecureStat::fromRaw(image.aux_sec_stat);
    return report;
}

ConfigReport buildConfiguration(const std::vector<Region>& regions,
                                const PermissionBits& background,
                                bool mpu_enabled,
                                const SecureStat& sec_stat) {
    ConfigReport report;
    if (regions.size() > MAX_REGIONS) {
        report.issues.push_back(ConfigIssue{
            -1, ConfigError::RegionCountOutOfRange,
            "configuration contains more than 16 MPU regions"});
    }

    const std::size_t count = std::min(regions.size(), MAX_REGIONS);
    report.config.region_count = static_cast<std::uint32_t>(count);
    for (std::size_t i = 0; i < count; ++i) {
        Region region = regions[i];
        region.index = static_cast<std::uint32_t>(i);
        report.config.regions[i] = region;

        const ConfigError error = validateRegion(region);
        if (error != ConfigError::None) {
            report.issues.push_back(ConfigIssue{
                static_cast<std::int32_t>(i), error,
                regionIssueMessage(i, region, error)});
        }
    }

    report.config.background = background;
    report.config.mpu_enabled = mpu_enabled;
    report.config.sec_stat = sec_stat;
    return report;
}

bool ConfigReport::hasActiveConfigurationError() const noexcept {
    for (std::uint32_t i = 0; i < config.region_count; ++i) {
        const Region& region = config.regions[i];
        if (region.enabled && validateRegion(region) != ConfigError::None) {
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Decision factories
// ---------------------------------------------------------------------------

Decision Decision::allow(std::string detail) {
    Decision decision;
    decision.allowed = true;
    decision.reason = DenyReason::None;
    decision.detail = std::move(detail);
    return decision;
}

Decision Decision::deny(DenyReason reason, std::string detail) {
    Decision decision;
    decision.allowed = false;
    decision.reason = reason;
    decision.detail = std::move(detail);
    return decision;
}

// ---------------------------------------------------------------------------
// MpuPolicy
// ---------------------------------------------------------------------------

MpuPolicy::MpuPolicy(ConfigReport report) : report_(std::move(report)) {
    active_config_valid_ = !report_.hasActiveConfigurationError();
    if (!active_config_valid_) {
        for (const ConfigIssue& issue : report_.issues) {
            if (issue.region >= 0 &&
                report_.config.regions[static_cast<std::size_t>(issue.region)].enabled) {
                config_error_ = issue.message;
                break;
            }
        }
        if (config_error_.empty() && !report_.issues.empty()) {
            config_error_ = report_.issues.front().message;
        }
    }
}

MpuPolicy::MpuPolicy(MpuConfiguration config) {
    ConfigReport report;
    report.config = std::move(config);
    for (std::uint32_t i = 0; i < report.config.region_count; ++i) {
        const ConfigError error = validateRegion(report.config.regions[i]);
        if (error != ConfigError::None) {
            report.issues.push_back(ConfigIssue{
                static_cast<std::int32_t>(i), error,
                regionIssueMessage(i, report.config.regions[i], error)});
        }
    }
    *this = MpuPolicy(std::move(report));
}

void MpuPolicy::registerGateway(Gateway gateway) {
    gateways_.push_back(std::move(gateway));
}

void MpuPolicy::clearGateways() noexcept {
    gateways_.clear();
}

const Gateway* MpuPolicy::findGateway(std::uint32_t address) const noexcept {
    for (const Gateway& gateway : gateways_) {
        if (gateway.address == address) {
            return &gateway;
        }
    }
    return nullptr;
}

std::vector<std::uint32_t> MpuPolicy::coveringRegions(std::uint64_t address) const {
    std::vector<std::uint32_t> covered;
    for (std::uint32_t i = 0; i < report_.config.region_count; ++i) {
        const Region& region = report_.config.regions[i];
        if (region.enabled && region.contains(address)) {
            covered.push_back(i); // indices are visited ascending = priority order
        }
    }
    return covered;
}

std::vector<std::uint32_t> MpuPolicy::secureRegionsAt(std::uint64_t address) const {
    std::vector<std::uint32_t> secure;
    for (std::uint32_t index : coveringRegions(address)) {
        if (report_.config.regions[index].secure) {
            secure.push_back(index);
        }
    }
    return secure;
}

Decision MpuPolicy::adjudicateSingle(std::uint64_t address,
                                    AccessKind kind,
                                    Privilege privilege,
                                    SecurityState state) const {
    if (!active_config_valid_) {
        return Decision::deny(DenyReason::InvalidConfiguration, config_error_);
    }

    std::vector<std::uint32_t> covered = coveringRegions(address);
    std::vector<std::uint32_t> secure_covered;
    if (state == SecurityState::Normal) {
        for (std::uint32_t index : covered) {
            if (report_.config.regions[index].secure) {
                secure_covered.push_back(index);
            }
        }
    }

    const std::string access_desc =
        std::string(toString(privilege)) + " " + toString(kind) +
        " at 0x" + [&] { std::ostringstream o; o << std::hex << address; return o.str(); }();

    // SecureShield invariant: in normal state (SSC=0) an address that falls
    // inside any S=1 region is a secure-domain violation, independent of the
    // overlap priority shadowing (the overlap audit reports such layouts).
    if (!secure_covered.empty()) {
        Decision decision = Decision::deny(
            DenyReason::SecureRegionInNormalState,
            access_desc + " hits secure region(s) " +
                [&] {
                    std::ostringstream o;
                    for (std::size_t k = 0; k < secure_covered.size(); ++k) {
                        if (k) o << ',';
                        o << secure_covered[k];
                    }
                    return o.str();
                }() + " while SSC=0");
        decision.covering_regions = covered;
        decision.secure_regions = secure_covered;
        decision.winner_region = covered.front();
        return decision;
    }

    if (!covered.empty()) {
        // ARC v2 arbitration: the enabled covering region with the smallest
        // number wins.
        const std::uint32_t winner = covered.front();
        const Region& region = report_.config.regions[winner];
        Decision decision;
        decision.covering_regions = std::move(covered);
        decision.secure_regions = std::move(secure_covered);
        decision.winner_region = winner;

        if (region.perm.allows(privilege, kind)) {
            decision.allowed = true;
            decision.detail = access_desc + " allowed by MPU_RDP" +
                              std::to_string(winner) + " (minimum-number winner)";
        } else {
            decision.allowed = false;
            decision.reason = DenyReason::PermissionDenied;
            decision.detail = access_desc + " denied: winning region MPU_RDP" +
                              std::to_string(winner) + " lacks the required " +
                              toString(privilege) + " " + toString(kind) + " permission";
        }
        return decision;
    }

    // No region hit: only the MPU_EN background permissions apply.
    if (!report_.config.mpu_enabled) {
        return Decision::allow(access_desc + " allowed: MPU_EN.EN=0 (MPU disabled)");
    }
    Decision decision;
    decision.winner_region = NO_REGION;
    if (report_.config.background.allows(privilege, kind)) {
        decision.allowed = true;
        decision.detail = access_desc + " allowed by MPU_EN background permissions";
    } else {
        decision.allowed = false;
        decision.reason = DenyReason::BackgroundPermissionDenied;
        decision.detail = access_desc + " denied: MPU_EN background permissions do not grant " +
                          std::string(toString(privilege)) + " " + toString(kind);
    }
    return decision;
}

namespace {

bool isSupportedWidth(std::uint32_t width) noexcept {
    return width == 1 || width == 2 || width == 4 || width == 8;
}

// True when the half-open span [start, end) strictly contains an edge
// (base or exclusive end) of the given region, i.e. the access crosses the
// region boundary.
bool spanCrossesRegionEdge(std::uint64_t start, std::uint64_t end, const Region& region) noexcept {
    const std::uint64_t edges[2] = {static_cast<std::uint64_t>(region.base), region.end()};
    for (std::uint64_t edge : edges) {
        if (start < edge && edge < end) {
            return true;
        }
    }
    return false;
}

std::string hexAddress(std::uint64_t value) {
    std::ostringstream out;
    out << "0x" << std::hex << value;
    return out.str();
}

} // namespace

Decision MpuPolicy::checkAccess(const AccessRequest& request) const {
    if (!active_config_valid_) {
        return Decision::deny(DenyReason::InvalidConfiguration, config_error_);
    }
    if (!isSupportedWidth(request.width)) {
        return Decision::deny(DenyReason::AddressRangeError,
                               "unsupported access width " + std::to_string(request.width) +
                               " (expected 1, 2, 4 or 8 bytes)");
    }
    const std::uint64_t start = request.address;
    const std::uint64_t end = start + request.width; // width <= 8, no overflow in uint64
    if (start > 0xFFFFFFFFu || end > ADDRESS_SPACE_BYTES) {
        return Decision::deny(DenyReason::AddressRangeError,
                               "access span " + hexAddress(start) + ".." + hexAddress(end) +
                               " leaves the 32-bit ARC address space");
    }

    // Explicit evasion check: an unaligned multi-byte access in normal state
    // whose span crosses an S=1 region edge is rejected as a boundary crossing.
    if (request.state == SecurityState::Normal && request.width > 1 &&
        (start % request.width) != 0) {
        for (std::uint32_t i = 0; i < report_.config.region_count; ++i) {
            const Region& region = report_.config.regions[i];
            if (region.enabled && region.secure &&
                spanCrossesRegionEdge(start, end, region)) {
                Decision decision = Decision::deny(
                    DenyReason::UnalignedBoundaryCrossing,
                    "unaligned " + std::to_string(request.width) + "-byte " +
                        std::string(toString(request.kind)) + " at " + hexAddress(start) +
                        " spans " + hexAddress(end) + " and crosses secure region MPU_RDB" +
                        std::to_string(i) + " boundary [" + hexAddress(region.base) + ".." +
                        hexAddress(region.end()) + ") while SSC=0");
                decision.secure_regions.push_back(i);
                return decision;
            }
        }
    }

    // Split the span at every enabled region edge so each chunk is adjudicated
    // against a constant covering set (span-aware MPU checking).
    std::vector<std::uint64_t> cuts{start, end};
    for (std::uint32_t i = 0; i < report_.config.region_count; ++i) {
        const Region& region = report_.config.regions[i];
        if (!region.enabled) {
            continue;
        }
        const std::uint64_t base = region.base;
        const std::uint64_t limit = region.end();
        if (base > start && base < end) cuts.push_back(base);
        if (limit > start && limit < end) cuts.push_back(limit);
    }
    std::sort(cuts.begin(), cuts.end());
    cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());

    for (std::size_t k = 0; k + 1 < cuts.size(); ++k) {
        const std::uint64_t chunk_start = cuts[k];
        Decision chunk = adjudicateSingle(chunk_start, request.kind,
                                          request.privilege, request.state);
        if (!chunk.allowed) {
            if (cuts.size() > 2) {
                chunk.detail += " (access span chunk " + hexAddress(cuts[k]) + ".." +
                               hexAddress(cuts[k + 1]) + ")";
            }
            return chunk;
        }
    }

    return adjudicateSingle(start, request.kind, request.privilege, request.state);
}

Decision MpuPolicy::checkControlTransfer(std::uint32_t target,
                                         Privilege privilege,
                                         SecurityState state) const {
    if (!active_config_valid_) {
        return Decision::deny(DenyReason::InvalidConfiguration, config_error_);
    }

    if ((target & 1u) != 0) {
        return Decision::deny(DenyReason::InstructionAlignment,
                               "jump target " + hexAddress(target) +
                               " is odd: ARC instructions require 2-byte alignment");
    }

    const Gateway* gateway = findGateway(target);
    const std::vector<std::uint32_t> covered = coveringRegions(target);
    const std::vector<std::uint32_t> secure_covered = secureRegionsAt(target);

    if (state == SecurityState::Normal) {
        if (gateway != nullptr) {
            // The explicitly registered gateway is the sole sanctioned path
            // that raises SSC from normal to secure.
            Decision decision = Decision::allow(
                "registered secure entry gateway '" + gateway->name + "' at " +
                hexAddress(target) + " authorizes Normal->Secure transition");
            decision.cross_domain_transition = true;
            decision.gateway_address = target;
            decision.gateway_secure_entry =
                gateway->secure_entry != 0 ? gateway->secure_entry : target;
            decision.covering_regions = covered;
            decision.secure_regions = secure_covered;
            decision.winner_region = covered.empty() ? NO_REGION : covered.front();

            // A gateway trampoline that lives in ordinary (non-secure) memory
            // still needs normal-state execute permission for the caller. A
            // gateway placed inside an S=1 segment is the hardware entry point
            // itself and its registration is the explicit authorization.
            if (secure_covered.empty()) {
                Decision execute = adjudicateSingle(target, AccessKind::Execute,
                                                    privilege, SecurityState::Normal);
                if (!execute.allowed) {
                    return execute;
                }
            }
            return decision;
        }

        if (!secure_covered.empty()) {
            Decision decision = Decision::deny(
                DenyReason::SecureMidSegmentJump,
                "normal-state jump to " + hexAddress(target) +
                    " lands inside secure region(s) " +
                    [&] {
                        std::ostringstream o;
                        for (std::size_t k = 0; k < secure_covered.size(); ++k) {
                            if (k) o << ',';
                            o << secure_covered[k];
                        }
                        return o.str();
                    }() +
                    " without a registered gateway; arbitrary mid-segment entry blocked");
            decision.covering_regions = covered;
            decision.secure_regions = secure_covered;
            decision.winner_region = covered.front();
            return decision;
        }

        // Ordinary normal-world control transfer: enforce execute permissions.
        return adjudicateSingle(target, AccessKind::Execute, privilege,
                                SecurityState::Normal);
    }

    // Secure state may fetch per the region/background execute permissions;
    // S=1 regions are reachable while SSC=1.
    return adjudicateSingle(target, AccessKind::Execute, privilege,
                            SecurityState::Secure);
}

Decision MpuPolicy::checkSecureGatewayCall(std::uint32_t target,
                                           Privilege privilege) const {
    return checkControlTransfer(target, privilege, SecurityState::Normal);
}

std::vector<MpuPolicy::OverlapFinding> MpuPolicy::auditOverlaps() const {
    std::vector<OverlapFinding> findings;
    for (std::uint32_t i = 0; i < report_.config.region_count; ++i) {
        const Region& a = report_.config.regions[i];
        if (!a.enabled) {
            continue;
        }
        for (std::uint32_t j = i + 1; j < report_.config.region_count; ++j) {
            const Region& b = report_.config.regions[j];
            if (!b.enabled) {
                continue;
            }
            const std::uint64_t overlap_start = std::max<std::uint64_t>(a.base, b.base);
            const std::uint64_t overlap_end = std::min<std::uint64_t>(a.end(), b.end());
            if (overlap_start >= overlap_end) {
                continue;
            }
            OverlapFinding finding;
            finding.region_a = i;
            finding.region_b = j;
            finding.secure_involved = a.secure || b.secure;
            std::ostringstream out;
            out << "enabled regions MPU_RDB" << i << " [" << hexAddress(a.base) << ".."
                << hexAddress(a.end()) << ") and MPU_RDB" << j << " ["
                << hexAddress(b.base) << ".." << hexAddress(b.end()) <<
                ") overlap at [" << hexAddress(overlap_start) << ".."
                << hexAddress(overlap_end) << ")";
            if (finding.secure_involved) {
                out << "; secure attribute overlap must be reviewed against the "
                       "minimum-number priority and SecureShield boundary rules";
            }
            finding.description = out.str();
            findings.push_back(std::move(finding));
        }
    }
    return findings;
}

// ---------------------------------------------------------------------------
// SecureShieldMonitor
// ---------------------------------------------------------------------------

SecureShieldMonitor::SecureShieldMonitor(ConfigReport report)
    : engine_(MpuPolicy(std::move(report))), stat_(engine_.config().sec_stat) {}

SecureShieldMonitor::SecureShieldMonitor(MpuPolicy policy, SecurityState initial)
    : engine_(std::move(policy)) {
    if (initial == SecurityState::Secure) {
        stat_.ssc = true;
    }
}

Decision SecureShieldMonitor::record(Decision decision) {
    log_.push_back(decision);
    return decision;
}

Decision SecureShieldMonitor::access(std::uint32_t address, std::uint32_t width,
                                    AccessKind kind, Privilege privilege) {
    AccessRequest request;
    request.address = address;
    request.width = width;
    request.kind = kind;
    request.privilege = privilege;
    request.state = stat_.state();
    return record(engine_.checkAccess(request));
}

Decision SecureShieldMonitor::jump(std::uint32_t target, Privilege privilege) {
    return record(engine_.checkControlTransfer(target, privilege, stat_.state()));
}

Decision SecureShieldMonitor::callGateway(std::uint32_t address, Privilege privilege) {
    if (stat_.state() == SecurityState::Secure) {
        return record(engine_.checkControlTransfer(address, privilege,
                                                  SecurityState::Secure));
    }

    Decision decision = engine_.checkSecureGatewayCall(address, privilege);
    record(decision);
    if (decision.allowed && decision.cross_domain_transition) {
        // The gateway sequence raises SSC; the other AUX_SEC_STAT control
        // bits (NSRT/NSRU/IRM/...) retain their configured values.
        stat_.ssc = true;
    }
    return decision;
}

Decision SecureShieldMonitor::writeSecStat(std::uint32_t raw, Privilege privilege) {
    if (!stat_.ssc) {
        Decision decision = Decision::deny(
            DenyReason::SecureRegisterWriteDenied,
            std::string(toString(privilege)) + " context in normal state (SSC=0) is not "
            "allowed to write AUX_SEC_STAT (0x09); attempted raw=0x" +
                [&] { std::ostringstream o; o << std::hex << raw; return o.str(); }());
        return record(decision);
    }

    const SecureStat next = SecureStat::fromRaw(raw);
    if (stat_.ssc && !next.ssc && next.nsrt) {
        Decision decision = Decision::deny(
            DenyReason::ReturnTrap,
            "AUX_SEC_STAT write clears SSC while NSRT=1: secure-to-normal return "
            "is trapped and SSC stays set");
        return record(decision);
    }

    stat_ = next;
    return record(Decision::allow("AUX_SEC_STAT updated by secure state; SSC=" +
                                   std::string(next.ssc ? "1" : "0")));
}

Decision SecureShieldMonitor::returnToNormal(Privilege privilege) {
    if (!stat_.ssc) {
        return record(Decision::deny(DenyReason::StateTransitionDenied,
                                     "returnToNormal called while already in normal state"));
    }
    if (stat_.nsrt) {
        return record(Decision::deny(
            DenyReason::ReturnTrap,
            "NSRT=1 traps the secure-to-normal return; transfer intercepted"));
    }
    stat_.ssc = false;
    return record(Decision::allow("secure-to-normal return completed (SSC cleared) for " +
                                   std::string(toString(privilege)) + " context"));
}

// ---------------------------------------------------------------------------
// One-call host helpers
// ---------------------------------------------------------------------------

Decision verifyAccess(const RegisterImage& image, const AccessRequest& request) {
    MpuPolicy policy(parseRegisterImage(image));
    return policy.checkAccess(request);
}

Decision verifyControlTransfer(const RegisterImage& image,
                               std::uint32_t target,
                               Privilege privilege,
                               SecurityState state,
                               const std::vector<Gateway>& gateways) {
    MpuPolicy policy(parseRegisterImage(image));
    for (const Gateway& gateway : gateways) {
        policy.registerGateway(gateway);
    }
    return policy.checkControlTransfer(target, privilege, state);
}

} // namespace arc::secure_shield
