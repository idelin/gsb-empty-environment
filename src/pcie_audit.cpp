#include "pcie_audit/pcie_audit.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace pcie_audit {
namespace {

std::uint16_t read_u16(const std::vector<std::uint8_t>& bytes, std::size_t offset) noexcept {
    const auto low = static_cast<std::uint16_t>(bytes[offset]);
    const auto high = static_cast<std::uint16_t>(bytes[offset + 1U]);
    return static_cast<std::uint16_t>(low | static_cast<std::uint16_t>(high << 8U));
}

std::uint32_t read_u32(const std::vector<std::uint8_t>& bytes, std::size_t offset) noexcept {
    const std::uint32_t b0 = static_cast<std::uint32_t>(bytes[offset]);
    const std::uint32_t b1 = static_cast<std::uint32_t>(bytes[offset + 1U]);
    const std::uint32_t b2 = static_cast<std::uint32_t>(bytes[offset + 2U]);
    const std::uint32_t b3 = static_cast<std::uint32_t>(bytes[offset + 3U]);
    return b0 | (b1 << 8U) | (b2 << 16U) | (b3 << 24U);
}

bool same_violation(const Violation& lhs, const Violation& rhs) noexcept {
    return lhs.code == rhs.code && lhs.subject == rhs.subject &&
           lhs.related_device == rhs.related_device && lhs.port == rhs.port;
}

void append_unique(std::vector<Violation>& destination, const Violation& violation) {
    const auto duplicate = std::find_if(
        destination.begin(), destination.end(),
        [&violation](const Violation& existing) { return same_violation(existing, violation); });
    if (duplicate == destination.end()) {
        destination.push_back(violation);
    }
}

void append_all(std::vector<Violation>& destination, const std::vector<Violation>& source) {
    for (const auto& violation : source) {
        append_unique(destination, violation);
    }
}

bool role_requires_complete_acs(DeviceRole role, bool has_acs) noexcept {
    switch (role) {
        case DeviceRole::DownstreamPort:
            return true;
        case DeviceRole::RootPort:
        case DeviceRole::Bridge:
            return has_acs;
        case DeviceRole::Auto:
        case DeviceRole::Endpoint:
        case DeviceRole::UpstreamPort:
            return false;
    }
    return false;
}

}  // namespace

Bdf Bdf::from_routing_id(std::uint16_t routing_id) noexcept {
    Bdf bdf;
    bdf.bus = static_cast<std::uint8_t>(routing_id >> 8U);
    bdf.device = static_cast<std::uint8_t>((routing_id >> 3U) & 0x001FU);
    bdf.function = static_cast<std::uint8_t>(routing_id & 0x0007U);
    return bdf;
}

std::uint16_t Bdf::routing_id() const noexcept {
    const auto bus_bits = static_cast<std::uint16_t>(static_cast<std::uint16_t>(bus) << 8U);
    const auto device_bits = static_cast<std::uint16_t>(static_cast<std::uint16_t>(device) << 3U);
    const auto function_bits = static_cast<std::uint16_t>(function);
    return static_cast<std::uint16_t>(bus_bits | device_bits | function_bits);
}

bool Bdf::valid() const noexcept {
    return device <= 31U && function <= 7U;
}

bool Bdf::same_device(const Bdf& other) const noexcept {
    return bus == other.bus && device == other.device;
}

std::string Bdf::to_string() const {
    return std::to_string(static_cast<unsigned>(bus)) + ":" +
           std::to_string(static_cast<unsigned>(device)) + "." +
           std::to_string(static_cast<unsigned>(function));
}

bool operator==(const Bdf& lhs, const Bdf& rhs) noexcept {
    return lhs.bus == rhs.bus && lhs.device == rhs.device &&
           lhs.function == rhs.function;
}

bool operator!=(const Bdf& lhs, const Bdf& rhs) noexcept {
    return !(lhs == rhs);
}

bool operator<(const Bdf& lhs, const Bdf& rhs) noexcept {
    if (lhs.bus != rhs.bus) {
        return lhs.bus < rhs.bus;
    }
    if (lhs.device != rhs.device) {
        return lhs.device < rhs.device;
    }
    return lhs.function < rhs.function;
}

PortType PcieCapability::port_type() const noexcept {
    switch (device_port_type) {
        case 0:
            return PortType::Endpoint;
        case 1:
            return PortType::LegacyEndpoint;
        case 4:
            return PortType::RootPort;
        case 5:
            return PortType::UpstreamPort;
        case 6:
            return PortType::DownstreamPort;
        case 7:
            return PortType::PcieToPciBridge;
        case 8:
            return PortType::PciToPcieBridge;
        default:
            return PortType::Unknown;
    }
}

bool AcsCapability::supported(std::uint16_t bits) const noexcept {
    return present && (capability & bits) == bits;
}

