#pragma once

#include "te_integrity/common.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace te_integrity {

class Sha256 {
public:
    static constexpr std::size_t kDigestSize = 32;
    using Digest = std::array<std::uint8_t, kDigestSize>;

    Sha256();

    void update(const void* data, std::size_t size);
    void update(std::string_view data);
    Digest finish();
    std::string finish_hex();

    void reset();

    static Digest digest(const void* data, std::size_t size);
    static Digest digest(std::string_view data);
    static std::string hex(const void* data, std::size_t size);
    static std::string hex(std::string_view data);

private:
    void transform(const std::uint8_t* block);

    std::array<std::uint32_t, 8> state_{};
    std::array<std::uint8_t, 64> buffer_{};
    std::size_t buffer_size_ = 0;
    std::uint64_t total_size_ = 0;
    bool finished_ = false;
};

std::string sha256_hex(std::string_view data);
std::string sha256_file_hex(const std::string& path, std::string* error = nullptr);

bool normalize_sha256_hex(std::string_view input, std::string& normalized);
bool constant_time_hex_equal(std::string_view left, std::string_view right);

}
