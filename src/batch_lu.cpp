#include "batch_lu/batch_lu.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace batch_lu {

namespace detail {
struct WorkspaceAccess {
  static std::vector<double>& factor(Workspace& workspace) noexcept {
    return workspace.factor_;
  }
  static std::vector<double>& rhs_work(Workspace& workspace) noexcept {
    return workspace.rhs_work_;
  }
  static std::vector<double>& correction(Workspace& workspace) noexcept {
    return workspace.correction_;
  }
  static std::vector<double>& row_scale(Workspace& workspace) noexcept {
    return workspace.row_scale_;
  }
  static std::vector<double>& col_scale(Workspace& workspace) noexcept {
    return workspace.col_scale_;
  }
  static std::vector<int>& pivots(Workspace& workspace) noexcept {
    return workspace.pivots_;
  }
};
}  // namespace detail

namespace {

constexpr int kBlockSize = 32;

inline bool is_finite(double value) noexcept {
  return std::isfinite(value);
}

inline bool valid_matrix(const MatrixView& a, int max_dimension) noexcept {
  return a.data != nullptr && a.rows > 0 && a.rows == a.cols &&
         a.rows <= max_dimension && a.stride >= a.cols;
}

inline bool valid_equation(const Equation& equation, int max_dimension,
                           int max_rhs) noexcept {
  return valid_matrix(equation.a, max_dimension) && equation.rhs != nullptr &&
         equation.solution != nullptr && equation.rhs_count > 0 &&
         equation.rhs_count <= max_rhs && equation.rhs_stride >= equation.rhs_count;
}

// Exact binary-power scaling. The normalized value has magnitude in [0.5, 1).
inline double reciprocal_power_of_two(double magnitude) noexcept {
  int exponent = 0;
  std::frexp(magnitude, &exponent);
  return std::ldexp(1.0, -exponent);
}

inline void swap_rows(double* a, int row_a, int row_b, int n) noexcept {
  if (row_a == row_b) {
    return;
  }
  double* first = a + static_cast<std::size_t>(row_a) * n;
  double* second = a + static_cast<std::size_t>(row_b) * n;
  for (int column = 0; column < n; ++column) {
    std::swap(first[column], second[column]);
  }
}

inline void apply_pivots(double* values, int rhs_count, int n,
                         const int* pivots) noexcept {
  for (int row = 0; row < n; ++row) {
    int pivot_row = pivots[row];
    if (pivot_row == row) {
      continue;
    }
    double* first = values + static_cast<std::size_t>(row) * rhs_count;
    double* second = values + static_cast<std::size_t>(pivot_row) * rhs_count;
    for (int column = 0; column < rhs_count; ++column) {
      std::swap(first[column], second[column]);
    }
  }
}

// The singular threshold is far below what a 1e10-conditioned system can
// produce, but comfortably above the round-off left by exactly dependent or
// zero rows in double precision.
inline double singular_tolerance(double max_magnitude, int n) noexcept {
  const double eps = std::numeric_limits<double>::epsilon();
  const int scaled_n = std::min(n, 512);
  return max_magnitude * eps * static_cast<double>(16 * scaled_n);
}

enum class FactorStatus : std::uint8_t { ok, singular };

inline void update_trailing(double* a, int n, int panel_start,
                            int panel_end) noexcept {
  const int trailing_start = panel_end;
  constexpr int kRowTile = 4;
  constexpr int kColumnTile = 8;

  for (int row_base = trailing_start; row_base + kRowTile <= n;
       row_base += kRowTile) {
    for (int column_base = trailing_start; column_base + kColumnTile <= n;
         column_base += kColumnTile) {
      double tile[kRowTile][kColumnTile] = {};
      const double* row0 = a + static_cast<std::size_t>(row_base) * n;
      const double* row1 = row0 + n;
      const double* row2 = row0 + 2 * n;
      const double* row3 = row0 + 3 * n;

      for (int inner = panel_start; inner < panel_end; ++inner) {
        const double* upper =
            a + static_cast<std::size_t>(inner) * n + column_base;
        const double l0 = row0[inner];
        const double l1 = row1[inner];
        const double l2 = row2[inner];
        const double l3 = row3[inner];
        for (int column = 0; column < kColumnTile; ++column) {
          const double value = upper[column];
          tile[0][column] -= l0 * value;
          tile[1][column] -= l1 * value;
          tile[2][column] -= l2 * value;
          tile[3][column] -= l3 * value;
        }
      }

      for (int row = 0; row < kRowTile; ++row) {
        double* destination =
            a + static_cast<std::size_t>(row_base + row) * n + column_base;
        for (int column = 0; column < kColumnTile; ++column) {
          destination[column] += tile[row][column];
        }
      }
    }
  }

  const int row_end = trailing_start +
                      ((n - trailing_start) / kRowTile) * kRowTile;
  const int column_end = trailing_start +
                         ((n - trailing_start) / kColumnTile) * kColumnTile;

  for (int row = trailing_start; row < n; ++row) {
    const int first_column = row < row_end ? column_end : trailing_start;
    double* row_data = a + static_cast<std::size_t>(row) * n;
    for (int inner = panel_start; inner < panel_end; ++inner) {
      const double multiplier = row_data[inner];
      if (multiplier == 0.0) {
        continue;
      }
      const double* upper = a + static_cast<std::size_t>(inner) * n;
      for (int column = first_column; column < n; ++column) {
        row_data[column] -= multiplier * upper[column];
      }
    }
  }
}

FactorStatus factor_blocked(double* a, int n, int* pivots,
                            double max_magnitude) noexcept {
  const double tolerance = singular_tolerance(max_magnitude, n);

  for (int panel_start = 0; panel_start < n; panel_start += kBlockSize) {
    const int panel_end = std::min(panel_start + kBlockSize, n);

    for (int column = panel_start; column < panel_end; ++column) {
      int pivot_row = column;
      double pivot_magnitude = std::abs(a[static_cast<std::size_t>(column) * n + column]);
      for (int row = column + 1; row < n; ++row) {
        const double candidate = std::abs(a[static_cast<std::size_t>(row) * n + column]);
        if (candidate > pivot_magnitude) {
          pivot_magnitude = candidate;
          pivot_row = row;
        }
      }

      if (!(pivot_magnitude > tolerance)) {
        return FactorStatus::singular;
      }

      pivots[column] = pivot_row;
      swap_rows(a, column, pivot_row, n);

      const double inverse_pivot =
          1.0 / a[static_cast<std::size_t>(column) * n + column];
      double* pivot_data = a + static_cast<std::size_t>(column) * n;

      for (int row = column + 1; row < n; ++row) {
        double* row_data = a + static_cast<std::size_t>(row) * n;
        const double multiplier = row_data[column] * inverse_pivot;
        row_data[column] = multiplier;
        for (int trailing = column + 1; trailing < panel_end; ++trailing) {
          row_data[trailing] -= multiplier * pivot_data[trailing];
        }
      }
    }

    // The panel factor only touched L21. Form U12 = L11^{-1} A12 with a
    // unit-lower-triangular solve before using it in the trailing GEMM.
    for (int row = panel_start; row < panel_end; ++row) {
      double* row_data = a + static_cast<std::size_t>(row) * n;
      for (int column = panel_end; column < n; ++column) {
        double value = row_data[column];
        for (int inner = panel_start; inner < row; ++inner) {
          value -= row_data[inner] *
                   a[static_cast<std::size_t>(inner) * n + column];
        }
        row_data[column] = value;
      }
    }

    // A22 -= L21 * U12 with a 4x8 register-tiled GEMM microkernel.
    update_trailing(a, n, panel_start, panel_end);
    const int trailing_start = n;
    constexpr int kRowTile = 4;
    constexpr int kColumnTile = 8;
    for (int row_base = trailing_start; row_base < n; row_base += kRowTile) {
      const int rows = std::min(kRowTile, n - row_base);
      for (int column_base = trailing_start; column_base < n;
           column_base += kColumnTile) {
        const int columns = std::min(kColumnTile, n - column_base);
        double tile[kRowTile][kColumnTile] = {};
        const double* row0 = a + static_cast<std::size_t>(row_base) * n;
        const double* row1 = row0 + (rows > 1 ? n : 0);
        const double* row2 = row0 + (rows > 2 ? 2 * n : 0);
        const double* row3 = row0 + (rows > 3 ? 3 * n : 0);
        for (int inner = panel_start; inner < panel_end; ++inner) {
          const double* upper =
              a + static_cast<std::size_t>(inner) * n + column_base;
          const double l0 = row0[inner];
          const double l1 = rows > 1 ? row1[inner] : 0.0;
          const double l2 = rows > 2 ? row2[inner] : 0.0;
          const double l3 = rows > 3 ? row3[inner] : 0.0;
          for (int column = 0; column < columns; ++column) {
            const double value = upper[column];
            tile[0][column] -= l0 * value;
            if (rows > 1) tile[1][column] -= l1 * value;
            if (rows > 2) tile[2][column] -= l2 * value;
            if (rows > 3) tile[3][column] -= l3 * value;
          }
        }
        for (int row = 0; row < rows; ++row) {
          double* destination =
              a + static_cast<std::size_t>(row_base + row) * n + column_base;
          for (int column = 0; column < columns; ++column) {
            destination[column] += tile[row][column];
          }
        }
      }
    }
  }

  return FactorStatus::ok;
}

void solve_factorized(const double* a, const int* pivots, int n,
                      double* values, int rhs_count) noexcept {
  apply_pivots(values, rhs_count, n, pivots);

  for (int row = 0; row < n; ++row) {
    const double* row_data = a + static_cast<std::size_t>(row) * n;
    double* value_row = values + static_cast<std::size_t>(row) * rhs_count;
    for (int column = 0; column < row; ++column) {
      const double multiplier = row_data[column];
      if (multiplier == 0.0) {
        continue;
      }
      const double* source = values + static_cast<std::size_t>(column) * rhs_count;
      for (int rhs = 0; rhs < rhs_count; ++rhs) {
        value_row[rhs] -= multiplier * source[rhs];
      }
    }
  }

  for (int row = n - 1; row >= 0; --row) {
    const double* row_data = a + static_cast<std::size_t>(row) * n;
    double* value_row = values + static_cast<std::size_t>(row) * rhs_count;
    for (int column = row + 1; column < n; ++column) {
      const double coefficient = row_data[column];
      if (coefficient == 0.0) {
        continue;
      }
      const double* source = values + static_cast<std::size_t>(column) * rhs_count;
      for (int rhs = 0; rhs < rhs_count; ++rhs) {
        value_row[rhs] -= coefficient * source[rhs];
      }
    }
    const double inverse_diagonal = 1.0 / row_data[row];
    for (int rhs = 0; rhs < rhs_count; ++rhs) {
      value_row[rhs] *= inverse_diagonal;
    }
  }
}

// Returns a compensated dot product. `absolute_sum` receives sum |a_j|.
inline double dot_with_abs(const double* row, const double* x, int n,
                           int x_stride, double* absolute_sum) noexcept {
  double sum0 = 0.0;
  double sum1 = 0.0;
  double sum2 = 0.0;
  double sum3 = 0.0;
  double abs0 = 0.0;
  double abs1 = 0.0;
  double abs2 = 0.0;
  double abs3 = 0.0;
  int column = 0;

  if (x_stride == 1) {
    for (; column + 3 < n; column += 4) {
      const double p0 = row[column] * x[column];
      const double p1 = row[column + 1] * x[column + 1];
      const double p2 = row[column + 2] * x[column + 2];
      const double p3 = row[column + 3] * x[column + 3];
      sum0 += p0;
      sum1 += p1;
      sum2 += p2;
      sum3 += p3;
      abs0 += std::abs(p0);
      abs1 += std::abs(p1);
      abs2 += std::abs(p2);
      abs3 += std::abs(p3);
    }
  }

  for (; column < n; ++column) {
    const double product =
        row[column] * x[static_cast<std::size_t>(column) * x_stride];
    sum0 += product;
    abs0 += std::abs(product);
  }

  *absolute_sum = (abs0 + abs1) + (abs2 + abs3);
  return (sum0 + sum1) + (sum2 + sum3);
}

double equation_backward_error(const Equation& equation,
                               int rhs_index) noexcept {
  const int n = equation.a.rows;
  const int stride = equation.a.stride;
  const int solution_stride = equation.rhs_stride;
  const double* x = equation.solution + rhs_index;
  double maximum = 0.0;

  for (int row = 0; row < n; ++row) {
    const double* matrix_row = equation.a.data + static_cast<std::size_t>(row) * stride;
    const double rhs_value = equation.rhs[static_cast<std::size_t>(row) *
                                          equation.rhs_stride + rhs_index];
    double absolute_sum = 0.0;
    const double product =
        dot_with_abs(matrix_row, x, n, solution_stride, &absolute_sum);
    const double residual = rhs_value - product;
    const double denominator = std::abs(rhs_value) + absolute_sum;
    double relative = 0.0;
    if (denominator != 0.0) {
      relative = std::abs(residual) / denominator;
    } else if (residual != 0.0) {
      relative = std::numeric_limits<double>::infinity();
    }
    if (relative > maximum) {
      maximum = relative;
    }
  }

  return maximum;
}

bool load_and_equilibrate(Workspace& workspace, const Equation& equation,
                          const Options& options, double* max_magnitude) noexcept {
  const int n = equation.a.rows;
  const int stride = equation.a.stride;
  auto& factor = detail::WorkspaceAccess::factor(workspace);
  auto& row_scale = detail::WorkspaceAccess::row_scale(workspace);
  auto& col_scale = detail::WorkspaceAccess::col_scale(workspace);

  bool all_zero = true;
  double largest = 0.0;

  for (int row = 0; row < n; ++row) {
    const double* source = equation.a.data + static_cast<std::size_t>(row) * stride;
    double row_maximum = 0.0;
    for (int column = 0; column < n; ++column) {
      const double value = source[column];
      if (!is_finite(value)) {
        return false;
      }
      const double magnitude = std::abs(value);
      if (magnitude > row_maximum) {
        row_maximum = magnitude;
      }
      if (magnitude > largest) {
        largest = magnitude;
      }
      if (value != 0.0) {
        all_zero = false;
      }
    }
    row_scale[row] = row_maximum;
  }

  if (all_zero) {
    return false;
  }

  if (!options.equilibrate) {
    for (int row = 0; row < n; ++row) {
      if (!(row_scale[row] > 0.0)) {
        return false;
      }
      row_scale[row] = 1.0;
      const double* source = equation.a.data + static_cast<std::size_t>(row) * stride;
      double* destination = factor.data() + static_cast<std::size_t>(row) * n;
      for (int column = 0; column < n; ++column) {
        destination[column] = source[column];
      }
    }
    for (int column = 0; column < n; ++column) {
      col_scale[column] = 1.0;
    }
    *max_magnitude = largest;
    return true;
  }

  for (int column = 0; column < n; ++column) {
    col_scale[column] = 0.0;
  }

  // First scale every row by an exact power of two, then scale columns of
  // the row-equilibrated matrix. For the stated 24-decade input range these
  // factors are exact and introduce no rounding of their own.
  for (int row = 0; row < n; ++row) {
    const double row_maximum = row_scale[row];
    if (!(row_maximum > 0.0)) {
      return false;
    }
    const double row_factor = reciprocal_power_of_two(row_maximum);
    row_scale[row] = row_factor;
    const double* source = equation.a.data + static_cast<std::size_t>(row) * stride;
    double* destination = factor.data() + static_cast<std::size_t>(row) * n;
    for (int column = 0; column < n; ++column) {
      const double value = source[column] * row_factor;
      destination[column] = value;
      const double magnitude = std::abs(value);
      if (magnitude > col_scale[column]) {
        col_scale[column] = magnitude;
      }
    }
  }

  double equilibration_maximum = 0.0;
  for (int column = 0; column < n; ++column) {
    if (!(col_scale[column] > 0.0)) {
      return false;
    }
    const double column_factor = reciprocal_power_of_two(col_scale[column]);
    col_scale[column] = column_factor;
  }

  for (int row = 0; row < n; ++row) {
    double* destination = factor.data() + static_cast<std::size_t>(row) * n;
    for (int column = 0; column < n; ++column) {
      destination[column] *= col_scale[column];
      const double magnitude = std::abs(destination[column]);
      if (magnitude > equilibration_maximum) {
        equilibration_maximum = magnitude;
      }
    }
  }

  *max_magnitude = equilibration_maximum;
  return true;
}

void load_rhs(const Equation& equation, Workspace& workspace) noexcept {
  const int n = equation.a.rows;
  const int rhs_count = equation.rhs_count;
  auto& rhs_work = detail::WorkspaceAccess::rhs_work(workspace);
  const auto& row_scale = detail::WorkspaceAccess::row_scale(workspace);

  for (int row = 0; row < n; ++row) {
    double* destination = rhs_work.data() + static_cast<std::size_t>(row) * rhs_count;
    const double* source = equation.rhs + static_cast<std::size_t>(row) * equation.rhs_stride;
    const double scale = row_scale[row];
    for (int rhs = 0; rhs < rhs_count; ++rhs) {
      destination[rhs] = source[rhs] * scale;
    }
  }
}

void store_solution(const Equation& equation, Workspace& workspace,
                    int rhs_count) noexcept {
  const int n = equation.a.rows;
  auto& rhs_work = detail::WorkspaceAccess::rhs_work(workspace);
  const auto& col_scale = detail::WorkspaceAccess::col_scale(workspace);

  for (int row = 0; row < n; ++row) {
    const double* source = rhs_work.data() + static_cast<std::size_t>(row) * rhs_count;
    double* destination = equation.solution +
                          static_cast<std::size_t>(row) * equation.rhs_stride;
    for (int rhs = 0; rhs < rhs_count; ++rhs) {
      destination[rhs] = source[rhs] * col_scale[row];
    }
  }
}

bool solution_is_finite(const Equation& equation) noexcept {
  const int n = equation.a.rows;
  const int rhs_count = equation.rhs_count;
  for (int row = 0; row < n; ++row) {
    const double* source = equation.solution +
                           static_cast<std::size_t>(row) * equation.rhs_stride;
    for (int rhs = 0; rhs < rhs_count; ++rhs) {
      if (!is_finite(source[rhs])) {
        return false;
      }
    }
  }
  return true;
}

bool refine_once(const Equation& equation, Workspace& workspace,
                 int rhs_count) noexcept {
  const int n = equation.a.rows;
  const int stride = equation.a.stride;
  auto& correction = detail::WorkspaceAccess::correction(workspace);
  const auto& row_scale = detail::WorkspaceAccess::row_scale(workspace);
  const auto& col_scale = detail::WorkspaceAccess::col_scale(workspace);

  double max_error = 0.0;
  for (int rhs = 0; rhs < rhs_count; ++rhs) {
    const double* x = equation.solution + rhs;
    double rhs_error = 0.0;
    for (int row = 0; row < n; ++row) {
      const double* matrix_row =
          equation.a.data + static_cast<std::size_t>(row) * stride;
      const double rhs_value =
          equation.rhs[static_cast<std::size_t>(row) * equation.rhs_stride + rhs];
      double absolute_sum = 0.0;
      const double product = dot_with_abs(matrix_row, x, n,
                                          equation.rhs_stride,
                                          &absolute_sum);
      const double residual = rhs_value - product;
      const double denominator = std::abs(rhs_value) + absolute_sum;
      double relative = 0.0;
      if (denominator != 0.0) {
        relative = std::abs(residual) / denominator;
      } else if (residual != 0.0) {
        relative = std::numeric_limits<double>::infinity();
      }
      if (relative > rhs_error) {
        rhs_error = relative;
      }
      correction[static_cast<std::size_t>(row) * rhs_count + rhs] =
          residual * row_scale[row];
    }
    if (rhs_error > max_error) {
      max_error = rhs_error;
    }
  }

  if (!(max_error > 0.0)) {
    return true;
  }

  solve_factorized(detail::WorkspaceAccess::factor(workspace).data(),
                   detail::WorkspaceAccess::pivots(workspace).data(), n,
                   correction.data(), rhs_count);

  for (int row = 0; row < n; ++row) {
    const double* delta = correction.data() + static_cast<std::size_t>(row) * rhs_count;
    double* x = equation.solution + static_cast<std::size_t>(row) * equation.rhs_stride;
    const double column_factor = col_scale[row];
    for (int rhs = 0; rhs < rhs_count; ++rhs) {
      const double update = delta[rhs] * column_factor;
      if (!is_finite(update)) {
        return false;
      }
      x[rhs] += update;
    }
  }

  return solution_is_finite(equation);
}

}  // namespace

