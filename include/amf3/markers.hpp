#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "amf3/dialect.hpp"
#include "amf3/value.hpp"

namespace amf3 {

// Wire marker bytes for the two concrete dialects.  Dialect::Auto has no
// marker table of its own (the parser retries concrete dialects).
namespace markers {

inline constexpr std::uint8_t STREAMING_UNDEFINED = 0x00;
inline constexpr std::uint8_t STREAMING_NULL = 0x01;
inline constexpr std::uint8_t STREAMING_BOOLEAN_FALSE = 0x02;
inline constexpr std::uint8_t STREAMING_BOOLEAN_TRUE = 0x03;
inline constexpr std::uint8_t STREAMING_INTEGER = 0x04;
inline constexpr std::uint8_t STREAMING_DOUBLE = 0x05;
inline constexpr std::uint8_t STREAMING_STRING = 0x06;
inline constexpr std::uint8_t STREAMING_XML_DOCUMENT = 0x07;
inline constexpr std::uint8_t STREAMING_DATE = 0x08;
inline constexpr std::uint8_t STREAMING_ARRAY = 0x09;
inline constexpr std::uint8_t STREAMING_OBJECT = 0x0A;
inline constexpr std::uint8_t STREAMING_XML = 0x0B;
inline constexpr std::uint8_t STREAMING_BYTE_ARRAY = 0x0C;
inline constexpr std::uint8_t STREAMING_VECTOR_INT = 0x0D;
inline constexpr std::uint8_t STREAMING_VECTOR_UINT = 0x0E;
inline constexpr std::uint8_t STREAMING_VECTOR_DOUBLE = 0x0F;
inline constexpr std::uint8_t STREAMING_VECTOR_OBJECT = 0x10;
inline constexpr std::uint8_t STREAMING_DICTIONARY = 0x11;

inline constexpr std::uint8_t ADOBE_UNDEFINED = 0x00;
inline constexpr std::uint8_t ADOBE_NULL = 0x01;
inline constexpr std::uint8_t ADOBE_BOOLEAN = 0x02;  // followed by one value byte
inline constexpr std::uint8_t ADOBE_INTEGER = 0x03;
inline constexpr std::uint8_t ADOBE_DOUBLE = 0x04;
inline constexpr std::uint8_t ADOBE_STRING = 0x05;
inline constexpr std::uint8_t ADOBE_XML_DOCUMENT = 0x06;
inline constexpr std::uint8_t ADOBE_DATE = 0x07;
inline constexpr std::uint8_t ADOBE_ARRAY = 0x08;
inline constexpr std::uint8_t ADOBE_OBJECT = 0x09;
inline constexpr std::uint8_t ADOBE_XML = 0x0A;
inline constexpr std::uint8_t ADOBE_BYTE_ARRAY = 0x0B;
inline constexpr std::uint8_t ADOBE_VECTOR_INT = 0x0C;
inline constexpr std::uint8_t ADOBE_VECTOR_UINT = 0x0D;
inline constexpr std::uint8_t ADOBE_VECTOR_DOUBLE = 0x0E;
inline constexpr std::uint8_t ADOBE_VECTOR_OBJECT = 0x0F;
inline constexpr std::uint8_t ADOBE_DICTIONARY = 0x10;

}  // namespace markers

// Map a logical value type to its wire marker in a concrete dialect.
inline std::uint8_t markerByte(Type type, Dialect dialect) {
    const bool streaming = (dialect != Dialect::AdobeClassic);
    switch (type) {
        case Type::Undefined: return markers::STREAMING_UNDEFINED;
        case Type::Null: return markers::STREAMING_NULL;
        case Type::Boolean:
            // The marker alone cannot encode false/true in the Adobe dialect;
            // the encoder handles the payload byte separately.  Return the
            // common Boolean marker.
            return streaming ? markers::STREAMING_BOOLEAN_FALSE : markers::ADOBE_BOOLEAN;
        case Type::Integer: return streaming ? markers::STREAMING_INTEGER : markers::ADOBE_INTEGER;
        case Type::Double: return streaming ? markers::STREAMING_DOUBLE : markers::ADOBE_DOUBLE;
        case Type::String: return streaming ? markers::STREAMING_STRING : markers::ADOBE_STRING;
        case Type::XmlDocument:
            return streaming ? markers::STREAMING_XML_DOCUMENT : markers::ADOBE_XML_DOCUMENT;
        case Type::Date: return streaming ? markers::STREAMING_DATE : markers::ADOBE_DATE;
        case Type::Array: return streaming ? markers::STREAMING_ARRAY : markers::ADOBE_ARRAY;
        case Type::Object: return streaming ? markers::STREAMING_OBJECT : markers::ADOBE_OBJECT;
        case Type::Xml: return streaming ? markers::STREAMING_XML : markers::ADOBE_XML;
        case Type::ByteArray:
            return streaming ? markers::STREAMING_BYTE_ARRAY : markers::ADOBE_BYTE_ARRAY;
        case Type::VectorInt:
            return streaming ? markers::STREAMING_VECTOR_INT : markers::ADOBE_VECTOR_INT;
        case Type::VectorUInt:
            return streaming ? markers::STREAMING_VECTOR_UINT : markers::ADOBE_VECTOR_UINT;
        case Type::VectorDouble:
            return streaming ? markers::STREAMING_VECTOR_DOUBLE : markers::ADOBE_VECTOR_DOUBLE;
        case Type::VectorObject:
            return streaming ? markers::STREAMING_VECTOR_OBJECT : markers::ADOBE_VECTOR_OBJECT;
        case Type::Dictionary:
            return streaming ? markers::STREAMING_DICTIONARY : markers::ADOBE_DICTIONARY;
    }
    return 0xFFu;
}

// Resolve a wire marker to a logical type.  For the Streaming dialect the two
// boolean markers both map to Type::Boolean and the caller distinguishes the
// value by the raw tag (0x02=false, 0x03=true).  For AdobeClassic the
// Boolean marker is 0x02 and a payload byte follows.
inline std::optional<Type> typeForMarker(Dialect dialect, std::uint8_t tag) noexcept {
    if (dialect == Dialect::AdobeClassic) {
        switch (tag) {
            case markers::ADOBE_UNDEFINED: return Type::Undefined;
            case markers::ADOBE_NULL: return Type::Null;
            case markers::ADOBE_BOOLEAN: return Type::Boolean;
            case markers::ADOBE_INTEGER: return Type::Integer;
            case markers::ADOBE_DOUBLE: return Type::Double;
            case markers::ADOBE_STRING: return Type::String;
            case markers::ADOBE_XML_DOCUMENT: return Type::XmlDocument;
            case markers::ADOBE_DATE: return Type::Date;
            case markers::ADOBE_ARRAY: return Type::Array;
            case markers::ADOBE_OBJECT: return Type::Object;
            case markers::ADOBE_XML: return Type::Xml;
            case markers::ADOBE_BYTE_ARRAY: return Type::ByteArray;
            case markers::ADOBE_VECTOR_INT: return Type::VectorInt;
            case markers::ADOBE_VECTOR_UINT: return Type::VectorUInt;
            case markers::ADOBE_VECTOR_DOUBLE: return Type::VectorDouble;
            case markers::ADOBE_VECTOR_OBJECT: return Type::VectorObject;
            case markers::ADOBE_DICTIONARY: return Type::Dictionary;
            default: return std::nullopt;
        }
    }

    switch (tag) {
        case markers::STREAMING_UNDEFINED: return Type::Undefined;
        case markers::STREAMING_NULL: return Type::Null;
        case markers::STREAMING_BOOLEAN_FALSE:
        case markers::STREAMING_BOOLEAN_TRUE: return Type::Boolean;
        case markers::STREAMING_INTEGER: return Type::Integer;
        case markers::STREAMING_DOUBLE: return Type::Double;
        case markers::STREAMING_STRING: return Type::String;
        case markers::STREAMING_XML_DOCUMENT: return Type::XmlDocument;
        case markers::STREAMING_DATE: return Type::Date;
        case markers::STREAMING_ARRAY: return Type::Array;
        case markers::STREAMING_OBJECT: return Type::Object;
        case markers::STREAMING_XML: return Type::Xml;
        case markers::STREAMING_BYTE_ARRAY: return Type::ByteArray;
        case markers::STREAMING_VECTOR_INT: return Type::VectorInt;
        case markers::STREAMING_VECTOR_UINT: return Type::VectorUInt;
        case markers::STREAMING_VECTOR_DOUBLE: return Type::VectorDouble;
        case markers::STREAMING_VECTOR_OBJECT: return Type::VectorObject;
        case markers::STREAMING_DICTIONARY: return Type::Dictionary;
        default: return std::nullopt;
    }
}

// Raw tag that carries the boolean value in the Streaming dialect.
inline bool streamingBooleanValue(std::uint8_t tag) noexcept {
    return tag == markers::STREAMING_BOOLEAN_TRUE;
}

}  // namespace amf3
