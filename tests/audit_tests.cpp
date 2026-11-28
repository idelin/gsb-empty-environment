#include "pcapng/audit.hpp"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

using pcapng_audit::AuditResult;
using pcapng_audit::ByteOrder;
using pcapng_audit::Diagnostic;
using pcapng_audit::DiagnosticCode;
using pcapng_audit::Severity;
using Bytes = std::vector<std::uint8_t>;

int failure_count = 0;

void expect(bool condition, const std::string& context,
            const std::string& detail) {
  if (!condition) {
    std::cerr << "FAIL [" << context << "] " << detail << '\n';
    ++failure_count;
  }
}

void expect_size(std::size_t actual, std::size_t expected,
                 const std::string& context, const std::string& detail) {
  if (actual != expected) {
    std::cerr << "FAIL [" << context << "] " << detail << ": expected "
              << expected << ", got " << actual << '\n';
    ++failure_count;
  }
}

void expect_u64(std::uint64_t actual, std::uint64_t expected,
                const std::string& context, const std::string& detail) {
  if (actual != expected) {
    std::cerr << "FAIL [" << context << "] " << detail << ": expected "
              << expected << ", got " << actual << '\n';
    ++failure_count;
  }
}

void expect_diagnostic(const AuditResult& result, DiagnosticCode code,
                       Severity severity, const std::string& context) {
  for (const Diagnostic& diagnostic : result.diagnostics) {
    if (diagnostic.code == code) {
      expect(diagnostic.severity == severity, context,
             std::string("diagnostic has unexpected severity: ") +
                 pcapng_audit::to_string(code));
      return;
    }
  }
  expect(false, context,
         std::string("missing diagnostic: ") + pcapng_audit::to_string(code));
}

void put_u16(Bytes& output, std::uint16_t value, ByteOrder order) {
  if (order == ByteOrder::LittleEndian) {
    output.push_back(static_cast<std::uint8_t>(value & 0x00FFU));
    output.push_back(static_cast<std::uint8_t>((value >> 8U) & 0x00FFU));
  } else {
    output.push_back(static_cast<std::uint8_t>((value >> 8U) & 0x00FFU));
    output.push_back(static_cast<std::uint8_t>(value & 0x00FFU));
  }
}

void put_u32(Bytes& output, std::uint32_t value, ByteOrder order) {
  if (order == ByteOrder::LittleEndian) {
    for (std::size_t i = 0; i < 4U; ++i) {
      output.push_back(static_cast<std::uint8_t>(
          (value >> (8U * static_cast<unsigned>(i))) & 0x000000FFU));
    }
  } else {
    for (std::size_t i = 0; i < 4U; ++i) {
      const unsigned shift = 8U * static_cast<unsigned>(3U - i);
      output.push_back(
          static_cast<std::uint8_t>((value >> shift) & 0x000000FFU));
    }
  }
}

void put_u64(Bytes& output, std::uint64_t value, ByteOrder order) {
  if (order == ByteOrder::LittleEndian) {
    for (std::size_t i = 0; i < 8U; ++i) {
      output.push_back(static_cast<std::uint8_t>(
          (value >> (8U * static_cast<unsigned>(i))) & 0x00000000000000FFU));
    }
  } else {
    for (std::size_t i = 0; i < 8U; ++i) {
      const unsigned shift = 8U * static_cast<unsigned>(7U - i);
      output.push_back(
          static_cast<std::uint8_t>((value >> shift) & 0x00000000000000FFU));
    }
  }
}

void write_u32_at(Bytes& output, std::size_t offset, std::uint32_t value,
                  ByteOrder order) {
  Bytes encoded;
  put_u32(encoded, value, order);
  for (std::size_t i = 0; i < encoded.size(); ++i) {
    output[offset + i] = encoded[i];
  }
}

void append(Bytes& destination, const Bytes& source) {
  destination.insert(destination.end(), source.begin(), source.end());
}

Bytes join(const Bytes& first, const Bytes& second) {
  Bytes result = first;
  append(result, second);
  return result;
}

Bytes make_block(std::uint32_t type, const Bytes& body, ByteOrder order) {
  Bytes block;
  const std::uint32_t total_length =
      static_cast<std::uint32_t>(8U + body.size() + 4U);
  put_u32(block, type, order);
  put_u32(block, total_length, order);
  append(block, body);
  put_u32(block, total_length, order);
  return block;
}

