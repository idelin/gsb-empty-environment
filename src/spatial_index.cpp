#include "spatial_index/spatial_index.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>

#if defined(__ARM_NEON__) || defined(__aarch64__)
#include <arm_neon.h>
#define SPATIAL_INDEX_HAVE_NEON 1
#endif

namespace spatial_index {

const char* status_text(Status status) noexcept {
  switch (status) {
    case Status::Ok: return "ok";
    case Status::InvalidArgument: return "invalid argument";
    case Status::DimensionOutOfRange: return "dimension must be in [8, 20]";
    case Status::NonFiniteCoordinate: return "coordinates must be finite";
    case Status::NegativeRadius: return "radius must be non-negative and finite";
    case Status::KOutOfRange: return "k must be in [1, active point count]";
    case Status::BufferTooSmall: return "output buffer is too small";
    case Status::WorkspaceTooSmall: return "query workspace traversal capacity is too small";
    case Status::InternalError: return "internal error";
  }
  return "unknown status";
}

QueryWorkspace::QueryWorkspace(std::size_t traversal_capacity) {
  entries.resize(traversal_capacity == 0 ? 1 : traversal_capacity);
}

void QueryWorkspace::reserve_traversal(std::size_t capacity) {
  entries.resize(capacity == 0 ? 1 : capacity);
}

namespace {

constexpr double kFastFloatCoordinateLimit = 1.0e18;

bool finite_float(float value) noexcept { return std::isfinite(value); }

double distance_sq_double(const float* first, const float* second, int dimension) {
  double result = 0.0;
  for (int j = 0; j < dimension; ++j) {
    const double delta = static_cast<double>(first[j]) - static_cast<double>(second[j]);
    result += delta * delta;
  }
  return result;
}

float distance_sq_fast(const float* first, const float* second, int dimension) {
#if defined(SPATIAL_INDEX_HAVE_NEON)
  if (dimension == 16) {
    const float32x4_t q0 = vld1q_f32(second);
    const float32x4_t q1 = vld1q_f32(second + 4);
    const float32x4_t q2 = vld1q_f32(second + 8);
    const float32x4_t q3 = vld1q_f32(second + 12);
    const float32x4_t x0 = vld1q_f32(first);
    const float32x4_t x1 = vld1q_f32(first + 4);
    const float32x4_t x2 = vld1q_f32(first + 8);
    const float32x4_t x3 = vld1q_f32(first + 12);
    const float32x4_t z0 = vsubq_f32(x0, q0);
    const float32x4_t z1 = vsubq_f32(x1, q1);
    const float32x4_t z2 = vsubq_f32(x2, q2);
    const float32x4_t z3 = vsubq_f32(x3, q3);
    const float32x4_t squares = vaddq_f32(
        vaddq_f32(vmulq_f32(z0, z0), vmulq_f32(z1, z1)),
        vaddq_f32(vmulq_f32(z2, z2), vmulq_f32(z3, z3)));
    return vaddvq_f32(squares);
  }
  if (dimension == 8 || dimension == 12 || dimension == 20) {
    float32x4_t accumulator = vdupq_n_f32(0.0f);
    for (int offset = 0; offset < dimension; offset += 4) {
      const float32x4_t q = vld1q_f32(second + offset);
      const float32x4_t x = vld1q_f32(first + offset);
      const float32x4_t z = vsubq_f32(x, q);
      accumulator = vaddq_f32(accumulator, vmulq_f32(z, z));
    }
    return vaddvq_f32(accumulator);
  }
#endif

  float sum0 = 0.0f;
  float sum1 = 0.0f;
  float sum2 = 0.0f;
  float sum3 = 0.0f;
  int j = 0;
  for (; j + 4 <= dimension; j += 4) {
    const float z0 = first[j] - second[j];
    const float z1 = first[j + 1] - second[j + 1];
    const float z2 = first[j + 2] - second[j + 2];
    const float z3 = first[j + 3] - second[j + 3];
    sum0 += z0 * z0;
    sum1 += z1 * z1;
    sum2 += z2 * z2;
    sum3 += z3 * z3;
  }
  float result = sum0 + sum1 + sum2 + sum3;
  for (; j < dimension; ++j) {
    const float delta = first[j] - second[j];
    result += delta * delta;
  }
  return result;
}

double aabb_lower_bound(const float* minimum,
                       const float* maximum,
                       const float* query,
                       int dimension) {
  double bound = 0.0;
  for (int j = 0; j < dimension; ++j) {
    const double q = static_cast<double>(query[j]);
    double delta = 0.0;
    if (q < static_cast<double>(minimum[j])) {
      delta = static_cast<double>(minimum[j]) - q;
    } else if (q > static_cast<double>(maximum[j])) {
      delta = q - static_cast<double>(maximum[j]);
    }
    bound += delta * delta;
  }
  return bound;
}

double query_max_abs(const float* query, int dimension) {
  double result = 0.0;
  for (int j = 0; j < dimension; ++j) {
    result = std::max(result, std::fabs(static_cast<double>(query[j])));
  }
  return result;
}

float aabb_lower_bound_fast(const float* minimum,
                            const float* maximum,
                            const float* query,
                            int dimension) {
#if defined(SPATIAL_INDEX_HAVE_NEON)
  if (dimension == 16) {
    const float32x4_t zero = vdupq_n_f32(0.0f);
    float32x4_t accumulator = zero;
    for (int offset = 0; offset < 16; offset += 4) {
      const float32x4_t q = vld1q_f32(query + offset);
      const float32x4_t low = vld1q_f32(minimum + offset);
      const float32x4_t high = vld1q_f32(maximum + offset);
      const float32x4_t below = vsubq_f32(low, q);
      const float32x4_t above = vsubq_f32(q, high);
      float32x4_t delta = vmaxq_f32(vmaxq_f32(below, above), zero);
      accumulator = vaddq_f32(accumulator, vmulq_f32(delta, delta));
    }
    return vaddvq_f32(accumulator);
  }
#endif
  float bound = 0.0f;
  for (int j = 0; j < dimension; ++j) {
    float delta = 0.0f;
    if (query[j] < minimum[j]) delta = minimum[j] - query[j];
    else if (query[j] > maximum[j]) delta = query[j] - maximum[j];
    bound += delta * delta;
  }
  return bound;
}

struct CoreNode {
  int begin = 0;
  int end = 0;
  int child_count = 0;
  int children[kMaxFanout];

