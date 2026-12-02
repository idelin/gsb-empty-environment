#include "trillsec/frame_verifier.hpp"

#include <string>
#include <utility>

#include "trillsec/frame_decoder.hpp"

namespace trillsec {

namespace {

VerifyResult policyRejection(TrillError code, std::string message,
                             const DecodedFrame& frame) {
  VerifyResult result;
  result.error = code;
  result.message = std::move(message);
  result.frame = frame;
  return result;
}

} // namespace

VerifyResult VerificationEngine::verify(const uint8_t* frame, size_t length,
                                       const std::string& ingressInterface) const {
  VerifyResult decoded = decodeFrame(frame, length);
  if (!decoded.ok()) {
    return decoded;
  }

  const DecodedFrame& view = decoded.frame;

  // Trust boundary: the ingress interface must be configured and the outer
  // source MAC must be an authenticated direct RBridge adjacency on it.
  const InterfaceRecord* interfaceRecord =
      adjacency_.findInterface(ingressInterface);
  if (interfaceRecord == nullptr) {
    return policyRejection(
        TrillError::UnknownIngressInterface,
        "ingress interface '" + ingressInterface + "' is not configured",
        view);
  }
  if (!adjacency_.isAuthenticatedSource(ingressInterface, view.outerSrc)) {
    return policyRejection(
        TrillError::SourceMacUnauthenticated,
        "outer source MAC " + view.outerSrc.toString() +
            " is not an authenticated adjacency on " + ingressInterface,
        view);
  }

  // RFC 7179 critical option handling.  CHbH critical options are enforced by
  // every transit and egress node; CItE critical options are enforced only by
  // the egress RBridge (unicast Egress Nickname == local nickname).
  const bool nodeIsEgress =
      !view.multiDestination && view.egressNickname == localNickname_;
  std::string optionReason;
  const TrillError optionError =
      evaluateCriticalOptions(view, nodeIsEgress, options_, optionReason);
  if (optionError != TrillError::Ok) {
    return policyRejection(optionError, optionReason, view);
  }

  if (!view.multiDestination) {
    // RFC 6325 forwarding sanity for the receiving node: the outer destination
    // MAC must be this node's port MAC on the ingress interface.
    const MacAddress* interfaceMac = adjacency_.localMac(ingressInterface);
    if (interfaceMac == nullptr || *interfaceMac != view.outerDst) {
      return policyRejection(
          TrillError::UnicastDestMacMismatch,
          "unicast outer destination MAC " + view.outerDst.toString() +
              " does not match interface " + ingressInterface + " MAC " +
              (interfaceMac == nullptr ? "<none>" : interfaceMac->toString()),
          view);
    }

    // The Ingress Nickname must be reachable through the upstream path
    // policy attached to this exact interface (anti nickname spoofing).
    if (!topology_.isIngressAllowed(ingressInterface,
                                     view.ingressNickname)) {
      return policyRejection(
          TrillError::UnicastIngressPathMismatch,
          "Ingress Nickname 0x" + formatHexByte(
              static_cast<uint8_t>((view.ingressNickname >> 8) & 0xFFU)) +
              formatHexByte(static_cast<uint8_t>(view.ingressNickname & 0xFFU)) +
              " is not authorized on upstream path of " + ingressInterface,
          view);
    }
  } else {
    // RFC 6325 section 4.5.2: the multicast Egress Nickname identifies the
    // Distribution Tree Root and must be an authorized root.
    if (!trees_.isAuthorizedRoot(view.egressNickname)) {
      return policyRejection(
          TrillError::MulticastRootNotAuthorized,
          "multicast Egress Nickname 0x" +
              formatHexByte(
                  static_cast<uint8_t>((view.egressNickname >> 8) & 0xFFU)) +
              formatHexByte(static_cast<uint8_t>(view.egressNickname & 0xFFU)) +
              " is not an authorized distribution tree root",
          view);
    }

    // Strict bidirectional RPF on (Tree Root, Ingress Nickname, interface).
    if (!trees_.checkRpf(view.egressNickname, view.ingressNickname,
                        ingressInterface)) {
      return policyRejection(
          TrillError::MulticastRpfFailed,
          "RPF check failed for (root=0x" +
              formatHexByte(
                  static_cast<uint8_t>((view.egressNickname >> 8) & 0xFFU)) +
              formatHexByte(static_cast<uint8_t>(view.egressNickname & 0xFFU)) +
              ", ingress=0x" +
              formatHexByte(
                  static_cast<uint8_t>((view.ingressNickname >> 8) & 0xFFU)) +
              formatHexByte(static_cast<uint8_t>(view.ingressNickname & 0xFFU)) +
              ", interface=" + ingressInterface + ")",
          view);
    }
  }

  // Tenant isolation: the inner label must belong to the authorized tenant
  // set of the frame's Ingress Nickname.  TRILL-in-TRILL nesting is already
  // rejected by the decoder.
  if (!tenants_.isAuthorized(view.ingressNickname, view.innerLabel)) {
    return policyRejection(
        TrillError::InnerTenantNotAuthorized,
        "inner tenant label " + view.innerLabel.toString() +
            " is not authorized for Ingress Nickname 0x" +
            formatHexByte(
                static_cast<uint8_t>((view.ingressNickname >> 8) & 0xFFU)) +
            formatHexByte(static_cast<uint8_t>(view.ingressNickname & 0xFFU)),
        view);
  }

  return decoded;
}

} // namespace trillsec
