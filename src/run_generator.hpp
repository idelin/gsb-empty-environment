#pragma once

#include "extsort/block_store.hpp"
#include "extsort/record.hpp"
#include "extsort/source_sink.hpp"
#include "loser_tree.hpp"
#include "memory_tracker.hpp"
#include "record_codec.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace extsort::detail {

struct Frame {
    Record rec;
    bool frozen = false;   // belongs to the run produced after the current one
    bool occupied = false;
};

struct RunTreeCmp {
    const std::vector<Frame>& frames;

    bool is_inf(std::size_t slot) const noexcept {
        return slot >= frames.size() || !frames[slot].occupied ||
               frames[slot].frozen;
    }
    bool less(std::size_t a, std::size_t b) const noexcept {
        const Record& x = frames[a].rec;
        const Record& y = frames[b].rec;
        if (x.key != y.key) return x.key < y.key;
        return x.seq < y.seq;
    }
};

// Replacement selection over a K-way selection tree. Records whose key is
// smaller than the last key written to the current run are frozen in place
// and thawed for the next run; equal keys always remain in the current run,
// preserving the input order of equal keys via stable sequence numbers.
//
// The tree has a fixed slot for every frame; empty and frozen slots report
// infinity, so they never win while live records remain. At most one record
// (typically an oversized one) waits outside the frames, and it is only
// admitted while no other frame is held, keeping engine memory inside the
// budget whenever records individually fit the budget.
class RunGenerator {
public:
    RunGenerator(IBlockStore& store, std::size_t page_size,
                 std::size_t memory_budget, MemoryTracker& mem)
        : store_(store),
          page_size_(page_size),
          budget_(memory_budget),
          mem_(mem),
          frame_cap_(std::max(
              std::size_t{2},
              (memory_budget > page_size ? memory_budget - page_size
                                         : memory_budget) /
                  page_size)) {
        frames_.resize(frame_cap_);
    }

    struct Result {
        std::vector<BlockId> runs;
        std::size_t records_in = 0;
    };

    Result run(IRecordSource& source) {
        Result result;
        std::uint64_t seq_counter = 0;
        bool input_done = false;

        auto read_record = [&](Record& out) -> bool {
            if (input_done) return false;
            if (!source.next(out)) {
                input_done = true;
                return false;
            }
            out.seq = seq_counter++;
            ++result.records_in;
            return true;
        };

        RunTreeCmp cmp{frames_};

        // Reserve the output page up front so every frame admission check
        // below accounts for the page buffer and can never overshoot.
        mem_.retain_pages(page_size_);

        // Prime every frame up to the hard budget; the first record that
        // does not fit becomes the single pending record.
        std::size_t primed = 0;
        while (primed < frame_cap_) {
            Record r;
            if (!read_record(r)) break;
            if (mem_.current() + record_footprint(r) > budget_) {
                pending_ = std::move(r);
                break;
            }
            occupy(primed++, std::move(r));
        }
        LoserTree<RunTreeCmp> tree(frame_cap_, cmp);

        // Refills an emptied slot. A record that cannot fit is parked; the
        // slot stays empty (infinite) and more slots drain until it fits.
        auto refill = [&](std::size_t slot, const std::string& last_key,
                          bool have_last) {
            Record incoming;
            if (pending_.has_value()) {
                incoming = std::move(*pending_);
                pending_.reset();
            } else if (!read_record(incoming)) {
                tree.adjust(slot);
                return;
            }
            const std::size_t cost = record_footprint(incoming);
            const bool fits =
                used_ == 0 ||
                (cost <= budget_ && mem_.current() + cost <= budget_);
            if (!fits) {
                pending_ = std::move(incoming);
                tree.adjust(slot); // slot remains infinite
                return;
            }
            const bool belongs =
                !have_last || incoming.key >= last_key;
            occupy(slot, std::move(incoming));
            frames_[slot].frozen = !belongs;
            tree.adjust(slot);
        };

        while (used_ > 0 || pending_.has_value()) {
            // No live frames: flush pending (oversized) record(s) as
            // singleton runs until a normal record re-enters a frame.
            if (used_ == 0) {
                while (pending_.has_value()) {
                    BlockId solo = store_.create_block();
                    auto w = store_.open_writer(solo, page_size_);
                    RecordWriter codec(*w, &mem_);
                    codec.write(*pending_);
                    w->finish();
                    result.runs.push_back(solo);
                    pending_.reset();

                    Record next;
                    if (!read_record(next)) break;
                    if (record_footprint(next) > budget_) {
                        pending_ = std::move(next);
                        continue;
                    }
                    occupy(0, std::move(next));
                }
                if (used_ == 0) break;
                tree.rebuild();
            }

            BlockId block = store_.create_block();
            auto writer = store_.open_writer(block, page_size_);
            RecordWriter codec(*writer, &mem_);
            std::string last_key;
            bool have_last = false;

            while (true) {
                const std::size_t winner = tree.winner();
                if (cmp.is_inf(winner)) break;

                const std::size_t out_cost =
                    record_footprint(frames_[winner].rec);
                Record out = std::move(frames_[winner].rec);
                codec.write(out);
                last_key = out.key;
                have_last = true;
                frames_[winner].rec = Record{};
                frames_[winner].frozen = false;
                frames_[winner].occupied = false;
                mem_.note_free(out_cost);
                --used_;
                refill(winner, last_key, have_last);
            }
            writer->finish();
            result.runs.push_back(block);

            // Thaw frozen entries so the next run replays them; a parked
            // record is retried against the reduced live set next round.
            bool any_live = false;
            for (Frame& f : frames_) {
                if (f.occupied) {
                    f.frozen = false;
                    any_live = true;
                }
            }
            tree.rebuild();
            if (!any_live && !pending_.has_value()) break;
        }

        mem_.release_pages(page_size_);
        return result;
    }

private:
    void occupy(std::size_t slot, Record r) {
        const std::size_t cost = record_footprint(r);
        frames_[slot].rec = std::move(r);
        frames_[slot].frozen = false;
        frames_[slot].occupied = true;
        mem_.note_alloc(cost);
        ++used_;
    }

    void release(std::size_t slot) {
        const std::size_t cost = record_footprint(frames_[slot].rec);
        frames_[slot].rec = Record{};
        frames_[slot].frozen = false;
        frames_[slot].occupied = false;
        mem_.note_free(cost);
        --used_;
    }

    IBlockStore& store_;
    std::size_t page_size_;
    std::size_t budget_;
    MemoryTracker& mem_;
    std::size_t frame_cap_;
    std::size_t used_ = 0;
    std::vector<Frame> frames_;
    std::optional<Record> pending_;
};

} // namespace extsort::detail
