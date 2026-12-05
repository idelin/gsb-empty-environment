#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace dcmtest {

using Bytes = std::vector<std::uint8_t>;

constexpr std::uint32_t kUndefined = 0xFFFFFFFFu;
constexpr std::uint16_t kItemTagGroup = 0xFFFEu;
constexpr std::uint16_t kItemTagElement = 0xE000u;
constexpr std::uint16_t kItemDelimElement = 0xE00Du;
constexpr std::uint16_t kSeqDelimElement = 0xE0DDu;

inline void putU16(Bytes& out, std::uint16_t value, bool bigEndian) {
    if (bigEndian) {
        out.push_back(static_cast<std::uint8_t>(value >> 8));
        out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
    } else {
        out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
        out.push_back(static_cast<std::uint8_t>(value >> 8));
    }
}

inline void putU32(Bytes& out, std::uint32_t value, bool bigEndian) {
    if (bigEndian) {
        out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
    } else {
        out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFu));
    }
}

inline void putTag(Bytes& out, std::uint16_t group, std::uint16_t element, bool bigEndian) {
    putU16(out, group, bigEndian);
    putU16(out, element, bigEndian);
}

inline void appendBytes(Bytes& out, const void* data, std::size_t size) {
    const auto* pointer = static_cast<const std::uint8_t*>(data);
    out.insert(out.end(), pointer, pointer + size);
}

inline void appendString(Bytes& out, const std::string& text) {
    appendBytes(out, text.data(), text.size());
}

inline Bytes uiValue(const std::string& uid) {
    Bytes value(uid.begin(), uid.end());
    if ((value.size() & 1u) != 0) {
        value.push_back(0x00);
    }
    return value;
}

inline Bytes textValue(const std::string& text, char padding = ' ') {
    Bytes value(text.begin(), text.end());
    if ((value.size() & 1u) != 0) {
        value.push_back(static_cast<std::uint8_t>(padding));
    }
    return value;
}

inline Bytes u16Value(std::uint16_t value, bool bigEndian) {
    Bytes result;
    putU16(result, value, bigEndian);
    return result;
}

inline Bytes u32Value(std::uint32_t value, bool bigEndian) {
    Bytes result;
    putU32(result, value, bigEndian);
    return result;
}

inline void addExplicitShort(Bytes& out, std::uint16_t group, std::uint16_t element,
                             const std::string& vr, const Bytes& value, bool bigEndian = false) {
    putTag(out, group, element, bigEndian);
    appendString(out, vr);
    putU16(out, static_cast<std::uint16_t>(value.size()), bigEndian);
    appendBytes(out, value.data(), value.size());
}

