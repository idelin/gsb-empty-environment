#include "ikev2_guard/ikev2_guard.hpp"

namespace ikev2guard {

const char* errorCodeName(ErrorCode code) {
  switch (code) {
    case ErrorCode::Ok: return "Ok";
    case ErrorCode::DatagramTooShort: return "DatagramTooShort";
    case ErrorCode::NonEspMarkerInvalid: return "NonEspMarkerInvalid";
    case ErrorCode::IkeHeaderTruncated: return "IkeHeaderTruncated";
    case ErrorCode::BadVersion: return "BadVersion";
    case ErrorCode::LengthBelowHeader: return "LengthBelowHeader";
    case ErrorCode::LengthMismatch: return "LengthMismatch";
    case ErrorCode::UnknownExchangeType: return "UnknownExchangeType";
    case ErrorCode::BadInitiatorFlag: return "BadInitiatorFlag";
    case ErrorCode::PayloadHeaderTruncated: return "PayloadHeaderTruncated";
    case ErrorCode::PayloadLengthTooSmall: return "PayloadLengthTooSmall";
    case ErrorCode::PayloadOutOfBounds: return "PayloadOutOfBounds";
    case ErrorCode::ChainLengthNotClosed: return "ChainLengthNotClosed";
    case ErrorCode::UnknownCriticalPayload: return "UnknownCriticalPayload";
    case ErrorCode::DuplicateCorePayload: return "DuplicateCorePayload";
    case ErrorCode::MalformedSaPayload: return "MalformedSaPayload";
    case ErrorCode::MalformedProposal: return "MalformedProposal";
    case ErrorCode::MalformedTransform: return "MalformedTransform";
    case ErrorCode::WeakCipherSuite: return "WeakCipherSuite";
    case ErrorCode::WeakIntegritySuite: return "WeakIntegritySuite";
    case ErrorCode::WeakDhGroup: return "WeakDhGroup";
    case ErrorCode::MissingSaPayload: return "MissingSaPayload";
    case ErrorCode::MissingCorePayload: return "MissingCorePayload";
    case ErrorCode::IkeSaInitResponderSpiNotZero:
      return "IkeSaInitResponderSpiNotZero";
    case ErrorCode::IkeSaInitMessageIdNotZero:
      return "IkeSaInitMessageIdNotZero";
    case ErrorCode::CookieMissing: return "CookieMissing";
    case ErrorCode::CookieNotFirstPayload: return "CookieNotFirstPayload";
    case ErrorCode::CookieNotifyMalformed: return "CookieNotifyMalformed";
    case ErrorCode::CookieInvalid: return "CookieInvalid";
    case ErrorCode::CookieBindingMismatch: return "CookieBindingMismatch";
    case ErrorCode::TsPayloadMalformed: return "TsPayloadMalformed";
    case ErrorCode::TsTypeUnsupported: return "TsTypeUnsupported";
    case ErrorCode::TsRangeReversed: return "TsRangeReversed";
    case ErrorCode::TsPortRangeReversed: return "TsPortRangeReversed";
    case ErrorCode::TsAddressNotAuthorized: return "TsAddressNotAuthorized";
    case ErrorCode::ReplayMessageId: return "ReplayMessageId";
    case ErrorCode::InternalError: return "InternalError";
  }
  return "UnknownErrorCode";
}

const char* errorDescription(ErrorCode code) {
  switch (code) {
    case ErrorCode::Ok: return "Verification passed";
    case ErrorCode::DatagramTooShort:
      return "UDP payload is too short to contain an IKEv2 header";
    case ErrorCode::NonEspMarkerInvalid:
      return "UDP/4500 datagram lacks the four-byte zero Non-ESP Marker";
    case ErrorCode::IkeHeaderTruncated:
      return "IKEv2 header is truncated (need 28 bytes)";
    case ErrorCode::BadVersion:
      return "IKEv2 Version field is not 0x20";
    case ErrorCode::LengthBelowHeader:
      return "IKEv2 Length field is less than the 28-byte header";
    case ErrorCode::LengthMismatch:
      return "IKEv2 Length field does not equal the IKE buffer length";
    case ErrorCode::UnknownExchangeType:
      return "Exchange Type is not IKE_SA_INIT/IKE_AUTH/CREATE_CHILD_SA/"
             "INFORMATIONAL";
    case ErrorCode::BadInitiatorFlag:
      return "Inbound IKEv2 request must set the Initiator (I) flag";
    case ErrorCode::PayloadHeaderTruncated:
      return "Payload generic header is truncated (need 4 bytes)";
    case ErrorCode::PayloadLengthTooSmall:
      return "Payload Length is smaller than the 4-byte generic header";
    case ErrorCode::PayloadOutOfBounds:
      return "Payload declared length escapes the IKEv2 Length boundary";
    case ErrorCode::ChainLengthNotClosed:
      return "Next-Payload chain length does not close at the IKE Length";
    case ErrorCode::UnknownCriticalPayload:
      return "Unknown payload type with Critical bit set; fail closed per "
             "RFC 7296";
    case ErrorCode::DuplicateCorePayload:
      return "A core IKEv2 payload appears more than once";
    case ErrorCode::MalformedSaPayload:
      return "SA payload structure is malformed";
    case ErrorCode::MalformedProposal:
      return "Proposal substructure markers or lengths do not close";
    case ErrorCode::MalformedTransform:
      return "Transform substructure markers, lengths or attributes are "
             "malformed";
    case ErrorCode::WeakCipherSuite:
      return "Proposal offers a forbidden weak encryption algorithm "
             "(DES/3DES/NULL family)";
    case ErrorCode::WeakIntegritySuite:
      return "Proposal offers a forbidden weak integrity algorithm "
             "(MD5/SHA-1 family)";
    case ErrorCode::WeakDhGroup:
      return "Proposal or KE offers a forbidden weak DH group "
             "(MODP-768/1024/1536)";
    case ErrorCode::MissingSaPayload:
      return "IKE_SA_INIT request has no SA payload";
    case ErrorCode::MissingCorePayload:
      return "IKE_SA_INIT request is missing KE or Nonce";
    case ErrorCode::IkeSaInitResponderSpiNotZero:
      return "IKE_SA_INIT request must carry an all-zero Responder SPI";
    case ErrorCode::IkeSaInitMessageIdNotZero:
      return "IKE_SA_INIT request must use Message ID 0";
    case ErrorCode::CookieMissing:
      return "Cookie protection enabled but no valid COOKIE notify leads "
             "the chain";
    case ErrorCode::CookieNotFirstPayload:
      return "COOKIE notify must be the first payload of the retried "
             "IKE_SA_INIT";
    case ErrorCode::CookieNotifyMalformed:
      return "COOKIE notify structure is malformed";
    case ErrorCode::CookieInvalid:
      return "COOKIE value has an invalid length or encoding";
    case ErrorCode::CookieBindingMismatch:
      return "COOKIE MAC does not bind the source endpoint and Initiator "
             "SPI";
    case ErrorCode::TsPayloadMalformed:
      return "Traffic Selector payload structure is malformed";
    case ErrorCode::TsTypeUnsupported:
      return "Traffic Selector type is not IPv4/IPv6 address range";
    case ErrorCode::TsRangeReversed:
      return "Traffic Selector start address is greater than end address";
    case ErrorCode::TsPortRangeReversed:
      return "Traffic Selector start port is greater than end port";
    case ErrorCode::TsAddressNotAuthorized:
      return "Traffic Selector interval is outside the authorized CIDR "
             "whitelist";
    case ErrorCode::ReplayMessageId:
      return "Message ID is older than the high-water mark for this IKE SA";
    case ErrorCode::InternalError:
      return "Internal verification error";
  }
  return "Unknown error";
}

} // namespace ikev2guard