struct SolverAccess {
  static BatchSummary solve(Workspace& workspace, const Equation* equations,
                            std::size_t count, Status* statuses,
                            double* backward_errors,
                            const Options& options) noexcept {
    BatchSummary summary;
    summary.total = count;
    if (statuses != nullptr) {
      for (std::size_t index = 0; index < count; ++index) {
        statuses[index] = Status::ok;
      }
    }
    if (backward_errors != nullptr) {
      for (std::size_t index = 0; index < count; ++index) {
        backward_errors[index] = 0.0;
      }
    }

    for (std::size_t index = 0; index < count; ++index) {
      const Equation& equation = equations[index];
      Status status = Status::ok;

      if (!valid_equation(equation, workspace.max_dimension(),
                          workspace.max_rhs())) {
        status = Status::invalid_argument;
      } else {
        const int n = equation.a.rows;
        const int rhs_count = equation.rhs_count;

        double max_magnitude = 0.0;
        bool loaded = load_and_equilibrate(workspace, equation, options,
                                           &max_magnitude);
        if (!loaded) {
          bool all_zero = true;
          bool non_finite = false;
          for (int row = 0; row < n && !non_finite; ++row) {
            const double* source =
                equation.a.data + static_cast<std::size_t>(row) * equation.a.stride;
            for (int column = 0; column < n; ++column) {
              if (!is_finite(source[column])) {
                non_finite = true;
                break;
              }
              if (source[column] != 0.0) {
                all_zero = false;
              }
            }
          }
          status = non_finite ? Status::non_finite
                              : (all_zero ? Status::zero_matrix : Status::singular);
        } else {
          bool rhs_finite = true;
          for (int row = 0; row < n && rhs_finite; ++row) {
            const double* source =
                equation.rhs + static_cast<std::size_t>(row) * equation.rhs_stride;
            for (int rhs = 0; rhs < rhs_count; ++rhs) {
              if (!is_finite(source[rhs])) {
                rhs_finite = false;
                break;
              }
            }
          }

          if (!rhs_finite) {
            status = Status::non_finite;
          } else {
            const FactorStatus factor_status =
                factor_blocked(
                    detail::WorkspaceAccess::factor(workspace).data(),
                    n, detail::WorkspaceAccess::pivots(workspace).data(),
                    max_magnitude);
            if (factor_status == FactorStatus::singular) {
              status = Status::singular;
            }
          }

          if (status == Status::ok) {
            load_rhs(equation, workspace);
            solve_factorized(
                detail::WorkspaceAccess::factor(workspace).data(),
                detail::WorkspaceAccess::pivots(workspace).data(), n,
                detail::WorkspaceAccess::rhs_work(workspace).data(),
                rhs_count);
            store_solution(equation, workspace, rhs_count);

            if (!solution_is_finite(equation)) {
              status = Status::non_finite;
            } else {
              double error = 0.0;
              for (int rhs = 0; rhs < rhs_count; ++rhs) {
                const double rhs_error = equation_backward_error(equation, rhs);
                if (rhs_error > error) {
                  error = rhs_error;
                }
              }

              for (int step = 0;
                   step < options.max_refinement_steps &&
                   error > options.backward_error_target;
                   ++step) {
                bool refined = refine_once(equation, workspace, rhs_count);
                if (!refined) {
                  status = Status::non_finite;
                  break;
                }
                error = 0.0;
                for (int rhs = 0; rhs < rhs_count; ++rhs) {
                  const double rhs_error = equation_backward_error(equation, rhs);
                  if (rhs_error > error) {
                    error = rhs_error;
                  }
                }
              }

              if (status == Status::ok &&
                  error > options.backward_error_target) {
                status = Status::residual_failure;
              }
              if (backward_errors != nullptr) {
                backward_errors[index] = error;
              }
            }
          }
        }
      }

      if (statuses != nullptr) {
        statuses[index] = status;
      }
      if (status == Status::ok) {
        ++summary.solved;
      } else {
        if (summary.first_failure_index == BatchSummary::no_failure) {
          summary.first_failure_index = index;
          summary.first_failure_status = status;
        }
        switch (status) {
          case Status::zero_matrix:
            ++summary.zero_matrices;
            break;
          case Status::singular:
            ++summary.singular_matrices;
            break;
          case Status::invalid_argument:
            ++summary.invalid_equations;
            break;
          case Status::non_finite:
            ++summary.non_finite_equations;
            break;
          case Status::residual_failure:
            ++summary.residual_failures;
            break;
          case Status::ok:
            break;
        }
      }
    }

    return summary;
  }
};

