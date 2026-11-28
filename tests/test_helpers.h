#ifndef RAR5GUARD_TEST_HELPERS_H
#define RAR5GUARD_TEST_HELPERS_H

#include <cstdint>
#include <string>
#include <vector>

#include "rar5guard/rar5_guard.h"

namespace rar5guard::test {

using Bytes = std::vector<std::uint8_t>;

void PutU32Le(Bytes& out, std::uint32_t value);
void PutVint(Bytes& out, std::uint64_t value);
Bytes VintBytes(std::uint64_t value);

// Non-canonical 11-byte VINT: ten continuation bytes plus a final byte.
Bytes LongVint11();
// Ten-byte VINT whose last byte carries bits beyond bit 63.
Bytes OverflowVint10();
// Two-byte encoding of a value that fits in one byte.
Bytes NonCanonicalVint();

struct FileSpec {
  std::string name;
  std::uint64_t unpacked_size = 0;
  std::uint64_t compression_info = 0;  // method 0 = stored
  std::uint64_t file_flags = 0x04;     // DataCRC32 present by default
  std::uint32_t data_crc = 0;
  Bytes data;
  Bytes extra;
  bool set_crc_field = true;
  // When > 0, overrides the DataSize advertised in the block header while
  // the actual appended bytes stay at data.size(). Used for truncation tests.
  std::uint64_t declared_data_size = 0;
};

// Extra area TLV record.
Bytes ExtraRecord(std::uint64_t type, const Bytes& payload);

// File System Redirection (type 0x05) extra record.
Bytes RedirRecord(std::uint64_t redir_type, std::uint64_t flags,
                  const std::string& target);

// Builds a full block (CRC + header + optional data) and appends it.
void AppendBlock(Bytes& archive, std::uint64_t header_type,
                 std::uint64_t header_flags, const Bytes& header_body,
                 const Bytes& data = {}, std::uint64_t extra_area_size = 0,
                 std::uint64_t data_size = 0);
void AppendFileBlock(Bytes& archive, const FileSpec& spec);
void AppendMainBlock(Bytes& archive);
void AppendEndBlock(Bytes& archive);

Bytes ValidArchive(const std::string& name = "hello.txt",
                   const std::string& payload = "rar5-stored-payload");

}  // namespace rar5guard::test

#endif  // RAR5GUARD_TEST_HELPERS_H
