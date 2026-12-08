// bytepipe.hpp - C++17 only standard library high-throughput byte stream
// preprocessing component.
//
// Pipeline (single pass, stream/chunk friendly):
//   1. split the raw byte stream on a single-byte delimiter (default LF 0x0A),
//      with exact bytes.split(delimiter) slice semantics (consecutive and
//      zero-length records are preserved);
//   2. strip CRLF line endings (the CR immediately preceding the LF delimiter)
//      and decode/strip C-style backslash escapes;
//   3. replace illegal UTF-8 bytes and encoded lone surrogate code points with
//      U+FFFD (UTF-8: EF BF BD).
//
// Feeding the same logical stream in arbitrary chunks and calling finish()
// produces exactly the same record boundaries and output bytes as feeding the
// whole buffer once. All per-record work writes into one reusable staging
// buffer owned by the processor; no heap allocation happens per record.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

namespace bytepipe {

inline constexpr std::uint8_t kReplacementUtf8[3] = {0xEF, 0xBF, 0xBD};

// C++17 replacement for std::span<const uint8_t> in callback boundaries.
struct ByteSpan {
  const std::uint8_t* data = nullptr;
  std::size_t size = 0;

  const std::uint8_t* begin() const noexcept { return data; }
  const std::uint8_t* end() const noexcept { return data + size; }
  std::uint8_t operator[](std::size_t i) const noexcept { return data[i]; }
  bool empty() const noexcept { return size == 0; }
};

// Knobs for the pipeline. All defaults match the task specification.
struct Options {
  // Single byte used as the record delimiter. Default '\n'.
  std::uint8_t delimiter = '\n';
  // Drop a CR (0x0D) that is immediately followed by the LF delimiter,
  // i.e. normalize CRLF line endings. Only meaningful for delimiter == '\n'.
  bool strip_crlf = true;
  // Decode C-style backslash escapes (\n \r \t \\ \" \' \0 \a \b \f \v \/
  // \xHH \uXXXX \UXXXXXXXX). Malformed/truncated escapes use a lenient,
  // deterministic recovery rule (see EscapeDecoder).
  bool unescape_backslash = true;
  // Validate UTF-8 and replace malformed sequences / lone surrogates with
  // U+FFFD. When false, bytes are passed through untouched.
  bool sanitize_utf8 = true;
  // Emit the trailing segment after the final delimiter even when it is empty
  // (bytes.split semantics: N delimiters -> N+1 records). Set false for
  // line-reader semantics where a terminating newline does not create a final
  // empty record. Delimiter-adjacent empty records are always emitted.
  bool emit_final_empty = true;
};

// One reusable output staging buffer. Storage grows only when a record exceeds
// the current capacity (amortized O(1)); clear() reuses the same allocation,
// so the processing loop never allocates per record.
class ReusableBuffer {
public:
  ReusableBuffer() = default;
  explicit ReusableBuffer(std::size_t initial_capacity) {
    grow(initial_capacity);
  }

  void clear() noexcept { len_ = 0; }
  std::size_t size() const noexcept { return len_; }
  std::size_t capacity() const noexcept { return cap_; }
  const std::uint8_t* data() const noexcept { return mem_.get(); }
  std::uint8_t* data() noexcept { return mem_.get(); }
  ByteSpan span() const noexcept {
    return ByteSpan{mem_.get(), len_};
  }

  void ensure(std::size_t extra) {
    if (len_ + extra > cap_) grow(len_ + extra);
  }

  void push(std::uint8_t byte) {
    ensure(1);
    mem_[len_++] = byte;
  }

  void append(const std::uint8_t* p, std::size_t n) {
    if (n == 0) return;
    ensure(n);
    std::memcpy(mem_.get() + len_, p, n);
    len_ += n;
  }

  // Append a compile-time-constant number of bytes (lets the compiler lower
  // the copy to a couple of stores instead of a runtime-length memcpy call).
  template <std::size_t N>
  void append_fixed(const std::uint8_t* p) {
    ensure(N);
    std::memcpy(mem_.get() + len_, p, N);
    len_ += N;
  }

