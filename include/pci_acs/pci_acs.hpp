#ifndef PCI_ACS_PCI_ACS_HPP
#define PCI_ACS_PCI_ACS_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace pci_acs {

inline constexpr std::size_t kConfigSpaceSize = 4096U;
inline constexpr std::uint8_t kLegacyCapabilityStart = 0x40U;
inline constexpr std::uint16_t kExtendedCapabilityStart = 0x0100U;

using ConfigBytes = std::array<std::uint8_t, kConfigSpaceSize>;

struct Bdf {
    std::uint8_t bus = 0U;
    std::uint8_t device = 0U;
    std::uint8_t function = 0U;

    [[nodiscard]] std::uint16_t routingId() const noexcept
    {
        return static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(bus) << 8U) |
            (static_cast<std::uint16_t>(device & 0x1FU) << 3U) |
            static_cast<std::uint16_t>(function & 0x07U));
    }

    [[nodiscard]] static Bdf fromRoutingId(std::uint16_t rid) noexcept
    {
        Bdf result;
        result.bus = static_cast<std::uint8_t>((rid >> 8U) & 0xFFU);
        result.device = static_cast<std::uint8_t>((rid >> 3U) & 0x1FU);
        result.function = static_cast<std::uint8_t>(rid & 0x07U);
        return result;
    }
};

[[nodiscard]] inline bool operator==(const Bdf& lhs, const Bdf& rhs) noexcept
{
    return lhs.bus == rhs.bus && lhs.device == rhs.device &&
           lhs.function == rhs.function;
}

[[nodiscard]] inline bool operator!=(const Bdf& lhs, const Bdf& rhs) noexcept
{
    return !(lhs == rhs);
}

[[nodiscard]] inline bool operator<(const Bdf& lhs, const Bdf& rhs) noexcept
{
    if (lhs.bus != rhs.bus) {
        return lhs.bus < rhs.bus;
    }
    if (lhs.device != rhs.device) {
        return lhs.device < rhs.device;
    }
    return lhs.function < rhs.function;
}

[[nodiscard]] std::string toString(const Bdf& bdf);

enum class DeviceRole {
    Auto,
    RootComplex,
    RootPort,
    UpstreamPort,
    DownstreamPort,
    Bridge,
    Endpoint,
    Unknown
};

[[nodiscard]] const char* toString(DeviceRole role) noexcept;

enum class BarKind {
    Unimplemented,
    Io,
    Memory32,
    Memory64,
    Memory64Upper
};

[[nodiscard]] const char* toString(BarKind kind) noexcept;

struct BarSizeHint {
    std::uint8_t index = 0U;
    std::uint64_t size = 0U;
};

struct BarWindow {
    std::uint8_t index = 0U;
    BarKind kind = BarKind::Unimplemented;
    bool prefetchable = false;
    bool size_known = false;
    std::uint64_t base = 0U;
    std::uint64_t size = 0U;

    [[nodiscard]] std::uint64_t lastAddress() const noexcept
    {
        if (!size_known || size == 0U) {
            return base;
        }
        return base + size - 1U;
    }
};

struct BridgeWindow {
    bool io = false;
    bool prefetchable = false;
    bool valid = false;
    std::uint64_t base = 0U;
    std::uint64_t limit = 0U;
};

struct ConfigHeader {
    std::uint16_t vendorId = 0U;
    std::uint16_t deviceId = 0U;
    std::uint16_t command = 0U;
    std::uint16_t status = 0U;
    std::uint8_t revisionId = 0U;
    std::uint8_t programmingInterface = 0U;
    std::uint8_t subclass = 0U;
    std::uint8_t baseClass = 0U;
    std::uint8_t headerType = 0U;
    bool multifunction = false;
    std::uint8_t primaryBus = 0U;
    std::uint8_t secondaryBus = 0U;
    std::uint8_t subordinateBus = 0U;
    std::uint32_t classCode = 0U;
};

