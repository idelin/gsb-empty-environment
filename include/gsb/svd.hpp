#ifndef GSB_SVD_HPP
#define GSB_SVD_HPP

#include <cstddef>
#include <cstdint>
#include <vector>

namespace gsb {

// Stable error codes. Numeric values are part of the public API.
enum class SvdStatus : std::int32_t {
    ok = 0,
    invalid_dimensions = 1,
    non_finite_input = 2,
    invalid_threshold = 3,
    allocation_failed = 4,
    did_not_converge = 5,
    internal_error = 6
};

[[nodiscard]] const char* status_message(SvdStatus status) noexcept;

struct SvdOptions {
    // Absolute singular-value cutoff used for rank truncation. A singular
    // value is retained when sigma > threshold. The default (zero) keeps all
    // numerically nonzero singular values, with a machine-precision floor.
    double threshold = 0.0;

    // Maximum number of implicit QR iterations for one singular value.
    std::size_t max_qr_iterations = 1000;
};

// Thin SVD, with all matrices stored in row-major order:
//   A = U * diag(singular_values) * vt
//   U:  m by k,  vt: k by n,  k = min(m, n)
// Singular values are nonnegative and sorted in descending order.
//
// The optional solution is the minimum-norm truncated least-squares solution
// for b (m by rhs_columns), using the same cutoff as `rank`.
struct SvdResult {
    SvdStatus status = SvdStatus::ok;
    std::size_t m = 0;
    std::size_t n = 0;
    std::size_t k = 0;
    std::size_t rank = 0;

    std::vector<double> singular_values;
    std::vector<double> u;
    std::vector<double> vt;

    // Empty when no right-hand side was supplied.
    std::size_t rhs_columns = 0;
    std::vector<double> solution; // n by rhs_columns, row-major

    [[nodiscard]] bool ok() const noexcept { return status == SvdStatus::ok; }
    [[nodiscard]] explicit operator bool() const noexcept { return ok(); }
};

// Takes ownership of `a`. Pass std::move(a) to perform a 4000-by-4000 SVD
// without making a second copy of the input matrix.
[[nodiscard]] SvdResult svd(std::vector<double> a,
                            std::size_t rows,
                            std::size_t cols,
                            const SvdOptions& options = {});

// Solves A X = B in the truncated minimum-norm least-squares sense as part of
// the same decomposition. `b` is m by rhs_columns and is consumed.
[[nodiscard]] SvdResult svd_solve(std::vector<double> a,
                                  std::size_t rows,
                                  std::size_t cols,
                                  std::vector<double> b,
                                  std::size_t rhs_columns,
                                  double threshold,
                                  const SvdOptions& options = {});

// Convenience overload with the cutoff carried in SvdOptions.
[[nodiscard]] SvdResult svd_solve(std::vector<double> a,
                                  std::size_t rows,
                                  std::size_t cols,
                                  std::vector<double> b,
                                  std::size_t rhs_columns,
                                  const SvdOptions& options = {});

} // namespace gsb

#endif // GSB_SVD_HPP