void append_option(Bytes& options, std::uint16_t code, const Bytes& value,
                   ByteOrder order) {
  put_u16(options, code, order);
  put_u16(options, static_cast<std::uint16_t>(value.size()), order);
  append(options, value);
  while ((options.size() & 3U) != 0U) {
    options.push_back(0U);
  }
}

void append_end_option(Bytes& options, ByteOrder order) {
  append_option(options, 0U, Bytes{}, order);
}

Bytes make_shb(ByteOrder order, std::uint64_t section_length,
               std::uint16_t major = 1U, std::uint16_t minor = 0U,
               const Bytes& options = Bytes{}) {
  Bytes body;
  put_u32(body, pcapng_audit::kByteOrderMagic, order);
  put_u16(body, major, order);
  put_u16(body, minor, order);
  put_u64(body, section_length, order);
  append(body, options);
  return make_block(pcapng_audit::kSectionHeaderBlock, body, order);
}

Bytes make_idb(ByteOrder order, std::uint16_t link_type = 1U,
               std::uint32_t snap_len = 65535U,
               const Bytes& options = Bytes{}) {
  Bytes body;
  put_u16(body, link_type, order);
  put_u16(body, 0U, order);
  put_u32(body, snap_len, order);
  append(body, options);
  return make_block(pcapng_audit::kInterfaceDescriptionBlock, body, order);
}

Bytes make_epb(ByteOrder order, std::uint32_t interface_id,
               std::uint64_t timestamp, std::uint32_t captured_length,
               std::uint32_t original_length, const Bytes& packet,
               const Bytes& options = Bytes{}) {
  Bytes body;
  put_u32(body, interface_id, order);
  put_u32(body, static_cast<std::uint32_t>(timestamp >> 32U), order);
  put_u32(body, static_cast<std::uint32_t>(timestamp & 0xFFFFFFFFU), order);
  put_u32(body, captured_length, order);
  put_u32(body, original_length, order);
  append(body, packet);
  while ((body.size() & 3U) != 0U) {
    body.push_back(0U);
  }
  append(body, options);
  return make_block(pcapng_audit::kEnhancedPacketBlock, body, order);
}

Bytes make_spb(ByteOrder order, std::uint32_t original_length,
               const Bytes& packet) {
  Bytes body;
  put_u32(body, original_length, order);
  append(body, packet);
  while ((body.size() & 3U) != 0U) {
    body.push_back(0U);
  }
  return make_block(pcapng_audit::kSimplePacketBlock, body, order);
}

Bytes make_isb(ByteOrder order, std::uint32_t interface_id,
               std::uint64_t timestamp, const Bytes& options = Bytes{}) {
  Bytes body;
  put_u32(body, interface_id, order);
  put_u32(body, static_cast<std::uint32_t>(timestamp >> 32U), order);
  put_u32(body, static_cast<std::uint32_t>(timestamp & 0xFFFFFFFFU), order);
  append(body, options);
  return make_block(pcapng_audit::kInterfaceStatisticsBlock, body, order);
}

Bytes make_nrb(ByteOrder order, const Bytes& options = Bytes{}) {
  Bytes body;
  put_u16(body, 0U, order);
  put_u16(body, 0U, order);
  append(body, options);
  return make_block(pcapng_audit::kNameResolutionBlock, body, order);
}

