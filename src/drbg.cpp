#include "uwb_sts/drbg.h"

#include "uwb_sts/codec.h"

#include <algorithm>

namespace uwb_sts {

AesBlock makeStsCounterBlock(const VUpper& v_upper, std::uint32_t v_lower) {
    AesBlock block{};
    std::copy(v_upper.begin(), v_upper.end(), block.begin());
    beStore32(block.data() + kStsVUpperBytes, v_lower);
    return block;
}

namespace {

void incrementFull128(AesBlock& counter) {
    for (int i = 15; i >= 0; --i) {
        std::uint8_t& byte = counter[static_cast<std::size_t>(i)];
        ++byte;
        if (byte != 0) {
            break;
        }
    }
}

void incrementLow32(AesBlock& counter) {
    const std::uint32_t next = beLoad32(counter.data() + kStsVUpperBytes) + 1u;
    beStore32(counter.data() + kStsVUpperBytes, next);
}

} // namespace

AesCtrDrbg::AesCtrDrbg(const Aes128Key& key, const AesBlock& initial_counter, CounterMode mode)
    : cipher_(key), counter_(initial_counter), mode_(mode) {}

AesBlock AesCtrDrbg::nextKeystreamBlock() {
    const AesBlock keystream = cipher_.encryptBlock(counter_);
    if (mode_ == CounterMode::Full128) {
        incrementFull128(counter_);
    } else {
        incrementLow32(counter_);
    }
    return keystream;
}

void AesCtrDrbg::generate(std::uint8_t* out, std::size_t length) {
    std::size_t offset = 0;
    while (offset + kAes128BlockSize <= length) {
        const AesBlock block = nextKeystreamBlock();
        std::copy(block.begin(), block.end(), out + offset);
        offset += kAes128BlockSize;
    }
    if (offset < length) {
        const AesBlock block = nextKeystreamBlock();
        const std::size_t tail = length - offset;
        std::copy(block.begin(), block.begin() + static_cast<std::ptrdiff_t>(tail), out + offset);
    }
}

std::vector<std::uint8_t> AesCtrDrbg::generate(std::size_t length) {
    std::vector<std::uint8_t> out(length);
    if (length > 0) {
        generate(out.data(), length);
    }
    return out;
}

AesBlock deriveStsBlock(const Aes128Key& session_key, const VUpper& v_upper,
                        std::uint32_t v_lower) {
    const Aes128 cipher(session_key);
    return cipher.encryptBlock(makeStsCounterBlock(v_upper, v_lower));
}

std::vector<std::uint8_t> deriveStsStream(const Aes128Key& session_key,
                                          const VUpper& v_upper,
                                          std::uint32_t v_lower_start,
                                          std::size_t block_count) {
    std::vector<std::uint8_t> stream;
    stream.resize(block_count * kAes128BlockSize);
    if (block_count == 0) {
        return stream;
    }
    AesCtrDrbg drbg(session_key, makeStsCounterBlock(v_upper, v_lower_start),
                    CounterMode::Low32Word);
    for (std::size_t block = 0; block < block_count; ++block) {
        const AesBlock sts_block = drbg.nextKeystreamBlock();
        std::copy(sts_block.begin(), sts_block.end(),
                  stream.begin() + static_cast<std::ptrdiff_t>(block * kAes128BlockSize));
    }
    return stream;
}

} // namespace uwb_sts
