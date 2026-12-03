#include "nas5g/verifier.hpp"

#include "nas5g/bytes.hpp"
#include "nas5g/eia2.hpp"

#include <algorithm>
#include <cstdio>

namespace nas5g {

namespace {

VerificationResult reject(VerificationResult& result, NasError error,
                          std::string detail) {
  result.accepted = false;
  result.error = error;
  result.detail = std::move(detail);
  return result;
}

}  // namespace

NasSecurityVerifier::NasSecurityVerifier(SecurityPolicy policy)
    : policy_(std::move(policy)) {}

VerificationResult NasSecurityVerifier::verify(ByteSpan pdu,
                                                Direction direction) const {
  VerificationResult result;

  ParseOptions parseOptions;
  parseOptions.requireEpd5gmm = policy_.requireEpd5gmm;
  parseOptions.rejectNonZeroSpare = policy_.strictHeaderEncoding;

  ParseOutcome parsed = parseNasMessage(pdu, parseOptions);
  if (!parsed.ok) {
    return reject(result, parsed.error, parsed.detail);
  }

  const ParsedNasMessage& message = parsed.message;
  result.headerType = message.securityHeaderType;
  result.securityProtected = message.securityProtected;
  result.count = message.nasCount;
  result.payload = message.payload;
  result.messageTypeKnown = message.messageTypeKnown;
  result.messageType = message.messageType;
  result.countNearOverflow =
      NasCountTracker::isNearOverflow(message.nasCount);

  if (!message.securityProtected) {
    // Plain NAS path. Before a context exists the initial registration /
    // authentication / security-mode procedure is allowed to run in clear;
    // after establishment the policy decides whether the message type is
    // tolerated.
    if (context_ != nullptr && context_->established &&
        policy_.rejectPlaintextAfterContext &&
        !policy_.plaintextTypeAllowed(message.messageType)) {
      return reject(
          result, NasError::PlaintextAfterContext,
          "plain NAS message type 0x" +
              [](uint8_t value) {
                char buffer[4];
                std::snprintf(buffer, sizeof(buffer), "%02X", value);
                return std::string(buffer);
              }(message.messageType) +
              " rejected while a 5G NAS security context is established");
    }

    // Even on the plain/initial path, a Security Mode Command carrying the
    // selected algorithms must not propose protection denied by policy
    // (null-cipher downgrade guard at the protocol gate).
    if (message.messageType == kMsgSecurityModeCommand &&
        message.payload.size() >= 2) {
      uint8_t algorithmsOctet = message.payload[1];
      PolicyDecision decision =
          checkSecurityModeAlgorithms(policy_, algorithmsOctet);
      if (!decision.allowed) {
        return reject(result, decision.error, decision.detail);
      }
    }

    result.accepted = true;
    return result;
  }

  // Security-protected path.
  if (context_ == nullptr || !context_->established) {
    return reject(result, NasError::NoSecurityContext,
                  "protected NAS message received without an established "
                  "5G NAS security context");
  }

  PolicyDecision contextDecision =
      checkAlgorithmSelection(policy_, context_->algorithms);
  if (!contextDecision.allowed) {
    return reject(result, contextDecision.error, contextDecision.detail);
  }

  NasCountTracker& tracker = (direction == Direction::Uplink)
                                  ? context_->uplinkCount
                                  : context_->downlinkCount;
  tracker.configure(policy_.allowCountWrap,
                    policy_.countForwardDistanceLimit);

  CountStatus countStatus = tracker.inspect(message.nasCount);
  switch (countStatus) {
    case CountStatus::Initial:
    case CountStatus::Fresh:
      break;
    case CountStatus::Duplicate:
    case CountStatus::ReplayOld:
      return reject(result, NasError::ReplayDetected,
                    std::string("NAS COUNT ") +
                        std::to_string(message.nasCount) +
                        " was already accepted or is stale (" +
                        countStatusName(countStatus) + ")");
    case CountStatus::InitialMismatch:
      return reject(result, NasError::CountInitialMismatch,
                    "first NAS COUNT " +
                        std::to_string(message.nasCount) +
                        " does not match context baseline " +
                        std::to_string(tracker.firstCount()));
    case CountStatus::WrapOverflow:
      return reject(result, NasError::CountOverflowWrap,
                    "NAS COUNT " + std::to_string(message.nasCount) +
                        " crosses the 32-bit limit; re-establish the "
                        "security context with a new Security Mode Command");
  }

  if (context_->algorithms.integrity == IntegrityAlgorithm::EIA2_AesCmac) {
    // The MAC is computed over the full wire PDU with the 4 MAC octets set
    // to zero. Work on a mutable copy so the caller buffer is untouched.
    ByteVector work(pdu.data(), pdu.data() + pdu.size());
    if (work.size() < 10) {
      return reject(result, NasError::TruncatedSecurityHeader,
                    "security header too short for MAC verification");
    }
    std::fill(work.begin() + 2, work.begin() + 6, static_cast<uint8_t>(0));

    uint8_t expectedMac[kNasMacLength];
    computeNasEia2Mac4(context_->knasInt, message.nasCount, direction,
                        work.data(), work.size(), expectedMac);

    if (!constantTimeEqual(expectedMac, message.macField.data(),
                           kNasMacLength)) {
      return reject(result, NasError::MacMismatch,
                    "NAS MAC verification failed for COUNT " +
                        std::to_string(message.nasCount));
    }
    result.macVerified = true;
  } else if (context_->algorithms.integrity == IntegrityAlgorithm::Null) {
    if (!policy_.allowNullIntegrity) {
      return reject(result, NasError::NullIntegrityDenied,
                    "context negotiates null integrity (NIA0)");
    }
    result.macVerified = true;  // Explicitly policy-permitted null integrity.
  } else {
    return reject(result, NasError::UnsupportedIntegrityAlgorithm,
                  std::string("integrity algorithm ") +
                      integrityAlgorithmName(context_->algorithms.integrity) +
                      " is not implemented by this zero-dependency build");
  }

  // Only advance the replay tracker after the MAC has been validated.
  tracker.commit(message.nasCount);
  result.countAccepted = true;
  result.accepted = true;
  return result;
}

}  // namespace nas5g
