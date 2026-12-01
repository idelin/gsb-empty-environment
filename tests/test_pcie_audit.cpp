#include "pcie_audit/pcie_audit.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

using pcie_audit::AcsBits;
using pcie_audit::AuditReport;
using pcie_audit::Bdf;
using pcie_audit::ConfigSpace;
using pcie_audit::DeviceRole;
using pcie_audit::IsolationAuditor;
using pcie_audit::Topology;
using pcie_audit::ViolationCode;

int failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

template <typename T>
void check_equal(T actual, T expected, const std::string& message) {
    if (!(actual == expected)) {
        ++failures;
        std::cerr << "FAIL: " << message << " (actual != expected)\n";
    }
}

void write_u16(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint16_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value & 0x00FFU);
    bytes[offset + 1U] = static_cast<std::uint8_t>((value >> 8U) & 0x00FFU);
}

void write_u32(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value & 0x000000FFU);
    bytes[offset + 1U] = static_cast<std::uint8_t>((value >> 8U) & 0x000000FFU);
    bytes[offset + 2U] = static_cast<std::uint8_t>((value >> 16U) & 0x000000FFU);
    bytes[offset + 3U] = static_cast<std::uint8_t>((value >> 24U) & 0x000000FFU);
}

std::vector<std::uint8_t> make_config(std::uint8_t header_type, std::uint8_t pcie_type,
                                      bool multifunction = false) {
    std::vector<std::uint8_t> bytes(pcie_audit::kConfigSpaceSize, 0U);
    write_u16(bytes, 0x00U, 0x1AF4U);
    write_u16(bytes, 0x02U, 0x1100U);
    write_u16(bytes, 0x04U, 0x0006U);
    write_u16(bytes, 0x06U, 0x0010U);
    bytes[0x08U] = 0x01U;
    bytes[0x09U] = 0x00U;
    bytes[0x0AU] = 0x04U;
    bytes[0x0BU] = 0x06U;
    bytes[0x0EU] = static_cast<std::uint8_t>(header_type | (multifunction ? 0x80U : 0x00U));

    bytes[0x34U] = 0x40U;
    bytes[0x40U] = 0x10U;
    bytes[0x41U] = 0x00U;
    const auto type_bits =
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(pcie_type) << 4U);
    const auto pcie_capabilities = static_cast<std::uint16_t>(0x0002U | type_bits);
    write_u16(bytes, 0x42U, pcie_capabilities);
    return bytes;
}

void add_extended_capability(std::vector<std::uint8_t>& bytes, std::uint16_t offset,
                             std::uint16_t id, std::uint16_t next) {
    const std::uint32_t header = static_cast<std::uint32_t>(id) |
                                 (1U << 16U) |
                                 (static_cast<std::uint32_t>(next) << 20U);
    write_u32(bytes, offset, header);
}

void add_acs(std::vector<std::uint8_t>& bytes, std::uint16_t offset, std::uint16_t next,
             std::uint16_t capability, std::uint16_t control) {
    add_extended_capability(bytes, offset, 0x000DU, next);
    write_u16(bytes, static_cast<std::size_t>(offset) + 4U, capability);
    write_u16(bytes, static_cast<std::size_t>(offset) + 6U, control);
}

void add_ats(std::vector<std::uint8_t>& bytes, std::uint16_t offset, std::uint16_t next) {
    add_extended_capability(bytes, offset, 0x000FU, next);
    write_u16(bytes, static_cast<std::size_t>(offset) + 4U, 0x001FU);
    write_u16(bytes, static_cast<std::size_t>(offset) + 6U, 0x0001U);
}

void add_ari(std::vector<std::uint8_t>& bytes, std::uint16_t offset, std::uint16_t next) {
    add_extended_capability(bytes, offset, 0x000EU, next);
    write_u16(bytes, static_cast<std::size_t>(offset) + 4U, 0x0003U);
    write_u16(bytes, static_cast<std::size_t>(offset) + 6U, 0x0003U);
}

