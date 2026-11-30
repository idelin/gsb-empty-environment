#include "pci_acs/pci_acs.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace {

using pci_acs::AcsCapability;
using pci_acs::BarKind;
using pci_acs::Bdf;
using pci_acs::ConfigBytes;
using pci_acs::DeviceNode;
using pci_acs::DeviceRole;
using pci_acs::Finding;
using pci_acs::FindingCode;
using pci_acs::ParseIssueCode;
using pci_acs::ParsedConfig;
using pci_acs::Severity;
using pci_acs::Topology;
using pci_acs::VerificationReport;

int g_failures = 0;

void check(bool condition, const char* expression, const char* file, int line)
{
    if (condition) {
        return;
    }
    std::cerr << file << ":" << line << ": CHECK failed: " << expression
              << "\n";
    ++g_failures;
}

#define CHECK(expression) check((expression), #expression, __FILE__, __LINE__)

Bdf bdf(std::uint8_t bus, std::uint8_t device, std::uint8_t function)
{
    Bdf result;
    result.bus = bus;
    result.device = device;
    result.function = function;
    return result;
}

void write8(ConfigBytes& config, std::size_t offset, std::uint8_t value)
{
    config[offset] = value;
}

void write16(ConfigBytes& config, std::size_t offset, std::uint16_t value)
{
    config[offset] = static_cast<std::uint8_t>(value & 0x00FFU);
    config[offset + 1U] = static_cast<std::uint8_t>((value >> 8U) & 0x00FFU);
}

void write32(ConfigBytes& config, std::size_t offset, std::uint32_t value)
{
    config[offset] = static_cast<std::uint8_t>(value & 0x000000FFU);
    config[offset + 1U] =
        static_cast<std::uint8_t>((value >> 8U) & 0x000000FFU);
    config[offset + 2U] =
        static_cast<std::uint8_t>((value >> 16U) & 0x000000FFU);
    config[offset + 3U] =
        static_cast<std::uint8_t>((value >> 24U) & 0x000000FFU);
}

void setHeader(ConfigBytes& config, std::uint16_t vendor, std::uint16_t device,
               std::uint8_t baseClass, std::uint8_t subclass,
               std::uint8_t headerType, bool multifunction)
{
    write16(config, 0x00U, vendor);
    write16(config, 0x02U, device);
    write8(config, 0x0AU, subclass);
    write8(config, 0x0BU, baseClass);
    const std::uint8_t type = static_cast<std::uint8_t>(
        headerType | (multifunction ? 0x80U : 0x00U));
    write8(config, 0x0EU, type);
}

void addLegacyCapability(ConfigBytes& config, std::uint8_t offset,
                         std::uint8_t id, std::uint8_t next)
{
    write8(config, offset, id);
    write8(config, static_cast<std::size_t>(offset) + 1U, next);
}

void addPcieCapability(ConfigBytes& config, std::uint8_t offset,
                       std::uint8_t next, std::uint8_t type,
                       bool ariForwarding)
{
    write8(config, 0x34U, offset);
    addLegacyCapability(config, offset, 0x10U, next);
    const std::uint16_t flags = static_cast<std::uint16_t>(
        1U | (static_cast<unsigned>(type) << 4U));
    write16(config, static_cast<std::size_t>(offset) + 2U, flags);
    const std::uint16_t ari = ariForwarding ? 0x0020U : 0U;
    write16(config, static_cast<std::size_t>(offset) + 0x24U, ari);
    write16(config, static_cast<std::size_t>(offset) + 0x28U, ari);
}

void addExtendedHeader(ConfigBytes& config, std::uint16_t offset,
                       std::uint16_t id, std::uint16_t next)
{
    const std::uint32_t value =
        static_cast<std::uint32_t>(id) |
        (static_cast<std::uint32_t>(1U) << 16U) |
        (static_cast<std::uint32_t>(next) << 20U);
    write32(config, offset, value);
}

void addAcs(ConfigBytes& config, std::uint16_t offset, std::uint16_t next,
            std::uint16_t capabilities, std::uint16_t control)
{
    addExtendedHeader(config, offset, 0x000DU, next);
    write16(config, static_cast<std::size_t>(offset) + 4U, capabilities);
    write16(config, static_cast<std::size_t>(offset) + 6U, control);
}

