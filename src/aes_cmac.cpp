#include "aes_cmac.h"

#include "sgx_verify/sgx_verify.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace sgxverify {
namespace detail {
namespace {

constexpr std::array<std::uint8_t, 256U> kSbox = {
    0x63U, 0x7cU, 0x77U, 0x7bU, 0xf2U, 0x6bU, 0x6fU, 0xc5U, 0x30U, 0x01U,
    0x67U, 0x2bU, 0xfeU, 0xd7U, 0xabU, 0x76U, 0xcaU, 0x82U, 0xc9U, 0x7dU,
    0xfaU, 0x59U, 0x47U, 0xf0U, 0xadU, 0xd4U, 0xa2U, 0xafU, 0x9cU, 0xa4U,
    0x72U, 0xc0U, 0xb7U, 0xfdU, 0x93U, 0x26U, 0x36U, 0x3fU, 0xf7U, 0xccU,
    0x34U, 0xa5U, 0xe5U, 0xf1U, 0x71U, 0xd8U, 0x31U, 0x15U, 0x04U, 0xc7U,
    0x23U, 0xc3U, 0x18U, 0x96U, 0x05U, 0x9aU, 0x07U, 0x12U, 0x80U, 0xe2U,
    0xebU, 0x27U, 0xb2U, 0x75U, 0x09U, 0x83U, 0x2cU, 0x1aU, 0x1bU, 0x6eU,
    0x5aU, 0xa0U, 0x52U, 0x3bU, 0xd6U, 0xb3U, 0x29U, 0xe3U, 0x2fU, 0x84U,
    0x53U, 0xd1U, 0x00U, 0xedU, 0x20U, 0xfcU, 0xb1U, 0x5bU, 0x6aU, 0xcbU,
    0xbeU, 0x39U, 0x4aU, 0x4cU, 0x58U, 0xcfU, 0xd0U, 0xefU, 0xaaU, 0xfbU,
    0x43U, 0x4dU, 0x33U, 0x85U, 0x45U, 0xf9U, 0x02U, 0x7fU, 0x50U, 0x3cU,
    0x9fU, 0xa8U, 0x51U, 0xa3U, 0x40U, 0x8fU, 0x92U, 0x9dU, 0x38U, 0xf5U,
    0xbcU, 0xb6U, 0xdaU, 0x21U, 0x10U, 0xffU, 0xf3U, 0xd2U, 0xcdU, 0x0cU,
    0x13U, 0xecU, 0x5fU, 0x97U, 0x44U, 0x17U, 0xc4U, 0xa7U, 0x7eU, 0x3dU,
    0x64U, 0x5dU, 0x19U, 0x73U, 0x60U, 0x81U, 0x4fU, 0xdcU, 0x22U, 0x2aU,
    0x90U, 0x88U, 0x46U, 0xeeU, 0xb8U, 0x14U, 0xdeU, 0x5eU, 0x0bU, 0xdbU,
    0xe0U, 0x32U, 0x3aU, 0x0aU, 0x49U, 0x06U, 0x24U, 0x5cU, 0xc2U, 0xd3U,
    0xacU, 0x62U, 0x91U, 0x95U, 0xe4U, 0x79U, 0xe7U, 0xc8U, 0x37U, 0x6dU,
    0x8dU, 0xd5U, 0x4eU, 0xa9U, 0x6cU, 0x56U, 0xf4U, 0xeaU, 0x65U, 0x7aU,
    0xaeU, 0x08U, 0xbaU, 0x78U, 0x25U, 0x2eU, 0x1cU, 0xa6U, 0xb4U, 0xc6U,
    0xe8U, 0xddU, 0x74U, 0x1fU, 0x4bU, 0xbdU, 0x8bU, 0x8aU, 0x70U, 0x3eU,
    0xb5U, 0x66U, 0x48U, 0x03U, 0xf6U, 0x0eU, 0x61U, 0x35U, 0x57U, 0xb9U,
    0x86U, 0xc1U, 0x1dU, 0x9eU, 0xe1U, 0xf8U, 0x98U, 0x11U, 0x69U, 0xd9U,
    0x8eU, 0x94U, 0x9bU, 0x1eU, 0x87U, 0xe9U, 0xceU, 0x55U, 0x28U, 0xdfU,
    0x8cU, 0xa1U, 0x89U, 0x0dU, 0xbfU, 0xe6U, 0x42U, 0x68U, 0x41U, 0x99U,
    0x2dU, 0x0fU, 0xb0U, 0x54U, 0xbbU, 0x16U};

std::uint8_t xtime(std::uint8_t value) noexcept {
    const std::uint8_t high =
        static_cast<std::uint8_t>((value >> 7U) & 0x01U);
    return static_cast<std::uint8_t>(
        static_cast<std::uint8_t>(value << 1U) ^
        static_cast<std::uint8_t>(high * 0x1bU));
}

void sub_bytes(std::uint8_t state[16U]) noexcept {
    for (std::size_t index = 0U; index < 16U; ++index) {
        state[index] = kSbox[state[index]];
    }
}

void shift_rows(std::uint8_t state[16U]) noexcept {
    const std::array<std::uint8_t, 16U> copy = {
        state[0U],  state[1U],  state[2U],  state[3U],
        state[4U],  state[5U],  state[6U],  state[7U],
        state[8U],  state[9U],  state[10U], state[11U],
        state[12U], state[13U], state[14U], state[15U]};

    for (std::size_t row = 0U; row < 4U; ++row) {
        for (std::size_t column = 0U; column < 4U; ++column) {
            const std::size_t source = ((column + row) % 4U) * 4U + row;
            state[column * 4U + row] = copy[source];
        }
    }
}

void mix_columns(std::uint8_t state[16U]) noexcept {
    for (std::size_t column = 0U; column < 4U; ++column) {
        const std::size_t base = column * 4U;
        const std::uint8_t a0 = state[base];
        const std::uint8_t a1 = state[base + 1U];
        const std::uint8_t a2 = state[base + 2U];
        const std::uint8_t a3 = state[base + 3U];

        state[base] = static_cast<std::uint8_t>(
            xtime(a0) ^ xtime(a1) ^ a1 ^ a2 ^ a3);
        state[base + 1U] = static_cast<std::uint8_t>(
            a0 ^ xtime(a1) ^ xtime(a2) ^ a2 ^ a3);
        state[base + 2U] = static_cast<std::uint8_t>(
            a0 ^ a1 ^ xtime(a2) ^ xtime(a3) ^ a3);
        state[base + 3U] = static_cast<std::uint8_t>(
            xtime(a0) ^ a0 ^ a1 ^ a2 ^ xtime(a3));
    }
}

void add_round_key(std::uint8_t state[16U],
                   const std::array<std::uint8_t, 176U>& round_keys,
                   std::size_t round) noexcept {
    const std::size_t offset = round * 16U;
    for (std::size_t index = 0U; index < 16U; ++index) {
        state[index] =
            static_cast<std::uint8_t>(state[index] ^ round_keys[offset + index]);
    }
}

void derive_subkey(const std::uint8_t input[16U],
                   std::uint8_t output[16U]) noexcept {
    const std::uint8_t carry =
        static_cast<std::uint8_t>((input[0U] >> 7U) & 0x01U);
    for (std::size_t index = 0U; index < 15U; ++index) {
        output[index] = static_cast<std::uint8_t>(
            static_cast<std::uint8_t>(input[index] << 1U) |
            static_cast<std::uint8_t>(input[index + 1U] >> 7U));
    }
    output[15U] = static_cast<std::uint8_t>(input[15U] << 1U);
    if (carry != 0U) {
        output[15U] = static_cast<std::uint8_t>(output[15U] ^ 0x87U);
    }
}

}  // namespace

Aes128::Aes128(const std::uint8_t key[16U]) noexcept {
    for (std::size_t index = 0U; index < 16U; ++index) {
        round_keys_[index] = key[index];
    }

    std::uint8_t rcon = 0x01U;
    for (std::size_t word = 4U; word < 44U; ++word) {
        std::array<std::uint8_t, 4U> temp = {
            round_keys_[(word - 1U) * 4U],
            round_keys_[((word - 1U) * 4U) + 1U],
            round_keys_[((word - 1U) * 4U) + 2U],
            round_keys_[((word - 1U) * 4U) + 3U]};

        if ((word % 4U) == 0U) {
            const std::uint8_t first = temp[0U];
            temp[0U] = kSbox[temp[1U]];
            temp[1U] = kSbox[temp[2U]];
            temp[2U] = kSbox[temp[3U]];
            temp[3U] = kSbox[first];
            temp[0U] = static_cast<std::uint8_t>(temp[0U] ^ rcon);
            rcon = xtime(rcon);
        }

        for (std::size_t offset = 0U; offset < 4U; ++offset) {
            round_keys_[(word * 4U) + offset] = static_cast<std::uint8_t>(
                round_keys_[((word - 4U) * 4U) + offset] ^ temp[offset]);
        }
    }
}

void Aes128::encrypt_block(const std::uint8_t input[16U],
                           std::uint8_t output[16U]) const noexcept {
    std::uint8_t state[16U] = {
        input[0U],  input[1U],  input[2U],  input[3U],
        input[4U],  input[5U],  input[6U],  input[7U],
        input[8U],  input[9U],  input[10U], input[11U],
        input[12U], input[13U], input[14U], input[15U]};

    add_round_key(state, round_keys_, 0U);
    for (std::size_t round = 1U; round < 10U; ++round) {
        sub_bytes(state);
        shift_rows(state);
        mix_columns(state);
        add_round_key(state, round_keys_, round);
    }
    sub_bytes(state);
    shift_rows(state);
    add_round_key(state, round_keys_, 10U);

    for (std::size_t index = 0U; index < 16U; ++index) {
        output[index] = state[index];
    }
}

std::array<std::uint8_t, 16U> aes128_cmac_impl(
    const std::uint8_t key[16U], const std::uint8_t* data,
    std::size_t size) noexcept {
    Aes128 aes(key);

    std::uint8_t zero_block[16U] = {};
    std::uint8_t l[16U] = {};
    aes.encrypt_block(zero_block, l);

    std::uint8_t k1[16U] = {};
    std::uint8_t k2[16U] = {};
    derive_subkey(l, k1);
    derive_subkey(k1, k2);

    const std::size_t block_count =
        (size == 0U) ? 1U : ((size + 15U) / 16U);
    std::uint8_t x[16U] = {};
    std::uint8_t last[16U] = {};

    for (std::size_t block = 0U; block + 1U < block_count; ++block) {
        for (std::size_t index = 0U; index < 16U; ++index) {
            const std::size_t data_index = (block * 16U) + index;
            const std::uint8_t byte =
                (data != nullptr && data_index < size) ? data[data_index] : 0U;
            last[index] = static_cast<std::uint8_t>(x[index] ^ byte);
        }
        aes.encrypt_block(last, x);
    }

    const bool complete_block = (size != 0U) && ((size % 16U) == 0U);
    const std::uint8_t* last_block =
        (data == nullptr) ? nullptr : (data + (block_count - 1U) * 16U);

    if (complete_block && last_block != nullptr) {
        for (std::size_t index = 0U; index < 16U; ++index) {
            last[index] = static_cast<std::uint8_t>(
                last_block[index] ^ k1[index]);
        }
    } else {
        const std::size_t remainder =
            (size == 0U) ? 0U : (size % 16U);
        for (std::size_t index = 0U; index < 16U; ++index) {
            last[index] = 0U;
        }
        if (last_block != nullptr) {
            for (std::size_t index = 0U; index < remainder; ++index) {
                last[index] = last_block[index];
            }
        }
        last[remainder] = 0x80U;
        for (std::size_t index = 0U; index < 16U; ++index) {
            last[index] =
                static_cast<std::uint8_t>(last[index] ^ k2[index]);
        }
    }

    for (std::size_t index = 0U; index < 16U; ++index) {
        last[index] = static_cast<std::uint8_t>(x[index] ^ last[index]);
    }
    aes.encrypt_block(last, x);

    std::array<std::uint8_t, 16U> mac{};
    for (std::size_t index = 0U; index < 16U; ++index) {
        mac[index] = x[index];
    }
    return mac;
}

}  // namespace detail

namespace crypto {

std::array<std::uint8_t, 16U> aes128_cmac(
    const std::uint8_t key[16U], const std::uint8_t* data,
    std::size_t size) noexcept {
    return detail::aes128_cmac_impl(key, data, size);
}

bool constant_time_equal(const std::uint8_t* lhs, const std::uint8_t* rhs,
                         std::size_t size) noexcept {
    if (lhs == nullptr || rhs == nullptr) {
        return false;
    }
    std::uint8_t difference = 0U;
    for (std::size_t index = 0U; index < size; ++index) {
        difference = static_cast<std::uint8_t>(
            difference | static_cast<std::uint8_t>(lhs[index] ^ rhs[index]));
    }
    return difference == 0U;
}

}  // namespace crypto
}  // namespace sgxverify
