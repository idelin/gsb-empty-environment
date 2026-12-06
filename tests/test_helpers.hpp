#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "amf3/amf3.hpp"
#include "test_framework.hpp"

namespace amf3_test {

using Bytes = std::vector<std::uint8_t>;

inline Bytes fromHex(const std::string& hex) {
    Bytes bytes;
    bool ok = amf3::hexDecode(hex, bytes);
    CHECK(ok);
    return bytes;
}

inline amf3::Value parseHex(const std::string& hex,
                            const amf3::ParseOptions& options = {}) {
    Bytes bytes = fromHex(hex);
    return amf3::parse(bytes, options);
}

inline amf3::Value parseBytes(const Bytes& bytes,
                               const amf3::ParseOptions& options = {}) {
    return amf3::parse(bytes, options);
}

// Append a raw U29 to a ByteWriter (convenience for hand-built fixtures).
inline void putU29(amf3::ByteWriter& writer, std::uint32_t value) {
    writer.writeU29(value);
}

}  // namespace amf3_test
