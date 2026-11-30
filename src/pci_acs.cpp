#include "pci_acs/pci_acs.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace pci_acs {
namespace {

constexpr std::uint16_t kRequiredAcsBits = 0x001FU;

std::uint8_t read8(const ConfigBytes& config, std::size_t offset) noexcept
{
    return config[offset];
}

std::uint16_t read16(const ConfigBytes& config, std::size_t offset) noexcept
{
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(config[offset]) |
        (static_cast<std::uint16_t>(config[offset + 1U]) << 8U));
}

std::uint32_t read32(const ConfigBytes& config, std::size_t offset) noexcept
{
    return static_cast<std::uint32_t>(
        static_cast<std::uint32_t>(config[offset]) |
        (static_cast<std::uint32_t>(config[offset + 1U]) << 8U) |
        (static_cast<std::uint32_t>(config[offset + 2U]) << 16U) |
        (static_cast<std::uint32_t>(config[offset + 3U]) << 24U));
}

void addIssue(ParsedConfig& parsed, ParseIssueCode code, std::uint16_t offset,
              std::string message)
{
    parsed.issues.push_back(ParseIssue{code, offset, std::move(message)});
}

const BarSizeHint* findBarHint(const ParseOptions& options,
                               std::uint8_t index) noexcept
{
    const auto it = std::find_if(
        options.barSizes.begin(), options.barSizes.end(),
        [index](const BarSizeHint& hint) { return hint.index == index; });
    if (it == options.barSizes.end()) {
        return nullptr;
    }
    return &(*it);
}

void applyBarSize(ParsedConfig& parsed, BarWindow& bar,
                  const ParseOptions& options)
{
    const std::uint16_t configOffset = static_cast<std::uint16_t>(
        0x10U + (static_cast<unsigned>(bar.index) * 4U));
    const BarSizeHint* hint = findBarHint(options, bar.index);
    if (hint == nullptr || hint->size == 0U) {
        return;
    }

    bar.size = hint->size;
    bar.size_known = true;
    if ((bar.size & (bar.size - 1U)) != 0U) {
        addIssue(parsed, ParseIssueCode::MisalignedBar, configOffset,
                 "BAR size hint is not a power of two");
    }
    if ((bar.base & (bar.size - 1U)) != 0U) {
        addIssue(parsed, ParseIssueCode::MisalignedBar, configOffset,
                 "BAR base is not aligned to its size");
    }
}

void parseStandardHeader(const ConfigBytes& config, ParsedConfig& parsed)
{
    ConfigHeader& header = parsed.header;
    header.vendorId = read16(config, 0x00U);
    header.deviceId = read16(config, 0x02U);
    header.command = read16(config, 0x04U);
    header.status = read16(config, 0x06U);
    header.revisionId = read8(config, 0x08U);
    header.programmingInterface = read8(config, 0x09U);
    header.subclass = read8(config, 0x0AU);
    header.baseClass = read8(config, 0x0BU);
    header.headerType = static_cast<std::uint8_t>(read8(config, 0x0EU) & 0x7FU);
    header.multifunction = (read8(config, 0x0EU) & 0x80U) != 0U;
    header.classCode =
        (static_cast<std::uint32_t>(header.baseClass) << 16U) |
        (static_cast<std::uint32_t>(header.subclass) << 8U) |
        static_cast<std::uint32_t>(header.programmingInterface);

    if (header.headerType == 1U) {
        header.primaryBus = read8(config, 0x18U);
        header.secondaryBus = read8(config, 0x19U);
        header.subordinateBus = read8(config, 0x1AU);
    }
}

void parseBars(const ConfigBytes& config, ParsedConfig& parsed,
               const ParseOptions& options)
{
    const std::uint8_t barCount =
        parsed.header.headerType == 1U ? 2U : 6U;
    for (std::uint8_t index = 0U; index < barCount; ++index) {
        const std::size_t offset =
            0x10U + (static_cast<std::size_t>(index) * 4U);
        const std::uint32_t value = read32(config, offset);

        BarWindow bar;
        bar.index = index;
        if (value == 0U) {
            parsed.bars.push_back(bar);
            continue;
        }

        if ((value & 0x00000001U) != 0U) {
            bar.kind = BarKind::Io;
            bar.base = static_cast<std::uint64_t>(value & 0xFFFFFFFCU);
            applyBarSize(parsed, bar, options);
            parsed.bars.push_back(bar);
            continue;
        }

        const std::uint32_t type = (value >> 1U) & 0x00000003U;
        if (type == 0U) {
            bar.kind = BarKind::Memory32;
            bar.prefetchable = (value & 0x00000008U) != 0U;
            bar.base = static_cast<std::uint64_t>(value & 0xFFFFFFF0U);
        } else if (type == 2U) {
            if (index + 1U >= barCount) {
                addIssue(parsed, ParseIssueCode::ReservedBarType,
                         static_cast<std::uint16_t>(offset),
                         "64-bit memory BAR lacks an upper 32-bit slot");
                continue;
            }
            bar.kind = BarKind::Memory64;
            bar.prefetchable = (value & 0x00000008U) != 0U;
            const std::uint32_t upper = read32(config, offset + 4U);
            bar.base = static_cast<std::uint64_t>(value & 0xFFFFFFF0U) |
                       (static_cast<std::uint64_t>(upper) << 32U);
            ++index;
        } else {
            addIssue(parsed, ParseIssueCode::ReservedBarType,
                     static_cast<std::uint16_t>(offset),
                     "reserved BAR type encoding");
            continue;
        }

        applyBarSize(parsed, bar, options);
        parsed.bars.push_back(bar);
    }
}

void parseBridgeWindows(const ConfigBytes& config, ParsedConfig& parsed)
{
    if (parsed.header.headerType != 1U) {
        return;
    }

    const std::uint16_t ioBase = read16(config, 0x1CU);
    const std::uint16_t ioLimit = read16(config, 0x1DU);
    if ((ioBase & 0xF000U) != 0U && (ioLimit & 0xF000U) != 0U) {
        BridgeWindow window;
        window.io = true;
        window.valid = true;
        window.base = static_cast<std::uint64_t>(ioBase & 0x00F0U) << 8U;
        window.limit = (static_cast<std::uint64_t>(ioLimit & 0x00F0U) << 8U) |
                       0x0FFFU;
        parsed.bridgeWindows.push_back(window);
    }

    const std::uint16_t memoryBase = read16(config, 0x20U);
    const std::uint16_t memoryLimit = read16(config, 0x22U);
    if ((memoryBase & 0xFFF0U) <= (memoryLimit & 0xFFF0U) &&
        (memoryBase & 0xFFF0U) != 0U) {
        BridgeWindow window;
        window.valid = true;
        window.base = static_cast<std::uint64_t>(memoryBase & 0xFFF0U) << 16U;
        window.limit =
            (static_cast<std::uint64_t>(memoryLimit & 0xFFF0U) << 16U) |
            0x000FFFFFU;
        parsed.bridgeWindows.push_back(window);
    }

    const std::uint16_t prefBase = read16(config, 0x24U);
    const std::uint16_t prefLimit = read16(config, 0x26U);
    const std::uint32_t prefBaseUpper = read32(config, 0x28U);
    const std::uint32_t prefLimitUpper = read32(config, 0x2CU);
    if ((prefBase & 0xFFF0U) != 0U) {
        BridgeWindow window;
        window.prefetchable = true;
        window.valid = true;
        window.base =
            (static_cast<std::uint64_t>(prefBase & 0xFFF0U) << 16U) |
            (static_cast<std::uint64_t>(prefBaseUpper) << 32U);
        window.limit =
            (static_cast<std::uint64_t>(prefLimit & 0xFFF0U) << 16U) |
            (static_cast<std::uint64_t>(prefLimitUpper) << 32U) |
            0x000FFFFFU;
        parsed.bridgeWindows.push_back(window);
    }
}

