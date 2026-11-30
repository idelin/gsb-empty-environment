#ifndef TPMATTEST_SHA384_H
#define TPMATTEST_SHA384_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace tpmattest {

// Pure C++17 FIPS 180-4 SHA-384 implementation. No external dependencies.
class Sha384 {
public:
    static constexpr std::size_t kDigestSize = 48;
    static constexpr std::size_t kBlockSize = 128;

    using Digest = std::array<std::uint8_t, kDigestSize>;

    Sha384() noexcept;

    void reset() noexcept;
    void update(const std::uint8_t* data, std::size_t length) noexcept;
    Digest finish() noexcept;

    static Digest hash(const std::uint8_t* data, std::size_t length) noexcept;
    static Digest hash(const std::vector<std::uint8_t>& data) noexcept;

private:
    void compress(const std::uint8_t* block) noexcept;

    std::array<std::uint64_t, 8> state_{};
    std::array<std::uint8_t, kBlockSize> buffer_{};
    std::size_t buffer_len_ = 0;
    std::uint64_t total_bytes_ = 0;
    bool overflow_ = false;
    bool finished_ = false;
};

}  // namespace tpmattest

#endif  // TPMATTEST_SHA384_H
