#include "spatial_index/spatial_index.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <random>
#include <string>
#include <vector>

using namespace spatial_index;

std::atomic<unsigned long long> g_query_new_calls{0};

void* operator new(std::size_t size) {
  g_query_new_calls.fetch_add(1, std::memory_order_relaxed);
  void* pointer = std::malloc(size);
  if (pointer == nullptr) throw std::bad_alloc();
  return pointer;
}

void* operator new[](std::size_t size) {
  g_query_new_calls.fetch_add(1, std::memory_order_relaxed);
  void* pointer = std::malloc(size);
  if (pointer == nullptr) throw std::bad_alloc();
  return pointer;
}

void operator delete(void* pointer) noexcept { std::free(pointer); }
void operator delete[](void* pointer) noexcept { std::free(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { std::free(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { std::free(pointer); }

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool condition, const std::string& message) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("FAIL: %s\n", message.c_str());
  }
}

std::vector<float> make_random_cloud(std::size_t count,
                                     int dimension,
                                     std::uint64_t seed,
                                     float scale = 5.0f) {
  std::mt19937_64 rng(seed);
  std::normal_distribution<float> distribution(0.0f, scale);
  std::vector<float> data(count * static_cast<std::size_t>(dimension));
  for (float& value : data) value = distribution(rng);
  return data;
}

std::vector<KnnResult> brute_knn(const std::vector<float>& data,
                                 int dimension,
                                 const std::vector<std::uint32_t>& ids,
                                 const float* query,
                                 int k,
                                 const std::vector<std::uint8_t>* active = nullptr) {
  struct Candidate {
    double score;
    std::uint32_t id;
  };
  std::vector<Candidate> candidates;
  candidates.reserve(ids.size());
  for (std::size_t row = 0; row < ids.size(); ++row) {
    const std::uint32_t id = ids[row];
    if (active != nullptr && (*active)[id] == 0) continue;
    const float* point = data.data() + row * static_cast<std::size_t>(dimension);
    double score = 0.0;
    for (int j = 0; j < dimension; ++j) {
      const double delta = static_cast<double>(point[j]) - static_cast<double>(query[j]);
      score += delta * delta;
    }
    candidates.push_back({score, id});
  }
  std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
    if (a.score != b.score) return a.score < b.score;
    return a.id < b.id;
  });
  candidates.resize(static_cast<std::size_t>(k));
  std::vector<KnnResult> result;
  result.reserve(k);
  for (const Candidate& candidate : candidates) {
    result.push_back({candidate.id, std::sqrt(candidate.score)});
  }
  return result;
}

std::vector<RadiusResult> brute_radius(const std::vector<float>& data,
                                      int dimension,
                                      const std::vector<std::uint32_t>& ids,
                                      const float* query,
                                      float radius,
                                      const std::vector<std::uint8_t>* active = nullptr) {
  std::vector<RadiusResult> result;
  const double radius_sq = static_cast<double>(radius) * static_cast<double>(radius);
  for (std::size_t row = 0; row < ids.size(); ++row) {
    const std::uint32_t id = ids[row];
    if (active != nullptr && (*active)[id] == 0) continue;
    const float* point = data.data() + row * static_cast<std::size_t>(dimension);
    double score = 0.0;
    for (int j = 0; j < dimension; ++j) {
      const double delta = static_cast<double>(point[j]) - static_cast<double>(query[j]);
      score += delta * delta;
    }
    if (score <= radius_sq) result.push_back({id, std::sqrt(score)});
  }
  std::sort(result.begin(), result.end(), [](const RadiusResult& a, const RadiusResult& b) {
    if (a.distance != b.distance) return a.distance < b.distance;
    return a.id < b.id;
  });
  return result;
}

std::vector<std::uint32_t> identity_ids(std::size_t count) {
  std::vector<std::uint32_t> ids(count);
  for (std::uint32_t i = 0; i < count; ++i) ids[i] = i;
  return ids;
}

