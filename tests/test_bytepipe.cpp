// Correctness and chunk-equivalence tests for bytepipe.
// Builds with CMake target bytepipe_tests; no third-party dependencies.

#include "bytepipe/bytepipe.hpp"
#include "bytepipe/bytepipe_c.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

using namespace bytepipe;

namespace {

int g_failures = 0;
int g_checks = 0;

// Builds a byte vector from a braced list without commas at the top level of
// a CHECK(...) macro argument.
template <class... Args>
std::vector<std::uint8_t> mkvec(Args... args) {
  return std::vector<std::uint8_t>{static_cast<std::uint8_t>(args)...};
}

#define CHECK(cond)                                                            \
  do {                                                                         \
    ++g_checks;                                                                \
    if (!(cond)) {                                                             \
      ++g_failures;                                                           \
      std::fprintf(stderr, "CHECK failed %s:%d: %s\n", __FILE__, __LINE__,      \
                   #cond);                                                    \
    }                                                                          \
  } while (0)

#define CHECK_EQ(a, b)                                                         \
  do {                                                                         \
    ++g_checks;                                                                \
    auto _va = (a);                                                            \
    auto _vb = (b);                                                            \
    if (!(_va == _vb)) {                                                       \
      ++g_failures;                                                           \
      std::fprintf(stderr, "CHECK_EQ failed %s:%d: %s != %s (%llu != %llu)\n", \
                   __FILE__, __LINE__, #a, #b,                                \
                   static_cast<unsigned long long>(_va),                      \
                   static_cast<unsigned long long>(_vb));                      \
    }                                                                          \
  } while (0)

std::string to_hex(const std::vector<std::uint8_t>& v) {
  static const char* h = "0123456789abcdef";
  std::string s;
  for (std::uint8_t b : v) {
    s.push_back(h[b >> 4]);
    s.push_back(h[b & 0xF]);
    s.push_back(' ');
  }
  return s;
}

std::vector<std::vector<std::uint8_t>> collect_optimized(
    const std::vector<std::uint8_t>& input, const Options& opt,
    std::size_t chunk_size, std::uint64_t seed) {
  std::vector<std::vector<std::uint8_t>> out;
  ByteStreamPreprocessor proc(opt);
  std::size_t pos = 0;
  std::uint64_t rng = seed ? seed : 1;
  auto next_rand = [&]() {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return rng;
  };
  auto sink = [&](ByteSpan r) {
    out.emplace_back(r.data, r.data + r.size);
  };
  while (pos < input.size()) {
    std::size_t take;
    if (chunk_size == 0) {
      take = input.size() - pos; // one shot
    } else if (chunk_size == 999999) {
      take = 1 + next_rand() % 16; // random tiny cuts
      if (take > input.size() - pos) take = input.size() - pos;
    } else {
      take = std::min(chunk_size, input.size() - pos);
    }
    proc.feed(input.data() + pos, take, sink);
    pos += take;
  }
  proc.finish(sink);
  return out;
}

std::vector<std::vector<std::uint8_t>> collect_scalar_chunked(
    const std::vector<std::uint8_t>& input, const Options& opt,
    std::size_t chunk_size) {
  std::vector<std::vector<std::uint8_t>> out;
  ScalarPreprocessor proc(opt);
  auto sink = [&](ByteSpan r) {
    out.emplace_back(r.data, r.data + r.size);
  };
  for (std::size_t pos = 0; pos < input.size();) {
    std::size_t take = chunk_size == 0
                           ? input.size() - pos
                           : std::min(chunk_size, input.size() - pos);
    proc.feed(input.data() + pos, take, sink);
    pos += take;
  }
  proc.finish(sink);
  return out;
}

bool records_equal(const std::vector<std::vector<std::uint8_t>>& a,
                   const std::vector<std::vector<std::uint8_t>>& b) {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (a[i] != b[i]) {
      std::fprintf(stderr, "record %zu differs:\n  A: %s\n  B: %s\n", i,
                   to_hex(a[i]).c_str(), to_hex(b[i]).c_str());
      return false;
    }
  }
  return true;
}

void test_basic_split() {
  const char* in = "hello\nworld\n";
  auto recs = process_all(in, std::strlen(in));
  CHECK_EQ(recs.size(), 3u);
  CHECK(recs[0] == std::vector<std::uint8_t>({'h', 'e', 'l', 'l', 'o'}));
  CHECK(recs[1] == std::vector<std::uint8_t>({'w', 'o', 'r', 'l', 'd'}));
  CHECK(recs[2].empty()); // strict split tail

  Options no_tail;
  no_tail.emit_final_empty = false;
  auto recs2 = process_all(in, std::strlen(in), no_tail);
  CHECK_EQ(recs2.size(), 2u);

  const char* no_nl = "abc";
  auto recs3 = process_all(no_nl, 3);
  CHECK_EQ(recs3.size(), 1u);
  CHECK(recs3[0] == std::vector<std::uint8_t>({'a', 'b', 'c'}));

  Options line = no_tail;
  auto recs4 = process_all(no_nl, 3, line);
  CHECK_EQ(recs4.size(), 1u); // non-empty tail always delivered

  auto empty_in = process_all("", 0);
  CHECK_EQ(empty_in.size(), 1u);
  CHECK(empty_in[0].empty());
  auto empty_line = process_all("", 0, line);
  CHECK_EQ(empty_line.size(), 0u);
}

void test_consecutive_empty_and_zero_payload() {
  const std::uint8_t in[] = {'\n', '\n', '\n'};
  auto recs = process_all(in, sizeof(in));
  CHECK_EQ(recs.size(), 4u);
  for (auto& r : recs) CHECK(r.empty());

  const std::uint8_t in2[] = {'a', '\n', '\n', 'b', '\n'};
  auto recs2 = process_all(in2, sizeof(in2));
  CHECK_EQ(recs2.size(), 4u);
  CHECK(recs2[0] == mkvec('a'));
  CHECK(recs2[1].empty());
  CHECK(recs2[2] == mkvec('b'));
  CHECK(recs2[3].empty());

  // A CRLF-only record is a zero-byte cleaned payload.
  const std::uint8_t in3[] = {'\r', '\n', '\r', '\n'};
  auto recs3 = process_all(in3, sizeof(in3));
  CHECK_EQ(recs3.size(), 3u);
  for (auto& r : recs3) CHECK(r.empty());
}

void test_crlf() {
  const std::uint8_t in[] = {'a', 'b', '\r', '\n', 'c', '\r', '\n', '\r'};
  auto recs = process_all(in, sizeof(in));
  CHECK_EQ(recs.size(), 3u);
  CHECK(recs[0] == mkvec('a', 'b'));
  CHECK(recs[1] == mkvec('c'));
  // trailing lone CR is preserved in the final tail
  CHECK(recs[2] == mkvec('\r'));

  Options no_crlf;
  no_crlf.strip_crlf = false;
  auto recs2 = process_all(in, sizeof(in), no_crlf);
  CHECK(recs2[0] == mkvec('a', 'b', '\r'));
  CHECK(recs2[1] == mkvec('c', '\r'));
}

void test_backslash_escapes() {
  const char* in = R"(\n\r\t\\\"\0\x41\u00e9\u4e2d\U0001F600)";
  auto recs = process_all(in, std::strlen(in));
  CHECK_EQ(recs.size(), 1u);
  const auto& r = recs[0];
  // 0A 0D 09 5C 22 00 41 C3 A9 E4 B8 AD F0 9F 98 80
  const std::uint8_t expected[] = {
      0x0A, 0x0D, 0x09, 0x5C, 0x22, 0x00, 0x41,
      0xC3, 0xA9,                         // e-acute
      0xE4, 0xB8, 0xAD,                   // zhong
      0xF0, 0x9F, 0x98, 0x80};            // 😀
  CHECK(r == std::vector<std::uint8_t>(expected, expected + sizeof(expected)));

  // Unknown escape strips the backslash and reprocesses the next byte through
  // UTF-8 cleaning, so "\é" stays valid.
  const std::uint8_t bad[] = {'\\', 0xC3, 0xA9, '\n'};
  auto recs2 = process_all(bad, sizeof(bad));
  CHECK_EQ(recs2.size(), 2u);
  CHECK(recs2[0] == mkvec(0xC3, 0xA9));

  // Lone surrogate escape -> one U+FFFD.
  const char* sur = R"(\uD800)";
  auto recs3 = process_all(sur, std::strlen(sur));
  CHECK(recs3[0] == mkvec(0xEF, 0xBF, 0xBD));

  // Malformed/truncated escapes at record end.
  const char* trunc[] = {R"(\x4)", R"(\x)", R"(\u12)", R"(\u)", R"(\)"};
  // escape cases: \x4->0x04, \x->empty, \u12->FFFD, \u->empty, dangling slash preserved
  struct Expect {
    const char* s;
    std::vector<std::uint8_t> want;
  };
  const Expect cases[] = {
      {R"(\x4)", {0x04}},
      {R"(\x)", {}},
      {R"(\u12)", {0xEF, 0xBF, 0xBD}},
      {R"(\u)", {}},
      {R"(\)", {0x5C}},
      {R"(\x4G)", {0x04, 'G'}},
      {R"(\xG)", {'G'}},
  };
  for (const auto& c : cases) {
    auto rs = process_all(c.s, std::strlen(c.s));
    CHECK_EQ(rs.size(), 1u);
    if (rs[0] != c.want) {
      std::fprintf(stderr, "escape case %s got %s want %s\n", c.s,
                   to_hex(rs[0]).c_str(), to_hex(c.want).c_str());
      CHECK(false);
    }
  }
  (void)trunc;
}

void test_degenerate_escape_string() {
  // Fully-escaped degenerate record: every byte participates in an escape.
  const char* deg = R"(\n\r\t\\\"\x00\xFF?\u0000\U00000041\\\\\\)";
  auto whole = process_all(deg, std::strlen(deg));
  // Compare every chunking strategy against the one-shot result.
  std::vector<std::uint8_t> input(deg, deg + std::strlen(deg));
  for (std::size_t cs : {1u, 2u, 3u, 5u, 8u, 16u, 64u, 0u, 999999u}) {
    auto chunked = collect_optimized(input, Options{}, cs, 12345 + cs);
    CHECK(records_equal(whole, chunked));
    auto scalar = collect_scalar_chunked(input, Options{}, cs == 999999 ? 1 : cs);
    CHECK(records_equal(whole, scalar));
  }
}

void test_utf8_sanitize() {
  const std::uint8_t valid[] = {0xE4, 0xB8, 0xAD, 0xE6, 0x96, 0x87,
                                0xF0, 0x9F, 0x98, 0x80};
  auto recs = process_all(valid, sizeof(valid));
  CHECK(recs[0] == std::vector<std::uint8_t>(valid, valid + sizeof(valid)));

  const std::uint8_t invalid[] = {0xFF, 0x80, 0xC0, 0x80, 0xE4, 0xB8,
                                   0xED, 0xA0, 0x80, 0xF4, 0x90, 0x80, 0x80};
  auto recs2 = process_all(invalid, sizeof(invalid));
  const auto& r = recs2[0];
  // Count replacement sequences: FF->1, 80->1, C0 80 (overlong complete
  // illegal)->1, E4 B8 truncated->2, ED A0 80 surrogate->1, F4 90 80 80
  // >max->1 => 8 replacements = 24 bytes.
  std::size_t count = 0;
  for (std::size_t i = 0; i + 2 < r.size(); ++i) {
    if (r[i] == 0xEF && r[i + 1] == 0xBF && r[i + 2] == 0xBD) ++count;
  }
  CHECK_EQ(count, 8u);
  CHECK_EQ(r.size(), 24u);

  // Sanitize disabled passes bytes through.
  Options off;
  off.sanitize_utf8 = false;
  auto recs3 = process_all(invalid, sizeof(invalid), off);
  CHECK(recs3[0] == std::vector<std::uint8_t>(invalid, invalid + sizeof(invalid)));

  // Multibyte sequence split across chunks must equal one-shot.
  const std::uint8_t split_seq[] = {'x', 0xE4, 0xB8, 0xAD, 'y', '\n'};
  std::vector<std::uint8_t> input(split_seq, split_seq + sizeof(split_seq));
  auto whole = process_all(input.data(), input.size());
  for (std::size_t cs = 1; cs <= 5; ++cs) {
    auto chunked = collect_optimized(input, Options{}, cs, 777);
    CHECK(records_equal(whole, chunked));
  }
}

void test_scanner_matches_predicate() {
  std::uint64_t rng = 0x9e3779b97f4a7c15ULL;
  Options opt;
  for (int trial = 0; trial < 20000; ++trial) {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    std::size_t n = 1 + rng % 200;
    std::vector<std::uint8_t> buf(n);
    for (auto& b : buf) b = static_cast<std::uint8_t>(rng >> 33);
    std::size_t got = detail::scan_special(buf.data(), buf.size(), opt);
    std::size_t want = n;
    for (std::size_t i = 0; i < n; ++i) {
      if (ParserCore::special_byte(opt, buf[i])) {
        want = i;
        break;
      }
    }
    if (got != want) {
      CHECK(false);
      std::fprintf(stderr, "scanner mismatch trial %d n=%zu got=%zu want=%zu\n",
                   trial, n, got, want);
      break;
    }
  }
  CHECK(true);

  // Disabling stages shrinks the special set.
  Options minimal;
  minimal.strip_crlf = false;
  minimal.unescape_backslash = false;
  minimal.sanitize_utf8 = false;
  const std::uint8_t buf[] = {'a', '\r', '\\', 0xC3, '\n', 'b'};
  CHECK_EQ(detail::scan_special(buf, sizeof(buf), minimal), 4u); // only LF

  // Regression: with UTF-8 scanning disabled the word-path mask must still
  // report ASCII delimiter/CR/backslash hits (equality masks share high lanes).
  Options scan_configs[] = {
      Options{}, minimal,
      [] { Options o; o.unescape_backslash = false; return o; }(),
      [] { Options o; o.strip_crlf = false; o.sanitize_utf8 = false; return o; }()};
  std::uint64_t rng2 = 0x123456789abcdef0ULL;
  for (const Options& cfg : scan_configs) {
    for (int trial = 0; trial < 3000; ++trial) {
      rng2 ^= rng2 << 13;
      rng2 ^= rng2 >> 7;
      rng2 ^= rng2 << 17;
      std::size_t n = 1 + rng2 % 320;
      std::vector<std::uint8_t> b(n);
      for (auto& x : b) x = static_cast<std::uint8_t>(rng2 >> 33);
      std::size_t got = detail::scan_special(b.data(), b.size(), cfg);
      std::size_t want = n;
      for (std::size_t i = 0; i < n; ++i) {
        if (ParserCore::special_byte(cfg, b[i])) {
          want = i;
          break;
        }
      }
      if (got != want) {
        CHECK(false);
        std::fprintf(stderr,
                     "scanner cfg mismatch trial %d n=%zu got=%zu want=%zu\n",
                     trial, n, got, want);
        return;
      }
    }
  }
  CHECK(true);
}

void test_random_chunk_equivalence() {
  std::uint64_t seeds[] = {1, 42, 0xDEADBEEF, 123456789ULL, 0xCAFEBABE};
  Options configs[] = {Options{},
                       [] { Options o; o.emit_final_empty = false; return o; }(),
                       [] { Options o; o.strip_crlf = false; o.unescape_backslash = false; return o; }(),
                       [] { Options o; o.sanitize_utf8 = false; return o; }()};
  std::size_t chunk_sizes[] = {1, 2, 3, 4, 7, 8, 13, 16, 31, 64, 256, 0, 999999};

  for (std::uint64_t seed : seeds) {
    std::uint64_t rng = seed;
    for (int cfg = 0; cfg < 4; ++cfg) {
      // Build a biased random stream with all interesting byte classes.
      std::vector<std::uint8_t> input;
      const std::uint8_t pool[] = {'\n', '\r', '\\', 'n', 't', 'x', 'u', '0',
                                   'A', '4', '1', 'G', ' ', 'a', 'z', ';',
                                   '"', '\'', 0x80, 0xBF, 0xC3, 0xA9, 0xE4,
                                   0xB8, 0xAD, 0xED, 0xA0, 0x80, 0xFF, 0x00};
      std::size_t target = 4000 + rng % 4000;
      while (input.size() < target) {
        rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
        std::uint8_t b = pool[rng % (sizeof(pool) / sizeof(pool[0]))];
        input.push_back(b);
      }
      auto whole = process_all(input.data(), input.size(), configs[cfg]);
      for (std::size_t cs : chunk_sizes) {
        const std::uint64_t chunk_seed =
            seed + static_cast<std::uint64_t>(cs) * 7919ULL +
            static_cast<std::uint64_t>(cfg);
        auto opt_chunk =
            collect_optimized(input, configs[cfg], cs, chunk_seed);
        CHECK(records_equal(whole, opt_chunk));
        auto scalar_chunk = collect_scalar_chunked(
            input, configs[cfg], cs == 999999 ? 1 + (seed % 16) : cs);
        CHECK(records_equal(whole, scalar_chunk));
      }
    }
  }
}

void test_long_records_and_capacity_reuse() {
  const std::size_t kRecord = 1u << 20; // 1 MiB record
  std::vector<std::uint8_t> input;
  input.reserve(kRecord * 3 + 3);
  for (int rec = 0; rec < 3; ++rec) {
    for (std::size_t i = 0; i < kRecord; ++i)
      input.push_back(static_cast<std::uint8_t>('a' + (i % 26)));
    input.push_back('\n');
  }
  auto whole = process_all(input.data(), input.size());
  CHECK_EQ(whole.size(), 4u);
  CHECK_EQ(whole[0].size(), kRecord);

  ByteStreamPreprocessor proc;
  std::size_t seen = 0;
  proc.feed(input.data(), input.size(), [&](ByteSpan r) { seen += r.size; });
  proc.finish([&](ByteSpan) {});
  CHECK_EQ(seen, 3 * kRecord);
  CHECK(proc.output_capacity() >= kRecord);

  // Many short records: capacity stays stable after warmup (no per-record
  // heap growth).
  ByteStreamPreprocessor short_proc;
  std::vector<std::uint8_t> short_input(100000 * 12);
  for (std::size_t i = 0; i < short_input.size(); ++i)
    short_input[i] = (i % 12 == 11) ? '\n' : static_cast<std::uint8_t>('a' + (i % 26));
  std::size_t cap_after_warmup = 0;
  int records = 0;
  short_proc.feed(short_input.data(), short_input.size(), [&](ByteSpan) {
    ++records;
    if (records == 1000) cap_after_warmup = short_proc.output_capacity();
  });
  short_proc.finish([&](ByteSpan) { ++records; });
  CHECK_EQ(records, 100001); // 100000 delimiters + final empty tail
  CHECK_EQ(short_proc.output_capacity(), cap_after_warmup);
  CHECK(cap_after_warmup <= 8192);
}

void test_c_api() {
  bp_options o = bp_default_options();
  CHECK_EQ(o.delimiter, static_cast<std::uint8_t>('\n'));
  bp_processor* p = bp_create(&o);
  CHECK(p != nullptr);

  struct Ctx {
    std::vector<std::vector<std::uint8_t>> recs;
  } ctx;
  auto cb = [](void* user, const uint8_t* data, size_t len) {
    auto* c = static_cast<Ctx*>(user);
    c->recs.emplace_back(data, data + len);
  };
  const char* part1 = "hello\r\nwor";
  const char* part2 = "ld\n\\u4e2d\n";
  CHECK_EQ(bp_feed(p, part1, std::strlen(part1), cb, &ctx), 0);
  CHECK_EQ(bp_feed(p, part2, std::strlen(part2), cb, &ctx), 0);
  CHECK_EQ(bp_finish(p, cb, &ctx), 0);

  CHECK_EQ(ctx.recs.size(), 4u); // hello, world, 中, strict split tail
  CHECK(ctx.recs[0] == mkvec('h', 'e', 'l', 'l', 'o'));
  CHECK(ctx.recs[1] == mkvec('w', 'o', 'r', 'l', 'd'));
  CHECK(ctx.recs[2] == mkvec(0xE4, 0xB8, 0xAD));
  CHECK(ctx.recs[3].empty());

  bp_reset(p);
  ctx.recs.clear();
  const char* again = "a\n\n";
  bp_feed(p, again, std::strlen(again), cb, &ctx);
  bp_finish(p, cb, &ctx);
  CHECK_EQ(ctx.recs.size(), 3u); // a, empty, final empty
  bp_destroy(p);

  CHECK_EQ(bp_feed(nullptr, "x", 1, cb, &ctx), -1);
  CHECK(bp_create(nullptr) != nullptr);
  bp_processor* p2 = bp_create(nullptr);
  bp_destroy(p2);
}

void test_custom_delimiter() {
  const std::uint8_t in[] = {'a', '|', 'b', '|', '|', 'c'};
  Options opt;
  opt.delimiter = '|';
  opt.strip_crlf = false; // CRLF stripping is LF-specific
  auto recs = process_all(in, sizeof(in), opt);
  CHECK_EQ(recs.size(), 4u);
  CHECK(recs[0] == mkvec('a'));
  CHECK(recs[1] == mkvec('b'));
  CHECK(recs[2].empty());
  CHECK(recs[3] == mkvec('c'));
}

} // namespace

int main() {
  test_basic_split();
  test_consecutive_empty_and_zero_payload();
  test_crlf();
  test_backslash_escapes();
  test_degenerate_escape_string();
  test_utf8_sanitize();
  test_scanner_matches_predicate();
  test_random_chunk_equivalence();
  test_long_records_and_capacity_reuse();
  test_c_api();
  test_custom_delimiter();

  std::printf("bytepipe tests: %d checks, %d failures\n", g_checks,
              g_failures);
  return g_failures == 0 ? 0 : 1;
}
