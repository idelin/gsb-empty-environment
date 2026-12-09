#include "gsb/composition_stream.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <random>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using gsb::composition::CompositionStream;
using gsb::composition::Status;

namespace {

int failures = 0;

void check(bool condition, const char* expression, const char* file, int line) {
  if (!condition) {
    std::fprintf(stderr, "CHECK failed: %s at %s:%d\n", expression, file, line);
    ++failures;
  }
}

#define CHECK(condition) check(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

double maxAbsoluteDifference(const std::vector<double>& actual,
                            const std::vector<double>& expected) {
  double result = 0.0;
  for (std::size_t i = 0; i < actual.size(); ++i) {
    result = std::max(result, std::abs(actual[i] - expected[i]));
  }
  return result;
}

double frobeniusRelativeError(const std::vector<double>& actual,
                              const std::vector<double>& expected) {
  double numerator = 0.0;
  double denominator = 0.0;
  for (std::size_t i = 0; i < expected.size(); ++i) {
    const double difference = actual[i] - expected[i];
    numerator += difference * difference;
    denominator += expected[i] * expected[i];
  }
  return std::sqrt(numerator) / std::max(1e-300, std::sqrt(denominator));
}

struct Dataset {
  std::size_t rows = 0;
  std::size_t dimension = 0;
  std::vector<double> values;
};

Dataset makeDataset(std::size_t rows, std::size_t dimension, std::uint64_t seed,
                    double spanOrders = 12.0, bool closeSimplex = true) {
  Dataset data{rows, dimension, std::vector<double>(rows * dimension)};
  std::mt19937_64 rng(seed);
  std::uniform_real_distribution<double> unit(0.0, 1.0);

  for (std::size_t row = 0; row < rows; ++row) {
    double sum = 0.0;
    for (std::size_t j = 0; j < dimension; ++j) {
      const double order = -spanOrders * unit(rng);
      const double value = std::pow(10.0, order);
      data.values[row * dimension + j] = value;
      sum += value;
    }
    if (closeSimplex) {
      for (std::size_t j = 0; j < dimension; ++j) {
        data.values[row * dimension + j] /= sum;
      }
    }
  }
  return data;
}

std::vector<double> scaledDataset(const Dataset& data, double factor) {
  std::vector<double> result(data.values.size());
  for (std::size_t i = 0; i < data.values.size(); ++i) {
    result[i] = data.values[i] * factor;
  }
  return result;
}

std::vector<double> permutedDataset(const Dataset& data,
                                    const std::vector<std::size_t>& permutation) {
  const std::size_t d = data.dimension;
  std::vector<double> result(data.values.size());
  for (std::size_t row = 0; row < data.rows; ++row) {
    for (std::size_t j = 0; j < d; ++j) {
      result[row * d + j] = data.values[row * d + permutation[j]];
    }
  }
  return result;
}

struct Reference {
  std::vector<double> center;
  std::vector<double> covariance;
  std::vector<double> distance;
};

Reference referenceSummary(const Dataset& data) {
  const std::size_t n = data.rows;
  const std::size_t d = data.dimension;
  std::vector<std::vector<double>> clr(n, std::vector<double>(d));
  std::vector<double> mean(d, 0.0);

  for (std::size_t row = 0; row < n; ++row) {
    double logSum = 0.0;
    for (std::size_t j = 0; j < d; ++j) {
      clr[row][j] = std::log(data.values[row * d + j]);
      logSum += clr[row][j];
    }
    const double logMean = logSum / static_cast<double>(d);
    for (std::size_t j = 0; j < d; ++j) {
      clr[row][j] -= logMean;
      mean[j] += clr[row][j];
    }
  }
  for (double& value : mean) {
    value /= static_cast<double>(n);
  }

  Reference result;
  result.covariance.assign(d * d, 0.0);
  for (std::size_t row = 0; row < n; ++row) {
    for (std::size_t i = 0; i < d; ++i) {
      const double di = clr[row][i] - mean[i];
      for (std::size_t j = 0; j < d; ++j) {
        const double dj = clr[row][j] - mean[j];
        result.covariance[i * d + j] += di * dj;
      }
    }
  }
  const double divisor = static_cast<double>(n > 1 ? n - 1 : 1);
  for (double& value : result.covariance) {
    value /= divisor;
  }

  double maximumMean = mean[0];
  for (double value : mean) maximumMean = std::max(maximumMean, value);
  result.center.resize(d);
  double weightSum = 0.0;
  for (std::size_t i = 0; i < d; ++i) {
    result.center[i] = std::exp(mean[i] - maximumMean);
    weightSum += result.center[i];
  }
  for (double& value : result.center) value /= weightSum;

  result.distance.assign(d * d, 0.0);
  for (std::size_t i = 0; i < d; ++i) {
    for (std::size_t j = i + 1; j < d; ++j) {
      const double q = result.covariance[i * d + i] +
                       result.covariance[j * d + j] -
                       2.0 * result.covariance[i * d + j];
      const double distance = std::sqrt(std::max(0.0, q));
      result.distance[i * d + j] = distance;
      result.distance[j * d + i] = distance;
    }
  }
  return result;
}

double rowSumError(const std::vector<double>& matrix, std::size_t d) {
  double error = 0.0;
  for (std::size_t i = 0; i < d; ++i) {
    double sum = 0.0;
    for (std::size_t j = 0; j < d; ++j) sum += matrix[i * d + j];
    error = std::max(error, std::abs(sum));
  }
  return error;
}

double minimumEigenvalue(const std::vector<double>& matrix, std::size_t d) {
  const std::vector<double> eigenvalues =
      gsb::composition::detail::symmetricEigenvalues(matrix, d);
  return *std::min_element(eigenvalues.begin(), eigenvalues.end());
}

void testDeterministicErrors() {
  CompositionStream stream(8);
  double valid[8] = {0.1, 0.1, 0.1, 0.1, 0.1, 0.1, 0.1, 0.2};
  CHECK(stream.add(valid) == Status::Ok);
  CHECK(stream.count() == 1);

  double nonPositive[8] = {1.0, 0.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0};
  CHECK(stream.add(nonPositive) == Status::NonPositive);
  CHECK(stream.count() == 1);

  double negative[8] = {1.0, -2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0};
  CHECK(stream.add(negative) == Status::NonPositive);
  CHECK(stream.count() == 1);

  double nanValue[8] = {1.0, std::numeric_limits<double>::quiet_NaN(), 3.0,
                        4.0, 5.0, 6.0, 7.0, 8.0};
  CHECK(stream.add(nanValue) == Status::NonFinite);
  CHECK(stream.count() == 1);

  double infinite[8] = {1.0, std::numeric_limits<double>::infinity(), 3.0,
                        4.0, 5.0, 6.0, 7.0, 8.0};
  CHECK(stream.add(infinite) == Status::NonFinite);
  CHECK(stream.count() == 1);

  CHECK(stream.add(nullptr) == Status::NullData);
  CHECK(stream.addBatch(valid, 0) == Status::Ok);
}

void testStableLogAccuracy() {
  std::mt19937_64 rng(20261210);
  std::uniform_real_distribution<double> distribution(1e-300, 1e300);
  const double boundaries[] = {
      std::numeric_limits<double>::min(),
      std::numeric_limits<double>::denorm_min(),
      std::numeric_limits<double>::max(),
      0.5, 1.0, gsb::composition::detail::kInverseSqrt2,
      gsb::composition::detail::kSqrt2, 2.0};
  for (double value : boundaries) {
    const double fast = gsb::composition::detail::stableLog(value);
    const double reference = std::log(value);
    CHECK(std::abs(fast - reference) <= 1e-11);
  }
  for (std::size_t i = 0; i < 100000; ++i) {
    const double value = distribution(rng);
    const double fast = gsb::composition::detail::stableLog(value);
    const double reference = std::log(value);
    if (std::abs(fast - reference) > 1e-11) {
      std::fprintf(stderr, "stable log mismatch at %.17g: %.17g vs %.17g\n",
                   value, fast, reference);
      ++failures;
      break;
    }
  }
}

void checkMetricAxioms(const std::vector<double>& distance, std::size_t d,
                      double tolerance) {
  for (std::size_t i = 0; i < d; ++i) {
    CHECK(distance[i * d + i] == 0.0);
    for (std::size_t j = 0; j < d; ++j) {
      CHECK(distance[i * d + j] >= 0.0);
      CHECK(distance[i * d + j] == distance[j * d + i]);
      for (std::size_t k = 0; k < d; ++k) {
        const double lhs = distance[i * d + k];
        const double rhs =
            distance[i * d + j] + distance[j * d + k];
        CHECK(lhs <= rhs + tolerance);
      }
    }
  }
}

void testScaleInvariance() {
  const Dataset data = makeDataset(1200, 16, 9101);
  CompositionStream base(16);
  CHECK(base.addBatch(data.values.data(), data.rows) == Status::Ok);
  const std::vector<double> baseCenter = base.center();
  const std::vector<double> baseCovariance = base.covariance(1);
  const std::vector<double> baseDistance = base.componentDistanceMatrix(1);

  CHECK(rowSumError(baseCovariance, 16) <= 1e-12);
  CHECK(minimumEigenvalue(baseCovariance, 16) >= -1e-12);
  checkMetricAxioms(baseDistance, 16, 1e-11);

  double centerSum = 0.0;
  for (double value : baseCenter) {
    CHECK(value > 0.0);
    CHECK(value <= 1.0 + 1e-15);
    centerSum += value;
  }
  CHECK(std::abs(centerSum - 1.0) <= 1e-14);

  const double factors[] = {1.0, 1e6, 1e-60, 1e-300, 1e300};
  for (double factor : factors) {
    const std::vector<double> scaled = scaledDataset(data, factor);
    CompositionStream scaledStream(16);
    CHECK(scaledStream.addBatch(scaled.data(), data.rows) == Status::Ok);

    const std::vector<double> center = scaledStream.center();
    const std::vector<double> covariance = scaledStream.covariance(1);
    const std::vector<double> distance = scaledStream.componentDistanceMatrix(1);

    const double centerError = maxAbsoluteDifference(center, baseCenter);
    const double covarianceError =
        frobeniusRelativeError(covariance, baseCovariance);
    const double distanceError =
        frobeniusRelativeError(distance, baseDistance);
    std::printf("scale=%+.0e centerAbs=%.3e covRel=%.3e distRel=%.3e "
                "rowSum=%.3e minEig=%.3e\n",
                factor, centerError, covarianceError, distanceError,
                rowSumError(covariance, 16), minimumEigenvalue(covariance, 16));

    CHECK(centerError <= 1e-11);
    CHECK(covarianceError <= 1e-10);
    CHECK(distanceError <= 1e-10);
    CHECK(rowSumError(covariance, 16) <= 1e-12);
    CHECK(minimumEigenvalue(covariance, 16) >= -1e-12);
    checkMetricAxioms(distance, 16, 1e-11);
  }

  const Dataset single = makeDataset(1, 8, 77, 12.0, true);
  CompositionStream singleBase(8);
  CHECK(singleBase.addBatch(single.values.data(), 1) == Status::Ok);
  const std::vector<double> singleCenter = singleBase.center();
  for (double factor : {1e6, 1e-60, 1e-300, 1e300}) {
    const std::vector<double> scaled = scaledDataset(single, factor);
    CompositionStream scaledSingle(8);
    CHECK(scaledSingle.addBatch(scaled.data(), 1) == Status::Ok);
    const std::vector<double> center = scaledSingle.center();
    CHECK(maxAbsoluteDifference(center, singleCenter) <= 1e-12);
    double sum = 0.0;
    for (double value : center) {
      CHECK(value > 0.0);
      sum += value;
    }
    CHECK(std::abs(sum - 1.0) <= 1e-14);
    CHECK(scaledSingle.covariance(1).size() == 64);
  }
}

void testMergeReferenceAndSerialization() {
  const Dataset data = makeDataset(4000, 24, 20241210, 12.0);
  const Reference reference = referenceSummary(data);

  CompositionStream full(24);
  CHECK(full.addBatch(data.values.data(), data.rows) == Status::Ok);
  const std::vector<double> fullCenter = full.center();
  const std::vector<double> fullCovariance = full.covariance(1);
  const std::vector<double> fullDistance = full.componentDistanceMatrix(1);

  const double centerReferenceError =
      frobeniusRelativeError(fullCenter, reference.center);
  const double covarianceReferenceError =
      frobeniusRelativeError(fullCovariance, reference.covariance);
  const double distanceReferenceError =
      frobeniusRelativeError(fullDistance, reference.distance);
  std::printf("reference errors center=%.3e covariance=%.3e distance=%.3e\n",
              centerReferenceError, covarianceReferenceError,
              distanceReferenceError);
  CHECK(centerReferenceError <= 1e-10);
  CHECK(covarianceReferenceError <= 1e-10);
  CHECK(distanceReferenceError <= 1e-10);

  const std::size_t cuts[] = {0, 1, 2, 7, 31, 1000, 2500, data.rows};
  std::vector<CompositionStream> shards;
  for (std::size_t s = 0; s + 1 < sizeof(cuts) / sizeof(cuts[0]); ++s) {
    const std::size_t begin = cuts[s];
    const std::size_t end = cuts[s + 1];
    CompositionStream shard(24);
    CHECK(shard.addBatch(data.values.data() + begin * 24, end - begin) ==
          Status::Ok);
    shards.push_back(std::move(shard));
  }

  CompositionStream sequential(24);
  for (const CompositionStream& shard : shards) {
    CHECK(sequential.merge(shard) == Status::Ok);
  }

  CompositionStream reverse(24);
  for (std::size_t i = shards.size(); i-- > 0;) {
    CHECK(reverse.merge(shards[i]) == Status::Ok);
  }

  std::vector<CompositionStream> balancedLevels = shards;
  while (balancedLevels.size() > 1) {
    std::vector<CompositionStream> nextLevel;
    for (std::size_t i = 0; i < balancedLevels.size(); i += 2) {
      if (i + 1 < balancedLevels.size()) {
        CompositionStream merged = balancedLevels[i];
        CHECK(merged.merge(balancedLevels[i + 1]) == Status::Ok);
        nextLevel.push_back(std::move(merged));
      } else {
        nextLevel.push_back(std::move(balancedLevels[i]));
      }
    }
    balancedLevels.swap(nextLevel);
  }
  const CompositionStream balanced = std::move(balancedLevels[0]);

  std::vector<std::string> serializedShards;
  std::vector<CompositionStream> restoredShards;
  for (const CompositionStream& shard : shards) {
    serializedShards.push_back(shard.serialize());
    restoredShards.push_back(CompositionStream::deserialize(serializedShards.back()));
  }
  CompositionStream serializedMerge(24);
  for (const CompositionStream& shard : restoredShards) {
    CHECK(serializedMerge.merge(shard) == Status::Ok);
  }

  const CompositionStream* mergedStreams[] = {&sequential, &reverse, &balanced,
                                              &serializedMerge};
  for (const CompositionStream* merged : mergedStreams) {
    const std::vector<double> center = merged->center();
    const std::vector<double> covariance = merged->covariance(1);
    const std::vector<double> distance = merged->componentDistanceMatrix(1);
    CHECK(merged->count() == data.rows);
    CHECK(frobeniusRelativeError(center, fullCenter) <= 1e-10);
    CHECK(frobeniusRelativeError(covariance, fullCovariance) <= 1e-10);
    CHECK(frobeniusRelativeError(distance, fullDistance) <= 1e-10);
    CHECK(frobeniusRelativeError(covariance, reference.covariance) <= 1e-10);
    CHECK(rowSumError(covariance, 24) <= 1e-12);
    CHECK(minimumEigenvalue(covariance, 24) >= -1e-12);
    checkMetricAxioms(distance, 24, 1e-11);
  }

  const std::string bytes = full.serialize();
  CompositionStream roundTrip = CompositionStream::deserialize(bytes);
  CHECK(roundTrip.dimension() == 24);
  CHECK(roundTrip.count() == data.rows);
  CHECK(roundTrip.serialize() == bytes);
  CHECK(roundTrip.center() == fullCenter);
  CHECK(roundTrip.covariance(1) == fullCovariance);
  CHECK(roundTrip.componentDistanceMatrix(1) == fullDistance);

  CompositionStream corrupted(24);
  std::string badChecksum = bytes;
  badChecksum[100] = static_cast<char>(badChecksum[100] ^ 0x5a);
  CHECK(CompositionStream::deserialize(badChecksum, corrupted) ==
        Status::ChecksumMismatch);

  std::string truncated = bytes;
  truncated.resize(bytes.size() - 5);
  CHECK(CompositionStream::deserialize(truncated, corrupted) ==
        Status::CorruptState);

  std::string badMagic = bytes;
  badMagic[0] = 'X';
  CHECK(CompositionStream::deserialize(badMagic, corrupted) ==
        Status::CorruptState);

  std::string badDimension = bytes;
  badDimension[12] = static_cast<char>(200);
  CHECK(CompositionStream::deserialize(badDimension, corrupted) ==
        Status::CorruptState);

  std::ostringstream output;
  CHECK(full.save(output));
  CompositionStream loaded;
  std::istringstream input(output.str());
  CHECK(CompositionStream::load(input, loaded));
  CHECK(loaded.serialize() == bytes);
}

void testPermutationCorrespondence() {
  const Dataset data = makeDataset(900, 16, 8675309);
  std::vector<std::size_t> reversePermutation(16);
  for (std::size_t i = 0; i < 16; ++i) {
    reversePermutation[i] = 15 - i;
  }
  const std::vector<double> reversedValues =
      permutedDataset(data, reversePermutation);
  Dataset reversedData{data.rows, data.dimension, reversedValues};

  CompositionStream original(16);
  CompositionStream permuted(16);
  CHECK(original.addBatch(data.values.data(), data.rows) == Status::Ok);
  CHECK(permuted.addBatch(reversedData.values.data(), data.rows) == Status::Ok);

  const std::vector<double> originalCenter = original.center();
  const std::vector<double> permutedCenter = permuted.center();
  const std::vector<double> originalCovariance = original.covariance(1);
  const std::vector<double> permutedCovariance = permuted.covariance(1);
  const std::vector<double> originalDistance = original.componentDistanceMatrix(1);
  const std::vector<double> permutedDistance = permuted.componentDistanceMatrix(1);

  double centerError = 0.0;
  double covarianceError = 0.0;
  double distanceError = 0.0;
  for (std::size_t i = 0; i < 16; ++i) {
    centerError = std::max(centerError,
                           std::abs(permutedCenter[i] -
                                    originalCenter[reversePermutation[i]]));
    for (std::size_t j = 0; j < 16; ++j) {
      const std::size_t mapped =
          reversePermutation[i] * 16 + reversePermutation[j];
      covarianceError = std::max(
          covarianceError,
          std::abs(permutedCovariance[i * 16 + j] - originalCovariance[mapped]));
      distanceError = std::max(
          distanceError,
          std::abs(permutedDistance[i * 16 + j] - originalDistance[mapped]));
    }
  }
  std::printf("permutation max errors center=%.3e covariance=%.3e "
              "distance=%.3e\n",
              centerError, covarianceError, distanceError);
  CHECK(centerError <= 1e-10);
  CHECK(covarianceError <= 1e-10);
  CHECK(distanceError <= 1e-10);

  std::vector<std::size_t> cyclePermutation(16);
  for (std::size_t i = 0; i < 16; ++i) {
    cyclePermutation[i] = (i * 7 + 3) % 16;
  }
  const std::vector<double> cycleValues =
      permutedDataset(data, cyclePermutation);
  CompositionStream cycleStream(16);
  CHECK(cycleStream.addBatch(cycleValues.data(), data.rows) == Status::Ok);
  const std::vector<double> cycleCovariance = cycleStream.covariance(1);
  double cycleError = 0.0;
  for (std::size_t i = 0; i < 16; ++i) {
    for (std::size_t j = 0; j < 16; ++j) {
      const std::size_t mapped =
          cyclePermutation[i] * 16 + cyclePermutation[j];
      cycleError = std::max(cycleError,
                            std::abs(cycleCovariance[i * 16 + j] -
                                     originalCovariance[mapped]));
    }
  }
  CHECK(cycleError <= 1e-10);
}

void testHighDimensionExtremes() {
  const Dataset data = makeDataset(3000, 128, 128128, 18.0, true);
  const Reference reference = referenceSummary(data);
  CompositionStream stream(128);
  CHECK(stream.addBatch(data.values.data(), data.rows) == Status::Ok);

  const std::vector<double> center = stream.center();
  const std::vector<double> covariance = stream.covariance(1);
  const std::vector<double> distance = stream.componentDistanceMatrix(1);

  double centerSum = 0.0;
  for (double value : center) {
    CHECK(value > 0.0);
    centerSum += value;
  }
  CHECK(std::abs(centerSum - 1.0) <= 1e-14);
  CHECK(rowSumError(covariance, 128) <= 1e-12);
  CHECK(minimumEigenvalue(covariance, 128) >= -1e-12);
  checkMetricAxioms(distance, 128, 1e-10);
  CHECK(frobeniusRelativeError(covariance, reference.covariance) <= 1e-10);
  CHECK(frobeniusRelativeError(distance, reference.distance) <= 1e-10);

  for (double factor : {1e6, 1e-60}) {
    const std::vector<double> scaled = scaledDataset(data, factor);
    CompositionStream scaledStream(128);
    CHECK(scaledStream.addBatch(scaled.data(), data.rows) == Status::Ok);
    const std::vector<double> scaledCovariance = scaledStream.covariance(1);
    const std::vector<double> scaledDistance =
        scaledStream.componentDistanceMatrix(1);
    CHECK(frobeniusRelativeError(scaledCovariance, covariance) <= 1e-10);
    CHECK(frobeniusRelativeError(scaledDistance, distance) <= 1e-10);
    CHECK(rowSumError(scaledCovariance, 128) <= 1e-12);
    CHECK(minimumEigenvalue(scaledCovariance, 128) >= -1e-12);
  }

  const std::string bytes = stream.serialize();
  CompositionStream restored = CompositionStream::deserialize(bytes);
  CHECK(restored.dimension() == 128);
  CHECK(restored.count() == data.rows);
  CHECK(restored.serialize() == bytes);
  CHECK(restored.covariance(1) == covariance);
}

void testGroupDistanceMatrices() {
  const std::vector<std::vector<double>> groups = {
      {1.0, 2.0, 3.0, 4.0},
      {4.0, 3.0, 2.0, 1.0},
      {1.0, 1.0, 1.0, 1.0}};
  const std::vector<double> matrix =
      gsb::composition::aitchisonDistanceMatrix(groups);
  CHECK(matrix.size() == 9);
  checkMetricAxioms(matrix, 3, 1e-12);
  CHECK(matrix[0] == 0.0);
  CHECK(matrix[4] == 0.0);
  CHECK(matrix[8] == 0.0);
  CHECK(matrix[1] > 0.0);

  std::vector<std::vector<double>> scaledGroups = groups;
  for (auto& group : scaledGroups) {
    for (double& value : group) value *= 1e-50;
  }
  const std::vector<double> scaledMatrix =
      gsb::composition::aitchisonDistanceMatrix(scaledGroups);
  CHECK(frobeniusRelativeError(scaledMatrix, matrix) <= 1e-12);

  CompositionStream first(4);
  CompositionStream second(4);
  CompositionStream third(4);
  CHECK(first.add(groups[0]) == Status::Ok);
  CHECK(second.add(groups[1]) == Status::Ok);
  CHECK(third.add(groups[2]) == Status::Ok);
  const std::vector<const CompositionStream*> streams = {&first, &second,
                                                          &third};
  const std::vector<double> centerMatrix =
      gsb::composition::groupCenterDistanceMatrix(streams);
  CHECK(centerMatrix.size() == 9);
  checkMetricAxioms(centerMatrix, 3, 1e-11);
}

}  // namespace

int main() {
  testDeterministicErrors();
  testStableLogAccuracy();
  testScaleInvariance();
  testMergeReferenceAndSerialization();
  testPermutationCorrespondence();
  testHighDimensionExtremes();
  testGroupDistanceMatrices();

  if (failures != 0) {
    std::fprintf(stderr, "%d test check(s) failed\n", failures);
    return EXIT_FAILURE;
  }
  std::printf("all composition stream tests passed\n");
  return EXIT_SUCCESS;
}