void parseLegacyCapabilities(const ConfigBytes& config, ParsedConfig& parsed)
{
    std::array<bool, 256U> seen{};
    std::uint16_t offset = read8(config, 0x34U);
    std::size_t count = 0U;

    while (offset != 0U) {
        if (offset < static_cast<std::uint16_t>(kLegacyCapabilityStart) ||
            offset > 0x00FCU) {
            addIssue(parsed, ParseIssueCode::LegacyCapabilityPointerOutOfBounds,
                     offset, "legacy capability pointer is outside 0x40..0xfc");
            break;
        }
        if ((offset & 0x0003U) != 0U) {
            addIssue(parsed, ParseIssueCode::LegacyCapabilityPointerMisaligned,
                     offset, "legacy capability pointer is not 4-byte aligned");
            break;
        }
        if (seen[offset]) {
            addIssue(parsed, ParseIssueCode::LegacyCapabilityLoop, offset,
                     "legacy capability linked list contains a cycle");
            break;
        }
        if (count >= 64U) {
            addIssue(parsed, ParseIssueCode::LegacyCapabilityTableTooLong,
                     offset, "legacy capability list exceeds safety limit");
            break;
        }

        seen[offset] = true;
        ++count;
        const std::uint8_t id = read8(config, offset);
        const std::uint8_t next =
            read8(config, static_cast<std::size_t>(offset) + 1U);
        parsed.capabilities.push_back(PciCapability{id, offset, next});
        if (next == 0U) {
            break;
        }

        if ((next & 0x0003U) != 0U) {
            addIssue(parsed,
                     ParseIssueCode::LegacyCapabilityPointerMisaligned, next,
                     "legacy capability next pointer is not 4-byte aligned");
            break;
        }
        if (next < static_cast<std::uint8_t>(kLegacyCapabilityStart)) {
            addIssue(parsed,
                     ParseIssueCode::LegacyCapabilityPointerOutOfBounds, next,
                     "legacy capability next pointer precedes 0x40");
            break;
        }
        if (seen[next]) {
            addIssue(parsed, ParseIssueCode::LegacyCapabilityLoop, next,
                     "legacy capability next pointer creates a cycle");
            break;
        }
        offset = next;
    }
}

void parseExtendedCapabilities(const ConfigBytes& config, ParsedConfig& parsed)
{
    std::array<bool, 1024U> seen{};
    std::uint16_t offset = kExtendedCapabilityStart;
    std::size_t count = 0U;

    while (offset != 0U) {
        if ((offset & 0x0003U) != 0U) {
            addIssue(parsed,
                     ParseIssueCode::ExtendedCapabilityPointerMisaligned, offset,
                     "extended capability pointer is not 4-byte aligned");
            break;
        }
        if (offset < kExtendedCapabilityStart || offset > 0x0FFCU) {
            addIssue(parsed,
                     ParseIssueCode::ExtendedCapabilityPointerOutOfBounds,
                     offset,
                     "extended capability pointer is outside 0x100..0xffc");
            break;
        }
        if (count >= 1024U) {
            addIssue(parsed, ParseIssueCode::ExtendedCapabilityTableTooLong,
                     offset, "extended capability list exceeds safety limit");
            break;
        }

        const std::size_t index = static_cast<std::size_t>(offset / 4U);
        if (seen[index]) {
            addIssue(parsed, ParseIssueCode::ExtendedCapabilityLoop, offset,
                     "extended capability linked list contains a cycle");
            break;
        }
        seen[index] = true;
        ++count;

        const std::uint32_t header =
            read32(config, static_cast<std::size_t>(offset));
        const std::uint16_t id =
            static_cast<std::uint16_t>(header & 0x0000FFFFU);
        const std::uint8_t version =
            static_cast<std::uint8_t>((header >> 16U) & 0x0000000FU);
        const std::uint16_t next =
            static_cast<std::uint16_t>((header >> 20U) & 0x00000FFFU);
        if (offset == kExtendedCapabilityStart && id == 0U &&
            version == 0U && next == 0U) {
            break;
        }
        parsed.extendedCapabilities.push_back(
            ExtendedCapability{id, offset, version, next});
        if (next == 0U) {
            break;
        }
        if ((next & 0x0003U) != 0U) {
            addIssue(parsed,
                     ParseIssueCode::ExtendedCapabilityPointerMisaligned, next,
                     "extended capability next pointer is not 4-byte aligned");
            break;
        }
        if (next < kExtendedCapabilityStart || next > 0x0FFCU) {
            addIssue(parsed,
                     ParseIssueCode::ExtendedCapabilityPointerOutOfBounds,
                     next,
                     "extended capability next pointer is outside 0x100..0xffc");
            break;
        }
        if (seen[static_cast<std::size_t>(next / 4U)]) {
            addIssue(parsed, ParseIssueCode::ExtendedCapabilityLoop, next,
                     "extended capability next pointer creates a cycle");
            break;
        }
        offset = next;
    }
}

void parsePcieCapability(const ConfigBytes& config, ParsedConfig& parsed)
{
    const PciCapability* legacy = parsed.findPciCapability(0x10U);
    if (legacy == nullptr) {
        return;
    }

    const std::size_t offset = legacy->offset;
    if (offset + 0x2CU > static_cast<std::size_t>(kExtendedCapabilityStart)) {
        addIssue(parsed, ParseIssueCode::TruncatedLegacyCapability,
                 legacy->offset,
                 "PCIe capability structure crosses the 256-byte header limit");
        return;
    }
    const std::uint16_t flags = read16(config, offset + 2U);
    PciExpressCapability pcie;
    pcie.offset = legacy->offset;
    pcie.version = static_cast<std::uint8_t>(flags & 0x000FU);
    pcie.type = static_cast<std::uint8_t>((flags >> 4U) & 0x000FU);
    pcie.slotImplemented = (flags & 0x0100U) != 0U;
    pcie.deviceCapabilities = read16(config, offset + 0x04U);
    pcie.deviceControl = read16(config, offset + 0x08U);
    pcie.deviceCapabilities2 = read16(config, offset + 0x24U);
    pcie.deviceControl2 = read16(config, offset + 0x28U);
    parsed.pcie = pcie;
}

bool hasExtendedRegisters(const ExtendedCapability& capability,
                          std::size_t bytes) noexcept
{
    const std::size_t end =
        static_cast<std::size_t>(capability.offset) + bytes;
    if (end <= kConfigSpaceSize) {
        return true;
    }
    return false;
}

void reportTruncated(ParsedConfig& parsed,
                     const ExtendedCapability& capability,
                     const char* name)
{
    addIssue(parsed, ParseIssueCode::TruncatedExtendedCapability,
             capability.offset,
             std::string(name) + " extended capability is truncated at 4096 bytes");
}

void parseAcs(const ConfigBytes& config, ParsedConfig& parsed)
{
    const ExtendedCapability* capability =
        parsed.findExtendedCapability(0x000DU);
    if (capability == nullptr) {
        return;
    }
    if (!hasExtendedRegisters(*capability, 8U)) {
        reportTruncated(parsed, *capability, "ACS");
        return;
    }

    AcsCapability acs;
    acs.offset = capability->offset;
    acs.capabilities = read16(config, static_cast<std::size_t>(acs.offset) + 4U);
    acs.control = read16(config, static_cast<std::size_t>(acs.offset) + 6U);
    parsed.acs = acs;
}

