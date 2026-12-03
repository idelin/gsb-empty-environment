#pragma once

#include "nas5g/context.hpp"
#include "nas5g/message.hpp"
#include "nas5g/policy.hpp"

namespace nas5g {

// Result of the AMF ingress verification pipeline.
struct VerificationResult {
  bool accepted = false;
  NasError error = NasError::Ok;
  std::string detail;

  SecurityHeaderType headerType = SecurityHeaderType::Plain;
  bool securityProtected = false;
  uint32_t count = 0;

  bool messageTypeKnown = false;
  uint8_t messageType = 0;

  bool macVerified = false;
  bool countAccepted = false;
  bool countNearOverflow = false;

  // View into the parsed payload (caller-owned PDU buffer).
  ByteSpan payload;

  bool ok() const { return accepted; }
};

// Stateless-with-respect-to-PDU NAS security gate. The verifier owns the
// policy and borrows a NasSecurityContext (keys + per-direction COUNT
// trackers) for the duration of the AMF/UE association.
class NasSecurityVerifier {
public:
  explicit NasSecurityVerifier(SecurityPolicy policy = SecurityPolicy::amfStrict());

  void setPolicy(SecurityPolicy policy) { policy_ = std::move(policy); }
  const SecurityPolicy& policy() const { return policy_; }

  void attachContext(NasSecurityContext* context) { context_ = context; }
  NasSecurityContext* context() const { return context_; }

  // Verifies one incoming NAS PDU. `direction` identifies the flow direction
  // of the peer relative to this AMF: uplink for UE->AMF (default).
  VerificationResult verify(ByteSpan pdu,
                            Direction direction = Direction::Uplink) const;

  // Policy gate used by the Security Mode Command construction / validation
  // path (downgrade protection for algorithm selection).
  PolicyDecision checkSelection(AlgorithmSelection selection) const {
    return checkAlgorithmSelection(policy_, selection);
  }
  PolicyDecision checkSecurityModeOctet(uint8_t algorithmsOctet) const {
    return checkSecurityModeAlgorithms(policy_, algorithmsOctet);
  }

private:
  SecurityPolicy policy_;
  NasSecurityContext* context_ = nullptr;
};

}  // namespace nas5g
