#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <vector>

namespace nufft {

inline constexpr double kPi = 3.141592653589793238462643383279502884;
inline constexpr double kTwoPi = 2.0 * kPi;
inline constexpr int kMaxKernelHalfWidth = 20;
inline constexpr int kMaxStencil = 2 * kMaxKernelHalfWidth + 1;

using Complex = std::complex<double>;

enum class Status : int {
  Ok = 0,
  InvalidArgument = 1,
  CapacityExceeded = 2,
  NonFiniteInput = 3,
  Unsupported = 4
};

inline const char* status_name(Status status) {
  switch (status) {
    case Status::Ok: return "Ok";
    case Status::InvalidArgument: return "InvalidArgument";
    case Status::CapacityExceeded: return "CapacityExceeded";
    case Status::NonFiniteInput: return "NonFiniteInput";
    case Status::Unsupported: return "Unsupported";
  }
  return "Unknown";
}

enum class Sign : int { Negative = -1, Positive = +1 };

inline double fold_periodic(double coordinate) {
  double folded = std::fmod(coordinate, kTwoPi);
  if (folded < 0.0) folded += kTwoPi;
  if (folded >= kTwoPi) folded = 0.0;
  return folded;
}

inline int next_power_of_two(int value) {
  int result = 1;
  while (result < value) {
    if (result > (1 << 28)) return -1;
    result <<= 1;
  }
  return result;
}

inline int choose_kernel_halfwidth(double tolerance) {
  if (tolerance <= 0.0) return 12;
  if (tolerance <= 1.0e-14) return 12;
  if (tolerance <= 1.0e-12) return 9;
  if (tolerance <= 1.0e-10) return 8;
  if (tolerance <= 1.0e-9) return 7;
  if (tolerance <= 1.0e-7) return 6;
  if (tolerance <= 1.0e-4) return 4;
  return 3;
}

inline double bessel_i0(double x) {
  const double y = x * x / 4.0;
  double term = 1.0;
  double sum = 1.0;
  for (int k = 1; k < 96; ++k) {
    term *= y / (static_cast<double>(k) * static_cast<double>(k));
    sum += term;
    if (term <= 1.0e-18 * std::max(1.0, std::abs(sum))) break;
  }
  return sum;
}

inline double kaiser_bessel_weight(double offset, int halfwidth, double beta, double inverse_i0_beta) {
  const double normalized = offset / static_cast<double>(halfwidth);
  if (std::abs(normalized) >= 1.0) return 0.0;
  const double semicircle = std::sqrt(std::max(0.0, 1.0 - normalized * normalized));
  return bessel_i0(beta * semicircle) * inverse_i0_beta;
}

inline double inverse_kernel_fourier(double normalized_frequency, int halfwidth, double beta,
                                     double inverse_i0_beta) {
  const long double xi = static_cast<long double>(normalized_frequency);
  const long double m = static_cast<long double>(halfwidth);
  const long double b = static_cast<long double>(beta);
  const long double angular = 2.0L * kPi * m * xi;
  long double special;
  if (b * b >= angular * angular) {
    const long double root = std::sqrt(b * b - angular * angular);
    special = 2.0L * std::sinhl(root) / root;
  } else {
    const long double root = std::sqrt(angular * angular - b * b);
    special = 2.0L * std::sinl(root) / root;
  }
  const long double phi = m * static_cast<long double>(inverse_i0_beta) * special;
  return static_cast<double>(1.0L / phi);
}

class Radix2Fft {
 public:
  Radix2Fft() = default;
  explicit Radix2Fft(int length) { initialize(length); }

  void initialize(int length) {
    length_ = length;
    bits_ = 0;
    while ((1 << bits_) < length_) ++bits_;
    reversal_.resize(static_cast<std::size_t>(length_));
    for (int i = 0; i < length_; ++i) {
      int reversed = 0;
      for (int bit = 0; bit < bits_; ++bit) reversed = (reversed << 1) | ((i >> bit) & 1);
      reversal_[i] = reversed;
    }
    roots_.resize(static_cast<std::size_t>(length_ / 2));
    for (int j = 0; j < length_ / 2; ++j) {
      const double angle = -kTwoPi * static_cast<double>(j) / static_cast<double>(length_);
      roots_[j] = Complex(std::cos(angle), std::sin(angle));
    }
  }

