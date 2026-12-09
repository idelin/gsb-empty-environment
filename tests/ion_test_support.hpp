// Test-only support: independent canonical Ion 1.0 binary encoder, an owning
// event trace sink, and fragmentation-equivalence runners.  Not part of the
// delivered library.
#pragma once

#include "ion_stream/ion_stream.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ostream>
#include <string>
#include <vector>

namespace ion_test {

using ion::Event;
using ion::EventKind;
using ion::ErrorCode;
using ion::IonDecoder;
using ion::IonType;
using ion::IonWorkspace;
using ion::EventSink;
using ion::FixedSymbolTable;

inline std::ostream& operator<<(std::ostream& os, ion::EventKind k) {
  return os << ion::event_kind_name(k);
}
inline std::ostream& operator<<(std::ostream& os, ion::IonType t) {
  return os << ion::ion_type_name(t);
}
inline std::ostream& operator<<(std::ostream& os, ion::ErrorCode c) {
  return os << ion::error_code_name(c);
}

// ---------------------------------------------------------------------------
// Independent encoder (test side may allocate freely).
// ---------------------------------------------------------------------------
class IonWriter {
public:
  std::vector<std::uint8_t> out;

  void u8(std::uint8_t b) { out.push_back(b); }
  void raw(const std::uint8_t* p, std::size_t n) {
    out.insert(out.end(), p, p + n);
  }
  void raw(const std::vector<std::uint8_t>& v) { raw(v.data(), v.size()); }
  void raw(const std::string& s) {
    raw(reinterpret_cast<const std::uint8_t*>(s.data()), s.size());
  }

  void version_marker() {
    static const std::uint8_t vm[4] = {0xE0, 0x01, 0x00, 0xEA};
    raw(vm, 4);
  }

  void td_len(std::uint8_t type, std::uint64_t len) {
    if (len <= 13) {
      u8(static_cast<std::uint8_t>((type << 4) | static_cast<std::uint8_t>(len)));
    } else {
      u8(static_cast<std::uint8_t>((type << 4) | 0x0E));
      write_vu(len);
    }
  }

  // Canonical VarUInt (terminator high bit on the last octet).
  void write_vu(std::uint64_t value) {
    std::uint8_t groups[10];
    int n = 0;
    do {
      groups[n++] = static_cast<std::uint8_t>(value & 0x7F);
      value >>= 7;
    } while (value != 0 && n < 10);
    for (int i = n - 1; i > 0; --i) u8(groups[i]);
    u8(static_cast<std::uint8_t>(groups[0] | 0x80));
  }

  // Canonical VarInt: sign is bit 6 of the first octet; the first magnitude
  // group carries 6 bits, later groups 7.
  void write_vi(std::int64_t value, bool force_negative_zero = false) {
    bool negative = force_negative_zero || value < 0;
    std::uint64_t mag;
    if (value < 0) {
      mag = static_cast<std::uint64_t>(-(value + 1)) + 1;
    } else {
      mag = static_cast<std::uint64_t>(value);
    }
    std::uint32_t n = 1;
    while (mag >= (1ULL << (7 * n - 1))) ++n;
    std::uint8_t g0 = static_cast<std::uint8_t>(mag >> (7 * (n - 1)));
    std::uint8_t b0 = static_cast<std::uint8_t>(
        (n == 1 ? 0x80 : 0x00) | (negative ? 0x40 : 0x00) | (g0 & 0x3F));
    u8(b0);
    for (std::uint32_t j = 1; j < n; ++j) {
      std::uint8_t gj = static_cast<std::uint8_t>((mag >> (7 * (n - 1 - j))) & 0x7F);
      u8(static_cast<std::uint8_t>((j == n - 1 ? 0x80 : 0x00) | gj));
    }
  }

  // Length-delimited sign-magnitude Int value (minimal bytes).
  void write_int(std::int64_t value, bool force_negative_zero = false) {
    if (value == 0 && !force_negative_zero) {
      td_len(2, 0);
      return;
    }
    bool negative = force_negative_zero || value < 0;
    std::uint64_t mag = value < 0 ? static_cast<std::uint64_t>(-(value + 1)) + 1
                                  : static_cast<std::uint64_t>(value);
    std::uint32_t bytes = 1;
    while (mag >= (1ULL << (8 * bytes - 1))) ++bytes;
    std::vector<std::uint8_t> payload(bytes);
    for (std::uint32_t i = 0; i < bytes; ++i) {
      payload[bytes - 1 - i] = static_cast<std::uint8_t>(mag & 0xFF);
      mag >>= 8;
    }
    if (negative) payload[0] |= 0x80;
    td_len(2, payload.size());
    raw(payload.data(), payload.size());
  }

