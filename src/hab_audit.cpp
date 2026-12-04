#include "hab_audit/hab_audit.hpp"

#include "codec.hpp"

#include <algorithm>
#include <cstdint>
#include <exception>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace habaudit {

bool AuditReport::has_error() const {
  return std::any_of(findings.begin(), findings.end(),
                     [](const Finding& finding) {
                       return finding.severity == Severity::Error;
                     });
}

std::vector<Finding> AuditReport::errors() const {
  std::vector<Finding> result;
  for (const Finding& finding : findings) {
    if (finding.severity == Severity::Error) {
      result.push_back(finding);
    }
  }
  return result;
}

namespace {

struct ProtectedRegisterRange {
  std::uint32_t begin;
  std::uint32_t end;
  const char* name;
};

const std::vector<ProtectedRegisterRange>& protected_register_ranges() {
  static const std::vector<ProtectedRegisterRange> ranges = {
      {0x021BC000u, 0x021C0000u, "OCOTP"},
      {0x30350000u, 0x30360000u, "OCOTP"},
      {0x020CC000u, 0x020D0000u, "SNVS"},
      {0x30370000u, 0x30380000u, "SNVS"},
      {0x00FA0000u, 0x00FB0000u, "CSU"},
      {0x303E0000u, 0x303F0000u, "CSU"},
      {0x30A60000u, 0x30A70000u, "CSU"},
  };
  return ranges;
}

const char* protected_controller_name(std::uint32_t address,
                                     std::uint8_t width) {
  const std::uint64_t begin = address;
  const std::uint64_t end = begin + static_cast<std::uint64_t>(width);
  for (const ProtectedRegisterRange& range : protected_register_ranges()) {
    if (begin < range.end && end > range.begin) {
      return range.name;
    }
  }
  return nullptr;
}

bool window_contains(const RegisterWindow& window, std::uint64_t begin,
                     std::uint64_t end) {
  return begin >= window.begin && end <= window.end;
}

bool contains_uint32(const std::vector<std::uint32_t>& values,
                     std::uint32_t value) {
  return std::find(values.begin(), values.end(), value) != values.end();
}

bool contains_uint8(const std::vector<std::uint8_t>& values,
                    std::uint8_t value) {
  return std::find(values.begin(), values.end(), value) != values.end();
}

std::uint64_t read_big_endian_bytes(const std::uint8_t* pointer,
                                    std::uint8_t width) {
  std::uint64_t value = 0;
  for (std::uint8_t index = 0; index < width; ++index) {
    value = (value << 8) | pointer[index];
  }
  return value;
}

std::string hex_byte(std::uint8_t value) {
  static const char digits[] = "0123456789abcdef";
  std::string result = "0x";
  result.push_back(digits[value >> 4]);
  result.push_back(digits[value & 0x0f]);
  return result;
}

struct AuditEngine {
  const std::vector<std::uint8_t>& image;
  const Policy& policy;
  ParseOptions options;
  AuditReport report;
  codec::AddressMapper mapper;

  bool boot_range_valid = false;
  std::uint64_t boot_begin = 0;
  std::uint64_t boot_end = 0;
  std::vector<std::uint8_t> installed_key_indices;

  AuditEngine(const std::vector<std::uint8_t>& image_, const Policy& policy_,
              ParseOptions options_)
      : image(image_), policy(policy_), options(options_) {}

  void add_finding(Severity severity, std::string code, std::string message,
                   std::uint64_t offset = 0,
                   std::uint64_t physical_address = 0) {
    report.findings.push_back(Finding{severity, std::move(code),
                                      std::move(message), offset,
                                      physical_address});
  }

  void add_error(const std::string& code, const std::string& message,
                 std::uint64_t offset = 0,
                 std::uint64_t physical_address = 0) {
    add_finding(Severity::Error, code, message, offset, physical_address);
  }

  void run() {
    if (image.empty()) {
      add_error("IMAGE_EMPTY", "HABv4 image is empty");
      report.accepted = false;
      return;
    }
    if (image.size() > policy.max_image_size) {
      add_error("IMAGE_TOO_LARGE",
                "Image exceeds host-configured maximum size", 0, 0);
    }

    mapper.image_size = image.size();
    mapper.ivt_file_offset = options.ivt_file_offset;

    parse_ivt();
    mapper.ivt_self_address = report.ivt.self;
    parse_boot_data();
    parse_dcd();
    parse_csf();
    validate_csf_sequence();
    validate_lifecycle();
    build_coverage();
    verify_signatures();

    report.accepted = !report.has_error();
  }

