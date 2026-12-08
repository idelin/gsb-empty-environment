#include "cbi/cbi.hpp"
#include "cbi/cbi_c.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace cbi;

namespace {

int g_failures = 0;
int g_checks = 0;

#define CBI_CHECK(cond)                                                                 \
    do {                                                                                \
        ++g_checks;                                                                     \
        if (!(cond)) {                                                                  \
            ++g_failures;                                                               \
            std::printf("CHECK FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
        }                                                                               \
    } while (0)

uint64_t splitmix64(uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

// Contiguous key storage with an offset table and KeyView array.
struct KeySet {
    std::vector<std::uint8_t> data;
    std::vector<std::uint64_t> offsets{0};
    std::vector<KeyView> views;

    void add(const void* bytes, std::size_t length) {
        const auto* p = static_cast<const std::uint8_t*>(bytes);
        const std::size_t begin = data.size();
        data.insert(data.end(), p, p + length);
        offsets.push_back(static_cast<std::uint64_t>(data.size()));
        views.push_back(KeyView{data.data() + begin, length});
    }

    void add_string(const std::string& s) { add(s.data(), s.size()); }

    void finalize_views() {
        views.clear();
        for (std::size_t i = 0; i + 1 < offsets.size(); ++i) {
            const std::size_t begin = static_cast<std::size_t>(offsets[i]);
            const std::size_t end = static_cast<std::size_t>(offsets[i + 1]);
            views.push_back(KeyView{data.data() + begin, end - begin});
        }
    }

    std::size_t size() const { return offsets.size() - 1; }
};

// Generate n unique keys of length in [min_len, max_len].  The first 8 bytes
// encode the unique index through SplitMix, so uniqueness is guaranteed even
// when the random tail contains NUL bytes.
KeySet make_random_keys(std::size_t n, std::size_t min_len, std::size_t max_len,
                        std::uint64_t seed) {
    KeySet keys;
    std::mt19937_64 rng(seed ^ 0x123456789abcdef0ULL);
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t len =
            min_len + static_cast<std::size_t>(rng() % (max_len - min_len + 1));
        std::vector<std::uint8_t> key(len, 0);
        const std::uint64_t tag = splitmix64(seed ^ static_cast<std::uint64_t>(i));
        for (unsigned b = 0; b < 8 && b < len; ++b) {
            key[b] = static_cast<std::uint8_t>((tag >> (8 * b)) & 0xFFU);
        }
        for (std::size_t b = 8; b < len; ++b) {
            key[b] = static_cast<std::uint8_t>(rng() & 0xFFU);
        }
        keys.add(key.data(), key.size());
    }
    keys.finalize_views();
    return keys;
}

void verify_bijection(const Index& index, const KeySet& keys,
                      bool verified_lookup) {
    const std::size_t n = keys.size();
    CBI_CHECK(index.size() == n);
    std::vector<std::uint8_t> seen(n, 0);
    std::vector<std::uint32_t> ids(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        const KeyView key = keys.views[i];
        const std::uint32_t id = index.map(key);
        CBI_CHECK(id < n);
        if (id < n) {
            CBI_CHECK(seen[id] == 0);
            seen[id] = 1;
        }
        ids[i] = id;
        // Mapping is stable across repeated queries.
        CBI_CHECK(index.map(key) == id);
        if (verified_lookup) {
            std::uint32_t accepted = 0;
            CBI_CHECK(index.lookup(key, &accepted));
            CBI_CHECK(accepted == id);
            CBI_CHECK(index.contains(key));
        }
    }
    std::size_t used = 0;
    for (std::uint8_t v : seen) used += v;
    CBI_CHECK(used == n);
}

void test_empty_and_single() {
    std::printf("[test] empty collection and single empty key\n");

    KeySet empty_set;  // no keys
    Index empty_index;
    BuildReport report;
    BuildStatus st = Index::build(empty_set.views, BuildConfig{}, empty_index, &report);
    CBI_CHECK(st == BuildStatus::EmptyInput);
    CBI_CHECK(!empty_index.valid());

    KeySet single;
    single.add(nullptr, 0);  // the legal empty key
    single.finalize_views();
    CBI_CHECK(single.size() == 1);

    Index index;
    st = Index::build(single.views, BuildConfig{}, index, &report);
    CBI_CHECK(st == BuildStatus::Ok);
    CBI_CHECK(index.valid());
    CBI_CHECK(index.size() == 1);
    CBI_CHECK(report.keys == 1);
    CBI_CHECK(report.mapping_bits_per_key > 0.0);

    std::uint32_t id = 999;
    CBI_CHECK(index.lookup(KeyView{nullptr, 0}, &id));
    CBI_CHECK(id == 0);
    CBI_CHECK(index.map(KeyView{nullptr, 0}) == 0);

    // Serialization round trip.
    std::vector<std::uint8_t> blob = index.blob();
    Index reloaded;
    CBI_CHECK(Index::load(std::move(blob), reloaded) == BuildStatus::Ok);
    CBI_CHECK(reloaded.map(KeyView{nullptr, 0}) == 0);
    std::uint32_t rid = 0;
    CBI_CHECK(reloaded.lookup(KeyView{nullptr, 0}, &rid));
    CBI_CHECK(rid == 0);
}

void test_duplicates_and_binary() {
    std::printf("[test] duplicate rejection and binary/NUL keys\n");

    {
        KeySet dup;
        dup.add_string("vocab-token");
        dup.add_string("vocab-token");
        dup.finalize_views();
        Index index;
        CBI_CHECK(Index::build(dup.views, BuildConfig{}, index) ==
                  BuildStatus::DuplicateKey);
    }
    {
        KeySet dup_nul;
        const char a[] = {'a', 0, 'b', 0};
        const char b[] = {'a', 0, 'b', 0};
        dup_nul.add(a, sizeof(a));
        dup_nul.add(b, sizeof(b));
        dup_nul.finalize_views();
        Index index;
        CBI_CHECK(Index::build(dup_nul.views, BuildConfig{}, index) ==
                  BuildStatus::DuplicateKey);
    }
    {
        // Distinct keys that differ only around NULs / lengths.
        KeySet distinct;
        distinct.add_string("a");
        distinct.add(std::string("a\0", 2).data(), 2);
        distinct.add(std::string("a\0\0", 3).data(), 3);
        distinct.add(std::string("\0", 1).data(), 1);
        distinct.add(std::string("\0\0", 2).data(), 2);
        distinct.finalize_views();
        Index index;
        BuildConfig cfg;
        cfg.fingerprint_bits = 16;
        CBI_CHECK(Index::build(distinct.views, cfg, index) == BuildStatus::Ok);
        verify_bijection(index, distinct, true);
    }
    {
        // Every single byte value as its own key.
        KeySet bytes;
        for (unsigned v = 0; v < 256; ++v) {
            std::uint8_t b = static_cast<std::uint8_t>(v);
            bytes.add(&b, 1);
        }
        bytes.finalize_views();
        Index index;
        CBI_CHECK(Index::build(bytes.views, BuildConfig{}, index) ==
                  BuildStatus::Ok);
        verify_bijection(index, bytes, false);
        for (unsigned v = 0; v < 256; ++v) {
            std::uint8_t b = static_cast<std::uint8_t>(v);
            CBI_CHECK(index.map(KeyView{&b, 1}) < 256);
        }
    }
}

void test_exhaustive_small_alphabet() {
    std::printf("[test] exhaustive all binary strings of length 0..2\n");
    KeySet all;
    all.add(nullptr, 0);  // empty string
    for (int a = 0; a < 256; ++a) {
        std::uint8_t b = static_cast<std::uint8_t>(a);
        all.add(&b, 1);
    }
    for (int a = 0; a < 256; ++a) {
        for (int b = 0; b < 256; ++b) {
            std::uint8_t buf[2] = {static_cast<std::uint8_t>(a),
                                   static_cast<std::uint8_t>(b)};
            all.add(buf, 2);
        }
    }
    all.finalize_views();
    CBI_CHECK(all.size() == 1 + 256 + 65536);

    Index index;
    BuildReport report;
    CBI_CHECK(Index::build(all.views, BuildConfig{}, index, &report) ==
              BuildStatus::Ok);
    verify_bijection(index, all, false);
    std::printf("    exhaustive n=%zu layers=%llu bpk=%.3f\n", all.size(),
                static_cast<unsigned long long>(report.layers),
                report.mapping_bits_per_key);
}

void test_random_bijection_roundtrip_repro() {
    std::printf("[test] random 300k bijection + roundtrip + reproducibility\n");
    KeySet keys = make_random_keys(300000, 8, 48, 0xC0FFEE1234ULL);

    BuildConfig cfg;
    cfg.seed = 0x123456789abcdef0ULL;

    Index first;
    BuildReport r1;
    CBI_CHECK(Index::build(keys.views, cfg, first, &r1) == BuildStatus::Ok);
    verify_bijection(first, keys, false);

    std::vector<std::uint32_t> original_ids(keys.size());
    for (std::size_t i = 0; i < keys.size(); ++i) {
        original_ids[i] = first.map(keys.views[i]);
    }

    // Serialize -> load -> identical ids.
    std::vector<std::uint8_t> blob = first.blob();
    const std::size_t blob_size = blob.size();
    Index reloaded;
    CBI_CHECK(Index::load(std::vector<std::uint8_t>(blob), reloaded) ==
              BuildStatus::Ok);
    CBI_CHECK(reloaded.blob().size() == blob_size);
    for (std::size_t i = 0; i < keys.size(); ++i) {
        CBI_CHECK(reloaded.map(keys.views[i]) == original_ids[i]);
    }

    // Fixed seed + identical input => byte-identical serialization.
    Index second;
    BuildReport r2;
    CBI_CHECK(Index::build(keys.views, cfg, second, &r2) == BuildStatus::Ok);
    CBI_CHECK(first.blob() == second.blob());
    CBI_CHECK(r1.serialized_bytes == r2.serialized_bytes);

    // Different seed changes the serialized layer seeds.
    BuildConfig other = cfg;
    other.seed ^= 0xFFFFFFFFFFFFFFFFULL;
    Index third;
    CBI_CHECK(Index::build(keys.views, other, third) == BuildStatus::Ok);
    CBI_CHECK(first.blob() != third.blob());

    // Space target at scale (mapping structure only).
    CBI_CHECK(r1.mapping_bits_per_key < 3.0);
    std::printf("    n=%llu layers=%llu mapping_bpk=%.4f total_bpk=%.4f\n",
                static_cast<unsigned long long>(r1.keys),
                static_cast<unsigned long long>(r1.layers),
                r1.mapping_bits_per_key, r1.total_bits_per_key);
}

void test_fingerprints() {
    std::printf("[test] compact fingerprints verify legal/reject foreign\n");
    const std::size_t n = 120000;
    KeySet keys = make_random_keys(n, 16, 16, 0xBEEF0001ULL);

    for (std::uint32_t width : {4U, 8U, 12U, 16U, 24U, 32U}) {
        BuildConfig cfg;
        cfg.fingerprint_bits = width;
        Index index;
        BuildReport report;
        CBI_CHECK(Index::build(keys.views, cfg, index, &report) == BuildStatus::Ok);
        CBI_CHECK(index.view().fingerprint_bits() == width);
        verify_bijection(index, keys, true);
        CBI_CHECK(report.total_bits_per_key > report.mapping_bits_per_key);
    }

    // Strict foreign rejection with 32-bit fingerprints on a large foreign set.
    BuildConfig cfg32;
    cfg32.fingerprint_bits = 32;
    Index index32;
    CBI_CHECK(Index::build(keys.views, cfg32, index32) == BuildStatus::Ok);

    KeySet foreign = make_random_keys(200000, 16, 16, 0xF0A16E160002ULL);
    std::size_t false_accepts = 0;
    for (const KeyView& k : foreign.views) {
        std::uint32_t id = 0;
        if (index32.lookup(k, &id)) ++false_accepts;
    }
    CBI_CHECK(false_accepts == 0);  // ~4.7e-5 chance of any collision
    std::printf("    fp32 foreign false accepts: %zu / %zu\n", false_accepts,
                foreign.size());

    // 8-bit fingerprints: rejection must still dominate statistically.
    BuildConfig cfg8;
    cfg8.fingerprint_bits = 8;
    Index index8;
    CBI_CHECK(Index::build(keys.views, cfg8, index8) == BuildStatus::Ok);
    KeySet foreign8 = make_random_keys(20000, 16, 16, 0xF0A16E160008ULL);
    std::size_t accepted8 = 0;
    for (const KeyView& k : foreign8.views) {
        std::uint32_t id = 0;
        if (index8.lookup(k, &id)) ++accepted8;
    }
    CBI_CHECK(accepted8 < foreign8.size() / 10);  // expected ~1/256
    std::printf("    fp8 foreign accepted: %zu / %zu\n", accepted8,
                foreign8.size());
}

void test_blob_validation() {
    std::printf("[test] corrupt/truncated blob rejection\n");
    KeySet keys = make_random_keys(1000, 8, 24, 0xABCDEFULL);
    Index index;
    CBI_CHECK(Index::build(keys.views, BuildConfig{}, index) == BuildStatus::Ok);
    std::vector<std::uint8_t> good = index.blob();

    Index bad1;
    std::vector<std::uint8_t> garbage(256, 0x5A);
    CBI_CHECK(Index::load(std::move(garbage), bad1) == BuildStatus::CorruptBlob);

    Index bad2;
    std::vector<std::uint8_t> truncated(good.begin(), good.end() - 128);
    CBI_CHECK(Index::load(std::move(truncated), bad2) ==
              BuildStatus::CorruptBlob);

    std::vector<std::uint8_t> flipped = good;
    flipped[9] ^= 0xFF;  // corrupt format version field
    Index bad3;
    CBI_CHECK(Index::load(std::move(flipped), bad3) == BuildStatus::CorruptBlob);

    IndexView view = IndexView::from_blob(good.data(), good.size());
    CBI_CHECK(view.valid());
    CBI_CHECK(IndexView::from_blob(good.data(), good.size() - 1).valid() == false);
    CBI_CHECK(IndexView::from_blob(nullptr, 0).valid() == false);
}

void test_gamma_and_threads() {
    std::printf("[test] gamma=2 build and concurrent read-only queries\n");
    KeySet keys = make_random_keys(200000, 10, 40, 0x6A11A2ULL);
    BuildConfig cfg;
    cfg.gamma_num = 2;
    Index index;
    BuildReport report;
    CBI_CHECK(Index::build(keys.views, cfg, index, &report) == BuildStatus::Ok);
    verify_bijection(index, keys, false);
    CBI_CHECK(report.mapping_bits_per_key < 6.0);

    const Index& shared = index;
    std::atomic<std::uint64_t> sink{0};
    auto worker = [&](unsigned thread_id) {
        std::uint64_t local = 0;
        for (std::size_t i = 0; i < keys.size(); ++i) {
            const KeyView& k = keys.views[(i + thread_id * 7919ULL) % keys.size()];
            std::uint32_t id = 0;
            if (shared.lookup(k, &id)) local += id + 1;
        }
        sink.fetch_add(local, std::memory_order_relaxed);
    };
    std::vector<std::thread> threads;
    for (unsigned t = 0; t < 4; ++t) threads.emplace_back(worker, t);
    for (auto& th : threads) th.join();
    CBI_CHECK(sink.load() > 0);
}

void test_c_api() {
    std::printf("[test] C ABI build/lookup/serialize/load\n");
    KeySet keys = make_random_keys(5000, 4, 32, 0xCA91ULL);
    std::vector<cbi_key> ckeys(keys.size());
    for (std::size_t i = 0; i < keys.size(); ++i) {
        ckeys[i].data = keys.views[i].data;
        ckeys[i].size = keys.views[i].size;
    }

    cbi_index* handle = nullptr;
    CBI_CHECK(cbi_build(ckeys.data(), keys.size(), 0x5EEDC0DEULL, 16, &handle) ==
              CBI_OK);
    CBI_CHECK(handle != nullptr);
    CBI_CHECK(cbi_size(handle) == keys.size());
    CBI_CHECK(cbi_fingerprint_bits(handle) == 16);

    for (std::size_t i = 0; i < keys.size(); ++i) {
        std::uint32_t id = 0;
        CBI_CHECK(cbi_lookup(handle, &ckeys[i], &id) == 1);
        CBI_CHECK(id < keys.size());
        CBI_CHECK(cbi_map(handle, &ckeys[i]) == id);
    }

    uint8_t* buffer = nullptr;
    size_t length = 0;
    CBI_CHECK(cbi_serialize(handle, &buffer, &length) == CBI_OK);
    CBI_CHECK(buffer != nullptr && length > 0);

    cbi_index* reloaded = nullptr;
    CBI_CHECK(cbi_load(buffer, length, &reloaded) == CBI_OK);
    CBI_CHECK(reloaded != nullptr);
    std::uint32_t id = 0;
    CBI_CHECK(cbi_lookup(reloaded, &ckeys[123], &id) == 1);
    CBI_CHECK(cbi_map(reloaded, &ckeys[123]) == id);

    cbi_free_buffer(buffer);
    cbi_index_free(reloaded);
    cbi_index_free(handle);

    cbi_index* bad = nullptr;
    CBI_CHECK(cbi_build(nullptr, 0, 1, 0, &bad) == CBI_EMPTY_INPUT);
    CBI_CHECK(bad == nullptr);
}

void test_large_stress() {
    std::printf("[test] 1,000,000-key stress bijection (sanitizer-friendly)\n");
    KeySet keys = make_random_keys(1'000'000, 16, 64, 0x57A655ULL);
    BuildConfig cfg;
    cfg.fingerprint_bits = 16;
    Index index;
    BuildReport report;
    CBI_CHECK(Index::build(keys.views, cfg, index, &report) == BuildStatus::Ok);
    verify_bijection(index, keys, true);
    std::printf("    stress n=%llu layers=%llu mapping_bpk=%.3f total_bpk=%.3f\n",
                static_cast<unsigned long long>(report.keys),
                static_cast<unsigned long long>(report.layers),
                report.mapping_bits_per_key, report.total_bits_per_key);
}

}  // namespace

int main() {
    test_empty_and_single();
    test_duplicates_and_binary();
    test_exhaustive_small_alphabet();
    test_random_bijection_roundtrip_repro();
    test_fingerprints();
    test_blob_validation();
    test_gamma_and_threads();
    test_c_api();
    test_large_stress();

    std::printf("\n========================================\n");
    std::printf("cbi tests: %d checks, %d failures\n", g_checks, g_failures);
    std::printf("========================================\n");
    return g_failures == 0 ? 0 : 1;
}
