#include "gsb/convolution.hpp"

#include <Accelerate/Accelerate.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace gsb {

namespace {

constexpr size_t kDirect1DOperationLimit = 30'000'000;
constexpr size_t kDirect2DOperationLimit = 250000;

bool finite_range(const double* values, size_t count) {
    if (values == nullptr) return count == 0;
    for (size_t i = 0; i < count; ++i) {
        if (!std::isfinite(values[i])) return false;
    }
    return true;
}

size_t add_size(size_t a, size_t b, const char* message) {
    if (a > std::numeric_limits<size_t>::max() - b) {
        throw ConvolutionError(message);
    }
    return a + b;
}

size_t multiply_size(size_t a, size_t b, const char* message) {
    if (b != 0 && a > std::numeric_limits<size_t>::max() / b) {
        throw ConvolutionError(message);
    }
    return a * b;
}

size_t choose_dft_length(size_t required, bool compact_mixed) {
    if (required == 0) throw ConvolutionError("DFT length requirement is zero");
    size_t best = std::numeric_limits<size_t>::max();
    for (unsigned exponent = 0; exponent < 63; ++exponent) {
        size_t power = size_t(1) << exponent;
        if (power >= required) best = std::min(best, power);
        if (exponent >= 4) {
            const size_t factors_3[] = {3UL};
            const size_t factors_all[] = {3UL, 5UL, 15UL};
            const size_t* factors = compact_mixed ? factors_all : factors_3;
            size_t factor_count = compact_mixed ? 3 : 1;
            for (size_t factor_index = 0; factor_index < factor_count; ++factor_index) {
                size_t factor = factors[factor_index];
                unsigned __int128 mixed = static_cast<unsigned __int128>(factor) * power;
                if (mixed >= required &&
                    mixed <= static_cast<unsigned __int128>(std::numeric_limits<size_t>::max())) {
                    best = std::min(best, static_cast<size_t>(mixed));
                }
            }
        }
    }
    if (best == std::numeric_limits<size_t>::max()) {
        throw ConvolutionError("unsupported DFT length");
    }
    return std::max<size_t>(best, 2);
}

size_t resolve_anchor_1d(size_t kernel_size, const OutputSpec& spec) {
    if (kernel_size == 0) throw ConvolutionError("kernel length must be positive");
    if (spec.center_anchor) return (kernel_size - 1) / 2;
    if (spec.anchor_row >= kernel_size) {
        throw ConvolutionError("1D anchor is outside the kernel");
    }
    return spec.anchor_row;
}

void resolve_anchors_2d(size_t kernel_rows, size_t kernel_cols, const OutputSpec& spec,
                        size_t& anchor_row, size_t& anchor_col) {
    if (kernel_rows == 0 || kernel_cols == 0) {
        throw ConvolutionError("kernel dimensions must be positive");
    }
    if (spec.center_anchor) {
        anchor_row = (kernel_rows - 1) / 2;
        anchor_col = (kernel_cols - 1) / 2;
        return;
    }
    if (spec.anchor_row >= kernel_rows || spec.anchor_col >= kernel_cols) {
        throw ConvolutionError("2D anchor is outside the kernel");
    }
    anchor_row = spec.anchor_row;
    anchor_col = spec.anchor_col;
}

size_t full_index_1d(ConvMode mode, size_t output_index, size_t kernel_size, size_t anchor) {
    switch (mode) {
        case ConvMode::Full:
            return output_index;
        case ConvMode::Same:
            return output_index + anchor;
        case ConvMode::Valid:
            return output_index + kernel_size - 1;
    }
    throw ConvolutionError("unknown convolution mode");
}

void full_index_2d(ConvMode mode, size_t output_row, size_t output_col,
                   size_t kernel_rows, size_t kernel_cols,
                   size_t anchor_row, size_t anchor_col,
                   size_t& full_row, size_t& full_col) {
    switch (mode) {
        case ConvMode::Full:
            full_row = output_row;
            full_col = output_col;
            break;
        case ConvMode::Same:
            full_row = output_row + anchor_row;
            full_col = output_col + anchor_col;
            break;
        case ConvMode::Valid:
            full_row = output_row + kernel_rows - 1;
            full_col = output_col + kernel_cols - 1;
            break;
    }
}

void direct_convolve_1d(const double* signal, size_t signal_size,
                        const double* kernel, size_t kernel_size,
                        const OutputSpec& spec, double* output) {
    size_t anchor = resolve_anchor_1d(kernel_size, spec);
    size_t output_count = output_size_1d(signal_size, kernel_size, spec.mode);
    for (size_t i = 0; i < output_count; ++i) {
        size_t full_index = full_index_1d(spec.mode, i, kernel_size, anchor);
        double accumulator = 0.0;
        for (size_t j = 0; j < kernel_size; ++j) {
            ptrdiff_t signal_index = static_cast<ptrdiff_t>(full_index) -
                                      static_cast<ptrdiff_t>(j);
            if (signal_index >= 0 &&
                static_cast<size_t>(signal_index) < signal_size) {
                accumulator += kernel[j] * signal[static_cast<size_t>(signal_index)];
            }
        }
        output[i] = accumulator;
    }
}

void direct_convolve_2d(const double* field, size_t field_rows, size_t field_cols,
                       const double* kernel, size_t kernel_rows, size_t kernel_cols,
                       const OutputSpec& spec, double* output) {
    size_t anchor_row = 0, anchor_col = 0;
    resolve_anchors_2d(kernel_rows, kernel_cols, spec, anchor_row, anchor_col);
    size_t output_rows = 0, output_cols = 0;
    output_shape_2d(field_rows, field_cols, kernel_rows, kernel_cols,
                     spec.mode, output_rows, output_cols);
    for (size_t out_row = 0; out_row < output_rows; ++out_row) {
        for (size_t out_col = 0; out_col < output_cols; ++out_col) {
            size_t full_row = 0, full_col = 0;
            full_index_2d(spec.mode, out_row, out_col, kernel_rows, kernel_cols,
                          anchor_row, anchor_col, full_row, full_col);
            double accumulator = 0.0;
            for (size_t ky = 0; ky < kernel_rows; ++ky) {
                ptrdiff_t field_row = static_cast<ptrdiff_t>(full_row) -
                                      static_cast<ptrdiff_t>(ky);
                if (field_row < 0 || static_cast<size_t>(field_row) >= field_rows) continue;
                for (size_t kx = 0; kx < kernel_cols; ++kx) {
                    ptrdiff_t field_col = static_cast<ptrdiff_t>(full_col) -
                                          static_cast<ptrdiff_t>(kx);
                    if (field_col < 0 ||
                        static_cast<size_t>(field_col) >= field_cols) continue;
                    accumulator += kernel[ky * kernel_cols + kx] *
                                    field[static_cast<size_t>(field_row) * field_cols +
                                          static_cast<size_t>(field_col)];
                }
            }
            output[out_row * output_cols + out_col] = accumulator;
        }
    }
}

class RealDft1D {
public:
    explicit RealDft1D(size_t length) {
        forward_ = vDSP_DFT_zrop_CreateSetupD(nullptr, length, vDSP_DFT_FORWARD);
        inverse_ = vDSP_DFT_zrop_CreateSetupD(forward_, length, vDSP_DFT_INVERSE);
        if (forward_ == nullptr || inverse_ == nullptr) {
            throw ConvolutionError("could not create double-precision real DFT setup");
        }
    }
    ~RealDft1D() {
        vDSP_DFT_DestroySetupD(inverse_);
        vDSP_DFT_DestroySetupD(forward_);
    }
    RealDft1D(const RealDft1D&) = delete;
    RealDft1D& operator=(const RealDft1D&) = delete;

