#ifndef PEF_SECURITY_DETAIL_HPP
#define PEF_SECURITY_DETAIL_HPP

#include "pef_security/pef.hpp"

#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace pef {
namespace detail {

constexpr std::size_t kContainerHeaderSize = 40;
constexpr std::size_t kSectionHeaderSize = 28;
constexpr std::size_t kLoaderInfoHeaderSize = 56;
constexpr std::size_t kImportedLibrarySize = 24;
constexpr std::size_t kImportedSymbolSize = 4;
constexpr std::size_t kRelocHeaderSize = 12;

constexpr std::uint32_t kTag1Joy = 0x4A6F7921u;  // 'Joy!'
constexpr std::uint32_t kTag2Peff = 0x70656666u;  // 'peff'
constexpr std::uint32_t kArchPowerPC = 0x70777063u;  // 'pwpc'
constexpr std::uint32_t kArchM68K = 0x6D36386Bu;    // 'm68k'
constexpr std::uint32_t kFormatVersionOne = 1u;

// PIData opcodes (top 3 bits of the instruction byte).
constexpr std::uint8_t kPidataZero = 0;
constexpr std::uint8_t kPidataBlock = 1;
constexpr std::uint8_t kPidataRepeat = 2;        // repeatedBlock
constexpr std::uint8_t kPidataRepeatBlock = 3;   // interleaveRepeatBlockWithBlockCopy
constexpr std::uint8_t kPidataRepeatZero = 4;    // interleaveRepeatBlockWithZero

// Relocation dispatch table: high 7 bits of the first chunk index into this
// 128-entry masked opcode table (values are the kPEFReloc* enumerants from
// PEFBinaryFormat.h; 0xFF means undefined).
enum RelocOp : std::uint8_t {
    kRelocBySectDWithSkip = 0x00,
    kRelocBySectC = 0x20,
    kRelocBySectD = 0x21,
    kRelocTVector12 = 0x22,
    kRelocTVector8 = 0x23,
    kRelocVTable8 = 0x24,
    kRelocImportRun = 0x25,
    kRelocSmByImport = 0x30,
    kRelocSmSetSectC = 0x31,
    kRelocSmSetSectD = 0x32,
    kRelocSmBySection = 0x33,
    kRelocIncrPosition = 0x40,
    kRelocSmRepeat = 0x48,
    kRelocSetPosition = 0x50,
    kRelocLgByImport = 0x52,
    kRelocLgRepeat = 0x58,
    kRelocLgSetOrBySection = 0x5A,
    kRelocUndefined = 0xFF,
};

// Bounded big-endian reader over a byte span.  Every access is checked; a
// failed read leaves the value untouched and marks the reader failed so the
// caller can emit a precise truncation alert.
class BeReader {
public:
    BeReader(const std::uint8_t* base, std::size_t size)
        : base_(base), size_(size) {}

    bool ok() const noexcept { return !failed_; }
    std::size_t position() const noexcept { return pos_; }
    std::size_t size() const noexcept { return size_; }
    const std::uint8_t* data() const noexcept { return base_; }

    bool seek(std::size_t offset) {
        if (offset > size_) {
            failed_ = true;
            return false;
        }
        pos_ = offset;
        return true;
    }

    bool skip(std::size_t count) {
        return readBytes(nullptr, count);
    }

    bool readU8(std::uint8_t& out) {
        if (pos_ + 1 > size_) {
            failed_ = true;
            return false;
        }
        out = base_[pos_++];
        return true;
    }

    bool readU16(std::uint16_t& out) {
        if (pos_ + 2 > size_) {
            failed_ = true;
            return false;
        }
        out = static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(base_[pos_]) << 8) |
            static_cast<std::uint16_t>(base_[pos_ + 1]));
        pos_ += 2;
        return true;
    }

    bool readU32(std::uint32_t& out) {
        if (pos_ + 4 > size_) {
            failed_ = true;
            return false;
        }
        out = (static_cast<std::uint32_t>(base_[pos_]) << 24) |
              (static_cast<std::uint32_t>(base_[pos_ + 1]) << 16) |
              (static_cast<std::uint32_t>(base_[pos_ + 2]) << 8) |
              static_cast<std::uint32_t>(base_[pos_ + 3]);
        pos_ += 4;
        return true;
    }

    bool readS32(std::int32_t& out) {
        std::uint32_t raw = 0;
        if (!readU32(raw)) return false;
        std::memcpy(&out, &raw, sizeof(out));
        return true;
    }

    // Read exactly `count` bytes into `dst` (may be nullptr to skip).
    bool readBytes(std::uint8_t* dst, std::size_t count) {
        if (count > size_ - pos_) {
            failed_ = true;
            return false;
        }
        if (dst != nullptr) std::memcpy(dst, base_ + pos_, count);
        pos_ += count;
        return true;
    }

    const std::uint8_t* current() const noexcept { return base_ + pos_; }
    std::size_t remaining() const noexcept { return size_ - pos_; }

private:
    const std::uint8_t* base_;
    std::size_t size_;
    std::size_t pos_ = 0;
    bool failed_ = false;
};

inline std::uint32_t be32(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

inline std::uint16_t be16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) |
                                      static_cast<std::uint16_t>(p[1]));
}

inline std::string fourCcName(std::uint32_t fourcc) {
    char buf[5] = {
        static_cast<char>((fourcc >> 24) & 0xFFu),
        static_cast<char>((fourcc >> 16) & 0xFFu),
        static_cast<char>((fourcc >> 8) & 0xFFu),
        static_cast<char>(fourcc & 0xFFu),
        '\0',
    };
    return std::string(buf);
}

inline Alert makeAlert(AlertCode code, AlertSeverity severity,
                       std::string message,
                       std::uint32_t section = UINT32_MAX,
                       std::uint64_t offset = 0,
                       std::uint64_t detail = 0) {
    Alert alert;
    alert.code = code;
    alert.severity = severity;
    alert.message = std::move(message);
    alert.sectionIndex = section;
    alert.offset = offset;
    alert.detail = detail;
    return alert;
}

// Append a finding only when the same (code, section, offset) was not already
// recorded; keeps hostile streams from flooding the report.
inline void addAlert(std::vector<Alert>& alerts, Alert alert) {
    for (const Alert& existing : alerts) {
        if (existing.code == alert.code &&
            existing.sectionIndex == alert.sectionIndex &&
            existing.offset == alert.offset) {
            return;
        }
    }
    alerts.push_back(std::move(alert));
}

// Variable-length 7-bit big-endian count used by PIData arguments
// (PEFBinaryFormat.h: high bit set on every byte except the last).
// Returns false (and sets overflow) when the sequence is truncated, too long,
// or the value would exceed 64 bits.
inline bool readVCount(BeReader& reader, std::uint64_t& value,
                       std::size_t& bytesConsumed) {
    value = 0;
    bytesConsumed = 0;
    for (int i = 0; i < 10; ++i) {
        std::uint8_t byte = 0;
        if (!reader.readU8(byte)) return false;
        ++bytesConsumed;
        if (value > (std::numeric_limits<std::uint64_t>::max() >> 7)) {
            return false;
        }
        value = (value << 7) | static_cast<std::uint64_t>(byte & 0x7Fu);
        if ((byte & 0x80u) == 0) return true;
    }
    return false;  // Unterminated / absurdly long encoding.
}

}  // namespace detail
}  // namespace pef

#endif  // PEF_SECURITY_DETAIL_HPP
