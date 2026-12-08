// Self-contained test suite for the spgemm library (no external framework).
// Covers: CSR/CSC SpGEMM correctness vs float64 reference, exact-zero
// pruning, NaN/inf propagation, topological transpose and format conversion,
// power-law skew with empty rows, all validation/overflow/mismatch paths,
// and the zero-reallocation / auxiliary-memory resource audit.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <string>
#include <typeinfo>
#include <vector>

#include <spgemm/spgemm.hpp>

using namespace spgemm;

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                                      \
    do {                                                                                     \
        ++g_checks;                                                                          \
        if (!(condition)) {                                                                  \
            ++g_failures;                                                                    \
            std::printf("  [FAIL] %s:%d  CHECK(%s)\n", __FILE__, __LINE__, #condition);      \
        }                                                                                    \
    } while (0)

template <class Exception, class Function>
bool expect_throw(Function&& function) {
    try {
        function();
    } catch (const Exception&) {
        return true;
    } catch (const std::exception& ex) {
        std::printf("  [FAIL] expected %s but got %s: %s\n", typeid(Exception).name(),
                    typeid(ex).name(), ex.what());
        return false;
    } catch (...) {
        std::printf("  [FAIL] expected %s but got unknown exception\n",
                    typeid(Exception).name());
        return false;
    }
    return false;
}

template <class Function>
void run_test(const char* name, Function&& function) {
    std::printf("== %s\n", name);
    const int before = g_failures;
    try {
        function();
    } catch (const std::exception& ex) {
        ++g_failures;
        std::printf("  [FAIL] uncaught std::exception: %s\n", ex.what());
    } catch (...) {
        ++g_failures;
        std::printf("  [FAIL] uncaught unknown exception\n");
    }
    if (g_failures == before) {
        std::printf("   ok\n");
    }
}

bool nearly(double lhs, double rhs, double tol = 1.0e-12) {
    const double scale = std::max(1.0, std::max(std::abs(lhs), std::abs(rhs)));
    return std::abs(lhs - rhs) <= tol * scale;
}

// Dense reference for tiny hand-built cases.
std::vector<double> dense_multiply(const std::vector<double>& a,
                                    const std::vector<double>& b, int ra, int ka, int sb) {
    std::vector<double> c(static_cast<size_t>(ra) * sb, 0.0);
    for (int i = 0; i < ra; ++i) {
        for (int k = 0; k < ka; ++k) {
            for (int j = 0; j < sb; ++j) {
                c[static_cast<size_t>(i) * sb + j] +=
                    a[static_cast<size_t>(i) * ka + k] *
                    b[static_cast<size_t>(k) * sb + j];
            }
        }
    }
    return c;
}

CsrMatrixDouble make_simple_a() {
    return csr_from_triplets<double>(
        2, 2,
        {{0, 0, 1.0}, {0, 1, 2.0}, {1, 0, 3.0}, {1, 1, 4.0}});
}

CsrMatrixDouble make_simple_b() {
    return csr_from_triplets<double>(
        2, 2,
        {{0, 0, 5.0}, {0, 1, 6.0}, {1, 0, 7.0}, {1, 1, 8.0}});
}

// ---------------------------------------------------------------------------

void test_known_dense_product() {
    auto a = make_simple_a();
    auto b = make_simple_b();
    auto result = spgemm_csr(a, b);
    const auto& c = result.matrix;
    CHECK(c.rows == 2 && c.cols == 2);
    CHECK(c.nnz() == 4);
    const std::vector<double> expected = dense_multiply(
        {1, 2, 3, 4}, {5, 6, 7, 8}, 2, 2, 2);
    for (int i = 0; i < 2; ++i) {
        for (int p = c.row_ptr[i]; p < c.row_ptr[i + 1]; ++p) {
            const int j = c.col[p];
            CHECK(nearly(c.val[p], expected[static_cast<size_t>(i) * 2 + j], 1e-15));
        }
    }
    CHECK(result.stats.exact_zeros_removed == 0);
    CHECK(result.stats.output_buffer_reallocations == 0);
}

void test_rectangular_product() {
    // A is 3x4, B is 4x2.
    std::vector<Triplet<double>> ta;
    for (int i = 0; i < 3; ++i)
        for (int k = 0; k < 4; ++k)
            ta.push_back({static_cast<index_t>(i), static_cast<index_t>(k),
                          static_cast<double>(i * 4 + k + 1)});
    std::vector<Triplet<double>> tb;
    for (int k = 0; k < 4; ++k)
        for (int j = 0; j < 2; ++j)
            tb.push_back({static_cast<index_t>(k), static_cast<index_t>(j),
                          static_cast<double>(k * 2 + j + 1)});
    auto a = csr_from_triplets<double>(3, 4, ta);
    auto b = csr_from_triplets<double>(4, 2, tb);
    auto result = spgemm_csr(a, b);
    const auto& c = result.matrix;
    CHECK(c.rows == 3 && c.cols == 2);
    std::vector<double> da(12), db(8);
    for (auto& t : ta) da[static_cast<size_t>(t.row) * 4 + t.col] = t.value;
    for (auto& t : tb) db[static_cast<size_t>(t.row) * 2 + t.col] = t.value;
    auto expected = dense_multiply(da, db, 3, 4, 2);
    int seen = 0;
    for (int i = 0; i < 3; ++i)
        for (int p = c.row_ptr[i]; p < c.row_ptr[i + 1]; ++p) {
            const int j = c.col[p];
            CHECK(nearly(c.val[p], expected[static_cast<size_t>(i) * 2 + j], 1e-12));
            ++seen;
        }
    CHECK(seen == 6);
}

// Crafted cancellation: C(0,0) = 1*2 + 1*(-2) == 0 must disappear exactly.
std::vector<Triplet<double>> cancellation_a_trips() {
    return {{0, 0, 1.0}, {0, 1, 1.0}, {1, 0, 2.0}, {1, 1, -2.0}, {2, 2, 1.0}};
}
std::vector<Triplet<double>> cancellation_b_trips() {
    return {{0, 0, 2.0}, {0, 1, 3.0}, {1, 0, -2.0}, {1, 2, 4.0}, {2, 1, 1.0}};
}

void test_exact_zero_pruning() {
    auto a = csr_from_triplets<double>(3, 3, cancellation_a_trips());
    auto b = csr_from_triplets<double>(3, 3, cancellation_b_trips());
    auto result = spgemm_csr(a, b);
    const auto& c = result.matrix;
    // Six surviving positions; the (0,0) cancellation position is gone.
    CHECK(c.nnz() == 6);
    CHECK(result.stats.symbolic_candidates == 7);
    CHECK(result.stats.exact_zeros_removed == 1);

    std::vector<std::pair<std::pair<int, int>, double>> expected = {
        {{0, 1}, 3.0}, {{0, 2}, 4.0}, {{1, 0}, 8.0},
        {{1, 1}, 6.0}, {{1, 2}, -8.0}, {{2, 1}, 1.0}};
    size_t cursor = 0;
    for (int i = 0; i < c.rows; ++i) {
        for (int p = c.row_ptr[i]; p < c.row_ptr[i + 1]; ++p) {
            CHECK(cursor < expected.size());
            const auto& [coord, value] = expected[cursor++];
            CHECK(i == coord.first);
            CHECK(c.col[p] == coord.second);
            CHECK(c.val[p] == value);  // integer arithmetic is exact
        }
    }
    CHECK(cursor == expected.size());

    // Output columns within every row are sorted.
    for (int i = 0; i < c.rows; ++i) {
        for (int p = c.row_ptr[i] + 1; p < c.row_ptr[i + 1]; ++p) {
            CHECK(c.col[p - 1] < c.col[p]);
        }
    }

    // Disabling pruning keeps the explicit zero entry.
    SpGemmOptions options;
    options.prune_exact_zeros = false;
    auto unpruned = spgemm_csr(a, b, options);
    CHECK(unpruned.matrix.nnz() == 7);
    CHECK(unpruned.stats.exact_zeros_removed == 0);
}

void test_nan_propagation() {
    // NaN input flows through the product and survives zero pruning.
    {
        std::vector<Triplet<double>> ta = {{0, 0, std::nan("")}, {0, 1, 1.0}};
        std::vector<Triplet<double>> tb = {{0, 0, 1.0}, {1, 0, 1.0}};
        auto a = csr_from_triplets<double>(1, 2, ta);
        auto b = csr_from_triplets<double>(2, 1, tb);
        auto result = spgemm_csr(a, b);
        CHECK(result.matrix.nnz() == 1);
        CHECK(std::isnan(result.matrix.val[0]));
        CHECK(result.stats.nan_outputs == 1);
    }
    // 0 * infinity == NaN and must be retained.
    {
        std::vector<Triplet<double>> ta = {{0, 0, 0.0}};
        std::vector<Triplet<double>> tb = {{0, 0, std::numeric_limits<double>::infinity()}};
        auto a = csr_from_triplets<double>(1, 1, ta);
        auto b = csr_from_triplets<double>(1, 1, tb);
        auto result = spgemm_csr(a, b);
        CHECK(result.matrix.nnz() == 1);
        CHECK(std::isnan(result.matrix.val[0]));
    }
    // NaN dominates later exact cancellation contributions in the same sum.
    {
        std::vector<Triplet<double>> ta = {{0, 0, std::nan("")}, {0, 1, 1.0}};
        std::vector<Triplet<double>> tb = {{0, 0, 1.0}, {1, 0, -1.0}};
        auto a = csr_from_triplets<double>(1, 2, ta);
        auto b = csr_from_triplets<double>(2, 1, tb);
        auto result = spgemm_csr(a, b);
        CHECK(result.matrix.nnz() == 1);
        CHECK(std::isnan(result.matrix.val[0]));
    }
    // The reference oracle agrees on NaN topology/values.
    {
        std::vector<Triplet<double>> ta = {{0, 0, std::nan("")}, {0, 1, 2.0}};
        std::vector<Triplet<double>> tb = {{0, 0, 3.0}, {1, 0, 4.0}};
        auto a = csr_from_triplets<double>(1, 2, ta);
        auto b = csr_from_triplets<double>(2, 1, tb);
        auto got = spgemm_csr(a, b).matrix;
        auto ref = reference_spgemm_csr(a, b);
        auto report = compare_csr(got, ref);
        CHECK(report.ok);
        CHECK(report.nan_mismatches == 0);
    }
}

void test_inf_propagation() {
    std::vector<Triplet<double>> ta = {{0, 0, 1.0e308}};
    std::vector<Triplet<double>> tb = {{0, 0, 10.0}};
    auto a = csr_from_triplets<double>(1, 1, ta);
    auto b = csr_from_triplets<double>(1, 1, tb);
    auto result = spgemm_csr(a, b);
    CHECK(std::isinf(result.matrix.val[0]));
    CHECK(result.stats.inf_outputs == 1);
}

// Deterministic randomized comparison against the float64 map reference.
void test_random_accuracy() {
    SplitMix64 rng(12345);
    for (int seed = 0; seed < 8; ++seed) {
        const int rows = 1 + rng.uniform_int(120);
        const int cols_a = 1 + rng.uniform_int(160);
        const int cols_b = 1 + rng.uniform_int(160);
        std::vector<Triplet<double>> ta;
        std::vector<Triplet<double>> tb;
        for (int i = 0; i < rows; ++i) {
            const int degree = rng.uniform_int(25);
            for (int d = 0; d < degree; ++d) {
                ta.push_back({static_cast<index_t>(i),
                              static_cast<index_t>(rng.uniform_int(cols_a)),
                              2.0 * rng.uniform01() - 1.0});
            }
        }
        for (int k = 0; k < cols_a; ++k) {
            const int degree = rng.uniform_int(25);
            for (int d = 0; d < degree; ++d) {
                tb.push_back({static_cast<index_t>(k),
                              static_cast<index_t>(rng.uniform_int(cols_b)),
                              2.0 * rng.uniform01() - 1.0});
            }
        }
        // Force a couple of dense rows to stress accumulation depth.
        for (int d = 0; d < 800; ++d) {
            ta.push_back({0, static_cast<index_t>(d % cols_a),
                          0.5 + rng.uniform01()});
        }
        auto a = csr_from_triplets<double>(rows, cols_a, ta);
        auto b = csr_from_triplets<double>(cols_a, cols_b, tb);
        auto got = spgemm_csr(a, b).matrix;
        auto ref = reference_spgemm_csr(a, b);
        auto report = compare_csr(got, ref, kRequiredRelativeTolerance);
        CHECK(report.topology_mismatches == 0);
        CHECK(report.value_mismatches == 0);
        CHECK(report.max_relative_error <= kRequiredRelativeTolerance);
        if (!report.ok) {
            std::printf("   seed=%d maxrel=%.3e topo=%lld val=%lld\n", seed,
                         report.max_relative_error,
                         static_cast<long long>(report.topology_mismatches),
                         static_cast<long long>(report.value_mismatches));
        }
    }
}

// Deep single-output accumulation vs the same float64 sequential order.
void test_deep_accumulation_accuracy() {
    constexpr int kTerms = 20000;
    std::vector<Triplet<double>> ta;
    std::vector<Triplet<double>> tb;
    ta.reserve(kTerms);
    tb.reserve(kTerms);
    for (int k = 0; k < kTerms; ++k) {
        ta.push_back({0, static_cast<index_t>(k), 1.0});
        tb.push_back({static_cast<index_t>(k), 0, 1.0 / static_cast<double>(kTerms)});
    }
    auto a = csr_from_triplets<double>(1, kTerms, ta);
    auto b = csr_from_triplets<double>(kTerms, 1, tb);
    auto got = spgemm_csr(a, b).matrix;
    auto ref = reference_spgemm_csr(a, b);
    CHECK(got.nnz() == 1);
    CHECK(ref.nnz() == 1);
    CHECK(nearly(got.val[0], ref.val[0], 1e-12));
    const double rel = std::abs(got.val[0] - 1.0) / 1.0;  // exact math sum is 1
    CHECK(rel < 1e-12);
}

void test_transpose_and_conversions() {
    auto a = csr_from_triplets<double>(3, 3, cancellation_a_trips());

    // Counting-sort same-format transpose vs dense truth.
    auto at_csr = transpose_to_csr(a);
    CHECK(at_csr.rows == 3 && at_csr.cols == 3);
    CHECK(at_csr.nnz() == a.nnz());
    for (int i = 0; i < 3; ++i) {
        for (int p = a.row_ptr[i]; p < a.row_ptr[i + 1]; ++p) {
            const int j = a.col[p];
            bool found = false;
            for (int q = at_csr.row_ptr[j]; q < at_csr.row_ptr[j + 1]; ++q) {
                if (at_csr.col[q] == i) {
                    CHECK(at_csr.val[q] == a.val[p]);
                    found = true;
                }
            }
            CHECK(found);
        }
    }

    // Duality transpose CSR -> CSC(A^T) has identical backing semantics.
    auto at_csc = transpose(a);
    CHECK(at_csc.rows == 3 && at_csc.cols == 3);
    CHECK(at_csc.nnz() == a.nnz());
    // CSC(A^T) -> CSR via same-orientation counting conversion must equal the
    // direct counting transpose CSR(A^T).
    auto at_csr_from_csc = csc_to_csr(at_csc);
    auto report = compare_csr(at_csr_from_csc, at_csr);
    CHECK(report.ok);

    // Same-orientation CSR -> CSC conversion and round trip.
    auto csc = csr_to_csc(a);
    CHECK(csc.rows == 3 && csc.cols == 3 && csc.nnz() == a.nnz());
    for (int j = 0; j < 3; ++j) {
        for (int p = csc.col_ptr[j]; p < csc.col_ptr[j + 1]; ++p) {
            const int i = csc.row[p];
            bool found = false;
            for (int q = a.row_ptr[i]; q < a.row_ptr[i + 1]; ++q) {
                if (a.col[q] == j) {
                    CHECK(a.val[q] == csc.val[p]);
                    found = true;
                }
            }
            CHECK(found);
        }
    }
    auto back = csc_to_csr(csc);
    auto roundtrip = compare_csr(back, a);
    CHECK(roundtrip.ok);

    // CSC same-format transpose kernel consistency.
    auto at_csc2 = transpose_to_csc(csc);
    auto via_dual = transpose(csc);  // CSC(csc)^T == CSR(A^T) via duality copy
    auto r2 = compare_csr(csc_to_csr(at_csc2), via_dual);
    CHECK(r2.ok);
}

void test_csc_and_mixed_spgemm() {
    auto a_csr = csr_from_triplets<double>(3, 3, cancellation_a_trips());
    auto b_csr = csr_from_triplets<double>(3, 3, cancellation_b_trips());
    auto a_csc = csc_from_triplets<double>(3, 3, cancellation_a_trips());
    auto b_csc = csc_from_triplets<double>(3, 3, cancellation_b_trips());

    auto csr_result = spgemm_csr(a_csr, b_csr);
    auto csc_result = spgemm_csc(a_csc, b_csc);
    CHECK(csc_result.matrix.rows == 3 && csc_result.matrix.cols == 3);
    auto csc_as_csr = csc_to_csr(csc_result.matrix);
    auto report = compare_csr(csc_as_csr, csr_result.matrix);
    CHECK(report.ok);
    CHECK(csc_result.matrix.nnz() == csr_result.matrix.nnz());

    auto mixed1 = spgemm_csr_csc(a_csr, b_csc);
    auto r1 = compare_csr(mixed1.matrix, csr_result.matrix);
    CHECK(r1.ok);

    auto mixed2 = spgemm_csc_csr(a_csc, b_csr);
    auto r2 = compare_csr(mixed2.matrix, csr_result.matrix);
    CHECK(r2.ok);

    // CSC accuracy vs the independent map reference.
    auto ref = reference_spgemm_csr(a_csr, b_csr);
    auto r3 = compare_csr(csc_as_csr, ref);
    CHECK(r3.ok && r3.max_relative_error <= kRequiredRelativeTolerance);
}

void test_empty_rows_columns_and_empty_result() {
    // 4x4 matrix where rows 1 and 3 are completely empty and column 2 is never
    // used (an empty column). This is the power-law workload shape at small scale.
    std::vector<Triplet<double>> ta = {
        {0, 0, 1.0}, {0, 1, 2.0}, {2, 0, 3.0}, {2, 3, 4.0}};
    std::vector<Triplet<double>> tb = {
        {0, 1, 5.0}, {0, 3, 6.0}, {1, 1, 7.0}, {3, 3, 8.0}};
    auto a = csr_from_triplets<double>(4, 4, ta);
    auto b = csr_from_triplets<double>(4, 4, tb);
    CHECK(a.row_ptr[1] - a.row_ptr[0] == 2);  // row 0 has two entries
    CHECK(a.row_ptr[2] - a.row_ptr[1] == 0);  // row 1 empty
    CHECK(a.row_ptr[3] - a.row_ptr[2] == 2);  // row 2 has two entries
    CHECK(a.row_ptr[4] - a.row_ptr[3] == 0);  // row 3 empty

    auto result = spgemm_csr(a, b);
    const auto& c = result.matrix;
    // C rows: row0 = A row0 products; row1/3 empty; row2 from A row2.
    CHECK(c.row_ptr[2] == c.row_ptr[1]);  // output row 1 empty
    CHECK(c.row_ptr[4] == c.row_ptr[3]);  // output row 3 empty
    auto ref = reference_spgemm_csr(a, b);
    CHECK(compare_csr(c, ref).ok);

    // Every A entry points at an empty B row (B's single populated row is k=2,
    // never referenced) -> structurally empty product, a valid result with
    // nnz == 0 that must NOT throw.
    std::vector<Triplet<double>> a2 = {{0, 0, 1.0}, {0, 1, 2.0}};
    std::vector<Triplet<double>> b2 = {{2, 0, 1.0}};  // B is 3x1, only row 2 populated
    auto a2m = csr_from_triplets<double>(1, 3, a2);
    auto b2m = csr_from_triplets<double>(3, 1, b2);
    auto empty_result = spgemm_csr(a2m, b2m);
    CHECK(empty_result.matrix.nnz() == 0);
    CHECK(empty_result.matrix.rows == 1 && empty_result.matrix.cols == 1);
    CHECK(empty_result.stats.output_nnz == 0);
    CHECK(empty_result.stats.symbolic_candidates == 0);
}

void test_validation_interception() {
    auto good_a = make_simple_a();
    auto good_b = make_simple_b();

    // Dimension mismatch.
    auto b3 = csr_from_triplets<double>(3, 2,
                                         {{0, 0, 1.0}, {1, 0, 2.0}, {2, 0, 3.0}});
    CHECK(expect_throw<ShapeMismatchError>([&] { spgemm_csr(good_a, b3); }));
    CHECK(expect_throw<ShapeMismatchError>([&] { spgemm_csc(
        csc_from_triplets<double>(2, 2,
            {{0,0,1.0},{0,1,2.0},{1,0,3.0},{1,1,4.0}}),
        csc_from_triplets<double>(3, 2,
            {{0,0,1.0},{1,0,2.0},{2,0,3.0}})); }));

    // Empty operand (nnz == 0) with positive shape.
    CsrMatrixDouble empty_csr;
    empty_csr.rows = 2;
    empty_csr.cols = 2;
    empty_csr.row_ptr = {0, 0, 0};
    CHECK(expect_throw<EmptyMatrixError>([&] { spgemm_csr(empty_csr, good_b); }));
    CHECK(expect_throw<EmptyMatrixError>([&] { validate_csr(empty_csr); }));

    // Zero dimension.
    CsrMatrixDouble zero_dim;
    zero_dim.rows = 0;
    zero_dim.cols = 5;
    zero_dim.row_ptr = {0};
    CHECK(expect_throw<DimensionError>([&] { validate_csr(zero_dim); }));
    CscMatrixDouble zero_dim_csc;
    zero_dim_csc.rows = 5;
    zero_dim_csc.cols = 0;
    zero_dim_csc.col_ptr = {0};
    CHECK(expect_throw<DimensionError>([&] { validate_csc(zero_dim_csc); }));
    CHECK(expect_throw<DimensionError>(
        [] { csr_from_triplets<double>(0, 4, {}); }));

    // int32 overflow in dimensions and checked narrowing.
    CsrMatrixDouble huge;
    huge.rows = 3'000'000'000LL;
    huge.cols = 4;
    huge.row_ptr = {0};
    CHECK(expect_throw<IndexOverflowError>([&] { validate_csr(huge); }));
    CHECK(expect_throw<IndexOverflowError>([] { checked_index(kIndexMax + 1, "test"); }));
    CHECK(expect_throw<IndexOverflowError>([] { checked_index(-1, "test"); }));
    CHECK(checked_index(kIndexMax, "test") == kIndexMax);
    CHECK(expect_throw<IndexOverflowError>(
        [] { checked_add_counts(kIndexMax, 1, "test"); }));

    // Malformed row_ptr: non-monotonic / segment beyond arrays.
    CsrMatrixDouble bad_ptr;
    bad_ptr.rows = 2;
    bad_ptr.cols = 2;
    bad_ptr.row_ptr = {0, 5, 3};
    bad_ptr.col = {0, 1};
    bad_ptr.val = {1.0, 2.0};
    CHECK(expect_throw<InvalidStructureError>([&] { validate_csr(bad_ptr); }));

    // Column index out of range.
    CsrMatrixDouble bad_col;
    bad_col.rows = 1;
    bad_col.cols = 2;
    bad_col.row_ptr = {0, 1};
    bad_col.col = {5};
    bad_col.val = {1.0};
    CHECK(expect_throw<InvalidStructureError>([&] { validate_csr(bad_col); }));

    // row_ptr final offset != nnz.
    CsrMatrixDouble bad_final;
    bad_final.rows = 1;
    bad_final.cols = 2;
    bad_final.row_ptr = {0, 2};
    bad_final.col = {0};
    bad_final.val = {1.0};
    CHECK(expect_throw<InvalidStructureError>([&] { validate_csr(bad_final); }));

    // Triplet out of range in builder.
    CHECK(expect_throw<InvalidStructureError>([] {
        csr_from_triplets<double>(2, 2, {{2, 0, 1.0}});
    }));
}

void test_resource_audit_zero_realloc() {
    // Small deterministic case: exactly six one-shot buffer allocations
    // (result row_ptr/col/val + mark/accumulator/touched scratch).
    auto a = csr_from_triplets<double, CountingAllocator<double>>(
        4, 3, cancellation_a_trips());
    auto b = csr_from_triplets<double, CountingAllocator<double>>(
        3, 3, cancellation_b_trips());
    SpGemmOptions serial_options;
    serial_options.threads = 1;
    heap_counters().reset();
    auto result = spgemm_csr(a, b, serial_options);
    const auto snap = heap_counters().snapshot();
    std::printf("   audit small: alloc_calls=%llu dealloc_calls=%llu peak_live=%llu\n",
                static_cast<unsigned long long>(snap.allocate_calls),
                static_cast<unsigned long long>(snap.deallocate_calls),
                static_cast<unsigned long long>(snap.peak_live_bytes));
    // 3 output buffers + mark/accumulator/touched/radix-temp scratch = 7
    // one-shot allocations, zero growth reallocations.
    CHECK(snap.allocate_calls == 7);
    CHECK(snap.deallocate_calls == 4);
    CHECK(result.stats.output_buffer_reallocations == 0);
    CHECK(result.stats.engine_buffer_allocations == 7);
    CHECK(result.stats.thread_count == 1);
    CHECK(result.stats.aux_bytes_peak > 0);

    // Parallel path with 4 workers: 3 output + 1 kept + 4 scratch per worker.
    SpGemmOptions parallel_options;
    parallel_options.threads = 4;
    heap_counters().reset();
    auto parallel_result = spgemm_csr(a, b, parallel_options);
    const auto snap_parallel = heap_counters().snapshot();
    CHECK(snap_parallel.allocate_calls == 4 + 4 * 4);
    CHECK(parallel_result.stats.thread_count == 4);
    CHECK(parallel_result.stats.engine_buffer_allocations == 4 + 4 * 4);
    auto serial_ref = reference_spgemm_csr(a, b);
    auto parallel_report = compare_csr(parallel_result.matrix, serial_ref);
    CHECK(parallel_report.ok);
    CHECK(compare_csr(parallel_result.matrix, result.matrix).ok);

    // Medium power-law skew case: auxiliary workspace stays under 15% of the
    // output matrix byte footprint.
    PowerLawGenOptions oa;
    oa.rows = 200'000;
    oa.cols = 150'000;
    oa.target_nnz = 400'000;
    oa.seed = 101;
    oa.row_rank_beta = 1.2;
    oa.value_mode = ValueMode::UniformSigned;
    PowerLawGenOptions ob = oa;
    ob.rows = 150'000;
    ob.cols = 40'000;
    ob.target_nnz = 400'000;
    ob.seed = 202;
    auto pa = generate_power_law_csr<double, CountingAllocator<double>>(oa);
    auto pb = generate_power_law_csr<double, CountingAllocator<double>>(ob);
    const auto da = degree_statistics(pa);
    const auto db = degree_statistics(pb);
    std::printf("   skew A: nnz=%lld empty=%lld maxdeg=%lld | B: nnz=%lld empty=%lld maxdeg=%lld\n",
                static_cast<long long>(da.nnz), static_cast<long long>(da.empty_rows),
                static_cast<long long>(da.max_row_degree),
                static_cast<long long>(db.nnz), static_cast<long long>(db.empty_rows),
                static_cast<long long>(db.max_row_degree));
    CHECK(da.empty_rows > 20'000);
    CHECK(da.max_row_degree > 500);

    heap_counters().reset();
    auto big = spgemm_csr(pa, pb, serial_options);
    const auto snap2 = heap_counters().snapshot();
    std::printf("   audit skew: candidates=%lld out_nnz=%lld aux=%lld out_bytes=%lld ratio=%.4f "
                "alloc_calls=%llu peak_live=%llu\n",
                static_cast<long long>(big.stats.symbolic_candidates),
                static_cast<long long>(big.stats.output_nnz),
                static_cast<long long>(big.stats.aux_bytes_peak),
                static_cast<long long>(big.stats.output_bytes),
                big.stats.aux_ratio,
                static_cast<unsigned long long>(snap2.allocate_calls),
                static_cast<unsigned long long>(snap2.peak_live_bytes));
    CHECK(snap2.allocate_calls == 7);
    CHECK(big.stats.output_buffer_reallocations == 0);
    CHECK(big.stats.aux_ratio <= 0.15);

    // Correctness of the audited (counting-allocator) path vs reference.
    auto ref = reference_spgemm_csr(pa, pb);
    auto report = compare_csr(big.matrix, ref, kRequiredRelativeTolerance);
    CHECK(report.ok);
    CHECK(report.max_relative_error <= kRequiredRelativeTolerance);
}

void test_power_law_moderate_correctness() {
    PowerLawGenOptions oa;
    oa.rows = 20'000;
    oa.cols = 12'000;
    oa.target_nnz = 120'000;
    oa.seed = 777;
    oa.row_rank_beta = 1.25;
    oa.value_mode = ValueMode::SmallInteger;
    PowerLawGenOptions ob = oa;
    ob.rows = 12'000;
    ob.cols = 16'000;
    ob.target_nnz = 120'000;
    ob.seed = 888;
    auto a = generate_power_law_csr<double>(oa);
    auto b = generate_power_law_csr<double>(ob);
    const auto ds = degree_statistics(a);
    CHECK(ds.empty_rows > 2'000);
    CHECK(ds.max_row_degree > 100);
    auto got = spgemm_csr(a, b);
    auto ref = reference_spgemm_csr(a, b);
    auto report = compare_csr(got.matrix, ref);
    CHECK(report.ok);
    CHECK(report.max_relative_error <= kRequiredRelativeTolerance);
}

void test_identity_and_self_product() {
    const int n = 50;
    std::vector<Triplet<double>> id;
    for (int i = 0; i < n; ++i) id.push_back({static_cast<index_t>(i),
                                               static_cast<index_t>(i), 1.0});
    auto i_mat = csr_from_triplets<double>(n, n, id);
    auto result = spgemm_csr(i_mat, i_mat);
    CHECK(result.matrix.nnz() == n);
    for (int i = 0; i < n; ++i) {
        CHECK(result.matrix.col[result.matrix.row_ptr[i]] == i);
        CHECK(result.matrix.val[result.matrix.row_ptr[i]] == 1.0);
    }
}

// Default execution path is auto-parallel; exercise NaN + cancellation across
// several rows with an explicit worker count and compare against the oracle.
void test_parallel_nan_multirow() {
    std::vector<Triplet<double>> ta;
    std::vector<Triplet<double>> tb;
    // 4 rows; row 0 has a NaN contribution plus cancellation at (0,0);
    // other rows mix exact cancellation and ordinary values.
    ta.push_back({0, 0, std::nan("")});
    ta.push_back({0, 1, 1.0});
    ta.push_back({1, 0, 2.0});
    ta.push_back({1, 1, -2.0});
    ta.push_back({2, 0, 1.0});
    ta.push_back({2, 1, 1.0});
    ta.push_back({3, 2, 5.0});
    tb.push_back({0, 0, 1.0});
    tb.push_back({1, 0, -1.0});
    tb.push_back({0, 1, 3.0});
    tb.push_back({1, 1, 4.0});
    tb.push_back({2, 0, 7.0});
    tb.push_back({2, 2, 2.0});
    auto a = csr_from_triplets<double>(4, 3, ta);
    auto b = csr_from_triplets<double>(3, 3, tb);
    SpGemmOptions opt;
    opt.threads = 4;
    auto got = spgemm_csr(a, b, opt);
    CHECK(got.stats.thread_count == 4);
    auto ref = reference_spgemm_csr(a, b);
    auto report = compare_csr(got.matrix, ref);
    CHECK(report.ok);
    CHECK(report.nan_mismatches == 0);
    // Row 0 column 0 is NaN (NaN dominates the -1 cancellation term).
    bool found_nan = false;
    for (int p = got.matrix.row_ptr[0]; p < got.matrix.row_ptr[1]; ++p) {
        if (got.matrix.col[p] == 0 && std::isnan(got.matrix.val[p])) found_nan = true;
    }
    CHECK(found_nan);
    // Row 1 (2*B(0,1)=6 + (-2)*B(1,1)=-8 -> -2 at col1; col0: 2*1+(-2)*(-1)=4)
    // has no exact-zero collapse beyond the designed cancellation shape.
    CHECK(got.matrix.nnz() >= 4);
}

}  // namespace

int main() {
    std::printf("spgemm test suite (library version %s)\n", version_string().c_str());
    run_test("known dense product", test_known_dense_product);
    run_test("rectangular product", test_rectangular_product);
    run_test("exact zero pruning", test_exact_zero_pruning);
    run_test("NaN propagation", test_nan_propagation);
    run_test("inf propagation", test_inf_propagation);
    run_test("random accuracy vs float64 reference", test_random_accuracy);
    run_test("deep accumulation accuracy", test_deep_accumulation_accuracy);
    run_test("transpose and format conversions", test_transpose_and_conversions);
    run_test("CSC and mixed SpGEMM", test_csc_and_mixed_spgemm);
    run_test("empty rows/columns and empty result", test_empty_rows_columns_and_empty_result);
    run_test("validation and overflow interception", test_validation_interception);
    run_test("resource audit: zero realloc + 15% aux", test_resource_audit_zero_realloc);
    run_test("power-law moderate correctness", test_power_law_moderate_correctness);
    run_test("identity self product", test_identity_and_self_product);
    run_test("parallel NaN multi-row", test_parallel_nan_multirow);

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    if (g_failures == 0) {
        std::printf("ALL TESTS PASSED\n");
        return 0;
    }
    std::printf("TESTS FAILED\n");
    return 1;
}