    void forward(double* real_part, double* imaginary_part) const {
        vDSP_DFT_ExecuteD(forward_, real_part, imaginary_part,
                           real_part, imaginary_part);
    }
    void inverse(double* real_part, double* imaginary_part) const {
        vDSP_DFT_ExecuteD(inverse_, real_part, imaginary_part,
                           real_part, imaginary_part);
    }

    vDSP_DFT_SetupD forward_ = nullptr;
    vDSP_DFT_SetupD inverse_ = nullptr;
};

class ComplexDft1D {
public:
    explicit ComplexDft1D(size_t length) {
        forward_ = vDSP_DFT_zop_CreateSetupD(nullptr, length, vDSP_DFT_FORWARD);
        inverse_ = vDSP_DFT_zop_CreateSetupD(forward_, length, vDSP_DFT_INVERSE);
        if (forward_ == nullptr || inverse_ == nullptr) {
            throw ConvolutionError("could not create double-precision complex DFT setup");
        }
    }
    ~ComplexDft1D() {
        vDSP_DFT_DestroySetupD(inverse_);
        vDSP_DFT_DestroySetupD(forward_);
    }
    ComplexDft1D(const ComplexDft1D&) = delete;
    ComplexDft1D& operator=(const ComplexDft1D&) = delete;

