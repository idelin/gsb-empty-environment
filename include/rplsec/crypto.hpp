#pragma once

#include "rplsec/error.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace rplsec {

using Aes128Key = std::array<std::uint8_t, 16>;
using Mic128 = std::array<std::uint8_t, 16>;

class Aes128 {
public:
    static constexpr std::size_t kBlockSize = 16;

    explicit Aes128(const Aes128Key& key);

    void encryptBlock(const std::uint8_t input[kBlockSize],
                      std::uint8_t output[kBlockSize]) const noexcept;

private:
    std::array<std::uint32_t, 44> roundKeys_{};
};

bool constantTimeEqual(const std::uint8_t* lhs, const std::uint8_t* rhs,
                       std::size_t length) noexcept;

namespace ccm {

// Implements AES-128-CCM as specified by RFC 3610. Nonce lengths 7..13 and
// MIC lengths 4, 8, and 16 bytes are accepted.
bool seal(const Aes128Key& key, const std::uint8_t* nonce,
          std::size_t nonceLength, const std::uint8_t* aad,
          std::size_t aadLength, const std::uint8_t* plaintext,
          std::size_t plaintextLength, std::size_t micLength,
          std::vector<std::uint8_t>& ciphertext, Mic128& mic,
          ErrorCode& error);

bool open(const Aes128Key& key, const std::uint8_t* nonce,
          std::size_t nonceLength, const std::uint8_t* aad,
          std::size_t aadLength, const std::uint8_t* ciphertext,
          std::size_t ciphertextLength, const std::uint8_t* expectedMic,
          std::size_t micLength, std::vector<std::uint8_t>& plaintext,
          ErrorCode& error);

// Authentication-only variant used by RPL MAC-only security levels.
bool authenticate(const Aes128Key& key, const std::uint8_t* nonce,
                  std::size_t nonceLength, const std::uint8_t* aad,
                  std::size_t aadLength, const std::uint8_t* plaintext,
                  std::size_t plaintextLength, std::size_t micLength,
                  Mic128& mic, ErrorCode& error);

bool verify(const Aes128Key& key, const std::uint8_t* nonce,
            std::size_t nonceLength, const std::uint8_t* aad,
            std::size_t aadLength, const std::uint8_t* plaintext,
            std::size_t plaintextLength, const std::uint8_t* expectedMic,
            std::size_t micLength, ErrorCode& error);

} // namespace ccm
} // namespace rplsec
