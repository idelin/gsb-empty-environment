#include "beam_audit/beam_audit.hpp"
#include "beam_detail.hpp"
#include "beam_builder.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                         \
  do {                                                                          \
    ++g_checks;                                                                 \
    if (!(condition)) {                                                         \
      ++g_failures;                                                            \
      std::cerr << "CHECK failed: " << #condition << " at " << __FILE__ << ':' \
                 << __LINE__ << '\n';                                          \
    }                                                                           \
  } while (0)

#define CHECK_EQ(actual, expected)                                              \
  do {                                                                          \
    ++g_checks;                                                                 \
    const auto actual_value = (actual);                                        \
    const auto expected_value = (expected);                                    \
    if (!(actual_value == expected_value)) {                                   \
      ++g_failures;                                                            \
      std::cerr << "CHECK_EQ failed: " << #actual << " == " << #expected       \
                 << " (" << actual_value << " != " << expected_value << ") at " \
                 << __FILE__ << ':' << __LINE__ << '\n';                        \
    }                                                                           \
  } while (0)

void expect_clean(const beam_audit::AuditReport& report, const char* context) {
  if (!report.clean()) {
    std::cerr << "Unexpected diagnostics in " << context << ":\n"
              << beam_audit::render_report_text(report);
  }
  CHECK(report.clean());
}

std::vector<std::uint8_t> make_valid_bytes() {
  using namespace beam_audit_test;
  using beam_audit::ExportEntry;
  using beam_audit::ImportEntry;

  const std::vector<std::string> atoms = {"mod", "hello", "erlang", "halt"};
  const std::vector<ImportEntry> imports = {{3, 4, 1}};
  const std::vector<ExportEntry> exports = {{2, 0, 2}};

  std::vector<std::uint8_t> code;
  append_bytes(code, label_instruction(1));
  append_bytes(code, func_info_instruction(1, 2, 0));
  append_bytes(code, label_instruction(2));
  append_bytes(code, allocate_instruction(2, 0));
  append_bytes(code, move_instruction(term_x(0), term_y(0)));
  append_bytes(code, move_instruction(term_y(1), term_x(0)));
  append_bytes(code, call_ext_instruction(1, 0));
  append_bytes(code, deallocate_instruction(2));
  append_bytes(code, return_instruction());
  append_bytes(code, int_code_end_instruction());

  BeamFileBuilder builder;
  builder.add_chunk("AtU8", atom_chunk_payload(atoms, false));
  builder.add_chunk("Code", code_chunk_payload(code, 64, 3, 1));
  builder.add_chunk("StrT", std::vector<std::uint8_t>{'h', 'e', 'l', 'l', 'o', 0});
  builder.add_chunk("ImpT", import_chunk_payload(imports));
  builder.add_chunk("ExpT", export_chunk_payload(exports));
  builder.add_chunk("LitT", std::vector<std::uint8_t>{0, 0, 0, 0, 0, 0, 0, 0});
  return builder.build();
}

void test_valid_beam_module() {
  const std::vector<std::uint8_t> bytes = make_valid_bytes();
  const beam_audit::AuditReport report = beam_audit::audit_vector(bytes);
  expect_clean(report, "valid BEAM module");

  CHECK(report.container_parsed);
  CHECK(report.tables_parsed);
  CHECK(report.code_parsed);
  CHECK(report.control_flow_analyzed);
  CHECK_EQ(report.chunks.size(), 6U);
  CHECK_EQ(report.atoms.count, 4U);
  CHECK_EQ(report.atom_name(1), std::string("mod"));
  CHECK_EQ(report.atom_name(2), std::string("hello"));
  CHECK_EQ(report.imports.size(), 1U);
  CHECK_EQ(report.exports.size(), 1U);
  CHECK_EQ(report.instructions.size(), 10U);
  CHECK_EQ(report.functions.size(), 1U);
  CHECK_EQ(report.labels.size(), 2U);
  CHECK_EQ(report.functions.front().header_label, 1U);
  CHECK_EQ(report.functions.front().entry_label, 2U);
  CHECK(report.code.has_value());
  CHECK_EQ(report.code->label_count, 3U);
  CHECK_EQ(report.code->function_count, 1U);
  CHECK(!report.blocks.empty());
  const std::string disassembly = beam_audit::render_disassembly(report);
  CHECK(disassembly.find("label") != std::string::npos);
  CHECK(disassembly.find("func_info") != std::string::npos);
  CHECK(disassembly.find("allocate") != std::string::npos);
  CHECK(disassembly.find("call_ext") != std::string::npos);
  CHECK(disassembly.find("move") != std::string::npos);

  const std::string path = "beam_audit_test_valid.beam";
  {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    CHECK(file.good());
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
  }
  const beam_audit::AuditReport file_report = beam_audit::audit_file(path);
  expect_clean(file_report, "valid BEAM file");
  if (std::getenv("BEAM_AUDIT_KEEP_FIXTURE") == nullptr) {
    std::remove(path.c_str());
  }
}

