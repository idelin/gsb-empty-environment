#include "amf3/parser.hpp"

#include <cstring>
#include <limits>
#include <stdexcept>
#include <unordered_set>
#include <utility>

#include "amf3/markers.hpp"
#include "amf3/writer.hpp"
#include "amf3/u29.hpp"
#include "amf3/utf8.hpp"

namespace amf3 {

namespace {

// Bounded big-endian byte cursor.  Every access is checked against the input
// extent; no parse routine can read past the supplied buffer.
class Cursor {
public:
    Cursor(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}

    std::size_t position() const noexcept { return pos_; }
    std::size_t remaining() const noexcept { return size_ - pos_; }

    std::uint8_t readU8() {
        if (pos_ >= size_) {
            throw Amf3Error(ErrorCode::TruncatedInput, pos_,
                            "unexpected end of input while reading a byte");
        }
        return data_[pos_++];
    }

    std::uint32_t readU29() {
        const U29Result decoded = decodeU29(data_ + pos_, size_ - pos_);
        if (!decoded.ok) {
            throw Amf3Error(decoded.error == ErrorCode::Ok ? ErrorCode::TruncatedInput
                                                           : decoded.error,
                            pos_, "truncated or malformed U29 variable-length integer");
        }
        pos_ += decoded.length;
        return decoded.value;
    }

    const std::uint8_t* readBytes(std::size_t count) {
        if (count > remaining()) {
            throw Amf3Error(ErrorCode::TruncatedInput, pos_,
                            "declared payload extends past the end of the input");
        }
        const std::uint8_t* pointer = data_ + pos_;
        pos_ += count;
        return pointer;
    }

    double readF64Be() {
        const std::uint8_t* pointer = readBytes(8);
        std::uint64_t bits = 0;
        for (int index = 0; index < 8; ++index) {
            bits = (bits << 8) | static_cast<std::uint64_t>(pointer[index]);
        }
        double value = 0.0;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }

private:
    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t pos_ = 0;
};

struct TraitsInfo {
    std::string className;
    std::vector<std::string> names;
    bool dynamic = false;
    bool externalizable = false;
};

struct ObjectRefEntry {
    std::shared_ptr<Value> value;
    bool complete = false;  // false while the referenced object is being built
};

// Checked non-negative multiplication for length/stride arithmetic.
bool checkedMultiply(std::size_t left, std::size_t right, std::size_t& result) noexcept {
    if (left != 0 && right > std::numeric_limits<std::size_t>::max() / left) {
        return false;
    }
    result = left * right;
    return true;
}

class Decoder : public ExternalizableReader {
public:
    Decoder(const std::uint8_t* data, std::size_t size, ParseOptions options)
        : cursor_(data, size),
          options_(std::move(options)),
          dialect_(options_.dialect == Dialect::Auto ? Dialect::Streaming
                                                     : options_.dialect) {}

    std::shared_ptr<Value> decodeValue();

    std::size_t position() const noexcept { return cursor_.position(); }
    std::size_t remainingBytes() const noexcept { return cursor_.remaining(); }

    // ExternalizableReader implementation (trusted handler hook).
    std::uint8_t readU8() override { return cursor_.readU8(); }
    std::uint32_t readU29() override { return cursor_.readU29(); }
    std::string readRawBytes(std::size_t count) override {
        const std::uint8_t* pointer = cursor_.readBytes(count);
        return std::string(reinterpret_cast<const char*>(pointer), count);
    }
    std::size_t remaining() const override { return cursor_.remaining(); }
    std::shared_ptr<Value> readAmf3Value() override { return decodeValue(); }

private:
    Cursor cursor_;
    ParseOptions options_;
    Dialect dialect_;

    std::vector<std::string> stringTable_;
    std::vector<ObjectRefEntry> objectTable_;
    std::vector<TraitsInfo> traitsTable_;

    std::size_t depth_ = 0;
    std::size_t nodeCount_ = 0;

    std::shared_ptr<Value> makeNode(Type type) {
        auto node = std::make_shared<Value>();
        node->type = type;
        return node;
    }

