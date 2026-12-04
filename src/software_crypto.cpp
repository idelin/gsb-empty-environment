#include "krb_fast/software_crypto.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <random>
#include <stdexcept>

namespace krb_fast {

namespace {

// ---------------------------------------------------------------------------
// SHA-1 (FIPS 180-4)
// ---------------------------------------------------------------------------

class Sha1 {
public:
    Sha1() {
        state_[0] = 0x67452301u;
        state_[1] = 0xEFCDAB89u;
        state_[2] = 0x98BADCFEu;
        state_[3] = 0x10325476u;
        state_[4] = 0xC3D2E1F0u;
    }

    void update(const std::uint8_t* data, std::size_t length) {
        bit_length_ += static_cast<std::uint64_t>(length) * 8;
        while (length > 0) {
            std::size_t take = std::min(length, static_cast<std::size_t>(64) - buffer_len_);
            std::memcpy(buffer_ + buffer_len_, data, take);
            buffer_len_ += take;
            data += take;
            length -= take;
            if (buffer_len_ == 64) {
                compress(buffer_);
                buffer_len_ = 0;
            }
        }
    }

    Bytes finalize() {
        std::uint64_t bit_length = bit_length_;
        buffer_[buffer_len_++] = 0x80;
        if (buffer_len_ > 56) {
            while (buffer_len_ < 64) buffer_[buffer_len_++] = 0x00;
            compress(buffer_);
            buffer_len_ = 0;
        }
        while (buffer_len_ < 56) buffer_[buffer_len_++] = 0x00;
        for (int i = 7; i >= 0; --i) {
            buffer_[buffer_len_++] = static_cast<std::uint8_t>((bit_length >> (8 * i)) & 0xFF);
        }
        compress(buffer_);
        Bytes digest(20);
        for (int i = 0; i < 5; ++i) {
            digest[4 * i] = static_cast<std::uint8_t>((state_[i] >> 24) & 0xFF);
            digest[4 * i + 1] = static_cast<std::uint8_t>((state_[i] >> 16) & 0xFF);
            digest[4 * i + 2] = static_cast<std::uint8_t>((state_[i] >> 8) & 0xFF);
            digest[4 * i + 3] = static_cast<std::uint8_t>(state_[i] & 0xFF);
        }
        return digest;
    }

private:
    static std::uint32_t rotl(std::uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

    void compress(const std::uint8_t block[64]) {
        std::uint32_t w[80];
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<std::uint32_t>(block[4 * i]) << 24) |
                   (static_cast<std::uint32_t>(block[4 * i + 1]) << 16) |
                   (static_cast<std::uint32_t>(block[4 * i + 2]) << 8) |
                   static_cast<std::uint32_t>(block[4 * i + 3]);
        }
        for (int i = 16; i < 80; ++i) {
            w[i] = rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        }
        std::uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3], e = state_[4];
        for (int i = 0; i < 80; ++i) {
            std::uint32_t f, k;
            if (i < 20) {
                f = (b & c) | (~b & d);
                k = 0x5A827999u;
            } else if (i < 40) {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1u;
            } else if (i < 60) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDCu;
            } else {
                f = b ^ c ^ d;
                k = 0xCA62C1D6u;
            }
            std::uint32_t temp = rotl(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = rotl(b, 30);
            b = a;
            a = temp;
        }
        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
        state_[4] += e;
    }

    std::uint32_t state_[5];
    std::uint8_t buffer_[64]{};
    std::size_t buffer_len_ = 0;
    std::uint64_t bit_length_ = 0;
};

Bytes sha1Bytes(ByteSpan data) {
    Sha1 sha;
    sha.update(data.data(), data.size());
    return sha.finalize();
}

Bytes hmacSha1Bytes(ByteSpan key, ByteSpan message) {
    constexpr std::size_t kBlock = 64;
    Bytes normalized_key(key.data(), key.data() + key.size());
    if (normalized_key.size() > kBlock) normalized_key = sha1Bytes(ByteSpan(normalized_key));
    normalized_key.resize(kBlock, 0x00);

    Bytes ipad(kBlock), opad(kBlock);
    for (std::size_t i = 0; i < kBlock; ++i) {
        ipad[i] = normalized_key[i] ^ 0x36;
        opad[i] = normalized_key[i] ^ 0x5C;
    }

    Sha1 inner;
    inner.update(ipad.data(), ipad.size());
    inner.update(message.data(), message.size());
    Bytes inner_digest = inner.finalize();

    Sha1 outer;
    outer.update(opad.data(), opad.size());
    outer.update(inner_digest.data(), inner_digest.size());
    return outer.finalize();
}

