#ifndef GSB_WAVELET_WAVELET_HPP
#define GSB_WAVELET_WAVELET_HPP

#include <array>
#include <cstddef>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gsb {
namespace wavelet {

class WaveletError : public std::invalid_argument {
public:
    explicit WaveletError(const std::string& message) : std::invalid_argument(message) {}
};

enum class BoundaryMode {
    Zero = 0,
    Symmetric = 1,
    Periodic = 2,
    Reflect = 3,
    Periodization = 4
};

using Boundary = BoundaryMode;

inline constexpr BoundaryMode ZeroPadding = BoundaryMode::Zero;
inline constexpr BoundaryMode SymmetricReflection = BoundaryMode::Symmetric;
inline constexpr BoundaryMode PeriodicExtension = BoundaryMode::Periodic;
inline constexpr BoundaryMode NonRedundantPeriodization = BoundaryMode::Periodization;

struct FilterBank {
    std::vector<double> dec_lo;
    std::vector<double> dec_hi;
    std::vector<double> rec_lo;
    std::vector<double> rec_hi;

    FilterBank() = default;
    FilterBank(std::vector<double> low_decomposition,
               std::vector<double> high_decomposition,
               std::vector<double> low_reconstruction,
               std::vector<double> high_reconstruction);

    static FilterBank haar();
    static FilterBank daubechies(int order);
    static FilterBank named(std::string_view name);
    static FilterBank orthogonal_from_lowpass(std::vector<double> dec_lo);

    std::size_t decomposition_length() const noexcept;
    std::size_t reconstruction_length() const noexcept;
    bool valid() const noexcept;
};

using Filters = FilterBank;

struct Decomposition1D {
    std::size_t original_size = 0;
    std::vector<std::size_t> level_sizes;
    std::vector<std::vector<double>> details;
    std::vector<double> approximation;
    bool coefficients_validated = false;

    std::size_t levels() const noexcept { return details.size(); }
};

struct Decomposition2D {
    std::size_t original_rows = 0;
    std::size_t original_cols = 0;
    std::vector<std::pair<std::size_t, std::size_t>> level_sizes;
    std::vector<std::array<std::vector<double>, 3>> details;
    std::vector<double> approximation;
    bool coefficients_validated = false;

    std::size_t levels() const noexcept { return details.size(); }
};

BoundaryMode parse_boundary_mode(std::string_view name);
std::string boundary_mode_name(BoundaryMode mode);

class WaveletTransform {
public:
    explicit WaveletTransform(FilterBank filters = FilterBank::haar(),
                              BoundaryMode mode = BoundaryMode::Symmetric);

    const FilterBank& filters() const noexcept { return filters_; }
    BoundaryMode mode() const noexcept { return mode_; }

    Decomposition1D decompose(const double* data, std::size_t size, int levels) const;
    Decomposition1D decompose(const std::vector<double>& data, int levels) const;

    std::vector<double> reconstruct(const Decomposition1D& decomposition) const;
    std::vector<double> reconstruct(const double* approximation,
                                    const std::vector<std::vector<double>>& details,
                                    std::size_t original_size,
                                    const std::vector<std::size_t>& level_sizes) const;

    Decomposition2D decompose2d(const double* data, std::size_t rows,
                                std::size_t cols, int levels) const;
    Decomposition2D decompose2d(const std::vector<double>& data, std::size_t rows,
                                std::size_t cols, int levels) const;

    std::vector<double> reconstruct2d(const Decomposition2D& decomposition) const;

    std::vector<double> reconstruct2d(
        const double* approximation,
        const std::vector<std::array<std::vector<double>, 3>>& details,
        std::size_t original_rows,
        std::size_t original_cols,
        const std::vector<std::pair<std::size_t, std::size_t>>& level_sizes) const;

    Decomposition1D dwt(const std::vector<double>& data, int levels) const {
        return decompose(data, levels);
    }
    std::vector<double> idwt(const Decomposition1D& decomposition) const {
        return reconstruct(decomposition);
    }
    Decomposition2D dwt2(const std::vector<double>& data, std::size_t rows,
                         std::size_t cols, int levels) const {
        return decompose2d(data, rows, cols, levels);
    }
    std::vector<double> idwt2(const Decomposition2D& decomposition) const {
        return reconstruct2d(decomposition);
    }

private:
    FilterBank filters_;
    BoundaryMode mode_;
};

Decomposition1D decompose1d(const std::vector<double>& data,
                            const FilterBank& filters, BoundaryMode mode, int levels);
std::vector<double> reconstruct1d(const Decomposition1D& decomposition,
                                  const FilterBank& filters, BoundaryMode mode);

Decomposition2D decompose2d(const std::vector<double>& data, std::size_t rows,
                            std::size_t cols, const FilterBank& filters,
                            BoundaryMode mode, int levels);
std::vector<double> reconstruct2d(const Decomposition2D& decomposition,
                                  const FilterBank& filters, BoundaryMode mode);

} // namespace wavelet
} // namespace gsb

#endif