    void forward(double* real_part, double* imaginary_part) const {
        vDSP_DFT_ExecuteD(forward_, real_part, imaginary_part,
                           real_part, imaginary_part);
    }
    void inverse(double* real_part, double* imaginary_part) const {
        vDSP_DFT_ExecuteD(inverse_, real_part, imaginary_part,
                           real_part, imaginary_part);
    }

    vDSP_DFT_SetupD forward_ = nullptr;
    vDSP_DFT_SetupD inverse_ = nullptr;
};

void multiply_packed_spectrum(std::vector<double>& signal_real,
                              std::vector<double>& signal_imag,
                              std::vector<double>& kernel_real,
                              std::vector<double>& kernel_imag) {
    signal_real[0] *= kernel_real[0];
    signal_imag[0] *= kernel_imag[0];
    const size_t half = signal_real.size();
    if (half > 1) {
        DSPDoubleSplitComplex signal{signal_real.data() + 1, signal_imag.data() + 1};
        DSPDoubleSplitComplex kernel{kernel_real.data() + 1, kernel_imag.data() + 1};
        DSPDoubleSplitComplex product{signal_real.data() + 1, signal_imag.data() + 1};
        vDSP_zvmulD(&signal, 1, &kernel, 1, &product, 1,
                    static_cast<vDSP_Length>(half - 1), 1);
    }
}

}  // namespace

size_t center_anchor_1d(size_t kernel_size) {
    if (kernel_size == 0) throw ConvolutionError("kernel length must be positive");
    return (kernel_size - 1) / 2;
}

void center_anchor_2d(size_t kernel_rows, size_t kernel_cols,
                     size_t& anchor_row, size_t& anchor_col) {
    if (kernel_rows == 0 || kernel_cols == 0) {
        throw ConvolutionError("kernel dimensions must be positive");
    }
    anchor_row = (kernel_rows - 1) / 2;
    anchor_col = (kernel_cols - 1) / 2;
}

size_t output_size_1d(size_t signal_size, size_t kernel_size, ConvMode mode) {
    if (signal_size == 0) throw ConvolutionError("signal length must be positive");
    if (kernel_size == 0) throw ConvolutionError("kernel length must be positive");
    switch (mode) {
        case ConvMode::Full:
            return add_size(signal_size, kernel_size - 1, "1D convolution size overflow");
        case ConvMode::Same:
            return signal_size;
        case ConvMode::Valid:
            return signal_size >= kernel_size ? signal_size - kernel_size + 1 : 0;
    }
    throw ConvolutionError("unknown convolution mode");
}

void output_shape_2d(size_t field_rows, size_t field_cols,
                     size_t kernel_rows, size_t kernel_cols,
                     ConvMode mode, size_t& output_rows, size_t& output_cols) {
    if (field_rows == 0 || field_cols == 0) {
        throw ConvolutionError("field dimensions must be positive");
    }
    if (kernel_rows == 0 || kernel_cols == 0) {
        throw ConvolutionError("kernel dimensions must be positive");
    }
    switch (mode) {
        case ConvMode::Full:
            output_rows = add_size(field_rows, kernel_rows - 1, "2D convolution row overflow");
            output_cols = add_size(field_cols, kernel_cols - 1, "2D convolution column overflow");
            break;
        case ConvMode::Same:
            output_rows = field_rows;
            output_cols = field_cols;
            break;
        case ConvMode::Valid:
            output_rows = field_rows >= kernel_rows ? field_rows - kernel_rows + 1 : 0;
            output_cols = field_cols >= kernel_cols ? field_cols - kernel_cols + 1 : 0;
            break;
    }
}

struct ConvolutionPlan1D::Impl {
    size_t kernel_size = 0;
    size_t signal_hint = 0;
    size_t fft_length = 0;
    size_t packed_length = 0;
    bool use_fft = false;
    std::vector<double> kernel;
    std::vector<double> kernel_real;
    std::vector<double> kernel_imag;
    std::unique_ptr<RealDft1D> dft;

