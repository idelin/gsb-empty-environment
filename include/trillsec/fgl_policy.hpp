#pragma once

#include <map>
#include <set>

#include "trillsec/types.hpp"

namespace trillsec {

// Tenant / Fine-Grained Label authorization policy (租户 FGL 策略).
//
// Each TRILL Ingress Nickname owns the set of inner tenant labels it is
// allowed to encapsulate: traditional 12-bit Inner VLAN IDs (RFC 6325) and
// 24-bit FGL values (RFC 7172, encoded as the double 0x893B tag).  An inner
// label that is not in the set for the frame's Ingress Nickname is a
// cross-tenant escape attempt and is rejected.
class TenantFglPolicy {
public:
  void authorizeLabel(uint16_t ingressNickname, const TenantLabel& label) {
    labelsByIngress_[ingressNickname].insert(label);
  }

  void authorizeVlan(uint16_t ingressNickname, uint16_t innerVlanId) {
    authorizeLabel(ingressNickname, TenantLabel::vlan(innerVlanId));
  }

  void authorizeFgl(uint16_t ingressNickname, uint32_t fineGrainedLabel) {
    authorizeLabel(ingressNickname, TenantLabel::fgl(fineGrainedLabel));
  }

  // Explicitly permits untagged inner frames for an ingress nickname.  By
  // default untagged frames are not authorized for any nickname.
  void allowUntagged(uint16_t ingressNickname, bool allowed = true) {
    if (allowed) {
      untaggedAllowed_.insert(ingressNickname);
    } else {
      untaggedAllowed_.erase(ingressNickname);
    }
  }

  bool isAuthorized(uint16_t ingressNickname, const TenantLabel& label) const {
    if (label.kind == LabelKind::Untagged) {
      return untaggedAllowed_.find(ingressNickname) != untaggedAllowed_.end();
    }
    auto it = labelsByIngress_.find(ingressNickname);
    if (it == labelsByIngress_.end()) {
      return false;
    }
    return it->second.find(label) != it->second.end();
  }

  const std::set<TenantLabel>* authorizedLabels(uint16_t ingressNickname) const {
    auto it = labelsByIngress_.find(ingressNickname);
    return it == labelsByIngress_.end() ? nullptr : &it->second;
  }

  size_t ingressCount() const { return labelsByIngress_.size(); }

  void clear() {
    labelsByIngress_.clear();
    untaggedAllowed_.clear();
  }

private:
  std::map<uint16_t, std::set<TenantLabel>> labelsByIngress_;
  std::set<uint16_t> untaggedAllowed_;
};

} // namespace trillsec