  void append_replacement() { append(kReplacementUtf8, 3); }

private:
  void grow(std::size_t need) {
    std::size_t next = cap_ == 0 ? 64 : cap_;
    while (next < need) next += next / 2 + 64;
    auto storage = std::make_unique<std::uint8_t[]>(next);
    if (len_ != 0) std::memcpy(storage.get(), mem_.get(), len_);
    mem_ = std::move(storage);
    cap_ = next;
  }

  std::unique_ptr<std::uint8_t[]> mem_;
  std::size_t cap_ = 0;
  std::size_t len_ = 0;
};

inline int hex_digit_value(std::uint8_t b) {
  if (b >= '0' && b <= '9') return b - '0';
  if (b >= 'a' && b <= 'f') return b - 'a' + 10;
  if (b >= 'A' && b <= 'F') return b - 'A' + 10;
  return -1;
}

// Encode a Unicode codepoint as UTF-8, replacing illegal/surrogate values with
// U+FFFD.
inline void append_utf8_codepoint(std::uint32_t cp, ReusableBuffer& out) {
  if (cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
    out.append_replacement();
    return;
  }
  std::uint8_t tmp[4];
  int n;
  if (cp < 0x80u) {
    tmp[0] = static_cast<std::uint8_t>(cp);
    n = 1;
  } else if (cp < 0x800u) {
    tmp[0] = static_cast<std::uint8_t>(0xC0u | (cp >> 6));
    tmp[1] = static_cast<std::uint8_t>(0x80u | (cp & 0x3Fu));
    n = 2;
  } else if (cp < 0x10000u) {
    tmp[0] = static_cast<std::uint8_t>(0xE0u | (cp >> 12));
    tmp[1] = static_cast<std::uint8_t>(0x80u | ((cp >> 6) & 0x3Fu));
    tmp[2] = static_cast<std::uint8_t>(0x80u | (cp & 0x3Fu));
    n = 3;
  } else {
    tmp[0] = static_cast<std::uint8_t>(0xF0u | (cp >> 18));
    tmp[1] = static_cast<std::uint8_t>(0x80u | ((cp >> 12) & 0x3Fu));
    tmp[2] = static_cast<std::uint8_t>(0x80u | ((cp >> 6) & 0x3Fu));
    tmp[3] = static_cast<std::uint8_t>(0x80u | (cp & 0x3Fu));
    n = 4;
  }
  if (n == 1) out.append_fixed<1>(tmp);
  else if (n == 2) out.append_fixed<2>(tmp);
  else if (n == 3) out.append_fixed<3>(tmp);
  else out.append_fixed<4>(tmp);
}

// Stateful C-style backslash escape decoder. Persists across chunk boundaries.
//
// The leading backslash is always consumed (stripped). Recognized escapes emit
// their decoded byte(s). For an unrecognized escape the backslash is dropped and
// the following byte is returned via `reprocess` so the normal tokenizer
// (UTF-8 validation, CR handling, ...) sees it exactly as in a one-shot pass.
// Truncated hex/unicode escapes at a record/stream end use the lenient rules
// in finish().
struct EscapeDecoder {
  enum class State : std::uint8_t { Idle, AfterSlash, HexX, HexU4, HexU8 };

  State state = State::Idle;
  std::uint32_t accum = 0;
  int digits = 0;

  void reset() noexcept {
    state = State::Idle;
    accum = 0;
    digits = 0;
  }

  bool active() const noexcept { return state != State::Idle; }

  void begin() noexcept {
    state = State::AfterSlash;
    accum = 0;
    digits = 0;
  }

