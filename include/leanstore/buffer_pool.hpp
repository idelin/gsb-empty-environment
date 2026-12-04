#pragma once

#include "leanstore/disk.hpp"
#include "leanstore/page_frame.hpp"
#include "leanstore/random.hpp"
#include "leanstore/types.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace leanstore {

class BufferPoolError : public std::runtime_error {
public:
  explicit BufferPoolError(const std::string& message)
      : std::runtime_error(message) {}
};

struct BufferPoolConfig {
  std::size_t frame_count = 16;
  // Cooling is requested when the number of free frames is below this value.
  std::size_t low_free_watermark = 4;
  std::size_t cool_batch = 4;
};

struct PoolStats {
  std::uint64_t pid_misses = 0;
  std::uint64_t swizzles = 0;
  std::uint64_t cool_promotions = 0;
  std::uint64_t pages_cooled = 0;
  std::uint64_t pages_evicted = 0;
  std::uint64_t dirty_flushes = 0;
};

struct MaintenanceResult {
  std::size_t cooled = 0;
  std::size_t evicted = 0;
};

// Optional page payload codec. The buffer pool remains generic and only knows
// fixed-size byte frames; storage engines use this to construct their in-page
// slot objects and to serialize logical PIDs before flushing.
class PageCodec {
public:
  virtual ~PageCodec() = default;

  // image contains exactly kPageSize bytes read from the simulated disk.
  virtual void decode(PageFrame& frame, const std::byte* image) = 0;

  // Write a persistent kPageSize image. Swizzled child pointers must be
  // converted back to logical PIDs here.
  virtual void encode(const PageFrame& frame, std::byte* image) const = 0;
};

using PagePredicate = std::function<bool(const PageFrame&)>;

class BufferPool {
public:
  BufferPool(SimulatedDisk& disk,
             BufferPoolConfig config = BufferPoolConfig{},
             PageCodec* codec = nullptr);
  ~BufferPool();

  BufferPool(const BufferPool&) = delete;
  BufferPool& operator=(const BufferPool&) = delete;

  // Resolve a parent slot. The fast HOT path performs one atomic load and a
  // direct tagged-pointer dereference, without a PID hash-table lookup.
  PageHandle resolve(SwizzleSlot& slot, PageFrame* parent_frame = nullptr);

  PageHandle resolveRoot(SwizzleSlot& root_slot) {
    return resolve(root_slot, nullptr);
  }

  // Move one eligible HOT frame into the cooling FIFO. The parent slot stays
  // swizzled until the frame reaches the head and is evicted.
  bool coolPage(PageFrame& frame);

  // Randomly sample and cool eligible HOT frames. Eligibility additionally
  // requires zero currently swizzled outgoing child slots.
  std::size_t coolRandomPages(Random& rng, std::size_t sample_count,
                              const PagePredicate& eligible);

  // Trigger cooling only when free frames are below the configured watermark.
  std::size_t maybeCool(Random& rng, const PagePredicate& eligible,
                        std::size_t sample_count = 0);

  // Evict the cooling FIFO head: atomically unswizzle its parent slot, flush
  // if dirty, then release the frame.
  bool evictCoolingHead();
  std::size_t evictCoolingQueue();

  // Convenience driver for a deterministic/background maintenance step.
  MaintenanceResult maintenanceCycle(Random& rng,
                                      const PagePredicate& eligible,
                                      std::size_t cool_samples = 2,
                                      std::size_t evict_heads = 1);

  void setCodec(PageCodec* codec) noexcept { codec_ = codec; }
  PageCodec* codec() const noexcept { return codec_; }

  // Optional selector used as a deterministic fallback when a PID miss needs
  // a frame and the cooling FIFO is empty. The pool still applies the hard
  // no-swizzled-child invariant to every selected page.
  void setCoolingPredicate(PagePredicate predicate) {
    cooling_predicate_ = std::move(predicate);
  }

  std::size_t freeFrames() const;
  std::size_t coolingQueueSize() const;
  std::vector<PageFrame*> activeFrames() const;
  PageFrame* findFrameByPid(PageId pid) const;

  PoolStats stats() const;
  const BufferPoolConfig& config() const noexcept { return config_; }

  // Checks pool-owned reverse references and cooling-queue membership.
  bool checkReversePointers(std::string* error = nullptr) const;

private:
  bool coolPageLocked(PageFrame& frame);
  std::size_t coolRandomLocked(Random& rng, std::size_t sample_count,
                              const PagePredicate& eligible);
  PageFrame* acquireFreeFrame();
  PageHandle loadPid(SwizzleSlot& slot, PageFrame* parent_frame, PageId pid);
  void flushFrame(PageFrame& frame);

  mutable std::mutex mutex_;
  SimulatedDisk& disk_;
  BufferPoolConfig config_;
  PageCodec* codec_;

  std::vector<std::unique_ptr<PageFrame>> frames_;
  std::vector<PageFrame*> free_frames_;
  CoolingQueue cooling_queue_;
  PagePredicate cooling_predicate_;
  Random emergency_rng_;

  std::atomic<std::uint64_t> stat_pid_misses_{0};
  std::atomic<std::uint64_t> stat_swizzles_{0};
  std::atomic<std::uint64_t> stat_promotions_{0};
  std::atomic<std::uint64_t> stat_cooled_{0};
  std::atomic<std::uint64_t> stat_evicted_{0};
  std::atomic<std::uint64_t> stat_flushes_{0};
};

}  // namespace leanstore
