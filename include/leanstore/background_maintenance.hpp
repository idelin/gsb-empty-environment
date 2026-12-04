#pragma once

#include "leanstore/buffer_pool.hpp"
#include "leanstore/random.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>

namespace leanstore {

// Drives the cooling protocol from a background thread. The actual state
// transitions live in BufferPool and remain usable deterministically without
// this class.
class BackgroundMaintenance {
public:
  BackgroundMaintenance(BufferPool& pool, PagePredicate eligible,
                        std::uint64_t seed = 0xBEEFCAFEULL,
                        std::chrono::milliseconds interval =
                            std::chrono::milliseconds(1))
      : pool_(pool),
        eligible_(std::move(eligible)),
        rng_(seed),
        interval_(interval) {}

  ~BackgroundMaintenance() { stop(); }

  BackgroundMaintenance(const BackgroundMaintenance&) = delete;
  BackgroundMaintenance& operator=(const BackgroundMaintenance&) = delete;

  void start() {
    if (running_.exchange(true)) {
      return;
    }
    worker_ = std::thread([this] { run(); });
  }

  void stop() {
    running_.store(false, std::memory_order_release);
    cv_.notify_all();
    if (worker_.joinable()) {
      worker_.join();
    }
  }

  bool running() const noexcept {
    return running_.load(std::memory_order_acquire);
  }

private:
  void run() {
    while (running_.load(std::memory_order_acquire)) {
      pool_.maybeCool(rng_, eligible_, 2);
      pool_.evictCoolingHead();

      std::unique_lock<std::mutex> control_lock(control_mutex_);
      cv_.wait_for(control_lock, interval_, [this] {
        return !running_.load(std::memory_order_acquire);
      });
    }
  }

  BufferPool& pool_;
  PagePredicate eligible_;
  Random rng_;
  std::chrono::milliseconds interval_;

  std::atomic<bool> running_{false};
  std::mutex control_mutex_;
  std::condition_variable cv_;
  std::thread worker_;
};

}  // namespace leanstore
