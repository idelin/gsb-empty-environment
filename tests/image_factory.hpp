#pragma once

#include "hab_audit/hab_audit.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace habaudit_test {

constexpr std::uint32_t kPhysicalBase = 0x80000000u;
constexpr std::size_t kImageSize = 1024;
constexpr std::size_t kIvtOffset = 0;
constexpr std::size_t kBootDataOffset = 32;
constexpr std::size_t kDcdOffset = 44;

struct FixtureConfig {
  bool closed_lifecycle = false;
  bool include_unlock = false;
  bool include_ocotp_write = false;
  bool inject_coverage_gap = false;
  bool corrupt_signature = false;
  bool dcd_misaligned = false;
  std::uint8_t selected_srk_index = 0;
};

struct BuiltImage {
  std::vector<std::uint8_t> image;
  std::array<std::uint8_t, 32> srk_hash{};
  std::size_t coverage_gap_offset = 0;
  std::size_t coverage_gap_length = 0;
};

inline void put_be16(std::vector<std::uint8_t>& buffer, std::size_t offset,
                     std::uint16_t value) {
  buffer[offset] = static_cast<std::uint8_t>(value >> 8);
  buffer[offset + 1] = static_cast<std::uint8_t>(value & 0xffu);
}

inline void put_be32(std::vector<std::uint8_t>& buffer, std::size_t offset,
                     std::uint32_t value) {
  buffer[offset] = static_cast<std::uint8_t>(value >> 24);
  buffer[offset + 1] = static_cast<std::uint8_t>(value >> 16);
  buffer[offset + 2] = static_cast<std::uint8_t>(value >> 8);
  buffer[offset + 3] = static_cast<std::uint8_t>(value & 0xffu);
}

inline void put_le32(std::vector<std::uint8_t>& buffer, std::size_t offset,
                     std::uint32_t value) {
  buffer[offset] = static_cast<std::uint8_t>(value & 0xffu);
  buffer[offset + 1] = static_cast<std::uint8_t>(value >> 8);
  buffer[offset + 2] = static_cast<std::uint8_t>(value >> 16);
  buffer[offset + 3] = static_cast<std::uint8_t>(value >> 24);
}

inline void append_be16(std::vector<std::uint8_t>& buffer,
                       std::uint16_t value) {
  buffer.push_back(static_cast<std::uint8_t>(value >> 8));
  buffer.push_back(static_cast<std::uint8_t>(value & 0xffu));
}

inline void append_be32(std::vector<std::uint8_t>& buffer,
                       std::uint32_t value) {
  buffer.push_back(static_cast<std::uint8_t>(value >> 24));
  buffer.push_back(static_cast<std::uint8_t>(value >> 16));
  buffer.push_back(static_cast<std::uint8_t>(value >> 8));
  buffer.push_back(static_cast<std::uint8_t>(value & 0xffu));
}

inline void append_big_endian_bytes(std::vector<std::uint8_t>& buffer,
                                    std::uint64_t value,
                                    std::uint8_t width) {
  for (int index = width - 1; index >= 0; --index) {
    buffer.push_back(
        static_cast<std::uint8_t>((value >> (8 * index)) & 0xffu));
  }
}

inline std::vector<std::uint8_t> make_tlv(
    std::uint8_t tag, const std::vector<std::uint8_t>& payload,
    std::uint8_t version = 0x40) {
  std::vector<std::uint8_t> result;
  result.reserve(4 + payload.size());
  result.push_back(tag);
  append_be16(result, static_cast<std::uint16_t>(4 + payload.size()));
  result.push_back(version);
  result.insert(result.end(), payload.begin(), payload.end());
  return result;
}

inline std::vector<std::uint8_t> make_dcd_command(
    std::uint8_t tag, std::uint8_t parameter,
    const std::vector<std::uint8_t>& body) {
  std::vector<std::uint8_t> result;
  result.reserve(4 + body.size());
  result.push_back(tag);
  append_be16(result, static_cast<std::uint16_t>(3 + 1 + body.size()));
  result.push_back(parameter);
  result.insert(result.end(), body.begin(), body.end());
  return result;
}