void addAri(ConfigBytes& config, std::uint16_t offset, std::uint16_t next,
            std::uint16_t capabilities, std::uint16_t control)
{
    addExtendedHeader(config, offset, 0x000EU, next);
    write16(config, static_cast<std::size_t>(offset) + 4U, capabilities);
    write16(config, static_cast<std::size_t>(offset) + 6U, control);
}

void addAts(ConfigBytes& config, std::uint16_t offset, std::uint16_t next,
            bool enabled)
{
    addExtendedHeader(config, offset, 0x000FU, next);
    write16(config, static_cast<std::size_t>(offset) + 4U, 0x001FU);
    write16(config, static_cast<std::size_t>(offset) + 6U,
            enabled ? 0x8000U : 0U);
}

void addSriov(ConfigBytes& config, std::uint16_t offset, std::uint16_t next,
              std::uint16_t numVfs, std::uint16_t firstVfOffset,
              std::uint16_t vfStride, bool ariHierarchy)
{
    addExtendedHeader(config, offset, 0x0010U, next);
    write16(config, static_cast<std::size_t>(offset) + 0x04U, 0x0002U);
    const std::uint16_t control = static_cast<std::uint16_t>(
        0x0001U | (ariHierarchy ? 0x0010U : 0x0000U));
    write16(config, static_cast<std::size_t>(offset) + 0x08U, control);
    write16(config, static_cast<std::size_t>(offset) + 0x0CU, numVfs);
    write16(config, static_cast<std::size_t>(offset) + 0x0EU, numVfs);
    write16(config, static_cast<std::size_t>(offset) + 0x10U, numVfs);
    write16(config, static_cast<std::size_t>(offset) + 0x14U, firstVfOffset);
    write16(config, static_cast<std::size_t>(offset) + 0x16U, vfStride);
    write16(config, static_cast<std::size_t>(offset) + 0x1AU, 0x2222U);
}

ConfigBytes makeBridgeConfig(std::uint8_t primary, std::uint8_t secondary,
                             std::uint8_t subordinate, std::uint8_t pcieType,
                             std::uint16_t acsCapabilities,
                             std::uint16_t acsControl, bool ariForwarding,
                             bool addAcsCapability = true,
                             bool addAriCapability = false)
{
    ConfigBytes config{};
    setHeader(config, 0x8086U, 0x1234U, 0x06U, 0x04U, 1U, false);
    write8(config, 0x18U, primary);
    write8(config, 0x19U, secondary);
    write8(config, 0x1AU, subordinate);
    write16(config, 0x20U, 0x0000U);
    write16(config, 0x22U, 0x0000U);
    addPcieCapability(config, 0x40U, 0x00U, pcieType, ariForwarding);
    if (addAcsCapability) {
        const std::uint16_t next = addAriCapability ? 0x0200U : 0U;
        addAcs(config, 0x0100U, next, acsCapabilities, acsControl);
    }
    if (addAriCapability) {
        addAri(config, 0x0200U, 0U, 0x0003U, 0x0003U);
    }
    return config;
}

ConfigBytes makeEndpointConfig(std::uint16_t deviceId, std::uint32_t barBase,
                               bool atsEnabled, bool sriovEnabled,
                               bool ariHierarchy, bool multifunction)
{
    ConfigBytes config{};
    setHeader(config, 0x8086U, deviceId, 0x02U, 0x00U, 0U, multifunction);
    if (barBase != 0U) {
        write32(config, 0x10U, barBase & 0xFFFFFFF0U);
    }
    addPcieCapability(config, 0x40U, 0x00U, 0x00U, false);

    std::uint16_t offset = 0x0100U;
    if (atsEnabled) {
        const std::uint16_t next =
            sriovEnabled ? 0x0200U
                         : (ariHierarchy ? 0x0300U : static_cast<std::uint16_t>(0U));
        addAts(config, offset, next, true);
        if (sriovEnabled) {
            offset = 0x0200U;
        } else if (ariHierarchy) {
            offset = 0x0300U;
        } else {
            offset = 0U;
        }
    }
    if (sriovEnabled && offset != 0U) {
        const std::uint16_t next = ariHierarchy ? 0x0300U : 0U;
        addSriov(config, offset, next, 1U, 1U, 1U, ariHierarchy);
        offset = ariHierarchy ? 0x0300U : 0U;
    }
    if (ariHierarchy && offset != 0U) {
        addAri(config, offset, 0U, 0x0003U, 0x0003U);
    }
    return config;
}