void test_valid_mixed_endian_multisection() {
  const std::string context = "valid_mixed_endian_multisection";

  Bytes shb_options;
  append_option(shb_options, 1U, Bytes{'o', 's'}, ByteOrder::LittleEndian);
  append_end_option(shb_options, ByteOrder::LittleEndian);

  Bytes idb_options;
  append_option(idb_options, 2U, Bytes{'e', 't', 'h', '0'}, ByteOrder::LittleEndian);
  append_end_option(idb_options, ByteOrder::LittleEndian);

  const Bytes idb1 = make_idb(ByteOrder::LittleEndian, 1U, 65535U, idb_options);
  const Bytes epb1 = make_epb(ByteOrder::LittleEndian, 0U, 100U, 4U, 4U,
                              Bytes{0xDE, 0xAD, 0xBE, 0xEF});
  const Bytes epb2 = make_epb(ByteOrder::LittleEndian, 0U, 200U, 3U, 3U,
                              Bytes{1U, 2U, 3U});

  Bytes nrb_options;
  append_option(nrb_options, 1U, Bytes{'n', 'r', 'b'}, ByteOrder::LittleEndian);
  append_end_option(nrb_options, ByteOrder::LittleEndian);
  const Bytes nrb = make_nrb(ByteOrder::LittleEndian, nrb_options);

  Bytes isb_options;
  append_end_option(isb_options, ByteOrder::LittleEndian);
  const Bytes isb =
      make_isb(ByteOrder::LittleEndian, 0U, 250U, isb_options);

  Bytes content1 = join(epb1, epb2);
  content1 = join(idb1, content1);
  content1 = join(content1, nrb);
  content1 = join(content1, isb);

  const Bytes shb1 = make_shb(
      ByteOrder::LittleEndian, static_cast<std::uint64_t>(content1.size()), 1U,
      0U, shb_options);

  Bytes idb2_options;
  append_option(idb2_options, 1U, Bytes{'b', 'e'}, ByteOrder::BigEndian);
  append_end_option(idb2_options, ByteOrder::BigEndian);
  const Bytes idb2 =
      make_idb(ByteOrder::BigEndian, 1U, 65535U, idb2_options);
  Bytes epb3_options;
  append_option(epb3_options, 1U, Bytes{0xCAU, 0xFEU}, ByteOrder::BigEndian);
  append_end_option(epb3_options, ByteOrder::BigEndian);
  const Bytes epb3 = make_epb(ByteOrder::BigEndian, 0U, 50U, 1U, 1U,
                              Bytes{0x42U}, epb3_options);
  const Bytes spb = make_spb(ByteOrder::BigEndian, 2U, Bytes{0xAAU, 0xBBU});

  Bytes content2 = join(idb2, epb3);
  content2 = join(content2, spb);

  const Bytes shb2 = make_shb(
      ByteOrder::BigEndian, static_cast<std::uint64_t>(content2.size()));

  Bytes file = join(shb1, content1);
  file = join(file, shb2);
  file = join(file, content2);

  const AuditResult result = pcapng_audit::audit_pcapng(file);
  expect(result.ok(), context, "valid file was rejected");
  expect(result.clean(), context, "valid file produced a diagnostic");
  expect_size(result.sections.size(), 2U, context, "section count");
  expect_size(result.interfaces.size(), 2U, context, "interface count");
  expect_size(result.packets.size(), 3U, context, "EPB count");
  expect_size(result.blocks.size(), 10U, context, "block count");

  if (result.sections.size() == 2U) {
    expect(result.sections[0].byte_order == ByteOrder::LittleEndian, context,
           "first section byte order");
    expect(result.sections[1].byte_order == ByteOrder::BigEndian, context,
           "second section byte order");
    expect_u64(result.sections[0].actual_length,
               static_cast<std::uint64_t>(content1.size()), context,
               "first section actual length");
    expect_u64(result.sections[0].declared_length,
               static_cast<std::uint64_t>(content1.size()), context,
               "first section declared length");
    expect_u64(result.sections[1].actual_length,
               static_cast<std::uint64_t>(content2.size()), context,
               "second section actual length");
  }

  if (result.interfaces.size() == 2U) {
    expect(result.interfaces[0].id == 0U, context,
           "first interface starts at ID zero");
    expect(result.interfaces[1].id == 0U, context,
           "interface IDs reset in a new section");
    expect_size(result.interfaces[0].section_index, 0U, context,
                "first interface section");
    expect_size(result.interfaces[1].section_index, 1U, context,
                "second interface section");
  }
}

void test_trailing_length_mismatch() {
  const std::string context = "trailing_length_mismatch";
  const Bytes shb = make_shb(ByteOrder::LittleEndian, UINT64_MAX);
  const Bytes idb = make_idb(ByteOrder::LittleEndian);
  Bytes file = join(shb, idb);

  const std::size_t idb_offset = shb.size();
  write_u32_at(file, idb_offset + idb.size() - 4U, 0xDEADBEEFU,
               ByteOrder::LittleEndian);

  const AuditResult result = pcapng_audit::audit_pcapng(file);
  expect(!result.ok(), context, "mismatched trailer was accepted");
  expect_diagnostic(result, DiagnosticCode::TrailingLengthMismatch,
                    Severity::Error, context);
}

