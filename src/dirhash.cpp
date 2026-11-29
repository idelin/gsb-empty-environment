#include "ext4_htree_audit/dirhash.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace ext4_htree_audit {
namespace {

constexpr std::uint32_t kTeaDelta = 0x9e3779b9U;

void str2hashbuf_signed(std::string_view text,
                        std::array<std::uint32_t, 4>& output) noexcept {
    std::uint32_t length = static_cast<std::uint32_t>(text.size());
    const std::uint32_t pad = length | (length << 8U);
    const std::uint32_t repeated_pad = pad | (pad << 16U);
    std::uint32_t value = repeated_pad;
    int remaining = 4;
    std::size_t word = 0U;
    std::size_t index = 0;

    const std::size_t limit =
        text.size() < 16U ? text.size() : static_cast<std::size_t>(16U);
    for (; index < limit; ++index) {
        if ((index % 4U) == 0U) {
            value = repeated_pad;
        }
        const auto byte_value = static_cast<std::uint32_t>(
            static_cast<std::int32_t>(
                static_cast<signed char>(text[index])));
        value = byte_value + (value << 8U);
        if ((index % 4U) == 3U) {
            output[word] = value;
            ++word;
            value = repeated_pad;
            --remaining;
        }
    }

    --remaining;
    if (remaining >= 0) {
        output[word] = value;
        ++word;
    }
    while (--remaining >= 0) {
        output[word] = repeated_pad;
        ++word;
    }
}

void tea_transform(std::array<std::uint32_t, 4>& buffer,
                   const std::array<std::uint32_t, 4>& input) noexcept {
    std::uint32_t sum = 0;
    std::uint32_t b0 = buffer[0];
    std::uint32_t b1 = buffer[1];
    const std::uint32_t a = input[0];
    const std::uint32_t b = input[1];
    const std::uint32_t c = input[2];
    const std::uint32_t d = input[3];
    int rounds = 16;

    do {
        sum += kTeaDelta;
        b0 += ((b1 << 4U) + a) ^ (b1 + sum) ^ ((b1 >> 5U) + b);
        b1 += ((b0 << 4U) + c) ^ (b0 + sum) ^ ((b0 >> 5U) + d);
    } while (--rounds != 0);

    buffer[0] += b0;
    buffer[1] += b1;
}

}  // namespace

DirectoryHash dir_hash_tea(std::string_view name,
                           const HashSeed& seed) noexcept {
    std::array<std::uint32_t, 4> buffer = seed;
    std::array<std::uint32_t, 4> input{};

    std::size_t offset = 0;
    while (offset < name.size()) {
        str2hashbuf_signed(name.substr(offset), input);
        tea_transform(buffer, input);
        offset += 16U;
    }

    return DirectoryHash{buffer[0] & ~1U, buffer[1]};
}

std::uint32_t dir_hash_tea_major(std::string_view name,
                                 const HashSeed& seed) noexcept {
    return dir_hash_tea(name, seed).hash;
}

}  // namespace ext4_htree_audit
