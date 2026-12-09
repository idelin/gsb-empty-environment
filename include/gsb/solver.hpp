#pragma once

#include "gsb/root_isolation.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace gsb {

using GsbClock = std::chrono::steady_clock;

struct SolveProfile {
    long long validation_ns = 0;
    long long yun_ns = 0;
    long long rational_root_ns = 0;
    long long isolation_ns = 0;
    long long refinement_ns = 0;
    long long disjoint_ns = 0;
};

enum class GsbStatus {
    Ok = 0,
    ZeroPolynomial,
    EmptyInput,
    DegreeTooLarge,
    CoefficientBitsTooLarge,
    InvalidOptions,
    IsolationFailed
};

inline const char* status_name(GsbStatus status) {
    switch (status) {
        case GsbStatus::Ok: return "ok";
        case GsbStatus::ZeroPolynomial: return "zero_polynomial";
        case GsbStatus::EmptyInput: return "empty_input";
        case GsbStatus::DegreeTooLarge: return "degree_too_large";
        case GsbStatus::CoefficientBitsTooLarge: return "coefficient_bits_too_large";
        case GsbStatus::InvalidOptions: return "invalid_options";
        case GsbStatus::IsolationFailed: return "isolation_failed";
    }
    return "unknown";
}

struct SolveLimits {
    int max_degree = 2048;
    int max_coefficient_bits = 256;
    int refine_bits = 64;
    int max_disjoint_rounds = 200000;
};

struct SquarefreeFactor {
    Poly polynomial;
    int multiplicity = 1;
};

struct RootResult {
    bool exact_rational = false;
    BigInt rational_numerator;
    BigInt rational_denominator;
    int multiplicity = 0;
    int factor_index = -1;
    RationalEndpoint left;
    RationalEndpoint right;
    int achieved_bits = 0;
    int left_certificate_sign = 0;
    int right_certificate_sign = 0;
};

struct Solution {
    GsbStatus status = GsbStatus::Ok;
    std::string error_message;
    BigInt positive_content;
    int leading_sign = 1;
    bool zero_polynomial = false;
    std::vector<SquarefreeFactor> factors;
    std::vector<RootResult> roots;
    SolveProfile profile;

    bool successful() const {
        return status == GsbStatus::Ok || status == GsbStatus::ZeroPolynomial;
    }
};

struct SolverRootRecord {
    bool rational = false;
    RationalPoint point;
    int multiplicity = 0;
    int group_index = -1;
    DyadicInterval interval;
    BigInt common_denominator;
    int sign_left = 0;
    int sign_right = 0;
};

struct Solver {
    SolveLimits limits;

    explicit Solver(SolveLimits options = {}) : limits(options) {
        if (limits.max_degree < 0 || limits.max_coefficient_bits < 0 ||
            limits.refine_bits < 0 || limits.max_disjoint_rounds <= 0)
            throw std::invalid_argument("invalid GSB solver limits");
    }

    Solution solve(const Poly& input) const {
        Solution result;
        solve_into(result, input);
        return result;
    }

    void solve_into(Solution& result, const Poly& input) const {
        try {
            solve_into_impl(result, input);
        } catch (const std::exception& error) {
            result = Solution{};
            result.status = GsbStatus::IsolationFailed;
            result.error_message = std::string("internal exact solver error: ") + error.what();
        }
    }

