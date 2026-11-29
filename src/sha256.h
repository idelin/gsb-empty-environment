#ifndef SGX_VERIFY_SHA256_H
#define SGX_VERIFY_SHA256_H

#include "sgx_verify/sgx_verify.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace sgxverify {
namespace detail {

class Sha256 {
public:
    Sha256() noexcept;

    void update(const std::uint8_t* data, std::size_t size) noexcept;
    Digest256 finish() noexcept;

private:
    void process_block(const std::uint8_t* block) noexcept;

    std::array<std::uint32_t, 8U> state_{};
    std::array<std::uint8_t, 64U> block_{};
    std::size_t block_len_{0U};
    std::uint64_t total_len_{0U};
};

}  // namespace detail
}  // namespace sgxverify

#endif