void test_section_length_mismatch() {
  const std::string context = "section_length_mismatch";
  const Bytes content = make_idb(ByteOrder::LittleEndian);
  const Bytes shb = make_shb(
      ByteOrder::LittleEndian, static_cast<std::uint64_t>(content.size() + 4U));
  const Bytes file = join(shb, content);

  const AuditResult result = pcapng_audit::audit_pcapng(file);
  expect(!result.ok(), context, "mismatched Section Length was accepted");
  expect_diagnostic(result, DiagnosticCode::SectionLengthMismatch,
                    Severity::Error, context);
}

void test_cross_section_interface_reference() {
  const std::string context = "cross_section_interface_reference";
  const Bytes idb = make_idb(ByteOrder::LittleEndian);
  const Bytes epb = make_epb(ByteOrder::LittleEndian, 0U, 10U, 1U, 1U,
                             Bytes{0x11U});

  const Bytes content1 = join(idb, epb);
  const Bytes shb1 = make_shb(
      ByteOrder::LittleEndian, static_cast<std::uint64_t>(content1.size()));

  const Bytes content2 = epb;
  const Bytes shb2 = make_shb(
      ByteOrder::LittleEndian, static_cast<std::uint64_t>(content2.size()));

  Bytes file = join(shb1, content1);
  file = join(file, shb2);
  file = join(file, content2);

  const AuditResult result = pcapng_audit::audit_pcapng(file);
  expect(!result.ok(), context, "cross-section Interface ID was accepted");
  expect_diagnostic(result, DiagnosticCode::InterfaceOutOfRange,
                    Severity::Error, context);
  expect_size(result.sections.size(), 2U, context, "section count");
  if (result.sections.size() == 2U) {
    expect_size(result.sections[1].interface_count, 0U, context,
                "second section IDB table must be empty");
  }
}

void test_captured_exceeds_original() {
  const std::string context = "captured_exceeds_original";
  const Bytes idb = make_idb(ByteOrder::LittleEndian, 1U, 100U);
  const Bytes epb = make_epb(ByteOrder::LittleEndian, 0U, 1U, 10U, 5U,
                             Bytes(10U, 0x5AU));
  const Bytes content = join(idb, epb);
  const Bytes shb = make_shb(
      ByteOrder::LittleEndian, static_cast<std::uint64_t>(content.size()));

  const AuditResult result = pcapng_audit::audit_pcapng(join(shb, content));
  expect(!result.ok(), context, "Captured > Original was accepted");
  expect_diagnostic(result, DiagnosticCode::CapturedExceedsOriginal,
                    Severity::Error, context);
}

void test_captured_exceeds_snaplen() {
  const std::string context = "captured_exceeds_snaplen";
  const Bytes idb = make_idb(ByteOrder::LittleEndian, 1U, 4U);
  const Bytes epb = make_epb(ByteOrder::LittleEndian, 0U, 1U, 8U, 8U,
                             Bytes(8U, 0xA5U));
  const Bytes content = join(idb, epb);
  const Bytes shb = make_shb(
      ByteOrder::LittleEndian, static_cast<std::uint64_t>(content.size()));

  const AuditResult result = pcapng_audit::audit_pcapng(join(shb, content));
  expect(!result.ok(), context, "Captured > SnapLen was accepted");
  expect_diagnostic(result, DiagnosticCode::CapturedExceedsSnapLen,
                    Severity::Error, context);
}

void test_packet_data_overflow() {
  const std::string context = "packet_data_overflow";
  const Bytes idb = make_idb(ByteOrder::LittleEndian);
  const Bytes epb = make_epb(ByteOrder::LittleEndian, 0U, 1U, 64U, 64U,
                             Bytes{1U, 2U, 3U, 4U});
  const Bytes content = join(idb, epb);
  const Bytes shb = make_shb(
      ByteOrder::LittleEndian, static_cast<std::uint64_t>(content.size()));

  const AuditResult result = pcapng_audit::audit_pcapng(join(shb, content));
  expect(!result.ok(), context, "packet data overflow was accepted");
  expect_diagnostic(result, DiagnosticCode::PacketDataOverflow, Severity::Error,
                    context);
}