// ---------------------------------------------------------------------------
// AES (FIPS-197) with runtime-generated S-box / inverse S-box
// ---------------------------------------------------------------------------

std::uint8_t gfMul(std::uint8_t a, std::uint8_t b) {
    std::uint8_t result = 0;
    for (int i = 0; i < 8; ++i) {
        if (b & 1) result ^= a;
        bool high = (a & 0x80) != 0;
        a = static_cast<std::uint8_t>(a << 1);
        if (high) a ^= 0x1B;
        b >>= 1;
    }
    return result;
}

std::uint8_t gfInverse(std::uint8_t a) {
    if (a == 0) return 0;
    for (int b = 1; b < 256; ++b) {
        if (gfMul(a, static_cast<std::uint8_t>(b)) == 1) return static_cast<std::uint8_t>(b);
    }
    return 0;
}

std::uint8_t rotl8(std::uint8_t x, int n) {
    return static_cast<std::uint8_t>((x << n) | (x >> (8 - n)));
}

const std::array<std::uint8_t, 256>& sBox() {
    static const std::array<std::uint8_t, 256> table = [] {
        std::array<std::uint8_t, 256> t{};
        for (int i = 0; i < 256; ++i) {
            std::uint8_t inv = gfInverse(static_cast<std::uint8_t>(i));
            std::uint8_t s = inv ^ rotl8(inv, 1) ^ rotl8(inv, 2) ^
                              rotl8(inv, 3) ^ rotl8(inv, 4) ^ 0x63;
            t[i] = s;
        }
        return t;
    }();
    return table;
}

const std::array<std::uint8_t, 256>& invSBox() {
    static const std::array<std::uint8_t, 256> table = [] {
        std::array<std::uint8_t, 256> t{};
        const auto& s = sBox();
        for (int i = 0; i < 256; ++i) t[s[i]] = static_cast<std::uint8_t>(i);
        return t;
    }();
    return table;
}

class AesCipher {
public:
    AesCipher(std::int32_t etype, ByteSpan key) {
        if (etype == kEtypeAes128CtsHmacSha196 && key.size() == 16) {
            nr_ = 10;
            expandKey(key.data(), 16);
        } else if (etype == kEtypeAes256CtsHmacSha196 && key.size() == 32) {
            nr_ = 14;
            expandKey(key.data(), 32);
        } else {
            throw std::invalid_argument("SoftwareCrypto: unsupported AES etype/key length");
        }
    }

    void encryptBlock(const std::uint8_t input[16], std::uint8_t output[16]) const {
        std::uint8_t state[16];
        std::memcpy(state, input, 16);
        addRoundKey(state, 0);
        for (int round = 1; round < nr_; ++round) {
            subBytes(state, sBox());
            shiftRows(state, false);
            mixColumns(state);
            addRoundKey(state, round);
        }
        subBytes(state, sBox());
        shiftRows(state, false);
        addRoundKey(state, nr_);
        std::memcpy(output, state, 16);
    }