inline void chunk_range(std::size_t count, int workers, int lane,
                        std::size_t* start, std::size_t* length) noexcept {
  const std::size_t base = count / static_cast<std::size_t>(workers);
  const std::size_t remainder = count % static_cast<std::size_t>(workers);
  const std::size_t lane_index = static_cast<std::size_t>(lane);
  *start = lane_index * base + std::min(lane_index, remainder);
  *length = base + (lane_index < remainder ? 1 : 0);
}

inline void combine_summary(BatchSummary* destination,
                            const BatchSummary& source,
                            std::size_t offset) noexcept {
  destination->total += source.total;
  destination->solved += source.solved;
  destination->zero_matrices += source.zero_matrices;
  destination->singular_matrices += source.singular_matrices;
  destination->invalid_equations += source.invalid_equations;
  destination->non_finite_equations += source.non_finite_equations;
  destination->residual_failures += source.residual_failures;
  if (source.first_failure_index != BatchSummary::no_failure) {
    const std::size_t index = offset + source.first_failure_index;
    if (destination->first_failure_index == BatchSummary::no_failure ||
        index < destination->first_failure_index) {
      destination->first_failure_index = index;
      destination->first_failure_status = source.first_failure_status;
    }
  }
}

const char* status_name(Status status) noexcept {
  switch (status) {
    case Status::ok:
      return "ok";
    case Status::zero_matrix:
      return "zero_matrix";
    case Status::singular:
      return "singular";
    case Status::invalid_argument:
      return "invalid_argument";
    case Status::non_finite:
      return "non_finite";
    case Status::residual_failure:
      return "residual_failure";
  }
  return "unknown";
}

