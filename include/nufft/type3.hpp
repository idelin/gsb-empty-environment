#pragma once

#include "nufft/core.hpp"

namespace nufft {

struct Type3Config {
  int dim = 2;
  std::size_t max_sources = 250'000;
  std::size_t max_targets = 250'000;
  double tolerance = 1.0e-13;
  int core_halfwidth = 0;
  double beta_ratio = 4.0;
  double nyquist_guard = 3.0;
  int interpolation_halfwidth = 16;
  double interpolation_beta_ratio = 1.8;
  std::array<int, 3> max_intermediate_modes{1024, 1024, 128};
};

inline double windowed_sinc_weight(double offset, int halfwidth, double beta,
                                   double inverse_i0_beta) {
  const int width = halfwidth;
  const double absolute = std::abs(offset);
  if (absolute >= static_cast<double>(width)) return 0.0;

  double sinc_value;
  if (std::abs(offset) < 1.0e-12) {
    const double angle = kPi * offset;
    sinc_value = 1.0 - angle * angle / 6.0 + angle * angle * angle * angle / 120.0;
  } else {
    sinc_value = std::sin(kPi * offset) / (kPi * offset);
  }

  const double normalized = absolute / static_cast<double>(width);
  const double semicircle = std::sqrt(std::max(0.0, 1.0 - normalized * normalized));
  const double window = bessel_i0(beta * semicircle) * inverse_i0_beta;
  return sinc_value * window;
}

inline double largest_power_of_two_not_greater(double value) {
  if (!std::isfinite(value) || value <= 0.0) return 1.0;
  int exponent = 0;
  std::frexp(value, &exponent);
  return std::ldexp(1.0, exponent - 1);
}

class Type3Plan {
 public:
  explicit Type3Plan(const Type3Config& config) : config_(config) {
    if (config_.dim < 1 || config_.dim > 3) throw std::invalid_argument("dim must be 1, 2, or 3");
    if (config_.max_sources == 0 || config_.max_targets == 0)
      throw std::invalid_argument(" capacities must be positive");
    if (!(config_.tolerance > 0.0 && config_.tolerance < 1.0)) throw std::invalid_argument("bad tolerance");
    if (!(config_.nyquist_guard > 1.0 && config_.nyquist_guard <= 8.0))
      throw std::invalid_argument("bad nyquist_guard");
    if (!(config_.beta_ratio > 0.0 && config_.beta_ratio < 20.0))
      throw std::invalid_argument("bad beta_ratio");
    if (!(config_.interpolation_beta_ratio > 0.0 && config_.interpolation_beta_ratio < 20.0))
      throw std::invalid_argument("bad interpolation beta ratio");

    core_.dim = config_.dim;
    core_.halfwidth = config_.core_halfwidth > 0 ? config_.core_halfwidth
                                                  : choose_kernel_halfwidth(config_.tolerance);
    if (core_.halfwidth < 1 || core_.halfwidth > kMaxKernelHalfWidth)
      throw std::invalid_argument("core halfwidth out of range");
    interpolation_halfwidth_ = config_.interpolation_halfwidth > 0
                                    ? config_.interpolation_halfwidth
                                    : std::min(kMaxKernelHalfWidth, core_.halfwidth + 2);
    if (interpolation_halfwidth_ < 1 || interpolation_halfwidth_ > kMaxKernelHalfWidth)
      throw std::invalid_argument("interpolation halfwidth out of range");

    core_.beta = config_.beta_ratio * static_cast<double>(core_.halfwidth);
    if (core_.beta > 96.0) throw std::invalid_argument("core kernel shape parameter is too large");
    core_.inverse_i0_beta = 1.0 / bessel_i0(core_.beta);
    if (config_.interpolation_beta_ratio * static_cast<double>(interpolation_halfwidth_) > 96.0)
      throw std::invalid_argument("interpolation kernel shape parameter is too large");
    interpolation_beta_ =
        config_.interpolation_beta_ratio * static_cast<double>(interpolation_halfwidth_);
    interpolation_inverse_i0_ = 1.0 / bessel_i0(interpolation_beta_);

    for (int d = 0; d < 3; ++d) {
      max_q_[d] = d < config_.dim ? config_.max_intermediate_modes[d] : 1;
      if (max_q_[d] <= 0) throw std::invalid_argument("intermediate mode capacity must be positive");
      const int requested = static_cast<int>(std::ceil(1.5 * max_q_[d]));
      const int minimum = max_q_[d] + 2 * core_.halfwidth + 8;
      max_grid_[d] = next_power_of_two(std::max(requested, minimum));
      if (max_grid_[d] <= 0) throw std::invalid_argument("intermediate grid too large");
      core_.fft[d].initialize(max_grid_[d]);
      core_.deconvolution[d].resize(static_cast<std::size_t>(max_q_[d]));
    }
    max_spectrum_count_ = product_shape(max_q_, config_.dim);
    max_grid_count_ = product_shape(max_grid_, config_.dim);
    if (max_grid_count_ > 64'000'000ULL)
      throw std::invalid_argument("type-3 internal grid exceeds supported capacity");
    core_.grid.resize(max_grid_count_);
    spectrum_.resize(max_spectrum_count_);
    scaled_coordinates_.resize(config_.max_sources * 3);
    modulated_values_.resize(config_.max_sources);
  }