    Impl(const double* kernel_pointer, size_t kernel_length, size_t signal_length_hint)
        : kernel_size(kernel_length), signal_hint(signal_length_hint),
          kernel() {
        if (kernel_pointer == nullptr) throw ConvolutionError("kernel pointer is null");
        if (kernel_length == 0) throw ConvolutionError("kernel length must be positive");
        if (signal_length_hint == 0) throw ConvolutionError("signal length must be positive");
        if (!finite_range(kernel_pointer, kernel_length)) {
            throw ConvolutionError("kernel contains NaN or infinite values");
        }
        kernel.assign(kernel_pointer, kernel_pointer + kernel_length);
        size_t operations = multiply_size(signal_length_hint, kernel_length,
                                          "1D convolution size overflow");
        use_fft = kernel_length > 1 && operations > kDirect1DOperationLimit;
        if (!use_fft) return;

        size_t required = add_size(signal_length_hint, kernel_length - 1,
                                   "1D FFT length overflow");
        fft_length = choose_dft_length(required, false);
        packed_length = fft_length / 2;
        dft = std::make_unique<RealDft1D>(fft_length);
        kernel_real.assign(packed_length, 0.0);
        kernel_imag.assign(packed_length, 0.0);
        for (size_t j = 0; j < packed_length; ++j) {
            if (2 * j < kernel_size) kernel_real[j] = kernel[2 * j];
            if (2 * j + 1 < kernel_size) kernel_imag[j] = kernel[2 * j + 1];
        }
        dft->forward(kernel_real.data(), kernel_imag.data());
    }
};

ConvolutionPlan1D::ConvolutionPlan1D(const double* kernel, size_t kernel_size,
                                     size_t signal_size_hint)
    : impl_(std::make_unique<Impl>(kernel, kernel_size, signal_size_hint)) {}

ConvolutionPlan1D::~ConvolutionPlan1D() = default;
ConvolutionPlan1D::ConvolutionPlan1D(ConvolutionPlan1D&&) noexcept = default;
ConvolutionPlan1D& ConvolutionPlan1D::operator=(ConvolutionPlan1D&&) noexcept = default;

size_t ConvolutionPlan1D::kernel_size() const noexcept { return impl_->kernel_size; }
size_t ConvolutionPlan1D::signal_size_hint() const noexcept { return impl_->signal_hint; }

size_t ConvolutionPlan1D::output_size(size_t signal_size, const OutputSpec& spec) const {
    resolve_anchor_1d(impl_->kernel_size, spec);
    return gsb::output_size_1d(signal_size, impl_->kernel_size, spec.mode);
}

void ConvolutionPlan1D::apply(const double* signal, size_t signal_size,
                              double* output, const OutputSpec& spec) const {
    if (signal == nullptr) throw ConvolutionError("signal pointer is null");
    if (signal_size == 0) throw ConvolutionError("signal length must be positive");
    if (!finite_range(signal, signal_size)) {
        throw ConvolutionError("signal contains NaN or infinite values");
    }
    size_t anchor = resolve_anchor_1d(impl_->kernel_size, spec);
    size_t count = gsb::output_size_1d(signal_size, impl_->kernel_size, spec.mode);
    if (count == 0) return;
    if (output == nullptr) throw ConvolutionError("output pointer is null");

    if (!impl_->use_fft) {
        direct_convolve_1d(signal, signal_size, impl_->kernel.data(),
                           impl_->kernel_size, spec, output);
        return;
    }
    if (signal_size > impl_->signal_hint) {
        throw ConvolutionError("1D plan signal hint is too small");
    }

    const size_t half = impl_->packed_length;
    std::vector<double> signal_real(half, 0.0);
    std::vector<double> signal_imag(half, 0.0);
    for (size_t j = 0; j < half; ++j) {
        if (2 * j < signal_size) signal_real[j] = signal[2 * j];
        if (2 * j + 1 < signal_size) signal_imag[j] = signal[2 * j + 1];
    }

    impl_->dft->forward(signal_real.data(), signal_imag.data());
    multiply_packed_spectrum(signal_real, signal_imag,
                             impl_->kernel_real, impl_->kernel_imag);
    impl_->dft->inverse(signal_real.data(), signal_imag.data());

    const double scale = 1.0 / (4.0 * static_cast<double>(impl_->fft_length));
    for (size_t i = 0; i < count; ++i) {
        size_t full_index = full_index_1d(spec.mode, i, impl_->kernel_size, anchor);
        double value = (full_index & 1U)
                           ? signal_imag[full_index / 2]
                           : signal_real[full_index / 2];
        output[i] = value * scale;
    }
}