  // Feeds one byte that belongs to the escape. Returns true when `b` must be
  // reprocessed by the normal tokenizer (the decoder consumed only markers and
  // did not treat `b` as escape payload).
  bool step(std::uint8_t b, ReusableBuffer& out) {
    switch (state) {
      case State::Idle:
        return false;

      case State::AfterSlash:
        switch (b) {
          case 'n':  out.push(0x0A); state = State::Idle; return false;
          case 'r':  out.push(0x0D); state = State::Idle; return false;
          case 't':  out.push(0x09); state = State::Idle; return false;
          case '\\': out.push(0x5C); state = State::Idle; return false;
          case '"':  out.push('"');  state = State::Idle; return false;
          case '\'': out.push('\''); state = State::Idle; return false;
          case '0':  out.push(0x00); state = State::Idle; return false;
          case 'a':  out.push(0x07); state = State::Idle; return false;
          case 'b':  out.push(0x08); state = State::Idle; return false;
          case 'f':  out.push(0x0C); state = State::Idle; return false;
          case 'v':  out.push(0x0B); state = State::Idle; return false;
          case '/':  out.push('/');  state = State::Idle; return false;
          case 'x':
            state = State::HexX;
            accum = 0;
            digits = 0;
            return false;
          case 'u':
            state = State::HexU4;
            accum = 0;
            digits = 0;
            return false;
          case 'U':
            state = State::HexU8;
            accum = 0;
            digits = 0;
            return false;
          default:
            // Unknown escape: strip '\' and let the normal pipeline handle b.
            state = State::Idle;
            return true;
        }

      case State::HexX: {
        int d = hex_digit_value(b);
        if (d >= 0) {
          accum = accum * 16u + static_cast<std::uint32_t>(d);
          ++digits;
          if (digits == 2) {
            out.push(static_cast<std::uint8_t>(accum));
            state = State::Idle;
          }
          return false;
        }
        if (digits == 1) out.push(static_cast<std::uint8_t>(accum));
        state = State::Idle;
        return true;
      }

      case State::HexU4:
      case State::HexU8: {
        const int need = (state == State::HexU4) ? 4 : 8;
        int d = hex_digit_value(b);
        if (d >= 0) {
          accum = accum * 16u + static_cast<std::uint32_t>(d);
          ++digits;
          if (digits == need) {
            append_utf8_codepoint(accum, out);
            state = State::Idle;
          }
          return false;
        }
        if (digits > 0) out.append_replacement();
        state = State::Idle;
        return true;
      }
    }
    return false;
  }

  // Flush an incomplete escape at a record boundary or at end of stream.
  void finish(ReusableBuffer& out) {
    switch (state) {
      case State::AfterSlash:
        // A dangling trailing backslash is a literal byte.
        out.push('\\');
        break;
      case State::HexX:
        if (digits == 1) out.push(static_cast<std::uint8_t>(accum));
        break;
      case State::HexU4:
      case State::HexU8:
        if (digits > 0) out.append_replacement();
        break;
      case State::Idle:
        break;
    }
    state = State::Idle;
  }
};

// Stateful UTF-8 cleaner. A structurally complete but illegal codepoint
// (overlong, > U+10FFFF, or D800-DFFF surrogate) yields one U+FFFD for the
// whole sequence. A structurally malformed/truncated prefix yields one
// U+FFFD per consumed byte and recovers on the offending byte. The decoder
// persists across chunk boundaries; it is only flushed at record/stream end.
struct Utf8Decoder {
  bool active = false;
  std::uint8_t need = 0;
  std::uint8_t got = 0;
  std::uint32_t cp = 0;

  void reset() noexcept {
    active = false;
    need = 0;
    got = 0;
    cp = 0;
  }