bool AcsCapability::enabled(std::uint16_t bits) const noexcept {
    return present && (control & bits) == bits;
}

std::uint16_t AcsCapability::missing_bits(std::uint16_t bits) const noexcept {
    if (!present) {
        return bits;
    }
    return static_cast<std::uint16_t>(bits & static_cast<std::uint16_t>(~(capability & control)));
}

std::uint8_t AtsCapability::invalidate_queue_depth() const noexcept {
    return static_cast<std::uint8_t>(capability & 0x001FU);
}

bool AtsCapability::page_request_supported() const noexcept {
    return present && (capability & 0x0020U) != 0U;
}

bool AtsCapability::global_invalidate_supported() const noexcept {
    return present && (capability & 0x0040U) != 0U;
}

bool AtsCapability::relaxed_ordering_supported() const noexcept {
    return present && (capability & 0x0080U) != 0U;
}

bool AtsCapability::enabled() const noexcept {
    return present && (control & 0x0001U) != 0U;
}

bool AriCapability::mfvc_supported() const noexcept {
    return present && (capability & 0x0001U) != 0U;
}

bool AriCapability::acs_supported() const noexcept {
    return present && (capability & 0x0002U) != 0U;
}

bool AriCapability::mfvc_enabled() const noexcept {
    return present && (control & 0x0001U) != 0U;
}

bool AriCapability::acs_enabled() const noexcept {
    return present && (control & 0x0002U) != 0U;
}

bool SriovCapability::vf_enabled() const noexcept {
    return present && (control & 0x0001U) != 0U;
}

bool SriovCapability::ari_capable_hierarchy() const noexcept {
    return present && (control & 0x0004U) != 0U;
}

ConfigSpace::ConfigSpace(std::vector<std::uint8_t> bytes)
    : bytes_(std::move(bytes)) {
    parse();
}

bool ConfigSpace::valid() const noexcept {
    return valid_;
}

const std::optional<ConfigError>& ConfigSpace::error() const noexcept {
    return error_;
}

const std::vector<std::uint8_t>& ConfigSpace::raw() const noexcept {
    return bytes_;
}

std::uint16_t ConfigSpace::vendor_id() const noexcept {
    return vendor_id_;
}

std::uint16_t ConfigSpace::device_id() const noexcept {
    return device_id_;
}

std::uint16_t ConfigSpace::command() const noexcept {
    return command_;
}

std::uint16_t ConfigSpace::status() const noexcept {
    return status_;
}

std::uint8_t ConfigSpace::revision_id() const noexcept {
    return revision_id_;
}

std::uint32_t ConfigSpace::class_code() const noexcept {
    const auto base = static_cast<std::uint32_t>(class_code_);
    const auto sub = static_cast<std::uint32_t>(subclass_);
    const auto interface = static_cast<std::uint32_t>(prog_if_);
    return (base << 16U) | (sub << 8U) | interface;
}

std::uint8_t ConfigSpace::header_type() const noexcept {
    return header_type_;
}

bool ConfigSpace::multifunction() const noexcept {
    return (header_type_ & 0x80U) != 0U;
}

std::uint8_t ConfigSpace::secondary_bus() const noexcept {
    return secondary_bus_;
}

std::uint8_t ConfigSpace::subordinate_bus() const noexcept {
    return subordinate_bus_;
}

const std::optional<PcieCapability>& ConfigSpace::pcie() const noexcept {
    return pcie_;
}

const std::optional<AcsCapability>& ConfigSpace::acs() const noexcept {
    return acs_;
}

const std::optional<AtsCapability>& ConfigSpace::ats() const noexcept {
    return ats_;
}

const std::optional<AriCapability>& ConfigSpace::ari() const noexcept {
    return ari_;
}

const std::optional<SriovCapability>& ConfigSpace::sriov() const noexcept {
    return sriov_;
}

const std::vector<ExtendedCapability>& ConfigSpace::extended_capabilities() const noexcept {
    return extended_capabilities_;
}

const ExtendedCapability* ConfigSpace::find_extended_capability(std::uint16_t id) const noexcept {
    for (const auto& capability : extended_capabilities_) {
        if (capability.id == id) {
            return &capability;
        }
    }
    return nullptr;
}

std::size_t ConfigSpace::readable_end() const noexcept {
    return std::min(bytes_.size(), kConfigSpaceSize);
}

void ConfigSpace::fail(ConfigErrorCode code, std::uint16_t offset, std::string message) {
    valid_ = false;
    if (!error_.has_value()) {
        error_ = ConfigError{code, offset, std::move(message)};
    }
}

void ConfigSpace::parse() {
    if (bytes_.size() < 256U) {
        fail(ConfigErrorCode::ConfigTooShort, 0, "configuration space must be at least 256 bytes");
        return;
    }

    valid_ = true;
    parse_standard_header();
    parse_legacy_capabilities();
    parse_extended_capabilities();
}

