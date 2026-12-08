//
// gsb::kway_merge - pure C++20 stable k-way ordered stream merge.
//
// Design summary
// --------------
// * Each input is a pull-based ordered byte-record stream (see
//   gsb::record_stream.hpp). Only the current head record of every stream is
//   resident in the merger: the core auxiliary state is O(k) (head keys/values,
//   EOF flags and one min-heap of k stream ids). No whole batch payload is
//   ever accumulated.
// * Candidates are ordered by (key, source-index): the key order is the
//   user comparator (default unsigned byte lexicographic) and equal keys are
//   tie-broken by ascending input stream index. Records inside one stream are
//   consumed in pull order, so identical keys preserve intra-stream order.
//   The emitted sequence is therefore the global stable sort of all streams.
// * The selection structure is a binary min-heap over the k head candidates.
//   After selecting the champion (heap root) and advancing only that stream,
//   the runner-up is the smaller of the root's two children (one compare).
//   If the champion's next head is still <= the cached runner-up, the champion
//   keeps winning and the heap is left untouched (a single key compare per
//   record - the "winner streak" fast path that dominates skewed corpora with
//   long ordered runs and high key repetition). Otherwise the root is sifted
//   down in O(log k) comparisons.
// * Degenerate cases are handled explicitly: k == 0 emits nothing; k == 1 is
//   a direct pass-through; EOF streams are +infinity candidates and are
//   removed naturally; all-EOF terminates.
//
// Pure C++20 standard library only.
#pragma once

#include "gsb/byte_view.hpp"
#include "gsb/record_stream.hpp"

#include <algorithm>
#include <cstdint>
#include <numeric>
#include <span>
#include <utility>
#include <vector>

namespace gsb {

// Observability counters for a single merge run (optional).
struct MergeStats {
    std::uint64_t records_emitted = 0;
    std::uint64_t streak_shortcuts = 0;  // records served by the O(1) streak path
    std::uint64_t heap_settles = 0;      // records requiring an O(log k) sift
    std::uint32_t stream_count = 0;
};

template <class Sink>
concept RecordSink = requires(Sink& sink, const RecordView& record,
                               std::uint32_t source_index) {
    sink.on_record(record, source_index);
};

// The merge engine. `Stream` must satisfy gsb::OrderedRecordStream.
// `KeyCompare` is a 3-way comparator over KeyRef (negative/zero/positive),
// defaulting to unsigned byte lexicographic order.
template <class Stream, class KeyCompare = LexicographicKeyCompare>
class KWayMerger {
public:
    KWayMerger(std::span<Stream> streams, KeyCompare compare = KeyCompare{})
        : streams_(streams), compare_(std::move(compare)) {}

    // Runs the merge until every stream is exhausted, delivering each record
    // to `sink.on_record(view, source_index)`. Returns the emitted count.
    template <RecordSink Sink>
    std::uint64_t run(Sink& sink, MergeStats* stats = nullptr) {
        const std::uint32_t k = static_cast<std::uint32_t>(streams_.size());
        if (stats != nullptr) {
            stats->stream_count = k;
            stats->records_emitted = 0;
            stats->streak_shortcuts = 0;
            stats->heap_settles = 0;
        }
        if (k == 0) return 0;

        keys_.assign(k, KeyRef{});
        values_.assign(k, ByteView{});
        eof_.assign(k, 0);
        heap_.resize(k);
        std::iota(heap_.begin(), heap_.end(), std::uint32_t{0});

        for (std::uint32_t i = 0; i < k; ++i) {
            RecordView record;
            if (streams_[i].pull(record)) {
                keys_[i] = record.key;
                values_[i] = record.value;
            } else {
                eof_[i] = 1;
            }
        }

        // Single-stream degradation: pure ordered pass-through with no tree.
        if (k == 1) {
            std::uint64_t emitted = 0;
            while (eof_[0] == 0) {
                sink.on_record(RecordView{keys_[0], values_[0]}, 0);
                ++emitted;
                RecordView record;
                if (streams_[0].pull(record)) {
                    keys_[0] = record.key;
                    values_[0] = record.value;
                } else {
                    eof_[0] = 1;
                }
            }
            if (stats != nullptr) stats->records_emitted = emitted;
            return emitted;
        }

        // Build the min-heap bottom-up.
        for (std::uint32_t i = k / 2; i-- > 0;) {
            sift_down(i);
        }

        std::uint32_t champion = heap_[0];
        std::uint32_t runner = runner_up_id();
        std::uint64_t emitted = 0;

        while (eof_[champion] == 0) {
            sink.on_record(RecordView{keys_[champion], values_[champion]},
                           champion);
            ++emitted;

            // Advance only the winning stream; its old head is consumed.
            RecordView record;
            if (streams_[champion].pull(record)) {
                keys_[champion] = record.key;
                values_[champion] = record.value;
            } else {
                eof_[champion] = 1;
            }

            // Fast path: champion's new head is still no worse than the best
            // candidate among all other streams. The heap stays valid because
            // the root key only moves to a value <= both root children.
            if (eof_[champion] == 0 && !less_id(runner, champion)) {
                if (stats != nullptr) ++stats->streak_shortcuts;
                continue;
            }

            if (stats != nullptr) ++stats->heap_settles;
            sift_down(0);
            champion = heap_[0];
            runner = runner_up_id();
        }

        if (stats != nullptr) stats->records_emitted = emitted;
        return emitted;
    }

private:
    // Total candidate order: key comparator first, then ascending stream id for
    // equal keys (stable tie-break), with EOF as +infinity.
    [[nodiscard]] bool less_id(std::uint32_t a, std::uint32_t b) const {
        if (eof_[a] != 0) return false;
        if (eof_[b] != 0) return true;
        const int cmp = compare_(keys_[a], keys_[b]);
        if (cmp != 0) return cmp < 0;
        return a < b;
    }