DeviceNode endpointNode(const Bdf& address, const ConfigBytes& config,
                        const Bdf& parent, std::uint32_t tenant)
{
    DeviceNode node(address, config, DeviceRole::Auto);
    node.upstream = parent;
    node.tenant = tenant;
    return node;
}

void addBarHint(DeviceNode& node, std::uint8_t index, std::uint64_t size)
{
    pci_acs::BarSizeHint hint;
    hint.index = index;
    hint.size = size;
    node.barSizeHints.push_back(hint);
}

bool hasFinding(const VerificationReport& report, FindingCode code)
{
    return std::any_of(report.findings.begin(), report.findings.end(),
                       [code](const Finding& finding) {
                           return finding.code == code;
                       });
}

bool hasError(const VerificationReport& report)
{
    return std::any_of(report.findings.begin(), report.findings.end(),
                       [](const Finding& finding) {
                           return finding.severity == Severity::Error;
                       });
}

bool hasParseIssue(const ParsedConfig& parsed, ParseIssueCode code)
{
    return std::any_of(parsed.issues.begin(), parsed.issues.end(),
                       [code](const pci_acs::ParseIssue& issue) {
                           return issue.code == code;
                       });
}

struct BasicSwitch {
    Topology topology;
    Bdf rootPort = bdf(0U, 1U, 0U);
    Bdf upstream = bdf(1U, 0U, 0U);
    Bdf downstreamA = bdf(2U, 0U, 0U);
    Bdf downstreamB = bdf(2U, 1U, 0U);
    Bdf endpointA = bdf(3U, 0U, 0U);
    Bdf endpointB = bdf(4U, 0U, 0U);
};

BasicSwitch makeBasicSwitch(std::uint16_t upstreamCapabilities = 0x001FU,
                            std::uint16_t upstreamControl = 0x001FU,
                            std::uint16_t downstreamAControl = 0x001FU,
                            std::uint16_t downstreamBControl = 0x001FU,
                            bool endpointAUsesAts = false,
                            bool endpointBUsesAts = false,
                            std::uint32_t endpointABar = 0U,
                            std::uint32_t endpointBBar = 0U,
                            bool downstreamADirectTranslatedP2p = false)
{
    BasicSwitch result;
    const ConfigBytes rootPortConfig =
        makeBridgeConfig(0x00U, 0x01U, 0x07U, 0x04U, 0x001FU, 0x001FU, false);
    const ConfigBytes upstreamConfig = makeBridgeConfig(
        0x01U, 0x02U, 0x07U, 0x05U, upstreamCapabilities, upstreamControl,
        false);
    const std::uint16_t downstreamACapabilities = static_cast<std::uint16_t>(
        0x001FU | (downstreamADirectTranslatedP2p ? 0x0040U : 0U));
    const std::uint16_t effectiveDownstreamAControl =
        static_cast<std::uint16_t>(
            downstreamAControl |
            (downstreamADirectTranslatedP2p ? 0x0040U : 0U));
    const ConfigBytes downstreamAConfig =
        makeBridgeConfig(0x02U, 0x03U, 0x03U, 0x06U, downstreamACapabilities,
                         effectiveDownstreamAControl, false);
    const ConfigBytes downstreamBConfig = makeBridgeConfig(
        0x02U, 0x04U, 0x04U, 0x06U, 0x001FU, downstreamBControl, false);

    DeviceNode rootPort(result.rootPort, rootPortConfig, DeviceRole::Auto);
    DeviceNode upstream(result.upstream, upstreamConfig, DeviceRole::Auto);
    upstream.upstream = result.rootPort;
    DeviceNode downstreamA(result.downstreamA, downstreamAConfig,
                           DeviceRole::Auto);
    downstreamA.upstream = result.upstream;
    DeviceNode downstreamB(result.downstreamB, downstreamBConfig,
                           DeviceRole::Auto);
    downstreamB.upstream = result.upstream;

    const ConfigBytes endpointAConfig =
        makeEndpointConfig(0x2000U, endpointABar, endpointAUsesAts, false,
                           false, false);
    const ConfigBytes endpointBConfig =
        makeEndpointConfig(0x2001U, endpointBBar, endpointBUsesAts, false,
                           false, false);
    DeviceNode endpointA =
        endpointNode(result.endpointA, endpointAConfig, result.downstreamA, 1U);
    DeviceNode endpointB =
        endpointNode(result.endpointB, endpointBConfig, result.downstreamB, 2U);
    if (endpointABar != 0U) {
        addBarHint(endpointA, 0U, 0x1000U);
    }
    if (endpointBBar != 0U) {
        addBarHint(endpointB, 0U, 0x1000U);
    }

    result.topology.addDevice(rootPort);
    result.topology.addDevice(upstream);
    result.topology.addDevice(downstreamA);
    result.topology.addDevice(downstreamB);
    result.topology.addDevice(endpointA);
    result.topology.addDevice(endpointB);
    return result;
}