bool same_knn(const std::vector<KnnResult>& actual,
              const std::vector<KnnResult>& expected,
              const std::string& context) {
  bool ok = actual.size() == expected.size();
  for (std::size_t i = 0; ok && i < expected.size(); ++i) {
    if (actual[i].id != expected[i].id) {
      std::printf("FAIL: %s id mismatch at %zu: actual=%u expected=%u\n",
                  context.c_str(), i, actual[i].id, expected[i].id);
      ok = false;
    }
    const double tolerance = 1.0e-5 * std::max(1.0, expected[i].distance);
    if (std::fabs(actual[i].distance - expected[i].distance) > tolerance) {
      std::printf("FAIL: %s distance mismatch at %zu: actual=%.12g expected=%.12g\n",
                  context.c_str(), i, actual[i].distance, expected[i].distance);
      ok = false;
    }
  }
  check(ok, context);
  return ok;
}

void test_random_knn_all_dimensions() {
  for (int dimension : {8, 10, 12, 16, 20}) {
    const std::size_t count = 2500;
    const std::size_t query_count = 80;
    std::vector<float> cloud = make_random_cloud(count, dimension, 1000 + dimension);
    std::vector<float> queries = make_random_cloud(query_count, dimension, 2000 + dimension, 5.0f);
    std::vector<std::uint32_t> ids = identity_ids(count);

    SpatialIndex index;
    BuildOptions options;
    options.leaf_capacity = 64;
    options.fanout = 8;
    Status status = index.build({dimension, count, cloud.data()}, options);
    check(status == Status::Ok, "random build dimension " + std::to_string(dimension));

    QueryWorkspace workspace = index.createWorkspace();
    for (int k : {1, 16, 37}) {
      std::vector<KnnResult> actual(query_count * static_cast<std::size_t>(k));
      status = index.batchKnn(queries.data(), query_count, k, actual.data(), workspace);
      check(status == Status::Ok, "random batchKnn status");
      for (std::size_t q = 0; q < query_count; ++q) {
        std::vector<KnnResult> expected = brute_knn(
            cloud, dimension, ids, queries.data() + q * dimension, k);
        std::vector<KnnResult> one(actual.begin() + q * static_cast<std::size_t>(k),
                                   actual.begin() + (q + 1) * static_cast<std::size_t>(k));
        same_knn(one, expected, "random knn d=" + std::to_string(dimension) +
                                    " k=" + std::to_string(k) + " q=" + std::to_string(q));
      }
    }
  }
}

void test_coincident_and_ties() {
  constexpr int dimension = 8;
  constexpr std::size_t count = 256;
  std::vector<float> cloud(count * dimension, 0.0f);
  std::vector<float> query(dimension, 0.0f);
  SpatialIndex index;
  check(index.build({dimension, count, cloud.data()}) == Status::Ok, "coincident build");

  QueryWorkspace workspace = index.createWorkspace();
  std::vector<KnnResult> result(16);
  Status status = index.batchKnn(query.data(), 1, 16, result.data(), workspace);
  check(status == Status::Ok, "coincident query");
  for (int i = 0; i < 16; ++i) {
    check(result[i].id == static_cast<std::uint32_t>(i),
          "coincident tie id order at " + std::to_string(i));
    check(result[i].distance == 0.0, "coincident zero distance");
  }

  // Exact equal-distance groups with non-trivial coordinates.
  std::vector<float> tied_cloud;
  tied_cloud.reserve(32 * dimension);
  for (std::uint32_t id = 0; id < 32; ++id) {
    const float value = (id < 16 ? 1.0f : 2.0f);
    for (int j = 0; j < dimension; ++j) tied_cloud.push_back(value);
  }
  SpatialIndex tied_index;
  check(tied_index.build({dimension, 32, tied_cloud.data()}) == Status::Ok, "tie build");
  std::vector<KnnResult> tied_result(16);
  QueryWorkspace tied_workspace = tied_index.createWorkspace();
  check(tied_index.batchKnn(query.data(), 1, 16, tied_result.data(), tied_workspace) ==
            Status::Ok,
        "tie query");
  for (int i = 0; i < 16; ++i) {
    check(tied_result[i].id == static_cast<std::uint32_t>(i),
          "equal-distance group id order at " + std::to_string(i));
    check(std::fabs(tied_result[i].distance - std::sqrt(static_cast<double>(dimension))) < 1.0e-5,
          "equal-distance value");
  }
}

