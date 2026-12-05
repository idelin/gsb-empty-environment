#ifndef SOMEIPSEC_SHA256_HPP
#define SOMEIPSEC_SHA256_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "someipsec/types.hpp"

namespace someipsec {

using Sha256Digest = std::array<Byte, 32>;

// Streaming SHA-256. State is kept in 32-bit words and all padding length
// arithmetic is performed in 64-bit to avoid overflow on long streams.
class Sha256 {
public:
    Sha256() noexcept;

    void update(const Byte* data, std::size_t size) noexcept;
    void update(const std::vector<Byte>& data) noexcept {
        update(data.data(), data.size());
    }

    Sha256Digest finish() noexcept;

    static Sha256Digest hash(const Byte* data, std::size_t size) noexcept;
    static Sha256Digest hash(const std::vector<Byte>& data) noexcept {
        return hash(data.data(), data.size());
    }

private:
    void compress(const Byte block[64]) noexcept;

    std::array<std::uint32_t, 8> state_;
    std::array<Byte, 64> buffer_;
    std::size_t buffered_;
    std::uint64_t totalLength_;
    bool finished_;
};

}  // namespace someipsec

#endif
