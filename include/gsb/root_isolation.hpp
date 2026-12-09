#pragma once

#include "gsb/integer_factor.hpp"
#include "gsb/polynomial.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <utility>
#include <vector>

namespace gsb {

struct DyadicInterval {
    BigInt lo;
    BigInt hi;
    int exponent = 0; // value = numerator / 2^exponent, with common denominator
};

struct RationalPoint {
    BigInt numerator;
    BigInt denominator; // positive and reduced
};

struct RationalEndpoint {
    BigInt numerator;
    BigInt denominator;
};

inline int sign_variation(const std::vector<BigInt>& coefficients) {
    int previous_sign = 0;
    int changes = 0;
    for (const BigInt& coefficient : coefficients) {
        const int current = coefficient.sign();
        if (current == 0) continue;
        if (previous_sign != 0 && current != previous_sign) ++changes;
        previous_sign = current;
    }
    return changes;
}

inline int compare_rational(const BigInt& numerator_left, const BigInt& denominator_left,
                           const BigInt& numerator_right, const BigInt& denominator_right) {
    const BigInt left_cross = numerator_left * denominator_right;
    const BigInt right_cross = numerator_right * denominator_left;
    return compare(left_cross, right_cross);
}

inline std::size_t trailing_zero_bits(const BigInt& value) {
    std::size_t count = 0;
    for (BigInt::limb limb : value.limbs) {
        if (limb == 0) {
            count += 64;
            continue;
        }
        count += static_cast<std::size_t>(__builtin_ctzll(limb));
        return count;
    }
    return count;
}

inline RationalEndpoint reduce_dyadic_endpoint(const BigInt& numerator, int exponent) {
    if (numerator.is_zero()) return {BigInt(0), BigInt(1)};
    const std::size_t zeros = std::min<std::size_t>(trailing_zero_bits(numerator.abs()),
                                                    static_cast<std::size_t>(exponent));
    BigInt reduced_numerator = numerator;
    reduced_numerator >>= zeros;
    const int remaining_exponent = exponent - static_cast<int>(zeros);
    return {std::move(reduced_numerator), BigInt::power_of_two(static_cast<std::size_t>(remaining_exponent))};
}

inline bool dyadic_width_at_most_bits(const DyadicInterval& interval, int bits) {
    if (bits < 0) throw std::invalid_argument("refinement bits must be nonnegative");
    const BigInt width_numerator = interval.hi - interval.lo;
    const BigInt scaled_width = width_numerator << static_cast<std::size_t>(bits);
    const BigInt denominator = BigInt::power_of_two(static_cast<std::size_t>(interval.exponent));
    return scaled_width <= denominator;
}

// P(origin + scale*t), with integer origin and positive scale.
inline Poly poly_affine_map(const Poly& polynomial, const BigInt& origin, const BigInt& scale) {
    const int degree = poly_degree(polynomial);
    if (degree < 0) return {};
    std::vector<BigInt> origin_power(static_cast<std::size_t>(degree + 1));
    std::vector<BigInt> scale_power(static_cast<std::size_t>(degree + 1));
    origin_power[0] = BigInt(1);
    scale_power[0] = BigInt(1);
    for (int i = 1; i <= degree; ++i) {
        origin_power[static_cast<std::size_t>(i)] =
            origin_power[static_cast<std::size_t>(i - 1)] * origin;
        scale_power[static_cast<std::size_t>(i)] =
            scale_power[static_cast<std::size_t>(i - 1)] * scale;
    }

    Poly mapped(static_cast<std::size_t>(degree + 1));
    for (int k = 0; k <= degree; ++k) {
        if (polynomial[static_cast<std::size_t>(k)].is_zero()) continue;
        BigInt binomial = BigInt(1);
        for (int j = 0; j <= k; ++j) {
            BigInt term = polynomial[static_cast<std::size_t>(k)];
            term *= binomial;
            term *= origin_power[static_cast<std::size_t>(k - j)];
            term *= scale_power[static_cast<std::size_t>(j)];
            mapped[static_cast<std::size_t>(j)] += term;
            if (j < k) {
                binomial.mul_small(static_cast<std::uint64_t>(k - j));
                const std::uint64_t remainder =
                    binomial.divmod_small(static_cast<std::uint64_t>(j + 1));
                (void)remainder; // The binomial recurrence is exact.
            }
        }
    }
    poly_trim(mapped);
    return mapped;
}

// Fast path for the initial symmetric dyadic interval [-2^K, 2^K].
// x = 2^K(2t-1); affine expansion uses shifts instead of multiplying huge
// power tables. Bernstein coefficients are scaled by L=lcm(C(d,0),...,C(d,d)),
// which clears all Bernstein denominators with a much smaller integer than d!.
inline std::vector<BigInt> bernstein_coefficients_symmetric_dyadic(
    const Poly& polynomial, std::size_t radius_exponent) {
    const int degree = poly_degree(polynomial);
    const std::size_t d = static_cast<std::size_t>(degree);
    Poly power_coefficients(d + 1);

    for (int k = 0; k <= degree; ++k) {
        const BigInt& coefficient = polynomial[static_cast<std::size_t>(k)];
        if (coefficient.is_zero()) continue;
        BigInt binomial = BigInt(1);
        const std::size_t base_shift = radius_exponent * static_cast<std::size_t>(k);
        for (int j = 0; j <= k; ++j) {
            BigInt term = coefficient * binomial;
            const std::size_t total_shift = base_shift + static_cast<std::size_t>(j);
            term <<= total_shift;
            if ((k - j) & 1) term.negate();
            power_coefficients[static_cast<std::size_t>(j)] += term;
            if (j < k) {
                binomial.mul_small(static_cast<std::uint64_t>(k - j));
                const std::uint64_t remainder =
                    binomial.divmod_small(static_cast<std::uint64_t>(j + 1));
                (void)remainder;
            }
        }
    }

    std::vector<BigInt> degree_binomials(d + 1);
    degree_binomials[0] = BigInt(1);
    BigInt common_scale = BigInt(1);
    for (std::size_t j = 0; j <= d; ++j) {
        if (j > 0) {
            degree_binomials[j] = degree_binomials[j - 1];
            degree_binomials[j].mul_small(static_cast<std::uint64_t>(d - j + 1));
            const std::uint64_t remainder =
                degree_binomials[j].divmod_small(static_cast<std::uint64_t>(j));
            (void)remainder;
        }
        const BigInt gcd_value = BigInt::gcd(common_scale, degree_binomials[j]);
        common_scale = (common_scale / gcd_value) * degree_binomials[j];
    }

    std::vector<BigInt> denominator_scale(d + 1);
    for (std::size_t j = 0; j <= d; ++j)
        denominator_scale[j] = common_scale / degree_binomials[j];

    std::vector<BigInt> coefficients(d + 1);
    for (int i = 0; i <= degree; ++i) {
        BigInt binomial_i = BigInt(1);
        for (int j = 0; j <= i; ++j) {
            const BigInt scaled_binomial =
                denominator_scale[static_cast<std::size_t>(j)] * binomial_i;
            coefficients[static_cast<std::size_t>(i)] +=
                power_coefficients[static_cast<std::size_t>(j)] * scaled_binomial;
            if (j < i) {
                binomial_i.mul_small(static_cast<std::uint64_t>(i - j));
                const std::uint64_t remainder =
                    binomial_i.divmod_small(static_cast<std::uint64_t>(j + 1));
                (void)remainder;
            }
        }
    }
    return coefficients;
}

// Integer-scaled Bernstein coefficients on [interval.lo/2^e, interval.hi/2^e].
// The initial isolation interval always has exponent zero; subdivision is
// handled directly on the coefficient array.
inline std::vector<BigInt> bernstein_coefficients_generic(
    const Poly& polynomial, const DyadicInterval& interval) {
    if (interval.exponent != 0)
        throw std::invalid_argument("bernstein_coefficients expects a root interval");
    const BigInt origin = interval.lo;
    const BigInt scale = interval.hi - interval.lo;
    const Poly mapped = poly_affine_map(polynomial, origin, scale);
    const int degree = poly_degree(polynomial);

    BigInt factorial_degree = BigInt(1);
    for (int i = 2; i <= degree; ++i) factorial_degree.mul_small(static_cast<std::uint64_t>(i));

    std::vector<BigInt> coefficients(static_cast<std::size_t>(degree + 1));
    for (int i = 0; i <= degree; ++i) {
        BigInt ratio = factorial_degree; // R(i,0) = d!
        for (int j = 0; j <= i; ++j) {
            coefficients[static_cast<std::size_t>(i)] +=
                mapped[static_cast<std::size_t>(j)] * ratio;
            if (j < i) {
                ratio.mul_small(static_cast<std::uint64_t>(i - j));
                const std::uint64_t remainder =
                    ratio.divmod_small(static_cast<std::uint64_t>(degree - j));
                (void)remainder;
            }
        }
    }
    return coefficients;
}

inline std::vector<BigInt> bernstein_coefficients(const Poly& polynomial,
                                                  const DyadicInterval& interval) {
    if (interval.exponent == 0 && interval.hi.is_power_of_two() &&
        interval.lo == -interval.hi) {
        const std::size_t radius_exponent = interval.hi.bit_length() - 1;
        return bernstein_coefficients_symmetric_dyadic(polynomial, radius_exponent);
    }
    return bernstein_coefficients_generic(polynomial, interval);
}

// Split degree-d Bernstein coefficients at t=1/2. The returned arrays use a
// common positive integer scale, so their signs are the child Bernstein signs.
inline std::pair<std::vector<BigInt>, std::vector<BigInt>>
split_bernstein_half(const std::vector<BigInt>& coefficients, int degree) {
    std::vector<BigInt> left(static_cast<std::size_t>(degree + 1));
    std::vector<BigInt> right(static_cast<std::size_t>(degree + 1));
    std::vector<BigInt> row = coefficients;

    left[0] = coefficients[0] << static_cast<std::size_t>(degree);
    right[static_cast<std::size_t>(degree)] =
        coefficients[static_cast<std::size_t>(degree)] << static_cast<std::size_t>(degree);

    for (int level = 1; level <= degree; ++level) {
        std::vector<BigInt> next(row.size() - 1);
        for (std::size_t j = 0; j < next.size(); ++j) next[j] = row[j] + row[j + 1];
        row.swap(next);

        const int shift = degree - level;
        left[static_cast<std::size_t>(level)] =
            row[0] << static_cast<std::size_t>(shift);
        right[static_cast<std::size_t>(degree - level)] =
            row.back() << static_cast<std::size_t>(shift);
    }
    return {std::move(left), std::move(right)};
}

inline BigInt cauchy_dyadic_radius(const Poly& polynomial) {
    const int degree = poly_degree(polynomial);
    const BigInt leading = polynomial[static_cast<std::size_t>(degree)].abs();
    const std::size_t leading_bits = leading.bit_length();
    int radius_exponent = 1; // R = 2^K, always at least 2.

    // Improved Cauchy-style bound: every root satisfies
    // |x| < 2 * max_{i<d} (|a_i|/|a_d|)^(1/(d-i)).
    // Choose K so that |a_d| * 2^((K-1)(d-i)) > |a_i| for every lower term.
    for (int i = 0; i < degree; ++i) {
        const BigInt coefficient = polynomial[static_cast<std::size_t>(i)].abs();
        if (coefficient.is_zero()) continue;
        const int gap = degree - i;
        const long long bit_difference =
            static_cast<long long>(coefficient.bit_length()) -
            static_cast<long long>(leading_bits) + 1;
        long long shift_exponent = 0;
        if (bit_difference > 0)
            shift_exponent = (bit_difference + gap - 1) / gap;
        radius_exponent = std::max(radius_exponent,
                                   static_cast<int>(shift_exponent) + 1);
    }
    return BigInt::power_of_two(static_cast<std::size_t>(radius_exponent));
}

struct BernsteinNode {
    DyadicInterval interval;
    std::vector<BigInt> coefficients;
};

struct IsolationResult {
    std::vector<DyadicInterval> intervals;
    std::vector<RationalPoint> rational_points;
};

// Isolates every real root of a squarefree polynomial with no rational roots.
// Returned spans are in left-to-right subdivision order and have disjoint
// interiors; adjacent spans may initially share a dyadic boundary.
inline IsolationResult isolate_squarefree_descartes(const Poly& squarefree) {
    const int degree = poly_degree(squarefree);
    if (degree <= 0) return {};

    const BigInt radius = cauchy_dyadic_radius(squarefree);
    DyadicInterval root_interval;
    root_interval.lo = -radius;
    root_interval.hi = radius;
    root_interval.exponent = 0;

    std::vector<BernsteinNode> stack;
    stack.push_back({root_interval, bernstein_coefficients(squarefree, root_interval)});
    IsolationResult result;
    const int max_depth = 200000;
    long long processed_nodes = 0;
    long long split_nodes = 0;
    int maximum_seen_depth = 0;
    const bool debug_isolation = std::getenv("GSB_ISOLATE_DEBUG") != nullptr;
    const auto isolation_start = std::chrono::steady_clock::now();

    while (!stack.empty()) {
        BernsteinNode node = std::move(stack.back());
        stack.pop_back();
        ++processed_nodes;
        maximum_seen_depth = std::max(maximum_seen_depth, node.interval.exponent);

        const int variations = sign_variation(node.coefficients);
        const bool left_endpoint_root = node.coefficients.front().is_zero();
        const bool right_endpoint_root = node.coefficients.back().is_zero();
        if (left_endpoint_root) {
            const RationalEndpoint endpoint =
                reduce_dyadic_endpoint(node.interval.lo, node.interval.exponent);
            result.rational_points.push_back({endpoint.numerator, endpoint.denominator});
        }
        if (right_endpoint_root) {
            const RationalEndpoint endpoint =
                reduce_dyadic_endpoint(node.interval.hi, node.interval.exponent);
            result.rational_points.push_back({endpoint.numerator, endpoint.denominator});
        }

        if (variations == 0) continue;
        if (variations == 1 && !left_endpoint_root && !right_endpoint_root) {
            result.intervals.push_back(std::move(node.interval));
            continue;
        }
        if (node.interval.exponent >= max_depth)
            throw std::runtime_error("real-root isolation exceeded subdivision depth");
        ++split_nodes;
        if (debug_isolation && (split_nodes % 100000 == 0))
            std::cerr << "[isolate] splits=" << split_nodes
                      << " stack=" << stack.size() << " depth=" << node.interval.exponent
                      << " variations=" << variations << "\n";

        auto [left_coeffs, right_coeffs] =
            split_bernstein_half(node.coefficients, degree);

        DyadicInterval left_interval;
        left_interval.exponent = node.interval.exponent + 1;
        left_interval.lo = node.interval.lo * BigInt(2);
        left_interval.hi = node.interval.lo + node.interval.hi;

        DyadicInterval right_interval;
        right_interval.exponent = node.interval.exponent + 1;
        right_interval.lo = node.interval.lo + node.interval.hi;
        right_interval.hi = node.interval.hi * BigInt(2);

        stack.push_back({std::move(right_interval), std::move(right_coeffs)});
        stack.push_back({std::move(left_interval), std::move(left_coeffs)});
    }
    if (debug_isolation) {
        const double elapsed_ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - isolation_start).count();
        std::cerr << "[isolate] done ms=" << elapsed_ms << " nodes=" << processed_nodes
                  << " splits=" << split_nodes << " maxDepth=" << maximum_seen_depth
                  << " intervals=" << result.intervals.size()
                  << " points=" << result.rational_points.size() << "\n";
    }

