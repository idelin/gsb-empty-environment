#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "shim6/bytes.hpp"

namespace shim6 {

class Sha256 {
public:
    static constexpr std::size_t kDigestSize = 32;
    static constexpr std::size_t kBlockSize = 64;

    Sha256();

    void update(const std::uint8_t* data, std::size_t length);
    void update(const Bytes& data);

    std::array<std::uint8_t, kDigestSize> finalize();

    static std::array<std::uint8_t, kDigestSize> hash(const std::uint8_t* data,
                                                       std::size_t length);
    static std::array<std::uint8_t, kDigestSize> hash(const Bytes& data);
    static Bytes hashBytes(const Bytes& data);

private:
    void compress(const std::uint8_t* block);

    std::array<std::uint32_t, 8> state_{};
    std::array<std::uint8_t, kBlockSize> buffer_{};
    std::uint64_t total_length_ = 0;
    std::size_t buffer_length_ = 0;
    bool finalized_ = false;
};

using Sha256Digest = std::array<std::uint8_t, Sha256::kDigestSize>;

} // namespace shim6