  CoreNode() {
    std::fill(children, children + kMaxFanout, -1);
  }
};

struct IndexCore {
  int dimension = 0;
  std::vector<float> coordinates;
  std::vector<std::uint32_t> ids;
  std::vector<CoreNode> nodes;
  std::vector<float> node_min;
  std::vector<float> node_max;

  std::vector<std::uint32_t> order;
  std::vector<std::uint32_t> row_ids;

  std::size_t memory_bytes() const {
    return coordinates.capacity() * sizeof(float) +
           ids.capacity() * sizeof(std::uint32_t) +
           nodes.capacity() * sizeof(CoreNode) +
           node_min.capacity() * sizeof(float) +
           node_max.capacity() * sizeof(float) +
           order.capacity() * sizeof(std::uint32_t) +
           row_ids.capacity() * sizeof(std::uint32_t);
  }

  void build(const float* data,
             const std::uint32_t* external_ids,
             std::size_t point_count,
             int dim,
             const BuildOptions& options,
             double& max_abs_out) {
    dimension = dim;
    coordinates.assign(data, data + point_count * static_cast<std::size_t>(dim));
    row_ids.resize(point_count);
    if (external_ids != nullptr) {
      std::copy(external_ids, external_ids + point_count, row_ids.begin());
    } else {
      for (std::uint32_t i = 0; i < point_count; ++i) row_ids[i] = i;
    }
    order.resize(point_count);
    for (std::uint32_t i = 0; i < point_count; ++i) order[i] = i;

    max_abs_out = 0.0;
    for (float value : coordinates) {
      max_abs_out = std::max(max_abs_out, std::fabs(static_cast<double>(value)));
    }

    nodes.clear();
    node_min.clear();
    node_max.clear();
    nodes.reserve(std::max<std::size_t>(16, 2 * point_count /
                                        static_cast<std::size_t>(options.leaf_capacity)));
    build_range(0, static_cast<int>(point_count), options);
    permute_final_layout();
    ids = std::move(row_ids);
    std::vector<std::uint32_t>().swap(order);
  }

  int build_range(int left, int right, const BuildOptions& options) {
    const int node_index = static_cast<int>(nodes.size());
    nodes.emplace_back();
    nodes[node_index].begin = left;
    nodes[node_index].end = right;

    std::vector<float> minimum(dimension, std::numeric_limits<float>::infinity());
    std::vector<float> maximum(dimension, -std::numeric_limits<float>::infinity());
    float widest = 0.0f;
    for (int position = left; position < right; ++position) {
      const float* row = coordinates.data() +
                         static_cast<std::size_t>(order[position]) * dimension;
      for (int j = 0; j < dimension; ++j) {
        minimum[j] = std::min(minimum[j], row[j]);
        maximum[j] = std::max(maximum[j], row[j]);
        widest = std::max(widest, maximum[j] - minimum[j]);
      }
    }
    node_min.insert(node_min.end(), minimum.begin(), minimum.end());
    node_max.insert(node_max.end(), maximum.begin(), maximum.end());

    const int count = right - left;
    if (count <= options.leaf_capacity || widest == 0.0f) {
      return node_index;
    }

    int requested_fanout = std::min(
        options.fanout, std::max(2, (count + options.leaf_capacity - 1) / options.leaf_capacity));
    std::vector<std::pair<int, int>> ranges = split_multi(left, right, requested_fanout,
                                                           options.kmeans_iterations);
    std::vector<int> children;
    children.reserve(ranges.size());
    for (auto [child_left, child_right] : ranges) {
      children.push_back(build_range(child_left, child_right, options));
    }

    CoreNode& node = nodes[node_index];
    node.child_count = static_cast<int>(children.size());
    for (int i = 0; i < node.child_count; ++i) node.children[i] = children[i];
    return node_index;
  }

