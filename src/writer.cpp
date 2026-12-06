#include "amf3/writer.hpp"

#include <cctype>
#include <cstring>
#include <stdexcept>

#include "amf3/error.hpp"
#include "amf3/markers.hpp"
#include "amf3/u29.hpp"

namespace amf3 {

ByteWriter& ByteWriter::writeU8(std::uint8_t value) {
    buffer_.push_back(value);
    return *this;
}

ByteWriter& ByteWriter::writeU16Be(std::uint16_t value) {
    buffer_.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
    buffer_.push_back(static_cast<std::uint8_t>(value & 0xFFu));
    return *this;
}

ByteWriter& ByteWriter::writeU32Be(std::uint32_t value) {
    buffer_.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFu));
    buffer_.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFu));
    buffer_.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
    buffer_.push_back(static_cast<std::uint8_t>(value & 0xFFu));
    return *this;
}

ByteWriter& ByteWriter::writeU64Be(std::uint64_t value) {
    for (int shift = 56; shift >= 0; shift -= 8) {
        buffer_.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFu));
    }
    return *this;
}

ByteWriter& ByteWriter::writeF64Be(double value) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return writeU64Be(bits);
}

ByteWriter& ByteWriter::writeU29(std::uint32_t value) {
    std::uint8_t encoded[4] = {};
    const std::size_t length = encodeU29(value, encoded);
    writeBytes(encoded, length);
    return *this;
}

ByteWriter& ByteWriter::writeBytes(const std::uint8_t* data, std::size_t size) {
    if (data != nullptr && size != 0) {
        buffer_.insert(buffer_.end(), data, data + size);
    }
    return *this;
}

