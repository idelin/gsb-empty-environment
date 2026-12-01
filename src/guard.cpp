#include "ikev2_guard/ikev2_guard.hpp"

#include "parser.hpp"

#include <string>
#include <utility>

namespace ikev2guard {

namespace {

constexpr std::uint8_t kFlagsInitiatorBit = 0x08U;

GuardVerdict makeRejection(ErrorCode code, std::string detail,
                           ParsedMessage message) {
  GuardVerdict verdict;
  verdict.code = code;
  verdict.detail = std::move(detail);
  verdict.message = std::move(message);
  return verdict;
}

ErrorCode checkTrafficSelectors(const TsPayloadInfo& ts_payload,
                                const TrafficPolicy& policy,
                                const char* role, std::string& detail) {
  for (const TrafficSelector& selector : ts_payload.selectors) {
    if (selector.start_address.compareTo(selector.end_address) > 0) {
      detail = std::string(role) +
               " start address is greater than the end address";
      return ErrorCode::TsRangeReversed;
    }
    if (selector.start_port > selector.end_port) {
      detail = std::string(role) +
               " start port is greater than the end port";
      return ErrorCode::TsPortRangeReversed;
    }
    std::string authorization_reason;
    if (!policy.selectorIsAuthorized(selector, &authorization_reason)) {
      detail = std::string(role) + " " + authorization_reason;
      return ErrorCode::TsAddressNotAuthorized;
    }
  }
  return ErrorCode::Ok;
}

GuardVerdict validateIkeBufferImpl(const std::uint8_t* data, std::size_t length,
                                   const FlowEndpoint& flow,
                                   const GuardConfig& config,
                                   MessageIdReplayTracker* replay_tracker) {
  detail::ParseOutcome parsed = detail::parseIkeMessage(data, length);
  if (parsed.code != ErrorCode::Ok) {
    return makeRejection(parsed.code, std::move(parsed.detail),
                         std::move(parsed.message));
  }

  GuardVerdict verdict;
  verdict.message = std::move(parsed.message);
  const ParsedMessage& message = verdict.message;

  auto reject = [&verdict](ErrorCode code,
                           std::string detail) -> GuardVerdict {
    return makeRejection(code, std::move(detail), std::move(verdict.message));
  };

  // --- Cryptographic downgrade policy over every Proposal/Transform -------
  for (const ProposalInfo& proposal : message.sa.proposals) {
    for (const TransformInfo& transform : proposal.transforms) {
      if (transform.type == kTransformEncryption &&
          config.crypto.isForbiddenEncryption(transform.id)) {
        return reject(ErrorCode::WeakCipherSuite,
                      "Proposal offers forbidden encryption Transform ID " +
                          std::to_string(transform.id) +
                          " (DES/3DES/NULL family)");
      }
      if (transform.type == kTransformIntegrity &&
          config.crypto.isForbiddenIntegrity(transform.id)) {
        return reject(ErrorCode::WeakIntegritySuite,
                      "Proposal offers forbidden integrity Transform ID " +
                          std::to_string(transform.id) +
                          " (MD5/SHA-1 family)");
      }
      if (transform.type == kTransformDh &&
          config.crypto.isForbiddenDh(transform.id)) {
        return reject(ErrorCode::WeakDhGroup,
                       "Proposal offers forbidden DH group ID " +
                           std::to_string(transform.id) +
                           " (MODP-768/1024/1536)");
      }
    }
  }
  if (message.key_exchange != nullptr &&
      config.crypto.isForbiddenDh(message.key_exchange->dh_group)) {
    return reject(ErrorCode::WeakDhGroup,
                   "KE payload negotiates forbidden DH group ID " +
                       std::to_string(message.key_exchange->dh_group));
  }

  // --- Exchange-specific invariants ---------------------------------------
  switch (message.header.exchange_type) {
    case kExchangeIkeSaInit: {
      if (config.require_initiator_flag &&
          (message.header.flags & kFlagsInitiatorBit) == 0U) {
        return reject(ErrorCode::BadInitiatorFlag,
                      "IKE_SA_INIT request must set the Initiator flag");
      }
      if (message.header.responder_spi != 0U) {
        return reject(ErrorCode::IkeSaInitResponderSpiNotZero,
                      "IKE_SA_INIT request Responder SPI must be all zero");
      }
      if (message.header.message_id != 0U) {
        return reject(ErrorCode::IkeSaInitMessageIdNotZero,
                      "IKE_SA_INIT request Message ID must be 0");
      }
      if (config.enforce_init_shape) {
        if (message.sa.proposals.empty()) {
          return reject(ErrorCode::MissingSaPayload,
                        "IKE_SA_INIT request must contain an SA payload");
        }
        if (message.key_exchange == nullptr) {
          return reject(ErrorCode::MissingCorePayload,
                        "IKE_SA_INIT request must contain a KE payload");
        }
        if (message.nonce == nullptr) {
          return reject(ErrorCode::MissingCorePayload,
                        "IKE_SA_INIT request must contain a Nonce payload");
        }
      }

      // Stateless cookie anti-exhaustion check. The retried IKE_SA_INIT
      // must lead with a COOKIE notify whose HMAC binds source endpoint
      // and the Initiator SPI; no per-peer state is created here.
      if (config.cookie_protection) {
        if (message.payloads.empty()) {
          return reject(ErrorCode::CookieMissing,
                        "IKE_SA_INIT chain has no payloads");
        }
        const PayloadRecord& first_payload = message.payloads.front();
        if (first_payload.type != kPayloadNotify) {
          return reject(
              ErrorCode::CookieNotFirstPayload,
              "Cookie-protected IKE_SA_INIT must start with a Notify "
              "payload; first payload type is " +
                  std::to_string(first_payload.type));
        }
        if (message.leading_notify == nullptr) {
          return reject(ErrorCode::CookieNotifyMalformed,
                        "Leading Notify payload could not be parsed");
        }
        const NotifyInfo& cookie_notify = *message.leading_notify;
        if (cookie_notify.notify_type != kCookieNotifyType) {
          return reject(
              ErrorCode::CookieMissing,
              "Leading Notify type " +
                  std::to_string(cookie_notify.notify_type) +
                  " is not COOKIE (" +
                  std::to_string(kCookieNotifyType) + ")");
        }
        const CookieAuthority::VerifyStatus cookie_status =
            config.cookie_authority.verify(cookie_notify.data, flow,
                                           message.header.initiator_spi);
        if (cookie_status == CookieAuthority::VerifyStatus::WrongLength) {
          return reject(ErrorCode::CookieInvalid,
                        "COOKIE value must be exactly 32 bytes");
        }
        if (cookie_status == CookieAuthority::VerifyStatus::BadSignature) {
          return reject(ErrorCode::CookieBindingMismatch,
                         "COOKIE HMAC does not match the source IP/port and "
                         "Initiator SPI binding");
        }
      }
      break;
    }

    case kExchangeIkeAuth:
    case kExchangeCreateChildSa: {
      if (message.tsi != nullptr) {
        std::string detail;
        const ErrorCode ts_code =
            checkTrafficSelectors(*message.tsi, config.traffic, "TSi", detail);
        if (ts_code != ErrorCode::Ok) {
          return reject(ts_code, std::move(detail));
        }
      }
      if (message.tsr != nullptr) {
        std::string detail;
        const ErrorCode ts_code =
            checkTrafficSelectors(*message.tsr, config.traffic, "TSr", detail);
        if (ts_code != ErrorCode::Ok) {
          return reject(ts_code, std::move(detail));
        }
      }
      if (replay_tracker != nullptr) {
        const MessageIdReplayTracker::Decision decision =
            replay_tracker->observe(message.header.initiator_spi,
                                    message.header.responder_spi,
                                    message.header.message_id);
        if (decision == MessageIdReplayTracker::Decision::Replayed) {
          return reject(ErrorCode::ReplayMessageId,
                         "Message ID " +
                             std::to_string(message.header.message_id) +
                             " is not newer than the tracked high-water "
                             "mark for this IKE SA");
        }
      }
      break;
    }

    case kExchangeInformational:
      // Structural/policy checks above still apply; no TS or replay rules.
      break;

    default:
      // Rejected by the parser's exchange-type allow list.
      return reject(ErrorCode::UnknownExchangeType,
                    "Unsupported Exchange Type");
  }

  return verdict;
}

} // namespace

GuardVerdict inspectIkeBuffer(const std::uint8_t* data, std::size_t length,
                              const FlowEndpoint& flow,
                              const GuardConfig& config,
                              MessageIdReplayTracker* replay) {
  if (data == nullptr || length == 0U) {
    return makeRejection(ErrorCode::DatagramTooShort,
                         "Empty IKE message buffer", ParsedMessage{});
  }
  return validateIkeBufferImpl(data, length, flow, config, replay);
}

GuardVerdict inspectUdpDatagram(const std::uint8_t* data, std::size_t length,
                                const FlowEndpoint& flow,
                                const GuardConfig& config,
                                MessageIdReplayTracker* replay) {
  if (data == nullptr || length == 0U) {
    return makeRejection(ErrorCode::DatagramTooShort,
                         "Empty UDP payload", ParsedMessage{});
  }

  if (flow.destination_port == 4500U) {
    if (length < kNonEspMarkerSize) {
      return makeRejection(ErrorCode::NonEspMarkerInvalid,
                           "UDP/4500 payload is shorter than the 4-byte "
                           "Non-ESP Marker",
                           ParsedMessage{});
    }
    if (data[0] != 0U || data[1] != 0U || data[2] != 0U || data[3] != 0U) {
      return makeRejection(ErrorCode::NonEspMarkerInvalid,
                           "Non-ESP Marker on UDP/4500 must be four zero "
                           "bytes",
                           ParsedMessage{});
    }
    GuardVerdict verdict =
        validateIkeBufferImpl(data + kNonEspMarkerSize,
                              length - kNonEspMarkerSize, flow, config, replay);
    verdict.message.marker_bytes = kNonEspMarkerSize;
    return verdict;
  }

  return validateIkeBufferImpl(data, length, flow, config, replay);
}

Ikev2Gate::Ikev2Gate(GuardConfig config) : config_(std::move(config)) {}

MessageIdReplayTracker& Ikev2Gate::replayTracker() { return own_replay_; }

GuardVerdict Ikev2Gate::inspectUdpPayload(const std::uint8_t* data,
                                           std::size_t length,
                                           const FlowEndpoint& flow) {
  MessageIdReplayTracker* tracker =
      (config_.replay_tracker != nullptr) ? config_.replay_tracker
                                           : &own_replay_;
  return inspectUdpDatagram(data, length, flow, config_, tracker);
}

GuardVerdict Ikev2Gate::inspectUdpPayload(
    const std::vector<std::uint8_t>& datagram, const FlowEndpoint& flow) {
  return inspectUdpPayload(datagram.data(), datagram.size(), flow);
}

GuardVerdict Ikev2Gate::inspectIkeMessage(const std::uint8_t* data,
                                          std::size_t length,
                                          const FlowEndpoint& flow) {
  MessageIdReplayTracker* tracker =
      (config_.replay_tracker != nullptr) ? config_.replay_tracker
                                           : &own_replay_;
  return inspectIkeBuffer(data, length, flow, config_, tracker);
}

GuardVerdict Ikev2Gate::inspectIkeMessage(
    const std::vector<std::uint8_t>& message, const FlowEndpoint& flow) {
  return inspectIkeMessage(message.data(), message.size(), flow);
}

} // namespace ikev2guard
