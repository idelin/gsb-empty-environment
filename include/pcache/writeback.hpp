// SPDX-License-Identifier: MIT
//
// pcache - a deterministic, zero-dependency C++17 simulation of the Linux
// page-cache dirty-throttling and BDI writeback engine.
//
// The library reproduces, in a single-threaded event-driven model driven by a
// virtual clock, the four classic mechanisms of mm/page-writeback.c and
// fs/fs-writeback.c:
//
//   1. Dual thresholds (background_thresh / dirty_thresh) with a smooth
//      setpoint controller: no throttling below freerun, a cubic pos_ratio
//      curve between freerun and dirty_thresh, and aggressive (but never
//      hard-locking) throttling as dirty pages approach dirty_thresh.
//   2. Per-BDI strict proportional isolation: every backing device receives a
//      dynamic share of the global budget derived from its EWMA completed
//      write bandwidth, and is throttled independently against its own
//      bdi_thresh so a saturated slow disk cannot stall a fast disk.
//   3. Age-based periodic writeback: dirty inodes older than
//      dirty_expire_centisecs are flushed first (fair round-robin across
//      expired inodes) so a hot inode can never starve a cold inode.
//   4. fsync() priority barrier draining, with concurrent overwrites of pages
//      already in WRITEBACK marked WRITEBACK_REDIRTY and re-issued instead of
//      losing the update.

#ifndef PCACHE_WRITEBACK_HPP
#define PCACHE_WRITEBACK_HPP

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <vector>

namespace pcache {

// Virtual time is expressed in microseconds.  All scheduling, EWMA and expiry
// arithmetic is integer-based against this clock, which makes every simulation
// run bit-for-bit deterministic.
using tick_us_t = std::uint64_t;
using bytes_t = std::uint64_t;

constexpr bytes_t kPageSize = 4096;

// Dirty-page state machine.
//
//   CLEAN  -> DIRTY                first write
//   DIRTY  -> WRITEBACK            page handed to the device
//   WRITEBACK -> CLEAN             I/O completed without overwrite
//   WRITEBACK -> WRITEBACK_REDIRTY concurrent overwrite while under I/O
//   WRITEBACK_REDIRTY -> WRITEBACK re-issued by the scheduler
//   WRITEBACK_REDIRTY -> DIRTY     (retained for explicit transitions)
enum class PageState : std::uint8_t {
    CLEAN = 0,
    DIRTY,
    WRITEBACK,
    WRITEBACK_REDIRTY,
};

const char* to_string(PageState state);

// A fixed-size cache page.  `version` is a monotonic content counter; every
// successful write increments it.  `persisted_version` records the version
// currently durable on the (simulated) disk, which lets fsync and tests prove
// that a redirty during writeback is never lost.
struct Page {
    std::uint64_t id = 0;
    PageState state = PageState::CLEAN;
    std::uint64_t version = 0;
    std::uint64_t persisted_version = 0;
    tick_us_t dirtied_when = 0;
    bool in_flight = false;  // an InFlight descriptor currently exists
};

// A simulated inode: an ordered collection of cache pages plus an activity
// timestamp used by the age-based writeback scheduler.
struct Inode {
    std::uint64_t id = 0;
    std::map<std::uint64_t, Page> pages;
    tick_us_t dirtied_when = 0;  // oldest outstanding dirty timestamp

    Page* find_page(std::uint64_t page_id);
    const Page* find_page(std::uint64_t page_id) const;
    Page& ensure_page(std::uint64_t page_id, tick_us_t now);
    bool has_dirty_work() const;
    bool all_clean() const;
};

// Static description of a backing device (HDD, NVMe, ...).
struct BdiConfig {
    std::string name;
    bytes_t bandwidth_bps;          // sustained write bandwidth, bytes/sec
    bytes_t initial_bw_guess_bps;   // EWMA seed before any completion sample
};

// Why a writer was put to sleep on its most recent balancing pass.
enum class ThrottleReason : std::uint8_t {
    NONE = 0,
    GLOBAL,     // freerun..dirty_thresh setpoint controller
    BDI_LIMIT,  // this device exceeded its own strict bdi_thresh
};

const char* to_string(ThrottleReason reason);

// A single writing process.  The process generates `batch_bytes` of dirty data
// every time it is allowed to run, then asks the engine how long to sleep.
struct Writer {
    std::uint64_t id = 0;
    std::uint64_t bdi_id = 0;
    bytes_t batch_bytes = kPageSize;

    bytes_t ewma_rate_bps = 0;      // observed dirty-generation rate (EWMA)
    tick_us_t last_update_us = 0;
    bytes_t bytes_since_update = 0;

    tick_us_t last_sleep_us = 0;
    ThrottleReason last_reason = ThrottleReason::NONE;
    std::uint64_t global_throttle_count = 0;
    std::uint64_t bdi_throttle_count = 0;
    std::uint64_t total_slept_us = 0;
    bytes_t total_dirtied = 0;
};

struct EngineConfig {
    bytes_t background_thresh = 0;  // background writeback wake threshold
    bytes_t dirty_thresh = 0;       // hard setpoint ceiling
    tick_us_t dirty_expire_us = 0;  // dirty_expire_centisecs equivalent
    tick_us_t scheduler_tick_us = 1000;  // flusher period / issuing budget
    double bw_ewma_alpha = 0.25;    // weight of a fresh bandwidth sample
    double rate_ewma_alpha = 0.25;  // weight of a fresh writer-rate sample
    tick_us_t max_pause_us = 100'000;  // clamp: never hard-lock a writer
    std::uint64_t inode_pages_per_pass = 256;  // fair inode scheduling quota
};

struct EngineStats {
    bytes_t global_dirty_bytes = 0;       // DIRTY + WRITEBACK_REDIRTY
    bytes_t global_writeback_bytes = 0;   // WRITEBACK(+redirty) in flight
    bytes_t global_dirtied_total = 0;
    bytes_t global_written_total = 0;
    std::uint64_t redirty_events = 0;
    std::uint64_t fsync_count = 0;
};

// Deterministic virtual clock.  Time only advances when advance() is called.
class VirtualClock {
public:
    explicit VirtualClock(tick_us_t start_us = 0) : now_us_(start_us) {}
    tick_us_t now() const { return now_us_; }
    void advance(tick_us_t delta_us) { now_us_ += delta_us; }
    void set(tick_us_t t) { now_us_ = t; }

private:
    tick_us_t now_us_;
};

class WritebackEngine {
public:
    WritebackEngine(EngineConfig cfg, VirtualClock& clock);

