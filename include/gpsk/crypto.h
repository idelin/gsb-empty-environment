#ifndef GPSK_CRYPTO_H
#define GPSK_CRYPTO_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace gpsk {

constexpr std::size_t kAesBlockSize = 16;

using AesKey128 = std::array<std::uint8_t, 16>;
using Bytes = std::vector<std::uint8_t>;

class Aes128 {
public:
    explicit Aes128(const std::uint8_t key[16]);
    explicit Aes128(const AesKey128& key);
    ~Aes128();

    void encrypt_block(const std::uint8_t in[16], std::uint8_t out[16]) const;
    void decrypt_block(const std::uint8_t in[16], std::uint8_t out[16]) const;

private:
    std::array<std::uint8_t, 176> round_keys_{};
};

void aes128_encrypt_block(const std::uint8_t key[16],
                          const std::uint8_t in[16],
                          std::uint8_t out[16]);

void aes128_decrypt_block(const std::uint8_t key[16],
                          const std::uint8_t in[16],
                          std::uint8_t out[16]);

void aes_cmac_128(const std::uint8_t key[16],
                  const std::uint8_t* message,
                  std::size_t message_len,
                  std::uint8_t out[16]);

void aes_cmac_128(const Aes128& aes,
                  const std::uint8_t* message,
                  std::size_t message_len,
                  std::uint8_t out[16]);

Bytes gkdf_128(const std::uint8_t key[16],
               const std::uint8_t* seed,
               std::size_t seed_len,
               std::size_t out_len);

bool constant_time_equal(const std::uint8_t* a,
                         const std::uint8_t* b,
                         std::size_t len) noexcept;

void secure_zero(void* data, std::size_t len) noexcept;

} // namespace gpsk

#endif