    void accountNode() {
        if (++nodeCount_ > options_.maxNodes) {
            throw Amf3Error(ErrorCode::LimitExceeded, cursor_.position(),
                            "total decoded node budget exceeded (compound amplification)");
        }
    }

    void checkMemberBudget(std::size_t currentCount) {
        if (currentCount > options_.maxContainerMembers) {
            throw Amf3Error(ErrorCode::LimitExceeded, cursor_.position(),
                            "container member count exceeds the configured budget");
        }
    }

    std::string readStringVr() {
        const std::uint32_t header = cursor_.readU29();
        if ((header & 0x1u) == 0) {
            const std::uint32_t index = header >> 1;
            if (index >= stringTable_.size()) {
                throw Amf3Error(ErrorCode::ReferenceOutOfRange, cursor_.position(),
                                "string reference index is outside the string reference table");
            }
            return stringTable_[index];
        }

        const std::uint32_t length32 = header >> 1;
        if (static_cast<std::uint64_t>(length32) > options_.maxPayloadBytes) {
            throw Amf3Error(ErrorCode::LimitExceeded, cursor_.position(),
                            "string payload length exceeds the configured byte budget");
        }
        const std::size_t length = static_cast<std::size_t>(length32);
        const std::uint8_t* pointer = cursor_.readBytes(length);
        std::string text(reinterpret_cast<const char*>(pointer), length);

        if (options_.validateUtf8 && !isValidUtf8(text)) {
            throw Amf3Error(ErrorCode::InvalidUtf8, cursor_.position(),
                            "UTF-8-vr payload is not well-formed UTF-8");
        }

        stringTable_.push_back(text);
        return text;
    }

    // Read a name used as an object key, trait member name or class name and
    // apply the name-smuggling policy.
    std::string readName() {
        std::string name = readStringVr();
        if (options_.rejectNulInNames &&
            name.find('\0') != std::string::npos) {
            throw Amf3Error(ErrorCode::UnsafeKey, cursor_.position(),
                            "NUL byte embedded in a key, trait or class name (C-string smuggling)");
        }
        return name;
    }

    std::size_t addBuildingObject(std::shared_ptr<Value> node) {
        objectTable_.push_back(ObjectRefEntry{std::move(node), false});
        return objectTable_.size() - 1;
    }

    void markObjectComplete(std::size_t index) {
        objectTable_[index].complete = true;
    }

    std::shared_ptr<Value> resolveObjectReference(std::uint32_t index) {
        if (index >= objectTable_.size()) {
            throw Amf3Error(ErrorCode::ReferenceOutOfRange, cursor_.position(),
                            "object reference index is outside the object reference table");
        }
        ObjectRefEntry& entry = objectTable_[index];
        if (!entry.complete) {
            throw Amf3Error(ErrorCode::CyclicReference, cursor_.position(),
                            "reference points at an ancestor object still under construction "
                            "(strict acyclic policy)");
        }
        return entry.value;
    }

    // Canonical deterministic byte encoding of a Dictionary key.  Using a
    // hash set of canonical forms makes duplicate detection linear expected
    // time instead of quadratic structural comparison on huge maps.
    std::string canonicalKeyBytes(const Value& key) {
        Encoder encoder(dialect_);
        const std::vector<std::uint8_t> encoded = encoder.encode(key);
        return std::string(reinterpret_cast<const char*>(encoded.data()), encoded.size());
    }

    std::shared_ptr<Value> readStringLike(Type type) {
        auto node = makeNode(type);
        node->text = readStringVr();
        return node;
    }