  // Feed one byte. Returns true when the caller must reprocess `b` through the
  // normal tokenizer after error recovery.
  bool step(std::uint8_t b, ReusableBuffer& out) {
    if (!active) {
      if (b < 0xC2u || b >= 0xF8u) {
        // Stray continuation (0x80-0xBF), overlong lead C0/C1, or invalid
        // lead F8-FF: replace this single byte.
        out.append_replacement();
        return false;
      }
      if (b >= 0xF0u) {
        need = 4;
        cp = static_cast<std::uint32_t>(b & 0x07u);
      } else if (b >= 0xE0u) {
        need = 3;
        cp = static_cast<std::uint32_t>(b & 0x0Fu);
      } else {
        need = 2;
        cp = static_cast<std::uint32_t>(b & 0x1Fu);
      }
      got = 0;
      active = true;
      return false;
    }

    if ((b & 0xC0u) != 0x80u) {
      // Broken sequence: one replacement per consumed prefix byte.
      out.append_replacement(); // lead
      for (std::uint8_t k = 0; k < got; ++k) out.append_replacement();
      active = false;
      return true; // reprocess the offending byte
    }

    cp = (cp << 6) | static_cast<std::uint32_t>(b & 0x3Fu);
    ++got;
    if (got + 1u < need) return false; // still collecting continuations

    const std::uint32_t min_cp = (need == 2) ? 0x80u
                               : (need == 3) ? 0x800u : 0x10000u;
    const bool surrogate = (cp >= 0xD800u && cp <= 0xDFFFu);
    if (cp < min_cp || cp > 0x10FFFFu || surrogate) {
      out.append_replacement();
    } else {
      append_utf8_codepoint(cp, out);
    }
    active = false;
    return false;
  }

  // Flush a truncated sequence at a record/stream end: one replacement per
  // consumed byte (lead plus collected continuations).
  void finish(ReusableBuffer& out) {
    if (!active) return;
    out.append_replacement();
    for (std::uint8_t k = 0; k < got; ++k) out.append_replacement();
    active = false;
  }
};

// Shared parser state and the canonical byte-at-a-time tokenizer. Both the
// scalar reference engine and the SIMD-accelerated engine route every
// non-plain byte through on_byte(), so their semantics are identical.
class ParserCore {
public:
  explicit ParserCore(Options options) : opt_(options) {
    record_.ensure(256);
  }

  const Options& options() const noexcept { return opt_; }
  ReusableBuffer& record_buffer() noexcept { return record_; }
  const ReusableBuffer& record_buffer() const noexcept { return record_; }
  std::size_t output_capacity() const noexcept { return record_.capacity(); }

  EscapeDecoder& escape_decoder() noexcept { return escape_; }
  Utf8Decoder& utf8_decoder() noexcept { return utf8_; }
  bool cr_pending() const noexcept { return cr_pending_; }
  void set_cr_pending(bool value) noexcept { cr_pending_ = value; }

  // Flush all per-record construct state when a delimiter is reached.
  void flush_at_delimiter() {
    if (cr_pending_) cr_pending_ = false; // CR of a CRLF pair is dropped
    if (escape_.active()) escape_.finish(record_);
    if (utf8_.active) utf8_.finish(record_);
  }

  void reset() noexcept {
    record_.clear();
    cr_pending_ = false;
    escape_.reset();
    utf8_.reset();
  }

  bool suspended() const noexcept {
    return cr_pending_ || escape_.active() || utf8_.active;
  }

  template <class F>
  void emit_record(F& on_record) {
    ByteSpan view = record_.span();
    on_record(view);
    record_.clear();
  }

  // Process exactly one input byte with full cross-chunk state.
  template <class F>
  void on_byte(std::uint8_t b, F& on_record) {
    if (b == opt_.delimiter) {
      if (cr_pending_) cr_pending_ = false; // CR of a CRLF pair is dropped
      if (escape_.active()) escape_.finish(record_);
      if (utf8_.active) utf8_.finish(record_);
      emit_record(on_record);
      return;
    }

    if (cr_pending_) {
      cr_pending_ = false;
      record_.push('\r'); // previous CR was not followed by the delimiter
    }

    if (escape_.active()) {
      if (!escape_.step(b, record_)) return;
      // Unknown/truncated escape asks to reprocess b through normal tokenizer.
    }

    if (utf8_.active) {
      if (!utf8_.step(b, record_)) return;
      // Recovery asks to reprocess the offending byte.
    }

    if (opt_.strip_crlf && opt_.delimiter == '\n' && b == '\r') {
      cr_pending_ = true;
      return;
    }
    if (opt_.unescape_backslash && b == '\\') {
      escape_.begin();
      return;
    }
    if (opt_.sanitize_utf8 && b >= 0x80u) {
      utf8_.step(b, record_);
      return;
    }
    record_.push(b);
  }

