#include "dexaudit/dex_audit.h"
#include "dex_fixture.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;

std::string digest_hex(const dexaudit::Sha1Digest& digest) {
  constexpr std::array<char, 16U> digits = {'0', '1', '2', '3', '4', '5', '6', '7',
                                            '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
  std::string output;
  for (std::uint8_t byte : digest.bytes) {
    output.push_back(digits[static_cast<std::size_t>(byte >> 4U)]);
    output.push_back(digits[static_cast<std::size_t>(byte & 0x0fU)]);
  }
  return output;
}

void check(bool condition, const std::string& description) {
  if (!condition) {
    ++failures;
    std::cerr << "FAIL: " << description << '\n';
  }
}

void print_report(const dexaudit::AuditResult& report) {
  for (const dexaudit::Diagnostic& diagnostic : report.diagnostics) {
    std::cerr << "  " << dexaudit::error_code_name(diagnostic.code) << " @0x"
              << std::hex << diagnostic.offset << std::dec << ": "
              << diagnostic.message << '\n';
  }
}

void expect_clean(const dexaudit::AuditResult& report, const std::string& context) {
  check(report.ok(), context + " expected no diagnostics");
  if (!report.ok()) {
    print_report(report);
  }
}

void expect_code(const dexaudit::AuditResult& report, dexaudit::ErrorCode code,
                 const std::string& context) {
  check(report.contains(code), context + " expected " + dexaudit::error_code_name(code));
  if (!report.contains(code)) {
    print_report(report);
  }
}

void test_checksum_primitives() {
  const std::array<std::uint8_t, 9U> digits = {'1', '2', '3', '4', '5',
                                                '6', '7', '8', '9'};
  check(dexaudit::adler32(digits.data(), digits.size()) == 0x091e01deU,
        "Adler-32 known vector");

  const std::array<std::uint8_t, 3U> abc = {'a', 'b', 'c'};
  check(digest_hex(dexaudit::sha1(abc.data(), abc.size())) ==
            "a9993e364706816aba3e25717850c26c9cd0d89d",
        "SHA-1 known vector");

  const std::array<std::uint8_t, 43U> quick = {
      'T', 'h', 'e', ' ', 'q', 'u', 'i', 'c', 'k', ' ', 'b', 'r', 'o', 'w',
      'n', ' ', 'f', 'o', 'x', ' ', 'j', 'u', 'm', 'p', 's', ' ', 'o', 'v',
      'e', 'r', ' ', 't', 'h', 'e', ' ', 'l', 'a', 'z', 'y', ' ', 'd', 'o',
      'g'};
  check(digest_hex(dexaudit::sha1(quick.data(), quick.size())) ==
            "2fd4e1c67a2d28fced849ee1bb76e7391b93eb12",
        "SHA-1 long known vector");
  const std::string padding_edge =
      "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
  check(digest_hex(dexaudit::sha1(
            reinterpret_cast<const std::uint8_t*>(padding_edge.data()),
            padding_edge.size())) ==
            "84983e441c3bd26ebaae4aa1f95129e5e54670f1",
        "SHA-1 padding-boundary known vector");
  check(digest_hex(dexaudit::sha1(nullptr, 0U)) ==
            "da39a3ee5e6b4b0d3255bfef95601890afd80709",
        "SHA-1 empty vector");
}

void test_leb128_decoder() {
  const std::array<std::uint8_t, 5U> max_uleb = {0xffU, 0xffU, 0xffU, 0xffU, 0x0fU};
  const dexaudit::Uleb128Result max_value =
      dexaudit::decode_uleb128(max_uleb.data(), max_uleb.size());
  check(max_value.ok() && max_value.value == 0xffffffffU && max_value.bytes_consumed == 5U,
        "ULEB128 max uint32");

  const std::array<std::uint8_t, 6U> six_byte_uleb = {
      0x81U, 0x80U, 0x80U, 0x80U, 0x80U, 0x00U};
  const dexaudit::Uleb128Result too_long =
      dexaudit::decode_uleb128(six_byte_uleb.data(), six_byte_uleb.size());
  check(too_long.status == dexaudit::Leb128Status::TooLong,
        "ULEB128 six-byte encoding rejected");

  const std::array<std::uint8_t, 5U> uleb_overflow = {
      0xffU, 0xffU, 0xffU, 0xffU, 0x7fU};
  const dexaudit::Uleb128Result overflow =
      dexaudit::decode_uleb128(uleb_overflow.data(), uleb_overflow.size());
  check(overflow.status == dexaudit::Leb128Status::Overflow,
        "ULEB128 fifth-byte overflow rejected");

  const std::array<std::uint8_t, 2U> truncated = {0x80U, 0x80U};
  const dexaudit::Uleb128Result cut =
      dexaudit::decode_uleb128(truncated.data(), truncated.size());
  check(cut.status == dexaudit::Leb128Status::Truncated,
        "ULEB128 unterminated at EOF rejected");

  const std::array<std::uint8_t, 1U> minus_one = {0x7fU};
  const dexaudit::Sleb128Result negative =
      dexaudit::decode_sleb128(minus_one.data(), minus_one.size());
  check(negative.ok() && negative.value == -1 && negative.bytes_consumed == 1U,
        "SLEB128 -1");

  const std::array<std::uint8_t, 5U> five_byte_minus_one = {
      0xffU, 0xffU, 0xffU, 0xffU, 0x7fU};
  const dexaudit::Sleb128Result extended =
      dexaudit::decode_sleb128(five_byte_minus_one.data(), five_byte_minus_one.size());
  check(extended.ok() && extended.value == -1,
        "SLEB128 five-byte sign extension");

  const std::array<std::uint8_t, 5U> sleb_overflow = {
      0xffU, 0xffU, 0xffU, 0xffU, 0x0fU};
  const dexaudit::Sleb128Result bad_signed =
      dexaudit::decode_sleb128(sleb_overflow.data(), sleb_overflow.size());
  check(bad_signed.status == dexaudit::Leb128Status::Overflow,
        "SLEB128 inconsistent fifth-byte sign bits rejected");

  const std::array<std::uint8_t, 6U> six_byte_sleb = {
      0x81U, 0x80U, 0x80U, 0x80U, 0x80U, 0x00U};
  const dexaudit::Sleb128Result too_long_signed =
      dexaudit::decode_sleb128(six_byte_sleb.data(), six_byte_sleb.size());
  check(too_long_signed.status == dexaudit::Leb128Status::TooLong,
        "SLEB128 six-byte encoding rejected");
}

void test_valid_dex_versions() {
  const std::array<std::uint16_t, 3U> versions = {35U, 39U, 41U};
  for (std::uint16_t version : versions) {
    const testdex::Fixture fixture = testdex::make_dex(version);
    const dexaudit::AuditResult report = dexaudit::audit_dex(fixture.bytes);
    expect_clean(report, "valid DEX " + std::to_string(version));
  }
}

void test_header_integrity_failures() {
  {
    testdex::Fixture fixture = testdex::make_dex(39U);
    fixture.bytes[fixture.string_data_off + 1U] ^= 0x01U;
    const dexaudit::AuditResult report = dexaudit::audit_dex(fixture.bytes);
    expect_code(report, dexaudit::ErrorCode::BadChecksum, "checksum tamper");
  }
  {
    testdex::Fixture fixture = testdex::make_dex(39U);
    fixture.bytes[12U] ^= 0x01U;
    testdex::refresh_checksum(fixture.bytes);
    const dexaudit::AuditResult report = dexaudit::audit_dex(fixture.bytes);
    expect_code(report, dexaudit::ErrorCode::BadSignature, "signature tamper");
    check(!report.contains(dexaudit::ErrorCode::BadChecksum),
          "signature tamper with repaired Adler-32 has no checksum error");
  }
  {
    testdex::Fixture fixture = testdex::make_dex(35U);
    fixture.bytes.push_back(0xdeU);
    fixture.bytes.push_back(0xadU);
    fixture.bytes.push_back(0xbeU);
    fixture.bytes.push_back(0xefU);
    const dexaudit::AuditResult report = dexaudit::audit_dex(fixture.bytes);
    expect_code(report, dexaudit::ErrorCode::FileSizeMismatch,
                "appended hidden payload");
  }
  {
    testdex::Fixture fixture = testdex::make_dex(35U);
    fixture.bytes[6U] = '0';
    testdex::refresh_hashes(fixture.bytes);
    const dexaudit::AuditResult report = dexaudit::audit_dex(fixture.bytes);
    expect_code(report, dexaudit::ErrorCode::UnsupportedDexVersion,
                "unsupported version after hash repair");
  }
  {
    const std::array<std::uint8_t, 8U> tiny = {0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U};
    const dexaudit::AuditResult report = dexaudit::audit_dex(tiny.data(), tiny.size());
    expect_code(report, dexaudit::ErrorCode::TruncatedInput, "short header");
  }
}

void test_map_list_deception() {
  {
    testdex::Fixture fixture = testdex::make_dex(39U);
    const std::size_t string_id_map = fixture.map_entry(0x0001U);
    testdex::write_u32(fixture.bytes, string_id_map + 4U, 6U);
    testdex::refresh_hashes(fixture.bytes);
    const dexaudit::AuditResult report = dexaudit::audit_dex(fixture.bytes);
    expect_code(report, dexaudit::ErrorCode::MapHeaderMismatch,
                "map size differs from header");
  }
  {
    testdex::Fixture fixture = testdex::make_dex(39U);
    const std::size_t type_id_map = fixture.map_entry(0x0002U);
    testdex::write_u32(fixture.bytes, type_id_map + 8U, 0U);
    testdex::refresh_hashes(fixture.bytes);
    const dexaudit::AuditResult report = dexaudit::audit_dex(fixture.bytes);
    expect_code(report, dexaudit::ErrorCode::MapHeaderMismatch,
                "map offset differs from header");
  }
  {
    testdex::Fixture fixture = testdex::make_dex(39U);
    const std::size_t type_id_map = fixture.map_entry(0x0002U);
    testdex::write_u16(fixture.bytes, type_id_map, 0x0001U);
    testdex::refresh_hashes(fixture.bytes);
    const dexaudit::AuditResult report = dexaudit::audit_dex(fixture.bytes);
    expect_code(report, dexaudit::ErrorCode::DuplicateMapType,
                "duplicate map_item type");
  }
  {
    testdex::Fixture fixture = testdex::make_dex(39U);
    testdex::write_u32(fixture.bytes, 52U, 112U);
    testdex::refresh_hashes(fixture.bytes);
    const dexaudit::AuditResult report = dexaudit::audit_dex(fixture.bytes);
    expect_code(report, dexaudit::ErrorCode::MapOutOfBounds,
                "map_list redirected into index table");
  }
}

void test_index_table_overlap() {
  testdex::Fixture fixture = testdex::make_dex(39U);
  testdex::write_u32(fixture.bytes, 68U, 112U);
  testdex::refresh_hashes(fixture.bytes);
  const dexaudit::AuditResult report = dexaudit::audit_dex(fixture.bytes);
  expect_code(report, dexaudit::ErrorCode::TableOverlap, "type_ids overlaps string_ids");
}

void test_leb128_payload_attack() {
  testdex::Fixture fixture = testdex::make_dex(39U);
  const std::array<std::uint8_t, 6U> six_byte_uleb = {
      0x81U, 0x80U, 0x80U, 0x80U, 0x80U, 0x00U};
  if (fixture.class_data_off + six_byte_uleb.size() > fixture.bytes.size()) {
    check(false, "class_data room for LEB128 attack");
    return;
  }
  std::copy(six_byte_uleb.begin(), six_byte_uleb.end(),
            fixture.bytes.begin() + static_cast<std::ptrdiff_t>(fixture.class_data_off));
  testdex::refresh_hashes(fixture.bytes);
  const dexaudit::AuditResult report = dexaudit::audit_dex(fixture.bytes);
  expect_code(report, dexaudit::ErrorCode::InvalidLeb128,
              "six-byte ULEB128 in class_data");
}

void test_string_data_failures() {
  {
    testdex::Fixture fixture = testdex::make_dex(39U);
    fixture.bytes[fixture.string_data_off] = 2U;
    testdex::refresh_hashes(fixture.bytes);
    const dexaudit::AuditResult report = dexaudit::audit_dex(fixture.bytes);
    expect_code(report, dexaudit::ErrorCode::StringLengthMismatch,
                "declared UTF-16 length differs from payload");
  }
  {
    testdex::Fixture fixture = testdex::make_dex(39U);
    fixture.bytes[fixture.string_data_off + 1U] = 0x80U;
    testdex::refresh_hashes(fixture.bytes);
    const dexaudit::AuditResult report = dexaudit::audit_dex(fixture.bytes);
    expect_code(report, dexaudit::ErrorCode::InvalidMutf8,
                "invalid MUTF-8 leading byte");
  }
}

void test_code_item_failures() {
  {
    testdex::Fixture fixture = testdex::make_dex(39U);
    testdex::write_u16(fixture.bytes, fixture.code_off + 2U, 3U);
    testdex::refresh_hashes(fixture.bytes);
    const dexaudit::AuditResult report = dexaudit::audit_dex(fixture.bytes);
    expect_code(report, dexaudit::ErrorCode::RegisterSizeMismatch,
                "ins_size greater than registers_size");
  }
  {
    testdex::Fixture fixture = testdex::make_dex(39U);
    testdex::write_u16(fixture.bytes, fixture.code_off + 4U, 3U);
    testdex::refresh_hashes(fixture.bytes);
    const dexaudit::AuditResult report = dexaudit::audit_dex(fixture.bytes);
    expect_code(report, dexaudit::ErrorCode::RegisterSizeMismatch,
                "outs_size greater than registers_size");
  }
  {
    testdex::Fixture fixture = testdex::make_dex(39U);
    testdex::write_u32(fixture.bytes, fixture.code_off + 12U, 0x40000000U);
    testdex::refresh_hashes(fixture.bytes);
    const dexaudit::AuditResult report = dexaudit::audit_dex(fixture.bytes);
    expect_code(report, dexaudit::ErrorCode::InsnsOutOfBounds,
                "instruction stream exceeds data section");
  }
  {
    testdex::Fixture fixture = testdex::make_dex(39U);
    testdex::write_u16(fixture.bytes, fixture.code_off + 24U, 2U);
    testdex::refresh_hashes(fixture.bytes);
    const dexaudit::AuditResult report = dexaudit::audit_dex(fixture.bytes);
    expect_code(report, dexaudit::ErrorCode::BadTryItem,
                "try_item covers beyond insns_size");
  }
  {
    testdex::Fixture fixture = testdex::make_dex(39U);
    fixture.bytes[fixture.code_off + 31U] = 5U;
    testdex::refresh_hashes(fixture.bytes);
    const dexaudit::AuditResult report = dexaudit::audit_dex(fixture.bytes);
    expect_code(report, dexaudit::ErrorCode::BadExceptionHandler,
                "catch handler target exceeds insns_size");
  }
}

void test_class_data_reference_out_of_data() {
  testdex::Fixture fixture = testdex::make_dex(39U);
  testdex::write_u32(fixture.bytes, 100U + 24U, 0xffffff00U);
  testdex::refresh_hashes(fixture.bytes);
  const dexaudit::AuditResult report = dexaudit::audit_dex(fixture.bytes);
  expect_code(report, dexaudit::ErrorCode::SectionOutOfData,
              "class_data_off outside data section");
}

void test_data_section_overlap() {
  testdex::Fixture fixture = testdex::make_dex(39U);
  testdex::write_u32(fixture.bytes, 100U + 24U,
                     static_cast<std::uint32_t>(fixture.type_list_off));
  testdex::refresh_hashes(fixture.bytes);
  const dexaudit::AuditResult report = dexaudit::audit_dex(fixture.bytes);
  expect_code(report, dexaudit::ErrorCode::SectionOverlap,
              "class_data_item overlaps type_list");
}

}  // namespace

int main() {
  test_checksum_primitives();
  test_leb128_decoder();
  test_valid_dex_versions();
  test_header_integrity_failures();
  test_map_list_deception();
  test_index_table_overlap();
  test_leb128_payload_attack();
  test_string_data_failures();
  test_code_item_failures();
  test_class_data_reference_out_of_data();
  test_data_section_overlap();

  if (failures != 0) {
    std::cerr << failures << " test(s) failed\n";
    return 1;
  }
  std::cout << "all dex audit tests passed\n";
  return 0;
}
