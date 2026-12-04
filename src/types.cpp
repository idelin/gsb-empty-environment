#include "eapfast/types.hpp"

#include "eapfast/crypto.hpp"

#include <algorithm>
#include <chrono>
#include <random>

namespace eapfast {

std::uint16_t read_u16_be(ByteSpan value) {
    if (value.size() < 2) {
        throw Error(ErrorCode::malformed_tlv, "two-byte field is truncated");
    }
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(value.data()[0]) << 8U) |
        static_cast<std::uint16_t>(value.data()[1]));
}

std::uint32_t read_u32_be(ByteSpan value) {
    if (value.size() < 4) {
        throw Error(ErrorCode::malformed_tlv, "four-byte field is truncated");
    }
    return (static_cast<std::uint32_t>(value.data()[0]) << 24U) |
           (static_cast<std::uint32_t>(value.data()[1]) << 16U) |
           (static_cast<std::uint32_t>(value.data()[2]) << 8U) |
           static_cast<std::uint32_t>(value.data()[3]);
}

void append_u16_be(Bytes& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 8U));
    out.push_back(static_cast<std::uint8_t>(value & 0xffU));
}

void append_u32_be(Bytes& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xffU));
    out.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xffU));
    out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffU));
    out.push_back(static_cast<std::uint8_t>(value & 0xffU));
}

bool constant_time_equal(ByteSpan left, ByteSpan right) noexcept {
    if (left.size() != right.size()) {
        return false;
    }

    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < left.size(); ++i) {
        difference |= static_cast<std::uint8_t>(left.data()[i] ^ right.data()[i]);
    }
    return difference == 0;
}

Bytes concat(std::initializer_list<ByteSpan> parts) {
    std::size_t total = 0;
    for (const auto part : parts) {
        total += part.size();
    }

    Bytes result;
    result.reserve(total);
    for (const auto part : parts) {
        if (!part.empty()) {
            result.insert(result.end(), part.data(), part.data() + part.size());
        }
    }
    return result;
}

void secure_wipe(Bytes& value) noexcept {
    volatile std::uint8_t* data =
        reinterpret_cast<volatile std::uint8_t*>(value.data());
    for (std::size_t i = 0; i < value.size(); ++i) {
        data[i] = 0;
    }
    value.clear();
    value.shrink_to_fit();
}

Bytes random_bytes(std::size_t size) {
    if (size == 0) {
        return {};
    }

    std::random_device device;
    std::seed_seq seed{
        device(), device(), device(), device(),
        static_cast<unsigned int>(
            std::chrono::high_resolution_clock::now().time_since_epoch().count())};

    std::array<std::uint32_t, 8> seed_words{};
    seed.generate(seed_words.begin(), seed_words.end());
    Bytes seed_bytes;
    seed_bytes.reserve(seed_words.size() * 4);
    for (const std::uint32_t word : seed_words) {
        seed_bytes.push_back(static_cast<std::uint8_t>(word >> 24U));
        seed_bytes.push_back(static_cast<std::uint8_t>(word >> 16U));
        seed_bytes.push_back(static_cast<std::uint8_t>(word >> 8U));
        seed_bytes.push_back(static_cast<std::uint8_t>(word));
    }

    Bytes output;
    output.reserve(size);
    std::uint16_t counter = 0;
    while (output.size() < size) {
        const Bytes length_bytes = {static_cast<std::uint8_t>(counter >> 8U),
                                    static_cast<std::uint8_t>(counter)};
        const Bytes block = crypto::hmac_sha256(
            seed_bytes,
            concat({ByteSpan("EAP-FAST random"), ByteSpan(length_bytes)}));
        const std::size_t take = std::min(block.size(), size - output.size());
        output.insert(output.end(), block.begin(),
                      block.begin() +
                          static_cast<Bytes::difference_type>(take));
        ++counter;
    }

    secure_wipe(seed_bytes);
    return output;
}

}  // namespace eapfast