Workspace::Workspace(int max_dimension, int max_rhs)
    : max_dimension_(max_dimension), max_rhs_(max_rhs) {
  if (max_dimension <= 0 || max_rhs <= 0) {
    throw std::invalid_argument("batch_lu workspace sizes must be positive");
  }

  const std::size_t dimension = static_cast<std::size_t>(max_dimension);
  factor_.resize(dimension * dimension);
  rhs_work_.resize(dimension * static_cast<std::size_t>(max_rhs));
  correction_.resize(dimension * static_cast<std::size_t>(max_rhs));
  row_scale_.resize(dimension);
  col_scale_.resize(dimension);
  pivots_.resize(dimension);
}

BatchSummary solve_batch(Workspace& workspace,
                         const Equation* equations,
                         std::size_t count,
                         Status* statuses,
                         double* backward_errors,
                         const Options& options) noexcept {
  if (equations == nullptr && count != 0) {
    BatchSummary summary;
    summary.total = count;
    summary.invalid_equations = count;
    summary.first_failure_index = 0;
    summary.first_failure_status = Status::invalid_argument;
    if (statuses != nullptr) {
      for (std::size_t index = 0; index < count; ++index) {
        statuses[index] = Status::invalid_argument;
      }
    }
    if (backward_errors != nullptr) {
      for (std::size_t index = 0; index < count; ++index) {
        backward_errors[index] =
            std::numeric_limits<double>::infinity();
      }
    }
    return summary;
  }
  return SolverAccess::solve(workspace, equations, count, statuses,
                             backward_errors, options);
}