  std::vector<std::pair<int, int>> split_multi(int left,
                                               int right,
                                               int fanout,
                                               int iterations) {
    const int count = right - left;
    const int k = std::max(2, std::min(fanout, count));
    iterations = std::max(1, iterations);

    std::vector<std::vector<double>> centers(k, std::vector<double>(dimension, 0.0));
    const float* first_row = coordinates.data() +
                             static_cast<std::size_t>(order[left]) * dimension;
    for (int j = 0; j < dimension; ++j) centers[0][j] = static_cast<double>(first_row[j]);

    std::vector<double> nearest(k ? count : 0, std::numeric_limits<double>::infinity());
    for (int center_index = 1; center_index < k; ++center_index) {
      int chosen = 0;
      double best_distance = -1.0;
      const float* previous_center = coordinates.data() +
                                     static_cast<std::size_t>(order[left]) * dimension;
      // The previous selected center is represented by the last initialized
      // center; distance to it is computed directly below.
      const std::vector<double>& previous = centers[center_index - 1];
      for (int i = 0; i < count; ++i) {
        const float* row = coordinates.data() +
                           static_cast<std::size_t>(order[left + i]) * dimension;
        double distance_sq = 0.0;
        for (int j = 0; j < dimension; ++j) {
          const double delta = static_cast<double>(row[j]) - previous[j];
          distance_sq += delta * delta;
        }
        nearest[i] = std::min(nearest[i], distance_sq);
        if (nearest[i] > best_distance) {
          best_distance = nearest[i];
          chosen = i;
        }
      }
      const float* chosen_row = coordinates.data() +
                                static_cast<std::size_t>(order[left + chosen]) * dimension;
      for (int j = 0; j < dimension; ++j) centers[center_index][j] = static_cast<double>(chosen_row[j]);
      (void)previous_center;
    }

    std::vector<int> labels(count, 0);
    for (int iteration = 0; iteration < iterations; ++iteration) {
      std::vector<std::vector<double>> sums(k, std::vector<double>(dimension, 0.0));
      std::vector<long long> counts(k, 0);
      for (int i = 0; i < count; ++i) {
        const float* row = coordinates.data() +
                           static_cast<std::size_t>(order[left + i]) * dimension;
        int best_cluster = 0;
        double best_distance = std::numeric_limits<double>::infinity();
        for (int c = 0; c < k; ++c) {
          double distance_sq = 0.0;
          for (int j = 0; j < dimension; ++j) {
            const double delta = static_cast<double>(row[j]) - centers[c][j];
            distance_sq += delta * delta;
          }
          if (distance_sq < best_distance) {
            best_distance = distance_sq;
            best_cluster = c;
          }
        }
        labels[i] = best_cluster;
        ++counts[best_cluster];
        for (int j = 0; j < dimension; ++j) {
          sums[best_cluster][j] += static_cast<double>(row[j]);
        }
      }

      for (int c = 0; c < k; ++c) {
        if (counts[c] > 0) {
          const double inverse_count = 1.0 / static_cast<double>(counts[c]);
          for (int j = 0; j < dimension; ++j) centers[c][j] = sums[c][j] * inverse_count;
        } else {
          int chosen = 0;
          double best_distance = -1.0;
          for (int i = 0; i < count; ++i) {
            const float* row = coordinates.data() +
                               static_cast<std::size_t>(order[left + i]) * dimension;
            double nearest_to_centers = std::numeric_limits<double>::infinity();
            for (int z = 0; z < k; ++z) {
              double distance_sq = 0.0;
              for (int j = 0; j < dimension; ++j) {
                const double delta = static_cast<double>(row[j]) - centers[z][j];
                distance_sq += delta * delta;
              }
              nearest_to_centers = std::min(nearest_to_centers, distance_sq);
            }
            if (nearest_to_centers > best_distance) {
              best_distance = nearest_to_centers;
              chosen = i;
            }
          }
          const float* chosen_row = coordinates.data() +
                                    static_cast<std::size_t>(order[left + chosen]) * dimension;
          for (int j = 0; j < dimension; ++j) centers[c][j] = static_cast<double>(chosen_row[j]);
        }
      }
    }

    std::vector<int> group_counts(k, 0);
    for (int label : labels) ++group_counts[label];

    std::vector<std::uint32_t> reordered;
    reordered.reserve(count);
    for (int c = 0; c < k; ++c) {
      for (int i = 0; i < count; ++i) {
        if (labels[i] == c) reordered.push_back(order[left + i]);
      }
    }
    for (int i = 0; i < count; ++i) order[left + i] = reordered[i];

    std::vector<std::pair<int, int>> ranges;
    int position = left;
    for (int c = 0; c < k; ++c) {
      if (group_counts[c] > 0) {
        ranges.emplace_back(position, position + group_counts[c]);
        position += group_counts[c];
      }
    }
    return ranges;
  }

  void permute_final_layout() {
    const std::size_t point_count = order.size();
    std::vector<std::uint8_t> visited(point_count, 0);
    std::vector<float> saved_coordinate(dimension);

    for (std::uint32_t start = 0; start < point_count; ++start) {
      if (visited[start]) continue;
      std::uint32_t current = start;
      while (!visited[current]) {
        visited[current] = 1;
        current = order[current];
      }

      std::memcpy(saved_coordinate.data(),
                  coordinates.data() + static_cast<std::size_t>(start) * dimension,
                  dimension * sizeof(float));
      const std::uint32_t saved_id = row_ids[start];
      std::uint32_t cycle_current = start;
      while (order[cycle_current] != start) {
        const std::uint32_t source = order[cycle_current];
        std::memcpy(coordinates.data() +
                        static_cast<std::size_t>(cycle_current) * dimension,
                    coordinates.data() + static_cast<std::size_t>(source) * dimension,
                    dimension * sizeof(float));
        row_ids[cycle_current] = row_ids[source];
        cycle_current = source;
      }
      std::memcpy(coordinates.data() +
                      static_cast<std::size_t>(cycle_current) * dimension,
                  saved_coordinate.data(), dimension * sizeof(float));
      row_ids[cycle_current] = saved_id;
    }
  }
};

bool active_bit(const std::vector<std::uint64_t>& bits, std::uint32_t id) {
  return (bits[id >> 6] >> (id & 63U)) & 1ULL;
}

class KnnHeap {
 public:
  KnnHeap(KnnResult* output, int k) : output_(output), capacity_(k) {}

  bool full() const noexcept { return count_ == capacity_; }
  double worst_score() const noexcept { return output_[0].distance; }
  int count() const noexcept { return count_; }
  int capacity() const noexcept { return capacity_; }

