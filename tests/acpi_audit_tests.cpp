#include "acpi_audit.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace {

using acpi_audit::AuditPolicy;
using acpi_audit::AuditReport;
using acpi_audit::FindingCode;
using acpi_audit::MemoryReader;

struct TestState {
  int failures = 0;

  void check(bool condition, const char* expression, int line) {
    if (!condition) {
      ++failures;
      std::cerr << "FAIL line " << line << ": " << expression << '\n';
    }
  }
};

#define CHECK(state, expression) \
  (state).check(static_cast<bool>(expression), #expression, __LINE__)

std::vector<std::uint8_t> encode_pkg_length(std::uint32_t value) {
  std::vector<std::uint8_t> result;
  if (value <= 0x3FU) {
    result.push_back(static_cast<std::uint8_t>(value));
    return result;
  }
  if (value <= 0xFFFU) {
    result.push_back(
        static_cast<std::uint8_t>(0x40U | static_cast<unsigned int>(value & 0x0FU)));
    result.push_back(static_cast<std::uint8_t>((value >> 4U) & 0xFFU));
    return result;
  }
  if (value <= 0xFFFFFU) {
    result.push_back(
        static_cast<std::uint8_t>(0x80U | static_cast<unsigned int>(value & 0x0FU)));
    result.push_back(static_cast<std::uint8_t>((value >> 4U) & 0xFFU));
    result.push_back(static_cast<std::uint8_t>((value >> 12U) & 0xFFU));
    return result;
  }
  result.push_back(
      static_cast<std::uint8_t>(0xC0U | static_cast<unsigned int>(value & 0x0FU)));
  result.push_back(static_cast<std::uint8_t>((value >> 4U) & 0xFFU));
  result.push_back(static_cast<std::uint8_t>((value >> 12U) & 0xFFU));
  result.push_back(static_cast<std::uint8_t>((value >> 20U) & 0xFFU));
  return result;
}

void append_bytes(std::vector<std::uint8_t>& destination,
                  const std::vector<std::uint8_t>& source) {
  destination.insert(destination.end(), source.begin(), source.end());
}

std::vector<std::uint8_t> append_container(
    const std::vector<std::uint8_t>& opcode,
    const std::vector<std::uint8_t>& body) {
  for (std::size_t pkg_bytes = 1U; pkg_bytes <= 4U; ++pkg_bytes) {
    const std::uint32_t total =
        static_cast<std::uint32_t>(opcode.size() + pkg_bytes + body.size());
    const std::vector<std::uint8_t> encoded = encode_pkg_length(total);
    if (encoded.size() == pkg_bytes) {
      std::vector<std::uint8_t> result = opcode;
      append_bytes(result, encoded);
      append_bytes(result, body);
      return result;
    }
  }
  return {};
}

std::vector<std::uint8_t> name_seg(const char (&text)[5]) {
  return std::vector<std::uint8_t>{
      static_cast<std::uint8_t>(text[0]), static_cast<std::uint8_t>(text[1]),
      static_cast<std::uint8_t>(text[2]), static_cast<std::uint8_t>(text[3])};
}

std::vector<std::uint8_t> path_bytes(const std::string& text) {
  std::vector<std::uint8_t> result;
  for (char character : text) {
    result.push_back(static_cast<std::uint8_t>(character));
  }
  return result;
}

std::vector<std::uint8_t> integer_zero() {
  return {0x00U};
}

std::vector<std::uint8_t> integer_one() {
  return {0x01U};
}

std::vector<std::uint8_t> integer_byte(std::uint8_t value) {
  return {0x0AU, value};
}

std::vector<std::uint8_t> integer_word(std::uint16_t value) {
  return {0x0BU, static_cast<std::uint8_t>(value & 0xFFU),
          static_cast<std::uint8_t>((value >> 8U) & 0xFFU)};
}

std::vector<std::uint8_t> integer_dword(std::uint32_t value) {
  return {0x0CU, static_cast<std::uint8_t>(value & 0xFFU),
          static_cast<std::uint8_t>((value >> 8U) & 0xFFU),
          static_cast<std::uint8_t>((value >> 16U) & 0xFFU),
          static_cast<std::uint8_t>((value >> 24U) & 0xFFU)};
}

std::vector<std::uint8_t> integer_qword(std::uint64_t value) {
  std::vector<std::uint8_t> result{0x0EU};
  for (std::size_t index = 0U; index < 8U; ++index) {
    result.push_back(static_cast<std::uint8_t>(
        (value >> static_cast<unsigned int>(index * 8U)) & 0xFFU));
  }
  return result;
}

std::vector<std::uint8_t> make_region(const char (&name)[5],
                                      std::uint8_t space,
                                      const std::vector<std::uint8_t>& offset,
                                      const std::vector<std::uint8_t>& length) {
  std::vector<std::uint8_t> result{0x5BU, 0x80U};
  append_bytes(result, name_seg(name));
  result.push_back(space);
  append_bytes(result, offset);
  append_bytes(result, length);
  return result;
}

std::vector<std::uint8_t> make_region_with_path(
    const std::vector<std::uint8_t>& name_path, std::uint8_t space,
    const std::vector<std::uint8_t>& offset,
    const std::vector<std::uint8_t>& length) {
  std::vector<std::uint8_t> result{0x5BU, 0x80U};
  append_bytes(result, name_path);
  result.push_back(space);
  append_bytes(result, offset);
  append_bytes(result, length);
  return result;
}

void write_le32(std::vector<std::uint8_t>& bytes, std::size_t offset,
                std::uint32_t value) {
  for (std::size_t index = 0U; index < 4U; ++index) {
    bytes[offset + index] = static_cast<std::uint8_t>(
        (value >> static_cast<unsigned int>(index * 8U)) & 0xFFU);
  }
}

void write_le64(std::vector<std::uint8_t>& bytes, std::size_t offset,
                std::uint64_t value) {
  for (std::size_t index = 0U; index < 8U; ++index) {
    bytes[offset + index] = static_cast<std::uint8_t>(
        (value >> static_cast<unsigned int>(index * 8U)) & 0xFFU);
  }
}

std::uint8_t byte_sum(const std::vector<std::uint8_t>& bytes) {
  std::uint8_t sum = 0U;
  for (std::uint8_t value : bytes) {
    sum = static_cast<std::uint8_t>(sum + value);
  }
  return sum;
}

std::vector<std::uint8_t> make_table(const std::string& signature,
                                     const std::vector<std::uint8_t>& body) {
  const std::size_t length = 36U + body.size();
  std::vector<std::uint8_t> table(length, 0U);
  std::memcpy(table.data(), signature.data(), 4U);
  write_le32(table, 4U, static_cast<std::uint32_t>(length));
  table[8U] = 2U;
  append_bytes(table, {});
  std::copy(body.begin(), body.end(), table.begin() + 36);
  table[9U] = static_cast<std::uint8_t>(
      0U - static_cast<unsigned int>(byte_sum(table)));
  return table;
}

std::vector<std::uint8_t> make_rsdp(std::uint64_t xsdt_address) {
  std::vector<std::uint8_t> rsdp(36U, 0U);
  std::memcpy(rsdp.data(), "RSD PTR ", 8U);
  rsdp[15U] = 2U;
  write_le32(rsdp, 20U, 36U);
  write_le64(rsdp, 24U, xsdt_address);

  rsdp[8U] = 0U;
  rsdp[32U] = 0U;
  std::vector<std::uint8_t> first_twenty(rsdp.begin(), rsdp.begin() + 20);
  rsdp[8U] = static_cast<std::uint8_t>(
      0U - static_cast<unsigned int>(byte_sum(first_twenty)));
  rsdp[32U] = static_cast<std::uint8_t>(
      0U - static_cast<unsigned int>(byte_sum(rsdp)));
  return rsdp;
}

struct Firmware {
  std::map<std::uint64_t, std::vector<std::uint8_t>> memory;
  std::vector<std::uint8_t> rsdp;
  std::uint64_t xsdt_address = 0U;
  std::uint64_t dsdt_address = 0U;
};

MemoryReader make_reader(
    const std::map<std::uint64_t, std::vector<std::uint8_t>>& memory) {
  return [&memory](std::uint64_t address, void* buffer, std::size_t length) {
    const auto iterator = memory.find(address);
    if (iterator == memory.end() || iterator->second.size() < length) {
      return false;
    }
    std::memcpy(buffer, iterator->second.data(), length);
    return true;
  };
}

std::vector<std::uint8_t> make_scope_with_region(
    const std::vector<std::uint8_t>& region) {
  std::vector<std::uint8_t> scope_body = path_bytes("\\_SB_");
  append_bytes(scope_body, region);
  return append_container({0x10U}, scope_body);
}

Firmware make_firmware_with_dsdt(const std::vector<std::uint8_t>& dsdt_body,
                                 bool duplicate_dsdt = false) {
  Firmware firmware;
  const std::uint64_t xsdt_address = 0x1000U;
  const std::uint64_t facp_address = 0x2000U;
  const std::uint64_t dsdt_address = 0x3000U;
  const std::uint64_t ssdt_address = 0x4000U;
  const std::uint64_t mcfg_address = 0x5000U;
  const std::uint64_t tpm2_address = 0x6000U;

  firmware.memory[facp_address] = make_table("FACP", {});
  firmware.memory[dsdt_address] = make_table("DSDT", dsdt_body);
  firmware.memory[ssdt_address] = make_table("SSDT", {});
  firmware.memory[mcfg_address] = make_table("MCFG", {});
  firmware.memory[tpm2_address] = make_table("TPM2", {});

  std::vector<std::uint8_t> xsdt_body;
  for (const std::uint64_t address :
       {facp_address, dsdt_address, ssdt_address, mcfg_address, tpm2_address}) {
    const std::size_t offset = xsdt_body.size();
    xsdt_body.resize(offset + 8U);
    write_le64(xsdt_body, offset, address);
  }
  if (duplicate_dsdt) {
    const std::size_t offset = xsdt_body.size();
    xsdt_body.resize(offset + 8U);
    write_le64(xsdt_body, offset, dsdt_address);
  }
  firmware.memory[xsdt_address] = make_table("XSDT", xsdt_body);
  firmware.rsdp = make_rsdp(xsdt_address);
  firmware.xsdt_address = xsdt_address;
  firmware.dsdt_address = dsdt_address;
  return firmware;
}

bool has_code(const AuditReport& report, FindingCode code) {
  return std::any_of(report.findings.begin(), report.findings.end(),
                     [code](const auto& finding) {
                       return finding.code == code;
                     });
}

void test_pkg_length_boundaries(TestState& state) {
  {
    const std::vector<std::uint8_t> bytes{0x00U};
    const auto result = acpi_audit::decode_pkg_length(bytes.data(), bytes.size());
    CHECK(state, result.ok());
    CHECK(state, result.value == 0U);
    CHECK(state, result.encoded_bytes == 1U);
  }
  {
    const std::vector<std::uint8_t> bytes{0x3FU};
    const auto result = acpi_audit::decode_pkg_length(bytes.data(), bytes.size());
    CHECK(state, result.ok());
    CHECK(state, result.value == 0x3FU);
    CHECK(state, result.encoded_bytes == 1U);
  }
  {
    const std::vector<std::uint8_t> bytes{0x40U, 0x04U};
    const auto result = acpi_audit::decode_pkg_length(bytes.data(), bytes.size());
    CHECK(state, result.ok());
    CHECK(state, result.value == 0x40U);
    CHECK(state, result.encoded_bytes == 2U);
  }
  {
    const std::vector<std::uint8_t> bytes{0x4FU, 0xFFU};
    const auto result = acpi_audit::decode_pkg_length(bytes.data(), bytes.size());
    CHECK(state, result.ok());
    CHECK(state, result.value == 0xFFFU);
    CHECK(state, result.encoded_bytes == 2U);
  }
  {
    const std::vector<std::uint8_t> bytes = encode_pkg_length(0x1234U);
    CHECK(state, bytes.size() == 3U);
    const auto result = acpi_audit::decode_pkg_length(bytes.data(), bytes.size());
    CHECK(state, result.ok());
    CHECK(state, result.value == 0x1234U);
    CHECK(state, result.encoded_bytes == 3U);
  }
  {
    const std::vector<std::uint8_t> bytes = encode_pkg_length(0x0ABCDEFU);
    CHECK(state, bytes.size() == 4U);
    const auto result = acpi_audit::decode_pkg_length(bytes.data(), bytes.size());
    CHECK(state, result.ok());
    CHECK(state, result.value == 0x0ABCDEFU);
    CHECK(state, result.encoded_bytes == 4U);
  }
  {
    const std::vector<std::uint8_t> bytes{0x50U, 0x00U};
    const auto result = acpi_audit::decode_pkg_length(bytes.data(), bytes.size());
    CHECK(state, result.status ==
                     acpi_audit::PkgLengthStatus::ReservedBitsSet);
  }
  {
    const std::vector<std::uint8_t> bytes{0x80U, 0x01U};
    const auto result = acpi_audit::decode_pkg_length(bytes.data(), bytes.size());
    CHECK(state, result.status == acpi_audit::PkgLengthStatus::Truncated);
  }
}

void test_valid_chain_and_region(TestState& state) {
  const std::vector<std::uint8_t> region =
      make_region("MEM0", 0x00U, integer_qword(0x200000U),
                  integer_dword(0x1000U));
  const Firmware firmware =
      make_firmware_with_dsdt(make_scope_with_region(region));
  const MemoryReader reader = make_reader(firmware.memory);
  const AuditReport report =
      acpi_audit::audit_firmware(firmware.rsdp, reader, AuditPolicy{});

  CHECK(state, report.safe());
  CHECK(state, report.tables.size() == 6U);
  CHECK(state, report.regions.size() == 1U);
  CHECK(state, report.regions[0].path == "\\_SB.MEM0");
  CHECK(state, report.regions[0].region_space == 0x00U);
  CHECK(state, report.regions[0].offset == 0x200000U);
  CHECK(state, report.regions[0].length == 0x1000U);
  CHECK(state, report.regions[0].operands_constant);
}

void test_checksum_regressions(TestState& state) {
  {
    Firmware firmware = make_firmware_with_dsdt(make_scope_with_region(
        make_region("MEM0", 0x00U, integer_qword(0x200000U),
                    integer_dword(0x1000U))));
    firmware.memory[firmware.dsdt_address][40U] ^= 0x01U;
    const MemoryReader reader = make_reader(firmware.memory);
    const AuditReport report =
        acpi_audit::audit_firmware(firmware.rsdp, reader, AuditPolicy{});
    CHECK(state, !report.safe());
    CHECK(state, has_code(report, FindingCode::InvalidTableChecksum));
  }
  {
    Firmware firmware = make_firmware_with_dsdt({});
    firmware.memory[firmware.xsdt_address][10U] ^= 0x01U;
    const MemoryReader reader = make_reader(firmware.memory);
    const AuditReport report =
        acpi_audit::audit_firmware(firmware.rsdp, reader, AuditPolicy{});
    CHECK(state, !report.safe());
    CHECK(state, has_code(report, FindingCode::InvalidTableChecksum));
  }
  {
    Firmware firmware = make_firmware_with_dsdt({});
    firmware.rsdp[10U] ^= 0x01U;
    const MemoryReader reader = make_reader(firmware.memory);
    const AuditReport report =
        acpi_audit::audit_firmware(firmware.rsdp, reader, AuditPolicy{});
    CHECK(state, !report.safe());
    CHECK(state, has_code(report, FindingCode::InvalidRsdpChecksum));
  }
}

void test_rsdp_and_xsdt_rejections(TestState& state) {
  {
    Firmware firmware = make_firmware_with_dsdt({});
    firmware.rsdp[15U] = 1U;
    const MemoryReader reader = make_reader(firmware.memory);
    const AuditReport report =
        acpi_audit::audit_firmware(firmware.rsdp, reader, AuditPolicy{});
    CHECK(state, !report.safe());
    CHECK(state, has_code(report, FindingCode::UnsupportedRsdpRevision));
  }
  {
    Firmware firmware = make_firmware_with_dsdt({});
    firmware.rsdp[0U] = static_cast<std::uint8_t>('X');
    const MemoryReader reader = make_reader(firmware.memory);
    const AuditReport report =
        acpi_audit::audit_firmware(firmware.rsdp, reader, AuditPolicy{});
    CHECK(state, !report.safe());
    CHECK(state, has_code(report, FindingCode::InvalidRsdpMagic));
  }
  {
    Firmware firmware = make_firmware_with_dsdt({});
    write_le32(firmware.memory[firmware.xsdt_address], 4U, 37U);
    const MemoryReader reader = make_reader(firmware.memory);
    const AuditReport report =
        acpi_audit::audit_firmware(firmware.rsdp, reader, AuditPolicy{});
    CHECK(state, !report.safe());
    CHECK(state, has_code(report, FindingCode::InvalidXsdtEntryAlignment));
  }
  {
    Firmware firmware = make_firmware_with_dsdt({});
    firmware.memory[firmware.xsdt_address][0U] =
        static_cast<std::uint8_t>('Y');
    const MemoryReader reader = make_reader(firmware.memory);
    const AuditReport report =
        acpi_audit::audit_firmware(firmware.rsdp, reader, AuditPolicy{});
    CHECK(state, !report.safe());
    CHECK(state, has_code(report, FindingCode::InvalidXsdtSignature));
  }
  {
    Firmware firmware = make_firmware_with_dsdt({});
    write_le64(firmware.rsdp, 24U, 0U);
    const MemoryReader reader = make_reader(firmware.memory);
    const AuditReport report =
        acpi_audit::audit_firmware(firmware.rsdp, reader, AuditPolicy{});
    CHECK(state, !report.safe());
    CHECK(state, has_code(report, FindingCode::InvalidRsdpXsdtAddress));
  }
  {
    Firmware firmware = make_firmware_with_dsdt({});
    write_le32(firmware.memory[firmware.dsdt_address], 4U, 0x100000U);
    AuditPolicy policy;
    policy.max_table_length = 0x1000U;
    const MemoryReader reader = make_reader(firmware.memory);
    const AuditReport report =
        acpi_audit::audit_firmware(firmware.rsdp, reader, policy);
    CHECK(state, !report.safe());
    CHECK(state, has_code(report, FindingCode::InvalidTableLength));
  }
  {
    Firmware firmware = make_firmware_with_dsdt({}, true);
    const MemoryReader reader = make_reader(firmware.memory);
    const AuditReport report =
        acpi_audit::audit_firmware(firmware.rsdp, reader, AuditPolicy{});
    CHECK(state, !report.safe());
    CHECK(state, has_code(report, FindingCode::DuplicateDsdt));
  }
}

void test_aml_boundary_rejections(TestState& state) {
  {
    const Firmware firmware = make_firmware_with_dsdt(
        std::vector<std::uint8_t>{0x10U, 0x3FU, 0x5CU, '_', 'S', 'B', '_'});
    const MemoryReader reader = make_reader(firmware.memory);
    const AuditReport report =
        acpi_audit::audit_firmware(firmware.rsdp, reader, AuditPolicy{});
    CHECK(state, !report.safe());
    CHECK(state, has_code(report, FindingCode::PkgLengthOutOfBounds));
  }
  {
    std::vector<std::uint8_t> inner =
        append_container({0x5BU, 0x82U}, name_seg("DEV0"));
    inner[2U] = static_cast<std::uint8_t>(inner[2U] + 0x08U);
    std::vector<std::uint8_t> scope_body = path_bytes("\\_SB_");
    append_bytes(scope_body, inner);
    std::vector<std::uint8_t> dsdt_body =
        append_container({0x10U}, scope_body);
    dsdt_body.resize(dsdt_body.size() + 32U, 0U);
    const Firmware firmware = make_firmware_with_dsdt(dsdt_body);
    const MemoryReader reader = make_reader(firmware.memory);
    const AuditReport report =
        acpi_audit::audit_firmware(firmware.rsdp, reader, AuditPolicy{});
    CHECK(state, !report.safe());
    CHECK(state, has_code(report, FindingCode::PkgLengthOutOfBounds));
  }
  {
    const Firmware firmware = make_firmware_with_dsdt(
        std::vector<std::uint8_t>{0x10U, 0x50U});
    const MemoryReader reader = make_reader(firmware.memory);
    const AuditReport report =
        acpi_audit::audit_firmware(firmware.rsdp, reader, AuditPolicy{});
    CHECK(state, !report.safe());
    CHECK(state, has_code(report, FindingCode::PkgLengthReservedBits));
  }
  {
    const Firmware firmware =
        make_firmware_with_dsdt(std::vector<std::uint8_t>{0x10U, 0x40U});
    const MemoryReader reader = make_reader(firmware.memory);
    const AuditReport report =
        acpi_audit::audit_firmware(firmware.rsdp, reader, AuditPolicy{});
    CHECK(state, !report.safe());
    CHECK(state, has_code(report, FindingCode::PkgLengthTruncated));
  }
  {
    std::vector<std::uint8_t> nested_terms;
    for (std::size_t index = 0U; index < 70U; ++index) {
      std::vector<std::uint8_t> body = name_seg("SCP0");
      append_bytes(body, nested_terms);
      nested_terms = append_container({0x10U}, body);
    }
    const Firmware firmware = make_firmware_with_dsdt(nested_terms);
    const MemoryReader reader = make_reader(firmware.memory);
    const AuditReport report =
        acpi_audit::audit_firmware(firmware.rsdp, reader, AuditPolicy{});
    CHECK(state, !report.safe());
    CHECK(state, has_code(report, FindingCode::NestingTooDeep));
  }
}

void test_operation_region_constants(TestState& state) {
  std::vector<std::uint8_t> body;
  append_bytes(body, make_region("ZERO", 0x00U, integer_zero(),
                                 integer_one()));
  append_bytes(body, make_region("ONE0", 0x00U, integer_one(),
                                 integer_byte(0x02U)));
  append_bytes(body, make_region("BYTE", 0x00U, integer_byte(0x42U),
                                 integer_word(0x0100U)));
  append_bytes(body, make_region("WORD", 0x00U, integer_word(0x1234U),
                                 integer_dword(0x100U)));
  append_bytes(body, make_region("DWRD", 0x00U, integer_dword(0x12345678U),
                                 integer_qword(0x100U)));
  append_bytes(body, make_region("QWRD", 0x00U,
                                 integer_qword(0x100000000ULL),
                                 integer_zero()));

  const Firmware firmware = make_firmware_with_dsdt(body);
  const MemoryReader reader = make_reader(firmware.memory);
  const AuditReport report =
      acpi_audit::audit_firmware(firmware.rsdp, reader, AuditPolicy{});

  CHECK(state, report.safe());
  CHECK(state, report.regions.size() == 6U);
  CHECK(state, report.regions[0].offset == 0U);
  CHECK(state, report.regions[1].offset == 1U);
  CHECK(state, report.regions[2].offset == 0x42U);
  CHECK(state, report.regions[3].offset == 0x1234U);
  CHECK(state, report.regions[4].offset == 0x12345678U);
  CHECK(state, report.regions[5].offset == 0x100000000ULL);
  CHECK(state, report.regions[5].length == 0U);
}

void test_namespace_paths_and_containers(TestState& state) {
  std::vector<std::uint8_t> device_body = name_seg("DEV0");
  append_bytes(device_body,
               make_region("REG0", 0x00U, integer_dword(0x1000U),
                           integer_byte(0x10U)));
  std::vector<std::uint8_t> parent_region;
  parent_region.push_back(0x5BU);
  parent_region.push_back(0x80U);
  parent_region.push_back(0x5EU);
  append_bytes(parent_region, name_seg("MEM1"));
  parent_region.push_back(0x00U);
  append_bytes(parent_region, integer_dword(0x2000U));
  append_bytes(parent_region, integer_byte(0x10U));
  append_bytes(device_body, parent_region);

  std::vector<std::uint8_t> field_body = name_seg("FLD0");
  field_body.push_back(0x00U);
  const std::vector<std::uint8_t> field =
      append_container({0x5BU, 0x81U}, field_body);
  const std::vector<std::uint8_t> device =
      append_container({0x5BU, 0x82U}, device_body);

  std::vector<std::uint8_t> name_body{0x5CU, 0x2EU};
  append_bytes(name_body, name_seg("_SB_"));
  append_bytes(name_body, name_seg("PCI0"));
  append_bytes(name_body, integer_zero());

  std::vector<std::uint8_t> multi_path{0x5CU, 0x2FU, 0x02U};
  append_bytes(multi_path, name_seg("_SB_"));
  append_bytes(multi_path, name_seg("PCI1"));
  const std::vector<std::uint8_t> multi_region =
      make_region_with_path(multi_path, 0x00U, integer_dword(0x3000U),
                            integer_byte(0x10U));

  std::vector<std::uint8_t> scope_body = path_bytes("\\_SB_");
  scope_body.push_back(0x08U);
  append_bytes(scope_body, name_body);
  append_bytes(scope_body, device);
  append_bytes(scope_body, field);
  append_bytes(scope_body, multi_region);
  const std::vector<std::uint8_t> dsdt_body =
      append_container({0x10U}, scope_body);

  const Firmware firmware = make_firmware_with_dsdt(dsdt_body);
  const MemoryReader reader = make_reader(firmware.memory);
  const AuditReport report =
      acpi_audit::audit_firmware(firmware.rsdp, reader, AuditPolicy{});

  CHECK(state, report.safe());
  CHECK(state, report.regions.size() == 3U);
  CHECK(state, report.regions[0].path == "\\_SB.DEV0.REG0");
  CHECK(state, report.regions[1].path == "\\_SB.MEM1");
  CHECK(state, report.regions[2].path == "\\_SB.PCI1");

  std::vector<std::uint8_t> root_scope_body{0x5CU, 0x00U};
  append_bytes(root_scope_body,
               make_region("ROOT", 0x00U, integer_dword(0x4000U),
                           integer_byte(0x10U)));
  const Firmware root_firmware = make_firmware_with_dsdt(
      append_container({0x10U}, root_scope_body));
  const MemoryReader root_reader = make_reader(root_firmware.memory);
  const AuditReport root_report =
      acpi_audit::audit_firmware(root_firmware.rsdp, root_reader,
                                 AuditPolicy{});
  CHECK(state, root_report.safe());
  CHECK(state, root_report.regions.size() == 1U);
  CHECK(state, root_report.regions[0].path == "\\ROOT");
}

void test_protected_memory_and_io(TestState& state) {
  {
    const std::vector<std::uint8_t> region =
        make_region("SMR0", 0x00U, integer_dword(0x000A0000U),
                    integer_dword(0x00010000U));
    const Firmware firmware =
        make_firmware_with_dsdt(make_scope_with_region(region));
    const MemoryReader reader = make_reader(firmware.memory);
    const AuditReport report =
        acpi_audit::audit_firmware(firmware.rsdp, reader);
    CHECK(state, !report.safe());
    CHECK(state, has_code(report, FindingCode::SystemMemoryOverlap));
  }
  {
    const std::vector<std::uint8_t> region =
        make_region("MEM0", 0x00U, integer_qword(0x200800U),
                    integer_dword(0x1000U));
    const Firmware firmware =
        make_firmware_with_dsdt(make_scope_with_region(region));
    AuditPolicy policy;
    policy.protected_physical_ranges.push_back(
        acpi_audit::AddressRange{"kernel-text", 0x200000U, 0x1000U});
    const MemoryReader reader = make_reader(firmware.memory);
    const AuditReport report =
        acpi_audit::audit_firmware(firmware.rsdp, reader, policy);
    CHECK(state, !report.safe());
    CHECK(state, has_code(report, FindingCode::SystemMemoryOverlap));
  }
  {
    const std::vector<std::uint8_t> region =
        make_region("WRAP", 0x00U,
                    integer_qword(0xFFFFFFFFFFFFFFFFULL),
                    integer_word(0x0002U));
    const Firmware firmware =
        make_firmware_with_dsdt(make_scope_with_region(region));
    const MemoryReader reader = make_reader(firmware.memory);
    const AuditReport report =
        acpi_audit::audit_firmware(firmware.rsdp, reader, AuditPolicy{});
    CHECK(state, !report.safe());
    CHECK(state, has_code(report, FindingCode::SystemMemoryWrap));
  }
  {
    const std::vector<std::uint8_t> region =
        make_region("IO00", 0x01U, integer_word(0x0CF8U),
                    integer_byte(0x08U));
    const Firmware firmware =
        make_firmware_with_dsdt(make_scope_with_region(region));
    AuditPolicy policy;
    policy.denied_io_port_ranges.push_back(
        acpi_audit::AddressRange{"pci-config", 0x0CF8U, 0x0008U});
    const MemoryReader reader = make_reader(firmware.memory);
    const AuditReport report =
        acpi_audit::audit_firmware(firmware.rsdp, reader, policy);
    CHECK(state, !report.safe());
    CHECK(state, has_code(report, FindingCode::SystemIoRestricted));
  }
  {
    const std::vector<std::uint8_t> region =
        make_region("IOMX", 0x01U, integer_dword(0x0000FFF0U),
                    integer_dword(0x20U));
    const Firmware firmware =
        make_firmware_with_dsdt(make_scope_with_region(region));
    const MemoryReader reader = make_reader(firmware.memory);
    const AuditReport report =
        acpi_audit::audit_firmware(firmware.rsdp, reader, AuditPolicy{});
    CHECK(state, !report.safe());
    CHECK(state, has_code(report, FindingCode::SystemIoOutOfRange));
  }
}

std::vector<std::uint8_t> make_hidden_load_dsdt(bool load_table) {
  std::vector<std::uint8_t> method_body = name_seg("MTH0");
  method_body.push_back(0x00U);
  if (load_table) {
    method_body.push_back(0x5BU);
    method_body.push_back(0x1FU);
    method_body.push_back(0x0DU);
    append_bytes(method_body, path_bytes("SSDT"));
    method_body.push_back(0x00U);
  } else {
    method_body.push_back(0x5BU);
    method_body.push_back(0x20U);
    append_bytes(method_body, name_seg("TBL_"));
  }
  const std::vector<std::uint8_t> method =
      append_container({0x14U}, method_body);
  std::vector<std::uint8_t> scope_body = path_bytes("\\_SB_");
  append_bytes(scope_body, method);
  return append_container({0x10U}, scope_body);
}

void test_dynamic_load_injection(TestState& state) {
  {
    const Firmware firmware =
        make_firmware_with_dsdt(make_hidden_load_dsdt(false));
    const MemoryReader reader = make_reader(firmware.memory);
    const AuditReport report =
        acpi_audit::audit_firmware(firmware.rsdp, reader, AuditPolicy{});
    CHECK(state, !report.safe());
    CHECK(state, has_code(report, FindingCode::UnauthorizedDynamicLoad));
    CHECK(state, report.dynamic_loads.size() == 1U);
    CHECK(state, report.dynamic_loads[0].target == "TBL");
  }
  {
    const Firmware firmware =
        make_firmware_with_dsdt(make_hidden_load_dsdt(false));
    AuditPolicy policy;
    policy.allowed_load_paths.push_back("TBL");
    const MemoryReader reader = make_reader(firmware.memory);
    const AuditReport report =
        acpi_audit::audit_firmware(firmware.rsdp, reader, policy);
    CHECK(state, report.safe());
    CHECK(state, report.dynamic_loads.size() == 1U);
    CHECK(state, report.dynamic_loads[0].authorized);
  }
  {
    const Firmware firmware =
        make_firmware_with_dsdt(make_hidden_load_dsdt(true));
    const MemoryReader reader = make_reader(firmware.memory);
    const AuditReport report =
        acpi_audit::audit_firmware(firmware.rsdp, reader, AuditPolicy{});
    CHECK(state, !report.safe());
    CHECK(state, has_code(report, FindingCode::UnauthorizedDynamicLoad));
    CHECK(state, report.dynamic_loads.size() == 1U);
    CHECK(state, report.dynamic_loads[0].target == "SSDT");
  }
  {
    const Firmware firmware =
        make_firmware_with_dsdt(make_hidden_load_dsdt(true));
    AuditPolicy policy;
    policy.allowed_load_table_signatures.push_back("SSDT");
    const MemoryReader reader = make_reader(firmware.memory);
    const AuditReport report =
        acpi_audit::audit_firmware(firmware.rsdp, reader, policy);
    CHECK(state, report.safe());
    CHECK(state, report.dynamic_loads.size() == 1U);
    CHECK(state, report.dynamic_loads[0].authorized);
  }
}

void test_rsdp_from_reader(TestState& state) {
  Firmware firmware = make_firmware_with_dsdt({});
  const std::uint64_t rsdp_address = 0x800U;
  firmware.memory[rsdp_address] = firmware.rsdp;
  const MemoryReader reader = make_reader(firmware.memory);
  const AuditReport report =
      acpi_audit::audit_firmware_at(rsdp_address, reader, AuditPolicy{});
  CHECK(state, report.safe());
}

}  // namespace

int main() {
  TestState state;
  test_pkg_length_boundaries(state);
  test_valid_chain_and_region(state);
  test_checksum_regressions(state);
  test_rsdp_and_xsdt_rejections(state);
  test_aml_boundary_rejections(state);
  test_operation_region_constants(state);
  test_namespace_paths_and_containers(state);
  test_protected_memory_and_io(state);
  test_dynamic_load_injection(state);
  test_rsdp_from_reader(state);

  if (state.failures != 0) {
    std::cerr << state.failures << " test assertion(s) failed\n";
    return 1;
  }
  std::cout << "all acpi_audit tests passed\n";
  return 0;
}
