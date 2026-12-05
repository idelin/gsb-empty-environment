#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace sdls {

constexpr std::size_t kAesBlockSize = 16;
constexpr std::size_t kAes128KeySize = 16;
constexpr std::size_t kGcmIvSize = 12;
constexpr std::size_t kGcmTagSize = 16;
constexpr std::size_t kCmacSize = 16;

using Aes128Key = std::array<std::uint8_t, kAes128KeySize>;
using GcmIv = std::array<std::uint8_t, kGcmIvSize>;
using AuthTag = std::array<std::uint8_t, kGcmTagSize>;

void secureZero(void* data, std::size_t size) noexcept;
bool constantTimeEqual(const void* lhs, const void* rhs, std::size_t size) noexcept;

class Aes128 {
public:
    Aes128() = default;
    explicit Aes128(const Aes128Key& key);
    ~Aes128();

    Aes128(const Aes128&) = delete;
    Aes128& operator=(const Aes128&) = delete;

    void setKey(const Aes128Key& key);
    void encryptBlock(const std::uint8_t input[kAesBlockSize],
                      std::uint8_t output[kAesBlockSize]) const;
    void decryptBlock(const std::uint8_t input[kAesBlockSize],
                      std::uint8_t output[kAesBlockSize]) const;
    void clear() noexcept;

private:
    std::array<std::uint32_t, 44> round_keys_{};
    bool has_key_ = false;
};

class Aes128Gcm {
public:
    static bool encrypt(const Aes128Key& key,
                        const GcmIv& iv,
                        const std::uint8_t* aad,
                        std::size_t aad_size,
                        const std::uint8_t* plaintext,
                        std::size_t plaintext_size,
                        std::vector<std::uint8_t>& ciphertext,
                        AuthTag& tag);

    static bool decrypt(const Aes128Key& key,
                        const GcmIv& iv,
                        const std::uint8_t* aad,
                        std::size_t aad_size,
                        const std::uint8_t* ciphertext,
                        std::size_t ciphertext_size,
                        const AuthTag& expected_tag,
                        std::vector<std::uint8_t>& plaintext);
};

class Aes128Cmac {
public:
    static void compute(const Aes128Key& key,
                        const std::uint8_t* data,
                        std::size_t data_size,
                        AuthTag& tag);
};

} // namespace sdls