void add_sriov(std::vector<std::uint8_t>& bytes, std::uint16_t offset, std::uint16_t next,
               std::uint16_t initial_vfs, std::uint16_t total_vfs, std::uint16_t num_vfs,
               std::uint16_t first_vf_offset, std::uint16_t vf_stride) {
    add_extended_capability(bytes, offset, 0x0010U, next);
    write_u32(bytes, static_cast<std::size_t>(offset) + 4U, 0x00000001U);
    write_u16(bytes, static_cast<std::size_t>(offset) + 8U, 0x0001U);
    write_u16(bytes, static_cast<std::size_t>(offset) + 0x0AU, 0x0000U);
    write_u16(bytes, static_cast<std::size_t>(offset) + 0x0CU, initial_vfs);
    write_u16(bytes, static_cast<std::size_t>(offset) + 0x0EU, total_vfs);
    write_u16(bytes, static_cast<std::size_t>(offset) + 0x10U, num_vfs);
    bytes[static_cast<std::size_t>(offset) + 0x12U] = 0x00U;
    write_u16(bytes, static_cast<std::size_t>(offset) + 0x14U, first_vf_offset);
    write_u16(bytes, static_cast<std::size_t>(offset) + 0x16U, vf_stride);
    write_u16(bytes, static_cast<std::size_t>(offset) + 0x1AU, 0x1101U);
    write_u32(bytes, static_cast<std::size_t>(offset) + 0x1CU, 0x00000553U);
    write_u32(bytes, static_cast<std::size_t>(offset) + 0x20U, 0x00001000U);
}

constexpr std::uint16_t kAllAcs = pcie_audit::kRequiredAcsBits;

struct SwitchFabric {
    Bdf root_port{0U, 0U, 0U};
    Bdf upstream{1U, 0U, 0U};
    Bdf downstream_a{2U, 0U, 0U};
    Bdf downstream_b{2U, 1U, 0U};
    Bdf endpoint_a{3U, 0U, 0U};
    Bdf endpoint_b{4U, 0U, 0U};
};

Topology make_switch_topology(const SwitchFabric& fabric, std::uint16_t downstream_a_control,
                              std::uint16_t downstream_b_control,
                              const ConfigSpace& endpoint_a_config,
                              const ConfigSpace& endpoint_b_config) {
    Topology topology;
    check(topology.add_device(fabric.root_port, ConfigSpace(make_config(0x01U, 4U))),
          "add root port");
    check(topology.add_device(fabric.upstream, ConfigSpace(make_config(0x01U, 5U)),
                              fabric.root_port),
          "add upstream port");

    auto downstream_a = make_config(0x01U, 6U);
    add_acs(downstream_a, 0x0100U, 0U, kAllAcs, downstream_a_control);
    auto downstream_b = make_config(0x01U, 6U);
    add_acs(downstream_b, 0x0100U, 0U, kAllAcs, downstream_b_control);

    check(topology.add_device(fabric.downstream_a, ConfigSpace(std::move(downstream_a)),
                              fabric.upstream),
          "add downstream A");
    check(topology.add_device(fabric.downstream_b, ConfigSpace(std::move(downstream_b)),
                              fabric.upstream),
          "add downstream B");
    check(topology.add_device(fabric.endpoint_a, endpoint_a_config, fabric.downstream_a),
          "add endpoint A");
    check(topology.add_device(fabric.endpoint_b, endpoint_b_config, fabric.downstream_b),
          "add endpoint B");
    return topology;
}

bool has_violation(const AuditReport& report, ViolationCode code) {
    for (const auto& violation : report.violations) {
        if (violation.code == code) {
            return true;
        }
    }
    return false;
}

const pcie_audit::Violation* find_violation(const AuditReport& report, ViolationCode code) {
    for (const auto& violation : report.violations) {
        if (violation.code == code) {
            return &violation;
        }
    }
    return nullptr;
}