  void transform(Complex* data, int stride, int sign, int length = -1) const {
    const int n = length > 0 ? length : length_;
    int actual_bits = 0;
    while ((1 << actual_bits) < n) ++actual_bits;
    const int shift = bits_ - actual_bits;

    for (int i = 0; i < n; ++i) {
      const int reversed = reversal_[i] >> shift;
      if (i < reversed) std::swap(data[static_cast<std::size_t>(i) * stride],
                                  data[static_cast<std::size_t>(reversed) * stride]);
    }

    for (int stage_length = 2; stage_length <= n; stage_length <<= 1) {
      const int half = stage_length >> 1;
      const int root_step = length_ / stage_length;
      for (int base = 0; base < n; base += stage_length) {
        for (int j = 0; j < half; ++j) {
          Complex root = roots_[static_cast<std::size_t>(j) * root_step];
          if (sign > 0) root = std::conj(root);
          Complex& left = data[static_cast<std::size_t>(base + j) * stride];
          Complex& right = data[static_cast<std::size_t>(base + j + half) * stride];
          const Complex left_value = left;
          const Complex right_value = right * root;
          left = left_value + right_value;
          right = left_value - right_value;
        }
      }
    }
  }

  int length() const { return length_; }

 private:
  int length_ = 0;
  int bits_ = 0;
  std::vector<int> reversal_;
  std::vector<Complex> roots_;
};

struct Stencil {
  std::array<double, 3> folded{};
  std::array<std::array<double, kMaxStencil>, 3> weight{};
  std::array<std::array<int, kMaxStencil>, 3> index{};
};

struct CoreBuffers {
  int dim = 1;
  int halfwidth = 8;
  double beta = 32.0;
  double inverse_i0_beta = 1.0;
  std::array<Radix2Fft, 3> fft;
  std::array<std::vector<double>, 3> deconvolution;
  std::vector<Complex> grid;
};

inline std::size_t linear_index(const std::array<int, 3>& coordinates,
                                const std::array<int, 3>& shape, int dim) {
  std::size_t result = static_cast<std::size_t>(coordinates[0]);
  for (int d = 1; d < dim; ++d) result = result * static_cast<std::size_t>(shape[d]) + coordinates[d];
  return result;
}

inline std::size_t product_shape(const std::array<int, 3>& shape, int dim) {
  std::size_t result = 1;
  for (int d = 0; d < dim; ++d) result *= static_cast<std::size_t>(shape[d]);
  return result;
}

inline void unflatten_index(std::size_t linear, const std::array<int, 3>& shape, int dim,
                             std::array<int, 3>& coordinates) {
  for (int d = dim - 1; d >= 0; --d) {
    coordinates[d] = static_cast<int>(linear % static_cast<std::size_t>(shape[d]));
    linear /= static_cast<std::size_t>(shape[d]);
  }
}

inline void build_stencil(const double* coordinates, std::size_t point, int dim,
                          const std::array<int, 3>& grid_shape, int halfwidth, double beta,
                          double inverse_i0_beta, Stencil& stencil) {
  for (int d = 0; d < dim; ++d) {
    const double coordinate = coordinates[point * static_cast<std::size_t>(dim) + d];
    const double folded = fold_periodic(coordinate);
    stencil.folded[d] = folded;
    const double position = folded * static_cast<double>(grid_shape[d]) / kTwoPi;
    const long base = std::lround(position);
    const double delta = position - static_cast<double>(base);
    for (int offset = -halfwidth; offset <= halfwidth; ++offset) {
      const int slot = offset + halfwidth;
      const double kernel_offset = static_cast<double>(offset) - delta;
      stencil.weight[d][slot] =
          kaiser_bessel_weight(kernel_offset, halfwidth, beta, inverse_i0_beta);
      long wrapped = base + static_cast<long>(offset);
      wrapped %= grid_shape[d];
      if (wrapped < 0) wrapped += grid_shape[d];
      stencil.index[d][slot] = static_cast<int>(wrapped);
    }
  }
}

inline void scatter_stencil(Complex* grid, const Stencil& stencil, int dim, int halfwidth,
                            const std::array<int, 3>& grid_shape, Complex strength) {
  const int count = 2 * halfwidth + 1;
  if (dim == 1) {
    for (int slot = 0; slot < count; ++slot) {
      grid[stencil.index[0][slot]] += strength * stencil.weight[0][slot];
    }
  } else if (dim == 2) {
    for (int a = 0; a < count; ++a) {
      const Complex scaled = strength * stencil.weight[0][a];
      const std::size_t row = static_cast<std::size_t>(stencil.index[0][a]) * grid_shape[1];
      for (int b = 0; b < count; ++b) {
        grid[row + static_cast<std::size_t>(stencil.index[1][b])] +=
            scaled * stencil.weight[1][b];
      }
    }
  } else {
    for (int a = 0; a < count; ++a) {
      const Complex scaled_x = strength * stencil.weight[0][a];
      const std::size_t plane =
          static_cast<std::size_t>(stencil.index[0][a]) * grid_shape[1] * grid_shape[2];
      for (int b = 0; b < count; ++b) {
        const Complex scaled_xy = scaled_x * stencil.weight[1][b];
        const std::size_t row = plane + static_cast<std::size_t>(stencil.index[1][b]) * grid_shape[2];
        for (int c = 0; c < count; ++c) {
          grid[row + static_cast<std::size_t>(stencil.index[2][c])] +=
              scaled_xy * stencil.weight[2][c];
        }
      }
    }
  }
}

inline Complex gather_stencil(const Complex* grid, const Stencil& stencil, int dim, int halfwidth,
                              const std::array<int, 3>& grid_shape) {
  const int count = 2 * halfwidth + 1;
  Complex result{0.0, 0.0};
  if (dim == 1) {
    for (int slot = 0; slot < count; ++slot) {
      result += grid[stencil.index[0][slot]] * stencil.weight[0][slot];
    }
  } else if (dim == 2) {
    for (int a = 0; a < count; ++a) {
      Complex row_sum{0.0, 0.0};
      const std::size_t row = static_cast<std::size_t>(stencil.index[0][a]) * grid_shape[1];
      for (int b = 0; b < count; ++b) {
        row_sum += grid[row + static_cast<std::size_t>(stencil.index[1][b])] *
                   stencil.weight[1][b];
      }
      result += row_sum * stencil.weight[0][a];
    }
  } else {
    for (int a = 0; a < count; ++a) {
      Complex plane_sum{0.0, 0.0};
      const std::size_t plane =
          static_cast<std::size_t>(stencil.index[0][a]) * grid_shape[1] * grid_shape[2];
      for (int b = 0; b < count; ++b) {
        Complex row_sum{0.0, 0.0};
        const std::size_t row =
            plane + static_cast<std::size_t>(stencil.index[1][b]) * grid_shape[2];
        for (int c = 0; c < count; ++c) {
          row_sum += grid[row + static_cast<std::size_t>(stencil.index[2][c])] *
                     stencil.weight[2][c];
        }
        plane_sum += row_sum * stencil.weight[1][b];
      }
      result += plane_sum * stencil.weight[0][a];
    }
  }
  return result;
}

inline void transform_grid(CoreBuffers& core, const std::array<int, 3>& grid_shape, Sign sign) {
  const int dim = core.dim;
  const int sign_value = static_cast<int>(sign);
  if (dim == 1) {
    core.fft[0].transform(core.grid.data(), 1, sign_value, grid_shape[0]);
  } else if (dim == 2) {
    for (int fast = 0; fast < grid_shape[1]; ++fast) {
      core.fft[0].transform(core.grid.data() + fast, grid_shape[1], sign_value, grid_shape[0]);
    }
    for (int outer = 0; outer < grid_shape[0]; ++outer) {
      Complex* row = core.grid.data() + static_cast<std::size_t>(outer) * grid_shape[1];
      core.fft[1].transform(row, 1, sign_value, grid_shape[1]);
    }
  } else {
    for (int middle = 0; middle < grid_shape[1]; ++middle) {
      for (int fast = 0; fast < grid_shape[2]; ++fast) {
        Complex* line = core.grid.data() +
                       (static_cast<std::size_t>(middle) * grid_shape[2] + fast);
        core.fft[0].transform(line, grid_shape[1] * grid_shape[2], sign_value, grid_shape[0]);
      }
    }
    for (int outer = 0; outer < grid_shape[0]; ++outer) {
      for (int fast = 0; fast < grid_shape[2]; ++fast) {
        Complex* line = core.grid.data() +
                        (static_cast<std::size_t>(outer) * grid_shape[1] * grid_shape[2] + fast);
        core.fft[1].transform(line, grid_shape[2], sign_value, grid_shape[1]);
      }
    }
    for (int outer = 0; outer < grid_shape[0]; ++outer) {
      for (int middle = 0; middle < grid_shape[1]; ++middle) {
        Complex* row = core.grid.data() +
                       (static_cast<std::size_t>(outer) * grid_shape[1] + middle) * grid_shape[2];
        core.fft[2].transform(row, 1, sign_value, grid_shape[2]);
      }
    }
  }
}

inline Status analyze_core(CoreBuffers& core, std::span<const double> coordinates,
                           std::span<const Complex> values, std::span<Complex> output, int dim,
                           const std::array<int, 3>& mode_shape,
                           const std::array<int, 3>& mode_first,
                           const std::array<int, 3>& grid_shape, Sign sign) {
  const std::size_t point_count = coordinates.size() / static_cast<std::size_t>(dim);
  const std::size_t mode_count = product_shape(mode_shape, dim);
  const std::size_t grid_count = product_shape(grid_shape, dim);
  if (coordinates.size() != point_count * static_cast<std::size_t>(dim) || values.size() != point_count ||
      output.size() != mode_count || core.grid.size() < grid_count) {
    return Status::InvalidArgument;
  }
  std::fill(core.grid.begin(), core.grid.begin() + grid_count, Complex{0.0, 0.0});

  Stencil stencil;
  const int sign_value = static_cast<int>(sign);
  for (std::size_t point = 0; point < point_count; ++point) {
    build_stencil(coordinates.data(), point, dim, grid_shape, core.halfwidth, core.beta,
                  core.inverse_i0_beta, stencil);
    Complex strength = values[point];
    long double modulation_phase = 0.0L;
    for (int d = 0; d < dim; ++d) {
      const int centered_shift = mode_first[d] + mode_shape[d] / 2;
      modulation_phase += static_cast<long double>(sign_value) *
                          static_cast<long double>(centered_shift) *
                          static_cast<long double>(stencil.folded[d]);
    }
    if (modulation_phase != 0.0) {
      strength *= Complex(static_cast<double>(std::cosl(modulation_phase)),
                          static_cast<double>(std::sinl(modulation_phase)));
    }
    scatter_stencil(core.grid.data(), stencil, dim, core.halfwidth, grid_shape, strength);
  }

  transform_grid(core, grid_shape, sign);

  std::array<int, 3> mode_coordinate{};
  std::array<int, 3> grid_coordinate{};
  for (std::size_t linear = 0; linear < mode_count; ++linear) {
    unflatten_index(linear, mode_shape, dim, mode_coordinate);
    double compensation = 1.0;
    std::size_t grid_linear = 0;
    for (int d = 0; d < dim; ++d) {
      const int centered = mode_coordinate[d] - mode_shape[d] / 2;
      int bin = centered < 0 ? grid_shape[d] + centered : centered;
      grid_coordinate[d] = bin;
      compensation *= core.deconvolution[d][mode_coordinate[d]];
    }
    grid_linear = linear_index(grid_coordinate, grid_shape, dim);
    output[linear] = core.grid[grid_linear] * compensation;
  }
  return Status::Ok;
}

inline Status synthesize_core(CoreBuffers& core, std::span<const Complex> spectrum,
                              std::span<Complex> output, std::span<const double> coordinates,
                              int dim, const std::array<int, 3>& mode_shape,
                              const std::array<int, 3>& mode_first,
                              const std::array<int, 3>& grid_shape, Sign sign) {
  const std::size_t point_count = coordinates.size() / static_cast<std::size_t>(dim);
  const std::size_t mode_count = product_shape(mode_shape, dim);
  const std::size_t grid_count = product_shape(grid_shape, dim);
  if (coordinates.size() != point_count * static_cast<std::size_t>(dim) || output.size() != point_count ||
      spectrum.size() != mode_count || core.grid.size() < grid_count) {
    return Status::InvalidArgument;
  }
  std::fill(core.grid.begin(), core.grid.begin() + grid_count, Complex{0.0, 0.0});

  std::array<int, 3> mode_coordinate{};
  std::array<int, 3> grid_coordinate{};
  for (std::size_t linear = 0; linear < mode_count; ++linear) {
    unflatten_index(linear, mode_shape, dim, mode_coordinate);
    double compensation = 1.0;
    for (int d = 0; d < dim; ++d) {
      const int centered = mode_coordinate[d] - mode_shape[d] / 2;
      grid_coordinate[d] = centered < 0 ? grid_shape[d] + centered : centered;
      compensation *= core.deconvolution[d][mode_coordinate[d]];
    }
    const std::size_t grid_linear = linear_index(grid_coordinate, grid_shape, dim);
    core.grid[grid_linear] = spectrum[linear] * compensation;
  }

  transform_grid(core, grid_shape, sign);

  Stencil stencil;
  const int sign_value = static_cast<int>(sign);
  for (std::size_t point = 0; point < point_count; ++point) {
    build_stencil(coordinates.data(), point, dim, grid_shape, core.halfwidth, core.beta,
                  core.inverse_i0_beta, stencil);
    Complex value = gather_stencil(core.grid.data(), stencil, dim, core.halfwidth, grid_shape);
    long double modulation_phase = 0.0L;
    for (int d = 0; d < dim; ++d) {
      const int centered_shift = mode_first[d] + mode_shape[d] / 2;
      modulation_phase += static_cast<long double>(sign_value) *
                          static_cast<long double>(centered_shift) *
                          static_cast<long double>(stencil.folded[d]);
    }
    if (modulation_phase != 0.0) {
      value *= Complex(static_cast<double>(std::cosl(modulation_phase)),
                       static_cast<double>(std::sinl(modulation_phase)));
    }
    output[point] = value;
  }
  return Status::Ok;
}

struct PlanConfig {
  int dim = 2;
  std::array<int, 3> modes{1000, 1000, 1};
  std::size_t max_points = 1'000'000;
  double tolerance = 1.0e-13;
  int halfwidth = 0;
  double beta_ratio = 4.0;
  double oversampling = 2.0;
  bool centered_modes = true;
  std::array<int, 3> mode_first{};
};

class NufftPlan {
 public:
  explicit NufftPlan(const PlanConfig& config) : config_(config) {
    if (config_.dim < 1 || config_.dim > 3) throw std::invalid_argument("dim must be 1, 2, or 3");
    if (config_.max_points == 0) throw std::invalid_argument("max_points must be positive");
    if (config_.tolerance <= 0.0 || config_.tolerance >= 1.0) throw std::invalid_argument("bad tolerance");
    if (!(config_.beta_ratio > 0.0 && config_.beta_ratio < 20.0)) throw std::invalid_argument("bad beta_ratio");
    if (!(config_.oversampling >= 1.0 && config_.oversampling <= 8.0)) throw std::invalid_argument("bad oversampling");

    core_.dim = config_.dim;
    core_.halfwidth = config_.halfwidth > 0 ? config_.halfwidth : choose_kernel_halfwidth(config_.tolerance);
    if (core_.halfwidth < 1 || core_.halfwidth > kMaxKernelHalfWidth)
      throw std::invalid_argument("kernel halfwidth out of range");
    core_.beta = config_.beta_ratio * static_cast<double>(core_.halfwidth);
    if (core_.beta > 96.0) throw std::invalid_argument("kernel shape parameter is too large");
    core_.inverse_i0_beta = 1.0 / bessel_i0(core_.beta);

    for (int d = 0; d < 3; ++d) {
      mode_shape_[d] = d < config_.dim ? config_.modes[d] : 1;
      if (mode_shape_[d] <= 0) throw std::invalid_argument("mode dimensions must be positive");
      if (config_.centered_modes) mode_first_[d] = -mode_shape_[d] / 2;
      else mode_first_[d] = config_.mode_first[d];
      const int requested = static_cast<int>(std::ceil(config_.oversampling * mode_shape_[d]));
      const int minimum = mode_shape_[d] + 2 * core_.halfwidth + 8;
      grid_shape_[d] = next_power_of_two(std::max(requested, minimum));
      if (grid_shape_[d] <= 0) throw std::invalid_argument("grid dimension too large");
      core_.fft[d].initialize(grid_shape_[d]);
      core_.deconvolution[d].resize(static_cast<std::size_t>(mode_shape_[d]));
      for (int i = 0; i < mode_shape_[d]; ++i) {
        const int centered = i - mode_shape_[d] / 2;
        core_.deconvolution[d][i] = inverse_kernel_fourier(
            static_cast<double>(centered) / static_cast<double>(grid_shape_[d]),
            core_.halfwidth, core_.beta, core_.inverse_i0_beta);
      }
    }
    mode_count_ = product_shape(mode_shape_, config_.dim);
    grid_count_ = product_shape(grid_shape_, config_.dim);
    if (grid_count_ > 120'000'000ULL) throw std::invalid_argument("internal grid exceeds supported capacity");
    core_.grid.resize(grid_count_);
  }