  // Length-delimited unsigned fixed symbol id (SID 0 => zero payload).
  void write_symbol_sid(std::uint32_t sid) {
    if (sid == 0) { td_len(7, 0); return; }
    std::uint8_t tmp[4];
    int n = 0;
    std::uint32_t v = sid;
    do { tmp[n++] = static_cast<std::uint8_t>(v & 0xFF); v >>= 8; } while (v);
    td_len(7, n);
    for (int i = n - 1; i >= 0; --i) u8(tmp[i]);
  }

  void write_bool(bool value) { u8(static_cast<std::uint8_t>(0x10 | (value ? 1 : 0))); }
  void write_null(ion::IonType type = ion::IonType::Null) {
    u8(static_cast<std::uint8_t>((static_cast<std::uint8_t>(type) << 4) | 0x0F));
  }

  void write_float64(double value) {
    std::uint64_t bits;
    std::memcpy(&bits, &value, 8);
    std::uint8_t payload[8];
    for (int i = 0; i < 8; ++i) payload[i] = static_cast<std::uint8_t>((bits >> (56 - 8 * i)) & 0xFF);
    td_len(3, 8);
    raw(payload, 8);
  }

  void write_string(const std::string& s) {
    td_len(6, s.size());
    raw(s);
  }
  void write_blob(const std::vector<std::uint8_t>& data) { td_len(8, data.size()); raw(data.data(), data.size()); }
  void write_clob(const std::string& s) { td_len(9, s.size()); raw(s); }

  // Decimal = VarInt exponent followed by fixed sign-magnitude coefficient.
  void write_decimal(std::int64_t exponent, std::int64_t coefficient,
                     bool neg_coeff_zero = false) {
    std::vector<std::uint8_t> body;
    IonWriter sub;
    sub.write_vi(exponent);
    body.insert(body.end(), sub.out.begin(), sub.out.end());
    sub.out.clear();
    sub.write_int(coefficient, neg_coeff_zero);
    // write_int emits TD+payload; strip the TD by re-encoding coefficient only.
    // Instead build coefficient payload directly:
    body.clear();
    IonWriter exp_w; exp_w.write_vi(exponent);
    body.insert(body.end(), exp_w.out.begin(), exp_w.out.end());
    bool neg = neg_coeff_zero || coefficient < 0;
    std::uint64_t mag = coefficient < 0 ? static_cast<std::uint64_t>(-(coefficient + 1)) + 1
                                        : static_cast<std::uint64_t>(coefficient);
    if (coefficient == 0 && !neg_coeff_zero) {
      // positive zero coefficient is omitted per spec (zero-length Int tail)
    } else {
      std::uint32_t bytes = 1;
      while (mag >= (1ULL << (8 * bytes - 1))) ++bytes;
      std::vector<std::uint8_t> coeff(bytes);
      for (std::uint32_t i = 0; i < bytes; ++i) { coeff[bytes - 1 - i] = mag & 0xFF; mag >>= 8; }
      if (neg) coeff[0] |= 0x80;
      body.insert(body.end(), coeff.begin(), coeff.end());
    }
    td_len(4, body.size());
    raw(body.data(), body.size());
  }

  struct TsSpec {
    std::int64_t offset_minutes = 0;
    std::uint64_t year = 2000;
    bool has_month = true, has_day = true, has_hour_minute = true, has_second = true;
    std::uint64_t month = 1, day = 1, hour = 0, minute = 0, second = 0;
    bool has_fraction = false;
    std::int64_t frac_exp = 0;
    std::int64_t frac_coeff = 0;
    bool frac_coeff_zero_implicit = true;
  };