void test_iff_truncation() {
  using namespace beam_audit_test;
  std::vector<std::uint8_t> bad;
  append_string(bad, "FOR1");
  append_u32_be(bad, 100);
  append_string(bad, "BEAM");
  append_string(bad, "AtU8");
  append_u32_be(bad, 100);
  append_u32_be(bad, 0);

  const beam_audit::AuditReport report = beam_audit::audit_vector(bad);
  CHECK(!report.clean());
  CHECK(report.has_error_code("CHUNK_DATA_TRUNCATED") ||
        report.has_error_code("FOR1_TRUNCATED"));

  std::vector<std::uint8_t> padding_bad;
  append_string(padding_bad, "FOR1");
  append_u32_be(padding_bad, 20);
  append_string(padding_bad, "BEAM");
  append_string(padding_bad, "Code");
  append_u32_be(padding_bad, 1);
  append_u8(padding_bad, 0x01);
  const beam_audit::AuditReport padding_report =
      beam_audit::audit_vector(padding_bad);
  CHECK(!padding_report.clean());
  CHECK(padding_report.has_error_code("CHUNK_PADDING_OUT_OF_RANGE") ||
        padding_report.has_error_code("FOR1_TRUNCATED"));

  std::vector<std::uint8_t> huge_string_chunk;
  append_string(huge_string_chunk, "FOR1");
  append_u32_be(huge_string_chunk, 13);
  append_string(huge_string_chunk, "BEAM");
  append_string(huge_string_chunk, "StrT");
  append_u32_be(huge_string_chunk, 0xC3000006U);
  append_u8(huge_string_chunk, 0);
  const beam_audit::AuditReport huge_string_report =
      beam_audit::audit_vector(huge_string_chunk);
  CHECK(!huge_string_report.clean());
  CHECK(huge_string_report.has_error_code("CHUNK_DATA_TRUNCATED"));
}

void test_atom_extended_encoding() {
  using namespace beam_audit_test;
  using beam_audit::ExportEntry;

  const std::string emoji = "\xF0\x9F\x98\x80";
  std::string long_atom;
  for (int i = 0; i < 70; ++i) {
    long_atom += emoji;
  }
  CHECK_EQ(long_atom.size(), 280U);

  const std::vector<std::string> atoms = {"mod", long_atom, "ok"};
  const std::vector<ExportEntry> exports = {{3, 0, 2}};
  std::vector<std::uint8_t> code;
  append_bytes(code, label_instruction(1));
  append_bytes(code, func_info_instruction(1, 3, 0));
  append_bytes(code, label_instruction(2));
  append_bytes(code, return_instruction());
  append_bytes(code, int_code_end_instruction());

  BeamFileBuilder builder;
  builder.add_chunk("AtU8", atom_chunk_payload(atoms, true));
  builder.add_chunk("Code", code_chunk_payload(code, 19, 3, 1));
  builder.add_chunk("StrT", {});
  builder.add_chunk("ImpT", import_chunk_payload({}));
  builder.add_chunk("ExpT", export_chunk_payload(exports));
  builder.add_chunk("LitT",
                    std::vector<std::uint8_t>{0, 0, 0, 0, 0, 0, 0, 0});

  const beam_audit::AuditReport report =
      beam_audit::audit_vector(builder.build());
  expect_clean(report, "OTP28-style compact atom lengths");
  CHECK(report.atoms.extended_length_encoding);
  CHECK_EQ(report.atoms.count, 3U);
  CHECK_EQ(report.atoms.names.size(), 4U);
  CHECK_EQ(report.atom_name(2).size(), 280U);
  CHECK(report.atom_name(2) == long_atom);

  std::vector<std::uint8_t> malformed_atom_payload;
  append_u32_be(malformed_atom_payload, 2);
  append_u8(malformed_atom_payload, 2);
  append_string(malformed_atom_payload, "mo");
  BeamFileBuilder malformed_builder;
  malformed_builder.add_chunk("AtU8", malformed_atom_payload);
  const beam_audit::AuditReport malformed =
      beam_audit::audit_vector(malformed_builder.build());
  CHECK(!malformed.clean());
  CHECK(malformed.has_error_code("ATU8_PARSE_ERROR") ||
        malformed.has_error_code("ATOM_TABLE_TRAILING_BYTES"));

  std::vector<std::uint8_t> invalid_utf8_payload;
  append_u32_be(invalid_utf8_payload, 1);
  append_u8(invalid_utf8_payload, 3);
  append_bytes(invalid_utf8_payload,
               std::vector<std::uint8_t>{'a', 0xFFU, 'b'});
  BeamFileBuilder invalid_utf8_builder;
  invalid_utf8_builder.add_chunk("AtU8", invalid_utf8_payload);
  const beam_audit::AuditReport invalid_utf8_report =
      beam_audit::audit_vector(invalid_utf8_builder.build());
  CHECK(invalid_utf8_report.has_error_code("ATOM_INVALID_UTF8"));
}

