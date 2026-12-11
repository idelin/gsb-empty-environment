#include "gsb/bigint.hpp"

#include <iostream>
#include <string>

using namespace gsb;

namespace {

int failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

void checkString(const std::string& actual, const std::string& expected,
                 const std::string& message) {
    check(actual == expected,
          message + " got=" + actual + " expected=" + expected);
}

void checkString(const BigInt& value, const std::string& expected,
                 const std::string& message) {
    checkString(value.toString(), expected, message);
}

BigInt powerTen(int exponent) {
    BigInt result{1};
    for (int i = 0; i < exponent; ++i) result *= BigInt{10};
    return result;
}

BigInt powerTwo(int exponent) {
    BigInt result{1};
    for (int i = 0; i < exponent; ++i) result *= BigInt{2};
    return result;
}

} // namespace

int main() {
    checkString(BigInt{-1234567890123456789LL}.toString(), "-1234567890123456789",
                "negative int64 formatting");
    checkString(BigInt::parseDecimal("000123000").toString(), "123000",
                "decimal leading zeros");
    checkString(BigInt::parseDecimal("-900000000000000000000000000000").toString(),
                "-900000000000000000000000000000", "large decimal parse");

    checkString((BigInt{123} + BigInt{456}).toString(), "579", "addition");
    checkString((BigInt{123} - BigInt{456}).toString(), "-333", "subtraction");
    checkString((BigInt{-123} * BigInt{456}).toString(), "-56088",
                "signed multiplication");
    checkString((BigInt{123456789} * BigInt{987654321}).toString(),
                "121932631112635269", "64-bit multiplication");

    DivisionResult positive = divideTruncated(BigInt{7}, BigInt{3});
    checkString(positive.quotient, "2", "7/3 quotient");
    checkString(positive.remainder, "1", "7%3 remainder");

    DivisionResult negativeDividend = divideTruncated(BigInt{-7}, BigInt{3});
    checkString(negativeDividend.quotient, "-2", "-7/3 quotient");
    checkString(negativeDividend.remainder, "-1", "-7%3 remainder");

    DivisionResult negativeDivisor = divideTruncated(BigInt{7}, BigInt{-3});
    checkString(negativeDivisor.quotient, "-2", "7/-3 quotient");
    checkString(negativeDivisor.remainder, "1", "7%-3 remainder");

    DivisionResult bothNegative = divideTruncated(BigInt{-7}, BigInt{-3});
    checkString(bothNegative.quotient, "2", "-7/-3 quotient");
    checkString(bothNegative.remainder, "-1", "-7%-3 remainder");

    BigInt largeA = powerTen(100) + BigInt{123456789};
    BigInt largeB = powerTen(47) + BigInt{987654321};
    BigInt product = largeA * largeB;
    DivisionResult roundTrip = divideTruncated(product, largeB);
    check(roundTrip.quotient == largeA, "large division recovers quotient");
    check(roundTrip.remainder.isZero(), "large division remainder zero");

    BigInt dividend = powerTwo(128) + BigInt{123456789012345ULL};
    BigInt divisor = powerTwo(65) + BigInt{987654321};
    DivisionResult division = divideTruncated(dividend, divisor);
    BigInt reconstructed = division.quotient * divisor + division.remainder;
    check(reconstructed == dividend, "Knuth multi-limb division reconstruction");
    check(division.remainder.abs() < divisor.abs(), "Knuth remainder bound");

    BigInt g = gcdAbs(BigInt::parseDecimal("12345678901234567890"),
                      BigInt::parseDecimal("98765432109876543210"));
    check(g > BigInt{0}, "large gcd positive");
    check(BigInt::parseDecimal("12345678901234567890").divides(
              lcmAbs(BigInt::parseDecimal("12345678901234567890"),
                     BigInt::parseDecimal("98765432109876543210"))),
          "lcm is divisible by first operand");

    // Deterministic mixed-sign arithmetic stress.
    BigInt accumulator{0};
    for (int i = 0; i < 200; ++i) {
        BigInt term = BigInt{static_cast<std::int64_t>((i * 7919) - 1000)};
        accumulator += term * BigInt{static_cast<std::int64_t>(i + 3)};
    }
    BigInt expected = BigInt{0};
    for (int i = 0; i < 200; ++i) {
        expected += BigInt{static_cast<std::int64_t>((i * 7919) - 1000)} *
                    BigInt{static_cast<std::int64_t>(i + 3)};
    }
    check(accumulator == expected, "repeated signed accumulation");

    if (failures == 0) {
        std::cout << "test_bigint: all checks passed\n";
        return 0;
    }
    std::cerr << "test_bigint: " << failures << " failures\n";
    return 1;
}
