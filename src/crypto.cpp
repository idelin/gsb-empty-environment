#include "ft_wlc/crypto.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace ft_wlc {

namespace {

constexpr std::uint32_t kSha256K[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
    0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
    0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
    0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
    0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
    0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
    0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
    0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U};

std::uint32_t rotr32(std::uint32_t value, unsigned bits) noexcept {
    return (value >> bits) | (value << (32 - bits));
}

struct Sha256Context {
    std::array<std::uint32_t, 8> state{
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};
    std::array<Byte, 64> buffer{};
    std::size_t bufferLength = 0;
    std::uint64_t bitLength = 0;
};

void sha256Compress(Sha256Context& ctx, const Byte block[64]) {
    std::array<std::uint32_t, 64> words{};
    for (std::size_t i = 0; i < 16; ++i) {
        words[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24) |
                   (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
                   (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
                   static_cast<std::uint32_t>(block[i * 4 + 3]);
    }
    for (std::size_t i = 16; i < 64; ++i) {
        std::uint32_t s0 = rotr32(words[i - 15], 7) ^
                           rotr32(words[i - 15], 18) ^ (words[i - 15] >> 3);
        std::uint32_t s1 = rotr32(words[i - 2], 17) ^
                           rotr32(words[i - 2], 19) ^ (words[i - 2] >> 10);
        words[i] = words[i - 16] + s0 + words[i - 7] + s1;
    }

    std::uint32_t a = ctx.state[0];
    std::uint32_t b = ctx.state[1];
    std::uint32_t c = ctx.state[2];
    std::uint32_t d = ctx.state[3];
    std::uint32_t e = ctx.state[4];
    std::uint32_t f = ctx.state[5];
    std::uint32_t g = ctx.state[6];
    std::uint32_t h = ctx.state[7];

    for (std::size_t i = 0; i < 64; ++i) {
        std::uint32_t s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        std::uint32_t choose = (e & f) ^ ((~e) & g);
        std::uint32_t temp1 = h + s1 + choose + kSha256K[i] + words[i];
        std::uint32_t s0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        std::uint32_t temp2 = s0 + majority;
        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    ctx.state[0] += a;
    ctx.state[1] += b;
    ctx.state[2] += c;
    ctx.state[3] += d;
    ctx.state[4] += e;
    ctx.state[5] += f;
    ctx.state[6] += g;
    ctx.state[7] += h;
}

void sha256Update(Sha256Context& ctx, ByteView input) {
    for (Byte value : input) {
        ctx.buffer[ctx.bufferLength++] = value;
        if (ctx.bufferLength == 64) {
            sha256Compress(ctx, ctx.buffer.data());
            ctx.bufferLength = 0;
        }
    }
    ctx.bitLength += input.size() * 8U;
}

Bytes sha256Final(Sha256Context& ctx) {
    std::uint64_t bitLength = ctx.bitLength;
    ctx.buffer[ctx.bufferLength++] = 0x80;
    if (ctx.bufferLength > 56) {
        while (ctx.bufferLength < 64) {
            ctx.buffer[ctx.bufferLength++] = 0;
        }
        sha256Compress(ctx, ctx.buffer.data());
        ctx.bufferLength = 0;
    }
    while (ctx.bufferLength < 56) {
        ctx.buffer[ctx.bufferLength++] = 0;
    }
    for (int shift = 56; shift >= 0; shift -= 8) {
        ctx.buffer[ctx.bufferLength++] =
            static_cast<Byte>((bitLength >> shift) & 0xffU);
    }
    sha256Compress(ctx, ctx.buffer.data());

    Bytes digest(32);
    for (std::size_t i = 0; i < 8; ++i) {
        digest[i * 4] = static_cast<Byte>((ctx.state[i] >> 24) & 0xffU);
        digest[i * 4 + 1] = static_cast<Byte>((ctx.state[i] >> 16) & 0xffU);
        digest[i * 4 + 2] = static_cast<Byte>((ctx.state[i] >> 8) & 0xffU);
        digest[i * 4 + 3] = static_cast<Byte>(ctx.state[i] & 0xffU);
    }
    return digest;
}

std::array<Byte, 256> buildAesSbox() {
    auto gfMul = [](Byte left, Byte right) -> Byte {
        unsigned result = 0;
        unsigned a = left;
        unsigned b = right;
        for (int bit = 0; bit < 8; ++bit) {
            if (b & 1U) result ^= a;
            bool high = (a & 0x80U) != 0;
            a = (a << 1) & 0xffU;
            if (high) a ^= 0x1bU;
            b >>= 1;
        }
        return static_cast<Byte>(result & 0xffU);
    };

    std::array<Byte, 256> sbox{};
    for (unsigned x = 0; x < 256; ++x) {
        Byte inverse = 0;
        if (x != 0) {
            for (unsigned y = 1; y < 256; ++y) {
                if (gfMul(static_cast<Byte>(x), static_cast<Byte>(y)) == 1) {
                    inverse = static_cast<Byte>(y);
                    break;
                }
            }
        }
        unsigned transformed = 0;
        for (int i = 0; i < 8; ++i) {
            unsigned bit = (inverse >> i) & 1U;
            bit ^= (inverse >> ((i + 4) % 8)) & 1U;
            bit ^= (inverse >> ((i + 5) % 8)) & 1U;
            bit ^= (inverse >> ((i + 6) % 8)) & 1U;
            bit ^= (inverse >> ((i + 7) % 8)) & 1U;
            transformed |= bit << i;
        }
        sbox[x] = static_cast<Byte>(transformed ^ 0x63U);
    }
    return sbox;
}

const std::array<Byte, 256>& aesSbox() {
    static const std::array<Byte, 256> sbox = buildAesSbox();
    return sbox;
}

Byte xtime(Byte value) noexcept {
    return static_cast<Byte>((static_cast<unsigned>(value) << 1) ^
                             ((value & 0x80U) ? 0x1bU : 0U));
}

void aes128ExpandKey(ByteView key, std::array<std::array<Byte, 16>, 11>& roundKeys) {
    if (key.size() != 16) {
        throw std::invalid_argument("AES-128 key must be 16 bytes");
    }
    const auto& sbox = aesSbox();
    std::array<std::uint32_t, 44> words{};
    for (std::size_t i = 0; i < 4; ++i) {
        words[i] = (static_cast<std::uint32_t>(key[i * 4]) << 24) |
                   (static_cast<std::uint32_t>(key[i * 4 + 1]) << 16) |
                   (static_cast<std::uint32_t>(key[i * 4 + 2]) << 8) |
                   static_cast<std::uint32_t>(key[i * 4 + 3]);
    }
    static const Byte rcon[10] = {0x01, 0x02, 0x04, 0x08, 0x10,
                                 0x20, 0x40, 0x80, 0x1b, 0x36};
    for (std::size_t i = 4; i < 44; ++i) {
        std::uint32_t temp = words[i - 1];
        if (i % 4 == 0) {
            temp = ((temp << 8) | (temp >> 24)) & 0xffffffffU;
            std::uint32_t substituted = 0;
            for (int byte = 0; byte < 4; ++byte) {
                unsigned shift = 24 - byte * 8;
                Byte value = static_cast<Byte>((temp >> shift) & 0xffU);
                substituted |= static_cast<std::uint32_t>(sbox[value]) << shift;
            }
            temp = substituted ^ (static_cast<std::uint32_t>(rcon[i / 4 - 1]) << 24);
        }
        words[i] = words[i - 4] ^ temp;
    }
    for (std::size_t round = 0; round < 11; ++round) {
        for (std::size_t word = 0; word < 4; ++word) {
            std::uint32_t value = words[round * 4 + word];
            roundKeys[round][word * 4] = static_cast<Byte>((value >> 24) & 0xffU);
            roundKeys[round][word * 4 + 1] = static_cast<Byte>((value >> 16) & 0xffU);
            roundKeys[round][word * 4 + 2] = static_cast<Byte>((value >> 8) & 0xffU);
            roundKeys[round][word * 4 + 3] = static_cast<Byte>(value & 0xffU);
        }
    }
}

void aes128EncryptBlock(ByteView key, const Byte input[16], Byte output[16]) {
    std::array<std::array<Byte, 16>, 11> roundKeys{};
    aes128ExpandKey(key, roundKeys);
    const auto& sbox = aesSbox();
    std::array<Byte, 16> state{};
    std::copy(input, input + 16, state.begin());

    auto addRoundKey = [&](std::size_t round) {
        for (std::size_t i = 0; i < 16; ++i) state[i] ^= roundKeys[round][i];
    };
    addRoundKey(0);

    for (int round = 1; round <= 9; ++round) {
        for (Byte& value : state) value = sbox[value];

        std::array<Byte, 16> shifted = state;
        for (unsigned row = 0; row < 4; ++row) {
            for (unsigned column = 0; column < 4; ++column) {
                unsigned sourceColumn = (column + row) % 4;
                shifted[row + 4 * column] = state[row + 4 * sourceColumn];
            }
        }
        state = shifted;

        for (unsigned column = 0; column < 4; ++column) {
            Byte* block = state.data() + 4 * column;
            Byte first = block[0];
            Byte second = block[1];
            Byte third = block[2];
            Byte fourth = block[3];
            Byte xorAll = first ^ second ^ third ^ fourth;
            block[0] = static_cast<Byte>(first ^ xorAll ^ xtime(first ^ second));
            block[1] = static_cast<Byte>(second ^ xorAll ^ xtime(second ^ third));
            block[2] = static_cast<Byte>(third ^ xorAll ^ xtime(third ^ fourth));
            block[3] = static_cast<Byte>(fourth ^ xorAll ^ xtime(fourth ^ first));
        }
        addRoundKey(static_cast<std::size_t>(round));
    }

    for (Byte& value : state) value = sbox[value];
    std::array<Byte, 16> shifted = state;
    for (unsigned row = 0; row < 4; ++row) {
        for (unsigned column = 0; column < 4; ++column) {
            unsigned sourceColumn = (column + row) % 4;
            shifted[row + 4 * column] = state[row + 4 * sourceColumn];
        }
    }
    state = shifted;
    addRoundKey(10);
    std::copy(state.begin(), state.end(), output);
}

Bytes cmacLeftShift(const Bytes& input) {
    Bytes output(16, 0);
    unsigned carry = 0;
    for (int i = 15; i >= 0; --i) {
        unsigned value = (static_cast<unsigned>(input[static_cast<std::size_t>(i)]) << 1) | carry;
        output[static_cast<std::size_t>(i)] = static_cast<Byte>(value & 0xffU);
        carry = value >> 8;
    }
    return output;
}

Bytes aesCmacSubkey(const Bytes& block, Byte rbx) {
    Bytes shifted = cmacLeftShift(block);
    if ((block[0] & 0x80U) != 0) shifted[15] ^= rbx;
    return shifted;
}

}  // namespace

Bytes sha256(ByteView input) {
    Sha256Context context;
    sha256Update(context, input);
    return sha256Final(context);
}

Bytes hmacSha256(ByteView keyView, ByteView message) {
    Bytes key = toBytes(keyView);
    if (key.size() > 64) key = sha256(key);
    key.resize(64, 0);

    Bytes innerKey(64);
    Bytes outerKey(64);
    for (std::size_t i = 0; i < 64; ++i) {
        innerKey[i] = key[i] ^ 0x36;
        outerKey[i] = key[i] ^ 0x5c;
    }

    Sha256Context inner;
    sha256Update(inner, ByteView(innerKey));
    sha256Update(inner, message);
    Bytes innerDigest = sha256Final(inner);

    Sha256Context outer;
    sha256Update(outer, ByteView(outerKey));
    sha256Update(outer, ByteView(innerDigest));
    return sha256Final(outer);
}

HmacSha256Callback builtinHmacSha256Callback() {
    return [](const Bytes& key, const Bytes& message) {
        return hmacSha256(ByteView(key), ByteView(message));
    };
}

Status kdfHashLength(const HmacSha256Callback& hmac,
                     ByteView key,
                     ByteView label,
                     ByteView context,
                     std::size_t outputBytes,
                     Bytes& output) {
    if (!hmac) return failStatus(ErrorCode::InvalidArgument, "HMAC-SHA256 callback is empty");
    if (outputBytes == 0) return failStatus(ErrorCode::InvalidArgument, "KDF output length is zero");
    if (outputBytes > 0xffffU / 8U) {
        return failStatus(ErrorCode::InvalidArgument, "KDF output length exceeds 16-bit bit length");
    }
    const std::uint16_t outputBits = static_cast<std::uint16_t>(outputBytes * 8U);
    const Bytes keyBytes = toBytes(key);
    output.clear();
    output.reserve(outputBytes + 32);

    for (std::uint16_t counter = 1; output.size() < outputBytes; ++counter) {
        if (counter == 0) return failStatus(ErrorCode::InvalidArgument, "KDF iteration counter overflow");
        Bytes block;
        block.reserve(2 + label.size() + 1 + context.size() + 2);
        block.push_back(static_cast<Byte>(counter & 0xffU));
        block.push_back(static_cast<Byte>((counter >> 8) & 0xffU));
        block.insert(block.end(), label.begin(), label.end());
        block.push_back(0x00);
        block.insert(block.end(), context.begin(), context.end());
        block.push_back(static_cast<Byte>(outputBits & 0xffU));
        block.push_back(static_cast<Byte>((outputBits >> 8) & 0xffU));

        Bytes mac = hmac(keyBytes, block);
        if (mac.size() != 32) {
            return failStatus(ErrorCode::KeyDerivationFailed,
                              "HMAC-SHA256 callback returned an unexpected digest length");
        }
        output.insert(output.end(), mac.begin(), mac.end());
    }
    output.resize(outputBytes);
    return okStatus();
}

Bytes aes128Cmac(ByteView key, ByteView message) {
    if (key.size() != 16) throw std::invalid_argument("AES-CMAC key must be 16 bytes");
    Bytes zeroBlock(16, 0);
    Bytes l(16);
    aes128EncryptBlock(key, zeroBlock.data(), l.data());
    Bytes key1 = aesCmacSubkey(l, 0x87);
    Bytes key2 = aesCmacSubkey(key1, 0x87);

    Bytes mac(16, 0);
    const std::size_t blockCount = std::max<std::size_t>(1, (message.size() + 15) / 16);
    for (std::size_t blockIndex = 0; blockIndex < blockCount; ++blockIndex) {
        Bytes block(16, 0);
        const std::size_t offset = blockIndex * 16;
        std::size_t available = message.size() >= offset ? message.size() - offset : 0;
        std::size_t take = std::min<std::size_t>(16, available);
        const bool last = blockIndex + 1 == blockCount;
        const bool completeLast = last && take == 16 && message.size() % 16 == 0;
        if (completeLast) {
            std::copy(message.begin() + offset, message.begin() + offset + 16, block.begin());
            for (std::size_t i = 0; i < 16; ++i) block[i] ^= key1[i];
        } else if (last) {
            std::copy(message.begin() + offset, message.begin() + offset + take, block.begin());
            block[take] = 0x80;
            for (std::size_t i = 0; i < 16; ++i) block[i] ^= key2[i];
        } else {
            std::copy(message.begin() + offset, message.begin() + offset + 16, block.begin());
        }
        for (std::size_t i = 0; i < 16; ++i) block[i] ^= mac[i];
        Bytes nextMac(16);
        aes128EncryptBlock(key, block.data(), nextMac.data());
        mac = nextMac;
    }
    return mac;
}

Bytes hmacSha256TruncatedMic(ByteView key, ByteView message, std::size_t micLength) {
    Bytes digest = hmacSha256(key, message);
    if (micLength > digest.size()) micLength = digest.size();
    digest.resize(micLength);
    return digest;
}

}  // namespace ft_wlc