void test_compact_varint_encoding() {
  using namespace beam_audit;
  using namespace beam_audit_test;

  const std::uint64_t values[] = {0, 1, 15, 16, 255, 256, 2047, 2048,
                                  65535, 65536, 1ULL << 40};
  for (std::uint64_t value : values) {
    const std::vector<std::uint8_t> encoded =
        compact_term(TermTag::Label, value);
    ByteReader reader(encoded.data(), encoded.size());
    const CompactTerm term = read_compact_term(reader);
    CHECK_EQ(term.value, value);
    CHECK(reader.at_end());
  }

  const std::vector<std::uint8_t> truncated = {0xDD, 0x01};
  ByteReader reader(truncated.data(), truncated.size());
  bool threw = false;
  try {
    (void)read_compact_term(reader);
  } catch (const BeamFormatError&) {
    threw = true;
  }
  CHECK(threw);

  std::vector<std::uint8_t> code;
  code.push_back(static_cast<std::uint8_t>(beam_audit::op::LABEL));
  code.push_back(0xDD);
  code.push_back(0x01);
  BeamFileBuilder builder;
  builder.add_chunk("AtU8",
                    atom_chunk_payload(std::vector<std::string>{"mod"}, false));
  builder.add_chunk("Code", code_chunk_payload(code, 1, 2, 1));
  builder.add_chunk("StrT", {});
  builder.add_chunk("ImpT", import_chunk_payload({}));
  builder.add_chunk("ExpT", export_chunk_payload({}));
  builder.add_chunk("LitT",
                    std::vector<std::uint8_t>{0, 0, 0, 0, 0, 0, 0, 0});
  const beam_audit::AuditReport report =
      beam_audit::audit_vector(builder.build());
  CHECK(!report.clean());
  CHECK(report.has_error_code("CODE_COMPACT_ENCODING_TRUNCATED"));
}

void test_cross_function_label_jump() {
  using namespace beam_audit_test;
  using beam_audit::ExportEntry;

  const std::vector<std::string> atoms = {"cross", "evil", "victim"};
  const std::vector<ExportEntry> exports = {{2, 0, 2}, {3, 0, 5}};

  std::vector<std::uint8_t> code;
  append_bytes(code, label_instruction(1));
  append_bytes(code, func_info_instruction(1, 2, 0));
  append_bytes(code, label_instruction(2));
  append_bytes(code, jump_instruction(5));
  append_bytes(code, label_instruction(4));
  append_bytes(code, func_info_instruction(1, 3, 0));
  append_bytes(code, label_instruction(5));
  append_bytes(code, return_instruction());
  append_bytes(code, int_code_end_instruction());

  BeamFileBuilder builder;
  builder.add_chunk("AtU8", atom_chunk_payload(atoms, false));
  builder.add_chunk("Code", code_chunk_payload(code, 28, 6, 2));
  builder.add_chunk("StrT", {});
  builder.add_chunk("ImpT", import_chunk_payload({}));
  builder.add_chunk("ExpT", export_chunk_payload(exports));
  builder.add_chunk("LitT",
                    std::vector<std::uint8_t>{0, 0, 0, 0, 0, 0, 0, 0});

  const beam_audit::AuditReport report =
      beam_audit::audit_vector(builder.build());
  CHECK(report.has_error_code("CROSS_FUNCTION_LABEL_JUMP"));
  if (!report.has_error_code("CROSS_FUNCTION_LABEL_JUMP")) {
    std::cerr << beam_audit::render_report_text(report);
  }
}

