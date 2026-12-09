#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "ccs/coulomb_contact_solver.hpp"
#include "mass_operator.hpp"

namespace ccs {
namespace detail {

class ContactOperator {
 public:
  ContactOperator() = default;

  bool setup(const Problem& problem, const MassOperator& mass,
             std::string* error);
  bool topology_matches(const Problem& problem) const;
  void refresh_values(const Problem& problem, const MassOperator& mass);

  void apply(const double* x, double* y) const;
  const double* diagonal_blocks() const { return diag_values_.data(); }
  const std::vector<std::uint32_t>& pair_row_ptr() const {
    return pair_row_ptr_;
  }
  const std::vector<std::uint32_t>& pair_cols() const { return pair_cols_; }
  const double* pair_values() const { return pair_values_.data(); }
  const std::vector<std::uint32_t>& contact_row_ptr() const {
    return contact_row_ptr_;
  }
  const std::vector<std::uint32_t>& contact_col_ind() const {
    return contact_col_ind_;
  }
  const std::vector<double>& contact_values() const { return contact_values_; }

  std::uint32_t contact_count() const { return contacts_; }
  std::uint32_t row_count() const { return contacts_ * 3u; }
  bool has_explicit_matrix() const { return explicit_matrix_; }
  std::uint64_t block_nonzeros() const { return pair_values_.size() / 9; }

 private:
  std::uint32_t contacts_ = 0;
  std::uint32_t n_dof_ = 0;
  std::uint32_t n_rows_ = 0;
  bool explicit_matrix_ = false;

  std::vector<std::uint32_t> contact_row_ptr_;
  std::vector<std::uint32_t> contact_col_ind_;
  std::vector<double> contact_values_;

  std::vector<std::uint32_t> dof_body_;
  std::vector<std::vector<std::uint32_t>> entity_contacts_;
  std::uint32_t max_entity_contacts_ = 0;
  std::uint32_t max_block_size_ = 0;

  std::vector<std::uint32_t> pair_row_ptr_;
  std::vector<std::uint32_t> pair_cols_;
  std::vector<std::uint32_t> pair_index_; // per contact row entry -> block
  std::vector<double> pair_values_;
  std::vector<double> diag_values_;
  std::unordered_map<std::uint64_t, std::uint32_t> pair_map_;

  std::vector<double> jac_scratch_;
  std::vector<double> g_scratch_;
  std::vector<double> j3_scratch_;
  mutable std::vector<double> scatter_;
  mutable std::vector<double> mass_solve_;

  std::uint64_t topology_hash_ = 0;
};

}  // namespace detail
}  // namespace ccs
