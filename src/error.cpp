#include "trillsec/error.hpp"

namespace trillsec {

const char* errorToString(TrillError error) {
  switch (error) {
  case TrillError::Ok:
    return "OK";
  case TrillError::FrameTooShort:
    return "FRAME_TOO_SHORT";
  case TrillError::OuterEtherTypeMismatch:
    return "OUTER_ETHERTYPE_MISMATCH";
  case TrillError::OuterVlanTagMalformed:
    return "OUTER_VLAN_TAG_MALFORMED";
  case TrillError::UnknownIngressInterface:
    return "UNKNOWN_INGRESS_INTERFACE";
  case TrillError::SourceMacUnauthenticated:
    return "SOURCE_MAC_UNAUTHENTICATED";
  case TrillError::TrillHeaderTooShort:
    return "TRILL_HEADER_TOO_SHORT";
  case TrillError::BadVersion:
    return "BAD_VERSION";
  case TrillError::BadReservedBits:
    return "BAD_RESERVED_BITS";
  case TrillError::HopCountZero:
    return "HOP_COUNT_ZERO";
  case TrillError::ReservedNickname:
    return "RESERVED_NICKNAME";
  case TrillError::UnicastIngressEgressEqual:
    return "UNICAST_INGRESS_EGRESS_EQUAL";
  case TrillError::OptionsAreaTruncated:
    return "OPTIONS_AREA_TRUNCATED";
  case TrillError::OptionTlvTruncated:
    return "OPTION_TLV_TRUNCATED";
  case TrillError::OptionLengthReserved:
    return "OPTION_LENGTH_RESERVED";
  case TrillError::OptionsAlignmentViolation:
    return "OPTIONS_ALIGNMENT_VIOLATION";
  case TrillError::UnsupportedCriticalHopByHop:
    return "UNSUPPORTED_CRITICAL_HOP_BY_HOP";
  case TrillError::UnsupportedCriticalIngressToEgress:
    return "UNSUPPORTED_CRITICAL_INGRESS_TO_EGRESS";
  case TrillError::UnicastDestMacMismatch:
    return "UNICAST_DEST_MAC_MISMATCH";
  case TrillError::UnicastIngressPathMismatch:
    return "UNICAST_INGRESS_PATH_MISMATCH";
  case TrillError::MulticastRootNotAuthorized:
    return "MULTICAST_ROOT_NOT_AUTHORIZED";
  case TrillError::MulticastRpfFailed:
    return "MULTICAST_RPF_FAILED";
  case TrillError::InnerHeaderTooShort:
    return "INNER_HEADER_TOO_SHORT";
  case TrillError::InnerTagMalformed:
    return "INNER_TAG_MALFORMED";
  case TrillError::InnerTenantNotAuthorized:
    return "INNER_TENANT_NOT_AUTHORIZED";
  case TrillError::TrillNestedEncapsulation:
    return "TRILL_NESTED_ENCAPSULATION";
  }
  return "UNKNOWN_ERROR";
}

std::string errorDescription(TrillError error) {
  return std::string(errorToString(error));
}

} // namespace trillsec