    void decryptBlock(const std::uint8_t input[16], std::uint8_t output[16]) const {
        std::uint8_t state[16];
        std::memcpy(state, input, 16);
        addRoundKey(state, nr_);
        for (int round = nr_ - 1; round >= 1; --round) {
            shiftRows(state, true);
            subBytes(state, invSBox());
            addRoundKey(state, round);
            invMixColumns(state);
        }
        shiftRows(state, true);
        subBytes(state, invSBox());
        addRoundKey(state, 0);
        std::memcpy(output, state, 16);
    }

private:
    void expandKey(const std::uint8_t* key, std::size_t key_len) {
        int nk = static_cast<int>(key_len / 4);  // 4 or 8
        int total_words = 4 * (nr_ + 1);
        round_keys_.assign(static_cast<std::size_t>(total_words) * 4, 0);
        for (int i = 0; i < nk; ++i) {
            round_keys_[4 * i + 0] = key[4 * i + 0];
            round_keys_[4 * i + 1] = key[4 * i + 1];
            round_keys_[4 * i + 2] = key[4 * i + 2];
            round_keys_[4 * i + 3] = key[4 * i + 3];
        }
        static const std::uint8_t rcon[11] = {
            0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1B, 0x36};
        for (int i = nk; i < total_words; ++i) {
            std::uint8_t temp[4] = {
                round_keys_[4 * (i - 1) + 0],
                round_keys_[4 * (i - 1) + 1],
                round_keys_[4 * (i - 1) + 2],
                round_keys_[4 * (i - 1) + 3]};
            if (i % nk == 0) {
                std::uint8_t rotated[4] = {temp[1], temp[2], temp[3], temp[0]};
                for (int j = 0; j < 4; ++j) temp[j] = sBox()[rotated[j]];
                temp[0] ^= rcon[i / nk];
            } else if (nk > 6 && i % nk == 4) {
                for (int j = 0; j < 4; ++j) temp[j] = sBox()[temp[j]];
            }
            for (int j = 0; j < 4; ++j) {
                round_keys_[4 * i + j] = round_keys_[4 * (i - nk) + j] ^ temp[j];
            }
        }
    }

    void addRoundKey(std::uint8_t state[16], int round) const {
        for (int i = 0; i < 16; ++i) state[i] ^= round_keys_[16 * round + i];
    }

    static void subBytes(std::uint8_t state[16], const std::array<std::uint8_t, 256>& box) {
        for (int i = 0; i < 16; ++i) state[i] = box[state[i]];
    }

    // State is column-major: state[r + 4*c] = byte at row r, column c.
    static void shiftRows(std::uint8_t state[16], bool inverse) {
        std::uint8_t tmp[16];
        std::memcpy(tmp, state, 16);
        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 4; ++c) {
                int shift = inverse ? (4 - r) % 4 : r;
                int src_c = (c + shift) % 4;
                state[r + 4 * c] = tmp[r + 4 * src_c];
            }
        }
    }

    static void mixColumns(std::uint8_t state[16]) {
        for (int c = 0; c < 4; ++c) {
            std::uint8_t* col = state + 4 * c;
            std::uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
            col[0] = gfMul(a0, 2) ^ gfMul(a1, 3) ^ gfMul(a2, 1) ^ gfMul(a3, 1);
            col[1] = gfMul(a0, 1) ^ gfMul(a1, 2) ^ gfMul(a2, 3) ^ gfMul(a3, 1);
            col[2] = gfMul(a0, 1) ^ gfMul(a1, 1) ^ gfMul(a2, 2) ^ gfMul(a3, 3);
            col[3] = gfMul(a0, 3) ^ gfMul(a1, 1) ^ gfMul(a2, 1) ^ gfMul(a3, 2);
        }
    }

    static void invMixColumns(std::uint8_t state[16]) {
        for (int c = 0; c < 4; ++c) {
            std::uint8_t* col = state + 4 * c;
            std::uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
            col[0] = gfMul(a0, 0x0E) ^ gfMul(a1, 0x0B) ^ gfMul(a2, 0x0D) ^ gfMul(a3, 0x09);
            col[1] = gfMul(a0, 0x09) ^ gfMul(a1, 0x0E) ^ gfMul(a2, 0x0B) ^ gfMul(a3, 0x0D);
            col[2] = gfMul(a0, 0x0D) ^ gfMul(a1, 0x09) ^ gfMul(a2, 0x0E) ^ gfMul(a3, 0x0B);
            col[3] = gfMul(a0, 0x0B) ^ gfMul(a1, 0x0D) ^ gfMul(a2, 0x09) ^ gfMul(a3, 0x0E);
        }
    }

    int nr_ = 10;
    Bytes round_keys_;
};

Bytes usagePrefix(KeyUsage usage) {
    Bytes prefix(4);
    storeBe32(prefix.data(), static_cast<std::uint32_t>(static_cast<std::int32_t>(usage)));
    return prefix;
}

std::mt19937_64& rng() {
    static std::mt19937_64 generator(
        static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()) ^
        reinterpret_cast<std::uintptr_t>(&generator));
    return generator;
}

}  // namespace