  void parse_ivt() {
    const std::uint64_t offset = options.ivt_file_offset;
    report.ivt.file_offset = offset;

    if (offset > image.size() || image.size() - offset < IVT_SIZE) {
      add_error("IVT_TRUNCATED", "IVT requires 32 bytes", offset);
      return;
    }

    const std::size_t position = static_cast<std::size_t>(offset);
    const std::uint8_t* pointer = image.data() + position;
    report.ivt.tag = codec::load_u8(pointer);
    report.ivt.header_length = codec::load_be16(pointer + 1);
    report.ivt.version = pointer[3];
    report.ivt.entry = codec::load_le32(pointer + 4);
    report.ivt.reserved_1 = codec::load_le32(pointer + 8);
    report.ivt.dcd = codec::load_le32(pointer + 12);
    report.ivt.boot_data = codec::load_le32(pointer + 16);
    report.ivt.self = codec::load_le32(pointer + 20);
    report.ivt.csf = codec::load_le32(pointer + 24);
    report.ivt.reserved_2 = codec::load_le32(pointer + 28);

    if (report.ivt.tag != IVT_TAG) {
      add_error("IVT_TAG_INVALID", "IVT tag must be 0xD1", offset,
                report.ivt.self);
    }
    if (report.ivt.header_length != IVT_HEADER_LENGTH) {
      add_error("IVT_LENGTH_INVALID", "IVT big-endian length must be 0x0020",
                offset + 1);
    }
    if (report.ivt.version < IVT_VERSION_MIN ||
        report.ivt.version > IVT_VERSION_MAX) {
      add_error("IVT_VERSION_UNSUPPORTED",
                "IVT version must be in 0x40..0x43", offset + 3);
    }
    if (report.ivt.self == 0) {
      add_error("IVT_SELF_INVALID", "IVT self address must be non-zero",
                offset + 20);
    }
  }

  void check_physical_range_in_boot(std::uint32_t address,
                                    std::uint32_t length,
                                    const std::string& label,
                                    const std::string& code) {
    if (!boot_range_valid || address == 0) {
      return;
    }
    const std::uint64_t begin = address;
    const std::uint64_t end = begin + static_cast<std::uint64_t>(length);
    if (begin < boot_begin || end > boot_end) {
      add_error(code, label + " lies outside Boot Data load range", 0,
                address);
    }
  }

  void parse_boot_data() {
    if (report.ivt.boot_data == 0) {
      add_error("BOOT_DATA_POINTER_MISSING", "IVT does not reference Boot Data",
                report.ivt.file_offset + 16);
      return;
    }

    std::uint64_t offset = 0;
    if (!mapper.map_range(report.ivt.boot_data, BOOT_DATA_SIZE, offset)) {
      add_error("BOOT_DATA_UNMAPPED",
                "Boot Data address cannot be mapped into the image", 0,
                report.ivt.boot_data);
      return;
    }

    report.has_boot_data = true;
    report.boot_data.file_offset = offset;
    const std::uint8_t* pointer = image.data() + static_cast<std::size_t>(offset);
    report.boot_data.start = codec::load_le32(pointer);
    report.boot_data.length = codec::load_le32(pointer + 4);
    report.boot_data.plugin = codec::load_le32(pointer + 8);

    const std::uint64_t start = report.boot_data.start;
    const std::uint64_t length = report.boot_data.length;
    const std::uint64_t end = start + length;
    if (report.boot_data.start == 0 || report.boot_data.length == 0) {
      add_error("BOOT_DATA_RANGE_INVALID", "Boot Data start and length must be non-zero",
                offset);
    } else if (end < start) {
      add_error("BOOT_DATA_OVERFLOW", "Boot Data start + length overflows",
                offset + 4);
    } else if (start > report.ivt.self ||
               static_cast<std::uint64_t>(report.ivt.self) + IVT_SIZE > end) {
      add_error("BOOT_DATA_DOES_NOT_COVER_IVT",
                "Boot Data range must cover the IVT self address and IVT",
                offset, report.ivt.self);
    } else {
      boot_range_valid = true;
      boot_begin = start;
      boot_end = end;
    }

    check_physical_range_in_boot(report.ivt.boot_data, BOOT_DATA_SIZE,
                                 "Boot Data", "BOOT_DATA_POINTER_OUTSIDE_RANGE");
    check_physical_range_in_boot(report.ivt.dcd, 4, "DCD header",
                                 "DCD_POINTER_OUTSIDE_BOOT_RANGE");
    check_physical_range_in_boot(report.ivt.csf, 4, "CSF header",
                                 "CSF_POINTER_OUTSIDE_BOOT_RANGE");
    if (report.ivt.entry != 0 && boot_range_valid &&
        (report.ivt.entry < boot_begin || report.ivt.entry >= boot_end)) {
      add_error("IVT_ENTRY_OUTSIDE_BOOT_RANGE",
                "IVT entry lies outside Boot Data load range",
                report.ivt.file_offset + 4, report.ivt.entry);
    }
  }

