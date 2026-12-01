#include "extsort/sorter.hpp"

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <vector>

#include "memory_tracker.hpp"
#include "merger.hpp"
#include "run_generator.hpp"

namespace extsort {

namespace {

constexpr std::size_t kMinBudget = 256;
constexpr std::size_t kMinPage = 64;

// Removes its block on destruction unless explicitly retained; guarantees
// that intermediate blocks never survive an exception or early abort.
struct BlockGuard {
    IBlockStore& store;
    BlockId id;
    bool keep = false;
    BlockGuard(IBlockStore& s, BlockId i) : store(s), id(i) {}
    BlockGuard(const BlockGuard&) = delete;
    BlockGuard& operator=(const BlockGuard&) = delete;
    BlockGuard(BlockGuard&& other) noexcept
        : store(other.store), id(other.id), keep(other.keep) {
        other.keep = true;
    }
    ~BlockGuard() {
        if (!keep) store.remove_block(id);
    }
};

} // namespace

struct ExternalSorter::Impl {
    IBlockStore& store;
    SortConfig cfg;
    detail::MemoryTracker mem;

    Impl(IBlockStore& s, SortConfig c) : store(s), cfg(std::move(c)) {
        if (cfg.memory_budget < kMinBudget) {
            throw std::invalid_argument(
                "extsort: memory_budget must be at least 256 bytes");
        }
        std::size_t page = std::max(kMinPage, cfg.page_size);
        // Three pages (two inputs + one output) must always fit so that a
        // 2-way merge remains possible under any accepted budget.
        page = std::min(page, cfg.memory_budget / 3);
        cfg.page_size = page;
    }

    void run(IRecordSource& source, IRecordSink& sink, SortStats* out) {
        SortStats stats;
        stats.io_page_size = cfg.page_size;

        detail::RunGenerator generator(store, cfg.page_size,
                                       cfg.memory_budget, mem);
        auto generated = generator.run(source);
        stats.records_in = generated.records_in;
        stats.initial_runs = generated.runs.size();
        stats.run_frames = std::max(
            std::size_t{2},
            (cfg.memory_budget > cfg.page_size
                 ? cfg.memory_budget - cfg.page_size
                 : cfg.memory_budget) /
                cfg.page_size);

        if (generated.runs.empty()) {
            stats.peak_engine_bytes = mem.peak();
            if (out) *out = stats;
            return;
        }

        // Merge fan-in bounded by available I/O pages: k input pages plus
        // one output page, clamped to at least 2.
        const std::size_t fan_in = std::max(
            std::size_t{2}, cfg.memory_budget / cfg.page_size - 1);
        stats.merge_fan_in = fan_in;

        detail::Merger merger(store, cfg.page_size, cfg, mem);

        std::vector<BlockGuard> current;
        current.reserve(generated.runs.size());
        for (BlockId id : generated.runs) current.emplace_back(store, id);

        while (current.size() > fan_in) {
            std::vector<BlockGuard> next_level;
            for (std::size_t base = 0; base < current.size();
                 base += fan_in) {
                const std::size_t end =
                    std::min(base + fan_in, current.size());
                if (end - base == 1) {
                    next_level.push_back(std::move(current[base]));
                    continue;
                }
                std::vector<BlockId> group;
                group.reserve(end - base);
                for (std::size_t i = base; i < end; ++i)
                    group.push_back(current[i].id);

                BlockId merged =
                    merger.merge_pass(group, nullptr, stats.records_out);
                BlockGuard guard(store, merged);
                next_level.push_back(std::move(guard));
            }
            current = std::move(next_level);
            ++stats.merge_rounds;
        }

        // Final pass: stream the sorted result (with optional aggregation
        // and Top-N) straight into the caller's sink.
        std::vector<BlockId> final_inputs;
        final_inputs.reserve(current.size());
        for (const auto& g : current) final_inputs.push_back(g.id);

        if (final_inputs.size() == 1) {
            merger.emit_single(final_inputs[0], sink, stats.records_out);
        } else {
            merger.merge_pass(final_inputs, &sink, stats.records_out);
        }

        stats.peak_engine_bytes = mem.peak();
        if (out) *out = stats;
    }
};

ExternalSorter::ExternalSorter(IBlockStore& store, SortConfig config)
    : impl_(std::make_unique<Impl>(store, std::move(config))) {}

ExternalSorter::~ExternalSorter() = default;

void ExternalSorter::sort(IRecordSource& source, IRecordSink& sink,
                          SortStats* stats) {
    impl_->run(source, sink, stats);
}

} // namespace extsort
