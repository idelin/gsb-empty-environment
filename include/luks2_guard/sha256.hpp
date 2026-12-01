#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace luks2guard {

// Streaming, dependency-free SHA-256 (FIPS 180-4).
//
// The implementation is pure C++17 with no external linkage dependencies and
// is safe to use from a volume-management service that must not pull in
// OpenSSL just to verify LUKS2 metadata checksums.
class Sha256 {
public:
    Sha256() noexcept;

    void reset() noexcept;
    void update(const std::uint8_t* data, std::size_t length) noexcept;
    void update(const std::vector<std::uint8_t>& data) noexcept;
    void update(const std::string& data) noexcept;

    // Finalizes the digest. The object is reset after this call.
    std::array<std::uint8_t, 32> finalize() noexcept;

private:
    void processBlock(const std::uint8_t* block) noexcept;

    std::array<std::uint32_t, 8> state_{};
    std::uint64_t bit_length_ = 0;
    std::array<std::uint8_t, 64> buffer_{};
    std::size_t buffer_length_ = 0;
};

// One-shot SHA-256 over a contiguous buffer.
std::array<std::uint8_t, 32> sha256(const std::uint8_t* data, std::size_t length) noexcept;
std::array<std::uint8_t, 32> sha256Bytes(const std::vector<std::uint8_t>& data) noexcept;
std::array<std::uint8_t, 32> sha256String(const std::string& data) noexcept;

// Constant-time byte comparison. Returns true iff all n bytes are equal.
// The comparison runs over a fixed number of iterations independent of the
// contents (length itself is part of the contract).
bool constantTimeEqual(const std::uint8_t* left, const std::uint8_t* right,
                        std::size_t length) noexcept;

} // namespace luks2guard