  Status type1(std::span<const double> coordinates, std::span<const Complex> values,
               std::span<Complex> output, Sign sign = Sign::Negative) {
    const std::size_t points = coordinates.size() / static_cast<std::size_t>(config_.dim);
    Status validation = validate_transform(coordinates, values, output, points, true);
    if (validation != Status::Ok) return validation;
    if (points == 0) {
      std::fill(output.begin(), output.end(), Complex{0.0, 0.0});
      return Status::Ok;
    }
    return analyze_core(core_, coordinates, values, output, config_.dim, mode_shape_, mode_first_,
                        grid_shape_, sign);
  }

  Status type2(std::span<const double> coordinates, std::span<const Complex> spectrum,
               std::span<Complex> output, Sign sign = Sign::Positive) {
    const std::size_t points = coordinates.size() / static_cast<std::size_t>(config_.dim);
    Status validation = validate_transform(coordinates, spectrum, output, points, false);
    if (validation != Status::Ok) return validation;
    if (points == 0) return Status::Ok;
    return synthesize_core(core_, spectrum, output, coordinates, config_.dim, mode_shape_,
                            mode_first_, grid_shape_, sign);
  }

  int dim() const { return config_.dim; }
  std::array<int, 3> mode_shape() const { return mode_shape_; }
  std::array<int, 3> grid_shape() const { return grid_shape_; }
  int kernel_halfwidth() const { return core_.halfwidth; }
  double kernel_beta() const { return core_.beta; }
  std::size_t mode_count() const { return mode_count_; }
  std::size_t grid_count() const { return grid_count_; }

 private:
  Status validate_transform(std::span<const double> coordinates, std::span<const Complex> input,
                           std::span<Complex> output, std::size_t points, bool type_one) const {
    if (coordinates.size() != points * static_cast<std::size_t>(config_.dim)) return Status::InvalidArgument;
    if (points > config_.max_points) return Status::CapacityExceeded;
    if (type_one) {
      if (input.size() != points || output.size() != mode_count_) return Status::InvalidArgument;
    } else {
      if (input.size() != mode_count_ || output.size() != points) return Status::InvalidArgument;
    }
    for (double value : coordinates) {
      if (!std::isfinite(value)) return Status::NonFiniteInput;
    }
    for (const Complex& value : input) {
      if (!std::isfinite(value.real()) || !std::isfinite(value.imag())) return Status::NonFiniteInput;
    }
    return Status::Ok;
  }

  PlanConfig config_;
  CoreBuffers core_;
  std::array<int, 3> mode_shape_{1, 1, 1};
  std::array<int, 3> mode_first_{0, 0, 0};
  std::array<int, 3> grid_shape_{1, 1, 1};
  std::size_t mode_count_ = 1;
  std::size_t grid_count_ = 1;
};

}  // namespace nufft
