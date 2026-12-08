// Umbrella header for the gsb k-way ordered stream merge component.
//
// Usage (C++20, pure standard library):
//
//   #include <gsb/gsb.hpp>
//
//   std::vector<gsb::FrameBufferStream> streams = ...; // one per ordered shard
//   std::span<gsb::FrameBufferStream> span_streams{streams};
//   MySink sink;                                       // void on_record(
//                                                      //   const gsb::RecordView&,
//                                                      //   std::uint32_t source)
//   gsb::MergeStats stats;
//   std::uint64_t n = gsb::merge_kway(span_streams, sink,
//                                     gsb::LexicographicKeyCompare{}, &stats);
//
// Equal keys are emitted in ascending input-stream index order; records inside
// a stream keep their pull order. Auxiliary engine state is O(k).
#pragma once

#include "gsb/byte_view.hpp"
#include "gsb/kway_merge.hpp"
#include "gsb/pairwise.hpp"
#include "gsb/record_stream.hpp"
