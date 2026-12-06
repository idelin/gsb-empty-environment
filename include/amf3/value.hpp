#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace amf3 {

// Every AMF3 type covered by the library.  The enumerators follow the logical
// type set rather than marker numbers; marker mapping lives in markers.hpp and
// is dialect aware.
enum class Type : std::uint8_t {
    Undefined = 0,
    Null,
    Boolean,
    Integer,        // AMF3 S29 (marker Integer)
    Double,         // IEEE-754 binary64
    String,         // UTF-8-vr String
    XmlDocument,    // legacy XMLDocument (UTF-8-vr payload)
    Xml,            // XML / XMLString (UTF-8-vr payload)
    Date,           // binary64 milliseconds since the epoch
    Array,          // associative pairs + dense ordinal elements
    Object,         // traits-based object (sealed members + dynamic pairs)
    ByteArray,      // length-prefixed raw bytes
    VectorInt,      // Vector.<int>  (S29 elements)
    VectorUInt,     // Vector.<uint> (U29 elements)
    VectorDouble,   // Vector.<double> (binary64 elements)
    VectorObject,   // Vector.<Object> (AMF3 values)
    Dictionary,     // count-prefixed key/value pairs with weak-keys flag
};

const char* typeName(Type type) noexcept;

// A decoded AMF3 value tree.
//
// Composite children are held through shared_ptr<Value> so that legal reference
// reuse shares the already-constructed subtree (a DAG).  The parser never
// resolves a reference to a value still under construction, so the decoded
// graph is strictly acyclic and recursion over it terminates.  The type tag
// selects which payload fields are meaningful.
class Value {
public:
    Type type = Type::Undefined;

    // Boolean (both dialects) and the AdobeClassic boolean payload.
    bool boolean = false;

    // Integer marker: signed 29-bit value.  VectorInt elements use the same.
    std::int32_t integer = 0;

    // VectorUInt elements: raw 29-bit unsigned values.
    std::uint32_t unsignedInteger = 0;

    // Double marker and Date millisecond value.
    double number = 0.0;

    // String / XmlDocument / Xml payload (raw UTF-8 bytes, may contain NUL).
    std::string text;

    // ByteArray payload.
    std::vector<std::uint8_t> bytes;

    // Fixed-element vectors.
    std::vector<std::int32_t> vectorInt;
    std::vector<std::uint32_t> vectorUInt;
    std::vector<double> vectorDouble;
    std::vector<std::shared_ptr<Value>> vectorObject;

    // Array: associative (string-keyed) section in wire order, then dense part.
    std::vector<std::pair<std::string, std::shared_ptr<Value>>> associative;
    std::vector<std::shared_ptr<Value>> dense;

    // Object: traits description and member sections.
    std::string className;
    std::vector<std::pair<std::string, std::shared_ptr<Value>>> sealedMembers;
    bool isDynamic = false;
    bool isExternalizable = false;
    std::vector<std::pair<std::string, std::shared_ptr<Value>>> dynamicMembers;

    // Dictionary entries and the weak-keys flag.
    struct DictionaryEntry {
        std::shared_ptr<Value> key;
        std::shared_ptr<Value> value;
    };
    std::vector<DictionaryEntry> dictionary;
    bool weakKeys = false;

    Value() = default;

    static Value make(Type type) {
        Value value;
        value.type = type;
        return value;
    }

    bool isComposite() const noexcept {
        switch (type) {
            case Type::Date:
            case Type::Array:
            case Type::Object:
            case Type::ByteArray:
            case Type::VectorInt:
            case Type::VectorUInt:
            case Type::VectorDouble:
            case Type::VectorObject:
            case Type::Dictionary:
                return true;
            default:
                return false;
        }
    }
};

// Human-readable deterministic tree rendering (used by the CLI and tests).
std::string dumpValue(const Value& value);

// Structural equality over the acyclic decoded graph.  Shared references are
// compared by value (two separately decoded but identical subtrees compare
// equal).
bool deepEquals(const Value& left, const Value& right);

// Deep copy of a value tree, returning an owning shared root.
std::shared_ptr<Value> cloneTree(const Value& value);

}  // namespace amf3
