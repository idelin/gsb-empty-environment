// SPDX-License-Identifier: MIT
//
// ion_stream.hpp - Zero-dependency, embeddable, streaming Amazon Ion 1.0
// binary decoder state machine for C++20.
//
// The decoder is fully resumable across arbitrary byte-chunk boundaries
// (including single-byte feeds).  It never buffers a complete large payload:
// strings / blobs / clobs are delivered through deterministic canonical
// payload-slice events whose boundaries depend only on the stream, not on how
// the caller fragmented the input.  All hot-path storage is the caller-provided
// IonWorkspace plus the bounded SymbolTable; the library itself performs no
// dynamic allocation.
//
// Offset convention: every event/error offset is an absolute byte offset in
// the concatenated input stream (0-based).  Error offsets point at the exact
// byte that triggered the failure; truncation at end-of-input reports the
// current stream length (the offset of the first missing byte).  Offsets are
// therefore identical for whole-buffer, single-byte and prime-chunk feeds.

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace ion {

inline constexpr std::uint8_t kVersionMarkerByte0 = 0xE0;
inline constexpr std::uint8_t kVersionMarker[4] = {0xE0, 0x01, 0x00, 0xEA};
inline constexpr std::uint32_t kVersionMarkerLength = 4;

// Ion 1.0 system symbol table (SID 0 is reserved/undefined).
inline constexpr std::uint32_t kSystemMaxSid = 9;
inline constexpr std::uint32_t kFirstUserSid = 10;
inline const char* const kSystemSymbolText[kSystemMaxSid + 1] = {
    nullptr,                 // 0
    "$ion",                  // 1
    "$ion_1_0",              // 2
    "$ion_symbol_table",     // 3
    "name",                  // 4
    "version",               // 5
    "imports",               // 6
    "symbols",               // 7
    "max_id",                // 8
    "$ion_shared_symbol_table" // 9
};

// Type nibbles (high four bits of a type descriptor octet).
enum class IonType : std::uint8_t {
  Null = 0,
  Bool = 1,
  Int = 2,
  Float = 3,
  Decimal = 4,
  Timestamp = 5,
  String = 6,
  Symbol = 7,
  Blob = 8,
  Clob = 9,
  Struct = 10,
  List = 11,
  SExpression = 12,
  Annotation = 13,
  Reserved14 = 14, // version marker prefix
  Reserved15 = 15
};

enum class EventKind : std::uint8_t {
  VersionMarker = 0,   // Ion 1.0 IVM observed (offset = E0)
  SymbolTableReset,    // system table reinstalled (version marker or import)
  SymbolDeclared,      // one local symbol name assigned a SID
  SymbolTableUpdate,   // an LST struct finished applying
  AnnotationListBegin, // start of an annotation SID region
  Annotation,          // one resolved annotation SID
  AnnotationListEnd,
  FieldName,           // struct field name SID
  ContainerBegin,      // struct / list / sexp TD
  ContainerEnd,        // container payload end reached
  NullValue,           // typed or untyped null
  BoolValue,
  IntValue,
  FloatValue,
  DecimalValue,
  TimestampValue,
  SymbolValue,
  Padding,             // NOP padding block skipped
  ValueBegin,          // string/blob/clob value header
  PayloadSlice,        // canonical slice of a string/blob/clob payload
  ValueEnd             // string/blob/clob value fully consumed
};

enum class ErrorCode : std::uint16_t {
  Ok = 0,
  Truncated,                 // input ended inside a token/container
  IllegalVersionMarker,      // IVM bytes after E0 do not match
  InvalidTypeDescriptor,     // reserved/illegal type nibble or TD combination
  InvalidBoolLength,         // bool TD low nibble not 0/1
  NonCanonicalVarInt,        // redundant leading group in VarUInt/VarInt
  VarIntOverflow,            // varint exceeds supported 64-bit range / byte cap
  LengthOverflow,            // declared length overflows offset arithmetic
  SymbolIdOutOfRange,        // SID above configured hard ceiling
  SymbolIdUndefined,         // referenced SID has no text in current table
  SymbolTableLimit,           // bounded symbol table capacity exhausted
  NestedAnnotation,          // annotation wrapper directly wraps another one
  AnnotationRegionOverflow,   // annotation region escapes wrapper payload
  AnnotationNotStruct,       // $ion_symbol_table annotation wraps non-struct
  ValueCrossesBoundary,      // value span crosses annotation/container end
  AnnotationTrailingBytes,   // bytes remain inside wrapper after inner value
  InvalidUtf8,               // malformed UTF-8 in a string/symbol name
  InvalidFloatLength,        // float payload length not 0/4/8
  InvalidTimestamp,          // timestamp field ordering/range violation
  NumericLimit,              // fixed-precision numeric scratch exhausted
  DepthExceeded,              // nesting deeper than configured cap
  DecoderStopped             // feed called after a fatal error
};

struct DecodeError {
  ErrorCode code = ErrorCode::Ok;
  std::uint64_t offset = 0; // absolute stream offset of the offending byte
  const char* message = "";

  bool ok() const { return code == ErrorCode::Ok; }
  explicit operator bool() const { return ok(); }
};

// Bits carried by Event::flags.
inline constexpr std::uint32_t kFlagNegative = 1u << 0; // signed value < 0
inline constexpr std::uint32_t kFlagLastSlice = 1u << 1; // final payload slice
inline constexpr std::uint32_t kFlagBigInteger = 1u << 2; // text holds decimal
inline constexpr std::uint32_t kFlagNegativeZero = 1u << 3;

struct Event {
  EventKind kind = EventKind::VersionMarker;
  IonType type = IonType::Null; // value/container type associated with event
  std::uint64_t offset = 0;      // primary token offset (TD / varint start)
  std::uint64_t end = 0;         // exclusive end offset when known
  std::uint32_t sid = 0;         // symbol id (annotation / field / symbol value)
  std::uint64_t length = 0;     // payload or region length in bytes
  std::uint32_t slice_index = 0; // canonical payload slice ordinal
  std::uint32_t flags = 0;

  // Scalar payloads.  Views are valid only for the duration of the sink call
  // and point into the caller workspace, the symbol arena, or static storage.
  std::string_view text;    // resolved symbol text / decimal coefficient / slice bytes
  std::int64_t i64 = 0;     // signed small integer / offset minutes / exponent
  std::uint64_t u64 = 0;    // unsigned field (year, bit patterns, SID)
  double f64 = 0.0;         // decoded float (binary32 widened to binary64)

  // Timestamp components (valid for TimestampValue).
  std::int64_t offset_minutes = 0;
  std::int64_t frac_exponent = 0;
  std::uint32_t year = 0;
  std::uint32_t month = 0;
  std::uint32_t day = 0;
  std::uint32_t hour = 0;
  std::uint32_t minute = 0;
  std::uint32_t second = 0;
  std::uint8_t precision = 0; // 0=year 1=month 2=day 3=hourMinute 4=second 5=fraction
};

// Implement this interface to receive the event stream.  Implementations must
// not retain Event::text views beyond the callback unless they copy them.
class EventSink {
public:
  virtual ~EventSink() = default;
  virtual void on_event(const Event& event) = 0;
};

struct IonLimits {
  std::uint32_t max_depth = 128;          // must be >= 64; workspace holds 128
  std::uint32_t slice_bytes = 4096;       // canonical payload slice size
  std::uint32_t max_symbol_id = 0x7FFFFFFFu; // hard SID ceiling
  std::uint32_t max_varint_bytes = 10;   // VarUInt/VarInt byte cap (64-bit)
};

// Bounded, caller-stored symbol table.  Storage is supplied as raw arrays so
// the decoder never allocates.  SID slots are indexed by symbol id; sid_off
// and sid_len describe text inside the caller-owned `text` arena.
struct SymbolStorage {
  std::uint32_t max_sids = 0;
  std::uint32_t max_text = 0;
  std::uint32_t* sid_off = nullptr; // [max_sids + 1]
  std::uint32_t* sid_len = nullptr; // [max_sids + 1]
  char* text = nullptr;              // [max_text]
  std::uint32_t text_used = 0;
};

class SymbolTable {
public:
  SymbolTable() = default;
  explicit SymbolTable(SymbolStorage storage) : st_(storage) {}

  void attach(SymbolStorage storage) { st_ = storage; }

  // Reinstall the Ion 1.0 system table (SIDs 1..9) and reset the user SID
  // allocator to kFirstUserSid.  Clears all locally declared symbols.
  void reset_system() {
    st_.text_used = 0;
    next_sid_ = kFirstUserSid;
    capture_active_ = false;
    // Clear every SID slot so user ids declared before a reset (version marker
    // or system-table import) cannot survive into the new symbol context.
    for (std::uint32_t sid = 0; sid <= st_.max_sids; ++sid) {
      st_.sid_off[sid] = 0;
      st_.sid_len[sid] = 0;
    }
    for (std::uint32_t sid = 1; sid <= kSystemMaxSid; ++sid) {
      const char* s = kSystemSymbolText[sid];
      const std::uint32_t len = static_cast<std::uint32_t>(std::strlen(s));
      const std::uint32_t off = st_.text_used;
      if (off + len > st_.max_text) return; // storage too small: stay partial
      std::memcpy(st_.text + off, s, len);
      st_.text_used += len;
      st_.sid_off[sid] = off;
      st_.sid_len[sid] = len;
    }
  }

  std::uint32_t next_sid() const { return next_sid_; }
  std::uint32_t text_used() const { return st_.text_used; }

  bool has(std::uint32_t sid) const {
    return sid <= st_.max_sids && st_.sid_len[sid] != 0;
  }

  std::string_view resolve(std::uint32_t sid) const {
    if (sid > st_.max_sids || st_.sid_len[sid] == 0) return {};
    return std::string_view(st_.text + st_.sid_off[sid], st_.sid_len[sid]);
  }

  // Incremental capture of one symbol name arriving as a streamed string.
  void begin_capture() {
    capture_active_ = true;
    capture_off_ = st_.text_used;
    capture_len_ = 0;
  }

  // Appends one UTF-8 byte to the in-flight name.  Returns false when the
  // bounded text arena is exhausted.
  bool push_capture_byte(std::uint8_t byte) {
    if (!capture_active_) return false;
    if (st_.text_used >= st_.max_text) return false;
    st_.text[st_.text_used++] = static_cast<char>(byte);
    ++capture_len_;
    return true;
  }

  // Commits the captured name at the next free user SID.  On success returns
  // the assigned SID and a view of the stored text; on capacity failure returns
  // false and leaves the table unchanged (arena bytes may be appended).
  bool commit_capture(std::uint32_t& assigned_sid, std::string_view& text) {
    if (!capture_active_) return false;
    capture_active_ = false;
    const std::uint32_t sid = next_sid_;
    if (sid > st_.max_sids || sid == 0) return false;
    st_.sid_off[sid] = capture_off_;
    st_.sid_len[sid] = capture_len_;
    ++next_sid_;
    assigned_sid = sid;
    text = std::string_view(st_.text + capture_off_, capture_len_);
    return true;
  }

  void cancel_capture() { capture_active_ = false; }

private:
  SymbolStorage st_{};
  std::uint32_t next_sid_ = kFirstUserSid;
  bool capture_active_ = false;
  std::uint32_t capture_off_ = 0;
  std::uint32_t capture_len_ = 0;
};

// Convenience bounded table with fully embedded storage (no heap).
template <std::uint32_t MaxSids, std::uint32_t MaxTextBytes>
class FixedSymbolTable : public SymbolTable {
public:
  FixedSymbolTable()
      : SymbolTable(SymbolStorage{MaxSids, MaxTextBytes, sid_off_, sid_len_, text_, 0}) {
    reset_system();
  }

private:
  std::uint32_t sid_off_[MaxSids + 1]{};
  std::uint32_t sid_len_[MaxSids + 1]{};
  char text_[MaxTextBytes]{};
};

struct IonFrame {
  std::uint64_t end = 0;       // absolute exclusive end of container payload
  std::uint64_t td_offset = 0; // offset of the container type descriptor
  std::uint32_t field_sid = 0; // current struct field SID
  std::uint8_t kind = 0;       // IonType of container
  std::uint8_t flags = 0;      // FRAME_* bits
  std::uint8_t state = 0;      // reserved
  std::uint8_t reserved = 0;
};

inline constexpr std::uint8_t kFrameLst = 1u << 0;        // struct is $ion_symbol_table
inline constexpr std::uint8_t kFrameLstSymbols = 1u << 1; // list is LST "symbols"
inline constexpr std::uint8_t kFrameLstImports = 1u << 2; // list is LST "imports"
inline constexpr std::uint8_t kFrameImportDesc = 1u << 3; // struct is an import descriptor
inline constexpr std::uint8_t kFrameImportReset = 1u << 4; // import name == $ion_symbol_table

// All large, hot, reusable parser scratch lives here.  The static size bound
// keeps the non-symbol resident working set comfortably under 64 KiB.
struct IonWorkspace {
  static constexpr std::uint32_t kMaxDepth = 128; // supports >= 64 nested levels
  static constexpr std::uint32_t kSliceCap = 4096;
  static constexpr std::uint32_t kDecLimbs = 256; // base 1e9 -> ~2304 decimal digits
  static constexpr std::uint32_t kNumTextCap = kDecLimbs * 9 + 16;
  static constexpr std::uint32_t kImportNameCap = 128;

  IonFrame frames[kMaxDepth]{};
  std::uint32_t depth = 0;

  std::uint8_t slice[kSliceCap]{};
  std::uint32_t slice_len = 0;
  std::uint32_t slice_index = 0;

  // Online base-1e9 accumulator for fixed-length sign-magnitude integers.
  std::uint32_t dec_limbs[kDecLimbs]{};
  std::uint32_t dec_count = 0;
  char num_text[kNumTextCap]{};

  char import_name[kImportNameCap]{};
  std::uint32_t import_name_len = 0;

  // Streaming UTF-8 validator state.
  std::uint8_t utf8_need = 0;
  std::uint32_t utf8_cp = 0;

  void reset() {
    depth = 0;
    slice_len = 0;
    slice_index = 0;
    dec_count = 0;
    import_name_len = 0;
    utf8_need = 0;
    utf8_cp = 0;
    // Frames and buffers are overwritten as used; no need to clear.
  }
};

static_assert(sizeof(IonWorkspace) <= 64u * 1024u,
              "IonWorkspace (excluding symbol table) must stay under 64 KiB");

class IonDecoder {
public:
  IonDecoder(EventSink& sink, IonWorkspace& workspace, SymbolTable& symbols,
             IonLimits limits = IonLimits{})
      : sink_(sink),
        ws_(workspace),
        sym_(symbols),
        lim_(limits),
        slice_cap_(limits.slice_bytes == 0 ? IonWorkspace::kSliceCap
                                            : limits.slice_bytes) {
    if (slice_cap_ > IonWorkspace::kSliceCap) slice_cap_ = IonWorkspace::kSliceCap;
    reset_state();
  }

  // Feeds one arbitrary byte chunk.  Returns false once a fatal decode error
  // has been recorded (see error()); further feeds are rejected.
  bool feed(const std::uint8_t* data, std::size_t count) {
    if (fatal_) {
      fail(ErrorCode::DecoderStopped, pos_, "feed after fatal error");
      return false;
    }
    if (data == nullptr || count == 0) return true;
    std::size_t i = 0;
    while (i < count) {
      if (phase_ == Phase::Payload) {
        i = drain_payload(data, i, count);
      } else if (phase_ == Phase::Skip) {
        i = drain_skip(i, count);
      } else {
        const std::uint64_t offset = pos_++;
        handle_byte(data[i], offset);
        ++i;
      }
      if (fatal_) return false;
    }
    return true;
  }

  // Tight bulk path for string/blob/clob payload bytes.  Produces exactly the
  // same canonical slice events and UTF-8 diagnostics as the byte-at-a-time
  // path; chunk boundaries are irrelevant because all state lives here.
  std::size_t drain_payload(const std::uint8_t* data, std::size_t i, std::size_t end) {
    const bool is_string = type_ == static_cast<std::uint8_t>(IonType::String);
    while (i < end && payload_remaining_ > 0 && !fatal_) {
      const std::uint32_t space = slice_cap_ - ws_.slice_len;
      const std::size_t take =
          std::min<std::size_t>({end - i, static_cast<std::size_t>(payload_remaining_),
                                 static_cast<std::size_t>(space)});
      const std::uint64_t run_start = pos_;
      if (is_string) {
        for (std::size_t j = 0; j < take; ++j)
          check_utf8_byte(data[i + j], run_start + static_cast<std::uint64_t>(j));
        if (fatal_) return i + take;
      }
      std::memcpy(ws_.slice + ws_.slice_len, data + i, take);
      ws_.slice_len += static_cast<std::uint32_t>(take);
      i += take;
      pos_ += take;
      payload_remaining_ -= take;
      if (ws_.slice_len == slice_cap_) {
        emit_slice(ws_.slice_len, payload_remaining_ == 0);
        if (fatal_) return i;
        ws_.slice_len = 0;
      }
      if (payload_remaining_ == 0) {
        if (ws_.slice_len > 0) emit_slice(ws_.slice_len, true);
        if (fatal_) return i;
        complete_byte_payload(td_off_);
        return i;
      }
    }
    return i;
  }

  std::size_t drain_skip(std::size_t i, std::size_t end) {
    const std::size_t take =
        std::min(end - i, static_cast<std::size_t>(payload_remaining_));
    i += take;
    pos_ += take;
    payload_remaining_ -= take;
    if (payload_remaining_ == 0) finish_value(td_off_);
    return i;
  }

  bool feed(std::string_view bytes) {
    return feed(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
  }

  // Call after the final chunk.  Detects truncated tokens / unclosed
  // containers and reports the exact end-of-input offset.
  bool finish() {
    if (fatal_) return false;
    if (phase_ != Phase::Td || ws_.depth != 0 || ann_stage_ != 0) {
      fail(ErrorCode::Truncated, pos_, "unexpected end of input inside Ion value");
      return false;
    }
    return true;
  }

  const DecodeError& error() const { return err_; }
  bool ok() const { return !fatal_; }
  std::uint64_t position() const { return pos_; }

  // Resets parser state for a new stream.  The symbol table is intentionally
  // left untouched; call SymbolTable::reset_system() when a fresh Ion 1.0
  // symbol context is required (a version marker does this automatically).
  void reset() {
    reset_state();
    ws_.reset();
  }

private:
  enum class Phase : std::uint8_t {
    Td,          // reading a type descriptor octet
    Vm,          // matching version marker tail bytes
    LenVu,       // reading extended length VarUInt
    AnnLen,      // annotation wrapper: annotation-region length VarUInt
    AnnList,     // annotation SID VarUInt sequence
    FieldName,   // struct field name VarUInt
    Payload,     // string / blob / clob payload bytes
    SymName,     // LST "symbols" string captured into symbol table
    ImportName,  // import descriptor "name" string capture
    IntFixed,    // length-delimited sign-magnitude Int payload
    SymUInt,     // length-delimited unsigned symbol id payload
    FloatFixed,  // 4/8 byte IEEE payload
    DecExp,      // decimal exponent VarInt
    TsOffset,    // timestamp offset VarInt
    TsYear,      // timestamp year VarUInt
    TsMonth,
    TsDay,
    TsHour,
    TsMinute,
    TsSecond,
    TsFracExp,   // timestamp fraction exponent VarInt
    Skip         // NOP padding payload bytes
  };

  struct TimestampState {
    std::uint64_t bytes_left = 0;
    std::int64_t offset_minutes = 0;
    std::uint64_t year = 0;
    std::uint64_t month = 0;
    std::uint64_t day = 0;
    std::uint64_t hour = 0;
    std::uint64_t minute = 0;
    std::uint64_t second = 0;
    std::int64_t frac_exp = 0;
  };

  EventSink& sink_;
  IonWorkspace& ws_;
  SymbolTable& sym_;
  IonLimits lim_;
  std::uint32_t slice_cap_;

  DecodeError err_{};
  bool fatal_ = false;
  std::uint64_t pos_ = 0;
  Phase phase_ = Phase::Td;

  // Current type descriptor / value context.
  std::uint64_t td_off_ = 0;
  std::uint8_t type_ = 0;
  std::uint8_t lnib_ = 0;
  std::uint64_t header_end_ = 0;
  std::uint64_t payload_len_ = 0;
  std::uint64_t value_end_ = 0;
  bool len_is_padding_ = false;

  // Version marker matching.
  std::uint8_t vm_idx_ = 0;
  std::uint64_t vm_start_ = 0;

  // Reusable VarUInt accumulator.
  std::uint64_t vu_val_ = 0;
  std::uint8_t vu_bytes_ = 0;
  std::uint64_t vu_start_ = 0;
  std::uint8_t vu_first_group_ = 0;

  // Reusable VarInt accumulator (sign bit 6 of first octet).
  std::uint64_t vi_mag_ = 0;
  std::uint8_t vi_bytes_ = 0;
  std::uint64_t vi_start_ = 0;
  bool vi_sign_ = false;
  bool vi_neg_zero_ = false;
  std::int64_t vi_value_ = 0;

  // Annotation wrapper context.
  std::uint8_t ann_stage_ = 0; // 0 none, 1 metadata, 2 wrapped inner value
  std::uint64_t ann_end_ = 0;
  std::uint64_t ann_list_end_ = 0;
  std::uint64_t ann_len_start_ = 0;
  std::uint64_t wrapper_td_off_ = 0;
  bool ann_is_lst_ = false;
  bool ann_inner_seen_ = false; // direct inner TD of current wrapper dispatched
  std::uint32_t ann_inner_depth_ = 0; // stack depth when inner TD dispatched

  // Byte payload (string/blob/clob) and canonical slicing.
  std::uint64_t payload_remaining_ = 0;
  std::uint64_t payload_start_ = 0;
  std::uint64_t slice_abs_start_ = 0;
  std::uint32_t slice_index_ = 0;

  // Fixed-length numeric contexts.
  std::uint8_t num_mode_ = 0; // 1 Int value, 2 decimal coefficient, 3 ts frac
  std::uint64_t num_remaining_ = 0;
  bool num_first_byte_ = true;
  bool num_negative_ = false;
  std::uint64_t sym_u_ = 0;
  std::uint8_t sym_bytes_ = 0;
  std::uint8_t float_bytes_[8]{};
  std::uint8_t float_count_ = 0;
  std::int64_t dec_exp_ = 0;
  TimestampState ts_{};

  void reset_state() {
    err_ = DecodeError{};
    fatal_ = false;
    pos_ = 0;
    phase_ = Phase::Td;
    td_off_ = 0;
    type_ = 0;
    lnib_ = 0;
    header_end_ = 0;
    payload_len_ = 0;
    value_end_ = 0;
    len_is_padding_ = false;
    vm_idx_ = 0;
    vm_start_ = 0;
    vu_val_ = 0;
    vu_bytes_ = 0;
    vu_start_ = 0;
    vu_first_group_ = 0;
    vi_mag_ = 0;
    vi_bytes_ = 0;
    vi_start_ = 0;
    vi_sign_ = false;
    vi_neg_zero_ = false;
    vi_value_ = 0;
    ann_stage_ = 0;
    ann_end_ = 0;
    ann_list_end_ = 0;
    ann_len_start_ = 0;
    wrapper_td_off_ = 0;
    ann_is_lst_ = false;
    ann_inner_seen_ = false;
    ann_inner_depth_ = 0;
    payload_remaining_ = 0;
    payload_start_ = 0;
    slice_abs_start_ = 0;
    slice_index_ = 0;
    num_mode_ = 0;
    num_remaining_ = 0;
    num_first_byte_ = true;
    num_negative_ = false;
    sym_u_ = 0;
    sym_bytes_ = 0;
    float_count_ = 0;
    dec_exp_ = 0;
    ts_ = TimestampState{};
    utf8_total_ = 0;
  }

  void fail(ErrorCode code, std::uint64_t offset, const char* message) {
    if (fatal_) return;
    fatal_ = true;
    err_ = DecodeError{code, offset, message};
  }

  void emit(const Event& event) { sink_.on_event(event); }

  std::uint64_t enclosing_end() const {
    if (ann_stage_ != 0) return ann_end_;
    if (ws_.depth > 0) return ws_.frames[ws_.depth - 1].end;
    return UINT64_MAX;
  }

  // ---- VarUInt / VarInt byte plumbing -------------------------------------

  void vu_reset(std::uint64_t start) {
    vu_val_ = 0;
    vu_bytes_ = 0;
    vu_start_ = start;
    vu_first_group_ = 0;
  }

  // Consume one VarUInt octet.  Returns true when the field terminates.
  bool step_var_uint(std::uint8_t b, std::uint64_t offset) {
    if (vu_bytes_ >= lim_.max_varint_bytes) {
      fail(ErrorCode::VarIntOverflow, offset, "VarUInt exceeds byte cap");
      return false;
    }
    if (vu_bytes_ == 0) vu_first_group_ = static_cast<std::uint8_t>(b & 0x7Fu);
    const std::uint64_t group = b & 0x7Fu;
    if (vu_val_ > (UINT64_MAX - group) / 128u) {
      fail(ErrorCode::VarIntOverflow, offset, "VarUInt value overflows u64");
      return false;
    }
    vu_val_ = (vu_val_ << 7) | group;
    ++vu_bytes_;
    if (b & 0x80u) {
      if (vu_bytes_ > 1 && vu_first_group_ == 0) {
        fail(ErrorCode::NonCanonicalVarInt, vu_start_,
             "non-canonical VarUInt: redundant leading group");
        return false;
      }
      return true;
    }
    return false;
  }

  void vi_reset(std::uint64_t start) {
    vi_mag_ = 0;
    vi_bytes_ = 0;
    vi_start_ = start;
    vi_sign_ = false;
    vi_neg_zero_ = false;
    vi_value_ = 0;
  }

  // Consume one signed VarInt octet (sign is bit 6 of the first octet).
  // Returns true when the field terminates and vi_value_ is valid.
  bool step_var_int(std::uint8_t b, std::uint64_t offset) {
    if (vi_bytes_ == 0) {
      vi_sign_ = (b & 0x40u) != 0;
      vi_mag_ = b & 0x3Fu;
      vi_bytes_ = 1;
      if (b & 0x80u) {
        finish_var_int(offset);
        return !fatal_;
      }
      return false;
    }
    if (vi_bytes_ >= lim_.max_varint_bytes) {
      fail(ErrorCode::VarIntOverflow, offset, "VarInt exceeds byte cap");
      return false;
    }
    const std::uint64_t group = b & 0x7Fu;
    if (vi_mag_ > (UINT64_MAX - group) / 128u) {
      fail(ErrorCode::VarIntOverflow, offset, "VarInt magnitude overflows u64");
      return false;
    }
    vi_mag_ = (vi_mag_ << 7) | group;
    ++vi_bytes_;
    if (b & 0x80u) {
      finish_var_int(offset);
      return !fatal_;
    }
    return false;
  }

  void finish_var_int(std::uint64_t terminal_offset) {
    const std::uint8_t n = vi_bytes_;
    if (n >= 2) {
      // Minimal-width test: n octets carry 6 + 7*(n-1) magnitude bits;
      // n-1 octets carry 6 + 7*(n-2).  A smaller magnitude is redundant.
      const unsigned shift = static_cast<unsigned>(7 * n - 8);
      const std::uint64_t minimum = 1ULL << shift;
      if (vi_mag_ < minimum) {
        fail(ErrorCode::NonCanonicalVarInt, vi_start_,
             "non-canonical VarInt: redundant leading octet");
        return;
      }
    }
    vi_neg_zero_ = vi_sign_ && vi_mag_ == 0;
    if (vi_mag_ > static_cast<std::uint64_t>(INT64_MAX)) {
      fail(ErrorCode::VarIntOverflow, vi_start_, "VarInt exceeds int64 range");
      return;
    }
    vi_value_ = vi_sign_ ? -static_cast<std::int64_t>(vi_mag_)
                         : static_cast<std::int64_t>(vi_mag_);
    (void)terminal_offset;
  }

  // ---- UTF-8 --------------------------------------------------------------

  void check_utf8_byte(std::uint8_t b, std::uint64_t offset) {
    if (ws_.utf8_need == 0) {
      if (b < 0x80u) return;
      if ((b & 0xE0u) == 0xC0u) {
        if (b < 0xC2u) {
          fail(ErrorCode::InvalidUtf8, offset, "overlong UTF-8 lead byte");
          return;
        }
        ws_.utf8_need = 1;
        utf8_total_ = 2;
        ws_.utf8_cp = static_cast<std::uint32_t>(b & 0x1Fu);
      } else if ((b & 0xF0u) == 0xE0u) {
        ws_.utf8_need = 2;
        utf8_total_ = 3;
        ws_.utf8_cp = static_cast<std::uint32_t>(b & 0x0Fu);
      } else if ((b & 0xF8u) == 0xF0u) {
        if (b > 0xF4u) {
          fail(ErrorCode::InvalidUtf8, offset, "UTF-8 lead byte above U+10FFFF");
          return;
        }
        ws_.utf8_need = 3;
        utf8_total_ = 4;
        ws_.utf8_cp = static_cast<std::uint32_t>(b & 0x07u);
      } else {
        fail(ErrorCode::InvalidUtf8, offset, "invalid UTF-8 start byte");
      }
      return;
    }
    if ((b & 0xC0u) != 0x80u) {
      fail(ErrorCode::InvalidUtf8, offset, "expected UTF-8 continuation byte");
      return;
    }
    ws_.utf8_cp = (ws_.utf8_cp << 6) | static_cast<std::uint32_t>(b & 0x3Fu);
    --ws_.utf8_need;
    if (ws_.utf8_need == 0) {
      const std::uint32_t cp = ws_.utf8_cp;
      if (cp < 0x80u || (cp >= 0xD800u && cp <= 0xDFFFu) || cp > 0x10FFFFu) {
        fail(ErrorCode::InvalidUtf8, offset, "invalid UTF-8 codepoint");
        return;
      }
      if ((utf8_total_ == 3 && cp < 0x800u) || (utf8_total_ == 4 && cp < 0x10000u)) {
        fail(ErrorCode::InvalidUtf8, offset, "overlong UTF-8 sequence");
      }
    }
  }

  std::uint8_t utf8_total_ = 0;

  // ---- Base-1e9 accumulator for fixed sign-magnitude integers ------------

  void dec_init(std::uint32_t first_magnitude_bits) {
    ws_.dec_count = 1;
    ws_.dec_limbs[0] = first_magnitude_bits % 1000000000u;
  }

  void dec_mul256_add(std::uint8_t b, std::uint64_t offset) {
    std::uint64_t carry = b;
    for (std::uint32_t i = 0; i < ws_.dec_count; ++i) {
      const std::uint64_t cur = static_cast<std::uint64_t>(ws_.dec_limbs[i]) * 256u + carry;
      ws_.dec_limbs[i] = static_cast<std::uint32_t>(cur % 1000000000u);
      carry = cur / 1000000000u;
    }
    while (carry != 0) {
      if (ws_.dec_count >= IonWorkspace::kDecLimbs) {
        fail(ErrorCode::NumericLimit, offset, "numeric scalar exceeds fixed scratch");
        return;
      }
      ws_.dec_limbs[ws_.dec_count++] = static_cast<std::uint32_t>(carry % 1000000000u);
      carry /= 1000000000u;
    }
  }

  // Formats the accumulated magnitude (with optional sign) into ws_.num_text.
  // Returns the decimal view; also reports whether it fits int64.
  std::string_view dec_to_text(bool negative, bool* fits_i64, std::int64_t* i64) {
    char* out = ws_.num_text;
    std::size_t pos = 0;
    if (negative) out[pos++] = '-';
    if (ws_.dec_count == 0) {
      out[pos++] = '0';
    } else {
      std::uint32_t top = ws_.dec_limbs[ws_.dec_count - 1];
      char tmp[16];
      std::size_t t = 0;
      do { tmp[t++] = static_cast<char>('0' + top % 10); top /= 10; } while (top != 0);
      while (t--) out[pos++] = tmp[t];
      for (std::int32_t i = static_cast<std::int32_t>(ws_.dec_count) - 2; i >= 0; --i) {
        std::uint32_t limb = ws_.dec_limbs[static_cast<std::uint32_t>(i)];
        for (int d = 8; d >= 0; --d) {
          out[pos + static_cast<std::size_t>(d)] = static_cast<char>('0' + limb % 10);
          limb /= 10;
        }
        pos += 9;
      }
    }
    out[pos] = '\0';
    *fits_i64 = false;
    *i64 = 0;
    if (ws_.dec_count <= 2) {
      std::uint64_t value = ws_.dec_limbs[0];
      if (ws_.dec_count == 2) value += static_cast<std::uint64_t>(ws_.dec_limbs[1]) * 1000000000ull;
      if (value <= static_cast<std::uint64_t>(INT64_MAX)) {
        *fits_i64 = true;
        *i64 = negative ? -static_cast<std::int64_t>(value) : static_cast<std::int64_t>(value);
      }
    }
    return std::string_view(out, pos);
  }

  // ---- Event helpers ------------------------------------------------------

  void emit_slice(std::uint32_t length, bool last) {
    Event e{};
    e.kind = EventKind::PayloadSlice;
    e.type = static_cast<IonType>(type_);
    e.offset = slice_abs_start_;
    e.length = length;
    e.slice_index = slice_index_++;
    e.flags = last ? kFlagLastSlice : 0;
    e.text = std::string_view(reinterpret_cast<const char*>(ws_.slice), length);
    emit(e);
    slice_abs_start_ += length;
    ws_.slice_index = slice_index_;
  }

  void emit_null(std::uint8_t null_type, std::uint64_t offset) {
    Event e{};
    e.kind = EventKind::NullValue;
    e.type = static_cast<IonType>(null_type);
    e.offset = offset;
    emit(e);
  }

  void emit_symbol(std::uint32_t sid, std::uint64_t offset, std::uint64_t end,
                    std::string_view text) {
    Event e{};
    e.kind = EventKind::SymbolValue;
    e.type = IonType::Symbol;
    e.offset = offset;
    e.end = end;
    e.sid = sid;
    e.text = text;
    emit(e);
  }

  // ---- Completion / parent routing (defined below; class scope is whole) --

  void push_container(std::uint64_t td_offset) {
    if (ws_.depth >= lim_.max_depth || ws_.depth >= IonWorkspace::kMaxDepth) {
      fail(ErrorCode::DepthExceeded, td_offset, "container nesting exceeds depth limit");
      return;
    }
    const std::uint32_t parent_depth = ws_.depth; // frame index of parent (if any)
    IonFrame& frame = ws_.frames[ws_.depth++];
    frame = IonFrame{};
    frame.end = value_end_;
    frame.td_offset = td_offset;
    frame.kind = type_;
    frame.field_sid = 0;

    Event begin{};
    begin.kind = EventKind::ContainerBegin;
    begin.type = static_cast<IonType>(type_);
    begin.offset = td_offset;
    begin.end = value_end_;
    begin.length = payload_len_;
    emit(begin);

    // Propagate symbol-table semantic routing flags from the parent struct.
    if (parent_depth > 0) {
      const IonFrame& parent = ws_.frames[parent_depth - 1];
      if (parent.kind == static_cast<std::uint8_t>(IonType::Struct)) {
        if ((parent.flags & kFrameLst) && parent.field_sid == 7 &&
            type_ == static_cast<std::uint8_t>(IonType::List)) {
          frame.flags |= kFrameLstSymbols;
        }
        if ((parent.flags & kFrameLst) && parent.field_sid == 6 &&
            type_ == static_cast<std::uint8_t>(IonType::List)) {
          frame.flags |= kFrameLstImports;
        }
      }
      // Import descriptors are structs directly inside the LST "imports" list.
      if (parent.kind == static_cast<std::uint8_t>(IonType::List) &&
          (parent.flags & kFrameLstImports) &&
          type_ == static_cast<std::uint8_t>(IonType::Struct)) {
        frame.flags |= kFrameImportDesc;
      }
    }

    // Only the wrapper's direct inner struct is the local symbol table; nested
    // structs (e.g. import descriptors) must not inherit the LST marker.
    if (ann_stage_ == 2 && ann_inner_seen_ && ann_is_lst_ &&
        type_ == static_cast<std::uint8_t>(IonType::Struct) &&
        parent_depth == ann_inner_depth_) {
      frame.flags |= kFrameLst;
    }

    phase_ = (type_ == static_cast<std::uint8_t>(IonType::Struct))
                 ? Phase::FieldName
                 : Phase::Td;
    if (phase_ == Phase::FieldName) vu_reset(pos_);

    // Empty container: its payload ends immediately at the header end.
    if (pos_ == value_end_) route_up();
  }

  void setup_annotation(std::uint64_t td_offset) {
    wrapper_td_off_ = td_offset;
    ann_end_ = value_end_;
    ann_stage_ = 1;
    ann_is_lst_ = false;
    ann_len_start_ = header_end_;
    vu_reset(header_end_);
    phase_ = Phase::AnnLen;
  }

  void begin_byte_payload(std::uint64_t td_offset, IonType type) {
    Event begin{};
    begin.kind = EventKind::ValueBegin;
    begin.type = type;
    begin.offset = td_offset;
    begin.end = value_end_;
    begin.length = payload_len_;
    emit(begin);
    if (fatal_) return;

    payload_start_ = header_end_;
    slice_abs_start_ = header_end_;
    slice_index_ = 0;
    ws_.slice_len = 0;
    ws_.slice_index = 0;
    payload_remaining_ = payload_len_;
    ws_.utf8_need = 0;
    ws_.utf8_cp = 0;
    utf8_total_ = 0;

    if (type == IonType::String && ws_.depth > 0) {
      const IonFrame& parent = ws_.frames[ws_.depth - 1];
      if (parent.kind == static_cast<std::uint8_t>(IonType::List) &&
          (parent.flags & kFrameLstSymbols)) {
        sym_.begin_capture();
        phase_ = Phase::SymName;
        if (payload_len_ == 0) {
          // Empty symbol name is legal as an (empty) declared symbol.
          finish_sym_name(td_offset);
        }
        return;
      }
      if (parent.kind == static_cast<std::uint8_t>(IonType::Struct) &&
          (parent.flags & kFrameImportDesc) && parent.field_sid == 4) {
        ws_.import_name_len = 0;
        phase_ = Phase::ImportName;
        if (payload_len_ == 0) finish_import_name(td_offset);
        return;
      }
    }

    phase_ = Phase::Payload;
    if (payload_len_ == 0) complete_byte_payload(td_offset);
  }

  void complete_byte_payload(std::uint64_t td_offset) {
    if (type_ == static_cast<std::uint8_t>(IonType::String) && ws_.utf8_need != 0) {
      fail(ErrorCode::InvalidUtf8, value_end_, "truncated UTF-8 sequence in string");
      return;
    }
    Event end{};
    end.kind = EventKind::ValueEnd;
    end.type = static_cast<IonType>(type_);
    end.offset = value_end_;
    emit(end);
    finish_value(td_offset);
  }

  void finish_sym_name(std::uint64_t td_offset) {
    if (ws_.utf8_need != 0) {
      fail(ErrorCode::InvalidUtf8, value_end_, "truncated UTF-8 sequence in symbol name");
      return;
    }
    std::uint32_t sid = 0;
    std::string_view text;
    if (!sym_.commit_capture(sid, text)) {
      fail(ErrorCode::SymbolTableLimit, header_end_, "local symbol table capacity exhausted");
      return;
    }
    Event e{};
    e.kind = EventKind::SymbolDeclared;
    e.type = IonType::String;
    e.offset = td_offset;
    e.end = value_end_;
    e.sid = sid;
    e.text = text;
    emit(e);
    finish_value(td_offset);
  }

  void finish_import_name(std::uint64_t td_offset) {
    if (ws_.utf8_need != 0) {
      fail(ErrorCode::InvalidUtf8, value_end_, "truncated UTF-8 in import name");
      return;
    }
    const std::string_view name(ws_.import_name, ws_.import_name_len);
    if (name == "$ion_symbol_table" && ws_.depth > 0) {
      ws_.frames[ws_.depth - 1].flags |= kFrameImportReset;
    }
    (void)td_offset;
    finish_value(td_offset);
  }

  void setup_symbol_value() {
    sym_u_ = 0;
    sym_bytes_ = 0;
    num_remaining_ = payload_len_;
    phase_ = Phase::SymUInt;
    if (payload_len_ == 0) {
      emit_symbol(0, td_off_, value_end_, {});
      finish_value(td_off_);
    }
  }

  void finish_symbol_value() {
    const std::uint32_t sid = static_cast<std::uint32_t>(sym_u_);
    if (sym_u_ > lim_.max_symbol_id) {
      fail(ErrorCode::SymbolIdOutOfRange, header_end_, "symbol id above allowed ceiling");
      return;
    }
    std::string_view text;
    if (sid != 0) {
      text = sym_.resolve(sid);
      if (text.empty()) {
        fail(ErrorCode::SymbolIdUndefined, header_end_, "undefined symbol id");
        return;
      }
    }
    if (ws_.depth > 0) {
      IonFrame& parent = ws_.frames[ws_.depth - 1];
      if ((parent.flags & kFrameImportDesc) && parent.field_sid == 4 &&
          text == "$ion_symbol_table") {
        parent.flags |= kFrameImportReset;
      }
    }
    emit_symbol(sid, td_off_, value_end_, text);
    finish_value(td_off_);
  }

  void setup_int_fixed(std::uint8_t mode) {
    num_mode_ = mode;
    num_remaining_ = payload_len_;
    num_first_byte_ = true;
    num_negative_ = false;
    ws_.dec_count = 0;
    phase_ = Phase::IntFixed;
    if (payload_len_ == 0) finish_int_fixed(td_off_);
  }

  void finish_int_fixed(std::uint64_t td_offset) {
    bool fits = false;
    std::int64_t small = 0;
    std::string_view text = dec_to_text(num_negative_, &fits, &small);
    if (num_mode_ == 1) {
      Event e{};
      e.kind = EventKind::IntValue;
      e.type = IonType::Int;
      e.offset = td_offset;
      e.end = value_end_;
      e.text = text;
      e.i64 = small;
      e.flags = static_cast<std::uint32_t>(num_negative_ ? kFlagNegative : 0) |
                (fits ? 0u : kFlagBigInteger) |
                ((num_negative_ && ws_.dec_count == 1 && ws_.dec_limbs[0] == 0)
                     ? kFlagNegativeZero
                     : 0u);
      emit(e);
      finish_value(td_offset);
    } else if (num_mode_ == 2) {
      Event e{};
      e.kind = EventKind::DecimalValue;
      e.type = IonType::Decimal;
      e.offset = td_offset;
      e.end = value_end_;
      e.text = text;
      e.i64 = dec_exp_;
      e.flags = static_cast<std::uint32_t>(num_negative_ ? kFlagNegative : 0) |
                (fits ? 0u : kFlagBigInteger) |
                ((num_negative_ && ws_.dec_count == 1 && ws_.dec_limbs[0] == 0)
                     ? kFlagNegativeZero
                     : 0u);
      emit(e);
      finish_value(td_offset);
    } else {
      emit_timestamp(5, text);
      finish_value(td_offset);
    }
  }

  void setup_float() {
    if (payload_len_ != 0 && payload_len_ != 4 && payload_len_ != 8) {
      fail(ErrorCode::InvalidFloatLength, td_off_, "float payload length must be 0, 4 or 8");
      return;
    }
    float_count_ = 0;
    num_remaining_ = payload_len_;
    phase_ = Phase::FloatFixed;
    if (payload_len_ == 0) {
      Event e{};
      e.kind = EventKind::FloatValue;
      e.type = IonType::Float;
      e.offset = td_off_;
      e.end = value_end_;
      e.f64 = 0.0;
      emit(e);
      finish_value(td_off_);
    }
  }

  void finish_float() {
    std::uint64_t bits = 0;
    double value = 0.0;
    if (float_count_ == 4) {
      std::uint32_t b = 0;
      for (std::uint8_t i = 0; i < 4; ++i) b = (b << 8) | float_bytes_[i];
      float f;
      std::memcpy(&f, &b, sizeof(f));
      value = static_cast<double>(f);
      bits = b;
    } else if (float_count_ == 8) {
      for (std::uint8_t i = 0; i < 8; ++i) bits = (bits << 8) | float_bytes_[i];
      std::memcpy(&value, &bits, sizeof(value));
    }
    Event e{};
    e.kind = EventKind::FloatValue;
    e.type = IonType::Float;
    e.offset = td_off_;
    e.end = value_end_;
    e.f64 = value;
    e.u64 = bits;
    e.length = float_count_;
    emit(e);
    finish_value(td_off_);
  }

  void setup_decimal() {
    if (payload_len_ == 0) {
      Event e{};
      e.kind = EventKind::DecimalValue;
      e.type = IonType::Decimal;
      e.offset = td_off_;
      e.end = value_end_;
      e.text = std::string_view("0");
      e.i64 = 0;
      emit(e);
      finish_value(td_off_);
      return;
    }
    dec_exp_ = 0;
    vi_reset(header_end_);
    phase_ = Phase::DecExp;
  }

  void setup_timestamp() {
    if (payload_len_ == 0) {
      fail(ErrorCode::InvalidTimestamp, td_off_, "timestamp requires offset and year");
      return;
    }
    ts_ = TimestampState{};
    ts_.bytes_left = payload_len_;
    vi_reset(header_end_);
    phase_ = Phase::TsOffset;
  }

  void emit_timestamp(std::uint8_t precision, std::string_view frac_text) {
    Event e{};
    e.kind = EventKind::TimestampValue;
    e.type = IonType::Timestamp;
    e.offset = td_off_;
    e.end = value_end_;
    e.precision = precision;
    e.year = static_cast<std::uint32_t>(ts_.year);
    e.month = static_cast<std::uint32_t>(ts_.month);
    e.day = static_cast<std::uint32_t>(ts_.day);
    e.hour = static_cast<std::uint32_t>(ts_.hour);
    e.minute = static_cast<std::uint32_t>(ts_.minute);
    e.second = static_cast<std::uint32_t>(ts_.second);
    e.offset_minutes = ts_.offset_minutes;
    e.frac_exponent = ts_.frac_exp;
    e.u64 = ts_.year;
    e.text = frac_text;
    e.flags = vi_neg_zero_ ? kFlagNegativeZero : 0;
    emit(e);
  }

  // ---- Main byte dispatch -------------------------------------------------

  void dispatch_value(std::uint64_t td_offset) {
    if (payload_len_ > UINT64_MAX - header_end_) {
      fail(ErrorCode::LengthOverflow, td_offset, "declared length overflows offset");
      return;
    }
    value_end_ = header_end_ + payload_len_;
    const std::uint64_t limit_end = enclosing_end();
    if (limit_end != UINT64_MAX && value_end_ > limit_end) {
      fail(ErrorCode::ValueCrossesBoundary, td_offset,
           "value crosses annotation or container boundary");
      return;
    }

    switch (static_cast<IonType>(type_)) {
      case IonType::String:
        begin_byte_payload(td_offset, IonType::String);
        break;
      case IonType::Blob:
        begin_byte_payload(td_offset, IonType::Blob);
        break;
      case IonType::Clob:
        begin_byte_payload(td_offset, IonType::Clob);
        break;
      case IonType::Symbol:
        setup_symbol_value();
        break;
      case IonType::Int:
        setup_int_fixed(1);
        break;
      case IonType::Float:
        setup_float();
        break;
      case IonType::Decimal:
        setup_decimal();
        break;
      case IonType::Timestamp:
        setup_timestamp();
        break;
      case IonType::Struct:
      case IonType::List:
      case IonType::SExpression:
        push_container(td_offset);
        break;
      case IonType::Annotation:
        // Nested annotation wrappers are rejected at the inner TD.
        setup_annotation(td_offset);
        break;
      default:
        fail(ErrorCode::InvalidTypeDescriptor, td_offset, "unsupported type nibble");
        break;
    }
  }

  void on_td_byte(std::uint8_t b, std::uint64_t offset) {
    td_off_ = offset;
    type_ = static_cast<std::uint8_t>(b >> 4);
    lnib_ = static_cast<std::uint8_t>(b & 0x0Fu);

    if (ann_stage_ == 2 && !ann_inner_seen_) {
      ann_inner_seen_ = true;
      ann_inner_depth_ = ws_.depth;
      if (type_ == static_cast<std::uint8_t>(IonType::Annotation)) {
        fail(ErrorCode::NestedAnnotation, offset,
             "nested annotation wrapper is not permitted in Ion 1.0");
        return;
      }
      if (ann_is_lst_ && type_ != static_cast<std::uint8_t>(IonType::Struct)) {
        fail(ErrorCode::AnnotationNotStruct, offset,
             "$ion_symbol_table annotation must wrap a struct");
        return;
      }
    }

    if (type_ == 14) {
      if (lnib_ == 0x0 && ws_.depth == 0 && ann_stage_ == 0) {
        vm_start_ = offset;
        vm_idx_ = 0; // leading 0xE0 already consumed; match the 3 tail bytes
        phase_ = Phase::Vm;
        return;
      }
      fail(ErrorCode::InvalidTypeDescriptor, offset,
           "0xE0 reserved outside a top-level version marker");
      return;
    }
    if (type_ == 15) {
      fail(ErrorCode::InvalidTypeDescriptor, offset, "reserved type nibble 0xF");
      return;
    }

    if (type_ == 0) {
      if (lnib_ == 0x0F) {
        emit_null(0, offset);
        finish_value(offset);
        return;
      }
      if (lnib_ == 0x0E) {
        len_is_padding_ = true;
        vu_reset(offset + 1);
        phase_ = Phase::LenVu;
        return;
      }
      payload_len_ = lnib_;
      header_end_ = offset + 1;
      start_padding(offset);
      return;
    }

    if (lnib_ == 0x0F) {
      if (type_ == static_cast<std::uint8_t>(IonType::Annotation)) {
        fail(ErrorCode::InvalidTypeDescriptor, offset, "annotation wrapper has no null form");
        return;
      }
      emit_null(type_, offset);
      finish_value(offset);
      return;
    }

    if (type_ == static_cast<std::uint8_t>(IonType::Bool)) {
      if (lnib_ > 1) {
        fail(ErrorCode::InvalidBoolLength, offset, "bool low nibble must be 0 or 1");
        return;
      }
      Event e{};
      e.kind = EventKind::BoolValue;
      e.type = IonType::Bool;
      e.offset = offset;
      e.u64 = lnib_;
      e.flags = 0;
      emit(e);
      finish_value(offset);
      return;
    }

    if (lnib_ == 0x0E) {
      len_is_padding_ = false;
      vu_reset(offset + 1);
      phase_ = Phase::LenVu;
      return;
    }

    payload_len_ = lnib_;
    header_end_ = offset + 1;
    dispatch_value(offset);
  }

  void start_padding(std::uint64_t td_offset) {
    if (payload_len_ > UINT64_MAX - header_end_) {
      fail(ErrorCode::LengthOverflow, td_offset, "padding length overflow");
      return;
    }
    value_end_ = header_end_ + payload_len_;
    const std::uint64_t limit_end = enclosing_end();
    if (limit_end != UINT64_MAX && value_end_ > limit_end) {
      fail(ErrorCode::ValueCrossesBoundary, td_offset, "padding crosses container boundary");
      return;
    }
    Event e{};
    e.kind = EventKind::Padding;
    e.offset = td_offset;
    e.end = value_end_;
    e.length = payload_len_;
    emit(e);
    if (payload_len_ == 0) {
      finish_value(td_offset);
    } else {
      payload_remaining_ = payload_len_;
      phase_ = Phase::Skip;
    }
  }

  void handle_byte(std::uint8_t b, std::uint64_t offset) {
    switch (phase_) {
      case Phase::Td:
        on_td_byte(b, offset);
        return;

      case Phase::Vm: {
        static const std::uint8_t expected[3] = {0x01, 0x00, 0xEA};
        if (vm_idx_ >= 3 || b != expected[vm_idx_]) {
          fail(ErrorCode::IllegalVersionMarker, offset,
               "illegal Ion version marker byte");
          return;
        }
        ++vm_idx_;
        if (vm_idx_ == 3) {
          Event vm{};
          vm.kind = EventKind::VersionMarker;
          vm.offset = vm_start_;
          vm.end = vm_start_ + kVersionMarkerLength;
          vm.u64 = 1; // major
          vm.i64 = 0; // minor
          emit(vm);
          if (fatal_) return;
          sym_.reset_system();
          Event reset{};
          reset.kind = EventKind::SymbolTableReset;
          reset.offset = vm_start_;
          reset.u64 = 0; // 0 = version marker
          emit(reset);
          phase_ = Phase::Td;
        }
        return;
      }

      case Phase::LenVu: {
        const bool done = step_var_uint(b, offset);
        if (fatal_ || !done) return;
        payload_len_ = vu_val_;
        header_end_ = pos_;
        if (len_is_padding_) {
          start_padding(td_off_);
        } else {
          dispatch_value(td_off_);
        }
        return;
      }

      case Phase::AnnLen: {
        const bool done = step_var_uint(b, offset);
        if (fatal_ || !done) return;
        const std::uint64_t region_len = vu_val_;
        const std::uint64_t region_start = pos_;
        if (region_len > ann_end_ - region_start) {
          fail(ErrorCode::AnnotationRegionOverflow, ann_len_start_,
               "annotation list region exceeds wrapper payload");
          return;
        }
        ann_list_end_ = region_start + region_len;
        Event begin{};
        begin.kind = EventKind::AnnotationListBegin;
        begin.offset = ann_len_start_;
        begin.end = ann_list_end_;
        begin.length = region_len;
        emit(begin);
        vu_reset(pos_);
        if (region_len == 0) {
          ann_stage_ = 2;
          ann_inner_seen_ = false;
          phase_ = Phase::Td;
        } else {
          phase_ = Phase::AnnList;
        }
        return;
      }

      case Phase::AnnList: {
        if (offset >= ann_list_end_) {
          fail(ErrorCode::AnnotationRegionOverflow, offset,
               "annotation SID escapes annotation region");
          return;
        }
        const bool done = step_var_uint(b, offset);
        if (fatal_ || !done) return;
        const std::uint32_t sid = static_cast<std::uint32_t>(vu_val_);
        if (vu_val_ > lim_.max_symbol_id) {
          fail(ErrorCode::SymbolIdOutOfRange, vu_start_, "annotation symbol id above ceiling");
          return;
        }
        std::string_view text = sym_.resolve(sid);
        if (text.empty()) {
          fail(ErrorCode::SymbolIdUndefined, vu_start_, "undefined annotation symbol id");
          return;
        }
        if (sid == 3) ann_is_lst_ = true;
        Event a{};
        a.kind = EventKind::Annotation;
        a.type = IonType::Annotation;
        a.offset = vu_start_;
        a.end = pos_;
        a.sid = sid;
        a.text = text;
        emit(a);
        if (pos_ > ann_list_end_) {
          fail(ErrorCode::AnnotationRegionOverflow, vu_start_,
               "annotation SID varint crosses annotation region");
          return;
        }
        if (pos_ == ann_list_end_) {
          Event end{};
          end.kind = EventKind::AnnotationListEnd;
          end.offset = ann_list_end_;
          emit(end);
          ann_stage_ = 2;
          ann_inner_seen_ = false;
          phase_ = Phase::Td;
        } else {
          vu_reset(pos_);
        }
        return;
      }

      case Phase::FieldName: {
        IonFrame& frame = ws_.frames[ws_.depth - 1];
        if (offset >= frame.end) {
          fail(ErrorCode::Truncated, offset, "field name crosses struct boundary");
          return;
        }
        const bool done = step_var_uint(b, offset);
        if (fatal_ || !done) return;
        const std::uint32_t sid = static_cast<std::uint32_t>(vu_val_);
        if (vu_val_ > lim_.max_symbol_id) {
          fail(ErrorCode::SymbolIdOutOfRange, vu_start_, "field symbol id above ceiling");
          return;
        }
        std::string_view text = sym_.resolve(sid);
        if (text.empty()) {
          fail(ErrorCode::SymbolIdUndefined, vu_start_, "undefined struct field name");
          return;
        }
        frame.field_sid = sid;
        Event f{};
        f.kind = EventKind::FieldName;
        f.type = IonType::Struct;
        f.offset = vu_start_;
        f.end = pos_;
        f.sid = sid;
        f.text = text;
        emit(f);
        if (pos_ >= frame.end) {
          fail(ErrorCode::Truncated, pos_, "struct field missing its value");
          return;
        }
        phase_ = Phase::Td;
        return;
      }

      case Phase::Payload: {
        --payload_remaining_;
        if (type_ == static_cast<std::uint8_t>(IonType::String)) {
          check_utf8_byte(b, offset);
          if (fatal_) return;
        }
        ws_.slice[ws_.slice_len++] = b;
        const bool last = (payload_remaining_ == 0);
        if (ws_.slice_len == slice_cap_) {
          emit_slice(ws_.slice_len, last);
          if (fatal_) return;
          ws_.slice_len = 0;
        }
        if (last) {
          if (ws_.slice_len > 0) emit_slice(ws_.slice_len, true);
          if (fatal_) return;
          complete_byte_payload(td_off_);
        }
        return;
      }

      case Phase::SymName: {
        --payload_remaining_;
        check_utf8_byte(b, offset);
        if (fatal_) return;
        if (!sym_.push_capture_byte(b)) {
          fail(ErrorCode::SymbolTableLimit, offset, "symbol table text arena full");
          return;
        }
        if (payload_remaining_ == 0) finish_sym_name(td_off_);
        return;
      }

      case Phase::ImportName: {
        --payload_remaining_;
        check_utf8_byte(b, offset);
        if (fatal_) return;
        if (ws_.import_name_len < IonWorkspace::kImportNameCap) {
          ws_.import_name[ws_.import_name_len++] = static_cast<char>(b);
        } else {
          ws_.import_name_len = IonWorkspace::kImportNameCap + 1;
        }
        if (payload_remaining_ == 0) finish_import_name(td_off_);
        return;
      }

      case Phase::IntFixed: {
        --num_remaining_;
        if (num_first_byte_) {
          num_first_byte_ = false;
          num_negative_ = (b & 0x80u) != 0;
          dec_init(b & 0x7Fu);
        } else {
          dec_mul256_add(b, offset);
          if (fatal_) return;
        }
        if (num_remaining_ == 0) finish_int_fixed(td_off_);
        return;
      }

      case Phase::SymUInt: {
        --num_remaining_;
        if (sym_u_ > (UINT64_MAX - b) / 256u) {
          fail(ErrorCode::SymbolIdOutOfRange, offset, "symbol id integer overflow");
          return;
        }
        sym_u_ = sym_u_ * 256u + b;
        ++sym_bytes_;
        if (num_remaining_ == 0) finish_symbol_value();
        return;
      }

      case Phase::FloatFixed: {
        --num_remaining_;
        float_bytes_[float_count_++] = b;
        if (num_remaining_ == 0) finish_float();
        return;
      }

      case Phase::DecExp: {
        const bool done = step_var_int(b, offset);
        if (fatal_ || !done) return;
        dec_exp_ = vi_value_;
        num_mode_ = 2;
        num_remaining_ = payload_len_ - static_cast<std::uint64_t>(vi_bytes_);
        num_first_byte_ = true;
        num_negative_ = false;
        ws_.dec_count = 0;
        phase_ = Phase::IntFixed;
        if (num_remaining_ == 0) finish_int_fixed(td_off_);
        return;
      }

      case Phase::TsOffset: {
        const bool done = step_var_int(b, offset);
        if (fatal_ || !done) return;
        ts_.offset_minutes = vi_value_;
        ts_.bytes_left -= vi_bytes_;
        if (ts_.bytes_left == 0) {
          fail(ErrorCode::InvalidTimestamp, value_end_, "timestamp missing year");
          return;
        }
        vu_reset(pos_);
        phase_ = Phase::TsYear;
        return;
      }

      case Phase::TsYear:
      case Phase::TsMonth:
      case Phase::TsDay:
      case Phase::TsHour:
      case Phase::TsMinute:
      case Phase::TsSecond: {
        const bool done = step_var_uint(b, offset);
        if (fatal_ || !done) return;
        ts_.bytes_left -= vu_bytes_;
        const std::uint64_t value = vu_val_;
        const std::uint64_t field_start = vu_start_;
        const Phase cur = phase_;
        auto finish_ts = [&](std::uint8_t precision) {
          emit_timestamp(precision, {});
          finish_value(td_off_);
        };
        switch (cur) {
          case Phase::TsYear:
            if (value > 9999) { fail(ErrorCode::InvalidTimestamp, field_start, "year out of range"); return; }
            ts_.year = value;
            if (ts_.bytes_left == 0) { finish_ts(0); return; }
            vu_reset(pos_); phase_ = Phase::TsMonth; return;
          case Phase::TsMonth:
            if (value < 1 || value > 12) { fail(ErrorCode::InvalidTimestamp, field_start, "month out of range"); return; }
            ts_.month = value;
            if (ts_.bytes_left == 0) { finish_ts(1); return; }
            vu_reset(pos_); phase_ = Phase::TsDay; return;
          case Phase::TsDay:
            if (value < 1 || value > 31) { fail(ErrorCode::InvalidTimestamp, field_start, "day out of range"); return; }
            ts_.day = value;
            if (ts_.bytes_left == 0) { finish_ts(2); return; }
            vu_reset(pos_); phase_ = Phase::TsHour; return;
          case Phase::TsHour:
            if (value > 23) { fail(ErrorCode::InvalidTimestamp, field_start, "hour out of range"); return; }
            ts_.hour = value;
            if (ts_.bytes_left == 0) { fail(ErrorCode::InvalidTimestamp, value_end_, "hour requires minute"); return; }
            vu_reset(pos_); phase_ = Phase::TsMinute; return;
          case Phase::TsMinute:
            if (value > 59) { fail(ErrorCode::InvalidTimestamp, field_start, "minute out of range"); return; }
            ts_.minute = value;
            if (ts_.bytes_left == 0) { finish_ts(3); return; }
            vu_reset(pos_); phase_ = Phase::TsSecond; return;
          case Phase::TsSecond:
            if (value > 60) { fail(ErrorCode::InvalidTimestamp, field_start, "second out of range"); return; }
            ts_.second = value;
            if (ts_.bytes_left == 0) { finish_ts(4); return; }
            vi_reset(pos_); phase_ = Phase::TsFracExp; return;
          default:
            fail(ErrorCode::InvalidTimestamp, field_start, "unexpected timestamp field");
            return;
        }
        return;
      }

      case Phase::TsFracExp: {
        const bool done = step_var_int(b, offset);
        if (fatal_ || !done) return;
        ts_.frac_exp = vi_value_;
        ts_.bytes_left -= vi_bytes_;
        if (ts_.bytes_left == 0) {
          emit_timestamp(5, std::string_view("0"));
          finish_value(td_off_);
          return;
        }
        num_mode_ = 3;
        num_remaining_ = ts_.bytes_left;
        num_first_byte_ = true;
        num_negative_ = false;
        ws_.dec_count = 0;
        phase_ = Phase::IntFixed;
        return;
      }

      case Phase::Skip: {
        --payload_remaining_;
        if (payload_remaining_ == 0) finish_value(td_off_);
        return;
      }
    }
  }

  void route_up() {
    while (ws_.depth > 0 && pos_ == ws_.frames[ws_.depth - 1].end) {
      const IonFrame closed = ws_.frames[ws_.depth - 1];
      Event end{};
      end.kind = EventKind::ContainerEnd;
      end.type = static_cast<IonType>(closed.kind);
      end.offset = closed.end;
      emit(end);
      ws_.depth--;

      if ((closed.flags & kFrameLst) != 0) {
        Event upd{};
        upd.kind = EventKind::SymbolTableUpdate;
        upd.offset = closed.td_offset;
        upd.end = closed.end;
        upd.sid = sym_.next_sid();
        emit(upd);
      }
      if ((closed.flags & kFrameImportReset) != 0) {
        sym_.reset_system();
        Event rst{};
        rst.kind = EventKind::SymbolTableReset;
        rst.offset = closed.td_offset;
        rst.u64 = 1; // 1 = import of system symbol table
        emit(rst);
      }
      // Closing the direct inner container of an annotation wrapper ends the
      // wrapper payload exactly at ann_end_.
      if (ann_stage_ == 2 && ws_.depth == ann_inner_depth_) {
        if (pos_ != ann_end_) {
          fail(ErrorCode::AnnotationTrailingBytes, pos_,
               "inner value does not fill annotation wrapper");
          return;
        }
        ann_stage_ = 0;
        ann_is_lst_ = false;
        ann_inner_seen_ = false;
        ann_inner_depth_ = 0;
      }
    }
    if (fatal_) return;
    if (ws_.depth == 0) {
      phase_ = Phase::Td;
    } else {
      const IonFrame& top = ws_.frames[ws_.depth - 1];
      phase_ = (top.kind == static_cast<std::uint8_t>(IonType::Struct))
                   ? Phase::FieldName
                   : Phase::Td;
      if (phase_ == Phase::FieldName) vu_reset(pos_);
    }
  }

  void finish_value(std::uint64_t td_offset) {
    if (fatal_) return;
    // A leaf that is the direct inner value of the current annotation wrapper.
    if (ann_stage_ == 2 && ws_.depth == ann_inner_depth_) {
      if (pos_ != ann_end_) {
        fail(ErrorCode::AnnotationTrailingBytes, pos_,
             "inner value does not reach annotation wrapper end");
        return;
      }
      ann_stage_ = 0;
      ann_is_lst_ = false;
      ann_inner_seen_ = false;
      ann_inner_depth_ = 0;
      route_up();
      return;
    }
    route_up();
    (void)td_offset;
  }
};

// Type-name helper for diagnostics / traces.
inline const char* ion_type_name(IonType type) {
  switch (type) {
    case IonType::Null: return "null";
    case IonType::Bool: return "bool";
    case IonType::Int: return "int";
    case IonType::Float: return "float";
    case IonType::Decimal: return "decimal";
    case IonType::Timestamp: return "timestamp";
    case IonType::String: return "string";
    case IonType::Symbol: return "symbol";
    case IonType::Blob: return "blob";
    case IonType::Clob: return "clob";
    case IonType::Struct: return "struct";
    case IonType::List: return "list";
    case IonType::SExpression: return "sexp";
    case IonType::Annotation: return "annotation";
    case IonType::Reserved14: return "reserved14";
    case IonType::Reserved15: return "reserved15";
  }
  return "unknown";
}

inline const char* event_kind_name(EventKind kind) {
  switch (kind) {
    case EventKind::VersionMarker: return "version_marker";
    case EventKind::SymbolTableReset: return "symtab_reset";
    case EventKind::SymbolDeclared: return "sym_declared";
    case EventKind::SymbolTableUpdate: return "symtab_update";
    case EventKind::AnnotationListBegin: return "annot_begin";
    case EventKind::Annotation: return "annotation";
    case EventKind::AnnotationListEnd: return "annot_end";
    case EventKind::FieldName: return "field";
    case EventKind::ContainerBegin: return "container_begin";
    case EventKind::ContainerEnd: return "container_end";
    case EventKind::NullValue: return "null";
    case EventKind::BoolValue: return "bool";
    case EventKind::IntValue: return "int";
    case EventKind::FloatValue: return "float";
    case EventKind::DecimalValue: return "decimal";
    case EventKind::TimestampValue: return "timestamp";
    case EventKind::SymbolValue: return "symbol";
    case EventKind::Padding: return "padding";
    case EventKind::ValueBegin: return "value_begin";
    case EventKind::PayloadSlice: return "slice";
    case EventKind::ValueEnd: return "value_end";
  }
  return "unknown";
}

inline const char* error_code_name(ErrorCode code) {
  switch (code) {
    case ErrorCode::Ok: return "ok";
    case ErrorCode::Truncated: return "truncated";
    case ErrorCode::IllegalVersionMarker: return "illegal_version_marker";
    case ErrorCode::InvalidTypeDescriptor: return "invalid_type_descriptor";
    case ErrorCode::InvalidBoolLength: return "invalid_bool_length";
    case ErrorCode::NonCanonicalVarInt: return "non_canonical_varint";
    case ErrorCode::VarIntOverflow: return "varint_overflow";
    case ErrorCode::LengthOverflow: return "length_overflow";
    case ErrorCode::SymbolIdOutOfRange: return "symbol_id_out_of_range";
    case ErrorCode::SymbolIdUndefined: return "symbol_id_undefined";
    case ErrorCode::SymbolTableLimit: return "symbol_table_limit";
    case ErrorCode::NestedAnnotation: return "nested_annotation";
    case ErrorCode::AnnotationRegionOverflow: return "annotation_region_overflow";
    case ErrorCode::AnnotationNotStruct: return "annotation_not_struct";
    case ErrorCode::ValueCrossesBoundary: return "value_crosses_boundary";
    case ErrorCode::AnnotationTrailingBytes: return "annotation_trailing_bytes";
    case ErrorCode::InvalidUtf8: return "invalid_utf8";
    case ErrorCode::InvalidFloatLength: return "invalid_float_length";
    case ErrorCode::InvalidTimestamp: return "invalid_timestamp";
    case ErrorCode::NumericLimit: return "numeric_limit";
    case ErrorCode::DepthExceeded: return "depth_exceeded";
    case ErrorCode::DecoderStopped: return "decoder_stopped";
  }
  return "unknown";
}

} // namespace ion
