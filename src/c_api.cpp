#include "amf3/c_api.h"

#include "amf3/json.hpp"

#include <cstdlib>
#include <cstring>
#include <exception>
#include <new>
#include <span>
#include <string>

namespace {

char* duplicate_string(const std::string& value) {
  char* copy = static_cast<char*>(std::malloc(value.size() + 1));
  if (copy == nullptr) return nullptr;
  std::memcpy(copy, value.data(), value.size());
  copy[value.size()] = '\0';
  return copy;
}

}  // namespace

extern "C" const char* amf3_version(void) {
  return amf3::kVersionString;
}

extern "C" int amf3_decode_json(const uint8_t* data, size_t len,
                                uint32_t flags, char** out_json,
                                char** out_error) {
  if (out_json != nullptr) *out_json = nullptr;
  if (out_error != nullptr) *out_error = nullptr;
  if ((data == nullptr && len != 0) ||
      (out_json == nullptr && out_error == nullptr)) {
    return 2;
  }

  try {
    const std::span<const std::uint8_t> input(data, len);
    amf3::Options options;
    const bool recover = (flags & AMF3_FLAG_RECOVER) != 0;

    amf3::DecodeResult result =
        recover ? amf3::decode_buffer_resilient(input, options)
               : amf3::decode_buffer(input, options);

    char* json_copy = duplicate_string(amf3::render_json(result));
    if (json_copy == nullptr) return 3;
    if (out_json != nullptr) {
      *out_json = json_copy;
    } else {
      std::free(json_copy);
    }

    if (!result.ok() && out_error != nullptr) {
      std::string description;
      if (result.error.has_value()) {
        description = result.error->format();
      } else if (!result.diagnostics.empty()) {
        description = result.diagnostics.back().format();
      } else {
        description = "AMF3 decode failed";
      }
      *out_error = duplicate_string(description);
    }

    return result.ok() ? 0 : 1;
  } catch (const std::exception& error) {
    if (out_error != nullptr) *out_error = duplicate_string(error.what());
    return 4;
  } catch (...) {
    if (out_error != nullptr)
      *out_error = duplicate_string("unknown AMF3 decoder exception");
    return 5;
  }
}

extern "C" void amf3_free_string(char* string) { std::free(string); }
