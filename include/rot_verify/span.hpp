#pragma once

#include <cstddef>
#include <cstdint>
#include <array>
#include <vector>

namespace rot_verify {

// Minimal non-owning contiguous span for C++17 (std::span is C++20).
template <typename T>
class Span {
public:
    using value_type = T;
    using size_type = std::size_t;
    using pointer = T*;
    using const_pointer = const T*;
    using iterator = T*;
    using const_iterator = const T*;

    Span() = default;
    Span(T* data, size_type size) : data_(data), size_(size) {}

    template <std::size_t N>
    Span(T (&array)[N]) : data_(array), size_(N) {}

    template <typename U, typename = decltype(static_cast<T*>(static_cast<U*>(nullptr)))>
    Span(const std::vector<U>& values) : data_(values.data()), size_(values.size()) {}

    template <typename U, std::size_t N,
              typename = decltype(static_cast<T*>(static_cast<U*>(nullptr)))>
    Span(const std::array<U, N>& values) : data_(values.data()), size_(N) {}

    T* data() const noexcept { return data_; }
    size_type size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }

    T& operator[](size_type index) const { return data_[index]; }

    iterator begin() const { return data_; }
    iterator end() const { return data_ + size_; }

    Span<T> subspan(size_type offset, size_type count) const {
        return Span<T>(data_ + offset, count);
    }

private:
    T* data_ = nullptr;
    size_type size_ = 0;
};

using ByteSpan = Span<const uint8_t>;
using MutableByteSpan = Span<uint8_t>;

}  // namespace rot_verify
