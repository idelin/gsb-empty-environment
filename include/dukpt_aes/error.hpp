#pragma once

#include <stdexcept>
#include <string>

namespace dukpt {

enum class ErrorCode {
  InvalidArgument,
  InvalidHex,
  InvalidKsnLength,
  InvalidKeyLength,
  UnsupportedAlgorithm,
  CounterZero,
  CounterHammingLimit,
  CounterExhausted,
  CounterReplay,
  CounterOutOfOrder,
  MacVerificationFailed,
  KeyPurposeMismatch,
  PaddingError,
  CipherError
};

class DukptError : public std::runtime_error {
 public:
  DukptError(ErrorCode code, std::string message)
      : std::runtime_error(std::move(message)), code_(code) {}

  ErrorCode code() const noexcept { return code_; }

 private:
  ErrorCode code_;
};

}  // namespace dukpt
