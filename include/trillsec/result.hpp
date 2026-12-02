#pragma once

#include <string>

#include "trillsec/error.hpp"
#include "trillsec/types.hpp"

namespace trillsec {

// Outcome of a single-frame verification.  On success `error == Ok` and
// `frame` holds the decoded view.  On rejection `error` identifies the exact
// security rule that fired and `message` carries diagnostic context.
struct VerifyResult {
  TrillError error = TrillError::Ok;
  std::string message;
  DecodedFrame frame;

  bool ok() const noexcept { return error == TrillError::Ok; }

  const char* errorName() const { return errorToString(error); }
};

} // namespace trillsec