struct PciCapability {
    std::uint8_t id = 0U;
    std::uint16_t offset = 0U;
    std::uint8_t next = 0U;
};

struct ExtendedCapability {
    std::uint16_t id = 0U;
    std::uint16_t offset = 0U;
    std::uint8_t version = 0U;
    std::uint16_t next = 0U;
};

struct PciExpressCapability {
    std::uint16_t offset = 0U;
    std::uint8_t version = 0U;
    std::uint8_t type = 0U;
    bool slotImplemented = false;
    std::uint16_t deviceCapabilities = 0U;
    std::uint16_t deviceControl = 0U;
    std::uint16_t deviceCapabilities2 = 0U;
    std::uint16_t deviceControl2 = 0U;

    [[nodiscard]] bool ariForwardingSupported() const noexcept
    {
        return (deviceCapabilities2 & 0x0020U) != 0U;
    }

    [[nodiscard]] bool ariForwardingEnabled() const noexcept
    {
        return (deviceControl2 & 0x0020U) != 0U;
    }
};

struct AcsCapability {
    std::uint16_t offset = 0U;
    std::uint16_t capabilities = 0U;
    std::uint16_t control = 0U;

    [[nodiscard]] bool supportsSourceValidation() const noexcept
    {
        return (capabilities & 0x0001U) != 0U;
    }

    [[nodiscard]] bool supportsTranslationBlocking() const noexcept
    {
        return (capabilities & 0x0002U) != 0U;
    }

    [[nodiscard]] bool supportsP2pRequestRedirect() const noexcept
    {
        return (capabilities & 0x0004U) != 0U;
    }

    [[nodiscard]] bool supportsP2pCompletionRedirect() const noexcept
    {
        return (capabilities & 0x0008U) != 0U;
    }

    [[nodiscard]] bool supportsUpstreamForwarding() const noexcept
    {
        return (capabilities & 0x0010U) != 0U;
    }

    [[nodiscard]] bool sourceValidationEnabled() const noexcept
    {
        return (control & 0x0001U) != 0U;
    }

    [[nodiscard]] bool translationBlockingEnabled() const noexcept
    {
        return (control & 0x0002U) != 0U;
    }

    [[nodiscard]] bool p2pRequestRedirectEnabled() const noexcept
    {
        return (control & 0x0004U) != 0U;
    }

    [[nodiscard]] bool p2pCompletionRedirectEnabled() const noexcept
    {
        return (control & 0x0008U) != 0U;
    }

    [[nodiscard]] bool upstreamForwardingEnabled() const noexcept
    {
        return (control & 0x0010U) != 0U;
    }

    [[nodiscard]] bool directTranslatedP2pSupported() const noexcept
    {
        return (capabilities & 0x0040U) != 0U;
    }

    [[nodiscard]] bool directTranslatedP2pEnabled() const noexcept
    {
        return (control & 0x0040U) != 0U;
    }
};

struct AriCapability {
    std::uint16_t offset = 0U;
    std::uint16_t capabilities = 0U;
    std::uint16_t control = 0U;

    [[nodiscard]] bool mfvcFunctionGroupsSupported() const noexcept
    {
        return (capabilities & 0x0001U) != 0U;
    }

    [[nodiscard]] bool acsFunctionGroupsSupported() const noexcept
    {
        return (capabilities & 0x0002U) != 0U;
    }

    [[nodiscard]] bool mfvcFunctionGroupsEnabled() const noexcept
    {
        return (control & 0x0001U) != 0U;
    }

    [[nodiscard]] bool acsFunctionGroupsEnabled() const noexcept
    {
        return (control & 0x0002U) != 0U;
    }
};

struct AtsCapability {
    std::uint16_t offset = 0U;
    std::uint16_t capabilities = 0U;
    std::uint16_t control = 0U;

