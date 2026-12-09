#include "mass_operator.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace ccs {
namespace detail {
using u32 = std::uint32_t;
namespace {

bool is_finite(double v) { return std::isfinite(v); }

void set_error(std::string* error, const char* text) {
  if (error && error->empty()) *error = text;
}

}  // namespace

bool dense_cholesky_inverse(u32 n, const double* a, double* inv,
                            double* l_work) {
  if (n == 0) return true;
  for (u32 i = 0; i < n; ++i) {
    for (u32 j = 0; j <= i; ++j) {
      double s = a[static_cast<std::size_t>(i) * n + j];
      if (!is_finite(s)) return false;
      for (u32 k = 0; k < j; ++k) {
        s -= l_work[static_cast<std::size_t>(i) * n + k] *
             l_work[static_cast<std::size_t>(j) * n + k];
      }
      if (i == j) {
        if (!(s > 0.0)) return false;
        s = std::sqrt(s);
        if (!(s > 1.0e-300)) return false;
        l_work[static_cast<std::size_t>(i) * n + i] = s;
      } else {
        const double ljj = l_work[static_cast<std::size_t>(j) * n + j];
        if (!(ljj > 0.0)) return false;
        l_work[static_cast<std::size_t>(i) * n + j] = s / ljj;
      }
    }
  }

  std::vector<double> y(n), col(n);
  for (u32 c = 0; c < n; ++c) {
    for (u32 i = 0; i < n; ++i) {
      double s = (i == c) ? 1.0 : 0.0;
      for (u32 k = 0; k < i; ++k) {
        s -= l_work[static_cast<std::size_t>(i) * n + k] * y[k];
      }
      y[i] = s / l_work[static_cast<std::size_t>(i) * n + i];
    }
    for (u32 ii = n; ii-- > 0;) {
      double s = y[ii];
      for (u32 k = ii + 1; k < n; ++k) {
        s -= l_work[static_cast<std::size_t>(k) * n + ii] * col[k];
      }
      col[ii] = s / l_work[static_cast<std::size_t>(ii) * n + ii];
    }
    for (u32 i = 0; i < n; ++i)
      inv[static_cast<std::size_t>(i) * n + c] = col[i];
  }
  return true;
}

bool MassOperator::setup(const Problem& problem, std::string* error) {
  kind_ = problem.mass_kind;
  n_ = problem.n_dof;
  block_offsets_.clear();
  blocks_.clear();
  inv_blocks_.clear();
  row_ptr_.clear();
  col_ind_.clear();
  values_.clear();
  diag_inv_.clear();

  if (n_ == 0) {
    set_error(error, "n_dof must be positive");
    return false;
  }
  if (kind_ == 0) {
    const BlockDiagonalMass& m = problem.block_mass;
    if (m.n_dof != n_ || m.block_offsets.empty() ||
        m.block_offsets.front() != 0 || m.block_offsets.back() != n_) {
      set_error(error, "invalid block-diagonal mass offsets");
      return false;
    }
    for (std::size_t i = 0; i + 1 < m.block_offsets.size(); ++i) {
      if (m.block_offsets[i] > m.block_offsets[i + 1]) {
        set_error(error, "block-diagonal mass offsets are not monotone");
        return false;
      }
    }
    block_offsets_ = m.block_offsets;
    std::size_t expected = 0;
    for (std::size_t b = 0; b + 1 < block_offsets_.size(); ++b) {
      const u32 bs = block_offsets_[b + 1] - block_offsets_[b];
      expected += static_cast<std::size_t>(bs) * bs;
    }
    if (m.values.size() != expected) {
      set_error(error, "block-diagonal mass value count mismatch");
      return false;
    }
    blocks_ = m.values;
    inv_blocks_.resize(expected, 0.0);
    diag_inv_.resize(n_);
    std::size_t value_offset = 0;
    for (std::size_t b = 0; b + 1 < block_offsets_.size(); ++b) {
      const u32 off = block_offsets_[b];
      const u32 bs = block_offsets_[b + 1] - off;
      if (bs == 0) {
        set_error(error, "zero-sized mass block");
        return false;
      }
      const double* ab = blocks_.data() + value_offset;
      double* ib = inv_blocks_.data() + value_offset;
      std::vector<double> lwork(static_cast<std::size_t>(bs) * bs, 0.0);
      // Copy the upper triangle into the factor workspace as needed. The
      // caller supplies a full symmetric block, so the lower triangle is used
      // by the factorization and no transposition is required.
      if (!dense_cholesky_inverse(bs, ab, ib, lwork.data())) {
        set_error(error, "mass block is not symmetric positive-definite");
        return false;
      }
      for (u32 i = 0; i < bs; ++i) {
        double d = ab[static_cast<std::size_t>(i) * bs + i];
        if (!(d > 0.0) || !is_finite(d)) {
          set_error(error, "mass block has invalid diagonal");
          return false;
        }
        diag_inv_[off + i] = 1.0 / d;
      }
      value_offset += static_cast<std::size_t>(bs) * bs;
    }
    return true;
  }

  if (kind_ != 1) {
    set_error(error, "unknown mass kind");
    return false;
  }
  const SparseMass& m = problem.sparse_mass;
  if (m.n_dof != n_ || m.row_ptr.size() != static_cast<std::size_t>(n_) + 1) {
    set_error(error, "invalid sparse mass dimensions");
    return false;
  }
  if (m.row_ptr[0] != 0) {
    set_error(error, "invalid sparse mass row_ptr start");
    return false;
  }
  for (u32 i = 0; i < n_; ++i) {
    if (m.row_ptr[i] > m.row_ptr[i + 1] ||
        m.row_ptr[i + 1] > m.col_ind.size() ||
        m.row_ptr[i + 1] > m.values.size()) {
      set_error(error, "invalid sparse mass row_ptr");
      return false;
    }
  }

  // Copy, sort and merge duplicate entries.
  row_ptr_.resize(static_cast<std::size_t>(n_) + 1);
  std::vector<std::pair<u32, double>> row;
  col_ind_.clear();
  values_.clear();
  row_ptr_[0] = 0;
  for (u32 i = 0; i < n_; ++i) {
    row.clear();
    for (u32 p = m.row_ptr[i]; p < m.row_ptr[i + 1]; ++p) {
      u32 j = m.col_ind[p];
      double v = m.values[p];
      if (j >= n_ || !is_finite(v)) {
        set_error(error, "invalid sparse mass entry");
        return false;
      }
      row.emplace_back(j, v);
    }
    std::sort(row.begin(), row.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    for (std::size_t q = 0; q < row.size();) {
      std::size_t q2 = q + 1;
      double v = row[q].second;
      while (q2 < row.size() && row[q2].first == row[q].first) {
        v += row[q2].second;
        ++q2;
      }
      col_ind_.push_back(row[q].first);
      values_.push_back(v);
      q = q2;
    }
    row_ptr_[i + 1] = static_cast<u32>(col_ind_.size());
  }

  if (col_ind_.size() != values_.size()) return false;
  for (u32 i = 0; i < n_; ++i) {
    auto b = col_ind_.begin() + row_ptr_[i];
    auto e = col_ind_.begin() + row_ptr_[i + 1];
    auto it = std::lower_bound(b, e, i);
    if (it == e || *it != i) {
      set_error(error, "sparse mass has a missing diagonal entry");
      return false;
    }
    double d = values_[static_cast<std::size_t>(it - col_ind_.begin())];
    if (!(d > 0.0)) {
      set_error(error, "sparse mass diagonal must be positive");
      return false;
    }
    diag_inv_.push_back(1.0 / d);
  }

  // Symmetry check.
  for (u32 i = 0; i < n_; ++i) {
    for (u32 p = row_ptr_[i]; p < row_ptr_[i + 1]; ++p) {
      u32 j = col_ind_[p];
      if (j == i) continue;
      auto b = col_ind_.begin() + row_ptr_[j];
      auto e = col_ind_.begin() + row_ptr_[j + 1];
      auto it = std::lower_bound(b, e, i);
      if (it == e || *it != i) {
        set_error(error, "sparse mass is not structurally symmetric");
        return false;
      }
      double vji = values_[static_cast<std::size_t>(it - col_ind_.begin())];
      double vij = values_[p];
      double scale = std::max({1.0, std::abs(vij), std::abs(vji)});
      if (std::abs(vij - vji) > 1.0e-12 * scale) {
        set_error(error, "sparse mass is not numerically symmetric");
        return false;
      }
    }
  }

  if (!chol_.analyze(n_, row_ptr_.data(), col_ind_.data(), values_.data())) {
    set_error(error, "sparse mass symbolic factorization failed");
    return false;
  }
  if (!chol_.numeric_factor(row_ptr_.data(), col_ind_.data(), values_.data(),
                            0.0)) {
    set_error(error, "sparse mass is not positive-definite");
    return false;
  }
  return true;
}

void MassOperator::apply_inverse(const double* rhs, double* out) const {
  if (kind_ == 0) {
    std::size_t value_offset = 0;
    for (std::size_t b = 0; b + 1 < block_offsets_.size(); ++b) {
      const u32 off = block_offsets_[b];
      const u32 bs = block_offsets_[b + 1] - off;
      const double* ib = inv_blocks_.data() + value_offset;
      for (u32 i = 0; i < bs; ++i) {
        double s = 0.0;
        const double* ri = ib + static_cast<std::size_t>(i) * bs;
        const double* r = rhs + off;
        for (u32 j = 0; j < bs; ++j) s += ri[j] * r[j];
        out[off + i] = s;
      }
      value_offset += static_cast<std::size_t>(bs) * bs;
    }
  } else {
    chol_.solve(rhs, out);
  }
}

void MassOperator::apply(const double* x, double* out) const {
  if (kind_ == 0) {
    std::size_t value_offset = 0;
    for (std::size_t b = 0; b + 1 < block_offsets_.size(); ++b) {
      const u32 off = block_offsets_[b];
      const u32 bs = block_offsets_[b + 1] - off;
      const double* ab = blocks_.data() + value_offset;
      for (u32 i = 0; i < bs; ++i) {
        double s = 0.0;
        const double* ri = ab + static_cast<std::size_t>(i) * bs;
        const double* r = x + off;
        for (u32 j = 0; j < bs; ++j) s += ri[j] * r[j];
        out[off + i] = s;
      }
      value_offset += static_cast<std::size_t>(bs) * bs;
    }
  } else {
    for (u32 i = 0; i < n_; ++i) {
      double s = 0.0;
      for (u32 p = row_ptr_[i]; p < row_ptr_[i + 1]; ++p)
        s += values_[p] * x[col_ind_[p]];
      out[i] = s;
    }
  }
}

}  // namespace detail
}  // namespace ccs
