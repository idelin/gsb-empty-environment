// Comprehensive checks for the Ion streaming decoder.
#include "ion_test_support.hpp"

#include <atomic>
#include <cstdlib>
#include <iostream>
#include <vector>

using namespace ion_test;
using ion::Event;
using ion::EventKind;
using ion::ErrorCode;
using ion::IonDecoder;
using ion::IonWorkspace;
using ion::EventSink;
using ion::FixedSymbolTable;
using ion::SymbolTable;

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                                                 \
  do {                                                                              \
    ++g_checks;                                                                     \
    if (!(cond)) {                                                                  \
      ++g_failures;                                                                \
      std::cerr << "CHECK failed: " #cond " @ " << __FILE__ << ":" << __LINE__    \
                << "\n";                                                            \
    }                                                                               \
  } while (0)

#define CHECK_EQ(a, b)                                                              \
  do {                                                                              \
    ++g_checks;                                                                     \
    auto _va = (a);                                                                 \
    auto _vb = (b);                                                                 \
    if (!(_va == _vb)) {                                                            \
      ++g_failures;                                                                \
      std::cerr << "CHECK_EQ failed: " #a " (" << _va << ") != " #b " (" << _vb  \
                << ") @ " << __FILE__ << ":" << __LINE__ << "\n";                 \
    }                                                                               \
  } while (0)

static const Rec* find_record(const TraceSink& sink, EventKind kind,
                              std::size_t occurrence = 0) {
  std::size_t seen = 0;
  for (const Rec& r : sink.records) {
    if (r.kind == kind) {
      if (seen == occurrence) return &r;
      ++seen;
    }
  }
  return nullptr;
}

static bool run_inspect(const std::vector<std::uint8_t>& input, TraceSink& sink,
                        IonWorkspace& ws, SymbolTable& sym,
                        const std::vector<std::size_t>& sizes = {}) {
  IonDecoder dec(sink, ws, sym);
  std::size_t pos = 0, pi = 0;
  while (pos < input.size()) {
    std::size_t chunk = input.size() - pos;
    if (!sizes.empty()) chunk = std::min(chunk, sizes[pi++ % sizes.size()]);
    if (!dec.feed(input.data() + pos, chunk)) return false;
    pos += chunk;
  }
  return dec.finish();
}

static void test_golden_minimal_struct() {
  const std::vector<std::uint8_t> v = {0xE0, 0x01, 0x00, 0xEA, 0xA3, 0x84, 0x61, 0x78};
  FragmentationComparison fc = compare_fragmentations(v, {7});
  std::string why;
  CHECK(outcomes_equivalent(fc.whole, fc.single, why));
  for (const auto& p : fc.primes) CHECK(outcomes_equivalent(fc.whole, p, why));
  if (!fc.whole.ok)
    std::cerr << "golden minimal error " << ion::error_code_name(fc.whole.code)
              << " off=" << fc.whole.error_offset << "\n" << fc.whole.trace << "\n";
  CHECK(fc.whole.ok);

  TraceSink ts; IonWorkspace ws; FixedSymbolTable<256, 4096> sym;
  CHECK(run_inspect(v, ts, ws, sym));
  CHECK_EQ(ts.records.size(), 8u);
  CHECK_EQ(ts.records[0].kind, EventKind::VersionMarker);
  CHECK_EQ(ts.records[0].offset, 0u);
  CHECK_EQ(ts.records[1].kind, EventKind::SymbolTableReset);
  CHECK_EQ(ts.records[2].kind, EventKind::ContainerBegin);
  CHECK_EQ(ts.records[2].type, ion::IonType::Struct);
  CHECK_EQ(ts.records[2].offset, 4u);
  CHECK_EQ(ts.records[2].end, 8u);
  const Rec* field = find_record(ts, EventKind::FieldName);
  CHECK(field != nullptr);
  CHECK_EQ(field->sid, 4u);
  CHECK_EQ(field->text, std::string("name"));
  CHECK_EQ(field->offset, 5u);
  const Rec* slice = find_record(ts, EventKind::PayloadSlice);
  CHECK(slice != nullptr);
  CHECK_EQ(slice->text, std::string("x"));
  CHECK_EQ(slice->offset, 7u);
  CHECK((slice->flags & ion::kFlagLastSlice) != 0);
  const Rec* endc = find_record(ts, EventKind::ContainerEnd);
  CHECK(endc != nullptr);
  CHECK_EQ(endc->offset, 8u);
}