  void write_timestamp(const TsSpec& ts) {
    std::vector<std::uint8_t> body;
    IonWriter w;
    w.write_vi(ts.offset_minutes);
    body.insert(body.end(), w.out.begin(), w.out.end());
    w.out.clear(); w.write_vu(ts.year); body.insert(body.end(), w.out.begin(), w.out.end());
    auto add_vu = [&](std::uint64_t v) { IonWriter x; x.write_vu(v); body.insert(body.end(), x.out.begin(), x.out.end()); };
    if (ts.has_month) add_vu(ts.month);
    if (ts.has_day) add_vu(ts.day);
    if (ts.has_hour_minute) { add_vu(ts.hour); add_vu(ts.minute); }
    if (ts.has_second) add_vu(ts.second);
    if (ts.has_fraction) {
      IonWriter e; e.write_vi(ts.frac_exp); body.insert(body.end(), e.out.begin(), e.out.end());
      if (!ts.frac_coeff_zero_implicit) {
        std::uint64_t mag = ts.frac_coeff < 0
            ? static_cast<std::uint64_t>(-(ts.frac_coeff + 1)) + 1
            : static_cast<std::uint64_t>(ts.frac_coeff);
        std::uint32_t bytes = 1;
        while (mag >= (1ULL << (8 * bytes - 1))) ++bytes;
        for (std::uint32_t i = 0; i < bytes; ++i)
          body.push_back(static_cast<std::uint8_t>((mag >> (8 * (bytes - 1 - i))) & 0xFF));
      }
    }
    td_len(5, body.size());
    raw(body.data(), body.size());
  }

  // Build a container value from an already-encoded body.
  void write_container_body(std::uint8_t type, const std::vector<std::uint8_t>& body) {
    td_len(type, body.size());
    raw(body.data(), body.size());
  }

  // Struct field: raw VarUInt field SID followed by an encoded value.
  void write_field(std::uint32_t field_sid, const std::vector<std::uint8_t>& value_bytes) {
    write_vu(field_sid);
    raw(value_bytes.data(), value_bytes.size());
  }

  std::vector<std::uint8_t> wrap_annotation(const std::vector<std::uint32_t>& sids,
                                             const std::vector<std::uint8_t>& inner) {
    std::vector<std::uint8_t> region;
    IonWriter rw;
    for (std::uint32_t sid : sids) { rw.write_vu(sid); }
    region.insert(region.end(), rw.out.begin(), rw.out.end());
    std::vector<std::uint8_t> body;
    IonWriter lw;
    lw.write_vu(region.size());
    body.insert(body.end(), lw.out.begin(), lw.out.end());
    body.insert(body.end(), region.begin(), region.end());
    body.insert(body.end(), inner.begin(), inner.end());
    std::vector<std::uint8_t> wrapper;
    IonWriter w;
    w.td_len(13, body.size());
    wrapper.insert(wrapper.end(), w.out.begin(), w.out.end());
    wrapper.insert(wrapper.end(), body.begin(), body.end());
    return wrapper;
  }

  // Canonical local symbol table declaring the given names (appends at the
  // current SID allocator when emitted after a VM/reset in the same stream).
  std::vector<std::uint8_t> write_lst(const std::vector<std::string>& symbols,
                                      bool system_import_reset = false) {
    std::vector<std::uint8_t> struct_body;
    if (system_import_reset) {
      // imports: [ { name: $ion_symbol_table (SID 3 symbol value) } ]
      std::vector<std::uint8_t> desc;
      IonWriter d;
      d.write_vu(4); // field name "name"
      desc.insert(desc.end(), d.out.begin(), d.out.end());
      IonWriter sv; sv.write_symbol_sid(3);
      desc.insert(desc.end(), sv.out.begin(), sv.out.end());
      std::vector<std::uint8_t> desc_struct;
      IonWriter ds; ds.write_container_body(10, desc);
      std::vector<std::uint8_t> imports_list_body = ds.out;
      IonWriter il; il.write_container_body(11, imports_list_body);
      struct_body.push_back(0x86); // field SID 6 = imports (VarUInt 6 -> 0x86)
      struct_body.insert(struct_body.end(), il.out.begin(), il.out.end());
    }
    // symbols: [ "name0", ... ]
    std::vector<std::uint8_t> list_body;
    for (const std::string& name : symbols) {
      IonWriter s; s.write_string(name);
      list_body.insert(list_body.end(), s.out.begin(), s.out.end());
    }
    IonWriter list;
    list.write_container_body(11, list_body);
    struct_body.push_back(0x87); // field SID 7 = symbols
    struct_body.insert(struct_body.end(), list.out.begin(), list.out.end());
    std::vector<std::uint8_t> lst_struct;
    IonWriter st; st.write_container_body(10, struct_body);
    return wrap_annotation({3}, st.out);
  }

