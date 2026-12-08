// Basic usage example for the spgemm library.
// Build: cmake --build build --target spgemm_example && ./build/spgemm_example

#include <cstdio>
#include <vector>

#include <spgemm/spgemm.hpp>

using namespace spgemm;

int main() {
    std::printf("spgemm %s example\n", version_string().c_str());

    // A = [[1, 2], [3, 4]], B = [[5, 6], [7, 8]] in COO triplet form.
    std::vector<Triplet<double>> a_trips = {
        {0, 0, 1.0}, {0, 1, 2.0}, {1, 0, 3.0}, {1, 1, 4.0}};
    std::vector<Triplet<double>> b_trips = {
        {0, 0, 5.0}, {0, 1, 6.0}, {1, 0, 7.0}, {1, 1, 8.0}};

    CsrMatrixDouble a = csr_from_triplets<double>(2, 2, a_trips);
    CsrMatrixDouble b = csr_from_triplets<double>(2, 2, b_trips);

    SpGemmResult<CsrMatrixDouble> result = spgemm_csr(a, b);
    const CsrMatrixDouble& c = result.matrix;

    std::printf("C = A * B (CSR, nnz=%lld):\n", static_cast<long long>(c.nnz()));
    for (dim_t i = 0; i < c.rows; ++i) {
        std::printf("  row %lld:", static_cast<long long>(i));
        for (int64_t p = c.row_ptr[i]; p < c.row_ptr[i + 1]; ++p) {
            std::printf("  C(%d)=%.6g", c.col[p], c.val[p]);
        }
        std::printf("\n");
    }
    std::printf("  symbolic candidates=%lld  zeros removed=%lld  aux/output=%.3f%%\n",
                static_cast<long long>(result.stats.symbolic_candidates),
                static_cast<long long>(result.stats.exact_zeros_removed),
                100.0 * result.stats.aux_ratio);

    // Topological transpose: CSR(A) -> CSC(A^T) via the compressed duality.
    CscMatrixDouble a_t = transpose(a);
    std::printf("A^T stored as CSC: shape %lld x %lld, nnz=%lld\n",
                static_cast<long long>(a_t.rows), static_cast<long long>(a_t.cols),
                static_cast<long long>(a_t.nnz()));

    // Independent float64 reference check.
    CsrMatrixDouble reference = reference_spgemm_csr(a, b);
    CompareReport report = compare_csr(c, reference);
    std::printf("reference check: ok=%d max_relative_error=%.3e\n", report.ok,
                report.max_relative_error);
    return report.ok ? 0 : 1;
}