void test_degenerate_hyperplane() {
  constexpr int dimension = 16;
  constexpr std::size_t count = 4000;
  std::mt19937_64 rng(77);
  std::normal_distribution<float> normal(0.0f, 3.0f);
  std::vector<float> cloud(count * dimension);
  for (std::size_t i = 0; i < count; ++i) {
    for (int j = 0; j < dimension; ++j) {
      if (j < 3) {
        cloud[i * dimension + j] = normal(rng) + (j == 0 ? 20.0f : 0.0f);
      } else {
        cloud[i * dimension + j] = static_cast<float>(j * 0.125);
      }
    }
  }
  std::vector<float> queries(100 * dimension);
  for (std::size_t q = 0; q < 100; ++q) {
    for (int j = 0; j < dimension; ++j) {
      queries[q * dimension + j] = (j < 3 ? normal(rng) + 20.0f : static_cast<float>(j * 0.125));
    }
  }
  std::vector<std::uint32_t> ids = identity_ids(count);
  SpatialIndex index;
  BuildOptions options;
  options.leaf_capacity = 32;
  check(index.build({dimension, count, cloud.data()}, options) == Status::Ok,
        "hyperplane build");
  QueryWorkspace workspace = index.createWorkspace();
  std::vector<KnnResult> actual(100 * 16);
  check(index.batchKnn(queries.data(), 100, 16, actual.data(), workspace) == Status::Ok,
        "hyperplane knn");
  for (std::size_t q = 0; q < 100; ++q) {
    std::vector<KnnResult> expected = brute_knn(
        cloud, dimension, ids, queries.data() + q * dimension, 16);
    std::vector<KnnResult> one(actual.begin() + q * 16, actual.begin() + (q + 1) * 16);
    same_knn(one, expected, "degenerate hyperplane q=" + std::to_string(q));
  }
}

void test_extreme_scales() {
  constexpr int dimension = 16;
  constexpr std::size_t count = 600;
  std::vector<float> cloud(count * dimension);
  for (std::size_t i = 0; i < count; ++i) {
    for (int j = 0; j < dimension; ++j) {
      cloud[i * dimension + j] = (j < 8 ? static_cast<float>(i + 1) * 1.0e-30f
                                        : static_cast<float>(i + 1) * 1.0e30f);
    }
  }
  std::vector<float> query(dimension, 1.0e30f);
  for (int j = 0; j < 8; ++j) query[j] = 1.0e-30f;
  std::vector<std::uint32_t> ids = identity_ids(count);
  SpatialIndex index;
  check(index.build({dimension, count, cloud.data()}) == Status::Ok, "extreme build");
  std::vector<KnnResult> actual(16);
  QueryWorkspace extreme_workspace = index.createWorkspace();
  check(index.batchKnn(query.data(), 1, 16, actual.data(), extreme_workspace) == Status::Ok,
        "extreme query");
  std::vector<KnnResult> expected = brute_knn(cloud, dimension, ids, query.data(), 16);
  same_knn(actual, expected, "extreme mixed scales");

  constexpr int small_dimension = 8;
  std::vector<float> limits(10 * small_dimension);
  for (std::size_t i = 0; i < 10; ++i) {
    for (int j = 0; j < small_dimension; ++j) {
      limits[i * small_dimension + j] = (i % 2 == 0 ? std::numeric_limits<float>::max()
                                                     : -std::numeric_limits<float>::max());
    }
  }
  std::vector<float> zero(small_dimension, 0.0f);
  std::vector<std::uint32_t> limit_ids = identity_ids(10);
  SpatialIndex limit_index;
  check(limit_index.build({small_dimension, 10, limits.data()}) == Status::Ok, "float limit build");
  std::vector<KnnResult> limit_actual(5);
  QueryWorkspace limit_workspace = limit_index.createWorkspace();
  check(limit_index.batchKnn(zero.data(), 1, 5, limit_actual.data(), limit_workspace) ==
            Status::Ok,
        "float limit query");
  std::vector<KnnResult> limit_expected = brute_knn(limits, small_dimension, limit_ids, zero.data(), 5);
  same_knn(limit_actual, limit_expected, "FLT_MAX opposite coordinates");
}

