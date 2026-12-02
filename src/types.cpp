#include "trillsec/types.hpp"

#include <string>

namespace trillsec {

std::string TenantLabel::toString() const {
  switch (kind) {
  case LabelKind::Untagged:
    return "untagged";
  case LabelKind::Vlan:
    return "vlan:" + formatHexByte(static_cast<uint8_t>((value >> 8) & 0xFFU)) +
           formatHexByte(static_cast<uint8_t>(value & 0xFFU));
  case LabelKind::Fgl:
    return "fgl:" + formatHexByte(static_cast<uint8_t>((value >> 16) & 0xFFU)) +
           formatHexByte(static_cast<uint8_t>((value >> 8) & 0xFFU)) +
           formatHexByte(static_cast<uint8_t>(value & 0xFFU));
  }
  return "unknown-label";
}

} // namespace trillsec
