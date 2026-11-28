#ifndef LANDLOCK_SIM_RESULT_HPP
#define LANDLOCK_SIM_RESULT_HPP

#include <optional>
#include <string>
#include <utility>

namespace landlock_sim {

enum class ErrorCode {
  kInvalidArgument,
  kInvalidAbi,
  kUnsupportedAccess,
  kAccessNotHandled,
  kDirectoryOnlyAccessOnFile,
  kUnknownNode,
  kPathNotFound,
  kNotDirectory,
  kAlreadyExists,
  kInvalidMount,
  kSymlinkLoop,
  kWrongNodeKind,
  kInvalidOperation,
  kTooManyLayers,
};

struct Error {
  ErrorCode code = ErrorCode::kInvalidArgument;
  std::string message;
};

template <typename T>
class Result {
 public:
  Result(T value) : value_(std::move(value)) {}
  Result(Error error) : error_(std::move(error)) {}

  explicit operator bool() const noexcept { return value_.has_value(); }

  bool ok() const noexcept { return value_.has_value(); }

  const T& value() const { return *value_; }
  T& value() { return *value_; }

  const Error& error() const {
    static const Error kNoError{ErrorCode::kInvalidArgument, "no error"};
    return error_.has_value() ? *error_ : kNoError;
  }

 private:
  std::optional<T> value_;
  std::optional<Error> error_;
};

}  // namespace landlock_sim

#endif  // LANDLOCK_SIM_RESULT_HPP