void test_extended_capability_extraction() {
    auto bytes = make_config(0x00U, 0U);
    add_acs(bytes, 0x0100U, 0x0140U, kAllAcs, kAllAcs);
    add_ats(bytes, 0x0140U, 0x0180U);
    add_ari(bytes, 0x0180U, 0x01C0U);
    add_sriov(bytes, 0x01C0U, 0x0000U, 4U, 8U, 2U, 8U, 1U);

    const ConfigSpace config(std::move(bytes));
    check(config.valid(), "multi-capability config is valid");
    check_equal<std::uint16_t>(config.vendor_id(), 0x1AF4U, "vendor ID");
    check_equal<std::uint16_t>(config.device_id(), 0x1100U, "device ID");
    check_equal<std::uint32_t>(config.class_code(), 0x060400U, "class code");
    check(config.pcie().has_value(), "PCIe capability is present");
    check_equal<std::uint8_t>(config.pcie()->device_port_type, 0U, "PCIe endpoint type");
    check_equal<std::size_t>(config.extended_capabilities().size(), 4U,
                             "four extended capabilities discovered");
    check(config.acs().has_value(), "ACS capability is present");
    check_equal<std::uint16_t>(config.acs()->capability, kAllAcs, "ACS capability bits");
    check_equal<std::uint16_t>(config.acs()->control, kAllAcs, "ACS control bits");
    check_equal<std::uint16_t>(config.acs()->missing_bits(kAllAcs), 0U,
                               "ACS has no missing required bits");
    check(config.ats().has_value(), "ATS capability is present");
    check(config.ats()->enabled(), "ATS is enabled");
    check_equal<std::uint8_t>(config.ats()->invalidate_queue_depth(), 31U,
                              "ATS invalidate queue depth");
    check(config.ari().has_value(), "ARI capability is present");
    check(config.ari()->acs_enabled(), "ARI ACS is enabled");
    check(config.sriov().has_value(), "SR-IOV capability is present");
    check_equal<std::uint16_t>(config.sriov()->initial_vfs, 4U, "SR-IOV InitialVFs");
    check_equal<std::uint16_t>(config.sriov()->total_vfs, 8U, "SR-IOV TotalVFs");
    check_equal<std::uint16_t>(config.sriov()->num_vfs, 2U, "SR-IOV NumVFs");
    check_equal<std::uint16_t>(config.sriov()->first_vf_offset, 8U, "SR-IOV FirstVFOffset");
    check_equal<std::uint16_t>(config.sriov()->vf_stride, 1U, "SR-IOV VFStride");
}

void test_full_path_acs_isolation_passes() {
    const SwitchFabric fabric;
    const Topology topology =
        make_switch_topology(fabric, kAllAcs, kAllAcs, ConfigSpace(make_config(0x00U, 0U)),
                             ConfigSpace(make_config(0x00U, 0U)));
    const IsolationAuditor auditor(topology);
    const AuditReport report = auditor.audit_pair(fabric.endpoint_a, fabric.endpoint_b);

    check(report.passed(), "complete ACS path passes");
    check(report.isolated, "complete ACS path isolates tenants");
    check_equal<std::size_t>(report.groups.size(), 2U, "devices remain in two groups");
}

void test_missing_p2p_request_redirect_is_blocked() {
    const SwitchFabric fabric;
    const auto missing_redirect =
        static_cast<std::uint16_t>(kAllAcs & static_cast<std::uint16_t>(~pcie_audit::AcsP2pRequestRedirect));
    const Topology topology =
        make_switch_topology(fabric, missing_redirect, kAllAcs,
                             ConfigSpace(make_config(0x00U, 0U)),
                             ConfigSpace(make_config(0x00U, 0U)));
    const IsolationAuditor auditor(topology);
    const AuditReport report = auditor.audit_pair(fabric.endpoint_a, fabric.endpoint_b);

    check(!report.passed(), "missing P2P Request Redirect fails the audit");
    check(!report.isolated, "missing P2P Request Redirect merges tenants");
    const auto* violation = find_violation(report, ViolationCode::AcsControlDisabled);
    check(violation != nullptr, "missing ACS controls are reported");
    if (violation != nullptr) {
        check_equal<std::uint16_t>(violation->missing_acs_bits,
                                   pcie_audit::AcsP2pRequestRedirect,
                                   "P2P Request Redirect is the missing bit");
    }
    check_equal<std::size_t>(report.groups.size(), 1U, "forced merge produces one group");
    if (report.groups.size() == 1U) {
        check_equal<std::size_t>(report.groups[0].devices.size(), 2U,
                                 "both tenants are in the merged group");
    }
}

void test_multifunction_fake_isolation_is_blocked() {
    const Bdf root_port{0U, 0U, 0U};
    const Bdf upstream{1U, 0U, 0U};
    const Bdf downstream{2U, 0U, 0U};
    const Bdf function_zero{3U, 0U, 0U};
    const Bdf function_one{3U, 0U, 1U};

    Topology topology;
    check(topology.add_device(root_port, ConfigSpace(make_config(0x01U, 4U))),
          "multifunction: add root port");
    check(topology.add_device(upstream, ConfigSpace(make_config(0x01U, 5U)), root_port),
          "multifunction: add upstream port");
    auto downstream_config = make_config(0x01U, 6U);
    add_acs(downstream_config, 0x0100U, 0U, kAllAcs, kAllAcs);
    check(topology.add_device(downstream, ConfigSpace(std::move(downstream_config)), upstream),
          "multifunction: add downstream port");
    check(topology.add_device(function_zero, ConfigSpace(make_config(0x00U, 0U, true)), downstream),
          "multifunction: add function zero");
    check(topology.add_device(function_one, ConfigSpace(make_config(0x00U, 0U, true)), downstream),
          "multifunction: add function one");

    const IsolationAuditor auditor(topology);
    const AuditReport report = auditor.audit_pair(function_zero, function_one);

    check(!report.passed(), "multifunction functions without ACS fail");
    check(!report.isolated, "multifunction functions are merged");
    const auto* violation = find_violation(report, ViolationCode::MultifunctionAcsIncomplete);
    check(violation != nullptr, "multifunction ACS violation is reported");
    if (violation != nullptr) {
        check_equal<std::uint16_t>(violation->missing_acs_bits, kAllAcs,
                                   "all required ACS bits are missing");
    }
    check_equal<std::size_t>(report.groups.size(), 1U, "multifunction group is indivisible");
}

