#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "amf3/dialect.hpp"
#include "amf3/value.hpp"

namespace amf3 {

// Minimal growable big-endian byte sink with the AMF3 U29 encoding.  Used by
// the encoder and by tests that craft precise adversarial byte sequences.
class ByteWriter {
public:
    ByteWriter() = default;
    explicit ByteWriter(std::size_t reserveBytes) { buffer_.reserve(reserveBytes); }

    ByteWriter& writeU8(std::uint8_t value);
    ByteWriter& writeU16Be(std::uint16_t value);
    ByteWriter& writeU32Be(std::uint32_t value);
    ByteWriter& writeU64Be(std::uint64_t value);
    ByteWriter& writeF64Be(double value);

    // Canonical shortest U29 (masks to 29 bits).
    ByteWriter& writeU29(std::uint32_t value);

    ByteWriter& writeBytes(const std::uint8_t* data, std::size_t size);
    ByteWriter& writeBytes(std::string_view bytes);
    ByteWriter& writeRawString(std::string_view text);

    const std::vector<std::uint8_t>& buffer() const noexcept { return buffer_; }
    std::vector<std::uint8_t> takeBuffer() { return std::move(buffer_); }
    std::size_t size() const noexcept { return buffer_.size(); }
    void clear() { buffer_.clear(); }

private:
    std::vector<std::uint8_t> buffer_;
};

// Encodes a decoded Value tree back to AMF3 bytes using the three implicit
// reference tables (strings, objects, traits).  Reference reuse is encoded for
// shared composite nodes (same shared_ptr pointee) and repeated strings.
// This is primarily a test/fixture and round-trip companion; the security
// front-end path is the parser.
class Encoder {
public:
    explicit Encoder(Dialect dialect = Dialect::Streaming);

    std::vector<std::uint8_t> encode(const Value& root);
    std::vector<std::uint8_t> encode(const std::shared_ptr<Value>& root) {
        return encode(*root);
    }

    const ByteWriter& writer() const noexcept { return writer_; }

private:
    struct TraitsKey {
        std::string className;
        std::vector<std::string> names;
        bool dynamic = false;
        bool externalizable = false;
        bool operator==(const TraitsKey& other) const;
    };

    void writeValue(const Value& value);
    void writeStringVr(const std::string& text);
    void writeDynamicSection(const Value& object);
    void writeObjectHeaderRef(std::uint32_t objectIndex);
    std::uint32_t internString(const std::string& text);
    // Registers a composite node by stable address.  Returns its table index
    // and whether it was already present (legal reference reuse).
    std::pair<std::uint32_t, bool> registerObject(const Value& value);
    std::uint32_t internTraits(const TraitsKey& key);
    std::uint32_t findTraits(const TraitsKey& key) const;

    Dialect dialect_;
    ByteWriter writer_;
    std::vector<std::string> stringTable_;
    std::vector<const Value*> objectTable_;
    std::vector<TraitsKey> traitsTable_;
};

// Convenience: encode a value with the given dialect.
std::vector<std::uint8_t> encodeAmf3(const Value& value,
                                      Dialect dialect = Dialect::Streaming);

// Parse a hex string ("09 03 ..." or "0903...") into bytes; returns false on
// malformed input.  Convenience for tools and tests.
bool hexDecode(std::string_view hex, std::vector<std::uint8_t>& out);

}  // namespace amf3
