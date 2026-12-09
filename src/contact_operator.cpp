#include "contact_operator.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace ccs {
namespace detail {
namespace {

using u32 = std::uint32_t;

std::uint64_t mix(std::uint64_t h, std::uint64_t v) {
  h ^= v;
  h *= 1099511628211ull;
  h ^= h >> 33;
  return h;
}

std::uint64_t hash_double(std::uint64_t h, double v) {
  std::uint64_t bits = 0;
  std::memcpy(&bits, &v, sizeof(bits));
  return mix(h, bits);
}

std::uint64_t key_of(u32 c, u32 d) {
  if (c > d) std::swap(c, d);
  return (static_cast<std::uint64_t>(c) << 32) | d;
}

}  // namespace

std::uint64_t problem_topology_hash(const Problem& p) {
  std::uint64_t h = 1469598103934665603ull;
  h = mix(h, p.n_dof);
  h = mix(h, static_cast<std::uint64_t>(p.mass_kind));
  h = mix(h, p.contact_rows.row_ptr.size());
  h = mix(h, p.contact_rows.col_ind.size());
  for (u32 v : p.contact_rows.row_ptr) h = mix(h, v);
  for (u32 v : p.contact_rows.col_ind) h = mix(h, v);
  if (p.mass_kind == 0) {
    h = mix(h, p.block_mass.block_offsets.size());
    for (u32 v : p.block_mass.block_offsets) h = mix(h, v);
    h = mix(h, p.block_mass.values.size());
    for (double v : p.block_mass.values) h = hash_double(h, v);
  } else {
    h = mix(h, p.sparse_mass.row_ptr.size());
    h = mix(h, p.sparse_mass.col_ind.size());
    for (u32 v : p.sparse_mass.row_ptr) h = mix(h, v);
    for (u32 v : p.sparse_mass.col_ind) h = mix(h, v);
    for (double v : p.sparse_mass.values) h = hash_double(h, v);
  }
  return h;
}

bool ContactOperator::setup(const Problem& problem, const MassOperator& mass,
                            std::string* error) {
  contacts_ = 0;
  n_dof_ = problem.n_dof;
  explicit_matrix_ = mass.uses_block_diagonal();
  pair_row_ptr_.clear();
  pair_cols_.clear();
  pair_index_.clear();
  pair_values_.clear();
  diag_values_.clear();
  pair_map_.clear();
  entity_contacts_.clear();
  dof_body_.clear();
  max_entity_contacts_ = 0;
  max_block_size_ = 0;

  const auto& rows = problem.contact_rows;
  if (rows.row_ptr.empty() || (rows.row_ptr.size() - 1) % 3u != 0) {
    if (error) *error = "contact row count must be a multiple of three";
    return false;
  }
  contacts_ = static_cast<u32>((rows.row_ptr.size() - 1) / 3u);
  n_rows_ = contacts_ * 3u;
  contact_row_ptr_ = rows.row_ptr;
  contact_col_ind_ = rows.col_ind;
  contact_values_ = rows.values;
  if (rows.row_ptr[0] != 0 || rows.row_ptr.back() != rows.col_ind.size() ||
      rows.col_ind.size() != rows.values.size()) {
    if (error) *error = "invalid contact CSR";
    return false;
  }

  if (explicit_matrix_) {
    const auto& offs = mass.block_offsets();
    dof_body_.resize(n_dof_);
    entity_contacts_.resize(offs.size() > 1 ? offs.size() - 1 : 0);
    for (std::size_t b = 0; b + 1 < offs.size(); ++b) {
      const u32 bs = offs[b + 1] - offs[b];
      max_block_size_ = std::max(max_block_size_, bs);
      for (u32 d = offs[b]; d < offs[b + 1]; ++d) dof_body_[d] = b;
    }
    for (u32 c = 0; c < contacts_; ++c) {
      for (u32 r = 0; r < 3u; ++r) {
        u32 row = 3u * c + r;
        for (u32 p = rows.row_ptr[row]; p < rows.row_ptr[row + 1]; ++p) {
          u32 d = rows.col_ind[p];
          if (d >= n_dof_) {
            if (error) *error = "contact Jacobian column out of range";
            return false;
          }
          entity_contacts_[dof_body_[d]].push_back(c);
        }
      }
    }
  } else {
    entity_contacts_.resize(n_dof_);
    for (u32 c = 0; c < contacts_; ++c) {
      for (u32 r = 0; r < 3u; ++r) {
        u32 row = 3u * c + r;
        for (u32 p = rows.row_ptr[row]; p < rows.row_ptr[row + 1]; ++p) {
          u32 d = rows.col_ind[p];
          if (d >= n_dof_) {
            if (error) *error = "contact Jacobian column out of range";
            return false;
          }
          entity_contacts_[d].push_back(c);
        }
      }
    }
  }
  for (auto& list : entity_contacts_) {
    std::sort(list.begin(), list.end());
    list.erase(std::unique(list.begin(), list.end()), list.end());
    max_entity_contacts_ = std::max(max_entity_contacts_,
                                    static_cast<u32>(list.size()));
  }

  std::vector<std::pair<u32, u32>> pairs;
  pairs.reserve(contacts_ + contacts_ * 2ull);
  for (u32 c = 0; c < contacts_; ++c) pairs.emplace_back(c, c);
  for (const auto& list : entity_contacts_) {
    for (std::size_t a = 0; a < list.size(); ++a) {
      for (std::size_t b = a + 1; b < list.size(); ++b) {
        u32 c = list[a], d = list[b];
        pairs.emplace_back(std::min(c, d), std::max(c, d));
      }
    }
  }
  std::sort(pairs.begin(), pairs.end());
  pairs.erase(std::unique(pairs.begin(), pairs.end()), pairs.end());

  u32 offdiag_pairs = 0;
  for (const auto& pr : pairs)
    if (pr.first != pr.second) ++offdiag_pairs;
  pair_map_.reserve(offdiag_pairs * 2ull + 1ull);
  std::vector<std::pair<u32, u32>> offdiag;
  offdiag.reserve(offdiag_pairs);
  for (const auto& pr : pairs) {
    if (pr.first == pr.second) continue;
    pair_map_[key_of(pr.first, pr.second)] =
        static_cast<u32>(offdiag.size());
    offdiag.push_back(pr);
  }
  pair_cols_ = std::vector<u32>(offdiag.size());
  pair_index_.resize(offdiag.size());
  for (std::size_t k = 0; k < offdiag.size(); ++k) {
    pair_cols_[k] = offdiag[k].second;
    pair_index_[k] = static_cast<u32>(k);
  }
  pair_row_ptr_.assign(static_cast<std::size_t>(contacts_) + 1ull, 0);
  for (const auto& pr : offdiag) ++pair_row_ptr_[pr.first + 1ull];
  for (u32 c = 0; c < contacts_; ++c) pair_row_ptr_[c + 1] += pair_row_ptr_[c];
  pair_values_.assign(static_cast<std::size_t>(offdiag.size()) * 9ull, 0.0);
  diag_values_.assign(static_cast<std::size_t>(contacts_) * 9ull, 0.0);

  const std::size_t scratch_contacts =
      static_cast<std::size_t>(max_entity_contacts_);
  const std::size_t scratch_block =
      explicit_matrix_ ? std::max<std::size_t>(1, max_block_size_) : 1;
  jac_scratch_.assign(scratch_contacts * 3ull * scratch_block, 0.0);
  g_scratch_.assign(scratch_contacts * 3ull * scratch_block, 0.0);
  j3_scratch_.assign(scratch_contacts * 3ull, 0.0);
  scatter_.assign(n_dof_, 0.0);
  mass_solve_.assign(n_dof_, 0.0);
  topology_hash_ = problem_topology_hash(problem);
  return true;
}

bool ContactOperator::topology_matches(const Problem& problem) const {
  return topology_hash_ == problem_topology_hash(problem);
}

void ContactOperator::refresh_values(const Problem& problem,
                                     const MassOperator& mass) {
  if (contact_values_.size() == problem.contact_rows.values.size())
    std::copy(problem.contact_rows.values.begin(),
              problem.contact_rows.values.end(), contact_values_.begin());
  std::fill(diag_values_.begin(), diag_values_.end(), 0.0);
  std::fill(pair_values_.begin(), pair_values_.end(), 0.0);
  const auto& rows = problem.contact_rows;

  if (explicit_matrix_) {
    const auto& offs = mass.block_offsets();
    const auto& inv = mass.inverse_blocks();
    std::size_t block_value_offset = 0;
    for (std::size_t b = 0; b + 1 < offs.size(); ++b) {
      const u32 off = offs[b];
      const u32 bs = offs[b + 1] - off;
      const double* minv = inv.data() + block_value_offset;
      const auto& list = entity_contacts_[b];
      const std::size_t deg = list.size();
      if (deg == 0) {
        block_value_offset += static_cast<std::size_t>(bs) * bs;
        continue;
      }

      for (std::size_t k = 0; k < deg; ++k) {
        const u32 c = list[k];
        double* jac = jac_scratch_.data() + k * 3ull * bs;
        double* g = g_scratch_.data() + k * 3ull * bs;
        std::fill(jac, jac + 3ull * bs, 0.0);
        std::fill(g, g + 3ull * bs, 0.0);
        for (u32 r = 0; r < 3u; ++r) {
          u32 row = 3u * c + r;
          for (u32 p = rows.row_ptr[row]; p < rows.row_ptr[row + 1]; ++p) {
            u32 d = rows.col_ind[p];
            if (d >= off && d < off + bs) {
              jac[static_cast<std::size_t>(r) * bs + (d - off)] +=
                  rows.values[p];
            }
          }
        }
        for (u32 r = 0; r < 3u; ++r) {
          for (u32 q = 0; q < bs; ++q) {
            double s = 0.0;
            for (u32 c2 = 0; c2 < bs; ++c2)
              s += jac[static_cast<std::size_t>(r) * bs + c2] *
                   minv[static_cast<std::size_t>(c2) * bs + q];
            g[static_cast<std::size_t>(r) * bs + q] = s;
          }
        }
      }

      for (std::size_t a = 0; a < deg; ++a) {
        for (std::size_t b2 = a; b2 < deg; ++b2) {
          u32 c = list[a];
          u32 d = list[b2];
          if (c > d) std::swap(c, d);
          double* dst = nullptr;
          if (c == d) {
            dst = diag_values_.data() + static_cast<std::size_t>(c) * 9ull;
          } else {
            auto it = pair_map_.find(key_of(c, d));
            if (it == pair_map_.end()) continue;
            dst = pair_values_.data() + static_cast<std::size_t>(it->second) * 9ull;
          }
          const double* ga = g_scratch_.data() + a * 3ull * bs;
          const double* jb = jac_scratch_.data() + b2 * 3ull * bs;
          for (u32 r = 0; r < 3u; ++r) {
            for (u32 s = 0; s < 3u; ++s) {
              double sum = 0.0;
              for (u32 q = 0; q < bs; ++q)
                sum += ga[static_cast<std::size_t>(r) * bs + q] *
                       jb[static_cast<std::size_t>(s) * bs + q];
              dst[static_cast<std::size_t>(r) * 3u + s] += sum;
            }
          }
        }
      }
      block_value_offset += static_cast<std::size_t>(bs) * bs;
    }
    return;
  }

  // Sparse mass: build a sparse scalar-diagonal approximation of J M^{-1} J^T
  // for preconditioning. The exact operator is applied matrix-free.
  const double* dinv = mass.diagonal_inverse();
  for (u32 d = 0; d < n_dof_; ++d) {
    const auto& list = entity_contacts_[d];
    if (list.empty()) continue;
    std::fill(j3_scratch_.begin(),
              j3_scratch_.begin() + static_cast<std::size_t>(list.size()) * 3ull,
              0.0);
    for (std::size_t k = 0; k < list.size(); ++k) {
      u32 c = list[k];
      for (u32 r = 0; r < 3u; ++r) {
        u32 row = 3u * c + r;
        for (u32 p = rows.row_ptr[row]; p < rows.row_ptr[row + 1]; ++p) {
          if (rows.col_ind[p] == d) j3_scratch_[3ull * k + r] += rows.values[p];
        }
      }
    }
    for (std::size_t a = 0; a < list.size(); ++a) {
      for (std::size_t b2 = a; b2 < list.size(); ++b2) {
        u32 c = list[a], e = list[b2];
        double* dst = nullptr;
        if (c == e) {
          dst = diag_values_.data() + static_cast<std::size_t>(c) * 9ull;
        } else {
          auto it = pair_map_.find(key_of(c, e));
          if (it == pair_map_.end()) continue;
          dst = pair_values_.data() + static_cast<std::size_t>(it->second) * 9ull;
        }
        const double* ja = j3_scratch_.data() + 3ull * a;
        const double* jb = j3_scratch_.data() + 3ull * b2;
        for (u32 r = 0; r < 3u; ++r)
          for (u32 s = 0; s < 3u; ++s)
            dst[3ull * r + s] += ja[r] * dinv[d] * jb[s];
      }
    }
  }
}

void ContactOperator::apply(const double* x, double* y) const {
  if (explicit_matrix_) {
    std::fill(y, y + static_cast<std::size_t>(contacts_) * 3ull, 0.0);
    for (u32 c = 0; c < contacts_; ++c) {
      const double* d = diag_values_.data() + static_cast<std::size_t>(c) * 9ull;
      const double* xc = x + static_cast<std::size_t>(c) * 3ull;
      double* yc = y + static_cast<std::size_t>(c) * 3ull;
      for (u32 r = 0; r < 3u; ++r) {
        double s = 0.0;
        for (u32 q = 0; q < 3u; ++q) s += d[3ull * r + q] * xc[q];
        yc[r] += s;
      }
    }
    for (u32 c = 0; c < contacts_; ++c) {
      const double* xc = x + static_cast<std::size_t>(c) * 3ull;
      double* yc = y + static_cast<std::size_t>(c) * 3ull;
      for (u32 k = pair_row_ptr_[c]; k < pair_row_ptr_[c + 1]; ++k) {
        u32 d = pair_cols_[k];
        const double* b = pair_values_.data() + static_cast<std::size_t>(k) * 9ull;
        const double* xd = x + static_cast<std::size_t>(d) * 3ull;
        double* yd = y + static_cast<std::size_t>(d) * 3ull;
        for (u32 r = 0; r < 3u; ++r) {
          double s0 = 0.0, s1 = 0.0;
          for (u32 q = 0; q < 3u; ++q) {
            s0 += b[3ull * r + q] * xd[q];
            s1 += b[3ull * q + r] * xc[q];
          }
          yc[r] += s0;
          yd[r] += s1;
        }
      }
    }
  } else {
    std::fill(scatter_.begin(), scatter_.end(), 0.0);
    for (u32 row = 0; row < n_rows_; ++row) {
      const double xr = x[row];
      for (u32 p = contact_row_ptr_[row]; p < contact_row_ptr_[row + 1]; ++p)
        scatter_[contact_col_ind_[p]] += contact_values_[p] * xr;
    }
    mass.apply_inverse(scatter_.data(), mass_solve_.data());
    for (u32 row = 0; row < n_rows_; ++row) {
      double s = 0.0;
      for (u32 p = contact_row_ptr_[row]; p < contact_row_ptr_[row + 1]; ++p)
        s += contact_values_[p] * mass_solve_[contact_col_ind_[p]];
      y[row] = s;
    }
  }
}

}  // namespace detail
}  // namespace ccs
