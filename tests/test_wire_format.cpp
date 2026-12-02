#include "test_framework.hpp"
#include "test_helpers.hpp"

#include "s3boot_guard/S3BootScript.hpp"

#include <cstdint>
#include <vector>

using namespace s3bs;
using namespace s3bs_test;

S3BS_TEST(wire_decodes_every_supported_opcode) {
  ScriptBuilder builder;
  builder.Information("S3-init-note")
      .IoWriteValue(Width::Uint8, 0x0080, 0x7F)
      .IoReadWrite(Width::Uint16, 0x03F0, 0x0001, 0xFFFF)
      .MemWriteArray(Width::Uint32, 0x00100000,
                     {0x11223344U, 0x55667788U})
      .MemReadWrite(Width::Uint8, 0x00100100, 0x01, 0xFF)
      .PciWriteValue(0, 31, 0, 0x00A0, Width::Uint32, 0xDEADBEEFU)
      .PciReadWrite(0, 0, 0, 0x0004, Width::Uint16, 0x0001, 0xFFFF)
      .MemPoll(Width::Uint32, 0x00100200, /*value=*/0x00000001U,
               /*mask=*/0xFFFFFFFFU, /*delay=*/1000, /*loops=*/10)
      .Dispatch(0x00010000)
      .Dispatch2(0x00010010, 0x000000000000CAFEULL);

  const std::vector<std::uint8_t> table = builder.Build();
  const DecodeResult decoded = DecodeTable(table);
  if (!decoded.ok) {
    S3BS_CHECK(false);
  }
  S3BS_CHECK_EQ(decoded.issues.size(), 0U);
  S3BS_CHECK_EQ(decoded.table.records.size(), 10U);
  S3BS_CHECK(decoded.table.has_terminator);
  S3BS_CHECK_EQ(decoded.table.terminator_offset, table.size() - 1);
  S3BS_CHECK_EQ(decoded.table.header.magic, kTableOpcode);
  S3BS_CHECK_EQ(decoded.table.header.header_length, kTableHeaderLength);
  S3BS_CHECK_EQ(decoded.table.header.version, kTableVersion);
  S3BS_CHECK_EQ(decoded.table.header.table_length,
                static_cast<std::uint32_t>(table.size()));

  const auto& records = decoded.table.records;

  const auto* info = std::get_if<InformationOperands>(&records[0].payload);
  S3BS_CHECK(info != nullptr);
  S3BS_CHECK_EQ(info->AsString(), std::string("S3-init-note"));
  S3BS_CHECK_EQ(records[0].offset, 8U);

  const auto* ioWrite = std::get_if<WriteOperands>(&records[1].payload);
  S3BS_CHECK(ioWrite != nullptr);
  S3BS_CHECK(records[1].Is(Opcode::IoWrite));
  S3BS_CHECK_EQ(ioWrite->width, Width::Uint8);
  S3BS_CHECK_EQ(ioWrite->address, 0x0080ULL);
  S3BS_CHECK_EQ(ioWrite->count, 1U);
  S3BS_CHECK_EQ(ioWrite->data.size(), 1U);
  S3BS_CHECK_EQ(ioWrite->data[0], 0x7FU);

  const auto* ioRmw = std::get_if<ReadWriteOperands>(&records[2].payload);
  S3BS_CHECK(ioRmw != nullptr);
  S3BS_CHECK_EQ(ioRmw->width, Width::Uint16);
  S3BS_CHECK_EQ(ioRmw->address, 0x03F0ULL);
  S3BS_CHECK_EQ(ioRmw->data, 0x0001ULL);
  S3BS_CHECK_EQ(ioRmw->mask, 0xFFFFULL);

  const auto* memWrite = std::get_if<WriteOperands>(&records[3].payload);
  S3BS_CHECK(memWrite != nullptr);
  S3BS_CHECK_EQ(memWrite->width, Width::Uint32);
  S3BS_CHECK_EQ(memWrite->count, 2U);
  S3BS_CHECK_EQ(memWrite->data.size(), 8U);
  S3BS_CHECK_EQ(LeReadU32(memWrite->data.data()), 0x11223344U);
  S3BS_CHECK_EQ(LeReadU32(memWrite->data.data() + 4), 0x55667788U);

  const auto* memRmw = std::get_if<ReadWriteOperands>(&records[4].payload);
  S3BS_CHECK(memRmw != nullptr);
  S3BS_CHECK_EQ(memRmw->data, 0x01ULL);
  S3BS_CHECK_EQ(memRmw->mask, 0xFFULL);

  const auto* pciWrite = std::get_if<WriteOperands>(&records[5].payload);
  S3BS_CHECK(pciWrite != nullptr);
  const PciAddress pciAddr = DecodePciAddress(pciWrite->address);
  S3BS_CHECK_EQ(pciAddr.bus, 0U);
  S3BS_CHECK_EQ(pciAddr.device, 31U);
  S3BS_CHECK_EQ(pciAddr.function, 0U);
  S3BS_CHECK_EQ(pciAddr.reg, 0x00A0U);
  S3BS_CHECK_EQ(LeReadU32(pciWrite->data.data()), 0xDEADBEEFU);

  const auto* pciRmw = std::get_if<ReadWriteOperands>(&records[6].payload);
  S3BS_CHECK(pciRmw != nullptr);
  S3BS_CHECK_EQ(DecodePciAddress(pciRmw->address).reg, 0x0004U);

  const auto* poll = std::get_if<MemPollOperands>(&records[7].payload);
  S3BS_CHECK(poll != nullptr);
  S3BS_CHECK_EQ(poll->width, Width::Uint32);
  S3BS_CHECK_EQ(poll->address, 0x00100200ULL);
  // Wire order is BitMask then BitValue.
  S3BS_CHECK_EQ(poll->mask, 0xFFFFFFFFULL);
  S3BS_CHECK_EQ(poll->value, 0x00000001ULL);
  S3BS_CHECK_EQ(poll->delay_us, 1000ULL);
  S3BS_CHECK_EQ(poll->loop_times, 10ULL);

  const auto* dispatch = std::get_if<DispatchOperands>(&records[8].payload);
  S3BS_CHECK(dispatch != nullptr);
  S3BS_CHECK_EQ(dispatch->entry_point, 0x00010000ULL);
  S3BS_CHECK_EQ(records[8].record_size, kDispatchRecordSize);

  const auto* dispatch2 = std::get_if<Dispatch2Operands>(&records[9].payload);
  S3BS_CHECK(dispatch2 != nullptr);
  S3BS_CHECK_EQ(dispatch2->entry_point, 0x00010010ULL);
  S3BS_CHECK_EQ(dispatch2->context, 0x000000000000CAFEULL);
  S3BS_CHECK_EQ(records[9].record_size, kDispatch2RecordSize);
}