  Status type3(std::span<const double> source_coordinates, std::span<const Complex> source_values,
               std::span<const double> target_coordinates, std::span<Complex> output,
               Sign sign = Sign::Negative) {
    const int dim = config_.dim;
    const std::size_t source_count = source_coordinates.size() / static_cast<std::size_t>(dim);
    const std::size_t target_count = target_coordinates.size() / static_cast<std::size_t>(dim);
    if (source_coordinates.size() != source_count * static_cast<std::size_t>(dim) ||
        target_coordinates.size() != target_count * static_cast<std::size_t>(dim))
      return Status::InvalidArgument;
    if (source_count > config_.max_sources || target_count > config_.max_targets)
      return Status::CapacityExceeded;
    if (source_values.size() != source_count || output.size() != target_count)
      return Status::InvalidArgument;
    for (double value : source_coordinates)
      if (!std::isfinite(value)) return Status::NonFiniteInput;
    for (double value : target_coordinates)
      if (!std::isfinite(value)) return Status::NonFiniteInput;
    for (const Complex& value : source_values)
      if (!std::isfinite(value.real()) || !std::isfinite(value.imag()))
        return Status::NonFiniteInput;

    if (target_count == 0) return Status::Ok;
    if (source_count == 0) {
      std::fill(output.begin(), output.end(), Complex{0.0, 0.0});
      return Status::Ok;
    }

    std::array<double, 3> source_min{};
    std::array<double, 3> source_max{};
    for (int d = 0; d < dim; ++d) {
      source_min[d] = std::numeric_limits<double>::infinity();
      source_max[d] = -std::numeric_limits<double>::infinity();
    }
    for (std::size_t j = 0; j < source_count; ++j) {
      for (int d = 0; d < dim; ++d) {
        const double value = source_coordinates[j * dim + d];
        source_min[d] = std::min(source_min[d], value);
        source_max[d] = std::max(source_max[d], value);
      }
    }

    std::array<double, 3> center{};
    std::array<double, 3> scale{};
    for (int d = 0; d < dim; ++d) {
      const double midpoint = 0.5 * (source_min[d] + source_max[d]);
      const double radius = 0.5 * (source_max[d] - source_min[d]);
      const double maximum_absolute = std::max(std::abs(source_min[d]), std::abs(source_max[d]));
      if (radius > 0.0 && std::abs(midpoint) > 10.0 * radius) {
        center[d] = midpoint;
        const double maximum_scale = kPi / (config_.nyquist_guard * radius);
        scale[d] = largest_power_of_two_not_greater(maximum_scale);
      } else {
        center[d] = 0.0;
        const double maximum_scale =
            maximum_absolute > 0.0 ? kPi / (config_.nyquist_guard * maximum_absolute) : 1.0;
        scale[d] = largest_power_of_two_not_greater(maximum_scale);
      }
    }

    std::array<double, 3> z_min{};
    std::array<double, 3> z_max{};
    for (int d = 0; d < dim; ++d) {
      z_min[d] = std::numeric_limits<double>::infinity();
      z_max[d] = -std::numeric_limits<double>::infinity();
    }
    for (std::size_t l = 0; l < target_count; ++l) {
      for (int d = 0; d < dim; ++d) {
        const double z = target_coordinates[l * dim + d] / scale[d];
        z_min[d] = std::min(z_min[d], z);
        z_max[d] = std::max(z_max[d], z);
      }
    }

    std::array<long long, 3> origin{};
    std::array<int, 3> q_shape{1, 1, 1};
    std::array<int, 3> grid_shape{1, 1, 1};
    for (int d = 0; d < dim; ++d) {
      origin[d] = static_cast<long long>(std::floor(z_min[d])) - interpolation_halfwidth_;
      const long long last = static_cast<long long>(std::floor(z_max[d])) + interpolation_halfwidth_;
      const long long count = last - origin[d] + 1;
      if (count <= 0 || count > static_cast<long long>(max_q_[d]))
        return Status::CapacityExceeded;
      q_shape[d] = static_cast<int>(count);
      const int requested = static_cast<int>(std::ceil(1.5 * q_shape[d]));
      const int minimum = q_shape[d] + 2 * core_.halfwidth + 8;
      grid_shape[d] = next_power_of_two(std::max(requested, minimum));
      if (grid_shape[d] <= 0 || grid_shape[d] > max_grid_[d])
        return Status::CapacityExceeded;

      for (int i = 0; i < q_shape[d]; ++i) {
        const int centered = i - q_shape[d] / 2;
        core_.deconvolution[d][i] = inverse_kernel_fourier(
            static_cast<double>(centered) / static_cast<double>(grid_shape[d]),
            core_.halfwidth, core_.beta, core_.inverse_i0_beta);
      }
    }
    const std::size_t q_count = product_shape(q_shape, dim);
    if (q_count > spectrum_.size()) return Status::CapacityExceeded;

    const int sign_value = static_cast<int>(sign);
    for (std::size_t j = 0; j < source_count; ++j) {
      long double origin_phase = 0.0L;
      for (int d = 0; d < dim; ++d) {
        const double relative = source_coordinates[j * dim + d] - center[d];
        scaled_coordinates_[j * dim + d] = scale[d] * relative;
        const long double grid_origin_coordinate =
            static_cast<long double>(origin[d]) * static_cast<long double>(scale[d]);
        origin_phase += static_cast<long double>(sign_value) *
                        static_cast<long double>(relative) * grid_origin_coordinate;
      }
      const Complex modulation(static_cast<double>(std::cosl(origin_phase)),
                               static_cast<double>(std::sinl(origin_phase)));
      modulated_values_[j] = source_values[j] * modulation;
    }

    std::array<int, 3> first{0, 0, 0};
    Status core_status = analyze_core(
        core_, std::span<const double>(scaled_coordinates_.data(), source_count * dim),
        std::span<const Complex>(modulated_values_.data(), source_count),
        std::span<Complex>(spectrum_.data(), q_count), dim, q_shape, first, grid_shape, sign);
    if (core_status != Status::Ok) return core_status;

    Stencil interpolation_stencil;
    for (std::size_t l = 0; l < target_count; ++l) {
      for (int d = 0; d < dim; ++d) {
        const double w = target_coordinates[l * dim + d] / scale[d] -
                         static_cast<double>(origin[d]);
        const long nearest = std::lround(w);
        const double delta = w - static_cast<double>(nearest);
        for (int offset = -interpolation_halfwidth_; offset <= interpolation_halfwidth_; ++offset) {
          const int slot = offset + interpolation_halfwidth_;
          const long q = nearest + offset;
          if (q < 0 || q >= q_shape[d]) {
            interpolation_stencil.weight[d][slot] = 0.0;
            interpolation_stencil.index[d][slot] = 0;
            continue;
          }
          const double kernel_offset = static_cast<double>(offset) - delta;
          interpolation_stencil.weight[d][slot] =
              windowed_sinc_weight(kernel_offset, interpolation_halfwidth_, interpolation_beta_,
                                   interpolation_inverse_i0_);
          interpolation_stencil.index[d][slot] = static_cast<int>(q);
        }
      }
      Complex reconstructed = gather_stencil(spectrum_.data(), interpolation_stencil, dim,
                                              interpolation_halfwidth_, q_shape);
      long double correction_phase = 0.0L;
      for (int d = 0; d < dim; ++d) {
        correction_phase += static_cast<long double>(sign_value) *
                            static_cast<long double>(center[d]) *
                            static_cast<long double>(target_coordinates[l * dim + d]);
      }
      output[l] = reconstructed *
                  Complex(static_cast<double>(std::cosl(correction_phase)),
                          static_cast<double>(std::sinl(correction_phase)));
    }
    return Status::Ok;
  }

  int dim() const { return config_.dim; }
  int core_halfwidth() const { return core_.halfwidth; }
  int interpolation_halfwidth() const { return interpolation_halfwidth_; }

 private:
  Type3Config config_;
  CoreBuffers core_;
  int interpolation_halfwidth_ = 12;
  double interpolation_beta_ = 0.0;
  double interpolation_inverse_i0_ = 1.0;
  std::array<int, 3> max_q_{1, 1, 1};
  std::array<int, 3> max_grid_{1, 1, 1};
  std::size_t max_spectrum_count_ = 1;
  std::size_t max_grid_count_ = 1;
  std::vector<Complex> spectrum_;
  std::vector<double> scaled_coordinates_;
  std::vector<Complex> modulated_values_;
};

}  // namespace nufft