  void parse_dcd_write(const DcdCommandInfo& base,
                       std::size_t command_position,
                       std::uint16_t command_length) {
    DcdWriteInfo write;
    static_cast<DcdCommandInfo&>(write) = base;
    const std::uint8_t* pointer = image.data() + command_position;

    write.width = base.parameter;
    if (write.width != 1 && write.width != 2 && write.width != 4) {
      add_error("DCD_WIDTH_INVALID", "DCD write width must be 1, 2, or 4 bytes",
                base.offset, 0);
    }

    bool decoded = false;
    if (command_length == 12) {
      write.address = codec::load_be32(pointer + 4);
      write.value = codec::load_be32(pointer + 8);
      decoded = true;
    } else if (write.width != 0 &&
               command_length ==
                   static_cast<std::uint16_t>(8u + write.width)) {
      write.address = codec::load_be32(pointer + 4);
      write.value = read_big_endian_bytes(pointer + 8, write.width);
      decoded = true;
    }
    if (!decoded) {
      add_error("DCD_WRITE_LENGTH_INVALID",
                "DCD Write Data TLV length does not match width/layout",
                base.offset);
    }

    if (write.width == 1 || write.width == 2 || write.width == 4) {
      if (write.address % write.width != 0) {
        add_error("DCD_ALIGNMENT_INVALID",
                  "DCD write address is not aligned to its access width",
                  base.offset, write.address);
      }

      const std::uint64_t begin = write.address;
      const std::uint64_t end =
          begin + static_cast<std::uint64_t>(write.width);
      bool allowed = false;
      for (const RegisterWindow& window : policy.allowed_dcd_ranges) {
        if (window_contains(window, begin, end)) {
          allowed = true;
          break;
        }
      }
      if (!allowed) {
        add_error("DCD_WRITE_OUTSIDE_WHITELIST",
                  "DCD write address is not contained in a host-approved "
                  "register window",
                  base.offset, write.address);
      }
      if (const char* controller =
              protected_controller_name(write.address, write.width)) {
        add_error("DCD_SENSITIVE_CONTROLLER",
                  std::string("DCD write targets protected ") + controller +
                      " register range",
                  base.offset, write.address);
      }
    }

    report.dcd.writes.push_back(write);
  }

  void parse_dcd_check(const DcdCommandInfo& base,
                       std::size_t command_position,
                       std::uint16_t command_length) {
    DcdCheckInfo check;
    static_cast<DcdCommandInfo&>(check) = base;
    const std::uint8_t* pointer = image.data() + command_position;

    check.width = base.parameter;
    if (check.width != 1 && check.width != 2 && check.width != 4) {
      add_error("DCD_WIDTH_INVALID", "DCD check width must be 1, 2, or 4 bytes",
                base.offset, 0);
    }

    bool decoded = false;
    if (command_length == 17) {
      check.address = codec::load_be32(pointer + 4);
      check.mask = codec::load_be32(pointer + 8);
      check.expected = codec::load_be32(pointer + 12);
      check.count = pointer[16];
      decoded = true;
    } else if (check.width != 0 &&
               command_length ==
                   static_cast<std::uint16_t>(9u + 2u * check.width)) {
      check.address = codec::load_be32(pointer + 4);
      check.mask = read_big_endian_bytes(pointer + 8, check.width);
      check.expected =
          read_big_endian_bytes(pointer + 8 + check.width, check.width);
      check.count = pointer[8 + 2 * check.width];
      decoded = true;
    }
    if (!decoded) {
      add_error("DCD_CHECK_LENGTH_INVALID",
                "DCD Check Data TLV length does not match width/layout",
                base.offset);
    } else if ((check.width == 1 || check.width == 2 || check.width == 4) &&
               check.address % check.width != 0) {
      add_error("DCD_ALIGNMENT_INVALID",
                "DCD check address is not aligned to its access width",
                base.offset, check.address);
    }

    report.dcd.checks.push_back(check);
  }

