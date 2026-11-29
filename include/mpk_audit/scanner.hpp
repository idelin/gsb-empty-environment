#ifndef MPK_AUDIT_SCANNER_HPP
#define MPK_AUDIT_SCANNER_HPP

#include <cstddef>
#include <vector>

#include "types.hpp"

namespace mpk_audit {

// The instructions that can alter or overwrite the PKRU state.
enum class SensitiveOpType {
  kWrpkru = 0,   // 0F 01 EF
  kXrstor = 1,   // 0F AE /5
  kXrstors = 2,  // 0F C7 /3
};

struct SensitiveInstruction {
  SensitiveOpType type = SensitiveOpType::kWrpkru;
  u64 virtual_address = 0; // Address of the first (prefix) byte.
  u64 core_address = 0;    // Address of the opcode byte (0F).
  std::size_t length = 0;  // Prefix run + fixed opcode/ModRM byte count.
  unsigned prefix_length = 0;
  bool inside_gate = false; // Whitelisted by a controlled switch gate.
};

// Supplies executable bytes by virtual address for cross-page scanning.
class IByteSource {
public:
  virtual ~IByteSource() = default;

  // Returns false when the byte is not mapped; the scanner treats it as a gap.
  virtual bool readByte(u64 virtual_address, u8& value) const = 0;
};

inline bool isLegacyPrefix(u8 byte) noexcept {
  switch (byte) {
  case 0xF0: // LOCK
  case 0xF2: // REPNE/BND
  case 0xF3: // REP/REPE
  case 0x2E: // CS
  case 0x36: // SS
  case 0x3E: // DS
  case 0x26: // ES
  case 0x64: // FS
  case 0x65: // GS
  case 0x66: // Operand-size override
  case 0x67: // Address-size override
    return true;
  default:
    return false;
  }
}

inline bool isRexPrefix(u8 byte) noexcept {
  return (byte & 0xF0U) == 0x40U;
}

namespace detail {

// Matches a fixed opcode/ModRM sequence beginning at buffer[offset].
// Returns the operation and total core length, or length zero on no match.
inline SensitiveOpType matchCore(const u8* buffer, std::size_t size,
                                 std::size_t offset,
                                 std::size_t& core_length) noexcept {
  core_length = 0;
  if (offset >= size || buffer[offset] != 0x0FU) {
    return SensitiveOpType::kWrpkru;
  }

  // WRPKRU: 0F 01 EF (three fixed bytes).
  if (offset + 3U <= size && buffer[offset + 1U] == 0x01U &&
      buffer[offset + 2U] == 0xEFU) {
    core_length = 3U;
    return SensitiveOpType::kWrpkru;
  }

  // XRSTOR: 0F AE /5 -> ModRM reg field equals 5.
  if (offset + 3U <= size && buffer[offset + 1U] == 0xAEU &&
      ((buffer[offset + 2U] >> 3U) & 0x07U) == 0x05U) {
    core_length = 3U;
    return SensitiveOpType::kXrstor;
  }

  // XRSTORS: 0F C7 /3 -> ModRM reg field equals 3.
  if (offset + 3U <= size && buffer[offset + 1U] == 0xC7U &&
      ((buffer[offset + 2U] >> 3U) & 0x07U) == 0x03U) {
    core_length = 3U;
    return SensitiveOpType::kXrstors;
  }

  return SensitiveOpType::kWrpkru;
}

inline bool inAnyGate(u64 address,
                      const std::vector<AddressRange>& gates) noexcept {
  for (const AddressRange& range : gates) {
    if (range.contains(address)) {
      return true;
    }
  }
  return false;
}

} // namespace detail

// Scans a contiguous byte buffer. base_address is the virtual address of
// buffer[0]; gates whitelist switch-gate ranges. Every byte offset is a
// candidate so overlapping/immediate-embedded encodings are all reported.
inline std::vector<SensitiveInstruction>
scanBuffer(const u8* buffer, std::size_t size, u64 base_address,
           const std::vector<AddressRange>& gates = {}) {
  std::vector<SensitiveInstruction> findings;

  for (std::size_t offset = 0; offset + 3U <= size; ++offset) {
    std::size_t core_length = 0;
    const SensitiveOpType type =
        detail::matchCore(buffer, size, offset, core_length);
    if (core_length == 0U) {
      continue;
    }

    // Walk backwards over a legal prefix run. Architecturally a REX prefix,
    // if present, must be the byte immediately before the opcode and follows
    // the run of legacy prefixes; reject any other byte in between.
    unsigned prefix_length = 0;
    std::size_t cursor = offset;
    if (cursor > 0U && isRexPrefix(buffer[cursor - 1U])) {
      --cursor;
      ++prefix_length;
    }
    while (cursor > 0U && isLegacyPrefix(buffer[cursor - 1U])) {
      --cursor;
      ++prefix_length;
    }

    SensitiveInstruction instruction;
    instruction.type = type;
    instruction.core_address = base_address + offset;
    instruction.virtual_address = base_address + cursor;
    instruction.prefix_length = prefix_length;
    instruction.length = prefix_length + core_length;
    instruction.inside_gate =
        detail::inAnyGate(instruction.virtual_address, gates);
    findings.push_back(instruction);
  }

  return findings;
}

// Scans a virtual range through a byte source. Gaps simply break a run, which
// lets a sequence split across a page boundary still be detected when the
// adjacent bytes are mapped contiguously.
inline std::vector<SensitiveInstruction>
scanVirtual(const IByteSource& source, u64 start, u64 end,
            const std::vector<AddressRange>& gates = {}) {
  std::vector<u8> bytes;
  u64 run_start = start;
  u64 address = start;
  std::vector<SensitiveInstruction> all;

  auto flush = [&]() {
    if (bytes.size() >= 3U) {
      auto found = scanBuffer(bytes.data(), bytes.size(), run_start, gates);
      all.insert(all.end(), found.begin(), found.end());
    }
    bytes.clear();
  };

  while (address < end) {
    u8 value = 0;
    if (source.readByte(address, value)) {
      if (bytes.empty()) {
        run_start = address;
      }
      bytes.push_back(value);
    } else {
      flush();
    }
    ++address;
  }
  flush();
  return all;
}

} // namespace mpk_audit

#endif // MPK_AUDIT_SCANNER_HPP
