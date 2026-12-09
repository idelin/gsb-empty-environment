#include <wavelet/wavelet.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <numeric>
#include <string>
#include <utility>

#if defined(__APPLE__)
#include <Accelerate/Accelerate.h>
#define GSB_HAVE_ACCELERATE 1
#else
#define GSB_HAVE_ACCELERATE 0
#endif

#if defined(__aarch64__)
#include <arm_neon.h>
#define GSB_HAVE_NEON64 1
#else
#define GSB_HAVE_NEON64 0
#endif

namespace gsb {
namespace wavelet {
namespace {

constexpr int kMaximumLevels = 12;

#if defined(__clang__) || defined(__GNUC__)
#define GSB_RESTRICT __restrict
#else
#define GSB_RESTRICT
#endif

std::string lower_ascii(std::string_view value) {
    std::string result;
    result.reserve(value.size());
    for (char ch : value) {
        if (ch != ' ' && ch != '\t' && ch != '-') {
            result.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
        }
    }
    return result;
}

bool all_finite(const double* data, std::size_t size) {
    std::uint64_t invalid = 0;
    for (std::size_t i = 0; i < size; ++i) {
        std::uint64_t bits = 0;
        std::memcpy(&bits, &data[i], sizeof(bits));
        invalid |= static_cast<std::uint64_t>(
            (bits & UINT64_C(0x7ff0000000000000)) ==
            UINT64_C(0x7ff0000000000000));
    }
    return invalid == 0;
}

void validate_levels(int levels) {
    if (levels < 1) {
        throw WaveletError("decomposition level must be at least 1");
    }
    if (levels > kMaximumLevels) {
        throw WaveletError("decomposition level exceeds the supported maximum of 12");
    }
}

void validate_filters(const FilterBank& filters) {
    if (filters.dec_lo.empty() || filters.dec_hi.empty() ||
        filters.rec_lo.empty() || filters.rec_hi.empty()) {
        throw WaveletError("filter bank must contain four non-empty filters");
    }
    if (filters.dec_lo.size() != filters.dec_hi.size()) {
        throw WaveletError("decomposition low-pass and high-pass filter lengths differ");
    }
    if (filters.rec_lo.size() != filters.rec_hi.size()) {
        throw WaveletError("reconstruction low-pass and high-pass filter lengths differ");
    }
    if (filters.dec_lo.size() < 2 || filters.rec_lo.size() < 2) {
        throw WaveletError("filter length is invalid; at least two taps are required");
    }
    if (!all_finite(filters.dec_lo.data(), filters.dec_lo.size()) ||
        !all_finite(filters.dec_hi.data(), filters.dec_hi.size()) ||
        !all_finite(filters.rec_lo.data(), filters.rec_lo.size()) ||
        !all_finite(filters.rec_hi.data(), filters.rec_hi.size())) {
        throw WaveletError("filter bank contains a non-finite coefficient");
    }
}

std::size_t coefficient_length(std::size_t input_size, std::size_t filter_length,
                               BoundaryMode mode) {
    if (mode == BoundaryMode::Periodization) {
        return (input_size + 1) / 2;
    }
    return (input_size + filter_length - 1) / 2;
}

std::size_t padded_periodic_size(std::size_t input_size) {
    return input_size + (input_size & 1U);
}

inline std::size_t periodic_index(std::ptrdiff_t index, std::size_t size) {
    const std::ptrdiff_t period = static_cast<std::ptrdiff_t>(size);
    std::ptrdiff_t wrapped = index % period;
    if (wrapped < 0) {
        wrapped += period;
    }
    return static_cast<std::size_t>(wrapped);
}

inline std::size_t symmetric_index(std::ptrdiff_t index, std::size_t size) {
    if (size == 1) {
        return 0;
    }
    const std::ptrdiff_t period = static_cast<std::ptrdiff_t>(size) * 2;
    std::ptrdiff_t wrapped = index % period;
    if (wrapped < 0) {
        wrapped += period;
    }
    if (wrapped < static_cast<std::ptrdiff_t>(size)) {
        return static_cast<std::size_t>(wrapped);
    }
    return static_cast<std::size_t>(period - 1 - wrapped);
}

inline std::size_t reflect_index(std::ptrdiff_t index, std::size_t size) {
    if (size <= 1) {
        return 0;
    }
    const std::ptrdiff_t period = static_cast<std::ptrdiff_t>(size - 1) * 2;
    std::ptrdiff_t wrapped = index % period;
    if (wrapped < 0) {
        wrapped += period;
    }
    if (wrapped < static_cast<std::ptrdiff_t>(size)) {
        return static_cast<std::size_t>(wrapped);
    }
    return static_cast<std::size_t>(period - wrapped);
}

inline std::size_t extended_index(std::ptrdiff_t index, std::size_t size,
                                  BoundaryMode mode) {
    switch (mode) {
    case BoundaryMode::Periodic:
        return periodic_index(index, size);
    case BoundaryMode::Symmetric:
        return symmetric_index(index, size);
    case BoundaryMode::Reflect:
        return reflect_index(index, size);
    case BoundaryMode::Zero:
    default:
        return std::size_t{0};
    }
}

template <std::size_t FilterLength>
void forward_interior_fixed(const double* const GSB_RESTRICT input,
                            std::size_t begin, std::size_t end,
                            const FilterBank& filters,
                            double* const GSB_RESTRICT approximation,
                            double* const GSB_RESTRICT details) {
    std::array<double, FilterLength> low_reversed;
    std::array<double, FilterLength> high_reversed;
    for (std::size_t j = 0; j < FilterLength; ++j) {
        low_reversed[j] = filters.dec_lo[FilterLength - 1 - j];
        high_reversed[j] = filters.dec_hi[FilterLength - 1 - j];
    }
    for (std::size_t k = begin; k < end; ++k) {
        const double* const source = input + (2 * k + 2 - FilterLength);
        double low0 = 0.0;
        double low1 = 0.0;
        double low2 = 0.0;
        double low3 = 0.0;
        double high0 = 0.0;
        double high1 = 0.0;
        double high2 = 0.0;
        double high3 = 0.0;
        for (std::size_t j = 0; j < FilterLength; j += 4) {
            const std::size_t remaining = FilterLength - j;
            const double sample0 = source[j];
            low0 += low_reversed[j] * sample0;
            high0 += high_reversed[j] * sample0;
            if (remaining > 1) {
                const double sample1 = source[j + 1];
                low1 += low_reversed[j + 1] * sample1;
                high1 += high_reversed[j + 1] * sample1;
            }
            if (remaining > 2) {
                const double sample2 = source[j + 2];
                low2 += low_reversed[j + 2] * sample2;
                high2 += high_reversed[j + 2] * sample2;
            }
            if (remaining > 3) {
                const double sample3 = source[j + 3];
                low3 += low_reversed[j + 3] * sample3;
                high3 += high_reversed[j + 3] * sample3;
            }
        }
        approximation[k] = (low0 + low1) + (low2 + low3);
        details[k] = (high0 + high1) + (high2 + high3);
    }
}

void forward_interior_dispatch(const double* const GSB_RESTRICT input,
                               std::size_t begin, std::size_t end,
                               const FilterBank& filters,
                               double* const GSB_RESTRICT approximation,
                               double* const GSB_RESTRICT details) {
    switch (filters.dec_lo.size()) {
    case 2:
        forward_interior_fixed<2>(input, begin, end, filters, approximation, details);
        return;
    case 4:
        forward_interior_fixed<4>(input, begin, end, filters, approximation, details);
        return;
    case 6:
        forward_interior_fixed<6>(input, begin, end, filters, approximation, details);
        return;
    case 8:
        forward_interior_fixed<8>(input, begin, end, filters, approximation, details);
        return;
    case 10:
        forward_interior_fixed<10>(input, begin, end, filters, approximation, details);
        return;
    case 12:
        forward_interior_fixed<12>(input, begin, end, filters, approximation, details);
        return;
    case 14:
        forward_interior_fixed<14>(input, begin, end, filters, approximation, details);
        return;
    case 16:
        forward_interior_fixed<16>(input, begin, end, filters, approximation, details);
        return;
    case 18:
        forward_interior_fixed<18>(input, begin, end, filters, approximation, details);
        return;
    case 20:
        forward_interior_fixed<20>(input, begin, end, filters, approximation, details);
        return;
    default:
        break;
    }

    const std::size_t filter_length = filters.dec_lo.size();
    std::vector<double> low_reversed(filter_length);
    std::vector<double> high_reversed(filter_length);
    for (std::size_t j = 0; j < filter_length; ++j) {
        low_reversed[j] = filters.dec_lo[filter_length - 1 - j];
        high_reversed[j] = filters.dec_hi[filter_length - 1 - j];
    }
    for (std::size_t k = begin; k < end; ++k) {
        const double* const source = input + (2 * k + 2 - filter_length);
        double low0 = 0.0;
        double high0 = 0.0;
        for (std::size_t j = 0; j < filter_length; ++j) {
            const double sample = source[j];
            low0 += low_reversed[j] * sample;
            high0 += high_reversed[j] * sample;
        }
        approximation[k] = low0;
        details[k] = high0;
    }
}

void forward_level(const double* const GSB_RESTRICT input, std::size_t input_size,
                   const FilterBank& filters, BoundaryMode mode,
                   std::vector<double>& extended_scratch,
                   std::vector<double>& low_reversed,
                   std::vector<double>& high_reversed,
                   double* const GSB_RESTRICT approximation,
                   double* const GSB_RESTRICT details) {
    const std::size_t filter_length = filters.dec_lo.size();
    const std::size_t output_size =
        coefficient_length(input_size, filter_length, mode);

#if GSB_HAVE_ACCELERATE
    if (output_size >= 128 && filter_length > 20) {
        auto extended_sample = [&](std::ptrdiff_t source) {
            if (mode == BoundaryMode::Periodization) {
                const std::ptrdiff_t period =
                    static_cast<std::ptrdiff_t>(padded_periodic_size(input_size));
                std::ptrdiff_t wrapped = source % period;
                if (wrapped < 0) {
                    wrapped += period;
                }
                const std::size_t index =
                    static_cast<std::size_t>(wrapped) < input_size
                        ? static_cast<std::size_t>(wrapped)
                        : input_size - 1;
                return input[index];
            }
            if (source >= 0 && source < static_cast<std::ptrdiff_t>(input_size)) {
                return input[static_cast<std::size_t>(source)];
            }
            if (mode == BoundaryMode::Zero) {
                return 0.0;
            }
            return input[extended_index(source, input_size, mode)];
        };

        std::size_t interior_begin = (filter_length - 1) / 2;
        std::size_t interior_end = input_size >= 2
            ? std::min((input_size - 2) / 2 + 1, output_size)
            : 0;
        interior_begin = std::min(interior_begin, output_size);
        interior_end = std::max(interior_begin, interior_end);

        if (interior_end > interior_begin) {
            low_reversed.resize(filter_length);
            high_reversed.resize(filter_length);
            for (std::size_t j = 0; j < filter_length; ++j) {
                low_reversed[j] = filters.dec_lo[filter_length - 1 - j];
                high_reversed[j] = filters.dec_hi[filter_length - 1 - j];
            }
            const std::ptrdiff_t input_offset =
                static_cast<std::ptrdiff_t>(2 * interior_begin + 2 - filter_length);
            const std::size_t count = interior_end - interior_begin;
            vDSP_desampD(input + input_offset, 2, low_reversed.data(),
                         approximation + interior_begin,
                         static_cast<vDSP_Length>(count),
                         static_cast<vDSP_Length>(filter_length));
            vDSP_desampD(input + input_offset, 2, high_reversed.data(),
                         details + interior_begin,
                         static_cast<vDSP_Length>(count),
                         static_cast<vDSP_Length>(filter_length));
        }

        auto compute_boundary = [&](std::size_t k) {
            double low_sum = 0.0;
            double high_sum = 0.0;
            const std::ptrdiff_t center = static_cast<std::ptrdiff_t>(2 * k + 1);
            for (std::size_t j = 0; j < filter_length; ++j) {
                const double sample =
                    extended_sample(center - static_cast<std::ptrdiff_t>(j));
                low_sum += filters.dec_lo[j] * sample;
                high_sum += filters.dec_hi[j] * sample;
            }
            approximation[k] = low_sum;
            details[k] = high_sum;
        };
        for (std::size_t k = 0; k < interior_begin; ++k) {
            compute_boundary(k);
        }
        for (std::size_t k = interior_end; k < output_size; ++k) {
            compute_boundary(k);
        }
        return;
    }
#endif

    if (mode == BoundaryMode::Periodization) {
        const std::size_t padded_size = padded_periodic_size(input_size);
        const std::ptrdiff_t signed_padded_size =
            static_cast<std::ptrdiff_t>(padded_size);
        for (std::size_t k = 0; k < output_size; ++k) {
            double low_sum = 0.0;
            double high_sum = 0.0;
            const std::ptrdiff_t center = static_cast<std::ptrdiff_t>(2 * k + 1);
            for (std::size_t j = 0; j < filter_length; ++j) {
                std::ptrdiff_t source = center - static_cast<std::ptrdiff_t>(j);
                source %= signed_padded_size;
                if (source < 0) {
                    source += signed_padded_size;
                }
                const std::size_t source_index =
                    static_cast<std::size_t>(source) < input_size
                        ? static_cast<std::size_t>(source)
                        : input_size - 1;
                const double sample = input[source_index];
                low_sum += filters.dec_lo[j] * sample;
                high_sum += filters.dec_hi[j] * sample;
            }
            approximation[k] = low_sum;
            details[k] = high_sum;
        }
        return;
    }

    low_reversed.resize(filter_length);
    high_reversed.resize(filter_length);
    for (std::size_t j = 0; j < filter_length; ++j) {
        low_reversed[j] = filters.dec_lo[filter_length - 1 - j];
        high_reversed[j] = filters.dec_hi[filter_length - 1 - j];
    }

    const std::ptrdiff_t signed_input_size = static_cast<std::ptrdiff_t>(input_size);
    std::size_t interior_begin =
        (filter_length - 1) / 2; // 2*k + 1 - (L - 1) >= 0
    std::size_t interior_end_exclusive = 0;
    if (input_size >= 2) {
        interior_end_exclusive = (input_size - 2) / 2 + 1; // 2*k + 1 <= n - 1
    }
    interior_begin = std::min(interior_begin, output_size);
    interior_end_exclusive = std::min(interior_end_exclusive, output_size);
    if (interior_end_exclusive < interior_begin) {
        interior_end_exclusive = interior_begin;
    }

    for (std::size_t k = 0; k < interior_begin; ++k) {
        double low_sum = 0.0;
        double high_sum = 0.0;
        const std::ptrdiff_t center = static_cast<std::ptrdiff_t>(2 * k + 1);
        for (std::size_t j = 0; j < filter_length; ++j) {
            const std::ptrdiff_t source = center - static_cast<std::ptrdiff_t>(j);
            double sample = 0.0;
            if (source >= 0 && source < signed_input_size) {
                sample = input[static_cast<std::size_t>(source)];
            } else if (mode != BoundaryMode::Zero) {
                sample = input[extended_index(source, input_size, mode)];
            }
            low_sum += filters.dec_lo[j] * sample;
            high_sum += filters.dec_hi[j] * sample;
        }
        approximation[k] = low_sum;
        details[k] = high_sum;
    }

    forward_interior_dispatch(input, interior_begin, interior_end_exclusive,
                              filters, approximation, details);

    for (std::size_t k = interior_end_exclusive; k < output_size; ++k) {
        double low_sum = 0.0;
        double high_sum = 0.0;
        const std::ptrdiff_t center = static_cast<std::ptrdiff_t>(2 * k + 1);
        for (std::size_t j = 0; j < filter_length; ++j) {
            const std::ptrdiff_t source = center - static_cast<std::ptrdiff_t>(j);
            double sample = 0.0;
            if (source >= 0 && source < signed_input_size) {
                sample = input[static_cast<std::size_t>(source)];
            } else if (mode != BoundaryMode::Zero) {
                sample = input[extended_index(source, input_size, mode)];
            }
            low_sum += filters.dec_lo[j] * sample;
            high_sum += filters.dec_hi[j] * sample;
        }
        approximation[k] = low_sum;
        details[k] = high_sum;
    }

}

template <std::size_t HalfLength>
void inverse_phase_fixed(const double* const GSB_RESTRICT approximation,
                         const double* const GSB_RESTRICT details,
                         std::size_t even_count, std::size_t odd_count,
                         const FilterBank& filters,
                         double* const GSB_RESTRICT output) {
    std::array<double, HalfLength> low_even;
    std::array<double, HalfLength> high_even;
    std::array<double, HalfLength> low_odd;
    std::array<double, HalfLength> high_odd;
    const std::size_t filter_length = filters.rec_lo.size();
    for (std::size_t p = 0; p < HalfLength; ++p) {
        low_even[p] = filters.rec_lo[filter_length - 2 - 2 * p];
        high_even[p] = filters.rec_hi[filter_length - 2 - 2 * p];
        low_odd[p] = filters.rec_lo[filter_length - 1 - 2 * p];
        high_odd[p] = filters.rec_hi[filter_length - 1 - 2 * p];
    }
    std::size_t r = 0;
#if GSB_HAVE_NEON64
    for (; r + 1 < odd_count; r += 2) {
        const double* const low_source = approximation + r;
        const double* const high_source = details + r;
        float64x2_t low_even_sum = vdupq_n_f64(0.0);
        float64x2_t high_even_sum = vdupq_n_f64(0.0);
        float64x2_t low_odd_sum = vdupq_n_f64(0.0);
        float64x2_t high_odd_sum = vdupq_n_f64(0.0);
        for (std::size_t p = 0; p < HalfLength; ++p) {
            const float64x2_t low = vld1q_f64(low_source + p);
            const float64x2_t high = vld1q_f64(high_source + p);
            low_even_sum = vfmaq_f64(low_even_sum, low,
                                     vdupq_n_f64(low_even[p]));
            high_even_sum = vfmaq_f64(high_even_sum, high,
                                      vdupq_n_f64(high_even[p]));
            low_odd_sum = vfmaq_f64(low_odd_sum, low,
                                    vdupq_n_f64(low_odd[p]));
            high_odd_sum = vfmaq_f64(high_odd_sum, high,
                                     vdupq_n_f64(high_odd[p]));
        }
        const float64x2_t even = vaddq_f64(low_even_sum, high_even_sum);
        const float64x2_t odd = vaddq_f64(low_odd_sum, high_odd_sum);
        const float64x2x2_t result = {even, odd};
        vst2q_f64(output + 2 * r, result);
    }
#endif
    for (; r < odd_count; ++r) {
        const double* const low_source = approximation + r;
        const double* const high_source = details + r;
        double low_even_sum = 0.0;
        double high_even_sum = 0.0;
        double low_odd_sum = 0.0;
        double high_odd_sum = 0.0;
        for (std::size_t p = 0; p < HalfLength; ++p) {
            const double low = low_source[p];
            const double high = high_source[p];
            low_even_sum += low_even[p] * low;
            high_even_sum += high_even[p] * high;
            low_odd_sum += low_odd[p] * low;
            high_odd_sum += high_odd[p] * high;
        }
        output[2 * r] = low_even_sum + high_even_sum;
        output[2 * r + 1] = low_odd_sum + high_odd_sum;
    }
    if (even_count > odd_count) {
        const std::size_t r = odd_count;
        const double* const low_source = approximation + r;
        const double* const high_source = details + r;
        double low_even_sum = 0.0;
        double high_even_sum = 0.0;
        for (std::size_t p = 0; p < HalfLength; ++p) {
            low_even_sum += low_even[p] * low_source[p];
            high_even_sum += high_even[p] * high_source[p];
        }
        output[2 * r] = low_even_sum + high_even_sum;
    }
}

void inverse_level(const double* const GSB_RESTRICT approximation,
                   const double* const GSB_RESTRICT details,
                   std::size_t coefficient_size, std::size_t output_size,
                   const FilterBank& filters, BoundaryMode mode,
                   double* const GSB_RESTRICT output) {
    const std::size_t phase_filter_length = filters.rec_lo.size();
    if (mode != BoundaryMode::Periodization &&
        phase_filter_length % 2 == 0 &&
        output_size >= 128) {
        const std::size_t half_filter = phase_filter_length / 2;
        const std::size_t even_count = (output_size + 1) / 2;
        const std::size_t odd_count = output_size / 2;
        switch (half_filter) {
        case 1:
            inverse_phase_fixed<1>(approximation, details, even_count, odd_count,
                                   filters, output);
            return;
        case 2:
            inverse_phase_fixed<2>(approximation, details, even_count, odd_count,
                                   filters, output);
            return;
        case 3:
            inverse_phase_fixed<3>(approximation, details, even_count, odd_count,
                                   filters, output);
            return;
        case 4:
            inverse_phase_fixed<4>(approximation, details, even_count, odd_count,
                                   filters, output);
            return;
        case 5:
            inverse_phase_fixed<5>(approximation, details, even_count, odd_count,
                                   filters, output);
            return;
        case 6:
            inverse_phase_fixed<6>(approximation, details, even_count, odd_count,
                                   filters, output);
            return;
        case 7:
            inverse_phase_fixed<7>(approximation, details, even_count, odd_count,
                                   filters, output);
            return;
        case 8:
            inverse_phase_fixed<8>(approximation, details, even_count, odd_count,
                                   filters, output);
            return;
        case 9:
            inverse_phase_fixed<9>(approximation, details, even_count, odd_count,
                                   filters, output);
            return;
        case 10:
            inverse_phase_fixed<10>(approximation, details, even_count, odd_count,
                                    filters, output);
            return;
        default:
            break;
        }
        for (std::size_t r = 0; r < even_count; ++r) {
            const double* const low_source = approximation + r;
            const double* const high_source = details + r;
            double low_even = 0.0;
            double high_even = 0.0;
            double low_odd = 0.0;
            double high_odd = 0.0;
            for (std::size_t p = 0; p < half_filter; ++p) {
                const double low = low_source[p];
                const double high = high_source[p];
                low_even += filters.rec_lo[phase_filter_length - 2 - 2 * p] * low;
                high_even += filters.rec_hi[phase_filter_length - 2 - 2 * p] * high;
                low_odd += filters.rec_lo[phase_filter_length - 1 - 2 * p] * low;
                high_odd += filters.rec_hi[phase_filter_length - 1 - 2 * p] * high;
            }
            output[2 * r] = low_even + high_even;
            if (r < odd_count) {
                output[2 * r + 1] = low_odd + high_odd;
            }
        }
        return;
    }

    if (mode == BoundaryMode::Periodization) {
        std::fill(output, output + output_size, 0.0);
        const std::size_t filter_length = filters.rec_lo.size();
        const std::ptrdiff_t shift = static_cast<std::ptrdiff_t>(filter_length - 2);
        const std::ptrdiff_t signed_output_size =
            static_cast<std::ptrdiff_t>(output_size);
        for (std::size_t k = 0; k < coefficient_size; ++k) {
            const double low = approximation[k];
            const double high = details[k];
            const std::ptrdiff_t base =
                static_cast<std::ptrdiff_t>(2 * k) - shift;
            for (std::size_t j = 0; j < filter_length; ++j) {
                std::ptrdiff_t destination = base + static_cast<std::ptrdiff_t>(j);
                destination %= signed_output_size;
                if (destination < 0) {
                    destination += signed_output_size;
                }
                output[static_cast<std::size_t>(destination)] +=
                    filters.rec_lo[j] * low + filters.rec_hi[j] * high;
            }
        }
        return;
    }

    std::fill(output, output + output_size, 0.0);

    const std::size_t filter_length = filters.rec_lo.size();
    const std::ptrdiff_t shift = static_cast<std::ptrdiff_t>(filter_length - 2);
    const std::ptrdiff_t signed_output_size = static_cast<std::ptrdiff_t>(output_size);

    std::size_t head_end = 0;
    if (shift > 0) {
        head_end = std::min(coefficient_size, static_cast<std::size_t>((shift + 1) / 2));
    }

    std::size_t full_end = coefficient_size;
    if (coefficient_size > head_end) {
        const std::ptrdiff_t first_full_start = static_cast<std::ptrdiff_t>(2 * head_end) - shift;
        const std::ptrdiff_t last_full_start =
            signed_output_size - static_cast<std::ptrdiff_t>(filter_length);
        if (last_full_start < first_full_start) {
            full_end = head_end;
        } else {
            const std::size_t count =
                static_cast<std::size_t>((last_full_start - first_full_start) / 2 + 1);
            full_end = std::min(coefficient_size, head_end + count);
        }
    }

    for (std::size_t k = 0; k < head_end; ++k) {
        const std::ptrdiff_t output_start =
            static_cast<std::ptrdiff_t>(2 * k) - shift;
        const std::size_t first_j =
            output_start < 0 ? static_cast<std::size_t>(-output_start) : 0;
        const std::size_t last_j = std::min(
            filter_length, static_cast<std::size_t>(signed_output_size - output_start));
        const double low = approximation[k];
        const double high = details[k];
        for (std::size_t j = first_j; j < last_j; ++j) {
            output[static_cast<std::size_t>(output_start + static_cast<std::ptrdiff_t>(j))] +=
                filters.rec_lo[j] * low + filters.rec_hi[j] * high;
        }
    }

    for (std::size_t k = head_end; k < full_end; ++k) {
        const std::ptrdiff_t output_start =
            static_cast<std::ptrdiff_t>(2 * k) - shift;
        double* const destination = output + static_cast<std::size_t>(output_start);
        const double low = approximation[k];
        const double high = details[k];
        for (std::size_t j = 0; j < filter_length; ++j) {
            destination[j] += filters.rec_lo[j] * low + filters.rec_hi[j] * high;
        }
    }

    for (std::size_t k = full_end; k < coefficient_size; ++k) {
        const std::ptrdiff_t output_start =
            static_cast<std::ptrdiff_t>(2 * k) - shift;
        const std::size_t last_j = output_start < signed_output_size
            ? static_cast<std::size_t>(signed_output_size - output_start)
            : 0;
        const double low = approximation[k];
        const double high = details[k];
        for (std::size_t j = 0; j < last_j; ++j) {
            output[static_cast<std::size_t>(output_start + static_cast<std::ptrdiff_t>(j))] +=
                filters.rec_lo[j] * low + filters.rec_hi[j] * high;
        }
    }
}

void validate_decomposition_structure(const Decomposition1D& decomposition,
                                      const FilterBank& filters,
                                      BoundaryMode mode) {
    validate_levels(static_cast<int>(decomposition.levels()));
    if (decomposition.original_size == 0) {
        throw WaveletError("decomposition metadata contains an empty original signal");
    }
    if (decomposition.level_sizes.size() != decomposition.details.size()) {
        throw WaveletError("decomposition level metadata is inconsistent");
    }
    if (decomposition.approximation.size() != decomposition.level_sizes.back()) {
        throw WaveletError("approximation coefficient length does not match metadata");
    }
    if (!decomposition.coefficients_validated) {
        if (!all_finite(decomposition.approximation.data(),
                        decomposition.approximation.size())) {
            throw WaveletError("approximation contains a non-finite coefficient");
        }
    }

    std::size_t input_size = decomposition.original_size;
    for (std::size_t level = 0; level < decomposition.level_sizes.size(); ++level) {
        const std::size_t expected =
            coefficient_length(input_size, filters.dec_lo.size(), mode);
        if (decomposition.level_sizes[level] != expected) {
            throw WaveletError("decomposition level size metadata is inconsistent");
        }
        if (decomposition.details[level].size() != expected) {
            throw WaveletError("detail coefficient length does not match metadata");
        }
        if (!decomposition.coefficients_validated) {
            if (!all_finite(decomposition.details[level].data(),
                            decomposition.details[level].size())) {
                throw WaveletError("detail coefficients contain a non-finite value");
            }
        }
        input_size = expected;
    }
}

std::vector<double> make_subband(std::size_t rows, std::size_t cols) {
    return std::vector<double>(rows * cols);
}

void validate_decomposition2d_structure(const Decomposition2D& decomposition,
                                        const FilterBank& filters,
                                        BoundaryMode mode) {
    validate_levels(static_cast<int>(decomposition.levels()));
    if (decomposition.original_rows == 0 || decomposition.original_cols == 0) {
        throw WaveletError("decomposition metadata contains an empty image");
    }
    if (decomposition.level_sizes.size() != decomposition.details.size()) {
        throw WaveletError("2D decomposition level metadata is inconsistent");
    }
    const auto [rows, cols] = decomposition.level_sizes.back();
    if (decomposition.approximation.size() != rows * cols) {
        throw WaveletError("2D approximation coefficient size does not match metadata");
    }
    if (!decomposition.coefficients_validated) {
        if (!all_finite(decomposition.approximation.data(),
                        decomposition.approximation.size())) {
            throw WaveletError("2D approximation contains a non-finite coefficient");
        }
    }

    std::size_t input_rows = decomposition.original_rows;
    std::size_t input_cols = decomposition.original_cols;
    for (std::size_t level = 0; level < decomposition.level_sizes.size(); ++level) {
        const std::size_t expected_rows =
            coefficient_length(input_rows, filters.dec_lo.size(), mode);
        const std::size_t expected_cols =
            coefficient_length(input_cols, filters.dec_lo.size(), mode);
        if (decomposition.level_sizes[level] != std::make_pair(expected_rows, expected_cols)) {
            throw WaveletError("2D decomposition level size metadata is inconsistent");
        }
        for (const auto& band : decomposition.details[level]) {
            if (band.size() != expected_rows * expected_cols) {
                throw WaveletError("2D detail coefficient size does not match metadata");
            }
            if (!decomposition.coefficients_validated) {
                if (!all_finite(band.data(), band.size())) {
                    throw WaveletError("2D detail coefficients contain a non-finite value");
                }
            }
        }
        input_rows = expected_rows;
        input_cols = expected_cols;
    }
}

} // namespace

FilterBank::FilterBank(std::vector<double> low_decomposition,
                       std::vector<double> high_decomposition,
                       std::vector<double> low_reconstruction,
                       std::vector<double> high_reconstruction)
    : dec_lo(std::move(low_decomposition)),
      dec_hi(std::move(high_decomposition)),
      rec_lo(std::move(low_reconstruction)),
      rec_hi(std::move(high_reconstruction)) {}

FilterBank FilterBank::orthogonal_from_lowpass(std::vector<double> lowpass) {
    if (lowpass.size() < 2) {
        throw WaveletError("orthogonal low-pass filter must have at least two taps");
    }
    if (!all_finite(lowpass.data(), lowpass.size())) {
        throw WaveletError("orthogonal low-pass filter contains a non-finite coefficient");
    }

    const std::size_t length = lowpass.size();
    std::vector<double> high(length);
    for (std::size_t n = 0; n < length; ++n) {
        const double sign = (n % 2 == 0) ? -1.0 : 1.0;
        high[n] = sign * lowpass[length - 1 - n];
    }

    FilterBank result;
    result.dec_lo = std::move(lowpass);
    result.dec_hi = std::move(high);
    result.rec_lo.assign(result.dec_lo.rbegin(), result.dec_lo.rend());
    result.rec_hi.assign(result.dec_hi.rbegin(), result.dec_hi.rend());
    return result;
}

FilterBank FilterBank::haar() {
    const double a = 0.707106781186547524400844362104849039;
    return orthogonal_from_lowpass({a, a});
}

FilterBank FilterBank::daubechies(int order) {
    switch (order) {
    case 1:
        return haar();
    case 2:
        return orthogonal_from_lowpass({
            -0.12940952255126045,
             0.22414386804201333,
             0.83651630373780805,
             0.48296291314453427});
    case 3:
        return orthogonal_from_lowpass({
             0.035226291885709561,
            -0.0854412738820267,
            -0.13501102001025472,
             0.4598775021184916,
             0.80689150931109288,
             0.33267055295008274});
    case 4:
        return orthogonal_from_lowpass({
            -0.01059740178506904,
             0.032883011666885217,
             0.030841381835560799,
            -0.18703481171909322,
            -0.027983769416860017,
             0.63088076792985903,
             0.71484657055291589,
             0.23037781330889659});
    case 5:
        return orthogonal_from_lowpass({
             0.003335725285473773,
            -0.012580751999082001,
            -0.0062414902127982952,
             0.077571493840045747,
            -0.032244869584638416,
            -0.242294887066382,
             0.13842814590132058,
             0.72430852843777305,
             0.60382926979718965,
             0.16010239797419293});
    case 6:
        return orthogonal_from_lowpass({
            -0.0010773010853084802,
             0.0047772575109455125,
             0.00055384220116150317,
            -0.031582039317486058,
             0.027522865530305717,
             0.097501605587322987,
            -0.12976686756726161,
            -0.22626469396543997,
             0.31525035170919774,
             0.75113390802109548,
             0.494623890398453,
             0.11154074335010947});
    case 7:
        return orthogonal_from_lowpass({
             0.00035371379997452078,
            -0.0018016407040474937,
             0.00042957797292136603,
             0.012550998556099849,
            -0.016574541630666847,
            -0.038029936935014545,
             0.080612609151083106,
             0.071309219266830426,
            -0.22403618499387495,
            -0.14390600392856537,
             0.46978228740519301,
             0.72913209084623531,
             0.39653931948191751,
             0.077852054085009226});
    case 8:
        return orthogonal_from_lowpass({
            -0.00011747678412476971,
             0.00067544940645056998,
            -0.00039174037337694553,
            -0.0048703529934515828,
             0.0087460940474057749,
             0.01398102791739831,
            -0.044088253930794748,
            -0.017369301001807627,
             0.12874742662047842,
             0.00047248457391367582,
            -0.28401554296154707,
            -0.015829105256349466,
             0.58535468365420662,
             0.67563073629728998,
             0.3128715909143,
             0.054415842243104022});
    case 9:
        return orthogonal_from_lowpass({
             3.9347320316271535e-05,
            -0.00025196318894270964,
             0.0002303857635231954,
             0.0018476468830562242,
            -0.0042815036824634294,
            -0.0047232047577513668,
             0.022361662123679023,
             0.00025094711483150954,
            -0.067632829061330058,
             0.030725681479333841,
             0.1485407493381054,
            -0.096840783222975374,
            -0.2932737832791758,
             0.13319738582500923,
             0.65728807805129985,
             0.60482312369011082,
             0.24383467461259009,
             0.03807794736387831});
    case 10:
        return orthogonal_from_lowpass({
            -1.3264202894521249e-05,
             9.3588670320069646e-05,
            -0.00011646685512928569,
            -0.00068585669495971108,
             0.0019924052951850535,
             0.0013953517470529047,
            -0.010733175483330564,
             0.0036065535669560843,
             0.033212674059341217,
            -0.02945753682187624,
            -0.071394147166396346,
             0.093057364603571294,
             0.12736934033579439,
            -0.19594627437737824,
            -0.24984642432731477,
             0.2811723436605772,
             0.68845903945360365,
             0.52720118893172574,
             0.18817680007769166,
             0.026670057900555568});
    default:
        throw WaveletError("only Daubechies orders 1 through 10 are built in; "
                           "supply a custom FilterBank for other filters");
    }
}

FilterBank FilterBank::named(std::string_view name) {
    const std::string normalized = lower_ascii(name);
    if (normalized == "haar" || normalized == "db1" || normalized == "daubechies1") {
        return haar();
    }
    if (normalized == "db2" || normalized == "daubechies2") {
        return daubechies(2);
    }
    if (normalized == "db3" || normalized == "daubechies3") {
        return daubechies(3);
    }
    if (normalized == "db4" || normalized == "daubechies4") {
        return daubechies(4);
    }
    if (normalized == "db5" || normalized == "daubechies5") {
        return daubechies(5);
    }
    if (normalized == "db6" || normalized == "daubechies6") {
        return daubechies(6);
    }
    if (normalized == "db7" || normalized == "daubechies7") {
        return daubechies(7);
    }
    if (normalized == "db8" || normalized == "daubechies8") {
        return daubechies(8);
    }
    if (normalized == "db9" || normalized == "daubechies9") {
        return daubechies(9);
    }
    if (normalized == "db10" || normalized == "daubechies10") {
        return daubechies(10);
    }
    throw WaveletError("unsupported built-in wavelet filter name: " + std::string(name));
}

std::size_t FilterBank::decomposition_length() const noexcept {
    return dec_lo.size();
}

std::size_t FilterBank::reconstruction_length() const noexcept {
    return rec_lo.size();
}

bool FilterBank::valid() const noexcept {
    return !dec_lo.empty() && dec_lo.size() == dec_hi.size() &&
           !rec_lo.empty() && rec_lo.size() == rec_hi.size() &&
           dec_lo.size() >= 2 && rec_lo.size() >= 2;
}

BoundaryMode parse_boundary_mode(std::string_view name) {
    const std::string normalized = lower_ascii(name);
    if (normalized == "zero" || normalized == "zeros" || normalized == "zpd" ||
        normalized == "zeropadding" || normalized == "zero-padding") {
        return BoundaryMode::Zero;
    }
    if (normalized == "sym" || normalized == "symmetric" ||
        normalized == "reflection" || normalized == "symmetricreflection") {
        return BoundaryMode::Symmetric;
    }
    if (normalized == "per" || normalized == "periodic" ||
        normalized == "periodicextension") {
        return BoundaryMode::Periodic;
    }
    if (normalized == "periodization" || normalized == "nonredundantperiodization") {
        return BoundaryMode::Periodization;
    }
    if (normalized == "reflect" || normalized == "whole-sample-symmetric") {
        return BoundaryMode::Reflect;
    }
    throw WaveletError("unsupported boundary mode: " + std::string(name));
}

std::string boundary_mode_name(BoundaryMode mode) {
    switch (mode) {
    case BoundaryMode::Zero:
        return "zero";
    case BoundaryMode::Symmetric:
        return "symmetric";
    case BoundaryMode::Periodic:
        return "periodic";
    case BoundaryMode::Reflect:
        return "reflect";
    case BoundaryMode::Periodization:
        return "periodization";
    }
    throw WaveletError("invalid boundary mode value");
}

WaveletTransform::WaveletTransform(FilterBank filters, BoundaryMode mode)
    : filters_(std::move(filters)), mode_(mode) {
    validate_filters(filters_);
    switch (mode_) {
    case BoundaryMode::Zero:
    case BoundaryMode::Symmetric:
    case BoundaryMode::Periodic:
    case BoundaryMode::Reflect:
    case BoundaryMode::Periodization:
        break;
    default:
        throw WaveletError("unsupported boundary mode value");
    }
}

Decomposition1D WaveletTransform::decompose(const double* data, std::size_t size,
                                            int levels) const {
    if (data == nullptr || size == 0) {
        throw WaveletError("input signal is empty");
    }
    validate_levels(levels);
    if (!all_finite(data, size)) {
        throw WaveletError("input signal contains a non-finite value");
    }

    Decomposition1D result;
    result.original_size = size;
    result.level_sizes.reserve(static_cast<std::size_t>(levels));
    result.details.reserve(static_cast<std::size_t>(levels));

    const std::size_t filter_length = filters_.dec_lo.size();
    std::vector<double> current;
    std::vector<double> approximation;
    std::vector<double> details;
    std::vector<double> extended_scratch;
    std::vector<double> low_reversed;
    std::vector<double> high_reversed;
    const double* source = data;
    std::size_t source_size = size;

    for (int level = 0; level < levels; ++level) {
        const std::size_t next_size =
            coefficient_length(source_size, filter_length, mode_);
        approximation.resize(next_size);
        details.resize(next_size);
        forward_level(source, source_size, filters_, mode_,
                      extended_scratch, low_reversed, high_reversed,
                      approximation.data(), details.data());
        result.level_sizes.push_back(next_size);
        result.details.push_back(std::move(details));
        current.swap(approximation);
        source = current.data();
        source_size = next_size;
    }

    result.approximation = std::move(current);
    result.coefficients_validated = true;
    return result;
}

Decomposition1D WaveletTransform::decompose(const std::vector<double>& data,
                                            int levels) const {
    return decompose(data.data(), data.size(), levels);
}

std::vector<double> WaveletTransform::reconstruct(
    const Decomposition1D& decomposition) const {
    validate_decomposition_structure(decomposition, filters_, mode_);

    std::size_t approximation_size = decomposition.level_sizes.back();
    std::vector<double> current = decomposition.approximation;
    std::vector<double> reconstructed;
    reconstructed.reserve(decomposition.original_size);

    for (std::size_t reverse_level = decomposition.details.size();
         reverse_level > 0; --reverse_level) {
        const std::size_t level = reverse_level - 1;
        const std::size_t output_size =
            level == 0 ? decomposition.original_size : decomposition.level_sizes[level - 1];
        std::size_t inverse_output_size = output_size;
        if (mode_ == BoundaryMode::Periodization) {
            inverse_output_size = padded_periodic_size(approximation_size * 2);
        }
        reconstructed.resize(inverse_output_size);
        inverse_level(current.data(), decomposition.details[level].data(),
                      approximation_size, inverse_output_size, filters_, mode_,
                      reconstructed.data());
        reconstructed.resize(output_size);
        current.swap(reconstructed);
        approximation_size = output_size;
    }

    return current;
}

std::vector<double> WaveletTransform::reconstruct(
    const double* approximation, const std::vector<std::vector<double>>& details,
    std::size_t original_size, const std::vector<std::size_t>& level_sizes) const {
    if (approximation == nullptr || original_size == 0) {
        throw WaveletError("reconstruction input is empty");
    }
    if (level_sizes.empty()) {
        throw WaveletError("reconstruction level metadata is empty");
    }
    Decomposition1D temporary;
    temporary.original_size = original_size;
    temporary.level_sizes = level_sizes;
    temporary.details = details;
    temporary.approximation.assign(approximation,
                                   approximation + level_sizes.back());
    return reconstruct(temporary);
}

Decomposition2D WaveletTransform::decompose2d(const double* data, std::size_t rows,
                                              std::size_t cols, int levels) const {
    if (data == nullptr || rows == 0 || cols == 0) {
        throw WaveletError("input image is empty");
    }
    validate_levels(levels);
    if (rows > std::numeric_limits<std::size_t>::max() / cols) {
        throw WaveletError("image dimensions overflow the address space");
    }
    const std::size_t total = rows * cols;
    if (!all_finite(data, total)) {
        throw WaveletError("input image contains a non-finite value");
    }

    Decomposition2D result;
    result.original_rows = rows;
    result.original_cols = cols;
    result.level_sizes.reserve(static_cast<std::size_t>(levels));
    result.details.reserve(static_cast<std::size_t>(levels));

    const std::size_t filter_length = filters_.dec_lo.size();
    std::vector<double> current;
    std::size_t current_rows = rows;
    std::size_t current_cols = cols;
    const double* current_data = data;
    std::vector<double> row_low;
    std::vector<double> row_high;
    std::vector<double> column_buffer(rows);
    std::vector<double> column_low(rows);
    std::vector<double> column_high(rows);
    std::vector<double> extended_scratch;
    std::vector<double> low_reversed;
    std::vector<double> high_reversed;

    for (int level = 0; level < levels; ++level) {
        const std::size_t next_cols =
            coefficient_length(current_cols, filter_length, mode_);
        const std::size_t next_rows =
            coefficient_length(current_rows, filter_length, mode_);
        row_low.resize(current_rows * next_cols);
        row_high.resize(current_rows * next_cols);

        for (std::size_t row = 0; row < current_rows; ++row) {
            forward_level(current_data + row * current_cols, current_cols,
                          filters_, mode_,
                          extended_scratch, low_reversed, high_reversed,
                          row_low.data() + row * next_cols,
                          row_high.data() + row * next_cols);
        }

        std::array<std::vector<double>, 3> bands{
            make_subband(next_rows, next_cols),
            make_subband(next_rows, next_cols),
            make_subband(next_rows, next_cols)};
        std::vector<double> next_approximation = make_subband(next_rows, next_cols);

        for (std::size_t col = 0; col < next_cols; ++col) {
            for (std::size_t row = 0; row < current_rows; ++row) {
                column_buffer[row] = row_low[row * next_cols + col];
            }
            forward_level(column_buffer.data(), current_rows, filters_, mode_,
                          extended_scratch, low_reversed, high_reversed,
                          column_low.data(), column_high.data());
            for (std::size_t row = 0; row < next_rows; ++row) {
                next_approximation[row * next_cols + col] = column_low[row];
                bands[1][row * next_cols + col] = column_high[row];
            }

            for (std::size_t row = 0; row < current_rows; ++row) {
                column_buffer[row] = row_high[row * next_cols + col];
            }
            forward_level(column_buffer.data(), current_rows, filters_, mode_,
                          extended_scratch, low_reversed, high_reversed,
                          column_low.data(), column_high.data());
            for (std::size_t row = 0; row < next_rows; ++row) {
                bands[0][row * next_cols + col] = column_low[row];
                bands[2][row * next_cols + col] = column_high[row];
            }
        }

        result.level_sizes.emplace_back(next_rows, next_cols);
        result.details.push_back(std::move(bands));
        current = std::move(next_approximation);
        current_data = current.data();
        current_rows = next_rows;
        current_cols = next_cols;
    }

    result.approximation = std::move(current);
    result.coefficients_validated = true;
    return result;
}

Decomposition2D WaveletTransform::decompose2d(const std::vector<double>& data,
                                              std::size_t rows, std::size_t cols,
                                              int levels) const {
    if (rows > std::numeric_limits<std::size_t>::max() / std::max<std::size_t>(cols, 1)) {
        throw WaveletError("image dimensions overflow the address space");
    }
    if (data.size() != rows * cols) {
        throw WaveletError("input image size does not equal rows * columns");
    }
    return decompose2d(data.data(), rows, cols, levels);
}

std::vector<double> WaveletTransform::reconstruct2d(
    const Decomposition2D& decomposition) const {
    validate_decomposition2d_structure(decomposition, filters_, mode_);

    std::size_t current_rows;
    std::size_t current_cols;
    std::vector<double> current = decomposition.approximation;
    current_rows = decomposition.level_sizes.back().first;
    current_cols = decomposition.level_sizes.back().second;

    std::vector<double> row_low;
    std::vector<double> row_high;
    std::vector<double> column_low(current_rows);
    std::vector<double> column_high(current_rows);
    std::vector<double> column_reconstructed;
    std::vector<double> row_reconstructed;
    std::vector<double> reconstructed;

    auto inverse_output_size = [this](std::size_t coefficient_size,
                                      std::size_t target_size) {
        if (mode_ == BoundaryMode::Periodization) {
            return coefficient_size * 2;
        }
        return target_size;
    };

    for (std::size_t reverse_level = decomposition.details.size();
         reverse_level > 0; --reverse_level) {
        const std::size_t level = reverse_level - 1;
        const std::size_t output_rows =
            level == 0 ? decomposition.original_rows
                       : decomposition.level_sizes[level - 1].first;
        const std::size_t output_cols =
            level == 0 ? decomposition.original_cols
                       : decomposition.level_sizes[level - 1].second;

        const std::array<std::vector<double>, 3>& bands = decomposition.details[level];
        column_low.resize(current_rows);
        column_high.resize(current_rows);
        row_low.resize(output_rows * current_cols);
        row_high.resize(output_rows * current_cols);
        column_reconstructed.resize(inverse_output_size(current_rows, output_rows));

        for (std::size_t col = 0; col < current_cols; ++col) {
            for (std::size_t row = 0; row < current_rows; ++row) {
                column_low[row] = current[row * current_cols + col];
                column_high[row] = bands[1][row * current_cols + col];
            }
            inverse_level(column_low.data(), column_high.data(), current_rows,
                          column_reconstructed.size(), filters_, mode_,
                          column_reconstructed.data());
            for (std::size_t row = 0; row < output_rows; ++row) {
                row_low[row * current_cols + col] = column_reconstructed[row];
            }

            for (std::size_t row = 0; row < current_rows; ++row) {
                column_low[row] = bands[0][row * current_cols + col];
                column_high[row] = bands[2][row * current_cols + col];
            }
            inverse_level(column_low.data(), column_high.data(), current_rows,
                          column_reconstructed.size(), filters_, mode_,
                          column_reconstructed.data());
            for (std::size_t row = 0; row < output_rows; ++row) {
                row_high[row * current_cols + col] = column_reconstructed[row];
            }
        }

        reconstructed.resize(output_rows * output_cols);
        for (std::size_t row = 0; row < output_rows; ++row) {
            const double* low_row = row_low.data() + row * current_cols;
            const double* high_row = row_high.data() + row * current_cols;
            row_reconstructed.resize(inverse_output_size(current_cols, output_cols));
            inverse_level(low_row, high_row, current_cols, row_reconstructed.size(),
                          filters_, mode_, row_reconstructed.data());
            std::copy(row_reconstructed.begin(),
                      row_reconstructed.begin() + static_cast<std::ptrdiff_t>(output_cols),
                      reconstructed.begin() + static_cast<std::ptrdiff_t>(row * output_cols));
        }

        current = std::move(reconstructed);
        current_rows = output_rows;
        current_cols = output_cols;
    }

    return current;
}

std::vector<double> WaveletTransform::reconstruct2d(
    const double* approximation,
    const std::vector<std::array<std::vector<double>, 3>>& details,
    std::size_t original_rows, std::size_t original_cols,
    const std::vector<std::pair<std::size_t, std::size_t>>& level_sizes) const {
    if (approximation == nullptr || original_rows == 0 || original_cols == 0) {
        throw WaveletError("2D reconstruction input is empty");
    }
    if (level_sizes.empty()) {
        throw WaveletError("2D reconstruction level metadata is empty");
    }
    Decomposition2D temporary;
    temporary.original_rows = original_rows;
    temporary.original_cols = original_cols;
    temporary.level_sizes = level_sizes;
    temporary.details = details;
    temporary.approximation.assign(approximation, approximation + level_sizes.back().first *
                                      level_sizes.back().second);
    return reconstruct2d(temporary);
}

Decomposition1D decompose1d(const std::vector<double>& data, const FilterBank& filters,
                            BoundaryMode mode, int levels) {
    return WaveletTransform(filters, mode).decompose(data, levels);
}

std::vector<double> reconstruct1d(const Decomposition1D& decomposition,
                                  const FilterBank& filters, BoundaryMode mode) {
    return WaveletTransform(filters, mode).reconstruct(decomposition);
}

Decomposition2D decompose2d(const std::vector<double>& data, std::size_t rows,
                            std::size_t cols, const FilterBank& filters,
                            BoundaryMode mode, int levels) {
    return WaveletTransform(filters, mode).decompose2d(data, rows, cols, levels);
}

std::vector<double> reconstruct2d(const Decomposition2D& decomposition,
                                  const FilterBank& filters, BoundaryMode mode) {
    return WaveletTransform(filters, mode).reconstruct2d(decomposition);
}

} // namespace wavelet
} // namespace gsb
