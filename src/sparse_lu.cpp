#include "sparse_lu.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <functional>
#include <limits>
#include <numeric>
#include <queue>
#include <tuple>
#include <type_traits>
#include <utility>

namespace gseigs::detail {
namespace {

using Index = std::int32_t;

double magnitude(double value) { return std::abs(value); }
double magnitude(const Complex& value) { return std::abs(value); }

template <typename Scalar>
Scalar make_scalar(double value, Complex sigma);

template <>
double make_scalar<double>(double value, Complex sigma) {
  (void)sigma;
  return value;
}

template <>
Complex make_scalar<Complex>(double value, Complex sigma) {
  (void)sigma;
  return Complex(value, 0.0);
}

template <typename Scalar>
Scalar scaled_b_entry(double value, Complex sigma);

template <>
double scaled_b_entry<double>(double value, Complex sigma) {
  return -sigma.real() * value;
}

template <>
Complex scaled_b_entry<Complex>(double value, Complex sigma) {
  return -sigma * Complex(value, 0.0);
}

template <typename Scalar>
struct Entry {
  Index column = 0;
  Scalar value{};
};

template <typename Scalar>
void release_vector(std::vector<Scalar>& values) {
  std::vector<Scalar>().swap(values);
}

}  // namespace

Permutation reverse_cuthill_mckee(const SparseMatrix& A, const SparseMatrix& B) {
  const std::size_t n = static_cast<std::size_t>(A.rows);
  std::vector<std::vector<Index>> adjacency(n);

  auto add_pattern = [&](const SparseMatrix& matrix) {
    for (std::size_t row = 0; row < n; ++row) {
      const std::int64_t begin = matrix.row_ptr[row];
      const std::int64_t end = matrix.row_ptr[row + 1];
      for (std::int64_t p = begin; p < end; ++p) {
        const std::int64_t column = matrix.col_ind[static_cast<std::size_t>(p)];
        if (column != static_cast<std::int64_t>(row)) {
          adjacency[row].push_back(static_cast<Index>(column));
          adjacency[static_cast<std::size_t>(column)].push_back(static_cast<Index>(row));
        }
      }
    }
  };
  add_pattern(A);
  add_pattern(B);

  for (auto& neighbours : adjacency) {
    std::sort(neighbours.begin(), neighbours.end());
    neighbours.erase(std::unique(neighbours.begin(), neighbours.end()), neighbours.end());
  }

  std::vector<Index> degree(n);
  for (std::size_t i = 0; i < n; ++i) {
    degree[i] = static_cast<Index>(adjacency[i].size());
  }

  std::vector<Index> visited(n, 0);
  std::vector<Index> result;
  result.reserve(n);
  std::vector<Index> queue;
  queue.reserve(n);
  std::vector<Index> component;
  component.reserve(n);

  auto bfs = [&](Index start, std::vector<Index>& out) -> Index {
    out.clear();
    out.push_back(start);
    visited[start] = 1;
    std::size_t head = 0;
    Index farthest = start;
    while (head < out.size()) {
      const Index node = out[head++];
      farthest = node;
      auto neighbours = adjacency[node];
      std::sort(neighbours.begin(), neighbours.end(), [&](Index lhs, Index rhs) {
        if (degree[lhs] != degree[rhs]) {
          return degree[lhs] < degree[rhs];
        }
        return lhs < rhs;
      });
      for (Index next : neighbours) {
        if (!visited[next]) {
          visited[next] = 1;
          out.push_back(next);
        }
      }
    }
    return farthest;
  };

  for (std::size_t seed = 0; seed < n; ++seed) {
    if (visited[seed]) {
      continue;
    }
    // A cheap pseudo-peripheral search: starting from the minimum-degree
    // vertex and moving to the far end of a BFS level usually gives a short
    // envelope for the sparse matrices encountered in flutter and power
    // system models.
    Index start = static_cast<Index>(seed);
    component.clear();
    Index endpoint = bfs(start, component);
    for (int pass = 0; pass < 2; ++pass) {
      for (Index node : component) {
        visited[node] = 0;
      }
      component.clear();
      endpoint = bfs(endpoint, component);
    }
    std::reverse(component.begin(), component.end());
    result.insert(result.end(), component.begin(), component.end());
  }

  Permutation permutation;
  permutation.order = std::move(result);
  return permutation;
}

template <typename Scalar>
bool SparseLU<Scalar>::factor(const SparseMatrix& A, const SparseMatrix& B,
                              Complex sigma, double perturbation,
                              Status& status, std::string* message) {
  status = Status::ok;
  n_ = A.rows;
  const std::size_t n = static_cast<std::size_t>(n_);
  if (n == 0 || A.cols != A.rows || B.rows != A.rows || B.cols != A.cols) {
    status = Status::invalid_dimensions;
    return false;
  }

  const Permutation p = reverse_cuthill_mckee(A, B);
  row_perm_.assign(p.order.begin(), p.order.end());
  col_perm_ = row_perm_;

  bool diagonal_is_nonzero = true;
  for (std::size_t k = 0; k < n && diagonal_is_nonzero; ++k) {
    const std::int64_t row = row_perm_[k];
    Complex diagonal{};
    const std::int64_t a_begin = A.row_ptr[static_cast<std::size_t>(row)];
    const std::int64_t a_end = A.row_ptr[static_cast<std::size_t>(row) + 1];
    for (std::int64_t p = a_begin; p < a_end; ++p) {
      if (A.col_ind[static_cast<std::size_t>(p)] == row) {
        diagonal += Complex(A.values[static_cast<std::size_t>(p)], 0.0);
      }
    }
    const std::int64_t b_begin = B.row_ptr[static_cast<std::size_t>(row)];
    const std::int64_t b_end = B.row_ptr[static_cast<std::size_t>(row) + 1];
    for (std::int64_t p = b_begin; p < b_end; ++p) {
      if (B.col_ind[static_cast<std::size_t>(p)] == row) {
        diagonal -= sigma * Complex(B.values[static_cast<std::size_t>(p)], 0.0);
      }
    }
    diagonal_is_nonzero = std::abs(diagonal) > 1.0e-14;
  }

  if (!diagonal_is_nonzero) {
    std::vector<std::vector<std::pair<Index, double>>> candidates(n);
    for (std::size_t k = 0; k < n; ++k) {
      const std::int64_t row = row_perm_[k];
      std::vector<std::pair<Index, Complex>> merged;
      const auto append = [&](const SparseMatrix& matrix, Complex scale) {
        const std::int64_t begin = matrix.row_ptr[static_cast<std::size_t>(row)];
        const std::int64_t end = matrix.row_ptr[static_cast<std::size_t>(row) + 1];
        for (std::int64_t p = begin; p < end; ++p) {
          merged.push_back(
              {static_cast<Index>(matrix.col_ind[static_cast<std::size_t>(p)]),
               scale * Complex(matrix.values[static_cast<std::size_t>(p)], 0.0)});
        }
      };
      append(A, Complex(1.0, 0.0));
      append(B, -sigma);
      std::sort(merged.begin(), merged.end(),
                [](const auto& lhs, const auto& rhs) {
                  return lhs.first < rhs.first;
                });
      for (std::size_t read = 0; read < merged.size();) {
        const Index column = merged[read].first;
        Complex value{};
        while (read < merged.size() && merged[read].first == column) {
          value += merged[read].second;
          ++read;
        }
        const double weight = std::abs(value);
        if (weight > 0.0) {
          candidates[k].push_back({column, weight});
        }
      }

      auto& list = candidates[k];
      std::sort(list.begin(), list.end(), [&](const auto& lhs, const auto& rhs) {
        const bool lhs_diag = lhs.first == row;
        const bool rhs_diag = rhs.first == row;
        if (lhs_diag != rhs_diag) {
          return lhs_diag;
        }
        const double lhs_distance =
            std::abs(static_cast<double>(lhs.first) - static_cast<double>(row));
        const double rhs_distance =
            std::abs(static_cast<double>(rhs.first) - static_cast<double>(row));
        if (lhs_distance != rhs_distance) {
          return lhs_distance < rhs_distance;
        }
        if (lhs.second != rhs.second) {
          return lhs.second > rhs.second;
        }
        return lhs.first < rhs.first;
      });
    }

    std::vector<Index> column_match(n, -1);
    std::vector<Index> row_match(n, -1);
    std::vector<unsigned char> seen(n, 0);
    std::function<bool(Index, int)> augment = [&](Index row, int depth) -> bool {
      if (depth > 4096) {
        return false;
      }
      for (const auto& candidate : candidates[static_cast<std::size_t>(row)]) {
        const Index column = candidate.first;
        if (seen[column]) {
          continue;
        }
        seen[column] = 1;
        if (column_match[column] < 0 || augment(column_match[column], depth + 1)) {
          column_match[column] = row;
          row_match[row] = column;
          return true;
        }
      }
      return false;
    };

    for (std::size_t k = 0; k < n; ++k) {
      std::fill(seen.begin(), seen.end(), 0);
      if (!augment(static_cast<Index>(k), 0)) {
        status = Status::singular_matrix;
        if (message != nullptr) {
          *message = "no nonsingular transversal exists for A-shift*B";
        }
        return false;
      }
    }
    for (std::size_t k = 0; k < n; ++k) {
      col_perm_[k] = row_match[k];
    }
  }

  std::vector<Index> row_position(n);
  std::vector<Index> column_position(n);
  for (std::size_t k = 0; k < n; ++k) {
    row_position[static_cast<std::size_t>(row_perm_[k])] = static_cast<Index>(k);
    column_position[static_cast<std::size_t>(col_perm_[k])] = static_cast<Index>(k);
  }
  row_perm_.resize(n);
  col_perm_.resize(n);

  std::vector<std::int64_t> row_begin(n + 1, 0);
  for (std::size_t r = 0; r < n; ++r) {
    const std::int64_t row = row_perm_[r];
    row_begin[r + 1] = row_begin[r] + (A.row_ptr[static_cast<std::size_t>(row) + 1] -
                                       A.row_ptr[static_cast<std::size_t>(row)]) +
                       (B.row_ptr[static_cast<std::size_t>(row) + 1] -
                        B.row_ptr[static_cast<std::size_t>(row)]);
  }

  std::vector<Entry<Scalar>> entries(static_cast<std::size_t>(row_begin.back()));
  for (std::size_t r = 0; r < n; ++r) {
    std::size_t cursor = static_cast<std::size_t>(row_begin[r]);
    const std::int64_t row = row_perm_[r];
    for (std::int64_t pass = 0; pass < 2; ++pass) {
      const SparseMatrix& matrix = pass == 0 ? A : B;
      const std::int64_t begin = matrix.row_ptr[static_cast<std::size_t>(row)];
      const std::int64_t end = matrix.row_ptr[static_cast<std::size_t>(row) + 1];
      for (std::int64_t p = begin; p < end; ++p) {
        const std::int64_t original_column = matrix.col_ind[static_cast<std::size_t>(p)];
        const Index column =
            column_position[static_cast<std::size_t>(original_column)];
        const double value = matrix.values[static_cast<std::size_t>(p)];
        entries[cursor++] =
            Entry<Scalar>{column, pass == 0 ? make_scalar<Scalar>(value, sigma)
                                           : scaled_b_entry<Scalar>(value, sigma)};
      }
    }
    std::sort(entries.begin() + static_cast<std::ptrdiff_t>(row_begin[r]),
              entries.begin() + static_cast<std::ptrdiff_t>(row_begin[r + 1]),
              [](const Entry<Scalar>& lhs, const Entry<Scalar>& rhs) {
                return lhs.column < rhs.column;
              });
  }

  row_scale_.assign(n, 0.0);
  col_scale_.assign(n, 0.0);
  std::vector<std::int64_t> col_count(n + 1, 0);
  for (std::size_t r = 0; r < n; ++r) {
    double row_max = 0.0;
    std::size_t q = static_cast<std::size_t>(row_begin[r]);
    const std::size_t q_end = static_cast<std::size_t>(row_begin[r + 1]);
    while (q < q_end) {
      const Index column = entries[q].column;
      Scalar value{};
      while (q < q_end && entries[q].column == column) {
        value += entries[q].value;
        ++q;
      }
      if (value != Scalar{}) {
        ++col_count[static_cast<std::size_t>(column) + 1];
        row_max = std::max(row_max, magnitude(value));
        col_scale_[static_cast<std::size_t>(column)] =
            std::max(col_scale_[static_cast<std::size_t>(column)], magnitude(value));
      }
    }
    row_scale_[r] = row_max;
  }

  const double minimum_normal = std::numeric_limits<double>::min();
  for (std::size_t r = 0; r < n; ++r) {
    if (!(row_scale_[r] > minimum_normal)) {
      status = Status::singular_matrix;
      if (message != nullptr) {
        *message = "A-shift*B has an empty or numerically zero row";
      }
      return false;
    }
    row_scale_[r] = 1.0 / row_scale_[r];
  }
  for (std::size_t c = 0; c < n; ++c) {
    if (!(col_scale_[c] > minimum_normal)) {
      status = Status::singular_matrix;
      if (message != nullptr) {
        *message = "A-shift*B has an empty or numerically zero column";
      }
      return false;
    }
    col_scale_[c] = 1.0 / col_scale_[c];
  }

  std::vector<std::int64_t> col_ptr(n + 1, 0);
  for (std::size_t c = 0; c < n; ++c) {
    col_ptr[c + 1] = col_ptr[c] + col_count[c + 1];
  }
  std::vector<Index> csc_row(static_cast<std::size_t>(col_ptr[n]));
  std::vector<Scalar> csc_value(static_cast<std::size_t>(col_ptr[n]));
  std::vector<std::int64_t> next = col_ptr;
  for (std::size_t r = 0; r < n; ++r) {
    std::size_t q = static_cast<std::size_t>(row_begin[r]);
    const std::size_t q_end = static_cast<std::size_t>(row_begin[r + 1]);
    while (q < q_end) {
      const Index column = entries[q].column;
      Scalar value{};
      while (q < q_end && entries[q].column == column) {
        value += entries[q].value;
        ++q;
      }
      if (value != Scalar{}) {
        const std::int64_t destination = next[static_cast<std::size_t>(column)]++;
        csc_row[static_cast<std::size_t>(destination)] = static_cast<Index>(r);
        csc_value[static_cast<std::size_t>(destination)] =
            value * row_scale_[r] * col_scale_[static_cast<std::size_t>(column)];
      }
    }
  }
  release_vector(entries);

  l_start_.assign(n + 1, 0);
  u_start_.assign(n + 1, 0);
  l_row_.clear();
  l_value_.clear();
  u_row_.clear();
  u_value_.clear();
  u_diag_.assign(n, Scalar{});
  l_row_.reserve(static_cast<std::size_t>(col_ptr[n]) * 2);
  l_value_.reserve(static_cast<std::size_t>(col_ptr[n]) * 2);
  u_row_.reserve(static_cast<std::size_t>(col_ptr[n]) * 2);
  u_value_.reserve(static_cast<std::size_t>(col_ptr[n]) * 2);

  std::vector<Scalar> work(n, Scalar{});
  std::vector<unsigned char> in_heap(n, 0);
  std::vector<unsigned char> touched_flag(n, 0);
  std::vector<Index> touched;
  touched.reserve(static_cast<std::size_t>(col_ptr[n]));
  std::vector<Index> lower_rows;
  lower_rows.reserve(128);
  std::priority_queue<Index, std::vector<Index>, std::greater<Index>> heap;

  for (std::size_t column = 0; column < n; ++column) {
    l_start_[column] = static_cast<std::int64_t>(l_row_.size());
    u_start_[column] = static_cast<std::int64_t>(u_row_.size());
    touched.clear();
    lower_rows.clear();

    for (std::int64_t p = col_ptr[column]; p < col_ptr[column + 1]; ++p) {
      const Index row = csc_row[static_cast<std::size_t>(p)];
      const Scalar value = csc_value[static_cast<std::size_t>(p)];
      if (!touched_flag[row]) {
        touched_flag[row] = 1;
        touched.push_back(row);
      }
      work[row] += value;
      if (!in_heap[row] && work[row] != Scalar{}) {
        in_heap[row] = 1;
        heap.push(row);
      }
    }

    while (!heap.empty() && heap.top() < static_cast<Index>(column)) {
      const Index row = heap.top();
      heap.pop();
      in_heap[row] = 0;
      const Scalar pivot_row = work[row];
      work[row] = Scalar{};
      if (pivot_row != Scalar{}) {
        u_row_.push_back(row);
        u_value_.push_back(pivot_row);
      }
      for (std::int64_t p = l_start_[row]; p < l_start_[row + 1]; ++p) {
        const Index destination = l_row_[static_cast<std::size_t>(p)];
        const Scalar old = work[destination];
        const Scalar updated =
            old - pivot_row * l_value_[static_cast<std::size_t>(p)];
        work[destination] = updated;
        if (!touched_flag[destination]) {
          touched_flag[destination] = 1;
          touched.push_back(destination);
        }
        if (!in_heap[destination] && updated != Scalar{}) {
          in_heap[destination] = 1;
          heap.push(destination);
        }
      }
    }

    Scalar pivot = work[column];
    const double pivot_magnitude = magnitude(pivot);
    if (!(pivot_magnitude > 1.0e-14) || !std::isfinite(pivot_magnitude)) {
      status = Status::factorization_failed;
      if (message != nullptr) {
        *message = "static pivot became too small; retry with a perturbed shift";
      }
      return false;
    }
    work[column] = Scalar{};
    u_diag_[column] = pivot;

    for (Index row : touched) {
      if (row > static_cast<Index>(column) && work[row] != Scalar{}) {
        lower_rows.push_back(row);
      }
    }
    std::sort(lower_rows.begin(), lower_rows.end());
    for (Index row : lower_rows) {
      l_row_.push_back(row);
      l_value_.push_back(work[row] / pivot);
    }

    for (Index row : touched) {
      work[row] = Scalar{};
      touched_flag[row] = 0;
      in_heap[row] = 0;
    }
    while (!heap.empty()) {
      heap.pop();
    }
    (void)perturbation;
  }
  l_start_[n] = static_cast<std::int64_t>(l_row_.size());
  u_start_[n] = static_cast<std::int64_t>(u_row_.size());
  return true;
}

template <typename Scalar>
template <typename Rhs>
void SparseLU<Scalar>::solve_as(const Rhs* rhs, Rhs* x) const {
  const std::size_t n = static_cast<std::size_t>(n_);
  std::vector<Rhs> work(n, Rhs{});
  for (std::size_t row = 0; row < n; ++row) {
    work[row] = rhs[static_cast<std::size_t>(row_perm_[row])] *
                static_cast<Rhs>(row_scale_[row]);
  }
  for (std::size_t column = 0; column < n; ++column) {
    const Rhs value = work[column];
    for (std::int64_t p = l_start_[column]; p < l_start_[column + 1]; ++p) {
      work[static_cast<std::size_t>(l_row_[static_cast<std::size_t>(p)])] -=
          value * static_cast<Rhs>(l_value_[static_cast<std::size_t>(p)]);
    }
  }
  for (std::size_t reverse = n; reverse-- > 0;) {
    work[reverse] /= static_cast<Rhs>(u_diag_[reverse]);
    for (std::int64_t p = u_start_[reverse]; p < u_start_[reverse + 1]; ++p) {
      work[static_cast<std::size_t>(u_row_[static_cast<std::size_t>(p)])] -=
          static_cast<Rhs>(u_value_[static_cast<std::size_t>(p)]) *
          work[reverse];
    }
  }
  for (std::size_t column = 0; column < n; ++column) {
    x[static_cast<std::size_t>(col_perm_[column])] =
        static_cast<Rhs>(col_scale_[column]) * work[column];
  }
}

template <typename Scalar>
template <typename Rhs>
void SparseLU<Scalar>::solve_adjoint_as(const Rhs* rhs, Rhs* x) const {
  const std::size_t n = static_cast<std::size_t>(n_);
  std::vector<Rhs> work(n, Rhs{});
  if constexpr (std::is_same_v<Scalar, double>) {
    for (std::size_t column = 0; column < n; ++column) {
      work[column] = rhs[static_cast<std::size_t>(col_perm_[column])] /
                     static_cast<Rhs>(col_scale_[column]);
    }
    for (std::size_t column = 0; column < n; ++column) {
      Rhs value = work[column];
      for (std::int64_t p = u_start_[column]; p < u_start_[column + 1]; ++p) {
        value -= static_cast<Rhs>(u_value_[static_cast<std::size_t>(p)]) *
                 work[static_cast<std::size_t>(u_row_[static_cast<std::size_t>(p)])];
      }
      work[column] = value / static_cast<Rhs>(u_diag_[column]);
    }
    for (std::size_t reverse = n; reverse-- > 0;) {
      Rhs value = work[reverse];
      for (std::int64_t p = l_start_[reverse]; p < l_start_[reverse + 1]; ++p) {
        value -= static_cast<Rhs>(l_value_[static_cast<std::size_t>(p)]) *
                 work[static_cast<std::size_t>(l_row_[static_cast<std::size_t>(p)])];
      }
      work[reverse] = value;
    }
  } else {
    for (std::size_t column = 0; column < n; ++column) {
      work[column] = rhs[static_cast<std::size_t>(col_perm_[column])] /
                     static_cast<Rhs>(col_scale_[column]);
    }
    for (std::size_t column = 0; column < n; ++column) {
      Rhs value = work[column];
      for (std::int64_t p = u_start_[column]; p < u_start_[column + 1]; ++p) {
        value -= std::conj(static_cast<Rhs>(u_value_[static_cast<std::size_t>(p)])) *
                 work[static_cast<std::size_t>(u_row_[static_cast<std::size_t>(p)])];
      }
      work[column] = value / std::conj(static_cast<Rhs>(u_diag_[column]));
    }
    for (std::size_t reverse = n; reverse-- > 0;) {
      Rhs value = work[reverse];
      for (std::int64_t p = l_start_[reverse]; p < l_start_[reverse + 1]; ++p) {
        value -= std::conj(static_cast<Rhs>(l_value_[static_cast<std::size_t>(p)])) *
                 work[static_cast<std::size_t>(l_row_[static_cast<std::size_t>(p)])];
      }
      work[reverse] = value;
    }
  }
  for (std::size_t row = 0; row < n; ++row) {
    x[static_cast<std::size_t>(row_perm_[row])] =
        work[row] / static_cast<Rhs>(row_scale_[row]);
  }
}

template <typename Scalar>
void SparseLU<Scalar>::solve(const Scalar* rhs, Scalar* x) const {
  solve_as<Scalar>(rhs, x);
}

template <typename Scalar>
void SparseLU<Scalar>::solve_adjoint(const Scalar* rhs, Scalar* x) const {
  solve_adjoint_as<Scalar>(rhs, x);
}

template <typename Scalar>
void csr_matvec(const SparseMatrix& matrix, const Scalar* x, Scalar* y,
                bool transpose) {
  const std::size_t rows = static_cast<std::size_t>(matrix.rows);
  if (!transpose) {
    for (std::size_t row = 0; row < rows; ++row) {
      Scalar sum{};
      for (std::int64_t p = matrix.row_ptr[row]; p < matrix.row_ptr[row + 1]; ++p) {
        sum += static_cast<Scalar>(matrix.values[static_cast<std::size_t>(p)]) *
               x[static_cast<std::size_t>(matrix.col_ind[static_cast<std::size_t>(p)])];
      }
      y[row] = sum;
    }
  } else {
    std::fill(y, y + static_cast<std::size_t>(matrix.cols), Scalar{});
    for (std::size_t row = 0; row < rows; ++row) {
      for (std::int64_t p = matrix.row_ptr[row]; p < matrix.row_ptr[row + 1]; ++p) {
        y[static_cast<std::size_t>(matrix.col_ind[static_cast<std::size_t>(p)])] +=
            static_cast<Scalar>(matrix.values[static_cast<std::size_t>(p)]) * x[row];
      }
    }
  }
}

template class SparseLU<double>;
template class SparseLU<Complex>;
template void SparseLU<double>::solve_as<double>(const double*, double*) const;
template void SparseLU<double>::solve_as<Complex>(const Complex*, Complex*) const;
template void SparseLU<Complex>::solve_as<Complex>(const Complex*, Complex*) const;
template void SparseLU<double>::solve_adjoint_as<double>(const double*, double*) const;
template void SparseLU<double>::solve_adjoint_as<Complex>(const Complex*, Complex*) const;
template void SparseLU<Complex>::solve_adjoint_as<Complex>(const Complex*, Complex*) const;
template void csr_matvec<double>(const SparseMatrix&, const double*, double*, bool);
template void csr_matvec<Complex>(const SparseMatrix&, const Complex*, Complex*, bool);

}  // namespace gseigs::detail