    void solve_into_impl(Solution& result, const Poly& input) const {
        result = Solution{};
        result.status = GsbStatus::Ok;
        const auto solve_start = GsbClock::now();

        if (input.empty()) {
            result.status = GsbStatus::EmptyInput;
            result.error_message = "empty polynomial coefficient vector";
            return;
        }
        for (const BigInt& coefficient : input) {
            if (coefficient.abs().bit_length() >
                static_cast<std::size_t>(limits.max_coefficient_bits)) {
                result.status = GsbStatus::CoefficientBitsTooLarge;
                result.error_message = "coefficient exceeds configured signed bit width";
                return;
            }
        }

        Poly polynomial = input;
        poly_trim(polynomial);
        const int degree = poly_degree(polynomial);
        if (degree < 0) {
            result.status = GsbStatus::ZeroPolynomial;
            result.zero_polynomial = true;
            result.error_message = "all coefficients are zero";
            return;
        }
        if (degree > limits.max_degree) {
            result.status = GsbStatus::DegreeTooLarge;
            result.error_message = "polynomial degree exceeds configured limit";
            return;
        }
        if (limits.refine_bits > 1000000) {
            result.status = GsbStatus::InvalidOptions;
            result.error_message = "refinement bit target is too large";
            return;
        }

        result.positive_content = poly_content(polynomial);
        result.leading_sign = polynomial.back().sign();
        if (result.positive_content.is_zero()) {
            result.status = GsbStatus::ZeroPolynomial;
            result.zero_polynomial = true;
            return;
        }

        Poly primitive = polynomial;
        for (BigInt& coefficient : primitive) coefficient /= result.positive_content;

        struct Group {
            int multiplicity;
            Poly full;
        };
        std::vector<Group> groups;

        result.profile.validation_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
            GsbClock::now() - solve_start).count();
        const auto yun_start = GsbClock::now();
        Poly derivative = poly_derivative(primitive);
        Poly gcd_initial = poly_gcd(primitive, derivative);
        Poly current_c = poly_div_exact(primitive, gcd_initial);
        Poly current_w = poly_div_exact(derivative, gcd_initial);
        const Poly squarefree_all = current_c;