void test_ats_translation_blocking_bypass_is_blocked() {
    const SwitchFabric fabric;
    auto endpoint_a = make_config(0x00U, 0U);
    add_ats(endpoint_a, 0x0100U, 0U);
    const auto missing_translation_blocking =
        static_cast<std::uint16_t>(kAllAcs & static_cast<std::uint16_t>(~pcie_audit::AcsTranslationBlocking));
    const Topology topology =
        make_switch_topology(fabric, missing_translation_blocking, kAllAcs,
                             ConfigSpace(std::move(endpoint_a)),
                             ConfigSpace(make_config(0x00U, 0U)));
    const IsolationAuditor auditor(topology);

    const auto translated = auditor.audit_translated_request(fabric.endpoint_a);
    check(translated.has_value(), "AT=10b request is rejected without upstream B");
    if (translated.has_value()) {
        check_equal(translated->code, ViolationCode::AtsTranslationBlockingDisabled,
                    "translated request reports ATS blocking violation");
        check(translated->port.has_value() && *translated->port == fabric.downstream_a,
              "ATS violation identifies the upstream downstream port");
    }

    const AuditReport report = auditor.audit_pair(fabric.endpoint_a, fabric.endpoint_b);
    check(!report.passed(), "ATS device with missing upstream B fails the audit");
    check(has_violation(report, ViolationCode::AtsTranslationBlockingDisabled),
          "ATS bypass violation is present in the pair report");
    check_equal<std::size_t>(report.groups.size(), 1U, "ATS bypass forces a merged group");
}

void test_ats_with_translation_blocking_passes() {
    const SwitchFabric fabric;
    auto endpoint_a = make_config(0x00U, 0U);
    add_ats(endpoint_a, 0x0100U, 0U);
    const Topology topology =
        make_switch_topology(fabric, kAllAcs, kAllAcs, ConfigSpace(std::move(endpoint_a)),
                             ConfigSpace(make_config(0x00U, 0U)));
    const IsolationAuditor auditor(topology);

    check(!auditor.audit_translated_request(fabric.endpoint_a).has_value(),
          "AT=10b request passes when upstream B is enabled");
    check(auditor.audit_pair(fabric.endpoint_a, fabric.endpoint_b).passed(),
          "ATS device passes when upstream B is enabled");
}

void test_direct_translated_p2p_is_blocked() {
    const SwitchFabric fabric;
    const auto translated_p2p =
        static_cast<std::uint16_t>(kAllAcs | pcie_audit::AcsDirectTranslatedP2p);
    const Topology topology =
        make_switch_topology(fabric, translated_p2p, kAllAcs,
                             ConfigSpace(make_config(0x00U, 0U)),
                             ConfigSpace(make_config(0x00U, 0U)));
    const IsolationAuditor auditor(topology);
    const AuditReport report = auditor.audit_pair(fabric.endpoint_a, fabric.endpoint_b);

    check(!report.passed(), "ACS Direct Translated P2P is rejected");
    check(has_violation(report, ViolationCode::AcsDirectTranslatedP2pEnabled),
          "Direct Translated P2P violation is reported");
    check_equal<std::size_t>(report.groups.size(), 1U, "Direct Translated P2P forces a merge");
}