Bytes SoftwareCrypto::sha1(ByteSpan data) { return sha1Bytes(data); }

Bytes SoftwareCrypto::hmacSha1(ByteSpan key, ByteSpan message) {
    return hmacSha1Bytes(key, message);
}

void SoftwareCrypto::aes128EncryptBlock(const std::uint8_t key[16],
                                         const std::uint8_t input[16],
                                         std::uint8_t output[16]) {
    AesCipher cipher(kEtypeAes128CtsHmacSha196, ByteSpan(key, 16));
    cipher.encryptBlock(input, output);
}

void SoftwareCrypto::aes128DecryptBlock(const std::uint8_t key[16],
                                         const std::uint8_t input[16],
                                         std::uint8_t output[16]) {
    AesCipher cipher(kEtypeAes128CtsHmacSha196, ByteSpan(key, 16));
    cipher.decryptBlock(input, output);
}

void SoftwareCrypto::aes256EncryptBlock(const std::uint8_t key[32],
                                         const std::uint8_t input[16],
                                         std::uint8_t output[16]) {
    AesCipher cipher(kEtypeAes256CtsHmacSha196, ByteSpan(key, 32));
    cipher.encryptBlock(input, output);
}

void SoftwareCrypto::aes256DecryptBlock(const std::uint8_t key[32],
                                         const std::uint8_t input[16],
                                         std::uint8_t output[16]) {
    AesCipher cipher(kEtypeAes256CtsHmacSha196, ByteSpan(key, 32));
    cipher.decryptBlock(input, output);
}

Bytes SoftwareCrypto::aesCtsEncrypt(std::int32_t etype, ByteSpan key, ByteSpan data) {
    AesCipher cipher(etype, key);
    constexpr std::size_t kBlock = 16;
    Bytes output;
    output.reserve(data.size());

    if (data.size() % kBlock == 0) {
        std::uint8_t previous[kBlock]{};
        for (std::size_t offset = 0; offset < data.size(); offset += kBlock) {
            std::uint8_t xored[kBlock];
            for (std::size_t i = 0; i < kBlock; ++i) xored[i] = data[offset + i] ^ previous[i];
            std::uint8_t block_out[kBlock];
            cipher.encryptBlock(xored, block_out);
            output.insert(output.end(), block_out, block_out + kBlock);
            std::memcpy(previous, block_out, kBlock);
        }
        return output;
    }

    std::size_t remainder = data.size() % kBlock;
    std::size_t full_bytes = (data.size() / kBlock) * kBlock;

    // CBC-encrypt every complete block; the last complete block is P_pen.
    Bytes cbc_full;
    std::uint8_t previous[kBlock]{};
    for (std::size_t offset = 0; offset < full_bytes; offset += kBlock) {
        std::uint8_t xored[kBlock];
        for (std::size_t i = 0; i < kBlock; ++i) xored[i] = data[offset + i] ^ previous[i];
        std::uint8_t block_out[kBlock];
        cipher.encryptBlock(xored, block_out);
        cbc_full.insert(cbc_full.end(), block_out, block_out + kBlock);
        std::memcpy(previous, block_out, kBlock);
    }
    const std::uint8_t* e_pen = cbc_full.data() + cbc_full.size() - kBlock;

    // Head = CBC outputs before the penultimate full block.
    output.insert(output.end(), cbc_full.begin(), cbc_full.end() - kBlock);

    // Zero-pad the partial final plaintext and encrypt against E_pen.
    std::uint8_t padded[kBlock]{};
    for (std::size_t i = 0; i < remainder; ++i) padded[i] = data[full_bytes + i];
    std::uint8_t x_last[kBlock];
    for (std::size_t i = 0; i < kBlock; ++i) x_last[i] = padded[i] ^ e_pen[i];
    std::uint8_t e_last[kBlock];
    cipher.encryptBlock(x_last, e_last);
    output.insert(output.end(), e_last, e_last + kBlock);

    // Stolen short final ciphertext = prefix of E_pen.
    output.insert(output.end(), e_pen, e_pen + remainder);
    return output;
}

