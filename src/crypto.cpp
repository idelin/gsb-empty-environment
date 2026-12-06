#include "av2/crypto.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>

namespace av2 {
namespace {

constexpr std::uint32_t rotr32(std::uint32_t value, unsigned amount) noexcept {
    return (value >> amount) | (value << (32U - amount));
}

constexpr std::array<std::uint32_t, 64> kSha256Constants = {
    0x428A2F98U, 0x71374491U, 0xB5C0FBCFU, 0xE9B5DBA5U,
    0x3956C25BU, 0x59F111F1U, 0x923F82A4U, 0xAB1C5ED5U,
    0xD807AA98U, 0x12835B01U, 0x243185BEU, 0x550C7DC3U,
    0x72BE5D74U, 0x80DEB1FEU, 0x9BDC06A7U, 0xC19BF174U,
    0xE49B69C1U, 0xEFBE4786U, 0x0FC19DC6U, 0x240CA1CCU,
    0x2DE92C6FU, 0x4A7484AAU, 0x5CB0A9DCU, 0x76F988DAU,
    0x983E5152U, 0xA831C66DU, 0xB00327C8U, 0xBF597FC7U,
    0xC6E00BF3U, 0xD5A79147U, 0x06CA6351U, 0x14292967U,
    0x27B70A85U, 0x2E1B2138U, 0x4D2C6DFCU, 0x53380D13U,
    0x650A7354U, 0x766A0ABBU, 0x81C2C92EU, 0x92722C85U,
    0xA2BFE8A1U, 0xA81A664BU, 0xC24B8B70U, 0xC76C51A3U,
    0xD192E819U, 0xD6990624U, 0xF40E3585U, 0x106AA070U,
    0x19A4C116U, 0x1E376C08U, 0x2748774CU, 0x34B0BCB5U,
    0x391C0CB3U, 0x4ED8AA4AU, 0x5B9CCA4FU, 0x682E6FF3U,
    0x748F82EEU, 0x78A5636FU, 0x84C87814U, 0x8CC70208U,
    0x90BEFFFAU, 0xA4506CEBU, 0xBEF9A3F7U, 0xC67178F2U,
};

constexpr std::uint8_t xtime(std::uint8_t value) noexcept {
    return static_cast<std::uint8_t>((value << 1U) ^
                                     ((value >> 7U) * 0x1BU));
}

constexpr std::uint8_t gmul(std::uint8_t left, std::uint8_t right) noexcept {
    std::uint8_t product = 0;
    std::uint8_t a = left;
    std::uint8_t b = right;
    for (unsigned i = 0; i < 8; ++i) {
        if ((b & 1U) != 0U) {
            product ^= a;
        }
        a = xtime(a);
        b = static_cast<std::uint8_t>(b >> 1U);
    }
    return product;
}

constexpr std::uint8_t gfInverse(std::uint8_t value) noexcept {
    if (value == 0) {
        return 0;
    }
    for (unsigned candidate = 1; candidate < 256; ++candidate) {
        if (gmul(value, static_cast<std::uint8_t>(candidate)) == 1U) {
            return static_cast<std::uint8_t>(candidate);
        }
    }
    return 0;
}

constexpr std::uint8_t rotl8(std::uint8_t value, unsigned amount) noexcept {
    return static_cast<std::uint8_t>((value << amount) |
                                     (value >> (8U - amount)));
}

std::array<std::uint8_t, 256> makeSBox() noexcept {
    std::array<std::uint8_t, 256> box{};
    for (unsigned i = 0; i < 256; ++i) {
        const std::uint8_t inv = gfInverse(static_cast<std::uint8_t>(i));
        box[i] = static_cast<std::uint8_t>(
            inv ^ rotl8(inv, 1) ^ rotl8(inv, 2) ^ rotl8(inv, 3) ^
            rotl8(inv, 4) ^ 0x63U);
    }
    return box;
}

const std::array<std::uint8_t, 256> kSBox = makeSBox();

std::array<std::uint8_t, 256> makeInverseSBox() noexcept {
    std::array<std::uint8_t, 256> inverse{};
    for (unsigned i = 0; i < 256; ++i) {
        inverse[kSBox[i]] = static_cast<std::uint8_t>(i);
    }
    return inverse;
}

const std::array<std::uint8_t, 256> kInverseSBox = makeInverseSBox();

constexpr std::array<std::uint8_t, 11> kRcon = {
    0x00U, 0x01U, 0x02U, 0x04U, 0x08U, 0x10U,
    0x20U, 0x40U, 0x80U, 0x1BU, 0x36U,
};

std::uint32_t loadBigEndian32(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 24U) |
           (static_cast<std::uint32_t>(data[1]) << 16U) |
           (static_cast<std::uint32_t>(data[2]) << 8U) |
           static_cast<std::uint32_t>(data[3]);
}

void storeBigEndian32(std::uint32_t value, std::uint8_t* data) noexcept {
    data[0] = static_cast<std::uint8_t>(value >> 24U);
    data[1] = static_cast<std::uint8_t>(value >> 16U);
    data[2] = static_cast<std::uint8_t>(value >> 8U);
    data[3] = static_cast<std::uint8_t>(value);
}

void xor16(std::uint8_t* destination, const std::uint8_t* source) noexcept {
    for (std::size_t i = 0; i < 16; ++i) {
        destination[i] ^= source[i];
    }
}

void aesShiftRows(std::uint8_t state[16]) noexcept {
    std::uint8_t copy[16];
    std::memcpy(copy, state, 16);
    for (std::size_t row = 0; row < 4; ++row) {
        for (std::size_t column = 0; column < 4; ++column) {
            state[4 * column + row] = copy[4 * ((column + row) % 4) + row];
        }
    }
}

void aesInverseShiftRows(std::uint8_t state[16]) noexcept {
    std::uint8_t copy[16];
    std::memcpy(copy, state, 16);
    for (std::size_t row = 0; row < 4; ++row) {
        for (std::size_t column = 0; column < 4; ++column) {
            state[4 * column + row] = copy[4 * ((column + 4 - row) % 4) + row];
        }
    }
}

void aesMixColumns(std::uint8_t state[16]) noexcept {
    for (std::size_t column = 0; column < 4; ++column) {
        std::uint8_t* c = state + 4 * column;
        const std::uint8_t a0 = c[0];
        const std::uint8_t a1 = c[1];
        const std::uint8_t a2 = c[2];
        const std::uint8_t a3 = c[3];
        c[0] = static_cast<std::uint8_t>(gmul(a0, 2) ^ gmul(a1, 3) ^ a2 ^ a3);
        c[1] = static_cast<std::uint8_t>(a0 ^ gmul(a1, 2) ^ gmul(a2, 3) ^ a3);
        c[2] = static_cast<std::uint8_t>(a0 ^ a1 ^ gmul(a2, 2) ^ gmul(a3, 3));
        c[3] = static_cast<std::uint8_t>(gmul(a0, 3) ^ a1 ^ a2 ^ gmul(a3, 2));
    }
}

void aesInverseMixColumns(std::uint8_t state[16]) noexcept {
    for (std::size_t column = 0; column < 4; ++column) {
        std::uint8_t* c = state + 4 * column;
        const std::uint8_t a0 = c[0];
        const std::uint8_t a1 = c[1];
        const std::uint8_t a2 = c[2];
        const std::uint8_t a3 = c[3];
        c[0] = static_cast<std::uint8_t>(gmul(a0, 14) ^ gmul(a1, 11) ^
                                         gmul(a2, 13) ^ gmul(a3, 9));
        c[1] = static_cast<std::uint8_t>(gmul(a0, 9) ^ gmul(a1, 14) ^
                                         gmul(a2, 11) ^ gmul(a3, 13));
        c[2] = static_cast<std::uint8_t>(gmul(a0, 13) ^ gmul(a1, 9) ^
                                         gmul(a2, 14) ^ gmul(a3, 11));
        c[3] = static_cast<std::uint8_t>(gmul(a0, 11) ^ gmul(a1, 13) ^
                                         gmul(a2, 9) ^ gmul(a3, 14));
    }
}

}  // namespace

