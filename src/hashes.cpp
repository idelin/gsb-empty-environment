#include "oat_audit/oat_audit.hpp"

#include "internal.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace oat_audit {
namespace {

constexpr std::uint32_t kAdlerModulus = 65521U;
constexpr std::size_t kAdlerChunk = 5552U;

std::uint32_t RotateLeft(std::uint32_t value, unsigned int count) noexcept {
  return static_cast<std::uint32_t>((value << count) |
                                    (value >> (32U - count)));
}

void Sha1Block(const std::uint8_t* block, std::array<std::uint32_t, 5>& state) {
  std::array<std::uint32_t, 80> words{};
  for (std::size_t i = 0; i < 16U; ++i) {
    const std::size_t p = i * 4U;
    words[i] = (static_cast<std::uint32_t>(block[p]) << 24U) |
               (static_cast<std::uint32_t>(block[p + 1U]) << 16U) |
               (static_cast<std::uint32_t>(block[p + 2U]) << 8U) |
               static_cast<std::uint32_t>(block[p + 3U]);
  }
  for (std::size_t i = 16U; i < words.size(); ++i) {
    words[i] = RotateLeft(words[i - 3U] ^ words[i - 8U] ^ words[i - 14U] ^
                              words[i - 16U],
                          1U);
  }

  std::uint32_t a = state[0];
  std::uint32_t b = state[1];
  std::uint32_t c = state[2];
  std::uint32_t d = state[3];
  std::uint32_t e = state[4];
  for (std::size_t i = 0; i < words.size(); ++i) {
    std::uint32_t function = 0;
    std::uint32_t constant = 0;
    if (i < 20U) {
      function = (b & c) | ((~b) & d);
      constant = 0x5a827999U;
    } else if (i < 40U) {
      function = b ^ c ^ d;
      constant = 0x6ed9eba1U;
    } else if (i < 60U) {
      function = (b & c) | (b & d) | (c & d);
      constant = 0x8f1bbcdcU;
    } else {
      function = b ^ c ^ d;
      constant = 0xca62c1d6U;
    }
    const std::uint32_t temporary =
        RotateLeft(a, 5U) + function + e + constant + words[i];
    e = d;
    d = c;
    c = RotateLeft(b, 30U);
    b = a;
    a = temporary;
  }

  state[0] += a;
  state[1] += b;
  state[2] += c;
  state[3] += d;
  state[4] += e;
}

}  // namespace

std::uint32_t Adler32(const std::uint8_t* data, std::size_t size) noexcept {
  internal::Adler32State state;
  state.Update(data, size);
  return state.value();
}

void internal::Adler32State::Update(const std::uint8_t* data,
                                    std::size_t size) noexcept {
  std::uint64_t a = a_;
  std::uint64_t b = b_;
  std::size_t remaining = size;
  while (remaining != 0U) {
    const std::size_t chunk = std::min(remaining, kAdlerChunk);
    for (std::size_t i = 0; i < chunk; ++i) {
      a += data[i];
      b += a;
    }
    a %= kAdlerModulus;
    b %= kAdlerModulus;
    data += chunk;
    remaining -= chunk;
  }
  a_ = static_cast<std::uint32_t>(a);
  b_ = static_cast<std::uint32_t>(b);
}

std::uint32_t internal::Adler32State::value() const noexcept {
  return (b_ << 16U) | a_;
}

Sha1Digest Sha1(const std::uint8_t* data, std::size_t size) noexcept {
  std::array<std::uint32_t, 5> state{0x67452301U, 0xefcdab89U, 0x98badcfeU,
                                     0x10325476U, 0xc3d2e1f0U};

  std::size_t offset = 0;
  while (size - offset >= 64U) {
    Sha1Block(data + offset, state);
    offset += 64U;
  }

  const std::size_t remainder = size - offset;
  std::array<std::uint8_t, 128> tail{};
  if (remainder != 0U) {
    std::copy(data + offset, data + size, tail.begin());
  }
  tail[remainder] = 0x80U;
  const std::size_t tail_size = remainder < 56U ? 64U : 128U;
  const std::uint64_t bit_length =
      static_cast<std::uint64_t>(size) * static_cast<std::uint64_t>(8U);
  for (std::size_t i = 0; i < 8U; ++i) {
    const unsigned int shift = static_cast<unsigned int>((7U - i) * 8U);
    tail[tail_size - 8U + i] =
        static_cast<std::uint8_t>((bit_length >> shift) & 0xffU);
  }
  Sha1Block(tail.data(), state);
  if (tail_size == 128U) {
    Sha1Block(tail.data() + 64U, state);
  }

  Sha1Digest digest;
  for (std::size_t i = 0; i < state.size(); ++i) {
    const std::size_t p = i * 4U;
    digest.bytes[p] = static_cast<std::uint8_t>(state[i] >> 24U);
    digest.bytes[p + 1U] = static_cast<std::uint8_t>(state[i] >> 16U);
    digest.bytes[p + 2U] = static_cast<std::uint8_t>(state[i] >> 8U);
    digest.bytes[p + 3U] = static_cast<std::uint8_t>(state[i]);
  }
  return digest;
}

