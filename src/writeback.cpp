#include "pcache/writeback.hpp"

#include <algorithm>
#include <cmath>
#include <set>
#include <stdexcept>
#include <utility>

namespace pcache {

namespace {

constexpr double kEps = 1e-12;

double clamp01(double v) {
    if (v < 0.0) return 0.0;
    if (v > 1.0) return 1.0;
    return v;
}

// Explicit, saturating double -> uint64 conversions keep -Wconversion happy.
bytes_t to_bytes(double v) {
    if (!(v > 0.0)) return 0;
    const double capped = std::min(v, static_cast<double>(UINT64_MAX));
    return static_cast<bytes_t>(capped);
}

tick_us_t to_tick(double v) {
    if (!(v > 0.0)) return 0;
    const double capped = std::min(v, static_cast<double>(UINT64_MAX));
    return static_cast<tick_us_t>(capped);
}

double bps(bytes_t amount, tick_us_t us) {
    if (us == 0) return 0.0;
    return (static_cast<double>(amount) * 1'000'000.0) /
           static_cast<double>(us);
}

tick_us_t service_time(bytes_t amount, bytes_t bandwidth_bps) {
    const double us = (static_cast<double>(amount) * 1'000'000.0) /
                      static_cast<double>(bandwidth_bps);
    return std::max<tick_us_t>(1, to_tick(us));
}

}  // namespace

const char* to_string(PageState state) {
    switch (state) {
        case PageState::CLEAN:
            return "CLEAN";
        case PageState::DIRTY:
            return "DIRTY";
        case PageState::WRITEBACK:
            return "WRITEBACK";
        case PageState::WRITEBACK_REDIRTY:
            return "WRITEBACK_REDIRTY";
    }
    return "UNKNOWN";
}

const char* to_string(ThrottleReason reason) {
    switch (reason) {
        case ThrottleReason::NONE:
            return "NONE";
        case ThrottleReason::GLOBAL:
            return "GLOBAL";
        case ThrottleReason::BDI_LIMIT:
            return "BDI_LIMIT";
    }
    return "UNKNOWN";
}

Page* Inode::find_page(std::uint64_t page_id) {
    auto it = pages.find(page_id);
    return it == pages.end() ? nullptr : &it->second;
}

const Page* Inode::find_page(std::uint64_t page_id) const {
    auto it = pages.find(page_id);
    return it == pages.end() ? nullptr : &it->second;
}

Page& Inode::ensure_page(std::uint64_t page_id, tick_us_t now) {
    auto it = pages.find(page_id);
    if (it == pages.end()) {
        Page page;
        page.id = page_id;
        page.dirtied_when = now;
        it = pages.emplace(page_id, page).first;
    }
    return it->second;
}

bool Inode::has_dirty_work() const {
    for (const auto& kv : pages) {
        const Page& page = kv.second;
        if (page.state == PageState::DIRTY ||
            (page.state == PageState::WRITEBACK_REDIRTY && !page.in_flight)) {
            return true;
        }
    }
    return false;
}

bool Inode::all_clean() const {
    for (const auto& kv : pages) {
        if (kv.second.state != PageState::CLEAN) return false;
    }
    return true;
}

WritebackEngine::WritebackEngine(EngineConfig cfg, VirtualClock& clock)
    : cfg_(cfg), clock_(clock) {
    if (cfg_.dirty_thresh == 0 ||
        cfg_.background_thresh >= cfg_.dirty_thresh) {
        throw std::invalid_argument(
            "require 0 < background_thresh < dirty_thresh");
    }
    if (cfg_.dirty_expire_us == 0) {
        throw std::invalid_argument("dirty_expire_us must be non-zero");
    }
}

std::uint64_t WritebackEngine::add_bdi(const BdiConfig& cfg) {
    if (cfg.bandwidth_bps == 0 || cfg.initial_bw_guess_bps == 0) {
        throw std::invalid_argument("bdi bandwidth must be non-zero");
    }
    Bdi bdi;
    bdi.id = next_bdi_id_++;
    bdi.config = cfg;
    bdi.bw_ewma_bps = cfg.initial_bw_guess_bps;
    bdi.last_bw_sample_us = clock_.now();
    bdis_.emplace(bdi.id, std::move(bdi));
    recompute_bdi_shares();
    return bdi.id;
}

std::uint64_t WritebackEngine::add_inode(std::uint64_t bdi_id,
                                         std::uint64_t inode_id) {
    Bdi& bdi = get_bdi(bdi_id);
    if (bdi.inodes.count(inode_id) != 0) {
        throw std::invalid_argument("inode id already exists on bdi");
    }
    Inode inode;
    inode.id = inode_id;
    inode.dirtied_when = clock_.now();
    bdi.inodes.emplace(inode_id, inode);
    return inode_id;
}

std::uint64_t WritebackEngine::add_writer(std::uint64_t bdi_id,
                                          bytes_t batch_bytes) {
    get_bdi(bdi_id);
    Writer writer;
    writer.id = next_writer_id_++;
    writer.bdi_id = bdi_id;
    writer.batch_bytes = batch_bytes;
    writer.last_update_us = clock_.now();
    writers_.emplace(writer.id, writer);
    return writer.id;
}

WritebackEngine::Bdi& WritebackEngine::get_bdi(std::uint64_t bdi_id) {
    auto it = bdis_.find(bdi_id);
    if (it == bdis_.end()) throw std::invalid_argument("unknown bdi id");
    return it->second;
}

const WritebackEngine::Bdi& WritebackEngine::get_bdi(
    std::uint64_t bdi_id) const {
    auto it = bdis_.find(bdi_id);
    if (it == bdis_.end()) throw std::invalid_argument("unknown bdi id");
    return it->second;
}

Inode& WritebackEngine::get_inode(Bdi& bdi, std::uint64_t inode_id) {
    auto it = bdi.inodes.find(inode_id);
    if (it == bdi.inodes.end())
        throw std::invalid_argument("unknown inode id on bdi");
    return it->second;
}

Writer& WritebackEngine::get_writer(std::uint64_t writer_id) {
    auto it = writers_.find(writer_id);
    if (it == writers_.end())
        throw std::invalid_argument("unknown writer id");
    return it->second;
}

bytes_t WritebackEngine::freerun() const {
    return (cfg_.background_thresh + cfg_.dirty_thresh) / 2;
}

bytes_t WritebackEngine::global_unstable_bytes() const {
    return stats_.global_dirty_bytes + stats_.global_writeback_bytes;
}

void WritebackEngine::mark_dirty(std::uint64_t bdi_id,
                                 std::uint64_t inode_id,
                                 std::uint64_t page_id, bytes_t bytes) {
    Bdi& bdi = get_bdi(bdi_id);
    Inode& inode = get_inode(bdi, inode_id);
    const tick_us_t now = clock_.now();
    Page& page = inode.ensure_page(page_id, now);

    switch (page.state) {
        case PageState::CLEAN:
            page.state = PageState::DIRTY;
            page.dirtied_when = now;
            bdi.dirty_bytes += bytes;
            stats_.global_dirty_bytes += bytes;
            break;
        case PageState::DIRTY:
            // Overwrite of an already-dirty page: byte counters unchanged.
            break;
        case PageState::WRITEBACK:
            // Concurrent overwrite while the device owns the page: keep the
            // newer content and force a re-write once this I/O completes.
            page.state = PageState::WRITEBACK_REDIRTY;
            stats_.redirty_events++;
            bdi.dirty_bytes += bytes;
            stats_.global_dirty_bytes += bytes;
            break;
        case PageState::WRITEBACK_REDIRTY:
            // Repeated overwrite while in flight; the pending re-issue
            // already covers the newest version.
            break;
    }

    page.version++;
    if (page.state == PageState::DIRTY ||
        page.state == PageState::WRITEBACK_REDIRTY) {
        if (inode.dirtied_when == 0 ||
            page.dirtied_when < inode.dirtied_when) {
            inode.dirtied_when = page.dirtied_when;
        }
    }

    stats_.global_dirtied_total += bytes;
}

tick_us_t WritebackEngine::dirty_and_balance(std::uint64_t writer_id,
                                             std::uint64_t inode_id,
                                             std::uint64_t page_id,
                                             bytes_t bytes) {
    Writer& writer = get_writer(writer_id);
    mark_dirty(writer.bdi_id, inode_id, page_id, bytes);
    writer.bytes_since_update += bytes;
    writer.total_dirtied += bytes;
    return balance_dirty_pages(writer_id);
}

double WritebackEngine::position_factor(double x) {
    const double c = clamp01(x);
    // Smoothstep Hermite cubic: zero slope at both endpoints, the same S-curve
    // shape the kernel approximates with its cubic pos_ratio interpolation.
    return c * c * (3.0 - 2.0 * c);
}

tick_us_t WritebackEngine::global_pause(const Writer& writer,
                                        bytes_t global_dirty) const {
    const bytes_t free_run = freerun();
    if (global_dirty <= free_run) return 0;

    const double span = static_cast<double>(cfg_.dirty_thresh) -
                        static_cast<double>(free_run);
    const double x =
        (static_cast<double>(global_dirty) -
         static_cast<double>(free_run)) /
        (span + kEps);
    const double pos = position_factor(x);

    bytes_t aggregate_bw = 0;
    for (const auto& kv : bdis_) aggregate_bw += kv.second.bw_ewma_bps;
    // Linear scaling of the allowable dirty rate by the position factor, the
    // same feedback structure as the kernel: at pos=1 the allowable rate
    // collapses toward zero, while at freerun (pos=0) full bandwidth is
    // permitted.  Equilibrium therefore settles at an interior pos < 1.
    const double target_rate =
        std::max(1.0, static_cast<double>(aggregate_bw) * (1.0 - pos));
    // pause = batch / target_rate, scaled by how far past freerun we are.
    // At pos=0 this returns zero (handled by the freerun check above); near
    // dirty_thresh the sleep grows sharply but is capped, never hard-locking.
    const double base_pause =
        (static_cast<double>(writer.batch_bytes) * 1'000'000.0) /
        target_rate;
    return std::min(cfg_.max_pause_us,
                    to_tick(base_pause * (0.25 + pos)));
}

tick_us_t WritebackEngine::bdi_pause(const Writer& writer,
                                     const Bdi& bdi) const {
    if (bdi.thresh == 0) return 0;
    const bytes_t bdi_freerun = (bdi.background + bdi.thresh) / 2;
    if (bdi.dirty_bytes <= bdi_freerun) return 0;

    const double span = static_cast<double>(bdi.thresh) -
                        static_cast<double>(bdi_freerun);
    const double x =
        (static_cast<double>(bdi.dirty_bytes) -
         static_cast<double>(bdi_freerun)) /
        (span + kEps);
    const double pos = position_factor(x);

    const double target_rate =
        std::max(1.0, static_cast<double>(bdi.bw_ewma_bps) * (1.0 - pos));
    const double base_pause =
        (static_cast<double>(writer.batch_bytes) * 1'000'000.0) /
        target_rate;
    return std::min(cfg_.max_pause_us,
                    to_tick(base_pause * (0.25 + pos)));
}

tick_us_t WritebackEngine::balance_dirty_pages(std::uint64_t writer_id) {
    Writer& writer = get_writer(writer_id);
    const tick_us_t now = clock_.now();
    // Rate is measured over the flusher period: a writer's accepted bytes in
    // one scheduler window divided by that window.  Using a fixed non-zero
    // window keeps repeated same-instant dirty calls (a bursting process)
    // physically meaningful under the virtual clock.
    const tick_us_t elapsed =
        std::max<tick_us_t>(1, now - writer.last_update_us);
    const tick_us_t window =
        std::max(cfg_.scheduler_tick_us, elapsed);

    if (writer.bytes_since_update > 0) {
        const double sample = bps(writer.bytes_since_update, window);
        const double alpha = cfg_.rate_ewma_alpha;
        if (writer.ewma_rate_bps == 0) {
            writer.ewma_rate_bps = to_bytes(sample);
        } else {
            writer.ewma_rate_bps = to_bytes(
                alpha * sample +
                (1.0 - alpha) *
                    static_cast<double>(writer.ewma_rate_bps));
        }
        writer.bytes_since_update = 0;
    }

    const Bdi& bdi = get_bdi(writer.bdi_id);
    const tick_us_t g_pause =
        global_pause(writer, global_unstable_bytes());
    const tick_us_t b_pause = bdi_pause(writer, bdi);

    tick_us_t pause;
    if (g_pause >= b_pause) {
        pause = g_pause;
        writer.last_reason =
            g_pause == 0 ? ThrottleReason::NONE : ThrottleReason::GLOBAL;
    } else {
        pause = b_pause;
        writer.last_reason = ThrottleReason::BDI_LIMIT;
    }

    writer.last_sleep_us = pause;
    writer.total_slept_us += pause;
    if (writer.last_reason == ThrottleReason::GLOBAL) {
        writer.global_throttle_count++;
    } else if (writer.last_reason == ThrottleReason::BDI_LIMIT) {
        writer.bdi_throttle_count++;
    }
    return pause;
}

void WritebackEngine::issue_page(Bdi& bdi, Inode& inode, Page& page,
                                 bytes_t bytes) {
    const tick_us_t now = clock_.now();
    InFlight flight;
    flight.bdi_id = bdi.id;
    flight.inode_id = inode.id;
    flight.page_id = page.id;
    flight.bytes = bytes;
    flight.version = page.version;
    flight.ready_us =
        now + service_time(bytes, bdi.config.bandwidth_bps);
    inflight_.push_back(flight);

    if (page.state == PageState::DIRTY) {
        page.state = PageState::WRITEBACK;
        bdi.dirty_bytes -= bytes;
        stats_.global_dirty_bytes -= bytes;
        bdi.writeback_bytes += bytes;
        stats_.global_writeback_bytes += bytes;
    } else {
        // WRITEBACK_REDIRTY whose original I/O already completed: re-issue the
        // newest version, moving it back from dirty to in-flight accounting.
        page.state = PageState::WRITEBACK;
        bdi.dirty_bytes -= bytes;
        stats_.global_dirty_bytes -= bytes;
        bdi.writeback_bytes += bytes;
        stats_.global_writeback_bytes += bytes;
    }
    page.in_flight = true;
}

void WritebackEngine::complete_inflight() {
    const tick_us_t now = clock_.now();
    while (!inflight_.empty() && inflight_.front().ready_us <= now) {
        const InFlight flight = inflight_.front();
        inflight_.pop_front();

        Bdi& bdi = get_bdi(flight.bdi_id);
        Inode& inode = get_inode(bdi, flight.inode_id);
        Page* page = inode.find_page(flight.page_id);
        if (page == nullptr) continue;

        bdi.writeback_bytes -= flight.bytes;
        stats_.global_writeback_bytes -= flight.bytes;
        bdi.bytes_completed_window += flight.bytes;
        page->in_flight = false;

        if (page->version == flight.version) {
            // The on-disk content now matches the newest in-memory version.
            page->persisted_version = page->version;
            if (page->state == PageState::WRITEBACK) {
                page->state = PageState::CLEAN;
                stats_.global_written_total += flight.bytes;
            }
            // If the page was redirtied during flight, its state is
            // WRITEBACK_REDIRTY: leave it dirty so the scheduler re-issues it.
        } else {
            // A newer overwrite happened during flight: never mark clean, the
            // redirty path keeps the update and a re-issue is pending.
            stats_.global_written_total += flight.bytes;
        }
    }

    for (auto& kv : bdis_) update_bandwidth(kv.second);
}

void WritebackEngine::update_bandwidth(Bdi& bdi) {
    const tick_us_t now = clock_.now();
    const tick_us_t window = now - bdi.last_bw_sample_us;
    if (window == 0 || bdi.bytes_completed_window == 0) return;

    const double sample = bps(bdi.bytes_completed_window, window);
    const double alpha = cfg_.bw_ewma_alpha;
    bdi.bw_ewma_bps =
        to_bytes(alpha * sample +
                 (1.0 - alpha) * static_cast<double>(bdi.bw_ewma_bps));
    bdi.bytes_completed_window = 0;
    bdi.last_bw_sample_us = now;
}

void WritebackEngine::recompute_bdi_shares() {
    bytes_t total_bw = 0;
    for (const auto& kv : bdis_) total_bw += kv.second.bw_ewma_bps;
    if (total_bw == 0) return;

    for (auto& kv : bdis_) {
        Bdi& bdi = kv.second;
        const double share =
            static_cast<double>(bdi.bw_ewma_bps) /
            static_cast<double>(total_bw);
        bdi.thresh =
            to_bytes(share * static_cast<double>(cfg_.dirty_thresh));
        bdi.background =
            to_bytes(share *
                     static_cast<double>(cfg_.background_thresh));
        if (bdi.thresh == 0) bdi.thresh = kPageSize;
    }
}

bool WritebackEngine::inode_eligible(const Inode& inode) const {
    return inode.has_dirty_work();
}

void WritebackEngine::run_scheduler() {
    const tick_us_t now = clock_.now();

    // A BDI may issue at most one scheduler-tick worth of bandwidth worth of
    // pages, modelling the flusher's per-period work budget.
    for (auto& bdi_kv : bdis_) {
        Bdi& bdi = bdi_kv.second;
        bytes_t budget = to_bytes(
            static_cast<double>(bdi.config.bandwidth_bps) *
            (static_cast<double>(cfg_.scheduler_tick_us) / 1'000'000.0));
        budget = std::max(budget, kPageSize);

        const auto issue_from_inode =
            [&](Inode& inode, std::uint64_t page_quota) -> std::uint64_t {
            std::uint64_t issued = 0;
            for (auto& page_kv : inode.pages) {
                if (issued >= page_quota || budget < kPageSize) break;
                Page& page = page_kv.second;
                const bool work =
                    page.state == PageState::DIRTY ||
                    (page.state == PageState::WRITEBACK_REDIRTY &&
                     !page.in_flight);
                if (!work) continue;
                const bytes_t amount = kPageSize;
                if (amount > budget) break;
                issue_page(bdi, inode, page, amount);
                budget -= amount;
                ++issued;
            }
            return issued;
        };

        // (1) High-priority fsync barrier work, FIFO across fsync callers.
        for (auto it = fsync_queue_.begin(); it != fsync_queue_.end();) {
            if (it->first != bdi.id || budget < kPageSize) {
                ++it;
                continue;
            }
            Inode* inode = nullptr;
            auto inode_it = bdi.inodes.find(it->second);
            if (inode_it != bdi.inodes.end()) inode = &inode_it->second;
            if (inode == nullptr || inode->all_clean()) {
                it = fsync_queue_.erase(it);
                continue;
            }
            issue_from_inode(*inode, cfg_.inode_pages_per_pass);
            if (inode->all_clean()) {
                it = fsync_queue_.erase(it);
            } else {
                ++it;
            }
        }

        // (2) Expired inodes first, fair round-robin so a hot inode cannot
        // starve a cold inode past dirty_expire_centisecs.  std::set orders
        // candidates by oldest dirtied_when (dirtied_when ties broken by id).
        std::set<std::pair<tick_us_t, std::uint64_t>> expired;
        std::set<std::pair<tick_us_t, std::uint64_t>> fresh;
        for (auto& inode_kv : bdi.inodes) {
            Inode& inode = inode_kv.second;
            if (!inode_eligible(inode)) continue;
            const bool is_expired =
                (now - inode.dirtied_when) >= cfg_.dirty_expire_us;
            if (is_expired) {
                expired.emplace(inode.dirtied_when, inode.id);
            } else {
                fresh.emplace(inode.dirtied_when, inode.id);
            }
        }

        const auto drain_set = [&](const std::set<
                                   std::pair<tick_us_t, std::uint64_t>>&
                                       candidates) {
            for (const auto& key : candidates) {
                if (budget < kPageSize) break;
                auto inode_it = bdi.inodes.find(key.second);
                if (inode_it == bdi.inodes.end()) continue;
                issue_from_inode(inode_it->second,
                                 cfg_.inode_pages_per_pass);
            }
        };

        drain_set(expired);
        // (3) Any remaining budget drains fresh inodes (periodic writeback).
        drain_set(fresh);
    }

    recompute_bdi_shares();
}

void WritebackEngine::tick() {
    complete_inflight();
    run_scheduler();
}

void WritebackEngine::fsync(std::uint64_t bdi_id, std::uint64_t inode_id) {
    Bdi& bdi = get_bdi(bdi_id);
    Inode& inode = get_inode(bdi, inode_id);
    stats_.fsync_count++;

    if (inode.all_clean()) return;

    const auto key = std::make_pair(bdi_id, inode_id);
    bool queued = false;
    for (const auto& entry : fsync_queue_) {
        if (entry == key) {
            queued = true;
            break;
        }
    }
    if (!queued) fsync_queue_.push_back(key);

    // Drive the deterministic clock until every page is clean and durable.
    // Bounded by the amount of dirty work plus in-flight service time.
    std::uint64_t guard = 0;
    const std::uint64_t max_iterations = 1'000'000;
    while (!inode.all_clean() && guard < max_iterations) {
        clock_.advance(cfg_.scheduler_tick_us);
        tick();
        ++guard;
    }

    for (auto it = fsync_queue_.begin(); it != fsync_queue_.end(); ++it) {
        if (*it == key) {
            fsync_queue_.erase(it);
            break;
        }
    }
}

bytes_t WritebackEngine::bdi_dirty_bytes(std::uint64_t bdi_id) const {
    return get_bdi(bdi_id).dirty_bytes;
}

bytes_t WritebackEngine::bdi_writeback_bytes(
    std::uint64_t bdi_id) const {
    return get_bdi(bdi_id).writeback_bytes;
}

bytes_t WritebackEngine::bdi_bandwidth_bps(std::uint64_t bdi_id) const {
    return get_bdi(bdi_id).bw_ewma_bps;
}

bytes_t WritebackEngine::bdi_thresh(std::uint64_t bdi_id) const {
    return get_bdi(bdi_id).thresh;
}

bytes_t WritebackEngine::bdi_background(std::uint64_t bdi_id) const {
    return get_bdi(bdi_id).background;
}

const Page* WritebackEngine::find_page(std::uint64_t bdi_id,
                                       std::uint64_t inode_id,
                                       std::uint64_t page_id) const {
    const Bdi& bdi = get_bdi(bdi_id);
    auto inode_it = bdi.inodes.find(inode_id);
    if (inode_it == bdi.inodes.end()) return nullptr;
    return inode_it->second.find_page(page_id);
}

const Writer* WritebackEngine::find_writer(
    std::uint64_t writer_id) const {
    auto it = writers_.find(writer_id);
    return it == writers_.end() ? nullptr : &it->second;
}

std::uint64_t WritebackEngine::fsync_pending() const {
    return static_cast<std::uint64_t>(fsync_queue_.size());
}

}  // namespace pcache