Sha256::Sha256() noexcept : state_{0x6A09E667U, 0xBB67AE85U, 0x3C6EF372U,
                                     0xA54FF53AU, 0x510E527FU, 0x9B05688CU,
                                     0x1F83D9ABU, 0x5BE0CD19U},
                             buffer_{},
                             buffered_(0),
                             totalBytes_(0) {}

void Sha256::compress(const std::uint8_t* block) noexcept {
    std::uint32_t schedule[64];
    for (std::size_t i = 0; i < 16; ++i) {
        schedule[i] = loadBigEndian32(block + 4 * i);
    }
    for (std::size_t i = 16; i < 64; ++i) {
        const std::uint32_t s0 = rotr32(schedule[i - 15], 7) ^
                                 rotr32(schedule[i - 15], 18) ^
                                 (schedule[i - 15] >> 3U);
        const std::uint32_t s1 = rotr32(schedule[i - 2], 17) ^
                                 rotr32(schedule[i - 2], 19) ^
                                 (schedule[i - 2] >> 10U);
        schedule[i] = schedule[i - 16] + s0 + schedule[i - 7] + s1;
    }

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    std::uint32_t f = state_[5];
    std::uint32_t g = state_[6];
    std::uint32_t h = state_[7];

    for (std::size_t i = 0; i < 64; ++i) {
        const std::uint32_t s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        const std::uint32_t choose = (e & f) ^ ((~e) & g);
        const std::uint32_t temp1 =
            h + s1 + choose + kSha256Constants[i] + schedule[i];
        const std::uint32_t s0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t temp2 = s0 + majority;

        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
}

void Sha256::update(const std::uint8_t* data, std::size_t size) noexcept {
    if (size == 0) {
        return;
    }
    totalBytes_ += size;
    std::size_t offset = 0;
    if (buffered_ != 0) {
        const std::size_t take = std::min(size, 64 - buffered_);
        std::memcpy(buffer_.data() + buffered_, data, take);
        buffered_ += take;
        offset += take;
        if (buffered_ == 64) {
            compress(buffer_.data());
            buffered_ = 0;
        }
    }
    while (offset + 64 <= size) {
        compress(data + offset);
        offset += 64;
    }
    if (offset < size) {
        std::memcpy(buffer_.data(), data + offset, size - offset);
        buffered_ = size - offset;
    }
}

void Sha256::update(const Bytes& data) noexcept {
    update(data.data(), data.size());
}

Digest256 Sha256::finish() noexcept {
    const std::uint64_t bitLength = totalBytes_ * 8U;
    buffer_[buffered_++] = 0x80U;
    if (buffered_ > 56) {
        while (buffered_ < 64) {
            buffer_[buffered_++] = 0;
        }
        compress(buffer_.data());
        buffered_ = 0;
    }
    while (buffered_ < 56) {
        buffer_[buffered_++] = 0;
    }
    storeBigEndian32(static_cast<std::uint32_t>(bitLength >> 32U),
                     buffer_.data() + 56);
    storeBigEndian32(static_cast<std::uint32_t>(bitLength),
                     buffer_.data() + 60);
    compress(buffer_.data());

    Digest256 digest{};
    for (std::size_t i = 0; i < 8; ++i) {
        storeBigEndian32(state_[i], digest.data() + 4 * i);
    }
    secureZero(state_.data(), sizeof(state_));
    secureZero(buffer_.data(), buffer_.size());
    return digest;
}

Digest256 sha256(const std::uint8_t* data, std::size_t size) noexcept {
    Sha256 context;
    context.update(data, size);
    return context.finish();
}

Digest256 sha256(const Bytes& data) noexcept {
    return sha256(data.data(), data.size());
}

Digest256 hmacSha256(const std::uint8_t* key,
                     std::size_t keySize,
                     const std::uint8_t* message,
                     std::size_t messageSize) noexcept {
    std::array<std::uint8_t, 64> innerPad{};
    std::array<std::uint8_t, 64> outerPad{};
    std::uint8_t shortenedKey[32]{};
    const std::uint8_t* usedKey = key;
    std::size_t usedKeySize = keySize;

    if (keySize > 64) {
        const Digest256 digest = sha256(key, keySize);
        std::memcpy(shortenedKey, digest.data(), digest.size());
        usedKey = shortenedKey;
        usedKeySize = digest.size();
    }

    for (std::size_t i = 0; i < 64; ++i) {
        const std::uint8_t byte = i < usedKeySize ? usedKey[i] : 0;
        innerPad[i] = static_cast<std::uint8_t>(byte ^ 0x36U);
        outerPad[i] = static_cast<std::uint8_t>(byte ^ 0x5CU);
    }

    Sha256 inner;
    inner.update(innerPad.data(), innerPad.size());
    inner.update(message, messageSize);
    const Digest256 innerDigest = inner.finish();

    Sha256 outer;
    outer.update(outerPad.data(), outerPad.size());
    outer.update(innerDigest.data(), innerDigest.size());
    const Digest256 result = outer.finish();

    secureZero(innerPad.data(), innerPad.size());
    secureZero(outerPad.data(), outerPad.size());
    secureZero(shortenedKey, sizeof(shortenedKey));
    return result;
}

Digest256 hmacSha256(const Bytes& key, const Bytes& message) noexcept {
    return hmacSha256(key.data(), key.size(), message.data(), message.size());
}

std::vector<std::uint8_t> pbkdf2HmacSha256(const std::uint8_t* password,
                                           std::size_t passwordSize,
                                           const std::uint8_t* salt,
                                           std::size_t saltSize,
                                           std::uint32_t iterations,
                                           std::size_t outputSize) {
    if (iterations == 0 || outputSize == 0) {
        return {};
    }
    constexpr std::uint64_t kMaxOutput =
        32ULL * std::numeric_limits<std::uint32_t>::max();
    if (outputSize > kMaxOutput) {
        return {};
    }

    std::vector<std::uint8_t> output(outputSize);
    std::vector<std::uint8_t> blockSalt(saltSize + 4);
    if (saltSize != 0) {
        std::memcpy(blockSalt.data(), salt, saltSize);
    }

    std::size_t produced = 0;
    std::uint32_t blockIndex = 1;
    Digest256 u{};
    Digest256 accumulator{};

    while (produced < outputSize) {
        blockSalt[saltSize + 0] = static_cast<std::uint8_t>(blockIndex >> 24U);
        blockSalt[saltSize + 1] = static_cast<std::uint8_t>(blockIndex >> 16U);
        blockSalt[saltSize + 2] = static_cast<std::uint8_t>(blockIndex >> 8U);
        blockSalt[saltSize + 3] = static_cast<std::uint8_t>(blockIndex);

        u = hmacSha256(password, passwordSize, blockSalt.data(),
                       blockSalt.size());
        accumulator = u;
        for (std::uint32_t round = 1; round < iterations; ++round) {
            u = hmacSha256(password, passwordSize, u.data(), u.size());
            for (std::size_t i = 0; i < accumulator.size(); ++i) {
                accumulator[i] ^= u[i];
            }
        }
        const std::size_t take = std::min(accumulator.size(),
                                          outputSize - produced);
        std::memcpy(output.data() + produced, accumulator.data(), take);
        produced += take;
        ++blockIndex;
    }

    secureZero(u.data(), u.size());
    secureZero(accumulator.data(), accumulator.size());
    secureZero(blockSalt.data(), blockSalt.size());
    return output;
}

Aes128::Aes128(const Key128& key) noexcept {
    for (std::size_t i = 0; i < key.size(); ++i) {
        roundKeys_[i] = key[i];
    }
    for (std::size_t word = 4; word < 44; ++word) {
        std::uint8_t temp[4];
        std::memcpy(temp, roundKeys_.data() + 4 * (word - 1), 4);
        if (word % 4 == 0) {
            const std::uint8_t first = temp[0];
            temp[0] = static_cast<std::uint8_t>(kSBox[temp[1]] ^
                                                kRcon[word / 4]);
            temp[1] = kSBox[temp[2]];
            temp[2] = kSBox[temp[3]];
            temp[3] = kSBox[first];
        }
        for (std::size_t i = 0; i < 4; ++i) {
            roundKeys_[4 * word + i] =
                static_cast<std::uint8_t>(roundKeys_[4 * (word - 4) + i] ^
                                          temp[i]);
        }
    }
}

Aes128::~Aes128() {
    secureZero(roundKeys_.data(), roundKeys_.size());
}

void Aes128::encryptBlock(const std::uint8_t input[16],
                          std::uint8_t output[16]) const noexcept {
    std::uint8_t state[16];
    std::memcpy(state, input, 16);
    xor16(state, roundKeys_.data());

    for (std::size_t round = 1; round <= 10; ++round) {
        for (std::size_t i = 0; i < 16; ++i) {
            state[i] = kSBox[state[i]];
        }
        aesShiftRows(state);
        if (round != 10) {
            aesMixColumns(state);
        }
        xor16(state, roundKeys_.data() + 16 * round);
    }
    std::memcpy(output, state, 16);
    secureZero(state, sizeof(state));
}

void Aes128::decryptBlock(const std::uint8_t input[16],
                          std::uint8_t output[16]) const noexcept {
    std::uint8_t state[16];
    std::memcpy(state, input, 16);
    xor16(state, roundKeys_.data() + 16 * 10);

    for (std::size_t round = 10; round-- > 0;) {
        aesInverseShiftRows(state);
        for (std::size_t i = 0; i < 16; ++i) {
            state[i] = kInverseSBox[state[i]];
        }
        xor16(state, roundKeys_.data() + 16 * round);
        if (round != 0) {
            aesInverseMixColumns(state);
        }
    }
    std::memcpy(output, state, 16);
    secureZero(state, sizeof(state));
}

bool aes128CbcEncryptPkcs7(const Key128& key,
                           const Iv& iv,
                           const std::uint8_t* plaintext,
                           std::size_t plaintextSize,
                           Bytes& ciphertext) {
    if (plaintextSize != 0 && plaintext == nullptr) {
        return false;
    }
    const std::size_t padding = 16 - (plaintextSize % 16);
    if (plaintextSize > std::numeric_limits<std::size_t>::max() - padding) {
        return false;
    }
    const std::size_t total = plaintextSize + padding;
    ciphertext.assign(total, 0);

    Aes128 cipher(key);
    std::uint8_t previous[16];
    std::memcpy(previous, iv.data(), 16);
    std::uint8_t block[16];

    for (std::size_t offset = 0; offset < total; offset += 16) {
        for (std::size_t i = 0; i < 16; ++i) {
            const std::size_t position = offset + i;
            const std::uint8_t byte =
                position < plaintextSize
                    ? plaintext[position]
                    : static_cast<std::uint8_t>(padding);
            block[i] = static_cast<std::uint8_t>(byte ^ previous[i]);
        }
        cipher.encryptBlock(block, ciphertext.data() + offset);
        std::memcpy(previous, ciphertext.data() + offset, 16);
    }

    secureZero(block, sizeof(block));
    secureZero(previous, sizeof(previous));
    return true;
}

CbcStatus aes128CbcDecryptPkcs7(const Key128& key,
                                const Iv& iv,
                                const std::uint8_t* ciphertext,
                                std::size_t ciphertextSize,
                                Bytes& plaintext) {
    if (ciphertextSize == 0 || ciphertextSize % 16 != 0 ||
        ciphertext == nullptr) {
        return CbcStatus::InvalidLength;
    }

    Bytes buffer(ciphertextSize);
    Aes128 cipher(key);
    std::uint8_t previous[16];
    std::memcpy(previous, iv.data(), 16);
    std::uint8_t block[16];

    for (std::size_t offset = 0; offset < ciphertextSize; offset += 16) {
        cipher.decryptBlock(ciphertext + offset, block);
        for (std::size_t i = 0; i < 16; ++i) {
            buffer[offset + i] =
                static_cast<std::uint8_t>(block[i] ^ previous[i]);
        }
        std::memcpy(previous, ciphertext + offset, 16);
    }

    const std::size_t lastBlock = ciphertextSize - 16;
    const std::uint8_t padding = buffer[lastBlock + 15];
    const bool invalidLength = padding == 0 || padding > 16;
    const std::uint8_t clampPadding = padding > 16 ? 0 : padding;
    const std::size_t paddingStart = 16 - clampPadding;

    std::uint8_t mismatch = 0;
    for (std::size_t i = 0; i < 16; ++i) {
        const std::uint8_t inPadding =
            i >= paddingStart ? static_cast<std::uint8_t>(0xFFU) : 0;
        mismatch |= static_cast<std::uint8_t>(
            inPadding & (buffer[lastBlock + i] ^ padding));
    }

    if (invalidLength || mismatch != 0) {
        secureZero(buffer.data(), buffer.size());
        secureZero(block, sizeof(block));
        secureZero(previous, sizeof(previous));
        return CbcStatus::InvalidPadding;
    }

    const std::size_t plaintextSize = ciphertextSize - padding;
    plaintext.assign(buffer.begin(), buffer.begin() + plaintextSize);
    secureZero(buffer.data(), buffer.size());
    secureZero(block, sizeof(block));
    secureZero(previous, sizeof(previous));
    return CbcStatus::Ok;
}

Digest256 deriveFrameAuthKey(const Key128& nek) noexcept {
    static constexpr char kDomain[] = "HPAV2-PAYLOAD-AUTH-v1";
    Sha256 context;
    context.update(reinterpret_cast<const std::uint8_t*>(kDomain),
                   sizeof(kDomain) - 1);
    context.update(nek.data(), nek.size());
    return context.finish();
}

}  // namespace av2