void test_merge_stack_depth_conflict() {
  using namespace beam_audit_test;
  using beam_audit::ExportEntry;

  const std::vector<std::string> atoms = {"merge_mod", "merge"};
  const std::vector<ExportEntry> exports = {{2, 0, 2}};

  std::vector<std::uint8_t> code;
  append_bytes(code, label_instruction(1));
  append_bytes(code, func_info_instruction(1, 2, 0));
  append_bytes(code, label_instruction(2));
  append_bytes(code, bif2_instruction(0, 3, 0, 1, 0));

  append_bytes(code, allocate_instruction(2, 0));
  append_bytes(code, move_instruction(term_x(0), term_y(0)));
  append_bytes(code, jump_instruction(5));

  append_bytes(code, label_instruction(3));
  append_bytes(code, allocate_instruction(1, 0));
  append_bytes(code, move_instruction(term_x(0), term_y(0)));
  append_bytes(code, jump_instruction(5));

  append_bytes(code, label_instruction(5));
  append_bytes(code, move_instruction(term_y(2), term_x(0)));
  append_bytes(code, return_instruction());
  append_bytes(code, int_code_end_instruction());

  BeamFileBuilder builder;
  builder.add_chunk("AtU8", atom_chunk_payload(atoms, false));
  builder.add_chunk("Code", code_chunk_payload(code, 64, 6, 1));
  builder.add_chunk("StrT", {});
  builder.add_chunk("ImpT", import_chunk_payload({}));
  builder.add_chunk("ExpT", export_chunk_payload(exports));
  builder.add_chunk("LitT",
                    std::vector<std::uint8_t>{0, 0, 0, 0, 0, 0, 0, 0});

  const beam_audit::AuditReport report =
      beam_audit::audit_vector(builder.build());
  CHECK(report.has_error_code("STACK_DEPTH_MERGE_CONFLICT"));
  CHECK(report.has_error_code("Y_REGISTER_OUT_OF_ALLOCATED_FRAME"));
  if (!report.has_error_code("STACK_DEPTH_MERGE_CONFLICT") ||
      !report.has_error_code("Y_REGISTER_OUT_OF_ALLOCATED_FRAME")) {
    std::cerr << beam_audit::render_report_text(report);
  }
}