  void parse_dcd() {
    if (report.ivt.dcd == 0) {
      if (policy.require_dcd) {
        add_error("DCD_MISSING", "Policy requires a DCD block");
      }
      return;
    }

    std::uint64_t header_offset = 0;
    if (!mapper.map_range(report.ivt.dcd, 4, header_offset)) {
      add_error("DCD_UNMAPPED", "DCD address cannot be mapped into the image",
                0, report.ivt.dcd);
      return;
    }

    const std::uint8_t* header =
        image.data() + static_cast<std::size_t>(header_offset);
    const std::uint8_t tag = header[0];
    const std::uint16_t total_length = codec::load_be16(header + 1);
    const std::uint8_t version = header[3];

    if (tag != DCD_TAG) {
      add_error("DCD_TAG_INVALID", "DCD tag must be 0xD2", header_offset);
    }
    if (total_length < 4) {
      add_error("DCD_LENGTH_INVALID", "DCD length must include its 4-byte header",
                header_offset + 1);
    }

    std::uint64_t block_offset = 0;
    if (total_length >= 4 &&
        !mapper.map_range(report.ivt.dcd, total_length, block_offset)) {
      add_error("DCD_BLOCK_OUT_OF_IMAGE",
                "DCD TLV extends beyond the image or address mapping",
                header_offset, report.ivt.dcd);
      return;
    }

    report.has_dcd = true;
    report.dcd.file_offset = block_offset;
    report.dcd.physical_address = report.ivt.dcd;
    report.dcd.total_length = total_length;
    report.dcd.version = version;
    if (version < IVT_VERSION_MIN || version > IVT_VERSION_MAX) {
      add_error("DCD_VERSION_UNSUPPORTED",
                "DCD version must be in 0x40..0x43", header_offset + 3);
    }

    std::size_t position = static_cast<std::size_t>(block_offset) + 4;
    const std::size_t end =
        static_cast<std::size_t>(block_offset) + total_length;
    while (position < end) {
      if (end - position < 4) {
        add_error("DCD_TLV_TRUNCATED", "DCD command header is truncated",
                  position);
        break;
      }

      const std::size_t command_position = position;
      const std::uint8_t* command_header = image.data() + command_position;
      const std::uint8_t command_tag = command_header[0];
      const std::uint16_t command_length =
          codec::load_be16(command_header + 1);

      if (command_length < 4 ||
          static_cast<std::uint64_t>(command_position) + command_length > end) {
        add_error("DCD_COMMAND_LENGTH_INVALID",
                  "DCD command TLV exceeds its DCD block", command_position);
        break;
      }

      DcdCommandInfo command;
      command.offset = command_position;
      command.tag = command_tag;
      command.length = command_length;
      command.parameter = command_header[3];
      report.dcd.commands.push_back(command);

      if (command_tag == DCD_NOP_TAG) {
        if (command_length != 4) {
          add_error("DCD_NOP_LENGTH_INVALID", "DCD NOP must be exactly 4 bytes",
                    command_position);
        }
      } else if (command_tag == DCD_WRITE_TAG) {
        parse_dcd_write(command, command_position, command_length);
      } else if (command_tag == DCD_CHECK_TAG) {
        parse_dcd_check(command, command_position, command_length);
      } else {
        add_error("DCD_COMMAND_UNKNOWN", "Unknown DCD command tag 0x" +
                                             hex_byte(command_tag),
                  command_position);
      }

      position += command_length;
    }
  }

  void parse_install_srk(const CsfCommandInfo& command) {
    const std::uint8_t* pointer = image.data() + command.offset;
    if (command.length < 16) {
      add_error("CSF_INSTALL_SRK_LENGTH_INVALID",
                "Install SRK command is too short", command.offset);
      return;
    }

    const std::uint32_t table_address = codec::load_be32(pointer + 4);
    const std::uint32_t table_length = codec::load_be32(pointer + 8);
    const std::uint8_t table_count = pointer[12];
    const std::uint8_t selected_index = pointer[13];

    if (table_count < 1 || table_count > 4) {
      add_error("SRK_TABLE_COUNT_INVALID",
                "SRK table must contain between one and four entries",
                command.offset + 12, table_address);
    }
    if (table_length == 0) {
      add_error("SRK_TABLE_EMPTY", "SRK table length is zero",
                command.offset + 8, table_address);
    }

    std::uint64_t table_offset = 0;
    if (table_length != 0 &&
        !mapper.map_range(table_address, table_length, table_offset)) {
      add_error("SRK_TABLE_UNMAPPED", "SRK table cannot be mapped into image",
                command.offset + 4, table_address);
      return;
    }

    SrkTableInfo table;
    table.file_offset = table_offset;
    table.physical_address = table_address;
    table.size = table_length;
    table.table_bytes.assign(image.begin() + static_cast<std::ptrdiff_t>(table_offset),
                             image.begin() +
                                 static_cast<std::ptrdiff_t>(table_offset +
                                                             table_length));
    table.sha256 = habaudit::sha256(table.table_bytes);
    for (std::uint32_t index = 0; index < table_count; ++index) {
      table.entry_indices.push_back(index);
    }

    report.csf.srk_tables.push_back(std::move(table));
    report.srk_digest = report.csf.srk_tables.back().sha256;
    report.srk_digest_present = true;

    if (selected_index >= table_count) {
      add_error("SRK_INDEX_OUT_OF_RANGE",
                "Install SRK selected an index outside the SRK table",
                command.offset + 13, table_address);
    } else if (contains_uint32(policy.revoked_srk_indices, selected_index)) {
      add_error("SRK_INDEX_REVOKED",
                "Selected SRK index is marked revoked by SRK_REVOKE fuses",
                command.offset + 13, table_address);
    }

    if (policy.have_srk_hash) {
      const bool matches = constant_time_equal(report.srk_digest,
                                                policy.srk_hash);
      report.srk_hash_matches = report.srk_hash_matches && matches;
      if (!matches) {
        add_error("SRK_HASH_MISMATCH",
                  "SRK table SHA-256 does not match fused OTP SRK_HASH",
                  command.offset + 4, table_address);
      }
    } else {
      add_finding(Severity::Warning, "SRK_HASH_NOT_CONFIGURED",
                  "No OTP SRK_HASH was supplied to the audit policy",
                  command.offset + 4, table_address);
    }
  }