S3BS_TEST(wire_header_validation_failures) {
  // Bad magic.
  {
    std::vector<std::uint8_t> table = WrapTable({kTerminateOpcode});
    table[0] = 0x00;
    const DecodeResult result = DecodeTable(table);
    S3BS_CHECK(!result.ok);
    S3BS_CHECK(HasIssue(result.issues, IssueCode::BadTableMagic));
  }
  // Bad header length.
  {
    std::vector<std::uint8_t> table = WrapTable({kTerminateOpcode});
    table[1] = 7;
    const DecodeResult result = DecodeTable(table);
    S3BS_CHECK(HasIssue(result.issues, IssueCode::BadTableHeaderLength));
  }
  // Unsupported version.
  {
    std::vector<std::uint8_t> table = WrapTable({kTerminateOpcode});
    LeWriteU16(table.data() + 2, 0x0002);
    const DecodeResult result = DecodeTable(table);
    S3BS_CHECK(HasIssue(result.issues, IssueCode::UnsupportedTableVersion));
  }
  // TableLength exceeds supplied buffer.
  {
    std::vector<std::uint8_t> table = WrapTable({kTerminateOpcode});
    LeWriteU32(table.data() + 4, 0x00001000U);
    const DecodeResult result = DecodeTable(table);
    S3BS_CHECK(HasIssue(result.issues, IssueCode::TableLengthExceedsBuffer));
    S3BS_CHECK_EQ(result.table.records.size(), 0U);
  }
  // TableLength smaller than header.
  {
    std::vector<std::uint8_t> table = WrapTable({kTerminateOpcode});
    LeWriteU32(table.data() + 4, 4U);
    const DecodeResult result = DecodeTable(table);
    S3BS_CHECK(HasIssue(result.issues, IssueCode::TableLengthTooSmall));
  }
  // Null / tiny buffer.
  {
    const DecodeResult nullResult = DecodeTable(nullptr, 0);
    S3BS_CHECK(HasIssue(nullResult.issues,
                        IssueCode::BufferTooSmallForHeader));
    const std::vector<std::uint8_t> tiny = {0xAA, 8, 1, 0};
    const DecodeResult tinyResult = DecodeTable(tiny);
    S3BS_CHECK(HasIssue(tinyResult.issues,
                        IssueCode::BufferTooSmallForHeader));
  }
}

