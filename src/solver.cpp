#include "symra/solver.hpp"

#include "exact_dense.hpp"
#include "modular.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#ifdef SYMRA_DEBUG
#include <iostream>
#endif

namespace symra {

namespace {

using detail::Mod;
using detail::ModEntry;
using detail::ModRow;
using detail::ModSolution;
using detail::ModSystem;
using detail::ModVector;
using detail::ModularStatus;
using detail::PivotPlan;

uint64_t rational_residue(const Rational& value, uint64_t prime, bool& ok) {
    ok = true;
    if (value.is_zero()) {
        return 0;
    }
    uint64_t denominator = value.denominator().mod_u64(prime);
    if (denominator == 0) {
        ok = false;
        return 0;
    }
    uint64_t numerator = value.numerator().mod_u64(prime);
    if (value.numerator().is_negative() && numerator != 0) {
        numerator = prime - numerator;
    }
    if (numerator == 0) {
        return 0;
    }
    const uint64_t inverse = detail::mod_inverse(denominator, prime);
    return detail::mod_mul(numerator, inverse, prime);
}

bool build_mod_system(const SparseMatrix& matrix, const SparseVector& rhs,
                      uint64_t prime, ModSystem& system) {
    system.rows = matrix.rows();
    system.cols = matrix.cols();
    system.prime = prime;
    system.matrix.assign(system.rows, ModRow{});
    system.rhs.assign(system.rows, 0);
    for (uint32_t row = 0; row < system.rows; ++row) {
        ModRow& target = system.matrix[row];
        for (const MatrixEntry& entry : matrix.row_entries(row)) {
            bool ok = false;
            const Mod value = rational_residue(entry.value, prime, ok);
            if (!ok) {
                return false;
            }
            if (value != 0) {
                target.push_back(ModEntry{entry.col, value});
            }
        }
        bool ok = false;
        system.rhs[row] = rational_residue(rhs.coefficient(row), prime, ok);
        if (!ok) {
            return false;
        }
    }
    return true;
}

bool input_divides(const SparseMatrix& matrix, const SparseVector& rhs,
                   uint64_t prime) {
    for (uint32_t row = 0; row < matrix.rows(); ++row) {
        for (const MatrixEntry& entry : matrix.row_entries(row)) {
            if (entry.value.numerator().mod_u64(prime) == 0 ||
                entry.value.denominator().mod_u64(prime) == 0) {
                return true;
            }
        }
    }
    for (const VectorEntry& entry : rhs.entries()) {
        if (entry.value.numerator().mod_u64(prime) == 0 ||
            entry.value.denominator().mod_u64(prime) == 0) {
            return true;
        }
    }
    return false;
}

class PrimeCursor {
public:
    PrimeCursor(const SparseMatrix& matrix, const SparseVector& rhs)
        : matrix_(matrix), rhs_(rhs) {}

    uint64_t next() {
        while (true) {
            if (!has_candidate_) {
                candidate_ = (uint64_t{1} << 61) - 1;
                has_candidate_ = true;
            }
            if (candidate_ < 3) {
                throw std::runtime_error("exhausted modular primes");
            }
            const uint64_t prime = detail::previous_prime(candidate_);
            candidate_ = prime >= 3 ? prime - 2 : 0;
            if (!input_divides(matrix_, rhs_, prime)) {
                return prime;
            }
        }
    }

private:
    const SparseMatrix& matrix_;
    const SparseVector& rhs_;
    uint64_t candidate_ = 0;
    bool has_candidate_ = false;
};

BigInt crt_lift(const BigInt& value, Mod residue,
                const BigInt& old_modulus, uint64_t prime,
                uint64_t inverse_old_modulus) {
    const uint64_t current = value.mod_u64(prime);
    const uint64_t difference = detail::mod_sub(residue, current, prime);
    if (difference == 0) {
        return value;
    }
    const uint64_t multiplier =
        detail::mod_mul(difference, inverse_old_modulus, prime);
    return value + old_modulus.mul_u64(multiplier);
}

struct DenseCrt {
    std::vector<BigInt> values;

    void initialize(std::size_t size) { values.assign(size, BigInt(0)); }

