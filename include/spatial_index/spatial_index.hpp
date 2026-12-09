#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace spatial_index {

inline constexpr int kMinDimension = 8;
inline constexpr int kMaxDimension = 20;
inline constexpr int kMaxFanout = 8;

enum class Status {
  Ok = 0,
  InvalidArgument,
  DimensionOutOfRange,
  NonFiniteCoordinate,
  NegativeRadius,
  KOutOfRange,
  BufferTooSmall,
  WorkspaceTooSmall,
  InternalError
};

const char* status_text(Status status) noexcept;

struct PointCloudView {
  int dimension = 0;
  std::size_t count = 0;
  const float* coordinates = nullptr;
};

struct BuildOptions {
  int leaf_capacity = 32;
  int fanout = 4;
  int kmeans_iterations = 6;
};

struct KnnResult {
  std::uint32_t id = 0;
  double distance = 0.0;
};

struct RadiusResult {
  std::uint32_t id = 0;
  double distance = 0.0;
};

struct TraversalEntry {
  float lower_bound = 0.0f;
  int node = -1;
};

// Reusable per worker-thread storage.  All vectors are sized before the query
// phase; batch queries never allocate through this workspace.
class QueryWorkspace {
 public:
  QueryWorkspace() = default;
  explicit QueryWorkspace(std::size_t traversal_capacity);

  void reserve_traversal(std::size_t capacity);
  std::size_t traversal_capacity() const noexcept { return entries.size(); }

  std::vector<TraversalEntry> entries;
};

struct RadiusBuffer {
  std::uint32_t* offsets = nullptr;  // query_count + 1
  RadiusResult* hits = nullptr;      // capacity entries
  std::size_t capacity = 0;
};

class SpatialIndex {
 public:
  SpatialIndex();
  ~SpatialIndex();
  SpatialIndex(const SpatialIndex&) = delete;
  SpatialIndex& operator=(const SpatialIndex&) = delete;

  Status build(const PointCloudView& cloud, const BuildOptions& options = {});

  // Appends a small batch of points.  New ids are returned through
  // first_id_out when non-null.  The delta set is searched together with the
  // primary tree until compact() merges it.
  Status insertPoints(const PointCloudView& points, std::uint32_t* first_id_out = nullptr);

  // Marks ids as deleted.  Deleted points remain in storage but are excluded
  // from every result.  Re-deleting an id is allowed.
  Status softDelete(const std::uint32_t* ids, std::size_t count);

  // Rebuilds the primary tree from all currently active points and clears the
  // insertion delta.  This is an update-phase operation and may allocate.
  Status compact();

  int dimension() const noexcept;
  std::size_t totalIdCount() const noexcept;
  std::size_t activeCount() const noexcept;
  std::size_t memoryBytes() const noexcept;
  QueryWorkspace createWorkspace() const;

  // Zero-allocation query path.  output has query_count * k entries.  The
  // same workspace must not be used concurrently by two threads; create one
  // workspace per worker.
  Status batchKnn(const float* queries,
                  std::size_t query_count,
                  int k,
                  KnnResult* output,
                  QueryWorkspace& workspace) const;

  // Convenience wrapper; output is resized to query_count * k.
  Status batchKnn(const float* queries,
                  std::size_t query_count,
                  int k,
                  std::vector<KnnResult>& output) const;

  // Two-phase radius API.  First obtain per-query counts, build prefix
  // offsets, allocate hits, then fill the flattened buffer.
  Status batchRadiusCounts(const float* queries,
                          std::size_t query_count,
                          const float* radii,
                          std::uint32_t* counts,
                          QueryWorkspace& workspace) const;

  Status batchRadiusFill(const float* queries,
                        std::size_t query_count,
                        const float* radii,
                        RadiusBuffer& buffer,
                        QueryWorkspace& workspace) const;

  // Allocating convenience API used by tests and simple hosts.
  Status batchRadius(const float* queries,
                    std::size_t query_count,
                    const float* radii,
                    std::vector<std::uint32_t>& offsets,
                    std::vector<RadiusResult>& hits) const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace spatial_index