    std::sort(result.rational_points.begin(), result.rational_points.end(),
              [](const RationalPoint& a, const RationalPoint& b) {
                  return compare_rational(a.numerator, a.denominator,
                                          b.numerator, b.denominator) < 0;
              });
    result.rational_points.erase(
        std::unique(result.rational_points.begin(), result.rational_points.end(),
                    [](const RationalPoint& a, const RationalPoint& b) {
                        return compare_rational(a.numerator, a.denominator,
                                                b.numerator, b.denominator) == 0;
                    }),
        result.rational_points.end());
    return result;
}

// Recovers a rational root inside a dyadic interval from continued-fraction
// convergents of its midpoint. denominator_bound is the leading coefficient
// magnitude of the owning squarefree factor, which bounds every rational-root
// denominator by the rational root theorem.
inline bool continued_fraction_rational_root(const DyadicInterval& interval,
                                              const Poly& factor,
                                              const BigInt& denominator_bound,
                                              RationalPoint& recovered) {
    const BigInt midpoint_numerator = interval.lo + interval.hi;
    const int midpoint_exponent = interval.exponent + 1;
    const BigInt midpoint_denominator = BigInt::power_of_two(
        static_cast<std::size_t>(midpoint_exponent));
    const BigInt magnitude = midpoint_numerator.abs();
    if (magnitude.is_zero()) {
        if (poly_rational_sign(factor, BigInt(0), BigInt(1)) == 0) {
            recovered = {BigInt(0), BigInt(1)};
            return true;
        }
        return false;
    }

    BigInt numerator = magnitude;
    BigInt denominator = midpoint_denominator;
    BigInt p_minus_two = BigInt(0);
    BigInt p_minus_one = BigInt(1);
    BigInt q_minus_two = BigInt(1);
    BigInt q_minus_one = BigInt(0);
    const BigInt interval_denominator =
        BigInt::power_of_two(static_cast<std::size_t>(interval.exponent));
    const auto candidate_inside_interval = [&](const BigInt& candidate_numerator,
                                               const BigInt& candidate_denominator) {
        return compare_rational(candidate_numerator, candidate_denominator,
                                interval.lo, interval_denominator) >= 0 &&
               compare_rational(candidate_numerator, candidate_denominator,
                                interval.hi, interval_denominator) <= 0;
    };

    while (!denominator.is_zero()) {
        const BigInt partial = numerator / denominator;
        const BigInt remainder = numerator % denominator;
        BigInt convergent_numerator = partial * p_minus_one + p_minus_two;
        BigInt convergent_denominator = partial * q_minus_one + q_minus_two;
        if (convergent_denominator > denominator_bound) break;

        for (int sign : {1, -1}) {
            BigInt candidate_numerator = convergent_numerator;
            if (sign < 0) candidate_numerator.negate();
            if (candidate_inside_interval(candidate_numerator, convergent_denominator) &&
                poly_rational_sign(factor, candidate_numerator,
                                   convergent_denominator) == 0) {
                recovered = {std::move(candidate_numerator),
                             std::move(convergent_denominator)};
                return true;
            }
        }

        p_minus_two = std::move(p_minus_one);
        p_minus_one = std::move(convergent_numerator);
        q_minus_two = std::move(q_minus_one);
        q_minus_one = std::move(convergent_denominator);
        numerator = denominator;
        denominator = remainder;
    }
    return false;
}

