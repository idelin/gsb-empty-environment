#include "ciplus/apdu.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace ciplus::apdu {
namespace {

constexpr std::uint32_t tag_value(Tag tag) noexcept {
  return static_cast<std::uint32_t>(tag);
}

bool append_length(std::uint16_t length, Bytes& output) {
  if (length < 0x80U) {
    output.push_back(static_cast<std::uint8_t>(length));
    return true;
  }
  if (length <= 0xFFU) {
    output.push_back(0x81U);
    output.push_back(static_cast<std::uint8_t>(length));
    return true;
  }
  output.push_back(0x82U);
  output.push_back(static_cast<std::uint8_t>(length >> 8U));
  output.push_back(static_cast<std::uint8_t>(length & 0xFFU));
  return true;
}

}  // namespace

const char* tag_name(Tag tag) noexcept {
  switch (tag) {
    case Tag::cc_open_req:
      return "cc_open_req";
    case Tag::cc_open_cnf:
      return "cc_open_cnf";
    case Tag::cc_data_req:
      return "cc_data_req";
    case Tag::cc_data_cnf:
      return "cc_data_cnf";
    case Tag::cc_sync_req:
      return "cc_sync_req";
    case Tag::cc_sync_cnf:
      return "cc_sync_cnf";
    case Tag::cc_sac_data_req:
      return "cc_sac_data_req";
    case Tag::cc_sac_data_cnf:
      return "cc_sac_data_cnf";
    case Tag::cc_sac_sync_req:
      return "cc_sac_sync_req";
    case Tag::cc_sac_sync_cnf:
      return "cc_sac_sync_cnf";
  }
  return "unknown";
}

bool is_supported_tag(Tag tag) noexcept {
  switch (tag) {
    case Tag::cc_open_req:
    case Tag::cc_open_cnf:
    case Tag::cc_data_req:
    case Tag::cc_data_cnf:
    case Tag::cc_sync_req:
    case Tag::cc_sync_cnf:
    case Tag::cc_sac_data_req:
    case Tag::cc_sac_data_cnf:
    case Tag::cc_sac_sync_req:
    case Tag::cc_sac_sync_cnf:
      return true;
  }
  return false;
}

bool is_sac_tag(Tag tag) noexcept {
  switch (tag) {
    case Tag::cc_sac_data_req:
    case Tag::cc_sac_data_cnf:
    case Tag::cc_sac_sync_req:
    case Tag::cc_sac_sync_cnf:
      return true;
    default:
      return false;
  }
}

bool is_plain_content_tag(Tag tag) noexcept {
  switch (tag) {
    case Tag::cc_data_req:
    case Tag::cc_data_cnf:
    case Tag::cc_sync_req:
    case Tag::cc_sync_cnf:
      return true;
    default:
      return false;
  }
}

const std::vector<std::uint8_t>& default_sensitive_datatype_ids() {
  static const std::vector<std::uint8_t> ids = {
      static_cast<std::uint8_t>(DatatypeId::uri_copy_control),
      static_cast<std::uint8_t>(DatatypeId::copy_control_info),
      static_cast<std::uint8_t>(DatatypeId::analog_protection_bitmap),
      static_cast<std::uint8_t>(DatatypeId::content_key_update)};
  return ids;
}

bool contains_sensitive_datatype(const Apdu& apdu,
                                 const std::vector<std::uint8_t>& ids) {
  for (const Datatype& datatype : apdu.datatypes) {
    if (std::find(ids.begin(), ids.end(), datatype.id) != ids.end()) {
      return true;
    }
  }
  return false;
}