    void add(const std::vector<Mod>& residues, const BigInt& old_modulus,
             uint64_t prime, uint64_t inverse_old_modulus) {
        for (std::size_t i = 0; i < values.size(); ++i) {
            values[i] = crt_lift(values[i], i < residues.size() ? residues[i] : 0,
                                 old_modulus, prime, inverse_old_modulus);
        }
    }
};

struct SparseCrt {
    std::vector<uint32_t> columns;
    std::vector<BigInt> values;

    void add(const ModVector& residues, const BigInt& old_modulus,
             uint64_t prime, uint64_t inverse_old_modulus) {
        std::vector<uint32_t> merged_columns;
        std::vector<BigInt> merged_values;
        merged_columns.reserve(columns.size() + residues.size());
        merged_values.reserve(columns.size() + residues.size());
        std::size_t i = 0;
        std::size_t j = 0;
        while (i < columns.size() || j < residues.size()) {
            uint32_t column = 0;
            Mod residue = 0;
            BigInt value;
            if (j == residues.size() ||
                (i < columns.size() && columns[i] < residues[j].col)) {
                column = columns[i];
                value = values[i];
                ++i;
            } else if (i == columns.size() ||
                       residues[j].col < columns[i]) {
                column = residues[j].col;
                residue = residues[j].value;
                ++j;
            } else {
                column = columns[i];
                value = values[i];
                residue = residues[j].value;
                ++i;
                ++j;
            }
            merged_columns.push_back(column);
            merged_values.push_back(crt_lift(value, residue, old_modulus,
                                             prime, inverse_old_modulus));
        }
        columns = std::move(merged_columns);
        values = std::move(merged_values);
    }
};

ModVector dense_to_mod_vector(const std::vector<Mod>& dense) {
    ModVector sparse;
    sparse.reserve(dense.size());
    for (std::size_t i = 0; i < dense.size(); ++i) {
        if (dense[i] != 0) {
            sparse.push_back(ModEntry{static_cast<uint32_t>(i), dense[i]});
        }
    }
    return sparse;
}

bool try_reconstruct(const BigInt& residue, const BigInt& modulus,
                     Rational& result) {
    if (residue.is_zero()) {
        result = Rational(0);
        return true;
    }
    const std::size_t bits = modulus.bit_length();
    if (bits < 3) {
        return false;
    }
    const BigInt bound =
        BigInt::from_uint64(1) << static_cast<unsigned>((bits - 1) / 2);
    BigInt r0 = modulus;
    BigInt r1 = residue;
    BigInt t0(0);
    BigInt t1(1);
    while (r1 >= bound) {
        auto division = BigInt::divmod(r0, r1);
        BigInt r2 = std::move(division.second);
        BigInt t2 = t0 - division.first * t1;
        r0 = std::move(r1);
        r1 = std::move(r2);
        t0 = std::move(t1);
        t1 = std::move(t2);
        if (r1.is_zero()) {
            break;
        }
    }
    if (t1.is_zero() || r1.abs() >= bound || t1.abs() >= bound) {
#ifdef SYMRA_DEBUG
        std::cerr << "[symra] reconstruct final reject r1bits="
                  << r1.abs().bit_length() << " t1bits="
                  << t1.abs().bit_length() << " boundbits="
                  << bound.bit_length() << " modulusbits=" << bits << "\n";
#endif
        return false;
    }
    BigInt check = r1 - residue * t1;
    Rational candidate(r1, t1);
    if (!BigInt::divmod(check, modulus).second.is_zero()) {
        return false;
    }
    result = std::move(candidate);
    return true;
}

bool reconstruct_dense(const DenseCrt& state, const BigInt& modulus,
                       uint32_t size, SparseVector& output) {
    SparseVector candidate(size);
    for (std::size_t i = 0; i < state.values.size(); ++i) {
        Rational value;
        if (!try_reconstruct(state.values[i], modulus, value)) {
#ifdef SYMRA_DEBUG
            std::cerr << "[symra] dense reconstruct failed index=" << i
                      << " acc_bits=" << state.values[i].bit_length()
                      << " modulus_bits=" << modulus.bit_length() << "\n";
#endif
            return false;
        }
        if (!value.is_zero()) {
            candidate.set(static_cast<uint32_t>(i), value);
        }
    }
    output = std::move(candidate);
    return true;
}

bool reconstruct_sparse(const SparseCrt& state, const BigInt& modulus,
                        uint32_t size, SparseVector& output) {
    SparseVector candidate(size);
    for (std::size_t i = 0; i < state.columns.size(); ++i) {
        Rational value;
        if (!try_reconstruct(state.values[i], modulus, value)) {
#ifdef SYMRA_DEBUG
            std::cerr << "[symra] sparse reconstruct failed col="
                      << state.columns[i]
                      << " acc_bits=" << state.values[i].bit_length()
                      << " modulus_bits=" << modulus.bit_length() << "\n";
#endif
            return false;
        }
        if (!value.is_zero()) {
            candidate.set(state.columns[i], value);
        }
    }
    output = std::move(candidate);
    return true;
}

class RationalLookup {
public:
    explicit RationalLookup(uint32_t size) : values_(size, nullptr) {}