void testHeaderBarsAndCapabilities()
{
    ConfigBytes config{};
    setHeader(config, 0x8086U, 0xABCDU, 0x06U, 0x04U, 1U, true);
    write8(config, 0x18U, 0x00U);
    write8(config, 0x19U, 0x10U);
    write8(config, 0x1AU, 0x2FU);
    write32(config, 0x10U, 0x23400004U);
    write32(config, 0x14U, 0x00000001U);
    write16(config, 0x20U, 0xFFF0U);
    write16(config, 0x22U, 0xFFF0U);
    addPcieCapability(config, 0x40U, 0x80U, 0x04U, true);
    addLegacyCapability(config, 0x80U, 0x11U, 0x00U);
    addAcs(config, 0x0100U, 0x0200U, 0x001FU, 0x001FU);
    addAri(config, 0x0200U, 0x0000U, 0x0003U, 0x0003U);

    pci_acs::ParseOptions options;
    options.barSizes.push_back(pci_acs::BarSizeHint{0U, 0x00100000U});
    const ParsedConfig parsed = pci_acs::parseConfig(config, options);

    CHECK(parsed.ok());
    CHECK(parsed.header.vendorId == 0x8086U);
    CHECK(parsed.header.deviceId == 0xABCDU);
    CHECK(parsed.header.classCode == 0x060400U);
    CHECK(parsed.header.multifunction);
    CHECK(parsed.header.primaryBus == 0x00U);
    CHECK(parsed.header.secondaryBus == 0x10U);
    CHECK(parsed.header.subordinateBus == 0x2FU);
    CHECK(parsed.capabilities.size() == 2U);
    CHECK(parsed.extendedCapabilities.size() == 2U);
    CHECK(parsed.pcie.has_value());
    CHECK(parsed.pcie->type == 0x04U);
    CHECK(parsed.pcie->ariForwardingEnabled());
    CHECK(parsed.acs.has_value());
    CHECK(parsed.acs->sourceValidationEnabled());
    CHECK(parsed.acs->translationBlockingEnabled());
    CHECK(parsed.acs->p2pRequestRedirectEnabled());
    CHECK(parsed.acs->p2pCompletionRedirectEnabled());
    CHECK(parsed.acs->upstreamForwardingEnabled());
    CHECK(parsed.ari.has_value());
    CHECK(parsed.ari->acsFunctionGroupsEnabled());
    CHECK(parsed.bars.size() == 1U);
    CHECK(parsed.bars[0].kind == BarKind::Memory64);
    CHECK(parsed.bars[0].base == 0x123400000ULL);
    CHECK(parsed.bars[0].size_known);
    CHECK(parsed.bars[0].size == 0x00100000U);
    CHECK(parsed.bars[0].lastAddress() == 0x1234FFFFFULL);
    CHECK(!parsed.bridgeWindows.empty());

    ConfigBytes endpoint{};
    setHeader(endpoint, 0x8086U, 0x1000U, 0x02U, 0x00U, 0U, false);
    write32(endpoint, 0x10U, 0x0000C001U);
    write32(endpoint, 0x14U, 0x80000008U);
    write32(endpoint, 0x18U, 0x20000004U);
    write32(endpoint, 0x1CU, 0x00000001U);
    addPcieCapability(endpoint, 0x40U, 0x00U, 0x00U, false);

    pci_acs::ParseOptions endpointOptions;
    endpointOptions.barSizes.push_back(pci_acs::BarSizeHint{0U, 0x0100U});
    endpointOptions.barSizes.push_back(pci_acs::BarSizeHint{1U, 0x00100000U});
    endpointOptions.barSizes.push_back(pci_acs::BarSizeHint{2U, 0x00200000U});
    const ParsedConfig endpointParsed =
        pci_acs::parseConfig(endpoint, endpointOptions);
    CHECK(endpointParsed.ok());
    CHECK(endpointParsed.bars.size() == 5U);
    CHECK(endpointParsed.bars[0].kind == BarKind::Io);
    CHECK(endpointParsed.bars[0].base == 0x0000C000U);
    CHECK(endpointParsed.bars[1].kind == BarKind::Memory32);
    CHECK(endpointParsed.bars[1].prefetchable);
    CHECK(endpointParsed.bars[2].kind == BarKind::Memory64);
    CHECK(endpointParsed.bars[2].base == 0x120000000ULL);

    const ParsedConfig empty = pci_acs::parseConfig(ConfigBytes{});
    CHECK(empty.capabilities.empty());
    CHECK(empty.extendedCapabilities.empty());
}