  // End of stream: flush cross-chunk constructs and deliver the tail record.
  template <class F>
  void finish(F& on_record) {
    if (cr_pending_) {
      cr_pending_ = false;
      record_.push('\r');
    }
    if (escape_.active()) escape_.finish(record_);
    if (utf8_.active) utf8_.finish(record_);
    if (opt_.emit_final_empty || record_.size() != 0) {
      emit_record(on_record);
    } else {
      record_.clear();
    }
  }

  // Predicate used by the fast scanner: bytes for which on_byte() performs
  // something other than a plain record_.push(b) while the core is idle.
  bool is_special(std::uint8_t b) const noexcept {
    if (b == opt_.delimiter) return true;
    if (opt_.strip_crlf && opt_.delimiter == '\n' && b == '\r') return true;
    if (opt_.unescape_backslash && b == '\\') return true;
    if (opt_.sanitize_utf8 && b >= 0x80u) return true;
    return false;
  }

  static bool special_byte(const Options& opt, std::uint8_t b) noexcept {
    if (b == opt.delimiter) return true;
    if (opt.strip_crlf && opt.delimiter == '\n' && b == '\r') return true;
    if (opt.unescape_backslash && b == '\\') return true;
    if (opt.sanitize_utf8 && b >= 0x80u) return true;
    return false;
  }

private:
  Options opt_;
  ReusableBuffer record_;
  bool cr_pending_ = false;
  EscapeDecoder escape_;
  Utf8Decoder utf8_;
};

// The literal byte-by-byte state machine: every input byte goes through
// ParserCore::on_byte(). This is the readable reference and the performance
// baseline ("逐字节状态机循环"). It is itself fully chunk-streaming.
class ScalarPreprocessor {
public:
  explicit ScalarPreprocessor(Options options = Options{}) : core_(options) {}

  const Options& options() const noexcept { return core_.options(); }
  void reset() noexcept { core_.reset(); }
  std::size_t output_capacity() const noexcept { return core_.output_capacity(); }

  template <class F>
  void feed(const void* data, std::size_t len, F&& on_record) {
    const std::uint8_t* p = static_cast<const std::uint8_t*>(data);
    F& cb = on_record;
    for (std::size_t i = 0; i < len; ++i) core_.on_byte(p[i], cb);
  }

  template <class F>
  void finish(F&& on_record) {
    F& cb = on_record;
    core_.finish(cb);
  }

  // Type-erased sink support.
  struct Sink {
    virtual ~Sink() = default;
    virtual void on_record(ByteSpan record) = 0;
  };

