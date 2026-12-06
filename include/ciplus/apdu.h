#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "ciplus/error.h"

namespace ciplus::apdu {

using Bytes = std::vector<std::uint8_t>;

// CI Plus content-control APDU tags are three-byte values.
enum class Tag : std::uint32_t {
  cc_open_req = 0x9F9001,
  cc_open_cnf = 0x9F9002,
  cc_data_req = 0x9F9003,
  cc_data_cnf = 0x9F9004,
  cc_sync_req = 0x9F9005,
  cc_sync_cnf = 0x9F9006,
  cc_sac_data_req = 0x9F9007,
  cc_sac_data_cnf = 0x9F9008,
  cc_sac_sync_req = 0x9F9009,
  cc_sac_sync_cnf = 0x9F900A
};

// Datatype identifiers used by the host policy. The URI/copy-control,
// analog-protection and content-key values are security-sensitive.
enum class DatatypeId : std::uint8_t {
  uri_copy_control = 0x01,
  copy_control_info = 0x02,
  analog_protection_bitmap = 0x03,
  content_key_update = 0x04,
  sac_frame = 0x7E
};

struct Datatype {
  std::uint8_t id = 0;
  Bytes value;
};

struct Apdu {
  Tag tag = Tag::cc_data_req;
  std::vector<Datatype> datatypes;
};

const char* tag_name(Tag tag) noexcept;
bool is_supported_tag(Tag tag) noexcept;
bool is_sac_tag(Tag tag) noexcept;
bool is_plain_content_tag(Tag tag) noexcept;

const std::vector<std::uint8_t>& default_sensitive_datatype_ids();
bool contains_sensitive_datatype(const Apdu& apdu,
                                 const std::vector<std::uint8_t>& ids);

Status encode_apdu(const Apdu& apdu, Bytes& output);
Status decode_apdu(const std::uint8_t* data, std::size_t size, Apdu& output,
                   std::size_t* error_offset = nullptr);
Status decode_apdu(const Bytes& data, Apdu& output,
                   std::size_t* error_offset = nullptr);

}  // namespace ciplus::apdu
