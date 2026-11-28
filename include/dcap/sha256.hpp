#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace dcap {

using Sha256Digest = std::array<std::uint8_t, 32>;

class Sha256 final {
public:
    Sha256() noexcept;

    void update(const std::uint8_t* data, std::size_t size) noexcept;
    Sha256Digest finalize() noexcept;

    static Sha256Digest hash(const std::uint8_t* data, std::size_t size) noexcept;

private:
    void transform(const std::uint8_t block[64]) noexcept;
    void update_length(std::uint64_t byte_count) noexcept;

    std::array<std::uint32_t, 8> state_;
    std::array<std::uint8_t, 64> buffer_;
    std::size_t buffer_size_;
    std::uint64_t total_size_;
};

} // namespace dcap
