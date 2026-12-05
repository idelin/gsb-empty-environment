#pragma once

#include "ti/secure/byte_view.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace ti::secure {

using Sha512Digest = std::array<std::uint8_t, 64>;

class Sha512 {
public:
    Sha512();

    void update(ByteView data);
    [[nodiscard]] Sha512Digest finalize();

private:
    void process_block(const std::uint8_t* block);
    void finalize_padding();

    std::array<std::uint64_t, 8> state_{};
    std::array<std::uint8_t, 128> buffer_{};
    std::size_t buffer_size_ = 0;
    std::uint64_t total_bytes_ = 0;
    bool finalized_ = false;
};

Sha512Digest sha512(ByteView data);

}  // namespace ti::secure