  void add(std::uint32_t id, double score) {
    if (count_ < capacity_) {
      output_[count_] = KnnResult{id, score};
      sift_up(count_);
      ++count_;
      return;
    }
    const KnnResult& root = output_[0];
    if (score < root.distance ||
        (score == root.distance && id < root.id)) {
      output_[0] = KnnResult{id, score};
      sift_down(0);
    }
  }

 private:
  static bool worse(const KnnResult& a, const KnnResult& b) {
    if (a.distance != b.distance) return a.distance > b.distance;
    return a.id > b.id;
  }

  void swap_at(int i, int j) {
    const KnnResult temporary = output_[i];
    output_[i] = output_[j];
    output_[j] = temporary;
  }

  void sift_up(int index) {
    while (index > 0) {
      const int parent = (index - 1) / 2;
      if (!worse(output_[index], output_[parent])) break;
      swap_at(index, parent);
      index = parent;
    }
  }

  void sift_down(int index) {
    for (;;) {
      const int left = index * 2 + 1;
      const int right = left + 1;
      int best = index;
      if (left < count_ && worse(output_[left], output_[best])) best = left;
      if (right < count_ && worse(output_[right], output_[best])) best = right;
      if (best == index) break;
      swap_at(index, best);
      index = best;
    }
  }

  KnnResult* output_;
  int capacity_;
  int count_ = 0;
};

struct FastCandidate {
  std::uint32_t id = 0;
  float score = 0.0f;
};

class FastKnnHeap {
 public:
  FastKnnHeap(FastCandidate* storage, int k) : storage_(storage), capacity_(k) {}

  bool full() const noexcept { return count_ == capacity_; }
  float worst_score() const noexcept { return storage_[0].score; }

  void add(std::uint32_t id, double score) {
    const float value = static_cast<float>(score);
    if (count_ < capacity_) {
      storage_[count_] = FastCandidate{id, value};
      sift_up(count_);
      ++count_;
      return;
    }
    const FastCandidate& root = storage_[0];
    if (value < root.score || (value == root.score && id < root.id)) {
      storage_[0] = FastCandidate{id, value};
      sift_down(0);
    }
  }

 private:
  static bool worse(const FastCandidate& a, const FastCandidate& b) {
    if (a.score != b.score) return a.score > b.score;
    return a.id > b.id;
  }

  void swap_at(int i, int j) {
    const FastCandidate temporary = storage_[i];
    storage_[i] = storage_[j];
    storage_[j] = temporary;
  }

  void sift_up(int index) {
    while (index > 0) {
      const int parent = (index - 1) / 2;
      if (!worse(storage_[index], storage_[parent])) break;
      swap_at(index, parent);
      index = parent;
    }
  }

  void sift_down(int index) {
    for (;;) {
      const int left = index * 2 + 1;
      const int right = left + 1;
      int best = index;
      if (left < count_ && worse(storage_[left], storage_[best])) best = left;
      if (right < count_ && worse(storage_[right], storage_[best])) best = right;
      if (best == index) break;
      swap_at(index, best);
      index = best;
    }
  }