void ConfigSpace::parse_standard_header() {
    vendor_id_ = read_u16(bytes_, 0x00U);
    device_id_ = read_u16(bytes_, 0x02U);
    command_ = read_u16(bytes_, 0x04U);
    status_ = read_u16(bytes_, 0x06U);
    revision_id_ = bytes_[0x08U];
    prog_if_ = bytes_[0x09U];
    subclass_ = bytes_[0x0AU];
    class_code_ = bytes_[0x0BU];
    header_type_ = bytes_[0x0EU];
    cap_pointer_ = bytes_[0x34U];

    if ((header_type_ & 0x7FU) == 0x01U) {
        secondary_bus_ = bytes_[0x19U];
        subordinate_bus_ = bytes_[0x1AU];
    }
}

void ConfigSpace::parse_legacy_capabilities() {
    if (cap_pointer_ == 0U) {
        return;
    }

    std::set<std::uint16_t> visited;
    std::uint16_t offset = cap_pointer_;

    for (std::size_t count = 0; count < 64U; ++count) {
        if (offset < 0x40U || offset > 0xFCU) {
            fail(ConfigErrorCode::LegacyCapabilityPointerOutOfRange, offset,
                 "legacy capability pointer is outside the 256-byte config header");
            return;
        }
        if (static_cast<std::size_t>(offset) + 2U > readable_end()) {
            fail(ConfigErrorCode::LegacyCapabilityTruncated, offset,
                 "legacy capability header is truncated");
            return;
        }
        if (!visited.insert(offset).second) {
            fail(ConfigErrorCode::LegacyCapabilityLoop, offset,
                 "legacy capability list contains a loop");
            return;
        }

        const std::uint8_t id = bytes_[offset];
        if (id == 0x10U) {
            if (static_cast<std::size_t>(offset) + 4U > readable_end()) {
                fail(ConfigErrorCode::PcieCapabilityTruncated, offset,
                     "PCIe capability register is truncated");
                return;
            }
            if (!pcie_.has_value()) {
                PcieCapability capability;
                capability.present = true;
                capability.offset = offset;
                capability.capabilities = read_u16(bytes_, static_cast<std::size_t>(offset) + 2U);
                capability.version = static_cast<std::uint8_t>(capability.capabilities & 0x000FU);
                capability.device_port_type =
                    static_cast<std::uint8_t>((capability.capabilities >> 4U) & 0x000FU);
                capability.slot_implemented = (capability.capabilities & 0x0100U) != 0U;
                pcie_ = capability;
            }
        }

        const std::uint8_t raw_next = bytes_[static_cast<std::size_t>(offset) + 1U];
        const std::uint16_t next = static_cast<std::uint16_t>(raw_next & 0xFCU);
        if (next == 0U) {
            return;
        }
        offset = next;
    }

    fail(ConfigErrorCode::TooManyCapabilities, offset,
         "legacy capability list exceeds the safety limit");
}

