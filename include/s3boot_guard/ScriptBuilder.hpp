#pragma once

#include "s3boot_guard/WireFormat.hpp"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace s3bs {

// Convenience encoder for well-formed S3 boot script tables.  The library
// itself only decodes/verifies; hosts and tests use this builder to produce
// canonical little-endian streams matching the documented wire format.
class ScriptBuilder {
 public:
  struct Layout {
    std::vector<std::size_t> record_offsets;
    std::size_t terminator_offset = 0;
  };

  ScriptBuilder& Information(std::string_view text) {
    const std::size_t payloadLen = text.size();
    std::vector<std::uint8_t> record;
    record.reserve(kInformationFixedSize + payloadLen);
    PushU8(record, static_cast<std::uint8_t>(Opcode::Information));
    const std::size_t total = kInformationFixedSize + payloadLen;
    PushU8(record, static_cast<std::uint8_t>(total));
    PushU32(record, static_cast<std::uint32_t>(payloadLen));
    record.insert(record.end(),
                  reinterpret_cast<const std::uint8_t*>(text.data()),
                  reinterpret_cast<const std::uint8_t*>(text.data()) +
                      payloadLen);
    AppendRecord(std::move(record));
    return *this;
  }

  // Single-value write (Count == 1).
  ScriptBuilder& IoWriteValue(Width width, std::uint64_t port,
                              std::uint64_t value) {
    return WriteValue(Opcode::IoWrite, width, port, value);
  }
  ScriptBuilder& MemWriteValue(Width width, std::uint64_t address,
                               std::uint64_t value) {
    return WriteValue(Opcode::MemWrite, width, address, value);
  }
  ScriptBuilder& PciWriteValue(std::uint8_t bus, std::uint8_t device,
                               std::uint8_t function, std::uint16_t reg,
                               Width width, std::uint64_t value) {
    return WriteValue(Opcode::PciConfigWrite, width,
                      EncodePciAddress(bus, device, function, reg), value);
  }

  // Multi-element contiguous write; values are encoded width-sized LE.
  ScriptBuilder& IoWriteArray(Width width, std::uint64_t port,
                              const std::vector<std::uint64_t>& values) {
    return WriteArray(Opcode::IoWrite, width, port, values);
  }
  ScriptBuilder& MemWriteArray(Width width, std::uint64_t address,
                              const std::vector<std::uint64_t>& values) {
    return WriteArray(Opcode::MemWrite, width, address, values);
  }
  ScriptBuilder& PciWriteArray(std::uint8_t bus, std::uint8_t device,
                               std::uint8_t function, std::uint16_t reg,
                               Width width,
                               const std::vector<std::uint64_t>& values) {
    return WriteArray(Opcode::PciConfigWrite, width,
                      EncodePciAddress(bus, device, function, reg), values);
  }

  // Raw-bytes write with explicit Count and payload (payload size must be
  // Count * WidthBytes for a canonical record).
  ScriptBuilder& WriteRaw(Opcode opcode, Width width, std::uint64_t address,
                          std::uint32_t count,
                          const std::vector<std::uint8_t>& payload) {
    std::vector<std::uint8_t> record;
    record.reserve(kWriteFixedSize + payload.size());
    PushU8(record, static_cast<std::uint8_t>(opcode));
    PushU8(record, static_cast<std::uint8_t>(kWriteFixedSize + payload.size()));
    PushU8(record, static_cast<std::uint8_t>(width));
    PushU64(record, address);
    PushU32(record, count);
    record.insert(record.end(), payload.begin(), payload.end());
    AppendRecord(std::move(record));
    return *this;
  }

  ScriptBuilder& IoReadWrite(Width width, std::uint64_t port,
                             std::uint64_t data, std::uint64_t mask) {
    return ReadWrite(Opcode::IoReadWrite, width, port, data, mask);
  }
  ScriptBuilder& MemReadWrite(Width width, std::uint64_t address,
                              std::uint64_t data, std::uint64_t mask) {
    return ReadWrite(Opcode::MemReadWrite, width, address, data, mask);
  }
  ScriptBuilder& PciReadWrite(std::uint8_t bus, std::uint8_t device,
                              std::uint8_t function, std::uint16_t reg,
                              Width width, std::uint64_t data,
                              std::uint64_t mask) {
    return ReadWrite(Opcode::PciConfigReadWrite, width,
                     EncodePciAddress(bus, device, function, reg), data, mask);
  }

  // MEM_POLL with wire order: fixed prefix, BitMask[width], BitValue[width].
  ScriptBuilder& MemPoll(Width width, std::uint64_t address,
                         std::uint64_t bitValue, std::uint64_t bitMask,
                         std::uint64_t delayUs, std::uint64_t loopTimes) {
    const std::size_t wb = WidthBytes(width);
    std::vector<std::uint8_t> record;
    record.reserve(kMemPollFixedSize + 2 * wb);
    PushU8(record, static_cast<std::uint8_t>(Opcode::MemPoll));
    PushU8(record, static_cast<std::uint8_t>(kMemPollFixedSize + 2 * wb));
    PushU8(record, static_cast<std::uint8_t>(width));
    PushU64(record, address);
    PushU64(record, delayUs);
    PushU64(record, loopTimes);
    const std::size_t maskPos = record.size();
    record.resize(maskPos + wb);
    LeWriteWidth(record.data() + maskPos, wb, bitMask);
    const std::size_t valuePos = record.size();
    record.resize(valuePos + wb);
    LeWriteWidth(record.data() + valuePos, wb, bitValue);
    AppendRecord(std::move(record));
    return *this;
  }