void test_invalid_inputs() {
  SpatialIndex index;
  std::vector<float> good(16 * 100, 1.0f);
  check(index.build({16, 100, good.data()}) == Status::Ok, "valid base build");

  PointCloudView bad_dimension{7, 10, good.data()};
  check(index.build(bad_dimension) == Status::DimensionOutOfRange, "dimension 7 rejected");
  bad_dimension.dimension = 21;
  check(index.build(bad_dimension) == Status::DimensionOutOfRange, "dimension 21 rejected");
  bad_dimension.dimension = -1;
  check(index.build(bad_dimension) == Status::DimensionOutOfRange, "negative dimension rejected");

  std::vector<float> nan_cloud = good;
  nan_cloud[10] = std::numeric_limits<float>::quiet_NaN();
  check(index.build({16, 100, nan_cloud.data()}) == Status::NonFiniteCoordinate, "NaN rejected");
  std::vector<float> inf_cloud = good;
  inf_cloud[11] = std::numeric_limits<float>::infinity();
  check(index.build({16, 100, inf_cloud.data()}) == Status::NonFiniteCoordinate, "+inf rejected");
  inf_cloud[11] = -std::numeric_limits<float>::infinity();
  check(index.build({16, 100, inf_cloud.data()}) == Status::NonFiniteCoordinate, "-inf rejected");
  check(index.build({16, 100, nullptr}) == Status::InvalidArgument, "null coordinates rejected");

  std::vector<float> query(16, 0.5f);
  QueryWorkspace tiny_workspace;
  std::vector<KnnResult> output(16);
  check(index.batchKnn(query.data(), 1, 0, output.data(), tiny_workspace) == Status::KOutOfRange,
        "k=0 rejected");
  check(index.batchKnn(query.data(), 1, 101, output.data(), tiny_workspace) == Status::KOutOfRange,
        "k>n rejected");
  check(index.batchKnn(query.data(), 1, 16, output.data(), tiny_workspace) ==
            Status::WorkspaceTooSmall,
        "empty workspace rejected");

  QueryWorkspace workspace = index.createWorkspace();
  std::vector<float> bad_query = query;
  bad_query[3] = std::numeric_limits<float>::quiet_NaN();
  check(index.batchKnn(bad_query.data(), 1, 16, output.data(), workspace) ==
            Status::NonFiniteCoordinate,
        "non-finite query rejected");

  std::vector<float> radii{-1.0f, std::numeric_limits<float>::quiet_NaN()};
  std::vector<std::uint32_t> counts(2);
  check(index.batchRadiusCounts(query.data(), 1, radii.data(), counts.data(), workspace) ==
            Status::NegativeRadius,
        "negative radius rejected");
  const float nan_radius = std::numeric_limits<float>::quiet_NaN();
  check(index.batchRadiusCounts(query.data(), 1, &nan_radius, counts.data(), workspace) ==
            Status::NegativeRadius,
        "NaN radius rejected");
}