  FastCandidate* storage_;
  int capacity_;
  int count_ = 0;
};

void pq_push(TraversalEntry* heap, int& size, TraversalEntry entry) {
  int index = size++;
  heap[index] = entry;
  while (index > 0) {
    const int parent = (index - 1) / 2;
    if (heap[index].lower_bound > heap[parent].lower_bound ||
        (heap[index].lower_bound == heap[parent].lower_bound &&
         heap[index].node >= heap[parent].node)) {
      break;
    }
    std::swap(heap[index], heap[parent]);
    index = parent;
  }
}

TraversalEntry pq_pop(TraversalEntry* heap, int& size) {
  const TraversalEntry result = heap[0];
  --size;
  if (size > 0) {
    heap[0] = heap[size];
    int index = 0;
    for (;;) {
      const int left = index * 2 + 1;
      const int right = left + 1;
      int best = index;
      if (left < size &&
          (heap[left].lower_bound < heap[best].lower_bound ||
           (heap[left].lower_bound == heap[best].lower_bound &&
            heap[left].node < heap[best].node))) {
        best = left;
      }
      if (right < size &&
          (heap[right].lower_bound < heap[best].lower_bound ||
           (heap[right].lower_bound == heap[best].lower_bound &&
            heap[right].node < heap[best].node))) {
        best = right;
      }
      if (best == index) break;
      std::swap(heap[index], heap[best]);
      index = best;
    }
  }
  return result;
}

double pruning_epsilon(double threshold) {
  return 1.0e-6 * std::max(1.0, threshold);
}

template <class Heap>
void scan_knn_leaf(const IndexCore& core,
                   int node_index,
                   const float* query,
                   Heap& heap,
                   const std::vector<std::uint64_t>& active_bits,
                   bool fast_float) {
  const CoreNode& node = core.nodes[node_index];
  for (int position = node.begin; position < node.end; ++position) {
    const std::uint32_t id = core.ids[position];
    if (!active_bits.empty() && !active_bit(active_bits, id)) continue;
    const float* point = core.coordinates.data() +
                         static_cast<std::size_t>(position) * core.dimension;
    const double score = fast_float
        ? static_cast<double>(distance_sq_fast(point, query, core.dimension))
        : distance_sq_double(point, query, core.dimension);
    heap.add(id, score);
  }
}

template <class Heap>
void search_knn_core(const IndexCore& core,
                     const float* query,
                     Heap& heap,
                     QueryWorkspace& workspace,
                     const std::vector<std::uint64_t>& active_bits,
                     bool fast_float) {
  if (core.nodes.empty()) return;
  TraversalEntry* pq = workspace.entries.data();
  int pq_size = 0;
  pq_push(pq, pq_size, {0.0, 0});

  while (pq_size > 0) {
    const TraversalEntry entry = pq_pop(pq, pq_size);
    if (heap.full() &&
        entry.lower_bound > heap.worst_score() + pruning_epsilon(heap.worst_score())) {
      break;
    }

    const CoreNode& node = core.nodes[entry.node];
    if (node.child_count == 0) {
      scan_knn_leaf(core, entry.node, query, heap, active_bits, fast_float);
      continue;
    }

    for (int child_index = 0; child_index < node.child_count; ++child_index) {
      const int child = node.children[child_index];
      const double bound = fast_float
          ? static_cast<double>(aabb_lower_bound_fast(
                core.node_min.data() + static_cast<std::size_t>(child) * core.dimension,
                core.node_max.data() + static_cast<std::size_t>(child) * core.dimension,
                query, core.dimension))
          : aabb_lower_bound(
          core.node_min.data() + static_cast<std::size_t>(child) * core.dimension,
          core.node_max.data() + static_cast<std::size_t>(child) * core.dimension,
          query, core.dimension);
      if (heap.full() && bound > heap.worst_score() + pruning_epsilon(heap.worst_score())) {
        continue;
      }
      pq_push(pq, pq_size, {static_cast<float>(bound), child});
    }
  }
}

void search_radius_count_core(const IndexCore& core,
                              const float* query,
                              double radius_sq,
                              QueryWorkspace& workspace,
                              const std::vector<std::uint64_t>& active_bits,
                              std::uint32_t& count) {
  if (core.nodes.empty()) return;
  TraversalEntry* pq = workspace.entries.data();
  int pq_size = 0;
  pq_push(pq, pq_size, {0.0, 0});
  const double epsilon = pruning_epsilon(radius_sq);

  while (pq_size > 0) {
    const TraversalEntry entry = pq_pop(pq, pq_size);
    if (entry.lower_bound > radius_sq + epsilon) break;
    const CoreNode& node = core.nodes[entry.node];
    if (node.child_count == 0) {
      for (int position = node.begin; position < node.end; ++position) {
        const std::uint32_t id = core.ids[position];
        if (!active_bits.empty() && !active_bit(active_bits, id)) continue;
        const float* point = core.coordinates.data() +
                             static_cast<std::size_t>(position) * core.dimension;
        const double score = distance_sq_double(point, query, core.dimension);
        if (score <= radius_sq) ++count;
      }
      continue;
    }
    for (int child_index = 0; child_index < node.child_count; ++child_index) {
      const int child = node.children[child_index];
      const double bound = aabb_lower_bound(
          core.node_min.data() + static_cast<std::size_t>(child) * core.dimension,
          core.node_max.data() + static_cast<std::size_t>(child) * core.dimension,
          query, core.dimension);
      if (bound <= radius_sq + epsilon)
        pq_push(pq, pq_size, {static_cast<float>(bound), child});
    }
  }
}

void search_radius_fill_core(const IndexCore& core,
                             const float* query,
                             double radius_sq,
                             RadiusResult* output,
                             std::size_t segment_capacity,
                             std::size_t& emitted,
                             QueryWorkspace& workspace,
                             const std::vector<std::uint64_t>& active_bits) {
  if (core.nodes.empty()) return;
  TraversalEntry* pq = workspace.entries.data();
  int pq_size = 0;
  pq_push(pq, pq_size, {0.0, 0});
  const double epsilon = pruning_epsilon(radius_sq);

  while (pq_size > 0) {
    const TraversalEntry entry = pq_pop(pq, pq_size);
    if (entry.lower_bound > radius_sq + epsilon) break;
    const CoreNode& node = core.nodes[entry.node];
    if (node.child_count == 0) {
      for (int position = node.begin; position < node.end; ++position) {
        const std::uint32_t id = core.ids[position];
        if (!active_bits.empty() && !active_bit(active_bits, id)) continue;
        const float* point = core.coordinates.data() +
                             static_cast<std::size_t>(position) * core.dimension;
        const double score = distance_sq_double(point, query, core.dimension);
        if (score <= radius_sq && emitted < segment_capacity) {
          output[emitted++] = RadiusResult{id, std::sqrt(std::max(0.0, score))};
        }
      }
      continue;
    }
    for (int child_index = 0; child_index < node.child_count; ++child_index) {
      const int child = node.children[child_index];
      const double bound = aabb_lower_bound(
          core.node_min.data() + static_cast<std::size_t>(child) * core.dimension,
          core.node_max.data() + static_cast<std::size_t>(child) * core.dimension,
          query, core.dimension);
      if (bound <= radius_sq + epsilon)
        pq_push(pq, pq_size, {static_cast<float>(bound), child});
    }
  }
}

bool valid_build_options(const BuildOptions& options) {
  return options.leaf_capacity >= 16 && options.leaf_capacity <= 4096 &&
         options.fanout >= 2 && options.fanout <= kMaxFanout &&
         options.kmeans_iterations >= 1 && options.kmeans_iterations <= 32;
}

Status validate_cloud(const PointCloudView& cloud) {
  if (cloud.dimension < kMinDimension || cloud.dimension > kMaxDimension) {
    return Status::DimensionOutOfRange;
  }
  if (cloud.count == 0 || cloud.coordinates == nullptr) return Status::InvalidArgument;
  if (cloud.count > std::numeric_limits<std::size_t>::max() /
                        static_cast<std::size_t>(cloud.dimension)) {
    return Status::InvalidArgument;
  }
  const std::size_t values = cloud.count * static_cast<std::size_t>(cloud.dimension);
  for (std::size_t i = 0; i < values; ++i) {
    if (!finite_float(cloud.coordinates[i])) return Status::NonFiniteCoordinate;
  }
  return Status::Ok;
}

Status validate_queries(const float* queries, std::size_t query_count, int dimension) {
  if (query_count == 0) return Status::Ok;
  if (queries == nullptr) return Status::InvalidArgument;
  const std::size_t values = query_count * static_cast<std::size_t>(dimension);
  for (std::size_t i = 0; i < values; ++i) {
    if (!finite_float(queries[i])) return Status::NonFiniteCoordinate;
  }
  return Status::Ok;
}

Status validate_radii(const float* radii, std::size_t query_count) {
  if (query_count == 0) return Status::Ok;
  if (radii == nullptr) return Status::InvalidArgument;
  for (std::size_t i = 0; i < query_count; ++i) {
    if (!finite_float(radii[i]) || radii[i] < 0.0f) return Status::NegativeRadius;
  }
  return Status::Ok;
}

}  // namespace

struct SpatialIndex::Impl {
  int dimension = 0;
  BuildOptions options;
  IndexCore primary;
  IndexCore delta;
  std::vector<float> delta_source_coordinates;
  std::vector<std::uint32_t> delta_source_ids;
  std::vector<std::uint64_t> active_bits;
  std::uint32_t next_id = 0;
  std::size_t active_count = 0;
  double max_abs_coordinate = 0.0;