    std::shared_ptr<Value> readArray() {
        const std::uint32_t header = cursor_.readU29();
        if ((header & 0x1u) == 0) {
            return resolveObjectReference(header >> 1);
        }

        const std::uint32_t denseCount = header >> 1;
        checkMemberBudget(denseCount);

        auto array = makeNode(Type::Array);
        const std::size_t objectIndex = addBuildingObject(array);

        std::size_t associativeCount = 0;
        std::unordered_set<std::string> seenAssociativeKeys;
        while (true) {
            std::string key = readName();
            if (key.empty()) {
                break;  // AMF3 associative section terminator.
            }
            checkMemberBudget(associativeCount + 1);
            if (options_.rejectDuplicateKeys &&
                !seenAssociativeKeys.insert(key).second) {
                throw Amf3Error(ErrorCode::DuplicateKey, cursor_.position(),
                                "duplicate associative array key");
            }
            auto value = decodeValue();
            array->associative.emplace_back(std::move(key), std::move(value));
            ++associativeCount;
        }

        for (std::uint32_t i = 0; i < denseCount; ++i) {
            array->dense.push_back(decodeValue());
        }

        markObjectComplete(objectIndex);
        return array;
    }

    std::shared_ptr<Value> buildObjectInstance(const TraitsInfo& traits) {
        auto object = makeNode(Type::Object);
        object->className = traits.className;
        object->isDynamic = traits.dynamic;
        object->isExternalizable = traits.externalizable;
        const std::size_t objectIndex = addBuildingObject(object);

        if (traits.externalizable) {
            if (!options_.externalizableHandler) {
                throw Amf3Error(ErrorCode::ExternalizableDenied, cursor_.position(),
                                "externalizable object marker encountered without a registered "
                                "trusted external decoder; default-deny");
            }
            ExternalizableContext context;
            context.className = traits.className;
            context.traitNames = traits.names;
            context.dynamic = traits.dynamic;

            std::shared_ptr<Value> handled;
            try {
                handled = options_.externalizableHandler(*this, context);
            } catch (const Amf3Error&) {
                throw;
            } catch (const std::exception& exception) {
                throw Amf3Error(ErrorCode::CallbackError, cursor_.position(),
                                std::string("trusted externalizable decoder failed: ") +
                                    exception.what());
            }
            if (!handled) {
                throw Amf3Error(ErrorCode::CallbackError, cursor_.position(),
                                "externalizable decoder returned a null value");
            }

            objectTable_[objectIndex].value = handled;
            markObjectComplete(objectIndex);
            return handled;
        }

        for (const std::string& name : traits.names) {
            auto child = decodeValue();
            object->sealedMembers.emplace_back(name, std::move(child));
        }

        if (traits.dynamic) {
            std::size_t dynamicCount = 0;
            // Seed with sealed trait names so a dynamic key colliding with a
            // sealed member is rejected as key smuggling/override.
            std::unordered_set<std::string> seenNames;
            for (const std::string& name : traits.names) {
                seenNames.insert(name);
            }
            while (true) {
                std::string key = readName();
                if (key.empty()) {
                    break;  // Dynamic section terminator.
                }
                checkMemberBudget(dynamicCount + 1);
                if (options_.rejectDuplicateKeys && !seenNames.insert(key).second) {
                    throw Amf3Error(ErrorCode::DuplicateKey, cursor_.position(),
                                    "duplicate dynamic object key (or collision with a sealed trait)");
                }
                auto child = decodeValue();
                object->dynamicMembers.emplace_back(std::move(key), std::move(child));
                ++dynamicCount;
            }
        }

        markObjectComplete(objectIndex);
        return object;
    }