void test_radius_matches_brute() {
  constexpr int dimension = 16;
  constexpr std::size_t count = 2000;
  constexpr std::size_t query_count = 90;
  std::vector<float> cloud = make_random_cloud(count, dimension, 303, 1.0f);
  std::vector<float> queries = make_random_cloud(query_count, dimension, 404, 1.0f);
  std::vector<float> radii(query_count);
  for (std::size_t q = 0; q < query_count; ++q) radii[q] = 0.5f + 0.25f * static_cast<float>(q % 12);
  std::vector<std::uint32_t> ids = identity_ids(count);

  SpatialIndex index;
  BuildOptions options;
  options.leaf_capacity = 64;
  check(index.build({dimension, count, cloud.data()}, options) == Status::Ok, "radius build");

  std::vector<std::uint32_t> offsets;
  std::vector<RadiusResult> hits;
  Status status = index.batchRadius(queries.data(), query_count, radii.data(), offsets, hits);
  check(status == Status::Ok, "radius convenience status code=" + std::to_string(static_cast<int>(status)));
  check(offsets.size() == query_count + 1, "radius offsets size");

  for (std::size_t q = 0; q < query_count; ++q) {
    std::vector<RadiusResult> expected = brute_radius(
        cloud, dimension, ids, queries.data() + q * dimension, radii[q]);
    const std::size_t begin = offsets[q];
    const std::size_t end = offsets[q + 1];
    std::vector<RadiusResult> actual(hits.begin() + begin, hits.begin() + end);
    check(actual.size() == expected.size(), "radius count q=" + std::to_string(q));
    for (std::size_t i = 0; i < std::min(actual.size(), expected.size()); ++i) {
      check(actual[i].id == expected[i].id, "radius id q=" + std::to_string(q) +
                                                " i=" + std::to_string(i));
      check(std::fabs(actual[i].distance - expected[i].distance) <=
                1.0e-5 * std::max(1.0, expected[i].distance),
            "radius distance");
    }
  }

  // Radius zero against a coincident cloud returns every coincident id.
  std::vector<float> coincident(64 * dimension, 2.0f);
  std::vector<float> point(dimension, 2.0f);
  SpatialIndex coincident_index;
  check(coincident_index.build({dimension, 64, coincident.data()}) == Status::Ok,
        "radius coincident build");
  std::vector<std::uint32_t> zero_offsets;
  std::vector<RadiusResult> zero_hits;
  const float zero_radius = 0.0f;
  check(coincident_index.batchRadius(point.data(), 1, &zero_radius, zero_offsets, zero_hits) ==
            Status::Ok,
        "zero radius query");
  check(zero_hits.size() == 64, "zero radius includes all coincident points");
  for (std::uint32_t i = 0; i < 64; ++i) check(zero_hits[i].id == i, "zero radius id order");
}