  bool is_active(std::uint32_t id) const {
    if (id >= next_id || active_bits.empty()) return false;
    return active_bit(active_bits, id);
  }

  std::size_t workspace_entries_needed() const {
    return std::max(primary.nodes.size(), delta.nodes.size()) + 1;
  }

  std::size_t memory_bytes() const {
    return primary.memory_bytes() + delta.memory_bytes() +
           active_bits.capacity() * sizeof(std::uint64_t) +
           delta_source_coordinates.capacity() * sizeof(float) +
           delta_source_ids.capacity() * sizeof(std::uint32_t);
  }

  Status build(const PointCloudView& cloud, const BuildOptions& build_options) {
    if (!valid_build_options(build_options)) return Status::InvalidArgument;
    Status status = validate_cloud(cloud);
    if (status != Status::Ok) return status;
    if (cloud.count > static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max())) {
      return Status::InvalidArgument;
    }

    dimension = cloud.dimension;
    options = build_options;
    const std::uint32_t point_count = static_cast<std::uint32_t>(cloud.count);
    next_id = point_count;
    active_count = cloud.count;
    active_bits.assign((static_cast<std::size_t>(point_count) + 63U) / 64U, ~0ULL);
    for (std::uint32_t id = point_count; (id & 63U) != 0 && id < point_count; ++id) {
      // The final partial word already has its unused high bits set, but ids
      // above point_count are never addressed.
    }
    max_abs_coordinate = 0.0;
    primary.build(cloud.coordinates, nullptr, cloud.count, dimension, options,
                  max_abs_coordinate);
    return Status::Ok;
  }

  Status insert(const PointCloudView& points, std::uint32_t* first_id_out) {
    if (points.dimension != dimension) return Status::DimensionOutOfRange;
    Status status = validate_cloud(points);
    if (status != Status::Ok) return status;
    const std::uint64_t last_id =
        static_cast<std::uint64_t>(next_id) + static_cast<std::uint64_t>(points.count);
    if (last_id > static_cast<std::uint64_t>(std::numeric_limits<std::uint32_t>::max())) {
      return Status::InvalidArgument;
    }

    const std::uint32_t first_id = next_id;
    if (first_id_out != nullptr) *first_id_out = first_id;

    delta_source_coordinates.insert(
        delta_source_coordinates.end(), points.coordinates,
        points.coordinates + points.count * static_cast<std::size_t>(dimension));
    for (std::size_t i = 0; i < points.count; ++i) {
      delta_source_ids.push_back(next_id + static_cast<std::uint32_t>(i));
    }

    const std::size_t words = (static_cast<std::size_t>(last_id) + 63U) / 64U;
    active_bits.resize(words, 0);
    for (std::uint32_t id = first_id; id < static_cast<std::uint32_t>(last_id); ++id) {
      active_bits[id >> 6] |= 1ULL << (id & 63U);
    }

    active_count += points.count;
    next_id = static_cast<std::uint32_t>(last_id);
    const std::size_t inserted_values = points.count * static_cast<std::size_t>(dimension);
    for (std::size_t i = 0; i < inserted_values; ++i) {
      const float value = points.coordinates[i];
      max_abs_coordinate = std::max(max_abs_coordinate,
                                    std::fabs(static_cast<double>(value)));
    }

    delta.build(delta_source_coordinates.data(), delta_source_ids.data(),
                delta_source_ids.size(), dimension, options, max_abs_coordinate);
    return Status::Ok;
  }

  Status soft_delete(const std::uint32_t* ids, std::size_t count) {
    if (ids == nullptr || count == 0) return Status::InvalidArgument;
    for (std::size_t i = 0; i < count; ++i) {
      const std::uint32_t id = ids[i];
      if (id >= next_id) return Status::InvalidArgument;
      const std::uint64_t mask = 1ULL << (id & 63U);
      if ((active_bits[id >> 6] & mask) != 0) {
        active_bits[id >> 6] &= ~mask;
        --active_count;
      }
    }
    return Status::Ok;
  }

