#pragma once

#include <set>
#include <string>
#include <tuple>

namespace trillsec {

// Strict reverse-path-forwarding key for RFC 6325 section 4.5.2 multicast
// distribution trees: (Distribution Tree Root nickname, frame Ingress
// Nickname, ingress interface on which the frame must arrive).
struct RpfKey {
  uint16_t treeRoot = 0;
  uint16_t ingressNickname = 0;
  std::string interfaceName;

  bool operator<(const RpfKey& other) const {
    return std::tie(treeRoot, ingressNickname, interfaceName) <
           std::tie(other.treeRoot, other.ingressNickname, other.interfaceName);
  }
  bool operator==(const RpfKey& other) const {
    return treeRoot == other.treeRoot &&
           ingressNickname == other.ingressNickname &&
           interfaceName == other.interfaceName;
  }
};

// Multicast distribution tree table (分发树 RPF 表).
//
// `authorizeRoot` declares which nicknames may legally appear as the Egress
// Nickname of a multi-destination (M=1) frame; in TRILL that field identifies
// the distribution tree root.  `addRpfEntry` installs the expected reverse path
// for a (root, ingress) pair: the exact interface a forged-multicast-resistant
// node must receive such frames on.
class DistributionTreeTable {
public:
  void authorizeRoot(uint16_t treeRootNickname) { authorizedRoots_.insert(treeRootNickname); }

  bool isAuthorizedRoot(uint16_t treeRootNickname) const {
    return authorizedRoots_.find(treeRootNickname) != authorizedRoots_.end();
  }

  void addRpfEntry(uint16_t treeRoot, uint16_t ingressNickname,
                    const std::string& interfaceName) {
    rpfEntries_.insert(RpfKey{ treeRoot, ingressNickname, interfaceName });
  }

  // Strict RPF: the triple must match exactly.  A frame arriving on any other
  // interface (or carrying an unknown ingress/root combination) is blocked.
  bool checkRpf(uint16_t treeRoot, uint16_t ingressNickname,
                const std::string& interfaceName) const {
    return rpfEntries_.find(RpfKey{ treeRoot, ingressNickname, interfaceName }) !=
           rpfEntries_.end();
  }

  const std::set<uint16_t>& authorizedRoots() const { return authorizedRoots_; }
  const std::set<RpfKey>& rpfEntries() const { return rpfEntries_; }

  size_t rootCount() const { return authorizedRoots_.size(); }
  size_t rpfCount() const { return rpfEntries_.size(); }

  void clear() {
    authorizedRoots_.clear();
    rpfEntries_.clear();
  }

private:
  std::set<uint16_t> authorizedRoots_;
  std::set<RpfKey> rpfEntries_;
};

} // namespace trillsec
