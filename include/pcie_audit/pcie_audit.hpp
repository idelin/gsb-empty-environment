#ifndef PCIE_AUDIT_PCIE_AUDIT_HPP
#define PCIE_AUDIT_PCIE_AUDIT_HPP

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace pcie_audit {

constexpr std::size_t kConfigSpaceSize = 4096U;
constexpr std::uint16_t kExtendedCapabilityStart = 0x0100U;

struct Bdf {
    std::uint8_t bus = 0;
    std::uint8_t device = 0;
    std::uint8_t function = 0;

    static Bdf from_routing_id(std::uint16_t routing_id) noexcept;
    std::uint16_t routing_id() const noexcept;
    bool valid() const noexcept;
    bool same_device(const Bdf& other) const noexcept;
    std::string to_string() const;
};

bool operator==(const Bdf& lhs, const Bdf& rhs) noexcept;
bool operator!=(const Bdf& lhs, const Bdf& rhs) noexcept;
bool operator<(const Bdf& lhs, const Bdf& rhs) noexcept;

enum class ConfigErrorCode {
    ConfigTooShort,
    LegacyCapabilityPointerOutOfRange,
    LegacyCapabilityLoop,
    LegacyCapabilityTruncated,
    PcieCapabilityTruncated,
    ExtendedCapabilityMisaligned,
    ExtendedCapabilityOutOfRange,
    ExtendedCapabilityLoop,
    ExtendedCapabilityTruncated,
    AcsCapabilityTruncated,
    AtsCapabilityTruncated,
    AriCapabilityTruncated,
    SriovCapabilityTruncated,
    TooManyCapabilities
};

struct ConfigError {
    ConfigErrorCode code = ConfigErrorCode::ConfigTooShort;
    std::uint16_t offset = 0;
    std::string message;
};

struct ExtendedCapability {
    std::uint16_t id = 0;
    std::uint8_t version = 0;
    std::uint16_t offset = 0;
    std::uint16_t next = 0;
};

enum class PortType : std::uint8_t {
    Endpoint = 0,
    LegacyEndpoint = 1,
    RootPort = 4,
    UpstreamPort = 5,
    DownstreamPort = 6,
    PcieToPciBridge = 7,
    PciToPcieBridge = 8,
    Unknown = 0xFF
};

struct PcieCapability {
    bool present = false;
    std::uint16_t offset = 0;
    std::uint16_t capabilities = 0;
    std::uint8_t version = 0;
    std::uint8_t device_port_type = 0;
    bool slot_implemented = false;

    PortType port_type() const noexcept;
};

enum AcsBits : std::uint16_t {
    AcsSourceValidation = 0x0001U,
    AcsTranslationBlocking = 0x0002U,
    AcsP2pRequestRedirect = 0x0004U,
    AcsP2pCompletionRedirect = 0x0008U,
    AcsUpstreamForwarding = 0x0010U,
    AcsP2pEgressControl = 0x0020U,
    AcsDirectTranslatedP2p = 0x0040U
};

constexpr std::uint16_t kRequiredAcsBits = static_cast<std::uint16_t>(
    AcsSourceValidation | AcsTranslationBlocking | AcsP2pRequestRedirect |
    AcsP2pCompletionRedirect | AcsUpstreamForwarding);

struct AcsCapability {
    bool present = false;
    std::uint16_t offset = 0;
    std::uint16_t capability = 0;
    std::uint16_t control = 0;

    bool supported(std::uint16_t bits) const noexcept;
    bool enabled(std::uint16_t bits) const noexcept;
    std::uint16_t missing_bits(std::uint16_t bits) const noexcept;
};

struct AtsCapability {
    bool present = false;
    std::uint16_t offset = 0;
    std::uint16_t capability = 0;
    std::uint16_t control = 0;

    std::uint8_t invalidate_queue_depth() const noexcept;
    bool page_request_supported() const noexcept;
    bool global_invalidate_supported() const noexcept;
    bool relaxed_ordering_supported() const noexcept;
    bool enabled() const noexcept;
};

struct AriCapability {
    bool present = false;
    std::uint16_t offset = 0;
    std::uint16_t capability = 0;
    std::uint16_t control = 0;

    bool mfvc_supported() const noexcept;
    bool acs_supported() const noexcept;
    bool mfvc_enabled() const noexcept;
    bool acs_enabled() const noexcept;
};

struct SriovCapability {
    bool present = false;
    std::uint16_t offset = 0;
    std::uint32_t capabilities = 0;
    std::uint16_t control = 0;
    std::uint16_t status = 0;
    std::uint16_t initial_vfs = 0;
    std::uint16_t total_vfs = 0;
    std::uint16_t num_vfs = 0;
    std::uint8_t function_dependency_link = 0;
    std::uint16_t first_vf_offset = 0;
    std::uint16_t vf_stride = 0;
    std::uint16_t vf_device_id = 0;
    std::uint32_t supported_page_size = 0;
    std::uint32_t system_page_size = 0;

    bool vf_enabled() const noexcept;
    bool ari_capable_hierarchy() const noexcept;
};

class ConfigSpace {
public:
    explicit ConfigSpace(std::vector<std::uint8_t> bytes);

    bool valid() const noexcept;
    const std::optional<ConfigError>& error() const noexcept;
    const std::vector<std::uint8_t>& raw() const noexcept;

    std::uint16_t vendor_id() const noexcept;
    std::uint16_t device_id() const noexcept;
    std::uint16_t command() const noexcept;
    std::uint16_t status() const noexcept;
    std::uint8_t revision_id() const noexcept;
    std::uint32_t class_code() const noexcept;
    std::uint8_t header_type() const noexcept;
    bool multifunction() const noexcept;

    std::uint8_t secondary_bus() const noexcept;
    std::uint8_t subordinate_bus() const noexcept;

    const std::optional<PcieCapability>& pcie() const noexcept;
    const std::optional<AcsCapability>& acs() const noexcept;
    const std::optional<AtsCapability>& ats() const noexcept;
    const std::optional<AriCapability>& ari() const noexcept;
    const std::optional<SriovCapability>& sriov() const noexcept;

    const std::vector<ExtendedCapability>& extended_capabilities() const noexcept;
    const ExtendedCapability* find_extended_capability(std::uint16_t id) const noexcept;

private:
    void parse();
    void parse_standard_header();
    void parse_legacy_capabilities();
    void parse_extended_capabilities();

    void fail(ConfigErrorCode code, std::uint16_t offset, std::string message);
    std::size_t readable_end() const noexcept;

    std::vector<std::uint8_t> bytes_;
    bool valid_ = false;
    std::optional<ConfigError> error_;

    std::uint16_t vendor_id_ = 0;
    std::uint16_t device_id_ = 0;
    std::uint16_t command_ = 0;
    std::uint16_t status_ = 0;
    std::uint8_t revision_id_ = 0;
    std::uint8_t prog_if_ = 0;
    std::uint8_t subclass_ = 0;
    std::uint8_t class_code_ = 0;
    std::uint8_t header_type_ = 0;
    std::uint8_t cap_pointer_ = 0;
    std::uint8_t secondary_bus_ = 0;
    std::uint8_t subordinate_bus_ = 0;

    std::optional<PcieCapability> pcie_;
    std::optional<AcsCapability> acs_;
    std::optional<AtsCapability> ats_;
    std::optional<AriCapability> ari_;
    std::optional<SriovCapability> sriov_;
    std::vector<ExtendedCapability> extended_capabilities_;
};

enum class DeviceRole {
    Auto,
    Endpoint,
    RootPort,
    UpstreamPort,
    DownstreamPort,
    Bridge
};

struct DeviceRecord {
    Bdf bdf;
    ConfigSpace config;
    std::optional<Bdf> parent;
    DeviceRole role_override = DeviceRole::Auto;
};

class Topology {
public:
    bool add_device(Bdf bdf, ConfigSpace config,
                    std::optional<Bdf> parent = std::nullopt,
                    DeviceRole role = DeviceRole::Auto);

    bool contains(Bdf bdf) const noexcept;
    const DeviceRecord* find(Bdf bdf) const noexcept;
    const std::map<Bdf, DeviceRecord>& devices() const noexcept;

    std::optional<std::vector<Bdf>> path_to_root(Bdf bdf) const;
    std::vector<Bdf> functions_on_same_device(Bdf bdf) const;
    bool is_multifunction(Bdf bdf) const noexcept;
    DeviceRole effective_role(Bdf bdf) const noexcept;

private:
    bool has_children(Bdf bdf) const noexcept;

    std::map<Bdf, DeviceRecord> devices_;
};

enum class ViolationCode {
    MalformedConfig,
    DeviceNotFound,
    ParentMissing,
    TopologyCycle,
    AcsNotImplemented,
    AcsControlDisabled,
    AcsDirectTranslatedP2pEnabled,
    MultifunctionAcsIncomplete,
    AtsTranslationBlockingDisabled,
    SriovInitialVfsExceedsTotal,
    SriovNumVfsExceedsTotal,
    SriovVfBdfOverflow,
    SriovVfBdfConflict
};

const char* violation_code_name(ViolationCode code) noexcept;
std::string acs_bits_to_string(std::uint16_t bits);

struct Violation {
    ViolationCode code = ViolationCode::MalformedConfig;
    Bdf subject;
    std::optional<Bdf> related_device;
    std::optional<Bdf> port;
    std::uint16_t missing_acs_bits = 0;
    std::string detail;
};

struct IsolationGroup {
    std::vector<Bdf> devices;
};

struct AuditReport {
    bool isolated = true;
    std::vector<Violation> violations;
    std::vector<IsolationGroup> groups;

    bool passed() const noexcept;
};

class IsolationAuditor {
public:
    explicit IsolationAuditor(const Topology& topology) noexcept;

    AuditReport audit_pair(Bdf first, Bdf second) const;
    AuditReport audit(const std::vector<Bdf>& devices) const;
    AuditReport validate() const;

    std::optional<Violation> audit_translated_request(Bdf device) const;

private:
    struct PairFindings {
        std::vector<Violation> violations;
        bool must_merge = false;
    };

    PairFindings inspect_pair(Bdf first, Bdf second) const;
    std::vector<Violation> inspect_sriov() const;
    std::optional<Violation> inspect_translation_blocking(Bdf device) const;

    const Topology& topology_;
};

}  // namespace pcie_audit

#endif  // PCIE_AUDIT_PCIE_AUDIT_HPP
