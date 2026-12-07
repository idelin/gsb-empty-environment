#pragma once

#include "uwb_sts/aes128.h"

#include <cstddef>
#include <cstdint>
#include <array>
#include <vector>

namespace uwb_sts {

constexpr std::size_t kStsVUpperBytes = 12; // 96-bit static prefix V_upper
constexpr std::size_t kStsVLowerBytes = 4;  // 32-bit frame counter V_lower

using VUpper = std::array<std::uint8_t, kStsVUpperBytes>;

// Counter increment policy for the AES-128-CTR DRBG.
enum class CounterMode {
    Full128,    // increment the whole 128-bit counter big-endian (generic CTR)
    Low32Word,  // increment only V_lower (low 32 bits); V_upper stays fixed (STS)
};

// Build V = V_upper(96 bit) || V_lower(32 bit, big-endian).
AesBlock makeStsCounterBlock(const VUpper& v_upper, std::uint32_t v_lower);

// AES-128-CTR deterministic random bit generator. Every keystream block is
// AES-128-Encrypt(K, counter); the counter advances per CounterMode.
class AesCtrDrbg {
public:
    AesCtrDrbg(const Aes128Key& key, const AesBlock& initial_counter, CounterMode mode);

    // Produce the next 128-bit keystream block and advance the counter.
    AesBlock nextKeystreamBlock();

    // Generate `length` keystream bytes (any length).
    void generate(std::uint8_t* out, std::size_t length);
    std::vector<std::uint8_t> generate(std::size_t length);

    const AesBlock& counter() const noexcept { return counter_; }

private:
    Aes128 cipher_;
    AesBlock counter_;
    CounterMode mode_;
};

// Derive a single 128-bit STS block: AES-128(K_session, V_upper || BE32(V_lower)).
AesBlock deriveStsBlock(const Aes128Key& session_key, const VUpper& v_upper,
                        std::uint32_t v_lower);

// Derive `block_count` consecutive 128-bit STS blocks for one frame. Block i
// uses V_lower + i (32-bit wrap arithmetic); the frame-level counter lock in
// PeerState rejects spans that would wrap the 32-bit word.
std::vector<std::uint8_t> deriveStsStream(const Aes128Key& session_key,
                                          const VUpper& v_upper,
                                          std::uint32_t v_lower_start,
                                          std::size_t block_count);

} // namespace uwb_sts
