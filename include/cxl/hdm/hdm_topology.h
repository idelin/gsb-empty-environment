#pragma once
#include <cstdint>
#include <memory>
#include <vector>

#include "cxl/hdm/hdm_parser.h"
#include "cxl/hdm/hdm_types.h"

namespace cxl {
namespace hdm {

enum class NodeKind : std::uint8_t {
    HostBridge = 0,
    RootPort = 1,
    Endpoint = 2
};

// CXL Fixed Memory Window as declared by the host bridge in the CXL Window
// DVSEC / CEDT. Every downstream decoder must fall inside one such window.
struct CfmwsWindow {
    std::uint64_t base = 0;
    std::uint64_t size = 0;
    std::uint8_t interleave_ways = 1;   // host bridge window IW (count, 1..16)
    std::uint8_t interleave_granularity_code = 0;
    std::uint64_t target_port_mask = 0;  // valid root-port target bits
};

struct HdmTopologyNode {
    NodeKind kind = NodeKind::RootPort;
    HdmCapability capability{};

    // Host bridge only: declared CFMWS windows.
    std::vector<CfmwsWindow> cfmws;

    // Endpoint only: total DPA span of the Type-3 device.
    std::uint64_t dpa_capacity = 0;

    // Root port / endpoint: index into the parent target list, or -1.
    int parent_port_index = -1;

    std::vector<std::unique_ptr<HdmTopologyNode>> children;

    HdmTopologyNode() = default;
    HdmTopologyNode(const HdmTopologyNode&) = delete;
    HdmTopologyNode& operator=(const HdmTopologyNode&) = delete;
    HdmTopologyNode(HdmTopologyNode&&) noexcept = default;
    HdmTopologyNode& operator=(HdmTopologyNode&&) noexcept = default;

    HdmTopologyNode* addChild(std::unique_ptr<HdmTopologyNode> child) {
        HdmTopologyNode* raw = child.get();
        children.push_back(std::move(child));
        return raw;
    }
};

// Validate the full tree: per-node decoder rules, CFMWS window sanity on host
// bridges, downstream containment inside an ancestor host-bridge window,
// root-port target membership, and endpoint DPA allocation.
ValidationReport validateTopology(const HdmTopologyNode& root);

}  // namespace hdm
}  // namespace cxl
