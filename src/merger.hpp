#pragma once

#include "extsort/block_store.hpp"
#include "extsort/record.hpp"
#include "extsort/sorter.hpp"
#include "extsort/source_sink.hpp"
#include "loser_tree.hpp"
#include "memory_tracker.hpp"
#include "record_codec.hpp"

#include <cstdint>
#include <memory>
#include <vector>

namespace extsort::detail {

struct MergeCmp {
    const std::vector<Record>& heads;
    const std::vector<char>& exhausted;

    bool is_inf(std::size_t slot) const noexcept {
        return slot >= exhausted.size() || exhausted[slot] != 0;
    }
    bool less(std::size_t a, std::size_t b) const noexcept {
        const Record& x = heads[a];
        const Record& y = heads[b];
        if (x.key != y.key) return x.key < y.key;
        return x.seq < y.seq;
    }
};

inline void apply_aggregate(Aggregate mode, Record& acc,
                            const Record& incoming) {
    switch (mode) {
    case Aggregate::Sum:
        acc.value = encode_i64(decode_i64(acc.value) +
                               decode_i64(incoming.value));
        break;
    case Aggregate::Min:
        if (decode_i64(incoming.value) < decode_i64(acc.value))
            acc.value = incoming.value;
        break;
    case Aggregate::Max:
        if (decode_i64(incoming.value) > decode_i64(acc.value))
            acc.value = incoming.value;
        break;
    case Aggregate::First:
        if (incoming.seq < acc.seq) {
            acc.value = incoming.value;
            acc.seq = incoming.seq;
        }
        break;
    case Aggregate::None:
        break;
    }
}

class Merger {
public:
    Merger(IBlockStore& store, std::size_t page_size,
           const SortConfig& cfg, MemoryTracker& mem)
        : store_(store), page_size_(page_size), cfg_(cfg), mem_(mem) {}

    // Merges k sorted input blocks. With sink == nullptr the merged stream
    // is written to a new block (returned). Otherwise records stream into
    // the sink applying aggregation / Top-N and zero blocks are created.
    BlockId merge_pass(const std::vector<BlockId>& inputs,
                       IRecordSink* sink, std::size_t& records_out) {
        const std::size_t k = inputs.size();
        std::vector<std::unique_ptr<IBlockReader>> io;
        std::vector<std::unique_ptr<RecordReader>> codecs;
        io.reserve(k);
        codecs.reserve(k);
        for (BlockId id : inputs) {
            io.push_back(store_.open_reader(id, page_size_));
            mem_.retain_pages(page_size_);
            codecs.push_back(std::make_unique<RecordReader>(*io.back()));
        }

        std::vector<Record> heads(k);
        std::vector<char> exhausted(k, 0);
        for (std::size_t i = 0; i < k; ++i) {
            if (!codecs[i]->next(heads[i])) exhausted[i] = 1;
        }

        MergeCmp cmp{heads, exhausted};
        LoserTree<MergeCmp> tree(k, cmp);

        BlockId out_block = 0;
        std::unique_ptr<IBlockWriter> io_writer;
        std::unique_ptr<RecordWriter> codec;
        if (sink == nullptr) {
            out_block = store_.create_block();
            io_writer = store_.open_writer(out_block, page_size_);
            mem_.retain_pages(page_size_);
            codec = std::make_unique<RecordWriter>(*io_writer, &mem_);
        }

        const bool aggregate = cfg_.aggregate != Aggregate::None;
        bool have_group = false;
        Record group;

        auto flush_group = [&]() -> bool {
            if (!have_group) return true;
            if (sink != nullptr && cfg_.top_n > 0 &&
                records_out >= cfg_.top_n) {
                have_group = false;
                return false; // Top-N reached: drop this and later groups
            }
            ++records_out;
            const bool keep_going =
                sink == nullptr ? true : sink->emit(group);
            if (sink == nullptr) codec->write(group);
            have_group = false;
            return keep_going;
        };

        bool aborted = false;
        while (true) {
            const std::size_t winner = tree.winner();
            if (winner == k || exhausted[winner]) break;

            Record cur = std::move(heads[winner]);

            if (sink != nullptr && aggregate) {
                if (!have_group || group.key != cur.key) {
                    if (!flush_group()) { aborted = true; break; }
                    group = cur;
                    have_group = true;
                } else {
                    apply_aggregate(cfg_.aggregate, group, cur);
                }
            } else if (sink != nullptr) {
                if (cfg_.top_n > 0 && records_out >= cfg_.top_n) break;
                ++records_out;
                if (!sink->emit(cur)) { aborted = true; break; }
            } else {
                codec->write(cur);
            }

            if (!codecs[winner]->next(heads[winner]))
                exhausted[winner] = 1;
            tree.adjust(winner);
        }

        if (!aborted && sink != nullptr && aggregate) {
            if (!flush_group()) aborted = true;
        }
        if (io_writer) io_writer->finish();
        for (auto& r : io) r->close();
        mem_.release_pages((k + (sink == nullptr ? 1 : 0)) * page_size_);

        if (aborted && out_block != 0) {
            store_.remove_block(out_block);
            out_block = 0;
        }
        return out_block;
    }

    // Final pass over a single already-sorted run (no loser tree needed).
    void emit_single(BlockId id, IRecordSink& sink,
                     std::size_t& records_out) {
        auto io = store_.open_reader(id, page_size_);
        mem_.retain_pages(page_size_);
        RecordReader codec(*io);
        const bool aggregate = cfg_.aggregate != Aggregate::None;
        bool have_group = false;
        Record group;
        Record cur;

        auto flush_group = [&]() -> bool {
            if (!have_group) return true;
            if (cfg_.top_n > 0 && records_out >= cfg_.top_n) {
                have_group = false;
                return false;
            }
            ++records_out;
            const bool keep = sink.emit(group);
            have_group = false;
            return keep;
        };

        while (codec.next(cur)) {
            if (aggregate) {
                if (!have_group || group.key != cur.key) {
                    if (!flush_group()) return;
                    group = cur;
                    have_group = true;
                } else {
                    apply_aggregate(cfg_.aggregate, group, cur);
                }
            } else {
                if (cfg_.top_n > 0 && records_out >= cfg_.top_n) return;
                ++records_out;
                if (!sink.emit(cur)) return;
            }
        }
        if (aggregate) flush_group();
        io->close();
        mem_.release_pages(page_size_);
    }

private:
    IBlockStore& store_;
    std::size_t page_size_;
    const SortConfig& cfg_;
    MemoryTracker& mem_;
};

} // namespace extsort::detail
