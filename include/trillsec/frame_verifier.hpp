#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "trillsec/adjacency_table.hpp"
#include "trillsec/distribution_tree.hpp"
#include "trillsec/fgl_policy.hpp"
#include "trillsec/option_capabilities.hpp"
#include "trillsec/result.hpp"
#include "trillsec/topology_table.hpp"

namespace trillsec {

// The embeddable single-frame verification entry point.  Configure the four
// policy tables and the node identity once, then call `verify` for every
// received TRILL frame on the forwarding-plane ingress path.  The engine is
// safe for concurrent `verify` calls after configuration has finished.
class VerificationEngine {
public:
  VerificationEngine() = default;
  explicit VerificationEngine(uint16_t localNickname)
      : localNickname_(localNickname) {}

  void setLocalNickname(uint16_t nickname) { localNickname_ = nickname; }
  uint16_t localNickname() const { return localNickname_; }

  AdjacencyTable& adjacency() { return adjacency_; }
  const AdjacencyTable& adjacency() const { return adjacency_; }

  TopologyTable& topology() { return topology_; }
  const TopologyTable& topology() const { return topology_; }

  DistributionTreeTable& trees() { return trees_; }
  const DistributionTreeTable& trees() const { return trees_; }

  TenantFglPolicy& tenants() { return tenants_; }
  const TenantFglPolicy& tenants() const { return tenants_; }

  OptionCapabilities& options() { return options_; }
  const OptionCapabilities& options() const { return options_; }

  // Verifies one complete outer Ethernet frame received on
  // `ingressInterface` (the configured interface name).
  VerifyResult verify(const uint8_t* frame, size_t length,
                      const std::string& ingressInterface) const;

  VerifyResult verify(const std::vector<uint8_t>& frame,
                      const std::string& ingressInterface) const {
    return verify(frame.data(), frame.size(), ingressInterface);
  }

private:
  uint16_t localNickname_ = 0;
  AdjacencyTable adjacency_;
  TopologyTable topology_;
  DistributionTreeTable trees_;
  TenantFglPolicy tenants_;
  OptionCapabilities options_;
};

} // namespace trillsec
