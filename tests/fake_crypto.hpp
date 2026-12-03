#pragma once

#include "pace/pace.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace pace_test {

// Reference cryptographic provider used by the self-contained test suite.
// It contains compact, dependency-free implementations of:
//   - SHA-256 (FIPS 180-4)
//   - AES-128/192/256-CBC (FIPS 197)
//   - AES-CMAC (RFC 4493)
//   - secp256r1 / P-256 point arithmetic (SEC1 uncompressed points)
//   - a deterministic xorshift RNG with optional scripted scalar chunks
//
// The PACE library only ever sees the pace::CryptoCallbacks vtable, so the
// end-to-end tests exercise the real protocol against real primitives.
class TestCrypto {
public:
    TestCrypto();

    pace::CryptoCallbacks callbacks();

    // Direct primitive entry points (also used by KATs and the PICC oracle).
    void sha256(const std::uint8_t* data, std::size_t length,
                 std::uint8_t out[32]);
    bool aes_cbc_encrypt(const std::uint8_t* key, std::size_t key_length,
                          const std::uint8_t iv[16],
                          const std::uint8_t* input, std::size_t length,
                          std::uint8_t* output);
    bool aes_cbc_decrypt(const std::uint8_t* key, std::size_t key_length,
                          const std::uint8_t iv[16],
                          const std::uint8_t* input, std::size_t length,
                          std::uint8_t* output);
    void cmac(const std::uint8_t* key, std::size_t key_length,
              const std::uint8_t* message, std::size_t message_length,
              std::uint8_t out[16]);
    void random_bytes(std::uint8_t* output, std::size_t length);

    // secp256r1 callback-compatible operations.
    bool point_check(const std::uint8_t* point, std::size_t length);
    bool point_mul(const std::uint8_t* scalar, std::size_t scalar_length,
                   const std::uint8_t* base, std::size_t base_length,
                   std::uint8_t* output, std::size_t capacity,
                   std::size_t* output_length);
    bool point_add(const std::uint8_t* a, std::size_t a_length,
                   const std::uint8_t* b, std::size_t b_length,
                   std::uint8_t* output, std::size_t capacity,
                   std::size_t* output_length);

    // Convenience wrappers returning SEC1 encoded points.
    pace::Bytes multiply(const pace::Bytes& scalar,
                         const pace::Bytes& base = pace::Bytes());
    pace::Bytes add_points(const pace::Bytes& a, const pace::Bytes& b);
    pace::Bytes random_scalar32();

    // Queue an exact-length chunk that the next random_bytes(len==chunk.size())
    // call returns verbatim (used to force a known PCD mapping scalar).
    void queue_scripted_random(pace::Bytes chunk);
    void reset_rng(std::uint64_t seed);

    static pace::Bytes generator_point();

private:
    std::uint64_t rng_state_;
    std::vector<pace::Bytes> scripted_chunks_;
    std::size_t script_index_ = 0;
};

}  // namespace pace_test
