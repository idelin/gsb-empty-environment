#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "ciplus/error.h"

namespace ciplus::crypto {

using Block = std::array<std::uint8_t, 16>;
using Digest256 = std::array<std::uint8_t, 32>;
using Bytes = std::vector<std::uint8_t>;

void secure_zero(void* data, std::size_t size) noexcept;
void secure_zero(Bytes& data) noexcept;

template <typename T, std::size_t N>
void secure_zero(std::array<T, N>& data) noexcept {
  secure_zero(data.data(), data.size() * sizeof(T));
}

void aes128_encrypt_block(const Block& key, const Block& input,
                          Block& output) noexcept;
void aes128_decrypt_block(const Block& key, const Block& input,
                          Block& output) noexcept;

Status aes128_cbc_encrypt(const Block& key, const Block& iv,
                          const std::uint8_t* input, std::size_t size,
                          Bytes& output);
Status aes128_cbc_decrypt(const Block& key, const Block& iv,
                          const std::uint8_t* input, std::size_t size,
                          Bytes& output);

Block aes128_cmac(const Block& key, const std::uint8_t* data,
                  std::size_t size) noexcept;

Digest256 sha256(const std::uint8_t* data, std::size_t size) noexcept;

bool constant_time_equal(const std::uint8_t* lhs, const std::uint8_t* rhs,
                         std::size_t size) noexcept;

struct DerivedKeys {
  Block sek{};
  Block sak{};
};

Status derive_sac_keys(const Bytes& ks, const Bytes& akh,
                       const Block& n_host, const Block& n_cicam,
                       DerivedKeys& output);

}  // namespace ciplus::crypto