void test_incremental_updates() {
  constexpr int dimension = 16;
  const std::size_t initial_count = 1200;
  const std::size_t insert_count = 180;
  const std::size_t second_insert = 60;
  const std::size_t query_count = 70;

  std::vector<float> all_coordinates = make_random_cloud(initial_count, dimension, 505, 4.0f);
  std::vector<std::uint32_t> all_ids = identity_ids(initial_count);
  std::vector<std::uint8_t> active(initial_count + insert_count + second_insert, 1);

  SpatialIndex index;
  BuildOptions options;
  options.leaf_capacity = 48;
  check(index.build({dimension, initial_count, all_coordinates.data()}, options) == Status::Ok,
        "incremental initial build");

  std::vector<float> inserted = make_random_cloud(insert_count, dimension, 606, 4.0f);
  std::uint32_t first_id = 0;
  check(index.insertPoints({dimension, insert_count, inserted.data()}, &first_id) == Status::Ok,
        "insert batch");
  check(first_id == static_cast<std::uint32_t>(initial_count), "insert first id");
  all_coordinates.insert(all_coordinates.end(), inserted.begin(), inserted.end());
  for (std::size_t i = 0; i < insert_count; ++i) all_ids.push_back(first_id + static_cast<std::uint32_t>(i));

  std::vector<float> queries = make_random_cloud(query_count, dimension, 707, 4.0f);
  QueryWorkspace workspace = index.createWorkspace();
  std::vector<KnnResult> actual(query_count * 16);
  check(index.batchKnn(queries.data(), query_count, 16, actual.data(), workspace) == Status::Ok,
        "knn after insert");
  for (std::size_t q = 0; q < query_count; ++q) {
    std::vector<KnnResult> expected = brute_knn(
        all_coordinates, dimension, all_ids, queries.data() + q * dimension, 16, &active);
    std::vector<KnnResult> one(actual.begin() + q * 16, actual.begin() + (q + 1) * 16);
    same_knn(one, expected, "after insert q=" + std::to_string(q));
  }

  std::vector<std::uint32_t> deleted;
  for (std::size_t i = 0; i < initial_count; i += 37) deleted.push_back(static_cast<std::uint32_t>(i));
  for (std::size_t i = 0; i < insert_count; i += 13) {
    deleted.push_back(static_cast<std::uint32_t>(initial_count + i));
  }
  check(index.softDelete(deleted.data(), deleted.size()) == Status::Ok, "soft delete");
  for (std::uint32_t id : deleted) active[id] = 0;

  check(index.batchKnn(queries.data(), query_count, 16, actual.data(), workspace) == Status::Ok,
        "knn after delete");
  for (std::size_t q = 0; q < query_count; ++q) {
    std::vector<KnnResult> expected = brute_knn(
        all_coordinates, dimension, all_ids, queries.data() + q * dimension, 16, &active);
    std::vector<KnnResult> one(actual.begin() + q * 16, actual.begin() + (q + 1) * 16);
    same_knn(one, expected, "after delete q=" + std::to_string(q));
  }

  std::vector<float> more = make_random_cloud(second_insert, dimension, 808, 4.0f);
  std::uint32_t second_first = 0;
  check(index.insertPoints({dimension, second_insert, more.data()}, &second_first) == Status::Ok,
        "second insert");
  check(second_first == static_cast<std::uint32_t>(initial_count + insert_count),
        "second insert id");
  all_coordinates.insert(all_coordinates.end(), more.begin(), more.end());
  for (std::size_t i = 0; i < second_insert; ++i) {
    all_ids.push_back(second_first + static_cast<std::uint32_t>(i));
    active.push_back(1);
  }
  check(index.compact() == Status::Ok, "compact");
  QueryWorkspace compact_workspace = index.createWorkspace();
  check(index.batchKnn(queries.data(), query_count, 16, actual.data(), compact_workspace) ==
            Status::Ok,
        "knn after compact");
  for (std::size_t q = 0; q < query_count; ++q) {
    std::vector<KnnResult> expected = brute_knn(
        all_coordinates, dimension, all_ids, queries.data() + q * dimension, 16, &active);
    std::vector<KnnResult> one(actual.begin() + q * 16, actual.begin() + (q + 1) * 16);
    same_knn(one, expected, "after compact q=" + std::to_string(q));
  }

  check(index.softDelete(nullptr, 0) == Status::InvalidArgument, "null delete rejected");
  const std::uint32_t bad_id = 999999999U;
  check(index.softDelete(&bad_id, 1) == Status::InvalidArgument, "out-of-range delete rejected");
}

void test_radius_buffer_two_phase() {
  constexpr int dimension = 16;
  std::vector<float> cloud = make_random_cloud(1000, dimension, 909, 1.0f);
  std::vector<float> query = make_random_cloud(1, dimension, 910, 1.0f);
  const float radius = 2.5f;
  SpatialIndex index;
  check(index.build({dimension, 1000, cloud.data()}) == Status::Ok, "buffer build");
  QueryWorkspace workspace = index.createWorkspace();
  std::vector<std::uint32_t> counts(1, 0);
  check(index.batchRadiusCounts(query.data(), 1, &radius, counts.data(), workspace) == Status::Ok,
        "radius counts");
  std::vector<std::uint32_t> offsets(2);
  offsets[0] = 0;
  offsets[1] = counts[0];
  std::vector<RadiusResult> hits(counts[0]);
  RadiusBuffer buffer{offsets.data(), hits.data(), hits.size()};
  Status fill_status = index.batchRadiusFill(query.data(), 1, &radius, buffer, workspace);
  check(fill_status == Status::Ok,
        "radius fill code=" + std::to_string(static_cast<int>(fill_status)));
  std::vector<std::uint32_t> ids = identity_ids(1000);
  std::vector<RadiusResult> expected = brute_radius(cloud, dimension, ids, query.data(), radius);
  check(hits.size() == expected.size(), "two-phase radius count");
  for (std::size_t i = 0; i < std::min(hits.size(), expected.size()); ++i) {
    check(hits[i].id == expected[i].id, "two-phase radius id");
  }

  RadiusBuffer bad_buffer{offsets.data(), hits.data(), 0};
  Status bad_status = index.batchRadiusFill(query.data(), 1, &radius, bad_buffer, workspace);
  check(bad_status == Status::BufferTooSmall,
        "small radius buffer rejected code=" + std::to_string(static_cast<int>(bad_status)));
}