        int multiplicity = 1;
        int loop_guard = 0;
        while (poly_degree(current_c) >= 1) {
            // Fast terminal case: only a squarefree monomial c*x remains. The
            // invariant W = w*C' gives the residual weight directly, so the
            // original multiplicity is multiplicity + w - 1; skip O(M) rounds.
            if (poly_degree(current_c) == 1 && current_c[0].is_zero() &&
                poly_degree(current_w) == 0 && !current_w[0].is_zero()) {
                const BigInt weight_remainder = current_w[0] % current_c[1];
                const BigInt weight = current_w[0] / current_c[1];
                if (weight_remainder.is_zero() && weight.sign() > 0 &&
                    weight.bit_length() <= 31) {
                    Group group;
                    group.multiplicity =
                        multiplicity + static_cast<int>(weight.limbs[0]) - 1;
                    group.full = poly_primitive(current_c);
                    groups.push_back(std::move(group));
                    current_c = Poly{BigInt(1)};
                    current_w.clear();
                    break;
                }
            }

            if (++loop_guard > limits.max_degree + 4) {
                result.status = GsbStatus::IsolationFailed;
                result.error_message = "squarefree factorization did not terminate";
                return;
            }

            const Poly c_derivative = poly_derivative(current_c);
            const Poly d = poly_sub(current_w, c_derivative);
            Poly q = poly_gcd(current_c, d);

            if (poly_degree(q) >= 1) {
                Group group;
                group.multiplicity = multiplicity;
                group.full = q;
                groups.push_back(std::move(group));
            }

            current_c = poly_div_exact(current_c, q);
            current_w = poly_div_exact(d, q);
            ++multiplicity;
        }
        result.profile.yun_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
            GsbClock::now() - yun_start).count() - result.profile.rational_root_ns;

        std::vector<SolverRootRecord> records;

        const auto isolation_start = GsbClock::now();
        IsolationResult isolation = isolate_squarefree_descartes(squarefree_all);
        result.profile.isolation_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(
            GsbClock::now() - isolation_start).count();

        auto add_exact_rational_point = [&](const RationalPoint& point) -> bool {
            for (const SolverRootRecord& existing : records) {
                if (existing.rational &&
                    compare_rational(existing.point.numerator, existing.point.denominator,
                                     point.numerator, point.denominator) == 0)
                    return true;
            }
            int owner = -1;
            for (int group_index = 0;
                 group_index < static_cast<int>(groups.size()); ++group_index) {
                if (poly_rational_sign(groups[static_cast<std::size_t>(group_index)].full,
                                       point.numerator, point.denominator) == 0) {
                    if (owner != -1) {
                        result.status = GsbStatus::IsolationFailed;
                        result.error_message = "rational root matched multiple factors";
                        return false;
                    }
                    owner = group_index;
                }
            }
            if (owner == -1) {
                result.status = GsbStatus::IsolationFailed;
                result.error_message = "isolated dyadic point is not a factor root";
                return false;
            }
            SolverRootRecord record;
            record.rational = true;
            record.point = point;
            record.multiplicity = groups[static_cast<std::size_t>(owner)].multiplicity;
            record.group_index = owner;
            record.common_denominator = point.denominator;
            records.push_back(std::move(record));
            return true;
        };

        for (const RationalPoint& point : isolation.rational_points) {
            if (!add_exact_rational_point(point)) return;
        }

        for (const DyadicInterval& leaf : isolation.intervals) {
            int owner = -1;
            int owner_left_sign = 0;
            int owner_right_sign = 0;
            for (int group_index = 0;
                 group_index < static_cast<int>(groups.size()); ++group_index) {
                const Poly& factor = groups[static_cast<std::size_t>(group_index)].full;
                const int left_sign = poly_dyadic_sign(factor, leaf.lo, leaf.exponent);
                const int right_sign = poly_dyadic_sign(factor, leaf.hi, leaf.exponent);
                if (left_sign != 0 && right_sign != 0 && left_sign != right_sign) {
                    if (owner != -1) {
                        result.status = GsbStatus::IsolationFailed;
                        result.error_message = "root interval matched multiple squarefree factors";
                        return;
                    }
                    owner = group_index;
                    owner_left_sign = left_sign;
                    owner_right_sign = right_sign;
                }
            }
            if (owner == -1) {
                result.status = GsbStatus::IsolationFailed;
                result.error_message = "could not assign isolated root to a multiplicity factor";
                return;
            }

            SolverRootRecord record;
            record.rational = false;
            record.multiplicity = groups[static_cast<std::size_t>(owner)].multiplicity;
            record.group_index = owner;
            record.interval = leaf;
            record.common_denominator = BigInt::power_of_two(
                static_cast<std::size_t>(leaf.exponent));
            record.sign_left = owner_left_sign;
            record.sign_right = owner_right_sign;

            RationalPoint recovered;
            const auto refinement_start = GsbClock::now();
            const bool rational = refine_and_recover_rational(
                record, groups[static_cast<std::size_t>(owner)].full,
                limits.refine_bits, recovered);
            result.profile.refinement_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(
                GsbClock::now() - refinement_start).count();
            if (rational) {
                record.rational = true;
                record.point = std::move(recovered);
                record.common_denominator = record.point.denominator;
            }
            records.push_back(std::move(record));
        }

        const auto left_number = [](const SolverRootRecord& record) -> const BigInt& {
            return record.rational ? record.point.numerator : record.interval.lo;
        };
        const auto right_number = [](const SolverRootRecord& record) -> const BigInt& {
            return record.rational ? record.point.numerator : record.interval.hi;
        };
        const auto denominator = [](const SolverRootRecord& record) -> const BigInt& {
            return record.common_denominator;
        };
        const auto compare_left = [&](const SolverRootRecord& left,
                                      const SolverRootRecord& right) {
            return compare_rational(left_number(left), denominator(left),
                                    left_number(right), denominator(right));
        };
        const auto intervals_overlap = [&](const SolverRootRecord& left,
                                            const SolverRootRecord& right) {
            const int left_before_right = compare_rational(
                right_number(left), denominator(left),
                left_number(right), denominator(right));
            const int right_before_left = compare_rational(
                right_number(right), denominator(right),
                left_number(left), denominator(left));
            return left_before_right >= 0 && right_before_left >= 0;
        };

        int rounds = 0;
        const auto disjoint_start = GsbClock::now();
        for (;;) {
            std::sort(records.begin(), records.end(), [&](const SolverRootRecord& left,
                                                          const SolverRootRecord& right) {
                const int order = compare_left(left, right);
                if (order != 0) return order < 0;
                const int right_order = compare_rational(
                    right_number(left), denominator(left),
                    right_number(right), denominator(right));
                if (right_order != 0) return right_order < 0;
                return &left < &right;
            });

            std::vector<int> refine_indices;
            bool overlap = false;
            for (std::size_t i = 0; i + 1 < records.size(); ++i) {
                if (!intervals_overlap(records[i], records[i + 1])) continue;
                overlap = true;
                if (!records[i].rational) refine_indices.push_back(static_cast<int>(i));
                if (!records[i + 1].rational) refine_indices.push_back(static_cast<int>(i + 1));
            }
            if (!overlap) break;
            if (++rounds > limits.max_disjoint_rounds) {
                result.status = GsbStatus::IsolationFailed;
                result.error_message = "could not make root intervals pairwise disjoint";
                return;
            }
            std::sort(refine_indices.begin(), refine_indices.end());
            refine_indices.erase(std::unique(refine_indices.begin(), refine_indices.end()),
                                refine_indices.end());
            for (int index : refine_indices) {
                SolverRootRecord& record = records[static_cast<std::size_t>(index)];
                const Poly& factor =
                    groups[static_cast<std::size_t>(record.group_index)].full;
                (void)refine_interval_one_step(record, factor);
                record.common_denominator *= BigInt(2);
            }
        }
        result.profile.disjoint_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
            GsbClock::now() - disjoint_start).count();

        std::sort(records.begin(), records.end(), [&](const SolverRootRecord& left,
                                                      const SolverRootRecord& right) {
            const int order = compare_left(left, right);
            if (order != 0) return order < 0;
            return &left < &right;
        });

        result.factors.reserve(groups.size());
        for (Group& group : groups) {
            SquarefreeFactor factor;
            factor.multiplicity = group.multiplicity;
            factor.polynomial = std::move(group.full);
            result.factors.push_back(std::move(factor));
        }

        result.roots.reserve(records.size());
        for (const SolverRootRecord& record : records) {
            RootResult root;
            root.multiplicity = record.multiplicity;
            root.factor_index = record.group_index;
            if (record.rational) {
                root.exact_rational = true;
                root.rational_numerator = record.point.numerator;
                root.rational_denominator = record.point.denominator;
                root.left = {record.point.numerator, record.point.denominator};
                root.right = root.left;
                root.achieved_bits = 0;
                // Exact rational zero certificates are independently recomputed
                // by verify_solution()/callers against the original polynomial.
                // Avoid a degree-2048 denominator-power evaluation on the hot path.
                root.left_certificate_sign = 0;
                root.right_certificate_sign = 0;
            } else {
                root.exact_rational = false;
                root.left = reduce_dyadic_endpoint(record.interval.lo, record.interval.exponent);
                root.right = reduce_dyadic_endpoint(record.interval.hi, record.interval.exponent);
                const BigInt width_numerator = record.interval.hi - record.interval.lo;
                root.achieved_bits = record.interval.exponent -
                    static_cast<int>(width_numerator.bit_length()) + 1;
                const Poly& full_factor =
                    result.factors[static_cast<std::size_t>(record.group_index)].polynomial;
                root.left_certificate_sign =
                    poly_dyadic_sign(full_factor, record.interval.lo, record.interval.exponent);
                root.right_certificate_sign =
                    poly_dyadic_sign(full_factor, record.interval.hi, record.interval.exponent);
            }
            result.roots.push_back(std::move(root));
        }

        // solve_into returns through the mutable Solution argument.
    }

