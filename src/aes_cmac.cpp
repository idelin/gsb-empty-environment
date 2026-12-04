#include "gsb/mesh/aes_cmac.hpp"

#include <cstring>

namespace gsb::mesh {

namespace {

void left_shift_one(AesBlock& block) noexcept {
    Byte carry = 0;
    for (std::size_t position = kAesBlockSize; position > 0; --position) {
        const std::size_t index = position - 1;
        Byte next_carry = static_cast<Byte>((block[index] >> 7) & 0x01u);
        block[index] =
            static_cast<Byte>((static_cast<unsigned>(block[index]) << 1) | carry);
        carry = next_carry;
    }
}

void xor_block(AesBlock& destination, const AesBlock& source) noexcept {
    for (std::size_t i = 0; i < kAesBlockSize; ++i) {
        destination[i] = static_cast<Byte>(destination[i] ^ source[i]);
    }
}

} // namespace

MeshStatus aes_ecb_block(const AesEcbCallback& aes,
                         const AesKey& key,
                         const AesBlock& input,
                         AesBlock& output) {
    if (!aes.valid()) {
        return MeshStatus::AesCallbackMissing;
    }
    aes.fn(key.data(), input.data(), output.data(), aes.user_data);
    return MeshStatus::Ok;
}

MeshStatus aes_cmac(const AesEcbCallback& aes,
                    const AesKey& key,
                    ByteSpan message,
                    AesBlock& mac) {
    if (!aes.valid()) {
        return MeshStatus::AesCallbackMissing;
    }

    AesBlock zero_key_block{};
    AesBlock subkey_base{};
    MeshStatus status = aes_ecb_block(aes, key, zero_key_block, subkey_base);
    if (status != MeshStatus::Ok) {
        return status;
    }

    AesBlock k1 = subkey_base;
    const Byte k1_overflow = static_cast<Byte>((k1[0] >> 7) & 0x01u);
    left_shift_one(k1);
    if (k1_overflow != 0) {
        k1[kAesBlockSize - 1] ^= 0x87u;
    }

    AesBlock k2 = k1;
    const Byte k2_overflow = static_cast<Byte>((k2[0] >> 7) & 0x01u);
    left_shift_one(k2);
    if (k2_overflow != 0) {
        k2[kAesBlockSize - 1] ^= 0x87u;
    }

    AesBlock chaining{};
    const std::size_t length = message.size();

    if (length == 0) {
        AesBlock last{};
        last[0] = 0x80u;
        xor_block(last, k2);
        xor_block(chaining, last);
        return aes_ecb_block(aes, key, chaining, mac);
    }

    const std::size_t full_blocks = length / kAesBlockSize;
    const std::size_t remainder = length % kAesBlockSize;

    // Process every complete block except the final block, which is handled
    // after subkey/padding selection.
    std::size_t processed = 0;
    for (std::size_t block = 0; block < full_blocks; ++block) {
        if (block == full_blocks - 1 && remainder == 0) {
            break;
        }
        AesBlock current{};
        std::memcpy(current.data(), message.data() + processed, kAesBlockSize);
        processed += kAesBlockSize;
        xor_block(chaining, current);
        status = aes_ecb_block(aes, key, chaining, chaining);
        if (status != MeshStatus::Ok) {
            return status;
        }
    }

    AesBlock last{};
    if (remainder == 0) {
        std::memcpy(last.data(), message.data() + (full_blocks - 1) * kAesBlockSize,
                    kAesBlockSize);
        xor_block(last, k1);
    } else {
        std::memcpy(last.data(), message.data() + full_blocks * kAesBlockSize, remainder);
        last[remainder] = 0x80u;
        xor_block(last, k2);
    }

    xor_block(chaining, last);
    return aes_ecb_block(aes, key, chaining, mac);
}

MeshStatus aes_cmac(const AesEcbCallback& aes,
                     const AesKey& key,
                     const Bytes& message,
                     AesBlock& mac) {
    return aes_cmac(aes, key, ByteSpan(message.data(), message.size()), mac);
}

} // namespace gsb::mesh
