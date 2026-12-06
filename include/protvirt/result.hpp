#pragma once

#include <cassert>
#include <utility>

namespace protvirt {

// Lightweight error-code status for operations that do not return a value.
// E must be an enum class with an `Ok = 0` enumerator.
template <typename E>
class Status {
public:
    Status() : error_(E::Ok) {}
    Status(E error) : error_(error) {}  // NOLINT(google-explicit-constructor)

    bool ok() const { return error_ == E::Ok; }
    explicit operator bool() const { return ok(); }
    E error() const { return error_; }

private:
    E error_;
};

// Result<T, E> carries either a value or an error code.
template <typename T, typename E>
class Result {
public:
    Result(T value) : has_value_(true), value_(std::move(value)), error_(E::Ok) {}
    Result(E error) : has_value_(false), value_(), error_(error) {}  // NOLINT

    bool ok() const { return has_value_; }
    explicit operator bool() const { return has_value_; }

    const T& value() const {
        assert(has_value_);
        return value_;
    }
    T& value() {
        assert(has_value_);
        return value_;
    }
    T take_value() {
        assert(has_value_);
        return std::move(value_);
    }
    E error() const { return error_; }

private:
    bool has_value_;
    T value_;
    E error_;
};

}  // namespace protvirt