    [[nodiscard]] bool enabled() const noexcept
    {
        return (control & 0x8000U) != 0U;
    }

    [[nodiscard]] std::uint8_t invalidateQueueDepth() const noexcept
    {
        return static_cast<std::uint8_t>(capabilities & 0x001FU);
    }

    [[nodiscard]] bool pageRequestSupported() const noexcept
    {
        return (capabilities & 0x0020U) != 0U;
    }

    [[nodiscard]] std::uint8_t smallestTranslationUnit() const noexcept
    {
        return static_cast<std::uint8_t>((control >> 8U) & 0x001FU);
    }
};

struct SriovCapability {
    std::uint16_t offset = 0U;
    std::uint16_t capabilities = 0U;
    std::uint16_t control = 0U;
    std::uint16_t status = 0U;
    std::uint16_t initialVfs = 0U;
    std::uint16_t totalVfs = 0U;
    std::uint16_t numVfs = 0U;
    std::uint16_t functionDependencyLink = 0U;
    std::uint16_t firstVfOffset = 0U;
    std::uint16_t vfStride = 0U;
    std::uint16_t vfDeviceId = 0U;
    std::uint32_t supportedPageSize = 0U;
    std::uint32_t systemPageSize = 0U;
    std::array<std::uint32_t, 6U> vfBar{};

    [[nodiscard]] bool vfEnabled() const noexcept
    {
        return (control & 0x0001U) != 0U;
    }

    [[nodiscard]] bool ariCapableHierarchyEnabled() const noexcept
    {
        return (control & 0x0010U) != 0U;
    }

    [[nodiscard]] bool ariCapableHierarchyPreserved() const noexcept
    {
        return (capabilities & 0x0002U) != 0U;
    }
};

enum class ParseIssueCode {
    LegacyCapabilityPointerMisaligned,
    LegacyCapabilityPointerOutOfBounds,
    LegacyCapabilityLoop,
    LegacyCapabilityTableTooLong,
    TruncatedLegacyCapability,
    ExtendedCapabilityPointerMisaligned,
    ExtendedCapabilityPointerOutOfBounds,
    ExtendedCapabilityLoop,
    ExtendedCapabilityTableTooLong,
    TruncatedExtendedCapability,
    ReservedBarType,
    MisalignedBar
};

[[nodiscard]] const char* toString(ParseIssueCode code) noexcept;

struct ParseIssue {
    ParseIssueCode code = ParseIssueCode::LegacyCapabilityPointerOutOfBounds;
    std::uint16_t offset = 0U;
    std::string message;
};

struct ParsedConfig {
    ConfigHeader header;
    std::vector<PciCapability> capabilities;
    std::vector<ExtendedCapability> extendedCapabilities;
    std::vector<BarWindow> bars;
    std::vector<BridgeWindow> bridgeWindows;
    std::optional<PciExpressCapability> pcie;
    std::optional<AcsCapability> acs;
    std::optional<AriCapability> ari;
    std::optional<AtsCapability> ats;
    std::optional<SriovCapability> sriov;
    std::vector<ParseIssue> issues;

    [[nodiscard]] bool ok() const noexcept
    {
        return issues.empty();
    }

    [[nodiscard]] const PciCapability* findPciCapability(
        std::uint8_t id) const noexcept;
    [[nodiscard]] const ExtendedCapability* findExtendedCapability(
        std::uint16_t id) const noexcept;
};

struct ParseOptions {
    std::vector<BarSizeHint> barSizes;
};

[[nodiscard]] ParsedConfig parseConfig(
    const ConfigBytes& config, const ParseOptions& options = ParseOptions{});

struct DeviceNode {
    Bdf bdf{};
    DeviceRole role = DeviceRole::Auto;
    ConfigBytes config{};
    std::optional<Bdf> upstream;
    std::optional<std::uint32_t> tenant;
    std::optional<Bdf> physicalFunction;
    bool passthrough = true;
    bool dmaCapable = true;
    bool trustedAts = false;
    std::vector<BarSizeHint> barSizeHints;