void parseAri(const ConfigBytes& config, ParsedConfig& parsed)
{
    const ExtendedCapability* capability =
        parsed.findExtendedCapability(0x000EU);
    if (capability == nullptr) {
        return;
    }
    if (!hasExtendedRegisters(*capability, 8U)) {
        reportTruncated(parsed, *capability, "ARI");
        return;
    }

    AriCapability ari;
    ari.offset = capability->offset;
    ari.capabilities = read16(config, static_cast<std::size_t>(ari.offset) + 4U);
    ari.control = read16(config, static_cast<std::size_t>(ari.offset) + 6U);
    parsed.ari = ari;
}

void parseAts(const ConfigBytes& config, ParsedConfig& parsed)
{
    const ExtendedCapability* capability =
        parsed.findExtendedCapability(0x000FU);
    if (capability == nullptr) {
        return;
    }
    if (!hasExtendedRegisters(*capability, 8U)) {
        reportTruncated(parsed, *capability, "ATS");
        return;
    }

    AtsCapability ats;
    ats.offset = capability->offset;
    ats.capabilities = read16(config, static_cast<std::size_t>(ats.offset) + 4U);
    ats.control = read16(config, static_cast<std::size_t>(ats.offset) + 6U);
    parsed.ats = ats;
}

void parseSriov(const ConfigBytes& config, ParsedConfig& parsed)
{
    const ExtendedCapability* capability =
        parsed.findExtendedCapability(0x0010U);
    if (capability == nullptr) {
        return;
    }
    if (!hasExtendedRegisters(*capability, 0x3CU)) {
        reportTruncated(parsed, *capability, "SR-IOV");
        return;
    }

    const std::size_t offset = capability->offset;
    SriovCapability sriov;
    sriov.offset = capability->offset;
    sriov.capabilities = read16(config, offset + 0x04U);
    sriov.control = read16(config, offset + 0x08U);
    sriov.status = read16(config, offset + 0x0AU);
    sriov.initialVfs = read16(config, offset + 0x0CU);
    sriov.totalVfs = read16(config, offset + 0x0EU);
    sriov.numVfs = read16(config, offset + 0x10U);
    sriov.functionDependencyLink = read16(config, offset + 0x12U);
    sriov.firstVfOffset = read16(config, offset + 0x14U);
    sriov.vfStride = read16(config, offset + 0x16U);
    sriov.vfDeviceId = read16(config, offset + 0x1AU);
    sriov.supportedPageSize = read32(config, offset + 0x1CU);
    sriov.systemPageSize = read32(config, offset + 0x20U);
    for (std::size_t bar = 0U; bar < sriov.vfBar.size(); ++bar) {
        sriov.vfBar[bar] =
            read32(config, offset + 0x24U + (bar * 4U));
    }
    parsed.sriov = sriov;
}

DeviceRole inferRoleFromHeader(const ParsedConfig& parsed) noexcept
{
    if (parsed.pcie.has_value()) {
        switch (parsed.pcie->type) {
        case 0U:
        case 1U:
            return DeviceRole::Endpoint;
        case 4U:
            return DeviceRole::RootPort;
        case 5U:
            return DeviceRole::UpstreamPort;
        case 6U:
            return DeviceRole::DownstreamPort;
        case 7U:
        case 8U:
            return DeviceRole::Bridge;
        default:
            break;
        }
    }
    if (parsed.header.headerType == 1U) {
        return DeviceRole::Bridge;
    }
    if (parsed.header.headerType == 0U) {
        return DeviceRole::Endpoint;
    }
    return DeviceRole::Unknown;
}

DeviceRole inferRole(const DeviceNode& node, const ParsedConfig& parsed) noexcept
{
    if (node.role != DeviceRole::Auto && node.role != DeviceRole::Unknown) {
        return node.role;
    }
    return inferRoleFromHeader(parsed);
}

bool isPort(DeviceRole role) noexcept
{
    return role == DeviceRole::RootPort || role == DeviceRole::UpstreamPort ||
           role == DeviceRole::DownstreamPort || role == DeviceRole::Bridge;
}

bool requiresAcs(const ParsedConfig& parsed, DeviceRole role) noexcept
{
    if (isPort(role)) {
        return true;
    }
    return parsed.header.multifunction && role != DeviceRole::Endpoint &&
           role != DeviceRole::RootComplex;
}

bool hasFullAcs(const ParsedConfig& parsed) noexcept
{
    return parsed.acs.has_value() &&
           (parsed.acs->capabilities & kRequiredAcsBits) == kRequiredAcsBits &&
           (parsed.acs->control & kRequiredAcsBits) == kRequiredAcsBits;
}

std::string acsBits(std::uint16_t mask)
{
    static const char* const names[5U] = {"V", "B", "R", "C", "U"};
    std::string result;
    for (std::size_t bit = 0U; bit < 5U; ++bit) {
        const std::uint16_t value =
            static_cast<std::uint16_t>(1U << static_cast<unsigned>(bit));
        if ((mask & value) == 0U) {
            continue;
        }
        if (!result.empty()) {
            result += ",";
        }
        result += names[bit];
    }
    return result;
}

std::uint32_t deriveVfRoutingId(const ParsedConfig& sriovPf,
                                std::uint16_t pfRid,
                                std::uint16_t vfIndex) noexcept
{
    const SriovCapability& sriov = *sriovPf.sriov;
    return static_cast<std::uint32_t>(pfRid) +
           static_cast<std::uint32_t>(sriov.firstVfOffset) +
           (static_cast<std::uint32_t>(sriov.vfStride) *
            static_cast<std::uint32_t>(vfIndex));
}

struct NodeInfo {
    const DeviceNode* node = nullptr;
    ParsedConfig parsed;
    DeviceRole role = DeviceRole::Unknown;
    std::vector<Bdf> path;
    bool sriovVf = false;
    bool pathCycle = false;
    bool pathMissing = false;
    bool pathInvalidRoot = false;
};

struct PathProbe {
    std::vector<Bdf> devices;
    bool cycle = false;
    bool missing = false;
    bool invalidRoot = false;
};

PathProbe probePath(const Bdf& start,
                    const std::map<Bdf, std::size_t>& byBdf,
                    const std::vector<NodeInfo>& nodes)
{
    PathProbe probe;
    std::set<Bdf> seen;
    Bdf current = start;

    while (true) {
        if (seen.find(current) != seen.end()) {
            probe.cycle = true;
            return probe;
        }
        const auto it = byBdf.find(current);
        if (it == byBdf.end()) {
            probe.missing = true;
            return probe;
        }
        seen.insert(current);
        probe.devices.push_back(current);
        const NodeInfo& info = nodes[it->second];
        if (!info.node->upstream.has_value()) {
            break;
        }
        current = *info.node->upstream;
    }

    const NodeInfo& root = nodes[byBdf.at(probe.devices.back())];
    probe.invalidRoot =
        !(root.role == DeviceRole::RootComplex ||
          root.role == DeviceRole::RootPort);
    return probe;
}

bool pathContains(const std::vector<Bdf>& path, const Bdf& bdf) noexcept
{
    return std::find(path.begin(), path.end(), bdf) != path.end();
}

bool rangesOverlap(const BarWindow& lhs, const BarWindow& rhs) noexcept
{
    if (lhs.base == 0U || rhs.base == 0U) {
        return false;
    }
    if (lhs.size_known && rhs.size_known) {
        return lhs.base <= rhs.lastAddress() && rhs.base <= lhs.lastAddress();
    }
    return lhs.base == rhs.base;
}

void addFinding(VerificationReport& report, Severity severity,
                FindingCode code, const Bdf& device,
                const std::optional<Bdf>& component, std::uint16_t offset,
                std::vector<Bdf> path, std::string message)
{
    Finding finding;
    finding.severity = severity;
    finding.code = code;
    finding.device = device;
    finding.component = component;
    finding.configOffset = offset;
    finding.path = std::move(path);
    finding.message = std::move(message);
    report.findings.push_back(std::move(finding));
    if (severity == Severity::Error) {
        report.secure = false;
    }
}