static void test_golden_timestamp_decimal() {
  const std::vector<std::uint8_t> ts1 = {0x58, 0x80, 0x0F, 0xD0, 0x81, 0x81, 0x80, 0x80, 0x80};
  TraceSink a; IonWorkspace wa; FixedSymbolTable<64, 1024> sa;
  CHECK(run_inspect(ts1, a, wa, sa));
  const Rec* t = find_record(a, EventKind::TimestampValue);
  CHECK(t != nullptr);
  if (t) {
    CHECK_EQ(t->year, 2000u); CHECK_EQ(t->month, 1u); CHECK_EQ(t->day, 1u);
    CHECK_EQ(t->hour, 0u); CHECK_EQ(t->minute, 0u); CHECK_EQ(t->second, 0u);
    CHECK_EQ(t->offset_minutes, 0); CHECK_EQ(t->precision, 4u);
  }

  const std::vector<std::uint8_t> ts2 = {
      0x5A, 0x80, 0x0F, 0xE1, 0x87, 0x9A, 0x90, 0x9E, 0x84, 0xC3, 0x4C};
  TraceSink b; IonWorkspace wb; FixedSymbolTable<64, 1024> sb;
  CHECK(run_inspect(ts2, b, wb, sb));
  const Rec* t2 = find_record(b, EventKind::TimestampValue);
  CHECK(t2 != nullptr);
  if (t2) {
    CHECK_EQ(t2->year, 2017u); CHECK_EQ(t2->month, 7u); CHECK_EQ(t2->day, 26u);
    CHECK_EQ(t2->hour, 16u); CHECK_EQ(t2->minute, 30u); CHECK_EQ(t2->second, 4u);
    CHECK_EQ(t2->frac_exp, -3); CHECK_EQ(t2->text, std::string("76"));
    CHECK_EQ(t2->precision, 5u);
  }

  const std::vector<std::uint8_t> dec = {0x42, 0xC0, 0x80};
  TraceSink c; IonWorkspace wc; FixedSymbolTable<64, 1024> sc;
  CHECK(run_inspect(dec, c, wc, sc));
  const Rec* d = find_record(c, EventKind::DecimalValue);
  CHECK(d != nullptr);
  if (d) {
    CHECK_EQ(d->i64, 0);
    CHECK((d->flags & ion::kFlagNegative) != 0);
    CHECK((d->flags & ion::kFlagNegativeZero) != 0);
    CHECK_EQ(d->text, std::string("-0"));
  }

  // All three golden vectors must be fragmentation-invariant.
  for (const auto* v : {&ts1, &ts2, &dec}) {
    auto fc = compare_fragmentations(*v, {5});
    std::string why;
    CHECK(outcomes_equivalent(fc.whole, fc.single, why));
    for (const auto& p : fc.primes) CHECK(outcomes_equivalent(fc.whole, p, why));
  }
}