    DeviceNode() = default;
    DeviceNode(Bdf address, const ConfigBytes& bytes,
               DeviceRole nodeRole = DeviceRole::Auto);
};

class Topology {
public:
    Topology() = default;
    explicit Topology(std::vector<DeviceNode> devices);

    void addDevice(DeviceNode device);
    [[nodiscard]] const std::vector<DeviceNode>& devices() const noexcept
    {
        return devices_;
    }
    [[nodiscard]] const DeviceNode* find(const Bdf& bdf) const noexcept;

private:
    std::vector<DeviceNode> devices_;
};

enum class Severity {
    Info,
    Warning,
    Error
};

[[nodiscard]] const char* toString(Severity severity) noexcept;

enum class FindingCode {
    LegacyCapabilityPointerMisaligned,
    LegacyCapabilityPointerOutOfBounds,
    LegacyCapabilityLoop,
    TruncatedLegacyCapability,
    ExtendedCapabilityPointerMisaligned,
    ExtendedCapabilityPointerOutOfBounds,
    ExtendedCapabilityLoop,
    TruncatedExtendedCapability,
    ReservedBarType,
    MisalignedBar,
    DuplicateBdf,
    MissingUpstreamDevice,
    TopologyCycle,
    InvalidRootPath,
    BusWindowMismatch,
    RoleMismatch,
    AcsMissing,
    AcsBitUnsupported,
    AcsBitDisabled,
    AtsTranslationBlockingMissing,
    AtsDirectTranslatedP2pEnabled,
    SriovAriForwardingDisabled,
    SriovAriHierarchyDisabled,
    CrossTenantSiblingP2p,
    MultifunctionTenantConflict,
    CrossTenantBarOverlap,
    AtsAdjacentTenantBarExposure
};

[[nodiscard]] const char* toString(FindingCode code) noexcept;

struct Finding {
    Severity severity = Severity::Error;
    FindingCode code = FindingCode::AcsMissing;
    Bdf device{};
    std::optional<Bdf> component;
    std::uint16_t configOffset = 0U;
    std::vector<Bdf> path;
    std::string message;
};

struct IommuGroup {
    std::uint32_t id = 0U;
    std::vector<Bdf> devices;
    std::vector<Bdf> anchor;
    std::string reason;
};

struct DeviceAssessment {
    Bdf device{};
    DeviceRole role = DeviceRole::Unknown;
    std::uint32_t iommuGroup = 0U;
    bool isolated = false;
    bool atsEnabled = false;
    bool sriovEnabled = false;
    std::vector<Bdf> upstreamPath;
};

struct VerificationReport {
    bool secure = true;
    std::vector<Finding> findings;
    std::vector<IommuGroup> iommuGroups;
    std::vector<DeviceAssessment> devices;

    [[nodiscard]] bool ok() const noexcept
    {
        return secure;
    }

    [[nodiscard]] std::optional<std::uint32_t> groupOf(
        const Bdf& device) const noexcept;
    [[nodiscard]] std::vector<const Finding*> errors() const;
    [[nodiscard]] std::string summary() const;
};

struct VerificationOptions {
    bool requireAriForSriov = true;
    bool requireAtsTranslationBlocking = true;
    bool rejectDirectTranslatedP2p = true;
    bool checkBarWindows = true;
    bool warnOnBusWindowMismatch = true;
};

class Verifier {
public:
    explicit Verifier(const Topology& topology) noexcept
        : topology_(topology)
    {
    }

    [[nodiscard]] VerificationReport verify(
        const VerificationOptions& options = VerificationOptions{}) const;

private:
    const Topology& topology_;
};

[[nodiscard]] VerificationReport verifyTopology(
    const Topology& topology,
    const VerificationOptions& options = VerificationOptions{});

} // namespace pci_acs

#endif
