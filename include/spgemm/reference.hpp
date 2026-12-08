#pragma once

#include <cmath>
#include <cstdint>
#include <map>
#include <vector>

#include "spgemm/matrix.hpp"
#include "spgemm/stats.hpp"

namespace spgemm {

// ---------------------------------------------------------------------------
// Independent float64 reference accumulation.
//
// This is the authoritative oracle used by the test suite: a textbook
// triple-loop accumulation into per-row ordered maps. For canonical CSR inputs
// the per-output-element update order is k ascending, identical to the
// production kernel, so results agree to within a few ulps (and exactly for
// integer-valued data).
// ---------------------------------------------------------------------------

template <class T, class Alloc>
CsrMatrix<T> reference_spgemm_csr(const CsrMatrix<T, Alloc>& a,
                                  const CsrMatrix<T, Alloc>& b) {
    validate_csr(a);
    validate_csr(b);
    if (a.cols != b.rows) {
        throw ShapeMismatchError("reference_spgemm_csr: A.cols != B.rows");
    }

    std::vector<Triplet<T>> output;
    output.reserve(static_cast<size_t>(a.nnz() > b.nnz() ? a.nnz() : b.nnz()));

    for (dim_t i = 0; i < a.rows; ++i) {
        std::map<index_t, T> accumulator;
        const int64_t a_begin =
            static_cast<int64_t>(a.row_ptr[static_cast<size_t>(i)]);
        const int64_t a_end =
            static_cast<int64_t>(a.row_ptr[static_cast<size_t>(i + 1)]);
        for (int64_t pa = a_begin; pa < a_end; ++pa) {
            const index_t k = a.col[static_cast<size_t>(pa)];
            const T left = a.val[static_cast<size_t>(pa)];
            const int64_t b_begin =
                static_cast<int64_t>(b.row_ptr[static_cast<size_t>(k)]);
            const int64_t b_end =
                static_cast<int64_t>(b.row_ptr[static_cast<size_t>(k + 1)]);
            for (int64_t pb = b_begin; pb < b_end; ++pb) {
                const index_t j = b.col[static_cast<size_t>(pb)];
                accumulator[j] = accumulator[j] + left * b.val[static_cast<size_t>(pb)];
            }
        }
        for (const auto& entry : accumulator) {
            const T value = entry.second;
            if (value != T(0)) {
                output.push_back(Triplet<T>{static_cast<index_t>(i), entry.first, value});
            }
        }
    }
    return csr_from_triplets<T>(a.rows, b.cols, std::move(output), false);
}

// ---------------------------------------------------------------------------
// Naive triplet accumulation baseline: materialize every product as a COO
// triplet, sort by (row, column), then merge-sum runs. This is the reference
// "朴素三元组累加" the 18x speedup gate is measured against. It deliberately
// uses the straightforward implementation (growing product vector, full sort).
// ---------------------------------------------------------------------------

template <class T>
struct NaiveTripleResult {
    CsrMatrix<T> matrix;
    int64_t product_count = 0;
    double seconds = 0.0;
};

template <class T, class Alloc>
NaiveTripleResult<T> naive_triple_spgemm_csr(const CsrMatrix<T, Alloc>& a,
                                              const CsrMatrix<T, Alloc>& b,
                                              bool stable_merge_order = true) {
    validate_csr(a);
    validate_csr(b);
    if (a.cols != b.rows) {
        throw ShapeMismatchError("naive_triple_spgemm_csr: A.cols != B.rows");
    }

    const auto start = detail::now_tick();
    std::vector<Triplet<T>> products;

    for (dim_t i = 0; i < a.rows; ++i) {
        const int64_t a_begin =
            static_cast<int64_t>(a.row_ptr[static_cast<size_t>(i)]);
        const int64_t a_end =
            static_cast<int64_t>(a.row_ptr[static_cast<size_t>(i + 1)]);
        for (int64_t pa = a_begin; pa < a_end; ++pa) {
            const index_t k = a.col[static_cast<size_t>(pa)];
            const T left = a.val[static_cast<size_t>(pa)];
            const int64_t b_begin =
                static_cast<int64_t>(b.row_ptr[static_cast<size_t>(k)]);
            const int64_t b_end =
                static_cast<int64_t>(b.row_ptr[static_cast<size_t>(k + 1)]);
            for (int64_t pb = b_begin; pb < b_end; ++pb) {
                products.push_back(Triplet<T>{
                    static_cast<index_t>(i), b.col[static_cast<size_t>(pb)],
                    left * b.val[static_cast<size_t>(pb)]});
            }
        }
    }
    const int64_t product_count = static_cast<int64_t>(products.size());

    if (stable_merge_order) {
        std::stable_sort(products.begin(), products.end(),
                         [](const Triplet<T>& lhs, const Triplet<T>& rhs) {
                             if (lhs.row != rhs.row) return lhs.row < rhs.row;
                             return lhs.col < rhs.col;
                         });
    } else {
        std::sort(products.begin(), products.end(),
                  [](const Triplet<T>& lhs, const Triplet<T>& rhs) {
                      if (lhs.row != rhs.row) return lhs.row < rhs.row;
                      return lhs.col < rhs.col;
                  });
    }

    std::vector<Triplet<T>> merged;
    merged.reserve(products.size());
    for (size_t p = 0; p < products.size();) {
        size_t q = p + 1;
        T sum = products[p].value;
        while (q < products.size() && products[q].row == products[p].row &&
               products[q].col == products[p].col) {
            sum = sum + products[q].value;
            ++q;
        }
        if (sum != T(0)) {
            merged.push_back(Triplet<T>{products[p].row, products[p].col, sum});
        }
        p = q;
    }

    CsrMatrix<T> result =
        csr_from_triplets<T>(a.rows, b.cols, std::move(merged), false);
    const auto finish = detail::now_tick();
    return NaiveTripleResult<T>{std::move(result), product_count,
                                detail::elapsed_ms(start, finish)};
}

// ---------------------------------------------------------------------------
// Textbook naive triplet accumulation: nested triple loops over the CSR
// traversal with a per-output-row ordered map accumulator. This is the most
// literal "朴素三元组累加" baseline (one map lookup/update per product,
// heap nodes for every distinct output position, no symbolic phase and no
// compressed-index preallocation). It is intentionally simple and is the
// baseline the 18x speed gate is defined against.
// ---------------------------------------------------------------------------

template <class T>
struct NaiveMapResult {
    CsrMatrix<T> matrix;
    int64_t product_count = 0;
    double seconds = 0.0;
};

template <class T, class Alloc>
NaiveMapResult<T> naive_map_spgemm_csr(const CsrMatrix<T, Alloc>& a,
                                       const CsrMatrix<T, Alloc>& b) {
    validate_csr(a);
    validate_csr(b);
    if (a.cols != b.rows) {
        throw ShapeMismatchError("naive_map_spgemm_csr: A.cols != B.rows");
    }
    const auto start = detail::now_tick();
    int64_t product_count = 0;
    std::vector<Triplet<T>> output;

    for (dim_t i = 0; i < a.rows; ++i) {
        std::map<index_t, T> accumulator;
        const int64_t a_begin =
            static_cast<int64_t>(a.row_ptr[static_cast<size_t>(i)]);
        const int64_t a_end =
            static_cast<int64_t>(a.row_ptr[static_cast<size_t>(i + 1)]);
        for (int64_t pa = a_begin; pa < a_end; ++pa) {
            const index_t k = a.col[static_cast<size_t>(pa)];
            const T left = a.val[static_cast<size_t>(pa)];
            const int64_t b_begin =
                static_cast<int64_t>(b.row_ptr[static_cast<size_t>(k)]);
            const int64_t b_end =
                static_cast<int64_t>(b.row_ptr[static_cast<size_t>(k + 1)]);
            for (int64_t pb = b_begin; pb < b_end; ++pb) {
                const index_t j = b.col[static_cast<size_t>(pb)];
                accumulator[j] = accumulator[j] + left * b.val[static_cast<size_t>(pb)];
                ++product_count;
            }
        }
        for (const auto& entry : accumulator) {
            if (entry.second != T(0)) {
                output.push_back(Triplet<T>{static_cast<index_t>(i), entry.first,
                                            entry.second});
            }
        }
    }

    CsrMatrix<T> result =
        csr_from_triplets<T>(a.rows, b.cols, std::move(output), false);
    const auto finish = detail::now_tick();
    return NaiveMapResult<T>{std::move(result), product_count,
                             detail::elapsed_ms(start, finish)};
}

// ---------------------------------------------------------------------------
// Comparison
// ---------------------------------------------------------------------------

struct CompareReport {
    int64_t positions = 0;
    int64_t topology_mismatches = 0;
    int64_t nan_mismatches = 0;
    int64_t value_mismatches = 0;
    double max_absolute_error = 0.0;
    double max_relative_error = 0.0;
    bool ok = true;
};

// Compare two canonical CSR matrices with sorted, unique, pruned columns.
// `relative_tolerance` uses the strict definition |got-ref|/|ref| for non-zero
// references; `absolute_floor` guards entries whose reference is tiny.
template <class T, class AllocGot, class AllocRef>
CompareReport compare_csr(const CsrMatrix<T, AllocGot>& got,
                          const CsrMatrix<T, AllocRef>& ref,
                          double relative_tolerance = kRequiredRelativeTolerance,
                          double absolute_floor = 1.0e-12) {
    CompareReport report;
    if (got.rows != ref.rows || got.cols != ref.cols) {
        report.ok = false;
        report.topology_mismatches += 1;
        return report;
    }

    for (dim_t i = 0; i < got.rows; ++i) {
        int64_t gp = static_cast<int64_t>(got.row_ptr[static_cast<size_t>(i)]);
        const int64_t ge =
            static_cast<int64_t>(got.row_ptr[static_cast<size_t>(i + 1)]);
        int64_t rp = static_cast<int64_t>(ref.row_ptr[static_cast<size_t>(i)]);
        const int64_t re =
            static_cast<int64_t>(ref.row_ptr[static_cast<size_t>(i + 1)]);

        while (gp < ge || rp < re) {
            const bool got_has = gp < ge;
            const bool ref_has = rp < re;
            const index_t gc = got_has ? got.col[static_cast<size_t>(gp)] : 0;
            const index_t rc = ref_has ? ref.col[static_cast<size_t>(rp)] : 0;

            if (got_has && (!ref_has || gc < rc)) {
                ++report.topology_mismatches;
                report.ok = false;
                ++gp;
                continue;
            }
            if (ref_has && (!got_has || rc < gc)) {
                ++report.topology_mismatches;
                report.ok = false;
                ++rp;
                continue;
            }

            const T gv = got.val[static_cast<size_t>(gp)];
            const T rv = ref.val[static_cast<size_t>(rp)];
            ++report.positions;
            const bool g_nan = std::isnan(static_cast<double>(gv));
            const bool r_nan = std::isnan(static_cast<double>(rv));
            if (g_nan || r_nan) {
                if (!(g_nan && r_nan)) {
                    ++report.nan_mismatches;
                    report.ok = false;
                }
            } else {
                const double gd = static_cast<double>(gv);
                const double rd = static_cast<double>(rv);
                const double abs_err = std::abs(gd - rd);
                report.max_absolute_error =
                    std::max(report.max_absolute_error, abs_err);
                if (rd != 0.0) {
                    report.max_relative_error =
                        std::max(report.max_relative_error, abs_err / std::abs(rd));
                }
                const double allowed =
                    relative_tolerance * std::max(std::abs(rd), absolute_floor);
                if (abs_err > allowed) {
                    ++report.value_mismatches;
                    report.ok = false;
                }
            }
            ++gp;
            ++rp;
        }
    }
    if (report.topology_mismatches != 0 || report.nan_mismatches != 0 ||
        report.value_mismatches != 0) {
        report.ok = false;
    }
    return report;
}

}  // namespace spgemm