inline std::vector<std::uint8_t> make_dcd_write(std::uint32_t address,
                                                std::uint8_t width,
                                                std::uint32_t value) {
  std::vector<std::uint8_t> body;
  append_be32(body, address);
  append_be32(body, value);
  return make_dcd_command(habaudit::DCD_WRITE_TAG, width, body);
}

inline std::vector<std::uint8_t> make_dcd_check(std::uint32_t address,
                                                std::uint8_t width,
                                                std::uint32_t mask,
                                                std::uint32_t expected,
                                                std::uint8_t count) {
  std::vector<std::uint8_t> body;
  append_be32(body, address);
  append_be32(body, mask);
  append_be32(body, expected);
  body.push_back(count);
  return make_dcd_command(habaudit::DCD_CHECK_TAG, width, body);
}

struct BlockSpec {
  std::uint32_t physical_address;
  std::uint32_t length;
  std::size_t file_offset;
};

inline BuiltImage build_fixture(const FixtureConfig& config) {
  std::vector<std::uint8_t> dcd_commands;
  const auto append_bytes = [](std::vector<std::uint8_t>& destination,
                               const std::vector<std::uint8_t>& source) {
    destination.insert(destination.end(), source.begin(), source.end());
  };

  append_bytes(dcd_commands,
               make_dcd_write(config.dcd_misaligned ? 0x020E0005u
                                                    : 0x020E0004u,
                              4, 0x000010B0u));
  append_bytes(dcd_commands,
               make_dcd_command(habaudit::DCD_NOP_TAG, 0, {}));
  append_bytes(dcd_commands,
               make_dcd_check(0x020E0000u, 4, 0x00000001u, 0x00000001u, 1));
  if (config.include_ocotp_write) {
    append_bytes(dcd_commands,
                 make_dcd_write(0x021BC000u, 4, 0xDEADBEEFu));
  }

  std::vector<std::uint8_t> dcd;
  dcd.push_back(habaudit::DCD_TAG);
  append_be16(dcd, static_cast<std::uint16_t>(4 + dcd_commands.size()));
  dcd.push_back(0x41);
  append_bytes(dcd, dcd_commands);

  const std::size_t dcd_end = kDcdOffset + dcd.size();
  const std::size_t payload_offset = dcd_end;
  constexpr std::size_t payload_size = 128;
  const std::size_t csf_offset = payload_offset + payload_size;
  const std::size_t srk_offset = (csf_offset + 256 + 511) & ~std::size_t(511);
  const std::size_t certificate_offset = srk_offset + 128;
  const std::size_t csf_signature_offset = certificate_offset + 64;

  std::vector<std::uint8_t> image(kImageSize, 0);

  image[0] = habaudit::IVT_TAG;
  put_be16(image, 1, habaudit::IVT_HEADER_LENGTH);
  image[3] = 0x43;
  put_le32(image, 4, kPhysicalBase + static_cast<std::uint32_t>(payload_offset));
  put_le32(image, 12, kPhysicalBase + kDcdOffset);
  put_le32(image, 16, kPhysicalBase + kBootDataOffset);
  put_le32(image, 20, kPhysicalBase);
  put_le32(image, 24, kPhysicalBase + static_cast<std::uint32_t>(csf_offset));

  put_le32(image, kBootDataOffset, kPhysicalBase);
  put_le32(image, kBootDataOffset + 4, static_cast<std::uint32_t>(kImageSize));
  put_le32(image, kBootDataOffset + 8, 0);

  std::memcpy(image.data() + kDcdOffset, dcd.data(), dcd.size());
  for (std::size_t index = 0; index < payload_size; ++index) {
    image[payload_offset + index] =
        static_cast<std::uint8_t>(0x40 + (index & 0x3f));
  }

  std::size_t gap_offset = 0;
  std::size_t gap_length = 0;
  std::vector<BlockSpec> blocks;

  if (!config.inject_coverage_gap) {
    blocks.push_back(
        BlockSpec{kPhysicalBase, static_cast<std::uint32_t>(payload_offset), 0});
    blocks.push_back(BlockSpec{
        kPhysicalBase + static_cast<std::uint32_t>(payload_offset),
        static_cast<std::uint32_t>(payload_size), payload_offset});
  } else {
    gap_offset = payload_offset + 32;
    gap_length = 16;
    const std::size_t gap_end = gap_offset + gap_length;
    const char marker[17] = "HAB-GAP-INJECT-0";
    std::memcpy(image.data() + gap_offset, marker, gap_length);
    blocks.push_back(BlockSpec{
        kPhysicalBase, static_cast<std::uint32_t>(gap_offset), 0});
    blocks.push_back(BlockSpec{
        kPhysicalBase + static_cast<std::uint32_t>(gap_end),
        static_cast<std::uint32_t>(csf_offset - gap_end), gap_end});
  }

  std::vector<std::uint8_t> signed_material;
  for (const BlockSpec& block : blocks) {
    signed_material.insert(
        signed_material.end(), image.begin() + block.file_offset,
        image.begin() + block.file_offset + block.length);
  }
  std::array<std::uint8_t, 32> signature = habaudit::sha256(signed_material);
  if (config.corrupt_signature) {
    signature[0] ^= 0xffu;
  }

  std::vector<std::uint8_t> srk_table(128);
  for (std::size_t index = 0; index < srk_table.size(); ++index) {
    srk_table[index] = static_cast<std::uint8_t>((index * 37u + 11u) & 0xffu);
  }
  const std::array<std::uint8_t, 32> srk_hash =
      habaudit::sha256(srk_table);

  std::vector<std::uint8_t> csf_commands;
  if (config.include_unlock) {
    std::vector<std::uint8_t> unlock_payload;
    unlock_payload.push_back(0x03);
    append_be32(unlock_payload, 0x00000001u);
    append_bytes(csf_commands,
                 make_tlv(habaudit::CSF_UNLOCK_TAG, unlock_payload));
  }

  {
    std::vector<std::uint8_t> payload;
    append_be32(payload, kPhysicalBase + static_cast<std::uint32_t>(srk_offset));
    append_be32(payload, static_cast<std::uint32_t>(srk_table.size()));
    payload.push_back(4);
    payload.push_back(config.selected_srk_index);
    append_be16(payload, 0);
    append_bytes(csf_commands,
                 make_tlv(habaudit::CSF_INSTALL_SRK_TAG, payload));
  }

  std::vector<std::uint8_t> certificate(64);
  for (std::size_t index = 0; index < certificate.size(); ++index) {
    certificate[index] = static_cast<std::uint8_t>(0x80 + (index % 32));
  }
  {
    std::vector<std::uint8_t> payload;
    payload.push_back(1);
    append_be32(payload,
                kPhysicalBase + static_cast<std::uint32_t>(certificate_offset));
    append_be32(payload, static_cast<std::uint32_t>(certificate.size()));
    append_bytes(csf_commands,
                 make_tlv(habaudit::CSF_INSTALL_CSFK_TAG, payload));
  }

  std::vector<std::uint8_t> csf_signature(64, 0x77);
  {
    std::vector<std::uint8_t> payload;
    append_be32(payload,
                kPhysicalBase +
                    static_cast<std::uint32_t>(csf_signature_offset));
    append_be32(payload, static_cast<std::uint32_t>(csf_signature.size()));
    payload.push_back(1);
    append_bytes(csf_commands,
                 make_tlv(habaudit::CSF_AUTHENTICATE_CSF_TAG, payload));
  }

  {
    std::vector<std::uint8_t> payload;
    payload.push_back(1);
    payload.push_back(2);
    append_be32(payload,
                kPhysicalBase + static_cast<std::uint32_t>(certificate_offset));
    append_be32(payload, static_cast<std::uint32_t>(certificate.size()));
    append_bytes(csf_commands,
                 make_tlv(habaudit::CSF_INSTALL_KEY_TAG, payload));
  }

  {
    std::vector<std::uint8_t> payload;
    payload.push_back(0);
    payload.push_back(2);
    append_be16(payload, static_cast<std::uint16_t>(blocks.size()));
    for (const BlockSpec& block : blocks) {
      append_be32(payload, block.physical_address);
      append_be32(payload, block.length);
    }
    append_be32(payload, static_cast<std::uint32_t>(signature.size()));
    payload.insert(payload.end(), signature.begin(), signature.end());
    append_bytes(csf_commands,
                 make_tlv(habaudit::CSF_AUTHENTICATE_DATA_TAG, payload));
  }

  std::vector<std::uint8_t> csf;
  csf.push_back(habaudit::CSF_TAG);
  append_be16(csf, static_cast<std::uint16_t>(4 + csf_commands.size()));
  csf.push_back(0x43);
  append_bytes(csf, csf_commands);

  if (csf_offset + csf.size() > srk_offset ||
      srk_offset + srk_table.size() > certificate_offset ||
      certificate_offset + certificate.size() > csf_signature_offset ||
      csf_signature_offset + csf_signature.size() > image.size()) {
    throw std::runtime_error("Generated HABv4 fixture sections overlap");
  }

  std::memcpy(image.data() + csf_offset, csf.data(), csf.size());
  std::memcpy(image.data() + srk_offset, srk_table.data(), srk_table.size());
  std::memcpy(image.data() + certificate_offset, certificate.data(),
              certificate.size());
  std::memcpy(image.data() + csf_signature_offset, csf_signature.data(),
              csf_signature.size());

  return BuiltImage{std::move(image), srk_hash, gap_offset, gap_length};
}