  void parse_install_key(const CsfCommandInfo& command) {
    const std::uint8_t* pointer = image.data() + command.offset;
    if (command.length < 14) {
      add_error("CSF_INSTALL_KEY_LENGTH_INVALID",
                "Install Key command is too short", command.offset);
      return;
    }

    const std::uint8_t verification_index = pointer[4];
    const std::uint8_t target_index = pointer[5];
    const std::uint32_t certificate_address = codec::load_be32(pointer + 6);
    const std::uint32_t certificate_length = codec::load_be32(pointer + 10);
    (void)verification_index;

    std::uint64_t certificate_offset = 0;
    if (certificate_length != 0 &&
        !mapper.map_range(certificate_address, certificate_length,
                          certificate_offset)) {
      add_error("INSTALL_KEY_CERTIFICATE_UNMAPPED",
                "Install Key certificate cannot be mapped into image",
                command.offset + 6, certificate_address);
    }

    installed_key_indices.push_back(target_index);
  }

  void parse_authenticate_data(const CsfCommandInfo& command) {
    AuthenticateDataInfo authentication;
    authentication.command_offset = command.offset;
    authentication.version = command.version;

    const std::uint8_t* pointer = image.data() + command.offset;
    const std::size_t command_end = command.offset + command.length;
    bool structure_valid = command.length >= 12;

    if (structure_valid) {
      authentication.key_index = pointer[5];
      const std::uint16_t block_count = codec::load_be16(pointer + 6);
      std::size_t position = command.offset + 8;

      for (std::uint16_t index = 0; index < block_count; ++index) {
        if (position + 8 > command_end) {
          add_error("AUTH_DATA_BLOCK_TRUNCATED",
                    "Authenticate Data block descriptor is truncated",
                    position);
          structure_valid = false;
          break;
        }

        const std::uint32_t address = codec::load_be32(image.data() + position);
        const std::uint32_t length =
            codec::load_be32(image.data() + position + 4);
        position += 8;

        AuthBlockInfo block;
        block.physical_address = address;
        block.length = length;
        if (length == 0) {
          add_error("AUTH_DATA_BLOCK_LENGTH_INVALID",
                    "Authenticate Data block length must be non-zero",
                    command.offset, address);
        }

        std::uint64_t file_offset = 0;
        if (mapper.map_range(address, length, file_offset)) {
          block.file_offset = file_offset;
          authentication.blocks.push_back(block);
        } else {
          add_error("AUTH_DATA_BLOCK_OUT_OF_IMAGE",
                    "Authenticate Data block cannot be mapped into the image",
                    command.offset, address);
        }
      }

      if (structure_valid && position + 4 <= command_end) {
        const std::uint32_t signature_length =
            codec::load_be32(image.data() + position);
        position += 4;
        if (static_cast<std::uint64_t>(position) + signature_length !=
            command_end) {
          add_error("AUTH_DATA_SIGNATURE_LENGTH_INVALID",
                    "Authenticate Data signature length does not fill TLV",
                    command.offset);
        } else {
          authentication.signature_offset = position;
          authentication.signature.assign(
              image.begin() + static_cast<std::ptrdiff_t>(position),
              image.begin() +
                  static_cast<std::ptrdiff_t>(position + signature_length));
        }
      } else if (structure_valid) {
        add_error("AUTH_DATA_SIGNATURE_LENGTH_TRUNCATED",
                  "Authenticate Data signature length field is truncated",
                  position);
      }
    } else {
      add_error("AUTH_DATA_TLV_TOO_SHORT",
                "Authenticate Data command is too short", command.offset);
    }

    report.csf.authenticate_data.push_back(std::move(authentication));
  }

