#include "amdvi/amdvi.hpp"
#include "amdvi/amdvi_layout.hpp"
#include "amdvi/amdvi_util.hpp"

#include <algorithm>
#include <unordered_set>

namespace amdvi {
namespace {

struct ParsedDte {
    uint32_t d[8] = {};
    bool valid = false;
    bool tv = false;
    bool iv = false;
    bool gv = false;
    uint32_t mode = 0;
    uint32_t domainId = 0;
    uint32_t intCtl = 0;
    uint64_t rootPointer = 0;
    uint64_t irtPointer = 0;
};

class Engine {
public:
    Engine(const IPhysicalMemory& memory,
           const std::map<uint16_t, DevicePolicy>& policies,
           const Config& config)
        : memory_(memory), policies_(policies), config_(config) {
        maxAddress_ = (config.maxPhyAddrBits >= 64u)
                          ? ~uint64_t{0}
                          : (uint64_t{1} << config.maxPhyAddrBits) - 1u;
    }

    VerificationReport run(const DeviceTableImage& deviceTable) {
        report_ = VerificationReport{};
        parseAll(deviceTable);
        detectDomainAliases();
        for (const uint16_t deviceId : deviceOrder_) {
            verifyDevice(deviceId);
        }
        return std::move(report_);
    }

private:
    const IPhysicalMemory& memory_;
    const std::map<uint16_t, DevicePolicy>& policies_;
    Config config_;
    uint64_t maxAddress_ = 0;
    VerificationReport report_;
    std::map<uint16_t, ParsedDte> parsed_;
    std::vector<uint16_t> deviceOrder_;

    DeviceReport& reportFor(uint16_t deviceId) {
        for (DeviceReport& device : report_.devices) {
            if (device.deviceId == deviceId) {
                return device;
            }
        }
        DeviceReport created;
        created.deviceId = deviceId;
        report_.devices.push_back(std::move(created));
        return report_.devices.back();
    }

    void emit(DeviceReport& report, ErrorCode code, std::string message) {
        Diagnostic diag;
        diag.code = code;
        diag.deviceId = report.deviceId;
        diag.domainId = report.domainId;
        diag.message = std::move(message);
        report.diagnostics.push_back(std::move(diag));
    }

    void parseAll(const DeviceTableImage& deviceTable) {
        for (std::size_t index = 0; index < deviceTable.entryCount;
             ++index) {
            const uint16_t deviceId = static_cast<uint16_t>(index & 0xFFFFu);
            const uint64_t entryAddress =
                deviceTable.address +
                static_cast<uint64_t>(index) * layout::kDteSizeBytes;
            ParsedDte dte;
            bool readable = true;
            for (int word = 0; word < 8; ++word) {
                if (!detail::readLe32(
                        memory_,
                        entryAddress + static_cast<uint64_t>(word * 4),
                        dte.d[word])) {
                    readable = false;
                    break;
                }
            }
            if (!readable) {
                DeviceReport& report = reportFor(deviceId);
                emit(report, ErrorCode::TableReadFault,
                     "Device Table Entry is not resident in memory");
                continue;
            }
            decodeDte(dte);
            parsed_[deviceId] = dte;
            deviceOrder_.push_back(deviceId);
        }
    }

    void decodeDte(ParsedDte& dte) const {
        dte.valid =
            (dte.d[0] & (1u << layout::dte::d0Valid)) != 0;
        dte.tv =
            (dte.d[0] & (1u << layout::dte::d0Translation)) != 0;
        dte.iv =
            (dte.d[0] & (1u << layout::dte::d0InterruptValid)) != 0;
        dte.gv =
            (dte.d[5] & (1u << layout::dte::d5GuestVirtual)) != 0;
        dte.mode = dte.d[1] & layout::dte::d1ModeMask;
        dte.domainId = dte.d[4] & layout::dte::d4DomainMask;
        dte.intCtl = dte.d[6] & layout::dte::d6IntCtlMask;
        dte.rootPointer =
            static_cast<uint64_t>(dte.d[2]) |
            (static_cast<uint64_t>(dte.d[3] & layout::dte::d3RootHighMask)
             << 32);
        const uint64_t irtLow =
            static_cast<uint64_t>(
                (dte.d[6] & layout::dte::d6IrtLowMask) >>
                layout::dte::d6IrtLowShift)
            << layout::kPageShift;
        const uint64_t irtHigh =
            static_cast<uint64_t>(dte.d[7] &
                                  layout::dte::d7IrtHighMask)
            << 32;
        dte.irtPointer = irtLow | irtHigh;
    }