double componentwise_backward_error(MatrixView a,
                                    const double* rhs,
                                    const double* x,
                                    int rhs_index,
                                    int rhs_stride) noexcept {
  if (a.data == nullptr || a.rows <= 0 || a.rows != a.cols ||
      a.stride < a.cols || rhs == nullptr || x == nullptr ||
      rhs_index < 0 || rhs_stride <= rhs_index) {
    return std::numeric_limits<double>::infinity();
  }

  const int n = a.rows;
  double maximum = 0.0;
  for (int row = 0; row < n; ++row) {
    const double* matrix_row = a.data + static_cast<std::size_t>(row) * a.stride;
    const double rhs_value = rhs[static_cast<std::size_t>(row) * rhs_stride + rhs_index];
    double absolute_sum = 0.0;
    const double product =
        dot_with_abs(matrix_row, x + rhs_index, n, rhs_stride,
                     &absolute_sum);
    const double residual = rhs_value - product;
    const double denominator = std::abs(rhs_value) + absolute_sum;
    double relative = 0.0;
    if (denominator != 0.0) {
      relative = std::abs(residual) / denominator;
    } else if (residual != 0.0) {
      relative = std::numeric_limits<double>::infinity();
    }
    if (relative > maximum) {
      maximum = relative;
    }
  }
  return maximum;
}

struct BatchExecutor::Impl {
  Impl(int max_dimension, int max_rhs, int requested_workers);
  ~Impl();
  void worker_main(int lane) noexcept;
  BatchSummary solve(const Equation* input_equations, std::size_t count,
                     Status* output_statuses, double* output_errors,
};

}  // namespace batch_lu
