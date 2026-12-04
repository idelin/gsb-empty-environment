#include "leanstore/buffer_pool.hpp"

#include <algorithm>
#include <cstring>
#include <exception>
#include <string>
#include <utility>

namespace leanstore {

BufferPool::BufferPool(SimulatedDisk& disk, BufferPoolConfig config,
                       PageCodec* codec)
    : disk_(disk), config_(config), codec_(codec) {
  if (config_.frame_count == 0) {
    throw BufferPoolError("BufferPoolConfig::frame_count must be positive");
  }
  if (config_.low_free_watermark > config_.frame_count) {
    config_.low_free_watermark = config_.frame_count;
  }
  if (config_.cool_batch == 0) {
    config_.cool_batch = 1;
  }

  frames_.reserve(config_.frame_count);
  for (std::size_t index = 0; index < config_.frame_count; ++index) {
    auto frame = std::make_unique<PageFrame>();
    frame->state.store(PageState::EVICTED, std::memory_order_release);
    free_frames_.push_back(frame.get());
    frames_.push_back(std::move(frame));
  }
}

BufferPool::~BufferPool() = default;

PoolStats BufferPool::stats() const {
  return PoolStats{
      stat_pid_misses_.load(std::memory_order_acquire),
      stat_swizzles_.load(std::memory_order_acquire),
      stat_promotions_.load(std::memory_order_acquire),
      stat_cooled_.load(std::memory_order_acquire),
      stat_evicted_.load(std::memory_order_acquire),
      stat_flushes_.load(std::memory_order_acquire),
  };
}

std::size_t BufferPool::freeFrames() const {
  std::lock_guard<std::mutex> guard(mutex_);
  return free_frames_.size();
}

std::size_t BufferPool::coolingQueueSize() const {
  std::lock_guard<std::mutex> guard(mutex_);
  return cooling_queue_.size();
}

std::vector<PageFrame*> BufferPool::activeFrames() const {
  std::lock_guard<std::mutex> guard(mutex_);
  std::vector<PageFrame*> result;
  result.reserve(frames_.size());
  for (const auto& frame : frames_) {
    if (frame->pid != kInvalidPageId &&
        frame->state.load(std::memory_order_acquire) != PageState::EVICTED) {
      result.push_back(frame.get());
    }
  }
  return result;
}

PageFrame* BufferPool::findFrameByPid(PageId pid) const {
  std::lock_guard<std::mutex> guard(mutex_);
  for (const auto& frame : frames_) {
    if (frame->pid == pid &&
        frame->state.load(std::memory_order_acquire) != PageState::EVICTED) {
      return frame.get();
    }
  }
  return nullptr;
}

bool BufferPool::coolPageLocked(PageFrame& frame) {
  if (frame.state.load(std::memory_order_acquire) != PageState::HOT) {
    return false;
  }
  if (frame.in_cooling.load(std::memory_order_acquire)) {
    return false;
  }
  if (frame.pin_count.load(std::memory_order_acquire) != 0) {
    return false;
  }
  // The hard parent/child invariant: a page with a swizzled outgoing child
  // slot is a parent and cannot enter cooling/eviction until every child has
  // been unswizzled and its count has reached zero.
  if (frame.swizzled_children.load(std::memory_order_acquire) != 0) {
    return false;
  }

  frame.state.store(PageState::COOL, std::memory_order_release);
  frame.in_cooling.store(true, std::memory_order_release);
  cooling_queue_.push_back(&frame);
  frame.cooling_iterator = std::prev(cooling_queue_.end());
  stat_cooled_.fetch_add(1, std::memory_order_acq_rel);
  return true;
}

bool BufferPool::coolPage(PageFrame& frame) {
  std::lock_guard<std::mutex> guard(mutex_);
  return coolPageLocked(frame);
}

std::size_t BufferPool::coolRandomLocked(Random& rng,
                                         std::size_t sample_count,
                                         const PagePredicate& eligible) {
  std::vector<PageFrame*> candidates;
  candidates.reserve(frames_.size());

  for (const auto& frame : frames_) {
    if (frame->state.load(std::memory_order_acquire) != PageState::HOT ||
        frame->in_cooling.load(std::memory_order_acquire) ||
        frame->pin_count.load(std::memory_order_acquire) != 0 ||
        frame->swizzled_children.load(std::memory_order_acquire) != 0) {
      continue;
    }
    if (eligible && !eligible(*frame)) {
      continue;
    }
    candidates.push_back(frame.get());
  }

  const std::size_t selected = std::min(sample_count, candidates.size());
  std::size_t cooled = 0;
  for (std::size_t index = 0; index < selected; ++index) {
    const std::size_t chosen = rng.nextIndex(candidates.size());
    PageFrame* frame = candidates[chosen];
    candidates[chosen] = candidates.back();
    candidates.pop_back();
    if (coolPageLocked(*frame)) {
      ++cooled;
    }
  }
  return cooled;
}

std::size_t BufferPool::coolRandomPages(Random& rng,
                                       std::size_t sample_count,
                                       const PagePredicate& eligible) {
  std::lock_guard<std::mutex> guard(mutex_);
  return coolRandomLocked(rng, sample_count, eligible);
}

std::size_t BufferPool::maybeCool(Random& rng,
                                 const PagePredicate& eligible,
                                 std::size_t sample_count) {
  std::lock_guard<std::mutex> guard(mutex_);
  if (free_frames_.size() >= config_.low_free_watermark) {
    return 0;
  }
  const std::size_t wanted =
      sample_count == 0 ? config_.cool_batch : sample_count;
  return coolRandomLocked(rng, wanted, eligible);
}

MaintenanceResult BufferPool::maintenanceCycle(Random& rng,
                                              const PagePredicate& eligible,
                                              std::size_t cool_samples,
                                              std::size_t evict_heads) {
  MaintenanceResult result;
  result.cooled = maybeCool(rng, eligible, cool_samples);
  for (std::size_t index = 0; index < evict_heads; ++index) {
    if (!evictCoolingHead()) {
      break;
    }
    ++result.evicted;
  }
  return result;
}

std::size_t BufferPool::evictCoolingQueue() {
  std::size_t evicted = 0;
  while (evictCoolingHead()) {
    ++evicted;
  }
  return evicted;
}

PageFrame* BufferPool::acquireFreeFrame() {
  while (true) {
    {
      std::lock_guard<std::mutex> guard(mutex_);
      if (!free_frames_.empty()) {
        PageFrame* frame = free_frames_.back();
        free_frames_.pop_back();
        return frame;
      }
    }

    if (!evictCoolingHead()) {
      if (cooling_predicate_) {
        const std::size_t cooled =
            coolRandomPages(emergency_rng_, config_.cool_batch,
                            cooling_predicate_);
        if (cooled > 0) {
          continue;
        }
      }
      throw BufferPoolError(
          "buffer pool exhausted: no free frame and empty cooling FIFO");
    }
  }
}

void BufferPool::flushFrame(PageFrame& frame) {
  if (codec_ != nullptr) {
    std::array<std::byte, kPageSize> image{};
    codec_->encode(frame, image.data());
    if (!disk_.write(frame.pid, image.data(), image.size())) {
      throw BufferPoolError("failed to flush encoded page to simulated disk");
    }
  } else {
    if (!disk_.write(frame.pid, frame.data.data(), frame.data.size())) {
      throw BufferPoolError("failed to flush page to simulated disk");
    }
  }
}

bool BufferPool::evictCoolingHead() {
  PageFrame* frame = nullptr;
  {
    std::lock_guard<std::mutex> guard(mutex_);
    if (cooling_queue_.empty()) {
      return false;
    }

    frame = cooling_queue_.front();
    cooling_queue_.pop_front();
    frame->in_cooling.store(false, std::memory_order_release);
    frame->cooling_iterator = CoolingQueue::iterator{};
    frame->state.store(PageState::EVICTED, std::memory_order_release);
  }

  // Wait for any in-flight handle to leave the page. The page lock also makes
  // the unswizzle/flush/release sequence atomic with respect to page access.
  std::unique_lock<std::mutex> page_lock(frame->version_lock.mutex());

  if (frame->parent_slot == nullptr) {
    throw BufferPoolError("cooling frame has no parent slot reverse reference");
  }

  const std::uint64_t expected_pointer = TaggedPointer::fromFrame(frame).bits();
  const std::uint64_t current_slot = frame->parent_slot->load();
  if (current_slot != expected_pointer) {
    throw BufferPoolError("parent slot does not point to the cooling frame");
  }

  const PageId pid = frame->pid;
  const std::uint64_t pid_bits = TaggedPointer::fromPid(pid).bits();
  std::uint64_t expected = expected_pointer;
  if (!frame->parent_slot->compareExchange(expected, pid_bits)) {
    throw BufferPoolError("atomic unswizzle CAS failed");
  }

  if (frame->parent_frame != nullptr) {
    const std::uint32_t outgoing =
        frame->parent_frame->swizzled_children.load(std::memory_order_acquire);
    if (outgoing == 0) {
      throw BufferPoolError("parent swizzled-child counter underflow");
    }
    frame->parent_frame->swizzled_children.fetch_sub(
        1, std::memory_order_acq_rel);
  }

  // Protocol order: restore the logical PID first, then persist a dirty page.
  if (frame->dirty) {
    flushFrame(*frame);
    stat_flushes_.fetch_add(1, std::memory_order_acq_rel);
  }

  frame->data.fill(std::byte{0});
  frame->pid = kInvalidPageId;
  frame->dirty = false;
  frame->parent_slot = nullptr;
  frame->parent_frame = nullptr;
  frame->swizzled_children.store(0, std::memory_order_release);
  frame->pin_count.store(0, std::memory_order_release);
  frame->state.store(PageState::EVICTED, std::memory_order_release);
  page_lock.unlock();

  {
    std::lock_guard<std::mutex> guard(mutex_);
    free_frames_.push_back(frame);
    stat_evicted_.fetch_add(1, std::memory_order_acq_rel);
  }
  return true;
}

PageHandle BufferPool::loadPid(SwizzleSlot& slot, PageFrame* parent_frame,
                               PageId pid) {
  PageFrame* frame = acquireFreeFrame();

  frame->data.fill(std::byte{0});
  frame->pid = pid;
  frame->dirty = false;
  frame->pin_count.store(0, std::memory_order_release);
  frame->swizzled_children.store(0, std::memory_order_release);
  frame->in_cooling.store(false, std::memory_order_release);
  frame->parent_slot = nullptr;
  frame->parent_frame = parent_frame;
  frame->state.store(PageState::EVICTED, std::memory_order_release);

  std::array<std::byte, kPageSize> image{};
  if (!disk_.read(pid, image.data(), image.size())) {
    {
      std::lock_guard<std::mutex> guard(mutex_);
      frame->pid = kInvalidPageId;
      frame->state.store(PageState::EVICTED, std::memory_order_release);
      free_frames_.push_back(frame);
    }
    throw BufferPoolError("simulated disk read failed for PID " +
                          std::to_string(pid));
  }

  if (codec_ != nullptr) {
    codec_->decode(*frame, image.data());
  } else {
    std::memcpy(frame->data.data(), image.data(), image.size());
  }

  bool adopted = false;
  {
    std::lock_guard<std::mutex> guard(mutex_);
    const std::uint64_t expected_pid = TaggedPointer::fromPid(pid).bits();
    std::uint64_t expected = expected_pid;
    const std::uint64_t desired_pointer = TaggedPointer::fromFrame(frame).bits();

    if (slot.compareExchange(expected, desired_pointer)) {
      frame->parent_slot = &slot;
      frame->parent_frame = parent_frame;
      frame->state.store(PageState::HOT, std::memory_order_release);
      if (parent_frame != nullptr) {
        parent_frame->swizzled_children.fetch_add(1, std::memory_order_acq_rel);
      }
      stat_pid_misses_.fetch_add(1, std::memory_order_acq_rel);
      stat_swizzles_.fetch_add(1, std::memory_order_acq_rel);
      adopted = true;
    } else {
      // Another thread/load already swizzled this slot. Return this unused
      // frame to the free list and resolve the existing tagged pointer.
      frame->pid = kInvalidPageId;
      frame->state.store(PageState::EVICTED, std::memory_order_release);
      free_frames_.push_back(frame);
    }
  }

  (void)adopted;
  return resolve(slot, parent_frame);
}

PageHandle BufferPool::resolve(SwizzleSlot& slot, PageFrame* parent_frame) {
  while (true) {
    const std::uint64_t raw = slot.load(std::memory_order_acquire);
    const TaggedPointer tagged(raw);

    if (tagged.isPid()) {
      return loadPid(slot, parent_frame, tagged.pid());
    }

    PageFrame* frame = tagged.frame();
    std::unique_lock<std::mutex> page_lock(frame->version_lock.mutex());

    // Recheck after acquiring the frame lock. An evictor may have completed
    // unswizzling while this resolver was waiting for the page lock.
    const std::uint64_t rechecked = slot.load(std::memory_order_acquire);
    const TaggedPointer current(rechecked);
    if (current.isPid() || current.frame() != frame ||
        frame->state.load(std::memory_order_acquire) == PageState::EVICTED) {
      page_lock.unlock();
      continue;
    }

    if (frame->state.load(std::memory_order_acquire) == PageState::COOL) {
      {
        std::lock_guard<std::mutex> pool_lock(mutex_);
        if (frame->state.load(std::memory_order_acquire) == PageState::COOL &&
            frame->in_cooling.load(std::memory_order_acquire)) {
          cooling_queue_.erase(frame->cooling_iterator);
          frame->in_cooling.store(false, std::memory_order_release);
          frame->cooling_iterator = CoolingQueue::iterator{};
          frame->state.store(PageState::HOT, std::memory_order_release);
          stat_promotions_.fetch_add(1, std::memory_order_acq_rel);
        }
      }

      if (frame->state.load(std::memory_order_acquire) == PageState::EVICTED) {
        page_lock.unlock();
        continue;
      }
    }

    frame->pin_count.fetch_add(1, std::memory_order_acq_rel);
    return PageHandle(*frame, std::move(page_lock));
  }
}

bool BufferPool::checkReversePointers(std::string* error) const {
  std::lock_guard<std::mutex> guard(mutex_);

  auto fail = [&error](const std::string& message) {
    if (error != nullptr) {
      *error = message;
    }
    return false;
  };

  for (const auto& frame : frames_) {
    const PageState state =
        frame->state.load(std::memory_order_acquire);
    if (state == PageState::EVICTED || frame->pid == kInvalidPageId) {
      if (state != PageState::EVICTED) {
        return fail("frame has invalid PID but is not EVICTED");
      }
      continue;
    }

    if (frame->parent_slot == nullptr) {
      return fail("active frame has no parent slot");
    }

    const TaggedPointer parent_reference(frame->parent_slot->load());
    if (parent_reference.isPid() || parent_reference.frame() != frame.get()) {
      return fail("parent slot does not swizzle to its reverse-referenced frame");
    }

    const bool queued =
        frame->in_cooling.load(std::memory_order_acquire);
    if (state == PageState::HOT && queued) {
      return fail("HOT frame remains marked as cooling");
    }
    if (state == PageState::COOL && !queued) {
      return fail("COOL frame is not marked in cooling queue");
    }

    if (state == PageState::COOL) {
      bool found = false;
      for (PageFrame* queued_frame : cooling_queue_) {
        if (queued_frame == frame.get()) {
          found = true;
          break;
        }
      }
      if (!found) {
        return fail("COOL frame is absent from cooling FIFO");
      }
    }
  }

  for (PageFrame* queued_frame : cooling_queue_) {
    if (queued_frame->state.load(std::memory_order_acquire) !=
        PageState::COOL) {
      return fail("cooling FIFO contains a non-COOL frame");
    }
  }

  return true;
}

}  // namespace leanstore
