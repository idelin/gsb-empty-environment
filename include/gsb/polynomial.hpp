#pragma once

#include "gsb/bigint.hpp"

#include <stdexcept>
#include <string>
#include <vector>

namespace gsb {

// Coefficients are stored from low degree to high degree.
using Poly = std::vector<BigInt>;

inline int poly_degree(const Poly& polynomial) {
    for (int i = static_cast<int>(polynomial.size()) - 1; i >= 0; --i) {
        if (!polynomial[static_cast<std::size_t>(i)].is_zero()) return i;
    }
    return -1;
}

inline bool poly_is_zero(const Poly& polynomial) {
    return poly_degree(polynomial) < 0;
}

inline void poly_trim(Poly& polynomial) {
    while (!polynomial.empty() && polynomial.back().is_zero()) polynomial.pop_back();
}

inline Poly poly_trimmed(Poly polynomial) {
    poly_trim(polynomial);
    return polynomial;
}

inline Poly poly_from_strings(const std::vector<std::string>& coefficients_low_to_high) {
    Poly result;
    result.reserve(coefficients_low_to_high.size());
    for (const std::string& coefficient : coefficients_low_to_high)
        result.emplace_back(std::string_view{coefficient});
    poly_trim(result);
    return result;
}

inline BigInt poly_content(const Poly& polynomial) {
    BigInt content;
    for (const BigInt& coefficient : polynomial) {
        if (!coefficient.is_zero()) content = BigInt::gcd(content, coefficient.abs());
    }
    return content;
}

// Divides by the positive coefficient content and optionally makes the leading
// coefficient positive. The returned polynomial is primitive.
inline Poly poly_primitive(Poly polynomial, bool canonical_leading_positive = true) {
    poly_trim(polynomial);
    if (polynomial.empty()) return polynomial;
    const BigInt content = poly_content(polynomial);
    if (!content.is_zero()) {
        for (BigInt& coefficient : polynomial) coefficient /= content;
    }
    if (canonical_leading_positive && polynomial.back().negative) {
        for (BigInt& coefficient : polynomial) coefficient.negate();
    }
    return polynomial;
}

inline Poly poly_negate(const Poly& polynomial) {
    Poly result = polynomial;
    for (BigInt& coefficient : result) coefficient.negate();
    return result;
}

inline Poly poly_scale(const Poly& polynomial, const BigInt& factor) {
    Poly result;
    result.reserve(polynomial.size());
    for (const BigInt& coefficient : polynomial) result.push_back(coefficient * factor);
    poly_trim(result);
    return result;
}

inline Poly poly_derivative(const Poly& polynomial) {
    const int degree = poly_degree(polynomial);
    if (degree <= 0) return {};
    Poly derivative(static_cast<std::size_t>(degree));
    for (int i = 1; i <= degree; ++i) {
        derivative[static_cast<std::size_t>(i - 1)] =
            polynomial[static_cast<std::size_t>(i)] * BigInt(static_cast<long long>(i));
    }
    return derivative;
}

inline Poly poly_add(const Poly& left, const Poly& right) {
    Poly result(std::max(left.size(), right.size()));
    for (std::size_t i = 0; i < result.size(); ++i) {
        if (i < left.size()) result[i] += left[i];
        if (i < right.size()) result[i] += right[i];
    }
    poly_trim(result);
    return result;
}

inline Poly poly_sub(const Poly& left, const Poly& right) {
    Poly result(std::max(left.size(), right.size()));
    for (std::size_t i = 0; i < result.size(); ++i) {
        if (i < left.size()) result[i] += left[i];
        if (i < right.size()) result[i] -= right[i];
    }
    poly_trim(result);
    return result;
}

inline Poly poly_multiply(const Poly& left, const Poly& right) {
    if (poly_is_zero(left) || poly_is_zero(right)) return {};
    Poly result(left.size() + right.size() - 1);
    for (std::size_t i = 0; i < left.size(); ++i) {
        if (left[i].is_zero()) continue;
        for (std::size_t j = 0; j < right.size(); ++j) {
            if (right[j].is_zero()) continue;
            result[i + j] += left[i] * right[j];
        }
    }
    poly_trim(result);
    return result;
}

inline Poly poly_power(Poly base, int exponent) {
    if (exponent < 0) throw std::invalid_argument("negative polynomial exponent");
    Poly result{BigInt(1)};
    for (int i = 0; i < exponent; ++i) result = poly_multiply(result, base);
    return result;
}

// Exact division for a known divisor in Z[x]. The remainder must be zero.
inline Poly poly_div_exact(const Poly& numerator, const Poly& divisor) {
    if (poly_is_zero(numerator)) return {};
    const int numerator_degree = poly_degree(numerator);
    const int divisor_degree = poly_degree(divisor);
    if (divisor_degree < 0) throw std::invalid_argument("polynomial division by zero");
    if (numerator_degree < divisor_degree)
        throw std::runtime_error("exact polynomial division requires degree ordering");

    Poly remainder = numerator;
    Poly quotient(static_cast<std::size_t>(numerator_degree - divisor_degree + 1));
    const BigInt& leading_divisor = divisor[static_cast<std::size_t>(divisor_degree)];
    int current_degree = numerator_degree;

    while (current_degree >= divisor_degree) {
        const BigInt& leading_remainder = remainder[static_cast<std::size_t>(current_degree)];
        const BigInt quotient_coefficient = leading_remainder / leading_divisor;
        const int quotient_index = current_degree - divisor_degree;
        quotient[static_cast<std::size_t>(quotient_index)] = quotient_coefficient;
        for (int j = 0; j <= divisor_degree; ++j) {
            remainder[static_cast<std::size_t>(quotient_index + j)] -=
                quotient_coefficient * divisor[static_cast<std::size_t>(j)];
        }
        while (current_degree >= 0 &&
               remainder[static_cast<std::size_t>(current_degree)].is_zero()) {
            --current_degree;
        }
    }
    if (current_degree >= 0) {
        for (int i = 0; i <= current_degree; ++i) {
            if (!remainder[static_cast<std::size_t>(i)].is_zero())
                throw std::runtime_error("polynomial exact division left a nonzero remainder");
        }
    }
    poly_trim(quotient);
    return quotient;
}

// Pseudo-remainder: lc(B)^(deg A-deg B+1) A = Q B + R, with deg R < deg B.
// The returned polynomial is not primitive-normalized; callers normalize it.
inline Poly poly_pseudo_remainder(Poly a, const Poly& b) {
    poly_trim(a);
    const int degree_b = poly_degree(b);
    if (degree_b < 0) return a;
    const BigInt leading_b = b[static_cast<std::size_t>(degree_b)];

    while (poly_degree(a) >= degree_b) {
        const int degree_a = poly_degree(a);
        const int shift = degree_a - degree_b;
        const BigInt leading_a = a[static_cast<std::size_t>(degree_a)];
        for (BigInt& coefficient : a) coefficient *= leading_b;
        for (int j = 0; j <= degree_b; ++j) {
            a[static_cast<std::size_t>(shift + j)] -=
                leading_a * b[static_cast<std::size_t>(j)];
        }
        poly_trim(a);
    }
    return a;
}

using ModPoly = std::vector<std::uint64_t>;

inline std::uint64_t bigint_mod_prime(const BigInt& value, std::uint64_t modulus) {
    const BigInt remainder = value % BigInt(static_cast<long long>(modulus));
    std::uint64_t residue = remainder.is_zero() ? 0 : remainder.limbs[0];
    if (value.sign() < 0 && residue != 0) residue = modulus - residue;
    return residue % modulus;
}

inline void mod_poly_trim(ModPoly& polynomial) {
    while (!polynomial.empty() && polynomial.back() == 0) polynomial.pop_back();
}

inline ModPoly poly_to_mod(const Poly& polynomial, std::uint64_t modulus) {
    ModPoly result;
    result.reserve(polynomial.size());
    for (const BigInt& coefficient : polynomial)
        result.push_back(bigint_mod_prime(coefficient, modulus));
    mod_poly_trim(result);
    return result;
}

inline std::uint64_t mod_mul(std::uint64_t left, std::uint64_t right,
                             std::uint64_t modulus) {
    if (modulus <= 1000000009ULL) return (left * right) % modulus;
    return static_cast<std::uint64_t>(
        (static_cast<BigInt::u128>(left) * right) % modulus);
}

inline ModPoly mod_pseudo_remainder(ModPoly a, const ModPoly& b,
                                    std::uint64_t modulus) {
    mod_poly_trim(a);
    const int degree_b = static_cast<int>(b.size()) - 1;
    if (degree_b < 0) return a;
    const std::uint64_t leading_b = b[static_cast<std::size_t>(degree_b)];

    while (static_cast<int>(a.size()) - 1 >= degree_b) {
        const int degree_a = static_cast<int>(a.size()) - 1;
        const int shift = degree_a - degree_b;
        const std::uint64_t leading_a = a[static_cast<std::size_t>(degree_a)];
        for (std::uint64_t& coefficient : a)
            coefficient = mod_mul(coefficient, leading_b, modulus);
        for (int j = 0; j <= degree_b; ++j) {
            const std::uint64_t subtrahend =
                mod_mul(leading_a, b[static_cast<std::size_t>(j)], modulus);
            std::uint64_t& destination = a[static_cast<std::size_t>(shift + j)];
            destination = destination >= subtrahend
                ? destination - subtrahend
                : modulus - (subtrahend - destination);
        }
        mod_poly_trim(a);
    }
    return a;
}

inline std::uint64_t mod_inverse_prime(std::uint64_t value, std::uint64_t modulus) {
    long long old_remainder = static_cast<long long>(value);
    long long remainder = static_cast<long long>(modulus);
    long long old_coefficient = 1;
    long long coefficient = 0;
    while (remainder != 0) {
        const long long quotient = old_remainder / remainder;
        long long next_remainder = old_remainder - quotient * remainder;
        old_remainder = remainder;
        remainder = next_remainder;
        long long next_coefficient = old_coefficient - quotient * coefficient;
        old_coefficient = coefficient;
        coefficient = next_coefficient;
    }
    old_coefficient %= static_cast<long long>(modulus);
    if (old_coefficient < 0) old_coefficient += static_cast<long long>(modulus);
    return static_cast<std::uint64_t>(old_coefficient);
}

// Standard polynomial remainder over F_p using the inverse of b's leading
// coefficient. This is the modular Euclidean workhorse.
inline ModPoly mod_poly_remainder(ModPoly a, const ModPoly& b,
                                  std::uint64_t modulus) {
    mod_poly_trim(a);
    const int degree_b = static_cast<int>(b.size()) - 1;
    if (degree_b < 0) return a;
    const std::uint64_t inverse_leading_b =
        mod_inverse_prime(b[static_cast<std::size_t>(degree_b)], modulus);

    while (static_cast<int>(a.size()) - 1 >= degree_b) {
        const int degree_a = static_cast<int>(a.size()) - 1;
        const int shift = degree_a - degree_b;
        const std::uint64_t factor =
            mod_mul(a[static_cast<std::size_t>(degree_a)], inverse_leading_b, modulus);
        for (int j = 0; j <= degree_b; ++j) {
            const std::uint64_t subtrahend =
                mod_mul(factor, b[static_cast<std::size_t>(j)], modulus);
            std::uint64_t& destination = a[static_cast<std::size_t>(shift + j)];
            destination = destination >= subtrahend
                ? destination - subtrahend
                : modulus - (subtrahend - destination);
        }
        mod_poly_trim(a);
    }
    return a;
}

inline int mod_poly_gcd_degree(const Poly& left, const Poly& right,
                               std::uint64_t modulus) {
    ModPoly a = poly_to_mod(left, modulus);
    ModPoly b = poly_to_mod(right, modulus);
    while (!b.empty()) {
        ModPoly remainder = mod_poly_remainder(a, b, modulus);
        a = std::move(b);
        b = std::move(remainder);
    }
    return static_cast<int>(a.size()) - 1;
}

// Returns true only when a good-reduction modular GCD is constant. A nonconstant
// modular GCD means the exact integer GCD is nonconstant for this prime choice.
inline bool modular_gcd_is_one(const Poly& left, const Poly& right) {
    static const std::uint64_t primes[] = {
        1000000007ULL, 1000000009ULL, 998244353ULL, 1004535809ULL,
        469762049ULL, 167772161ULL, 754974721ULL, 1000003ULL,
        1000033ULL, 1000037ULL, 1000039ULL, 1000081ULL,
        1000099ULL, 1000117ULL, 1000121ULL, 1000133ULL,
        1000151ULL, 1000159ULL, 1000171ULL, 1000183ULL
    };
    for (std::uint64_t prime : primes) {
        if (bigint_mod_prime(left.back(), prime) == 0) continue;
        return mod_poly_gcd_degree(left, right, prime) == 0;
    }
    return false;
}

inline int poly_x_valuation(const Poly& polynomial) {
    for (int i = 0; i < static_cast<int>(polynomial.size()); ++i)
        if (!polynomial[static_cast<std::size_t>(i)].is_zero()) return i;
    return -1;
}

inline Poly poly_shift_down(const Poly& polynomial, int amount) {
    if (amount <= 0) return polynomial;
    Poly result;
    result.reserve(polynomial.size() - static_cast<std::size_t>(amount));
    for (std::size_t i = static_cast<std::size_t>(amount); i < polynomial.size(); ++i)
        result.push_back(polynomial[i]);
    return result;
}

inline Poly poly_shift_up(const Poly& polynomial, int amount) {
    if (amount <= 0) return polynomial;
    Poly result(polynomial.size() + static_cast<std::size_t>(amount));
    for (std::size_t i = 0; i < polynomial.size(); ++i)
        result[i + static_cast<std::size_t>(amount)] = polynomial[i];
    poly_trim(result);
    return result;
}

// Primitive GCD in Q[x], returned as a primitive integer polynomial with a
// positive leading coefficient.
inline Poly poly_gcd(Poly a, Poly b) {
    poly_trim(a);
    poly_trim(b);
    if (a.empty()) return poly_primitive(std::move(b));
    if (b.empty()) return poly_primitive(std::move(a));

    const int valuation_a = poly_x_valuation(a);
    const int valuation_b = poly_x_valuation(b);
    const int common_x_power = std::min(valuation_a, valuation_b);
    a = poly_shift_down(a, common_x_power);
    b = poly_shift_down(b, common_x_power);
    a = poly_primitive(std::move(a));
    b = poly_primitive(std::move(b));

    // Fast certified coprimality path. For a prime p with p not dividing the
    // leading coefficient of a, the primitive integer gcd reduces with its
    // full degree and divides both reductions. Hence a degree-zero modular
    // gcd proves the integer gcd is one. Nonconstant modular gcd falls through
    // to the exact fraction-free Euclidean algorithm.
    Poly reduced_gcd;
    if (modular_gcd_is_one(a, b)) {
        reduced_gcd = Poly{BigInt(1)};
    } else {
        while (!b.empty()) {
            Poly remainder = poly_pseudo_remainder(a, b);
            if (remainder.empty()) {
                a = std::move(b);
                break;
            }
            remainder = poly_primitive(std::move(remainder));
            a = std::move(b);
            b = std::move(remainder);
        }
        reduced_gcd = poly_primitive(std::move(a));
    }
    return poly_shift_up(reduced_gcd, common_x_power);
}

inline BigInt poly_eval(const Poly& polynomial, const BigInt& x) {
    if (polynomial.empty()) return {};
    BigInt value;
    for (int i = poly_degree(polynomial); i >= 0; --i) {
        value *= x;
        value += polynomial[static_cast<std::size_t>(i)];
    }
    return value;
}

// Sign of P(num / 2^exponent). The returned integer is 2^(exponent*degree)
// times P(num/2^exponent), so its sign is exact and no rational division occurs.
inline int poly_dyadic_sign(const Poly& polynomial, const BigInt& numerator, int exponent) {
    const int degree = poly_degree(polynomial);
    if (degree < 0) return 0;
    BigInt scaled = polynomial[static_cast<std::size_t>(degree)];
    int accumulated_shift = 0;
    for (int j = degree - 1; j >= 0; --j) {
        accumulated_shift += exponent;
        BigInt coefficient_term =
            polynomial[static_cast<std::size_t>(j)] << static_cast<std::size_t>(accumulated_shift);
        scaled *= numerator;
        scaled += coefficient_term;
    }
    return scaled.sign();
}

// Exact evaluation of P(p/q), scaled by q^degree. Returns the sign of P(p/q).
inline int poly_rational_sign(const Poly& polynomial, const BigInt& numerator,
                              const BigInt& denominator) {
    const int degree = poly_degree(polynomial);
    if (degree < 0) return 0;
    BigInt scaled = polynomial[static_cast<std::size_t>(degree)];
    BigInt denominator_power = denominator;
    for (int j = degree - 1; j >= 0; --j) {
        scaled *= numerator;
        scaled += polynomial[static_cast<std::size_t>(j)] * denominator_power;
        denominator_power *= denominator;
    }
    return scaled.sign();
}

inline BigInt poly_rational_eval_scaled(const Poly& polynomial, const BigInt& numerator,
                                        const BigInt& denominator) {
    const int degree = poly_degree(polynomial);
    if (degree < 0) return {};
    BigInt scaled = polynomial[static_cast<std::size_t>(degree)];
    BigInt denominator_power = denominator;
    for (int j = degree - 1; j >= 0; --j) {
        scaled *= numerator;
        scaled += polynomial[static_cast<std::size_t>(j)] * denominator_power;
        denominator_power *= denominator;
    }
    return scaled;
}

} // namespace gsb
