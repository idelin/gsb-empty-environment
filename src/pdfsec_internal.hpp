#pragma once

#include "pdfsec/pdfsec.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace pdfsec::detail {

// ---------------------------------------------------------------------------
// Lexical helpers
// ---------------------------------------------------------------------------

bool is_pdf_whitespace(std::uint8_t c);
bool is_pdf_delimiter(std::uint8_t c);
bool is_ascii_digit(std::uint8_t c);
bool is_hex_digit(std::uint8_t c);
int hex_nibble(std::uint8_t c);

// ---------------------------------------------------------------------------
// PDF value model (best-effort parse tree used by the graph audit)
// ---------------------------------------------------------------------------

enum class ValueType { Null, Boolean, Integer, Real, Name, String, Array, Dict, Ref };

struct PdfRef {
  int number = 0;
  int generation = 0;
};

struct PdfString {
  std::vector<std::uint8_t> bytes;
  bool is_hex = false;
  std::size_t open_offset = 0;   // '<' for hex strings, '(' for literal
  std::size_t close_offset = 0;  // matching '>' / ')'
  bool had_illegal_hex_char = false;
  std::size_t illegal_hex_offset = 0;
};

struct PdfArray;
struct PdfDict;

struct PdfValue {
  ValueType type = ValueType::Null;
  bool boolean = false;
  std::int64_t integer = 0;
  double real = 0.0;
  bool number_overflow = false;
  std::string name;
  PdfString string;
  PdfRef ref;
  std::shared_ptr<PdfArray> array;
  std::shared_ptr<PdfDict> dict;

  static PdfValue make_ref(int number, int generation);
};

struct PdfDictEntry {
  std::string key;  // decoded name without '/'
  PdfValue value;
  std::size_t key_offset = 0;
};

struct PdfDict {
  std::vector<PdfDictEntry> entries;
  std::vector<std::string> duplicate_keys;

  const PdfValue* find(const std::string& key) const;
  const PdfDictEntry* find_entry(const std::string& key) const;
  std::vector<const PdfDictEntry*> find_all(const std::string& key) const;
  const std::string* name_of(const std::string& key) const;
  const PdfRef* ref_of(const std::string& key) const;
};

struct PdfArray {
  std::vector<PdfValue> items;
};

bool values_equal(const PdfValue& a, const PdfValue& b);

// ---------------------------------------------------------------------------
// Streaming recursive-descent reader over the whole file buffer. All offsets
// are absolute byte offsets into the original PDF.
// ---------------------------------------------------------------------------

class Reader {
public:
  Reader(const std::uint8_t* data, std::size_t size, std::size_t start = 0);

  bool at_end() const;
  std::size_t pos() const;
  void seek(std::size_t p);
  std::uint8_t peek(std::size_t ahead = 0) const;
  std::uint8_t get();
  bool starts_with(std::size_t at, const char* token) const;
  bool consume_literal(const char* token);
  bool consume_keyword(const char* token);  // token followed by ws/delim/end

  void skip_whitespace_and_comments();

  bool parse_name(std::string& decoded, std::size_t* key_offset = nullptr);
  bool parse_hex_string(PdfString& out);
  bool parse_literal_string(PdfString& out);
  bool parse_number(PdfValue& out);
  bool parse_value(PdfValue& out);
  bool parse_dict(PdfDict& out);
  bool parse_array(PdfArray& out);

  const std::uint8_t* data() const { return data_; }
  std::size_t size() const { return size_; }

  bool parse_error = false;
  std::string error_message;

private:
  const std::uint8_t* data_;
  std::size_t size_;
  std::size_t pos_;
};

// ---------------------------------------------------------------------------
// Object records and revision model
// ---------------------------------------------------------------------------

struct ObjectRecord {
  int number = -1;
  int generation = 0;
  std::size_t header_offset = 0;  // offset of the object number
  std::size_t object_end = 0;     // offset just after "endobj"
  int segment = -1;               // revision segment index containing the def

  bool has_dict = false;
  bool is_stream = false;
  std::shared_ptr<PdfDict> dict;
  PdfValue value;  // parsed object value (usually the dict)

  std::size_t stream_data_offset = 0;
  std::size_t stream_end_offset = 0;
  bool xref_stream = false;
};

struct EofMarker {
  std::size_t start = 0;  // offset of the first '%' of "%%EOF"
  std::size_t end = 0;    // start + 5
};

struct StartxrefRecord {
  std::size_t keyword_offset = 0;
  std::size_t number_offset = 0;  // first digit of the offset token
  std::size_t number_length = 0;
  std::int64_t value = -1;
  bool valid_integer = false;
};

struct XrefEntry {
  int object_number = -1;
  int generation = 0;
  std::int64_t offset = -1;
  bool in_use = true;
};

struct Revision {
  int index = -1;
  std::size_t segment_start = 0;
  EofMarker eof;
  StartxrefRecord startxref;

  bool xref_is_stream = false;
  std::size_t xref_offset = 0;  // validated startxref target
  bool xref_parsed = false;
  int xref_stream_object = -1;

  std::shared_ptr<PdfDict> trailer;  // trailer dict or XRef stream dict
  std::vector<XrefEntry> entries;

  bool has_prev = false;
  std::int64_t prev_offset = -1;
  bool has_size = false;
  std::int64_t size_value = -1;
  PdfValue root_value;
  bool has_root = false;
};

struct ParsedPdf {
  const std::uint8_t* data = nullptr;
  std::size_t size = 0;

  std::vector<EofMarker> eof_markers;
  std::vector<StartxrefRecord> startxrefs;
  std::vector<Revision> revisions;
  std::vector<ObjectRecord> objects;
  std::vector<Finding> findings;
};

// Parse every %%EOF / startxref / xref / trailer revision and validate the
// /Prev chain (bounds, target kind, cycles, connectivity).
void parse_revisions(ParsedPdf& pdf);

// Raw-scan every "N G obj ... endobj" definition across all segments and
// build the object records used by the differential audit.
void scan_objects(ParsedPdf& pdf);

// Return the latest object record for `number` defined in segment <= boundary.
const ObjectRecord* latest_object_at(const ParsedPdf& pdf, int number,
                                    int boundary_segment);

// Resolve an indirect reference at a given revision boundary.
const ObjectRecord* resolve_ref_at(const ParsedPdf& pdf, const PdfRef& ref,
                                   int boundary_segment);

// Build the ordered list of object numbers referenced by an array value
// (inline array or indirect array object) at a boundary.
std::vector<int> ref_list_at(const ParsedPdf& pdf, const PdfValue& value,
                             int boundary_segment);

// ---------------------------------------------------------------------------
// Signature inspection and shadow audit (implemented in their own TUs)
// ---------------------------------------------------------------------------

struct SignatureAnalysis {
  std::vector<SignatureRecord> signatures;
};

// Enumerate every dictionary carrying /ByteRange, validate the exact
// geometry and hex hygiene, and run the crypto callback when available.
void analyze_signatures(ParsedPdf& pdf, const Options& options,
                        Report& report);

// Differential incremental-update audit against every signature revision.
void audit_shadow_attacks(ParsedPdf& pdf,
                          const std::vector<SignatureRecord>& signatures,
                          Report& report);

// Emit a finding with a code/message and optional coordinates.
void add_finding(Report& report, FindingCode code, Severity severity,
                 std::string message, std::size_t offset = 0,
                 int object_number = -1, int revision = -1);
void add_finding(ParsedPdf& pdf, FindingCode code, Severity severity,
                 std::string message, std::size_t offset = 0,
                 int object_number = -1, int revision = -1);

}  // namespace pdfsec::detail
