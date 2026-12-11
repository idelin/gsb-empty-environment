#include "gsb/svd.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <exception>
#include <limits>
#include <numeric>
#include <new>
#include <utility>
#include <vector>

namespace gsb {
namespace {

using Index = std::size_t;

constexpr double kEpsilon = std::numeric_limits<double>::epsilon();

struct Bidiagonal {
    std::vector<double> diagonal;
    std::vector<double> superdiagonal;
    std::vector<double> left_tau;
    std::vector<double> right_tau;
};

struct MatrixView {
    double* data = nullptr;
    Index rows = 0;
    Index cols = 0;
    Index stride = 0;

    [[nodiscard]] double& operator()(Index row, Index col) const noexcept {
        return data[row * stride + col];
    }
};

struct Rotation {
    Index first;
    Index second;
    double c;
    double s;
};

[[nodiscard]] double vector_norm(const double* values,
                                Index count,
                                Index stride) noexcept {
    double scale = 0.0;
    double sum_squares = 1.0;
    for (Index i = 0; i < count; ++i) {
        const double value = std::abs(values[i * stride]);
        if (value == 0.0) {
            continue;
        }
        if (scale < value) {
            const double ratio = scale / value;
            sum_squares = 1.0 + sum_squares * ratio * ratio;
            scale = value;
        } else {
            const double ratio = value / scale;
            sum_squares += ratio * ratio;
        }
    }
    return scale == 0.0 ? 0.0 : scale * std::sqrt(sum_squares);
}

bool make_householder(double& x0,
                      double* rest,
                      Index rest_count,
                      Index stride,
                      double& tau) noexcept {
    const double xnorm = vector_norm(rest, rest_count, stride);
    if (xnorm == 0.0) {
        tau = 0.0;
        return false;
    }

    const double hypotenuse = std::hypot(x0, xnorm);
    const double beta = std::signbit(x0) ? hypotenuse : -hypotenuse;
    const double denominator = x0 - beta;
    if (!std::isfinite(denominator) || denominator == 0.0) {
        tau = 0.0;
        return false;
    }

    const double inverse = 1.0 / denominator;
    for (Index i = 0; i < rest_count; ++i) {
        rest[i * stride] *= inverse;
    }
    tau = (beta - x0) / beta;
    x0 = beta;
    return true;
}

void apply_left_reflector(MatrixView matrix,
                          Index anchor,
                          double tau,
                          std::vector<double>& scratch) {
    if (tau == 0.0 || anchor + 1 >= matrix.rows) {
        return;
    }

    const Index first_col = anchor + 1;
    if (first_col >= matrix.cols) {
        return;
    }

    for (Index col = first_col; col < matrix.cols; ++col) {
        scratch[col] = 0.0;
    }
    for (Index row = anchor; row < matrix.rows; ++row) {
        const double reflector = row == anchor ? 1.0 : matrix(row, anchor);
        for (Index col = first_col; col < matrix.cols; ++col) {
            scratch[col] += reflector * matrix(row, col);
        }
    }
    for (Index row = anchor; row < matrix.rows; ++row) {
        const double reflector = row == anchor ? 1.0 : matrix(row, anchor);
        const double factor = tau * reflector;
        for (Index col = first_col; col < matrix.cols; ++col) {
            matrix(row, col) -= factor * scratch[col];
        }
    }
}

void apply_right_reflector(MatrixView matrix,
                           Index anchor,
                           double tau) noexcept {
    if (tau == 0.0 || anchor + 1 >= matrix.rows ||
        anchor + 1 >= matrix.cols) {
        return;
    }

    const Index first_col = anchor + 1;
    for (Index row = anchor + 1; row < matrix.rows; ++row) {
        double projection = matrix(row, first_col);
        for (Index col = first_col + 1; col < matrix.cols; ++col) {
            projection += matrix(row, col) * matrix(anchor, col);
        }
        const double factor = tau * projection;
        matrix(row, first_col) -= factor;
        for (Index col = first_col + 1; col < matrix.cols; ++col) {
            matrix(row, col) -= factor * matrix(anchor, col);
        }
    }
}

void bidiagonalize(MatrixView matrix,
                   Bidiagonal& bidiagonal,
                   std::vector<double>& scratch) {
    const Index limit = std::min(matrix.rows, matrix.cols);
    bidiagonal.diagonal.assign(limit, 0.0);
    bidiagonal.superdiagonal.assign(limit > 1 ? limit - 1 : 0, 0.0);
    bidiagonal.left_tau.assign(limit, 0.0);
    bidiagonal.right_tau.assign(limit, 0.0);

    for (Index k = 0; k < limit; ++k) {
        double x0 = matrix(k, k);
        const Index left_count = matrix.rows - k - 1;
        if (left_count > 0) {
            make_householder(x0,
                             &matrix(k + 1, k),
                             left_count,
                             matrix.stride,
                             bidiagonal.left_tau[k]);
            matrix(k, k) = x0;
        }

        bidiagonal.diagonal[k] = matrix(k, k);
        apply_left_reflector(matrix, k, bidiagonal.left_tau[k], scratch);

        if (k + 1 >= matrix.cols) {
            continue;
        }

        double right_x0 = matrix(k, k + 1);
        const Index right_count = matrix.cols - k - 2;
        if (right_count > 0) {
            make_householder(right_x0,
                             &matrix(k, k + 2),
                             right_count,
                             1,
                             bidiagonal.right_tau[k]);
            matrix(k, k + 1) = right_x0;
        } else {
            bidiagonal.right_tau[k] = 0.0;
            matrix(k, k + 1) = right_x0;
        }

        if (k < bidiagonal.superdiagonal.size()) {
            bidiagonal.superdiagonal[k] = matrix(k, k + 1);
        }
        apply_right_reflector(matrix, k, bidiagonal.right_tau[k]);
    }
}

void generate_vt(const MatrixView& reflectors,
                 const Bidiagonal& bidiagonal,
                 Index k,
                 Index n,
                 std::vector<double>& vt) {
    for (Index row_index = 0; row_index < k; ++row_index) {
        double* row = vt.data() + row_index * n;
        std::fill(row, row + n, 0.0);
        row[row_index] = 1.0;

        for (Index p = row_index; p > 0; --p) {
            const Index anchor = p - 1;
            const double tau = bidiagonal.right_tau[anchor];
            if (tau == 0.0) {
                continue;
            }

            const Index first_col = anchor + 1;
            double projection = row[first_col];
            for (Index col = first_col + 1; col < n; ++col) {
                projection += row[col] * reflectors(anchor, col);
            }
            const double factor = tau * projection;
            row[first_col] -= factor;
            for (Index col = first_col + 1; col < n; ++col) {
                row[col] -= factor * reflectors(anchor, col);
            }
        }
    }
}

void generate_u(const double* reflectors,
                Index m,
                Index n,
                Index k,
                const Bidiagonal& bidiagonal,
                MatrixView destination,
                std::vector<double>& temp) {
    temp.resize(m);

    for (Index column = k; column-- > 0;) {
        std::fill(temp.begin(), temp.end(), 0.0);
        temp[column] = 1.0;

        for (Index p = column + 1; p-- > 0;) {
            const double tau = bidiagonal.left_tau[p];
            if (tau == 0.0) {
                continue;
            }

            double projection = temp[p];
            for (Index row = p + 1; row < m; ++row) {
                projection += temp[row] * reflectors[row * n + p];
            }
            const double factor = tau * projection;
            temp[p] -= factor;
            for (Index row = p + 1; row < m; ++row) {
                temp[row] -= factor * reflectors[row * n + p];
            }
        }

        for (Index row = 0; row < m; ++row) {
            destination(row, column) = temp[row];
        }
    }
}

void apply_u_rotations(MatrixView u,
                       const std::vector<Rotation>& rotations,
                       std::vector<double>& row_buffer) {
    if (rotations.empty()) {
        return;
    }

    row_buffer.resize(u.cols);
    for (Index row = 0; row < u.rows; ++row) {
        double* row_data = u.data + row * u.stride;
        std::copy_n(row_data, u.cols, row_buffer.data());
        for (const Rotation& rotation : rotations) {
            const double x = row_buffer[rotation.first];
            const double y = row_buffer[rotation.second];
            row_buffer[rotation.first] = rotation.c * x + rotation.s * y;
            row_buffer[rotation.second] = rotation.c * y - rotation.s * x;
        }
        std::copy_n(row_buffer.data(), u.cols, row_data);
    }
}

void apply_row_rotations(MatrixView matrix,
                         const std::vector<Rotation>& rotations) {
    if (rotations.empty()) {
        return;
    }

    constexpr Index kColumnTile = 128;
    for (Index start = 0; start < matrix.cols; start += kColumnTile) {
        const Index end = std::min(matrix.cols, start + kColumnTile);
        for (const Rotation& rotation : rotations) {
            double* first_ptr =
                matrix.data + rotation.first * matrix.stride + start;
            double* second_ptr =
                matrix.data + rotation.second * matrix.stride + start;
            for (Index col = start; col < end; ++col) {
                const double x = *first_ptr;
                const double y = *second_ptr;
                *first_ptr++ = rotation.c * x + rotation.s * y;
                *second_ptr++ = rotation.c * y - rotation.s * x;
            }
        }
    }
}

[[nodiscard]] SvdStatus bidiagonal_svd(Bidiagonal& bidiagonal,
                                       MatrixView u,
                                       MatrixView vt,
                                       std::size_t max_iterations) {
    const Index k = bidiagonal.diagonal.size();
    if (k == 0) {
        return SvdStatus::ok;
    }

    double norm = 0.0;
    for (double value : bidiagonal.diagonal) {
        norm = std::max(norm, std::abs(value));
    }
    for (double value : bidiagonal.superdiagonal) {
        norm = std::max(norm, std::abs(value));
    }
    if (norm == 0.0) {
        return SvdStatus::ok;
    }

    const double tolerance = norm * kEpsilon;
    double* diagonal = bidiagonal.diagonal.data();
    double* superdiagonal = bidiagonal.superdiagonal.data();
    constexpr Index kRotationBatch = 4096;
    std::vector<Rotation> left_rotations;
    std::vector<Rotation> right_rotations;
    left_rotations.reserve(kRotationBatch);
    right_rotations.reserve(kRotationBatch);
    std::vector<double> row_buffer;

    const auto flush_rotations = [&]() {
        apply_u_rotations(u, left_rotations, row_buffer);
        apply_row_rotations(vt, right_rotations);
        left_rotations.clear();
        right_rotations.clear();
    };

    for (Index bottom = k; bottom-- > 0;) {
        std::size_t iteration = 0;
        for (;;) {
            bool chase_zero_diagonal = false;
            Index top = bottom;
            while (top > 0) {
                if (std::abs(superdiagonal[top - 1]) <= tolerance) {
                    break;
                }
                if (std::abs(diagonal[top - 1]) <= tolerance) {
                    chase_zero_diagonal = true;
                    break;
                }
                --top;
            }
            if (top == 0 && bottom > 0) {
                chase_zero_diagonal = true;
            }

            if (chase_zero_diagonal && top > 0) {
                double c = 0.0;
                double s = 1.0;
                for (Index i = top; i <= bottom; ++i) {
                    const double f = s * superdiagonal[i - 1];
                    superdiagonal[i - 1] = c * superdiagonal[i - 1];
                    if (std::abs(f) <= tolerance) {
                        break;
                    }
                    const double g = diagonal[i];
                    const double h = std::hypot(f, g);
                    diagonal[i] = h;
                    const double inverse = 1.0 / h;
                    c = g * inverse;
                    s = -f * inverse;
                    left_rotations.push_back({i - 1, i, c, s});
                }
            }

            const double z = diagonal[bottom];
            if (top == bottom) {
                if (z < 0.0) {
                    diagonal[bottom] = -z;
                    right_rotations.push_back(
                        {bottom, bottom, -1.0, 0.0});
                }
                break;
            }

            if (++iteration > max_iterations) {
                return SvdStatus::did_not_converge;
            }

            double x = diagonal[top];
            const Index previous = bottom - 1;
            const double y = diagonal[previous];
            const double g =
                bottom >= 2 ? superdiagonal[bottom - 2] : 0.0;
            const double h = superdiagonal[bottom - 1];

            double f = ((y - z) * (y + z) + (g - h) * (g + h)) /
                       (2.0 * h * y);
            const double hypotenuse = std::hypot(f, 1.0);
            f = ((x - z) * (x + z) +
                 h * ((y / (f + std::copysign(hypotenuse, f))) - h)) /
                x;

            double c = 1.0;
            double s = 1.0;
            for (Index j = top; j <= bottom - 1; ++j) {
                const Index i = j + 1;
                double g_value = superdiagonal[i - 1];
                double y_value = diagonal[i];
                const double h_value = s * g_value;
                g_value = c * g_value;
                const double z_value = std::hypot(f, h_value);
                if (j > 0) {
                    superdiagonal[j - 1] = z_value;
                }
                if (z_value != 0.0) {
                    c = f / z_value;
                    s = h_value / z_value;
                }
                f = x * c + g_value * s;
                g_value = g_value * c - x * s;
                const double rotated_y = y_value * s;
                y_value = y_value * c;
                const double rotated_g = g_value;

                right_rotations.push_back({j, i, c, s});

                const double next_z = std::hypot(f, rotated_y);
                diagonal[j] = next_z;
                if (next_z != 0.0) {
                    const double inverse = 1.0 / next_z;
                    c = f * inverse;
                    s = rotated_y * inverse;
                }
                f = c * rotated_g + s * y_value;
                x = c * y_value - s * rotated_g;

                left_rotations.push_back({j, i, c, s});
            }

            if (top > 0) {
                superdiagonal[top - 1] = 0.0;
            }
            if (bottom > 0) {
                superdiagonal[bottom - 1] = f;
            }
            diagonal[bottom] = x;

            if (left_rotations.size() >= kRotationBatch ||
                right_rotations.size() >= kRotationBatch) {
                flush_rotations();
            }
        }
    }

    flush_rotations();
    return SvdStatus::ok;
}

template <typename T>
void permute_columns(MatrixView matrix,
                     const std::vector<T>& permutation,
                     std::vector<double>& temporary,
                     std::vector<unsigned char>& visited) {
    const Index count = permutation.size();
    temporary.resize(matrix.rows);
    visited.assign(count, 0);

    for (Index start = 0; start < count; ++start) {
        if (visited[start]) {
            continue;
        }
        for (Index row = 0; row < matrix.rows; ++row) {
            temporary[row] = matrix(row, start);
        }

        Index current = start;
        for (;;) {
            visited[current] = 1;
            const Index next = static_cast<Index>(permutation[current]);
            if (next == start) {
                for (Index row = 0; row < matrix.rows; ++row) {
                    matrix(row, current) = temporary[row];
                }
                break;
            }
            for (Index row = 0; row < matrix.rows; ++row) {
                matrix(row, current) = matrix(row, next);
            }
            current = next;
        }
    }
}

void permute_rows(MatrixView matrix,
                  const std::vector<Index>& permutation,
                  std::vector<double>& temporary,
                  std::vector<unsigned char>& visited) {
    const Index count = permutation.size();
    temporary.resize(matrix.cols);
    visited.assign(count, 0);

    for (Index start = 0; start < count; ++start) {
        if (visited[start]) {
            continue;
        }
        std::copy_n(matrix.data + start * matrix.stride,
                    matrix.cols,
                    temporary.data());

        Index current = start;
        for (;;) {
            visited[current] = 1;
            const Index next = permutation[current];
            if (next == start) {
                std::copy_n(temporary.data(),
                            matrix.cols,
                            matrix.data + current * matrix.stride);
                break;
            }
            std::copy_n(matrix.data + next * matrix.stride,
                        matrix.cols,
                        matrix.data + current * matrix.stride);
            current = next;
        }
    }
}

void sort_singular_values(std::vector<double>& singular_values,
                          MatrixView u,
                          MatrixView vt) {
    const Index count = singular_values.size();
    std::vector<Index> order(count);
    std::iota(order.begin(), order.end(), Index{0});
    std::stable_sort(order.begin(), order.end(), [&](Index left, Index right) {
        return singular_values[left] > singular_values[right];
    });

    std::vector<double> values(count);
    for (Index i = 0; i < count; ++i) {
        values[i] = singular_values[order[i]];
    }
    singular_values.swap(values);

    std::vector<double> temporary;
    std::vector<unsigned char> visited;
    permute_columns(u, order, temporary, visited);
    permute_rows(vt, order, temporary, visited);
}

[[nodiscard]] bool all_finite(const std::vector<double>& values) noexcept {
    for (double value : values) {
        if (!std::isfinite(value)) {
            return false;
        }
    }
    return true;
}

void set_error(SvdResult& result, SvdStatus status) noexcept {
    result.status = status;
    result.singular_values.clear();
    result.u.clear();
    result.vt.clear();
    result.solution.clear();
}

void compute_solution(const SvdResult& result,
                      const std::vector<double>& rhs,
                      Index rhs_columns,
                      Index retained_singular_values,
                      std::vector<double>& solution) {
    const Index m = result.m;
    const Index n = result.n;
    const Index k = result.k;
    solution.assign(n * rhs_columns, 0.0);
    if (rhs.empty() || rhs_columns == 0 || retained_singular_values == 0) {
        return;
    }

    std::vector<double> coefficients(rhs_columns);
    const Index count = std::min(k, retained_singular_values);
    for (Index singular = 0; singular < count; ++singular) {
        const double value = result.singular_values[singular];
        if (!(value > 0.0)) {
            break;
        }

        std::fill(coefficients.begin(), coefficients.end(), 0.0);
        for (Index row = 0; row < m; ++row) {
            const double left = result.u[row * k + singular];
            const double* rhs_row = rhs.data() + row * rhs_columns;
            for (Index col = 0; col < rhs_columns; ++col) {
                coefficients[col] += left * rhs_row[col];
            }
        }

        const double inverse_singular = 1.0 / value;
        for (Index col = 0; col < rhs_columns; ++col) {
            coefficients[col] *= inverse_singular;
        }

        const double* right_row = result.vt.data() + singular * n;
        for (Index col = 0; col < n; ++col) {
            const double right = right_row[col];
            if (right == 0.0) {
                continue;
            }
            double* solution_row = solution.data() + col * rhs_columns;
            for (Index rhs_index = 0; rhs_index < rhs_columns; ++rhs_index) {
                solution_row[rhs_index] += right * coefficients[rhs_index];
            }
        }
    }
}

[[nodiscard]] SvdResult decompose(std::vector<double> a,
                                  Index m,
                                  Index n,
                                  std::vector<double> rhs,
                                  Index rhs_columns,
                                  const SvdOptions& options) {
    SvdResult result;
    result.m = m;
    result.n = n;

    if (m == 0 || n == 0 ||
        m > std::numeric_limits<Index>::max() / n) {
        set_error(result, SvdStatus::invalid_dimensions);
        return result;
    }
    const Index k = std::min(m, n);
    result.k = k;
    result.rhs_columns = rhs_columns;

    if (a.size() != m * n) {
        set_error(result, SvdStatus::invalid_dimensions);
        return result;
    }
    if (rhs.size() != m * rhs_columns) {
        set_error(result, SvdStatus::invalid_dimensions);
        return result;
    }
    if (!std::isfinite(options.threshold) || options.threshold < 0.0) {
        set_error(result, SvdStatus::invalid_threshold);
        return result;
    }
    if (!all_finite(a) || !all_finite(rhs)) {
        set_error(result, SvdStatus::non_finite_input);
        return result;
    }

    if (m < n) {
        std::vector<double> transposed(n * m);
        for (Index row = 0; row < m; ++row) {
            for (Index col = 0; col < n; ++col) {
                transposed[col * m + row] = a[row * n + col];
            }
        }

        SvdResult tall = decompose(std::move(transposed),
                                   n,
                                   m,
                                   {},
                                   0,
                                   options);
        if (!tall.ok()) {
            result.status = tall.status;
            return result;
        }

        for (Index row = 0; row < m; ++row) {
            for (Index col = 0; col < n; ++col) {
                a[row * n + col] = tall.u[col * m + row];
            }
        }
        for (Index row = 0; row < m; ++row) {
            for (Index col = row + 1; col < m; ++col) {
                std::swap(tall.vt[row * m + col],
                          tall.vt[col * m + row]);
            }
        }

        result.m = m;
        result.n = n;
        result.k = m;
        result.rank = tall.rank;
        result.rhs_columns = rhs_columns;
        result.singular_values = std::move(tall.singular_values);
        result.u = std::move(tall.vt);
        result.vt = std::move(a);
        compute_solution(result, rhs, rhs_columns, result.rank,
                         result.solution);
        return result;
    }

    double scale = 0.0;
    for (double value : a) {
        scale = std::max(scale, std::abs(value));
    }

    if (scale == 0.0) {
        result.singular_values.assign(k, 0.0);
        result.vt.assign(k * n, 0.0);
        for (Index i = 0; i < k; ++i) {
            result.vt[i * n + i] = 1.0;
        }
        if (m >= n) {
            std::fill(a.begin(), a.end(), 0.0);
            for (Index i = 0; i < k; ++i) {
                a[i * n + i] = 1.0;
            }
            result.u = std::move(a);
        } else {
            result.u.assign(m * m, 0.0);
            for (Index i = 0; i < m; ++i) {
                result.u[i * m + i] = 1.0;
            }
        }
        compute_solution(result, rhs, rhs_columns, 0, result.solution);
        return result;
    }

    const double inverse_scale = 1.0 / scale;
    for (double& value : a) {
        value *= inverse_scale;
    }

    MatrixView matrix{a.data(), m, n, n};
    Bidiagonal bidiagonal;
    std::vector<double> scratch(n);
    bidiagonalize(matrix, bidiagonal, scratch);

    std::vector<double> vt(k * n, 0.0);
    generate_vt(matrix, bidiagonal, k, n, vt);

    std::vector<double> temp;
    MatrixView u_view{a.data(), m, k, n};
    generate_u(a.data(), m, n, k, bidiagonal, u_view, temp);
    MatrixView vt_view{vt.data(), k, n, n};

    const std::size_t max_iterations =
        std::max<std::size_t>(1, options.max_qr_iterations);
    const SvdStatus svd_status =
        bidiagonal_svd(bidiagonal, u_view, vt_view, max_iterations);
    if (svd_status != SvdStatus::ok) {
        set_error(result, svd_status);
        return result;
    }

    sort_singular_values(bidiagonal.diagonal, u_view, vt_view);
    for (double& value : bidiagonal.diagonal) {
        value *= scale;
    }

    result.singular_values = std::move(bidiagonal.diagonal);
    result.vt = std::move(vt);
    result.u = std::move(a);

    double maximum_singular = 0.0;
    for (double value : result.singular_values) {
        maximum_singular = std::max(maximum_singular, value);
    }
    const double normalized_maximum = maximum_singular * inverse_scale;
    const double normalized_floor = kEpsilon * normalized_maximum;
    double normalized_cutoff = options.threshold * inverse_scale;
    if (!std::isfinite(normalized_cutoff)) {
        normalized_cutoff = std::numeric_limits<double>::infinity();
    }
    normalized_cutoff = std::max(normalized_cutoff, normalized_floor);

    result.rank = 0;
    for (double value : result.singular_values) {
        if (value / scale > normalized_cutoff) {
            ++result.rank;
        }
    }

    compute_solution(result, rhs, rhs_columns, result.rank, result.solution);
    return result;
}

} // namespace

const char* status_message(SvdStatus status) noexcept {
    switch (status) {
    case SvdStatus::ok:
        return "success";
    case SvdStatus::invalid_dimensions:
        return "invalid dimensions or matrix/right-hand-side size";
    case SvdStatus::non_finite_input:
        return "matrix or right-hand side contains NaN or infinity";
    case SvdStatus::invalid_threshold:
        return "threshold must be finite and nonnegative";
    case SvdStatus::allocation_failed:
        return "memory allocation failed";
    case SvdStatus::did_not_converge:
        return "implicit QR iteration did not converge";
    case SvdStatus::internal_error:
        return "internal numerical error";
    }
    return "unknown status";
}

SvdResult svd(std::vector<double> a,
              std::size_t rows,
              std::size_t cols,
              const SvdOptions& options) {
    try {
        return decompose(std::move(a), rows, cols, {}, 0, options);
    } catch (const std::bad_alloc&) {
        SvdResult result;
        result.m = rows;
        result.n = cols;
        set_error(result, SvdStatus::allocation_failed);
        return result;
    } catch (const std::exception&) {
        SvdResult result;
        result.m = rows;
        result.n = cols;
        set_error(result, SvdStatus::internal_error);
        return result;
    }
}

SvdResult svd_solve(std::vector<double> a,
                    std::size_t rows,
                    std::size_t cols,
                    std::vector<double> b,
                    std::size_t rhs_columns,
                    double threshold,
                    const SvdOptions& options) {
    SvdOptions adjusted = options;
    adjusted.threshold = threshold;
    return svd_solve(std::move(a),
                     rows,
                     cols,
                     std::move(b),
                     rhs_columns,
                     adjusted);
}

SvdResult svd_solve(std::vector<double> a,
                    std::size_t rows,
                    std::size_t cols,
                    std::vector<double> b,
                    std::size_t rhs_columns,
                    const SvdOptions& options) {
    try {
        return decompose(std::move(a),
                         rows,
                         cols,
                         std::move(b),
                         rhs_columns,
                         options);
    } catch (const std::bad_alloc&) {
        SvdResult result;
        result.m = rows;
        result.n = cols;
        set_error(result, SvdStatus::allocation_failed);
        return result;
    } catch (const std::exception&) {
        SvdResult result;
        result.m = rows;
        result.n = cols;
        set_error(result, SvdStatus::internal_error);
        return result;
    }
}

} // namespace gsb
