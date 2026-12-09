#pragma once

#include "gsb/bigint.hpp"

#include <algorithm>
#include <cstdint>
#include <random>
#include <vector>

namespace gsb {

inline bool miller_rabin_prime(const BigInt& n) {
    if (n < BigInt(2)) return false;
    static const std::uint64_t small_primes[] = {
        2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47,
        53, 59, 61, 67, 71, 73, 79, 83, 89, 97, 101, 103, 107, 109, 113
    };
    for (std::uint64_t p : small_primes) {
        const BigInt prime(p);
        if (n % prime == BigInt(0)) return n == prime;
    }

    BigInt d = n - BigInt(1);
    int s = 0;
    while ((d.limbs[0] & 1U) == 0) {
        d >>= 1;
        ++s;
    }

    // These bases include the deterministic 64-bit set and a broad fixed set
    // for the 256-bit coefficient range handled by this component.
    static const std::uint64_t bases[] = {
        2ULL, 3ULL, 5ULL, 7ULL, 11ULL, 13ULL, 17ULL, 19ULL, 23ULL, 29ULL,
        31ULL, 37ULL, 41ULL, 43ULL, 47ULL, 53ULL, 59ULL, 61ULL, 67ULL, 71ULL,
        73ULL, 79ULL, 83ULL, 89ULL, 97ULL, 325ULL, 9375ULL, 28178ULL,
        450775ULL, 9780504ULL, 1795265022ULL
    };

    for (std::uint64_t base_value : bases) {
        BigInt base(base_value);
        if (base % n == BigInt(0)) continue;
        BigInt x = BigInt::pow_mod(base, d, n);
        if (x == BigInt(1) || x == n - BigInt(1)) continue;
        bool passed = false;
        for (int round = 1; round < s; ++round) {
            x = (x * x) % n;
            if (x == n - BigInt(1)) { passed = true; break; }
            if (x == BigInt(1)) break;
        }
        if (!passed) return false;
    }
    return true;
}

inline BigInt random_bigint_below(const BigInt& limit, std::mt19937_64& rng) {
    const std::size_t bits = limit.bit_length();
    const std::size_t limbs_needed = (bits + 63) / 64;
    for (int attempt = 0; attempt < 32; ++attempt) {
        BigInt value;
        value.limbs.resize(limbs_needed);
        for (BigInt::limb& limb : value.limbs) limb = rng();
        const unsigned top_bits = static_cast<unsigned>(bits % 64);
        if (top_bits != 0) value.limbs.back() &= (BigInt::limb{1} << top_bits) - 1;
        value.normalize();
        if (value < limit) return value;
    }
    return BigInt::from_u64(1);
}

inline BigInt pollard_rho(const BigInt& n, std::mt19937_64& rng) {
    if (n % BigInt(2) == BigInt(0)) return BigInt(2);
    if (n % BigInt(3) == BigInt(0)) return BigInt(3);

    for (int attempt = 0; attempt < 64; ++attempt) {
        BigInt c = random_bigint_below(n, rng);
        if (c.is_zero()) c = BigInt(1);
        BigInt x = random_bigint_below(n, rng);
        BigInt y = x;
        BigInt divisor = BigInt(1);

        auto next_value = [&](const BigInt& value) {
            return ((value * value) % n + c) % n;
        };

        while (divisor == BigInt(1)) {
            x = next_value(x);
            y = next_value(next_value(y));
            const BigInt difference = x > y ? x - y : y - x;
            divisor = BigInt::gcd(difference, n);
        }
        if (divisor != n && divisor != BigInt(1)) return divisor;
    }
    return n;
}

inline void factorize_recursive(const BigInt& n, std::vector<BigInt>& factors,
                                std::mt19937_64& rng) {
    if (n == BigInt(1)) return;
    if (miller_rabin_prime(n)) {
        factors.push_back(n);
        return;
    }
    BigInt factor = pollard_rho(n, rng);
    if (factor == n) {
        factors.push_back(n);
        return;
    }
    factorize_recursive(factor, factors, rng);
    factorize_recursive(n / factor, factors, rng);
}

inline std::vector<BigInt> factorize_integer(BigInt value) {
    value.negative = false;
    std::vector<BigInt> factors;
    if (value == BigInt(0) || value == BigInt(1)) return factors;

    static const std::uint64_t small_primes[] = {
        2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47,
        53, 59, 61, 67, 71, 73, 79, 83, 89, 97, 101, 103, 107, 109, 113,
        127, 131, 137, 139, 149, 151, 157, 163, 167, 173, 179, 181, 191,
        193, 197, 199, 211, 223, 227, 229, 233, 239, 241, 251
    };
    for (std::uint64_t p : small_primes) {
        const BigInt prime(p);
        while (value % prime == BigInt(0)) {
            factors.push_back(prime);
            value /= prime;
        }
    }

    std::mt19937_64 rng(0x9e3779b97f4a7c15ULL ^ static_cast<std::uint64_t>(value.bit_length()));
    factorize_recursive(value, factors, rng);
    std::sort(factors.begin(), factors.end(), [](const BigInt& a, const BigInt& b) {
        return a < b;
    });
    return factors;
}

inline std::vector<BigInt> positive_divisors(const BigInt& value) {
    std::vector<BigInt> factors = factorize_integer(value.abs());
    std::vector<std::pair<BigInt, int>> powers;
    for (const BigInt& factor : factors) {
        if (!powers.empty() && powers.back().first == factor)
            ++powers.back().second;
        else
            powers.emplace_back(factor, 1);
    }

    std::vector<BigInt> divisors{BigInt(1)};
    for (const auto& [prime, exponent] : powers) {
        const std::size_t existing = divisors.size();
        BigInt power = BigInt(1);
        for (int e = 1; e <= exponent; ++e) {
            power *= prime;
            for (std::size_t i = 0; i < existing; ++i)
                divisors.push_back(divisors[i] * power);
        }
    }
    std::sort(divisors.begin(), divisors.end());
    return divisors;
}

} // namespace gsb