    void detectDomainAliases() {
        struct Owner {
            uint32_t tenantId;
            uint16_t deviceId;
        };
        std::map<uint32_t, Owner> domainOwner;
        for (uint16_t deviceId : deviceOrder_) {
            const ParsedDte& dte = parsed_[deviceId];
            if (!dte.valid || !dte.tv) {
                continue;
            }
            auto policy = policies_.find(deviceId);
            if (policy == policies_.end()) {
                continue;
            }
            const uint32_t tenant = policy->second.tenantId;
            auto inserted =
                domainOwner.emplace(dte.domainId,
                                    Owner{tenant, deviceId});
            if (!inserted.second &&
                inserted.first->second.tenantId != tenant) {
                DeviceReport& first =
                    reportFor(inserted.first->second.deviceId);
                first.domainId = dte.domainId;
                emit(first, ErrorCode::DteDomainAliasConflict,
                     "DomainID is aliased across distinct tenants");
                DeviceReport& second = reportFor(deviceId);
                second.domainId = dte.domainId;
                emit(second, ErrorCode::DteDomainAliasConflict,
                     "DomainID is aliased across distinct tenants");
            }
        }
    }

    void verifyDevice(uint16_t deviceId) {
        auto policyIt = policies_.find(deviceId);
        if (policyIt == policies_.end()) {
            return;
        }
        const DevicePolicy& policy = policyIt->second;
        const ParsedDte& dte = parsed_[deviceId];
        DeviceReport& report = reportFor(deviceId);
        report.domainId = dte.domainId;

        if (!dte.valid) {
            emit(report, ErrorCode::DteNotPresent,
                 "Device Table Entry V bit is clear");
            return;
        }
        checkDteReserved(report, dte);
        checkDteFlags(report, policy, dte);
        if (dte.tv) {
            checkDomain(report, policy, dte);
            checkRoot(report, dte);
        }
        if (dte.iv && !dte.gv && policy.irteCount > 0) {
            checkInterruptTable(report, policy, dte);
        }
        report.reachableRanges =
            detail::mergeRanges(std::move(report.reachableRanges));
    }

    void checkDteReserved(DeviceReport& report, const ParsedDte& dte) {
        if ((dte.d[0] & layout::dte::d0ReservedMask) != 0 ||
            (dte.d[1] & layout::dte::d1ReservedMask) != 0 ||
            (dte.d[3] & layout::dte::d3ReservedMask) != 0 ||
            (dte.d[5] & layout::dte::d5ReservedMask) != 0) {
            emit(report, ErrorCode::DteReservedBitSet,
                 "Reserved DTE bit is non-zero");
        }
        if (dte.gv) {
            if ((dte.d[6] & layout::dte::d6ReservedGuestMask) != 0 ||
                (dte.d[7] & layout::dte::d7ReservedGuestMask) != 0) {
                emit(report, ErrorCode::DteReservedBitSet,
                     "Reserved guest-mode DTE bit is non-zero");
            }
        } else if ((dte.d[6] & layout::dte::d6ReservedNoGuestMask) != 0 ||
                   (dte.d[7] &
                    layout::dte::d7ReservedNoGuestMask) != 0) {
            emit(report, ErrorCode::DteReservedBitSet,
                 "Reserved DTE interrupt/pointer bit is non-zero");
        }
    }

