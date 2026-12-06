#include "ble_smp/p256.hpp"

#include <cstring>
#include <limits>

namespace ble_smp {
namespace {

using UInt64 = std::uint64_t;

struct Product128 {
    UInt64 low;
    UInt64 high;
};

Product128 multiplyUInt64(UInt64 left, UInt64 right) {
    const UInt64 leftLow = static_cast<std::uint32_t>(left);
    const UInt64 leftHigh = left >> 32;
    const UInt64 rightLow = static_cast<std::uint32_t>(right);
    const UInt64 rightHigh = right >> 32;

    const UInt64 lowLow = leftLow * rightLow;
    const UInt64 lowHigh = leftLow * rightHigh;
    const UInt64 highLow = leftHigh * rightLow;
    const UInt64 highHigh = leftHigh * rightHigh;

    const UInt64 middle = (lowLow >> 32) +
                          static_cast<std::uint32_t>(lowHigh) +
                          static_cast<std::uint32_t>(highLow);
    const UInt64 low = static_cast<std::uint32_t>(lowLow) | (middle << 32);
    const UInt64 high = highHigh + (lowHigh >> 32) + (highLow >> 32) +
                         (middle >> 32);
    return {low, high};
}

struct U256 {
    UInt64 limb[4]{};
};

std::uint8_t hexNibble(char value) {
    if (value >= '0' && value <= '9') {
        return static_cast<std::uint8_t>(value - '0');
    }
    if (value >= 'a' && value <= 'f') {
        return static_cast<std::uint8_t>(value - 'a' + 10);
    }
    if (value >= 'A' && value <= 'F') {
        return static_cast<std::uint8_t>(value - 'A' + 10);
    }
    return 0;
}

UInt64 loadBigEndian64(const std::uint8_t *pointer) {
    UInt64 value = 0;
    for (std::size_t index = 0; index < 8; ++index) {
        value = (value << 8) | pointer[index];
    }
    return value;
}

UInt64 loadLittleEndian64(const std::uint8_t *pointer) {
    UInt64 value = 0;
    for (int index = 7; index >= 0; --index) {
        value = (value << 8) | pointer[index];
    }
    return value;
}

void storeLittleEndian64(UInt64 value, std::uint8_t *pointer) {
    for (std::size_t index = 0; index < 8; ++index) {
        pointer[index] = static_cast<std::uint8_t>(value & 0xFFU);
        value >>= 8;
    }
}

U256 fromBigEndianBytes(const Bytes32 &bytes) {
    U256 value;
    for (std::size_t limb = 0; limb < 4; ++limb) {
        value.limb[limb] = loadBigEndian64(bytes.data() + 24 - limb * 8);
    }
    return value;
}

U256 fromLittleEndianBytes(const Bytes32 &bytes) {
    U256 value;
    for (std::size_t limb = 0; limb < 4; ++limb) {
        value.limb[limb] = loadLittleEndian64(bytes.data() + limb * 8);
    }
    return value;
}

void toLittleEndianBytes(const U256 &value, Bytes32 &bytes) {
    for (std::size_t limb = 0; limb < 4; ++limb) {
        storeLittleEndian64(value.limb[limb], bytes.data() + limb * 8);
    }
}

U256 fromHex(const char *text) {
    Bytes32 bytes{};
    for (std::size_t index = 0; index < 32; ++index) {
        bytes[index] = static_cast<std::uint8_t>((hexNibble(text[index * 2]) << 4) |
                                                 hexNibble(text[index * 2 + 1]));
    }
    return fromBigEndianBytes(bytes);
}

int compare(const U256 &left, const U256 &right) {
    for (int limb = 3; limb >= 0; --limb) {
        if (left.limb[limb] != right.limb[limb]) {
            return left.limb[limb] < right.limb[limb] ? -1 : 1;
        }
    }
    return 0;
}

bool isZero(const U256 &value) {
    return value.limb[0] == 0 && value.limb[1] == 0 &&
           value.limb[2] == 0 && value.limb[3] == 0;
}

bool addWithCarry(const U256 &left, const U256 &right, U256 &result) {
    UInt64 carry = 0;
    for (std::size_t limb = 0; limb < 4; ++limb) {
        const UInt64 firstSum = left.limb[limb] + right.limb[limb];
        const UInt64 firstCarry = firstSum < left.limb[limb] ? 1U : 0U;
        const UInt64 total = firstSum + carry;
        const UInt64 secondCarry = total < firstSum ? 1U : 0U;
        result.limb[limb] = total;
        carry = firstCarry | secondCarry;
    }
    return carry != 0;
}

bool subtractWithBorrow(const U256 &left, const U256 &right, U256 &result) {
    UInt64 borrow = 0;
    for (std::size_t limb = 0; limb < 4; ++limb) {
        const UInt64 borrowAdd = borrow;
        const bool rightOverflow = right.limb[limb] >
                                   std::numeric_limits<UInt64>::max() - borrowAdd;
        const UInt64 rightValue = right.limb[limb] + borrowAdd;
        result.limb[limb] = left.limb[limb] - rightValue;
        borrow = (rightOverflow || left.limb[limb] < rightValue) ? 1U : 0U;
    }
    return borrow != 0;
}

bool shiftLeftOne(U256 &value) {
    UInt64 carry = 0;
    for (std::size_t limb = 0; limb < 4; ++limb) {
        const UInt64 overflow = value.limb[limb] >> 63;
        value.limb[limb] = (value.limb[limb] << 1) | carry;
        carry = overflow;
    }
    return carry != 0;
}

void shiftRightOne(U256 &value) {
    UInt64 carry = 0;
    for (int limb = 3; limb >= 0; --limb) {
        const UInt64 lowBit = value.limb[limb] & 1U;
        value.limb[limb] = (value.limb[limb] >> 1) | (carry << 63);
        carry = lowBit;
    }
}

U256 moduloUInt512(const UInt64 *limbs, const U256 &modulus) {
    U256 remainder{};
    for (int bit = 511; bit >= 0; --bit) {
        const bool carry = shiftLeftOne(remainder);
        const std::uint8_t bitValue = static_cast<std::uint8_t>(
            (limbs[bit / 64] >> (bit % 64)) & 1U);
        remainder.limb[0] |= bitValue;

        if (carry || compare(remainder, modulus) >= 0) {
            U256 reduced{};
            subtractWithBorrow(remainder, modulus, reduced);
            remainder = reduced;
        }
    }
    return remainder;
}

U256 multiplyModulo(const U256 &left, const U256 &right, const U256 &modulus) {
    UInt64 product[8]{};
    for (std::size_t leftLimb = 0; leftLimb < 4; ++leftLimb) {
        UInt64 carry = 0;
        for (std::size_t rightLimb = 0; rightLimb < 4; ++rightLimb) {
            const std::size_t index = leftLimb + rightLimb;
            const Product128 productValue =
                multiplyUInt64(left.limb[leftLimb], right.limb[rightLimb]);

            const UInt64 firstLow = productValue.low + product[index];
            const UInt64 firstCarry = firstLow < productValue.low ? 1U : 0U;
            const UInt64 low = firstLow + carry;
            const UInt64 secondCarry = low < firstLow ? 1U : 0U;

            product[index] = low;
            carry = productValue.high + firstCarry + secondCarry;
        }
        product[leftLimb + 4] = carry;
    }
    return moduloUInt512(product, modulus);
}

U256 addModulo(const U256 &left, const U256 &right, const U256 &modulus) {
    U256 sum{};
    const bool carry = addWithCarry(left, right, sum);
    if (!carry) {
        if (compare(sum, modulus) >= 0) {
            U256 reduced{};
            subtractWithBorrow(sum, modulus, reduced);
            return reduced;
        }
        return sum;
    }

    UInt64 wide[8] = {
        sum.limb[0], sum.limb[1], sum.limb[2], sum.limb[3],
        static_cast<UInt64>(carry), 0, 0, 0
    };
    return moduloUInt512(wide, modulus);
}

U256 subtractModulo(const U256 &left, const U256 &right, const U256 &modulus) {
    if (compare(left, right) >= 0) {
        U256 result{};
        subtractWithBorrow(left, right, result);
        return result;
    }

    U256 difference{};
    subtractWithBorrow(right, left, difference);
    U256 result{};
    subtractWithBorrow(modulus, difference, result);
    return result;
}

U256 powerModulo(U256 base, U256 exponent, const U256 &modulus) {
    U256 result{1, 0, 0, 0};
    while (!isZero(exponent)) {
        if ((exponent.limb[0] & 1U) != 0) {
            result = multiplyModulo(result, base, modulus);
        }
        base = multiplyModulo(base, base, modulus);
        shiftRightOne(exponent);
    }
    return result;
}

const U256 kCurveP = fromHex(
    "ffffffff00000001000000000000000000000000ffffffffffffffffffffffff");
const U256 kCurveN = fromHex(
    "ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551");
const U256 kCurveB = fromHex(
    "5ac635d8aa3a93e7b3ebbd55769886bc651d06b0cc53b0f63bce3c3e27d2604b");
const U256 kGeneratorX = fromHex(
    "6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296");
const U256 kGeneratorY = fromHex(
    "4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5");
const U256 kOne{1, 0, 0, 0};
const U256 kTwo{2, 0, 0, 0};
const U256 kThree{3, 0, 0, 0};
const U256 kFour{4, 0, 0, 0};
const U256 kEight{8, 0, 0, 0};

struct Point {
    U256 x{};
    U256 y{};
    U256 z{};
    bool infinity = true;
};

Point doublePoint(const Point &point) {
    if (point.infinity || isZero(point.y)) {
        return Point{};
    }

    const U256 zSquared = multiplyModulo(point.z, point.z, kCurveP);
    const U256 zToFourth = multiplyModulo(zSquared, zSquared, kCurveP);
    const U256 xSquared = multiplyModulo(point.x, point.x, kCurveP);
    const U256 ySquared = multiplyModulo(point.y, point.y, kCurveP);
    const U256 yToFourth = multiplyModulo(ySquared, ySquared, kCurveP);
    const U256 xTimesYSquared = multiplyModulo(point.x, ySquared, kCurveP);
    const U256 fourXTimesYSquared = multiplyModulo(kFour, xTimesYSquared, kCurveP);

    const U256 threeXSquared = multiplyModulo(kThree, xSquared, kCurveP);
    const U256 threeZToFourth = multiplyModulo(kThree, zToFourth, kCurveP);
    const U256 slopeNumerator = subtractModulo(threeXSquared, threeZToFourth, kCurveP);

    const U256 slopeSquared = multiplyModulo(slopeNumerator, slopeNumerator, kCurveP);
    const U256 twoS = addModulo(fourXTimesYSquared, fourXTimesYSquared, kCurveP);
    const U256 resultX = subtractModulo(slopeSquared, twoS, kCurveP);

    const U256 sMinusX = subtractModulo(fourXTimesYSquared, resultX, kCurveP);
    const U256 slopeTimesSMinusX = multiplyModulo(slopeNumerator, sMinusX, kCurveP);
    const U256 eightYToFourth = multiplyModulo(kEight, yToFourth, kCurveP);
    const U256 resultY = subtractModulo(slopeTimesSMinusX, eightYToFourth, kCurveP);

    const U256 yTimesZ = multiplyModulo(point.y, point.z, kCurveP);
    const U256 resultZ = addModulo(yTimesZ, yTimesZ, kCurveP);

    return {resultX, resultY, resultZ, false};
}

Point addPoints(const Point &left, const Point &right) {
    if (left.infinity) {
        return right;
    }
    if (right.infinity) {
        return left;
    }

    const U256 leftZSquared = multiplyModulo(left.z, left.z, kCurveP);
    const U256 rightZSquared = multiplyModulo(right.z, right.z, kCurveP);
    const U256 leftZToCube = multiplyModulo(leftZSquared, left.z, kCurveP);
    const U256 rightZToCube = multiplyModulo(rightZSquared, right.z, kCurveP);

    const U256 u1 = multiplyModulo(left.x, rightZSquared, kCurveP);
    const U256 u2 = multiplyModulo(right.x, leftZSquared, kCurveP);
    const U256 s1 = multiplyModulo(left.y, rightZToCube, kCurveP);
    const U256 s2 = multiplyModulo(right.y, leftZToCube, kCurveP);

    if (compare(u1, u2) == 0) {
        if (compare(s1, s2) != 0) {
            return Point{};
        }
        return doublePoint(left);
    }

    const U256 h = subtractModulo(u2, u1, kCurveP);
    const U256 r = subtractModulo(s2, s1, kCurveP);
    const U256 hSquared = multiplyModulo(h, h, kCurveP);
    const U256 hCubed = multiplyModulo(hSquared, h, kCurveP);
    const U256 u1HSquared = multiplyModulo(u1, hSquared, kCurveP);
    const U256 twoU1HSquared = addModulo(u1HSquared, u1HSquared, kCurveP);

    const U256 rSquared = multiplyModulo(r, r, kCurveP);
    const U256 resultX = subtractModulo(
        subtractModulo(rSquared, hCubed, kCurveP), twoU1HSquared, kCurveP);

    const U256 u1HSquaredMinusX = subtractModulo(u1HSquared, resultX, kCurveP);
    const U256 rTimesValue = multiplyModulo(r, u1HSquaredMinusX, kCurveP);
    const U256 s1HCubed = multiplyModulo(s1, hCubed, kCurveP);
    const U256 resultY = subtractModulo(rTimesValue, s1HCubed, kCurveP);

    const U256 zProduct = multiplyModulo(left.z, right.z, kCurveP);
    const U256 resultZ = multiplyModulo(zProduct, h, kCurveP);

    return {resultX, resultY, resultZ, false};
}

Point scalarMultiply(const U256 &scalar, const Point &base) {
    Point result{};
    for (int bit = 255; bit >= 0; --bit) {
        if (!result.infinity) {
            result = doublePoint(result);
        }
        if (((scalar.limb[bit / 64] >> (bit % 64)) & 1U) != 0) {
            if (result.infinity) {
                result = base;
            } else {
                result = addPoints(result, base);
            }
        }
    }
    return result;
}

Point toAffine(const Point &point) {
    if (point.infinity) {
        return Point{};
    }

    U256 exponent = kCurveP;
    subtractWithBorrow(exponent, kTwo, exponent);
    const U256 zInverse = powerModulo(point.z, exponent, kCurveP);
    const U256 zInverseSquared = multiplyModulo(zInverse, zInverse, kCurveP);
    const U256 zInverseCubed = multiplyModulo(zInverseSquared, zInverse, kCurveP);

    return {
        multiplyModulo(point.x, zInverseSquared, kCurveP),
        multiplyModulo(point.y, zInverseCubed, kCurveP),
        kOne,
        false
    };
}

bool coordinatesOnCurve(const U256 &x, const U256 &y) {
    if (compare(x, kCurveP) >= 0 || compare(y, kCurveP) >= 0) {
        return false;
    }

    const U256 ySquared = multiplyModulo(y, y, kCurveP);
    const U256 xSquared = multiplyModulo(x, x, kCurveP);
    const U256 xCubed = multiplyModulo(xSquared, x, kCurveP);
    const U256 threeX = multiplyModulo(kThree, x, kCurveP);
    const U256 xCubedMinusThreeX = subtractModulo(xCubed, threeX, kCurveP);
    const U256 rightHandSide = addModulo(xCubedMinusThreeX, kCurveB, kCurveP);
    return compare(ySquared, rightHandSide) == 0;
}

U256 reduceScalarModuloOrder(const Bytes32 &privateKeyWire) {
    const U256 scalar = fromLittleEndianBytes(privateKeyWire);
    UInt64 limbs[8] = {
        scalar.limb[0], scalar.limb[1], scalar.limb[2], scalar.limb[3], 0, 0, 0, 0
    };
    return moduloUInt512(limbs, kCurveN);
}

} // namespace

bool operator==(const P256PublicKey &left, const P256PublicKey &right) {
    return left.x == right.x && left.y == right.y;
}

bool P256::isOnCurve(const Bytes32 &xWireLittleEndian, const Bytes32 &yWireLittleEndian) {
    const U256 x = fromLittleEndianBytes(xWireLittleEndian);
    const U256 y = fromLittleEndianBytes(yWireLittleEndian);
    return coordinatesOnCurve(x, y);
}

Status P256::validatePublicKey(const P256PublicKey &publicKey) {
    const U256 x = fromLittleEndianBytes(publicKey.x);
    const U256 y = fromLittleEndianBytes(publicKey.y);

    if (compare(x, kCurveP) >= 0 || compare(y, kCurveP) >= 0) {
        return Status::CurveInvalid;
    }
    if (isZero(x) && isZero(y)) {
        return Status::PointAtInfinity;
    }
    if (!coordinatesOnCurve(x, y)) {
        return Status::CurveInvalid;
    }
    return Status::Ok;
}

Status P256::deriveSharedSecret(const Bytes32 &privateKeyWireLittleEndian,
                                const P256PublicKey &peerPublicKey,
                                Bytes32 &sharedSecretWireLittleEndian) {
    const Status validation = validatePublicKey(peerPublicKey);
    if (validation != Status::Ok) {
        return validation;
    }

    const U256 scalar = reduceScalarModuloOrder(privateKeyWireLittleEndian);

    if (isZero(scalar)) {
        return Status::InvalidParameter;
    }

    const U256 peerX = fromLittleEndianBytes(peerPublicKey.x);
    const U256 peerY = fromLittleEndianBytes(peerPublicKey.y);
    const Point peer{peerX, peerY, kOne, false};
    const Point shared = toAffine(scalarMultiply(scalar, peer));
    if (shared.infinity) {
        return Status::CurveInvalid;
    }

    toLittleEndianBytes(shared.x, sharedSecretWireLittleEndian);
    return Status::Ok;
}

Status P256::publicKeyFromPrivate(const Bytes32 &privateKeyWireLittleEndian,
                                  P256PublicKey &publicKey) {
    const U256 scalar = reduceScalarModuloOrder(privateKeyWireLittleEndian);
    if (isZero(scalar)) {
        return Status::InvalidParameter;
    }

    const Point generator{kGeneratorX, kGeneratorY, kOne, false};
    const Point publicPoint = toAffine(scalarMultiply(scalar, generator));
    if (publicPoint.infinity) {
        return Status::CryptoFailure;
    }

    toLittleEndianBytes(publicPoint.x, publicKey.x);
    toLittleEndianBytes(publicPoint.y, publicKey.y);
    return Status::Ok;
}

Status P256::generateKeyPair(const RandomSource &randomSource, P256KeyPair &keyPair) {
    if (!randomSource) {
        return Status::RngFailure;
    }

    for (std::size_t attempt = 0; attempt < 16; ++attempt) {
        Bytes32 randomScalar{};
        if (!randomSource(randomScalar.data(), randomScalar.size())) {
            return Status::RngFailure;
        }

        const U256 scalar = reduceScalarModuloOrder(randomScalar);
        if (isZero(scalar)) {
            continue;
        }

        Bytes32 normalizedPrivateKey{};
        toLittleEndianBytes(scalar, normalizedPrivateKey);
        P256KeyPair candidate{};
        candidate.privateKey = normalizedPrivateKey;
        const Status keyStatus = publicKeyFromPrivate(normalizedPrivateKey, candidate.publicKey);
        if (keyStatus != Status::Ok) {
            continue;
        }

        keyPair = candidate;
        return Status::Ok;
    }
    return Status::RngFailure;
}

} // namespace ble_smp