std::vector<double> ConvolutionPlan1D::apply_vector(const double* signal, size_t signal_size,
                                                     const OutputSpec& spec) const {
    size_t count = output_size(signal_size, spec);
    std::vector<double> result(count);
    if (count != 0) apply(signal, signal_size, result.data(), spec);
    return result;
}

struct ConvolutionPlan2D::Impl {
    size_t kernel_rows = 0;
    size_t kernel_cols = 0;
    size_t field_rows_hint = 0;
    size_t field_cols_hint = 0;
    size_t transform_cols = 0;
    size_t transform_rows = 0;
    size_t packed_cols = 0;
    bool use_fft = false;
    std::vector<double> kernel;
    std::unique_ptr<RealDft1D> row_dft;
    std::unique_ptr<ComplexDft1D> column_dft;
    std::vector<double> kernel_column_real;
    std::vector<double> kernel_column_imag;
    std::vector<double> kernel_boundary_0_real;
    std::vector<double> kernel_boundary_0_imag;
    std::vector<double> kernel_boundary_n_real;
    std::vector<double> kernel_boundary_n_imag;

    Impl(const double* kernel_pointer, size_t kr, size_t kc, size_t hr, size_t hc)
        : kernel_rows(kr), kernel_cols(kc), field_rows_hint(hr), field_cols_hint(hc),
          kernel() {
        if (kernel_pointer == nullptr) throw ConvolutionError("kernel pointer is null");
        if (kr == 0 || kc == 0) throw ConvolutionError("kernel dimensions must be positive");
        if (hr == 0 || hc == 0) throw ConvolutionError("field dimensions must be positive");
        if (!finite_range(kernel_pointer, kr * kc)) {
            throw ConvolutionError("kernel contains NaN or infinite values");
        }
        size_t kernel_count = multiply_size(kr, kc, "2D kernel size overflow");
        kernel.assign(kernel_pointer, kernel_pointer + kernel_count);
        unsigned __int128 operations = static_cast<unsigned __int128>(hr) * hc * kr * kc;
        use_fft = operations > kDirect2DOperationLimit;
        if (!use_fft) return;

        size_t required_columns = add_size(hc, kc - 1, "2D column FFT length overflow");
        size_t required_rows = add_size(hr, kr - 1, "2D row FFT length overflow");
        transform_cols = choose_dft_length(required_columns, true);
        transform_rows = choose_dft_length(required_rows, true);
        packed_cols = transform_cols / 2;

        row_dft = std::make_unique<RealDft1D>(transform_cols);
        column_dft = std::make_unique<ComplexDft1D>(transform_rows);

        std::vector<double> row_real(transform_rows * packed_cols, 0.0);
        std::vector<double> row_imag(transform_rows * packed_cols, 0.0);
        for (size_t y = 0; y < kernel_rows; ++y) {
            for (size_t j = 0; j < packed_cols; ++j) {
                if (2 * j < kernel_cols) {
                    row_real[y * packed_cols + j] = kernel[y * kernel_cols + 2 * j];
                }
                if (2 * j + 1 < kernel_cols) {
                    row_imag[y * packed_cols + j] = kernel[y * kernel_cols + 2 * j + 1];
                }
            }
        }
        for (size_t y = 0; y < transform_rows; ++y) {
            row_dft->forward(row_real.data() + y * packed_cols,
                             row_imag.data() + y * packed_cols);
        }

        const size_t regular_columns = packed_cols - 1;
        kernel_column_real.assign(regular_columns * transform_rows, 0.0);
        kernel_column_imag.assign(regular_columns * transform_rows, 0.0);
        std::vector<double> column_real(transform_rows);
        std::vector<double> column_imag(transform_rows);
        for (size_t j = 1; j < packed_cols; ++j) {
            for (size_t y = 0; y < transform_rows; ++y) {
                column_real[y] = row_real[y * packed_cols + j];
                column_imag[y] = row_imag[y * packed_cols + j];
            }
            column_dft->forward(column_real.data(), column_imag.data());
            size_t offset = (j - 1) * transform_rows;
            std::copy(column_real.begin(), column_real.end(),
                      kernel_column_real.begin() + offset);
            std::copy(column_imag.begin(), column_imag.end(),
                      kernel_column_imag.begin() + offset);
        }

        kernel_boundary_0_real.assign(transform_rows, 0.0);
        kernel_boundary_0_imag.assign(transform_rows, 0.0);
        kernel_boundary_n_real.assign(transform_rows, 0.0);
        kernel_boundary_n_imag.assign(transform_rows, 0.0);
        for (size_t y = 0; y < transform_rows; ++y) {
            kernel_boundary_0_real[y] = row_real[y * packed_cols];
            kernel_boundary_n_real[y] = row_imag[y * packed_cols];
        }
        column_dft->forward(kernel_boundary_0_real.data(), kernel_boundary_0_imag.data());
        column_dft->forward(kernel_boundary_n_real.data(), kernel_boundary_n_imag.data());
    }
};

