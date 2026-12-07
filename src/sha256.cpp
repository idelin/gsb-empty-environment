#include "vtl/sha256.hpp"

#include <cstring>

namespace vtl {

namespace {

uint32_t rotateRight(uint32_t value, uint32_t amount) {
    return (value >> amount) | (value << (32 - amount));
}

} // namespace

Sha256Digest sha256(const uint8_t* data, std::size_t length) {
    static const uint32_t kRoundConstants[64] = {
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
        0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
    };

    uint32_t hash[8] = {
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U,
    };

    const uint64_t bitLength = static_cast<uint64_t>(length) * 8ULL;
    std::size_t paddedLength = length + 1 + 8;
    paddedLength = (paddedLength + 63U) & ~static_cast<std::size_t>(63U);

    std::vector<uint8_t> buffer(paddedLength, 0);
    if (length > 0) {
        std::memcpy(buffer.data(), data, length);
    }
    buffer[length] = 0x80U;
    for (int i = 0; i < 8; ++i) {
        buffer[paddedLength - 1U - static_cast<std::size_t>(i)] =
            static_cast<uint8_t>((bitLength >> (8 * i)) & 0xFFULL);
    }

    for (std::size_t offset = 0; offset < paddedLength; offset += 64) {
        uint32_t words[64];
        for (std::size_t i = 0; i < 16; ++i) {
            words[i] = (static_cast<uint32_t>(buffer[offset + 4U * i]) << 24) |
                       (static_cast<uint32_t>(buffer[offset + 4U * i + 1U]) << 16) |
                       (static_cast<uint32_t>(buffer[offset + 4U * i + 2U]) << 8) |
                       static_cast<uint32_t>(buffer[offset + 4U * i + 3U]);
        }
        for (std::size_t i = 16; i < 64; ++i) {
            const uint32_t sigma0 =
                rotateRight(words[i - 15], 7) ^ rotateRight(words[i - 15], 18) ^
                (words[i - 15] >> 3);
            const uint32_t sigma1 =
                rotateRight(words[i - 2], 17) ^ rotateRight(words[i - 2], 19) ^
                (words[i - 2] >> 10);
            words[i] = words[i - 16] + sigma0 + words[i - 7] + sigma1;
        }

        uint32_t a = hash[0];
        uint32_t b = hash[1];
        uint32_t c = hash[2];
        uint32_t d = hash[3];
        uint32_t e = hash[4];
        uint32_t f = hash[5];
        uint32_t g = hash[6];
        uint32_t h = hash[7];

        for (std::size_t i = 0; i < 64; ++i) {
            const uint32_t bigSigma1 =
                rotateRight(e, 6) ^ rotateRight(e, 11) ^ rotateRight(e, 25);
            const uint32_t choose = (e & f) ^ ((~e) & g);
            const uint32_t temp1 = h + bigSigma1 + choose +
                                   kRoundConstants[i] + words[i];
            const uint32_t bigSigma0 =
                rotateRight(a, 2) ^ rotateRight(a, 13) ^ rotateRight(a, 22);
            const uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t temp2 = bigSigma0 + majority;

            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }

        hash[0] += a;
        hash[1] += b;
        hash[2] += c;
        hash[3] += d;
        hash[4] += e;
        hash[5] += f;
        hash[6] += g;
        hash[7] += h;
    }

    Sha256Digest digest{};
    for (std::size_t i = 0; i < 8; ++i) {
        digest[4 * i] = static_cast<uint8_t>((hash[i] >> 24) & 0xFFU);
        digest[4 * i + 1] = static_cast<uint8_t>((hash[i] >> 16) & 0xFFU);
        digest[4 * i + 2] = static_cast<uint8_t>((hash[i] >> 8) & 0xFFU);
        digest[4 * i + 3] = static_cast<uint8_t>(hash[i] & 0xFFU);
    }
    return digest;
}

Sha256Digest sha256(const std::vector<uint8_t>& bytes) {
    return sha256(bytes.data(), bytes.size());
}

std::string toHex(const Sha256Digest& digest) {
    static const char kHexDigits[] = "0123456789abcdef";
    std::string result(64, '0');
    for (std::size_t i = 0; i < digest.size(); ++i) {
        result[2 * i] = kHexDigits[digest[i] >> 4];
        result[2 * i + 1] = kHexDigits[digest[i] & 0x0FU];
    }
    return result;
}

void SignatureAuthority::trustDigest(const Sha256Digest& digest) {
    trustedDigests_.insert(digest);
}

bool SignatureAuthority::isTrusted(const Sha256Digest& digest) const {
    return trustedDigests_.find(digest) != trustedDigests_.end();
}

Status SignatureAuthority::verify(const std::vector<uint8_t>& code,
                                  const Sha256Digest& signedDigest) const {
    const Sha256Digest actual = sha256(code);
    if (actual != signedDigest) {
        return Status::fail(ErrorCode::SignatureInvalid,
                            "code digest does not match the signed digest (tampered image)");
    }
    if (!isTrusted(signedDigest)) {
        return Status::fail(ErrorCode::SignatureNotTrusted,
                            "signed digest is not present in the trusted HVCI CI policy");
    }
    return Status::success();
}

} // namespace vtl
