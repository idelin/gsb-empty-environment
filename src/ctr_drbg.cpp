#include "s2/ctr_drbg.hpp"

#include <algorithm>
#include <cstring>

namespace s2 {

namespace {

constexpr std::uint64_t kReseedInterval = 1ULL << 48;

}  // namespace

void CtrDrbgAes128::incrementValue() {
    for (int index = 15; index >= 0; --index) {
        state_.value[index] = static_cast<Byte>(state_.value[index] + 1);
        if (state_.value[index] != 0) {
            break;
        }
    }
}

void CtrDrbgAes128::update(ByteSpan provided_data) {
    Aes128Cipher cipher(state_.key);
    ByteVector temp;
    temp.resize(kSeedLength);
    for (std::size_t block = 0; block < 2; ++block) {
        incrementValue();
        AesBlock output;
        cipher.encryptBlock(state_.value, output);
        std::memcpy(temp.data() + block * 16, output.data(), 16);
    }

    Aes128Key next_key;
    AesBlock next_value;
    std::memcpy(next_key.data(), temp.data(), 16);
    std::memcpy(next_value.data(), temp.data() + 16, 16);

    if (provided_data.size() >= kSeedLength) {
        for (std::size_t index = 0; index < 16; ++index) {
            next_key[index] = static_cast<Byte>(next_key[index] ^ provided_data[index]);
            next_value[index] =
                static_cast<Byte>(next_value[index] ^ provided_data[16 + index]);
        }
    }

    state_.key = next_key;
    state_.value = next_value;
}

S2Status CtrDrbgAes128::instantiate(ByteSpan seed_material) {
    if (seed_material.size() < kSeedLength) {
        return S2Status::InvalidArgument;
    }
    state_ = State{};
    update(seed_material.subspan(0, kSeedLength));
    state_.reseed_counter = 1;
    state_.instantiated = true;
    return S2Status::Ok;
}

S2Status CtrDrbgAes128::reseed(ByteSpan seed_material) {
    if (!state_.instantiated || seed_material.size() < kSeedLength) {
        return S2Status::InvalidArgument;
    }
    update(seed_material.subspan(0, kSeedLength));
    state_.reseed_counter = 1;
    return S2Status::Ok;
}

S2Status CtrDrbgAes128::generateWithState(Byte* output, std::size_t length) {
    if (!state_.instantiated) {
        return S2Status::DrbgFailure;
    }
    if (state_.reseed_counter > kReseedInterval) {
        return S2Status::DrbgFailure;
    }

    Aes128Cipher cipher(state_.key);
    std::size_t offset = 0;
    while (offset < length) {
        incrementValue();
        AesBlock block;
        cipher.encryptBlock(state_.value, block);
        std::size_t chunk = std::min<std::size_t>(16, length - offset);
        std::memcpy(output + offset, block.data(), chunk);
        offset += chunk;
    }

    update({});
    ++state_.reseed_counter;
    return S2Status::Ok;
}

S2Status CtrDrbgAes128::generate(Byte* output, std::size_t length,
                                ByteSpan additional_input) {
    if (output == nullptr && length != 0) {
        return S2Status::InvalidArgument;
    }
    if (!additional_input.empty()) {
        if (additional_input.size() < kSeedLength) {
            ByteVector padded(kSeedLength, 0);
            std::memcpy(padded.data(), additional_input.data(), additional_input.size());
            update(ByteSpan(padded));
        } else {
            update(additional_input.subspan(0, kSeedLength));
        }
    }
    return generateWithState(output, length);
}

ByteVector CtrDrbgAes128::generate(std::size_t length) {
    ByteVector output(length);
    if (generate(output.data(), length) != S2Status::Ok) {
        output.clear();
    }
    return output;
}

std::array<Byte, 13> CtrDrbgAes128::generateNonce13() {
    std::array<Byte, 13> nonce{};
    S2Status status = generate(nonce.data(), nonce.size());
    if (status != S2Status::Ok) {
        nonce.fill(0);
    }
    return nonce;
}

}  // namespace s2
