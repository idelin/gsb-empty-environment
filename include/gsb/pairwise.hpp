//
// gsb::pairwise - the reference baseline: naive sequential pairwise two-way
// merge of framed byte streams.
//
// This is the conventional "merge two sorted streams, then merge the result
// with the next stream" chain. Every accumulated frame is copied and compared
// once per merge level, so on skewed corpora (one giant shard plus hundreds of
// tiny/empty shards) the giant prefix is re-scanned O(k) times and the chain
// materializes full intermediate buffers. It exists as the performance
// baseline the k-way engine is measured against; production code should use
// gsb::KWayMerger.
//
// Pure C++20 standard library only.
#pragma once

#include "gsb/byte_view.hpp"

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <span>
#include <vector>

namespace gsb::pairwise {

inline bool read_frame(ByteView buffer, std::size_t& pos, RecordView& record,
                       std::size_t& frame_len) {
    if (pos >= buffer.size) return false;
    std::size_t consumed = 0;
    const FrameParseStatus status =
        parse_frame(buffer.data + pos, buffer.size - pos, record, consumed);
    if (status != FrameParseStatus::Ok) {
        throw std::runtime_error("gsb::pairwise: invalid frame in baseline input");
    }
    frame_len = consumed;
    return true;
}

// Stable two-way merge of two ordered framed buffers; raw frame bytes are
// copied verbatim into `out` (appended). Ties keep the left frame first.
inline void merge_two_frames(ByteView left, ByteView right,
                             std::vector<std::uint8_t>& out) {
    std::size_t lp = 0, rp = 0;
    RecordView lr, rr;
    std::size_t lf = 0, rf = 0;
    bool has_l = read_frame(left, lp, lr, lf);
    bool has_r = read_frame(right, rp, rr, rf);

    auto append_left = [&] {
        out.insert(out.end(), left.data + lp, left.data + lp + lf);
        lp += lf;
        has_l = read_frame(left, lp, lr, lf);
    };
    auto append_right = [&] {
        out.insert(out.end(), right.data + rp, right.data + rp + rf);
        rp += rf;
        has_r = read_frame(right, rp, rr, rf);
    };

    while (has_l && has_r) {
        if (compare_key_ref(lr.key, rr.key) <= 0) {
            append_left();
        } else {
            append_right();
        }
    }
    while (has_l) append_left();
    while (has_r) append_right();
}

// Sequential pairwise chain over all input framed buffers. Returns the fully
// merged frame sequence (a materialized copy of the whole corpus).
[[nodiscard]] inline std::vector<std::uint8_t> chain_merge_frames(
    std::span<const ByteView> inputs) {
    if (inputs.empty()) return {};
    std::vector<std::uint8_t> accumulator(
        inputs[0].data, inputs[0].data + inputs[0].size);
    std::vector<std::uint8_t> next;
    for (std::size_t i = 1; i < inputs.size(); ++i) {
        next.clear();
        next.reserve(accumulator.size() + inputs[i].size);
        merge_two_frames(ByteView{accumulator.data(), accumulator.size()},
                         inputs[i], next);
        accumulator.swap(next);
    }
    return accumulator;
}

// Count frames in a framed buffer (used by benchmarks to validate baselines).
[[nodiscard]] inline std::uint64_t count_frames(ByteView buffer) {
    std::uint64_t count = 0;
    std::size_t pos = 0;
    RecordView record;
    std::size_t frame_len = 0;
    while (read_frame(buffer, pos, record, frame_len)) {
        pos += frame_len;
        ++count;
    }
    return count;
}

}  // namespace gsb::pairwise