private:
    static int refine_interval_one_step(SolverRootRecord& record, const Poly& factor) {
        DyadicInterval& interval = record.interval;
        const BigInt midpoint_numerator = interval.lo + interval.hi;
        const int midpoint_exponent = interval.exponent + 1;
        const int midpoint_sign =
            poly_dyadic_sign(factor, midpoint_numerator, midpoint_exponent);
        if (midpoint_sign == 0) return 0;

        if (midpoint_sign == record.sign_left) {
            // f(mid) shares the left sign: the unique root is in [mid, right].
            interval.lo = midpoint_numerator;
            interval.hi *= BigInt(2);
            interval.exponent = midpoint_exponent;
            record.sign_left = midpoint_sign;
        } else {
            // f(mid) shares the right sign: the unique root is in [left, mid].
            interval.lo *= BigInt(2);
            interval.hi = midpoint_numerator;
            interval.exponent = midpoint_exponent;
            record.sign_right = midpoint_sign;
        }
        return midpoint_sign;
    }

    static bool refine_and_recover_rational(SolverRootRecord& record, const Poly& factor,
                                             int bits, RationalPoint& recovered) {
        const BigInt denominator_bound = factor.back().abs();
        const int bound_bits = static_cast<int>(denominator_bound.bit_length());
        const int target_bits = std::max(bits, 2 * bound_bits + 8);
        int guard = 0;
        for (;;) {
            if (continued_fraction_rational_root(record.interval, factor,
                                                 denominator_bound, recovered))
                return true;
            if (dyadic_width_at_most_bits(record.interval, target_bits)) break;
            const int midpoint_sign = refine_interval_one_step(record, factor);
            record.common_denominator *= BigInt(2);
            if (midpoint_sign == 0) {
                const BigInt midpoint_numerator = record.interval.lo + record.interval.hi;
                const RationalEndpoint endpoint = reduce_dyadic_endpoint(
                    midpoint_numerator, record.interval.exponent + 1);
                if (poly_rational_sign(factor, endpoint.numerator, endpoint.denominator) == 0) {
                    recovered = {endpoint.numerator, endpoint.denominator};
                    return true;
                }
                throw std::runtime_error("zero dyadic midpoint failed exact root verification");
            }
            if (++guard > 1000000)
                throw std::runtime_error("interval refinement did not reach target precision");
        }
        return false;
    }
};