    std::uint64_t add_bdi(const BdiConfig& cfg);
    std::uint64_t add_inode(std::uint64_t bdi_id, std::uint64_t inode_id);
    std::uint64_t add_writer(std::uint64_t bdi_id, bytes_t batch_bytes);

    // ---- Dirty-page state machine ----------------------------------------
    // Mark a page dirty with `bytes` of new content.  Handles concurrent
    // overwrite of an in-flight page by transitioning
    // WRITEBACK -> WRITEBACK_REDIRTY without dropping the newer version.
    void mark_dirty(std::uint64_t bdi_id, std::uint64_t inode_id,
                    std::uint64_t page_id, bytes_t bytes);

    // Convenience: dirty a page on behalf of a writer, account its generated
    // rate, and return the throttle sleep from balance_dirty_pages().
    tick_us_t dirty_and_balance(std::uint64_t writer_id,
                                std::uint64_t inode_id,
                                std::uint64_t page_id, bytes_t bytes);

    // ---- balance_dirty_pages() -------------------------------------------
    // Returns the number of microseconds the writer must sleep before its
    // next dirty batch, combining the global setpoint controller with the
    // per-BDI strict limit (the stronger of the two applies).
    tick_us_t balance_dirty_pages(std::uint64_t writer_id);

    // ---- Periodic + fsync writeback --------------------------------------
    // One scheduler tick: complete in-flight I/O, then issue expired/fair
    // inode writeback and any priority fsync work within device bandwidth.
    void tick();

    // High-priority barrier: enqueue an inode for draining and force ticks
    // until every page of the inode is clean with its newest version durable.
    void fsync(std::uint64_t bdi_id, std::uint64_t inode_id);

    // ---- Introspection ----------------------------------------------------
    const EngineStats& stats() const { return stats_; }
    bytes_t bdi_dirty_bytes(std::uint64_t bdi_id) const;
    bytes_t bdi_writeback_bytes(std::uint64_t bdi_id) const;
    bytes_t bdi_bandwidth_bps(std::uint64_t bdi_id) const;
    bytes_t bdi_thresh(std::uint64_t bdi_id) const;
    bytes_t bdi_background(std::uint64_t bdi_id) const;
    bytes_t freerun() const;
    const Page* find_page(std::uint64_t bdi_id, std::uint64_t inode_id,
                          std::uint64_t page_id) const;
    const Writer* find_writer(std::uint64_t writer_id) const;
    std::uint64_t fsync_pending() const;
    bytes_t global_unstable_bytes() const;  // dirty + writeback (cache held)

private:
    struct InFlight {
        std::uint64_t bdi_id;
        std::uint64_t inode_id;
        std::uint64_t page_id;
        bytes_t bytes;
        std::uint64_t version;
        tick_us_t ready_us;
    };

    struct Bdi {
        std::uint64_t id = 0;
        BdiConfig config;
        std::map<std::uint64_t, Inode> inodes;
        bytes_t dirty_bytes = 0;
        bytes_t writeback_bytes = 0;
        bytes_t bw_ewma_bps = 0;
        bytes_t thresh = 0;
        bytes_t background = 0;
        tick_us_t last_bw_sample_us = 0;
        bytes_t bytes_completed_window = 0;
    };

    Bdi& get_bdi(std::uint64_t bdi_id);
    const Bdi& get_bdi(std::uint64_t bdi_id) const;
    Inode& get_inode(Bdi& bdi, std::uint64_t inode_id);
    Writer& get_writer(std::uint64_t writer_id);

    void complete_inflight();
    void update_bandwidth(Bdi& bdi);
    void recompute_bdi_shares();
    void run_scheduler();
    void issue_page(Bdi& bdi, Inode& inode, Page& page, bytes_t bytes);
    bool inode_eligible(const Inode& inode) const;

    // Cubic position factor, mirroring the kernel's smooth pos_ratio curve.
    // x in [0,1]: 0 at freerun (no throttle), 1 at the threshold (max pause).
    static double position_factor(double x);
    tick_us_t global_pause(const Writer& writer, bytes_t global_dirty) const;
    tick_us_t bdi_pause(const Writer& writer, const Bdi& bdi) const;

    EngineConfig cfg_;
    VirtualClock& clock_;
    std::map<std::uint64_t, Bdi> bdis_;
    std::map<std::uint64_t, Writer> writers_;
    std::deque<InFlight> inflight_;
    std::deque<std::pair<std::uint64_t, std::uint64_t>> fsync_queue_;
    std::uint64_t next_bdi_id_ = 1;
    std::uint64_t next_writer_id_ = 1;
    EngineStats stats_;
};

}  // namespace pcache

#endif  // PCACHE_WRITEBACK_HPP