static void test_lst_reset_append_and_rebind() {
  IonWriter w;
  w.version_marker();
  auto lst1 = w.write_lst({"alpha", "beta"});
  w.raw(lst1);
  std::vector<std::uint8_t> body;
  IonWriter fw;
  fw.write_vu(10);
  IonWriter symv; symv.write_symbol_sid(10);
  fw.raw(symv.out);
  IonWriter struct_w; struct_w.write_container_body(10, fw.out);
  w.raw(struct_w.out);
  auto lst2 = w.write_lst({"gamma"});
  w.raw(lst2);
  std::vector<std::uint8_t> body2;
  IonWriter fw2;
  fw2.write_vu(12);
  IonWriter strv; strv.write_string("ok");
  fw2.raw(strv.out);
  IonWriter struct2; struct2.write_container_body(10, fw2.out);
  w.raw(struct2.out);
  w.version_marker();
  auto lst3 = w.write_lst({"alpha_again"});
  w.raw(lst3);
  std::vector<std::uint8_t> body3;
  IonWriter fw3;
  fw3.write_vu(10);
  IonWriter intv; intv.write_int(42);
  fw3.raw(intv.out);
  IonWriter struct3; struct3.write_container_body(10, fw3.out);
  w.raw(struct3.out);

  const auto& input = w.out;
  FragmentationComparison fc = compare_fragmentations(input, {13, 100});
  std::string why;
  CHECK(outcomes_equivalent(fc.whole, fc.single, why));
  if (!fc.whole.ok)
    std::cerr << "LST error " << ion::error_code_name(fc.whole.code)
              << " off=" << fc.whole.error_offset << "\n" << fc.whole.trace << "\n";
  CHECK(fc.whole.ok);
  for (const auto& p : fc.primes) CHECK(outcomes_equivalent(fc.whole, p, why));

  TraceSink ts; IonWorkspace ws; FixedSymbolTable<8192, 65536> sym;
  CHECK(run_inspect(input, ts, ws, sym));
  std::size_t resets = 0, declared = 0;
  for (const Rec& r : ts.records) {
    if (r.kind == EventKind::SymbolTableReset) ++resets;
    if (r.kind == EventKind::SymbolDeclared) ++declared;
  }
  CHECK_EQ(resets, 2u);
  CHECK_EQ(declared, 4u);
  std::vector<std::string> field_texts;
  for (const Rec& r : ts.records)
    if (r.kind == EventKind::FieldName && r.sid >= 10) field_texts.push_back(r.text);
  CHECK(field_texts.size() >= 3);
  CHECK_EQ(field_texts[0], std::string("alpha"));
  CHECK_EQ(field_texts[1], std::string("gamma"));
  bool saw_rebind = false;
  for (const Rec& r : ts.records)
    if (r.kind == EventKind::FieldName && r.sid == 10 && r.text == "alpha_again")
      saw_rebind = true;
  CHECK(saw_rebind);
  const Rec* sv = find_record(ts, EventKind::SymbolValue);
  CHECK(sv != nullptr);
  if (sv) CHECK_EQ(sv->text, std::string("alpha"));
}

static void test_rich_corpus_equivalence() {
  IonWriter w;
  w.version_marker();
  w.write_padding(0);
  w.write_padding(3);
  w.raw(w.write_lst({"feature_lake", "shard", "offset"}));
  w.write_padding(17);
  w.write_null();
  w.write_null(ion::IonType::Int);
  w.write_bool(true);
  w.write_bool(false);
  w.write_int(0);
  w.write_int(1);
  w.write_int(-1);
  w.write_int(1234567890123LL);
  w.write_int(-9876543210987LL);
  w.write_float64(3.25);
  w.write_decimal(-2, 123);
  w.write_decimal(6, 42);
  w.write_decimal(-10, 123456789);
  IonWriter::TsSpec ts;
  w.write_timestamp(ts);
  IonWriter::TsSpec ts2;
  ts2.year = 1999; ts2.has_month = false; ts2.has_day = false;
  ts2.has_hour_minute = false; ts2.has_second = false;
  w.write_timestamp(ts2);
  IonWriter::TsSpec ts3;
  ts3.has_fraction = true; ts3.frac_exp = -6; ts3.frac_coeff = 123456;
  ts3.frac_coeff_zero_implicit = false;
  w.write_timestamp(ts3);
  w.write_string("hello Ion \xe4\xb8\xad\xe6\x96\x87");
  w.write_symbol_sid(4);
  w.write_symbol_sid(10);
  std::vector<std::uint8_t> blob(200000);
  for (std::size_t i = 0; i < blob.size(); ++i) blob[i] = static_cast<std::uint8_t>(i * 31 + 7);
  w.write_blob(blob);
  w.write_clob("clob-payload");

  std::vector<std::uint8_t> deep;
  { IonWriter leaf; leaf.write_int(7); deep = leaf.out; }
  for (int level = 0; level < 70; ++level) {
    const int kind = level % 3; // 0 sexp, 1 list, 2 struct
    std::vector<std::uint8_t> body;
    if (kind == 2) {
      IonWriter f;
      f.write_vu(level % 2 == 0 ? 4 : 7);
      f.raw(deep);
      body = f.out;
    } else {
      body = deep; // list/sexp children are bare values
    }
    IonWriter container;
    const std::uint8_t t = static_cast<std::uint8_t>(kind == 0 ? 12 : kind == 1 ? 11 : 10);
    container.write_container_body(t, body);
    deep = container.out;
  }
  w.raw(deep);

  std::vector<std::uint8_t> ann_body;
  IonWriter af; af.write_vu(4); IonWriter as; as.write_string("annotated");
  af.raw(as.out);
  IonWriter ast; ast.write_container_body(10, af.out);
  w.raw(w.wrap_annotation({10, 4}, ast.out));

  std::string long_str(130000, 'Z');
  for (std::size_t i = 0; i < long_str.size(); i += 997)
    long_str[i] = static_cast<char>('a' + (i % 26));
  w.write_string(long_str);

  const auto& input = w.out;
  FragmentationComparison fc = compare_fragmentations(input, {3, 257});
  std::string why;
  CHECK(outcomes_equivalent(fc.whole, fc.single, why));
  if (!fc.whole.ok)
    std::cerr << "rich error " << ion::error_code_name(fc.whole.code)
              << " off=" << fc.whole.error_offset << "\n"
              << fc.whole.trace.substr(0, 1500) << "\n";
  CHECK(fc.whole.ok);
  for (const auto& p : fc.primes)
    if (!outcomes_equivalent(fc.whole, p, why)) {
      std::cerr << "prime mismatch: " << why << "\n";
      CHECK(false);
    }

  TraceSink tsink; IonWorkspace ws; FixedSymbolTable<8192, 65536> sym;
  CHECK(run_inspect(input, tsink, ws, sym));
  std::size_t begins = 0, ends = 0;
  for (const Rec& r : tsink.records) {
    if (r.kind == EventKind::ContainerBegin) ++begins;
    if (r.kind == EventKind::ContainerEnd) ++ends;
  }
  CHECK_EQ(begins, ends);
  CHECK(begins >= 72); // 70 deep + LST/list/structs etc.
}