void ConfigSpace::parse_extended_capabilities() {
    if (readable_end() <= kExtendedCapabilityStart) {
        return;
    }
    if (readable_end() < static_cast<std::size_t>(kExtendedCapabilityStart) + 4U) {
        fail(ConfigErrorCode::ExtendedCapabilityTruncated, kExtendedCapabilityStart,
             "extended capability header is truncated");
        return;
    }

    std::set<std::uint16_t> visited;
    std::uint16_t offset = kExtendedCapabilityStart;

    for (std::size_t count = 0; count < 1024U; ++count) {
        if (offset < kExtendedCapabilityStart || offset > 0xFFCU) {
            fail(ConfigErrorCode::ExtendedCapabilityOutOfRange, offset,
                 "extended capability offset is outside the 4KB config space");
            return;
        }
        if ((offset & 0x0003U) != 0U) {
            fail(ConfigErrorCode::ExtendedCapabilityMisaligned, offset,
                 "extended capability offset is not dword aligned");
            return;
        }
        if (static_cast<std::size_t>(offset) + 4U > readable_end()) {
            fail(ConfigErrorCode::ExtendedCapabilityOutOfRange, offset,
                 "extended capability header is outside the readable config space");
            return;
        }
        if (!visited.insert(offset).second) {
            fail(ConfigErrorCode::ExtendedCapabilityLoop, offset,
                 "extended capability list contains a loop");
            return;
        }

        const std::uint32_t header = read_u32(bytes_, offset);
        const auto id = static_cast<std::uint16_t>(header & 0x0000FFFFU);
        const auto version = static_cast<std::uint8_t>((header >> 16U) & 0x0000000FU);
        const auto next = static_cast<std::uint16_t>((header >> 20U) & 0x00000FFFU);
        const std::size_t structure = static_cast<std::size_t>(offset);

        if (header != 0U) {
            extended_capabilities_.push_back(ExtendedCapability{id, version, offset, next});
        }

        switch (id) {
            case 0x000DU: {
                if (structure + 8U > readable_end()) {
                    fail(ConfigErrorCode::AcsCapabilityTruncated, offset,
                         "ACS capability structure is truncated");
                    return;
                }
                AcsCapability capability;
                capability.present = true;
                capability.offset = offset;
                capability.capability = read_u16(bytes_, structure + 4U);
                capability.control = read_u16(bytes_, structure + 6U);
                if (!acs_.has_value()) {
                    acs_ = capability;
                }
                break;
            }
            case 0x000EU: {
                if (structure + 8U > readable_end()) {
                    fail(ConfigErrorCode::AriCapabilityTruncated, offset,
                         "ARI capability structure is truncated");
                    return;
                }
                AriCapability capability;
                capability.present = true;
                capability.offset = offset;
                capability.capability = read_u16(bytes_, structure + 4U);
                capability.control = read_u16(bytes_, structure + 6U);
                if (!ari_.has_value()) {
                    ari_ = capability;
                }
                break;
            }
            case 0x000FU: {
                if (structure + 8U > readable_end()) {
                    fail(ConfigErrorCode::AtsCapabilityTruncated, offset,
                         "ATS capability structure is truncated");
                    return;
                }
                AtsCapability capability;
                capability.present = true;
                capability.offset = offset;
                capability.capability = read_u16(bytes_, structure + 4U);
                capability.control = read_u16(bytes_, structure + 6U);
                if (!ats_.has_value()) {
                    ats_ = capability;
                }
                break;
            }
            case 0x0010U: {
                if (structure + 0x18U > readable_end()) {
                    fail(ConfigErrorCode::SriovCapabilityTruncated, offset,
                         "SR-IOV capability structure is truncated");
                    return;
                }
                SriovCapability capability;
                capability.present = true;
                capability.offset = offset;
                capability.capabilities = read_u32(bytes_, structure + 4U);
                capability.control = read_u16(bytes_, structure + 8U);
                capability.status = read_u16(bytes_, structure + 0x0AU);
                capability.initial_vfs = read_u16(bytes_, structure + 0x0CU);
                capability.total_vfs = read_u16(bytes_, structure + 0x0EU);
                capability.num_vfs = read_u16(bytes_, structure + 0x10U);
                capability.function_dependency_link = bytes_[structure + 0x12U];
                capability.first_vf_offset = read_u16(bytes_, structure + 0x14U);
                capability.vf_stride = read_u16(bytes_, structure + 0x16U);
                if (structure + 0x1CU <= readable_end()) {
                    capability.vf_device_id = read_u16(bytes_, structure + 0x1AU);
                }
                if (structure + 0x24U <= readable_end()) {
                    capability.supported_page_size = read_u32(bytes_, structure + 0x1CU);
                    capability.system_page_size = read_u32(bytes_, structure + 0x20U);
                }
                if (!sriov_.has_value()) {
                    sriov_ = capability;
                }
                break;
            }
            default:
                break;
        }

        if (next == 0U) {
            return;
        }
        if (next < kExtendedCapabilityStart || next > 0xFFCU) {
            fail(ConfigErrorCode::ExtendedCapabilityOutOfRange, next,
                 "extended capability next pointer is outside the 4KB config space");
            return;
        }
        if ((next & 0x0003U) != 0U) {
            fail(ConfigErrorCode::ExtendedCapabilityMisaligned, next,
                 "extended capability next pointer is not dword aligned");
            return;
        }
        if (static_cast<std::size_t>(next) + 4U > readable_end()) {
            fail(ConfigErrorCode::ExtendedCapabilityTruncated, next,
                 "extended capability next pointer exceeds the readable config space");
            return;
        }
        offset = next;
    }

    fail(ConfigErrorCode::TooManyCapabilities, offset,
         "extended capability list exceeds the safety limit");
}

bool Topology::add_device(Bdf bdf, ConfigSpace config, std::optional<Bdf> parent,
                          DeviceRole role) {
    if (!bdf.valid() || devices_.find(bdf) != devices_.end()) {
        return false;
    }
    DeviceRecord record{bdf, std::move(config), parent, role};
    return devices_.emplace(bdf, std::move(record)).second;
}

bool Topology::contains(Bdf bdf) const noexcept {
    return devices_.find(bdf) != devices_.end();
}

const DeviceRecord* Topology::find(Bdf bdf) const noexcept {
    const auto iterator = devices_.find(bdf);
    return iterator == devices_.end() ? nullptr : &iterator->second;
}

const std::map<Bdf, DeviceRecord>& Topology::devices() const noexcept {
    return devices_;
}