void test_reference_and_container_policy() {
  using namespace beam_audit_test;
  using beam_audit::ExportEntry;
  using beam_audit::ImportEntry;

  const std::vector<std::string> atoms = {"mod", "hello", "erlang", "halt"};
  std::vector<std::uint8_t> code;
  append_bytes(code, label_instruction(1));
  append_bytes(code, func_info_instruction(1, 2, 0));
  append_bytes(code, label_instruction(2));
  append_bytes(code, call_ext_instruction(1, 9));
  append_bytes(code, return_instruction());
  append_bytes(code, int_code_end_instruction());

  BeamFileBuilder bad_call_builder;
  bad_call_builder.add_chunk("AtU8", atom_chunk_payload(atoms, false));
  bad_call_builder.add_chunk("Code", code_chunk_payload(code, 7, 3, 1));
  bad_call_builder.add_chunk("StrT", {});
  bad_call_builder.add_chunk("ImpT",
                             import_chunk_payload(std::vector<ImportEntry>{
                                 {3, 4, 1}}));
  bad_call_builder.add_chunk("ExpT",
                             export_chunk_payload(std::vector<ExportEntry>{
                                 {2, 0, 2}}));
  bad_call_builder.add_chunk("LitT",
                               std::vector<std::uint8_t>{0, 0, 0, 0, 0, 0, 0, 0});
  const beam_audit::AuditReport bad_call =
      beam_audit::audit_vector(bad_call_builder.build());
  CHECK(bad_call.has_error_code("CALL_EXT_IMPORT_OUT_OF_RANGE"));

  BeamFileBuilder bad_export_builder;
  bad_export_builder.add_chunk("AtU8", atom_chunk_payload(atoms, false));
  bad_export_builder.add_chunk("Code", code_chunk_payload(code, 7, 3, 1));
  bad_export_builder.add_chunk("StrT", {});
  bad_export_builder.add_chunk("ImpT", import_chunk_payload({}));
  bad_export_builder.add_chunk("ExpT",
                                export_chunk_payload(std::vector<ExportEntry>{
                                    {2, 0, 99}}));
  bad_export_builder.add_chunk("LitT",
                                std::vector<std::uint8_t>{0, 0, 0, 0, 0, 0, 0, 0});
  const beam_audit::AuditReport bad_export =
      beam_audit::audit_vector(bad_export_builder.build());
  CHECK(bad_export.has_error_code("EXPORT_LABEL_UNDEFINED"));

  BeamFileBuilder missing_code_builder;
  missing_code_builder.add_chunk("AtU8", atom_chunk_payload(atoms, false));
  missing_code_builder.add_chunk("StrT", {});
  missing_code_builder.add_chunk("ImpT", import_chunk_payload({}));
  missing_code_builder.add_chunk("ExpT", export_chunk_payload({}));
  missing_code_builder.add_chunk("LitT",
                                  std::vector<std::uint8_t>{0, 0, 0, 0, 0, 0, 0, 0});
  const beam_audit::AuditReport missing_code =
      beam_audit::audit_vector(missing_code_builder.build());
  CHECK(missing_code.has_error_code("MISSING_CORE_CHUNK"));

  BeamFileBuilder duplicate_code_builder;
  duplicate_code_builder.add_chunk("AtU8", atom_chunk_payload(atoms, false));
  duplicate_code_builder.add_chunk("Code", code_chunk_payload(code, 7, 3, 1));
  std::vector<std::uint8_t> other_code = code;
  other_code.push_back(0x99);
  duplicate_code_builder.add_chunk("Code",
                                   code_chunk_payload(other_code, 153, 3, 1));
  duplicate_code_builder.add_chunk("StrT", {});
  duplicate_code_builder.add_chunk("ImpT", import_chunk_payload({}));
  duplicate_code_builder.add_chunk("ExpT", export_chunk_payload({}));
  duplicate_code_builder.add_chunk("LitT",
                                   std::vector<std::uint8_t>{0, 0, 0, 0, 0, 0, 0, 0});
  const beam_audit::AuditReport duplicate_code =
      beam_audit::audit_vector(duplicate_code_builder.build());
  CHECK(duplicate_code.has_error_code("DUPLICATE_CODE_CONFLICT"));
}

void run_test(const char* name, void (*test)()) {
  std::cout << "[ RUN      ] " << name << '\n';
  const int before = g_failures;
  try {
    test();
  } catch (const std::exception& error) {
    ++g_failures;
    std::cerr << "Test threw exception: " << error.what() << '\n';
  } catch (...) {
    ++g_failures;
    std::cerr << "Test threw unknown exception\n";
  }
  if (g_failures == before) {
    std::cout << "[       OK ] " << name << '\n';
  } else {
    std::cout << "[  FAILED  ] " << name << '\n';
  }
}

}  // namespace

int main() {
  run_test("valid_beam_module", test_valid_beam_module);
  run_test("iff_truncation", test_iff_truncation);
  run_test("atom_extended_encoding", test_atom_extended_encoding);
  run_test("compact_varint_encoding", test_compact_varint_encoding);
  run_test("cross_function_label_jump", test_cross_function_label_jump);
  run_test("merge_stack_depth_conflict", test_merge_stack_depth_conflict);
  run_test("reference_and_container_policy", test_reference_and_container_policy);

  std::cout << "\n" << g_checks << " checks, " << g_failures
            << " failures\n";
  return g_failures == 0 ? 0 : 1;
}