// Independent reconstruction and structural verification used by tests/CLI.
inline bool verify_solution(const Poly& input, const Solution& solution,
                            std::string* report = nullptr) {
    auto fail = [&](const std::string& message) {
        if (report) *report = message;
        return false;
    };
    if (!solution.successful()) return fail("solver status: " + solution.error_message);
    if (solution.zero_polynomial) {
        Poly trimmed = input;
        poly_trim(trimmed);
        return poly_is_zero(trimmed);
    }

    Poly trimmed_input = input;
    poly_trim(trimmed_input);
    Poly reconstructed{BigInt(1)};
    for (const SquarefreeFactor& factor : solution.factors) {
        if (factor.multiplicity <= 0 || poly_degree(factor.polynomial) < 1)
            return fail("invalid factor multiplicity or constant factor");
        reconstructed = poly_multiply(reconstructed,
                                      poly_power(factor.polynomial, factor.multiplicity));
    }
    reconstructed = poly_scale(reconstructed, solution.positive_content);
    if (solution.leading_sign < 0) reconstructed = poly_negate(reconstructed);
    poly_trim(reconstructed);
    if (reconstructed != trimmed_input)
        return fail("factor reconstruction is not coefficient-identical");

    for (std::size_t i = 0; i < solution.factors.size(); ++i) {
        const Poly& fi = solution.factors[i].polynomial;
        if (poly_gcd(fi, poly_derivative(fi)) != Poly{BigInt(1)})
            return fail("a reported factor is not squarefree");
        for (std::size_t j = i + 1; j < solution.factors.size(); ++j) {
            if (poly_gcd(fi, solution.factors[j].polynomial) != Poly{BigInt(1)})
                return fail("reported factors are not pairwise coprime");
        }
    }

    for (std::size_t i = 0; i < solution.roots.size(); ++i) {
        const RootResult& root = solution.roots[i];
        if (root.multiplicity != solution.factors[static_cast<std::size_t>(root.factor_index)].multiplicity)
            return fail("root multiplicity does not match its factor");
        if (root.exact_rational) {
            if (root.rational_denominator <= BigInt(0) ||
                BigInt::gcd(root.rational_numerator.abs(), root.rational_denominator) != BigInt(1))
                return fail("rational root is not reduced with positive denominator");
            if (poly_rational_sign(trimmed_input, root.rational_numerator,
                                   root.rational_denominator) != 0)
                return fail("reported rational root does not evaluate to zero");
        } else {
            const Poly& factor =
                solution.factors[static_cast<std::size_t>(root.factor_index)].polynomial;
            const int left = poly_rational_sign(factor, root.left.numerator, root.left.denominator);
            const int right = poly_rational_sign(factor, root.right.numerator, root.right.denominator);
            if (left == 0 || right == 0 || left == right)
                return fail("irrational interval lacks opposite exact endpoint signs");
            if (compare_rational(root.left.numerator, root.left.denominator,
                                 root.right.numerator, root.right.denominator) >= 0)
                return fail("interval endpoints are not increasing");
        }
        if (i + 1 < solution.roots.size()) {
            const RootResult& next = solution.roots[i + 1];
            const RationalEndpoint& current_right =
                root.exact_rational ? root.left : root.right;
            const RationalEndpoint& next_left = next.left;
            if (compare_rational(current_right.numerator, current_right.denominator,
                                 next_left.numerator, next_left.denominator) >= 0)
                return fail("root intervals are not strictly disjoint in sorted order");
        }
    }
    return true;
}

} // namespace gsb