std::optional<std::vector<Bdf>> Topology::path_to_root(Bdf bdf) const {
    std::vector<Bdf> path;
    std::set<Bdf> visited;
    Bdf current = bdf;

    for (std::size_t count = 0; count <= devices_.size(); ++count) {
        const auto* record = find(current);
        if (record == nullptr) {
            return std::nullopt;
        }
        if (!visited.insert(current).second) {
            return std::nullopt;
        }
        path.push_back(current);
        if (!record->parent.has_value()) {
            return path;
        }
        current = *record->parent;
    }
    return std::nullopt;
}

std::vector<Bdf> Topology::functions_on_same_device(Bdf bdf) const {
    std::vector<Bdf> functions;
    for (const auto& entry : devices_) {
        if (entry.first.same_device(bdf)) {
            functions.push_back(entry.first);
        }
    }
    return functions;
}

bool Topology::is_multifunction(Bdf bdf) const noexcept {
    const auto* record = find(bdf);
    if (record == nullptr) {
        return false;
    }
    if (record->config.multifunction()) {
        return true;
    }
    std::size_t count = 0;
    for (const auto& entry : devices_) {
        if (entry.first.same_device(bdf)) {
            ++count;
            if (count > 1U) {
                return true;
            }
        }
    }
    return false;
}

bool Topology::has_children(Bdf bdf) const noexcept {
    for (const auto& entry : devices_) {
        if (entry.second.parent.has_value() && *entry.second.parent == bdf) {
            return true;
        }
    }
    return false;
}

DeviceRole Topology::effective_role(Bdf bdf) const noexcept {
    const auto* record = find(bdf);
    if (record == nullptr) {
        return DeviceRole::Auto;
    }
    if (record->role_override != DeviceRole::Auto) {
        return record->role_override;
    }
    if (record->config.pcie().has_value()) {
        switch (record->config.pcie()->port_type()) {
            case PortType::Endpoint:
            case PortType::LegacyEndpoint:
                return DeviceRole::Endpoint;
            case PortType::RootPort:
                return DeviceRole::RootPort;
            case PortType::UpstreamPort:
                return DeviceRole::UpstreamPort;
            case PortType::DownstreamPort:
                return DeviceRole::DownstreamPort;
            case PortType::PcieToPciBridge:
            case PortType::PciToPcieBridge:
                return DeviceRole::Bridge;
            case PortType::Unknown:
                break;
        }
    }

    if (!record->parent.has_value()) {
        return has_children(bdf) ? DeviceRole::RootPort : DeviceRole::Endpoint;
    }
    return has_children(bdf) ? DeviceRole::DownstreamPort : DeviceRole::Endpoint;
}

const char* violation_code_name(ViolationCode code) noexcept {
    switch (code) {
        case ViolationCode::MalformedConfig:
            return "MALFORMED_CONFIG";
        case ViolationCode::DeviceNotFound:
            return "DEVICE_NOT_FOUND";
        case ViolationCode::ParentMissing:
            return "PARENT_MISSING";
        case ViolationCode::TopologyCycle:
            return "TOPOLOGY_CYCLE";
        case ViolationCode::AcsNotImplemented:
            return "ACS_NOT_IMPLEMENTED";
        case ViolationCode::AcsControlDisabled:
            return "ACS_CONTROL_DISABLED";
        case ViolationCode::AcsDirectTranslatedP2pEnabled:
            return "ACS_DIRECT_TRANSLATED_P2P_ENABLED";
        case ViolationCode::MultifunctionAcsIncomplete:
            return "MULTIFUNCTION_ACS_INCOMPLETE";
        case ViolationCode::AtsTranslationBlockingDisabled:
            return "ATS_TRANSLATION_BLOCKING_DISABLED";
        case ViolationCode::SriovInitialVfsExceedsTotal:
            return "SRIOV_INITIAL_VFS_EXCEEDS_TOTAL";
        case ViolationCode::SriovNumVfsExceedsTotal:
            return "SRIOV_NUM_VFS_EXCEEDS_TOTAL";
        case ViolationCode::SriovVfBdfOverflow:
            return "SRIOV_VF_BDF_OVERFLOW";
        case ViolationCode::SriovVfBdfConflict:
            return "SRIOV_VF_BDF_CONFLICT";
    }
    return "UNKNOWN";
}

std::string acs_bits_to_string(std::uint16_t bits) {
    std::vector<const char*> names;
    if ((bits & AcsSourceValidation) != 0U) {
        names.push_back("V");
    }
    if ((bits & AcsTranslationBlocking) != 0U) {
        names.push_back("B");
    }
    if ((bits & AcsP2pRequestRedirect) != 0U) {
        names.push_back("R");
    }
    if ((bits & AcsP2pCompletionRedirect) != 0U) {
        names.push_back("C");
    }
    if ((bits & AcsUpstreamForwarding) != 0U) {
        names.push_back("U");
    }
    if ((bits & AcsDirectTranslatedP2p) != 0U) {
        names.push_back("T");
    }
    if (names.empty()) {
        return "none";
    }

    std::string result;
    for (std::size_t index = 0; index < names.size(); ++index) {
        if (index != 0U) {
            result += "|";
        }
        result += names[index];
    }
    return result;
}