S3BS_TEST(wire_truncation_and_length_coverage) {
  // Truncated 2-byte record header at table end.
  {
    std::vector<std::uint8_t> table =
        WrapTable({static_cast<std::uint8_t>(Opcode::MemWrite)});
    const DecodeResult result = DecodeTable(table);
    S3BS_CHECK(HasIssue(result.issues, IssueCode::TruncatedRecordHeader));
  }
  // Declared record Length runs past TableLength.
  {
    std::vector<std::uint8_t> body = {
        static_cast<std::uint8_t>(Opcode::MemWrite), 0x10};
    std::vector<std::uint8_t> table = WrapTable(body);
    const DecodeResult result = DecodeTable(table);
    S3BS_CHECK(HasIssue(result.issues, IssueCode::RecordBeyondTableEnd));
  }
  // Length smaller than the fixed WRITE header.
  {
    std::vector<std::uint8_t> body = {0x02, 0x05, 0x02, 0x00, 0x00};
    std::vector<std::uint8_t> table = WrapTable(body);
    const DecodeResult result = DecodeTable(table);
    S3BS_CHECK(HasIssue(result.issues, IssueCode::RecordLengthTooSmall));
  }
  // Length does not cover Count * WidthBytes operands (Count=4, Uint32).
  {
    std::vector<std::uint8_t> record(20, 0x00);
    record[0] = static_cast<std::uint8_t>(Opcode::MemWrite);
    record[1] = 20;
    record[2] = static_cast<std::uint8_t>(Width::Uint32);
    LeWriteU32(record.data() + 11, 4);  // Count
    std::vector<std::uint8_t> table = WrapTable(record);
    const DecodeResult result = DecodeTable(table);
    const Issue* issue = FindIssue(result.issues,
                                   IssueCode::RecordLengthTooSmall);
    S3BS_CHECK(issue != nullptr);
    S3BS_CHECK(issue->message.find("required=31") != std::string::npos);
  }
  // Absurd Count with Uint64 must be rejected, never read out of bounds.
  {
    std::vector<std::uint8_t> record(255, 0x00);
    record[0] = static_cast<std::uint8_t>(Opcode::MemWrite);
    record[1] = 255;
    record[2] = static_cast<std::uint8_t>(Width::Uint64);
    LeWriteU32(record.data() + 11, 0xFFFFFFFFU);  // Count = 4294967295
    std::vector<std::uint8_t> table = WrapTable(record);
    table.push_back(kTerminateOpcode);  // Not reached safely; decoder must
                                         // reject the record first.
    const DecodeResult result = DecodeTable(table);
    S3BS_CHECK(!result.ok);
    S3BS_CHECK(HasIssue(result.issues, IssueCode::RecordLengthTooSmall) ||
               HasIssue(result.issues, IssueCode::IntegerOverflow) ||
               HasIssue(result.issues, IssueCode::RecordBeyondTableEnd));
  }
  // Checked arithmetic primitives.
  {
    std::size_t out = 0;
    S3BS_CHECK(!CheckedMulSize(static_cast<std::size_t>(-1), 2, &out));
    S3BS_CHECK(!CheckedAddSize(static_cast<std::size_t>(-1), 1, &out));
    S3BS_CHECK(CheckedMulSize(3, 4, &out) && out == 12U);
  }
}

