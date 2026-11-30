#include "wg/crypto_reference.hpp"

#include <array>
#include <chrono>
#include <cstring>
#include <random>

namespace wg {
namespace {

constexpr std::uint32_t rotate_right(std::uint32_t value,
                                     unsigned amount) noexcept {
    return (value >> amount) | (value << (32U - amount));
}

std::uint32_t load_u32_le(const std::uint8_t* bytes) noexcept {
    return static_cast<std::uint32_t>(bytes[0]) |
           (static_cast<std::uint32_t>(bytes[1]) << 8U) |
           (static_cast<std::uint32_t>(bytes[2]) << 16U) |
           (static_cast<std::uint32_t>(bytes[3]) << 24U);
}

void store_u32_le(std::uint8_t* bytes, std::uint32_t value) noexcept {
    bytes[0] = static_cast<std::uint8_t>(value & 0xFFU);
    bytes[1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    bytes[2] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    bytes[3] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
}

// ---------------------------------------------------------------------------
// BLAKE2s
// ---------------------------------------------------------------------------

constexpr std::array<std::uint32_t, 8> kBlake2sIv = {
    0x6A09E667U, 0xBB67AE85U, 0x3C6EF372U, 0xA54FF53AU,
    0x510E527FU, 0x9B05688CU, 0x1F83D9ABU, 0x5BE0CD19U};

constexpr std::array<std::array<std::uint8_t, 16>, 10> kBlake2sSigma = {{
    {{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}},
    {{14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3}},
    {{11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4}},
    {{7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8}},
    {{9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13}},
    {{2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9}},
    {{12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11}},
    {{13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10}},
    {{6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5}},
    {{10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0}},
}};

void blake2s_mix(std::uint32_t& a, std::uint32_t& b, std::uint32_t& c,
                 std::uint32_t& d, std::uint32_t x, std::uint32_t y) noexcept {
    a = a + b + x;
    d = rotate_right(d ^ a, 16U);
    c = c + d;
    b = rotate_right(b ^ c, 12U);
    a = a + b + y;
    d = rotate_right(d ^ a, 8U);
    c = c + d;
    b = rotate_right(b ^ c, 7U);
}

void blake2s_compress(std::array<std::uint32_t, 8>& h,
                      const std::uint8_t block[64], std::uint32_t t0,
                      std::uint32_t t1, bool last) noexcept {
    std::array<std::uint32_t, 16> m{};
    for (std::size_t i = 0; i < m.size(); ++i) {
        m[i] = load_u32_le(block + (4U * i));
    }

    std::array<std::uint32_t, 16> v{};
    for (std::size_t i = 0; i < 8; ++i) {
        v[i] = h[i];
        v[8U + i] = kBlake2sIv[i];
    }
    v[12] ^= t0;
    v[13] ^= t1;
    if (last) {
        v[14] = ~v[14];
    }

    for (std::size_t round = 0; round < 10; ++round) {
        const auto& s = kBlake2sSigma[round];
        blake2s_mix(v[0], v[4], v[8], v[12], m[s[0]], m[s[1]]);
        blake2s_mix(v[1], v[5], v[9], v[13], m[s[2]], m[s[3]]);
        blake2s_mix(v[2], v[6], v[10], v[14], m[s[4]], m[s[5]]);
        blake2s_mix(v[3], v[7], v[11], v[15], m[s[6]], m[s[7]]);
        blake2s_mix(v[0], v[5], v[10], v[15], m[s[8]], m[s[9]]);
        blake2s_mix(v[1], v[6], v[11], v[12], m[s[10]], m[s[11]]);
        blake2s_mix(v[2], v[7], v[8], v[13], m[s[12]], m[s[13]]);
        blake2s_mix(v[3], v[4], v[9], v[14], m[s[14]], m[s[15]]);
    }

    for (std::size_t i = 0; i < h.size(); ++i) {
        h[i] ^= v[i] ^ v[8U + i];
    }
}

struct Blake2sState {
    std::array<std::uint32_t, 8> h{};
    std::uint32_t t0 = 0;
    std::uint32_t t1 = 0;
    std::array<std::uint8_t, 64> buffer{};
    std::size_t buffered = 0;
    std::size_t out_size = 0;
};

void blake2s_init(Blake2sState& state, std::size_t out_size,
                  const std::uint8_t* key, std::size_t key_size) {
    state.h = kBlake2sIv;
    state.h[0] ^= 0x01010000U ^
                  (static_cast<std::uint32_t>(key_size) << 8U) ^
                  static_cast<std::uint32_t>(out_size);
    state.t0 = 0;
    state.t1 = 0;
    state.buffered = 0;
    state.out_size = out_size;
    state.buffer.fill(0);

    if (key_size > 0) {
        std::array<std::uint8_t, 64> key_block{};
        std::memcpy(key_block.data(), key, key_size);
        std::memcpy(state.buffer.data(), key_block.data(), key_block.size());
        state.buffered = key_block.size();
    }
}

void blake2s_increment_counter(Blake2sState& state,
                               std::size_t amount) noexcept {
    const auto increment = static_cast<std::uint32_t>(amount);
    const std::uint32_t old = state.t0;
    state.t0 += increment;
    if (state.t0 < old) {
        ++state.t1;
    }
}

void blake2s_update(Blake2sState& state, const std::uint8_t* data,
                    std::size_t size) {
    if (size == 0) {
        return;
    }

    while (state.buffered == state.buffer.size()) {
        blake2s_increment_counter(state, state.buffer.size());
        blake2s_compress(state.h, state.buffer.data(), state.t0, state.t1,
                         false);
        state.buffered = 0;
    }

    std::size_t consumed = 0;
    while (consumed < size) {
        const std::size_t room = state.buffer.size() - state.buffered;
        const std::size_t take =
            (size - consumed < room) ? (size - consumed) : room;
        std::memcpy(state.buffer.data() + state.buffered, data + consumed,
                    take);
        state.buffered += take;
        consumed += take;

        if (state.buffered == state.buffer.size() && consumed < size) {
            blake2s_increment_counter(state, state.buffer.size());
            blake2s_compress(state.h, state.buffer.data(), state.t0, state.t1,
                             false);
            state.buffered = 0;
        }
    }
}

void blake2s_final(Blake2sState& state, std::uint8_t* out) {
    if (state.buffered < state.buffer.size()) {
        std::memset(state.buffer.data() + state.buffered, 0,
                    state.buffer.size() - state.buffered);
    }
    blake2s_increment_counter(state, state.buffered);
    blake2s_compress(state.h, state.buffer.data(), state.t0, state.t1, true);

    std::array<std::uint8_t, 32> digest{};
    for (std::size_t i = 0; i < state.h.size(); ++i) {
        store_u32_le(digest.data() + (4U * i), state.h[i]);
    }
    std::memcpy(out, digest.data(), state.out_size);
    secure_zero(state.h.data(), sizeof(state.h));
    secure_zero(state.buffer.data(), state.buffer.size());
    secure_zero(digest.data(), digest.size());
}

void blake2s_oneshot(std::uint8_t* out, std::size_t out_size,
                     const std::uint8_t* key, std::size_t key_size,
                     const std::uint8_t* data, std::size_t size) {
    Blake2sState state;
    blake2s_init(state, out_size, key, key_size);
    blake2s_update(state, data, size);
    blake2s_final(state, out);
}

// ---------------------------------------------------------------------------
// ChaCha20 and Poly1305
// ---------------------------------------------------------------------------

std::uint32_t rotate_left(std::uint32_t value,
                          unsigned amount) noexcept {
    return (value << amount) | (value >> (32U - amount));
}

void chacha20_quarter_round(std::uint32_t& a, std::uint32_t& b,
                            std::uint32_t& c,
                            std::uint32_t& d) noexcept {
    a += b;
    d = rotate_left(d ^ a, 16U);
    c += d;
    b = rotate_left(b ^ c, 12U);
    a += b;
    d = rotate_left(d ^ a, 8U);
    c += d;
    b = rotate_left(b ^ c, 7U);
}

void chacha20_rounds(std::array<std::uint32_t, 16>& state) noexcept {
    for (unsigned round = 0; round < 10; ++round) {
        chacha20_quarter_round(state[0], state[4], state[8], state[12]);
        chacha20_quarter_round(state[1], state[5], state[9], state[13]);
        chacha20_quarter_round(state[2], state[6], state[10], state[14]);
        chacha20_quarter_round(state[3], state[7], state[11], state[15]);
        chacha20_quarter_round(state[0], state[5], state[10], state[15]);
        chacha20_quarter_round(state[1], state[6], state[11], state[12]);
        chacha20_quarter_round(state[2], state[7], state[8], state[13]);
        chacha20_quarter_round(state[3], state[4], state[9], state[14]);
    }
}

std::array<std::uint32_t, 16> chacha20_initial_state(
    const std::uint8_t key[32], std::uint32_t counter,
    const std::uint8_t nonce[12]) noexcept {
    std::array<std::uint32_t, 16> state{};
    state[0] = 0x61707865U;
    state[1] = 0x3320646EU;
    state[2] = 0x79622D32U;
    state[3] = 0x6B206574U;
    for (std::size_t i = 0; i < 8; ++i) {
        state[4U + i] = load_u32_le(key + (4U * i));
    }
    state[12] = counter;
    state[13] = load_u32_le(nonce + 0U);
    state[14] = load_u32_le(nonce + 4U);
    state[15] = load_u32_le(nonce + 8U);
    return state;
}

void chacha20_block(std::uint8_t out[64], const std::uint8_t key[32],
                    std::uint32_t counter,
                    const std::uint8_t nonce[12]) noexcept {
    std::array<std::uint32_t, 16> state =
        chacha20_initial_state(key, counter, nonce);
    std::array<std::uint32_t, 16> working = state;
    chacha20_rounds(working);
    for (std::size_t i = 0; i < working.size(); ++i) {
        working[i] += state[i];
        store_u32_le(out + (4U * i), working[i]);
    }
    secure_zero(state.data(), sizeof(state));
    secure_zero(working.data(), sizeof(working));
}

void chacha20_xor(std::uint8_t* out, const std::uint8_t* input,
                  std::size_t size, const std::uint8_t key[32],
                  const std::uint8_t nonce[12],
                  std::uint32_t initial_counter) noexcept {
    std::array<std::uint8_t, 64> stream{};
    std::uint32_t counter = initial_counter;
    std::size_t offset = 0;
    while (offset < size) {
        chacha20_block(stream.data(), key, counter, nonce);
        const std::size_t take =
            (size - offset < stream.size()) ? (size - offset) : stream.size();
        for (std::size_t i = 0; i < take; ++i) {
            out[offset + i] =
                static_cast<std::uint8_t>(input[offset + i] ^ stream[i]);
        }
        offset += take;
        ++counter;
    }
    secure_zero(stream.data(), stream.size());
}

void hchacha20(std::uint8_t out[32], const std::uint8_t key[32],
               const std::uint8_t nonce[16]) noexcept {
    std::array<std::uint32_t, 16> state{};
    state[0] = 0x61707865U;
    state[1] = 0x3320646EU;
    state[2] = 0x79622D32U;
    state[3] = 0x6B206574U;
    for (std::size_t i = 0; i < 8; ++i) {
        state[4U + i] = load_u32_le(key + (4U * i));
    }
    for (std::size_t i = 0; i < 4; ++i) {
        state[12U + i] = load_u32_le(nonce + (4U * i));
    }
    chacha20_rounds(state);
    for (std::size_t i = 0; i < 4; ++i) {
        store_u32_le(out + (4U * i), state[i]);
        store_u32_le(out + 16U + (4U * i), state[12U + i]);
    }
    secure_zero(state.data(), sizeof(state));
}

struct Poly1305State {
    std::array<std::uint32_t, 5> r{};
    std::array<std::uint32_t, 5> h{};
    std::array<std::uint32_t, 4> pad{};
    std::array<std::uint8_t, 16> buffer{};
    std::size_t leftover = 0;
};

void poly1305_init(Poly1305State& state,
                   const std::uint8_t key[32]) noexcept {
    state.r[0] = load_u32_le(key + 0U) & 0x3FFFFFFU;
    state.r[1] = (load_u32_le(key + 3U) >> 2U) & 0x3FFFF03U;
    state.r[2] = (load_u32_le(key + 6U) >> 4U) & 0x3FFC0FFU;
    state.r[3] = (load_u32_le(key + 9U) >> 6U) & 0x3F03FFFU;
    state.r[4] = (load_u32_le(key + 12U) >> 8U) & 0x00FFFFFU;

    state.pad[0] = load_u32_le(key + 16U);
    state.pad[1] = load_u32_le(key + 20U);
    state.pad[2] = load_u32_le(key + 24U);
    state.pad[3] = load_u32_le(key + 28U);
    state.h.fill(0);
    state.buffer.fill(0);
    state.leftover = 0;
}

void poly1305_blocks(Poly1305State& state, const std::uint8_t* message,
                     std::size_t size, std::uint32_t high_bit) noexcept {
    const std::uint32_t r0 = state.r[0];
    const std::uint32_t r1 = state.r[1];
    const std::uint32_t r2 = state.r[2];
    const std::uint32_t r3 = state.r[3];
    const std::uint32_t r4 = state.r[4];
    const std::uint32_t s1 = r1 * 5U;
    const std::uint32_t s2 = r2 * 5U;
    const std::uint32_t s3 = r3 * 5U;
    const std::uint32_t s4 = r4 * 5U;

    std::uint32_t h0 = state.h[0];
    std::uint32_t h1 = state.h[1];
    std::uint32_t h2 = state.h[2];
    std::uint32_t h3 = state.h[3];
    std::uint32_t h4 = state.h[4];

    while (size >= 16U) {
        h0 += load_u32_le(message + 0U) & 0x3FFFFFFU;
        h1 += (load_u32_le(message + 3U) >> 2U) & 0x3FFFFFFU;
        h2 += (load_u32_le(message + 6U) >> 4U) & 0x3FFFFFFU;
        h3 += (load_u32_le(message + 9U) >> 6U) & 0x3FFFFFFU;
        h4 += (load_u32_le(message + 12U) >> 8U) | high_bit;

        const std::uint64_t d0 =
            (static_cast<std::uint64_t>(h0) * r0) +
            (static_cast<std::uint64_t>(h1) * s4) +
            (static_cast<std::uint64_t>(h2) * s3) +
            (static_cast<std::uint64_t>(h3) * s2) +
            (static_cast<std::uint64_t>(h4) * s1);
        const std::uint64_t d1 =
            (static_cast<std::uint64_t>(h0) * r1) +
            (static_cast<std::uint64_t>(h1) * r0) +
            (static_cast<std::uint64_t>(h2) * s4) +
            (static_cast<std::uint64_t>(h3) * s3) +
            (static_cast<std::uint64_t>(h4) * s2);
        const std::uint64_t d2 =
            (static_cast<std::uint64_t>(h0) * r2) +
            (static_cast<std::uint64_t>(h1) * r1) +
            (static_cast<std::uint64_t>(h2) * r0) +
            (static_cast<std::uint64_t>(h3) * s4) +
            (static_cast<std::uint64_t>(h4) * s3);
        const std::uint64_t d3 =
            (static_cast<std::uint64_t>(h0) * r3) +
            (static_cast<std::uint64_t>(h1) * r2) +
            (static_cast<std::uint64_t>(h2) * r1) +
            (static_cast<std::uint64_t>(h3) * r0) +
            (static_cast<std::uint64_t>(h4) * s4);
        const std::uint64_t d4 =
            (static_cast<std::uint64_t>(h0) * r4) +
            (static_cast<std::uint64_t>(h1) * r3) +
            (static_cast<std::uint64_t>(h2) * r2) +
            (static_cast<std::uint64_t>(h3) * r1) +
            (static_cast<std::uint64_t>(h4) * r0);

        h0 = static_cast<std::uint32_t>(d0) & 0x3FFFFFFU;
        std::uint32_t carry = static_cast<std::uint32_t>(d0 >> 26U);
        std::uint64_t accumulator = d1 + carry;
        h1 = static_cast<std::uint32_t>(accumulator) & 0x3FFFFFFU;
        carry = static_cast<std::uint32_t>(accumulator >> 26U);
        accumulator = d2 + carry;
        h2 = static_cast<std::uint32_t>(accumulator) & 0x3FFFFFFU;
        carry = static_cast<std::uint32_t>(accumulator >> 26U);
        accumulator = d3 + carry;
        h3 = static_cast<std::uint32_t>(accumulator) & 0x3FFFFFFU;
        carry = static_cast<std::uint32_t>(accumulator >> 26U);
        accumulator = d4 + carry;
        h4 = static_cast<std::uint32_t>(accumulator) & 0x3FFFFFFU;
        carry = static_cast<std::uint32_t>(accumulator >> 26U);
        h0 += carry * 5U;
        carry = h0 >> 26U;
        h0 &= 0x3FFFFFFU;
        h1 += carry;

        message += 16U;
        size -= 16U;
    }

    state.h[0] = h0;
    state.h[1] = h1;
    state.h[2] = h2;
    state.h[3] = h3;
    state.h[4] = h4;
}

void poly1305_update(Poly1305State& state, const std::uint8_t* message,
                     std::size_t size) noexcept {
    if (size == 0) {
        return;
    }
    constexpr std::uint32_t kHighBit = 1U << 24U;

    if (state.leftover > 0) {
        std::size_t want = state.buffer.size() - state.leftover;
        if (want > size) {
            want = size;
        }
        std::memcpy(state.buffer.data() + state.leftover, message, want);
        message += want;
        size -= want;
        state.leftover += want;
        if (state.leftover < state.buffer.size()) {
            return;
        }
        poly1305_blocks(state, state.buffer.data(), state.buffer.size(),
                        kHighBit);
        state.leftover = 0;
    }

    if (size >= 16U) {
        const std::size_t whole = size & ~static_cast<std::size_t>(15U);
        poly1305_blocks(state, message, whole, kHighBit);
        message += whole;
        size -= whole;
    }

    if (size > 0) {
        std::memcpy(state.buffer.data(), message, size);
        state.leftover = size;
    }
}

void poly1305_final(Poly1305State& state, std::uint8_t tag[16]) noexcept {
    if (state.leftover > 0) {
        state.buffer[state.leftover] = 1;
        for (std::size_t i = state.leftover + 1; i < state.buffer.size(); ++i) {
            state.buffer[i] = 0;
        }
        poly1305_blocks(state, state.buffer.data(), state.buffer.size(), 0);
    }

    std::uint32_t h0 = state.h[0];
    std::uint32_t h1 = state.h[1];
    std::uint32_t h2 = state.h[2];
    std::uint32_t h3 = state.h[3];
    std::uint32_t h4 = state.h[4];

    std::uint32_t carry = h1 >> 26U;
    h1 &= 0x3FFFFFFU;
    h2 += carry;
    carry = h2 >> 26U;
    h2 &= 0x3FFFFFFU;
    h3 += carry;
    carry = h3 >> 26U;
    h3 &= 0x3FFFFFFU;
    h4 += carry;
    carry = h4 >> 26U;
    h4 &= 0x3FFFFFFU;
    h0 += carry * 5U;
    carry = h0 >> 26U;
    h0 &= 0x3FFFFFFU;
    h1 += carry;

    std::uint32_t g0 = h0 + 5U;
    carry = g0 >> 26U;
    g0 &= 0x3FFFFFFU;
    std::uint32_t g1 = h1 + carry;
    carry = g1 >> 26U;
    g1 &= 0x3FFFFFFU;
    std::uint32_t g2 = h2 + carry;
    carry = g2 >> 26U;
    g2 &= 0x3FFFFFFU;
    std::uint32_t g3 = h3 + carry;
    carry = g3 >> 26U;
    g3 &= 0x3FFFFFFU;
    const std::uint32_t g4 = h4 + carry - (1U << 26U);

    std::uint32_t mask = (g4 >> 31U) - 1U;
    g0 &= mask;
    g1 &= mask;
    g2 &= mask;
    g3 &= mask;
    const std::uint32_t g4_masked = g4 & mask;
    mask = ~mask;
    h0 = (h0 & mask) | g0;
    h1 = (h1 & mask) | g1;
    h2 = (h2 & mask) | g2;
    h3 = (h3 & mask) | g3;
    h4 = (h4 & mask) | g4_masked;

    h0 = (h0 | (h1 << 26U));
    h1 = ((h1 >> 6U) | (h2 << 20U));
    h2 = ((h2 >> 12U) | (h3 << 14U));
    h3 = ((h3 >> 18U) | (h4 << 8U));

    std::uint64_t f = static_cast<std::uint64_t>(h0) + state.pad[0];
    h0 = static_cast<std::uint32_t>(f);
    f >>= 32U;
    f += static_cast<std::uint64_t>(h1) + state.pad[1];
    h1 = static_cast<std::uint32_t>(f);
    f >>= 32U;
    f += static_cast<std::uint64_t>(h2) + state.pad[2];
    h2 = static_cast<std::uint32_t>(f);
    f >>= 32U;
    f += static_cast<std::uint64_t>(h3) + state.pad[3];
    h3 = static_cast<std::uint32_t>(f);

    store_u32_le(tag + 0U, h0);
    store_u32_le(tag + 4U, h1);
    store_u32_le(tag + 8U, h2);
    store_u32_le(tag + 12U, h3);

    secure_zero(state.h.data(), sizeof(state.h));
    secure_zero(state.buffer.data(), state.buffer.size());
}

void aead_seal_raw(std::uint8_t* out, const std::uint8_t key[32],
                   const std::uint8_t nonce[12], const std::uint8_t* ad,
                   std::size_t ad_size, const std::uint8_t* plaintext,
                   std::size_t plaintext_size) {
    std::array<std::uint8_t, 64> block_zero{};
    chacha20_block(block_zero.data(), key, 0U, nonce);

    Poly1305State poly;
    poly1305_init(poly, block_zero.data());
    poly1305_update(poly, ad, ad_size);
    const std::size_t ad_pad = (16U - (ad_size % 16U)) % 16U;
    const std::array<std::uint8_t, 16> zeros{};
    poly1305_update(poly, zeros.data(), ad_pad);

    if (plaintext_size > 0) {
        chacha20_xor(out, plaintext, plaintext_size, key, nonce, 1U);
        poly1305_update(poly, out, plaintext_size);
    }
    const std::size_t text_pad =
        (16U - (plaintext_size % 16U)) % 16U;
    poly1305_update(poly, zeros.data(), text_pad);

    std::array<std::uint8_t, 16> lengths{};
    write_u64_le(lengths.data(), static_cast<std::uint64_t>(ad_size));
    write_u64_le(lengths.data() + 8U,
                 static_cast<std::uint64_t>(plaintext_size));
    poly1305_update(poly, lengths.data(), lengths.size());
    poly1305_final(poly, out + plaintext_size);
    secure_zero(block_zero.data(), block_zero.size());
    secure_zero(lengths.data(), lengths.size());
}

bool aead_open_raw(std::uint8_t* out, const std::uint8_t key[32],
                   const std::uint8_t nonce[12], const std::uint8_t* ad,
                   std::size_t ad_size, const std::uint8_t* ciphertext,
                   std::size_t ciphertext_size) {
    if (ciphertext_size < kTagSize) {
        return false;
    }
    const std::size_t plaintext_size = ciphertext_size - kTagSize;

    std::array<std::uint8_t, 64> block_zero{};
    chacha20_block(block_zero.data(), key, 0U, nonce);
    Poly1305State poly;
    poly1305_init(poly, block_zero.data());
    poly1305_update(poly, ad, ad_size);
    const std::size_t ad_pad = (16U - (ad_size % 16U)) % 16U;
    const std::array<std::uint8_t, 16> zeros{};
    poly1305_update(poly, zeros.data(), ad_pad);
    poly1305_update(poly, ciphertext, plaintext_size);
    const std::size_t text_pad =
        (16U - (plaintext_size % 16U)) % 16U;
    poly1305_update(poly, zeros.data(), text_pad);
    std::array<std::uint8_t, 16> lengths{};
    write_u64_le(lengths.data(), static_cast<std::uint64_t>(ad_size));
    write_u64_le(lengths.data() + 8U,
                 static_cast<std::uint64_t>(plaintext_size));
    poly1305_update(poly, lengths.data(), lengths.size());
    std::array<std::uint8_t, 16> expected{};
    poly1305_final(poly, expected.data());

    const bool valid =
        constant_time_equal(expected.data(), ciphertext + plaintext_size,
                            kTagSize);
    secure_zero(block_zero.data(), block_zero.size());
    secure_zero(lengths.data(), lengths.size());
    secure_zero(expected.data(), expected.size());
    if (!valid) {
        return false;
    }

    if (plaintext_size > 0) {
        chacha20_xor(out, ciphertext, plaintext_size, key, nonce, 1U);
    }
    return true;
}

void make_nonce12(std::uint8_t nonce[12], std::uint64_t counter) noexcept {
    nonce[0] = 0;
    nonce[1] = 0;
    nonce[2] = 0;
    nonce[3] = 0;
    write_u64_le(nonce + 4U, counter);
}

// ---------------------------------------------------------------------------
// X25519 (TweetNaCl-style 16x16-bit limbs)
// ---------------------------------------------------------------------------

using Limb = std::int64_t;
using Field = std::array<Limb, 16>;

const Field kField121665 = {0xDB41, 1, 0, 0, 0, 0, 0, 0,
                            0,      0, 0, 0, 0, 0, 0, 0};

void field_carry(Field& value) noexcept {
    for (int i = 0; i < 16; ++i) {
        value[static_cast<std::size_t>(i)] += (1LL << 16);
        const Limb carry = value[static_cast<std::size_t>(i)] >> 16;
        const int next_index = (i < 15) ? (i + 1) : 0;
        const int last = (i == 15) ? 1 : 0;
        value[static_cast<std::size_t>(next_index)] +=
            carry - 1 + 37 * (carry - 1) * last;
        value[static_cast<std::size_t>(i)] -= carry * 65536;
    }
}

void field_select(Field& left, Field& right, int bit) noexcept {
    const Limb mask = ~(static_cast<Limb>(bit) - 1);
    for (std::size_t i = 0; i < left.size(); ++i) {
        const Limb swap = mask & (left[i] ^ right[i]);
        left[i] ^= swap;
        right[i] ^= swap;
    }
}

void field_pack(std::uint8_t out[32], const Field& input) noexcept {
    Field value = input;
    field_carry(value);
    field_carry(value);
    field_carry(value);

    Field reduced{};
    for (int round = 0; round < 2; ++round) {
        reduced[0] = value[0] - 0xFFED;
        for (int i = 1; i < 15; ++i) {
            reduced[static_cast<std::size_t>(i)] =
                value[static_cast<std::size_t>(i)] - 0xFFFF -
                ((reduced[static_cast<std::size_t>(i - 1)] >> 16) & 1);
            reduced[static_cast<std::size_t>(i - 1)] &= 0xFFFF;
        }
        reduced[15] = value[15] - 0x7FFF -
                      ((reduced[14] >> 16) & 1);
        const int borrow = static_cast<int>((reduced[15] >> 16) & 1);
        reduced[14] &= 0xFFFF;
        field_select(value, reduced, 1 - borrow);
    }

    for (std::size_t i = 0; i < 16; ++i) {
        out[2U * i] = static_cast<std::uint8_t>(value[i] & 0xFF);
        out[2U * i + 1U] =
            static_cast<std::uint8_t>((value[i] >> 8) & 0xFF);
    }
}

void field_unpack(Field& out, const std::uint8_t input[32]) noexcept {
    for (std::size_t i = 0; i < 16; ++i) {
        out[i] = static_cast<Limb>(input[2U * i]) +
                 (static_cast<Limb>(input[2U * i + 1U]) << 8);
    }
    out[15] &= 0x7FFF;
}

void field_add(Field& out, const Field& left, const Field& right) noexcept {
    for (std::size_t i = 0; i < out.size(); ++i) {
        out[i] = left[i] + right[i];
    }
}

void field_sub(Field& out, const Field& left, const Field& right) noexcept {
    for (std::size_t i = 0; i < out.size(); ++i) {
        out[i] = left[i] - right[i];
    }
}

void field_mul(Field& out, const Field& left, const Field& right) noexcept {
    std::array<Limb, 31> product{};
    for (std::size_t i = 0; i < 16; ++i) {
        for (std::size_t j = 0; j < 16; ++j) {
            product[i + j] += left[i] * right[j];
        }
    }
    for (std::size_t i = 0; i < 15; ++i) {
        product[i] += 38 * product[i + 16U];
    }
    for (std::size_t i = 0; i < 16; ++i) {
        out[i] = product[i];
    }
    field_carry(out);
    field_carry(out);
}

void field_square(Field& out, const Field& value) noexcept {
    field_mul(out, value, value);
}

void field_inverse(Field& out, const Field& value) noexcept {
    Field result = value;
    for (int exponent = 253; exponent >= 0; --exponent) {
        field_square(result, result);
        if (exponent != 2 && exponent != 4) {
            field_mul(result, result, value);
        }
    }
    out = result;
}

void x25519_scalar_mult(std::uint8_t out[32],
                        const std::uint8_t scalar[32],
                        const std::uint8_t point[32]) noexcept {
    std::array<std::uint8_t, 32> clamped{};
    std::memcpy(clamped.data(), scalar, clamped.size());
    clamped[31] =
        static_cast<std::uint8_t>((clamped[31] & 127U) | 64U);
    clamped[0] = static_cast<std::uint8_t>(clamped[0] & 248U);

    Field x{};
    field_unpack(x, point);

    Field a{};
    Field b{};
    Field c{};
    Field d{};
    Field e{};
    Field f{};
    for (std::size_t i = 0; i < 16; ++i) {
        b[i] = x[i];
    }
    a[0] = 1;
    d[0] = 1;

    for (int bit_index = 254; bit_index >= 0; --bit_index) {
        const int bit = static_cast<int>(
            (clamped[static_cast<std::size_t>(bit_index >> 3)] >>
             (bit_index & 7)) &
            1);
        field_select(a, b, bit);
        field_select(c, d, bit);
        field_add(e, a, c);
        field_sub(a, a, c);
        field_add(c, b, d);
        field_sub(b, b, d);
        field_square(d, e);
        field_square(f, a);
        field_mul(a, c, a);
        field_mul(c, b, e);
        field_add(e, a, c);
        field_sub(a, a, c);
        field_square(b, a);
        field_sub(c, d, f);
        field_mul(a, c, kField121665);
        field_add(a, a, d);
        field_mul(c, c, a);
        field_mul(a, d, f);
        field_mul(d, b, x);
        field_square(b, e);
        field_select(a, b, bit);
        field_select(c, d, bit);
    }

    field_inverse(c, c);
    field_mul(a, a, c);
    field_pack(out, a);

    secure_zero(clamped.data(), clamped.size());
    secure_zero(x.data(), sizeof(x));
    secure_zero(a.data(), sizeof(a));
    secure_zero(b.data(), sizeof(b));
    secure_zero(c.data(), sizeof(c));
    secure_zero(d.data(), sizeof(d));
    secure_zero(e.data(), sizeof(e));
    secure_zero(f.data(), sizeof(f));
}

}  // namespace

void ReferenceHash::hash(std::uint8_t out[kHashSize], const std::uint8_t* data,
                         std::size_t size) const {
    blake2s_oneshot(out, kHashSize, nullptr, 0, data, size);
}

void ReferenceHash::keyed_hash(std::uint8_t* out, std::size_t out_size,
                               const std::uint8_t* key, std::size_t key_size,
                               const std::uint8_t* data,
                               std::size_t size) const {
    if (out_size == 0 || out_size > 32 || key_size > 32) {
        return;
    }
    blake2s_oneshot(out, out_size, key, key_size, data, size);
}

bool ReferenceDh::public_key(Key& out, const Key& private_key) const {
    std::array<std::uint8_t, 32> base{};
    base[0] = 9;
    x25519_scalar_mult(out.data(), private_key.data(), base.data());
    Key zero{};
    return !constant_time_equal(out.data(), zero.data(), out.size());
}

bool ReferenceDh::shared_secret(Key& out, const Key& private_key,
                                const Key& public_key) const {
    x25519_scalar_mult(out.data(), private_key.data(), public_key.data());
    Key zero{};
    return !constant_time_equal(out.data(), zero.data(), out.size());
}

void ReferenceAead::seal(std::uint8_t* out, const Key& key,
                         std::uint64_t nonce, const std::uint8_t* ad,
                         std::size_t ad_size, const std::uint8_t* plaintext,
                         std::size_t plaintext_size) const {
    std::array<std::uint8_t, 12> nonce_bytes{};
    make_nonce12(nonce_bytes.data(), nonce);
    aead_seal_raw(out, key.data(), nonce_bytes.data(), ad, ad_size, plaintext,
                  plaintext_size);
    secure_zero(nonce_bytes.data(), nonce_bytes.size());
}

bool ReferenceAead::open(std::uint8_t* out, const Key& key,
                         std::uint64_t nonce, const std::uint8_t* ad,
                         std::size_t ad_size, const std::uint8_t* ciphertext,
                         std::size_t ciphertext_size) const {
    std::array<std::uint8_t, 12> nonce_bytes{};
    make_nonce12(nonce_bytes.data(), nonce);
    const bool result = aead_open_raw(out, key.data(), nonce_bytes.data(), ad,
                                      ad_size, ciphertext, ciphertext_size);
    secure_zero(nonce_bytes.data(), nonce_bytes.size());
    return result;
}

void ReferenceAead::xseal(std::uint8_t* out, const Key& key,
                          const std::uint8_t nonce[24], const std::uint8_t* ad,
                          std::size_t ad_size,
                          const std::uint8_t* plaintext,
                          std::size_t plaintext_size) const {
    std::array<std::uint8_t, 32> subkey{};
    std::array<std::uint8_t, 12> nonce12{};
    hchacha20(subkey.data(), key.data(), nonce);
    nonce12[0] = 0;
    nonce12[1] = 0;
    nonce12[2] = 0;
    nonce12[3] = 0;
    std::memcpy(nonce12.data() + 4U, nonce + 16U, 8U);
    aead_seal_raw(out, subkey.data(), nonce12.data(), ad, ad_size, plaintext,
                  plaintext_size);
    secure_zero(subkey.data(), subkey.size());
    secure_zero(nonce12.data(), nonce12.size());
}

bool ReferenceAead::xopen(std::uint8_t* out, const Key& key,
                          const std::uint8_t nonce[24], const std::uint8_t* ad,
                          std::size_t ad_size,
                          const std::uint8_t* ciphertext,
                          std::size_t ciphertext_size) const {
    std::array<std::uint8_t, 32> subkey{};
    std::array<std::uint8_t, 12> nonce12{};
    hchacha20(subkey.data(), key.data(), nonce);
    nonce12[0] = 0;
    nonce12[1] = 0;
    nonce12[2] = 0;
    nonce12[3] = 0;
    std::memcpy(nonce12.data() + 4U, nonce + 16U, 8U);
    const bool result =
        aead_open_raw(out, subkey.data(), nonce12.data(), ad, ad_size,
                      ciphertext, ciphertext_size);
    secure_zero(subkey.data(), subkey.size());
    secure_zero(nonce12.data(), nonce12.size());
    return result;
}

ReferenceRandom::ReferenceRandom() noexcept {
    std::random_device device;
    const std::uint64_t high =
        static_cast<std::uint64_t>(device()) << 32U;
    const std::uint64_t low = static_cast<std::uint64_t>(device());
    const std::uint64_t clock_value = static_cast<std::uint64_t>(
        std::chrono::high_resolution_clock::now().time_since_epoch().count());
    state_ = high ^ low ^ clock_value ^ 0x9E3779B97F4A7C15ULL;
}

ReferenceRandom::ReferenceRandom(std::uint64_t seed) noexcept : state_(seed) {}

std::uint64_t ReferenceRandom::next() noexcept {
    state_ += 0x9E3779B97F4A7C15ULL;
    std::uint64_t value = state_;
    value = (value ^ (value >> 30U)) * 0xBF58476D1CE4E5B9ULL;
    value = (value ^ (value >> 27U)) * 0x94D049BB133111EBULL;
    return value ^ (value >> 31U);
}

void ReferenceRandom::fill(std::uint8_t* out, std::size_t size) {
    std::size_t offset = 0;
    while (offset < size) {
        const std::uint64_t value = next();
        const std::size_t take =
            (size - offset < 8U) ? (size - offset) : 8U;
        for (std::size_t i = 0; i < take; ++i) {
            out[offset + i] = static_cast<std::uint8_t>(
                (value >> (8U * i)) & 0xFFU);
        }
        offset += take;
    }
}

void chacha20poly1305_seal_raw(std::uint8_t* out, const std::uint8_t key[32],
                               const std::uint8_t nonce[12],
                               const std::uint8_t* ad, std::size_t ad_size,
                               const std::uint8_t* plaintext,
                               std::size_t plaintext_size) {
    aead_seal_raw(out, key, nonce, ad, ad_size, plaintext, plaintext_size);
}

bool chacha20poly1305_open_raw(std::uint8_t* out, const std::uint8_t key[32],
                               const std::uint8_t nonce[12],
                               const std::uint8_t* ad, std::size_t ad_size,
                               const std::uint8_t* ciphertext,
                               std::size_t ciphertext_size) {
    return aead_open_raw(out, key, nonce, ad, ad_size, ciphertext,
                         ciphertext_size);
}

void poly1305_auth_raw(std::uint8_t tag[16], const std::uint8_t key[32],
                       const std::uint8_t* message,
                       std::size_t message_size) {
    Poly1305State state;
    poly1305_init(state, key);
    poly1305_update(state, message, message_size);
    poly1305_final(state, tag);
}

}  // namespace wg