Severity severityForParseIssue(ParseIssueCode code) noexcept
{
    switch (code) {
    case ParseIssueCode::MisalignedBar:
        return Severity::Warning;
    default:
        return Severity::Error;
    }
}

FindingCode findingForParseIssue(ParseIssueCode code) noexcept
{
    switch (code) {
    case ParseIssueCode::LegacyCapabilityPointerMisaligned:
        return FindingCode::LegacyCapabilityPointerMisaligned;
    case ParseIssueCode::LegacyCapabilityPointerOutOfBounds:
        return FindingCode::LegacyCapabilityPointerOutOfBounds;
    case ParseIssueCode::LegacyCapabilityLoop:
        return FindingCode::LegacyCapabilityLoop;
    case ParseIssueCode::LegacyCapabilityTableTooLong:
        return FindingCode::LegacyCapabilityLoop;
    case ParseIssueCode::TruncatedLegacyCapability:
        return FindingCode::TruncatedLegacyCapability;
    case ParseIssueCode::ExtendedCapabilityPointerMisaligned:
        return FindingCode::ExtendedCapabilityPointerMisaligned;
    case ParseIssueCode::ExtendedCapabilityPointerOutOfBounds:
        return FindingCode::ExtendedCapabilityPointerOutOfBounds;
    case ParseIssueCode::ExtendedCapabilityLoop:
        return FindingCode::ExtendedCapabilityLoop;
    case ParseIssueCode::ExtendedCapabilityTableTooLong:
        return FindingCode::ExtendedCapabilityLoop;
    case ParseIssueCode::TruncatedExtendedCapability:
        return FindingCode::TruncatedExtendedCapability;
    case ParseIssueCode::ReservedBarType:
        return FindingCode::ReservedBarType;
    case ParseIssueCode::MisalignedBar:
        return FindingCode::MisalignedBar;
    }
    return FindingCode::ReservedBarType;
}

class UnionFind {
public:
    explicit UnionFind(std::size_t size) : parent_(size), rank_(size, 0U)
    {
        for (std::size_t index = 0U; index < size; ++index) {
            parent_[index] = index;
        }
    }

    std::size_t find(std::size_t item)
    {
        while (parent_[item] != item) {
            parent_[item] = parent_[parent_[item]];
            item = parent_[item];
        }
        return item;
    }

    void unite(std::size_t lhs, std::size_t rhs)
    {
        lhs = find(lhs);
        rhs = find(rhs);
        if (lhs == rhs) {
            return;
        }
        if (rank_[lhs] < rank_[rhs]) {
            std::swap(lhs, rhs);
        }
        parent_[rhs] = lhs;
        if (rank_[lhs] == rank_[rhs]) {
            ++rank_[lhs];
        }
    }

private:
    std::vector<std::size_t> parent_;
    std::vector<std::uint8_t> rank_;
};

bool ariForwardingEnabled(const NodeInfo& info) noexcept
{
    return info.parsed.pcie.has_value() &&
           info.parsed.pcie->ariForwardingEnabled();
}

bool endpointAriEnabled(const NodeInfo& endpoint,
                        const std::vector<NodeInfo>& nodes,
                        const std::map<Bdf, std::size_t>& byBdf)
{
    if (endpoint.path.size() <= 1U) {
        return false;
    }
    const auto it = byBdf.find(endpoint.path[1U]);
    if (it == byBdf.end()) {
        return false;
    }
    const NodeInfo& parent = nodes[it->second];
    return isPort(parent.role) && ariForwardingEnabled(parent);
}

bool hasTenantDifference(const NodeInfo& lhs, const NodeInfo& rhs) noexcept
{
    return lhs.node->tenant.has_value() && rhs.node->tenant.has_value() &&
           *lhs.node->tenant != *rhs.node->tenant;
}

} // namespace

std::string toString(const Bdf& bdf)
{
    std::ostringstream stream;
    stream << std::hex << std::nouppercase
           << static_cast<unsigned>(bdf.bus) << ":";
    const unsigned device = static_cast<unsigned>(bdf.device);
    if (device < 16U) {
        stream << "0";
    }
    stream << device << "." << static_cast<unsigned>(bdf.function);
    return stream.str();
}

const char* toString(DeviceRole role) noexcept
{
    switch (role) {
    case DeviceRole::Auto:
        return "auto";
    case DeviceRole::RootComplex:
        return "root-complex";
    case DeviceRole::RootPort:
        return "root-port";
    case DeviceRole::UpstreamPort:
        return "upstream-port";
    case DeviceRole::DownstreamPort:
        return "downstream-port";
    case DeviceRole::Bridge:
        return "bridge";
    case DeviceRole::Endpoint:
        return "endpoint";
    case DeviceRole::Unknown:
        return "unknown";
    }
    return "unknown";
}

const char* toString(BarKind kind) noexcept
{
    switch (kind) {
    case BarKind::Unimplemented:
        return "unimplemented";
    case BarKind::Io:
        return "io";
    case BarKind::Memory32:
        return "memory32";
    case BarKind::Memory64:
        return "memory64";
    case BarKind::Memory64Upper:
        return "memory64-upper";
    }
    return "unimplemented";
}

const char* toString(ParseIssueCode code) noexcept
{
    switch (code) {
    case ParseIssueCode::LegacyCapabilityPointerMisaligned:
        return "legacy-capability-pointer-misaligned";
    case ParseIssueCode::LegacyCapabilityPointerOutOfBounds:
        return "legacy-capability-pointer-out-of-bounds";
    case ParseIssueCode::LegacyCapabilityLoop:
        return "legacy-capability-loop";
    case ParseIssueCode::LegacyCapabilityTableTooLong:
        return "legacy-capability-table-too-long";
    case ParseIssueCode::TruncatedLegacyCapability:
        return "truncated-legacy-capability";
    case ParseIssueCode::ExtendedCapabilityPointerMisaligned:
        return "extended-capability-pointer-misaligned";
    case ParseIssueCode::ExtendedCapabilityPointerOutOfBounds:
        return "extended-capability-pointer-out-of-bounds";
    case ParseIssueCode::ExtendedCapabilityLoop:
        return "extended-capability-loop";
    case ParseIssueCode::ExtendedCapabilityTableTooLong:
        return "extended-capability-table-too-long";
    case ParseIssueCode::TruncatedExtendedCapability:
        return "truncated-extended-capability";
    case ParseIssueCode::ReservedBarType:
        return "reserved-bar-type";
    case ParseIssueCode::MisalignedBar:
        return "misaligned-bar";
    }
    return "unknown";
}

const PciCapability* ParsedConfig::findPciCapability(
    std::uint8_t id) const noexcept
{
    const auto it = std::find_if(
        capabilities.begin(), capabilities.end(),
        [id](const PciCapability& capability) { return capability.id == id; });
    if (it == capabilities.end()) {
        return nullptr;
    }
    return &(*it);
}

const ExtendedCapability* ParsedConfig::findExtendedCapability(
    std::uint16_t id) const noexcept
{
    const auto it = std::find_if(
        extendedCapabilities.begin(), extendedCapabilities.end(),
        [id](const ExtendedCapability& capability) {
            return capability.id == id;
        });
    if (it == extendedCapabilities.end()) {
        return nullptr;
    }
    return &(*it);
}

