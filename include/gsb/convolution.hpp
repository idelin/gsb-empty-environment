#pragma once

#include <cstddef>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace gsb {

enum class ConvMode {
    Full,
    Same,
    Valid
};

struct OutputSpec {
    ConvMode mode = ConvMode::Same;
    bool center_anchor = true;
    size_t anchor_row = 0;
    size_t anchor_col = 0;
};

struct Options : OutputSpec {
    bool correlation = false;
};

class ConvolutionError : public std::runtime_error {
public:
    explicit ConvolutionError(const std::string& message) : std::runtime_error(message) {}
};

size_t output_size_1d(size_t signal_size, size_t kernel_size, ConvMode mode);
void output_shape_2d(size_t field_rows, size_t field_cols,
                     size_t kernel_rows, size_t kernel_cols,
                     ConvMode mode, size_t& output_rows, size_t& output_cols);

size_t center_anchor_1d(size_t kernel_size);
void center_anchor_2d(size_t kernel_rows, size_t kernel_cols,
                     size_t& anchor_row, size_t& anchor_col);

class ConvolutionPlan1D {
public:
    ConvolutionPlan1D(const double* kernel, size_t kernel_size, size_t signal_size_hint);
    ~ConvolutionPlan1D();
    ConvolutionPlan1D(const ConvolutionPlan1D&) = delete;
    ConvolutionPlan1D& operator=(const ConvolutionPlan1D&) = delete;
    ConvolutionPlan1D(ConvolutionPlan1D&&) noexcept;
    ConvolutionPlan1D& operator=(ConvolutionPlan1D&&) noexcept;

    size_t kernel_size() const noexcept;
    size_t signal_size_hint() const noexcept;
    size_t output_size(size_t signal_size, const OutputSpec& spec) const;
    void apply(const double* signal, size_t signal_size,
               double* output, const OutputSpec& spec) const;
    std::vector<double> apply_vector(const double* signal, size_t signal_size,
                                      const OutputSpec& spec) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class ConvolutionPlan2D {
public:
    ConvolutionPlan2D(const double* kernel, size_t kernel_rows, size_t kernel_cols,
                      size_t field_rows_hint, size_t field_cols_hint);
    ~ConvolutionPlan2D();
    ConvolutionPlan2D(const ConvolutionPlan2D&) = delete;
    ConvolutionPlan2D& operator=(const ConvolutionPlan2D&) = delete;
    ConvolutionPlan2D(ConvolutionPlan2D&&) noexcept;
    ConvolutionPlan2D& operator=(ConvolutionPlan2D&&) noexcept;

    size_t kernel_rows() const noexcept;
    size_t kernel_cols() const noexcept;
    size_t field_rows_hint() const noexcept;
    size_t field_cols_hint() const noexcept;
    void output_shape(size_t field_rows, size_t field_cols, const OutputSpec& spec,
                      size_t& output_rows, size_t& output_cols) const;
    void apply(const double* field, size_t field_rows, size_t field_cols,
               double* output, const OutputSpec& spec) const;
    std::vector<double> apply_vector(const double* field, size_t field_rows, size_t field_cols,
                                     const OutputSpec& spec) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

std::vector<double> convolve1d(const double* signal, size_t signal_size,
                                const double* kernel, size_t kernel_size,
                                const Options& options = {});

std::vector<double> correlate1d(const double* signal, size_t signal_size,
                                const double* kernel, size_t kernel_size,
                                const Options& options = {});

std::vector<double> autocorrelate1d(const double* signal, size_t signal_size,
                                    const Options& options = {});

std::vector<double> convolve2d(const double* field, size_t field_rows, size_t field_cols,
                               const double* kernel, size_t kernel_rows, size_t kernel_cols,
                               const Options& options = {});

std::vector<double> correlate2d(const double* field, size_t field_rows, size_t field_cols,
                                const double* kernel, size_t kernel_rows, size_t kernel_cols,
                                const Options& options = {});

std::vector<double> autocorrelate2d(const double* field, size_t field_rows, size_t field_cols,
                                    const Options& options = {});

}  // namespace gsb
