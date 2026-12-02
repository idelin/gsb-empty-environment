#include "cxl/hdm/hdm_topology.h"
#include "cxl/hdm/hdm_validator.h"

namespace cxl {
namespace hdm {

namespace {

void nodeError(ValidationReport& r, std::size_t node, HdmCode code,
               const std::string& detail) {
    r.add(code, node, -1, detail);
}

bool insideAnyWindow(const HdmTopologyNode& bridge,
                     std::uint64_t base,
                     std::uint64_t size) {
    for (const CfmwsWindow& window : bridge.cfmws) {
        if (rangeContains(window.base, window.size, base, size)) {
            return true;
        }
    }
    return false;
}

void validateBridgeWindows(const HdmTopologyNode& bridge,
                           std::size_t node_index,
                           ValidationReport& r) {
    for (std::size_t i = 0; i < bridge.cfmws.size(); ++i) {
        const CfmwsWindow& w = bridge.cfmws[i];
        bool valid = true;
        if (w.size == 0) {
            nodeError(r, node_index, HdmCode::CfmwsWindowInvalid,
                      "CFMWS window size must be non-zero");
            valid = false;
        }
        if ((w.base % HPA_ALIGNMENT_256MB) != 0 ||
            (w.size % HPA_ALIGNMENT_256MB) != 0) {
            nodeError(r, node_index, HdmCode::CfmwsWindowInvalid,
                      "CFMWS window base and size must be 256MB aligned");
            valid = false;
        }
        if (w.size != 0 && !rangeNoWrap(w.base, w.size)) {
            nodeError(r, node_index, HdmCode::CfmwsWindowInvalid,
                      "CFMWS window wraps the 64-bit HPA space");
            valid = false;
        }
        const std::uint64_t granularity =
            interleaveGranularityBytes(w.interleave_granularity_code);
        if (granularity == 0 || w.interleave_ways == 0 ||
            w.interleave_ways > 16) {
            nodeError(r, node_index, HdmCode::CfmwsWindowInvalid,
                      "CFMWS window has an illegal IG/IW encoding");
            valid = false;
        }
        if (valid) {
            const std::uint64_t stride =
                granularity * static_cast<std::uint64_t>(w.interleave_ways);
            if (stride > w.size) {
                nodeError(r, node_index, HdmCode::CfmwsWindowInvalid,
                          "CFMWS granularity * ways exceeds the window size");
            }
        }

        for (std::size_t k = 0; k < i; ++k) {
            const CfmwsWindow& prev = bridge.cfmws[k];
            if (rangeOverlaps(prev.base, prev.size, w.base, w.size)) {
                nodeError(r, node_index, HdmCode::CfmwsWindowOverlap,
                          "CFMWS windows declared by one bridge overlap");
            }
        }
    }
}

void validateNode(const HdmTopologyNode& node,
                  std::size_t& node_index,
                  const HdmTopologyNode* ancestor_bridge,
                  ValidationReport& r) {
    const bool is_endpoint = node.kind == NodeKind::Endpoint;
    const std::size_t this_index = node_index++;

    ValidationReport local = validateDecoderSet(
        node.capability, is_endpoint, node.dpa_capacity);
    for (const HdmError& e : local.errors()) {
        r.add(e.code, node_index, e.decoder_index, e.detail);
    }

    if (node.kind == NodeKind::HostBridge) {
        validateBridgeWindows(node, this_index, r);
    } else {
        if (ancestor_bridge == nullptr) {
            nodeError(r, this_index, HdmCode::MissingParentWindow,
                      "downstream node has no ancestor host bridge CFMWS");
        } else {
            for (const DecoderConfig& dec : node.capability.decoders) {
                if (!dec.control.committed || dec.hpa_size == 0) {
                    continue;
                }
                if (!rangeNoWrap(dec.hpa_base, dec.hpa_size) ||
                    !insideAnyWindow(*ancestor_bridge,
                                     dec.hpa_base, dec.hpa_size)) {
                    r.add(HdmCode::OutsideCfmwsWindow, this_index,
                          dec.index,
                          "committed decoder range is not contained in an "
                          "ancestor host bridge CFMWS window");
                }
            }

            if (node.kind == NodeKind::RootPort) {
                // Root-port decoder target ports must be enabled by the host
                // bridge window that owns this port.
                if (node.parent_port_index < 0) {
                    nodeError(r, this_index, HdmCode::InvalidTargetPort,
                              "root port has no parent target port index");
                }
                for (const DecoderConfig& dec :
                     node.capability.decoders) {
                    if (!dec.control.committed) {
                        continue;
                    }
                    for (const CfmwsWindow& w : ancestor_bridge->cfmws) {
                        // Only the window that actually contains this decoder
                        // range governs its target port mask.
                        if (!rangeContains(w.base, w.size,
                                           dec.hpa_base, dec.hpa_size)) {
                            continue;
                        }
                        if ((dec.target_list_low & ~w.target_port_mask) != 0) {
                            r.add(HdmCode::InvalidTargetPort, this_index,
                                  dec.index,
                                  "target port is not enabled by the parent "
                                  "CFMWS window");
                        }
                    }
                }
            }
        }
    }

    const HdmTopologyNode* next_bridge =
        node.kind == NodeKind::HostBridge ? &node : ancestor_bridge;
    for (const auto& child : node.children) {
        validateNode(*child, node_index, next_bridge, r);
    }
}

}  // namespace

ValidationReport validateTopology(const HdmTopologyNode& root) {
    ValidationReport r;
    if (root.kind != NodeKind::HostBridge) {
        r.add(HdmCode::MissingParentWindow,
              "topology root must be a host bridge node");
    }
    std::size_t node_index = 0;
    validateNode(root, node_index, nullptr, r);
    return r;
}

}  // namespace hdm
}  // namespace cxl
