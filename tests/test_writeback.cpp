#include "pcache/writeback.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace pcache;

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool condition, const std::string& message) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("  FAIL: %s\n", message.c_str());
    }
}

void section(const char* name) {
    std::printf("[test] %s\n", name);
}

EngineConfig base_config() {
    EngineConfig cfg;
    cfg.background_thresh = 8 * 1024 * 1024;
    cfg.dirty_thresh = 16 * 1024 * 1024;
    cfg.dirty_expire_us = 10'000;
    cfg.scheduler_tick_us = 1'000;
    cfg.max_pause_us = 100'000;
    cfg.inode_pages_per_pass = 256;
    return cfg;
}

// One writer for one scheduler period, gated on its own throttle deadline.
std::uint64_t write_tick(WritebackEngine& engine, VirtualClock& clock,
                         std::uint64_t writer_id, std::uint64_t inode_id,
                         std::uint64_t& page_seq,
                         tick_us_t& throttle_deadline) {
    std::uint64_t accepted = 0;
    constexpr std::uint64_t kMaxBurst = 8192;
    while (accepted < kMaxBurst) {
        if (clock.now() < throttle_deadline) break;
        const tick_us_t pause = engine.dirty_and_balance(
            writer_id, inode_id, page_seq++, kPageSize);
        ++accepted;
        if (pause != 0) {
            throttle_deadline = clock.now() + pause;
            break;
        }
    }
    return accepted;
}

}  // namespace