    void checkDteFlags(DeviceReport& report, const DevicePolicy& policy,
                       const ParsedDte& dte) {
        if (dte.mode > layout::dte::dMaxMode) {
            emit(report, ErrorCode::DteInvalidMode,
                 "DTE Mode field uses reserved value 7");
        }
        if (dte.gv && !policy.allowGuestVirtualization) {
            emit(report, ErrorCode::DteGuestVirtualizationBlocked,
                 "GV (guest virtualization) is not permitted for tenant");
        }
        if (policy.requireTranslation && !dte.tv) {
            emit(report, ErrorCode::DteInvalidFlagCombination,
                 "TV is clear: device is not bound to a translation domain");
        }
        if (policy.requireInterruptRemap && !dte.iv) {
            emit(report, ErrorCode::DteInterruptRemapDisabled,
                 "IV is clear: interrupt remapping is disabled");
        }
        if (dte.iv) {
            if (dte.intCtl ==
                layout::dte::kIntCtlLegacyPassThrough) {
                emit(report, ErrorCode::DteInterruptPassthrough,
                     "IntCtl selects legacy/pass-through interrupt delivery");
            } else if (dte.intCtl == layout::dte::kIntCtlReserved) {
                emit(report, ErrorCode::DteInvalidFlagCombination,
                     "IntCtl uses reserved encoding 3");
            } else if (dte.intCtl == layout::dte::kIntCtlVapicIrte &&
                       !policy.allowVapicIrte) {
                emit(report, ErrorCode::DteInvalidFlagCombination,
                     "VAPIC IRTE format is not permitted for tenant");
            }
        }
    }

    void checkDomain(DeviceReport& report, const DevicePolicy& policy,
                     const ParsedDte& dte) {
        if (policy.allowedDomainIds.empty()) {
            return;
        }
        if (std::find(policy.allowedDomainIds.begin(),
                      policy.allowedDomainIds.end(),
                      dte.domainId) == policy.allowedDomainIds.end()) {
            emit(report, ErrorCode::DteDomainNotAllowed,
                 "DomainID is not in the per-device allow list");
        }
    }

    bool inHostRange(uint64_t address) const {
        return address <= maxAddress_;
    }

    void checkRoot(DeviceReport& report, const ParsedDte& dte) {
        if (dte.rootPointer == 0) {
            emit(report, ErrorCode::DteRootOutOfRange,
                 "I/O page-table root pointer is null");
            return;
        }
        if (!detail::isAligned(dte.rootPointer, layout::kPageShift)) {
            emit(report, ErrorCode::DteRootNotAligned,
                 "I/O page-table root pointer is not 4 KiB aligned");
        }
        if (!inHostRange(dte.rootPointer)) {
            emit(report, ErrorCode::DteRootOutOfRange,
                 "I/O page-table root pointer exceeds MAXPHYADDR");
            return;
        }
        walkPageTables(report, dte);
    }

#include "amdvi_engine_tables.inc"
};

} // namespace

Verifier::Verifier(const IPhysicalMemory& memory,
                   const std::map<uint16_t, DevicePolicy>& policies,
                   Config config)
    : memory_(memory), policies_(policies), config_(config) {}

VerificationReport Verifier::verify(
    const DeviceTableImage& deviceTable) const {
    if (config_.maxPhyAddrBits < 12u || config_.maxPhyAddrBits > 52u ||
        deviceTable.entryCount > 0xFFFFu) {
        VerificationReport report;
        DeviceReport invalid;
        Diagnostic diag;
        diag.code = ErrorCode::InvalidParameter;
        diag.message = "Invalid verifier configuration or device table size";
        invalid.diagnostics.push_back(std::move(diag));
        report.devices.push_back(std::move(invalid));
        return report;
    }
    if (deviceTable.entryCount == 0) {
        return VerificationReport{};
    }
    Engine engine(memory_, policies_, config_);
    return engine.run(deviceTable);
}

} // namespace amdvi