static void test_prefix_equivalence() {
  IonWriter w;
  w.version_marker();
  w.raw(w.write_lst({"abc", "def"}));
  std::vector<std::uint8_t> body;
  IonWriter f; f.write_vu(10); IonWriter s; s.write_string("value"); f.raw(s.out);
  IonWriter st; st.write_container_body(10, f.out);
  w.raw(st.out);
  w.write_blob(std::vector<std::uint8_t>(5000, 0xAB));
  const auto& full = w.out;
  for (std::size_t cut = 0; cut <= full.size(); ++cut) {
    std::vector<std::uint8_t> prefix(full.begin(), full.begin() + cut);
    RunOutcome whole = run_with_chunks(prefix, {});
    RunOutcome single = run_with_chunks(prefix, {1});
    RunOutcome prime = run_with_chunks(prefix, prime_pattern(0x1234u + static_cast<std::uint32_t>(cut), 16));
    std::string why;
    if (!outcomes_equivalent(whole, single, why) ||
        !outcomes_equivalent(whole, prime, why)) {
      std::cerr << "prefix cut=" << cut << " why=" << why
                << " whole=" << ion::error_code_name(whole.code) << "@" << whole.error_offset
                << " single=" << ion::error_code_name(single.code) << "@" << single.error_offset
                << " prime=" << ion::error_code_name(prime.code) << "@" << prime.error_offset
                << "\n";
      CHECK(false);
      return;
    }
  }
  CHECK(true);
}