ConvolutionPlan2D::ConvolutionPlan2D(const double* kernel, size_t kernel_rows, size_t kernel_cols,
                                      size_t field_rows_hint, size_t field_cols_hint)
    : impl_(std::make_unique<Impl>(kernel, kernel_rows, kernel_cols,
                                   field_rows_hint, field_cols_hint)) {}

ConvolutionPlan2D::~ConvolutionPlan2D() = default;
ConvolutionPlan2D::ConvolutionPlan2D(ConvolutionPlan2D&&) noexcept = default;
ConvolutionPlan2D& ConvolutionPlan2D::operator=(ConvolutionPlan2D&&) noexcept = default;

size_t ConvolutionPlan2D::kernel_rows() const noexcept { return impl_->kernel_rows; }
size_t ConvolutionPlan2D::kernel_cols() const noexcept { return impl_->kernel_cols; }
size_t ConvolutionPlan2D::field_rows_hint() const noexcept { return impl_->field_rows_hint; }
size_t ConvolutionPlan2D::field_cols_hint() const noexcept { return impl_->field_cols_hint; }

void ConvolutionPlan2D::output_shape(size_t field_rows, size_t field_cols,
                                   const OutputSpec& spec,
                                   size_t& output_rows, size_t& output_cols) const {
    size_t anchor_row = 0;
    size_t anchor_col = 0;
    resolve_anchors_2d(impl_->kernel_rows, impl_->kernel_cols, spec,
                        anchor_row, anchor_col);
    output_shape_2d(field_rows, field_cols, impl_->kernel_rows, impl_->kernel_cols,
                     spec.mode, output_rows, output_cols);
}