bool AuditReport::passed() const noexcept {
    return violations.empty();
}

IsolationAuditor::IsolationAuditor(const Topology& topology) noexcept
    : topology_(topology) {}

std::optional<Violation> IsolationAuditor::inspect_translation_blocking(Bdf device) const {
    const auto* record = topology_.find(device);
    if (record == nullptr) {
        return Violation{ViolationCode::DeviceNotFound, device, std::nullopt, std::nullopt, 0,
                         "device is not present in the topology"};
    }
    if (!record->config.valid()) {
        return Violation{ViolationCode::MalformedConfig, device, std::nullopt, std::nullopt, 0,
                         "device configuration space is malformed"};
    }
    if (!record->parent.has_value()) {
        return Violation{ViolationCode::AtsTranslationBlockingDisabled, device, std::nullopt,
                         device, AcsTranslationBlocking,
                         "device has no upstream port that can enforce ACS Translation Blocking"};
    }

    const Bdf upstream = *record->parent;
    const auto* upstream_record = topology_.find(upstream);
    if (upstream_record == nullptr) {
        return Violation{ViolationCode::AtsTranslationBlockingDisabled, device, std::nullopt,
                         upstream, AcsTranslationBlocking,
                         "upstream port is absent from the topology"};
    }
    if (!upstream_record->config.valid()) {
        return Violation{ViolationCode::AtsTranslationBlockingDisabled, device, std::nullopt,
                         upstream, AcsTranslationBlocking,
                         "upstream port configuration space is malformed"};
    }

    const auto& acs = upstream_record->config.acs();
    if (!acs.has_value() || !acs->supported(AcsTranslationBlocking) ||
        !acs->enabled(AcsTranslationBlocking)) {
        return Violation{ViolationCode::AtsTranslationBlockingDisabled, device, upstream, upstream,
                         AcsTranslationBlocking,
                         "upstream port does not enable ACS Translation Blocking (B), so AT=10b "
                         "translated requests can bypass the IOMMU"};
    }
    return std::nullopt;
}

std::optional<Violation> IsolationAuditor::audit_translated_request(Bdf device) const {
    return inspect_translation_blocking(device);
}

std::vector<Violation> IsolationAuditor::inspect_sriov() const {
    std::vector<Violation> violations;
    std::map<Bdf, Bdf> generated_vfs;

    for (const auto& entry : topology_.devices()) {
        const Bdf pf = entry.first;
        const auto& capability = entry.second.config.sriov();
        if (!capability.has_value()) {
            continue;
        }

        if (capability->initial_vfs > capability->total_vfs) {
            append_unique(violations,
                          Violation{ViolationCode::SriovInitialVfsExceedsTotal, pf, std::nullopt,
                                    std::nullopt, 0,
                                    "InitialVFs (" + std::to_string(capability->initial_vfs) +
                                        ") exceeds TotalVFs (" +
                                        std::to_string(capability->total_vfs) + ")"});
        }
        if (capability->num_vfs > capability->total_vfs) {
            append_unique(violations,
                          Violation{ViolationCode::SriovNumVfsExceedsTotal, pf, std::nullopt,
                                    std::nullopt, 0,
                                    "NumVFs (" + std::to_string(capability->num_vfs) +
                                        ") exceeds TotalVFs (" +
                                        std::to_string(capability->total_vfs) + ")"});
        }

        const std::uint32_t base = pf.routing_id();
        for (std::uint32_t index = 0; index < capability->num_vfs; ++index) {
            const std::uint64_t delta =
                static_cast<std::uint64_t>(capability->first_vf_offset) +
                (static_cast<std::uint64_t>(index) *
                 static_cast<std::uint64_t>(capability->vf_stride));
            const std::uint64_t routing_id = static_cast<std::uint64_t>(base) + delta;
            if (routing_id > 0xFFFFU) {
                append_unique(violations,
                              Violation{ViolationCode::SriovVfBdfOverflow, pf, std::nullopt,
                                        std::nullopt, 0,
                                        "VF " + std::to_string(index) +
                                            " routing ID exceeds the 16-bit BDF range"});
                continue;
            }

            const Bdf vf = Bdf::from_routing_id(static_cast<std::uint16_t>(routing_id));
            const auto existing = topology_.find(vf);
            if (existing != nullptr) {
                append_unique(violations,
                              Violation{ViolationCode::SriovVfBdfConflict, pf, vf, std::nullopt, 0,
                                        "generated VF BDF " + vf.to_string() +
                                            " collides with an existing topology device"});
            }

            const auto inserted = generated_vfs.emplace(vf, pf);
            if (!inserted.second) {
                append_unique(violations,
                              Violation{ViolationCode::SriovVfBdfConflict, pf, vf, std::nullopt, 0,
                                        "generated VF BDF " + vf.to_string() +
                                            " is duplicated by PF " +
                                            inserted.first->second.to_string()});
            }
        }
    }

    return violations;
}