static void test_error_vectors() {
  const std::vector<std::uint8_t> vm = {0xE0, 0x01, 0x00, 0xEA};
  struct Case {
    const char* name;
    std::vector<std::uint8_t> bytes;
    ErrorCode code;
    std::uint64_t offset;
    bool check_offset;
  };
  std::vector<Case> cases;
  {
    auto b = vm; b.insert(b.end(), {0xE0, 0x01, 0x02, 0x00, 0xEA});
    cases.push_back({"bad_vm_byte", b, ErrorCode::IllegalVersionMarker, 6, true});
  }
  cases.push_back({"truncated_vm", {0xE0, 0x01, 0x00}, ErrorCode::Truncated, 3, true});
  {
    auto b = vm; b.push_back(0xFF);
    cases.push_back({"reserved_td", b, ErrorCode::InvalidTypeDescriptor, 4, true});
  }
  {
    auto b = vm; b.insert(b.end(), {0x6E, 0x00, 0x84, 0x61, 0x78});
    cases.push_back({"noncanon_len_vu", b, ErrorCode::NonCanonicalVarInt, 5, true});
  }
  {
    auto b = vm; b.insert(b.end(), {0x62, 0xFF, 0xFE});
    cases.push_back({"bad_utf8", b, ErrorCode::InvalidUtf8, 5, true});
  }
  {
    auto b = vm; b.insert(b.end(), {0xA2, 0x84, 0x61, 0x78});
    cases.push_back({"cross_boundary", b, ErrorCode::ValueCrossesBoundary, 6, true});
  }
  {
    auto b = vm; b.insert(b.end(), {0xA1, 0xE4});
    cases.push_back({"undefined_field_sid", b, ErrorCode::SymbolIdUndefined, 5, true});
  }
  {
    auto b = vm; b.insert(b.end(), {0x12});
    cases.push_back({"bad_bool_len", b, ErrorCode::InvalidBoolLength, 4, true});
  }
  {
    auto b = vm; b.insert(b.end(), {0x32, 0x01});
    cases.push_back({"bad_float_len", b, ErrorCode::InvalidFloatLength, 4, true});
  }
  {
    // Timestamp with month=13: 54 80 0F D0 8E ... (offset0, year2000, month 13=0x8D)
    // VM(0-3) 54@4 80(offset)@5 0F@6 D0(year)@7 8D(month=13)@8.
    auto b = vm; b.insert(b.end(), {0x54, 0x80, 0x0F, 0xD0, 0x8D});
    cases.push_back({"bad_timestamp_month", b, ErrorCode::InvalidTimestamp, 8, true});
  }
  {
    // E0 with wrong tail but only one bad byte position.
    auto b = vm; b.insert(b.end(), {0xE0, 0x02, 0x00, 0xEA});
    cases.push_back({"bad_vm_tail", b, ErrorCode::IllegalVersionMarker, 5, true});
  }

  // Dynamic nested-annotation case.
  {
    IonWriter w; w.version_marker();
    IonWriter sw; sw.write_string("x");
    auto inner_wrap = w.wrap_annotation({3}, sw.out);
    auto outer = w.wrap_annotation({3}, inner_wrap);
    w.raw(outer);
    cases.push_back({"nested_annotation", w.out, ErrorCode::NestedAnnotation, 0, false});
  }
  // Annotation region overflow: wrapper D2 with ann-len varint claiming 5
  // region bytes but wrapper payload only has 2 after the length byte.
  {
    auto b = vm; b.insert(b.end(), {0xD2, 0x85, 0x83, 0x83});
    cases.push_back({"ann_region_overflow", b, ErrorCode::AnnotationRegionOverflow, 4, false});
  }

  for (const Case& c : cases) {
    FragmentationComparison fc = compare_fragmentations(c.bytes, {3});
    std::string why;
    bool equiv = outcomes_equivalent(fc.whole, fc.single, why) &&
                 [&] { for (const auto& p : fc.primes) if (!outcomes_equivalent(fc.whole, p, why)) return false; return true; }();
    if (!equiv) {
      std::cerr << "case " << c.name << " fragmentation mismatch: " << why << "\n";
      CHECK(false);
      continue;
    }
    CHECK(!fc.whole.ok);
    CHECK_EQ(static_cast<int>(fc.whole.code), static_cast<int>(c.code));
    if (c.check_offset) {
      CHECK_EQ(fc.whole.error_offset, c.offset);
      CHECK_EQ(fc.single.error_offset, c.offset);
    }
    if (c.name == std::string("nested_annotation")) {
      CHECK(fc.whole.error_offset < c.bytes.size());
      CHECK_EQ(static_cast<int>(c.bytes[fc.whole.error_offset] >> 4), 0xD);
    }
    if (c.name == std::string("ann_region_overflow")) {
      // Must abort at a precise, chunk-independent position.
      CHECK(fc.whole.error_offset <= c.bytes.size());
    }
  }
}

static void test_depth_limits() {
  IonWriter w;
  w.version_marker();
  std::vector<std::uint8_t> cur;
  { IonWriter leaf; leaf.write_int(1); cur = leaf.out; }
  for (int i = 0; i < 100; ++i) {
    IonWriter c; c.write_container_body(11, cur);
    cur = c.out;
  }
  w.raw(cur);
  auto fc = compare_fragmentations(w.out, {1});
  std::string why;
  CHECK(outcomes_equivalent(fc.whole, fc.single, why));
  CHECK(fc.whole.ok);

  IonWriter w2; w2.version_marker();
  std::vector<std::uint8_t> cur2;
  { IonWriter leaf; leaf.write_int(1); cur2 = leaf.out; }
  for (int i = 0; i < 130; ++i) {
    IonWriter c; c.write_container_body(11, cur2);
    cur2 = c.out;
  }
  w2.raw(cur2);
  auto fc2 = compare_fragmentations(w2.out, {7});
  CHECK(outcomes_equivalent(fc2.whole, fc2.single, why));
  CHECK(!fc2.whole.ok);
  CHECK_EQ(static_cast<int>(fc2.whole.code), static_cast<int>(ErrorCode::DepthExceeded));
}

