#pragma once

#include <map>
#include <set>
#include <string>

#include "trillsec/types.hpp"

namespace trillsec {

// Topology forwarding / upstream path policy table (拓扑转发表).
//
// For every ingress interface it records the Ingress Nicknames that are
// reachable through that upstream adjacency.  A unicast frame arriving on an
// interface whose TRILL Ingress Nickname is not in that set is treated as
// nickname spoofing and rejected.  The table also keeps the unicast route
// view (nickname -> egress interface) for completeness of the forwarding
// plane interface.
class TopologyTable {
public:
  // Authorizes `ingressNickname` as a legitimate frame ingress reachable via
  // `interfaceName` (the upstream-facing port on which the frame is received).
  void addUpstreamIngress(const std::string& interfaceName, uint16_t ingressNickname) {
    upstreamIngress_[interfaceName].insert(ingressNickname);
  }

  bool isIngressAllowed(const std::string& interfaceName, uint16_t ingressNickname) const {
    auto it = upstreamIngress_.find(interfaceName);
    if (it == upstreamIngress_.end()) {
      return false;
    }
    return it->second.find(ingressNickname) != it->second.end();
  }

  const std::set<uint16_t>* upstreamIngresses(const std::string& interfaceName) const {
    auto it = upstreamIngress_.find(interfaceName);
    return it == upstreamIngress_.end() ? nullptr : &it->second;
  }

  // Unicast forwarding entry: a remote nickname is forwarded out of
  // `egressInterface`.
  void addUnicastRoute(uint16_t nickname, const std::string& egressInterface) {
    unicastRoutes_[nickname] = egressInterface;
  }

  const std::string* egressInterfaceFor(uint16_t nickname) const {
    auto it = unicastRoutes_.find(nickname);
    return it == unicastRoutes_.end() ? nullptr : &it->second;
  }

  size_t upstreamPolicyCount() const { return upstreamIngress_.size(); }
  size_t routeCount() const { return unicastRoutes_.size(); }

  void clear() {
    upstreamIngress_.clear();
    unicastRoutes_.clear();
  }

private:
  std::map<std::string, std::set<uint16_t>> upstreamIngress_;
  std::map<uint16_t, std::string> unicastRoutes_;
};

} // namespace trillsec
