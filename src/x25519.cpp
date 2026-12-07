#include "eap_ikev2/crypto.hpp"

#include <array>
#include <cstring>

namespace eap_ikev2 {

namespace {

using Fe = std::array<std::uint64_t, 4>;
using U128 = __uint128_t;

constexpr std::uint64_t MASK63 = (1ULL << 63) - 1;
const Fe FIELD_P = {
    0xffffffffffffffedULL,
    0xffffffffffffffffULL,
    0xffffffffffffffffULL,
    0x7fffffffffffffffULL
};

Fe loadFe(const Bytes& bytes) {
    if (bytes.size() != X25519_KEY_LENGTH) {
        throw EngineError(ErrorCode::CryptoFailure, "X25519 key must be 32 bytes");
    }
    Bytes normalized = bytes;
    normalized[31] &= 0x7f;
    Fe value{};
    for (int limb = 0; limb < 4; ++limb) {
        std::uint64_t word = 0;
        for (int byte = 0; byte < 8; ++byte) {
            word |= static_cast<std::uint64_t>(normalized[limb * 8 + byte]) << (8 * byte);
        }
        value[limb] = word;
    }
    return value;
}

Bytes storeFe(const Fe& value) {
    Bytes result(X25519_KEY_LENGTH, 0);
    for (int limb = 0; limb < 4; ++limb) {
        for (int byte = 0; byte < 8; ++byte) {
            result[limb * 8 + byte] = static_cast<std::uint8_t>((value[limb] >> (8 * byte)) & 0xff);
        }
    }
    result[31] &= 0x7f;
    return result;
}

int compareFe(const Fe& left, const Fe& right) {
    for (int i = 3; i >= 0; --i) {
        if (left[i] != right[i]) return left[i] < right[i] ? -1 : 1;
    }
    return 0;
}

Fe subtractNoBorrow(const Fe& left, const Fe& right) {
    Fe result{};
    std::uint64_t borrow = 0;
    for (int i = 0; i < 4; ++i) {
        std::uint64_t temporary = left[i] - right[i];
        std::uint64_t firstBorrow = left[i] < right[i] ? 1ULL : 0ULL;
        std::uint64_t difference = temporary - borrow;
        std::uint64_t secondBorrow = temporary < borrow ? 1ULL : 0ULL;
        borrow = firstBorrow | secondBorrow;
        result[i] = difference;
    }
    if (borrow != 0) throw EngineError(ErrorCode::CryptoFailure, "internal field subtraction underflow");
    return result;
}

Fe reduceProduct(std::array<std::uint64_t, 8> product) {
    for (int iteration = 0; iteration < 12; ++iteration) {
        std::array<std::uint64_t, 8> reduced{};
        const std::uint64_t low[4] = {
            product[0], product[1], product[2], product[3] & MASK63
        };
        const std::uint64_t high[5] = {
            (product[3] >> 63) | (product[4] << 1),
            (product[4] >> 63) | (product[5] << 1),
            (product[5] >> 63) | (product[6] << 1),
            (product[6] >> 63) | (product[7] << 1),
            product[7] >> 63
        };

        U128 carry = 0;
        for (int i = 0; i < 8; ++i) {
            U128 current = carry;
            if (i < 4) current += low[i];
            if (i < 5) current += static_cast<U128>(high[i]) * 19U;
            reduced[i] = static_cast<std::uint64_t>(current);
            carry = current >> 64;
        }

        bool below255 = (reduced[3] & (1ULL << 63)) == 0 &&
                         reduced[4] == 0 && reduced[5] == 0 &&
                         reduced[6] == 0 && reduced[7] == 0;
        if (below255) {
            Fe result = {reduced[0], reduced[1], reduced[2], reduced[3]};
            if (compareFe(result, FIELD_P) >= 0) result = subtractNoBorrow(result, FIELD_P);
            return result;
        }
        product = reduced;
    }
    throw EngineError(ErrorCode::CryptoFailure, "Curve25519 reduction did not converge");
}

Fe fieldMul(const Fe& left, const Fe& right) {
    std::array<std::uint64_t, 8> product{};
    for (int i = 0; i < 4; ++i) {
        U128 carry = 0;
        for (int j = 0; j < 4; ++j) {
            U128 current = static_cast<U128>(left[i]) * right[j] + product[i + j] + carry;
            product[i + j] = static_cast<std::uint64_t>(current);
            carry = current >> 64;
        }
        U128 tail = static_cast<U128>(product[i + 4]) + carry;
        product[i + 4] = static_cast<std::uint64_t>(tail);
        if ((tail >> 64) != 0 && i + 5 < 8) {
            product[i + 5] += static_cast<std::uint64_t>(tail >> 64);
        }
    }
    return reduceProduct(product);
}

Fe fieldAdd(const Fe& left, const Fe& right) {
    std::array<std::uint64_t, 8> product{};
    U128 carry = 0;
    for (int i = 0; i < 4; ++i) {
        U128 current = static_cast<U128>(left[i]) + right[i] + carry;
        product[i] = static_cast<std::uint64_t>(current);
        carry = current >> 64;
    }
    product[4] = static_cast<std::uint64_t>(carry);
    return reduceProduct(product);
}

Fe fieldNeg(const Fe& value) {
    return subtractNoBorrow(FIELD_P, value);
}

Fe fieldSub(const Fe& left, const Fe& right) {
    return fieldAdd(left, fieldNeg(right));
}

Fe fieldPow(const Fe& base, const Fe& exponent) {
    Fe result = {1, 0, 0, 0};
    Fe current = base;
    for (int bit = 0; bit < 255; ++bit) {
        if ((exponent[bit / 64] >> (bit % 64)) & 1ULL) {
            result = fieldMul(result, current);
        }
        current = fieldMul(current, current);
    }
    return result;
}

void conditionalSwap(Fe& left, Fe& right, std::uint64_t swap) {
    std::uint64_t mask = 0ULL - swap;
    for (int i = 0; i < 4; ++i) {
        std::uint64_t difference = mask & (left[i] ^ right[i]);
        left[i] ^= difference;
        right[i] ^= difference;
    }
}

Bytes curve25519ScalarMultiply(const Bytes& privateKey, const Bytes& peerPublicKey) {
    if (privateKey.size() != X25519_KEY_LENGTH) {
        throw EngineError(ErrorCode::CryptoFailure, "X25519 private key must be 32 bytes");
    }
    Bytes scalar = privateKey;
    scalar[0] &= 248;
    scalar[31] &= 127;
    scalar[31] |= 64;

    Fe u = loadFe(peerPublicKey);
    Fe x2 = {1, 0, 0, 0};
    Fe z2 = {0, 0, 0, 0};
    Fe x3 = u;
    Fe z3 = {1, 0, 0, 0};

    std::uint64_t swap = 0;
    for (int bit = 254; bit >= 0; --bit) {
        std::uint64_t scalarBit = (scalar[bit / 8] >> (bit % 8)) & 1U;
        swap ^= scalarBit;
        conditionalSwap(x2, x3, swap);
        conditionalSwap(z2, z3, swap);
        swap = 0;

        Fe a = fieldAdd(x2, z2);
        Fe aa = fieldMul(a, a);
        Fe b = fieldSub(x2, z2);
        Fe bb = fieldMul(b, b);
        Fe e = fieldSub(aa, bb);

        Fe c = fieldAdd(x3, z3);
        Fe d = fieldSub(x3, z3);
        Fe da = fieldMul(d, a);
        Fe cb = fieldMul(c, b);

        Fe sum = fieldAdd(da, cb);
        Fe difference = fieldSub(da, cb);
        x3 = fieldMul(sum, sum);
        Fe differenceSquared = fieldMul(difference, difference);
        z3 = fieldMul(u, differenceSquared);

        x2 = fieldMul(aa, bb);
        Fe a24 = {121665, 0, 0, 0};
        Fe adjusted = fieldAdd(aa, fieldMul(e, a24));
        z2 = fieldMul(e, adjusted);

        conditionalSwap(x2, x3, scalarBit);
        conditionalSwap(z2, z3, scalarBit);
    }

    Fe inverseZ = fieldPow(z2, subtractNoBorrow(FIELD_P, {2, 0, 0, 0}));
    Fe shared = fieldMul(x2, inverseZ);
    return storeFe(shared);
}

} // namespace

X25519KeyPair generateX25519KeyPair(RandomSource& random) {
    X25519KeyPair pair;
    pair.privateKey = random.randomBytes(X25519_KEY_LENGTH);
    pair.publicKey = x25519PublicKey(pair.privateKey);
    return pair;
}

Bytes x25519PublicKey(const Bytes& privateKey) {
    Bytes basepoint(X25519_KEY_LENGTH, 0);
    basepoint[0] = 9;
    return curve25519ScalarMultiply(privateKey, basepoint);
}

Bytes x25519SharedSecret(const Bytes& privateKey, const Bytes& peerPublicKey) {
    Bytes shared = curve25519ScalarMultiply(privateKey, peerPublicKey);
    if (isAllZero(shared)) {
        throw EngineError(ErrorCode::CryptoFailure, "X25519 shared secret is all zero");
    }
    return shared;
}

} // namespace eap_ikev2