  void parse_csf() {
    if (report.ivt.csf == 0) {
      add_error("CSF_MISSING", "IVT does not reference a CSF block",
                report.ivt.file_offset + 24);
      return;
    }

    std::uint64_t header_offset = 0;
    if (!mapper.map_range(report.ivt.csf, 4, header_offset)) {
      add_error("CSF_UNMAPPED", "CSF address cannot be mapped into the image",
                0, report.ivt.csf);
      return;
    }

    const std::uint8_t* header =
        image.data() + static_cast<std::size_t>(header_offset);
    const std::uint8_t tag = header[0];
    const std::uint16_t total_length = codec::load_be16(header + 1);
    const std::uint8_t version = header[3];

    if (tag != CSF_TAG) {
      add_error("CSF_TAG_INVALID", "CSF tag must be 0xD4", header_offset);
    }
    if (total_length < 4) {
      add_error("CSF_LENGTH_INVALID", "CSF length must include its 4-byte header",
                header_offset + 1);
    }

    std::uint64_t block_offset = 0;
    if (total_length >= 4 &&
        !mapper.map_range(report.ivt.csf, total_length, block_offset)) {
      add_error("CSF_BLOCK_OUT_OF_IMAGE",
                "CSF TLV extends beyond the image or address mapping",
                header_offset, report.ivt.csf);
      return;
    }

    report.has_csf = true;
    report.csf.file_offset = block_offset;
    report.csf.physical_address = report.ivt.csf;
    report.csf.total_length = total_length;
    report.csf.version = version;
    if (version < IVT_VERSION_MIN || version > IVT_VERSION_MAX) {
      add_error("CSF_VERSION_UNSUPPORTED",
                "CSF version must be in 0x40..0x43", header_offset + 3);
    }
    report.srk_hash_matches = policy.have_srk_hash;

    std::size_t position = static_cast<std::size_t>(block_offset) + 4;
    const std::size_t end =
        static_cast<std::size_t>(block_offset) + total_length;
    while (position < end) {
      if (end - position < 4) {
        add_error("CSF_TLV_TRUNCATED", "CSF command header is truncated",
                  position);
        break;
      }

      const std::size_t command_position = position;
      const std::uint8_t* command_header = image.data() + command_position;
      const std::uint8_t command_tag = command_header[0];
      const std::uint16_t command_length =
          codec::load_be16(command_header + 1);
      const std::uint8_t command_version = command_header[3];

      if (command_length < 4 ||
          static_cast<std::uint64_t>(command_position) + command_length > end) {
        add_error("CSF_COMMAND_LENGTH_INVALID",
                  "CSF command TLV exceeds its CSF block", command_position);
        break;
      }

      CsfCommandInfo command;
      command.offset = command_position;
      command.tag = command_tag;
      command.length = command_length;
      command.version = command_version;
      report.csf.commands.push_back(command);

      if (command_tag == CSF_UNLOCK_TAG) {
        report.csf.unlock_offsets.push_back(command_position);
      } else if (command_tag == CSF_INSTALL_SRK_TAG) {
        parse_install_srk(command);
      } else if (command_tag == CSF_INSTALL_KEY_TAG) {
        parse_install_key(command);
      } else if (command_tag == CSF_AUTHENTICATE_DATA_TAG) {
        parse_authenticate_data(command);
      } else if (command_tag == CSF_INSTALL_CSFK_TAG ||
                 command_tag == CSF_AUTHENTICATE_CSF_TAG) {
        // Sequence presence and ordering are validated below.
      } else if (policy.reject_unknown_csf_commands) {
        add_error("CSF_COMMAND_UNKNOWN",
                  "Unknown CSF command tag 0x" +
                      hex_byte(command_tag),
                  command_position);
      }

      position += command_length;
    }
  }