// Finds all rational roots p/q (q>0, gcd=1), removes their primitive linear
// factors den*x-num from q, and returns the reduced rational points.
inline std::vector<RationalPoint> extract_rational_roots(Poly& squarefree_like) {
    poly_trim(squarefree_like);
    std::vector<RationalPoint> roots;

    while (poly_degree(squarefree_like) >= 1 &&
           squarefree_like[0].is_zero()) {
        roots.push_back({BigInt(0), BigInt(1)});
        squarefree_like = poly_div_exact(squarefree_like, Poly{BigInt(0), BigInt(1)});
    }

    const int degree = poly_degree(squarefree_like);
    if (degree <= 0) {
        std::sort(roots.begin(), roots.end(),
                  [](const RationalPoint& a, const RationalPoint& b) {
                      return compare_rational(a.numerator, a.denominator,
                                              b.numerator, b.denominator) < 0;
                  });
        return roots;
    }

    const BigInt constant_abs = squarefree_like[0].abs();
    const BigInt leading_abs = squarefree_like[static_cast<std::size_t>(degree)].abs();
    const std::vector<BigInt> constant_divisors = positive_divisors(constant_abs);
    const std::vector<BigInt> leading_divisors = positive_divisors(leading_abs);

    std::vector<RationalPoint> found;
    for (const BigInt& numerator_divisor : constant_divisors) {
        for (const BigInt& denominator_divisor : leading_divisors) {
            if (BigInt::gcd(numerator_divisor, denominator_divisor) != BigInt(1))
                continue;
            const BigInt positive_numerator = numerator_divisor;
            for (int sign : {1, -1}) {
                BigInt numerator = positive_numerator;
                if (sign < 0) numerator.negate();
                if (poly_rational_sign(squarefree_like, numerator, denominator_divisor) != 0)
                    continue;
                RationalPoint candidate{numerator, denominator_divisor};
                bool duplicate = false;
                for (const RationalPoint& existing : found) {
                    if (compare_rational(existing.numerator, existing.denominator,
                                        candidate.numerator, candidate.denominator) == 0) {
                        duplicate = true;
                        break;
                    }
                }
                if (!duplicate) found.push_back(std::move(candidate));
            }
        }
    }

    std::sort(found.begin(), found.end(), [](const RationalPoint& a, const RationalPoint& b) {
        return compare_rational(a.numerator, a.denominator, b.numerator, b.denominator) < 0;
    });

    for (const RationalPoint& root : found) {
        Poly linear_factor;
        linear_factor.push_back(-root.numerator);
        linear_factor.push_back(root.denominator);
        squarefree_like = poly_div_exact(squarefree_like, linear_factor);
        roots.push_back(root);
    }

    std::sort(roots.begin(), roots.end(), [](const RationalPoint& a, const RationalPoint& b) {
        return compare_rational(a.numerator, a.denominator, b.numerator, b.denominator) < 0;
    });
    return roots;
}

} // namespace gsb