ParsedConfig parseConfig(const ConfigBytes& config,
                         const ParseOptions& options)
{
    ParsedConfig parsed;
    parseStandardHeader(config, parsed);
    parseBars(config, parsed, options);
    parseBridgeWindows(config, parsed);
    parseLegacyCapabilities(config, parsed);
    parseExtendedCapabilities(config, parsed);
    parsePcieCapability(config, parsed);
    parseAcs(config, parsed);
    parseAri(config, parsed);
    parseAts(config, parsed);
    parseSriov(config, parsed);
    return parsed;
}

DeviceNode::DeviceNode(Bdf address, const ConfigBytes& bytes,
                       DeviceRole nodeRole)
    : bdf(address), role(nodeRole), config(bytes)
{
}

Topology::Topology(std::vector<DeviceNode> devices)
    : devices_(std::move(devices))
{
}

void Topology::addDevice(DeviceNode device)
{
    devices_.push_back(std::move(device));
}

const DeviceNode* Topology::find(const Bdf& bdf) const noexcept
{
    const auto it = std::find_if(
        devices_.begin(), devices_.end(),
        [&bdf](const DeviceNode& device) { return device.bdf == bdf; });
    if (it == devices_.end()) {
        return nullptr;
    }
    return &(*it);
}

const char* toString(Severity severity) noexcept
{
    switch (severity) {
    case Severity::Info:
        return "info";
    case Severity::Warning:
        return "warning";
    case Severity::Error:
        return "error";
    }
    return "error";
}

const char* toString(FindingCode code) noexcept
{
    switch (code) {
    case FindingCode::LegacyCapabilityPointerMisaligned:
        return "legacy-capability-pointer-misaligned";
    case FindingCode::LegacyCapabilityPointerOutOfBounds:
        return "legacy-capability-pointer-out-of-bounds";
    case FindingCode::LegacyCapabilityLoop:
        return "legacy-capability-loop";
    case FindingCode::TruncatedLegacyCapability:
        return "truncated-legacy-capability";
    case FindingCode::ExtendedCapabilityPointerMisaligned:
        return "extended-capability-pointer-misaligned";
    case FindingCode::ExtendedCapabilityPointerOutOfBounds:
        return "extended-capability-pointer-out-of-bounds";
    case FindingCode::ExtendedCapabilityLoop:
        return "extended-capability-loop";
    case FindingCode::TruncatedExtendedCapability:
        return "truncated-extended-capability";
    case FindingCode::ReservedBarType:
        return "reserved-bar-type";
    case FindingCode::MisalignedBar:
        return "misaligned-bar";
    case FindingCode::DuplicateBdf:
        return "duplicate-bdf";
    case FindingCode::MissingUpstreamDevice:
        return "missing-upstream-device";
    case FindingCode::TopologyCycle:
        return "topology-cycle";
    case FindingCode::InvalidRootPath:
        return "invalid-root-path";
    case FindingCode::BusWindowMismatch:
        return "bus-window-mismatch";
    case FindingCode::RoleMismatch:
        return "role-mismatch";
    case FindingCode::AcsMissing:
        return "acs-missing";
    case FindingCode::AcsBitUnsupported:
        return "acs-bit-unsupported";
    case FindingCode::AcsBitDisabled:
        return "acs-bit-disabled";
    case FindingCode::AtsTranslationBlockingMissing:
        return "ats-translation-blocking-missing";
    case FindingCode::AtsDirectTranslatedP2pEnabled:
        return "ats-direct-translated-p2p-enabled";
    case FindingCode::SriovAriForwardingDisabled:
        return "sriov-ari-forwarding-disabled";
    case FindingCode::SriovAriHierarchyDisabled:
        return "sriov-ari-hierarchy-disabled";
    case FindingCode::CrossTenantSiblingP2p:
        return "cross-tenant-sibling-p2p";
    case FindingCode::MultifunctionTenantConflict:
        return "multifunction-tenant-conflict";
    case FindingCode::CrossTenantBarOverlap:
        return "cross-tenant-bar-overlap";
    case FindingCode::AtsAdjacentTenantBarExposure:
        return "ats-adjacent-tenant-bar-exposure";
    }
    return "unknown";
}

std::optional<std::uint32_t> VerificationReport::groupOf(
    const Bdf& device) const noexcept
{
    const auto it = std::find_if(
        devices.begin(), devices.end(),
        [&device](const DeviceAssessment& assessment) {
            return assessment.device == device;
        });
    if (it == devices.end()) {
        return std::nullopt;
    }
    return it->iommuGroup;
}

std::vector<const Finding*> VerificationReport::errors() const
{
    std::vector<const Finding*> result;
    for (const Finding& finding : findings) {
        if (finding.severity == Severity::Error) {
            result.push_back(&finding);
        }
    }
    return result;
}

std::string VerificationReport::summary() const
{
    std::size_t errorCount = 0U;
    std::size_t warningCount = 0U;
    for (const Finding& finding : findings) {
        if (finding.severity == Severity::Error) {
            ++errorCount;
        } else if (finding.severity == Severity::Warning) {
            ++warningCount;
        }
    }

    std::ostringstream stream;
    stream << (secure ? "PASS" : "FAIL")
           << ": errors=" << errorCount << ", warnings=" << warningCount
           << ", iommu-groups=" << iommuGroups.size() << "\n";
    for (const IommuGroup& group : iommuGroups) {
        stream << "  group " << group.id << " (" << group.reason << "):";
        for (const Bdf& device : group.devices) {
            stream << " " << toString(device);
        }
        stream << "\n";
    }
    for (const Finding& finding : findings) {
        if (finding.severity != Severity::Error) {
            continue;
        }
        stream << "  [" << toString(finding.code) << "] "
               << toString(finding.device);
        if (finding.component.has_value()) {
            stream << " via " << toString(*finding.component);
        }
        if (!finding.path.empty()) {
            stream << " path=";
            for (std::size_t index = 0U; index < finding.path.size();
                 ++index) {
                if (index != 0U) {
                    stream << "->";
                }
                stream << toString(finding.path[index]);
            }
        }
        stream << ": " << finding.message << "\n";
    }
    return stream.str();
}

