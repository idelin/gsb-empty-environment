#ifndef TXT_VERIFY_SHA256_HPP
#define TXT_VERIFY_SHA256_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace txtv {

using Digest = std::array<std::uint8_t, 32>;

class Sha256 {
public:
    Sha256();

    void update(const std::uint8_t* data, std::size_t length);
    void update(const std::vector<std::uint8_t>& data);

    Digest finalize();

private:
    std::array<std::uint32_t, 8> state_;
    std::array<std::uint8_t, 64> buffer_;
    std::size_t buffer_length_;
    std::uint64_t total_length_;

    void transform(const std::uint8_t* block);
};

Digest sha256(const std::uint8_t* data, std::size_t length);
Digest sha256(const std::vector<std::uint8_t>& data);

bool constant_time_equal(const Digest& lhs, const Digest& rhs);

std::string to_hex(const Digest& digest);

} // namespace txtv

#endif // TXT_VERIFY_SHA256_HPP