Status encode_apdu(const Apdu& apdu, Bytes& output) {
  output.clear();
  if (!is_supported_tag(apdu.tag)) {
    return Status(Error::invalid_tag);
  }
  if (apdu.datatypes.size() > std::numeric_limits<std::uint8_t>::max()) {
    return Status(Error::too_many_datatypes);
  }

  Bytes body;
  body.reserve(1);
  body.push_back(static_cast<std::uint8_t>(apdu.datatypes.size()));
  for (const Datatype& datatype : apdu.datatypes) {
    if (datatype.value.size() > std::numeric_limits<std::uint16_t>::max()) {
      return Status(Error::length_overflow);
    }
    const std::size_t needed = 3 + datatype.value.size();
    if (body.size() + needed > std::numeric_limits<std::uint16_t>::max()) {
      return Status(Error::length_overflow);
    }
    body.push_back(datatype.id);
    body.push_back(
        static_cast<std::uint8_t>(datatype.value.size() >> 8U));
    body.push_back(
        static_cast<std::uint8_t>(datatype.value.size() & 0xFFU));
    body.insert(body.end(), datatype.value.begin(), datatype.value.end());
  }

  if (body.size() > std::numeric_limits<std::uint16_t>::max()) {
    return Status(Error::length_overflow);
  }
  Bytes encoded;
  encoded.reserve(3 + 3 + body.size());
  const std::uint32_t value = tag_value(apdu.tag);
  encoded.push_back(static_cast<std::uint8_t>(value >> 16U));
  encoded.push_back(static_cast<std::uint8_t>(value >> 8U));
  encoded.push_back(static_cast<std::uint8_t>(value));
  const std::uint16_t body_length =
      static_cast<std::uint16_t>(body.size());
  if (!append_length(body_length, encoded)) {
    return Status(Error::length_overflow);
  }
  encoded.insert(encoded.end(), body.begin(), body.end());
  output.swap(encoded);
  return Status::ok();
}

Status decode_apdu(const std::uint8_t* data, std::size_t size, Apdu& output,
                   std::size_t* error_offset) {
  output = {};
  if (data == nullptr && size != 0) {
    if (error_offset != nullptr) {
      *error_offset = 0;
    }
    return Status(Error::invalid_argument);
  }

  auto fail = [&](Error error, std::size_t offset) {
    output = {};
    if (error_offset != nullptr) {
      *error_offset = offset;
    }
    return Status(error);
  };

  if (size < 3) {
    return fail(Error::truncated_input, 0);
  }
  const std::uint32_t tag = (static_cast<std::uint32_t>(data[0]) << 16U) |
                            (static_cast<std::uint32_t>(data[1]) << 8U) |
                            static_cast<std::uint32_t>(data[2]);
  const Tag parsed_tag = static_cast<Tag>(tag);
  if (!is_supported_tag(parsed_tag)) {
    return fail(Error::invalid_tag, 0);
  }

  std::size_t position = 3;
  std::uint16_t body_length = 0;
  if (position >= size) {
    return fail(Error::truncated_input, position);
  }
  const std::uint8_t length_byte = data[position++];
  if (length_byte < 0x80U) {
    body_length = length_byte;
  } else if (length_byte == 0x81U) {
    if (position >= size) {
      return fail(Error::truncated_input, position);
    }
    body_length = data[position++];
    if (body_length < 0x80U) {
      return fail(Error::invalid_length_encoding, position - 1);
    }
  } else if (length_byte == 0x82U) {
    if (size - position < 2) {
      return fail(Error::truncated_input, position);
    }
    body_length = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data[position]) << 8U) |
        static_cast<std::uint16_t>(data[position + 1]));
    position += 2;
    if (body_length < 0x100U) {
      return fail(Error::invalid_length_encoding, position - 2);
    }
  } else {
    return fail(Error::invalid_length_encoding, position - 1);
  }

  if (body_length > size - position) {
    return fail(Error::length_overflow, position);
  }
  if (position + body_length != size) {
    return fail(Error::trailing_bytes, position + body_length);
  }

  const std::size_t body_end = position + body_length;
  if (position >= body_end) {
    return fail(Error::invalid_datatype_count, position);
  }
  const std::uint8_t datatype_count = data[position++];
  Apdu parsed;
  parsed.tag = parsed_tag;
  parsed.datatypes.reserve(datatype_count);
  for (std::uint8_t index = 0; index < datatype_count; ++index) {
    if (body_end - position < 3) {
      return fail(Error::truncated_datatype, position);
    }
    Datatype datatype;
    datatype.id = data[position++];
    const std::uint16_t value_length = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data[position]) << 8U) |
        static_cast<std::uint16_t>(data[position + 1]));
    position += 2;
    if (value_length > body_end - position) {
      return fail(Error::length_overflow, position);
    }
    datatype.value.assign(data + position, data + position + value_length);
    position += value_length;
    parsed.datatypes.push_back(std::move(datatype));
  }
  if (position != body_end) {
    return fail(Error::trailing_bytes, position);
  }
  output = std::move(parsed);
  if (error_offset != nullptr) {
    *error_offset = 0;
  }
  return Status::ok();
}

Status decode_apdu(const Bytes& data, Apdu& output,
                   std::size_t* error_offset) {
  return decode_apdu(data.data(), data.size(), output, error_offset);
}

}  // namespace ciplus::apdu
