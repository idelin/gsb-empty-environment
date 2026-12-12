#ifndef SYMRA_SOLVER_HPP
#define SYMRA_SOLVER_HPP

#include "symra/rational.hpp"
#include "symra/sparse.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace symra {

enum class SolveStatus {
    Consistent,
    Inconsistent,
};

struct SolveOptions {
    // Hard cap on the number of modular images used for one reconstruction
    // attempt before a fresh pivot plan is tried.
    std::size_t max_primes = 160;

    // Number of independent pivot plans sampled initially.  Every extra plan
    // slightly increases startup cost, but protects against a prime that
    // accidentally divides a non-zero minor.
    std::size_t initial_plans = 1;

    // Exact rational verification is mandatory for a successful result.  It
    // may be disabled only for debugging/benchmarking, never for trusted use.
    bool verify = true;

    // Retry with a different prime if reconstruction/certification fails.
    std::size_t plan_attempts = 8;

    // Compute the kernel basis and rank even for inconsistent systems.
    bool kernel_on_inconsistent = true;

    // If modular reconstruction cannot certify a result, fall back to a dense
    // exact fraction-free RREF.  This is intentionally a safety net; the
    // modular path is the normal algorithm.
    bool exact_fallback = true;

    // Used by the exact fallback to avoid unbounded intermediate expression
    // growth.  A zero value means no explicit limit.
    std::size_t fallback_max_dimension = 512;
};

struct SolveResult {
    SolveStatus status = SolveStatus::Inconsistent;
    uint32_t rows = 0;
    uint32_t cols = 0;
    uint32_t rank = 0;
    std::vector<uint32_t> pivot_columns;
    std::vector<uint32_t> free_columns;

    // Empty when the system is inconsistent.
    SparseVector particular_solution;

    // Columns of the exact kernel (nullspace) of A.  These vectors have
    // mutually independent free variables; in particular, they are linearly
    // independent by construction.
    std::vector<SparseVector> kernel_basis;

    // Empty when the system is consistent.  For an inconsistent system this
    // vector satisfies A^T y = 0 and b^T y = 1, and is therefore a strict
    // infeasibility certificate.
    SparseVector dual_certificate;

    bool consistent() const noexcept {
        return status == SolveStatus::Consistent;
    }
};

SolveResult solve(const SparseMatrix& matrix, const SparseVector& rhs,
                  const SolveOptions& options = {});

SolveResult solve(const SparseMatrix& matrix,
                  const std::vector<Rational>& rhs,
                  const SolveOptions& options = {});

// Checks A x = b, A v = 0 for every kernel vector, and the dual certificate
// when applicable.  Returns true on success and writes a diagnostic to
// diagnostic_error when false.
bool verify_result(const SparseMatrix& matrix, const SparseVector& rhs,
                   const SolveResult& result,
                   std::string* diagnostic_error = nullptr);

// Convenience wrapper returning the exact rank only.
uint32_t exact_rank(const SparseMatrix& matrix,
                    const SolveOptions& options = {});

} // namespace symra

#endif
