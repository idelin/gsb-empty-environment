#pragma once

#include <cstdint>
#include <array>
#include <cstddef>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace pdfsec_test {

constexpr int kFixedSlotWidth = 10;

enum class Scenario { Single, Double, DoubleDss, SingleDuplicateByteRange,
                      SingleXrefStream, SinglePlusTimestamp };

struct SigInfo {
  int sig_object = -1;
  int field_object = -1;
  int revision = -1;
  std::array<std::size_t, 4> br_slot{};
  std::size_t contents_open = 0;
  std::size_t contents_close = 0;
  std::size_t eof_end = 0;
  std::int64_t xref_offset = -1;
};

struct FixtureInfo {
  std::vector<std::uint8_t> bytes;

  // Conventional object numbers used by the standard document.
  int root_obj = 1;
  int pages_obj = 2;
  int page_obj = 3;
  int content_obj = 4;
  int font_obj = 5;
  int xobject_obj = 6;
  int acroform_obj = 7;
  int amount_field_obj = 8;
  int sig1_obj = 9;
  int widget1_obj = 10;
  int sig2_obj = 11;
  int widget2_obj = 12;
  int dss_obj = 13;
  int vri_obj = 14;
  int cert_stream_obj = 15;

  std::vector<SigInfo> sigs;
  std::vector<std::int64_t> xref_offsets;
  std::vector<std::size_t> sx_slots;
  std::vector<std::size_t> prev_slots;  // std::size_t(-1) when absent
};

// Minimal byte-accurate PDF writer with fixed-width numeric patch slots so
// ByteRange values can be finalized after the whole revision is laid out.
class PdfWriter {
public:
  PdfWriter() = default;
  explicit PdfWriter(const std::vector<std::uint8_t>& base);

  std::size_t size() const { return out_.size(); }
  std::size_t tell() const { return out_.size(); }
  void append_text(const std::string& text);
  void append_bytes(const std::vector<std::uint8_t>& bytes);
  std::vector<std::uint8_t> to_bytes() const;

  void write_header();
  long begin_object(int number, int generation = 0);
  void end_object();
  void write_dict_object(int number, const std::string& dict_inner);
  void write_stream_object(int number, const std::string& dict_inner,
                           const std::vector<std::uint8_t>& data);

  std::size_t reserve_fixed_int();  // appends width zero digits, returns pos
  void patch_fixed_int(std::size_t position, std::int64_t value);
  std::size_t write_fixed_int(std::int64_t value);

  long write_revision_tail(int max_object, int root_object,
                            std::int64_t previous_xref,
                            std::size_t* previous_slot = nullptr,
                            std::size_t* startxref_slot = nullptr);
  long write_partial_tail(const std::vector<int>& objects, int size_value,
                          int root_object, std::int64_t previous_xref);
  std::size_t write_startxref_eof(long xref_offset);

  const std::map<int, long>& object_offsets() const { return object_offsets_; }

private:
  std::string out_;
  std::map<int, long> object_offsets_;
};

FixtureInfo build_fixture(Scenario scenario);

std::vector<std::uint8_t> mock_cms_bytes(unsigned seed);
std::string to_hex(const std::vector<std::uint8_t>& bytes);
void patch_fixed_slot(std::vector<std::uint8_t>& bytes, std::size_t position,
                      std::int64_t value);

// Targeted attacks derived from the compliant single-sign fixture.
std::vector<std::uint8_t> attack_br_first_offset_nonzero(const FixtureInfo& f);
std::vector<std::uint8_t> attack_br_gap_before_contents(const FixtureInfo& f);
std::vector<std::uint8_t> attack_br_truncated_before_eof(const FixtureInfo& f);
std::vector<std::uint8_t> attack_contents_smuggled_char(const FixtureInfo& f);
std::vector<std::uint8_t> attack_prev_cycle(const FixtureInfo& f);
std::vector<std::uint8_t> attack_startxref_out_of_bounds(const FixtureInfo& f);

// Shadow attacks delivered as a fresh incremental revision.
std::vector<std::uint8_t> append_pages_overwrite(const FixtureInfo& f);
std::vector<std::uint8_t> append_root_overwrite(const FixtureInfo& f);
std::vector<std::uint8_t> append_contents_overwrite(const FixtureInfo& f);
std::vector<std::uint8_t> append_xobject_overwrite(const FixtureInfo& f);
std::vector<std::uint8_t> append_amount_field_tamper(const FixtureInfo& f);
std::vector<std::uint8_t> append_hide_annotation(const FixtureInfo& f);

}  // namespace pdfsec_test
