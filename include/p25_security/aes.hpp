#pragma once

#include "p25_security/common.hpp"

namespace p25sec {

class AesCore {
public:
    AesCore(const Byte* key, std::size_t key_size);

    void encrypt_block(const Byte input[16], Byte output[16]) const;
    AesBlock encrypt_block(const AesBlock& input) const;

    int round_count() const noexcept { return rounds_; }

private:
    std::array<std::uint32_t, 60> round_keys_{};
    int rounds_ = 0;
};

Bytes aes128_cbc_mac(const Aes128Key& key, const Byte* message, std::size_t length);
Bytes aes128_cbc_mac(const Aes128Key& key, const Bytes& message);

std::uint32_t mac_to_res1(const Bytes& mac) noexcept;
std::uint32_t mac_to_res1(const AesBlock& mac) noexcept;

AesBlock mi_to_iv(const Mi& mi) noexcept;

class Aes256OfbStream {
public:
    Aes256OfbStream(const Aes256Key& key, const Mi& mi, std::size_t discarded_leading_blocks = 1);

    Bytes generate_keystream(std::size_t length);
    void apply(const Byte* input, Byte* output, std::size_t length);
    Bytes apply(const Bytes& input);

    const AesBlock& feedback() const noexcept { return feedback_; }

private:
    AesCore cipher_;
    AesBlock feedback_{};
    AesBlock keystream_block_{};
    std::size_t keystream_position_ = 16;
};

Bytes aes256_ofb_crypt(const Aes256Key& key, const Mi& mi, const Byte* input,
                       std::size_t length, std::size_t discarded_leading_blocks = 1);
Bytes aes256_ofb_crypt(const Aes256Key& key, const Mi& mi, const Bytes& input,
                       std::size_t discarded_leading_blocks = 1);

} // namespace p25sec
