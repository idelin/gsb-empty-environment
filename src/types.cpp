#include "whart/types.hpp"

namespace whart {

Address Address::from_eui64(std::uint64_t value) {
  Address address;
  address.long_form = true;
  address.eui = value;
  return address;
}

Address Address::from_nickname(std::uint16_t value) {
  Address address;
  address.long_form = false;
  address.nickname = value;
  return address;
}

Address Address::broadcast_eui64() {
  return from_eui64(0xFFFFFFFFFFFFFFFFULL);
}

Address Address::broadcast_nickname() {
  return from_nickname(0xFFFFU);
}

bool Address::is_broadcast() const {
  return long_form ? eui == 0xFFFFFFFFFFFFFFFFULL : nickname == 0xFFFFU;
}

bool operator==(const Address& lhs, const Address& rhs) {
  if (lhs.long_form != rhs.long_form) {
    return false;
  }
  return lhs.long_form ? lhs.eui == rhs.eui : lhs.nickname == rhs.nickname;
}

bool operator!=(const Address& lhs, const Address& rhs) {
  return !(lhs == rhs);
}

const char* status_name(Status status) {
  switch (status) {
    case Status::Ok:
      return "Ok";
    case Status::MalformedDlpdu:
      return "MalformedDlpdu";
    case Status::MalformedNpdu:
      return "MalformedNpdu";
    case Status::UnsupportedDlpduType:
      return "UnsupportedDlpduType";
    case Status::UnsupportedKeyType:
      return "UnsupportedKeyType";
    case Status::NetworkIdRejected:
      return "NetworkIdRejected";
    case Status::UnknownNode:
      return "UnknownNode";
    case Status::MissingKey:
      return "MissingKey";
    case Status::InsecureDlpdu:
      return "InsecureDlpdu";
    case Status::InsecureNpdu:
      return "InsecureNpdu";
    case Status::Replay:
      return "Replay";
    case Status::AsnOutOfWindow:
      return "AsnOutOfWindow";
    case Status::AsnLsbMismatch:
      return "AsnLsbMismatch";
    case Status::JoinKeyDowngrade:
      return "JoinKeyDowngrade";
    case Status::JoinRequired:
      return "JoinRequired";
    case Status::TtlExpired:
      return "TtlExpired";
    case Status::RoutingLoop:
      return "RoutingLoop";
    case Status::LinkMicFailure:
      return "LinkMicFailure";
    case Status::NetworkMicFailure:
      return "NetworkMicFailure";
  }
  return "UnknownStatus";
}

}  // namespace whart
