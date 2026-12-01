#include "pdf_fixture.hpp"

#include <cstdio>
#include <cstring>
#include <utility>

namespace pdfsec_test {

namespace {

std::string format_fixed(std::int64_t value) {
  char buffer[kFixedSlotWidth + 1];
  std::snprintf(buffer, sizeof(buffer), "%010lld",
                static_cast<long long>(value));
  return std::string(buffer, kFixedSlotWidth);
}

SigInfo emit_signature(PdfWriter& writer, int signature_object,
                       int field_object, int revision, unsigned seed,
                       bool duplicate_byte_range, bool timestamp = false) {
  SigInfo info;
  info.sig_object = signature_object;
  info.field_object = field_object;
  info.revision = revision;

  writer.begin_object(signature_object);
  if (timestamp) {
    writer.append_text(
        "<< /Type /DocTimeStamp /Filter /Adobe.PPKLite /SubFilter "
        "/ETSI.RFC3161 /Name (Timestamp ");
  } else {
    writer.append_text(
        "<< /Type /Sig /Filter /Adobe.PPKLite /SubFilter "
        "/adbe.pkcs7-detached /Name (Signer ");
  }
  writer.append_text(std::to_string(revision));
  writer.append_text(
      ") /Reason (Electronic contract signature) /ByteRange [");
  info.br_slot[0] = writer.reserve_fixed_int();
  writer.append_text(" ");
  info.br_slot[1] = writer.reserve_fixed_int();
  writer.append_text(" ");
  info.br_slot[2] = writer.reserve_fixed_int();
  writer.append_text(" ");
  info.br_slot[3] = writer.reserve_fixed_int();
  writer.append_text("]");
  if (duplicate_byte_range) {
    writer.append_text(
        " /ByteRange [0000000000 0000000000 0000000000 0000000000]");
  }
  writer.append_text(" /Contents ");
  info.contents_open = writer.tell();
  writer.append_text("<");
  writer.append_text(to_hex(mock_cms_bytes(seed)));
  info.contents_close = writer.tell();
  writer.append_text("> >>\n");
  writer.end_object();
  return info;
}

void finalize_signature(PdfWriter& writer, SigInfo& info) {
  const std::int64_t first_length =
      static_cast<std::int64_t>(info.contents_open);
  const std::int64_t second_offset =
      static_cast<std::int64_t>(info.contents_close) + 1;
  const std::int64_t second_length =
      static_cast<std::int64_t>(info.eof_end) - second_offset;
  writer.patch_fixed_int(info.br_slot[0], 0);
  writer.patch_fixed_int(info.br_slot[1], first_length);
  writer.patch_fixed_int(info.br_slot[2], second_offset);
  writer.patch_fixed_int(info.br_slot[3], second_length);
}

// Replace the traditional revision tail with an uncompressed cross-reference
// stream object carrying /W entries, /Prev, /Size and /Root.
long write_xref_stream_tail(PdfWriter& writer, FixtureInfo& info,
                            int max_object, int root_object,
                            std::int64_t previous_xref) {
  const int xref_object = max_object + 1;
  const long xref_object_offset = writer.begin_object(xref_object);

  const int entry_count = xref_object + 1;  // object numbers 0..xref_object
  std::vector<std::uint8_t> data;
  data.reserve(static_cast<std::size_t>(entry_count) * 7);
  for (int number = 0; number <= xref_object; ++number) {
    std::uint8_t type = 1;
    std::int64_t offset = 0;
    int generation = 0;
    if (number == 0) {
      type = 0;
      offset = 0;
      generation = 65535;
    } else if (number == xref_object) {
      offset = xref_object_offset;
    } else {
      offset = writer.object_offsets().at(number);
    }
    data.push_back(type);
    for (int byte_index = 3; byte_index >= 0; --byte_index) {
      data.push_back(static_cast<std::uint8_t>(
          (offset >> (8 * byte_index)) & 0xFF));
    }
    data.push_back(static_cast<std::uint8_t>((generation >> 8) & 0xFF));
    data.push_back(static_cast<std::uint8_t>(generation & 0xFF));
  }

  std::string dict =
      "<< /Type /XRef /Size " + std::to_string(entry_count) + " /Root " +
      std::to_string(root_object) + " 0 R /Prev " +
      std::to_string(previous_xref) +
      " /W [1 4 2] /Index [0 " + std::to_string(entry_count) + "] /Length " +
      std::to_string(data.size()) + " >>";
  writer.append_text(dict);
  writer.append_text("\nstream\n");
  writer.append_bytes(data);
  writer.append_text("\nendstream\n");
  writer.end_object();

  const std::size_t slot = writer.write_startxref_eof(xref_object_offset);
  info.sx_slots.push_back(slot);
  info.prev_slots.push_back(static_cast<std::size_t>(-1));
  info.xref_offsets.push_back(xref_object_offset);
  return xref_object_offset;
}

std::string standard_page_dict(const FixtureInfo& info,
                               const std::string& annots) {
  std::string dict =
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] "
      "/Resources << /Font << /F1 " +
      std::to_string(info.font_obj) + " 0 R >> /XObject << /Im1 " +
      std::to_string(info.xobject_obj) + " 0 R >> >> /Contents " +
      std::to_string(info.content_obj) + " 0 R";
  if (!annots.empty()) dict += " /Annots " + annots;
  dict += " >>";
  return dict;
}

}  // namespace

