#include "cbi/cbi.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <numeric>
#include <vector>

namespace cbi {

const char* status_name(BuildStatus status) noexcept {
    switch (status) {
        case BuildStatus::Ok: return "ok";
        case BuildStatus::EmptyInput: return "empty input set";
        case BuildStatus::DuplicateKey: return "duplicate key";
        case BuildStatus::InvalidConfig: return "invalid build configuration";
        case BuildStatus::BadArgument: return "bad argument";
        case BuildStatus::ConstructionFailed: return "construction failed";
        case BuildStatus::CorruptBlob: return "corrupt serialized blob";
    }
    return "unknown status";
}

namespace {

using cbi::detail::kHeaderBytes;
using cbi::detail::kRankBlockWords;
using cbi::detail::kRecordBytes;
using cbi::detail::kRecBitsOffset;
using cbi::detail::kRecBitsWords;
using cbi::detail::kRecIdOffset;
using cbi::detail::kRecM;
using cbi::detail::kRecRankEntries;
using cbi::detail::kRecRankOffset;
using cbi::detail::kRecSeed;
using cbi::detail::fingerprint_value;
using cbi::detail::fingerprint_width_supported;
using cbi::detail::load32le;
using cbi::detail::load64le;
using cbi::detail::mix64;
using cbi::detail::range_map;
using cbi::detail::rank_before_bytes;
using cbi::detail::route_value;
using cbi::detail::store32le;
using cbi::detail::store64le;
using cbi::detail::write_packed_bits;

struct Layer {
    std::uint64_t seed = 0;
    std::uint64_t bins = 0;
    std::uint64_t id_offset = 0;
    std::uint64_t bits_offset = 0;
    std::uint64_t rank_offset = 0;
    std::vector<std::uint64_t> bits;
    std::vector<std::uint32_t> rank;
};

bool key_bytes_equal(const KeyView& a, const KeyView& b) {
    if (a.size != b.size) return false;
    if (a.size == 0) return true;  // both are the empty key
    return std::memcmp(a.data, b.data, a.size) == 0;
}

struct RadixRecord {
    std::uint64_t lane;
    std::uint32_t index;
};

// Radix-sort (lane, index) records by the primary digest lane: 4 stable LSD
// passes of 16 bits.  Records are scanned sequentially on every pass, which
// keeps the large digest array out of the random-access path.  Byte-identical
// duplicates always share the lane and land in one run; equal-lane runs are
// then sorted and compared byte-exactly, so lane collisions stay correct.
void radix_sort_records(std::vector<RadixRecord>& records,
                        std::vector<RadixRecord>& scratch) {
    const std::size_t n = records.size();
    scratch.resize(n);
    std::vector<std::uint32_t> positions(65536);

    for (int pass = 0; pass < 4; ++pass) {
        const unsigned shift = static_cast<unsigned>(pass * 16);
        std::array<std::uint32_t, 65536> counts{};

        for (const RadixRecord& record : records) {
            ++counts[(record.lane >> shift) & 0xFFFFU];
        }

        std::uint32_t accumulator = 0;
        for (int digit = 0; digit < 65536; ++digit) {
            positions[digit] = accumulator;
            accumulator += counts[digit];
        }

        for (const RadixRecord& record : records) {
            const unsigned digit =
                static_cast<unsigned>((record.lane >> shift) & 0xFFFFU);
            scratch[positions[digit]++] = record;
        }
        records.swap(scratch);
    }
}

template <class KeySource>
BuildStatus build_index_impl(KeySource& source, std::size_t n,
                              const BuildConfig& config,
                              std::vector<std::uint8_t>& produced_blob,
                              BuildReport* report) {
    if (n == 0) return BuildStatus::EmptyInput;
    if (n > static_cast<std::size_t>(UINT32_MAX)) {
        return BuildStatus::BadArgument;  // ids are contiguous uint32 slots
    }
    if (!fingerprint_width_supported(config.fingerprint_bits)) {
        return BuildStatus::InvalidConfig;
    }
    if (config.gamma_num == 0 || config.gamma_den == 0) {
        return BuildStatus::InvalidConfig;
    }
    // Keep gamma in a sane range [1/64, 64].
    if (static_cast<std::uint64_t>(config.gamma_num) * 64U <
            config.gamma_den ||
        static_cast<std::uint64_t>(config.gamma_den) * 64U <
            config.gamma_num) {
        return BuildStatus::InvalidConfig;
    }

    const std::uint32_t fp_bits = config.fingerprint_bits;

    // ---- 1. Digest every key once (routing + fingerprint source). ----
    std::vector<detail::Digest> digests(n);
    for (std::size_t i = 0; i < n; ++i) {
        const KeyView key = source(i);
        if (key.data == nullptr && key.size != 0) {
            return BuildStatus::BadArgument;
        }
        digests[i] = detail::hash128(key.data, key.size, config.seed);
    }

    // ---- 2. Exact duplicate detection. ----
    {
        std::vector<RadixRecord> records(n);
        std::vector<RadixRecord> scratch;
        for (std::size_t i = 0; i < n; ++i) {
            records[i] = RadixRecord{digests[i].lo, static_cast<std::uint32_t>(i)};
        }
        radix_sort_records(records, scratch);

        for (std::size_t left = 0; left < n; ) {
            std::size_t right = left + 1;
            const std::uint64_t lane = records[left].lane;
            while (right < n && records[right].lane == lane) {
                ++right;
            }
            if (right - left >= 2) {
                std::vector<std::uint32_t> run;
                run.reserve(right - left);
                for (std::size_t k = left; k < right; ++k) {
                    run.push_back(records[k].index);
                }
                std::sort(run.begin(), run.end(),
                          [&](std::uint32_t a, std::uint32_t b) {
                              const KeyView ka = source(a);
                              const KeyView kb = source(b);
                              if (ka.size != kb.size) return ka.size < kb.size;
                              if (ka.size == 0) return false;
                              return std::memcmp(ka.data, kb.data, ka.size) < 0;
                          });
                for (std::size_t i = 1; i < run.size(); ++i) {
                    if (key_bytes_equal(source(run[i - 1]), source(run[i]))) {
                        return BuildStatus::DuplicateKey;
                    }
                }
            }
            left = right;
        }
    }

    // ---- 3. Layered unique-bin minimal perfect construction. ----
    std::vector<std::uint32_t> current(n);
    std::iota(current.begin(), current.end(), std::uint32_t{0});
    std::vector<std::uint32_t> survivors;
    survivors.reserve(n);
    std::vector<std::uint64_t> position_cache;

    const std::uint64_t fp_bytes =
        fp_bits == 0 ? 0
                     : (static_cast<std::uint64_t>(n) * fp_bits + 7) / 8 + 8;
    std::vector<std::uint8_t> fingerprint(fp_bytes, 0);

    std::vector<Layer> layers;
    layers.reserve(96);

    std::uint64_t assigned_total = 0;

    for (std::uint32_t layer_index = 0; ; ++layer_index) {
        const std::size_t arriving = current.size();
        if (arriving == 0) break;
        if (layer_index >= 1024) return BuildStatus::ConstructionFailed;

        const std::uint64_t layer_seed =
            mix64(config.seed ^ 0x4C41594552534545ULL ^
                  static_cast<std::uint64_t>(layer_index) *
                      0x9E3779B97F4A7C15ULL);

        std::uint64_t gamma_num = config.gamma_num;
        const std::uint64_t gamma_den = config.gamma_den;
        if (layer_index >= 64) {
            // Deterministic escalation for an almost-empty tail so that the
            // recursion always terminates even under pathological routing.
            const unsigned escalation =
                std::min<unsigned>(layer_index - 64, 20);
            gamma_num <<= escalation;
        }

        const std::uint64_t bins =
            (static_cast<std::uint64_t>(arriving) * gamma_num +
             gamma_den - 1) /
            gamma_den;
        if (bins == 0) return BuildStatus::ConstructionFailed;
        const std::uint64_t words = (bins + 63) / 64;
        position_cache.resize(arriving);

        // Two-bit-per-bin state encoded as two bitvectors:
        //   unique bit U / collision bit C
        //   first hit            -> U = 1
        //   second hit           -> U = 0, C = 1
        //   third+ hit           -> C stays 1
        // After the pass, U=1 marks exactly the bins with one key, which is
        // the condition the query can detect from the resident U bitmap.
        std::vector<std::uint64_t> unique_bit(words, 0);
        std::vector<std::uint64_t> collision_bit(words, 0);

        for (std::size_t j = 0; j < current.size(); ++j) {
            const std::uint32_t key_index = current[j];
            const std::uint64_t position =
                range_map(route_value(digests[key_index], layer_seed), bins);
            position_cache[j] = position;
            const std::uint64_t word_index = position >> 6;
            const std::uint64_t mask = 1ULL << (position & 63U);
            const bool is_unique = (unique_bit[word_index] & mask) != 0;
            const bool is_collision = (collision_bit[word_index] & mask) != 0;

            if (!is_unique && !is_collision) {
                unique_bit[word_index] |= mask;
            } else if (is_unique && !is_collision) {
                unique_bit[word_index] &= ~mask;
                collision_bit[word_index] |= mask;
            } else {
                collision_bit[word_index] |= mask;
            }
        }

        // Compact rank directory: one cumulative popcount per 1024-bit block.
        const std::uint64_t rank_entries =
            (words + kRankBlockWords - 1) / kRankBlockWords;
        std::vector<std::uint32_t> rank(rank_entries, 0);
        std::uint32_t prefix_count = 0;
        for (std::uint64_t block = 0; block < rank_entries; ++block) {
            rank[block] = prefix_count;
            const std::uint64_t first_word = block * kRankBlockWords;
            const std::uint64_t last_word =
                std::min(words, first_word + kRankBlockWords);
            for (std::uint64_t w = first_word; w < last_word; ++w) {
                prefix_count += static_cast<std::uint32_t>(
                    __builtin_popcountll(unique_bit[w]));
            }
        }
        const std::uint64_t layer_assigned = prefix_count;

        // Classify keys against the final unique bitmap, assign contiguous
        // ids via rank and fill the packed fingerprint array.
        survivors.clear();
        for (std::size_t j = 0; j < current.size(); ++j) {
            const std::uint32_t key_index = current[j];
            const std::uint64_t position = position_cache[j];
            const std::uint64_t word_index = position >> 6;
            const std::uint64_t mask = 1ULL << (position & 63U);

            if ((unique_bit[word_index] & mask) != 0) {
                const std::uint32_t rank_before = rank_before_bytes(
                    reinterpret_cast<const std::uint8_t*>(unique_bit.data()),
                    reinterpret_cast<const std::uint8_t*>(rank.data()),
                    position);
                const std::uint32_t id =
                    static_cast<std::uint32_t>(assigned_total + rank_before);
                if (fp_bits != 0) {
                    const std::uint64_t fp_value =
                        fingerprint_value(digests[key_index], fp_bits);
                    write_packed_bits(fingerprint.data(),
                                      static_cast<std::uint64_t>(id),
                                      fp_bits, fp_value);
                }
            } else {
                survivors.push_back(key_index);
            }
        }

        if (layer_assigned !=
            static_cast<std::uint64_t>(current.size() - survivors.size())) {
            return BuildStatus::ConstructionFailed;
        }

        Layer layer;
        layer.seed = layer_seed;
        layer.bins = bins;
        layer.id_offset = assigned_total;
        layer.bits = std::move(unique_bit);
        layer.rank = std::move(rank);
        layers.push_back(std::move(layer));

        assigned_total += layer_assigned;
        current.swap(survivors);
    }

    if (assigned_total != n || !current.empty() || layers.empty()) {
        return BuildStatus::ConstructionFailed;
    }

    // ---- 4. Assemble the single flat, endian-neutral blob. ----
    const std::uint64_t layer_count = static_cast<std::uint64_t>(layers.size());
    const std::uint64_t table_bytes = layer_count * kRecordBytes;
    const std::uint64_t bits_start = kHeaderBytes + table_bytes;

    std::uint64_t total_bits_words = 0;
    for (Layer& layer : layers) {
        layer.bits_offset = bits_start + total_bits_words * 8;
        total_bits_words += layer.bits.size();
    }
    const std::uint64_t bits_bytes = total_bits_words * 8;
    const std::uint64_t rank_start = bits_start + bits_bytes;

    std::uint64_t total_rank_entries = 0;
    for (Layer& layer : layers) {
        layer.rank_offset = rank_start + total_rank_entries * 4;
        total_rank_entries += layer.rank.size();
    }
    const std::uint64_t rank_bytes = total_rank_entries * 4;
    const std::uint64_t fp_start = rank_start + rank_bytes;
    const std::uint64_t blob_bytes = fp_start + fp_bytes;
    if (blob_bytes > std::numeric_limits<std::size_t>::max()) {
        return BuildStatus::ConstructionFailed;
    }

    produced_blob.assign(static_cast<std::size_t>(blob_bytes), 0);
    std::uint8_t* blob = produced_blob.data();

    std::memcpy(blob, "CBIJIDX1", 8);
    store32le(blob + 8, 1);  // format version
    store32le(blob + 12, static_cast<std::uint32_t>(kHeaderBytes));
    store64le(blob + 16, n);
    store64le(blob + 24, config.seed);
    store32le(blob + 32, fp_bits);
    store32le(blob + 36, config.gamma_num);
    store32le(blob + 40, config.gamma_den);
    store32le(blob + 44, static_cast<std::uint32_t>(layer_count));
    store32le(blob + 48, fp_bits != 0 ? 1U : 0U);
    store32le(blob + 52, 0);  // reserved
    store64le(blob + 56, fp_start);

    for (std::uint64_t i = 0; i < layer_count; ++i) {
        const Layer& layer = layers[static_cast<std::size_t>(i)];
        std::uint8_t* record =
            blob + kHeaderBytes + static_cast<std::size_t>(i) * kRecordBytes;
        store64le(record + kRecSeed, layer.seed);
        store64le(record + kRecM, layer.bins);
        store64le(record + kRecIdOffset, layer.id_offset);
        store64le(record + kRecBitsOffset, layer.bits_offset);
        store64le(record + kRecRankOffset, layer.rank_offset);
        store64le(record + kRecBitsWords, layer.bits.size());
        store64le(record + kRecRankEntries, layer.rank.size());
    }

    std::uint8_t* cursor = blob + bits_start;
    for (const Layer& layer : layers) {
        const std::size_t bytes = layer.bits.size() * sizeof(std::uint64_t);
        std::memcpy(cursor, layer.bits.data(), bytes);
        cursor += bytes;
    }
    cursor = blob + rank_start;
    for (const Layer& layer : layers) {
        const std::size_t bytes = layer.rank.size() * sizeof(std::uint32_t);
        std::memcpy(cursor, layer.rank.data(), bytes);
        cursor += bytes;
    }
    if (fp_bytes != 0) {
        std::memcpy(blob + fp_start, fingerprint.data(),
                    static_cast<std::size_t>(fp_bytes));
    }

    if (report != nullptr) {
        report->keys = n;
        report->layers = layer_count;
        report->serialized_bytes = blob_bytes;
        report->fingerprint_bytes = fp_bytes;
        report->mapping_bits_per_key =
            static_cast<double>(fp_start) * 8.0 / static_cast<double>(n);
        report->total_bits_per_key =
            static_cast<double>(blob_bytes) * 8.0 / static_cast<double>(n);
    }
    return BuildStatus::Ok;
}

}  // namespace

IndexView IndexView::from_blob(const std::uint8_t* blob,
                               std::size_t bytes) noexcept {
    IndexView view;
    if (blob == nullptr || bytes < kHeaderBytes) return view;
    if (std::memcmp(blob, "CBIJIDX1", 8) != 0) return view;
    if (load32le(blob + 8) != 1) return view;
    if (load32le(blob + 12) != static_cast<std::uint32_t>(kHeaderBytes)) {
        return view;
    }

    const std::uint64_t n = load64le(blob + 16);
    const std::uint64_t seed = load64le(blob + 24);
    const std::uint32_t fp_bits = load32le(blob + 32);
    const std::uint32_t layer_count = load32le(blob + 44);
    const std::uint64_t fp_offset = load64le(blob + 56);

    if (n == 0 || n > static_cast<std::uint64_t>(UINT32_MAX) ||
        layer_count == 0 || layer_count > 1'000'000U) {
        return view;
    }
    if (!fingerprint_width_supported(fp_bits)) return view;

    const std::uint64_t table_end =
        static_cast<std::uint64_t>(kHeaderBytes) +
        static_cast<std::uint64_t>(layer_count) * kRecordBytes;
    if (table_end > static_cast<std::uint64_t>(bytes)) return view;

    auto within = [bytes](std::uint64_t offset, std::uint64_t length) {
        return static_cast<__uint128_t>(offset) + length <=
               static_cast<__uint128_t>(bytes);
    };

    for (std::uint32_t i = 0; i < layer_count; ++i) {
        const std::uint8_t* record =
            blob + kHeaderBytes + static_cast<std::size_t>(i) * kRecordBytes;
        const std::uint64_t bins = load64le(record + kRecM);
        const std::uint64_t id_offset = load64le(record + kRecIdOffset);
        const std::uint64_t bits_offset = load64le(record + kRecBitsOffset);
        const std::uint64_t rank_offset = load64le(record + kRecRankOffset);
        const std::uint64_t bits_words = load64le(record + kRecBitsWords);
        const std::uint64_t rank_entries = load64le(record + kRecRankEntries);

        if (bins == 0 || bits_words == 0) return view;
        const std::uint64_t expected_bits_words =
            (bins >> 6) + ((bins & 63U) != 0 ? 1U : 0U);
        if (bits_words != expected_bits_words) return view;
        if (rank_entries !=
            (bits_words + kRankBlockWords - 1) / kRankBlockWords) {
            return view;
        }
        if (id_offset > n || bits_offset < table_end) return view;
        const __uint128_t bits_end =
            static_cast<__uint128_t>(bits_offset) +
            static_cast<__uint128_t>(bits_words) * 8;
        if (bits_end > static_cast<__uint128_t>(bytes)) return view;
        if (static_cast<__uint128_t>(rank_offset) < bits_end) return view;
        if (!within(rank_offset, rank_entries * sizeof(std::uint32_t))) {
            return view;
        }
    }

    if (fp_bits != 0) {
        const std::uint64_t fp_storage =
            (n * static_cast<std::uint64_t>(fp_bits) + 7) / 8 + 8;
        if (static_cast<__uint128_t>(fp_offset) + fp_storage !=
            static_cast<__uint128_t>(bytes)) {
            return view;
        }
    } else if (fp_offset != static_cast<std::uint64_t>(bytes)) {
        return view;
    }

    view.base_ = blob;
    view.bytes_ = bytes;
    view.n_ = n;
    view.seed_ = seed;
    view.fp_offset_ = fp_offset;
    view.fp_bits_ = fp_bits;
    view.layers_ = layer_count;
    view.valid_ = true;
    return view;
}

BuildStatus Index::build(std::span<const KeyView> keys,
                         const BuildConfig& config, Index& out,
                         BuildReport* report) {
    auto source = [&](std::size_t i) -> KeyView { return keys[i]; };
    std::vector<std::uint8_t> produced;
    const BuildStatus status =
        build_index_impl(source, keys.size(), config, produced, report);
    if (status != BuildStatus::Ok) return status;
    return Index::load(std::move(produced), out);
}

BuildStatus Index::build_blob(std::span<const std::uint8_t> key_data,
                             std::span<const std::uint64_t> offsets,
                             const BuildConfig& config, Index& out,
                             BuildReport* report) {
    if (offsets.size() < 1) return BuildStatus::EmptyInput;
    const std::size_t n = offsets.size() - 1;
    for (std::size_t i = 0; i < n; ++i) {
        if (offsets[i + 1] < offsets[i]) return BuildStatus::BadArgument;
    }
    if (offsets[n] > key_data.size()) return BuildStatus::BadArgument;

    const std::uint8_t* base = key_data.data();
    auto source = [&](std::size_t i) -> KeyView {
        const std::size_t begin = static_cast<std::size_t>(offsets[i]);
        const std::size_t end = static_cast<std::size_t>(offsets[i + 1]);
        const std::size_t length = end - begin;
        if (length == 0 || base == nullptr) return KeyView{nullptr, 0};
        return KeyView{base + begin, length};
    };

    std::vector<std::uint8_t> produced;
    const BuildStatus status =
        build_index_impl(source, n, config, produced, report);
    if (status != BuildStatus::Ok) return status;
    return Index::load(std::move(produced), out);
}

BuildStatus Index::load(std::vector<std::uint8_t> blob, Index& out) {
    Index loaded;
    loaded.blob_ = std::move(blob);
    loaded.view_ =
        IndexView::from_blob(loaded.blob_.data(), loaded.blob_.size());
    if (!loaded.view_.valid()) return BuildStatus::CorruptBlob;
    out = std::move(loaded);
    return BuildStatus::Ok;
}

}  // namespace cbi
