#ifndef OSPF_CRYPTO_SHA256_H
#define OSPF_CRYPTO_SHA256_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace ospf {

class Sha256 {
public:
    static constexpr std::size_t kBlockSize = 64;
    static constexpr std::size_t kDigestSize = 32;

    Sha256();

    void reset();
    void update(const std::uint8_t* data, std::size_t size);
    void update(const std::vector<std::uint8_t>& data);
    std::array<std::uint8_t, kDigestSize> finalize();

    static std::array<std::uint8_t, kDigestSize> digest(const std::uint8_t* data,
                                                        std::size_t size);

private:
    void transform(const std::uint8_t* block);

    std::array<std::uint32_t, 8> state_{};
    std::array<std::uint8_t, kBlockSize> buffer_{};
    std::size_t buffered_{0};
    std::uint64_t total_bytes_{0};
    bool finalized_{false};
};

} // namespace ospf

#endif
