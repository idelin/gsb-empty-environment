#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "protvirt/byte_io.hpp"

namespace protvirt {

inline constexpr std::size_t SHA512_DIGEST_SIZE = 64;
inline constexpr std::size_t SHA512_BLOCK_SIZE = 128;

// Streaming SHA-512 (FIPS 180-4), pure C++17, no external dependency.
// Produces a 64-byte digest.
class Sha512 {
public:
    static constexpr std::size_t DIGEST_SIZE = SHA512_DIGEST_SIZE;
    static constexpr std::size_t BLOCK_SIZE = SHA512_BLOCK_SIZE;

    Sha512();

    void reset();
    void update(const uint8_t* data, std::size_t length);
    void update(ByteSpan data) { update(data.data(), data.size()); }
    void update(const std::vector<uint8_t>& data) {
        update(data.data(), data.size());
    }

    void finalize(uint8_t digest[DIGEST_SIZE]);
    std::array<uint8_t, DIGEST_SIZE> finalize();

    static std::array<uint8_t, DIGEST_SIZE> hash(const uint8_t* data,
                                                  std::size_t length);
    static std::array<uint8_t, DIGEST_SIZE> hash(ByteSpan data);
    static std::array<uint8_t, DIGEST_SIZE> hash(const std::vector<uint8_t>& data);
    static std::string hex(const uint8_t* data, std::size_t length);

private:
    void compress(const uint8_t block[BLOCK_SIZE]);

    std::array<uint64_t, 8> state_{};
    uint64_t bit_length_ = 0;
    std::array<uint8_t, BLOCK_SIZE> buffer_{};
    std::size_t buffer_length_ = 0;
    bool finalized_ = false;
};

}  // namespace protvirt
