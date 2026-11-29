#ifndef PCAPNG_AUDIT_SHA256_HPP
#define PCAPNG_AUDIT_SHA256_HPP

#include <cstddef>
#include <cstdint>

namespace pcapng_audit {

// Minimal, dependency-free FIPS 180-4 SHA-256 implementation.
// Safe to use on untrusted input: all length arithmetic is guarded.
class Sha256 {
public:
    Sha256() noexcept;

    void update(const uint8_t* data, size_t length) noexcept;

    // Writes exactly 32 bytes to digest. The instance is consumed and
    // must not be reused afterwards.
    void finish(uint8_t digest[32]) noexcept;

    // One-shot convenience helper.
    static void hash(const uint8_t* data, size_t length,
                     uint8_t digest[32]) noexcept;

    static constexpr size_t kDigestSize = 32;
    static constexpr size_t kBlockSize = 64;

private:
    void compress(const uint8_t block[kBlockSize]) noexcept;

    uint32_t state_[8];
    uint64_t bit_length_;
    uint8_t buffer_[kBlockSize];
    size_t buffer_length_;
};

}  // namespace pcapng_audit

#endif  // PCAPNG_AUDIT_SHA256_HPP