void testCapabilityPointerDefenses()
{
    {
        ConfigBytes config{};
        setHeader(config, 0x8086U, 0x0001U, 0x06U, 0x00U, 0U, false);
        write8(config, 0x34U, 0x42U);
        const ParsedConfig parsed = pci_acs::parseConfig(config);
        CHECK(!parsed.ok());
        CHECK(hasParseIssue(
            parsed, ParseIssueCode::LegacyCapabilityPointerMisaligned));
    }
    {
        ConfigBytes config{};
        setHeader(config, 0x8086U, 0x0001U, 0x06U, 0x00U, 0U, false);
        write8(config, 0x34U, 0x40U);
        addLegacyCapability(config, 0x40U, 0x11U, 0x48U);
        addLegacyCapability(config, 0x48U, 0x11U, 0x40U);
        const ParsedConfig parsed = pci_acs::parseConfig(config);
        CHECK(hasParseIssue(parsed, ParseIssueCode::LegacyCapabilityLoop));
    }
    {
        ConfigBytes config{};
        setHeader(config, 0x8086U, 0x0001U, 0x06U, 0x00U, 0U, false);
        write8(config, 0x34U, 0x40U);
        addLegacyCapability(config, 0x40U, 0x11U, 0x3CU);
        const ParsedConfig parsed = pci_acs::parseConfig(config);
        CHECK(hasParseIssue(
            parsed, ParseIssueCode::LegacyCapabilityPointerOutOfBounds));
    }
    {
        ConfigBytes config{};
        setHeader(config, 0x8086U, 0x0001U, 0x06U, 0x00U, 0U, false);
        write8(config, 0x34U, 0xFCU);
        addLegacyCapability(config, 0xFCU, 0x10U, 0x00U);
        const ParsedConfig parsed = pci_acs::parseConfig(config);
        CHECK(hasParseIssue(
            parsed, ParseIssueCode::TruncatedLegacyCapability));
    }
    {
        ConfigBytes config{};
        setHeader(config, 0x8086U, 0x0001U, 0x06U, 0x00U, 0U, false);
        addAcs(config, 0x0100U, 0x0100U, 0x001FU, 0x001FU);
        const ParsedConfig parsed = pci_acs::parseConfig(config);
        CHECK(hasParseIssue(parsed, ParseIssueCode::ExtendedCapabilityLoop));
    }
    {
        ConfigBytes config{};
        setHeader(config, 0x8086U, 0x0001U, 0x06U, 0x00U, 0U, false);
        addExtendedHeader(config, 0x0100U, 0x000DU, 0x0102U);
        const ParsedConfig parsed = pci_acs::parseConfig(config);
        CHECK(hasParseIssue(
            parsed, ParseIssueCode::ExtendedCapabilityPointerMisaligned));
    }
    {
        ConfigBytes config{};
        setHeader(config, 0x8086U, 0x0001U, 0x06U, 0x00U, 0U, false);
        addExtendedHeader(config, 0x0100U, 0x000DU, 0x00FCU);
        const ParsedConfig parsed = pci_acs::parseConfig(config);
        CHECK(hasParseIssue(
            parsed, ParseIssueCode::ExtendedCapabilityPointerOutOfBounds));
    }
    {
        ConfigBytes config{};
        setHeader(config, 0x8086U, 0x0001U, 0x06U, 0x00U, 0U, false);
        addExtendedHeader(config, 0x0100U, 0x0001U, 0x0FFCU);
        addExtendedHeader(config, 0x0FFCU, 0x000DU, 0x0000U);
        const ParsedConfig parsed = pci_acs::parseConfig(config);
        CHECK(hasParseIssue(
            parsed, ParseIssueCode::TruncatedExtendedCapability));
    }
}