void ConvolutionPlan2D::apply(const double* field, size_t field_rows, size_t field_cols,
                             double* output, const OutputSpec& spec) const {
    if (field == nullptr) throw ConvolutionError("field pointer is null");
    if (field_rows == 0 || field_cols == 0) throw ConvolutionError("field dimensions must be positive");
    size_t field_count = multiply_size(field_rows, field_cols, "2D field size overflow");
    if (!finite_range(field, field_count)) {
        throw ConvolutionError("field contains NaN or infinite values");
    }
    size_t anchor_row = 0, anchor_col = 0;
    resolve_anchors_2d(impl_->kernel_rows, impl_->kernel_cols, spec, anchor_row, anchor_col);
    size_t output_rows = 0, output_cols = 0;
    output_shape_2d(field_rows, field_cols, impl_->kernel_rows, impl_->kernel_cols,
                     spec.mode, output_rows, output_cols);
    if (output_rows == 0 || output_cols == 0) return;
    if (output == nullptr) throw ConvolutionError("output pointer is null");

    if (!impl_->use_fft) {
        direct_convolve_2d(field, field_rows, field_cols, impl_->kernel.data(),
                           impl_->kernel_rows, impl_->kernel_cols, spec, output);
        return;
    }
    if (field_rows > impl_->field_rows_hint || field_cols > impl_->field_cols_hint) {
        throw ConvolutionError("2D plan field hint is too small");
    }

    const size_t rows = impl_->transform_rows;
    const size_t columns = impl_->transform_cols;
    const size_t packed = impl_->packed_cols;
    std::vector<double> row_real(rows * packed, 0.0);
    std::vector<double> row_imag(rows * packed, 0.0);
    for (size_t y = 0; y < field_rows; ++y) {
        for (size_t j = 0; j < packed; ++j) {
            if (2 * j < field_cols) {
                row_real[y * packed + j] = field[y * field_cols + 2 * j];
            }
            if (2 * j + 1 < field_cols) {
                row_imag[y * packed + j] = field[y * field_cols + 2 * j + 1];
            }
        }
    }
    for (size_t y = 0; y < rows; ++y) {
        impl_->row_dft->forward(row_real.data() + y * packed,
                                row_imag.data() + y * packed);
    }

    std::vector<double> column_real(rows);
    std::vector<double> column_imag(rows);
    DSPDoubleSplitComplex signal_column{column_real.data(), column_imag.data()};
    for (size_t j = 1; j < packed; ++j) {
        for (size_t y = 0; y < rows; ++y) {
            column_real[y] = row_real[y * packed + j];
            column_imag[y] = row_imag[y * packed + j];
        }
        impl_->column_dft->forward(column_real.data(), column_imag.data());
        size_t offset = (j - 1) * rows;
        DSPDoubleSplitComplex kernel_column{
            impl_->kernel_column_real.data() + offset,
            impl_->kernel_column_imag.data() + offset};
        vDSP_zvmulD(&signal_column, 1, &kernel_column, 1,
                    &signal_column, 1, static_cast<vDSP_Length>(rows), 1);
        impl_->column_dft->inverse(column_real.data(), column_imag.data());
        for (size_t y = 0; y < rows; ++y) {
            row_real[y * packed + j] = column_real[y];
            row_imag[y * packed + j] = column_imag[y];
        }
    }

    std::vector<double> boundary_0_real(rows, 0.0);
    std::vector<double> boundary_0_imag(rows, 0.0);
    std::vector<double> boundary_n_real(rows, 0.0);
    std::vector<double> boundary_n_imag(rows, 0.0);
    for (size_t y = 0; y < rows; ++y) {
        boundary_0_real[y] = row_real[y * packed];
        boundary_n_real[y] = row_imag[y * packed];
    }
    impl_->column_dft->forward(boundary_0_real.data(), boundary_0_imag.data());
    impl_->column_dft->forward(boundary_n_real.data(), boundary_n_imag.data());
    DSPDoubleSplitComplex signal_b0{boundary_0_real.data(), boundary_0_imag.data()};
    DSPDoubleSplitComplex kernel_b0{impl_->kernel_boundary_0_real.data(),
                                    impl_->kernel_boundary_0_imag.data()};
    DSPDoubleSplitComplex signal_bn{boundary_n_real.data(), boundary_n_imag.data()};
    DSPDoubleSplitComplex kernel_bn{impl_->kernel_boundary_n_real.data(),
                                    impl_->kernel_boundary_n_imag.data()};
    vDSP_zvmulD(&signal_b0, 1, &kernel_b0, 1, &signal_b0, 1,
                static_cast<vDSP_Length>(rows), 1);
    vDSP_zvmulD(&signal_bn, 1, &kernel_bn, 1, &signal_bn, 1,
                static_cast<vDSP_Length>(rows), 1);
    impl_->column_dft->inverse(boundary_0_real.data(), boundary_0_imag.data());
    impl_->column_dft->inverse(boundary_n_real.data(), boundary_n_imag.data());
    for (size_t y = 0; y < rows; ++y) {
        row_real[y * packed] = boundary_0_real[y];
        row_imag[y * packed] = boundary_n_real[y];
    }

    for (size_t y = 0; y < rows; ++y) {
        impl_->row_dft->inverse(row_real.data() + y * packed,
                                row_imag.data() + y * packed);
    }

    const double scale = 1.0 / (4.0 * static_cast<double>(columns * rows));
    for (size_t out_row = 0; out_row < output_rows; ++out_row) {
        for (size_t out_col = 0; out_col < output_cols; ++out_col) {
            size_t full_row = 0, full_col = 0;
            full_index_2d(spec.mode, out_row, out_col, impl_->kernel_rows, impl_->kernel_cols,
                          anchor_row, anchor_col, full_row, full_col);
            double value = (full_col & 1U)
                               ? row_imag[full_row * packed + full_col / 2]
                               : row_real[full_row * packed + full_col / 2];
            output[out_row * output_cols + out_col] = value * scale;
        }
    }
}