void test_option_length_overflow() {
  const std::string context = "option_length_overflow";
  Bytes options;
  put_u16(options, 1U, ByteOrder::LittleEndian);
  put_u16(options, 100U, ByteOrder::LittleEndian);
  const Bytes idb = make_idb(ByteOrder::LittleEndian, 1U, 65535U, options);
  const Bytes content = idb;
  const Bytes shb = make_shb(
      ByteOrder::LittleEndian, static_cast<std::uint64_t>(content.size()));

  const AuditResult result = pcapng_audit::audit_pcapng(join(shb, content));
  expect(!result.ok(), context, "oversized option was accepted");
  expect_diagnostic(result, DiagnosticCode::OptionLengthOverflow,
                    Severity::Error, context);
}

void test_hidden_bytes_after_end_of_options() {
  const std::string context = "hidden_bytes_after_end_of_options";
  Bytes options;
  append_option(options, 1U, Bytes{'o', 'k'}, ByteOrder::LittleEndian);
  append_end_option(options, ByteOrder::LittleEndian);
  put_u32(options, 0xDEADBEEFU, ByteOrder::LittleEndian);
  const Bytes idb = make_idb(ByteOrder::LittleEndian, 1U, 65535U, options);
  const Bytes content = idb;
  const Bytes shb = make_shb(
      ByteOrder::LittleEndian, static_cast<std::uint64_t>(content.size()));

  const AuditResult result = pcapng_audit::audit_pcapng(join(shb, content));
  expect(!result.ok(), context, "bytes after opt_endofopt were accepted");
  expect_diagnostic(result, DiagnosticCode::TrailingBytesAfterOptions,
                    Severity::Error, context);
}

void test_missing_end_of_options() {
  const std::string context = "missing_end_of_options";
  Bytes options;
  append_option(options, 1U, Bytes{'x'}, ByteOrder::LittleEndian);
  const Bytes idb = make_idb(ByteOrder::LittleEndian, 1U, 65535U, options);
  const Bytes content = idb;
  const Bytes shb = make_shb(
      ByteOrder::LittleEndian, static_cast<std::uint64_t>(content.size()));

  const AuditResult result = pcapng_audit::audit_pcapng(join(shb, content));
  expect(!result.ok(), context, "unterminated option list was accepted");
  expect_diagnostic(result, DiagnosticCode::MissingEndOfOptions, Severity::Error,
                    context);
}

void test_nonzero_end_of_options_length() {
  const std::string context = "nonzero_end_of_options_length";
  Bytes options;
  put_u16(options, 0U, ByteOrder::LittleEndian);
  put_u16(options, 4U, ByteOrder::LittleEndian);
  put_u32(options, 0U, ByteOrder::LittleEndian);
  const Bytes idb = make_idb(ByteOrder::LittleEndian, 1U, 65535U, options);
  const Bytes content = idb;
  const Bytes shb = make_shb(
      ByteOrder::LittleEndian, static_cast<std::uint64_t>(content.size()));

  const AuditResult result = pcapng_audit::audit_pcapng(join(shb, content));
  expect(!result.ok(), context, "nonzero opt_endofopt length was accepted");
  expect_diagnostic(result, DiagnosticCode::InvalidEndOfOptions, Severity::Error,
                    context);
}

void test_timestamp_regression_warning() {
  const std::string context = "timestamp_regression_warning";
  const Bytes idb = make_idb(ByteOrder::LittleEndian);
  const Bytes first = make_epb(ByteOrder::LittleEndian, 0U, 100U, 1U, 1U,
                               Bytes{1U});
  const Bytes second = make_epb(ByteOrder::LittleEndian, 0U, 50U, 1U, 1U,
                                Bytes{2U});
  Bytes content = join(idb, first);
  content = join(content, second);
  const Bytes shb = make_shb(
      ByteOrder::LittleEndian, static_cast<std::uint64_t>(content.size()));

  const AuditResult result = pcapng_audit::audit_pcapng(join(shb, content));
  expect(result.ok(), context, "timestamp warning must not fail the audit");
  expect(!result.clean(), context, "timestamp regression produced no diagnostic");
  expect_size(result.warning_count(), 1U, context, "warning count");
  expect_size(result.error_count(), 0U, context, "error count");
  expect_diagnostic(result, DiagnosticCode::TimestampRegression,
                    Severity::Warning, context);
}