void testValidMultilevelSwitch()
{
    BasicSwitch fixture = makeBasicSwitch();
    const VerificationReport report =
        pci_acs::verifyTopology(fixture.topology);

    CHECK(report.ok());
    CHECK(!hasError(report));
    CHECK(report.iommuGroups.size() == 2U);
    const std::optional<std::uint32_t> groupA =
        report.groupOf(fixture.endpointA);
    const std::optional<std::uint32_t> groupB =
        report.groupOf(fixture.endpointB);
    CHECK(groupA.has_value());
    CHECK(groupB.has_value());
    CHECK(groupA != groupB);
    CHECK(report.devices.size() == 2U);
    CHECK(report.devices[0].isolated);
    CHECK(report.devices[1].isolated);
    CHECK(report.summary().find("PASS") != std::string::npos);
}

void testEveryRequiredAcsBitIsMandatory()
{
    for (std::uint16_t bit = 0U; bit < 5U; ++bit) {
        const std::uint16_t missing =
            static_cast<std::uint16_t>(1U << static_cast<unsigned>(bit));
        const std::uint16_t control = static_cast<std::uint16_t>(
            0x001FU & ~static_cast<unsigned>(missing));
        BasicSwitch fixture = makeBasicSwitch(0x001FU, control);
        const VerificationReport report =
            pci_acs::verifyTopology(fixture.topology);
        CHECK(!report.ok());
        CHECK(hasFinding(report, FindingCode::AcsBitDisabled));
        CHECK(hasFinding(report, FindingCode::CrossTenantSiblingP2p));
        CHECK(report.iommuGroups.size() == 1U);
        CHECK(report.groupOf(fixture.endpointA) ==
              report.groupOf(fixture.endpointB));
    }
}

void testUnsupportedAcsBitIsRejected()
{
    for (std::uint16_t bit = 0U; bit < 5U; ++bit) {
        const std::uint16_t missing =
            static_cast<std::uint16_t>(1U << static_cast<unsigned>(bit));
        const std::uint16_t capabilities = static_cast<std::uint16_t>(
            0x001FU & ~static_cast<unsigned>(missing));
        BasicSwitch fixture =
            makeBasicSwitch(capabilities, 0x001FU);
        const VerificationReport report =
            pci_acs::verifyTopology(fixture.topology);
        CHECK(!report.ok());
        CHECK(hasFinding(report, FindingCode::AcsBitUnsupported));
        CHECK(report.iommuGroups.size() == 1U);
    }
}

void testMissingAcsCapability()
{
    BasicSwitch fixture;
    ConfigBytes rootPortConfig =
        makeBridgeConfig(0x00U, 0x01U, 0x07U, 0x04U, 0x001FU, 0x001FU, false);
    ConfigBytes upstreamConfig =
        makeBridgeConfig(0x01U, 0x02U, 0x07U, 0x05U, 0x001FU, 0x001FU, false,
                         false);
    ConfigBytes downstreamAConfig =
        makeBridgeConfig(0x02U, 0x03U, 0x03U, 0x06U, 0x001FU, 0x001FU, false);
    ConfigBytes downstreamBConfig =
        makeBridgeConfig(0x02U, 0x04U, 0x04U, 0x06U, 0x001FU, 0x001FU, false);

    DeviceNode rootPort(fixture.rootPort, rootPortConfig, DeviceRole::Auto);
    DeviceNode upstream(fixture.upstream, upstreamConfig, DeviceRole::Auto);
    upstream.upstream = fixture.rootPort;
    DeviceNode downstreamA(fixture.downstreamA, downstreamAConfig,
                           DeviceRole::Auto);
    downstreamA.upstream = fixture.upstream;
    DeviceNode downstreamB(fixture.downstreamB, downstreamBConfig,
                           DeviceRole::Auto);
    downstreamB.upstream = fixture.upstream;
    DeviceNode endpointA = endpointNode(
        fixture.endpointA,
        makeEndpointConfig(0x3000U, 0U, false, false, false, false),
        fixture.downstreamA, 1U);
    DeviceNode endpointB = endpointNode(
        fixture.endpointB,
        makeEndpointConfig(0x3001U, 0U, false, false, false, false),
        fixture.downstreamB, 2U);
    fixture.topology.addDevice(rootPort);
    fixture.topology.addDevice(upstream);
    fixture.topology.addDevice(downstreamA);
    fixture.topology.addDevice(downstreamB);
    fixture.topology.addDevice(endpointA);
    fixture.topology.addDevice(endpointB);

    const VerificationReport report =
        pci_acs::verifyTopology(fixture.topology);
    CHECK(!report.ok());
    CHECK(hasFinding(report, FindingCode::AcsMissing));
    CHECK(report.iommuGroups.size() == 1U);
}

