#pragma once

#include "acme/error.hpp"

#include <utility>

namespace acme {

// Lightweight Result monad for C++17 (no exceptions required on the hot path).
// A failed Result is constructed from a Failure (or via Result<T>::failure).
template <typename T>
class Result {
public:
  Result(T value) : ok_(true), value_(std::move(value)) {}
  Result(Failure failure) : ok_(false), failure_(std::move(failure)) {}

  bool ok() const { return ok_; }
  explicit operator bool() const { return ok_; }

  T& value() { return value_; }
  const T& value() const { return value_; }

  // Convenience: move the value out.
  T take() { return std::move(value_); }

  Err code() const { return failure_.code; }
  const std::string& detail() const { return failure_.detail; }
  const Failure& error() const { return failure_; }

  static Result<T> success(T value) { return Result<T>(std::move(value)); }
  static Result<T> failure(Failure f) { return Result<T>(std::move(f)); }

private:
  bool ok_ = false;
  T value_{};
  Failure failure_;
};

// Void operation status.
class Status {
public:
  Status() = default;
  Status(Failure f) : code_(f.code), detail_(std::move(f.detail)) {}

  static Status success() { return Status{}; }
  static Status fail(Err code, std::string detail = {}) {
    return Status{Failure{code, std::move(detail)}};
  }

  bool ok() const { return code_ == Err::Ok; }
  explicit operator bool() const { return ok(); }

  Err code() const { return code_; }
  const std::string& detail() const { return detail_; }
  Failure error() const { return Failure{code_, detail_}; }

private:
  Err code_ = Err::Ok;
  std::string detail_;
};

}  // namespace acme