  void validate_csf_sequence() {
    const std::uint8_t expected_tags[] = {
        CSF_INSTALL_SRK_TAG,
        CSF_INSTALL_CSFK_TAG,
        CSF_AUTHENTICATE_CSF_TAG,
        CSF_INSTALL_KEY_TAG,
        CSF_AUTHENTICATE_DATA_TAG,
    };
    const char* expected_names[] = {
        "Install SRK",
        "Install CSFK",
        "Authenticate CSF",
        "Install Key",
        "Authenticate Data",
    };

    std::size_t search_from = 0;
    for (std::size_t stage = 0; stage < 5; ++stage) {
      std::size_t found = std::string::npos;
      for (std::size_t index = search_from;
           index < report.csf.commands.size(); ++index) {
        if (report.csf.commands[index].tag == expected_tags[stage]) {
          found = index;
          break;
        }
      }
      if (found == std::string::npos) {
        add_error("CSF_SEQUENCE_MISSING",
                  std::string("CSF sequence is missing ") +
                      expected_names[stage],
                  report.csf.file_offset);
      } else {
        search_from = found + 1;
      }
    }

    for (const AuthenticateDataInfo& authentication :
         report.csf.authenticate_data) {
      if (!contains_uint8(installed_key_indices, authentication.key_index)) {
        add_error("AUTH_DATA_KEY_NOT_INSTALLED",
                  "Authenticate Data uses key index that was not installed",
                  authentication.command_offset);
      }
    }
  }

  void validate_lifecycle() {
    for (std::uint64_t offset : report.csf.unlock_offsets) {
      std::uint32_t address = 0;
      mapper.offset_to_address(offset, address);
      if (policy.lifecycle == Lifecycle::Closed) {
        add_error("CSF_UNLOCK_IN_CLOSED",
                  "Closed production lifecycle image must not contain an "
                  "Unlock (0xB2) command",
                  offset, address);
      } else {
        add_finding(Severity::Info, "CSF_UNLOCK_IN_OPEN",
                    "Open lifecycle image contains an Unlock (0xB2) command",
                    offset, address);
      }
    }
  }

  void add_coverage_gap(std::uint64_t offset, std::uint64_t length,
                        const std::string& context) {
    report.coverage.gaps.push_back(CoverageGap{offset, length, context});
    add_error("COVERAGE_UNSIGNED_GAP",
              "Authenticate Data coverage leaves an unsigned gap: " + context,
              offset);
  }

  void build_coverage() {
    CoverageReport& coverage = report.coverage;

    if (report.ivt.file_offset + IVT_SIZE <= image.size()) {
      coverage.required.push_back(CoverageSpan{
          "IVT", report.ivt.file_offset, IVT_SIZE, report.ivt.self});
    }
    if (report.has_boot_data) {
      coverage.required.push_back(CoverageSpan{
          "Boot Data", report.boot_data.file_offset, BOOT_DATA_SIZE,
          report.boot_data.start});
    }
    if (report.has_dcd && report.dcd.total_length > 0 &&
        report.dcd.file_offset + report.dcd.total_length <= image.size()) {
      coverage.required.push_back(CoverageSpan{
          "DCD", report.dcd.file_offset, report.dcd.total_length,
          report.dcd.physical_address});
    }

    const std::uint64_t core_begin = report.ivt.file_offset;
    const std::uint64_t core_end = report.csf.file_offset;
    const bool core_valid =
        report.has_csf && core_end >= core_begin + IVT_SIZE &&
        core_end <= image.size();

    std::uint64_t payload_begin = core_begin + IVT_SIZE;
    if (report.has_boot_data) {
      payload_begin = std::max(payload_begin,
                               report.boot_data.file_offset + BOOT_DATA_SIZE);
    }
    if (report.has_dcd) {
      payload_begin = std::max(payload_begin,
                               report.dcd.file_offset + report.dcd.total_length);
    }
    if (core_valid && core_end > payload_begin) {
      std::uint32_t payload_address = report.ivt.entry;
      mapper.offset_to_address(payload_begin, payload_address);
      coverage.required.push_back(CoverageSpan{
          "Executable payload", payload_begin, core_end - payload_begin,
          payload_address});
    }

    std::vector<std::pair<std::uint64_t, std::uint64_t>> intervals;
    for (const AuthenticateDataInfo& authentication :
         report.csf.authenticate_data) {
      for (const AuthBlockInfo& block : authentication.blocks) {
        coverage.authenticated.push_back(CoverageSpan{
            "Authenticate Data", block.file_offset, block.length,
            block.physical_address});
        const std::uint64_t end = block.file_offset + block.length;
        if (end > image.size()) {
          add_error("AUTH_BLOCK_OFFSET_OUT_OF_BOUNDS",
                    "Authenticate Data block exceeds image file",
                    block.file_offset, block.physical_address);
        }
        if (boot_range_valid) {
          const std::uint64_t physical_end =
              static_cast<std::uint64_t>(block.physical_address) + block.length;
          if (block.physical_address < boot_begin ||
              physical_end > boot_end) {
            add_error("AUTH_BLOCK_OUTSIDE_BOOT_RANGE",
                      "Authenticate Data block is outside Boot Data load range",
                      block.file_offset, block.physical_address);
          }
        }
        intervals.emplace_back(block.file_offset, end);
      }
    }

    coverage.complete = true;
    if (!policy.enforce_complete_coverage || !core_valid) {
      return;
    }

    std::vector<std::pair<std::uint64_t, std::uint64_t>> clipped;
    for (const auto& interval : intervals) {
      const std::uint64_t begin = std::max(interval.first, core_begin);
      const std::uint64_t end = std::min(interval.second, core_end);
      if (begin < end) {
        clipped.emplace_back(begin, end);
      }
    }

    std::sort(clipped.begin(), clipped.end());
    std::vector<std::pair<std::uint64_t, std::uint64_t>> merged;
    for (const auto& interval : clipped) {
      if (merged.empty() || interval.first > merged.back().second) {
        merged.push_back(interval);
      } else {
        merged.back().second = std::max(merged.back().second, interval.second);
      }
    }

    std::uint64_t cursor = core_begin;
    for (const auto& interval : merged) {
      const std::uint64_t begin = std::max(interval.first, cursor);
      const std::uint64_t end = interval.second;
      if (begin > cursor && cursor < core_end) {
        add_coverage_gap(cursor, std::min(begin, core_end) - cursor,
                         "before authenticated block");
      }
      cursor = std::max(cursor, end);
      if (cursor >= core_end) {
        break;
      }
    }
    if (cursor < core_end) {
      add_coverage_gap(cursor, core_end - cursor,
                      "after last authenticated block");
    }

    coverage.complete = coverage.gaps.empty();
  }