void testAtsTranslationBlocking()
{
    {
        BasicSwitch fixture =
            makeBasicSwitch(0x001FU, 0x001FU, 0x001FU, 0x001FU, true, false);
        const VerificationReport report =
            pci_acs::verifyTopology(fixture.topology);
        CHECK(report.ok());
        CHECK(!hasError(report));
    }
    {
        BasicSwitch fixture =
            makeBasicSwitch(0x001FU, 0x001FU, 0x001DU, 0x001FU, true, false);
        const VerificationReport report =
            pci_acs::verifyTopology(fixture.topology);
        CHECK(!report.ok());
        CHECK(hasFinding(report, FindingCode::AtsTranslationBlockingMissing));
    }
    {
        BasicSwitch fixture =
            makeBasicSwitch(0x001FU, 0x001FU, 0x001FU, 0x001FU, true, false,
                            0U, 0U, true);
        const VerificationReport report =
            pci_acs::verifyTopology(fixture.topology);
        CHECK(!report.ok());
        CHECK(hasFinding(report,
                         FindingCode::AtsDirectTranslatedP2pEnabled));
    }
}

void testAtsAdjacentTenantBar()
{
    BasicSwitch fixture =
        makeBasicSwitch(0x001FU, 0x001FU, 0x001DU, 0x001FU, true, false,
                        0x90000000U, 0x90000000U);
    const VerificationReport report =
        pci_acs::verifyTopology(fixture.topology);
    CHECK(!report.ok());
    CHECK(hasFinding(report, FindingCode::CrossTenantBarOverlap));
    CHECK(hasFinding(report,
                     FindingCode::AtsAdjacentTenantBarExposure));
}

void testSriovRequiresAri()
{
    BasicSwitch fixture;
    const ConfigBytes rootPortConfig =
        makeBridgeConfig(0x00U, 0x01U, 0x07U, 0x04U, 0x001FU, 0x001FU, false);
    const ConfigBytes upstreamConfig =
        makeBridgeConfig(0x01U, 0x02U, 0x07U, 0x05U, 0x001FU, 0x001FU, false);
    const ConfigBytes downstreamAConfig =
        makeBridgeConfig(0x02U, 0x03U, 0x03U, 0x06U, 0x001FU, 0x001FU, false);
    DeviceNode rootPort(fixture.rootPort, rootPortConfig, DeviceRole::Auto);
    DeviceNode upstream(fixture.upstream, upstreamConfig, DeviceRole::Auto);
    upstream.upstream = fixture.rootPort;
    DeviceNode downstream(fixture.downstreamA, downstreamAConfig,
                          DeviceRole::Auto);
    downstream.upstream = fixture.upstream;

    const Bdf pfBdf = bdf(3U, 0U, 0U);
    const Bdf vfBdf = bdf(3U, 0U, 1U);
    DeviceNode pf(
        pfBdf,
        makeEndpointConfig(0x4000U, 0U, false, true, false, true),
        DeviceRole::Auto);
    pf.upstream = fixture.downstreamA;
    pf.tenant = 1U;
    DeviceNode vf(
        vfBdf,
        makeEndpointConfig(0x4001U, 0U, false, false, false, true),
        DeviceRole::Auto);
    vf.upstream = fixture.downstreamA;
    vf.tenant = 2U;
    vf.physicalFunction = pfBdf;

    fixture.topology.addDevice(rootPort);
    fixture.topology.addDevice(upstream);
    fixture.topology.addDevice(downstream);
    fixture.topology.addDevice(pf);
    fixture.topology.addDevice(vf);

    const VerificationReport report =
        pci_acs::verifyTopology(fixture.topology);
    CHECK(!report.ok());
    CHECK(hasFinding(report, FindingCode::SriovAriForwardingDisabled));
    CHECK(hasFinding(report, FindingCode::SriovAriHierarchyDisabled));
    CHECK(hasFinding(report, FindingCode::MultifunctionTenantConflict));
    CHECK(report.groupOf(pfBdf) == report.groupOf(vfBdf));
}