void test_query_path_has_no_heap_allocation() {
  constexpr int dimension = 16;
  constexpr std::size_t count = 512;
  constexpr std::size_t query_count = 32;
  constexpr int k = 16;

  std::vector<float> cloud = make_random_cloud(count, dimension, 991, 2.0f);
  std::vector<float> queries = make_random_cloud(query_count, dimension, 992, 2.0f);
  std::vector<float> radii(query_count, 1.5f);

  SpatialIndex index;
  check(index.build({dimension, count, cloud.data()}) == Status::Ok, "alloc-test build");
  QueryWorkspace workspace = index.createWorkspace();
  std::vector<KnnResult> knn_output(query_count * k);
  std::vector<std::uint32_t> counts(query_count, 0);
  std::vector<std::uint32_t> offsets(query_count + 1, 0);

  Status count_status =
      index.batchRadiusCounts(queries.data(), query_count, radii.data(), counts.data(), workspace);
  check(count_status == Status::Ok, "alloc-test radius counts setup");
  for (std::size_t q = 0; q < query_count; ++q) offsets[q + 1] = offsets[q] + counts[q];
  std::vector<RadiusResult> radius_hits(offsets[query_count]);
  RadiusBuffer radius_buffer{offsets.data(), radius_hits.data(), radius_hits.size()};

  g_query_new_calls.store(0, std::memory_order_relaxed);
  Status knn_status =
      index.batchKnn(queries.data(), query_count, k, knn_output.data(), workspace);
  const unsigned long long knn_allocations =
      g_query_new_calls.load(std::memory_order_relaxed);
  check(knn_status == Status::Ok, "alloc-test KNN status");
  check(knn_allocations == 0, "KNN query path heap allocations: " +
                                  std::to_string(knn_allocations));

  g_query_new_calls.store(0, std::memory_order_relaxed);
  count_status =
      index.batchRadiusCounts(queries.data(), query_count, radii.data(), counts.data(), workspace);
  const unsigned long long count_allocations =
      g_query_new_calls.load(std::memory_order_relaxed);
  check(count_status == Status::Ok, "alloc-test radius count status");
  check(count_allocations == 0, "radius count path heap allocations: " +
                                    std::to_string(count_allocations));

  g_query_new_calls.store(0, std::memory_order_relaxed);
  Status fill_status =
      index.batchRadiusFill(queries.data(), query_count, radii.data(), radius_buffer, workspace);
  const unsigned long long fill_allocations =
      g_query_new_calls.load(std::memory_order_relaxed);
  check(fill_status == Status::Ok, "alloc-test radius fill status");
  check(fill_allocations == 0, "radius fill path heap allocations: " +
                                   std::to_string(fill_allocations));
}

}  // namespace

int main() {
  test_random_knn_all_dimensions();
  test_coincident_and_ties();
  test_degenerate_hyperplane();
  test_extreme_scales();
  test_invalid_inputs();
  test_radius_matches_brute();
  test_incremental_updates();
  test_radius_buffer_two_phase();
  test_query_path_has_no_heap_allocation();

  std::printf("\nSpatialIndex tests: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
