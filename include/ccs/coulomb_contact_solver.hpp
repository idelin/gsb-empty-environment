#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ccs {

using index = std::uint32_t;

// Sparse 3 x contact_count row block. Row r = 3*i + component, where component
// 0 is the normal row and 1, 2 are the two tangent rows. Rows are supplied in
// CSR form over the generalized coordinates. The three rows of a contact are
// assumed to be orthonormal in the generalized-coordinate metric, so the
// Euclidean norm of (component 1, component 2) is the tangential speed.
struct ContactRows {
  std::vector<index> row_ptr;   // size 3*contact_count + 1
  std::vector<index> col_ind;
  std::vector<double> values;
};

// Concatenated dense symmetric positive-definite blocks, row-major.
// block_offsets has body_count + 1 entries and starts at zero.
struct BlockDiagonalMass {
  index n_dof = 0;
  std::vector<index> block_offsets;
  std::vector<double> values;
};

// Symmetric sparse positive-definite matrix in CSR form. Both triangles must
// be stored. The matrix is checked for symmetry tolerance 1e-12 relative.
struct SparseMass {
  index n_dof = 0;
  std::vector<index> row_ptr;
  std::vector<index> col_ind;
  std::vector<double> values;
};

struct Problem {
  index n_dof = 0;
  int mass_kind = 0; // 0 = BlockDiagonalMass, 1 = SparseMass
  BlockDiagonalMass block_mass;
  SparseMass sparse_mass;

  ContactRows contact_rows;
  std::vector<double> initial_velocity;    // n_dof
  std::vector<double> gap_velocity;        // 3*contact_count, (normal,t1,t2)
  std::vector<double> friction;            // contact_count, mu >= 0
  std::vector<double> restitution;         // contact_count, [0,1]; empty => 0
};

enum class ContactState : std::uint8_t {
  Separated = 0,
  Sticking = 1,
  Sliding = 2,
};

struct Certificate {
  double max_normal_complementarity = 0.0;
  double min_normal_impulse = 0.0;
  double min_normal_separation_velocity = 0.0;
  double max_friction_cone_violation = 0.0;
  double max_slip_boundary_error = 0.0;
  double max_slip_alignment_error = 0.0;
  double max_slip_normal_velocity = 0.0;
  double momentum_balance_relative_error = 0.0;
  double kinematics_absolute_error = 0.0;
  double max_contact_residual = 0.0;
  double wall_time_seconds = 0.0;

  std::uint64_t newton_iterations = 0;
  std::uint64_t gmres_iterations = 0;
  std::uint64_t sticking_contacts = 0;
  std::uint64_t sliding_contacts = 0;
  std::uint64_t separated_contacts = 0;
  bool feasible = false;
};

struct Solution {
  std::vector<double> generalized_velocity; // n_dof
  std::vector<double> contact_impulse;      // 3*contact_count
  std::vector<double> contact_velocity;     // actual post-step relative velocity
  std::vector<ContactState> state;          // contact_count
  Certificate certificate;
};

struct SolverConfig {
  std::uint32_t max_newton_iterations = 60;
  std::uint32_t gmres_restart = 32;
  std::uint32_t max_gmres_cycles = 8;
  std::uint32_t max_gmres_iterations = 256;

  // Relative to the natural velocity/impulse scale of the problem.
  double newton_tolerance = 1.0e-13;
  double gmres_tolerance = 1.0e-14;
  double symmetry_tolerance = 1.0e-12;
  double regularization = 1.0e-14;

  bool use_ilu0 = true;
  bool use_warm_start = true;
};

enum class Status {
  Ok = 0,
  InvalidArgument = 1,
  NotPrepared = 2,
  NeedsPrepare = 3,
  FactorFailed = 4,
  SingularSystem = 5,
  MaxIterations = 6,
  Diverged = 7,
  OutOfMemory = 8,
};

class CoulombContactSolver {
 public:
  CoulombContactSolver();
  explicit CoulombContactSolver(const SolverConfig& config);
  ~CoulombContactSolver();

  CoulombContactSolver(CoulombContactSolver&&) noexcept;
  CoulombContactSolver& operator=(CoulombContactSolver&&) noexcept;
  CoulombContactSolver(const CoulombContactSolver&) = delete;
  CoulombContactSolver& operator=(const CoulombContactSolver&) = delete;

  // Validates the problem, builds structural sparse factorizations, and
  // allocates every buffer used by solve(). May allocate. Must be called again
  // after a change of dimensions, Jacobian sparsity pattern, mass matrix, or
  // solver configuration.
  Status prepare(const Problem& problem);

  // Solves one time step. No heap allocation occurs on the success path once
  // prepare() has completed and the structure of the problem is unchanged.
  // Values in the Problem (Jacobian values, gap velocities, friction, etc.) may
  // change freely between calls.
  Status solve(const Problem& problem);

  const Solution& solution() const noexcept;
  const std::string& last_error() const noexcept;
  const SolverConfig& config() const noexcept;
  void set_config(const SolverConfig& config);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace ccs