void testLegalSriovWithAri()
{
    BasicSwitch fixture;
    const ConfigBytes rootPortConfig =
        makeBridgeConfig(0x00U, 0x01U, 0x07U, 0x04U, 0x001FU, 0x001FU, false);
    const ConfigBytes upstreamConfig =
        makeBridgeConfig(0x01U, 0x02U, 0x07U, 0x05U, 0x001FU, 0x001FU, true);
    const ConfigBytes downstreamAConfig =
        makeBridgeConfig(0x02U, 0x03U, 0x03U, 0x06U, 0x001FU, 0x001FU, true,
                         true, true);
    DeviceNode rootPort(fixture.rootPort, rootPortConfig, DeviceRole::Auto);
    DeviceNode upstream(fixture.upstream, upstreamConfig, DeviceRole::Auto);
    upstream.upstream = fixture.rootPort;
    DeviceNode downstream(fixture.downstreamA, downstreamAConfig,
                          DeviceRole::Auto);
    downstream.upstream = fixture.upstream;

    const Bdf pfBdf = bdf(3U, 0U, 0U);
    const Bdf vfBdf = bdf(3U, 0U, 1U);
    DeviceNode pf(
        pfBdf,
        makeEndpointConfig(0x5000U, 0U, false, true, true, true),
        DeviceRole::Auto);
    pf.upstream = fixture.downstreamA;
    pf.tenant = 1U;
    DeviceNode vf(
        vfBdf,
        makeEndpointConfig(0x5001U, 0U, false, false, false, true),
        DeviceRole::Auto);
    vf.upstream = fixture.downstreamA;
    vf.tenant = 2U;
    vf.physicalFunction = pfBdf;

    fixture.topology.addDevice(rootPort);
    fixture.topology.addDevice(upstream);
    fixture.topology.addDevice(downstream);
    fixture.topology.addDevice(pf);
    fixture.topology.addDevice(vf);

    const VerificationReport report =
        pci_acs::verifyTopology(fixture.topology);
    CHECK(report.ok());
    CHECK(!hasError(report));
    CHECK(!hasFinding(report, FindingCode::SriovAriForwardingDisabled));
    CHECK(!hasFinding(report, FindingCode::MultifunctionTenantConflict));
    CHECK(report.groupOf(pfBdf) != report.groupOf(vfBdf));
}

void testTopologyAndConfigFindingsAreReported()
{
    BasicSwitch fixture = makeBasicSwitch();
    ConfigBytes looped =
        makeEndpointConfig(0x6000U, 0U, false, false, false, false);
    addAcs(looped, 0x0100U, 0x0100U, 0x001FU, 0x001FU);
    const Bdf loopBdf = bdf(3U, 0U, 2U);
    DeviceNode endpoint(loopBdf, looped, DeviceRole::Auto);
    endpoint.upstream = fixture.downstreamA;
    fixture.topology.addDevice(endpoint);

    const VerificationReport report =
        pci_acs::verifyTopology(fixture.topology);
    CHECK(!report.ok());
    CHECK(hasFinding(report, FindingCode::ExtendedCapabilityLoop));
}

void testTopologyCycleIsRejected()
{
    const Bdf first = bdf(7U, 0U, 0U);
    const Bdf second = bdf(8U, 0U, 0U);
    ConfigBytes firstConfig =
        makeEndpointConfig(0x7000U, 0U, false, false, false, false);
    ConfigBytes secondConfig =
        makeEndpointConfig(0x7001U, 0U, false, false, false, false);
    DeviceNode firstNode(first, firstConfig, DeviceRole::Auto);
    firstNode.upstream = second;
    DeviceNode secondNode(second, secondConfig, DeviceRole::Auto);
    secondNode.upstream = first;

    Topology topology;
    topology.addDevice(firstNode);
    topology.addDevice(secondNode);
    const VerificationReport report = pci_acs::verifyTopology(topology);
    CHECK(!report.ok());
    CHECK(hasFinding(report, FindingCode::TopologyCycle));
}

} // namespace

int main()
{
    testHeaderBarsAndCapabilities();
    testCapabilityPointerDefenses();
    testValidMultilevelSwitch();
    testEveryRequiredAcsBitIsMandatory();
    testUnsupportedAcsBitIsRejected();
    testMissingAcsCapability();
    testAtsTranslationBlocking();
    testAtsAdjacentTenantBar();
    testSriovRequiresAri();
    testLegalSriovWithAri();
    testTopologyAndConfigFindingsAreReported();
    testTopologyCycleIsRejected();

    if (g_failures != 0) {
        std::cerr << g_failures << " test assertion(s) failed\n";
        return 1;
    }
    std::cout << "All PCIe ACS / IOMMU tests passed\n";
    return 0;
}