static void test_utf8_edges() {
  struct U { std::vector<std::uint8_t> payload; ErrorCode code; std::uint64_t off; };
  const std::vector<std::uint8_t> vm = {0xE0, 0x01, 0x00, 0xEA};
  auto make_str = [&](const std::vector<std::uint8_t>& p) {
    auto b = vm;
    IonWriter w; w.td_len(6, p.size());
    b.insert(b.end(), w.out.begin(), w.out.end());
    b.insert(b.end(), p.begin(), p.end());
    return b;
  };
  // Valid emoji U+1F600 = F0 9F 98 80.
  {
    auto b = make_str({0xF0, 0x9F, 0x98, 0x80});
    auto fc = compare_fragmentations(b, {1});
    CHECK(fc.whole.ok);
  }
  // Truncated two-byte sequence C3.
  {
    auto b = make_str({0xC3});
    RunOutcome r = run_with_chunks(b, {});
    CHECK(!r.ok); CHECK_EQ(static_cast<int>(r.code), static_cast<int>(ErrorCode::InvalidUtf8));
  }
  // Surrogate ED A0 80.
  {
    auto b = make_str({0xED, 0xA0, 0x80});
    RunOutcome r = run_with_chunks(b, {1});
    CHECK(!r.ok); CHECK_EQ(static_cast<int>(r.code), static_cast<int>(ErrorCode::InvalidUtf8));
  }
  // Overlong C0 80.
  {
    auto b = make_str({0xC0, 0x80});
    RunOutcome r = run_with_chunks(b, {5});
    CHECK(!r.ok); CHECK_EQ(static_cast<int>(r.code), static_cast<int>(ErrorCode::InvalidUtf8));
  }
  // Stray continuation 0x80 as the only payload byte -> error at payload off 5.
  {
    auto b = make_str({0x80});
    RunOutcome r = run_with_chunks(b, {});
    CHECK(!r.ok); CHECK_EQ(r.error_offset, 5u);
  }
}

static void test_slice_boundaries() {
  const std::vector<std::uint8_t> vm = {0xE0, 0x01, 0x00, 0xEA};
  for (std::size_t n : {0u, 1u, 4095u, 4096u, 4097u, 12288u}) {
    IonWriter w; w.version_marker(); w.write_string(std::string(n, 'q'));
    TraceSink ts; IonWorkspace ws; FixedSymbolTable<64, 1024> sym;
    CHECK(run_inspect(w.out, ts, ws, sym));
    std::vector<const Rec*> slices;
    for (const Rec& r : ts.records)
      if (r.kind == EventKind::PayloadSlice && r.type == ion::IonType::String) slices.push_back(&r);
    const std::size_t expected = n == 0 ? 0 : (n + 4095) / 4096;
    CHECK_EQ(slices.size(), expected);
    for (std::size_t i = 0; i < slices.size(); ++i) {
      std::size_t want = std::min<std::size_t>(4096, n - i * 4096);
      CHECK_EQ(slices[i]->text.size(), want);
      bool last = (i + 1 == slices.size());
      CHECK(((slices[i]->flags & ion::kFlagLastSlice) != 0) == last);
    }
    auto fc = compare_fragmentations(w.out, {1});
    std::string why;
    CHECK(outcomes_equivalent(fc.whole, fc.single, why));
    for (const auto& p : fc.primes) CHECK(outcomes_equivalent(fc.whole, p, why));
  }
}

static void test_import_reset_idiom() {
  IonWriter w;
  w.version_marker();
  // LST with imports:[{name:$ion_symbol_table}] then symbols:[new_name].
  auto lst = w.write_lst({"new_name"}, true);
  w.raw(lst);
  // After the reset import, new_name must be SID 10 again.
  std::vector<std::uint8_t> body;
  IonWriter f; f.write_vu(10); IonWriter s; s.write_string("v"); f.raw(s.out);
  IonWriter st; st.write_container_body(10, f.out);
  w.raw(st.out);
  auto fc = compare_fragmentations(w.out, {2});
  std::string why;
  CHECK(outcomes_equivalent(fc.whole, fc.single, why));
  if (!fc.whole.ok)
    std::cerr << "import reset error " << ion::error_code_name(fc.whole.code)
              << " off=" << fc.whole.error_offset << "\n" << fc.whole.trace << "\n";
  CHECK(fc.whole.ok);
  TraceSink ts; IonWorkspace ws; FixedSymbolTable<8192, 65536> sym;
  CHECK(run_inspect(w.out, ts, ws, sym));
  bool saw_import_reset = false, saw_new = false;
  for (const Rec& r : ts.records) {
    if (r.kind == EventKind::SymbolTableReset && r.u64 == 1) saw_import_reset = true;
    if (r.kind == EventKind::SymbolDeclared && r.sid == 10 && r.text == "new_name") saw_new = true;
  }
  CHECK(saw_import_reset);
  CHECK(saw_new);
}

