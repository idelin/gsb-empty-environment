#pragma once

#include "gsb/bigint.hpp"
#include "gsb/dense_matrix.hpp"
#include "gsb/triplet_matrix.hpp"

#include <optional>
#include <vector>

namespace gsb {

using BigDenseMatrix = DenseMatrix<BigInt>;

struct AlgebraOptions {
    // Materialize U in S = U A V.  Dense transforms are O(m^2) / O(n^2)
    // storage and are mainly intended for small or medium matrices.
    bool computeLeftTransform = false;
    bool computeRightTransform = false;

    // Build the complete integer kernel basis when solving.
    bool computeKernelBasis = true;

    // Split disconnected bipartite components before Smith elimination and
    // merge their divisibility chains with an exact gcd/lcm sorting network.
    bool componentDecomposition = true;
};

struct SmithForm {
    int rows = 0;
    int columns = 0;
    int rank = 0;

    // Positive invariant factors d_0 | d_1 | ... | d_{rank-1}.
    std::vector<BigInt> invariantFactors;

    bool hasLeftTransform = false;
    bool hasRightTransform = false;
    BigDenseMatrix leftTransform;   // U, rows x rows
    BigDenseMatrix rightTransform;  // V, columns x columns
};

struct Solution {
    bool solvable = false;

    // One particular integer solution of A x = rhs, length A.columns().
    std::vector<BigInt> particular;

    // Complete integer basis of ker_Z(A), stored as one basis vector per row.
    // The number of rows equals A.columns() - Smith rank.
    BigDenseMatrix kernelBasis;
};

struct AnalysisResult {
    SmithForm smith;
    Solution solution;
};

// Compute the unique nonnegative Smith normal form invariant-factor sequence.
SmithForm computeSmithForm(const TripletMatrix& matrix,
                          const AlgebraOptions& options = {});

// Solve A x = rhs over Z and return a particular solution plus a saturated
// integer basis of the homogeneous solution lattice.
Solution solveLinearSystem(const TripletMatrix& matrix,
                           const std::vector<BigInt>& rhs,
                           const AlgebraOptions& options = {});

// Convenience analysis that computes Smith data and, when rhs is present,
// the corresponding equation solution.
AnalysisResult analyzeMatrix(const TripletMatrix& matrix,
                              const std::optional<std::vector<BigInt>>& rhs,
                              const AlgebraOptions& options = {});

// Canonicalize the concatenated invariant-factor chains of independent blocks
// into one chain d_0 | ... | d_{k-1}.  Uses an exact compare-exchange network
// with gcd (prime-valuation minimum) and lcm (maximum).
std::vector<BigInt> canonicalizeInvariantFactors(std::vector<BigInt> factors);

} // namespace gsb
