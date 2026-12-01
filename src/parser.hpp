#pragma once

#include "ikev2_guard/ikev2_guard.hpp"

namespace ikev2guard::detail {

struct ParseOutcome {
  ErrorCode code = ErrorCode::Ok;
  std::string detail;
  ParsedMessage message;
};

// Structural parse of one complete IKEv2 message buffer. The buffer length
// must equal the IKE Length field (marker already stripped by the caller).
// Performs framing, chain closure, critical-payload fail-closed, duplicate
// core detection and SA/TS nested closure checks. Policy and exchange
// semantics are evaluated by the guard layer.
ParseOutcome parseIkeMessage(const std::uint8_t* data, std::size_t length);

} // namespace ikev2guard::detail