VerificationReport Verifier::verify(const VerificationOptions& options) const
{
    VerificationReport report;
    std::vector<NodeInfo> nodes;
    std::map<Bdf, std::size_t> byBdf;
    nodes.reserve(topology_.devices().size());

    for (const DeviceNode& device : topology_.devices()) {
        NodeInfo info;
        info.node = &device;
        ParseOptions parseOptions;
        parseOptions.barSizes = device.barSizeHints;
        info.parsed = parseConfig(device.config, parseOptions);
        info.role = inferRole(device, info.parsed);

        const auto duplicate = byBdf.find(device.bdf);
        if (duplicate != byBdf.end()) {
            addFinding(report, Severity::Error, FindingCode::DuplicateBdf,
                       device.bdf, std::nullopt, 0U, {device.bdf},
                       "duplicate BDF in topology; device will not be trusted");
            nodes.push_back(std::move(info));
            continue;
        }

        for (const ParseIssue& issue : info.parsed.issues) {
            addFinding(report, severityForParseIssue(issue.code),
                       findingForParseIssue(issue.code), device.bdf,
                       std::nullopt, issue.offset, {device.bdf},
                       issue.message);
        }

        byBdf.emplace(device.bdf, nodes.size());
        nodes.push_back(std::move(info));
    }

    for (NodeInfo& info : nodes) {
        const PathProbe probe = probePath(info.node->bdf, byBdf, nodes);
        info.path = probe.devices;
        info.pathCycle = probe.cycle;
        info.pathMissing = probe.missing;
        info.pathInvalidRoot = probe.invalidRoot;
        if (info.pathCycle) {
            addFinding(report, Severity::Error, FindingCode::TopologyCycle,
                       info.node->bdf, std::nullopt, 0U, info.path,
                       "upstream relation contains a cycle");
            continue;
        }
        if (info.pathMissing) {
            addFinding(report, Severity::Error,
                       FindingCode::MissingUpstreamDevice, info.node->bdf,
                       std::nullopt, 0U, info.path,
                       "upstream device is absent from topology");
            continue;
        }
        if (info.pathInvalidRoot) {
            addFinding(report, Severity::Error, FindingCode::InvalidRootPath,
                       info.node->bdf, std::nullopt, 0U, info.path,
                       "path terminates at neither a root port nor root complex");
        }

        if (info.node->role != DeviceRole::Auto &&
            info.node->role != DeviceRole::Unknown) {
            const DeviceRole inferred =
                inferRoleFromHeader(info.parsed);
            if (inferred != DeviceRole::Unknown &&
                inferred != info.node->role) {
                addFinding(
                    report, Severity::Warning, FindingCode::RoleMismatch,
                    info.node->bdf, std::nullopt, 0U, info.path,
                    std::string("declared role ") + toString(info.node->role) +
                        " differs from header-inferred role " +
                        toString(inferred));
            }
        }

        if (options.warnOnBusWindowMismatch && info.node->upstream.has_value()) {
            const auto parentIt = byBdf.find(*info.node->upstream);
            if (parentIt != byBdf.end()) {
                const NodeInfo& parent = nodes[parentIt->second];
                if (parent.parsed.header.headerType == 1U &&
                    parent.parsed.header.secondaryBus != 0U &&
                    (info.node->bdf.bus <
                         parent.parsed.header.secondaryBus ||
                     info.node->bdf.bus >
                         parent.parsed.header.subordinateBus)) {
                    addFinding(
                        report, Severity::Warning,
                        FindingCode::BusWindowMismatch, info.node->bdf,
                        parent.node->bdf, 0U, info.path,
                        "device bus is outside the parent bridge's secondary/"
                        "subordinate bus window");
                }
            }
        }
    }

    std::vector<std::size_t> endpoints;
    for (std::size_t index = 0U; index < nodes.size(); ++index) {
        const NodeInfo& info = nodes[index];
        if (info.role == DeviceRole::Endpoint && info.node->passthrough &&
            info.node->dmaCapable &&
            !info.pathCycle && !info.pathMissing) {
            endpoints.push_back(index);
        }
    }

    for (const std::size_t endpointIndex : endpoints) {
        const NodeInfo& endpoint = nodes[endpointIndex];
        for (std::size_t pathIndex = 1U; pathIndex < endpoint.path.size();
             ++pathIndex) {
            const auto it = byBdf.find(endpoint.path[pathIndex]);
            if (it == byBdf.end()) {
                continue;
            }
            const NodeInfo& component = nodes[it->second];
            if (!requiresAcs(component.parsed, component.role)) {
                continue;
            }
            if (!component.parsed.acs.has_value()) {
                addFinding(
                    report, Severity::Error, FindingCode::AcsMissing,
                    endpoint.node->bdf, component.node->bdf, 0U,
                    endpoint.path,
                    "upstream switch/multifunction component has no ACS "
                    "extended capability");
                continue;
            }
            const std::uint16_t unsupported = static_cast<std::uint16_t>(
                kRequiredAcsBits & ~component.parsed.acs->capabilities);
            const std::uint16_t disabled = static_cast<std::uint16_t>(
                kRequiredAcsBits & component.parsed.acs->capabilities &
                ~component.parsed.acs->control);
            if (unsupported != 0U) {
                addFinding(
                    report, Severity::Error, FindingCode::AcsBitUnsupported,
                    endpoint.node->bdf, component.node->bdf,
                    component.parsed.acs->offset, endpoint.path,
                    "ACS does not support required bits " +
                        acsBits(unsupported));
            }
            if (disabled != 0U) {
                addFinding(report, Severity::Error,
                           FindingCode::AcsBitDisabled, endpoint.node->bdf,
                           component.node->bdf,
                           component.parsed.acs->offset, endpoint.path,
                           "ACS control has not forced required bits " +
                               acsBits(disabled));
            }
        }
    }

    for (const std::size_t endpointIndex : endpoints) {
        const NodeInfo& endpoint = nodes[endpointIndex];
        if (!endpoint.parsed.ats.has_value() ||
            !endpoint.parsed.ats->enabled() || endpoint.node->trustedAts) {
            continue;
        }

        for (std::size_t pathIndex = 1U; pathIndex < endpoint.path.size();
             ++pathIndex) {
            const auto it = byBdf.find(endpoint.path[pathIndex]);
            if (it == byBdf.end()) {
                continue;
            }
            const NodeInfo& component = nodes[it->second];
            if (!isPort(component.role)) {
                continue;
            }
            if (options.requireAtsTranslationBlocking) {
                const bool translationBlocking =
                    component.parsed.acs.has_value() &&
                    component.parsed.acs->supportsTranslationBlocking() &&
                    component.parsed.acs->translationBlockingEnabled();
                if (!translationBlocking) {
                    addFinding(
                        report, Severity::Error,
                        FindingCode::AtsTranslationBlockingMissing,
                        endpoint.node->bdf, component.node->bdf,
                        component.parsed.acs.has_value()
                            ? component.parsed.acs->offset
                            : 0U,
                        endpoint.path,
                        "ATS-enabled untrusted endpoint has an upstream port "
                        "without ACS Translation Blocking");
                }
            }
            if (options.rejectDirectTranslatedP2p &&
                component.parsed.acs.has_value() &&
                component.parsed.acs->directTranslatedP2pEnabled()) {
                addFinding(
                    report, Severity::Error,
                    FindingCode::AtsDirectTranslatedP2pEnabled,
                    endpoint.node->bdf, component.node->bdf,
                    component.parsed.acs->offset, endpoint.path,
                    "upstream ACS Direct Translated P2P is enabled for an "
                    "untrusted ATS endpoint");
            }
        }
    }

    for (const std::size_t endpointIndex : endpoints) {
        const NodeInfo& endpoint = nodes[endpointIndex];
        if (!endpoint.parsed.sriov.has_value() ||
            !endpoint.parsed.sriov->vfEnabled() ||
            endpoint.parsed.sriov->numVfs == 0U ||
            !options.requireAriForSriov) {
            continue;
        }

        const bool ari =
            endpointAriEnabled(endpoint, nodes, byBdf);
        if (!ari) {
            addFinding(
                report, Severity::Error,
                FindingCode::SriovAriForwardingDisabled, endpoint.node->bdf,
                endpoint.path.size() > 1U
                    ? std::optional<Bdf>(endpoint.path[1U])
                    : std::nullopt,
                0U, endpoint.path,
                "SR-IOV VFs are enabled but no upstream port enables ARI "
                "forwarding");
        }
        if (!endpoint.parsed.sriov->ariCapableHierarchyEnabled()) {
            addFinding(
                report, Severity::Error,
                FindingCode::SriovAriHierarchyDisabled, endpoint.node->bdf,
                std::nullopt, endpoint.parsed.sriov->offset, endpoint.path,
                "SR-IOV ARI Capable Hierarchy is not enabled in the PF");
        }
    }

    for (const std::size_t endpointIndex : endpoints) {
        const NodeInfo& pf = nodes[endpointIndex];
        if (!pf.parsed.sriov.has_value() || !pf.parsed.sriov->vfEnabled()) {
            continue;
        }
        const std::uint16_t vfCount =
            std::min(pf.parsed.sriov->numVfs, pf.parsed.sriov->totalVfs);
        for (std::uint16_t vfIndex = 0U; vfIndex < vfCount; ++vfIndex) {
            const std::uint16_t rid = static_cast<std::uint16_t>(
                deriveVfRoutingId(pf.parsed, pf.node->bdf.routingId(), vfIndex) &
                0x0000FFFFU);
            const Bdf vfBdf = Bdf::fromRoutingId(rid);
            const auto it = byBdf.find(vfBdf);
            if (it == byBdf.end()) {
                continue;
            }
            NodeInfo& candidate = nodes[it->second];
            if (candidate.role != DeviceRole::Endpoint) {
                continue;
            }
            candidate.sriovVf = true;
        }
    }

    for (const std::size_t endpointIndex : endpoints) {
        const NodeInfo& endpoint = nodes[endpointIndex];
        if (!endpoint.node->physicalFunction.has_value()) {
            continue;
        }
        nodes[endpointIndex].sriovVf = true;
        const auto pfIt = byBdf.find(*endpoint.node->physicalFunction);
        if (pfIt == byBdf.end()) {
            addFinding(
                report, Severity::Error, FindingCode::MissingUpstreamDevice,
                endpoint.node->bdf, *endpoint.node->physicalFunction, 0U,
                endpoint.path, "VF references a PF absent from topology");
            continue;
        }
        const NodeInfo& pf = nodes[pfIt->second];
        if (!pf.parsed.sriov.has_value() || !pf.parsed.sriov->vfEnabled()) {
            addFinding(
                report, Severity::Error, FindingCode::SriovAriForwardingDisabled,
                endpoint.node->bdf, pf.node->bdf,
                pf.parsed.sriov.has_value() ? pf.parsed.sriov->offset : 0U,
                endpoint.path,
                "VF is assigned while its PF has no enabled SR-IOV capability");
        }
        if (!endpointAriEnabled(endpoint, nodes, byBdf)) {
            addFinding(
                report, Severity::Error,
                FindingCode::SriovAriForwardingDisabled, endpoint.node->bdf,
                pf.node->bdf, 0U, endpoint.path,
                "VF path has no ARI forwarding enable");
        }
    }

    UnionFind groups(endpoints.size());
    for (std::size_t localIndex = 0U; localIndex < endpoints.size();
         ++localIndex) {
        const NodeInfo& endpoint = nodes[endpoints[localIndex]];
        for (std::size_t pathIndex = 1U; pathIndex < endpoint.path.size();
             ++pathIndex) {
            const auto it = byBdf.find(endpoint.path[pathIndex]);
            if (it == byBdf.end()) {
                continue;
            }
            const NodeInfo& component = nodes[it->second];
            if (!requiresAcs(component.parsed, component.role) ||
                hasFullAcs(component.parsed)) {
                continue;
            }

            Bdf anchor = component.node->bdf;
            if (component.node->upstream.has_value()) {
                anchor = *component.node->upstream;
            }
            for (std::size_t peerIndex = 0U; peerIndex < endpoints.size();
                 ++peerIndex) {
                if (pathContains(nodes[endpoints[peerIndex]].path, anchor)) {
                    groups.unite(localIndex, peerIndex);
                }
            }
        }
    }

    for (std::size_t lhs = 0U; lhs < endpoints.size(); ++lhs) {
        const NodeInfo& left = nodes[endpoints[lhs]];
        for (std::size_t rhs = lhs + 1U; rhs < endpoints.size(); ++rhs) {
            const NodeInfo& right = nodes[endpoints[rhs]];
            if (left.node->bdf.bus != right.node->bdf.bus ||
                left.node->bdf.device != right.node->bdf.device) {
                continue;
            }
            const bool leftAri = endpointAriEnabled(left, nodes, byBdf);
            const bool rightAri = endpointAriEnabled(right, nodes, byBdf);
            if (!leftAri || !rightAri) {
                groups.unite(lhs, rhs);
            }
        }
    }

    std::map<std::size_t, std::vector<std::size_t>> groupMembers;
    for (std::size_t localIndex = 0U; localIndex < endpoints.size();
         ++localIndex) {
        groupMembers[groups.find(localIndex)].push_back(localIndex);
    }

    struct GroupBuild {
        std::vector<std::size_t> members;
        Bdf minBdf{};
        std::optional<Bdf> anchor;
        bool hasTenantConflict = false;
        std::string reason;
    };
    std::vector<GroupBuild> groupBuilds;
    groupBuilds.reserve(groupMembers.size());

    for (auto& entry : groupMembers) {
        GroupBuild build;
        build.members = entry.second;
        std::sort(build.members.begin(), build.members.end(),
                  [&endpoints, &nodes](std::size_t lhs, std::size_t rhs) {
                      return nodes[endpoints[lhs]].node->bdf <
                             nodes[endpoints[rhs]].node->bdf;
                  });
        build.minBdf = nodes[endpoints[build.members.front()]].node->bdf;
        if (build.members.size() == 1U) {
            build.reason = "fully ACS-isolated single endpoint";
        } else {
            build.reason = "shared non-ACS-isolated upstream domain";
            const std::vector<Bdf>& firstPath =
                nodes[endpoints[build.members.front()]].path;
            for (std::size_t pathIndex = 1U; pathIndex < firstPath.size();
                 ++pathIndex) {
                bool common = true;
                for (const std::size_t member : build.members) {
                    if (!pathContains(nodes[endpoints[member]].path,
                                      firstPath[pathIndex])) {
                        common = false;
                        break;
                    }
                }
                if (common) {
                    build.anchor = firstPath[pathIndex];
                    break;
                }
            }
        }

        std::optional<std::uint32_t> tenant;
        for (const std::size_t member : build.members) {
            const DeviceNode& node = *nodes[endpoints[member]].node;
            if (!node.tenant.has_value()) {
                continue;
            }
            if (!tenant.has_value()) {
                tenant = node.tenant;
            } else if (*tenant != *node.tenant) {
                build.hasTenantConflict = true;
            }
        }
        groupBuilds.push_back(std::move(build));
    }

    std::sort(groupBuilds.begin(), groupBuilds.end(),
              [](const GroupBuild& lhs, const GroupBuild& rhs) {
                  return lhs.minBdf < rhs.minBdf;
              });

    std::map<std::size_t, std::uint32_t> localGroupId;
    std::uint32_t nextGroupId = 1U;
    for (const GroupBuild& build : groupBuilds) {
        IommuGroup group;
        group.id = nextGroupId;
        group.reason = build.reason;
        if (build.anchor.has_value()) {
            group.anchor.push_back(*build.anchor);
        }
        for (const std::size_t member : build.members) {
            group.devices.push_back(nodes[endpoints[member]].node->bdf);
            localGroupId[member] = nextGroupId;
        }
        report.iommuGroups.push_back(std::move(group));
        ++nextGroupId;
    }

    for (std::size_t localIndex = 0U; localIndex < endpoints.size();
         ++localIndex) {
        const NodeInfo& endpoint = nodes[endpoints[localIndex]];
        DeviceAssessment assessment;
        assessment.device = endpoint.node->bdf;
        assessment.role = endpoint.role;
        assessment.iommuGroup = localGroupId[localIndex];
        assessment.atsEnabled =
            endpoint.parsed.ats.has_value() &&
            endpoint.parsed.ats->enabled();
        assessment.sriovEnabled =
            (endpoint.parsed.sriov.has_value() &&
             endpoint.parsed.sriov->vfEnabled()) ||
            endpoint.sriovVf;
        assessment.upstreamPath = endpoint.path;
        const auto groupIt = std::find_if(
            report.iommuGroups.begin(), report.iommuGroups.end(),
            [&assessment](const IommuGroup& group) {
                return group.id == assessment.iommuGroup;
            });
        assessment.isolated =
            groupIt != report.iommuGroups.end() &&
            groupIt->devices.size() == 1U;
        report.devices.push_back(std::move(assessment));
    }

    for (const GroupBuild& build : groupBuilds) {
        if (!build.hasTenantConflict || build.members.size() < 2U) {
            continue;
        }
        const NodeInfo& first = nodes[endpoints[build.members.front()]];
        std::string peers;
        for (std::size_t index = 1U; index < build.members.size(); ++index) {
            if (!peers.empty()) {
                peers += ",";
            }
            peers += toString(nodes[endpoints[build.members[index]]].node->bdf);
        }
        addFinding(
            report, Severity::Error, FindingCode::CrossTenantSiblingP2p,
            first.node->bdf, build.anchor, 0U, first.path,
            "different tenants share one minimum IOMMU group with peers " +
                peers);
    }

    for (std::size_t lhs = 0U; lhs < endpoints.size(); ++lhs) {
        const NodeInfo& left = nodes[endpoints[lhs]];
        for (std::size_t rhs = lhs + 1U; rhs < endpoints.size(); ++rhs) {
            const NodeInfo& right = nodes[endpoints[rhs]];
            if (!hasTenantDifference(left, right)) {
                continue;
            }
            if (left.node->bdf.bus != right.node->bdf.bus ||
                left.node->bdf.device != right.node->bdf.device) {
                continue;
            }
            const bool ari = endpointAriEnabled(left, nodes, byBdf) &&
                             endpointAriEnabled(right, nodes, byBdf);
            if (ari) {
                continue;
            }
            addFinding(
                report, Severity::Error,
                FindingCode::MultifunctionTenantConflict, left.node->bdf,
                right.node->bdf, 0U, left.path,
                "multifunction siblings assigned to different tenants without "
                "an ARI-isolated path");
        }
    }

    for (std::size_t lhs = 0U; lhs < endpoints.size(); ++lhs) {
        const NodeInfo& left = nodes[endpoints[lhs]];
        for (std::size_t rhs = lhs + 1U; rhs < endpoints.size(); ++rhs) {
            const NodeInfo& right = nodes[endpoints[rhs]];
            if (!hasTenantDifference(left, right)) {
                continue;
            }
            Bdf shared = left.node->bdf;
            bool hasShared = false;
            for (std::size_t pathIndex = 1U; pathIndex < left.path.size();
                 ++pathIndex) {
                if (pathContains(right.path, left.path[pathIndex])) {
                    shared = left.path[pathIndex];
                    hasShared = true;
                    break;
                }
            }
            if (!hasShared) {
                continue;
            }
            bool hasAcsGap = false;
            for (const std::size_t endpointIndex : {lhs, rhs}) {
                const NodeInfo& endpoint = nodes[endpoints[endpointIndex]];
                for (std::size_t pathIndex = 1U;
                     pathIndex < endpoint.path.size(); ++pathIndex) {
                    const auto it = byBdf.find(endpoint.path[pathIndex]);
                    if (it == byBdf.end()) {
                        continue;
                    }
                    const NodeInfo& component = nodes[it->second];
                    if (requiresAcs(component.parsed, component.role) &&
                        !hasFullAcs(component.parsed)) {
                        hasAcsGap = true;
                        break;
                    }
                }
                if (hasAcsGap) {
                    break;
                }
            }
            if (!hasAcsGap) {
                continue;
            }
            addFinding(
                report, Severity::Error, FindingCode::CrossTenantSiblingP2p,
                left.node->bdf, shared, 0U, left.path,
                "cross-tenant P2P path to " + toString(right.node->bdf) +
                    " shares an ACS-deficient domain");
        }
    }

    if (options.checkBarWindows) {
        for (std::size_t lhs = 0U; lhs < endpoints.size(); ++lhs) {
            const NodeInfo& left = nodes[endpoints[lhs]];
            for (std::size_t rhs = lhs + 1U; rhs < endpoints.size(); ++rhs) {
                const NodeInfo& right = nodes[endpoints[rhs]];
                if (!hasTenantDifference(left, right)) {
                    continue;
                }
                bool sharesDomain = false;
                for (std::size_t pathIndex = 1U; pathIndex < left.path.size();
                     ++pathIndex) {
                    if (pathContains(right.path, left.path[pathIndex])) {
                        sharesDomain = true;
                        break;
                    }
                }
                if (!sharesDomain) {
                    continue;
                }

                bool overlap = false;
                for (const BarWindow& leftBar : left.parsed.bars) {
                    if (leftBar.kind != BarKind::Memory32 &&
                        leftBar.kind != BarKind::Memory64) {
                        continue;
                    }
                    for (const BarWindow& rightBar : right.parsed.bars) {
                        if (rightBar.kind != BarKind::Memory32 &&
                            rightBar.kind != BarKind::Memory64) {
                            continue;
                        }
                        if (rangesOverlap(leftBar, rightBar)) {
                            overlap = true;
                            break;
                        }
                    }
                    if (overlap) {
                        break;
                    }
                }
                if (!overlap) {
                    continue;
                }
                addFinding(
                    report, Severity::Error,
                    FindingCode::CrossTenantBarOverlap, left.node->bdf,
                    right.node->bdf, 0U, left.path,
                    "BAR window overlaps tenant-owned BAR of " +
                        toString(right.node->bdf));

                const bool leftAts = left.parsed.ats.has_value() &&
                                     left.parsed.ats->enabled() &&
                                     !left.node->trustedAts;
                const bool rightAts = right.parsed.ats.has_value() &&
                                      right.parsed.ats->enabled() &&
                                      !right.node->trustedAts;
                const auto atsPathUnsafe = [&byBdf, &nodes](
                                               const NodeInfo& endpoint) {
                    if (!endpoint.parsed.ats.has_value() ||
                        !endpoint.parsed.ats->enabled() ||
                        endpoint.node->trustedAts) {
                        return false;
                    }
                    for (std::size_t pathIndex = 1U;
                         pathIndex < endpoint.path.size(); ++pathIndex) {
                        const auto it = byBdf.find(endpoint.path[pathIndex]);
                        if (it == byBdf.end()) {
                            continue;
                        }
                        const NodeInfo& component = nodes[it->second];
                        if (!isPort(component.role) ||
                            !component.parsed.acs.has_value()) {
                            continue;
                        }
                        if (!component.parsed.acs
                                 ->translationBlockingEnabled() ||
                            component.parsed.acs
                                ->directTranslatedP2pEnabled()) {
                            return true;
                        }
                    }
                    return false;
                };
                if (leftAts && atsPathUnsafe(left)) {
                    addFinding(
                        report, Severity::Error,
                        FindingCode::AtsAdjacentTenantBarExposure,
                        left.node->bdf, right.node->bdf, 0U, left.path,
                        "untrusted ATS traffic can reach another tenant's BAR "
                        "window");
                } else if (rightAts && atsPathUnsafe(right)) {
                    addFinding(
                        report, Severity::Error,
                        FindingCode::AtsAdjacentTenantBarExposure,
                        right.node->bdf, left.node->bdf, 0U, right.path,
                        "untrusted ATS traffic can reach another tenant's BAR "
                        "window");
                }
            }
        }
    }

    std::set<Bdf> devicesWithErrors;
    for (const Finding& finding : report.findings) {
        if (finding.severity == Severity::Error) {
            devicesWithErrors.insert(finding.device);
        }
    }
    for (DeviceAssessment& assessment : report.devices) {
        if (devicesWithErrors.find(assessment.device) !=
            devicesWithErrors.end()) {
            assessment.isolated = false;
        }
    }

    return report;
}

VerificationReport verifyTopology(const Topology& topology,
                                  const VerificationOptions& options)
{
    return Verifier(topology).verify(options);
}

} // namespace pci_acs
