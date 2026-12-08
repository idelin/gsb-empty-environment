// Correctness suite for the gsb C++20 k-way merge component.
// Pure standard library; a tiny assert runner (no third-party framework).

#include "gsb/kway_merge.hpp"
#include "gsb/pairwise.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <string>
#include <vector>

using namespace gsb;

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "CHECK failed %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                                                \
        }                                                                                \
    } while (0)

#define CHECK_EQ(a, b)                                                                  \
    do {                                                                                \
        auto _va = (a);                                                                 \
        auto _vb = (b);                                                                 \
        ++g_checks;                                                                     \
        if (!(_va == _vb)) {                                                            \
            std::fprintf(stderr, "CHECK_EQ failed %s:%d: %s == %s\n", __FILE__,         \
                         __LINE__, #a, #b);                                             \
            ++g_failures;                                                               \
        }                                                                               \
    } while (0)

struct Item {
    std::vector<std::uint8_t> key;
    std::vector<std::uint8_t> value;
};

struct RefRec {
    std::vector<std::uint8_t> key;
    std::vector<std::uint8_t> value;
    std::uint32_t src = 0;
    std::uint64_t seq = 0;
};

struct OutRec {
    std::vector<std::uint8_t> key;
    std::vector<std::uint8_t> value;
    std::uint32_t src = 0;
};

struct CollectSink {
    std::vector<OutRec> out;
    void on_record(const RecordView& record, std::uint32_t source_index) {
        out.push_back(OutRec{to_vector(record.key.view()),
                              to_vector(record.value), source_index});
    }
};

std::vector<std::uint8_t> bytes_of(const std::string& s) {
    return std::vector<std::uint8_t>(s.begin(), s.end());
}

std::string string_of(const std::vector<std::uint8_t>& b) {
    return std::string(reinterpret_cast<const char*>(b.data()), b.size());
}

std::vector<std::uint8_t> u64le_bytes(std::uint64_t v) {
    std::vector<std::uint8_t> b(8);
    store_u64le(b.data(), v);
    return b;
}

// Build k encoded framed streams from per-stream items; each stream is sorted
// with the library's own byte order (the ordered-stream precondition).
struct Corpus {
    std::vector<std::vector<std::uint8_t>> blobs;
    std::vector<RefRec> expected;
    std::uint64_t total = 0;
};

// Build k encoded framed streams from per-stream items; each stream is sorted
// with the supplied 3-way key comparator (the ordered-stream precondition).
template <class KeyCmp>
Corpus build_corpus_custom(int k, const std::vector<std::vector<Item>>& streams,
                           KeyCmp key_compare) {
    Corpus corpus;
    corpus.blobs.resize(static_cast<std::size_t>(k));
    for (int s = 0; s < k; ++s) {
        std::vector<Item> ordered = streams[static_cast<std::size_t>(s)];
        std::sort(ordered.begin(), ordered.end(),
                  [&](const Item& a, const Item& b) {
                      const KeyRef ka =
                          make_key_ref(a.key.data(), static_cast<std::uint32_t>(a.key.size()));
                      const KeyRef kb =
                          make_key_ref(b.key.data(), static_cast<std::uint32_t>(b.key.size()));
                      return key_compare(ka, kb) < 0;
                  });
        for (std::uint64_t seq = 0; seq < ordered.size(); ++seq) {
            const Item& item = ordered[static_cast<std::size_t>(seq)];
            encode_frame(corpus.blobs[s], ByteView{item.key.data(), item.key.size()},
                         ByteView{item.value.data(), item.value.size()});
            corpus.expected.push_back(
                RefRec{item.key, item.value, static_cast<std::uint32_t>(s), seq});
            ++corpus.total;
        }
    }
    std::sort(corpus.expected.begin(), corpus.expected.end(),
              [&](const RefRec& a, const RefRec& b) {
                  const KeyRef ka =
                      make_key_ref(a.key.data(), static_cast<std::uint32_t>(a.key.size()));
                  const KeyRef kb =
                      make_key_ref(b.key.data(), static_cast<std::uint32_t>(b.key.size()));
                  const int c = key_compare(ka, kb);
                  if (c != 0) return c < 0;
                  if (a.src != b.src) return a.src < b.src;
                  return a.seq < b.seq;
              });
    return corpus;
}

// Build k encoded framed streams sorted with the default unsigned byte order.
Corpus build_corpus(int k, const std::vector<std::vector<Item>>& streams) {
    return build_corpus_custom(k, streams, LexicographicKeyCompare{});
}

std::vector<OutRec> run_kway(Corpus& corpus, MergeStats* stats = nullptr) {
    std::vector<FrameBufferStream> streams;
    streams.reserve(corpus.blobs.size());
    for (auto& blob : corpus.blobs) {
        streams.emplace_back(ByteView{blob.data(), blob.size()});
    }
    std::span<FrameBufferStream> span_streams{streams};
    CollectSink sink;
    const std::uint64_t n =
        merge_kway(span_streams, sink, LexicographicKeyCompare{}, stats);
    CHECK_EQ(n, corpus.total);
    return std::move(sink.out);
}

void verify_matches_expected(const std::vector<OutRec>& actual,
                             const std::vector<RefRec>& expected,
                             const char* label) {
    CHECK_EQ(actual.size(), expected.size());
    const std::size_t limit = std::min(actual.size(), expected.size());
    for (std::size_t i = 0; i < limit; ++i) {
        const OutRec& a = actual[i];
        const RefRec& e = expected[i];
        if (a.key != e.key || a.value != e.value || a.src != e.src) {
            std::fprintf(stderr,
                         "[%s] mismatch at %zu: got src=%u key='%s' val='%s'; "
                         "expected src=%u key='%s' val='%s'\n",
                         label, i, a.src, string_of(a.key).c_str(),
                         string_of(a.value).c_str(), e.src, string_of(e.key).c_str(),
                         string_of(e.value).c_str());
            CHECK(false);
            if (i > 5) break;
        }
    }
}

std::vector<Item> random_items(std::mt19937_64& rng, std::uint64_t count,
                               int key_alphabet, int max_key_len,
                               int value_len) {
    std::vector<Item> items;
    items.reserve(static_cast<std::size_t>(count));
    std::uniform_int_distribution<int> len_dist(0, max_key_len);
    std::uniform_int_distribution<int> byte_dist(0, key_alphabet - 1);
    std::uniform_int_distribution<int> vlen_dist(0, value_len);
    for (std::uint64_t i = 0; i < count; ++i) {
        Item item;
        const int kl = len_dist(rng);
        item.key.resize(kl);
        for (int j = 0; j < kl; ++j) {
            item.key[static_cast<std::size_t>(j)] =
                static_cast<std::uint8_t>(byte_dist(rng));
        }
        const int vl = vlen_dist(rng);
        item.value.resize(vl);
        for (int j = 0; j < vl; ++j) {
            item.value[static_cast<std::size_t>(j)] =
                static_cast<std::uint8_t>(rng() & 0xffu);
        }
        items.push_back(std::move(item));
    }
    return items;
}

// High-frequency repeated single-byte keys over a tiny alphabet: produces
// long equal-key runs inside every sorted stream (the prompt's skew/dup shape).
std::vector<Item> duplicate_heavy_items(std::mt19937_64& rng, std::uint64_t count,
                                       int distinct_keys, int value_len) {
    std::vector<Item> items;
    items.reserve(static_cast<std::size_t>(count));
    std::uniform_int_distribution<int> key_dist(0, distinct_keys - 1);
    std::uniform_int_distribution<int> vlen_dist(0, value_len);
    for (std::uint64_t i = 0; i < count; ++i) {
        Item item;
        item.key.push_back(static_cast<std::uint8_t>(key_dist(rng)));
        const int vl = vlen_dist(rng);
        item.value.resize(static_cast<std::size_t>(vl));
        for (int j = 0; j < vl; ++j) {
            item.value[static_cast<std::size_t>(j)] =
                static_cast<std::uint8_t>(rng() & 0xffu);
        }
        items.push_back(std::move(item));
    }
    return items;
}

void test_zero_and_empty() {
    // Zero streams.
    {
        std::vector<FrameBufferStream> streams;
        std::span<FrameBufferStream> span_streams{streams};
        CollectSink sink;
        MergeStats stats;
        const std::uint64_t n = merge_kway(span_streams, sink,
                                          LexicographicKeyCompare{}, &stats);
        CHECK_EQ(n, 0ULL);
        CHECK(sink.out.empty());
        CHECK_EQ(stats.stream_count, 0u);
    }
    // Many fully empty streams.
    {
        Corpus corpus;
        corpus.blobs.resize(32);
        corpus.expected.clear();
        corpus.total = 0;
        auto actual = run_kway(corpus);
        CHECK(actual.empty());
    }
}

void test_single_stream() {
    std::vector<std::vector<Item>> streams(1);
    streams[0] = {
        {bytes_of("a"), bytes_of("v0")},
        {bytes_of("a"), bytes_of("v1")},
        {bytes_of("b"), bytes_of("v2")},
        {bytes_of("b"), bytes_of("v3")},
        {bytes_of("c"), bytes_of("v4")},
    };
    Corpus corpus = build_corpus(1, streams);
    auto actual = run_kway(corpus);
    CHECK_EQ(actual.size(), 5u);
    const char* values[] = {"v0", "v1", "v2", "v3", "v4"};
    for (std::size_t i = 0; i < 5; ++i) {
        CHECK_EQ(string_of(actual[i].value), std::string(values[i]));
        CHECK_EQ(actual[i].src, 0u);
    }
}

void test_handcrafted_stability() {
    std::vector<std::vector<Item>> streams(4);
    streams[0] = {
        {bytes_of("a"), bytes_of("s0-first")},
        {bytes_of("a"), bytes_of("s0-second")},
    };
    streams[1] = {
        {bytes_of("a"), bytes_of("s1-a")},
        {bytes_of("b"), bytes_of("s1-b")},
    };
    streams[2] = {
        {bytes_of("a"), bytes_of("s2-a")},
    };
    streams[3] = {
        {bytes_of("b"), bytes_of("s3-b")},
    };
    Corpus corpus = build_corpus(4, streams);
    auto actual = run_kway(corpus);
    const std::vector<std::string> want = {
        "s0-first", "s0-second", "s1-a", "s2-a", "s1-b", "s3-b"};
    CHECK_EQ(actual.size(), want.size());
    for (std::size_t i = 0; i < want.size() && i < actual.size(); ++i) {
        CHECK_EQ(string_of(actual[i].value), want[i]);
        if (string_of(actual[i].value) != want[i]) {
            std::fprintf(stderr, "stability order at %zu got '%s'\n", i,
                         string_of(actual[i].value).c_str());
        }
    }
}

void test_random_property_matrix() {
    std::mt19937_64 rng(0xC0FFEE123456789ULL);
    const int ks[] = {2, 3, 4, 5, 7, 8, 9, 16, 33, 64, 129};
    for (int k : ks) {
        std::vector<std::vector<Item>> streams(k);
        std::uniform_int_distribution<std::uint64_t> count_dist(0, 400);
        for (int s = 0; s < k; ++s) {
            // Bias toward tiny/empty streams to exercise skew.
            std::uint64_t n = count_dist(rng);
            if (rng() % 3 == 0) n = rng() % 4;  // many empty/single
            streams[s] = random_items(rng, n, 6, 12, 8);
        }
        Corpus corpus = build_corpus(k, streams);
        MergeStats stats;
        auto actual = run_kway(corpus, &stats);
        verify_matches_expected(actual, corpus.expected, "random-matrix");
        CHECK_EQ(stats.records_emitted, corpus.total);
        if (k >= 2) {
            CHECK_EQ(stats.streak_shortcuts + stats.heap_settles, corpus.total);
        }
    }
}

void test_prompt_skew_workload() {
    std::mt19937_64 rng(777);
    const int k = 512;
    std::vector<std::vector<Item>> streams(k);
    std::uint64_t total_target = 30000;
    // Stream 0 is the long dominant shard; the rest are empty/single/long.
    streams[0] = duplicate_heavy_items(rng, total_target * 60 / 100, 4, 24);
    for (int s = 1; s < k; ++s) {
        const double r = std::uniform_real_distribution<double>(0.0, 1.0)(rng);
        if (r < 0.50) continue;  // EOF empty path
        if (r < 0.85) {
            streams[s] = duplicate_heavy_items(rng, 1, 4, 24);  // single record
        } else {
            streams[s] = duplicate_heavy_items(rng, 1 + rng() % 2000, 4, 24);
        }
    }
    Corpus corpus = build_corpus(k, streams);
    MergeStats stats;
    auto actual = run_kway(corpus, &stats);
    verify_matches_expected(actual, corpus.expected, "prompt-skew");
    CHECK_EQ(stats.records_emitted, corpus.total);
    // The streak fast path must dominate a duplicate-heavy skewed workload.
    CHECK(stats.streak_shortcuts > stats.heap_settles * 2);
}

// Full brute-force reference check at thousand-stream scale with the exact
// prompt shape (many empty/single paths + a dominant duplicate-heavy shard).
void test_thousand_stream_reference() {
    std::mt19937_64 rng(20261209);
    const int k = 1024;
    const std::uint64_t total_target = 120000;
    std::vector<std::vector<Item>> streams(k);
    streams[0] = duplicate_heavy_items(rng, total_target * 60 / 100, 16, 16);
    for (int s = 1; s < k; ++s) {
        const double r = std::uniform_real_distribution<double>(0.0, 1.0)(rng);
        if (r < 0.50) continue;
        if (r < 0.85) {
            streams[s] = duplicate_heavy_items(rng, 1, 16, 16);
        } else {
            streams[s] = duplicate_heavy_items(rng, 1 + rng() % 500, 16, 16);
        }
    }
    Corpus corpus = build_corpus(k, streams);
    MergeStats stats;
    auto actual = run_kway(corpus, &stats);
    verify_matches_expected(actual, corpus.expected, "k1024-reference");
    CHECK_EQ(stats.records_emitted, corpus.total);
    CHECK_EQ(stats.stream_count, static_cast<std::uint32_t>(k));
    CHECK(stats.streak_shortcuts + stats.heap_settles == corpus.total);
}

void test_fold_callback() {
    std::mt19937_64 rng(4242);
    const int k = 7;
    std::vector<std::vector<Item>> streams(k);
    for (int s = 0; s < k; ++s) {
        streams[s] = random_items(rng, 500, 5, 4, 8);
        for (auto& item : streams[s]) {
            item.value = u64le_bytes(rng() % 1000);
        }
    }
    Corpus corpus = build_corpus(k, streams);

    std::map<std::string, std::uint64_t> aggregated;
    std::uint64_t starts = 0, continues = 0, seen = 0;
    auto fold = [&](const KeyRef& key, const RecordView& record,
                    std::uint32_t /*source*/, FoldPhase phase) {
        ++seen;
        if (phase == FoldPhase::GroupStart) ++starts;
        else ++continues;
        std::uint64_t weight = 0;
        if (record.value.size >= 8) weight = load_u64le(record.value.data);
        aggregated[string_of(to_vector(key.view()))] += weight;
    };

    std::vector<FrameBufferStream> fstreams;
    for (auto& blob : corpus.blobs) {
        fstreams.emplace_back(ByteView{blob.data(), blob.size()});
    }
    std::span<FrameBufferStream> span_streams{fstreams};
    const std::uint64_t n = merge_kway_fold(span_streams, fold);
    CHECK_EQ(n, corpus.total);
    CHECK_EQ(seen, corpus.total);
    CHECK_EQ(starts + continues, corpus.total);

    std::map<std::string, std::uint64_t> expected_agg;
    std::uint64_t distinct_keys = 0;
    for (const RefRec& rec : corpus.expected) {
        std::uint64_t weight = rec.value.size() >= 8 ? load_u64le(rec.value.data()) : 0;
        auto key = string_of(rec.key);
        if (expected_agg[key] == 0 && weight != 0) ++distinct_keys;  // rough
        expected_agg[key] += weight;
    }
    CHECK_EQ(aggregated.size(), expected_agg.size());
    for (const auto& [key, value] : expected_agg) {
        auto it = aggregated.find(key);
        CHECK(it != aggregated.end());
        if (it != aggregated.end()) CHECK_EQ(it->second, value);
    }
    CHECK_EQ(starts, expected_agg.size());
    (void)distinct_keys;
}

struct ReverseLexCompare {
    int operator()(const KeyRef& a, const KeyRef& b) const noexcept {
        return -compare_key_ref(a, b);
    }
};

void test_custom_comparator() {
    std::mt19937_64 rng(99);
    const int k = 6;
    std::vector<std::vector<Item>> streams(k);
    for (int s = 0; s < k; ++s) {
        streams[s] = random_items(rng, 300, 4, 6, 4);
    }
    // Streams must be ordered by the SAME comparator used at merge time.
    Corpus corpus = build_corpus_custom(k, streams, ReverseLexCompare{});

    std::vector<FrameBufferStream> fstreams;
    for (auto& blob : corpus.blobs) {
        fstreams.emplace_back(ByteView{blob.data(), blob.size()});
    }
    std::span<FrameBufferStream> span_streams{fstreams};
    CollectSink sink;
    merge_kway(span_streams, sink, ReverseLexCompare{});
    verify_matches_expected(sink.out, corpus.expected, "reverse-compare");
}

void test_file_stream_and_small_buffer() {
    const std::string dir = ".";
    std::vector<std::string> paths;
    std::vector<std::vector<Item>> streams(3);
    streams[0] = {{bytes_of("file-key-0001"), bytes_of("payload-aaaaaaaa")},
                  {bytes_of("file-key-0002"), bytes_of("payload-bbbbbbbb")}};
    streams[1] = {{bytes_of("file-key-0001"), bytes_of("payload-cccccccc")}};
    streams[2] = {{bytes_of("file-key-0003"), bytes_of("payload-dddddddd")},
                  {bytes_of("file-key-0003"), bytes_of("payload-eeeeeeee")}};
    Corpus corpus = build_corpus(3, streams);

    for (std::size_t i = 0; i < corpus.blobs.size(); ++i) {
        const std::string path = dir + "/gsb_test_file_" + std::to_string(i) + ".bin";
        paths.push_back(path);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        CHECK(out.good());
        out.write(reinterpret_cast<const char*>(corpus.blobs[i].data()),
                  static_cast<std::streamsize>(corpus.blobs[i].size()));
    }
    {
        std::vector<FileFrameStream> files;
        for (const auto& path : paths) {
            files.emplace_back(path, 16);  // tiny block forces compaction/growth
        }
        std::span<FileFrameStream> span_files{files};
        CollectSink sink;
        const std::uint64_t n = merge_kway(span_files, sink);
        CHECK_EQ(n, corpus.total);
        verify_matches_expected(sink.out, corpus.expected, "file-stream");
    }
    for (const auto& path : paths) {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
}

void test_pairwise_baseline_matches() {
    std::mt19937_64 rng(31337);
    const int k = 24;
    std::vector<std::vector<Item>> streams(k);
    for (int s = 0; s < k; ++s) {
        streams[s] = random_items(rng, 200, 5, 10, 6);
    }
    Corpus corpus = build_corpus(k, streams);

    std::vector<ByteView> views;
    for (auto& blob : corpus.blobs) views.emplace_back(blob.data(), blob.size());
    std::span<const ByteView> span_views{views};
    std::vector<std::uint8_t> merged = pairwise::chain_merge_frames(span_views);
    CHECK_EQ(pairwise::count_frames(ByteView{merged.data(), merged.size()}),
             corpus.total);

    FrameBufferStream reader(ByteView{merged.data(), merged.size()});
    CollectSink sink;
    RecordView record;
    while (reader.pull(record)) {
        sink.on_record(record, 0);
    }
    // The chain's left-tie policy yields the same (key, source-index) order.
    std::vector<OutRec> chained;
    for (const auto& o : sink.out) chained.push_back(o);
    // Source ids are lost in the chain blob, so compare key/value sequence only.
    CHECK_EQ(chained.size(), corpus.expected.size());
    for (std::size_t i = 0; i < chained.size() && i < corpus.expected.size(); ++i) {
        CHECK(chained[i].key == corpus.expected[i].key);
        CHECK(chained[i].value == corpus.expected[i].value);
    }
}

}  // namespace

int main() {
    test_zero_and_empty();
    test_single_stream();
    test_handcrafted_stability();
    test_random_property_matrix();
    test_prompt_skew_workload();
    test_thousand_stream_reference();
    test_fold_callback();
    test_custom_comparator();
    test_file_stream_and_small_buffer();
    test_pairwise_baseline_matches();

    std::printf("gsb tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