  Status compact() {
    std::vector<float> merged_coordinates;
    std::vector<std::uint32_t> merged_ids;
    merged_coordinates.reserve(active_count * static_cast<std::size_t>(dimension));
    merged_ids.reserve(active_count);

    auto append_core = [&](const IndexCore& core) {
      for (std::size_t position = 0; position < core.ids.size(); ++position) {
        const std::uint32_t id = core.ids[position];
        if (!is_active(id)) continue;
        const float* row = core.coordinates.data() + position * dimension;
        merged_coordinates.insert(merged_coordinates.end(), row, row + dimension);
        merged_ids.push_back(id);
      }
    };
    append_core(primary);
    append_core(delta);

    IndexCore rebuilt;
    double max_abs = max_abs_coordinate;
    rebuilt.build(merged_coordinates.data(), merged_ids.data(), merged_ids.size(),
                  dimension, options, max_abs);
    primary = std::move(rebuilt);
    delta = IndexCore{};
    std::vector<float>().swap(delta_source_coordinates);
    std::vector<std::uint32_t>().swap(delta_source_ids);
    return Status::Ok;
  }
};

SpatialIndex::SpatialIndex() : impl_(std::make_unique<Impl>()) {}

SpatialIndex::~SpatialIndex() = default;

Status SpatialIndex::build(const PointCloudView& cloud, const BuildOptions& options) {
  auto new_impl = std::make_unique<Impl>();
  Status status = new_impl->build(cloud, options);
  if (status != Status::Ok) return status;
  impl_ = std::move(new_impl);
  return Status::Ok;
}

Status SpatialIndex::insertPoints(const PointCloudView& points,
                                  std::uint32_t* first_id_out) {
  if (impl_->dimension == 0) return Status::InvalidArgument;
  return impl_->insert(points, first_id_out);
}

Status SpatialIndex::softDelete(const std::uint32_t* ids, std::size_t count) {
  if (impl_->dimension == 0) return Status::InvalidArgument;
  return impl_->soft_delete(ids, count);
}

Status SpatialIndex::compact() {
  if (impl_->dimension == 0) return Status::InvalidArgument;
  return impl_->compact();
}

int SpatialIndex::dimension() const noexcept { return impl_ ? impl_->dimension : 0; }

std::size_t SpatialIndex::totalIdCount() const noexcept {
  return impl_ ? static_cast<std::size_t>(impl_->next_id) : 0;
}

std::size_t SpatialIndex::activeCount() const noexcept {
  return impl_ ? impl_->active_count : 0;
}

std::size_t SpatialIndex::memoryBytes() const noexcept {
  return impl_ ? impl_->memory_bytes() : 0;
}

QueryWorkspace SpatialIndex::createWorkspace() const {
  return QueryWorkspace(impl_ ? impl_->workspace_entries_needed() : 1);
}

Status SpatialIndex::batchKnn(const float* queries,
                              std::size_t query_count,
                              int k,
                              KnnResult* output,
                              QueryWorkspace& workspace) const {
  if (!impl_ || impl_->dimension == 0) return Status::InvalidArgument;
  if (query_count == 0) return Status::Ok;
  if (k <= 0) return Status::KOutOfRange;
  if (static_cast<std::size_t>(k) > impl_->active_count) return Status::KOutOfRange;
  if (queries == nullptr || output == nullptr) return Status::InvalidArgument;
  Status query_status = validate_queries(queries, query_count, impl_->dimension);
  if (query_status != Status::Ok) return query_status;
  if (workspace.entries.size() < impl_->workspace_entries_needed()) {
    return Status::WorkspaceTooSmall;
  }

  const int dimension = impl_->dimension;
  for (std::size_t qi = 0; qi < query_count; ++qi) {
    const float* query = queries + qi * static_cast<std::size_t>(dimension);
    KnnResult* result = output + qi * static_cast<std::size_t>(k);
    const bool fast_float =
        impl_->max_abs_coordinate <= kFastFloatCoordinateLimit &&
        query_max_abs(query, dimension) <= kFastFloatCoordinateLimit;

    constexpr int kFastHeapLimit = 64;
    if (fast_float && k <= kFastHeapLimit) {
      FastCandidate fast_storage[kFastHeapLimit];
      FastKnnHeap heap(fast_storage, k);
      search_knn_core(impl_->primary, query, heap, workspace, impl_->active_bits, fast_float);
      if (!impl_->delta.nodes.empty()) {
        search_knn_core(impl_->delta, query, heap, workspace, impl_->active_bits, fast_float);
      }
      std::sort(fast_storage, fast_storage + k, [](const FastCandidate& a, const FastCandidate& b) {
        if (a.score != b.score) return a.score < b.score;
        return a.id < b.id;
      });
      for (int j = 0; j < k; ++j) {
        result[j] = KnnResult{fast_storage[j].id,
                              static_cast<double>(std::sqrt(std::max(0.0f, fast_storage[j].score)))};
      }
    } else {
      KnnHeap heap(result, k);
      search_knn_core(impl_->primary, query, heap, workspace, impl_->active_bits, fast_float);
      if (!impl_->delta.nodes.empty()) {
        search_knn_core(impl_->delta, query, heap, workspace, impl_->active_bits, fast_float);
      }
      std::sort(result, result + k, [](const KnnResult& a, const KnnResult& b) {
        if (a.distance != b.distance) return a.distance < b.distance;
        return a.id < b.id;
      });
      for (int j = 0; j < k; ++j) {
        result[j].distance = std::sqrt(std::max(0.0, result[j].distance));
      }
    }
  }
  return Status::Ok;
}