static void test_reset_clears_stale_sids() {
  IonWriter w;
  w.version_marker();
  w.raw(w.write_lst({"old_symbol"})); // old_symbol -> SID 10
  std::vector<std::uint8_t> before;
  {
    IonWriter f; f.write_vu(10);
    IonWriter iv; iv.write_int(1); f.raw(iv.out);
    IonWriter st; st.write_container_body(10, f.out);
    before = st.out;
  }
  w.raw(before);
  w.version_marker(); // resets the symbol table
  std::vector<std::uint8_t> after;
  {
    IonWriter f; f.write_vu(10); // SID 10 is undefined after reset
    IonWriter iv; iv.write_int(2); f.raw(iv.out);
    IonWriter st; st.write_container_body(10, f.out); // A3 8A 21 02
    after = st.out;
  }
  w.raw(after);
  FragmentationComparison fc = compare_fragmentations(w.out, {1});
  std::string why;
  CHECK(outcomes_equivalent(fc.whole, fc.single, why));
  for (const auto& p : fc.primes) CHECK(outcomes_equivalent(fc.whole, p, why));
  CHECK(!fc.whole.ok);
  CHECK_EQ(static_cast<int>(fc.whole.code),
           static_cast<int>(ErrorCode::SymbolIdUndefined));
  // The bad field SID VarUInt 0x8A is the second byte of the final struct.
  CHECK_EQ(fc.whole.error_offset, w.out.size() - after.size() + 1);
}

static void test_fuzz_equivalence() {
  XorShift rng(0xC0FFEEu);
  static const std::uint8_t alphabet[] = {
      0xE0, 0x01, 0x00, 0xEA, 0xA3, 0x84, 0x61, 0x78, 0xD9, 0x81, 0x83,
      0xA6, 0x87, 0xB4, 0x63, 0x66, 0x6F, 0x00, 0x03, 0x80, 0x81, 0xFF,
      0x42, 0xC0, 0x58, 0x0F, 0xD0, 0x62, 0xFF, 0xA2, 0x6E};
  for (int iter = 0; iter < 3000; ++iter) {
    std::size_t len = rng.next() % 160;
    std::vector<std::uint8_t> input(len);
    for (auto& x : input) x = alphabet[rng.next() % (sizeof(alphabet))];
    RunOutcome whole = run_with_chunks(input, {});
    RunOutcome single = run_with_chunks(input, {1});
    RunOutcome prime = run_with_chunks(input, prime_pattern(iter + 1, 24));
    std::string why;
    if (!outcomes_equivalent(whole, single, why) ||
        !outcomes_equivalent(whole, prime, why)) {
      std::cerr << "fuzz iter=" << iter << " len=" << len << " why=" << why << "\n";
      std::cerr << "whole " << ion::error_code_name(whole.code) << "@" << whole.error_offset
                << " single " << ion::error_code_name(single.code) << "@" << single.error_offset
                << " prime " << ion::error_code_name(prime.code) << "@" << prime.error_offset
                << "\n";
      CHECK(false);
      return;
    }
  }
  CHECK(true);
}

int main(int argc, char** argv) {
  test_golden_minimal_struct();
  test_golden_timestamp_decimal();
  test_lst_reset_append_and_rebind();
  test_rich_corpus_equivalence();
  test_prefix_equivalence();
  test_error_vectors();
  test_depth_limits();
  test_utf8_edges();
  test_slice_boundaries();
  test_import_reset_idiom();
  test_reset_clears_stale_sids();
  test_fuzz_equivalence();
  std::cout << "ion_tests: " << g_checks << " checks, " << g_failures << " failures\n";
  return g_failures == 0 ? 0 : 1;
}