std::vector<double> ConvolutionPlan2D::apply_vector(const double* field, size_t field_rows,
                                                     size_t field_cols,
                                                     const OutputSpec& spec) const {
    size_t rows = 0, cols = 0;
    output_shape(field_rows, field_cols, spec, rows, cols);
    std::vector<double> result(multiply_size(rows, cols, "2D output size overflow"));
    if (rows != 0 && cols != 0) apply(field, field_rows, field_cols, result.data(), spec);
    return result;
}

std::vector<double> convolve1d(const double* signal, size_t signal_size,
                                const double* kernel, size_t kernel_size,
                                const Options& options) {
    if (options.correlation) {
        return correlate1d(signal, signal_size, kernel, kernel_size, options);
    }
    ConvolutionPlan1D plan(kernel, kernel_size, signal_size);
    OutputSpec spec = options;
    return plan.apply_vector(signal, signal_size, spec);
}

std::vector<double> correlate1d(const double* signal, size_t signal_size,
                                 const double* kernel, size_t kernel_size,
                                 const Options& options) {
    if (signal == nullptr || kernel == nullptr) {
        throw ConvolutionError("input pointer is null");
    }
    std::vector<double> flipped(kernel_size);
    for (size_t i = 0; i < kernel_size; ++i) {
        flipped[i] = kernel[kernel_size - 1 - i];
    }
    OutputSpec spec = options;
    if (spec.mode == ConvMode::Same) {
        size_t original_anchor = spec.center_anchor
                                    ? center_anchor_1d(kernel_size)
                                    : resolve_anchor_1d(kernel_size, spec);
        spec.center_anchor = false;
        spec.anchor_row = kernel_size - 1 - original_anchor;
    }
    ConvolutionPlan1D plan(flipped.data(), kernel_size, signal_size);
    return plan.apply_vector(signal, signal_size, spec);
}

std::vector<double> autocorrelate1d(const double* signal, size_t signal_size,
                                     const Options& options) {
    return correlate1d(signal, signal_size, signal, signal_size, options);
}

std::vector<double> convolve2d(const double* field, size_t field_rows, size_t field_cols,
                               const double* kernel, size_t kernel_rows, size_t kernel_cols,
                               const Options& options) {
    if (options.correlation) {
        return correlate2d(field, field_rows, field_cols, kernel, kernel_rows, kernel_cols,
                           options);
    }
    ConvolutionPlan2D plan(kernel, kernel_rows, kernel_cols, field_rows, field_cols);
    OutputSpec spec = options;
    return plan.apply_vector(field, field_rows, field_cols, spec);
}

std::vector<double> correlate2d(const double* field, size_t field_rows, size_t field_cols,
                                 const double* kernel, size_t kernel_rows, size_t kernel_cols,
                                 const Options& options) {
    if (field == nullptr || kernel == nullptr) throw ConvolutionError("input pointer is null");
    size_t kernel_count = multiply_size(kernel_rows, kernel_cols, "2D kernel size overflow");
    std::vector<double> flipped(kernel_count);
    for (size_t y = 0; y < kernel_rows; ++y) {
        for (size_t x = 0; x < kernel_cols; ++x) {
            flipped[y * kernel_cols + x] =
                kernel[(kernel_rows - 1 - y) * kernel_cols + (kernel_cols - 1 - x)];
        }
    }
    OutputSpec spec = options;
    if (spec.mode == ConvMode::Same) {
        size_t original_row = 0, original_col = 0;
        resolve_anchors_2d(kernel_rows, kernel_cols, spec, original_row, original_col);
        spec.center_anchor = false;
        spec.anchor_row = kernel_rows - 1 - original_row;
        spec.anchor_col = kernel_cols - 1 - original_col;
    }
    ConvolutionPlan2D plan(flipped.data(), kernel_rows, kernel_cols, field_rows, field_cols);
    return plan.apply_vector(field, field_rows, field_cols, spec);
}

std::vector<double> autocorrelate2d(const double* field, size_t field_rows, size_t field_cols,
                                    const Options& options) {
    return correlate2d(field, field_rows, field_cols, field, field_rows, field_cols, options);
}

}  // namespace gsb
