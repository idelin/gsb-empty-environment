#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace jpake {

using Bytes = std::vector<std::uint8_t>;

template <std::size_t Size>
using FixedBytes = std::array<std::uint8_t, Size>;

using Sha256Digest = FixedBytes<32>;
using HmacSha256Tag = FixedBytes<32>;

class Sha256 {
public:
    Sha256();

    void update(const std::uint8_t* data, std::size_t size);
    void update(const Bytes& data);
    void update(std::string_view data);

    Sha256Digest finalize();

    static Sha256Digest digest(const std::uint8_t* data, std::size_t size);
    static Sha256Digest digest(const Bytes& data);
    static Sha256Digest digest(std::string_view data);

private:
    void process_block(const std::uint8_t* block);

    std::array<std::uint32_t, 8> state_{};
    std::array<std::uint8_t, 64> buffer_{};
    std::size_t buffer_length_ = 0;
    std::uint64_t total_length_ = 0;
    bool finalized_ = false;
};

HmacSha256Tag hmac_sha256(const std::uint8_t* key, std::size_t key_size,
                         const std::uint8_t* message, std::size_t message_size);
HmacSha256Tag hmac_sha256(const Bytes& key, const Bytes& message);
HmacSha256Tag hmac_sha256(const Sha256Digest& key, const Bytes& message);

bool constant_time_equal(const std::uint8_t* left, const std::uint8_t* right,
                         std::size_t size);
bool constant_time_equal(const Bytes& left, const Bytes& right);
bool constant_time_equal(const Sha256Digest& left, const Sha256Digest& right);

void secure_zero(void* data, std::size_t size);

Bytes to_bytes(const Sha256Digest& digest);

}  // namespace jpake
