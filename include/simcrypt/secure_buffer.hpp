#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "simcrypt/byte_io.hpp"

namespace simcrypt {

// Volatile byte-wise zeroing so the compiler cannot elide the wipe.
inline void secure_memzero(void* ptr, std::size_t length) noexcept {
    if (ptr == nullptr || length == 0) {
        return;
    }
    volatile std::uint8_t* cursor = static_cast<volatile std::uint8_t*>(ptr);
    while (length-- > 0) {
        *cursor++ = 0;
    }
    std::atomic_signal_fence(std::memory_order_seq_cst);
}

// Owned byte buffer whose contents are zeroed on explicit wipe() and on
// destruction. Move-only; shared ownership is provided by
// std::shared_ptr<SecureBuffer> for CW leases handed to the session layer.
class SecureBuffer {
public:
    SecureBuffer() = default;

    SecureBuffer(const std::uint8_t* data, std::size_t length) {
        assign(data, length);
    }

    explicit SecureBuffer(const Bytes& data) {
        assign(data.empty() ? nullptr : data.data(), data.size());
    }

    ~SecureBuffer() {
        wipe();
    }

    SecureBuffer(const SecureBuffer&) = delete;
    SecureBuffer& operator=(const SecureBuffer&) = delete;

    SecureBuffer(SecureBuffer&& other) noexcept
        : bytes_(std::move(other.bytes_)), wiped_(other.wiped_) {
        other.wiped_ = true;
    }

    SecureBuffer& operator=(SecureBuffer&& other) noexcept {
        if (this != &other) {
            wipe();
            bytes_ = std::move(other.bytes_);
            wiped_ = other.wiped_;
            other.wiped_ = true;
        }
        return *this;
    }

    void assign(const std::uint8_t* data, std::size_t length) {
        wipe();
        bytes_.clear();
        if (length > 0 && data != nullptr) {
            bytes_.assign(data, data + length);
        }
        wiped_ = false;
    }

    // Zero the held bytes but keep the storage size observable for audit/test
    // code that holds a lease on the same object.
    void wipe() noexcept {
        if (!bytes_.empty()) {
            secure_memzero(bytes_.data(), bytes_.size());
        }
        wiped_ = true;
    }

    const std::uint8_t* data() const noexcept {
        return bytes_.data();
    }

    std::uint8_t* data() noexcept {
        return bytes_.data();
    }

    std::size_t size() const noexcept {
        return bytes_.size();
    }

    bool empty() const noexcept {
        return bytes_.empty();
    }

    bool wiped() const noexcept {
        return wiped_;
    }

    bool allZero() const noexcept {
        for (std::uint8_t byte : bytes_) {
            if (byte != 0) {
                return false;
            }
        }
        return true;
    }

private:
    Bytes bytes_;
    bool wiped_ = false;
};

}  // namespace simcrypt