    // In a min-heap the global runner-up is one of the root's children.
    [[nodiscard]] std::uint32_t runner_up_id() const {
        if (heap_.size() == 2) return heap_[1];
        const std::uint32_t left = heap_[1];
        const std::uint32_t right = heap_[2];
        return less_id(left, right) ? left : right;
    }

    void sift_down(std::uint32_t index) {
        const std::uint32_t k = static_cast<std::uint32_t>(heap_.size());
        while (true) {
            const std::uint32_t left = (index << 1) + 1;
            const std::uint32_t right = left + 1;
            std::uint32_t smallest = index;
            if (left < k && less_id(heap_[left], heap_[smallest])) {
                smallest = left;
            }
            if (right < k && less_id(heap_[right], heap_[smallest])) {
                smallest = right;
            }
            if (smallest == index) break;
            std::swap(heap_[index], heap_[smallest]);
            index = smallest;
        }
    }

    std::span<Stream> streams_;
    KeyCompare compare_;
    std::vector<KeyRef> keys_;
    std::vector<ByteView> values_;
    std::vector<unsigned char> eof_;
    std::vector<std::uint32_t> heap_;
};

// Run a stable k-way merge with a caller-provided sink.
template <class Stream, class Sink, class KeyCompare = LexicographicKeyCompare>
std::uint64_t merge_kway(std::span<Stream> streams, Sink& sink,
                         KeyCompare compare = KeyCompare{},
                         MergeStats* stats = nullptr) {
    KWayMerger<Stream, KeyCompare> merger(streams, std::move(compare));
    return merger.run(sink, stats);
}

// Phase delivered to a folding callback at equal-key group boundaries.
enum class FoldPhase : std::uint8_t {
    GroupStart,     // first record of a new equal-key run
    GroupContinue   // another record with the same key as the previous output
};

// Sink adapter that detects consecutive equal keys in the merged output and
// invokes `fold(key, record, source_index, phase)` for every record.
//
// The previous key bytes are copied into a single reused buffer so grouping
// stays correct even when the source stream recycles its parse block (file
// sources). Only one key is retained: fold-mode auxiliary memory remains
// O(k + max_key_length). The callback must not retain the borrowed views past
// the call.
template <class FoldFn>
class FoldSink {
public:
    explicit FoldSink(FoldFn fold) : fold_(std::move(fold)) {}

    void on_record(const RecordView& record, std::uint32_t source_index) {
        const bool same_group =
            has_previous_ && compare_key_ref(last_key_, record.key) == 0;
        fold_(record.key, record, source_index,
              same_group ? FoldPhase::GroupContinue : FoldPhase::GroupStart);

        last_key_bytes_.assign(record.key.data,
                               record.key.data + record.key.size);
        last_key_ = make_key_ref(last_key_bytes_.data(),
                                 static_cast<std::uint32_t>(last_key_bytes_.size()));
        has_previous_ = true;
    }

private:
    FoldFn fold_;
    std::vector<std::uint8_t> last_key_bytes_;
    KeyRef last_key_{};
    bool has_previous_ = false;
};

// Convenience entry point for the folding-aggregation use case.
template <class Stream, class FoldFn,
          class KeyCompare = LexicographicKeyCompare>
std::uint64_t merge_kway_fold(std::span<Stream> streams, FoldFn fold,
                              KeyCompare compare = KeyCompare{},
                              MergeStats* stats = nullptr) {
    FoldSink<FoldFn> sink(std::move(fold));
    KWayMerger<Stream, KeyCompare> merger(streams, std::move(compare));
    return merger.run(sink, stats);
}

}  // namespace gsb
