#include "s3boot_guard/Model.hpp"

#include <cstdio>
#include <utility>

namespace s3bs {

namespace {

void AddIssue(std::vector<Issue>& issues, IssueCode code, std::size_t offset,
              std::uint8_t opcode, const std::string& message) {
  issues.emplace_back(code, offset, opcode, message);
}

const char* StandardOpcodeName(std::uint8_t op) noexcept {
  switch (static_cast<Opcode>(op)) {
  case Opcode::IoWrite: return "IO_WRITE";
  case Opcode::IoReadWrite: return "IO_READ_WRITE";
  case Opcode::MemWrite: return "MEM_WRITE";
  case Opcode::MemReadWrite: return "MEM_READ_WRITE";
  case Opcode::PciConfigWrite: return "PCI_CONFIG_WRITE";
  case Opcode::PciConfigReadWrite: return "PCI_CONFIG_READ_WRITE";
  case Opcode::SmbusExecute: return "SMBUS_EXECUTE";
  case Opcode::Stall: return "STALL";
  case Opcode::Dispatch: return "DISPATCH";
  case Opcode::Dispatch2: return "DISPATCH_2";
  case Opcode::Information: return "INFORMATION";
  case Opcode::PciConfig2Write: return "PCI_CONFIG2_WRITE";
  case Opcode::PciConfig2ReadWrite: return "PCI_CONFIG2_READ_WRITE";
  case Opcode::IoPoll: return "IO_POLL";
  case Opcode::MemPoll: return "MEM_POLL";
  case Opcode::PciConfigPoll: return "PCI_CONFIG_POLL";
  case Opcode::I2cExecute: return "I2C_EXECUTE";
  case Opcode::Terminate: return "TERMINATE";
  }
  return "UNKNOWN";
}

bool IsKnownStandardOpcode(std::uint8_t op) noexcept {
  switch (static_cast<Opcode>(op)) {
  case Opcode::IoWrite:
  case Opcode::IoReadWrite:
  case Opcode::MemWrite:
  case Opcode::MemReadWrite:
  case Opcode::PciConfigWrite:
  case Opcode::PciConfigReadWrite:
  case Opcode::SmbusExecute:
  case Opcode::Stall:
  case Opcode::Dispatch:
  case Opcode::Dispatch2:
  case Opcode::Information:
  case Opcode::PciConfig2Write:
  case Opcode::PciConfig2ReadWrite:
  case Opcode::IoPoll:
  case Opcode::MemPoll:
  case Opcode::PciConfigPoll:
  case Opcode::I2cExecute:
    return true;
  case Opcode::Terminate:
    return true;
  default:
    return false;
  }
}

// Decode a WRITE-family record.  On any validation failure an Issue is
// recorded and the Record is still appended (with monostate payload) so the
// caller can walk offsets deterministically.
void DecodeWriteRecord(const std::uint8_t* data,
                       std::size_t pos, std::uint8_t op, std::uint8_t length,
                       ParsedTable& table, std::vector<Issue>& issues) {
  Record record;
  record.opcode = op;
  record.offset = pos;
  record.length_field = length;
  record.record_size = length;

  if (length < kWriteFixedSize) {
    AddIssue(issues, IssueCode::RecordLengthTooSmall, pos, op,
             "WRITE record Length=" + std::to_string(length) +
                 " is smaller than fixed header " + std::to_string(kWriteFixedSize));
    table.records.push_back(std::move(record));
    return;
  }

  const std::uint8_t widthRaw = data[pos + 2];
  if (!IsValidWidthRaw(widthRaw)) {
    AddIssue(issues, IssueCode::InvalidWidth, pos + 2, op,
             "unsupported Width enum value " + std::to_string(widthRaw) +
                 " (only Uint8/16/32/64 = 0..3 are accepted)");
    table.records.push_back(std::move(record));
    return;
  }

  const Width width = static_cast<Width>(widthRaw);
  const std::size_t widthBytes = WidthBytes(width);
  const std::uint64_t address = LeReadU64(data + pos + 3);
  const std::uint32_t count = LeReadU32(data + pos + 11);

  std::size_t operandBytes = 0;
  if (!CheckedMulSize(static_cast<std::size_t>(count), widthBytes, &operandBytes)) {
    AddIssue(issues, IssueCode::IntegerOverflow, pos + 11, op,
             "Count * WidthBytes overflow: Count=" + std::to_string(count) +
                 " WidthBytes=" + std::to_string(widthBytes));
    table.records.push_back(std::move(record));
    return;
  }

  std::size_t requiredLength = 0;
  if (!CheckedAddSize(kWriteFixedSize, operandBytes, &requiredLength)) {
    AddIssue(issues, IssueCode::IntegerOverflow, pos, op,
             "computed WRITE record length overflowed size_t");
    table.records.push_back(std::move(record));
    return;
  }

  if (length < requiredLength) {
    AddIssue(issues, IssueCode::RecordLengthTooSmall, pos, op,
             "record Length=" + std::to_string(length) + " does not cover fixed "
             "header " + std::to_string(kWriteFixedSize) + " plus " +
                 std::to_string(operandBytes) + " operand bytes (required=" +
                 std::to_string(requiredLength) + ", Count=" +
                 std::to_string(count) + ", WidthBytes=" +
                 std::to_string(widthBytes) + ")");
    table.records.push_back(std::move(record));
    return;
  }

  WriteOperands operands;
  operands.width = width;
  operands.address = address;
  operands.count = count;
  operands.data.assign(data + pos + kWriteFixedSize,
                       data + pos + kWriteFixedSize + operandBytes);
  record.payload = std::move(operands);
  table.records.push_back(std::move(record));
}

void DecodeReadWriteRecord(const std::uint8_t* data, std::size_t tableEnd,
                          std::size_t pos, std::uint8_t op, std::uint8_t length,
                          ParsedTable& table, std::vector<Issue>& issues) {
  Record record;
  record.opcode = op;
  record.offset = pos;
  record.length_field = length;
  record.record_size = length;

  if (length < kReadWriteFixedSize) {
    AddIssue(issues, IssueCode::RecordLengthTooSmall, pos, op,
             "READ_WRITE record Length=" + std::to_string(length) +
                 " is smaller than fixed header " +
                 std::to_string(kReadWriteFixedSize));
    table.records.push_back(std::move(record));
    return;
  }

  const std::uint8_t widthRaw = data[pos + 2];
  if (!IsValidWidthRaw(widthRaw)) {
    AddIssue(issues, IssueCode::InvalidWidth, pos + 2, op,
             "unsupported Width enum value " + std::to_string(widthRaw));
    table.records.push_back(std::move(record));
    return;
  }

  const Width width = static_cast<Width>(widthRaw);
  const std::size_t widthBytes = WidthBytes(width);

  std::size_t operandBytes = 0;
  if (!CheckedAddSize(widthBytes, widthBytes, &operandBytes)) {
    AddIssue(issues, IssueCode::IntegerOverflow, pos + 2, op,
             "width operand size overflow");
    table.records.push_back(std::move(record));
    return;
  }
  std::size_t requiredLength = 0;
  if (!CheckedAddSize(kReadWriteFixedSize, operandBytes, &requiredLength) ||
      requiredLength > tableEnd - pos) {
    AddIssue(issues, IssueCode::IntegerOverflow, pos, op,
             "computed record length exceeds table bounds");
    table.records.push_back(std::move(record));
    return;
  }

  if (length < requiredLength) {
    AddIssue(issues, IssueCode::RecordLengthTooSmall, pos, op,
             "READ_WRITE Length=" + std::to_string(length) +
                 " must cover fixed header plus Data/DataMask (" +
                 std::to_string(requiredLength) + " bytes)");
    table.records.push_back(std::move(record));
    return;
  }

  ReadWriteOperands operands;
  operands.width = width;
  operands.address = LeReadU64(data + pos + 3);
  operands.data = LeReadWidth(data + pos + kReadWriteFixedSize, widthBytes);
  operands.mask =
      LeReadWidth(data + pos + kReadWriteFixedSize + widthBytes, widthBytes);
  record.payload = operands;
  table.records.push_back(std::move(record));
}

void DecodeMemPollRecord(const std::uint8_t* data, std::size_t tableEnd,
                         std::size_t pos, std::uint8_t length,
                         ParsedTable& table, std::vector<Issue>& issues) {
  constexpr std::uint8_t op = static_cast<std::uint8_t>(Opcode::MemPoll);
  Record record;
  record.opcode = op;
  record.offset = pos;
  record.length_field = length;
  record.record_size = length;

  if (length < kMemPollFixedSize) {
    AddIssue(issues, IssueCode::RecordLengthTooSmall, pos, op,
             "MEM_POLL Length=" + std::to_string(length) +
                 " is smaller than fixed header " + std::to_string(kMemPollFixedSize));
    table.records.push_back(std::move(record));
    return;
  }

  const std::uint8_t widthRaw = data[pos + 2];
  if (!IsValidWidthRaw(widthRaw)) {
    AddIssue(issues, IssueCode::InvalidWidth, pos + 2, op,
             "unsupported Width enum value " + std::to_string(widthRaw));
    table.records.push_back(std::move(record));
    return;
  }

  const Width width = static_cast<Width>(widthRaw);
  const std::size_t widthBytes = WidthBytes(width);

  std::size_t operandBytes = 2 * widthBytes;
  std::size_t requiredLength = kMemPollFixedSize + operandBytes;
  if (requiredLength > tableEnd - pos) {
    AddIssue(issues, IssueCode::RecordBeyondTableEnd, pos, op,
             "MEM_POLL operands cross table end");
    table.records.push_back(std::move(record));
    return;
  }
  if (length < requiredLength) {
    AddIssue(issues, IssueCode::RecordLengthTooSmall, pos, op,
             "MEM_POLL Length=" + std::to_string(length) +
                 " must cover fixed header plus BitMask/BitValue (" +
                 std::to_string(requiredLength) + " bytes)");
    table.records.push_back(std::move(record));
    return;
  }

  MemPollOperands operands;
  operands.width = width;
  operands.address = LeReadU64(data + pos + 3);
  operands.delay_us = LeReadU64(data + pos + 11);
  operands.loop_times = LeReadU64(data + pos + 19);
  operands.mask = LeReadWidth(data + pos + kMemPollFixedSize, widthBytes);
  operands.value =
      LeReadWidth(data + pos + kMemPollFixedSize + widthBytes, widthBytes);
  record.payload = operands;
  table.records.push_back(std::move(record));
}

void DecodeDispatchRecord(const std::uint8_t* data, std::size_t pos,
                          std::uint8_t op, std::uint8_t length,
                          ParsedTable& table, std::vector<Issue>& issues) {
  Record record;
  record.opcode = op;
  record.offset = pos;
  record.length_field = length;
  record.record_size = length;

  if (length < kDispatchRecordSize) {
    AddIssue(issues, IssueCode::RecordLengthTooSmall, pos, op,
             "DISPATCH Length=" + std::to_string(length) +
                 " must be at least " + std::to_string(kDispatchRecordSize));
    table.records.push_back(std::move(record));
    return;
  }
  DispatchOperands operands;
  operands.entry_point = LeReadU64(data + pos + 2);
  record.payload = operands;
  table.records.push_back(std::move(record));
}

void DecodeDispatch2Record(const std::uint8_t* data, std::size_t pos,
                           std::uint8_t length, ParsedTable& table,
                           std::vector<Issue>& issues) {
  constexpr std::uint8_t op = static_cast<std::uint8_t>(Opcode::Dispatch2);
  Record record;
  record.opcode = op;
  record.offset = pos;
  record.length_field = length;
  record.record_size = length;

  if (length < kDispatch2RecordSize) {
    AddIssue(issues, IssueCode::RecordLengthTooSmall, pos, op,
             "DISPATCH_2 Length=" + std::to_string(length) +
                 " must be at least " + std::to_string(kDispatch2RecordSize));
    table.records.push_back(std::move(record));
    return;
  }
  Dispatch2Operands operands;
  operands.entry_point = LeReadU64(data + pos + 2);
  operands.context = LeReadU64(data + pos + 10);
  record.payload = operands;
  table.records.push_back(std::move(record));
}

void DecodeInformationRecord(const std::uint8_t* data, std::size_t tableEnd,
                             std::size_t pos, std::uint8_t length,
                             ParsedTable& table, std::vector<Issue>& issues) {
  constexpr std::uint8_t op = static_cast<std::uint8_t>(Opcode::Information);
  Record record;
  record.opcode = op;
  record.offset = pos;
  record.length_field = length;
  record.record_size = length;

  if (length < kInformationFixedSize) {
    AddIssue(issues, IssueCode::RecordLengthTooSmall, pos, op,
             "INFORMATION Length=" + std::to_string(length) +
                 " must be at least " + std::to_string(kInformationFixedSize));
    table.records.push_back(std::move(record));
    return;
  }

  const std::uint32_t infoLength = LeReadU32(data + pos + 2);
  std::size_t requiredLength = 0;
  if (!CheckedAddSize(kInformationFixedSize, infoLength, &requiredLength) ||
      requiredLength > tableEnd - pos) {
    AddIssue(issues, IssueCode::IntegerOverflow, pos + 2, op,
             "INFORMATION Length field overflows or crosses table end");
    table.records.push_back(std::move(record));
    return;
  }
  if (length < requiredLength) {
    AddIssue(issues, IssueCode::RecordLengthTooSmall, pos, op,
             "INFORMATION record Length=" + std::to_string(length) +
                 " does not cover InformationLength=" +
                 std::to_string(infoLength) + " (required=" +
                 std::to_string(requiredLength) + ")");
    table.records.push_back(std::move(record));
    return;
  }

  InformationOperands operands;
  operands.bytes.assign(data + pos + kInformationFixedSize,
                        data + pos + kInformationFixedSize + infoLength);
  record.payload = std::move(operands);
  table.records.push_back(std::move(record));
}

}  // namespace

const char* OpcodeName(std::uint8_t opcode) noexcept {
  return StandardOpcodeName(opcode);
}

DecodeResult DecodeTable(const std::uint8_t* data, std::size_t size) {
  DecodeResult result;

  if (data == nullptr || size < kHeaderSize) {
    AddIssue(result.issues, IssueCode::BufferTooSmallForHeader, 0, kTableOpcode,
             "table buffer must contain the 8-byte EFI_BOOT_SCRIPT_TABLE_HEADER");
    result.ok = false;
    return result;
  }

  ParsedTable& table = result.table;
  table.header.magic = data[0];
  table.header.header_length = data[1];
  table.header.version = LeReadU16(data + 2);
  table.header.table_length = LeReadU32(data + 4);

  if (data[0] != kTableOpcode) {
    AddIssue(result.issues, IssueCode::BadTableMagic, 0, data[0],
             "header OpCode must be 0xAA, got 0x" +
                 [&] { char buf[4]; std::snprintf(buf, sizeof(buf), "%02X", data[0]); return std::string(buf); }());
  }
  if (data[1] != kTableHeaderLength) {
    AddIssue(result.issues, IssueCode::BadTableHeaderLength, 1, kTableOpcode,
             "header Length must be " + std::to_string(kTableHeaderLength) +
                 ", got " + std::to_string(data[1]));
  }
  if (table.header.version != kTableVersion) {
    AddIssue(result.issues, IssueCode::UnsupportedTableVersion, 2, kTableOpcode,
             "header Version must be 0x0001, got 0x" +
                 [&] { char buf[8]; std::snprintf(buf, sizeof(buf), "%04X",
                                                   table.header.version); return std::string(buf); }());
  }

  const std::uint64_t declaredLength64 = table.header.table_length;
  if (declaredLength64 < kHeaderSize) {
    AddIssue(result.issues, IssueCode::TableLengthTooSmall, 4, kTableOpcode,
             "TableLength=" + std::to_string(declaredLength64) +
                 " is smaller than the header");
  }
  if (declaredLength64 > size) {
    AddIssue(result.issues, IssueCode::TableLengthExceedsBuffer, 4, kTableOpcode,
             "TableLength=" + std::to_string(declaredLength64) +
                 " exceeds supplied buffer size " + std::to_string(size));
    // The declared extent cannot be safely walked; report and stop.
    result.ok = false;
    return result;
  }

  const std::size_t tableEnd = static_cast<std::size_t>(declaredLength64);
  std::size_t pos = kHeaderSize;

  while (true) {
    if (pos >= tableEnd) {
      AddIssue(result.issues, IssueCode::MissingTerminator, pos, 0,
               "reached TableLength end without EFI_BOOT_SCRIPT_TERMINATE_OPCODE "
               "(0xFF)");
      break;
    }

    const std::uint8_t op = data[pos];

    if (op == kTerminateOpcode) {
      table.has_terminator = true;
      table.terminator_offset = pos;
      if (pos + 1 < tableEnd) {
        AddIssue(result.issues, IssueCode::TrailingBytesAfterTerminator, pos + 1,
                 op, "terminator at offset " + std::to_string(pos) +
                         " is followed by " + std::to_string(tableEnd - pos - 1) +
                         " undeclared payload byte(s) before TableLength end");
      }
      break;
    }

    if (pos + 2 > tableEnd) {
      AddIssue(result.issues, IssueCode::TruncatedRecordHeader, pos, op,
               "record OpCode/Length header is truncated at table end");
      break;
    }

    const std::uint8_t length = data[pos + 1];
    if (length < 2) {
      AddIssue(result.issues, IssueCode::RecordLengthTooSmall, pos + 1, op,
               "record Length field must be at least 2, got " +
                   std::to_string(length));
      break;
    }
    if (static_cast<std::size_t>(pos) + length > tableEnd) {
      AddIssue(result.issues, IssueCode::RecordBeyondTableEnd, pos + 1, op,
               "record Length=" + std::to_string(length) + " at offset " +
                   std::to_string(pos) + " extends past TableLength " +
                   std::to_string(tableEnd));
      break;
    }

    switch (static_cast<Opcode>(op)) {
    case Opcode::IoWrite:
    case Opcode::MemWrite:
    case Opcode::PciConfigWrite:
      DecodeWriteRecord(data, pos, op, length, table, result.issues);
      break;
    case Opcode::IoReadWrite:
    case Opcode::MemReadWrite:
    case Opcode::PciConfigReadWrite:
      DecodeReadWriteRecord(data, tableEnd, pos, op, length, table,
                            result.issues);
      break;
    case Opcode::MemPoll:
      DecodeMemPollRecord(data, tableEnd, pos, length, table, result.issues);
      break;
    case Opcode::Dispatch:
      DecodeDispatchRecord(data, pos, op, length, table, result.issues);
      break;
    case Opcode::Dispatch2:
      DecodeDispatch2Record(data, pos, length, table, result.issues);
      break;
    case Opcode::Information:
      DecodeInformationRecord(data, tableEnd, pos, length, table, result.issues);
      break;
    default:
      if (IsKnownStandardOpcode(op)) {
        AddIssue(result.issues, IssueCode::UnsupportedOpcode, pos, op,
                 std::string("standard opcode ") + StandardOpcodeName(op) +
                     " (0x" + [&] { char b[4]; std::snprintf(b, sizeof(b), "%02X", op); return std::string(b); }() +
                     ") is not in the supported/validated set and is rejected "
                     "fail-closed");
      } else {
        AddIssue(result.issues, IssueCode::UnknownOpcode, pos, op,
                 "unknown or reserved opcode 0x" +
                     [&] { char b[4]; std::snprintf(b, sizeof(b), "%02X", op); return std::string(b); }());
      }
      // Skip the record using its declared (bounds-checked) length so that
      // later records and the terminator can still be diagnosed.
      break;
    }

    pos += length;
  }

  result.ok = result.issues.empty();
  return result;
}

DecodeResult DecodeTable(const std::vector<std::uint8_t>& table) {
  return DecodeTable(table.data(), table.size());
}

}  // namespace s3bs
