#include "pdfsec_internal.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <set>
#include <utility>

namespace pdfsec::detail {

namespace {

constexpr std::size_t kEofMarkerLength = 5;  // "%%EOF"

bool token_boundary(std::uint8_t c) {
  return is_pdf_whitespace(c) || is_pdf_delimiter(c);
}

}  // namespace

// ---------------------------------------------------------------------------
// Lexical helpers
// ---------------------------------------------------------------------------

bool is_pdf_whitespace(std::uint8_t c) {
  return c == 0x00 || c == 0x09 || c == 0x0A || c == 0x0C ||
         c == 0x0D || c == 0x20;
}

bool is_pdf_delimiter(std::uint8_t c) {
  return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' ||
         c == ']' || c == '{' || c == '}' || c == '/' || c == '%';
}

bool is_ascii_digit(std::uint8_t c) { return c >= '0' && c <= '9'; }

bool is_hex_digit(std::uint8_t c) {
  return is_ascii_digit(c) || (c >= 'a' && c <= 'f') ||
         (c >= 'A' && c <= 'F');
}

int hex_nibble(std::uint8_t c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return 0;
}

// ---------------------------------------------------------------------------
// PdfDict / PdfValue
// ---------------------------------------------------------------------------

const PdfValue* PdfDict::find(const std::string& key) const {
  const PdfDictEntry* entry = find_entry(key);
  return entry != nullptr ? &entry->value : nullptr;
}

const PdfDictEntry* PdfDict::find_entry(const std::string& key) const {
  for (const PdfDictEntry& entry : entries) {
    if (entry.key == key) return &entry;
  }
  return nullptr;
}

std::vector<const PdfDictEntry*> PdfDict::find_all(
    const std::string& key) const {
  std::vector<const PdfDictEntry*> result;
  for (const PdfDictEntry& entry : entries) {
    if (entry.key == key) result.push_back(&entry);
  }
  return result;
}

const std::string* PdfDict::name_of(const std::string& key) const {
  const PdfValue* value = find(key);
  if (value != nullptr && value->type == ValueType::Name) return &value->name;
  return nullptr;
}

const PdfRef* PdfDict::ref_of(const std::string& key) const {
  const PdfValue* value = find(key);
  if (value != nullptr && value->type == ValueType::Ref) return &value->ref;
  return nullptr;
}

PdfValue PdfValue::make_ref(int number, int generation) {
  PdfValue value;
  value.type = ValueType::Ref;
  value.ref = PdfRef{number, generation};
  return value;
}

bool values_equal(const PdfValue& a, const PdfValue& b) {
  if (a.type != b.type) {
    if (a.type == ValueType::Integer && b.type == ValueType::Real) {
      return static_cast<double>(a.integer) == b.real;
    }
    if (a.type == ValueType::Real && b.type == ValueType::Integer) {
      return a.real == static_cast<double>(b.integer);
    }
    return false;
  }
  switch (a.type) {
    case ValueType::Null:
      return true;
    case ValueType::Boolean:
      return a.boolean == b.boolean;
    case ValueType::Integer:
      return a.integer == b.integer;
    case ValueType::Real:
      return a.real == b.real;
    case ValueType::Name:
      return a.name == b.name;
    case ValueType::String:
      return a.string.bytes == b.string.bytes;
    case ValueType::Ref:
      return a.ref.number == b.ref.number &&
             a.ref.generation == b.ref.generation;
    case ValueType::Array: {
      if (!a.array || !b.array || a.array->items.size() != b.array->items.size())
        return false;
      for (std::size_t i = 0; i < a.array->items.size(); ++i) {
        if (!values_equal(a.array->items[i], b.array->items[i])) return false;
      }
      return true;
    }
    case ValueType::Dict: {
      if (!a.dict || !b.dict) return a.dict == b.dict;
      for (const PdfDictEntry& old_entry : a.dict->entries) {
        const PdfDictEntry* new_entry = b.dict->find_entry(old_entry.key);
        if (new_entry == nullptr) return false;
        if (!values_equal(old_entry.value, new_entry->value)) return false;
      }
      for (const PdfDictEntry& new_entry : b.dict->entries) {
        if (a.dict->find_entry(new_entry.key) == nullptr) return false;
      }
      return true;
    }
  }
  return false;
}

// ---------------------------------------------------------------------------
// Reader
// ---------------------------------------------------------------------------

Reader::Reader(const std::uint8_t* data, std::size_t size, std::size_t start)
    : data_(data), size_(size), pos_(start <= size ? start : size) {}

bool Reader::at_end() const { return pos_ >= size_; }
std::size_t Reader::pos() const { return pos_; }
void Reader::seek(std::size_t p) { pos_ = p <= size_ ? p : size_; }

std::uint8_t Reader::peek(std::size_t ahead) const {
  const std::size_t index = pos_ + ahead;
  if (index >= size_ || index < pos_) return 0;
  return data_[index];
}

std::uint8_t Reader::get() {
  if (pos_ >= size_) return 0;
  return data_[pos_++];
}

bool Reader::starts_with(std::size_t at, const char* token) const {
  const std::size_t length = std::strlen(token);
  if (at > size_ || length > size_ - at) return false;
  for (std::size_t i = 0; i < length; ++i) {
    if (data_[at + i] != static_cast<std::uint8_t>(token[i])) return false;
  }
  return true;
}

bool Reader::consume_literal(const char* token) {
  const std::size_t length = std::strlen(token);
  if (!starts_with(pos_, token)) return false;
  pos_ += length;
  return true;
}

bool Reader::consume_keyword(const char* token) {
  const std::size_t length = std::strlen(token);
  if (!starts_with(pos_, token)) return false;
  const std::size_t after = pos_ + length;
  if (after < size_ && !token_boundary(data_[after])) return false;
  pos_ = after;
  return true;
}

void Reader::skip_whitespace_and_comments() {
  for (;;) {
    while (pos_ < size_ && is_pdf_whitespace(data_[pos_])) ++pos_;
    if (pos_ < size_ && data_[pos_] == '%') {
      while (pos_ < size_ && data_[pos_] != '\n' && data_[pos_] != '\r')
        ++pos_;
    } else {
      break;
    }
  }
}

bool Reader::parse_name(std::string& decoded, std::size_t* key_offset) {
  if (pos_ >= size_ || data_[pos_] != '/') return false;
  const std::size_t slash_offset = pos_;
  ++pos_;
  std::string raw;
  while (pos_ < size_ && !is_pdf_whitespace(data_[pos_]) &&
         !is_pdf_delimiter(data_[pos_])) {
    raw.push_back(static_cast<char>(data_[pos_]));
    ++pos_;
  }
  decoded.clear();
  for (std::size_t i = 0; i < raw.size();) {
    if (raw[i] == '#' && i + 2 < raw.size() &&
        is_hex_digit(static_cast<std::uint8_t>(raw[i + 1])) &&
        is_hex_digit(static_cast<std::uint8_t>(raw[i + 2]))) {
      const int high = hex_nibble(static_cast<std::uint8_t>(raw[i + 1]));
      const int low = hex_nibble(static_cast<std::uint8_t>(raw[i + 2]));
      decoded.push_back(static_cast<char>((high << 4) | low));
      i += 3;
    } else {
      decoded.push_back(raw[i]);
      ++i;
    }
  }
  if (key_offset != nullptr) *key_offset = slash_offset;
  return true;
}

bool Reader::parse_hex_string(PdfString& out) {
  if (pos_ >= size_ || data_[pos_] != '<' || peek(1) == '<') return false;
  out.is_hex = true;
  out.open_offset = pos_;
  ++pos_;  // consume '<'
  int pending_nibble = -1;
  while (pos_ < size_) {
    const std::uint8_t c = data_[pos_];
    if (c == '>') {
      out.close_offset = pos_;
      ++pos_;
      if (pending_nibble >= 0) {
        out.bytes.push_back(
            static_cast<std::uint8_t>(pending_nibble << 4));
      }
      return true;
    }
    if (is_pdf_whitespace(c)) {
      ++pos_;
      continue;
    }
    if (is_hex_digit(c)) {
      const int nibble = hex_nibble(c);
      if (pending_nibble < 0) {
        pending_nibble = nibble;
      } else {
        out.bytes.push_back(
            static_cast<std::uint8_t>((pending_nibble << 4) | nibble));
        pending_nibble = -1;
      }
      ++pos_;
      continue;
    }
    out.had_illegal_hex_char = true;
    out.illegal_hex_offset = pos_;
    parse_error = true;
    error_message = "illegal character inside hex string";
    while (pos_ < size_ && data_[pos_] != '>') ++pos_;
    if (pos_ < size_) {
      out.close_offset = pos_;
      ++pos_;
    }
    return true;
  }
  parse_error = true;
  error_message = "unterminated hex string";
  return false;
}

bool Reader::parse_literal_string(PdfString& out) {
  if (pos_ >= size_ || data_[pos_] != '(') return false;
  out.open_offset = pos_;
  ++pos_;
  int depth = 1;
  while (pos_ < size_) {
    std::uint8_t c = get();
    if (c == '\\') {
      if (pos_ >= size_) break;
      const std::uint8_t esc = get();
      switch (esc) {
        case 'n': out.bytes.push_back('\n'); break;
        case 'r': out.bytes.push_back('\r'); break;
        case 't': out.bytes.push_back('\t'); break;
        case 'b': out.bytes.push_back(0x08); break;
        case 'f': out.bytes.push_back(0x0C); break;
        case '(': out.bytes.push_back('('); break;
        case ')': out.bytes.push_back(')'); break;
        case '\\': out.bytes.push_back('\\'); break;
        case '\n': break;
        case '\r':
          if (peek() == '\n') get();
          break;
        default:
          if (esc >= '0' && esc <= '7') {
            int value = esc - '0';
            for (int k = 0; k < 2 && pos_ < size_; ++k) {
              const std::uint8_t digit = peek();
              if (digit < '0' || digit > '7') break;
              value = (value << 3) | (digit - '0');
              get();
            }
            out.bytes.push_back(static_cast<std::uint8_t>(value & 0xFF));
          } else {
            out.bytes.push_back(esc);
          }
          break;
      }
      continue;
    }
    if (c == '(') {
      ++depth;
      out.bytes.push_back(c);
    } else if (c == ')') {
      --depth;
      if (depth == 0) {
        out.close_offset = pos_ - 1;
        return true;
      }
      out.bytes.push_back(c);
    } else {
      out.bytes.push_back(c);
    }
  }
  parse_error = true;
  error_message = "unterminated literal string";
  return false;
}

bool Reader::parse_number(PdfValue& out) {
  const std::size_t start = pos_;
  bool negative = false;
  if (peek() == '+' || peek() == '-') {
    negative = peek() == '-';
    ++pos_;
  }
  std::uint64_t magnitude = 0;
  bool any_digit = false;
  bool overflow = false;
  while (pos_ < size_ && is_ascii_digit(data_[pos_])) {
    any_digit = true;
    const std::uint64_t digit = static_cast<std::uint64_t>(data_[pos_] - '0');
    if (magnitude > (std::numeric_limits<std::uint64_t>::max() - digit) / 10)
      overflow = true;
    magnitude = magnitude * 10 + digit;
    ++pos_;
  }
  bool is_real = false;
  double fraction = 0.0;
  int fraction_digits = 0;
  if (peek() == '.') {
    const std::size_t dot = pos_;
    ++pos_;
    while (pos_ < size_ && is_ascii_digit(data_[pos_])) {
      fraction = fraction * 10.0 +
                 static_cast<double>(data_[pos_] - '0');
      ++fraction_digits;
      ++pos_;
    }
    if (fraction_digits > 0) is_real = true;
    else pos_ = dot;  // lone dot is not a decimal point
  }
  if (!any_digit && !is_real) {
    seek(start);
    return false;
  }
  out.number_overflow = overflow;
  if (is_real) {
    double scale = 1.0;
    for (int i = 0; i < fraction_digits; ++i) scale *= 10.0;
    const double value = static_cast<double>(magnitude) + fraction / scale;
    out.type = ValueType::Real;
    out.real = negative ? -value : value;
    out.integer = 0;
  } else {
    out.type = ValueType::Integer;
    if (overflow || magnitude >
                        static_cast<std::uint64_t>(
                            std::numeric_limits<std::int64_t>::max()) +
                            (negative ? 1U : 0U)) {
      out.integer = negative ? std::numeric_limits<std::int64_t>::min()
                             : std::numeric_limits<std::int64_t>::max();
    } else {
      const std::int64_t signed_magnitude =
          static_cast<std::int64_t>(magnitude);
      out.integer = negative ? -signed_magnitude : signed_magnitude;
    }
    out.real = 0.0;
  }
  return true;
}

bool Reader::parse_array(PdfArray& out) {
  if (pos_ >= size_ || data_[pos_] != '[') return false;
  ++pos_;
  for (;;) {
    skip_whitespace_and_comments();
    if (pos_ >= size_) {
      parse_error = true;
      error_message = "unterminated array";
      return false;
    }
    if (data_[pos_] == ']') {
      ++pos_;
      return true;
    }
    PdfValue item;
    if (!parse_value(item)) return false;
    out.items.push_back(std::move(item));
  }
}

bool Reader::parse_dict(PdfDict& out) {
  if (pos_ + 1 >= size_ || data_[pos_] != '<' || data_[pos_ + 1] != '<')
    return false;
  pos_ += 2;
  for (;;) {
    skip_whitespace_and_comments();
    if (pos_ >= size_) {
      parse_error = true;
      error_message = "unterminated dictionary";
      return false;
    }
    if (data_[pos_] == '>' && peek(1) == '>') {
      pos_ += 2;
      return true;
    }
    if (data_[pos_] != '/') {
      parse_error = true;
      error_message = "expected dictionary key name";
      return false;
    }
    PdfDictEntry entry;
    if (!parse_name(entry.key, &entry.key_offset)) return false;
    skip_whitespace_and_comments();
    if (!parse_value(entry.value)) return false;
    bool duplicate = false;
    for (const PdfDictEntry& existing : out.entries) {
      if (existing.key == entry.key) {
        duplicate = true;
        break;
      }
    }
    if (duplicate) out.duplicate_keys.push_back(entry.key);
    out.entries.push_back(std::move(entry));
  }
}

bool Reader::parse_value(PdfValue& out) {
  skip_whitespace_and_comments();
  if (at_end()) return false;
  const std::uint8_t c = peek();
  if (c == '<' && peek(1) == '<') {
    auto dict = std::make_shared<PdfDict>();
    if (!parse_dict(*dict)) return false;
    out.type = ValueType::Dict;
    out.dict = std::move(dict);
    return true;
  }
  if (c == '<') {
    out = PdfValue{};
    out.type = ValueType::String;
    return parse_hex_string(out.string);
  }
  if (c == '(') {
    out = PdfValue{};
    out.type = ValueType::String;
    return parse_literal_string(out.string);
  }
  if (c == '[') {
    auto array = std::make_shared<PdfArray>();
    if (!parse_array(*array)) return false;
    out.type = ValueType::Array;
    out.array = std::move(array);
    return true;
  }
  if (c == '/') {
    out = PdfValue{};
    out.type = ValueType::Name;
    return parse_name(out.name);
  }
  if (consume_keyword("true")) {
    out = PdfValue{};
    out.type = ValueType::Boolean;
    out.boolean = true;
    return true;
  }
  if (consume_keyword("false")) {
    out = PdfValue{};
    out.type = ValueType::Boolean;
    out.boolean = false;
    return true;
  }
  if (consume_keyword("null")) {
    out = PdfValue{};
    out.type = ValueType::Null;
    return true;
  }
  if (is_ascii_digit(c) || c == '+' || c == '-' || c == '.') {
    PdfValue number;
    if (!parse_number(number)) return false;
    const std::size_t after_first = pos_;
    Reader lookahead(data_, size_, pos_);
    lookahead.skip_whitespace_and_comments();
    PdfValue generation;
    if (lookahead.parse_number(generation) &&
        generation.type == ValueType::Integer) {
      lookahead.skip_whitespace_and_comments();
      if (lookahead.consume_keyword("R")) {
        out = PdfValue::make_ref(static_cast<int>(number.integer),
                                 static_cast<int>(generation.integer));
        seek(lookahead.pos());
        return true;
      }
    }
    seek(after_first);
    out = std::move(number);
    return true;
  }
  parse_error = true;
  error_message = "unexpected token";
  return false;
}

// ---------------------------------------------------------------------------
// Findings
// ---------------------------------------------------------------------------

void add_finding(Report& report, FindingCode code, Severity severity,
                 std::string message, std::size_t offset,
                 int object_number, int revision) {
  Finding finding;
  finding.code = code;
  finding.severity = severity;
  finding.message = std::move(message);
  finding.offset = offset;
  finding.object_number = object_number;
  finding.revision = revision;
  report.findings.push_back(std::move(finding));
}

void add_finding(ParsedPdf& pdf, FindingCode code, Severity severity,
                 std::string message, std::size_t offset,
                 int object_number, int revision) {
  Finding finding;
  finding.code = code;
  finding.severity = severity;
  finding.message = std::move(message);
  finding.offset = offset;
  finding.object_number = object_number;
  finding.revision = revision;
  pdf.findings.push_back(std::move(finding));
}

// ---------------------------------------------------------------------------
// Revision / xref chain parsing
// ---------------------------------------------------------------------------

namespace {

bool parse_object_header_at(Reader& reader, int& number, int& generation) {
  const std::size_t start = reader.pos();
  PdfValue first;
  if (!reader.parse_number(first) || first.type != ValueType::Integer) {
    reader.seek(start);
    return false;
  }
  reader.skip_whitespace_and_comments();
  PdfValue second;
  if (!reader.parse_number(second) || second.type != ValueType::Integer) {
    reader.seek(start);
    return false;
  }
  reader.skip_whitespace_and_comments();
  if (!reader.consume_keyword("obj")) {
    reader.seek(start);
    return false;
  }
  number = static_cast<int>(first.integer);
  generation = static_cast<int>(second.integer);
  return true;
}

std::size_t find_token(const std::uint8_t* data, std::size_t size,
                       const char* token, std::size_t from) {
  const std::size_t length = std::strlen(token);
  if (from > size || length > size - from) return std::string::npos;
  for (std::size_t i = from; i + length <= size; ++i) {
    bool match = true;
    for (std::size_t j = 0; j < length; ++j) {
      if (data[i + j] != static_cast<std::uint8_t>(token[j])) {
        match = false;
        break;
      }
    }
    if (match) return i;
  }
  return std::string::npos;
}

void parse_xref_stream_entries(Revision& revision, ParsedPdf& pdf,
                               Reader& header_reader) {
  if (!revision.trailer) return;
  const PdfValue* width_value = revision.trailer->find("W");
  if (width_value == nullptr || width_value->type != ValueType::Array ||
      !width_value->array || width_value->array->items.size() != 3) {
    return;
  }
  std::int64_t widths[3] = {0, 0, 0};
  for (int i = 0; i < 3; ++i) {
    const PdfValue& item = width_value->array->items[static_cast<std::size_t>(i)];
    if (item.type != ValueType::Integer) return;
    widths[i] = item.integer;
  }
  if (widths[0] < 0 || widths[1] < 0 || widths[2] < 0) return;

  const PdfValue* filter = revision.trailer->find("Filter");
  if (filter != nullptr) return;  // compressed stream: no inflate dependency

  // Locate the stream data right after the XRef object dictionary.
  Reader stream_reader(pdf.data, pdf.size, header_reader.pos());
  stream_reader.skip_whitespace_and_comments();
  if (!stream_reader.consume_keyword("stream")) return;
  if (stream_reader.peek() == '\r' && stream_reader.peek(1) == '\n')
    stream_reader.seek(stream_reader.pos() + 2);
  else if (stream_reader.peek() == '\r' || stream_reader.peek() == '\n')
    stream_reader.seek(stream_reader.pos() + 1);

  std::size_t data_start = stream_reader.pos();
  std::size_t data_length = 0;
  if (const PdfValue* length_value = revision.trailer->find("Length")) {
    if (length_value->type == ValueType::Integer && length_value->integer > 0) {
      data_length = static_cast<std::size_t>(length_value->integer);
    }
  }
  if (data_length == 0) {
    const std::size_t end = find_token(pdf.data, pdf.size, "endstream",
                                       data_start);
    if (end == std::string::npos || end < data_start) return;
    data_length = end - data_start;
    if (data_length > 0 && (pdf.data[data_start + data_length - 1] == '\n' ||
                            pdf.data[data_start + data_length - 1] == '\r'))
      --data_length;
  }
  if (data_start + data_length > pdf.size) return;

  std::int64_t index_pairs[256];
  int pair_count = 0;
  const PdfValue* index_value = revision.trailer->find("Index");
  if (index_value != nullptr && index_value->type == ValueType::Array &&
      index_value->array) {
    for (const PdfValue& item : index_value->array->items) {
      if (item.type != ValueType::Integer || pair_count >= 256) break;
      index_pairs[pair_count++] = item.integer;
    }
  }
  if (pair_count == 0) {
    index_pairs[0] = 0;
    index_pairs[1] = revision.has_size ? revision.size_value : 0;
    pair_count = 2;
  }

  std::size_t cursor = data_start;
  for (int p = 0; p + 1 < pair_count; p += 2) {
    const std::int64_t first = index_pairs[p];
    const std::int64_t count = index_pairs[p + 1];
    for (std::int64_t i = 0; i < count; ++i) {
      std::int64_t fields[3] = {0, 0, 0};
      for (int f = 0; f < 3; ++f) {
        const std::int64_t width = widths[f];
        if (width <= 0) continue;
        if (cursor + static_cast<std::size_t>(width) > data_start + data_length)
          return;
        std::int64_t value = 0;
        for (std::int64_t b = 0; b < width; ++b) {
          value = (value << 8) |
                  static_cast<std::int64_t>(pdf.data[cursor++]);
        }
        fields[f] = value;
      }
      XrefEntry entry;
      entry.object_number = static_cast<int>(first + i);
      entry.generation = static_cast<int>(fields[2]);
      entry.offset = fields[1];
      entry.in_use = fields[0] != 0;
      revision.entries.push_back(entry);
    }
  }
}

void parse_traditional_xref(Revision& revision, ParsedPdf& pdf,
                            std::size_t offset) {
  Reader reader(pdf.data, pdf.size, offset);
  if (!reader.consume_keyword("xref")) {
    add_finding(pdf, FindingCode::XrefKeywordMissing, Severity::Critical,
                "startxref target is not a traditional xref table", offset,
                -1, revision.index);
    return;
  }
  reader.skip_whitespace_and_comments();
  for (;;) {
    if (reader.at_end()) break;
    reader.skip_whitespace_and_comments();
    if (reader.starts_with(reader.pos(), "trailer")) break;

    PdfValue first_value;
    PdfValue count_value;
    if (!reader.parse_number(first_value) ||
        first_value.type != ValueType::Integer) {
      add_finding(pdf, FindingCode::XrefEntryMalformed, Severity::Critical,
                  "malformed xref subsection header", reader.pos(), -1,
                  revision.index);
      return;
    }
    reader.skip_whitespace_and_comments();
    if (!reader.parse_number(count_value) ||
        count_value.type != ValueType::Integer || count_value.integer < 0) {
      add_finding(pdf, FindingCode::XrefEntryMalformed, Severity::Critical,
                  "malformed xref subsection count", reader.pos(), -1,
                  revision.index);
      return;
    }
    const int first_object = static_cast<int>(first_value.integer);
    const int entry_count = static_cast<int>(count_value.integer);
    for (int i = 0; i < entry_count; ++i) {
      reader.skip_whitespace_and_comments();
      const std::size_t entry_start = reader.pos();
      PdfValue offset_value;
      PdfValue generation_value;
      if (!reader.parse_number(offset_value) ||
          offset_value.type != ValueType::Integer) {
        add_finding(pdf, FindingCode::XrefEntryMalformed, Severity::Critical,
                    "malformed xref entry offset", entry_start,
                    first_object + i, revision.index);
        return;
      }
      reader.skip_whitespace_and_comments();
      if (!reader.parse_number(generation_value) ||
          generation_value.type != ValueType::Integer) {
        add_finding(pdf, FindingCode::XrefEntryMalformed, Severity::Critical,
                    "malformed xref entry generation", entry_start,
                    first_object + i, revision.index);
        return;
      }
      reader.skip_whitespace_and_comments();
      if (reader.at_end()) {
        add_finding(pdf, FindingCode::XrefEntryMalformed, Severity::Critical,
                    "missing xref entry type", entry_start, first_object + i,
                    revision.index);
        return;
      }
      const char type = static_cast<char>(reader.get());
      XrefEntry entry;
      entry.object_number = first_object + i;
      entry.generation = static_cast<int>(generation_value.integer);
      entry.offset = offset_value.integer;
      entry.in_use = (type == 'n');
      if (type != 'n' && type != 'f') {
        add_finding(pdf, FindingCode::XrefEntryMalformed, Severity::Critical,
                    "invalid xref entry type byte", reader.pos() - 1,
                    first_object + i, revision.index);
        return;
      }
      revision.entries.push_back(entry);
      // Every xref entry is exactly 20 bytes including its EOL marker.
      if (entry_start + 20 <= pdf.size) {
        reader.seek(entry_start + 20);
      }
    }
  }
  reader.skip_whitespace_and_comments();
  if (!reader.consume_keyword("trailer")) {
    add_finding(pdf, FindingCode::XrefKeywordMissing, Severity::Critical,
                "xref table has no trailer dictionary", reader.pos(), -1,
                revision.index);
    return;
  }
  reader.skip_whitespace_and_comments();
  auto trailer = std::make_shared<PdfDict>();
  if (!reader.parse_dict(*trailer)) {
    add_finding(pdf, FindingCode::XrefStreamInvalid, Severity::Critical,
                "malformed trailer dictionary", reader.pos(), -1,
                revision.index);
    return;
  }
  revision.trailer = std::move(trailer);
  revision.xref_parsed = true;
}

void parse_xref_stream(Revision& revision, ParsedPdf& pdf,
                       std::size_t offset) {
  Reader reader(pdf.data, pdf.size, offset);
  int object_number = -1;
  int generation = 0;
  if (!parse_object_header_at(reader, object_number, generation)) {
    add_finding(pdf, FindingCode::StartxrefTargetInvalid, Severity::Critical,
                 "startxref target is neither xref nor an XRef stream object",
                 offset, -1, revision.index);
    return;
  }
  reader.skip_whitespace_and_comments();
  PdfValue object_value;
  if (!reader.parse_value(object_value) ||
      object_value.type != ValueType::Dict || !object_value.dict) {
    add_finding(pdf, FindingCode::XrefStreamInvalid, Severity::Critical,
                "XRef stream object has no dictionary", offset,
                object_number, revision.index);
    return;
  }
  const std::string* type = object_value.dict->name_of("Type");
  if (type == nullptr || *type != "XRef") {
    add_finding(pdf, FindingCode::StartxrefTargetInvalid, Severity::Critical,
                "startxref target object is not an /XRef stream", offset,
                object_number, revision.index);
    return;
  }
  revision.xref_is_stream = true;
  revision.xref_stream_object = object_number;
  revision.trailer = object_value.dict;
  revision.xref_parsed = true;
  parse_xref_stream_entries(revision, pdf, reader);
}

}  // namespace

void parse_revisions(ParsedPdf& pdf) {
  // 1. Enumerate every line-start %%EOF marker.
  for (std::size_t i = 0; i + kEofMarkerLength <= pdf.size; ++i) {
    if (pdf.data[i] != '%') continue;
    if (!Reader(pdf.data, pdf.size).starts_with(i, "%%EOF")) continue;
    const bool line_start =
        i == 0 || pdf.data[i - 1] == '\n' || pdf.data[i - 1] == '\r';
    if (!line_start) continue;
    pdf.eof_markers.push_back(EofMarker{i, i + kEofMarkerLength});
  }
  if (pdf.eof_markers.empty()) {
    add_finding(pdf, FindingCode::MissingEofMarker, Severity::Critical,
                "PDF contains no %%EOF marker");
    return;
  }

  // 2. Enumerate every startxref keyword and its offset integer.
  for (std::size_t i = 0; i + 10 <= pdf.size; ++i) {
    if (pdf.data[i] != 's') continue;
    Reader probe(pdf.data, pdf.size, i);
    if (!probe.consume_keyword("startxref")) continue;
    StartxrefRecord record;
    record.keyword_offset = i;
    Reader number_reader(pdf.data, pdf.size, probe.pos());
    number_reader.skip_whitespace_and_comments();
    record.number_offset = number_reader.pos();
    PdfValue number;
    if (number_reader.parse_number(number) &&
        number.type == ValueType::Integer && !number.number_overflow &&
        number.integer >= 0) {
      record.valid_integer = true;
      record.value = number.integer;
      record.number_length = number_reader.pos() - record.number_offset;
    } else {
      add_finding(pdf, FindingCode::StartxrefNotInteger, Severity::Critical,
                  "startxref offset is not a non-negative integer",
                  record.number_offset);
    }
    pdf.startxrefs.push_back(record);
  }

  // 3. Pair each EOF with the nearest preceding startxref and build revisions.
  pdf.revisions.reserve(pdf.eof_markers.size());
  for (std::size_t e = 0; e < pdf.eof_markers.size(); ++e) {
    Revision revision;
    revision.index = static_cast<int>(e);
    revision.eof = pdf.eof_markers[e];
    revision.segment_start = e == 0 ? 0 : pdf.eof_markers[e - 1].end;

    const StartxrefRecord* chosen = nullptr;
    for (const StartxrefRecord& sx : pdf.startxrefs) {
      if (sx.keyword_offset < revision.eof.start) chosen = &sx;
      else break;
    }
    if (chosen == nullptr) {
      add_finding(pdf, FindingCode::StartxrefNotFound, Severity::Critical,
                  "%%EOF marker has no preceding startxref",
                  revision.eof.start, -1, revision.index);
      pdf.revisions.push_back(std::move(revision));
      continue;
    }
    revision.startxref = *chosen;
    if (chosen->valid_integer &&
        static_cast<std::uint64_t>(chosen->value) >= pdf.size) {
      add_finding(pdf, FindingCode::StartxrefOutOfBounds, Severity::Critical,
                  "startxref offset " + std::to_string(chosen->value) +
                      " is outside the file (size " +
                      std::to_string(pdf.size) + ")",
                  chosen->number_offset, -1, revision.index);
    } else if (chosen->valid_integer) {
      revision.xref_offset = static_cast<std::size_t>(chosen->value);
      const std::size_t target = revision.xref_offset;
      if (Reader(pdf.data, pdf.size, target).starts_with(target, "xref")) {
        parse_traditional_xref(revision, pdf, target);
      } else if (target < pdf.size &&
                 is_ascii_digit(pdf.data[target])) {
        parse_xref_stream(revision, pdf, target);
      } else {
        add_finding(pdf, FindingCode::StartxrefTargetInvalid,
                    Severity::Critical,
                    "startxref target does not point at an xref section",
                    target, -1, revision.index);
      }
    }

    if (revision.trailer) {
      if (const PdfValue* prev = revision.trailer->find("Prev")) {
        if (prev->type == ValueType::Integer) {
          revision.has_prev = true;
          revision.prev_offset = prev->integer;
        }
      }
      if (const PdfValue* size_value = revision.trailer->find("Size")) {
        if (size_value->type == ValueType::Integer) {
          revision.has_size = true;
          revision.size_value = size_value->integer;
        }
      }
      if (const PdfRef* root = revision.trailer->ref_of("Root")) {
        revision.has_root = true;
        revision.root_value = PdfValue::make_ref(root->number,
                                                 root->generation);
      } else {
        add_finding(pdf, FindingCode::TrailerMissingRoot, Severity::Critical,
                    "trailer dictionary has no /Root indirect reference",
                    revision.eof.start, -1, revision.index);
      }
    }
    pdf.revisions.push_back(std::move(revision));
  }

  // 4. Validate the /Prev chain from the newest revision backwards.
  if (!pdf.revisions.empty()) {
    std::map<std::size_t, int> offset_to_revision;
    for (const Revision& revision : pdf.revisions) {
      if (revision.startxref.valid_integer && revision.xref_offset > 0) {
        offset_to_revision[revision.xref_offset] = revision.index;
      }
    }

    std::set<std::size_t> seen_offsets;
    std::set<int> reachable;
    int current = static_cast<int>(pdf.revisions.size()) - 1;
    bool cycle = false;
    while (current >= 0) {
      Revision& revision = pdf.revisions[static_cast<std::size_t>(current)];
      reachable.insert(current);
      if (seen_offsets.count(revision.xref_offset) != 0) {
        add_finding(pdf, FindingCode::PrevChainCycle, Severity::Critical,
                    "/Prev chain revisits xref offset " +
                        std::to_string(revision.xref_offset),
                    revision.startxref.number_offset, -1, current);
        cycle = true;
        break;
      }
      seen_offsets.insert(revision.xref_offset);
      if (!revision.has_prev) break;
      if (revision.prev_offset < 0 ||
          static_cast<std::uint64_t>(revision.prev_offset) >= pdf.size) {
        add_finding(pdf, FindingCode::PrevOffsetOutOfBounds,
                    Severity::Critical,
                    "/Prev offset " + std::to_string(revision.prev_offset) +
                        " is outside the file",
                    revision.eof.start, -1, current);
        break;
      }
      const std::size_t previous_offset =
          static_cast<std::size_t>(revision.prev_offset);
      if (seen_offsets.count(previous_offset) != 0) {
        add_finding(pdf, FindingCode::PrevChainCycle, Severity::Critical,
                    "/Prev link forms a cycle at xref offset " +
                        std::to_string(previous_offset),
                    revision.eof.start, -1, current);
        cycle = true;
        break;
      }
      auto it = offset_to_revision.find(previous_offset);
      if (it == offset_to_revision.end()) {
        add_finding(pdf, FindingCode::PrevTargetNotXref, Severity::Critical,
                    "/Prev offset " + std::to_string(previous_offset) +
                        " does not match any parsed xref section",
                    revision.eof.start, -1, current);
        break;
      }
      current = it->second;
    }
    if (!cycle) {
      for (const Revision& revision : pdf.revisions) {
        if (reachable.count(revision.index) == 0) {
          add_finding(pdf, FindingCode::PrevChainDisconnected,
                      Severity::Critical,
                      "revision " + std::to_string(revision.index) +
                          " is not reachable through the /Prev chain",
                      revision.eof.start, -1, revision.index);
        }
      }
    }
  }

  // 5. Reject non-whitespace trailing bytes after the final %%EOF line.
  const EofMarker& last_eof = pdf.eof_markers.back();
  for (std::size_t i = last_eof.end; i < pdf.size; ++i) {
    if (!is_pdf_whitespace(pdf.data[i])) {
      add_finding(pdf, FindingCode::TrailingDataAfterFinalEof,
                  Severity::Critical,
                  "non-whitespace data after the final %%EOF marker", i);
      break;
    }
  }
}

// ---------------------------------------------------------------------------
// Raw object scanning
// ---------------------------------------------------------------------------

namespace {

int segment_for_offset(const ParsedPdf& pdf, std::size_t offset) {
  int result = -1;
  for (const Revision& revision : pdf.revisions) {
    if (offset >= revision.segment_start && offset < revision.eof.end) {
      result = revision.index;
    }
  }
  return result;
}

}  // namespace

void scan_objects(ParsedPdf& pdf) {
  std::size_t cursor = 0;
  while (cursor < pdf.size) {
    if (!is_ascii_digit(pdf.data[cursor])) {
      ++cursor;
      continue;
    }
    Reader header_reader(pdf.data, pdf.size, cursor);
    int number = -1;
    int generation = 0;
    if (!parse_object_header_at(header_reader, number, generation)) {
      ++cursor;
      continue;
    }

    ObjectRecord record;
    record.number = number;
    record.generation = generation;
    record.header_offset = cursor;

    Reader value_reader(pdf.data, pdf.size, header_reader.pos());
    value_reader.skip_whitespace_and_comments();
    PdfValue value;
    const bool value_ok = value_reader.parse_value(value);
    if (value_ok) {
      record.value = std::move(value);
      if (record.value.type == ValueType::Dict && record.value.dict) {
        record.has_dict = true;
        record.dict = record.value.dict;
        if (const std::string* type = record.dict->name_of("Type");
            type != nullptr && *type == "XRef") {
          record.xref_stream = true;
        }
      }
    }

    std::size_t after_value = value_reader.pos();
    Reader stream_reader(pdf.data, pdf.size, after_value);
    stream_reader.skip_whitespace_and_comments();
    if (stream_reader.consume_keyword("stream")) {
      record.is_stream = true;
      std::size_t data_start = stream_reader.pos();
      if (stream_reader.peek() == '\r' && stream_reader.peek(1) == '\n') {
        data_start += 2;
      } else if (stream_reader.peek() == '\r' ||
                 stream_reader.peek() == '\n') {
        data_start += 1;
      }
      record.stream_data_offset = data_start;
      const std::size_t endstream =
          find_token(pdf.data, pdf.size, "endstream", data_start);
      if (endstream != std::string::npos) {
        record.stream_end_offset = endstream + 9;
      }
    }

    const std::size_t endobj_search_from =
        record.stream_end_offset > after_value ? record.stream_end_offset
                                                : after_value;
    const std::size_t endobj =
        find_token(pdf.data, pdf.size, "endobj", endobj_search_from);
    if (endobj != std::string::npos) {
      record.object_end = endobj + 6;
      cursor = record.object_end;
    } else {
      record.object_end = pdf.size;
      cursor = pdf.size;
    }
    record.segment = segment_for_offset(pdf, record.header_offset);
    pdf.objects.push_back(std::move(record));
  }
}

const ObjectRecord* latest_object_at(const ParsedPdf& pdf, int number,
                                    int boundary_segment) {
  const ObjectRecord* best = nullptr;
  for (const ObjectRecord& record : pdf.objects) {
    if (record.number != number) continue;
    if (record.segment < 0 || record.segment > boundary_segment) continue;
    if (best == nullptr || record.segment >= best->segment) best = &record;
  }
  return best;
}

const ObjectRecord* resolve_ref_at(const ParsedPdf& pdf, const PdfRef& ref,
                                   int boundary_segment) {
  return latest_object_at(pdf, ref.number, boundary_segment);
}

std::vector<int> ref_list_at(const ParsedPdf& pdf, const PdfValue& value,
                             int boundary_segment) {
  std::vector<int> result;
  if (value.type == ValueType::Array && value.array) {
    for (const PdfValue& item : value.array->items) {
      if (item.type == ValueType::Ref) result.push_back(item.ref.number);
    }
    return result;
  }
  if (value.type == ValueType::Ref) {
    const ObjectRecord* target =
        resolve_ref_at(pdf, value.ref, boundary_segment);
    if (target != nullptr && target->value.type == ValueType::Array &&
        target->value.array) {
      for (const PdfValue& item : target->value.array->items) {
        if (item.type == ValueType::Ref) result.push_back(item.ref.number);
      }
    }
  }
  return result;
}

}  // namespace pdfsec::detail