ByteWriter& ByteWriter::writeBytes(std::string_view bytes) {
    return writeBytes(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
}

ByteWriter& ByteWriter::writeRawString(std::string_view text) {
    return writeBytes(text);
}

bool Encoder::TraitsKey::operator==(const TraitsKey& other) const {
    return className == other.className && names == other.names &&
           dynamic == other.dynamic && externalizable == other.externalizable;
}

Encoder::Encoder(Dialect dialect) : dialect_(dialect == Dialect::Auto ? Dialect::Streaming
                                                                       : dialect) {}

std::uint32_t Encoder::internString(const std::string& text) {
    for (std::uint32_t index = 0; index < stringTable_.size(); ++index) {
        if (stringTable_[index] == text) return index;
    }
    stringTable_.push_back(text);
    return static_cast<std::uint32_t>(stringTable_.size() - 1);
}

std::pair<std::uint32_t, bool> Encoder::registerObject(const Value& value) {
    for (std::uint32_t index = 0; index < objectTable_.size(); ++index) {
        if (objectTable_[index] == &value) return {index, true};
    }
    objectTable_.push_back(&value);
    return {static_cast<std::uint32_t>(objectTable_.size() - 1), false};
}

std::uint32_t Encoder::findTraits(const TraitsKey& key) const {
    for (std::uint32_t index = 0; index < traitsTable_.size(); ++index) {
        if (traitsTable_[index] == key) return index;
    }
    return UINT32_MAX;
}

std::uint32_t Encoder::internTraits(const TraitsKey& key) {
    const std::uint32_t existing = findTraits(key);
    if (existing != UINT32_MAX) return existing;
    traitsTable_.push_back(key);
    return static_cast<std::uint32_t>(traitsTable_.size() - 1);
}

void Encoder::writeStringVr(const std::string& text) {
    for (std::uint32_t index = 0; index < stringTable_.size(); ++index) {
        if (stringTable_[index] == text) {
            writer_.writeU29(index << 1);  // LSB=0 => string reference.
            return;
        }
    }
    if (text.size() >= (1u << 28)) {
        throw Amf3Error(ErrorCode::LengthOutOfBounds, writer_.size(),
                         "string exceeds the 28-bit UTF-8-vr length field");
    }
    stringTable_.push_back(text);
    writer_.writeU29((static_cast<std::uint32_t>(text.size()) << 1) | 0x1u);
    writer_.writeBytes(text);
}

void Encoder::writeObjectHeaderRef(std::uint32_t objectIndex) {
    writer_.writeU29(objectIndex << 1);  // LSB=0 => object reference.
}

void Encoder::writeDynamicSection(const Value& object) {
    for (const auto& [key, child] : object.dynamicMembers) {
        writeStringVr(key);
        if (child) writeValue(*child);
    }
    writeStringVr(std::string{});  // Empty-string terminator.
}

void Encoder::writeValue(const Value& value) {
    const bool streaming = (dialect_ == Dialect::Streaming);

    switch (value.type) {
        case Type::Undefined:
            writer_.writeU8(markerByte(Type::Undefined, dialect_));
            return;
        case Type::Null:
            writer_.writeU8(markerByte(Type::Null, dialect_));
            return;
        case Type::Boolean:
            if (streaming) {
                writer_.writeU8(value.boolean ? markers::STREAMING_BOOLEAN_TRUE
                                               : markers::STREAMING_BOOLEAN_FALSE);
            } else {
                writer_.writeU8(markers::ADOBE_BOOLEAN);
                writer_.writeU8(value.boolean ? 1u : 0u);
            }
            return;
        case Type::Integer:
            writer_.writeU8(markerByte(Type::Integer, dialect_));
            writer_.writeU29(static_cast<std::uint32_t>(value.integer));
            return;
        case Type::Double:
            writer_.writeU8(markerByte(Type::Double, dialect_));
            writer_.writeF64Be(value.number);
            return;
        case Type::String:
        case Type::XmlDocument:
        case Type::Xml:
            writer_.writeU8(markerByte(value.type, dialect_));
            writeStringVr(value.text);
            return;
        case Type::Date: {
            const auto [objectIndex, reused] = registerObject(value);
            writer_.writeU8(markerByte(Type::Date, dialect_));
            if (reused) {
                writeObjectHeaderRef(objectIndex);
                return;
            }
            writer_.writeU29(0x1u);  // Inline date header.
            writer_.writeF64Be(value.number);
            return;
        }
        case Type::ByteArray: {
            const auto [index, reused] = registerObject(value);
            writer_.writeU8(markerByte(Type::ByteArray, dialect_));
            if (reused) {
                writeObjectHeaderRef(index);
                return;
            }
            if (value.bytes.size() >= (1u << 28)) {
                throw Amf3Error(ErrorCode::LengthOutOfBounds, writer_.size(),
                                "ByteArray exceeds the 28-bit length field");
            }
            writer_.writeU29((static_cast<std::uint32_t>(value.bytes.size()) << 1) | 0x1u);
            writer_.writeBytes(value.bytes.data(), value.bytes.size());
            return;
        }
        case Type::Array: {
            const auto [index, reused] = registerObject(value);
            writer_.writeU8(markerByte(Type::Array, dialect_));
            if (reused) {
                writeObjectHeaderRef(index);
                return;
            }
            const std::uint32_t denseCount = static_cast<std::uint32_t>(value.dense.size());
            writer_.writeU29((denseCount << 1) | 0x1u);
            for (const auto& [key, child] : value.associative) {
                writeStringVr(key);
                if (child) writeValue(*child);
            }
            writeStringVr(std::string{});
            for (const auto& child : value.dense) {
                if (child) writeValue(*child);
            }
            return;
        }
        case Type::Object: {
            const auto [objectIndex, reused] = registerObject(value);
            writer_.writeU8(markerByte(Type::Object, dialect_));
            if (reused) {
                writeObjectHeaderRef(objectIndex);
                return;
            }

            TraitsKey key;
            key.className = value.className;
            key.dynamic = value.isDynamic;
            key.externalizable = value.isExternalizable;
            key.names.reserve(value.sealedMembers.size());
            for (const auto& [name, child] : value.sealedMembers) key.names.push_back(name);

            if (streaming) {
                const std::uint32_t traitsIndex = findTraits(key);
                if (traitsIndex != UINT32_MAX) {
                    writer_.writeU29((traitsIndex << 2) | 0x01u);
                } else {
                    internTraits(key);
                    const std::uint32_t memberCount =
                        static_cast<std::uint32_t>(key.names.size());
                    const std::uint32_t header = (memberCount << 4) |
                                                  (key.externalizable ? 0x04u : 0u) |
                                                  (key.dynamic ? 0x08u : 0u) | 0x03u;
                    writer_.writeU29(header);
                    writeStringVr(key.className);
                    for (const std::string& name : key.names) writeStringVr(name);
                }
            } else {
                internTraits(key);
                const std::uint32_t memberCount =
                    static_cast<std::uint32_t>(key.names.size());
                const std::uint32_t header = (memberCount << 3) |
                                             (key.externalizable ? 0x02u : 0u) |
                                             (key.dynamic ? 0x04u : 0u) | 0x01u;
                writer_.writeU29(header);
                writeStringVr(key.className);
                for (const std::string& name : key.names) writeStringVr(name);
            }

            for (const auto& [name, child] : value.sealedMembers) {
                if (child) writeValue(*child);
            }
            if (value.isDynamic) {
                writeDynamicSection(value);
            }
            return;
        }
        case Type::VectorInt:
        case Type::VectorUInt:
        case Type::VectorDouble:
        case Type::VectorObject: {
            const auto [index, reused] = registerObject(value);
            writer_.writeU8(markerByte(value.type, dialect_));
            if (reused) {
                writeObjectHeaderRef(index);
                return;
            }
            const std::uint32_t count = [&]() -> std::uint32_t {
                switch (value.type) {
                    case Type::VectorInt: return static_cast<std::uint32_t>(value.vectorInt.size());
                    case Type::VectorUInt: return static_cast<std::uint32_t>(value.vectorUInt.size());
                    case Type::VectorDouble: return static_cast<std::uint32_t>(value.vectorDouble.size());
                    default: return static_cast<std::uint32_t>(value.vectorObject.size());
                }
            }();
            writer_.writeU29((count << 1) | 0x1u);
            writer_.writeU8(0x00);  // fixed flag: not fixed-length enforced.
            switch (value.type) {
                case Type::VectorInt:
                    for (std::int32_t element : value.vectorInt) {
                        writer_.writeU29(static_cast<std::uint32_t>(element));
                    }
                    break;
                case Type::VectorUInt:
                    for (std::uint32_t element : value.vectorUInt) writer_.writeU29(element);
                    break;
                case Type::VectorDouble:
                    for (double element : value.vectorDouble) writer_.writeF64Be(element);
                    break;
                case Type::VectorObject:
                    for (const auto& child : value.vectorObject) {
                        if (child) writeValue(*child);
                    }
                    break;
                default: break;
            }
            return;
        }
        case Type::Dictionary: {
            const auto [index, reused] = registerObject(value);
            writer_.writeU8(markerByte(Type::Dictionary, dialect_));
            if (reused) {
                writeObjectHeaderRef(index);
                return;
            }
            const std::uint32_t count = static_cast<std::uint32_t>(value.dictionary.size());
            writer_.writeU29((count << 1) | 0x1u);
            writer_.writeU8(value.weakKeys ? 1u : 0u);
            for (const auto& entry : value.dictionary) {
                if (entry.key) writeValue(*entry.key);
                if (entry.value) writeValue(*entry.value);
            }
            return;
        }
    }
}

std::vector<std::uint8_t> Encoder::encode(const Value& root) {
    writer_ = ByteWriter();
    stringTable_.clear();
    objectTable_.clear();
    traitsTable_.clear();
    writeValue(root);
    return writer_.takeBuffer();
}

std::vector<std::uint8_t> encodeAmf3(const Value& value, Dialect dialect) {
    Encoder encoder(dialect);
    return encoder.encode(value);
}

bool hexDecode(std::string_view hex, std::vector<std::uint8_t>& out) {
    out.clear();
    std::string cleaned;
    cleaned.reserve(hex.size());
    for (char ch : hex) {
        if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == ':' ||
            ch == ',' || ch == '-') {
            continue;
        }
        cleaned.push_back(ch);
    }
    if (cleaned.size() >= 2 && cleaned[0] == '0' &&
        (cleaned[1] == 'x' || cleaned[1] == 'X')) {
        cleaned.erase(0, 2);
    }
    if (cleaned.size() % 2 != 0) return false;
    out.reserve(cleaned.size() / 2);
    for (std::size_t i = 0; i < cleaned.size(); i += 2) {
        auto nibble = [](char ch) -> int {
            if (ch >= '0' && ch <= '9') return ch - '0';
            if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
            if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
            return -1;
        };
        const int high = nibble(cleaned[i]);
        const int low = nibble(cleaned[i + 1]);
        if (high < 0 || low < 0) return false;
        out.push_back(static_cast<std::uint8_t>((high << 4) | low));
    }
    return true;
}

}  // namespace amf3