std::string Sha1Digest::Hex() const {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string result;
  result.reserve(bytes.size() * 2U);
  for (const std::uint8_t value : bytes) {
    result.push_back(kHex[static_cast<std::size_t>(value >> 4U)]);
    result.push_back(kHex[static_cast<std::size_t>(value & 0x0fU)]);
  }
  return result;
}

const char* ErrorCodeName(ErrorCode code) noexcept {
  switch (code) {
    case ErrorCode::kInvalidElfHeader:
      return "invalid_elf_header";
    case ErrorCode::kInvalidElfLayout:
      return "invalid_elf_layout";
    case ErrorCode::kMissingElfSymbol:
      return "missing_elf_symbol";
    case ErrorCode::kInvalidElfSymbol:
      return "invalid_elf_symbol";
    case ErrorCode::kInvalidSectionPermissions:
      return "invalid_section_permissions";
    case ErrorCode::kInvalidSymbolOrder:
      return "invalid_symbol_order";
    case ErrorCode::kInvalidOatHeader:
      return "invalid_oat_header";
    case ErrorCode::kUnsupportedOatVersion:
      return "unsupported_oat_version";
    case ErrorCode::kOatChecksumMismatch:
      return "oat_checksum_mismatch";
    case ErrorCode::kInvalidInstructionSet:
      return "invalid_instruction_set";
    case ErrorCode::kInvalidDexFileCount:
      return "invalid_dex_file_count";
    case ErrorCode::kInvalidOatDexFilesOffset:
      return "invalid_oat_dex_files_offset";
    case ErrorCode::kInvalidExecutableOffset:
      return "invalid_executable_offset";
    case ErrorCode::kInvalidKeyValueStore:
      return "invalid_key_value_store";
    case ErrorCode::kDuplicateKey:
      return "duplicate_key";
    case ErrorCode::kRejectedCompilerFilter:
      return "rejected_compiler_filter";
    case ErrorCode::kInvalidDexLocation:
      return "invalid_dex_location";
    case ErrorCode::kInvalidDexRange:
      return "invalid_dex_range";
    case ErrorCode::kOverlappingDexFiles:
      return "overlapping_dex_files";
    case ErrorCode::kInvalidDexHeader:
      return "invalid_dex_header";
    case ErrorCode::kDexAdler32Mismatch:
      return "dex_adler32_mismatch";
    case ErrorCode::kDexSha1Mismatch:
      return "dex_sha1_mismatch";
    case ErrorCode::kInvalidClassOffsets:
      return "invalid_class_offsets";
    case ErrorCode::kInvalidClassStatus:
      return "invalid_class_status";
    case ErrorCode::kInvalidClassType:
      return "invalid_class_type";
    case ErrorCode::kInvalidClassBitmap:
      return "invalid_class_bitmap";
    case ErrorCode::kInvalidCodeOffset:
      return "invalid_code_offset";
    case ErrorCode::kInvalidCodeAlignment:
      return "invalid_code_alignment";
    case ErrorCode::kClassRangeOverlap:
      return "class_range_overlap";
    case ErrorCode::kIoError:
      return "io_error";
  }
  return "unknown";
}

std::string internal::AsciiRange(const BinaryReader& reader,
                                 std::uint64_t offset,
                                 std::uint64_t length) {
  std::string result;
  if (!reader.Contains(offset, length)) {
    return result;
  }
  result.reserve(static_cast<std::size_t>(length));
  for (std::uint64_t i = 0; i < length; ++i) {
    result.push_back(
        static_cast<char>(reader.U8(offset + i)));
  }
  return result;
}

bool internal::IsAsciiByte(std::uint8_t value) noexcept {
  return value >= 0x20U && value <= 0x7eU;
}

}  // namespace oat_audit
