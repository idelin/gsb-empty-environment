#include <memory>

#include "test_common.h"

using namespace cxl::hdm;

namespace {

std::unique_ptr<HdmTopologyNode> makeNode(
    NodeKind kind,
    HdmCapability cap,
    std::uint64_t dpa_capacity = 0) {
    auto node = std::make_unique<HdmTopologyNode>();
    node->kind = kind;
    node->capability = std::move(cap);
    node->dpa_capacity = dpa_capacity;
    return node;
}

CfmwsWindow makeWindow(std::uint64_t base,
                       std::uint64_t size,
                       std::uint64_t port_mask) {
    CfmwsWindow w;
    w.base = base;
    w.size = size;
    w.interleave_ways = 1;
    w.interleave_granularity_code = 0;
    w.target_port_mask = port_mask;
    return w;
}

}  // namespace

TEST_CASE(topology_accepts_nested_decoders_inside_cfmws) {
    auto bridge = makeNode(
        NodeKind::HostBridge,
        hdmt::makeCapability({hdmt::oneWayDecoder(
            0, 0x10000000ULL, 0x40000000ULL, true)}));
    bridge->cfmws.push_back(
        makeWindow(0x10000000ULL, 0x40000000ULL, 0b11ULL));

    auto root_port = makeNode(
        NodeKind::RootPort,
        hdmt::makeCapability({hdmt::oneWayDecoder(
            0, 0x10000000ULL, 0x20000000ULL, true)}));
    root_port->parent_port_index = 0;

    auto endpoint = makeNode(
        NodeKind::Endpoint,
        hdmt::makeCapability({hdmt::oneWayDecoder(
            0, 0x40000000ULL, HPA_ALIGNMENT_256MB, true)}),
        2 * HPA_ALIGNMENT_256MB);
    root_port->addChild(std::move(endpoint));
    bridge->addChild(std::move(root_port));

    ValidationReport r = validateTopology(*bridge);
    CHECK(r.ok());
}

TEST_CASE(topology_rejects_decoder_outside_cfmws) {
    auto bridge = makeNode(
        NodeKind::HostBridge,
        hdmt::makeCapability({hdmt::oneWayDecoder(
            0, 0x10000000ULL, 0x10000000ULL, true)}));
    bridge->cfmws.push_back(
        makeWindow(0x10000000ULL, 0x10000000ULL, 0b11ULL));

    auto root_port = makeNode(
        NodeKind::RootPort,
        hdmt::makeCapability({hdmt::oneWayDecoder(
            0, 0x20000000ULL, HPA_ALIGNMENT_256MB, true)}));
    root_port->parent_port_index = 0;
    bridge->addChild(std::move(root_port));

    ValidationReport r = validateTopology(*bridge);
    CHECK(r.contains(HdmCode::OutsideCfmwsWindow));
}

TEST_CASE(topology_rejects_invalid_cfmws_window) {
    auto bridge = makeNode(
        NodeKind::HostBridge,
        hdmt::makeCapability({hdmt::oneWayDecoder(
            0, 0x10000000ULL, HPA_ALIGNMENT_256MB, true)}));
    bridge->cfmws.push_back(makeWindow(
        0x10000100ULL, HPA_ALIGNMENT_256MB, 0b11ULL));  // misaligned
    ValidationReport r = validateTopology(*bridge);
    CHECK(r.contains(HdmCode::CfmwsWindowInvalid));
}

TEST_CASE(topology_rejects_overlapping_cfmws_windows) {
    auto bridge = makeNode(
        NodeKind::HostBridge,
        hdmt::makeCapability({hdmt::oneWayDecoder(
            0, 0x10000000ULL, 0x40000000ULL, true)}));
    bridge->cfmws.push_back(
        makeWindow(0x10000000ULL, 0x20000000ULL, 0b11ULL));
    bridge->cfmws.push_back(
        makeWindow(0x30000000ULL, 0x20000000ULL, 0b11ULL));
    CHECK(validateTopology(*bridge).ok());

    bridge->cfmws.back().base = 0x28000000ULL;
    ValidationReport r = validateTopology(*bridge);
    CHECK(r.contains(HdmCode::CfmwsWindowOverlap));
}

TEST_CASE(topology_rejects_target_not_enabled_by_window) {
    auto bridge = makeNode(
        NodeKind::HostBridge,
        hdmt::makeCapability({hdmt::oneWayDecoder(
            0, 0x10000000ULL, 0x20000000ULL, true)}));
    bridge->cfmws.push_back(
        makeWindow(0x10000000ULL, 0x20000000ULL, 0b01ULL));  // only port 0

    DecoderConfig dec = hdmt::makeDecoder(
        0, 0x10000000ULL, 0x10000000ULL,
        hdmt::makeFields(0, /*iw=*/1, true), 0b11ULL);
    auto root_port = makeNode(NodeKind::RootPort,
                              hdmt::makeCapability({dec}));
    root_port->parent_port_index = 0;
    bridge->addChild(std::move(root_port));

    ValidationReport r = validateTopology(*bridge);
    CHECK(r.contains(HdmCode::InvalidTargetPort));
}

TEST_CASE(topology_propagates_endpoint_commit_order_failure) {
    const std::uint64_t MB256 = HPA_ALIGNMENT_256MB;
    auto bridge = makeNode(
        NodeKind::HostBridge,
        hdmt::makeCapability({hdmt::oneWayDecoder(
            0, 0, 0x40000000ULL, true)}));
    bridge->cfmws.push_back(
        makeWindow(0, 0x40000000ULL, 0b11ULL));

    auto root_port = makeNode(
        NodeKind::RootPort,
        hdmt::makeCapability({hdmt::oneWayDecoder(
            0, 0, 0x20000000ULL, true)}));
    root_port->parent_port_index = 0;
    auto endpoint = makeNode(
        NodeKind::Endpoint,
        hdmt::makeCapability({
            hdmt::oneWayDecoder(0, 0x10000000ULL, MB256, false),
            hdmt::oneWayDecoder(1, 0x10000000ULL, MB256, true),
        }),
        4 * MB256);
    root_port->addChild(std::move(endpoint));
    bridge->addChild(std::move(root_port));

    ValidationReport r = validateTopology(*bridge);
    CHECK(r.contains(HdmCode::DpaGapInCommitOrder));
}

TEST_CASE(topology_target_check_uses_owning_window_only) {
    auto bridge = makeNode(
        NodeKind::HostBridge,
        hdmt::makeCapability({hdmt::oneWayDecoder(
            0, 0, 0x80000000ULL, true)}));
    // Window A only enables port 0 and owns the decoder; window B with a
    // different mask must not cause a false target-port violation.
    bridge->cfmws.push_back(
        makeWindow(0x10000000ULL, 0x20000000ULL, 0b01ULL));
    bridge->cfmws.push_back(
        makeWindow(0x50000000ULL, 0x20000000ULL, 0b10ULL));

    auto root_port = makeNode(
        NodeKind::RootPort,
        hdmt::makeCapability({hdmt::oneWayDecoder(
            0, 0x10000000ULL, HPA_ALIGNMENT_256MB, true)}));
    root_port->parent_port_index = 0;
    bridge->addChild(std::move(root_port));

    CHECK(validateTopology(*bridge).ok());
}

TEST_CASE(topology_requires_host_bridge_root) {
    auto orphan = makeNode(
        NodeKind::RootPort,
        hdmt::makeCapability({hdmt::oneWayDecoder(
            0, 0, HPA_ALIGNMENT_256MB, true)}));
    ValidationReport r = validateTopology(*orphan);
    CHECK(r.contains(HdmCode::MissingParentWindow));
}
