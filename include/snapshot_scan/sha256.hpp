#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ss {

// Streaming SHA-256 (FIPS 180-4) using only the C++ standard library.
// Used to build stable content references for regular-file records.
class Sha256 {
public:
    static constexpr std::size_t kDigestSize = 32;
    static constexpr std::size_t kBlockSize = 64;

    Sha256();

    void update(const std::uint8_t* data, std::size_t length);
    void update(std::string_view data);
    void update(const std::vector<std::uint8_t>& data);

    // Finalize and return the raw 32-byte digest. The object is reset so it
    // can be reused.
    std::vector<std::uint8_t> digest();

    // One-shot lowercase hex digest helpers.
    static std::string hex(std::string_view data);
    static std::string hex(const std::vector<std::uint8_t>& data);
    static std::string hexDigest(const std::vector<std::uint8_t>& digest);

private:
    void processBlock(const std::uint8_t* block);

    std::uint32_t state_[8]{};
    std::uint64_t bit_length_ = 0;
    std::uint8_t buffer_[kBlockSize]{};
    std::size_t buffer_length_ = 0;
};

} // namespace ss
