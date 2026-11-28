#include "test_helpers.h"

#include <array>

namespace rar5guard::test {

void PutU32Le(Bytes& out, std::uint32_t value) {
  for (int i = 0; i < 4; ++i) {
    out.push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFU));
  }
}

void PutVint(Bytes& out, std::uint64_t value) {
  do {
    std::uint8_t byte = static_cast<std::uint8_t>(value & 0x7FU);
    value >>= 7;
    if (value != 0) {
      byte |= 0x80U;
    }
    out.push_back(byte);
  } while (value != 0);
}

Bytes VintBytes(std::uint64_t value) {
  Bytes out;
  PutVint(out, value);
  return out;
}

Bytes LongVint11() {
  // Ten continuation bytes (0x80) followed by a terminating zero byte.
  return Bytes(11, 0x80U);
}

Bytes OverflowVint10() {
  Bytes out(9, 0x80U);
  out.push_back(0x02U);  // 10th byte > 1 overflows 64 bits.
  return out;
}

Bytes NonCanonicalVint() {
  // Value 0 encoded as 0x80 0x00 instead of a single 0x00.
  return {0x80U, 0x00U};
}

Bytes ExtraRecord(std::uint64_t type, const Bytes& payload) {
  Bytes out;
  PutVint(out, type);
  PutVint(out, payload.size());
  out.insert(out.end(), payload.begin(), payload.end());
  return out;
}

Bytes RedirRecord(std::uint64_t redir_type, std::uint64_t flags,
                  const std::string& target) {
  Bytes payload;
  PutVint(payload, redir_type);
  PutVint(payload, flags);
  PutVint(payload, target.size());
  payload.insert(payload.end(), target.begin(), target.end());
  return ExtraRecord(0x05, payload);
}

void AppendBlock(Bytes& archive, std::uint64_t header_type,
                 std::uint64_t header_flags, const Bytes& header_body,
                 const Bytes& data, std::uint64_t extra_area_size,
                 std::uint64_t data_size) {
  Bytes header;
  PutVint(header, header_type);
  PutVint(header, header_flags);
  if ((header_flags & 0x01U) != 0) {
    PutVint(header, extra_area_size);
  }
  if ((header_flags & 0x02U) != 0) {
    PutVint(header, data_size);
  }
  header.insert(header.end(), header_body.begin(), header_body.end());

  Bytes block;
  // HeaderSize counts only the bytes following the HeaderSize VINT itself.
  const Bytes size_vint = VintBytes(header.size());
  Bytes crc_region = size_vint;
  crc_region.insert(crc_region.end(), header.begin(), header.end());
  PutU32Le(block, Crc32(crc_region.data(), crc_region.size()));
  block.insert(block.end(), crc_region.begin(), crc_region.end());
  block.insert(block.end(), data.begin(), data.end());
  archive.insert(archive.end(), block.begin(), block.end());
}

void AppendFileBlock(Bytes& archive, const FileSpec& spec) {
  Bytes body;
  PutVint(body, spec.file_flags);
  PutVint(body, spec.unpacked_size);
  PutVint(body, 0x20U);  // Attributes.
  if (spec.set_crc_field && (spec.file_flags & 0x04U) != 0) {
    PutU32Le(body, spec.data_crc);
  }
  PutVint(body, spec.compression_info);
  PutVint(body, 1U);  // HostOS = Unix.
  PutVint(body, spec.name.size());
  body.insert(body.end(), spec.name.begin(), spec.name.end());

  std::uint64_t flags = 0;
  std::uint64_t extra_size = 0;
  if (!spec.extra.empty()) {
    flags |= 0x01;
    extra_size = spec.extra.size();
    body.insert(body.end(), spec.extra.begin(), spec.extra.end());
  }
  std::uint64_t data_size = 0;
  if (!spec.data.empty() || spec.unpacked_size != 0) {
    flags |= 0x02;
    data_size = spec.declared_data_size != 0
                    ? spec.declared_data_size
                    : spec.data.size();
  }
  AppendBlock(archive, 2, flags, body, spec.data, extra_size, data_size);
}

void AppendMainBlock(Bytes& archive) {
  Bytes body;
  PutVint(body, 0U);  // ArchiveFlags.
  AppendBlock(archive, 1, 0, body);
}

void AppendEndBlock(Bytes& archive) {
  Bytes body;
  PutVint(body, 0U);  // End flags.
  AppendBlock(archive, 5, 0, body);
}

Bytes ValidArchive(const std::string& name, const std::string& payload) {
  Bytes archive(std::begin(kRar5Signature), std::end(kRar5Signature));
  AppendMainBlock(archive);

  Bytes data(payload.begin(), payload.end());
  FileSpec spec;
  spec.name = name;
  spec.unpacked_size = data.size();
  spec.data = data;
  spec.data_crc = Crc32(data.data(), data.size());
  AppendFileBlock(archive, spec);
  AppendEndBlock(archive);
  return archive;
}

}  // namespace rar5guard::test