PdfWriter::PdfWriter(const std::vector<std::uint8_t>& base) {
  if (!base.empty()) {
    out_.assign(reinterpret_cast<const char*>(base.data()), base.size());
  }
}

void PdfWriter::append_text(const std::string& text) { out_ += text; }

void PdfWriter::append_bytes(const std::vector<std::uint8_t>& bytes) {
  if (bytes.empty()) return;
  out_.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

std::vector<std::uint8_t> PdfWriter::to_bytes() const {
  std::vector<std::uint8_t> result;
  result.reserve(out_.size());
  for (char c : out_) {
    result.push_back(static_cast<std::uint8_t>(c));
  }
  return result;
}

void PdfWriter::write_header() {
  out_ += "%PDF-1.7\n%\xe2\xe3\xcf\xd3\n";
}

long PdfWriter::begin_object(int number, int generation) {
  const long offset = static_cast<long>(out_.size());
  object_offsets_[number] = offset;
  out_ += std::to_string(number) + " " + std::to_string(generation) +
          " obj\n";
  return offset;
}

void PdfWriter::end_object() { out_ += "endobj\n"; }

void PdfWriter::write_dict_object(int number, const std::string& dict_inner) {
  begin_object(number);
  out_ += dict_inner;
  out_ += "\n";
  end_object();
}

void PdfWriter::write_stream_object(int number,
                                    const std::string& dict_inner,
                                    const std::vector<std::uint8_t>& data) {
  begin_object(number);
  out_ += dict_inner;
  out_ += "\nstream\n";
  append_bytes(data);
  out_ += "\nendstream\n";
  end_object();
}

std::size_t PdfWriter::reserve_fixed_int() {
  const std::size_t position = out_.size();
  out_.append(kFixedSlotWidth, '0');
  return position;
}

void PdfWriter::patch_fixed_int(std::size_t position, std::int64_t value) {
  const std::string formatted = format_fixed(value);
  out_.replace(position, kFixedSlotWidth, formatted, 0, kFixedSlotWidth);
}

std::size_t PdfWriter::write_fixed_int(std::int64_t value) {
  const std::size_t position = reserve_fixed_int();
  patch_fixed_int(position, value);
  return position;
}

std::size_t PdfWriter::write_startxref_eof(long xref_offset) {
  out_ += "startxref\n";
  const std::size_t slot = write_fixed_int(static_cast<std::int64_t>(
      xref_offset));
  out_ += "\n%%EOF";
  return slot;
}

long PdfWriter::write_revision_tail(int max_object, int root_object,
                                   std::int64_t previous_xref,
                                   std::size_t* previous_slot,
                                   std::size_t* startxref_slot) {
  const long xref_offset = static_cast<long>(out_.size());
  out_ += "xref\n";
  out_ += "0 " + std::to_string(max_object + 1) + "\n";
  out_ += "0000000000 65535 f\r\n";
  char entry[64];
  for (int number = 1; number <= max_object; ++number) {
    const long offset = object_offsets_.at(number);
    std::snprintf(entry, sizeof(entry), "%010ld 00000 n\r\n", offset);
    out_ += entry;
  }
  out_ += "trailer\n<< /Size " + std::to_string(max_object + 1) +
          " /Root " + std::to_string(root_object) + " 0 R";
  if (previous_xref >= 0) {
    out_ += " /Prev ";
    const std::size_t slot = write_fixed_int(previous_xref);
    if (previous_slot != nullptr) *previous_slot = slot;
  }
  out_ += " >>\n";
  const std::size_t sx_slot = write_startxref_eof(xref_offset);
  if (startxref_slot != nullptr) *startxref_slot = sx_slot;
  return xref_offset;
}

long PdfWriter::write_partial_tail(const std::vector<int>& objects,
                                   int size_value, int root_object,
                                   std::int64_t previous_xref) {
  const long xref_offset = static_cast<long>(out_.size());
  out_ += "xref\n";
  char entry[64];
  for (int number : objects) {
    out_ += std::to_string(number) + " 1\n";
    const long offset = object_offsets_.at(number);
    std::snprintf(entry, sizeof(entry), "%010ld 00000 n\r\n", offset);
    out_ += entry;
  }
  out_ += "trailer\n<< /Size " + std::to_string(size_value) + " /Root " +
          std::to_string(root_object) + " 0 R /Prev ";
  write_fixed_int(previous_xref);
  out_ += " >>\n";
  write_startxref_eof(xref_offset);
  return xref_offset;
}

std::vector<std::uint8_t> mock_cms_bytes(unsigned seed) {
  std::vector<std::uint8_t> cms(256, 0);
  cms[0] = 0x30;
  cms[1] = 0x82;
  cms[2] = 0x01;
  cms[3] = 0x00;
  const char marker[] = "PDFSEC-MOCK-CMS";
  for (std::size_t i = 0; i < sizeof(marker) - 1 && 8 + i < cms.size(); ++i) {
    cms[8 + i] = static_cast<std::uint8_t>(marker[i]);
  }
  for (std::size_t i = 4; i < cms.size(); ++i) {
    cms[i] = static_cast<std::uint8_t>((i * 31U + seed * 17U) & 0xFFU);
  }
  return cms;
}

std::string to_hex(const std::vector<std::uint8_t>& bytes) {
  static const char digits[] = "0123456789ABCDEF";
  std::string hex;
  hex.resize(bytes.size() * 2);
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    hex[i * 2] = digits[(bytes[i] >> 4) & 0x0F];
    hex[i * 2 + 1] = digits[bytes[i] & 0x0F];
  }
  return hex;
}