Bytes SoftwareCrypto::aesCtsDecrypt(std::int32_t etype, ByteSpan key, ByteSpan data) {
    AesCipher cipher(etype, key);
    constexpr std::size_t kBlock = 16;
    if (data.size() < kBlock) throw std::invalid_argument("CTS ciphertext too short");

    Bytes plaintext;
    plaintext.reserve(data.size());

    if (data.size() % kBlock == 0) {
        std::uint8_t previous[kBlock]{};
        for (std::size_t offset = 0; offset < data.size(); offset += kBlock) {
            std::uint8_t decrypted[kBlock];
            cipher.decryptBlock(data.data() + offset, decrypted);
            std::uint8_t plain_block[kBlock];
            for (std::size_t i = 0; i < kBlock; ++i) plain_block[i] = decrypted[i] ^ previous[i];
            plaintext.insert(plaintext.end(), plain_block, plain_block + kBlock);
            std::memcpy(previous, data.data() + offset, kBlock);
        }
        return plaintext;
    }

    std::size_t remainder = data.size() % kBlock;
    std::size_t head_len = data.size() - kBlock - remainder;

    // CBC-decrypt the head blocks.
    std::uint8_t chain[kBlock]{};
    for (std::size_t offset = 0; offset < head_len; offset += kBlock) {
        std::uint8_t decrypted[kBlock];
        cipher.decryptBlock(data.data() + offset, decrypted);
        for (std::size_t i = 0; i < kBlock; ++i) plaintext.push_back(decrypted[i] ^ chain[i]);
        std::memcpy(chain, data.data() + offset, kBlock);
    }

    const std::uint8_t* e_last = data.data() + head_len;
    const std::uint8_t* short_ct = data.data() + head_len + kBlock;

    std::uint8_t d_elast[kBlock];
    cipher.decryptBlock(e_last, d_elast);

    // Reconstruct E_pen: stolen prefix from the short ciphertext, suffix from
    // the zero-padding relation E_pen[j] = D_elast[j] for j >= remainder.
    std::uint8_t e_pen[kBlock];
    for (std::size_t i = 0; i < remainder; ++i) e_pen[i] = short_ct[i];
    for (std::size_t i = remainder; i < kBlock; ++i) e_pen[i] = d_elast[i];

    std::uint8_t p_pen[kBlock];
    cipher.decryptBlock(e_pen, p_pen);
    for (std::size_t i = 0; i < kBlock; ++i) plaintext.push_back(p_pen[i] ^ chain[i]);

    for (std::size_t i = 0; i < remainder; ++i) {
        plaintext.push_back(static_cast<std::uint8_t>(d_elast[i] ^ e_pen[i]));
    }
    return plaintext;
}

Bytes SoftwareCrypto::prfPlus(ByteSpan key, ByteSpan info, std::size_t out_len) {
    Bytes result;
    result.reserve(out_len + 20);
    std::uint8_t counter = 1;  // RFC 6113: one-octet counter
    while (result.size() < out_len) {
        Bytes message;
        message.reserve(1 + info.size());
        message.push_back(counter);
        message.insert(message.end(), info.data(), info.data() + info.size());
        Bytes block = hmacSha1Bytes(key, ByteSpan(message));
        result.insert(result.end(), block.begin(), block.end());
        ++counter;
        if (counter == 0) throw std::runtime_error("PRF+ counter overflow");
    }
    result.resize(out_len);
    return result;
}

CryptoStatus SoftwareCrypto::cf2(const Key& key1, ByteSpan pepper1,
                                 const Key& key2, ByteSpan pepper2,
                                 std::int32_t out_etype, Key& out) {
    try {
        std::size_t out_len = 0;
        if (out_etype == kEtypeAes128CtsHmacSha196) out_len = 16;
        else if (out_etype == kEtypeAes256CtsHmacSha196) out_len = 32;
        else return CryptoStatus::failure("CF2: unsupported output etype");
        if (key1.material.empty() || key2.material.empty()) {
            return CryptoStatus::failure("CF2: empty input key");
        }
        Bytes s1 = prfPlus(ByteSpan(key1.material), pepper1, out_len);
        Bytes s2 = prfPlus(ByteSpan(key2.material), pepper2, out_len);
        Bytes combined(out_len);
        for (std::size_t i = 0; i < out_len; ++i) combined[i] = s1[i] ^ s2[i];
        out = Key{out_etype, std::move(combined)};  // random-to-key is identity for AES
        return CryptoStatus::success();
    } catch (const std::exception& ex) {
        return CryptoStatus::failure(std::string("CF2 failed: ") + ex.what());
    }
}