  void feed(const void* data, std::size_t len, Sink& sink) {
    feed(data, len, [&](ByteSpan r) { sink.on_record(r); });
  }
  void finish(Sink& sink) {
    finish([&](ByteSpan r) { sink.on_record(r); });
  }

private:
  ParserCore core_;
};

// SWAR (SIMD-within-a-register) scanner: locate the first special byte in a
// buffer using 64-bit parallel byte tests. Pure standard C++ plus a compiler
// count-trailing-zeros builtin with a portable fallback.
namespace detail {

// Decoded byte for the common two-character backslash escapes, or -1 when the
// introducer needs the full stateful decoder (x/u/U) or is unknown.
inline int simple_escape_value(std::uint8_t c) noexcept {
  switch (c) {
    case 'n': return 0x0A;
    case 'r': return 0x0D;
    case 't': return 0x09;
    case '\\': return 0x5C;
    case '"': return '"';
    case '\'': return '\'';
    case '0': return 0x00;
    case 'a': return 0x07;
    case 'b': return 0x08;
    case 'f': return 0x0C;
    case 'v': return 0x0B;
    case '/': return '/';
    default: return -1;
  }
}

inline std::uint64_t repeat_byte(std::uint8_t c) noexcept {
  return static_cast<std::uint64_t>(c) * 0x0101010101010101ULL;
}

inline std::uint64_t equal_byte_highmask(std::uint64_t word,
                                         std::uint64_t repeated) noexcept {
  const std::uint64_t x = word ^ repeated;
  return (x - 0x0101010101010101ULL) & ~x & 0x8080808080808080ULL;
}

inline unsigned ctz64(std::uint64_t x) noexcept {
#if defined(__clang__) || defined(__GNUC__)
  return static_cast<unsigned>(__builtin_ctzll(x));
#else
  unsigned n = 0;
  while ((x & 1ULL) == 0) { x >>= 1; ++n; }
  return n;
#endif
}

// Returns the offset of the first special byte in p[0..n), or n if none.
inline std::size_t scan_special(const std::uint8_t* p, std::size_t n,
                                const Options& opt) noexcept {
  const std::uint64_t high_bits = 0x8080808080808080ULL;
  const std::uint64_t delim_rep = repeat_byte(opt.delimiter);
  const std::uint64_t cr_rep = repeat_byte('\r');
  const std::uint64_t bs_rep = repeat_byte('\\');
  const bool cr_special = opt.strip_crlf && opt.delimiter == '\n';
  const bool bs_special = opt.unescape_backslash;
  const bool utf8_special = opt.sanitize_utf8;

  // Builds the high-bit-per-lane special mask for one 8-byte word. Equality
  // masks and the raw high-byte mask share the same bit positions, so the
  // high-byte term must simply be omitted when UTF-8 scanning is disabled;
  // never clear high_bits from the OR-ed result (that would erase equality
  // matches too).
  auto word_mask = [&](std::uint64_t word) noexcept -> std::uint64_t {
    std::uint64_t m = equal_byte_highmask(word, delim_rep);
    if (cr_special) m |= equal_byte_highmask(word, cr_rep);
    if (bs_special) m |= equal_byte_highmask(word, bs_rep);
    if (utf8_special) m |= word & high_bits;
    return m;
  };

  std::size_t i = 0;
  // Unroll four 8-byte words per iteration to overlap loads and ALU work.
  for (; i + 32 <= n; i += 32) {
    for (int w = 0; w < 4; ++w) {
      std::uint64_t word;
      std::memcpy(&word, p + i + static_cast<std::size_t>(w) * 8, 8);
      std::uint64_t m = word_mask(word);
      if (m != 0) {
        unsigned bit = ctz64(m);
        return i + static_cast<std::size_t>(w) * 8 + (bit >> 3);
      }
    }
  }
  for (; i + 8 <= n; i += 8) {
    std::uint64_t word;
    std::memcpy(&word, p + i, 8);
    std::uint64_t m = word_mask(word);
    if (m != 0) return i + (ctz64(m) >> 3);
  }
  for (; i < n; ++i) {
    if (ParserCore::special_byte(opt, p[i])) return i;
  }
  return n;
}

} // namespace detail

// High-throughput streaming preprocessor. Plain ASCII runs between structural
// bytes are located with SWAR parallel scans and copied with memcpy; the few
// structural/multibyte/escape bytes are dispatched to the shared canonical
// tokenizer. The public semantics are identical to ScalarPreprocessor.
class ByteStreamPreprocessor {
public:
  explicit ByteStreamPreprocessor(Options options = Options{})
      : core_(options) {
    core_.record_buffer().ensure(4096);
  }

  const Options& options() const noexcept { return core_.options(); }
  void reset() noexcept { core_.reset(); }
  std::size_t output_capacity() const noexcept { return core_.output_capacity(); }