inline void addExplicitLongHeader(Bytes& out, std::uint16_t group, std::uint16_t element,
                                  const std::string& vr, bool bigEndian,
                                  std::uint16_t reserved, std::uint32_t length) {
    putTag(out, group, element, bigEndian);
    appendString(out, vr);
    out.push_back(static_cast<std::uint8_t>((reserved >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(reserved & 0xFFu));
    putU32(out, length, bigEndian);
}

inline void addExplicitLong(Bytes& out, std::uint16_t group, std::uint16_t element,
                             const std::string& vr, const Bytes& value, bool bigEndian = false,
                             std::uint16_t reserved = 0) {
    addExplicitLongHeader(out, group, element, vr, bigEndian, reserved,
                          static_cast<std::uint32_t>(value.size()));
    appendBytes(out, value.data(), value.size());
}

inline void addImplicitElement(Bytes& out, std::uint16_t group, std::uint16_t element,
                               const Bytes& value, bool bigEndian = false) {
    putTag(out, group, element, bigEndian);
    putU32(out, static_cast<std::uint32_t>(value.size()), bigEndian);
    appendBytes(out, value.data(), value.size());
}

inline void addDelimiter(Bytes& out, std::uint16_t element, bool bigEndian,
                         std::uint32_t length = 0) {
    putTag(out, kItemTagGroup, element, bigEndian);
    putU32(out, length, bigEndian);
}

inline void addDefinedItem(Bytes& out, const Bytes& payload, bool bigEndian) {
    putTag(out, kItemTagGroup, kItemTagElement, bigEndian);
    putU32(out, static_cast<std::uint32_t>(payload.size()), bigEndian);
    appendBytes(out, payload.data(), payload.size());
}

struct FileSpec {
    std::string transferSyntax = "1.2.840.10008.1.2.1";
    std::string sopClassUid = "1.2.840.10008.5.1.4.1.1.2";
    std::string sopInstanceUid = "1.2.3.4.5.6.7.8.9";
    std::string implementationClassUid = "1.2.840.10008.3.1.2.3.4";
    bool zeroPreamble = true;
    std::uint32_t metaGroupLengthOverride = 0;
    Bytes body;
};

inline Bytes buildPart10File(const FileSpec& spec) {
    Bytes file;
    file.resize(128, spec.zeroPreamble ? 0x00 : 0xAA);
    appendString(file, "DICM");

    Bytes meta;
    addExplicitLong(meta, 0x0002, 0x0001, "OB", Bytes{0x00, 0x01}, false);
    addExplicitShort(meta, 0x0002, 0x0002, "UI", uiValue(spec.sopClassUid), false);
    addExplicitShort(meta, 0x0002, 0x0003, "UI", uiValue(spec.sopInstanceUid), false);
    addExplicitShort(meta, 0x0002, 0x0010, "UI", uiValue(spec.transferSyntax), false);
    addExplicitShort(meta, 0x0002, 0x0012, "UI", uiValue(spec.implementationClassUid), false);
    addExplicitShort(meta, 0x0002, 0x0013, "SH", textValue("DGUARD-TEST"), false);

    const std::uint32_t groupLength =
        spec.metaGroupLengthOverride != 0
            ? spec.metaGroupLengthOverride
            : static_cast<std::uint32_t>(meta.size());
    addExplicitShort(file, 0x0002, 0x0000, "UL", u32Value(groupLength, false), false);
    appendBytes(file, meta.data(), meta.size());
    appendBytes(file, spec.body.data(), spec.body.size());
    return file;
}

inline Bytes pixelPattern(std::size_t size, std::uint8_t fill = 0x55) {
    return Bytes(size, fill);
}

inline Bytes compliantExplicitLeBody() {
    Bytes body;
    addExplicitShort(body, 0x0008, 0x0008, "CS", textValue("ORIGINAL"));
    addExplicitShort(body, 0x0008, 0x0016, "UI",
                     uiValue("1.2.840.10008.5.1.4.1.1.2"));
    addExplicitShort(body, 0x0008, 0x0060, "CS", textValue("CT"));

    Bytes itemDataset;
    addExplicitShort(itemDataset, 0x0008, 0x1150, "UI",
                     uiValue("1.2.840.10008.5.1.4.1.1.2"));
    addExplicitShort(itemDataset, 0x0008, 0x1155, "UI",
                     uiValue("1.2.3.4.5.6.7.8.9"));
    Bytes item;
    addDefinedItem(item, itemDataset, false);
    addExplicitLong(body, 0x0008, 0x1115, "SQ", item, false);

    addExplicitShort(body, 0x0009, 0x0010, "LO", textValue("GEMS_IDEN_01"));
    addExplicitShort(body, 0x0009, 0x1001, "LO", textValue("PRIVATE"));
    addExplicitShort(body, 0x0010, 0x0010, "PN", textValue("DOE^JOHN"));
    addExplicitShort(body, 0x0028, 0x0010, "US", u16Value(8, false));
    addExplicitShort(body, 0x0028, 0x0011, "US", u16Value(8, false));
    addExplicitShort(body, 0x0028, 0x0100, "US", u16Value(8, false));
    addExplicitShort(body, 0x0028, 0x0101, "US", u16Value(8, false));
    addExplicitShort(body, 0x0028, 0x0102, "US", u16Value(7, false));
    addExplicitShort(body, 0x0028, 0x0103, "US", u16Value(0, false));

    addExplicitLong(body, 0x7FE0, 0x0010, "OW", pixelPattern(64), false);
    return body;
}

inline Bytes compliantImplicitLeBody() {
    Bytes body;
    addImplicitElement(body, 0x0008, 0x0008, textValue("ORIGINAL"));
    addImplicitElement(body, 0x0008, 0x0016, uiValue("1.2.840.10008.5.1.4.1.1.2"));
    addImplicitElement(body, 0x0008, 0x0060, textValue("CT"));

    Bytes itemDataset;
    addImplicitElement(itemDataset, 0x0008, 0x1150,
                       uiValue("1.2.840.10008.5.1.4.1.1.2"));
    addImplicitElement(itemDataset, 0x0008, 0x1155, uiValue("1.2.3.4.5.6.7.8.9"));

    Bytes undefinedItem;
    putTag(undefinedItem, kItemTagGroup, kItemTagElement, false);
    putU32(undefinedItem, kUndefined, false);
    appendBytes(undefinedItem, itemDataset.data(), itemDataset.size());
    addDelimiter(undefinedItem, kItemDelimElement, false);

    putTag(body, 0x0008, 0x1115, false);
    putU32(body, kUndefined, false);
    appendBytes(body, undefinedItem.data(), undefinedItem.size());
    addDelimiter(body, kSeqDelimElement, false);

    addImplicitElement(body, 0x0009, 0x0010, textValue("GEMS_IDEN_01"));
    addImplicitElement(body, 0x0009, 0x1001, textValue("PRIVATE"));
    addImplicitElement(body, 0x0010, 0x0010, textValue("DOE^JOHN"));
    addImplicitElement(body, 0x0028, 0x0010, u16Value(8, false));
    addImplicitElement(body, 0x0028, 0x0011, u16Value(8, false));
    addImplicitElement(body, 0x0028, 0x0100, u16Value(8, false));
    addImplicitElement(body, 0x0028, 0x0101, u16Value(8, false));
    addImplicitElement(body, 0x0028, 0x0102, u16Value(7, false));
    addImplicitElement(body, 0x0028, 0x0103, u16Value(0, false));

    addImplicitElement(body, 0x7FE0, 0x0010, pixelPattern(64, 0x33));
    return body;
}

inline Bytes compliantBigEndianBody() {
    Bytes body;
    addExplicitShort(body, 0x0008, 0x0008, "CS", textValue("ORIGINAL"), true);
    addExplicitShort(body, 0x0008, 0x0016, "UI",
                     uiValue("1.2.840.10008.5.1.4.1.1.2"), true);

    Bytes itemDataset;
    addExplicitShort(itemDataset, 0x0008, 0x1150, "UI",
                     uiValue("1.2.840.10008.5.1.4.1.1.2"), true);
    addExplicitShort(itemDataset, 0x0008, 0x1155, "UI",
                     uiValue("1.2.3.4.5.6.7.8.9"), true);
    Bytes item;
    addDefinedItem(item, itemDataset, true);
    addExplicitLong(body, 0x0008, 0x1115, "SQ", item, true);

    addExplicitShort(body, 0x0028, 0x0010, "US", u16Value(8, true), true);
    addExplicitShort(body, 0x0028, 0x0011, "US", u16Value(8, true), true);
    addExplicitShort(body, 0x0028, 0x0100, "US", u16Value(16, true), true);
    addExplicitShort(body, 0x0028, 0x0101, "US", u16Value(16, true), true);
    addExplicitShort(body, 0x0028, 0x0102, "US", u16Value(15, true), true);
    addExplicitShort(body, 0x0028, 0x0103, "US", u16Value(0, true), true);

    addExplicitLong(body, 0x7FE0, 0x0010, "OW", pixelPattern(32, 0x7E), true);
    return body;
}

inline Bytes buildCorrectBotStream(const std::vector<Bytes>& fragments, bool emptyBot = false) {
    Bytes stream;
    const std::size_t botLength = emptyBot ? 0u : 4u * fragments.size();
    const std::size_t baseOffset = 8 + botLength;
    std::vector<std::size_t> fragmentTagOffsets;
    std::size_t cursor = baseOffset;
    for (const Bytes& fragment : fragments) {
        fragmentTagOffsets.push_back(cursor);
        cursor += 8 + fragment.size();
    }

    putTag(stream, kItemTagGroup, kItemTagElement, false);
    putU32(stream, static_cast<std::uint32_t>(botLength), false);
    if (!emptyBot) {
        for (std::size_t i = 0; i < fragments.size(); ++i) {
            const std::uint32_t relative =
                static_cast<std::uint32_t>(fragmentTagOffsets[i] - baseOffset);
            putU32(stream, relative, false);
        }
    }
    for (const Bytes& fragment : fragments) {
        addDefinedItem(stream, fragment, false);
    }
    addDelimiter(stream, kSeqDelimElement, false);
    return stream;
}

inline Bytes buildRawBotStream(const Bytes& botValue, const std::vector<Bytes>& fragments,
                               bool addSequenceDelimiter = true) {
    Bytes stream;
    putTag(stream, kItemTagGroup, kItemTagElement, false);
    putU32(stream, static_cast<std::uint32_t>(botValue.size()), false);
    appendBytes(stream, botValue.data(), botValue.size());
    for (const Bytes& fragment : fragments) {
        addDefinedItem(stream, fragment, false);
    }
    if (addSequenceDelimiter) {
        addDelimiter(stream, kSeqDelimElement, false);
    }
    return stream;
}

inline void addEncapsulatedPixelElement(Bytes& body, const Bytes& stream,
                                        const std::string& vr = "OB",
                                        std::uint16_t reserved = 0) {
    addExplicitLongHeader(body, 0x7FE0, 0x0010, vr, false, reserved, kUndefined);
    appendBytes(body, stream.data(), stream.size());
}

inline Bytes encapsulatedBody(const Bytes& stream) {
    Bytes body;
    addExplicitShort(body, 0x0008, 0x0008, "CS", textValue("CT"));
    addExplicitShort(body, 0x0028, 0x0010, "US", u16Value(8, false));
    addExplicitShort(body, 0x0028, 0x0011, "US", u16Value(8, false));
    addExplicitShort(body, 0x0028, 0x0100, "US", u16Value(8, false));
    addExplicitShort(body, 0x0028, 0x0101, "US", u16Value(8, false));
    addExplicitShort(body, 0x0028, 0x0102, "US", u16Value(7, false));
    addExplicitShort(body, 0x0028, 0x0103, "US", u16Value(0, false));
    addEncapsulatedPixelElement(body, stream);
    return body;
}

inline Bytes compliantBotFile() {
    const std::vector<Bytes> fragments = {
        Bytes{0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x4A, 0x46, 0x49, 0x46, 0x00, 0x01},
        Bytes{0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x4A, 0x46, 0x49, 0x46, 0x00, 0x02}};
    const Bytes stream = buildCorrectBotStream(fragments);
    FileSpec spec;
    spec.transferSyntax = "1.2.840.10008.1.2.4.50";
    spec.body = encapsulatedBody(stream);
    return buildPart10File(spec);
}

inline Bytes compliantEmptyBotFile() {
    const std::vector<Bytes> fragments = {Bytes{0xFF, 0xD8, 0xFF, 0xD9, 0x01, 0x02}};
    const Bytes stream = buildCorrectBotStream(fragments, true);
    FileSpec spec;
    spec.transferSyntax = "1.2.840.10008.1.2.4.70";
    spec.body = encapsulatedBody(stream);
    return buildPart10File(spec);
}

inline Bytes buildDeepNestedSqElement(int depth, bool explicitVr, bool bigEndian = false) {
    Bytes inner;
    if (explicitVr) {
        addExplicitShort(inner, 0x0008, 0x0008, "CS", textValue("ORIGINAL"), bigEndian);
    } else {
        addImplicitElement(inner, 0x0008, 0x0008, textValue("ORIGINAL"), bigEndian);
    }

    for (int level = 0; level < depth; ++level) {
        Bytes undefinedItem;
        putTag(undefinedItem, kItemTagGroup, kItemTagElement, bigEndian);
        putU32(undefinedItem, kUndefined, bigEndian);
        appendBytes(undefinedItem, inner.data(), inner.size());
        addDelimiter(undefinedItem, kItemDelimElement, bigEndian);

        Bytes sequence;
        if (explicitVr) {
            addExplicitLongHeader(sequence, 0x0008, 0x1115, "SQ", bigEndian, 0, kUndefined);
        } else {
            putTag(sequence, 0x0008, 0x1115, bigEndian);
            putU32(sequence, kUndefined, bigEndian);
        }
        appendBytes(sequence, undefinedItem.data(), undefinedItem.size());
        addDelimiter(sequence, kSeqDelimElement, bigEndian);
        inner = std::move(sequence);
    }
    return inner;
}

inline Bytes deepSqBombFile(int depth = 128, bool explicitVr = true) {
    FileSpec spec;
    spec.transferSyntax = explicitVr ? "1.2.840.10008.1.2.1" : "1.2.840.10008.1.2";
    spec.body = buildDeepNestedSqElement(depth, explicitVr);
    return buildPart10File(spec);
}

inline Bytes badMagicFile() {
    Bytes file(160, 0x00);
    std::memcpy(file.data() + 128, "NOPE", 4);
    for (std::size_t i = 132; i < file.size(); ++i) {
        file[i] = static_cast<std::uint8_t>(i & 0xFF);
    }
    return file;
}

inline Bytes tooShortFile() {
    return Bytes(20, 0x00);
}

inline Bytes lengthOobImplicitFile() {
    FileSpec spec;
    spec.transferSyntax = "1.2.840.10008.1.2";
    addImplicitElement(spec.body, 0x0008, 0x0008, textValue("ORIGINAL"));
    putTag(spec.body, 0x0010, 0x0010, false);
    putU32(spec.body, 0x00100000u, false);
    appendString(spec.body, "AAAAAAA");
    return buildPart10File(spec);
}

inline Bytes oddLengthFile() {
    FileSpec spec;
    addExplicitShort(spec.body, 0x0008, 0x0008, "CS", Bytes{'O', 'R', 'I'});
    return buildPart10File(spec);
}

inline Bytes reservedBitsNonZeroFile() {
    FileSpec spec;
    addExplicitLong(spec.body, 0x7FE0, 0x0010, "OW", pixelPattern(8), false, 0x0001);
    return buildPart10File(spec);
}

inline Bytes tagOrderViolationFile() {
    FileSpec spec;
    addExplicitShort(spec.body, 0x0010, 0x0010, "PN", textValue("DOE^JOHN"));
    addExplicitShort(spec.body, 0x0008, 0x0008, "CS", textValue("ORIGINAL"));
    return buildPart10File(spec);
}

inline Bytes sequenceMissingDelimiterFile() {
    Bytes itemDataset;
    addExplicitShort(itemDataset, 0x0008, 0x0008, "CS", textValue("ORIGINAL"));
    Bytes item;
    addDefinedItem(item, itemDataset, false);
    Bytes body;
    addExplicitLongHeader(body, 0x0008, 0x1115, "SQ", false, 0, kUndefined);
    appendBytes(body, item.data(), item.size());
    FileSpec spec;
    spec.body = std::move(body);
    return buildPart10File(spec);
}

inline Bytes itemMissingDelimiterFile() {
    Bytes dataset;
    addExplicitShort(dataset, 0x0008, 0x0008, "CS", textValue("ORIGINAL"));
    Bytes body;
    addExplicitLongHeader(body, 0x0008, 0x1115, "SQ", false, 0, kUndefined);
    putTag(body, kItemTagGroup, kItemTagElement, false);
    putU32(body, kUndefined, false);
    appendBytes(body, dataset.data(), dataset.size());
    FileSpec spec;
    spec.body = std::move(body);
    return buildPart10File(spec);
}

inline Bytes botWrapFile() {
    Bytes bot;
    putU32(bot, 0xFFFFFFF0u, false);
    const std::vector<Bytes> fragments = {Bytes{0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF}};
    FileSpec spec;
    spec.transferSyntax = "1.2.840.10008.1.2.4.50";
    spec.body = encapsulatedBody(buildRawBotStream(bot, fragments));
    return buildPart10File(spec);
}

inline Bytes botOobFile() {
    Bytes bot;
    putU32(bot, 0x00020000u, false);
    const std::vector<Bytes> fragments = {Bytes{0x11, 0x22, 0x33, 0x44}};
    FileSpec spec;
    spec.transferSyntax = "1.2.840.10008.1.2.4.50";
    spec.body = encapsulatedBody(buildRawBotStream(bot, fragments));
    return buildPart10File(spec);
}

inline Bytes botOverlapFile() {
    Bytes bot;
    putU32(bot, 0x00000000u, false);
    putU32(bot, 0x00000000u, false);
    const std::vector<Bytes> fragments = {
        Bytes{0xAA, 0xBB, 0xCC, 0xDD}, Bytes{0x11, 0x22, 0x33, 0x44}};
    FileSpec spec;
    spec.transferSyntax = "1.2.840.10008.1.2.4.50";
    spec.body = encapsulatedBody(buildRawBotStream(bot, fragments));
    return buildPart10File(spec);
}

inline Bytes botMisalignedFile() {
    Bytes bot{0x01, 0x02, 0x03, 0x04, 0x05};
    const std::vector<Bytes> fragments = {Bytes{0x10, 0x20, 0x30, 0x40}};
    FileSpec spec;
    spec.transferSyntax = "1.2.840.10008.1.2.4.50";
    spec.body = encapsulatedBody(buildRawBotStream(bot, fragments));
    return buildPart10File(spec);
}

inline Bytes privateInflationFile() {
    FileSpec spec;
    addExplicitShort(spec.body, 0x0009, 0x0010, "LO", Bytes(128, static_cast<std::uint8_t>('P')));
    return buildPart10File(spec);
}

inline Bytes privateUndeclaredFile() {
    FileSpec spec;
    addExplicitShort(spec.body, 0x0009, 0x1001, "LO", textValue("SECRET"));
    return buildPart10File(spec);
}

inline Bytes metaGroupLengthMismatchFile() {
    FileSpec spec;
    spec.metaGroupLengthOverride = 999u;
    spec.body = compliantExplicitLeBody();
    return buildPart10File(spec);
}

inline Bytes deflatedTsFile() {
    FileSpec spec;
    spec.transferSyntax = "1.2.840.10008.1.2.1.99";
    spec.body = Bytes{0x78, 0x9C, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06};
    return buildPart10File(spec);
}

inline Bytes compliantExplicitLeFile() {
    FileSpec spec;
    spec.body = compliantExplicitLeBody();
    return buildPart10File(spec);
}

inline Bytes compliantImplicitLeFile() {
    FileSpec spec;
    spec.transferSyntax = "1.2.840.10008.1.2";
    spec.body = compliantImplicitLeBody();
    return buildPart10File(spec);
}

inline Bytes compliantBigEndianFile() {
    FileSpec spec;
    spec.transferSyntax = "1.2.840.10008.1.2.2";
    spec.body = compliantBigEndianBody();
    return buildPart10File(spec);
}

struct SampleFile {
    std::string fileName;
    Bytes bytes;
};

inline std::vector<SampleFile> allSampleFiles() {
    return {
        {"01_compliant_explicit_le.dcm", compliantExplicitLeFile()},
        {"02_compliant_implicit_le.dcm", compliantImplicitLeFile()},
        {"03_compliant_big_endian.dcm", compliantBigEndianFile()},
        {"04_compliant_bot.dcm", compliantBotFile()},
        {"05_compliant_empty_bot.dcm", compliantEmptyBotFile()},
        {"10_attack_bad_magic.dcm", badMagicFile()},
        {"11_attack_too_short.dcm", tooShortFile()},
        {"12_attack_length_oob.dcm", lengthOobImplicitFile()},
        {"13_attack_odd_length.dcm", oddLengthFile()},
        {"14_attack_reserved_bits.dcm", reservedBitsNonZeroFile()},
        {"15_attack_tag_order.dcm", tagOrderViolationFile()},
        {"16_attack_deep_sq_bomb.dcm", deepSqBombFile(128)},
        {"17_attack_sq_missing_delimiter.dcm", sequenceMissingDelimiterFile()},
        {"18_attack_item_missing_delimiter.dcm", itemMissingDelimiterFile()},
        {"19_attack_bot_wrap.dcm", botWrapFile()},
        {"20_attack_bot_oob.dcm", botOobFile()},
        {"21_attack_bot_overlap.dcm", botOverlapFile()},
        {"22_attack_bot_misaligned.dcm", botMisalignedFile()},
        {"23_attack_private_inflation.dcm", privateInflationFile()},
        {"24_attack_private_undeclared.dcm", privateUndeclaredFile()},
        {"25_attack_meta_group_length_mismatch.dcm", metaGroupLengthMismatchFile()},
        {"26_attack_deflated_ts.dcm", deflatedTsFile()},
    };
}

}  // namespace dcmtest