IsolationAuditor::PairFindings IsolationAuditor::inspect_pair(Bdf first, Bdf second) const {
    PairFindings findings;

    const auto* first_record = topology_.find(first);
    const auto* second_record = topology_.find(second);
    if (first_record == nullptr) {
        append_unique(findings.violations,
                      Violation{ViolationCode::DeviceNotFound, first, second, std::nullopt, 0,
                                "first device is not present in the topology"});
        findings.must_merge = true;
        return findings;
    }
    if (second_record == nullptr) {
        append_unique(findings.violations,
                      Violation{ViolationCode::DeviceNotFound, second, first, std::nullopt, 0,
                                "second device is not present in the topology"});
        findings.must_merge = true;
        return findings;
    }

    if (!first_record->config.valid()) {
        append_unique(findings.violations,
                      Violation{ViolationCode::MalformedConfig, first, second, std::nullopt, 0,
                                "first device configuration space is malformed"});
        findings.must_merge = true;
    }
    if (!second_record->config.valid()) {
        append_unique(findings.violations,
                      Violation{ViolationCode::MalformedConfig, second, first, std::nullopt, 0,
                                "second device configuration space is malformed"});
        findings.must_merge = true;
    }

    const auto first_path = topology_.path_to_root(first);
    const auto second_path = topology_.path_to_root(second);

    auto diagnose_broken_path = [&](Bdf device) {
        Bdf current = device;
        std::set<Bdf> visited;
        bool cycle = false;
        for (std::size_t count = 0; count <= topology_.devices().size(); ++count) {
            const auto* record = topology_.find(current);
            if (record == nullptr) {
                break;
            }
            if (!visited.insert(current).second) {
                cycle = true;
                break;
            }
            if (!record->parent.has_value()) {
                break;
            }
            current = *record->parent;
        }
        append_unique(findings.violations,
                      Violation{cycle ? ViolationCode::TopologyCycle : ViolationCode::ParentMissing,
                                device, std::nullopt, current, 0,
                                cycle ? "parent links form a cycle"
                                      : "parent link points to a missing topology device"});
        findings.must_merge = true;
    };

    if (!first_path.has_value()) {
        diagnose_broken_path(first);
    }
    if (!second_path.has_value()) {
        diagnose_broken_path(second);
    }

    std::set<Bdf> path_nodes;
    if (first_path.has_value()) {
        path_nodes.insert(first_path->begin(), first_path->end());
    } else {
        path_nodes.insert(first);
    }
    if (second_path.has_value()) {
        path_nodes.insert(second_path->begin(), second_path->end());
    } else {
        path_nodes.insert(second);
    }

    std::set<Bdf> checked_multifunction_devices;
    for (const Bdf node : path_nodes) {
        const auto* record = topology_.find(node);
        if (record == nullptr) {
            continue;
        }
        if (!record->config.valid()) {
            append_unique(findings.violations,
                          Violation{ViolationCode::MalformedConfig, node, std::nullopt, node, 0,
                                    "path device configuration space is malformed"});
            findings.must_merge = true;
            continue;
        }

        const auto& acs = record->config.acs();
        if (acs.has_value() && (acs->control & AcsDirectTranslatedP2p) != 0U) {
            append_unique(findings.violations,
                          Violation{ViolationCode::AcsDirectTranslatedP2pEnabled, node, std::nullopt,
                                    node, AcsDirectTranslatedP2p,
                                    "Direct Translated P2P (T) is enabled, allowing translated "
                                    "peer-to-peer traffic to bypass ACS"});
            findings.must_merge = true;
        }

        const DeviceRole role = topology_.effective_role(node);
        const bool multifunction = topology_.is_multifunction(node);
        const bool require_complete =
            multifunction || role_requires_complete_acs(role, acs.has_value());

        if (require_complete) {
            const std::uint16_t missing =
                acs.has_value() ? acs->missing_bits(kRequiredAcsBits) : kRequiredAcsBits;
            if (missing != 0U) {
                ViolationCode code = ViolationCode::AcsControlDisabled;
                if (!acs.has_value()) {
                    code = ViolationCode::AcsNotImplemented;
                } else if (multifunction) {
                    code = ViolationCode::MultifunctionAcsIncomplete;
                }
                append_unique(findings.violations,
                              Violation{code, node, std::nullopt, node, missing,
                                        std::string("ACS isolation bits are not fully enabled: ") +
                                            acs_bits_to_string(missing)});
                findings.must_merge = true;
            }
        }

        if (multifunction) {
            checked_multifunction_devices.insert(node);
        }

        if (record->config.ats().has_value()) {
            const auto blocking = inspect_translation_blocking(node);
            if (blocking.has_value()) {
                append_unique(findings.violations, *blocking);
                findings.must_merge = true;
            }
        }
    }

    for (const Bdf multifunction_bdf : checked_multifunction_devices) {
        for (const Bdf function : topology_.functions_on_same_device(multifunction_bdf)) {
            const auto* record = topology_.find(function);
            if (record == nullptr) {
                continue;
            }
            if (!record->config.valid()) {
                append_unique(findings.violations,
                              Violation{ViolationCode::MalformedConfig, function, std::nullopt,
                                        function, 0, "multifunction peer configuration is malformed"});
                findings.must_merge = true;
                continue;
            }
            const auto& acs = record->config.acs();
            const std::uint16_t missing =
                acs.has_value() ? acs->missing_bits(kRequiredAcsBits) : kRequiredAcsBits;
            if (missing != 0U) {
                append_unique(findings.violations,
                              Violation{ViolationCode::MultifunctionAcsIncomplete, function,
                                        multifunction_bdf, function, missing,
                                        std::string("multifunction function does not enable all "
                                                    "required ACS bits: ") +
                                            acs_bits_to_string(missing)});
                findings.must_merge = true;
            }
        }
    }

    return findings;
}