    void populate(const SparseVector& vector) {
        for (const VectorEntry& entry : vector.entries()) {
            if (entry.index < values_.size()) {
                values_[entry.index] = &entry.value;
            }
        }
    }

    const Rational* get(uint32_t index) const {
        return index < values_.size() ? values_[index] : nullptr;
    }

private:
    std::vector<const Rational*> values_;
};

constexpr std::size_t kCommonDenominatorLimit = 32;

Rational sum_term_pairs(
    const std::vector<std::pair<BigInt, BigInt>>& terms) {
    Rational sum(0);
    for (const auto& term : terms) {
        sum += Rational(term.first, term.second);
    }
    return sum;
}

bool check_primal(const SparseMatrix& matrix, const SparseVector& rhs,
                  const SparseVector& solution, std::string* error) {
    RationalLookup lookup(matrix.cols());
    lookup.populate(solution);
    std::vector<BigInt> term_numerators;
    std::vector<BigInt> term_denominators;
    for (uint32_t row = 0; row < matrix.rows(); ++row) {
        term_numerators.clear();
        term_denominators.clear();
        for (const MatrixEntry& entry : matrix.row_entries(row)) {
            if (entry.value.is_zero()) {
                continue;
            }
            const Rational* value = lookup.get(entry.col);
            if (value != nullptr && !value->is_zero()) {
                term_numerators.push_back(entry.value.numerator() *
                                          value->numerator());
                term_denominators.push_back(entry.value.denominator() *
                                            value->denominator());
            }
        }
        const Rational target = rhs.coefficient(row);
        if (term_numerators.empty()) {
            if (!target.is_zero()) {
                if (error != nullptr) {
                    *error = "particular solution residual is nonzero in row " +
                             std::to_string(row);
                }
                return false;
            }
            continue;
        }
        if (term_numerators.size() > kCommonDenominatorLimit) {
            Rational sum(0);
            for (std::size_t i = 0; i < term_numerators.size(); ++i) {
                sum += Rational(term_numerators[i], term_denominators[i]);
            }
            if (!(sum == target)) {
                if (error != nullptr) {
                    *error =
                        "particular solution residual is nonzero in row " +
                        std::to_string(row);
                }
                return false;
            }
            continue;
        }
        // One common denominator per row avoids the repeated gcd work of
        // adding reduced rationals term by term.  This path is especially
        // useful for long rows with hundreds-digit denominators.
        BigInt common_denominator(1);
        for (const BigInt& denominator : term_denominators) {
            common_denominator *= denominator;
        }
        BigInt numerator(0);
        for (std::size_t i = 0; i < term_numerators.size(); ++i) {
            numerator +=
                term_numerators[i] *
                BigInt::divmod(common_denominator, term_denominators[i]).first;
        }
        const bool equal =
            numerator * target.denominator() ==
            target.numerator() * common_denominator;
        if (!equal) {
            if (error != nullptr) {
                *error = "particular solution residual is nonzero in row " +
                         std::to_string(row);
            }
            return false;
        }
    }
    return true;
}

bool check_kernel(const SparseMatrix& matrix,
                  const std::vector<SparseVector>& basis,
                  std::string* error) {
    std::vector<BigInt> term_numerators;
    std::vector<BigInt> term_denominators;
    for (std::size_t index = 0; index < basis.size(); ++index) {
        const SparseVector& vector = basis[index];
        if (vector.size() != matrix.cols()) {
            if (error != nullptr) {
                *error = "kernel vector size mismatch";
            }
            return false;
        }
        RationalLookup lookup(matrix.cols());
        lookup.populate(vector);
        for (uint32_t row = 0; row < matrix.rows(); ++row) {
            term_numerators.clear();
            term_denominators.clear();
            for (const MatrixEntry& entry : matrix.row_entries(row)) {
                if (entry.value.is_zero()) {
                    continue;
                }
                const Rational* value = lookup.get(entry.col);
                if (value != nullptr && !value->is_zero()) {
                    term_numerators.push_back(entry.value.numerator() *
                                              value->numerator());
                    term_denominators.push_back(entry.value.denominator() *
                                                value->denominator());
                }
            }
            if (term_numerators.empty()) {
                continue;
            }
            if (term_numerators.size() > kCommonDenominatorLimit) {
                Rational sum(0);
                for (std::size_t i = 0; i < term_numerators.size(); ++i) {
                    sum += Rational(term_numerators[i], term_denominators[i]);
                }
                if (!sum.is_zero()) {
                    if (error != nullptr) {
                        *error = "kernel residual is nonzero in vector " +
                                 std::to_string(index) + ", row " +
                                 std::to_string(row);
                    }
                    return false;
                }
                continue;
            }
            BigInt common_denominator(1);
            for (const BigInt& denominator : term_denominators) {
                common_denominator *= denominator;
            }
            BigInt numerator(0);
            for (std::size_t i = 0; i < term_numerators.size(); ++i) {
                numerator +=
                    term_numerators[i] *
                    BigInt::divmod(common_denominator, term_denominators[i])
                        .first;
            }
            if (!numerator.is_zero()) {
                if (error != nullptr) {
                    *error = "kernel residual is nonzero in vector " +
                             std::to_string(index) + ", row " +
                             std::to_string(row);
                }
                return false;
            }
        }
    }
    return true;
}

bool check_dual(const SparseMatrix& matrix, const SparseVector& rhs,
                const SparseVector& dual, std::string* error) {
    if (dual.size() != matrix.rows()) {
        if (error != nullptr) {
            *error = "dual certificate size mismatch";
        }
        return false;
    }
    RationalLookup lookup(matrix.rows());
    lookup.populate(dual);
    std::vector<std::vector<std::pair<BigInt, BigInt>>> column_terms(
        matrix.cols());
    for (uint32_t row = 0; row < matrix.rows(); ++row) {
        const Rational* value = lookup.get(row);
        if (value == nullptr || value->is_zero()) {
            continue;
        }
        for (const MatrixEntry& entry : matrix.row_entries(row)) {
            if (!entry.value.is_zero()) {
                column_terms[entry.col].push_back(
                    {entry.value.numerator() * value->numerator(),
                     entry.value.denominator() * value->denominator()});
            }
        }
    }
    for (uint32_t col = 0; col < matrix.cols(); ++col) {
        auto& terms = column_terms[col];
        if (terms.empty()) {
            continue;
        }
        if (terms.size() > kCommonDenominatorLimit) {
            if (!sum_term_pairs(terms).is_zero()) {
                if (error != nullptr) {
                    *error =
                        "dual certificate does not lie in the left kernel";
                }
                return false;
            }
            continue;
        }
        BigInt common_denominator(1);
        for (const auto& term : terms) {
            common_denominator *= term.second;
        }
        BigInt numerator(0);
        for (const auto& term : terms) {
            numerator +=
                term.first *
                BigInt::divmod(common_denominator, term.second).first;
        }
        if (!numerator.is_zero()) {
            if (error != nullptr) {
                *error = "dual certificate does not lie in the left kernel";
            }
            return false;
        }
    }
    std::vector<std::pair<BigInt, BigInt>> dot_terms;
    for (uint32_t row = 0; row < matrix.rows(); ++row) {
        const Rational* value = lookup.get(row);
        if (value != nullptr && !value->is_zero()) {
            const Rational target = rhs.coefficient(row);
            if (!target.is_zero()) {
                dot_terms.push_back(
                    {value->numerator() * target.numerator(),
                     value->denominator() * target.denominator()});
            }
        }
    }
    BigInt dot_numerator(0);
    BigInt dot_denominator(1);
    if (!dot_terms.empty()) {
        if (dot_terms.size() > kCommonDenominatorLimit) {
            if (!(sum_term_pairs(dot_terms) == Rational(1))) {
                if (error != nullptr) {
                    *error =
                        "dual certificate does not satisfy b^T y = 1";
                }
                return false;
            }
            return true;
        }
        for (const auto& term : dot_terms) {
            dot_denominator *= term.second;
        }
        for (const auto& term : dot_terms) {
            dot_numerator +=
                term.first * BigInt::divmod(dot_denominator, term.second).first;
        }
    }
    if (!(dot_numerator == dot_denominator)) {
        if (error != nullptr) {
            *error = "dual certificate does not satisfy b^T y = 1";
        }
        return false;
    }
    return true;
}

bool check_kernel_independence(const SolveResult& result, std::string* error) {
    if (result.kernel_basis.size() != result.free_columns.size()) {
        if (error != nullptr) {
            *error = "kernel basis length does not match free columns";
        }
        return false;
    }
    for (std::size_t i = 0; i < result.free_columns.size(); ++i) {
        for (std::size_t j = 0; j < result.free_columns.size(); ++j) {
            const Rational value =
                result.kernel_basis[i].coefficient(result.free_columns[j]);
            const Rational expected = i == j ? Rational(1) : Rational(0);
            if (!(value == expected)) {
                if (error != nullptr) {
                    *error = "kernel basis is not in reduced free-variable form";
                }
                return false;
            }
        }
    }
    return true;
}

bool prefers(const ModSolution& candidate, const ModSolution& current) {
    if (candidate.rank != current.rank) {
        return candidate.rank > current.rank;
    }
    if (candidate.consistent != current.consistent) {
        return !candidate.consistent;
    }
    return false;
}

bool reaches_verify_point(std::size_t count, std::size_t maximum) {
    static const std::size_t points[] = {2,  3,  4,  5,  6,  8,  10, 12,
                                         16, 20, 24, 32, 40, 48, 64, 80,
                                         96, 128, 160};
    for (std::size_t point : points) {
        if (point == count) {
            return true;
        }
        if (point > count) {
            break;
        }
    }
    return count == maximum;
}

struct Seed {
    uint64_t prime = 0;
    ModSystem system;
    ModSolution solution;
};

std::optional<Seed> sample_seed(PrimeCursor& cursor, const SparseMatrix& matrix,
                                const SparseVector& rhs,
                                const SolveOptions& options) {
    const std::size_t samples = std::max<std::size_t>(1, options.initial_plans);
    std::optional<Seed> best;
    for (std::size_t sample = 0; sample < samples; ++sample) {
        const uint64_t prime = cursor.next();
        ModSystem system;
        if (!build_mod_system(matrix, rhs, prime, system)) {
            continue;
        }
        ModSolution solution;
        std::string error;
        ModularStatus status =
            detail::solve_modular(system, nullptr, solution, &error);
        if (status != ModularStatus::Ok) {
            continue;
        }
        if (!best || prefers(solution, best->solution)) {
            best = Seed{prime, std::move(system), std::move(solution)};
        }
    }
    return best;
}

bool build_dual_system(const SparseMatrix& matrix, const SparseVector& rhs,
                       SparseMatrix& dual_matrix, SparseVector& dual_rhs) {
    std::vector<Triplet> triplets;
    triplets.reserve(matrix.nnz() + rhs.nnz());
    for (uint32_t row = 0; row < matrix.rows(); ++row) {
        for (const MatrixEntry& entry : matrix.row_entries(row)) {
            triplets.push_back(Triplet{entry.col, row, entry.value});
        }
    }
    for (const VectorEntry& entry : rhs.entries()) {
        triplets.push_back(Triplet{matrix.cols(), entry.index, entry.value});
    }
    dual_matrix = SparseMatrix(matrix.cols() + 1, matrix.rows(), triplets);
    dual_rhs = SparseVector(matrix.cols() + 1);
    dual_rhs.set(matrix.cols(), Rational(1));
    return true;
}

SolveResult make_result(const Seed& seed, SparseVector particular,
                        std::vector<SparseVector> kernel, SparseVector dual,
                        uint32_t rows, uint32_t cols) {
    SolveResult result;
    result.status =
        seed.solution.consistent ? SolveStatus::Consistent
                                 : SolveStatus::Inconsistent;
    result.rows = rows;
    result.cols = cols;
    result.rank = seed.solution.rank;
    result.pivot_columns = seed.solution.pivot_columns;
    result.free_columns = seed.solution.free_columns;
    result.particular_solution = std::move(particular);
    result.kernel_basis = std::move(kernel);
    result.dual_certificate = std::move(dual);
    return result;
}

} // namespace

SolveResult solve(const SparseMatrix& matrix, const SparseVector& rhs,
                  const SolveOptions& options) {
    matrix.validate();
    rhs.validate();
    if (rhs.size() != matrix.rows()) {
        throw std::invalid_argument(
            "right-hand side length does not match matrix rows");
    }

    PrimeCursor cursor(matrix, rhs);
    std::optional<Seed> pending;
    std::string last_error;
    for (std::size_t attempt = 0; attempt < options.plan_attempts; ++attempt) {
        std::optional<Seed> seed;
        if (pending) {
            seed = std::move(pending);
            pending.reset();
        } else {
            seed = sample_seed(cursor, matrix, rhs, options);
        }
        if (!seed) {
            continue;
        }
#ifdef SYMRA_DEBUG
        std::cerr << "[symra] attempt " << attempt << " seed p=" << seed->prime
                  << " rank=" << seed->solution.rank
                  << " consistent=" << seed->solution.consistent
                  << " free=" << seed->solution.free_columns.size() << "\n";
#endif

        PivotPlan dual_plan;
        ModSystem dual_seed_system;
        ModSolution dual_seed_solution;
        SparseMatrix dual_matrix;
        SparseVector dual_rhs;
        bool have_dual_seed = false;
        if (!seed->solution.consistent) {
            build_dual_system(matrix, rhs, dual_matrix, dual_rhs);
            if (!build_mod_system(dual_matrix, dual_rhs, seed->prime,
                                  dual_seed_system)) {
                continue;
            }
            std::string error;
            if (detail::solve_modular(dual_seed_system, nullptr,
                                      dual_seed_solution, &error) !=
                    ModularStatus::Ok ||
                !dual_seed_solution.consistent) {
                continue;
            }
            dual_plan = dual_seed_solution.plan;
            have_dual_seed = true;
        }

        BigInt modulus(1);
        DenseCrt particular_crt;
        SparseCrt dual_crt;
        std::vector<SparseCrt> kernel_crt(seed->solution.free_columns.size());
        if (seed->solution.consistent) {
            particular_crt.initialize(matrix.cols());
        }

        auto add_prime_data = [&](const ModSystem& system,
                                  const ModSolution& solution) {
            const uint64_t old_residue = modulus.mod_u64(system.prime);
            const uint64_t inverse =
                detail::mod_inverse(old_residue, system.prime);
            const BigInt old_modulus = modulus;
            if (seed->solution.consistent) {
                particular_crt.add(solution.particular, old_modulus,
                                   system.prime, inverse);
            }
            for (std::size_t i = 0; i < kernel_crt.size(); ++i) {
                kernel_crt[i].add(solution.kernel_basis[i], old_modulus,
                                  system.prime, inverse);
            }
            modulus = modulus * BigInt::from_uint64(system.prime);
        };

        auto add_dual_data = [&](const ModSystem& system,
                                 const ModSolution& solution) {
            const uint64_t old_residue = modulus.mod_u64(system.prime);
            const uint64_t inverse =
                detail::mod_inverse(old_residue, system.prime);
            dual_crt.add(dense_to_mod_vector(solution.particular), modulus,
                         system.prime, inverse);
            // Note: modulus is intentionally not advanced here; the primary
            // image advances it once per prime.
        };

        // Seed image (modulus was 1).
        {
            const uint64_t inverse = 1;
            if (seed->solution.consistent) {
                particular_crt.add(seed->solution.particular, modulus,
                                   seed->prime, inverse);
            }
            for (std::size_t i = 0; i < kernel_crt.size(); ++i) {
                kernel_crt[i].add(seed->solution.kernel_basis[i], modulus,
                                  seed->prime, inverse);
            }
            if (have_dual_seed) {
                dual_crt.add(
                    dense_to_mod_vector(dual_seed_solution.particular),
                    modulus, seed->prime, inverse);
            }
            modulus = BigInt::from_uint64(seed->prime);
        }

        std::size_t prime_count = 1;
        bool restart_attempt = false;
        while (prime_count < options.max_primes) {
            const uint64_t prime = cursor.next();
            ModSystem system;
            if (!build_mod_system(matrix, rhs, prime, system)) {
                continue;
            }
            ModSolution solution;
            std::string error;
            ModularStatus status =
                detail::solve_modular(system, &seed->solution.plan, solution,
                                      &error);
            if (status == ModularStatus::BadPrime) {
                continue;
            }
            if (status == ModularStatus::PlanMismatch ||
                (status == ModularStatus::Ok &&
                 (solution.rank != seed->solution.rank ||
                  solution.free_columns != seed->solution.free_columns ||
                  solution.consistent != seed->solution.consistent))) {
                ModSolution independent;
                std::string independent_error;
                if (detail::solve_modular(system, nullptr, independent,
                                          &independent_error) ==
                        ModularStatus::Ok &&
                    prefers(independent, seed->solution)) {
                    pending = Seed{prime, std::move(system),
                                   std::move(independent)};
                    restart_attempt = true;
                    break;
                }
                continue;
            }
            if (status != ModularStatus::Ok) {
                continue;
            }

            if (!seed->solution.consistent) {
                ModSystem dual_system;
                if (!build_mod_system(dual_matrix, dual_rhs, prime,
                                      dual_system)) {
                    continue;
                }
                ModSolution dual_solution;
                std::string dual_error;
                const ModularStatus dual_status =
                    detail::solve_modular(dual_system, &dual_plan,
                                          dual_solution, &dual_error);
                if (dual_status == ModularStatus::BadPrime) {
                    continue;
                }
                if (dual_status != ModularStatus::Ok) {
                    restart_attempt = true;
                    break;
                }
                if (!dual_solution.consistent ||
                    dual_solution.free_columns !=
                        dual_seed_solution.free_columns) {
                    restart_attempt = true;
                    break;
                }
                add_dual_data(system, dual_solution);
            }
            add_prime_data(system, solution);
            ++prime_count;

            if (!reaches_verify_point(prime_count, options.max_primes)) {
                continue;
            }
#ifdef SYMRA_DEBUG
            std::cerr << "[symra] verify point primes=" << prime_count
                      << " bits=" << modulus.bit_length() << "\n";
#endif

            bool complete = true;
            SparseVector particular(matrix.cols());
            if (seed->solution.consistent) {
                complete = reconstruct_dense(particular_crt, modulus,
                                             matrix.cols(), particular);
            }
            std::vector<SparseVector> kernel;
            if (complete &&
                (seed->solution.consistent ||
                 options.kernel_on_inconsistent)) {
                kernel.clear();
                kernel.reserve(kernel_crt.size());
                for (std::size_t i = 0; i < kernel_crt.size(); ++i) {
                    SparseVector vector(matrix.cols());
                    if (!reconstruct_sparse(kernel_crt[i], modulus,
                                            matrix.cols(), vector)) {
                        complete = false;
                        break;
                    }
                    vector.set(seed->solution.free_columns[i], Rational(1));
                    kernel.push_back(std::move(vector));
                }
            }
            SparseVector dual;
            if (complete && !seed->solution.consistent) {
                complete = reconstruct_sparse(dual_crt, modulus, matrix.rows(),
                                              dual);
            }
            if (!complete) {
#ifdef SYMRA_DEBUG
                std::cerr << "[symra] reconstruction incomplete\n";
#endif
                continue;
            }

            SolveResult candidate =
                make_result(*seed, std::move(particular), std::move(kernel),
                            std::move(dual), matrix.rows(), matrix.cols());
            bool verified = options.verify
                                ? verify_result(matrix, rhs, candidate,
                                                &last_error)
                                : true;
            if (verified) {
#ifdef SYMRA_DEBUG
                std::cerr << "[symra] verified\n";
#endif
                return candidate;
            }
#ifdef SYMRA_DEBUG
            std::cerr << "[symra] verification failed: " << last_error << "\n";
#endif
            // A complete reconstruction that fails exact verification can
            // mean either (a) the modulus is still too small for a value
            // outside the uniqueness radius, or (b) the pivot plan's
            // consistency/rank is not the generic one.  Re-solve independently
            // to distinguish the two cheaply.
            ModSolution independent;
            std::string independent_error;
            if (detail::solve_modular(system, nullptr, independent,
                                      &independent_error) ==
                    ModularStatus::Ok &&
                prefers(independent, seed->solution)) {
                pending = Seed{prime, std::move(system),
                               std::move(independent)};
                restart_attempt = true;
                break;
            }
        }
        if (restart_attempt) {
            continue;
        }
    }

    if (options.exact_fallback &&
        std::max(matrix.rows(), matrix.cols()) <=
            options.fallback_max_dimension) {
        return detail::solve_dense_exact(matrix, rhs);
    }
    throw std::runtime_error(
        "exact modular reconstruction did not certify a result: " + last_error);
}

SolveResult solve(const SparseMatrix& matrix,
                  const std::vector<Rational>& rhs,
                  const SolveOptions& options) {
    if (rhs.size() != matrix.rows()) {
        throw std::invalid_argument(
            "right-hand side length does not match matrix rows");
    }
    std::vector<VectorEntry> entries;
    for (std::size_t i = 0; i < rhs.size(); ++i) {
        if (!rhs[i].is_zero()) {
            entries.push_back(
                VectorEntry{static_cast<uint32_t>(i), rhs[i]});
        }
    }
    return solve(matrix, SparseVector(matrix.rows(), entries), options);
}

bool verify_result(const SparseMatrix& matrix, const SparseVector& rhs,
                   const SolveResult& result, std::string* diagnostic_error) {
    if (result.rows != matrix.rows() || result.cols != matrix.cols()) {
        if (diagnostic_error != nullptr) {
            *diagnostic_error = "result dimensions do not match the matrix";
        }
        return false;
    }
    if (rhs.size() != matrix.rows()) {
        if (diagnostic_error != nullptr) {
            *diagnostic_error = "right-hand side length mismatch";
        }
        return false;
    }
    if (result.rank + result.kernel_basis.size() != matrix.cols()) {
        if (diagnostic_error != nullptr) {
            *diagnostic_error = "rank plus nullity does not equal column count";
        }
        return false;
    }
    if (!check_kernel(matrix, result.kernel_basis, diagnostic_error)) {
        return false;
    }
    if (!check_kernel_independence(result, diagnostic_error)) {
        return false;
    }
    if (result.consistent()) {
        if (result.particular_solution.size() != matrix.cols()) {
            if (diagnostic_error != nullptr) {
                *diagnostic_error = "particular solution size mismatch";
            }
            return false;
        }
        if (!check_primal(matrix, rhs, result.particular_solution,
                          diagnostic_error)) {
            return false;
        }
        if (result.dual_certificate.nnz() != 0) {
            if (diagnostic_error != nullptr) {
                *diagnostic_error =
                    "consistent result carries a dual certificate";
            }
            return false;
        }
    } else {
        if (!check_dual(matrix, rhs, result.dual_certificate,
                        diagnostic_error)) {
            return false;
        }
        if (result.particular_solution.nnz() != 0) {
            if (diagnostic_error != nullptr) {
                *diagnostic_error =
                    "inconsistent result carries a particular solution";
            }
            return false;
        }
    }
    return true;
}

uint32_t exact_rank(const SparseMatrix& matrix, const SolveOptions& options) {
    SparseVector zero(matrix.rows());
    SolveResult result = solve(matrix, zero, options);
    return result.rank;
}

} // namespace symra
