#include "evtx_binxml.h"

#include <cstdint>

namespace evtx {

namespace {

constexpr std::uint8_t kTokenFragmentHeader = 0x0F;
constexpr std::uint8_t kTokenEndOfStream = 0x00;
constexpr std::uint8_t kTokenOpenStartElement = 0x01;
constexpr std::uint8_t kTokenCloseStartElement = 0x02;
constexpr std::uint8_t kTokenCloseEmptyElement = 0x03;
constexpr std::uint8_t kTokenEndElement = 0x04;
constexpr std::uint8_t kTokenValue = 0x05;
constexpr std::uint8_t kTokenAttribute = 0x06;
constexpr std::uint8_t kTokenTemplateInstance = 0x0C;
constexpr std::uint8_t kTokenNormalSubstitution = 0x0D;
constexpr std::uint8_t kTokenConditionalSubstitution = 0x0E;
constexpr std::uint8_t kFlagExtended = 0x40;
constexpr std::uint8_t kTokenMask = 0x0F;

EvtxError parseNameString(ByteReader& reader) {
    std::uint16_t charCount = 0;
    if (!reader.readU16(charCount)) {
        return EvtxError::BinXmlMalformed;
    }
    if (charCount == 0U) {
        return EvtxError::BinXmlMalformed;
    }
    const std::size_t byteCount = static_cast<std::size_t>(charCount) * 2U;
    if (!reader.skip(byteCount)) {
        return EvtxError::BinXmlMalformed;
    }
    if (!reader.skip(2)) {
        return EvtxError::BinXmlMalformed;
    }
    return EvtxError::Ok;
}

EvtxError parseElement(ByteReader& reader, BinXmlContext& context);
EvtxError parseAttribute(ByteReader& reader, BinXmlContext& context);
EvtxError parseValue(ByteReader& reader, BinXmlContext& context);
EvtxError parseTemplate(ByteReader& reader, BinXmlContext& context);

EvtxError parseTemplateBody(ByteReader& body, BinXmlContext& context,
                            std::size_t bodyEnd) {
    EvtxError error = parseBinXmlStream(body, context, true);
    if (error != EvtxError::Ok) {
        return error;
    }

    std::uint32_t descriptorCount = 0;
    if (!body.readU32(descriptorCount)) {
        return EvtxError::BinXmlMalformed;
    }
    if (descriptorCount > kMaxSubstitutionDescriptors) {
        return EvtxError::SubstitutionCountTooLarge;
    }
    if (!body.skip(static_cast<std::size_t>(descriptorCount) * 4U)) {
        return EvtxError::BinXmlMalformed;
    }
    if (body.position() > bodyEnd) {
        return EvtxError::BinXmlMalformed;
    }
    return EvtxError::Ok;
}

EvtxError parseTemplate(ByteReader& reader, BinXmlContext& context) {
    if (context.templateDepth >= context.maxDepth) {
        return EvtxError::BinXmlDepthExceeded;
    }

    std::uint8_t unknown1 = 0;
    std::uint32_t templateId = 0;
    std::uint32_t bodyOffset = 0;
    if (!reader.readU8(unknown1) || !reader.readU32(templateId) ||
        !reader.readU32(bodyOffset)) {
        return EvtxError::BinXmlMalformed;
    }
    if (bodyOffset >= context.chunkSize) {
        return EvtxError::BinXmlTemplateOutOfBounds;
    }

    for (std::uint32_t active : context.activeTemplateOffsets) {
        if (active == bodyOffset) {
            return EvtxError::BinXmlTemplateCycle;
        }
    }

    context.activeTemplateOffsets.push_back(bodyOffset);
    ++context.templateDepth;

    const std::size_t bodyLength =
        static_cast<std::size_t>(context.chunkSize) - bodyOffset;
    ByteReader bodyReader(context.chunkBase + bodyOffset, bodyLength);
    const unsigned outerElementDepth = context.elementDepth;
    context.elementDepth = 0;
    const EvtxError error =
        parseTemplateBody(bodyReader, context, bodyLength);
    context.elementDepth = outerElementDepth;

    --context.templateDepth;
    context.activeTemplateOffsets.pop_back();
    return error;
}

EvtxError parseValue(ByteReader& reader, BinXmlContext& context) {
    std::uint8_t token = 0;
    if (!reader.peekU8(token)) {
        return EvtxError::BinXmlMalformed;
    }

    if (token == kTokenNormalSubstitution) {
        return reader.skip(3) ? EvtxError::Ok : EvtxError::BinXmlMalformed;
    }
    if (token == kTokenConditionalSubstitution) {
        return reader.skip(4) ? EvtxError::Ok : EvtxError::BinXmlMalformed;
    }
    if (token == kTokenTemplateInstance) {
        std::uint8_t consumed = 0;
        if (!reader.readU8(consumed)) {
            return EvtxError::BinXmlMalformed;
        }
        return parseTemplate(reader, context);
    }
    if (token == kTokenValue || token == (kTokenValue | kFlagExtended)) {
        std::uint8_t consumed = 0;
        if (!reader.readU8(consumed)) {
            return EvtxError::BinXmlMalformed;
        }
        if (consumed == (kTokenValue | kFlagExtended)) {
            std::uint16_t extraSize = 0;
            if (!reader.readU16(extraSize)) {
                return EvtxError::BinXmlMalformed;
            }
            if (!reader.skip(static_cast<std::size_t>(extraSize))) {
                return EvtxError::BinXmlMalformed;
            }
        }
        return parseNameString(reader);
    }
    return EvtxError::BinXmlUnknownToken;
}

EvtxError parseAttribute(ByteReader& reader, BinXmlContext& context) {
    std::uint8_t token = 0;
    if (!reader.readU8(token)) {
        return EvtxError::BinXmlMalformed;
    }
    if (token != kTokenAttribute && token != (kTokenAttribute | kFlagExtended)) {
        return EvtxError::BinXmlUnknownToken;
    }
    if (token == (kTokenAttribute | kFlagExtended)) {
        std::uint16_t extraSize = 0;
        if (!reader.readU16(extraSize) ||
            !reader.skip(static_cast<std::size_t>(extraSize))) {
            return EvtxError::BinXmlMalformed;
        }
    }
    EvtxError error = parseNameString(reader);
    if (error != EvtxError::Ok) {
        return error;
    }
    return parseValue(reader, context);
}

EvtxError parseElement(ByteReader& reader, BinXmlContext& context) {
    std::uint8_t token = 0;
    if (!reader.readU8(token)) {
        return EvtxError::BinXmlMalformed;
    }
    if (token != kTokenOpenStartElement &&
        token != (kTokenOpenStartElement | kFlagExtended)) {
        return EvtxError::BinXmlUnknownToken;
    }
    if (token == (kTokenOpenStartElement | kFlagExtended)) {
        std::uint16_t extraSize = 0;
        if (!reader.readU16(extraSize) ||
            !reader.skip(static_cast<std::size_t>(extraSize))) {
            return EvtxError::BinXmlMalformed;
        }
    }

    EvtxError error = parseNameString(reader);
    if (error != EvtxError::Ok) {
        return error;
    }

    if (context.elementDepth >= context.maxDepth) {
        return EvtxError::BinXmlDepthExceeded;
    }
    ++context.elementDepth;

    while (true) {
        std::uint8_t nextToken = 0;
        if (!reader.peekU8(nextToken)) {
            --context.elementDepth;
            return EvtxError::BinXmlMalformed;
        }
        if (nextToken == kTokenAttribute ||
            nextToken == (kTokenAttribute | kFlagExtended)) {
            error = parseAttribute(reader, context);
            if (error != EvtxError::Ok) {
                --context.elementDepth;
                return error;
            }
            continue;
        }
        break;
    }

    std::uint8_t structureToken = 0;
    if (!reader.readU8(structureToken)) {
        --context.elementDepth;
        return EvtxError::BinXmlMalformed;
    }

    if (structureToken == kTokenCloseEmptyElement) {
        --context.elementDepth;
        return EvtxError::Ok;
    }
    if (structureToken != kTokenCloseStartElement) {
        --context.elementDepth;
        return EvtxError::BinXmlMalformed;
    }

    while (true) {
        std::uint8_t nextToken = 0;
        if (!reader.peekU8(nextToken)) {
            --context.elementDepth;
            return EvtxError::BinXmlMalformed;
        }
        if (nextToken == kTokenEndElement) {
            if (!reader.skip(1)) {
                --context.elementDepth;
                return EvtxError::BinXmlMalformed;
            }
            --context.elementDepth;
            return EvtxError::Ok;
        }

        const std::uint8_t baseToken = static_cast<std::uint8_t>(nextToken & kTokenMask);
        if (baseToken == kTokenOpenStartElement) {
            error = parseElement(reader, context);
        } else if (baseToken == kTokenValue) {
            error = parseValue(reader, context);
        } else if (baseToken == kTokenAttribute) {
            error = parseAttribute(reader, context);
        } else if (nextToken == kTokenTemplateInstance) {
            std::uint8_t consumed = 0;
            if (!reader.readU8(consumed)) {
                --context.elementDepth;
                return EvtxError::BinXmlMalformed;
            }
            error = parseTemplate(reader, context);
        } else if (nextToken == kTokenNormalSubstitution) {
            error = reader.skip(3) ? EvtxError::Ok : EvtxError::BinXmlMalformed;
        } else if (nextToken == kTokenConditionalSubstitution) {
            error = reader.skip(4) ? EvtxError::Ok : EvtxError::BinXmlMalformed;
        } else if (nextToken == kTokenFragmentHeader) {
            error = reader.skip(5) ? EvtxError::Ok : EvtxError::BinXmlMalformed;
        } else {
            error = EvtxError::BinXmlUnknownToken;
        }
        if (error != EvtxError::Ok) {
            --context.elementDepth;
            return error;
        }
    }
}

}  // namespace

EvtxError parseBinXmlStream(ByteReader& reader, BinXmlContext& context,
                            bool requireEndOfStream) noexcept {
    while (!reader.eof()) {
        std::uint8_t token = 0;
        if (!reader.peekU8(token)) {
            return EvtxError::BinXmlMalformed;
        }

        if (token == kTokenEndOfStream) {
            if (context.elementDepth != 0U) {
                return EvtxError::BinXmlUnbalanced;
            }
            if (requireEndOfStream) {
                return EvtxError::Ok;
            }
            if (!reader.skip(1)) {
                return EvtxError::BinXmlMalformed;
            }
            return EvtxError::Ok;
        }
        if (token == kTokenFragmentHeader) {
            if (!reader.skip(5)) {
                return EvtxError::BinXmlMalformed;
            }
            continue;
        }

        const std::uint8_t baseToken = static_cast<std::uint8_t>(token & kTokenMask);
        EvtxError error = EvtxError::Ok;
        if (baseToken == kTokenOpenStartElement) {
            error = parseElement(reader, context);
        } else if (baseToken == kTokenValue) {
            error = parseValue(reader, context);
        } else if (baseToken == kTokenAttribute) {
            error = parseAttribute(reader, context);
        } else if (token == kTokenTemplateInstance) {
            std::uint8_t consumed = 0;
            if (!reader.readU8(consumed)) {
                return EvtxError::BinXmlMalformed;
            }
            error = parseTemplate(reader, context);
        } else if (token == kTokenNormalSubstitution) {
            error = reader.skip(3) ? EvtxError::Ok : EvtxError::BinXmlMalformed;
        } else if (token == kTokenConditionalSubstitution) {
            error = reader.skip(4) ? EvtxError::Ok : EvtxError::BinXmlMalformed;
        } else if (token == kTokenCloseStartElement ||
                   token == kTokenCloseEmptyElement ||
                   token == kTokenEndElement) {
            error = EvtxError::BinXmlUnbalanced;
        } else {
            error = EvtxError::BinXmlUnknownToken;
        }
        if (error != EvtxError::Ok) {
            return error;
        }
    }

    if (context.elementDepth != 0U) {
        return EvtxError::BinXmlUnbalanced;
    }
    if (requireEndOfStream) {
        return EvtxError::BinXmlMalformed;
    }
    return EvtxError::Ok;
}

EvtxError parseBinXmlPayload(const std::uint8_t* payload, std::size_t payloadSize,
                             const std::uint8_t* chunkBase, std::size_t chunkSize,
                             const EvtxParseOptions& options) noexcept {
    if (payload == nullptr || chunkBase == nullptr || payloadSize == 0U) {
        return EvtxError::NullInput;
    }
    const std::size_t payloadOffset = static_cast<std::size_t>(payload - chunkBase);
    if (payload < chunkBase || payloadOffset > chunkSize ||
        payloadSize > chunkSize - payloadOffset) {
        return EvtxError::BinXmlMalformed;
    }

    BinXmlContext context{chunkBase, chunkSize,
                          options.maxNestingDepth == 0U ? kDefaultMaxDepth
                                                       : options.maxNestingDepth,
                          0U, 0U, {}};
    context.activeTemplateOffsets.reserve(64);
    ByteReader reader(payload, payloadSize);
    return parseBinXmlStream(reader, context, false);
}

}  // namespace evtx