  void write_padding(std::uint64_t count) {
    if (count == 0) { u8(0x00); return; }
    if (count <= 13) {
      u8(static_cast<std::uint8_t>(count)); // T=0, L=count
      for (std::uint64_t i = 0; i < count; ++i) u8(0);
    } else {
      u8(0x0E);
      write_vu(count);
      for (std::uint64_t i = 0; i < count; ++i) u8(0);
    }
  }
};

// ---------------------------------------------------------------------------
// Owning trace sink.
// ---------------------------------------------------------------------------
struct Rec {
  EventKind kind = EventKind::VersionMarker;
  IonType type = IonType::Null;
  std::uint64_t offset = 0, end = 0, length = 0, u64 = 0;
  std::uint32_t sid = 0, slice_index = 0, flags = 0;
  std::int64_t i64 = 0, offset_minutes = 0, frac_exp = 0;
  double f64 = 0.0;
  std::uint32_t year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
  std::uint8_t precision = 0;
  std::string text;
};

class TraceSink : public EventSink {
public:
  std::vector<Rec> records;
  void on_event(const Event& e) override {
    Rec r;
    r.kind = e.kind;
    r.type = e.type;
    r.offset = e.offset;
    r.end = e.end;
    r.length = e.length;
    r.u64 = e.u64;
    r.sid = e.sid;
    r.slice_index = e.slice_index;
    r.flags = e.flags;
    r.i64 = e.i64;
    r.offset_minutes = e.offset_minutes;
    r.frac_exp = e.frac_exponent;
    r.f64 = e.f64;
    r.year = e.year; r.month = e.month; r.day = e.day;
    r.hour = e.hour; r.minute = e.minute; r.second = e.second;
    r.precision = e.precision;
    r.text.assign(e.text.data(), e.text.size());
    records.push_back(std::move(r));
  }
};

std::string hex_encode(const std::string& s) {
  static const char* h = "0123456789abcdef";
  std::string out;
  out.reserve(s.size() * 2);
  for (unsigned char c : s) { out.push_back(h[c >> 4]); out.push_back(h[c & 15]); }
  return out;
}

std::string rec_string(const Rec& r) {
  char buf[256];
  std::string line = ion::event_kind_name(r.kind);
  line += " off=" + std::to_string(r.offset);
  if (r.end != 0 || r.kind == EventKind::ContainerEnd)
    line += " end=" + std::to_string(r.end);
  line += " type=" + std::string(ion::ion_type_name(r.type));
  if (r.sid != 0 || r.kind == EventKind::FieldName || r.kind == EventKind::Annotation ||
      r.kind == EventKind::SymbolValue || r.kind == EventKind::SymbolDeclared)
    line += " sid=" + std::to_string(r.sid);
  if (r.length != 0) line += " len=" + std::to_string(r.length);
  if (r.kind == EventKind::PayloadSlice) {
    line += " idx=" + std::to_string(r.slice_index);
    line += " flags=" + std::to_string(r.flags);
    line += " data=" + hex_encode(r.text);
  } else if (!r.text.empty()) {
    line += " text=" + r.text;
  }
  if (r.kind == EventKind::BoolValue) line += " value=" + std::to_string(r.u64);
  if (r.kind == EventKind::IntValue || r.kind == EventKind::DecimalValue)
    line += " i64=" + std::to_string(r.i64) + " flags=" + std::to_string(r.flags);
  if (r.kind == EventKind::FloatValue) {
    std::snprintf(buf, sizeof(buf), " f64=%.17g bits=%llu", r.f64,
                  static_cast<unsigned long long>(r.u64));
    line += buf;
  }
  if (r.kind == EventKind::TimestampValue) {
    std::snprintf(buf, sizeof(buf),
                  " prec=%u offmin=%lld y=%u m=%u d=%u H=%u M=%u S=%u frexp=%lld",
                  r.precision, static_cast<long long>(r.offset_minutes), r.year, r.month,
                  r.day, r.hour, r.minute, r.second, static_cast<long long>(r.frac_exp));
    line += buf;
    if (!r.text.empty()) line += " frac=" + r.text;
  }
  if (r.kind == EventKind::VersionMarker)
    line += " major=" + std::to_string(r.u64);
  if (r.kind == EventKind::SymbolTableReset)
    line += " reason=" + std::to_string(r.u64);
  if (r.kind == EventKind::SymbolTableUpdate)
    line += " next_sid=" + std::to_string(r.sid);
  return line;
}

std::string trace_canonical(const TraceSink& sink) {
  std::string out;
  for (const Rec& r : sink.records) { out += rec_string(r); out.push_back('\n'); }
  return out;
}

struct RunOutcome {
  bool ok = false;
  ErrorCode code = ErrorCode::Ok;
  std::uint64_t error_offset = 0;
  std::string trace;
};

// Runs the decoder over `input` feeding chunks whose sizes come from `sizes`
// (cycled).  An empty sizes vector means one whole-buffer feed.
inline RunOutcome run_with_chunks(const std::vector<std::uint8_t>& input,
                                  const std::vector<std::size_t>& sizes,
                                  std::uint32_t max_sids = 8192,
                                  std::uint32_t max_text = 65536) {
  TraceSink sink;
  IonWorkspace ws;
  FixedSymbolTable<8192, 65536> sym;
  ion::IonLimits limits;
  limits.max_depth = 128;
  IonDecoder dec(sink, ws, sym, limits);

  std::size_t pos = 0;
  std::size_t pattern_index = 0;
  while (pos < input.size()) {
    std::size_t chunk = input.size() - pos;
    if (!sizes.empty()) chunk = std::min(chunk, sizes[pattern_index++ % sizes.size()]);
    if (!dec.feed(input.data() + pos, chunk)) break;
    pos += chunk;
  }
  if (dec.ok()) dec.finish();
  RunOutcome out;
  out.ok = dec.ok();
  out.code = dec.error().code;
  out.error_offset = dec.error().offset;
  out.trace = trace_canonical(sink);
  (void)max_sids; (void)max_text;
  return out;
}

// Deterministic xorshift RNG for prime chunk patterns.
struct XorShift {
  std::uint32_t state;
  explicit XorShift(std::uint32_t seed) : state(seed ? seed : 0x9E3779B9u) {}
  std::uint32_t next() {
    std::uint32_t x = state;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    state = x;
    return x;
  }
};

inline std::vector<std::size_t> prime_pattern(std::uint32_t seed, std::size_t count = 64) {
  static const std::size_t primes[] = {2, 3, 5, 7, 11, 13, 17, 19, 23, 29,
                                       31, 37, 41, 43, 47, 53, 59, 61, 67, 71,
                                       73, 79, 83, 89, 97, 101, 103, 107, 109, 113};
  XorShift rng(seed);
  std::vector<std::size_t> sizes;
  for (std::size_t i = 0; i < count; ++i)
    sizes.push_back(primes[rng.next() % (sizeof(primes) / sizeof(primes[0]))]);
  return sizes;
}

// The three canonical fragmentation modes required by the spec.
struct FragmentationComparison {
  RunOutcome whole;
  RunOutcome single;
  std::vector<RunOutcome> primes;
};

inline FragmentationComparison compare_fragmentations(const std::vector<std::uint8_t>& input,
                                                      const std::vector<std::uint32_t>& seeds = {1, 42, 12345}) {
  FragmentationComparison fc;
  fc.whole = run_with_chunks(input, {});
  fc.single = run_with_chunks(input, {1});
  for (std::uint32_t seed : seeds)
    fc.primes.push_back(run_with_chunks(input, prime_pattern(seed)));
  return fc;
}

inline bool outcomes_equivalent(const RunOutcome& a, const RunOutcome& b, std::string& why) {
  if (a.ok != b.ok) { why = "ok mismatch"; return false; }
  if (!a.ok) {
    if (a.code != b.code || a.error_offset != b.error_offset) {
      why = "error mismatch code/offset"; return false;
    }
  }
  if (a.trace != b.trace) {
    why = "trace mismatch";
    return false;
  }
  return true;
}

} // namespace ion_test
