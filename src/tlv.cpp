#include "matter_case/tlv.hpp"

#include <cmath>
#include <cstring>
#include <limits>

namespace matter_case::tlv {

namespace {

bool isValidUtf8(const uint8_t* data, size_t length) {
    size_t index = 0;
    while (index < length) {
        uint8_t first = data[index];
        size_t sequence_length = 0;
        uint32_t codepoint = 0;

        if (first <= 0x7f) {
            sequence_length = 1;
            codepoint = first;
        } else if ((first & 0xe0) == 0xc0) {
            sequence_length = 2;
            codepoint = first & 0x1f;
        } else if ((first & 0xf0) == 0xe0) {
            sequence_length = 3;
            codepoint = first & 0x0f;
        } else if ((first & 0xf8) == 0xf0) {
            sequence_length = 4;
            codepoint = first & 0x07;
        } else {
            return false;
        }

        if (index + sequence_length > length) return false;
        for (size_t i = 1; i < sequence_length; ++i) {
            uint8_t continuation = data[index + i];
            if ((continuation & 0xc0) != 0x80) return false;
            codepoint = (codepoint << 6) | (continuation & 0x3f);
        }
        if (sequence_length == 2 && codepoint < 0x80) return false;
        if (sequence_length == 3 && codepoint < 0x800) return false;
        if (sequence_length == 4 && codepoint < 0x10000) return false;
        if (codepoint > 0x10ffff || (codepoint >= 0xd800 && codepoint <= 0xdfff))
            return false;
        index += sequence_length;
    }
    return true;
}

uint8_t tagControlBits(const Tag& tag) {
    switch (tag.kind) {
        case TagKind::Anonymous: return static_cast<uint8_t>(TagControl::Anonymous);
        case TagKind::ContextSpecific: return static_cast<uint8_t>(TagControl::ContextSpecific);
        case TagKind::CommonProfile: return static_cast<uint8_t>(TagControl::CommonProfile);
    }
    return static_cast<uint8_t>(TagControl::Anonymous);
}

}  // namespace

const Element* Element::findContext(uint8_t context_tag) const {
    for (const Element& child : children) {
        if (child.tag.isContext(context_tag)) return &child;
    }
    return nullptr;
}

const Element* Element::findCommon(uint16_t common_tag) const {
    for (const Element& child : children) {
        if (child.tag.kind == TagKind::CommonProfile && child.tag.value == common_tag)
            return &child;
    }
    return nullptr;
}

bool Element::getContextUInt(uint8_t context_tag, uint64_t& output) const {
    const Element* child = findContext(context_tag);
    if (child == nullptr) return false;
    switch (child->type) {
        case ElementType::UInt8:
        case ElementType::UInt16:
        case ElementType::UInt32:
        case ElementType::UInt64:
            output = child->unsigned_value;
            return true;
        case ElementType::Int8:
        case ElementType::Int16:
        case ElementType::Int32:
        case ElementType::Int64:
            if (child->signed_value < 0) return false;
            output = static_cast<uint64_t>(child->signed_value);
            return true;
        default:
            return false;
    }
}

bool Element::getContextInt(uint8_t context_tag, int64_t& output) const {
    const Element* child = findContext(context_tag);
    if (child == nullptr) return false;
    switch (child->type) {
        case ElementType::Int8:
        case ElementType::Int16:
        case ElementType::Int32:
        case ElementType::Int64:
            output = child->signed_value;
            return true;
        case ElementType::UInt8:
        case ElementType::UInt16:
        case ElementType::UInt32:
        case ElementType::UInt64:
            output = static_cast<int64_t>(child->unsigned_value);
            return true;
        default:
            return false;
    }
}

bool Element::getContextBytes(uint8_t context_tag, Bytes& output) const {
    const Element* child = findContext(context_tag);
    if (child == nullptr) return false;
    if (child->type != ElementType::ByteString1Length &&
        child->type != ElementType::ByteString2Length &&
        child->type != ElementType::ByteString4Length &&
        child->type != ElementType::ByteString8Length)
        return false;
    output = child->bytes_value;
    return true;
}

bool Element::getContextString(uint8_t context_tag, std::string& output) const {
    const Element* child = findContext(context_tag);
    if (child == nullptr) return false;
    if (child->type != ElementType::Utf8String1Length &&
        child->type != ElementType::Utf8String2Length &&
        child->type != ElementType::Utf8String4Length &&
        child->type != ElementType::Utf8String8Length)
        return false;
    output = child->string_value;
    return true;
}

bool Element::getContextBool(uint8_t context_tag, bool& output) const {
    const Element* child = findContext(context_tag);
    if (child == nullptr) return false;
    if (child->type == ElementType::BooleanTrue) {
        output = true;
        return true;
    }
    if (child->type == ElementType::BooleanFalse) {
        output = false;
        return true;
    }
    return false;
}

Reader::Reader(const uint8_t* data, size_t size, DecodeOptions options)
    : data_(data), size_(size), options_(options) {}

Reader::Reader(const Bytes& bytes, DecodeOptions options)
    : data_(bytes.data()), size_(bytes.size()), options_(options) {}

uint8_t Reader::readU8(Status& status) {
    if (pos_ >= size_) {
        status = Status::failure(ErrorCode::TlvTruncated, "unexpected end of TLV");
        return 0;
    }
    return data_[pos_++];
}

uint16_t Reader::readU16(Status& status) {
    if (size_ - pos_ < 2) {
        status = Status::failure(ErrorCode::TlvTruncated, "truncated uint16");
        return 0;
    }
    uint16_t value = readLe16(data_ + pos_);
    pos_ += 2;
    return value;
}

uint32_t Reader::readU32(Status& status) {
    if (size_ - pos_ < 4) {
        status = Status::failure(ErrorCode::TlvTruncated, "truncated uint32");
        return 0;
    }
    uint32_t value = readLe32(data_ + pos_);
    pos_ += 4;
    return value;
}

uint64_t Reader::readU64(Status& status) {
    if (size_ - pos_ < 8) {
        status = Status::failure(ErrorCode::TlvTruncated, "truncated uint64");
        return 0;
    }
    uint64_t value = readLe64(data_ + pos_);
    pos_ += 8;
    return value;
}

Bytes Reader::readBytes(size_t length, Status& status) {
    if (length > options_.max_element_bytes || length > size_ - pos_) {
        status = Status::failure(ErrorCode::TlvInvalidLength, "invalid TLV length");
        return {};
    }
    Bytes value = bytesFrom(data_ + pos_, length);
    pos_ += length;
    return value;
}

Status Reader::readTag(uint8_t control, Tag& tag) {
    Status status;
    switch (control & kTagControlMask) {
        case static_cast<uint8_t>(TagControl::Anonymous):
            tag = Tag::anonymous();
            return Status::success();
        case static_cast<uint8_t>(TagControl::ContextSpecific): {
            uint8_t context_tag = readU8(status);
            if (!status) return status;
            tag = Tag::context(context_tag);
            return Status::success();
        }
        case static_cast<uint8_t>(TagControl::CommonProfile): {
            uint16_t common_tag = readU16(status);
            if (!status) return status;
            tag = Tag::common(common_tag);
            return Status::success();
        }
        default:
            return Status::failure(ErrorCode::TlvUnsupportedTagControl,
                                   "only anonymous, context and common-profile tags are supported");
    }
}

Status Reader::readPayload(Element& element, uint8_t type_code) {
    Status status;
    switch (static_cast<ElementType>(type_code)) {
        case ElementType::Int8:
            element.signed_value = static_cast<int8_t>(readU8(status));
            break;
        case ElementType::UInt8:
            element.unsigned_value = readU8(status);
            break;
        case ElementType::Int16:
            element.signed_value = static_cast<int16_t>(readU16(status));
            break;
        case ElementType::UInt16:
            element.unsigned_value = readU16(status);
            break;
        case ElementType::Int32:
            element.signed_value = static_cast<int32_t>(readU32(status));
            break;
        case ElementType::UInt32:
            element.unsigned_value = readU32(status);
            break;
        case ElementType::Int64: {
            uint64_t raw = readU64(status);
            std::memcpy(&element.signed_value, &raw, sizeof(raw));
            break;
        }
        case ElementType::UInt64:
            element.unsigned_value = readU64(status);
            break;
        case ElementType::Float32: {
            uint32_t raw = readU32(status);
            float value;
            std::memcpy(&value, &raw, sizeof(value));
            element.floating_value = value;
            break;
        }
        case ElementType::Float64: {
            uint64_t raw = readU64(status);
            double value;
            std::memcpy(&value, &raw, sizeof(value));
            element.floating_value = value;
            break;
        }
        case ElementType::BooleanFalse:
            element.boolean_value = false;
            return Status::success();
        case ElementType::BooleanTrue:
            element.boolean_value = true;
            return Status::success();
        case ElementType::Null:
            return Status::success();
        case ElementType::Utf8String1Length:
        case ElementType::Utf8String2Length:
        case ElementType::Utf8String4Length:
        case ElementType::Utf8String8Length:
        case ElementType::ByteString1Length:
        case ElementType::ByteString2Length:
        case ElementType::ByteString4Length:
        case ElementType::ByteString8Length: {
            size_t width = 0;
            uint64_t length = 0;
            if (type_code >= static_cast<uint8_t>(ElementType::Utf8String1Length) &&
                type_code <= static_cast<uint8_t>(ElementType::Utf8String8Length)) {
                width = static_cast<size_t>(1)
                        << (type_code - static_cast<uint8_t>(ElementType::Utf8String1Length));
            } else {
                width = static_cast<size_t>(1)
                        << (type_code - static_cast<uint8_t>(ElementType::ByteString1Length));
            }
            if (width == 1) length = readU8(status);
            else if (width == 2) length = readU16(status);
            else if (width == 4) length = readU32(status);
            else length = readU64(status);
            if (!status) return status;
            Bytes payload = readBytes(static_cast<size_t>(length), status);
            if (!status) return status;
            if (type_code >= static_cast<uint8_t>(ElementType::Utf8String1Length) &&
                type_code <= static_cast<uint8_t>(ElementType::Utf8String8Length)) {
                if (!isValidUtf8(payload.data(), payload.size()))
                    return Status::failure(ErrorCode::TlvInvalidValue, "invalid UTF-8 string");
                element.string_value.assign(reinterpret_cast<const char*>(payload.data()),
                                             payload.size());
            } else {
                element.bytes_value = std::move(payload);
            }
            return Status::success();
        }
        case ElementType::Structure:
        case ElementType::Array:
        case ElementType::Path:
            return Status::failure(ErrorCode::TlvInvalidControl,
                                   "container payload is parsed by the container reader");
        case ElementType::EndOfContainer:
            return Status::failure(ErrorCode::TlvInvalidControl,
                                   "EndOfContainer must be handled as a container terminator");
    }
    return status;
}

Status Reader::readContainerChildren(Element& container, size_t child_depth, bool structure) {
    while (pos_ < size_) {
        Element child;
        Status status = readElement(child, child_depth);
        if (!status) return status;
        if (child.type == ElementType::EndOfContainer) return Status::success();

        if (structure) {
            if (child.tag.kind == TagKind::Anonymous)
                return Status::failure(ErrorCode::TlvInvalidValue,
                                       "structure members must carry a tag");
            if (child.tag.kind == TagKind::ContextSpecific) {
                for (const Element& existing : container.children) {
                    if (existing.tag == child.tag)
                        return Status::failure(ErrorCode::TlvDuplicateContextTag,
                                               "duplicate context-specific tag in structure");
                }
            }
        } else if (child.tag.kind != TagKind::Anonymous) {
            return Status::failure(ErrorCode::TlvInvalidValue,
                                   "array members must use anonymous tags");
        }
        container.children.push_back(std::move(child));
    }
    return Status::failure(ErrorCode::TlvUnclosedContainer, "container is missing EndOfContainer");
}

Status Reader::readElement(Element& element, size_t depth) {
    if (depth > options_.max_container_depth)
        return Status::failure(ErrorCode::TlvDepthExceeded, "TLV nesting depth exceeded");

    element.wire_offset = pos_;
    Status status;
    uint8_t control = readU8(status);
    if (!status) return status;

    uint8_t type_code = control & kElementTypeMask;
    element.type = static_cast<ElementType>(type_code);

    if (element.type == ElementType::EndOfContainer) {
        if (control != kEndOfContainerControl)
            return Status::failure(ErrorCode::TlvInvalidControl,
                                   "EndOfContainer has tag-control bits set");
        element.wire_length = 1;
        return Status::success();
    }

    status = readTag(control, element.tag);
    if (!status) return status;

    if (element.type == ElementType::Structure || element.type == ElementType::Array) {
        status = readContainerChildren(element, depth + 1,
                                       element.type == ElementType::Structure);
    } else {
        status = readPayload(element, type_code);
    }
    if (!status) return status;
    element.wire_length = pos_ - element.wire_offset;
    return Status::success();
}

Status Reader::parseRoot(Element& root) {
    root = Element{};
    Status status = readElement(root, 0);
    if (!status) return status;
    if (root.type == ElementType::EndOfContainer)
        return Status::failure(ErrorCode::TlvInvalidControl, "root cannot be EndOfContainer");
    if (pos_ != size_)
        return Status::failure(ErrorCode::TlvTrailingBytes, "trailing bytes after root TLV");
    return Status::success();
}

Status Reader::parseDocument(std::vector<Element>& roots) {
    while (pos_ < size_) {
        Element root;
        Status status = readElement(root, 0);
        if (!status) return status;
        if (root.type == ElementType::EndOfContainer)
            return Status::failure(ErrorCode::TlvInvalidControl,
                                   "unexpected EndOfContainer at document root");
        roots.push_back(std::move(root));
    }
    return Status::success();
}

Status decodeRoot(const Bytes& bytes, Element& root, DecodeOptions options) {
    Reader reader(bytes, options);
    return reader.parseRoot(root);
}

Result<Element> decodeRoot(const Bytes& bytes, DecodeOptions options) {
    Element root;
    Status status = decodeRoot(bytes, root, options);
    if (!status) return Result<Element>(status.error);
    return root;
}

Writer& Writer::writeControl(TagControl tag_control, ElementType type) {
    output_.push_back(static_cast<uint8_t>(static_cast<uint8_t>(tag_control) |
                                           static_cast<uint8_t>(type)));
    return *this;
}

Writer& Writer::writeTag(const Tag& tag) {
    switch (tag.kind) {
        case TagKind::Anonymous:
            break;
        case TagKind::ContextSpecific:
            output_.push_back(static_cast<uint8_t>(tag.value));
            break;
        case TagKind::CommonProfile: {
            uint8_t encoded[2];
            writeLe16(encoded, static_cast<uint16_t>(tag.value));
            output_.insert(output_.end(), encoded, encoded + 2);
            break;
        }
    }
    return *this;
}

namespace {

Writer& writeTaggedControl(Writer& writer, const Tag& tag, ElementType type) {
    return writer.writeControl(static_cast<TagControl>(tagControlBits(tag)), type)
        .writeTag(tag);
}

}  // namespace

Writer& Writer::writeUInt8(Tag tag, uint8_t value) {
    writeTaggedControl(*this, tag, ElementType::UInt8);
    output_.push_back(value);
    return *this;
}

Writer& Writer::writeUInt16(Tag tag, uint16_t value) {
    writeTaggedControl(*this, tag, ElementType::UInt16);
    uint8_t encoded[2];
    writeLe16(encoded, value);
    output_.insert(output_.end(), encoded, encoded + 2);
    return *this;
}

Writer& Writer::writeUInt32(Tag tag, uint32_t value) {
    writeTaggedControl(*this, tag, ElementType::UInt32);
    uint8_t encoded[4];
    writeLe32(encoded, value);
    output_.insert(output_.end(), encoded, encoded + 4);
    return *this;
}

Writer& Writer::writeUInt64(Tag tag, uint64_t value) {
    writeTaggedControl(*this, tag, ElementType::UInt64);
    uint8_t encoded[8];
    writeLe64(encoded, value);
    output_.insert(output_.end(), encoded, encoded + 8);
    return *this;
}

Writer& Writer::writeUInt(Tag tag, uint64_t value) {
    if (value <= std::numeric_limits<uint8_t>::max()) return writeUInt8(tag, static_cast<uint8_t>(value));
    if (value <= std::numeric_limits<uint16_t>::max()) return writeUInt16(tag, static_cast<uint16_t>(value));
    if (value <= std::numeric_limits<uint32_t>::max()) return writeUInt32(tag, static_cast<uint32_t>(value));
    return writeUInt64(tag, value);
}

Writer& Writer::writeInt(Tag tag, int64_t value) {
    if (value >= std::numeric_limits<int8_t>::min() && value <= std::numeric_limits<int8_t>::max()) {
        writeTaggedControl(*this, tag, ElementType::Int8);
        output_.push_back(static_cast<uint8_t>(static_cast<int8_t>(value)));
    } else if (value >= std::numeric_limits<int16_t>::min() &&
               value <= std::numeric_limits<int16_t>::max()) {
        writeTaggedControl(*this, tag, ElementType::Int16);
        uint8_t encoded[2];
        writeLe16(encoded, static_cast<uint16_t>(static_cast<int16_t>(value)));
        output_.insert(output_.end(), encoded, encoded + 2);
    } else if (value >= std::numeric_limits<int32_t>::min() &&
               value <= std::numeric_limits<int32_t>::max()) {
        writeTaggedControl(*this, tag, ElementType::Int32);
        uint8_t encoded[4];
        writeLe32(encoded, static_cast<uint32_t>(static_cast<int32_t>(value)));
        output_.insert(output_.end(), encoded, encoded + 4);
    } else {
        writeTaggedControl(*this, tag, ElementType::Int64);
        uint8_t encoded[8];
        uint64_t raw = static_cast<uint64_t>(value);
        writeLe64(encoded, raw);
        output_.insert(output_.end(), encoded, encoded + 8);
    }
    return *this;
}

Writer& Writer::writeBool(Tag tag, bool value) {
    return writeTaggedControl(*this, tag,
                              value ? ElementType::BooleanTrue : ElementType::BooleanFalse);
}

Writer& Writer::writeNull(Tag tag) {
    return writeTaggedControl(*this, tag, ElementType::Null);
}

Writer& Writer::writeLength(ElementType length_type, size_t length) {
    switch (length_type) {
        case ElementType::ByteString1Length:
        case ElementType::Utf8String1Length:
            output_.push_back(static_cast<uint8_t>(length));
            break;
        case ElementType::ByteString2Length:
        case ElementType::Utf8String2Length: {
            uint8_t encoded[2];
            writeLe16(encoded, static_cast<uint16_t>(length));
            output_.insert(output_.end(), encoded, encoded + 2);
            break;
        }
        case ElementType::ByteString4Length:
        case ElementType::Utf8String4Length: {
            uint8_t encoded[4];
            writeLe32(encoded, static_cast<uint32_t>(length));
            output_.insert(output_.end(), encoded, encoded + 4);
            break;
        }
        default: {
            uint8_t encoded[8];
            writeLe64(encoded, static_cast<uint64_t>(length));
            output_.insert(output_.end(), encoded, encoded + 8);
            break;
        }
    }
    return *this;
}

Writer& Writer::writeBytes(Tag tag, ByteView value) {
    ElementType type;
    if (value.size <= std::numeric_limits<uint8_t>::max())
        type = ElementType::ByteString1Length;
    else if (value.size <= std::numeric_limits<uint16_t>::max())
        type = ElementType::ByteString2Length;
    else if (value.size <= std::numeric_limits<uint32_t>::max())
        type = ElementType::ByteString4Length;
    else
        type = ElementType::ByteString8Length;
    writeTaggedControl(*this, tag, type);
    writeLength(type, value.size);
    output_.insert(output_.end(), value.data, value.data + value.size);
    return *this;
}

Writer& Writer::writeString(Tag tag, std::string_view value) {
    ElementType type;
    if (value.size() <= std::numeric_limits<uint8_t>::max())
        type = ElementType::Utf8String1Length;
    else if (value.size() <= std::numeric_limits<uint16_t>::max())
        type = ElementType::Utf8String2Length;
    else if (value.size() <= std::numeric_limits<uint32_t>::max())
        type = ElementType::Utf8String4Length;
    else
        type = ElementType::Utf8String8Length;
    writeTaggedControl(*this, tag, type);
    writeLength(type, value.size());
    output_.insert(output_.end(), value.data(), value.data() + value.size());
    return *this;
}

Writer& Writer::startStructure(Tag tag) {
    writeTaggedControl(*this, tag, ElementType::Structure);
    container_stack_.push_back(ElementType::Structure);
    return *this;
}

Writer& Writer::startArray(Tag tag) {
    writeTaggedControl(*this, tag, ElementType::Array);
    container_stack_.push_back(ElementType::Array);
    return *this;
}

Writer& Writer::endContainer() {
    if (container_stack_.empty()) {
        // Writer errors are programmer errors; keep the buffer valid and emit no
        // terminator for an unmatched close. Callers use the checked helpers.
        return *this;
    }
    container_stack_.pop_back();
    output_.push_back(kEndOfContainerControl);
    return *this;
}

}  // namespace matter_case::tlv