  template <class F>
  void feed(const void* data, std::size_t len, F&& on_record) {
    const std::uint8_t* p = static_cast<const std::uint8_t*>(data);
    F& cb = on_record;
    const Options& opt = core_.options();
    std::size_t i = 0;

    // Resolve constructs suspended by the previous chunk boundary byte by
    // byte (at most a handful of bytes), then enter the accelerated loop.
    while (i < len && core_.suspended()) {
      core_.on_byte(p[i], cb);
      ++i;
    }

    while (i < len) {
      const std::size_t rel = detail::scan_special(p + i, len - i, opt);
      const std::size_t j = i + rel;
      if (j > i) core_.record_buffer().append(p + i, j - i);
      if (j == len) break;

      const std::uint8_t special = p[j];
      i = j + 1;

      if (special == opt.delimiter) {
        core_.flush_at_delimiter();
        core_.emit_record(cb);
        continue;
      }
      if (opt.strip_crlf && opt.delimiter == '\n' && special == '\r') {
        i = handle_cr(p, i, len);
        continue;
      }
      if (opt.unescape_backslash && special == '\\') {
        i = handle_escape(p, i, len);
        continue;
      }
      if (opt.sanitize_utf8 && special >= 0x80u) {
        i = handle_utf8_run(p, j, len);
        continue;
      }
      // Defensive fallback for a scanner hit that is not a known special.
      core_.record_buffer().push(special);
    }
  }

  // CR lookahead with cross-chunk persistence. `after_cr` is the cursor just
  // past the CR byte. Returns the new cursor.
  std::size_t handle_cr(const std::uint8_t* p, std::size_t after_cr,
                        std::size_t len) {
    if (after_cr < len) {
      if (p[after_cr] == core_.options().delimiter) {
        // CRLF: the pending CR is dropped by the delimiter flush path.
        core_.set_cr_pending(true);
        return after_cr; // leave the delimiter for the main loop
      }
      core_.record_buffer().push('\r'); // lone CR is payload
      return after_cr;                  // next byte flows through scanner
    }
    core_.set_cr_pending(true); // CR ends the chunk: resolve on next feed
    return after_cr;
  }

  // Tight bulk driver for a backslash escape. `after_slash` is just past the
  // backslash. Returns the cursor to resume scanning at.
  std::size_t handle_escape(const std::uint8_t* p, std::size_t after_slash,
                            std::size_t len) {
    EscapeDecoder& escape = core_.escape_decoder();
    ReusableBuffer& out = core_.record_buffer();
    const Options& opt = core_.options();
    if (after_slash >= len) {
      // Backslash is the last byte of the chunk: keep escape state for the
      // next feed's resume path.
      escape.begin();
      return after_slash;
    }
    std::uint8_t introducer = p[after_slash];
    if (introducer == opt.delimiter) {
      // Delimiter has precedence: a dangling backslash is preserved, then
      // the main loop splits on the delimiter.
      escape.begin();
      escape.finish(out);
      return after_slash;
    }
    int mapped = detail::simple_escape_value(introducer);
    if (mapped >= 0) {
      out.push(static_cast<std::uint8_t>(mapped));
      return after_slash + 1;
    }
    if (introducer != 'x' && introducer != 'u' && introducer != 'U') {
      // Unknown escape: strip the backslash and reprocess the introducer.
      return after_slash;
    }

    // Hex/unicode escapes (rare, variable length): drive the canonical decoder.
    escape.begin();
    std::size_t i = after_slash;
    while (i < len) {
      std::uint8_t b = p[i];
      if (b == opt.delimiter) {
        escape.finish(out); // truncated escape at the record boundary
        return i;           // leave the delimiter for the main loop
      }
      ++i;
      if (escape.step(b, out)) {
        --i; // unknown/malformed escape asks to reprocess b normally
        return i;
      }
      if (!escape.active()) return i; // sequence complete
    }
    return i; // chunk ended mid-escape; state persists across feeds
  }

