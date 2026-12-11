#pragma once

// amf3-stream: pure standard-library C++20 streaming decoder for the AMF3
// binary format used by real-time interactive media signaling.
//
// Main entry points:
//   amf3::decode_buffer(data, options)             -> DecodeResult (DOM)
//   amf3::decode_chunks(chunk_range, options)       -> DecodeResult (DOM, any sharding)
//   amf3::decode_buffer_resilient(data, options)     -> DecodeResult with recovery
//   amf3::decode_source(source, visitor, options)    -> event streaming (bounded memory)
//
// The library is header-only for the parser; the CMake target `amf3` also
// builds a small archive plus the stable C ABI in src/c_api.cpp.

#include "amf3/decoder.hpp"
#include "amf3/error.hpp"
#include "amf3/tables.hpp"
#include "amf3/utf8.hpp"
#include "amf3/value.hpp"
#include "amf3/visitor.hpp"

namespace amf3 {

/// Library version (semantic-ish: major.minor.patch encoded as integer).
inline constexpr std::uint32_t kVersionMajor = 1;
inline constexpr std::uint32_t kVersionMinor = 0;
inline constexpr std::uint32_t kVersionPatch = 0;
inline constexpr const char* kVersionString = "1.0.0";

}  // namespace amf3
