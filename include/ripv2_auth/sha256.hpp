#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ripauth {

constexpr size_t kSha256DigestSize = 32;
constexpr size_t kSha256BlockSize = 64;

using Sha256Digest = std::array<uint8_t, kSha256DigestSize>;

class Sha256 {
public:
    Sha256();

    void update(const uint8_t* data, size_t length);
    void update(const std::vector<uint8_t>& data) {
        update(data.data(), data.size());
    }

    Sha256Digest finalize();

    static Sha256Digest hash(const uint8_t* data, size_t length);
    static Sha256Digest hash(const std::vector<uint8_t>& data) {
        return hash(data.data(), data.size());
    }

private:
    void compress_block(const uint8_t* block);
    void finish_padding();

    std::array<uint32_t, 8> state_{};
    std::array<uint8_t, kSha256BlockSize> buffer_{};
    size_t buffer_length_ = 0;
    uint64_t bit_length_ = 0;
    bool finalized_ = false;
    Sha256Digest digest_{};
};

std::string to_hex(const uint8_t* data, size_t length);
std::string to_hex(const Sha256Digest& digest);

bool constant_time_equal(const uint8_t* left, const uint8_t* right, size_t length);
bool constant_time_equal(const Sha256Digest& left, const Sha256Digest& right);

}  // namespace ripauth