AuditReport IsolationAuditor::audit_pair(Bdf first, Bdf second) const {
    AuditReport report;
    const PairFindings findings = inspect_pair(first, second);

    append_all(report.violations, findings.violations);
    append_all(report.violations, inspect_sriov());

    if (first == second) {
        report.groups.push_back(IsolationGroup{{first}});
    } else if (findings.must_merge) {
        report.groups.push_back(IsolationGroup{{first, second}});
    } else {
        report.groups.push_back(IsolationGroup{{first}});
        report.groups.push_back(IsolationGroup{{second}});
    }

    report.isolated = report.violations.empty() && !findings.must_merge;
    return report;
}

AuditReport IsolationAuditor::audit(const std::vector<Bdf>& devices) const {
    AuditReport report;
    std::vector<Bdf> unique_devices;
    for (const Bdf device : devices) {
        if (std::find(unique_devices.begin(), unique_devices.end(), device) ==
            unique_devices.end()) {
            unique_devices.push_back(device);
        }
    }

    std::map<Bdf, Bdf> parents;
    for (const Bdf device : unique_devices) {
        parents.emplace(device, device);
    }

    auto root_of = [&parents](Bdf device) {
        Bdf current = device;
        while (parents.at(current) != current) {
            current = parents.at(current);
        }
        return current;
    };

    for (const Bdf device : unique_devices) {
        const PairFindings findings = inspect_pair(device, device);
        append_all(report.violations, findings.violations);
        if (findings.must_merge) {
            const Bdf root = root_of(device);
            parents[root] = root;
        }
    }

    for (std::size_t first = 0; first < unique_devices.size(); ++first) {
        for (std::size_t second = first + 1U; second < unique_devices.size(); ++second) {
            const PairFindings findings =
                inspect_pair(unique_devices[first], unique_devices[second]);
            append_all(report.violations, findings.violations);
            if (findings.must_merge) {
                const Bdf first_root = root_of(unique_devices[first]);
                const Bdf second_root = root_of(unique_devices[second]);
                if (first_root != second_root) {
                    parents[second_root] = first_root;
                }
            }
        }
    }

    append_all(report.violations, inspect_sriov());

    std::map<Bdf, IsolationGroup> groups;
    for (const Bdf device : unique_devices) {
        groups[root_of(device)].devices.push_back(device);
    }
    for (auto& entry : groups) {
        std::sort(entry.second.devices.begin(), entry.second.devices.end());
        report.groups.push_back(std::move(entry.second));
    }

    report.isolated = report.violations.empty() && report.groups.size() == unique_devices.size();
    return report;
}

AuditReport IsolationAuditor::validate() const {
    AuditReport report;

    for (const auto& entry : topology_.devices()) {
        const Bdf device = entry.first;
        if (!entry.second.config.valid()) {
            append_unique(report.violations,
                          Violation{ViolationCode::MalformedConfig, device, std::nullopt, device, 0,
                                    "device configuration space is malformed"});
        }
        if (entry.second.parent.has_value() && !topology_.contains(*entry.second.parent)) {
            append_unique(report.violations,
                          Violation{ViolationCode::ParentMissing, device, std::nullopt,
                                    *entry.second.parent, 0,
                                    "parent device is not present in the topology"});
        } else if (!topology_.path_to_root(device).has_value()) {
            append_unique(report.violations,
                          Violation{ViolationCode::TopologyCycle, device, std::nullopt, device, 0,
                                    "parent links form a cycle"});
        }
    }
    append_all(report.violations, inspect_sriov());
    report.isolated = report.violations.empty();
    return report;
}

}  // namespace pcie_audit
