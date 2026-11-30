#ifndef DNSSEC_SHA1_HPP
#define DNSSEC_SHA1_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace dnssec {

using Sha1Digest = std::array<std::uint8_t, 20>;

// Streaming, allocation-light SHA-1 implementation (FIPS 180-4) written in
// pure C++17.  It is used both for the NSEC3 iterative hash and by tests.
class Sha1 {
public:
    Sha1() noexcept;

    void reset() noexcept;
    void update(const std::uint8_t* data, std::size_t length) noexcept;
    void update(const std::vector<std::uint8_t>& data) noexcept;
    Sha1Digest finish() noexcept;

    // One-shot helper used by NSEC3.  Equivalent to update() then finish().
    static Sha1Digest hash(const std::uint8_t* data, std::size_t length) noexcept;
    static Sha1Digest hash(const std::vector<std::uint8_t>& data) noexcept;

private:
    void compress(const std::uint8_t block[64]) noexcept;

    std::array<std::uint32_t, 5> state_{};
    std::array<std::uint8_t, 64> buffer_{};
    std::uint64_t bit_length_ = 0;
    std::size_t buffer_used_ = 0;
};

}  // namespace dnssec

#endif  // DNSSEC_SHA1_HPP
