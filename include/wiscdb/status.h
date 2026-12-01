#ifndef WISCDB_STATUS_H_
#define WISCDB_STATUS_H_

#include <cstdint>
#include <string>
#include <utility>

namespace wiscdb {

enum class StatusCode : std::uint8_t {
  kOk = 0,
  kNotFound,
  kInvalidArgument,
  kIoError,
  kCorrupted,
  kBusy,
  kClosed,
  kConflict,
  kInternal,
};

class Status {
 public:
  Status() noexcept = default;

  Status(StatusCode code, std::string message)
      : code_(code), message_(std::move(message)) {}

  static Status Ok() noexcept { return Status(); }

  static Status NotFound(std::string message = "key not found") {
    return Status(StatusCode::kNotFound, std::move(message));
  }

  static Status InvalidArgument(std::string message) {
    return Status(StatusCode::kInvalidArgument, std::move(message));
  }

  static Status IoError(std::string message) {
    return Status(StatusCode::kIoError, std::move(message));
  }

  static Status Corruption(std::string message) {
    return Status(StatusCode::kCorrupted, std::move(message));
  }

  static Status Busy(std::string message) {
    return Status(StatusCode::kBusy, std::move(message));
  }

  static Status Closed(std::string message = "store is closed") {
    return Status(StatusCode::kClosed, std::move(message));
  }

  static Status Conflict(std::string message) {
    return Status(StatusCode::kConflict, std::move(message));
  }

  static Status Internal(std::string message) {
    return Status(StatusCode::kInternal, std::move(message));
  }

  [[nodiscard]] bool ok() const noexcept { return code_ == StatusCode::kOk; }
  explicit operator bool() const noexcept { return ok(); }

  [[nodiscard]] StatusCode code() const noexcept { return code_; }
  [[nodiscard]] const std::string& message() const noexcept { return message_; }
  [[nodiscard]] std::string ToString() const {
    if (ok()) {
      return "OK";
    }
    return message_;
  }

 private:
  StatusCode code_ = StatusCode::kOk;
  std::string message_;
};

}  // namespace wiscdb

#endif  // WISCDB_STATUS_H_