CryptoStatus SoftwareCrypto::checksum(std::int32_t cksum_type, const Key& key,
                                     KeyUsage usage, ByteSpan data, Bytes& mac) {
    try {
        std::int32_t expected_etype = 0;
        if (cksum_type == kCksumHmacSha196Aes128) expected_etype = kEtypeAes128CtsHmacSha196;
        else if (cksum_type == kCksumHmacSha196Aes256) expected_etype = kEtypeAes256CtsHmacSha196;
        else return CryptoStatus::failure("SoftwareCrypto: unsupported checksum type");
        if (key.etype != expected_etype || !key.validAes()) {
            return CryptoStatus::failure("checksum: key etype/length does not match cksum type");
        }
        Bytes message = concatBytes({usagePrefix(usage), data});
        Bytes full = hmacSha1Bytes(ByteSpan(key.material), ByteSpan(message));
        mac.assign(full.begin(), full.begin() + 12);  // HMAC-SHA1-96
        return CryptoStatus::success();
    } catch (const std::exception& ex) {
        return CryptoStatus::failure(std::string("checksum failed: ") + ex.what());
    }
}

CryptoStatus SoftwareCrypto::aesEncrypt(const Key& key, KeyUsage usage,
                                        ByteSpan plaintext, Bytes& cipher) {
    try {
        if (!key.validAes()) return CryptoStatus::failure("aesEncrypt: unsupported key");
        constexpr std::size_t kConfounder = 16;
        Bytes confounder(kConfounder);
        std::uniform_int_distribution<int> dist(0, 255);
        for (std::uint8_t& b : confounder) b = static_cast<std::uint8_t>(dist(rng()));

        Bytes inner = concatBytes({ByteSpan(confounder), plaintext});
        Bytes encrypted = aesCtsEncrypt(key.etype, ByteSpan(key.material), ByteSpan(inner));

        Bytes mac_message = concatBytes({usagePrefix(usage), ByteSpan(inner)});
        Bytes mac_full = hmacSha1Bytes(ByteSpan(key.material), ByteSpan(mac_message));
        Bytes mac(mac_full.begin(), mac_full.begin() + 12);

        cipher = concatBytes({ByteSpan(encrypted), ByteSpan(mac)});
        return CryptoStatus::success();
    } catch (const std::exception& ex) {
        return CryptoStatus::failure(std::string("aesEncrypt failed: ") + ex.what());
    }
}

CryptoStatus SoftwareCrypto::aesDecrypt(const Key& key, KeyUsage usage,
                                        ByteSpan cipher, Bytes& plaintext) {
    try {
        if (!key.validAes()) return CryptoStatus::failure("aesDecrypt: unsupported key");
        constexpr std::size_t kMacLen = 12;
        constexpr std::size_t kConfounder = 16;
        if (cipher.size() < kMacLen + kConfounder) {
            return CryptoStatus::failure("aesDecrypt: cipher too short");
        }
        ByteSpan mac = cipher.subspan(cipher.size() - kMacLen, kMacLen);
        ByteSpan encrypted = cipher.subspan(0, cipher.size() - kMacLen);

        Bytes inner = aesCtsDecrypt(key.etype, ByteSpan(key.material), encrypted);
        if (inner.size() < kConfounder) {
            return CryptoStatus::failure("aesDecrypt: decrypted payload too short");
        }

        Bytes mac_message = concatBytes({usagePrefix(usage), ByteSpan(inner)});
        Bytes expected_full = hmacSha1Bytes(ByteSpan(key.material), ByteSpan(mac_message));
        ByteSpan expected_mac(expected_full.data(), kMacLen);
        if (!constantTimeEqual(mac, expected_mac)) {
            return CryptoStatus::failure("aesDecrypt: integrated HMAC verification failed");
        }

        plaintext = toBytes(ByteSpan(inner).subspan(kConfounder));
        return CryptoStatus::success();
    } catch (const std::exception& ex) {
        return CryptoStatus::failure(std::string("aesDecrypt failed: ") + ex.what());
    }
}

}  // namespace krb_fast