void patch_fixed_slot(std::vector<std::uint8_t>& bytes, std::size_t position,
                      std::int64_t value) {
  const std::string formatted = format_fixed(value);
  for (std::size_t i = 0; i < kFixedSlotWidth; ++i) {
    bytes[position + i] = static_cast<std::uint8_t>(formatted[i]);
  }
}

FixtureInfo build_fixture(Scenario scenario) {
  FixtureInfo info;
  PdfWriter writer;
  writer.write_header();

  // ---- Revision 0: unsigned base document -------------------------------
  writer.write_dict_object(info.root_obj,
                           "<< /Type /Catalog /Pages 2 0 R >>");
  writer.write_dict_object(
      info.pages_obj, "<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
  writer.write_dict_object(
      info.page_obj,
      standard_page_dict(info, std::string()));
  const std::string contract_text =
      "BT /F1 12 Tf 50 760 Td (Contract Amount: 10000 CNY) Tj ET";
  std::vector<std::uint8_t> content_data(contract_text.begin(),
                                         contract_text.end());
  writer.write_stream_object(
      info.content_obj,
      "<< /Length " + std::to_string(contract_text.size()) + " >>",
      content_data);
  writer.write_dict_object(
      info.font_obj,
      "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>");
  std::vector<std::uint8_t> form_data(64);
  for (std::size_t i = 0; i < form_data.size(); ++i) {
    form_data[i] = static_cast<std::uint8_t>((i * 7U + 1U) & 0xFFU);
  }
  writer.write_stream_object(
      info.xobject_obj,
      "<< /Type /XObject /Subtype /Form /BBox [0 0 100 100] /Length 64 >>",
      form_data);

  std::size_t prev_slot0 = static_cast<std::size_t>(-1);
  std::size_t sx_slot0 = 0;
  const long x0 = writer.write_revision_tail(
      info.xobject_obj, info.root_obj, -1, &prev_slot0, &sx_slot0);
  info.xref_offsets.push_back(static_cast<std::int64_t>(x0));
  info.sx_slots.push_back(sx_slot0);
  info.prev_slots.push_back(prev_slot0);

  // ---- Revision 1: first signature (adds AcroForm + amount field) -------
  writer.append_text("\n");
  writer.write_dict_object(
      info.root_obj,
      "<< /Type /Catalog /Pages 2 0 R /AcroForm 7 0 R >>");
  writer.write_dict_object(
      info.page_obj,
      standard_page_dict(info, "[8 0 R 10 0 R]"));
  writer.write_dict_object(
      info.acroform_obj,
      "<< /Type /AcroForm /Fields [8 0 R 10 0 R] /DA (/Helv 10 Tf 0 g) "
      "/NeedAppearances true /SigFlags 3 >>");
  writer.write_dict_object(
      info.amount_field_obj,
      "<< /Type /Annot /Subtype /Widget /FT /Tx /T (ContractAmount) "
      "/V (10000 CNY) /Rect [60 700 220 720] /F 4 /P 3 0 R "
      "/DA (/Helv 10 Tf 0 g) >>");

  const bool duplicate_br =
      scenario == Scenario::SingleDuplicateByteRange;
  SigInfo signature1 =
      emit_signature(writer, info.sig1_obj, info.widget1_obj, 1, 1,
                     duplicate_br);
  writer.write_dict_object(
      info.widget1_obj,
      "<< /Type /Annot /Subtype /Widget /FT /Sig /T (Signature1) /V 9 0 R "
      "/Rect [60 120 280 200] /F 4 /P 3 0 R >>");

  if (scenario == Scenario::SingleXrefStream) {
    const long x1 = write_xref_stream_tail(writer, info, info.widget1_obj,
                                            info.root_obj, x0);
    signature1.xref_offset = x1;
    signature1.eof_end = writer.size();
    finalize_signature(writer, signature1);
    info.sigs.push_back(signature1);
    info.bytes = writer.to_bytes();
    return info;
  }

  std::size_t prev_slot1 = 0;
  std::size_t sx_slot1 = 0;
  const long x1 = writer.write_revision_tail(
      info.widget1_obj, info.root_obj, x0, &prev_slot1, &sx_slot1);
  info.xref_offsets.push_back(static_cast<std::int64_t>(x1));
  info.sx_slots.push_back(sx_slot1);
  info.prev_slots.push_back(prev_slot1);
  signature1.xref_offset = x1;
  signature1.eof_end = writer.size();
  finalize_signature(writer, signature1);
  info.sigs.push_back(signature1);

  if (scenario == Scenario::Single ||
      scenario == Scenario::SingleDuplicateByteRange ||
      scenario == Scenario::SingleXrefStream) {
    info.bytes = writer.to_bytes();
    return info;
  }

  // ---- Revision 2: second independent signature --------------------------
  writer.append_text("\n");
  const bool timestamp_revision =
      scenario == Scenario::SinglePlusTimestamp;
  writer.write_dict_object(
      info.page_obj,
      standard_page_dict(info, "[8 0 R 10 0 R 12 0 R]"));
  writer.write_dict_object(
      info.acroform_obj,
      "<< /Type /AcroForm /Fields [8 0 R 10 0 R 12 0 R] "
      "/DA (/Helv 10 Tf 0 g) /NeedAppearances true /SigFlags 3 >>");
  SigInfo signature2 = emit_signature(
      writer, info.sig2_obj, info.widget2_obj, 2, 2, false,
      timestamp_revision);
  writer.write_dict_object(
      info.widget2_obj,
      std::string("<< /Type /Annot /Subtype /Widget /FT /Sig /T (") +
          (timestamp_revision ? "Timestamp1" : "Signature2") +
          ") /V 11 0 R "
      "/Rect [300 120 520 200] /F 4 /P 3 0 R >>");

  std::size_t prev_slot2 = 0;
  std::size_t sx_slot2 = 0;
  const long x2 = writer.write_revision_tail(
      info.widget2_obj, info.root_obj, x1, &prev_slot2, &sx_slot2);
  info.xref_offsets.push_back(static_cast<std::int64_t>(x2));
  info.sx_slots.push_back(sx_slot2);
  info.prev_slots.push_back(prev_slot2);
  signature2.xref_offset = x2;
  signature2.eof_end = writer.size();
  finalize_signature(writer, signature2);
  info.sigs.push_back(signature2);

  if (scenario == Scenario::Double ||
      scenario == Scenario::SinglePlusTimestamp) {
    info.bytes = writer.to_bytes();
    return info;
  }

  // ---- Revision 3: DSS validation information (additive /DSS) -----------
  writer.append_text("\n");
  writer.write_dict_object(
      info.root_obj,
      "<< /Type /Catalog /Pages 2 0 R /AcroForm 7 0 R /DSS 13 0 R >>");
  writer.write_dict_object(
      info.dss_obj,
      "<< /Type /DSS /VRI << /0123456789abcdef0123456789abcdef01234567 "
      "14 0 R >> /Certs [15 0 R] >>");
  writer.write_dict_object(
      info.vri_obj, "<< /Cert [15 0 R] /OCSP [] /CRL [] >>");
  std::vector<std::uint8_t> cert_data(32);
  for (std::size_t i = 0; i < cert_data.size(); ++i) {
    cert_data[i] = static_cast<std::uint8_t>((i * 13U + 3U) & 0xFFU);
  }
  writer.write_stream_object(info.cert_stream_obj,
                            "<< /Length 32 >>", cert_data);

  std::size_t prev_slot3 = 0;
  std::size_t sx_slot3 = 0;
  const long x3 = writer.write_revision_tail(
      info.cert_stream_obj, info.root_obj, x2, &prev_slot3, &sx_slot3);
  info.xref_offsets.push_back(static_cast<std::int64_t>(x3));
  info.sx_slots.push_back(sx_slot3);
  info.prev_slots.push_back(prev_slot3);
  info.bytes = writer.to_bytes();
  return info;
}

// ---------------------------------------------------------------------------
// Targeted byte mutations
// ---------------------------------------------------------------------------

std::vector<std::uint8_t> attack_br_first_offset_nonzero(
    const FixtureInfo& fixture) {
  std::vector<std::uint8_t> bytes = fixture.bytes;
  patch_fixed_slot(bytes, fixture.sigs[0].br_slot[0], 5);
  return bytes;
}

std::vector<std::uint8_t> attack_br_gap_before_contents(
    const FixtureInfo& fixture) {
  std::vector<std::uint8_t> bytes = fixture.bytes;
  const std::int64_t wrong_length =
      static_cast<std::int64_t>(fixture.sigs[0].contents_open) - 16;
  patch_fixed_slot(bytes, fixture.sigs[0].br_slot[1], wrong_length);
  return bytes;
}

std::vector<std::uint8_t> attack_br_truncated_before_eof(
    const FixtureInfo& fixture) {
  std::vector<std::uint8_t> bytes = fixture.bytes;
  const std::int64_t second_offset =
      static_cast<std::int64_t>(fixture.sigs[0].contents_close) + 1;
  const std::int64_t original_length =
      static_cast<std::int64_t>(fixture.sigs[0].eof_end) - second_offset;
  patch_fixed_slot(bytes, fixture.sigs[0].br_slot[3], original_length - 24);
  return bytes;
}

std::vector<std::uint8_t> attack_contents_smuggled_char(
    const FixtureInfo& fixture) {
  std::vector<std::uint8_t> bytes = fixture.bytes;
  bytes[fixture.sigs[0].contents_open + 1] =
      static_cast<std::uint8_t>('Z');
  return bytes;
}

std::vector<std::uint8_t> attack_prev_cycle(const FixtureInfo& fixture) {
  std::vector<std::uint8_t> bytes = fixture.bytes;
  patch_fixed_slot(bytes, fixture.prev_slots[1],
                   fixture.xref_offsets.back());
  return bytes;
}

std::vector<std::uint8_t> attack_startxref_out_of_bounds(
    const FixtureInfo& fixture) {
  std::vector<std::uint8_t> bytes = fixture.bytes;
  patch_fixed_slot(bytes, fixture.sx_slots.back(), 9999999999LL);
  return bytes;
}

// ---------------------------------------------------------------------------
// Shadow attacks delivered as appended incremental revisions
// ---------------------------------------------------------------------------

std::vector<std::uint8_t> append_pages_overwrite(const FixtureInfo& f) {
  PdfWriter writer(f.bytes);
  writer.append_text("\n");
  writer.write_dict_object(
      f.pages_obj,
      "<< /Type /Pages /Kids [3 0 R 99 0 R] /Count 2 >>");
  writer.write_partial_tail({f.pages_obj}, 32, f.root_obj,
                            f.xref_offsets.back());
  return writer.to_bytes();
}

std::vector<std::uint8_t> append_root_overwrite(const FixtureInfo& f) {
  PdfWriter writer(f.bytes);
  writer.append_text("\n");
  writer.write_dict_object(
      f.root_obj,
      "<< /Type /Catalog /Pages 99 0 R /AcroForm 7 0 R >>");
  writer.write_partial_tail({f.root_obj}, 32, f.root_obj,
                            f.xref_offsets.back());
  return writer.to_bytes();
}

std::vector<std::uint8_t> append_contents_overwrite(const FixtureInfo& f) {
  PdfWriter writer(f.bytes);
  writer.append_text("\n");
  const std::string tampered =
      "BT /F1 12 Tf 50 760 Td (Contract Amount: 999999 CNY) Tj ET";
  std::vector<std::uint8_t> data(tampered.begin(), tampered.end());
  writer.write_stream_object(
      f.content_obj,
      "<< /Length " + std::to_string(tampered.size()) + " >>", data);
  writer.write_partial_tail({f.content_obj}, 32, f.root_obj,
                            f.xref_offsets.back());
  return writer.to_bytes();
}

std::vector<std::uint8_t> append_xobject_overwrite(const FixtureInfo& f) {
  PdfWriter writer(f.bytes);
  writer.append_text("\n");
  std::vector<std::uint8_t> data(64);
  for (std::size_t i = 0; i < data.size(); ++i) {
    data[i] = static_cast<std::uint8_t>((i * 11U + 5U) & 0xFFU);
  }
  writer.write_stream_object(
      f.xobject_obj,
      "<< /Type /XObject /Subtype /Form /BBox [0 0 200 200] /Length 64 >>",
      data);
  writer.write_partial_tail({f.xobject_obj}, 32, f.root_obj,
                            f.xref_offsets.back());
  return writer.to_bytes();
}

std::vector<std::uint8_t> append_amount_field_tamper(const FixtureInfo& f) {
  PdfWriter writer(f.bytes);
  writer.append_text("\n");
  writer.write_dict_object(
      f.amount_field_obj,
      "<< /Type /Annot /Subtype /Widget /FT /Tx /T (ContractAmount) "
      "/V (999999 CNY) /Rect [60 700 220 720] /F 4 /P 3 0 R "
      "/DA (/Helv 10 Tf 0 g) >>");
  writer.write_partial_tail({f.amount_field_obj}, 32, f.root_obj,
                            f.xref_offsets.back());
  return writer.to_bytes();
}

std::vector<std::uint8_t> append_hide_annotation(const FixtureInfo& f) {
  PdfWriter writer(f.bytes);
  writer.append_text("\n");
  writer.write_dict_object(f.page_obj,
                           standard_page_dict(f, "[8 0 R 10 0 R 20 0 R]"));
  writer.write_dict_object(
      20,
      "<< /Type /Annot /Subtype /Square /Rect [40 690 560 730] "
      "/Border [0 0 0] /Color [1 1 1] /F 4 >>");
  writer.write_partial_tail({f.page_obj, 20}, 32, f.root_obj,
                            f.xref_offsets.back());
  return writer.to_bytes();
}

}  // namespace pdfsec_test
