#include "te_integrity/sha256.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <fstream>
#include <stdexcept>

namespace te_integrity {
namespace {

constexpr std::array<std::uint32_t, 64> kRoundConstants = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

inline std::uint32_t rotr(std::uint32_t value, std::uint32_t count) {
    return (value >> count) | (value << (32u - count));
}

inline std::uint32_t choose(std::uint32_t x, std::uint32_t y, std::uint32_t z) {
    return (x & y) ^ ((~x) & z);
}

inline std::uint32_t majority(std::uint32_t x, std::uint32_t y, std::uint32_t z) {
    return (x & y) ^ (x & z) ^ (y & z);
}

inline std::uint32_t big_sigma0(std::uint32_t value) {
    return rotr(value, 2) ^ rotr(value, 13) ^ rotr(value, 22);
}

inline std::uint32_t big_sigma1(std::uint32_t value) {
    return rotr(value, 6) ^ rotr(value, 11) ^ rotr(value, 25);
}

inline std::uint32_t small_sigma0(std::uint32_t value) {
    return rotr(value, 7) ^ rotr(value, 18) ^ (value >> 3);
}

inline std::uint32_t small_sigma1(std::uint32_t value) {
    return rotr(value, 17) ^ rotr(value, 19) ^ (value >> 10);
}

}

Sha256::Sha256() {
    reset();
}

void Sha256::reset() {
    state_ = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
              0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    buffer_.fill(0);
    buffer_size_ = 0;
    total_size_ = 0;
    finished_ = false;
}

void Sha256::transform(const std::uint8_t* block) {
    std::array<std::uint32_t, 64> schedule{};
    for (std::size_t index = 0; index < 16; ++index) {
        const std::size_t offset = index * 4;
        schedule[index] = (static_cast<std::uint32_t>(block[offset]) << 24u) |
                          (static_cast<std::uint32_t>(block[offset + 1]) << 16u) |
                          (static_cast<std::uint32_t>(block[offset + 2]) << 8u) |
                          static_cast<std::uint32_t>(block[offset + 3]);
    }
    for (std::size_t index = 16; index < 64; ++index) {
        schedule[index] = small_sigma1(schedule[index - 2]) + schedule[index - 7] +
                          small_sigma0(schedule[index - 15]) + schedule[index - 16];
    }

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    std::uint32_t f = state_[5];
    std::uint32_t g = state_[6];
    std::uint32_t h = state_[7];

    for (std::size_t index = 0; index < 64; ++index) {
        const std::uint32_t first = h + big_sigma1(e) + choose(e, f, g) +
                                    kRoundConstants[index] + schedule[index];
        const std::uint32_t second = big_sigma0(a) + majority(a, b, c);
        h = g;
        g = f;
        f = e;
        e = d + first;
        d = c;
        c = b;
        b = a;
        a = first + second;
    }

    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
}

void Sha256::update(const void* data, std::size_t size) {
    if (finished_) {
        throw std::logic_error("SHA-256 context has already been finalized");
    }
    if (size == 0) {
        return;
    }
    if (data == nullptr) {
        throw std::invalid_argument("SHA-256 input pointer is null");
    }

    const std::uint8_t* bytes = static_cast<const std::uint8_t*>(data);
    total_size_ += size;

    if (buffer_size_ != 0) {
        const std::size_t available = 64 - buffer_size_;
        const std::size_t take = std::min(available, size);
        std::memcpy(buffer_.data() + buffer_size_, bytes, take);
        buffer_size_ += take;
        bytes += take;
        size -= take;
        if (buffer_size_ == 64) {
            transform(buffer_.data());
            buffer_size_ = 0;
        }
    }

    while (size >= 64) {
        transform(bytes);
        bytes += 64;
        size -= 64;
    }

    if (size != 0) {
        std::memcpy(buffer_.data(), bytes, size);
        buffer_size_ = size;
    }
}

void Sha256::update(std::string_view data) {
    update(data.data(), data.size());
}

Sha256::Digest Sha256::finish() {
    if (finished_) {
        throw std::logic_error("SHA-256 context has already been finalized");
    }

    const std::uint64_t total_bits = total_size_ * 8u;
    buffer_[buffer_size_++] = 0x80u;

    if (buffer_size_ > 56) {
        while (buffer_size_ < 64) {
            buffer_[buffer_size_++] = 0;
        }
        transform(buffer_.data());
        buffer_size_ = 0;
    }

    while (buffer_size_ < 56) {
        buffer_[buffer_size_++] = 0;
    }
    for (std::size_t index = 0; index < 8; ++index) {
        buffer_[56 + index] =
            static_cast<std::uint8_t>(total_bits >> (56u - 8u * index));
    }
    transform(buffer_.data());

    Digest output{};
    for (std::size_t index = 0; index < state_.size(); ++index) {
        output[index * 4] = static_cast<std::uint8_t>(state_[index] >> 24u);
        output[index * 4 + 1] = static_cast<std::uint8_t>(state_[index] >> 16u);
        output[index * 4 + 2] = static_cast<std::uint8_t>(state_[index] >> 8u);
        output[index * 4 + 3] = static_cast<std::uint8_t>(state_[index]);
    }
    finished_ = true;
    return output;
}

std::string Sha256::finish_hex() {
    const Digest value = finish();
    constexpr const char* kHexDigits = "0123456789abcdef";
    std::string output;
    output.reserve(value.size() * 2);
    for (const std::uint8_t byte : value) {
        output.push_back(kHexDigits[byte >> 4u]);
        output.push_back(kHexDigits[byte & 0x0fu]);
    }
    return output;
}

Sha256::Digest Sha256::digest(const void* data, std::size_t size) {
    Sha256 context;
    context.update(data, size);
    return context.finish();
}

Sha256::Digest Sha256::digest(std::string_view data) {
    return digest(data.data(), data.size());
}

std::string Sha256::hex(const void* data, std::size_t size) {
    Sha256 context;
    context.update(data, size);
    return context.finish_hex();
}

std::string Sha256::hex(std::string_view data) {
    return hex(data.data(), data.size());
}

std::string sha256_hex(std::string_view data) {
    return Sha256::hex(data);
}

std::string sha256_file_hex(const std::string& path, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }

    std::ifstream input(path, std::ios::binary);
    if (!input) {
        if (error != nullptr) {
            *error = "unable to open file for hashing: " + path;
        }
        return {};
    }

    Sha256 context;
    std::vector<char> buffer(64 * 1024);
    while (input) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize count = input.gcount();
        if (count > 0) {
            context.update(buffer.data(), static_cast<std::size_t>(count));
        }
    }
    if (input.bad()) {
        if (error != nullptr) {
            *error = "I/O error while hashing file: " + path;
        }
        return {};
    }
    return context.finish_hex();
}

bool normalize_sha256_hex(std::string_view input, std::string& normalized) {
    if (input.size() != 64) {
        return false;
    }

    std::string value;
    value.reserve(64);
    for (const char character : input) {
        if (!std::isxdigit(static_cast<unsigned char>(character))) {
            return false;
        }
        value.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(character))));
    }
    normalized = std::move(value);
    return true;
}

bool constant_time_hex_equal(std::string_view left, std::string_view right) {
    if (left.size() != right.size()) {
        return false;
    }
    unsigned int difference = 0;
    for (std::size_t index = 0; index < left.size(); ++index) {
        const unsigned int lhs =
            static_cast<unsigned int>(std::tolower(static_cast<unsigned char>(left[index])));
        const unsigned int rhs =
            static_cast<unsigned int>(std::tolower(static_cast<unsigned char>(right[index])));
        difference |= lhs ^ rhs;
    }
    return difference == 0;
}

}