  // Tight bulk cleaner for a maximal run of bytes >= 0x80 starting at `start`
  // (the lead byte). Stops at the first ASCII byte, which the main loop handles
  // (delimiter flush / CR / backslash / plain).
  std::size_t handle_utf8_run(const std::uint8_t* p, std::size_t start,
                               std::size_t len) {
    ReusableBuffer& out = core_.record_buffer();
    std::size_t i = start;
    while (i < len) {
      std::uint8_t lead = p[i];
      if (lead < 0x80u) break; // ASCII boundary: main loop takes over
      if (lead < 0xC2u || lead >= 0xF8u) {
        // Stray continuation (0x80-0xBF), overlong lead C0/C1, or invalid
        // lead F8-FF: replace this single byte.
        out.append_replacement();
        ++i;
        continue;
      }
      const unsigned length = (lead >= 0xF0u) ? 4u
                             : (lead >= 0xE0u) ? 3u : 2u;
      if (i + length > len) {
        // The claimed sequence reaches past this chunk. The lead is a valid
        // C2-F7 class, so after feeding it the decoder is active; drive the
        // remaining tail bytes through it in order (a bad continuation triggers
        // recovery with replacements emitted first), or persist state when the
        // sequence is genuinely split at the chunk end.
        Utf8Decoder& state = core_.utf8_decoder();
        state.reset();
        std::size_t j = i;
        while (j < len) {
          std::uint8_t b = p[j];
          ++j;
          if (state.step(b, out)) {
            --j; // recovery asks to reprocess the offending byte
            return j;
          }
        }
        return j;
      }

      std::uint32_t cp = lead & (length == 2 ? 0x1Fu
                               : length == 3 ? 0x0Fu : 0x07u);
      unsigned good_continuations = 0;
      bool well_formed = true;
      for (unsigned k = 1; k < length; ++k) {
        std::uint8_t c = p[i + k];
        if ((c & 0xC0u) != 0x80u) {
          well_formed = false;
          break;
        }
        cp = (cp << 6) | static_cast<std::uint32_t>(c & 0x3Fu);
        ++good_continuations;
      }

      if (!well_formed) {
        // Canonical byte-wise recovery: one U+FFFD per consumed prefix byte
        // (lead plus the good continuations); the bad byte is reprocessed.
        const unsigned consumed_prefix = 1u + good_continuations;
        for (unsigned r = 0; r < consumed_prefix; ++r) out.append_replacement();
        i += consumed_prefix;
        continue;
      }

      const std::uint32_t min_cp = (length == 2) ? 0x80u
                                 : (length == 3) ? 0x800u : 0x10000u;
      const bool surrogate = (cp >= 0xD800u && cp <= 0xDFFFu);
      if (cp < min_cp || cp > 0x10FFFFu || surrogate) {
        out.append_replacement();
      } else if (length == 2) {
        out.append_fixed<2>(p + i);
      } else if (length == 3) {
        out.append_fixed<3>(p + i);
      } else {
        out.append_fixed<4>(p + i);
      }
      i += length;
    }
    return i;
  }

  template <class F>
  void finish(F&& on_record) {
    F& cb = on_record;
    core_.finish(cb);
  }

  struct Sink {
    virtual ~Sink() = default;
    virtual void on_record(ByteSpan record) = 0;
  };

  void feed(const void* data, std::size_t len, Sink& sink) {
    feed(data, len, [&](ByteSpan r) { sink.on_record(r); });
  }
  void finish(Sink& sink) {
    finish([&](ByteSpan r) { sink.on_record(r); });
  }

private:
  ParserCore core_;
};

// Collect every cleaned record into owned vectors. This convenience helper is
// intended for tests, tooling and one-shot callers; the streaming processors
// above never allocate per record.
inline std::vector<std::vector<std::uint8_t>> process_all(
    const void* data, std::size_t len, const Options& options = Options{}) {
  std::vector<std::vector<std::uint8_t>> records;
  ScalarPreprocessor processor(options);
  processor.feed(data, len, [&](ByteSpan r) {
    records.emplace_back(r.data, r.data + r.size);
  });
  processor.finish([&](ByteSpan r) {
    records.emplace_back(r.data, r.data + r.size);
  });
  return records;
}

} // namespace bytepipe