void test_cyclic_extended_capability_is_rejected() {
    auto self_loop = make_config(0x00U, 0U);
    add_extended_capability(self_loop, 0x0100U, 0x000DU, 0x0100U);
    write_u16(self_loop, 0x0104U, kAllAcs);
    write_u16(self_loop, 0x0106U, kAllAcs);
    const ConfigSpace looped(std::move(self_loop));

    check(!looped.valid(), "self-referential extended capability is invalid");
    check(looped.error().has_value(), "cyclic capability has a parse error");
    if (looped.error().has_value()) {
        check_equal(looped.error()->code,
                    pcie_audit::ConfigErrorCode::ExtendedCapabilityLoop,
                    "self loop is diagnosed as a capability loop");
        check_equal<std::uint16_t>(looped.error()->offset, 0x0100U, "loop offset");
    }

    const Bdf root_port{0U, 0U, 0U};
    const Bdf endpoint_a{1U, 0U, 0U};
    const Bdf endpoint_b{2U, 0U, 0U};
    Topology topology;
    check(topology.add_device(root_port, ConfigSpace(make_config(0x01U, 4U))), "loop: root port");
    check(topology.add_device(endpoint_a, looped, root_port), "loop: endpoint A");
    check(topology.add_device(endpoint_b, ConfigSpace(make_config(0x00U, 0U)), root_port),
          "loop: endpoint B");
    const AuditReport report = IsolationAuditor(topology).audit_pair(endpoint_a, endpoint_b);
    check(!report.passed(), "topology audit rejects malformed config space");
    check(has_violation(report, ViolationCode::MalformedConfig),
          "malformed config violation is reported");

    auto two_node_loop = make_config(0x00U, 0U);
    add_extended_capability(two_node_loop, 0x0100U, 0x000DU, 0x0140U);
    add_extended_capability(two_node_loop, 0x0140U, 0x000FU, 0x0100U);
    const ConfigSpace cycle(std::move(two_node_loop));
    check(!cycle.valid(), "two-node extended capability cycle is invalid");
    if (cycle.error().has_value()) {
        check_equal(cycle.error()->code, pcie_audit::ConfigErrorCode::ExtendedCapabilityLoop,
                    "two-node cycle is diagnosed");
    }
}

void test_sriov_bounds_and_vf_conflicts() {
    const Bdf root_port{0U, 0U, 0U};
    const Bdf downstream{1U, 0U, 0U};
    const Bdf pf{2U, 0U, 0U};

    auto invalid_bounds = make_config(0x00U, 0U);
    add_sriov(invalid_bounds, 0x0100U, 0U, 2U, 4U, 5U, 8U, 1U);
    Topology bounds_topology;
    check(bounds_topology.add_device(root_port, ConfigSpace(make_config(0x01U, 4U))),
          "sriov bounds: root port");
    check(bounds_topology.add_device(downstream, ConfigSpace(make_config(0x01U, 6U)), root_port),
          "sriov bounds: downstream");
    check(bounds_topology.add_device(pf, ConfigSpace(std::move(invalid_bounds)), downstream),
          "sriov bounds: PF");
    const AuditReport bounds_report = IsolationAuditor(bounds_topology).validate();
    check(has_violation(bounds_report, ViolationCode::SriovNumVfsExceedsTotal),
          "NumVFs greater than TotalVFs is rejected");

    auto pci_config = make_config(0x00U, 0U);
    add_sriov(pci_config, 0x0100U, 0U, 2U, 4U, 2U, 8U, 1U);
    const Bdf generated_vf{2U, 1U, 0U};
    Topology conflict_topology;
    check(conflict_topology.add_device(root_port, ConfigSpace(make_config(0x01U, 4U))),
          "sriov conflict: root port");
    check(conflict_topology.add_device(downstream, ConfigSpace(make_config(0x01U, 6U)), root_port),
          "sriov conflict: downstream");
    check(conflict_topology.add_device(pf, ConfigSpace(std::move(pci_config)), downstream),
          "sriov conflict: PF");
    check(conflict_topology.add_device(generated_vf, ConfigSpace(make_config(0x00U, 0U)), downstream),
          "sriov conflict: pre-existing VF BDF");

    const AuditReport conflict_report = IsolationAuditor(conflict_topology).validate();
    const auto* conflict = find_violation(conflict_report, ViolationCode::SriovVfBdfConflict);
    check(conflict != nullptr, "VF BDF collision is rejected");
    if (conflict != nullptr) {
        check(conflict->related_device.has_value() && *conflict->related_device == generated_vf,
              "VF conflict identifies the colliding BDF");
    }
}

}  // namespace

int main() {
    test_extended_capability_extraction();
    test_full_path_acs_isolation_passes();
    test_missing_p2p_request_redirect_is_blocked();
    test_multifunction_fake_isolation_is_blocked();
    test_ats_translation_blocking_bypass_is_blocked();
    test_ats_with_translation_blocking_passes();
    test_direct_translated_p2p_is_blocked();
    test_cyclic_extended_capability_is_rejected();
    test_sriov_bounds_and_vf_conflicts();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "All PCIe audit tests passed\n";
    return 0;
}