    std::shared_ptr<Value> readObject() {
        const std::uint32_t header = cursor_.readU29();

        if (usesTwoBitObjectHeader(dialect_)) {
            // Streaming / spec three-way Object header.
            if ((header & 0x1u) == 0) {
                return resolveObjectReference(header >> 1);
            }
            if ((header & 0x2u) == 0) {
                const std::uint32_t traitIndex = header >> 2;
                if (traitIndex >= traitsTable_.size()) {
                    throw Amf3Error(ErrorCode::ReferenceOutOfRange, cursor_.position(),
                                    "traits reference index is outside the traits reference table");
                }
                const TraitsInfo traits = traitsTable_[traitIndex];  // Copy: table may grow.
                return buildObjectInstance(traits);
            }

            TraitsInfo traits;
            traits.externalizable = (header & 0x4u) != 0;
            traits.dynamic = (header & 0x8u) != 0;
            const std::uint32_t memberCount = header >> 4;
            if (memberCount > options_.maxTraitMembers) {
                throw Amf3Error(ErrorCode::TraitCountExceeded, cursor_.position(),
                                "inline traits declare more sealed members than the budget allows");
            }
            traits.className = readName();
            traits.names.reserve(memberCount);
            for (std::uint32_t i = 0; i < memberCount; ++i) {
                std::string name = readName();
                if (options_.rejectDuplicateKeys) {
                    for (const std::string& existing : traits.names) {
                        if (existing == name) {
                            throw Amf3Error(ErrorCode::DuplicateKey, cursor_.position(),
                                            "duplicate sealed trait member name");
                        }
                    }
                }
                traits.names.push_back(std::move(name));
            }
            traitsTable_.push_back(traits);
            return buildObjectInstance(traits);
        }

        // AdobeClassic compact one-bit Object header.
        if ((header & 0x1u) == 0) {
            return resolveObjectReference(header >> 1);
        }

        TraitsInfo traits;
        traits.externalizable = (header & 0x2u) != 0;
        traits.dynamic = (header & 0x4u) != 0;
        const std::uint32_t memberCount = header >> 3;
        if (memberCount > options_.maxTraitMembers) {
            throw Amf3Error(ErrorCode::TraitCountExceeded, cursor_.position(),
                            "inline traits declare more sealed members than the budget allows");
        }
        traits.className = readName();
        traits.names.reserve(memberCount);
        for (std::uint32_t i = 0; i < memberCount; ++i) {
            std::string name = readName();
            if (options_.rejectDuplicateKeys) {
                for (const std::string& existing : traits.names) {
                    if (existing == name) {
                        throw Amf3Error(ErrorCode::DuplicateKey, cursor_.position(),
                                        "duplicate sealed trait member name");
                    }
                }
            }
            traits.names.push_back(std::move(name));
        }
        traitsTable_.push_back(traits);
        return buildObjectInstance(traits);
    }

    std::shared_ptr<Value> readDate() {
        const std::uint32_t header = cursor_.readU29();
        if ((header & 0x1u) == 0) {
            return resolveObjectReference(header >> 1);
        }
        auto node = makeNode(Type::Date);
        const std::size_t objectIndex = addBuildingObject(node);
        node->number = cursor_.readF64Be();
        markObjectComplete(objectIndex);
        return node;
    }

    std::shared_ptr<Value> readByteArray() {
        const std::uint32_t header = cursor_.readU29();
        if ((header & 0x1u) == 0) {
            return resolveObjectReference(header >> 1);
        }
        const std::uint32_t length = header >> 1;
        if (static_cast<std::uint64_t>(length) > options_.maxPayloadBytes) {
            throw Amf3Error(ErrorCode::LimitExceeded, cursor_.position(),
                            "ByteArray length exceeds the configured byte budget");
        }
        auto node = makeNode(Type::ByteArray);
        const std::size_t objectIndex = addBuildingObject(node);
        const std::uint8_t* pointer = cursor_.readBytes(static_cast<std::size_t>(length));
        node->bytes.assign(pointer, pointer + length);
        markObjectComplete(objectIndex);
        return node;
    }

