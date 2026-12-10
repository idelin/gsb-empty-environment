#include "fm_fused/fm_fused.hpp"
#include "fm_fused/fm_fused_c.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <random>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void Check(bool condition, const char* expression, const char* file, int line) {
  if (!condition) {
    ++g_failures;
    std::fprintf(stderr, "CHECK failed: %s (%s:%d)\n", expression, file, line);
  }
}

#define CHECK(condition) \
  Check(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

template <class T>
double ToDouble(T value) {
  return static_cast<double>(value);
}

struct ReferenceResult {
  std::vector<double> output;
  std::vector<double> grad_weights;
  std::vector<double> grad_embeddings;
};

template <class T>
ReferenceResult RunDoubleReference(
    const fm_fused::CsrInput<T, std::int32_t, std::int64_t>& csr,
    const fm_fused::EmbeddingTable<T>& table,
    const T* grad_output, double pair_scale) {
  const std::int64_t rows = csr.num_rows;
  const int dimension = table.dimension;
  const std::int64_t vocab = table.vocab_size;
  const std::int64_t stride =
      table.stride == 0 ? dimension : table.stride;
  const std::int64_t nnz = csr.row_ptr[rows];

  ReferenceResult result;
  result.output.assign(static_cast<std::size_t>(rows), 0.0);
  result.grad_weights.assign(static_cast<std::size_t>(nnz), 0.0);
  result.grad_embeddings.assign(
      static_cast<std::size_t>(vocab * stride), 0.0);

  std::vector<double> weights(static_cast<std::size_t>(nnz));
  std::vector<double> embeddings(
      static_cast<std::size_t>(vocab * stride));
  std::vector<double> upstream(static_cast<std::size_t>(rows));
  for (std::int64_t i = 0; i < nnz; ++i) {
    weights[static_cast<std::size_t>(i)] = ToDouble(csr.weights[i]);
  }
  for (std::int64_t i = 0; i < vocab * stride; ++i) {
    embeddings[static_cast<std::size_t>(i)] = ToDouble(table.data[i]);
  }
  for (std::int64_t r = 0; r < rows; ++r) {
    upstream[static_cast<std::size_t>(r)] = ToDouble(grad_output[r]);
  }

  for (std::int64_t row = 0; row < rows; ++row) {
    const std::int64_t begin = csr.row_ptr[row];
    const std::int64_t end = csr.row_ptr[row + 1];
    for (std::int64_t a = begin; a < end; ++a) {
      const std::int64_t id_a = csr.indices[a];
      for (std::int64_t b = a + 1; b < end; ++b) {
        const std::int64_t id_b = csr.indices[b];
        double embedding_dot = 0.0;
        for (int d = 0; d < dimension; ++d) {
          embedding_dot +=
              embeddings[static_cast<std::size_t>(id_a * stride + d)] *
              embeddings[static_cast<std::size_t>(id_b * stride + d)];
        }

        const double w_a = weights[static_cast<std::size_t>(a)];
        const double w_b = weights[static_cast<std::size_t>(b)];
        const double pair_value = pair_scale * w_a * w_b * embedding_dot;
        result.output[static_cast<std::size_t>(row)] += pair_value;

        const double upstream_row =
            upstream[static_cast<std::size_t>(row)];
        result.grad_weights[static_cast<std::size_t>(a)] +=
            upstream_row * pair_scale * w_b * embedding_dot;
        result.grad_weights[static_cast<std::size_t>(b)] +=
            upstream_row * pair_scale * w_a * embedding_dot;

        const double interaction =
            upstream_row * pair_scale * w_a * w_b;
        for (int d = 0; d < dimension; ++d) {
          result.grad_embeddings[static_cast<std::size_t>(id_a * stride + d)] +=
              interaction *
              embeddings[static_cast<std::size_t>(id_b * stride + d)];
          result.grad_embeddings[static_cast<std::size_t>(id_b * stride + d)] +=
              interaction *
              embeddings[static_cast<std::size_t>(id_a * stride + d)];
        }
      }
    }
  }
  return result;
}

struct CompareStats {
  double max_absolute = 0.0;
  double max_relative = 0.0;
  double l2_relative = 0.0;
  std::int64_t worst_index = -1;
};

template <class T>
CompareStats CompareVector(const T* actual,
                           const std::vector<double>& expected,
                           const std::string& label,
                           double relative_tolerance,
                           double absolute_tolerance) {
  CompareStats stats;
  double expected_square_sum = 0.0;
  double difference_square_sum = 0.0;
  for (std::size_t i = 0; i < expected.size(); ++i) {
    const double actual_value = ToDouble(actual[i]);
    const double expected_value = expected[i];
    const double absolute_error = std::abs(actual_value - expected_value);
    const double scale =
        std::max(std::abs(expected_value), std::abs(actual_value));
    const double relative_error =
        absolute_error / std::max(scale, 1e-300);
    const double allowed_error =
        relative_tolerance * scale + absolute_tolerance;
    expected_square_sum += expected_value * expected_value;
    difference_square_sum += absolute_error * absolute_error;
    if (absolute_error > stats.max_absolute) {
      stats.max_absolute = absolute_error;
      stats.worst_index = static_cast<std::int64_t>(i);
    }
    stats.max_relative = std::max(stats.max_relative, relative_error);
    if (absolute_error > allowed_error) {
      ++g_failures;
      std::fprintf(stderr,
                   "Mismatch %s[%zu]: actual=%.17g expected=%.17g "
                   "abs=%.3e rel=%.3e tol=%.3e\n",
                   label.c_str(), i, actual_value, expected_value,
                   absolute_error, relative_error, allowed_error);
    }
  }
  stats.l2_relative =
      std::sqrt(difference_square_sum) /
      std::max(std::sqrt(expected_square_sum), 1e-300);
  std::printf("  %-18s max_abs=%.3e max_rel=%.3e l2_rel=%.3e\n",
              label.c_str(), stats.max_absolute, stats.max_relative,
              stats.l2_relative);
  return stats;
}

template <class T>
void TestRandomType(const char* type_name, int dimension, int rows,
                    int max_entries_per_row, int vocab_size,
                    std::uint64_t seed, double tolerance) {
  std::mt19937_64 rng(seed + static_cast<std::uint64_t>(dimension));
  std::uniform_int_distribution<int> entry_count(1, max_entries_per_row);
  std::uniform_int_distribution<int> feature_id(0, vocab_size - 1);
  std::uniform_real_distribution<double> weight_distribution(-1.0, 1.0);
  std::uniform_real_distribution<double> embedding_distribution(-0.25, 0.25);
  std::uniform_real_distribution<double> upstream_distribution(-0.75, 0.75);

  std::vector<std::int64_t> row_ptr(static_cast<std::size_t>(rows) + 1);
  std::vector<std::int32_t> indices;
  std::vector<T> weights;
  for (int row = 0; row < rows; ++row) {
    row_ptr[static_cast<std::size_t>(row)] =
        static_cast<std::int64_t>(indices.size());
    const int count = entry_count(rng);
    for (int j = 0; j < count; ++j) {
      indices.push_back(static_cast<std::int32_t>(feature_id(rng)));
      weights.push_back(static_cast<T>(weight_distribution(rng)));
    }
  }
  row_ptr[static_cast<std::size_t>(rows)] =
      static_cast<std::int64_t>(indices.size());

  std::vector<T> embeddings(
      static_cast<std::size_t>(vocab_size) * static_cast<std::size_t>(dimension));
  for (T& value : embeddings) {
    value = static_cast<T>(embedding_distribution(rng));
  }
  std::vector<T> grad_output(static_cast<std::size_t>(rows));
  for (T& value : grad_output) {
    value = static_cast<T>(upstream_distribution(rng));
  }

  fm_fused::CsrInput<T, std::int32_t, std::int64_t> csr{
      static_cast<std::int64_t>(rows), row_ptr.data(), indices.data(),
      weights.data()};
  fm_fused::EmbeddingTable<T> table{
      static_cast<std::int64_t>(vocab_size), dimension, 0, embeddings.data()};
  fm_fused::RunOptions options;

  std::vector<T> output(static_cast<std::size_t>(rows), T{-999});
  std::vector<T> grad_weights(weights.size(), T{0});
  std::vector<T> grad_embeddings(embeddings.size(), T{0});
  fm_fused::Status status = fm_fused::ForwardBackward(
      csr, table, grad_output.data(), output.data(), grad_weights.data(),
      grad_embeddings.data(), options);
  CHECK(status == fm_fused::Status::Ok);

  const ReferenceResult reference =
      RunDoubleReference(csr, table, grad_output.data(), 1.0);
  std::printf("Random %s D=%d rows=%d nnz=%zu vocab=%d\n", type_name,
              dimension, rows, indices.size(), vocab_size);
  const double absolute_tolerance =
      tolerance <= 1e-12 ? 1e-12 : 1e-7;
  CompareVector(output.data(), reference.output, "output", tolerance,
                absolute_tolerance);
  CompareVector(grad_weights.data(), reference.grad_weights, "grad_weights",
                tolerance, absolute_tolerance);
  CompareVector(grad_embeddings.data(), reference.grad_embeddings,
                "grad_embeddings", tolerance, absolute_tolerance);

  std::vector<T> forward_output(static_cast<std::size_t>(rows), T{0});
  status = fm_fused::Forward(csr, table, forward_output.data(), options);
  CHECK(status == fm_fused::Status::Ok);
  CompareVector(forward_output.data(), reference.output, "forward_only",
                tolerance, absolute_tolerance);

  std::vector<T> backward_weights(weights.size(), T{0});
  std::vector<T> backward_embeddings(embeddings.size(), T{0});
  status = fm_fused::Backward(csr, table, grad_output.data(),
                              backward_weights.data(),
                              backward_embeddings.data(), options);
  CHECK(status == fm_fused::Status::Ok);
  CompareVector(backward_weights.data(), reference.grad_weights,
                "backward_weights", tolerance, absolute_tolerance);
  CompareVector(backward_embeddings.data(), reference.grad_embeddings,
                "backward_embeddings", tolerance, absolute_tolerance);
}

void TestHandcraftedDuplicatesAndZero() {
  std::printf("Handcrafted duplicate and zero-weight case\n");
  const int dimension = 4;
  const std::int64_t vocab = 2;
  std::vector<std::int64_t> row_ptr = {0, 3};
  std::vector<std::int32_t> indices = {0, 0, 1};
  std::vector<float> weights = {2.0F, 3.0F, 0.0F};
  std::vector<float> embeddings = {1.0F, 2.0F, 3.0F, 4.0F,
                                   5.0F, 6.0F, 7.0F, 8.0F};
  std::vector<float> grad_output = {1.0F};
  std::vector<float> output(1, 0.0F);
  std::vector<float> grad_weights(3, 0.0F);
  std::vector<float> grad_embeddings(8, 0.0F);

  fm_fused::CsrInput<float, std::int32_t, std::int64_t> csr{
      1, row_ptr.data(), indices.data(), weights.data()};
  fm_fused::EmbeddingTable<float> table{vocab, dimension, 0,
                                       embeddings.data()};
  const fm_fused::Status status = fm_fused::ForwardBackward(
      csr, table, grad_output.data(), output.data(), grad_weights.data(),
      grad_embeddings.data());
  CHECK(status == fm_fused::Status::Ok);
  CHECK(std::abs(output[0] - 180.0F) < 1e-5F);
  const std::vector<float> expected_weights = {90.0F, 60.0F, 350.0F};
  for (std::size_t i = 0; i < expected_weights.size(); ++i) {
    CHECK(std::abs(grad_weights[i] - expected_weights[i]) < 1e-4F);
  }
  const std::vector<float> expected_embeddings = {
      12.0F, 24.0F, 36.0F, 48.0F, 0.0F, 0.0F, 0.0F, 0.0F};
  for (std::size_t i = 0; i < expected_embeddings.size(); ++i) {
    CHECK(std::abs(grad_embeddings[i] - expected_embeddings[i]) < 1e-4F);
  }

  std::fill(grad_weights.begin(), grad_weights.end(), 0.0F);
  std::fill(grad_embeddings.begin(), grad_embeddings.end(), 0.0F);
  fm_fused::RunOptions doubled_scale;
  doubled_scale.pair_scale = 2.0;
  const fm_fused::Status scaled_status = fm_fused::ForwardBackward(
      csr, table, grad_output.data(), output.data(), grad_weights.data(),
      grad_embeddings.data(), doubled_scale);
  CHECK(scaled_status == fm_fused::Status::Ok);
  CHECK(std::abs(output[0] - 360.0F) < 1e-4F);
  const std::vector<float> expected_scaled_weights = {180.0F, 120.0F,
                                                      700.0F};
  for (std::size_t i = 0; i < expected_scaled_weights.size(); ++i) {
    CHECK(std::abs(grad_weights[i] - expected_scaled_weights[i]) < 1e-3F);
  }
  for (int d = 0; d < dimension; ++d) {
    CHECK(std::abs(grad_embeddings[static_cast<std::size_t>(d)] -
                   expected_embeddings[static_cast<std::size_t>(d)] * 2.0F) <
          1e-3F);
  }
}

void TestEmptyRowsAndAnomalies() {
  std::printf("Empty rows and invalid/non-finite inputs\n");
  const int dimension = 4;
  std::vector<std::int64_t> row_ptr = {0, 0, 0, 2};
  std::vector<std::int32_t> indices = {0, 1};
  std::vector<float> weights = {1.0F, 1.0F};
  std::vector<float> embeddings(2 * dimension, 1.0F);
  std::vector<float> grad_output = {1.0F, 1.0F, 1.0F};
  std::vector<float> output(3, -1.0F);
  std::vector<float> grad_weights(2, 0.0F);
  std::vector<float> grad_embeddings(2 * dimension, 0.0F);

  fm_fused::CsrInput<float, std::int32_t, std::int64_t> csr{
      3, row_ptr.data(), indices.data(), weights.data()};
  fm_fused::EmbeddingTable<float> table{2, dimension, 0,
                                       embeddings.data()};
  CHECK(fm_fused::ForwardBackward(csr, table, grad_output.data(),
                                 output.data(), grad_weights.data(),
                                 grad_embeddings.data()) ==
        fm_fused::Status::Ok);
  CHECK(output[0] == 0.0F);
  CHECK(output[1] == 0.0F);
  CHECK(output[2] != 0.0F);

  std::vector<std::int64_t> empty_ptr = {0, 0};
  fm_fused::CsrInput<float, std::int32_t, std::int64_t> empty_csr{
      1, empty_ptr.data(), nullptr, nullptr};
  std::vector<float> empty_output(1, 42.0F);
  CHECK(fm_fused::Forward(empty_csr, table, empty_output.data()) ==
        fm_fused::Status::Ok);
  CHECK(empty_output[0] == 0.0F);

  std::vector<float> bad_weights = weights;
  bad_weights[0] = std::numeric_limits<float>::quiet_NaN();
  fm_fused::CsrInput<float, std::int32_t, std::int64_t> nan_csr{
      3, row_ptr.data(), indices.data(), bad_weights.data()};
  CHECK(fm_fused::Forward(nan_csr, table, output.data()) ==
        fm_fused::Status::NonFiniteInput);

  std::vector<float> inf_embeddings(2 * dimension, 1.0F);
  inf_embeddings[dimension] = std::numeric_limits<float>::infinity();
  fm_fused::EmbeddingTable<float> inf_table{2, dimension, 0,
                                             inf_embeddings.data()};
  CHECK(fm_fused::Forward(csr, inf_table, output.data()) ==
        fm_fused::Status::NonFiniteInput);

  std::vector<std::int32_t> bad_indices = {2, 1};
  fm_fused::CsrInput<float, std::int32_t, std::int64_t> bad_index_csr{
      3, row_ptr.data(), bad_indices.data(), weights.data()};
  CHECK(fm_fused::Forward(bad_index_csr, table, output.data()) ==
        fm_fused::Status::IndexOutOfRange);

  fm_fused::EmbeddingTable<float> bad_stride_table{2, dimension,
                                                   dimension - 1,
                                                   embeddings.data()};
  CHECK(fm_fused::Forward(csr, bad_stride_table, output.data()) ==
        fm_fused::Status::InvalidArgument);

  fm_fused::RunOptions propagate;
  propagate.validate = false;
  std::vector<float> propagated_output(1, 0.0F);
  std::vector<std::int64_t> one_ptr = {0, 1};
  std::vector<std::int32_t> one_index = {0};
  std::vector<float> nan_weight = {
      std::numeric_limits<float>::quiet_NaN()};
  fm_fused::CsrInput<float, std::int32_t, std::int64_t> nan_one_csr{
      1, one_ptr.data(), one_index.data(), nan_weight.data()};
  CHECK(fm_fused::Forward(nan_one_csr, table, propagated_output.data(),
                          propagate) == fm_fused::Status::Ok);
  CHECK(std::isnan(propagated_output[0]));
}

void TestCApi() {
  std::printf("C ABI smoke test\n");
  CHECK(fm_fused_version() == FM_FUSED_C_API_VERSION);
  std::vector<int64_t> row_ptr = {0, 3};
  std::vector<int32_t> indices = {0, 0, 1};
  std::vector<float> weights = {2.0F, 3.0F, 0.0F};
  std::vector<float> embeddings = {1.0F, 2.0F, 3.0F, 4.0F,
                                   5.0F, 6.0F, 7.0F, 8.0F};
  std::vector<float> grad_output = {1.0F};
  std::vector<float> output(1, 0.0F);
  std::vector<float> grad_weights(3, 0.0F);
  std::vector<float> grad_embeddings(8, 0.0F);
  const int status = fm_fused_f32_forward_backward(
      1, row_ptr.data(), indices.data(), weights.data(), 2, 4, 0, 1.0,
      embeddings.data(), grad_output.data(), output.data(),
      grad_weights.data(), grad_embeddings.data(), 1);
  CHECK(status == FM_FUSED_OK);
  CHECK(std::abs(output[0] - 180.0F) < 1e-5F);
  CHECK(std::abs(grad_weights[0] - 90.0F) < 1e-4F);
  CHECK(std::abs(grad_embeddings[0] - 12.0F) < 1e-4F);

  std::vector<float> backward_weights(3, 0.0F);
  std::vector<float> backward_embeddings(8, 0.0F);
  const int backward_status = fm_fused_f32_backward(
      1, row_ptr.data(), indices.data(), weights.data(), 2, 4, 0, 1.0,
      embeddings.data(), grad_output.data(), backward_weights.data(),
      backward_embeddings.data(), 1);
  CHECK(backward_status == FM_FUSED_OK);
  CHECK(std::abs(backward_weights[2] - 350.0F) < 1e-4F);
  CHECK(std::abs(backward_embeddings[3] - 48.0F) < 1e-4F);

  std::vector<double> double_embeddings(embeddings.begin(),
                                        embeddings.end());
  std::vector<double> double_weights(weights.begin(), weights.end());
  std::vector<double> double_grad_output(1, 1.0);
  std::vector<double> double_output(1, 0.0);
  std::vector<double> double_grad_weights(3, 0.0);
  std::vector<double> double_grad_embeddings(8, 0.0);
  const int double_status = fm_fused_f64_forward_backward(
      1, row_ptr.data(), indices.data(), double_weights.data(), 2, 4, 0,
      1.0, double_embeddings.data(), double_grad_output.data(),
      double_output.data(), double_grad_weights.data(),
      double_grad_embeddings.data(), 1);
  CHECK(double_status == FM_FUSED_OK);
  CHECK(std::abs(double_output[0] - 180.0) < 1e-12);
  CHECK(std::abs(double_grad_embeddings[3] - 48.0) < 1e-12);

  std::vector<double> double_backward_weights(3, 0.0);
  std::vector<double> double_backward_embeddings(8, 0.0);
  const int double_backward_status = fm_fused_f64_backward(
      1, row_ptr.data(), indices.data(), double_weights.data(), 2, 4, 0,
      1.0, double_embeddings.data(), double_grad_output.data(),
      double_backward_weights.data(), double_backward_embeddings.data(), 1);
  CHECK(double_backward_status == FM_FUSED_OK);
  CHECK(std::abs(double_backward_weights[0] - 90.0) < 1e-12);
  CHECK(std::abs(double_backward_embeddings[0] - 12.0) < 1e-12);
}

}  // namespace

int main() {
  TestHandcraftedDuplicatesAndZero();
  TestEmptyRowsAndAnomalies();
  TestCApi();

  for (int dimension = 16; dimension <= 256; ++dimension) {
    TestRandomType<float>("f32", dimension, 3, 6, 8,
                          0x9e3779b97f4a7c15ULL, 1e-6);
  }
  const int double_dimensions[] = {16, 17, 31, 32, 33, 63, 64,
                                   65, 127, 128, 129, 255, 256};
  for (int dimension : double_dimensions) {
    TestRandomType<double>("f64", dimension, 4, 8, 12,
                            0x123456789abcdef0ULL, 1e-12);
  }

  if (g_failures == 0) {
    std::printf("\nAll FM fused tests passed.\n");
    return 0;
  }
  std::fprintf(stderr, "\n%d test check(s) failed.\n", g_failures);
  return 1;
}