Status SpatialIndex::batchKnn(const float* queries,
                               std::size_t query_count,
                               int k,
                               std::vector<KnnResult>& output) const {
  if (k <= 0) return Status::KOutOfRange;
  output.assign(query_count * static_cast<std::size_t>(k), KnnResult{});
  QueryWorkspace workspace = createWorkspace();
  return batchKnn(queries, query_count, k, output.data(), workspace);
}

Status SpatialIndex::batchRadiusCounts(const float* queries,
                                       std::size_t query_count,
                                       const float* radii,
                                       std::uint32_t* counts,
                                       QueryWorkspace& workspace) const {
  if (!impl_ || impl_->dimension == 0) return Status::InvalidArgument;
  if (query_count == 0) return Status::Ok;
  if (queries == nullptr || radii == nullptr || counts == nullptr) {
    return Status::InvalidArgument;
  }
  Status query_status = validate_queries(queries, query_count, impl_->dimension);
  if (query_status != Status::Ok) return query_status;
  Status radius_status = validate_radii(radii, query_count);
  if (radius_status != Status::Ok) return radius_status;
  if (workspace.entries.size() < impl_->workspace_entries_needed()) {
    return Status::WorkspaceTooSmall;
  }

  const int dimension = impl_->dimension;
  for (std::size_t qi = 0; qi < query_count; ++qi) {
    const float* query = queries + qi * static_cast<std::size_t>(dimension);
    const double radius_sq = static_cast<double>(radii[qi]) * static_cast<double>(radii[qi]);
    std::uint32_t count = 0;
    search_radius_count_core(impl_->primary, query, radius_sq, workspace,
                             impl_->active_bits, count);
    if (!impl_->delta.nodes.empty()) {
      search_radius_count_core(impl_->delta, query, radius_sq, workspace,
                               impl_->active_bits, count);
    }
    counts[qi] = count;
  }
  return Status::Ok;
}

Status SpatialIndex::batchRadiusFill(const float* queries,
                                     std::size_t query_count,
                                     const float* radii,
                                     RadiusBuffer& buffer,
                                     QueryWorkspace& workspace) const {
  if (!impl_ || impl_->dimension == 0) return Status::InvalidArgument;
  if (query_count == 0) return Status::Ok;
  if (queries == nullptr || radii == nullptr || buffer.offsets == nullptr) {
    return Status::InvalidArgument;
  }
  if (buffer.hits == nullptr && buffer.capacity != 0) {
    return Status::InvalidArgument;
  }
  Status query_status = validate_queries(queries, query_count, impl_->dimension);
  if (query_status != Status::Ok) return query_status;
  Status radius_status = validate_radii(radii, query_count);
  if (radius_status != Status::Ok) return radius_status;
  if (workspace.entries.size() < impl_->workspace_entries_needed()) {
    return Status::WorkspaceTooSmall;
  }
  const std::uint32_t total = buffer.offsets[query_count];
  if (buffer.offsets[0] != 0 || buffer.capacity < static_cast<std::size_t>(total)) {
    return Status::BufferTooSmall;
  }
  if (total > 0 && buffer.hits == nullptr) return Status::InvalidArgument;

  const int dimension = impl_->dimension;
  for (std::size_t qi = 0; qi < query_count; ++qi) {
    const float* query = queries + qi * static_cast<std::size_t>(dimension);
    const double radius_sq = static_cast<double>(radii[qi]) * static_cast<double>(radii[qi]);
    const std::size_t start = buffer.offsets[qi];
    const std::size_t segment_capacity =
        static_cast<std::size_t>(buffer.offsets[qi + 1]) - start;
    std::size_t emitted = 0;
    search_radius_fill_core(impl_->primary, query, radius_sq, buffer.hits + start,
                            segment_capacity, emitted, workspace, impl_->active_bits);
    if (!impl_->delta.nodes.empty()) {
      search_radius_fill_core(impl_->delta, query, radius_sq, buffer.hits + start,
                              segment_capacity, emitted, workspace, impl_->active_bits);
    }
    std::sort(buffer.hits + start, buffer.hits + start + emitted,
              [](const RadiusResult& a, const RadiusResult& b) {
                if (a.distance != b.distance) return a.distance < b.distance;
                return a.id < b.id;
              });
  }
  return Status::Ok;
}

Status SpatialIndex::batchRadius(const float* queries,
                                 std::size_t query_count,
                                 const float* radii,
                                 std::vector<std::uint32_t>& offsets,
                                 std::vector<RadiusResult>& hits) const {
  if (!impl_ || impl_->dimension == 0) return Status::InvalidArgument;
  offsets.assign(query_count + 1, 0);
  if (query_count == 0) {
    hits.clear();
    return Status::Ok;
  }
  std::vector<std::uint32_t> counts(query_count, 0);
  QueryWorkspace workspace = createWorkspace();
  Status status = batchRadiusCounts(queries, query_count, radii, counts.data(), workspace);
  if (status != Status::Ok) return status;

  std::uint64_t total = 0;
  for (std::size_t i = 0; i < query_count; ++i) {
    total += counts[i];
    if (total > static_cast<std::uint64_t>(std::numeric_limits<std::uint32_t>::max())) {
      return Status::BufferTooSmall;
    }
    offsets[i + 1] = static_cast<std::uint32_t>(total);
  }
  hits.resize(static_cast<std::size_t>(total));
  RadiusBuffer buffer{offsets.data(), hits.data(), hits.size()};
  return batchRadiusFill(queries, query_count, radii, buffer, workspace);
}

}  // namespace spatial_index