  void verify_signatures() {
    if (report.csf.authenticate_data.empty()) {
      return;
    }

    bool all_verified = true;
    bool any_verifier_succeeded = false;
    for (std::size_t command_index = 0;
         command_index < report.csf.authenticate_data.size();
         ++command_index) {
      const AuthenticateDataInfo& authentication =
          report.csf.authenticate_data[command_index];

      SignatureRequest request;
      request.command_ordinal = static_cast<std::uint8_t>(command_index + 1);
      request.key_index = authentication.key_index;
      request.signature = authentication.signature;
      for (const AuthBlockInfo& block : authentication.blocks) {
        SignedRegionView region;
        region.physical_address = block.physical_address;
        region.file_offset = block.file_offset;
        region.length = block.length;
        region.data =
            image.data() + static_cast<std::size_t>(block.file_offset);
        request.regions.push_back(region);
      }

      if (!policy.verify_signature) {
        if (policy.require_signature_verifier) {
          add_error("SIGNATURE_VERIFIER_MISSING",
                    "Host signature verification callback is not configured",
                    authentication.command_offset);
        }
        all_verified = false;
        continue;
      }

      try {
        std::string callback_error;
        const bool verified =
            policy.verify_signature(request, &callback_error);
        if (verified) {
          any_verifier_succeeded = true;
        } else {
          all_verified = false;
          add_error("SIGNATURE_VERIFICATION_FAILED",
                    callback_error.empty()
                        ? "Host signature verifier rejected Authenticate Data"
                        : callback_error,
                    authentication.command_offset);
        }
      } catch (const std::exception& exception) {
        all_verified = false;
        add_error("SIGNATURE_VERIFIER_EXCEPTION", exception.what(),
                  authentication.command_offset);
      }
    }

    report.signature_verified = any_verifier_succeeded && all_verified;
  }
};

}  // namespace

AuditReport audit_image(const std::vector<std::uint8_t>& image,
                        const Policy& policy, ParseOptions options) {
  AuditEngine engine(image, policy, options);
  engine.run();
  return engine.report;
}

AuditReport audit_file(const std::string& path, const Policy& policy,
                       ParseOptions options) {
  std::ifstream stream(path, std::ios::binary);
  if (!stream) {
    AuditReport report;
    report.accepted = false;
    report.findings.push_back(Finding{Severity::Error, "IMAGE_READ_FAILED",
                                      "Unable to open HABv4 image file: " + path,
                                      0, 0});
    return report;
  }

  std::vector<std::uint8_t> image((std::istreambuf_iterator<char>(stream)),
                                  std::istreambuf_iterator<char>());
  if (stream.bad()) {
    AuditReport report;
    report.accepted = false;
    report.findings.push_back(Finding{Severity::Error, "IMAGE_READ_FAILED",
                                      "Unable to read HABv4 image file: " + path,
                                      0, 0});
    return report;
  }
  return audit_image(image, policy, options);
}

}  // namespace habaudit
