#include "gicr_audit/gicr_audit.hpp"

#include <algorithm>

namespace gicr_audit {
namespace {

bool regionOverlap(const PhysRegion& a, const PhysRegion& b) {
    if (a.size == 0ULL || b.size == 0ULL) {
        return false;
    }
    const uint64_t a_end = a.base + a.size;
    const uint64_t b_end = b.base + b.size;
    if (a_end < a.base || b_end < b.base) {
        return true;  // Malformed (wrapped) region: fail closed.
    }
    return a.base < b_end && b.base < a_end;
}

bool regionContains(const PhysRegion& outer, const PhysRegion& inner) {
    const uint64_t outer_end = outer.base + outer.size;
    const uint64_t inner_end = inner.base + inner.size;
    if (outer_end < outer.base || inner_end < inner.base) {
        return false;
    }
    return outer.base <= inner.base && inner_end <= outer_end;
}

bool isProtectedIntid(const SecurityPolicy& policy, uint32_t intid) {
    return std::find(policy.protected_sgi_ppi.begin(),
                     policy.protected_sgi_ppi.end(),
                     intid) != policy.protected_sgi_ppi.end();
}

void auditTableRegion(const GicrSnapshot& snap,
                      const SecurityPolicy& policy,
                      const PhysRegion& region,
                      ViolationCode align_code,
                      uint64_t raw_low_res0_mask,
                      uint64_t raw_register,
                      uint64_t alignment,
                      AuditResult& result,
                      const char* table_name) {
    auto add = [&](ViolationCode code, const std::string& message) {
        result.violations.push_back(
            Violation{code, snap.pe_id, kInvalidIntid, region.base, message});
    };

    if ((raw_register & raw_low_res0_mask) != 0ULL ||
        (region.base & (alignment - 1ULL)) != 0ULL) {
        add(align_code,
            std::string("PE ") + std::to_string(snap.pe_id) + " " +
                table_name + " base is not correctly aligned");
    }

    const uint64_t end = region.base + region.size;
    if (end < region.base) {
        add(ViolationCode::AddressWraparound,
            std::string("PE ") + std::to_string(snap.pe_id) + " " +
                table_name + " wraps around the 64-bit address space");
        return;
    }
    if (end > policy.max_physical_address + 1ULL) {
        add(ViolationCode::OutsideNsMemory,
            std::string("PE ") + std::to_string(snap.pe_id) + " " +
                table_name +
                " extends past the implemented physical address space");
    }

    bool inside_ns_ram = false;
    for (const PhysRegion& ram : policy.ns_ram) {
        if (regionContains(ram, region)) {
            inside_ns_ram = true;
            break;
        }
    }
    if (!inside_ns_ram) {
        add(ViolationCode::OutsideNsMemory,
            std::string("PE ") + std::to_string(snap.pe_id) + " " +
                table_name +
                " is not fully contained in Non-Secure RAM");
    }
    for (const PhysRegion& protected_region : policy.protected_regions) {
        if (regionOverlap(protected_region, region)) {
            add(ViolationCode::OverlapsProtectedRegion,
                std::string("PE ") + std::to_string(snap.pe_id) + " " +
                    table_name +
                    " overlaps a Secure/EL3/Root protected region");
        }
    }
    for (const PhysRegion& mmio : policy.mmio_regions) {
        if (regionOverlap(mmio, region)) {
            add(ViolationCode::OverlapsMmio,
                std::string("PE ") + std::to_string(snap.pe_id) + " " +
                    table_name + " overlaps an MMIO window");
        }
    }
}

void auditSgiPpi(const GicrSnapshot& snap,
                 const SecurityPolicy& policy,
                 AuditResult& result) {
    for (uint32_t intid = 0; intid < kSgiPpiCount; ++intid) {
        const InterruptGroup group =
            decodeGroup(snap.gicr_igroupr0, snap.gicr_igrpmodr0, intid);
        const bool enabled =
            ((snap.gicr_isenabler0 >> intid) & 1u) != 0u;
        const bool protected_intid = isProtectedIntid(policy, intid);
        const uint8_t priority = snap.gicr_ipriorityr[intid];

        auto add = [&](ViolationCode code, const std::string& message) {
            result.violations.push_back(
                Violation{code, snap.pe_id, intid,
                          static_cast<uint64_t>(priority), message});
        };

        switch (group) {
            case InterruptGroup::Reserved:
                add(ViolationCode::ReservedGroupEncoding,
                    std::string("PE ") + std::to_string(snap.pe_id) +
                        " INTID " + std::to_string(intid) +
                        " uses the reserved (1,1) group encoding");
                break;
            case InterruptGroup::NonSecureGroup1:
                if (protected_intid) {
                    add(ViolationCode::ProtectedInterruptLeak,
                        std::string("PE ") + std::to_string(snap.pe_id) +
                            " protected INTID " + std::to_string(intid) +
                            " is assigned to Non-Secure Group 1");
                }
                if (priority < kNonSecurePriorityLowerBound) {
                    add(ViolationCode::NonSecurePriorityInversion,
                        std::string("PE ") + std::to_string(snap.pe_id) +
                            " Non-Secure INTID " + std::to_string(intid) +
                            " priority 0x" +
                            std::to_string(static_cast<unsigned>(priority)) +
                            " is higher than the Non-Secure lower bound 0x80");
                }
                break;
            case InterruptGroup::SecureGroup0:
            case InterruptGroup::SecureGroup1:
                if ((enabled || protected_intid) &&
                    priority >= kNonSecurePriorityLowerBound) {
                    add(ViolationCode::SecurePriorityInversion,
                        std::string("PE ") + std::to_string(snap.pe_id) +
                            " Secure INTID " + std::to_string(intid) +
                            " priority 0x" +
                            std::to_string(static_cast<unsigned>(priority)) +
                            " is not higher than the Secure/Non-Secure boundary");
                }
                break;
        }
    }
}

void auditLpiTables(const GicrSnapshot& snap,
                    const SecurityPolicy& policy,
                    PhysReadCallback read_phys,
                    void* read_context,
                    const PhysRegion& prop_region,
                    const PhysRegion& pend_region,
                    uint32_t idbits,
                    AuditResult& result) {
    if (!lpiEnabled(snap.gicr_ctlr)) {
        return;
    }

    auto add = [&](ViolationCode code, uint32_t intid, uint64_t address,
                   const std::string& message) {
        result.violations.push_back(
            Violation{code, snap.pe_id, intid, address, message});
    };

    const uint32_t max_idbits = decodeTyperMaxIdbits(snap.gicr_typer);
    if (idbits < 13u) {
        add(ViolationCode::LpiIdbitsTooSmall, kInvalidIntid,
            prop_region.base,
            std::string("PE ") + std::to_string(snap.pe_id) +
                " EnableLPIs set but IDbits " + std::to_string(idbits) +
                " is below the minimum of 13");
    }
    if (max_idbits != 0u && idbits > max_idbits) {
        add(ViolationCode::UnsupportedIdbits, kInvalidIntid,
            prop_region.base,
            std::string("PE ") + std::to_string(snap.pe_id) + " IDbits " +
                std::to_string(idbits) +
                " exceeds the GICR_TYPER supported maximum " +
                std::to_string(max_idbits));
    }

    if (read_phys == nullptr) {
        add(ViolationCode::ReaderUnavailable, kInvalidIntid,
            prop_region.base,
            std::string("PE ") + std::to_string(snap.pe_id) +
                " has LPIs enabled but no physical memory reader was supplied");
        return;
    }

    const auto pe_policy_it = policy.pe_policies.find(snap.pe_id);
    const PeSecurityPolicy* pe_policy =
        pe_policy_it == policy.pe_policies.end() ? nullptr
                                                 : &pe_policy_it->second;

    std::vector<uint8_t> config(static_cast<std::size_t>(prop_region.size),
                                0u);
    if (!read_phys(prop_region.base, config.data(), config.size(),
                   read_context)) {
        add(ViolationCode::ReaderFailed, kInvalidIntid, prop_region.base,
            std::string("PE ") + std::to_string(snap.pe_id) +
                " LPI configuration table could not be read");
        return;
    }

    for (std::size_t k = 0; k < config.size(); ++k) {
        const uint8_t entry = config[k];
        if ((entry & 0x1u) == 0u) {
            continue;  // LPI disabled.
        }
        const uint32_t intid =
            kLpiBaseIntid + static_cast<uint32_t>(k);
        const uint8_t priority = static_cast<uint8_t>(entry & 0xFCu);
        if (!lpiIntidAuthorized(pe_policy, intid)) {
            add(ViolationCode::UnauthorizedLpi, intid,
                prop_region.base + static_cast<uint64_t>(k),
                std::string("PE ") + std::to_string(snap.pe_id) +
                    " enables unauthorized LPI INTID " +
                    std::to_string(intid));
        }
        if (priority < kNonSecurePriorityLowerBound) {
            add(ViolationCode::LpiPriorityBelowBound, intid,
                prop_region.base + static_cast<uint64_t>(k),
                std::string("PE ") + std::to_string(snap.pe_id) +
                    " LPI INTID " + std::to_string(intid) +
                    " priority 0x" +
                    std::to_string(static_cast<unsigned>(priority)) +
                    " violates the Non-Secure lower bound 0x80");
        }
    }

    std::vector<uint8_t> pend_reserved(kPendReservedBytes, 0u);
    if (!read_phys(pend_region.base, pend_reserved.data(),
                   pend_reserved.size(), read_context)) {
        add(ViolationCode::ReaderFailed, kInvalidIntid, pend_region.base,
            std::string("PE ") + std::to_string(snap.pe_id) +
                " LPI pending table reserved area could not be read");
        return;
    }
    for (std::size_t i = 0; i < pend_reserved.size(); ++i) {
        if (pend_reserved[i] != 0u) {
            add(ViolationCode::PendReservedNonZero, kInvalidIntid,
                pend_region.base + static_cast<uint64_t>(i),
                std::string("PE ") + std::to_string(snap.pe_id) +
                    " pending table reserved INTID 0..8191 area is nonzero");
            break;
        }
    }
}

struct PeGeometry {
    uint32_t pe_id;
    PhysRegion prop;
    PhysRegion pend;
};

void auditCrossPe(const std::vector<PeGeometry>& geometries,
                  AuditResult& result) {
    for (std::size_t i = 0; i < geometries.size(); ++i) {
        for (std::size_t j = i + 1; j < geometries.size(); ++j) {
            const PeGeometry& a = geometries[i];
            const PeGeometry& b = geometries[j];

            if (regionOverlap(a.pend, b.pend)) {
                result.violations.push_back(Violation{
                    ViolationCode::SharedPendTable, a.pe_id, kInvalidIntid,
                    a.pend.base,
                    std::string("PE ") + std::to_string(a.pe_id) +
                        " pending table overlaps the pending table of PE " +
                        std::to_string(b.pe_id)});
            }

            const bool identical = a.prop.base == b.prop.base &&
                                   a.prop.size == b.prop.size;
            if (!identical && regionOverlap(a.prop, b.prop)) {
                result.violations.push_back(Violation{
                    ViolationCode::PropTablePartialOverlap, a.pe_id,
                    kInvalidIntid, a.prop.base,
                    std::string("PE ") + std::to_string(a.pe_id) +
                        " property table partially overlaps the property "
                        "table of PE " +
                        std::to_string(b.pe_id) +
                        "; only identical shared tables are permitted"});
            }
        }
    }
}

}  // namespace

bool AuditResult::hasViolation(ViolationCode code) const {
    return std::any_of(violations.begin(), violations.end(),
                       [code](const Violation& violation) {
                           return violation.code == code;
                       });
}

uint32_t decodePropbaserIdbits(uint64_t gicr_propbaser) {
    return static_cast<uint32_t>(gicr_propbaser & kPropbaserIdbitsMask);
}

uint32_t decodeTyperMaxIdbits(uint32_t gicr_typer) {
    return (gicr_typer & kGicrTyperMaxIdbitsMask) >>
           kGicrTyperMaxIdbitsShift;
}

uint64_t decodePropbaserBase(uint64_t gicr_propbaser) {
    return gicr_propbaser & kPropbaserPaMask;
}

uint64_t decodePendbaserBase(uint64_t gicr_pendbaser) {
    return gicr_pendbaser & kPendbaserPaMask;
}

uint64_t lpiPropertyTableSize(uint32_t idbits) {
    return (1ULL << (static_cast<uint64_t>(idbits) + 1ULL)) -
           static_cast<uint64_t>(kLpiBaseIntid);
}

uint64_t lpiPendingTableSize(uint32_t idbits) {
    return (1ULL << (static_cast<uint64_t>(idbits) + 1ULL)) / 8ULL;
}

bool lpiEnabled(uint32_t gicr_ctlr) {
    return (gicr_ctlr & kGicrCtlrEnableLpis) != 0u;
}

InterruptGroup decodeGroup(uint32_t igroupr0, uint32_t igrpmodr0,
                           uint32_t intid) {
    const bool group1 = ((igroupr0 >> intid) & 1u) != 0u;
    const bool modifier = ((igrpmodr0 >> intid) & 1u) != 0u;
    if (group1) {
        return modifier ? InterruptGroup::Reserved
                        : InterruptGroup::NonSecureGroup1;
    }
    return modifier ? InterruptGroup::SecureGroup1
                    : InterruptGroup::SecureGroup0;
}

bool lpiIntidAuthorized(const PeSecurityPolicy* pe_policy, uint32_t intid) {
    if (pe_policy == nullptr) {
        return false;
    }
    for (const IntIdRange& range : pe_policy->authorized_lpi_ranges) {
        if (intid >= range.first && intid <= range.last) {
            return true;
        }
    }
    return false;
}

const char* toString(ViolationCode code) {
    switch (code) {
        case ViolationCode::None:
            return "None";
        case ViolationCode::UnsupportedIdbits:
            return "UnsupportedIdbits";
        case ViolationCode::LpiIdbitsTooSmall:
            return "LpiIdbitsTooSmall";
        case ViolationCode::PropbaseAlignment:
            return "PropbaseAlignment";
        case ViolationCode::PendbaseAlignment:
            return "PendbaseAlignment";
        case ViolationCode::AddressWraparound:
            return "AddressWraparound";
        case ViolationCode::OutsideNsMemory:
            return "OutsideNsMemory";
        case ViolationCode::OverlapsProtectedRegion:
            return "OverlapsProtectedRegion";
        case ViolationCode::OverlapsMmio:
            return "OverlapsMmio";
        case ViolationCode::SharedPendTable:
            return "SharedPendTable";
        case ViolationCode::PropTablePartialOverlap:
            return "PropTablePartialOverlap";
        case ViolationCode::ReservedGroupEncoding:
            return "ReservedGroupEncoding";
        case ViolationCode::ProtectedInterruptLeak:
            return "ProtectedInterruptLeak";
        case ViolationCode::SecurePriorityInversion:
            return "SecurePriorityInversion";
        case ViolationCode::NonSecurePriorityInversion:
            return "NonSecurePriorityInversion";
        case ViolationCode::UnauthorizedLpi:
            return "UnauthorizedLpi";
        case ViolationCode::LpiPriorityBelowBound:
            return "LpiPriorityBelowBound";
        case ViolationCode::PendReservedNonZero:
            return "PendReservedNonZero";
        case ViolationCode::ReaderFailed:
            return "ReaderFailed";
        case ViolationCode::ReaderUnavailable:
            return "ReaderUnavailable";
    }
    return "Unknown";
}

AuditResult auditGicrSnapshots(const std::vector<GicrSnapshot>& snapshots,
                               const SecurityPolicy& policy,
                               PhysReadCallback read_phys,
                               void* read_context) {
    AuditResult result;
    std::vector<PeGeometry> geometries;
    geometries.reserve(snapshots.size());

    for (const GicrSnapshot& snap : snapshots) {
        const uint32_t idbits = decodePropbaserIdbits(snap.gicr_propbaser);
        const uint64_t prop_base = decodePropbaserBase(snap.gicr_propbaser);
        const uint64_t pend_base = decodePendbaserBase(snap.gicr_pendbaser);
        const PhysRegion prop_region{
            prop_base, lpiPropertyTableSize(idbits)};
        const PhysRegion pend_region{
            pend_base, lpiPendingTableSize(idbits)};

        auditTableRegion(snap, policy, prop_region,
                         ViolationCode::PropbaseAlignment,
                         kPropbaserLowRes0Mask,
                         snap.gicr_propbaser, 4096ULL, result,
                         "GICR_PROPBASER property table");
        auditTableRegion(snap, policy, pend_region,
                         ViolationCode::PendbaseAlignment,
                         kPendbaserLowRes0Mask, snap.gicr_pendbaser,
                         65536ULL, result,
                         "GICR_PENDBASER pending table");

        auditSgiPpi(snap, policy, result);
        auditLpiTables(snap, policy, read_phys, read_context, prop_region,
                       pend_region, idbits, result);

        geometries.push_back(PeGeometry{snap.pe_id, prop_region, pend_region});
    }

    auditCrossPe(geometries, result);
    return result;
}

}  // namespace gicr_audit
