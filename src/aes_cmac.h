#ifndef SGX_VERIFY_AES_CMAC_H
#define SGX_VERIFY_AES_CMAC_H

#include <array>
#include <cstddef>
#include <cstdint>

namespace sgxverify {
namespace detail {

class Aes128 {
public:
    explicit Aes128(const std::uint8_t key[16U]) noexcept;

    void encrypt_block(const std::uint8_t input[16U],
                       std::uint8_t output[16U]) const noexcept;

private:
    std::array<std::uint8_t, 176U> round_keys_{};
};

std::array<std::uint8_t, 16U> aes128_cmac_impl(
    const std::uint8_t key[16U], const std::uint8_t* data,
    std::size_t size) noexcept;

}  // namespace detail
}  // namespace sgxverify

#endif