    std::shared_ptr<Value> readVector(Type type) {
        const std::uint32_t header = cursor_.readU29();
        if ((header & 0x1u) == 0) {
            return resolveObjectReference(header >> 1);
        }

        const std::uint32_t count = header >> 1;
        checkMemberBudget(count);

        const std::uint8_t fixedFlag = cursor_.readU8();
        if (fixedFlag > 1) {
            throw Amf3Error(ErrorCode::InvalidFlag, cursor_.position() - 1,
                            "Vector fixed flag must be 0 or 1");
        }

        auto node = makeNode(type);
        const std::size_t objectIndex = addBuildingObject(node);

        switch (type) {
            case Type::VectorDouble: {
                std::size_t requiredBytes = 0;
                if (!checkedMultiply(static_cast<std::size_t>(count), 8u, requiredBytes)) {
                    throw Amf3Error(ErrorCode::LengthOutOfBounds, cursor_.position(),
                                    "Vector<double> length * element size overflows size_t");
                }
                if (requiredBytes > cursor_.remaining()) {
                    throw Amf3Error(ErrorCode::TruncatedInput, cursor_.position(),
                                    "Vector<double> declared element data exceeds input length");
                }
                node->vectorDouble.reserve(count);
                for (std::uint32_t i = 0; i < count; ++i) {
                    node->vectorDouble.push_back(cursor_.readF64Be());
                }
                break;
            }
            case Type::VectorInt:
                node->vectorInt.reserve(count);
                for (std::uint32_t i = 0; i < count; ++i) {
                    node->vectorInt.push_back(signExtendS29(cursor_.readU29()));
                }
                break;
            case Type::VectorUInt:
                node->vectorUInt.reserve(count);
                for (std::uint32_t i = 0; i < count; ++i) {
                    node->vectorUInt.push_back(cursor_.readU29());
                }
                break;
            case Type::VectorObject:
                node->vectorObject.reserve(count);
                for (std::uint32_t i = 0; i < count; ++i) {
                    node->vectorObject.push_back(decodeValue());
                }
                break;
            default:
                throw Amf3Error(ErrorCode::InternalError, cursor_.position(),
                                "readVector called with a non-vector type");
        }

        markObjectComplete(objectIndex);
        return node;
    }