void test_first_block_must_be_shb() {
  const std::string context = "first_block_must_be_shb";
  const Bytes idb = make_idb(ByteOrder::LittleEndian);
  const AuditResult result = pcapng_audit::audit_pcapng(idb);
  expect(!result.ok(), context, "file not beginning with SHB was accepted");
  expect_diagnostic(result, DiagnosticCode::FirstBlockNotSectionHeader,
                    Severity::Error, context);
}

void test_unknown_byte_order_magic() {
  const std::string context = "unknown_byte_order_magic";
  Bytes shb = make_shb(ByteOrder::LittleEndian, UINT64_MAX);
  write_u32_at(shb, 8U, 0U, ByteOrder::LittleEndian);
  const AuditResult result = pcapng_audit::audit_pcapng(shb);
  expect(!result.ok(), context, "unknown byte-order magic was accepted");
  expect_diagnostic(result, DiagnosticCode::UnknownByteOrderMagic,
                    Severity::Error, context);
}

void test_unsupported_version() {
  const std::string context = "unsupported_version";
  const Bytes shb = make_shb(ByteOrder::LittleEndian, UINT64_MAX, 2U, 0U);
  const AuditResult result = pcapng_audit::audit_pcapng(shb);
  expect(!result.ok(), context, "unsupported version was accepted");
  expect_diagnostic(result, DiagnosticCode::UnsupportedVersion, Severity::Error,
                    context);
}

void test_mutated_inputs_stay_bounded() {
  const std::string context = "mutated_inputs_stay_bounded";
  const Bytes idb = make_idb(ByteOrder::LittleEndian, 1U, 4096U);
  const Bytes epb = make_epb(ByteOrder::LittleEndian, 0U, 10U, 8U, 8U,
                             Bytes(8U, 0x33U));
  const Bytes content = join(idb, epb);
  const Bytes shb = make_shb(
      ByteOrder::LittleEndian, static_cast<std::uint64_t>(content.size()));
  const Bytes base = join(shb, content);

  std::uint32_t state = 0x12345678U;
  for (std::size_t iteration = 0; iteration < 512U; ++iteration) {
    Bytes mutated = base;
    state = state * 1664525U + 1013904223U;
    const std::size_t mutation_count =
        1U + static_cast<std::size_t>(state % 5U);
    for (std::size_t mutation = 0; mutation < mutation_count; ++mutation) {
      state = state * 1664525U + 1013904223U;
      const std::size_t offset =
          static_cast<std::size_t>(state) % mutated.size();
      state = state * 1664525U + 1013904223U;
      mutated[offset] = static_cast<std::uint8_t>(
          mutated[offset] ^ static_cast<std::uint8_t>(state & 0xFFU));
    }
    const AuditResult result = pcapng_audit::audit_pcapng(mutated);
    expect(result.blocks.size() <= mutated.size(), context,
           "mutation produced an impossible block count");
  }
}

struct TestCase {
  const char* name;
  void (*function)();
};

}  // namespace

int main() {
  const TestCase tests[] = {
      {"valid_mixed_endian_multisection", test_valid_mixed_endian_multisection},
      {"trailing_length_mismatch", test_trailing_length_mismatch},
      {"section_length_mismatch", test_section_length_mismatch},
      {"cross_section_interface_reference",
       test_cross_section_interface_reference},
      {"captured_exceeds_original", test_captured_exceeds_original},
      {"captured_exceeds_snaplen", test_captured_exceeds_snaplen},
      {"packet_data_overflow", test_packet_data_overflow},
      {"option_length_overflow", test_option_length_overflow},
      {"hidden_bytes_after_end_of_options",
       test_hidden_bytes_after_end_of_options},
      {"missing_end_of_options", test_missing_end_of_options},
      {"nonzero_end_of_options_length", test_nonzero_end_of_options_length},
      {"timestamp_regression_warning", test_timestamp_regression_warning},
      {"first_block_must_be_shb", test_first_block_must_be_shb},
      {"unknown_byte_order_magic", test_unknown_byte_order_magic},
      {"unsupported_version", test_unsupported_version},
      {"mutated_inputs_stay_bounded", test_mutated_inputs_stay_bounded},
  };

  for (const TestCase& test : tests) {
    const int before = failure_count;
    test.function();
    if (failure_count == before) {
      std::cout << "PASS " << test.name << '\n';
    }
  }

  if (failure_count != 0) {
    std::cerr << failure_count << " test assertion(s) failed\n";
    return 1;
  }

  std::cout << "All pcapng audit tests passed\n";
  return 0;
}