  ScriptBuilder& Dispatch(std::uint64_t entryPoint) {
    std::vector<std::uint8_t> record;
    record.reserve(kDispatchRecordSize);
    PushU8(record, static_cast<std::uint8_t>(Opcode::Dispatch));
    PushU8(record, static_cast<std::uint8_t>(kDispatchRecordSize));
    PushU64(record, entryPoint);
    AppendRecord(std::move(record));
    return *this;
  }

  ScriptBuilder& Dispatch2(std::uint64_t entryPoint, std::uint64_t context) {
    std::vector<std::uint8_t> record;
    record.reserve(kDispatch2RecordSize);
    PushU8(record, static_cast<std::uint8_t>(Opcode::Dispatch2));
    PushU8(record, static_cast<std::uint8_t>(kDispatch2RecordSize));
    PushU64(record, entryPoint);
    PushU64(record, context);
    AppendRecord(std::move(record));
    return *this;
  }

  // Append a fully-formed raw record (must include its OpCode/Length bytes).
  ScriptBuilder& AppendRaw(std::vector<std::uint8_t> record) {
    AppendRecord(std::move(record));
    return *this;
  }

  // Build the complete table.  When addTerminator is true the canonical
  // 0xFF byte is appended and TableLength is patched in the header.
  std::vector<std::uint8_t> Build(bool addTerminator = true) const {
    std::vector<std::uint8_t> table;
    table.reserve(kHeaderSize + body_.size() + (addTerminator ? 1 : 0));
    table.push_back(kTableOpcode);
    table.push_back(kTableHeaderLength);
    PushU16(table, kTableVersion);
    PushU32(table, 0);  // TableLength patched below.
    table.insert(table.end(), body_.begin(), body_.end());
    if (addTerminator) {
      table.push_back(kTerminateOpcode);
    }
    LeWriteU32(table.data() + 4, static_cast<std::uint32_t>(table.size()));
    return table;
  }

  const Layout& GetLayout() const noexcept { return layout_; }

  // Offset of the 0xFF terminator in a table built with addTerminator=true.
  std::size_t TerminatorOffset() const noexcept {
    return kHeaderSize + body_.size();
  }

  std::size_t BodySize() const noexcept { return body_.size(); }

 private:
  void AppendRecord(std::vector<std::uint8_t> record) {
    layout_.record_offsets.push_back(kHeaderSize + body_.size());
    body_.insert(body_.end(), record.begin(), record.end());
  }

  static void PushU8(std::vector<std::uint8_t>& out, std::uint8_t value) {
    out.push_back(value);
  }
  static void PushU16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    std::uint8_t bytes[2];
    LeWriteU16(bytes, value);
    out.insert(out.end(), bytes, bytes + 2);
  }
  static void PushU32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    std::uint8_t bytes[4];
    LeWriteU32(bytes, value);
    out.insert(out.end(), bytes, bytes + 4);
  }
  static void PushU64(std::vector<std::uint8_t>& out, std::uint64_t value) {
    std::uint8_t bytes[8];
    LeWriteU64(bytes, value);
    out.insert(out.end(), bytes, bytes + 8);
  }

  ScriptBuilder& WriteValue(Opcode opcode, Width width, std::uint64_t address,
                            std::uint64_t value) {
    const std::size_t wb = WidthBytes(width);
    std::vector<std::uint8_t> payload(wb);
    LeWriteWidth(payload.data(), wb, value);
    return WriteRaw(opcode, width, address, 1, payload);
  }

  ScriptBuilder& WriteArray(Opcode opcode, Width width,
                            std::uint64_t address,
                            const std::vector<std::uint64_t>& values) {
    const std::size_t wb = WidthBytes(width);
    std::vector<std::uint8_t> payload;
    payload.reserve(values.size() * wb);
    for (std::uint64_t value : values) {
      const std::size_t pos = payload.size();
      payload.resize(pos + wb);
      LeWriteWidth(payload.data() + pos, wb, value);
    }
    return WriteRaw(opcode, width, address,
                    static_cast<std::uint32_t>(values.size()), payload);
  }

  ScriptBuilder& ReadWrite(Opcode opcode, Width width, std::uint64_t address,
                           std::uint64_t data, std::uint64_t mask) {
    const std::size_t wb = WidthBytes(width);
    std::vector<std::uint8_t> record;
    record.reserve(kReadWriteFixedSize + 2 * wb);
    PushU8(record, static_cast<std::uint8_t>(opcode));
    PushU8(record,
           static_cast<std::uint8_t>(kReadWriteFixedSize + 2 * wb));
    PushU8(record, static_cast<std::uint8_t>(width));
    PushU64(record, address);
    const std::size_t dataPos = record.size();
    record.resize(dataPos + wb);
    LeWriteWidth(record.data() + dataPos, wb, data);
    const std::size_t maskPos = record.size();
    record.resize(maskPos + wb);
    LeWriteWidth(record.data() + maskPos, wb, mask);
    AppendRecord(std::move(record));
    return *this;
  }

  std::vector<std::uint8_t> body_;
  Layout layout_;
};

}  // namespace s3bs