    std::shared_ptr<Value> readDictionary() {
        const std::uint32_t header = cursor_.readU29();
        if ((header & 0x1u) == 0) {
            return resolveObjectReference(header >> 1);
        }

        const std::uint32_t count = header >> 1;
        checkMemberBudget(count);

        const std::uint8_t weakKeysFlag = cursor_.readU8();
        if (weakKeysFlag > 1) {
            throw Amf3Error(ErrorCode::InvalidFlag, cursor_.position() - 1,
                            "Dictionary weak-keys flag must be 0 or 1");
        }

        auto node = makeNode(Type::Dictionary);
        node->weakKeys = (weakKeysFlag == 1);
        const std::size_t objectIndex = addBuildingObject(node);

        std::unordered_set<std::string> seenDictionaryKeys;
        for (std::uint32_t i = 0; i < count; ++i) {
            auto key = decodeValue();
            auto value = decodeValue();
            if (options_.rejectDuplicateKeys) {
                if (key) {
                    const std::string canonical = canonicalKeyBytes(*key);
                    if (!seenDictionaryKeys.insert(canonical).second) {
                        throw Amf3Error(ErrorCode::DuplicateKey, cursor_.position(),
                                        "duplicate Dictionary key");
                    }
                }
            }
            node->dictionary.push_back(Value::DictionaryEntry{std::move(key),
                                                                std::move(value)});
        }

        markObjectComplete(objectIndex);
        return node;
    }
};

struct DepthGuard {
    std::size_t& depth;
    ~DepthGuard() { --depth; }
};

std::shared_ptr<Value> Decoder::decodeValue() {
    if (depth_ >= options_.maxDepth) {
        throw Amf3Error(ErrorCode::LimitExceeded, cursor_.position(),
                        "AMF3 nesting depth limit exceeded (container recursion bomb)");
    }
    ++depth_;
    DepthGuard guard{depth_};
    accountNode();

    const std::size_t tagOffset = cursor_.position();
    const std::uint8_t tag = cursor_.readU8();
    const std::optional<Type> type = typeForMarker(dialect_, tag);
    if (!type.has_value()) {
        throw Amf3Error(ErrorCode::UnknownMarker, tagOffset,
                        "unknown or unsupported AMF3 type marker for the selected dialect");
    }

    switch (*type) {
        case Type::Undefined:
            return makeNode(Type::Undefined);
        case Type::Null:
            return makeNode(Type::Null);
        case Type::Boolean: {
            auto node = makeNode(Type::Boolean);
            if (dialect_ == Dialect::AdobeClassic) {
                const std::uint8_t payload = cursor_.readU8();
                if (payload > 1) {
                    throw Amf3Error(ErrorCode::InvalidBoolean, cursor_.position() - 1,
                                    "AdobeClassic boolean payload byte must be 0 or 1");
                }
                node->boolean = (payload != 0);
            } else {
                node->boolean = streamingBooleanValue(tag);
            }
            return node;
        }
        case Type::Integer: {
            auto node = makeNode(Type::Integer);
            node->integer = signExtendS29(cursor_.readU29());
            return node;
        }
        case Type::Double: {
            auto node = makeNode(Type::Double);
            node->number = cursor_.readF64Be();
            return node;
        }
        case Type::String:
        case Type::XmlDocument:
        case Type::Xml:
            return readStringLike(*type);
        case Type::Date:
            return readDate();
        case Type::Array:
            return readArray();
        case Type::Object:
            return readObject();
        case Type::ByteArray:
            return readByteArray();
        case Type::VectorInt:
        case Type::VectorUInt:
        case Type::VectorDouble:
        case Type::VectorObject:
            return readVector(*type);
        case Type::Dictionary:
            return readDictionary();
    }

    throw Amf3Error(ErrorCode::InternalError, tagOffset, "unhandled AMF3 value type");
}

std::pair<Value, std::size_t> decodeAll(const std::uint8_t* data, std::size_t size,
                                        const ParseOptions& options) {
    if (data == nullptr || size == 0) {
        throw Amf3Error(ErrorCode::EmptyInput, 0, "empty AMF3 payload");
    }

    Decoder decoder(data, size, options);
    std::shared_ptr<Value> root = decoder.decodeValue();
    if (options.requireFullConsumption && decoder.remainingBytes() != 0) {
        throw Amf3Error(ErrorCode::TrailingBytes, decoder.position(),
                        "unparsed trailing bytes after the single AMF3 value");
    }
    return {*root, decoder.position()};
}

Value parseWithDialectRetry(const std::uint8_t* data, std::size_t size,
                             const ParseOptions& options) {
    ParseOptions streamingOptions = options;
    streamingOptions.dialect = Dialect::Streaming;
    Amf3Error streamingFailure(ErrorCode::InternalError, 0, "no Streaming attempt made");

    try {
        return decodeAll(data, size, streamingOptions).first;
    } catch (const Amf3Error& error) {
        streamingFailure = error;
    }

    ParseOptions adobeOptions = options;
    adobeOptions.dialect = Dialect::AdobeClassic;
    try {
        return decodeAll(data, size, adobeOptions).first;
    } catch (const Amf3Error&) {
        throw streamingFailure;
    }
}

}  // namespace

const char* errorMessage(ErrorCode code) noexcept {
    return errorCodeName(code);
}

Value parse(const std::uint8_t* data, std::size_t size, const ParseOptions& options) {
    if (options.dialect == Dialect::Auto) {
        return parseWithDialectRetry(data, size, options);
    }
    return decodeAll(data, size, options).first;
}

Value parse(const std::vector<std::uint8_t>& buffer, const ParseOptions& options) {
    return parse(buffer.data(), buffer.size(), options);
}

Value parse(std::string_view bytes, const ParseOptions& options) {
    return parse(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size(), options);
}

ParseOutcome parseSafe(const std::uint8_t* data, std::size_t size,
                       const ParseOptions& options) {
    ParseOutcome outcome;
    try {
        outcome.value = parse(data, size, options);
        outcome.ok = true;
        outcome.consumed = size;
    } catch (const Amf3Error& error) {
        outcome.error = error.info();
    } catch (const std::exception& exception) {
        outcome.error = ErrorInfo{ErrorCode::InternalError, 0, exception.what()};
    }
    return outcome;
}

ParseOutcome parseSafe(const std::vector<std::uint8_t>& buffer,
                       const ParseOptions& options) {
    return parseSafe(buffer.data(), buffer.size(), options);
}

ParseOutcome parseSafe(std::string_view bytes, const ParseOptions& options) {
    return parseSafe(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size(),
                     options);
}

}  // namespace amf3
