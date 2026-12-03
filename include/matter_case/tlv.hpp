#pragma once

#include "matter_case/bytes.hpp"
#include "matter_case/error.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace matter_case::tlv {

constexpr uint8_t kTagControlMask = 0xe0;
constexpr uint8_t kElementTypeMask = 0x1f;
constexpr uint8_t kEndOfContainerControl = 0x18;

enum class TagControl : uint8_t {
    Anonymous = 0x00,
    ContextSpecific = 0x20,
    CommonProfile = 0x40,
    ImplicitProfile = 0x60,
    FullyQualified = 0x80,
};

enum class ElementType : uint8_t {
    Int8 = 0x00,
    UInt8 = 0x01,
    Int16 = 0x02,
    UInt16 = 0x03,
    Int32 = 0x04,
    UInt32 = 0x05,
    Int64 = 0x06,
    UInt64 = 0x07,
    Float32 = 0x08,
    Float64 = 0x09,
    BooleanFalse = 0x0a,
    BooleanTrue = 0x0b,
    Utf8String1Length = 0x0c,
    Utf8String2Length = 0x0d,
    Utf8String4Length = 0x0e,
    Utf8String8Length = 0x0f,
    ByteString1Length = 0x10,
    ByteString2Length = 0x11,
    ByteString4Length = 0x12,
    ByteString8Length = 0x13,
    Null = 0x14,
    Structure = 0x15,
    Array = 0x16,
    Path = 0x17,
    EndOfContainer = 0x18,
};

enum class TagKind {
    Anonymous,
    ContextSpecific,
    CommonProfile,
};

struct Tag {
    TagKind kind = TagKind::Anonymous;
    uint32_t value = 0;

    static Tag anonymous() { return Tag{}; }
    static Tag context(uint8_t context_tag) {
        return Tag{TagKind::ContextSpecific, context_tag};
    }
    static Tag common(uint16_t common_tag) {
        return Tag{TagKind::CommonProfile, common_tag};
    }

    bool isContext(uint8_t context_tag) const {
        return kind == TagKind::ContextSpecific && value == context_tag;
    }
    bool operator==(const Tag& other) const {
        return kind == other.kind && value == other.value;
    }
};

struct Element {
    Tag tag;
    ElementType type = ElementType::Null;

    bool boolean_value = false;
    int64_t signed_value = 0;
    uint64_t unsigned_value = 0;
    double floating_value = 0.0;
    Bytes bytes_value;
    std::string string_value;
    std::vector<Element> children;

    // Wire range is populated by the decoder and is useful for exact signed TBS
    // extraction. Offsets are absolute in the original TLV buffer.
    size_t wire_offset = 0;
    size_t wire_length = 0;

    bool isContainer() const {
        return type == ElementType::Structure || type == ElementType::Array;
    }

    const Element* findContext(uint8_t context_tag) const;
    const Element* findCommon(uint16_t common_tag) const;
    bool getContextUInt(uint8_t context_tag, uint64_t& output) const;
    bool getContextInt(uint8_t context_tag, int64_t& output) const;
    bool getContextBytes(uint8_t context_tag, Bytes& output) const;
    bool getContextString(uint8_t context_tag, std::string& output) const;
    bool getContextBool(uint8_t context_tag, bool& output) const;
};

struct DecodeOptions {
    size_t max_container_depth = 16;
    size_t max_element_bytes = 4 * 1024 * 1024;
};

class Reader {
public:
    Reader(const uint8_t* data, size_t size, DecodeOptions options = {});
    explicit Reader(const Bytes& bytes, DecodeOptions options = {});

    Status parseRoot(Element& root);
    Status parseDocument(std::vector<Element>& roots);

private:
    Status readElement(Element& element, size_t depth);
    Status readContainerChildren(Element& container, size_t depth, bool structure);
    Status readTag(uint8_t control, Tag& tag);
    Status readPayload(Element& element, uint8_t type_code);
    uint8_t readU8(Status& status);
    uint16_t readU16(Status& status);
    uint32_t readU32(Status& status);
    uint64_t readU64(Status& status);
    Bytes readBytes(size_t length, Status& status);

    const uint8_t* data_;
    size_t size_;
    size_t pos_ = 0;
    DecodeOptions options_;
};

Status decodeRoot(const Bytes& bytes, Element& root, DecodeOptions options = {});
Result<Element> decodeRoot(const Bytes& bytes, DecodeOptions options = {});

class Writer {
public:
    Writer& writeControl(TagControl tag_control, ElementType type);
    Writer& writeTag(const Tag& tag);
    Writer& writeUInt(Tag tag, uint64_t value);
    Writer& writeUInt8(Tag tag, uint8_t value);
    Writer& writeUInt16(Tag tag, uint16_t value);
    Writer& writeUInt32(Tag tag, uint32_t value);
    Writer& writeUInt64(Tag tag, uint64_t value);
    Writer& writeInt(Tag tag, int64_t value);
    Writer& writeBool(Tag tag, bool value);
    Writer& writeNull(Tag tag);
    Writer& writeBytes(Tag tag, ByteView value);
    Writer& writeString(Tag tag, std::string_view value);
    Writer& startStructure(Tag tag = Tag::anonymous());
    Writer& startArray(Tag tag = Tag::anonymous());
    Writer& endContainer();

    const Bytes& buffer() const { return output_; }
    Bytes take() { return std::move(output_); }
    size_t size() const { return output_.size(); }

private:
    Writer& writeLength(ElementType length_type, size_t length);
    Bytes output_;
    std::vector<ElementType> container_stack_;
};

}  // namespace matter_case::tlv