// Rule: page state machine and the four legal states/transitions.
void test_state_machine() {
    section("page state machine transitions");
    VirtualClock clock;
    WritebackEngine engine(base_config(), clock);
    const auto bdi =
        engine.add_bdi({"nvme", 100 * 1024 * 1024, 100 * 1024 * 1024});
    const auto inode = engine.add_inode(bdi, 100);

    engine.mark_dirty(bdi, inode, 1, kPageSize);
    const Page* page = engine.find_page(bdi, inode, 1);
    check(page != nullptr && page->state == PageState::DIRTY,
          "CLEAN -> DIRTY on first write");
    check(page != nullptr && page->version == 1, "version increments");

    clock.advance(1'000);
    engine.tick();
    page = engine.find_page(bdi, inode, 1);
    check(page != nullptr && page->state == PageState::WRITEBACK,
          "DIRTY -> WRITEBACK when issued");

    engine.mark_dirty(bdi, inode, 1, kPageSize);
    page = engine.find_page(bdi, inode, 1);
    check(page != nullptr &&
              page->state == PageState::WRITEBACK_REDIRTY,
          "WRITEBACK -> WRITEBACK_REDIRTY on concurrent overwrite");
    check(page != nullptr && page->version == 2,
          "redirty carries the newer version");
    check(engine.stats().redirty_events == 1, "redirty event counted");

    clock.advance(1'000);
    engine.tick();
    page = engine.find_page(bdi, inode, 1);
    check(page != nullptr, "page still tracked after first I/O completes");

    clock.advance(1'000);
    engine.tick();
    page = engine.find_page(bdi, inode, 1);
    check(page != nullptr && page->state == PageState::CLEAN,
          "redirtied page re-issued and eventually CLEAN");
    check(page != nullptr &&
              page->persisted_version == page->version,
          "persisted version equals newest version (no lost update)");
}

// Rule: fsync barrier drains everything, including a mid-flight redirty.
void test_fsync_barrier_with_redirty() {
    section("fsync barrier drains redirty without losing the update");
    VirtualClock clock;
    WritebackEngine engine(base_config(), clock);
    const auto bdi =
        engine.add_bdi({"hdd", 10 * 1024 * 1024, 10 * 1024 * 1024});
    const auto inode = engine.add_inode(bdi, 200);

    for (std::uint64_t p = 1; p <= 16; ++p) {
        engine.mark_dirty(bdi, inode, p, kPageSize);
    }
    engine.fsync(bdi, inode);

    for (std::uint64_t p = 1; p <= 16; ++p) {
        const Page* page = engine.find_page(bdi, inode, p);
        check(page != nullptr && page->state == PageState::CLEAN,
              "fsync leaves every page CLEAN");
        check(page != nullptr &&
                  page->persisted_version == page->version,
              "fsync persists every page's newest version");
    }
    check(engine.fsync_pending() == 0, "fsync entry removed on completion");

    engine.mark_dirty(bdi, inode, 7, kPageSize);
    const Page* mid = engine.find_page(bdi, inode, 7);
    check(mid != nullptr && mid->version == 2, "second dirty version=2");
    engine.fsync(bdi, inode);
    mid = engine.find_page(bdi, inode, 7);
    check(mid != nullptr && mid->state == PageState::CLEAN &&
              mid->persisted_version == 2,
          "fsync after redirty persists version 2");
}

// Rule: EWMA bandwidth converges to the configured sustained device speed.
void test_ewma_bandwidth() {
    section("EWMA write bandwidth tracks completed throughput");
    VirtualClock clock;
    WritebackEngine engine(base_config(), clock);
    const bytes_t hdd_bw = 10 * 1024 * 1024;
    const auto bdi = engine.add_bdi({"hdd", hdd_bw, hdd_bw / 4});
    const auto inode = engine.add_inode(bdi, 1);

    for (std::uint64_t p = 1; p <= 1024; ++p) {
        engine.mark_dirty(bdi, inode, p, kPageSize);
    }
    for (int i = 0; i < 200; ++i) {
        clock.advance(1'000);
        engine.tick();
    }

    const double ratio =
        static_cast<double>(engine.bdi_bandwidth_bps(bdi)) /
        static_cast<double>(hdd_bw);
    check(ratio > 0.75 && ratio < 1.25,
          "EWMA bandwidth within +/-25% of sustained device bandwidth");
    check(engine.bdi_thresh(bdi) > 0,
          "bdi received a proportional dirty-page share");
}

// Rule: a saturated slow HDD must not throttle the fast NVMe.
void test_strict_bdi_isolation() {
    section("strict BDI limit: saturated HDD does not block NVMe");

    const bytes_t hdd_bw = 10 * 1024 * 1024;
    const bytes_t nvme_bw = 400 * 1024 * 1024;

    auto make_config = [&]() {
        EngineConfig cfg = base_config();
        // Generous global ceiling so the global controller never engages;
        // observed HDD throttling is therefore provably the per-BDI limit.
        cfg.background_thresh = 1024ULL * 1024ULL * 1024ULL;
        cfg.dirty_thresh = 2048ULL * 1024ULL * 1024ULL;
        return cfg;
    };

    // Baseline: a well-behaved rate-limited NVMe writer is never throttled.
    {
        VirtualClock clock;
        WritebackEngine engine(make_config(), clock);
        const auto nvme = engine.add_bdi({"nvme", nvme_bw, nvme_bw});
        const auto inode = engine.add_inode(nvme, 1);
        const auto writer = engine.add_writer(nvme, kPageSize);
        std::uint64_t seq = 1;
        std::uint64_t accepted = 0;
        tick_us_t next_write = 0;
        for (int i = 0; i < 300; ++i) {
            if (clock.now() >= next_write) {
                const tick_us_t pause = engine.dirty_and_balance(
                    writer, inode, seq++, kPageSize);
                check(pause == 0, "well-behaved NVMe write is not paused");
                ++accepted;
                next_write = clock.now() + 5'000;
            }
            clock.advance(1'000);
            engine.tick();
        }
        const Writer* w = engine.find_writer(writer);
        check(w != nullptr && w->global_throttle_count == 0 &&
                  w->bdi_throttle_count == 0,
              "NVMe alone is never throttled below the global setpoint");
        check(accepted > 0, "NVMe writes accepted continuously");
    }

    // Contended: four over-subscribing HDD writers plus one NVMe writer.
    {
        VirtualClock clock;
        WritebackEngine engine(make_config(), clock);
        const auto hdd = engine.add_bdi({"hdd", hdd_bw, hdd_bw});
        const auto nvme = engine.add_bdi({"nvme", nvme_bw, nvme_bw});
        const auto hdd_inode = engine.add_inode(hdd, 1);
        const auto nvme_inode = engine.add_inode(nvme, 2);
        const auto nvme_writer = engine.add_writer(nvme, kPageSize);

        std::vector<std::uint64_t> hdd_writers;
        std::vector<std::uint64_t> hdd_seqs;
        std::vector<tick_us_t> hdd_deadlines;
        for (int k = 0; k < 4; ++k) {
            hdd_writers.push_back(engine.add_writer(hdd, kPageSize));
            hdd_seqs.push_back(10'000 + static_cast<std::uint64_t>(k) *
                                            1'000'000);
            hdd_deadlines.push_back(0);
        }

        std::uint64_t nvme_seq = 1;
        std::uint64_t nvme_accepted = 0;
        tick_us_t nvme_next_write = 0;

        for (int i = 0; i < 500; ++i) {
            for (std::size_t k = 0; k < hdd_writers.size(); ++k) {
                write_tick(engine, clock, hdd_writers[k], hdd_inode,
                           hdd_seqs[k], hdd_deadlines[k]);
            }
            if (clock.now() >= nvme_next_write) {
                const tick_us_t pause = engine.dirty_and_balance(
                    nvme_writer, nvme_inode, nvme_seq++, kPageSize);
                check(pause == 0,
                      "NVMe writer never paused while HDD is saturated");
                ++nvme_accepted;
                nvme_next_write = clock.now() + 5'000;
            }
            clock.advance(1'000);
            engine.tick();
        }

        const Writer* nw = engine.find_writer(nvme_writer);
        check(nw != nullptr && nw->bdi_throttle_count == 0 &&
                  nw->global_throttle_count == 0,
              "NVMe writer stays unthrottled while HDD is saturated");
        check(nvme_accepted >= 95,
              "NVMe keeps accepting its rate-limited writes (~100)");

        std::uint64_t hdd_bdi_throttles = 0;
        for (std::uint64_t id : hdd_writers) {
            const Writer* hw = engine.find_writer(id);
            if (hw != nullptr) hdd_bdi_throttles += hw->bdi_throttle_count;
        }
        check(hdd_bdi_throttles > 0,
              "HDD writers hit their per-BDI strict limit");
        check(engine.bdi_dirty_bytes(nvme) <=
                  engine.bdi_thresh(nvme) + 16 * kPageSize,
              "NVMe stays within its own proportional bdi_thresh");
        check(engine.bdi_dirty_bytes(hdd) <=
                  engine.bdi_thresh(hdd) + 16 * kPageSize,
              "HDD is capped at its own bdi_thresh, not the global budget");
    }
}

// Rule: global dirty count converges inside the freerun..dirty_thresh band.
void test_global_setpoint_convergence() {
    section("global dirty pages converge to the setpoint band");
    VirtualClock clock;
    WritebackEngine engine(base_config(), clock);
    const bytes_t bw = 20 * 1024 * 1024;
    const auto bdi = engine.add_bdi({"ssd", bw, bw});
    const auto inode = engine.add_inode(bdi, 1);

    const auto w1 = engine.add_writer(bdi, kPageSize);
    const auto w2 = engine.add_writer(bdi, kPageSize);
    std::uint64_t seq1 = 1;
    std::uint64_t seq2 = 5'000'000;
    tick_us_t deadline1 = 0;
    tick_us_t deadline2 = 0;

    std::vector<bytes_t> steady_unstable;
    std::uint64_t total_accepted = 0;
    const bytes_t free_run = engine.freerun();

    for (int i = 0; i < 800; ++i) {
        total_accepted +=
            write_tick(engine, clock, w1, inode, seq1, deadline1);
        total_accepted +=
            write_tick(engine, clock, w2, inode, seq2, deadline2);
        clock.advance(1'000);
        engine.tick();
        if (i >= 300) {
            steady_unstable.push_back(engine.stats().global_dirty_bytes +
                                      engine.stats().global_writeback_bytes);
        }
    }

    bytes_t max_unstable = 0;
    bytes_t sum_unstable = 0;
    for (bytes_t value : steady_unstable) {
        if (value > max_unstable) max_unstable = value;
        sum_unstable += value;
    }
    const bytes_t mean_unstable =
        sum_unstable / static_cast<bytes_t>(steady_unstable.size());

    check(max_unstable <=
              base_config().dirty_thresh + 32 * kPageSize,
          "unstable pages never run away past dirty_thresh (no OOM)");
    check(mean_unstable + 4 * kPageSize >= free_run,
          "steady-state mean is pinned at the freerun setpoint");
    check(mean_unstable <=
              base_config().dirty_thresh + 32 * kPageSize,
          "steady-state mean converges inside the setpoint band");
    check(total_accepted > 400,
          "writers keep making progress: no hard lock-up at the ceiling");
    check(engine.stats().global_written_total > 0,
          "background writeback continuously drains dirty pages");
}

// Rule: a cold inode is flushed on time despite a continuously flooded hot one.
void test_expiry_anti_starvation() {
    section("expired cold inode is flushed on time despite a hot inode");
    VirtualClock clock;
    EngineConfig cfg = base_config();
    cfg.dirty_expire_us = 10'000;
    WritebackEngine engine(cfg, clock);
    const bytes_t hdd_bw = 8 * 1024 * 1024;
    const auto bdi = engine.add_bdi({"hdd", hdd_bw, hdd_bw});
    const auto hot_inode = engine.add_inode(bdi, 1);
    const auto cold_inode = engine.add_inode(bdi, 2);
    const auto hot_writer = engine.add_writer(bdi, kPageSize);

    std::uint64_t hot_seq = 1;
    tick_us_t hot_deadline = 0;
    const tick_us_t cold_dirtied = clock.now();
    engine.mark_dirty(bdi, cold_inode, 9000, kPageSize);

    bool cold_flushed = false;
    tick_us_t cold_flush_time = 0;

    for (int i = 0; i < 40; ++i) {
        for (int b = 0; b < 32; ++b) {
            write_tick(engine, clock, hot_writer, hot_inode, hot_seq,
                       hot_deadline);
        }
        clock.advance(1'000);
        engine.tick();

        const Page* cold_page = engine.find_page(bdi, cold_inode, 9000);
        if (cold_page != nullptr &&
            cold_page->state == PageState::CLEAN && !cold_flushed) {
            cold_flushed = true;
            cold_flush_time = clock.now();
        }
    }

    check(cold_flushed, "cold inode is eventually flushed and not starved");
    check(cold_flushed &&
              (cold_flush_time - cold_dirtied) <=
                  cfg.dirty_expire_us + 3 * cfg.scheduler_tick_us,
          "cold inode flush is punctual (expiry + small scheduler slack)");
    check(engine.stats().global_written_total > 16 * kPageSize,
          "hot inode writeback continues alongside the cold inode");
}

// Rule: repeated in-flight overwrites never lose an update.
void test_concurrent_redirty_no_lost_update() {
    section("concurrent redirty during writeback never loses updates");
    VirtualClock clock;
    WritebackEngine engine(base_config(), clock);
    const auto bdi = engine.add_bdi(
        {"hdd", 5 * 1024 * 1024, 5 * 1024 * 1024});
    const auto inode = engine.add_inode(bdi, 7);

    std::uint64_t writes = 0;
    for (int round = 0; round < 24; ++round) {
        engine.mark_dirty(bdi, inode, 1, kPageSize);
        ++writes;
        clock.advance(500);
        engine.tick();
        engine.mark_dirty(bdi, inode, 1, kPageSize);
        ++writes;
        clock.advance(500);
        engine.tick();
    }

    check(engine.stats().redirty_events >= 1,
          "at least one in-flight overwrite was captured as redirty");

    engine.fsync(bdi, inode);
    const Page* page = engine.find_page(bdi, inode, 1);
    check(page != nullptr && page->state == PageState::CLEAN,
          "page is CLEAN after the fsync barrier");
    check(page != nullptr && page->version == writes,
          "final in-memory version matches total write count");
    check(page != nullptr &&
              page->persisted_version == page->version,
          "durable version equals final version: no update was lost");
}

struct RunSnapshot {
    bytes_t dirty = 0;
    bytes_t writeback = 0;
    bytes_t written = 0;
    bytes_t dirtied = 0;
    std::uint64_t redirty = 0;
    std::uint64_t fsyncs = 0;
};

RunSnapshot run_once() {
    VirtualClock clock;
    WritebackEngine engine(base_config(), clock);
    const auto hdd =
        engine.add_bdi({"hdd", 10 * 1024 * 1024, 10 * 1024 * 1024});
    const auto nvme =
        engine.add_bdi({"nvme", 200 * 1024 * 1024, 200 * 1024 * 1024});
    const auto ino1 = engine.add_inode(hdd, 1);
    const auto ino2 = engine.add_inode(nvme, 2);
    const auto w1 = engine.add_writer(hdd, kPageSize);
    const auto w2 = engine.add_writer(nvme, kPageSize);
    std::uint64_t s1 = 1;
    std::uint64_t s2 = 7'000'000;
    tick_us_t d1 = 0;
    tick_us_t d2 = 0;

    for (int i = 0; i < 250; ++i) {
        write_tick(engine, clock, w1, ino1, s1, d1);
        write_tick(engine, clock, w2, ino2, s2, d2);
        if (i == 120) engine.fsync(nvme, ino2);
        clock.advance(1'000);
        engine.tick();
    }
    const EngineStats& s = engine.stats();
    return RunSnapshot{s.global_dirty_bytes, s.global_writeback_bytes,
                       s.global_written_total, s.global_dirtied_total,
                       s.redirty_events, s.fsync_count};
}

void test_determinism() {
    section("virtual clock simulation is deterministic across runs");
    const RunSnapshot a = run_once();
    const RunSnapshot b = run_once();
    check(a.dirty == b.dirty && a.writeback == b.writeback &&
              a.written == b.written && a.dirtied == b.dirtied &&
              a.redirty == b.redirty && a.fsyncs == b.fsyncs,
          "identical inputs yield identical engine state");
}

int main() {
    test_state_machine();
    test_fsync_barrier_with_redirty();
    test_ewma_bandwidth();
    test_strict_bdi_isolation();
    test_global_setpoint_convergence();
    test_expiry_anti_starvation();
    test_concurrent_redirty_no_lost_update();
    test_determinism();

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