S3BS_TEST(wire_missing_terminator_and_tail_payload) {
  // Valid INFORMATION record but no terminator.
  {
    ScriptBuilder builder;
    builder.Information("no-terminator");
    std::vector<std::uint8_t> table = builder.Build(/*addTerminator=*/false);
    const DecodeResult result = DecodeTable(table);
    S3BS_CHECK(HasIssue(result.issues, IssueCode::MissingTerminator));
  }
  // Terminator followed by hidden bytes inside TableLength.
  {
    std::vector<std::uint8_t> table = WrapTable({kTerminateOpcode, 0xDE, 0xAD});
    const DecodeResult result = DecodeTable(table);
    S3BS_CHECK(result.table.has_terminator);
    S3BS_CHECK(HasIssue(result.issues,
                         IssueCode::TrailingBytesAfterTerminator));
  }
  // Clean empty script (header + terminator only) is structurally valid.
  {
    std::vector<std::uint8_t> table = WrapTable({kTerminateOpcode});
    const DecodeResult result = DecodeTable(table);
    S3BS_CHECK(result.ok);
    S3BS_CHECK_EQ(result.table.records.size(), 0U);
  }
}

S3BS_TEST(wire_unknown_and_unsupported_opcodes_rejected) {
  // Unknown private opcode 0x77.
  {
    std::vector<std::uint8_t> table =
        WrapTable({0x77, 0x02, kTerminateOpcode});
    const DecodeResult result = DecodeTable(table);
    S3BS_CHECK(HasIssue(result.issues, IssueCode::UnknownOpcode));
  }
  // 0xAA is the table magic but illegal as a record opcode.
  {
    std::vector<std::uint8_t> table =
        WrapTable({kTableOpcode, 0x02, kTerminateOpcode});
    const DecodeResult result = DecodeTable(table);
    S3BS_CHECK(HasIssue(result.issues, IssueCode::UnknownOpcode));
  }
  // Known standard opcode outside the supported set (STALL = 0x07) is
  // rejected fail-closed rather than silently skipped.
  {
    std::vector<std::uint8_t> table =
        WrapTable({static_cast<std::uint8_t>(Opcode::Stall), 0x04, 0x00, 0x00,
                   kTerminateOpcode});
    const DecodeResult result = DecodeTable(table);
    S3BS_CHECK(HasIssue(result.issues, IssueCode::UnsupportedOpcode));
  }
  // IO_POLL (0x0D) is a standard opcode but not in the supported set.
  {
    std::vector<std::uint8_t> table =
        WrapTable({static_cast<std::uint8_t>(Opcode::IoPoll), 0x02,
                   kTerminateOpcode});
    const DecodeResult result = DecodeTable(table);
    S3BS_CHECK(HasIssue(result.issues, IssueCode::UnsupportedOpcode));
  }
}

S3BS_TEST(wire_invalid_width_rejected) {
  std::vector<std::uint8_t> record(15, 0x00);
  record[0] = static_cast<std::uint8_t>(Opcode::MemWrite);
  record[1] = 15;
  record[2] = 0x05;  // EfiBootScriptWidthFifoUint8 / out of accepted range.
  std::vector<std::uint8_t> table = WrapTable(record);
  table.push_back(kTerminateOpcode);
  const DecodeResult result = DecodeTable(table);
  S3BS_CHECK(HasIssue(result.issues, IssueCode::InvalidWidth));
}

S3BS_TEST(wire_pci_address_packing_roundtrip) {
  const std::uint64_t packed = EncodePciAddress(2, 17, 3, 0x1A4);
  const PciAddress decoded = DecodePciAddress(packed);
  S3BS_CHECK_EQ(decoded.bus, 2U);
  S3BS_CHECK_EQ(decoded.device, 17U);
  S3BS_CHECK_EQ(decoded.function, 3U);
  S3BS_CHECK_EQ(decoded.reg, 0x01A4U);
  S3BS_CHECK_EQ(EncodePciAddress(decoded.bus, decoded.device,
                                 decoded.function, decoded.reg),
                packed);
}
