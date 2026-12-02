#pragma once

#include <map>
#include <string>

#include "trillsec/types.hpp"

namespace trillsec {

// One local receive interface and the set of link-layer peers that are
// authenticated as direct RBridge adjacencies on it.
struct InterfaceRecord {
  std::string name;
  MacAddress localMac;
  // Authenticated source MAC -> peer RBridge nickname (0 when unknown).
  std::map<MacAddress, uint16_t> authenticatedPeers;
};

// Adjacency table (邻接表).  The frame decoder verifies that the outer source
// MAC of a TRILL frame belongs to an authenticated direct neighbor of the
// ingress interface the frame arrived on.
class AdjacencyTable {
public:
  // Registers (or replaces) an interface with the MAC address of this node's
  // port.  The MAC is the required outer destination for unicast frames.
  void addInterface(const std::string& interfaceName, const MacAddress& localMac) {
    InterfaceRecord record;
    record.name = interfaceName;
    record.localMac = localMac;
    interfaces_[interfaceName] = std::move(record);
  }

  // Adds an authenticated direct RBridge neighbor reachable on `interfaceName`.
  // The interface must have been registered first.
  bool addAdjacency(const std::string& interfaceName, const MacAddress& peerMac,
                    uint16_t peerNickname = 0) {
    auto it = interfaces_.find(interfaceName);
    if (it == interfaces_.end()) {
      return false;
    }
    it->second.authenticatedPeers[peerMac] = peerNickname;
    return true;
  }

  const InterfaceRecord* findInterface(const std::string& interfaceName) const {
    auto it = interfaces_.find(interfaceName);
    return it == interfaces_.end() ? nullptr : &it->second;
  }

  const MacAddress* localMac(const std::string& interfaceName) const {
    const InterfaceRecord* record = findInterface(interfaceName);
    return record == nullptr ? nullptr : &record->localMac;
  }

  bool isAuthenticatedSource(const std::string& interfaceName,
                            const MacAddress& sourceMac) const {
    const InterfaceRecord* record = findInterface(interfaceName);
    if (record == nullptr) {
      return false;
    }
    return record->authenticatedPeers.find(sourceMac) !=
           record->authenticatedPeers.end();
  }

  size_t interfaceCount() const { return interfaces_.size(); }

  size_t adjacencyCount(const std::string& interfaceName) const {
    const InterfaceRecord* record = findInterface(interfaceName);
    return record == nullptr ? 0U : record->authenticatedPeers.size();
  }

  void clear() { interfaces_.clear(); }

private:
  std::map<std::string, InterfaceRecord> interfaces_;
};

} // namespace trillsec