inline habaudit::Policy make_test_policy(const BuiltImage& built,
                                         const FixtureConfig& config) {
  habaudit::Policy policy;
  policy.lifecycle = config.closed_lifecycle
                         ? habaudit::Lifecycle::Closed
                         : habaudit::Lifecycle::Open;
  policy.srk_hash = built.srk_hash;
  policy.have_srk_hash = true;
  policy.allowed_dcd_ranges.push_back(
      habaudit::RegisterWindow{0x020E0000u, 0x020F0000u, "IOMUXC"});
  policy.verify_signature =
      [](const habaudit::SignatureRequest& request,
         std::string* error) -> bool {
    std::vector<std::uint8_t> material;
    for (const habaudit::SignedRegionView& region : request.regions) {
      if (region.data == nullptr || region.length >
                                        std::numeric_limits<std::size_t>::max()) {
        if (error != nullptr) {
          *error = "invalid signed region view";
        }
        return false;
      }
      material.insert(material.end(), region.data,
                      region.data + region.length);
    }

    const std::array<std::uint8_t, 32> digest =
        habaudit::sha256(material);
    if (request.signature.size() != 32) {
      if (error != nullptr) {
        *error = "test fixture uses a 32-byte SHA-256 signature";
      }
      return false;
    }

    std::array<std::uint8_t, 32> expected{};
    std::memcpy(expected.data(), request.signature.data(), 32);
    if (!habaudit::constant_time_equal(digest, expected)) {
      if (error != nullptr) {
        *error = "Signed region digest does not match Authenticate Data signature";
      }
      return false;
    }
    return true;
  };
  return policy;
}

inline bool has_finding_code(const habaudit::AuditReport& report,
                             const std::string& code) {
  for (const habaudit::Finding& finding : report.findings) {
    if (finding.code == code) {
      return true;
    }
  }
  return false;
}

}  // namespace habaudit_test
